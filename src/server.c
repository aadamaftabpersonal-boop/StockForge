#include "server.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "auth.h"
#include "db.h"
#include "http.h"
#include "idle.h"
#include "log.h"
#include "metrics.h"
#include "queue.h"
#include "router.h"
#include "sweeper.h"
#include "util.h"

typedef struct {
    const config *cfg;
    fdqueue       queue;
    router_ctx    rctx;
    int           wake_pipe[2];   /* signaller -> acceptor */
    idle_pool     idle;           /* parked keep-alive connections */
} server;

static server *g_srv;             /* for the idle pool's reject callback (one server per process) */

static void set_timeouts(int fd, int send_ms) {
    struct timeval tv = {.tv_sec = send_ms / 1000, .tv_usec = (send_ms % 1000) * 1000};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
}

/* ------------------------------------------------------------ worker side */

/* Answers one request. Returns 1 if the connection stays open for another (fd not closed), else 0 (closed). */
static int serve_request(server *s, int fd, int served, uint64_t enq_ns) {
    uint64_t t0 = now_ns();
    uint64_t qwait_us = (t0 - enq_ns) / 1000;
    char rid[17];
    http_new_request_id(rid);
    set_timeouts(fd, s->cfg->write_timeout_ms);

    http_limits lim = {.max_header = s->cfg->max_header,
                       .max_body = s->cfg->max_body,
                       .deadline_ms = s->cfg->read_timeout_ms};
    http_req req;
    http_rc rc = http_read_request(fd, &req, &lim);
    int status;
    int keep = 0;
    http_keepalive_begin(0, 0, 0);
    if (served > 0 && rc != HTTP_ERR_CLOSED && rc != HTTP_ERR_IO) metrics_keepalive_reuse();
    if (rc == HTTP_OK) {
        /* Persistent connections are opt-in and bounded: never with pipelined bytes (they would be
         * lost), never past the per-connection request cap, never while draining, only if there is room. */
        int left = s->cfg->keepalive_max_requests - (served + 1);
        if (s->cfg->keepalive_idle_ms > 0 && http_wants_keepalive(&req) && req.trailing == 0 && left > 0 &&
            idle_has_room(&s->idle))
            http_keepalive_begin(1, (s->cfg->keepalive_idle_ms + 999) / 1000, left);
        char peer[48] = "unknown";
        struct sockaddr_in pa;
        socklen_t pl = sizeof pa;
        if (getpeername(fd, (struct sockaddr *)&pa, &pl) == 0 && pa.sin_family == AF_INET)
            inet_ntop(AF_INET, &pa.sin_addr, peer, sizeof peer);
        status = router_handle(&s->rctx, fd, &req, rid, peer);
        keep = http_keepalive_granted();
        log_access(rid, req.method, req.method_len, req.path, req.path_len, status,
                   (now_ns() - t0) / 1000, qwait_us);
        http_req_free(&req);
    } else {
        status = http_status_for(rc);
        if (status) {
            const char *code = status == 408 ? "REQUEST_TIMEOUT"
                             : status == 413 ? "BODY_TOO_LARGE"
                             : status == 431 ? "HEADERS_TOO_LARGE"
                             : status == 501 ? "NOT_IMPLEMENTED" : "BAD_REQUEST";
            http_send_error(fd, status, code, "The request could not be processed.", rid);
            log_access(rid, "-", 1, "-", 1, status, (now_ns() - t0) / 1000, qwait_us);
        } else {
            log_msg("info", "client_gone", rc == HTTP_ERR_CLOSED ? "closed before full request"
                                                                 : "socket error while reading");
            status = 499;   /* nginx convention: client closed request; metrics only */
        }
    }
    metrics_observe(status, (now_ns() - t0) / 1000, qwait_us);
    /* Error paths may leave unread request bytes behind; linger so our error
     * response is not destroyed by an RST. Bounded at 200 ms per connection. */
    if (rc == HTTP_OK) {
        if (keep) return 1;
        close(fd);
    } else http_lingering_close(fd, 200);
    return 0;
}

/* Is another request already (or about to be) readable on fd? Waits at most `us` microseconds.
 * Returns 0 for "not yet" and for a peer that has hung up; either way the caller parks the
 * connection, and the idle pool closes it quietly if the peer is gone. */
static int next_request_ready(int fd, int us) {
    struct pollfd p = {.fd = fd, .events = POLLIN};
    struct timespec ts = {.tv_sec = 0, .tv_nsec = (long)us * 1000};
    char c;
    if (ppoll(&p, 1, &ts, NULL) > 0 && recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT) > 0) return 1;
    return 0;
}

/* Serves a connection popped from the queue. After a keep-alive response the worker first
 * waits a very short time for the next request (a busy client sends it within microseconds, and
 * answering it here avoids a trip through the idle pool and the queue). It does that only while
 * nothing else is waiting in the queue, and for at most keepalive_linger_us. Otherwise the
 * connection is parked and the worker is free. */
static void serve_connection(server *s, const fdq_item *it) {
    int fd = it->fd, served = it->served;
    uint64_t enq = it->enq_ns;
    while (serve_request(s, fd, served, enq)) {
        served++;
        if (s->cfg->keepalive_linger_us > 0 && fdq_depth(&s->queue) == 0 &&
            next_request_ready(fd, s->cfg->keepalive_linger_us)) {
            enq = now_ns();
            continue;
        }
        if (idle_park(&s->idle, fd, served) != 0) close(fd);
        return;
    }
}

static void *worker_main(void *arg) {
    server *s = arg;
    fdq_item it;
    db_thread_init();                       /* this worker's MySQL connection is created lazily */
    while (fdq_pop(&s->queue, &it) == 0) {
        metrics_worker_busy(+1);
        serve_connection(s, &it);
        metrics_worker_busy(-1);
    }
    db_thread_end();
    return NULL;
}

/* ----------------------------------------------------------- signal thread */

static void *signal_main(void *arg) {
    server *s = arg;
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGTERM);
    int sig = 0;
    sigwait(&set, &sig);
    char c = (char)sig;
    ssize_t r = write(s->wake_pipe[1], &c, 1);   /* wakes poll() in the acceptor */
    (void)r;
    return NULL;
}

/* ----------------------------------------------------------------- acceptor */

static int open_listener(const config *cfg) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)cfg->port)};
    if (inet_pton(AF_INET, cfg->bind_addr, &a.sin_addr) != 1 ||
        bind(fd, (struct sockaddr *)&a, sizeof a) != 0 ||
        listen(fd, 1024) != 0) {              /* absorb connection bursts; the kernel clamps to somaxconn */
        int e = errno;
        close(fd);
        errno = e;
        return -1;
    }
    return fd;
}

static void reject_overloaded(int fd, const config *cfg) {
    char rid[17];
    http_new_request_id(rid);
    /* Acceptor must not block on a slow client: tiny send timeout, then drop. */
    struct timeval tv = {.tv_sec = 0, .tv_usec = 200000};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    http_send_error(fd, 503, "OVERLOADED", "Server is busy. Retry shortly.", rid);
    (void)cfg;
    http_lingering_close(fd, 0);   /* non-blocking: the acceptor must never wait */
    metrics_conn_rejected_overload();
    log_msg("warn", "overload_reject", "queue full, connection rejected with 503");
}

static void reject_parked(int fd) { reject_overloaded(fd, g_srv->cfg); }

int server_run(const config *cfg) {
    server s = {.cfg = cfg};
    char msg[160];
    g_srv = &s;

    /* Block SIGINT/SIGTERM in every thread; only the signaller consumes them.
     * SIGPIPE is ignored so a vanished client yields EPIPE, not process death. */
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &set, NULL);
    signal(SIGPIPE, SIG_IGN);

    if (auth_global_init() || db_global_init(cfg)) {
        log_msg("error", "startup", "crypto/database library init failed");
        return 1;
    }
    if (fdq_init(&s.queue, (size_t)cfg->queue_cap)) { log_msg("error", "startup", "queue init failed"); return 1; }
    if (pipe2(s.wake_pipe, O_CLOEXEC)) { log_msg("error", "startup", "pipe2 failed"); return 1; }
    int lfd = open_listener(cfg);
    if (lfd < 0) {
        snprintf(msg, sizeof msg, "cannot listen on %s:%d: %s", cfg->bind_addr, cfg->port, strerror(errno));
        log_msg("error", "startup", msg);
        return 1;
    }
    s.rctx = (router_ctx){.cfg = cfg, .queue = &s.queue, .start_ns = now_ns()};
    if (cfg->keepalive_idle_ms > 0 &&
        idle_start(&s.idle, &s.queue, cfg->keepalive_idle_ms, cfg->keepalive_max_idle, reject_parked)) {
        log_msg("error", "startup", "keep-alive pool failed to start");
        return 1;
    }

    pthread_t sigt;
    pthread_t *workers = calloc((size_t)cfg->workers, sizeof *workers);
    int started = 0;
    if (!workers) return 1;
    for (; started < cfg->workers; started++)
        if (pthread_create(&workers[started], NULL, worker_main, &s)) break;
    if (started != cfg->workers || pthread_create(&sigt, NULL, signal_main, &s)) {
        log_msg("error", "startup", "thread creation failed");
        fdq_close(&s.queue);
        for (int i = 0; i < started; i++) pthread_join(workers[i], NULL);
        return 1;
    }

    if (sweeper_start(cfg)) log_msg("error", "startup", "expiry sweeper failed to start");

    snprintf(msg, sizeof msg, "listening on %s:%d workers=%d queue=%d",
             cfg->bind_addr, cfg->port, cfg->workers, cfg->queue_cap);
    log_msg("info", "started", msg);

    struct pollfd pf[2] = {{.fd = lfd, .events = POLLIN}, {.fd = s.wake_pipe[0], .events = POLLIN}};
    for (;;) {
        int r = poll(pf, 2, -1);
        if (r < 0) { if (errno == EINTR) continue; break; }
        if (pf[1].revents & POLLIN) break;               /* shutdown requested */
        if (!(pf[0].revents & POLLIN)) continue;
        int cfd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EMFILE || errno == ENFILE) {    /* out of fds: back off, don't spin */
                log_msg("error", "accept", "file descriptor limit reached");
                struct timespec ts = {0, 10000000};
                nanosleep(&ts, NULL);
            }
            continue;                                    /* EINTR, ECONNABORTED, ... */
        }
        metrics_conn_accepted();
        if (fdq_try_push(&s.queue, cfd) != FDQ_OK) reject_overloaded(cfd, cfg);
    }

    log_msg("info", "shutdown", "signal received: draining");
    close(lfd);                    /* new connections are refused from here on */
    idle_stop(&s.idle);            /* parked keep-alive connections are closed; workers stop parking */
    fdq_close(&s.queue);           /* workers finish queued + in-flight work, then exit */
    for (int i = 0; i < started; i++) pthread_join(workers[i], NULL);
    pthread_join(sigt, NULL);
    sweeper_stop();
    idle_destroy(&s.idle);
    auth_global_free();
    fdq_destroy(&s.queue);
    close(s.wake_pipe[0]);
    close(s.wake_pipe[1]);
    free(workers);
    log_msg("info", "stopped", "clean shutdown");
    return 0;
}

#include "idle.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include "util.h"

struct idle_entry {
    int         fd, served;
    uint64_t    deadline_ns;
    idle_entry *prev, *next;
};

static void unlink_entry(idle_pool *p, idle_entry *e) {
    if (e->prev) e->prev->next = e->next; else p->head = e->next;
    if (e->next) e->next->prev = e->prev; else p->tail = e->prev;
    p->count--;
}

int idle_has_room(idle_pool *p) {
    pthread_mutex_lock(&p->mu);
    int ok = p->started && !p->stopping && (int)p->count < p->max_idle;
    pthread_mutex_unlock(&p->mu);
    return ok;
}

size_t idle_count(idle_pool *p) {
    pthread_mutex_lock(&p->mu);
    size_t n = p->count;
    pthread_mutex_unlock(&p->mu);
    return n;
}

int idle_park(idle_pool *p, int fd, int served) {
    idle_entry *e = malloc(sizeof *e);
    if (!e) return -1;
    e->fd = fd; e->served = served;
    e->deadline_ns = now_ns() + (uint64_t)p->idle_ms * 1000000ull;
    e->prev = e->next = NULL;

    pthread_mutex_lock(&p->mu);
    if (!p->started || p->stopping || (int)p->count >= p->max_idle) {
        pthread_mutex_unlock(&p->mu);
        free(e);
        return -1;
    }
    /* Registered while the lock is held, so the poller cannot see an event for an
     * entry that is not yet in the list. ONESHOT: one wake-up per parking. */
    struct epoll_event ev = {.events = EPOLLIN | EPOLLRDHUP | EPOLLONESHOT, .data.ptr = e};
    if (epoll_ctl(p->ep, EPOLL_CTL_ADD, fd, &ev) != 0) {
        pthread_mutex_unlock(&p->mu);
        free(e);
        return -1;
    }
    e->prev = p->tail;
    if (p->tail) p->tail->next = e; else p->head = e;
    p->tail = e;
    p->count++;
    int need_wake = (p->head == e);          /* new earliest deadline: the poller's timeout changed */
    pthread_mutex_unlock(&p->mu);
    if (need_wake) {
        uint64_t one = 1;
        ssize_t r = write(p->wake, &one, sizeof one);
        (void)r;
    }
    return 0;
}

/* Called with the entry already unlinked. Takes ownership of e and its fd. */
static void dispatch(idle_pool *p, idle_entry *e, uint32_t events) {
    int fd = e->fd, served = e->served;
    free(e);
    epoll_ctl(p->ep, EPOLL_CTL_DEL, fd, NULL);
    char c;
    ssize_t n = (events & EPOLLIN) ? recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT) : 0;
    if (n <= 0) { close(fd); return; }       /* peer hung up (or error): the normal end of a connection */
    int rc = fdq_try_push_n(p->queue, fd, served);
    if (rc == FDQ_OK) return;
    if (rc == FDQ_FULL) p->reject(fd);       /* answers 503 and closes */
    else close(fd);                          /* queue closed: shutting down */
}

static void *poller(void *arg) {
    idle_pool *p = arg;
    struct epoll_event evs[64];
    for (;;) {
        int timeout = -1;
        pthread_mutex_lock(&p->mu);
        if (p->head) {
            uint64_t now = now_ns();
            timeout = p->head->deadline_ns <= now ? 0 : (int)((p->head->deadline_ns - now) / 1000000ull) + 1;
        }
        int stopping = p->stopping;
        pthread_mutex_unlock(&p->mu);
        if (stopping) break;

        int n = epoll_wait(p->ep, evs, 64, timeout);
        if (n < 0 && errno != EINTR) break;
        for (int i = 0; i < n; i++) {
            if (evs[i].data.ptr == NULL) {   /* the eventfd: re-evaluate the timeout / stop flag */
                uint64_t v;
                ssize_t r = read(p->wake, &v, sizeof v);
                (void)r;
                continue;
            }
            idle_entry *e = evs[i].data.ptr;
            pthread_mutex_lock(&p->mu);
            unlink_entry(p, e);
            pthread_mutex_unlock(&p->mu);
            dispatch(p, e, evs[i].events);
        }
        /* expire connections that have been quiet too long */
        for (;;) {
            pthread_mutex_lock(&p->mu);
            idle_entry *e = p->head;
            if (!e || e->deadline_ns > now_ns()) { pthread_mutex_unlock(&p->mu); break; }
            unlink_entry(p, e);
            pthread_mutex_unlock(&p->mu);
            epoll_ctl(p->ep, EPOLL_CTL_DEL, e->fd, NULL);
            close(e->fd);
            free(e);
        }
    }
    return NULL;
}

int idle_start(idle_pool *p, fdqueue *q, int idle_ms, int max_idle, void (*reject)(int fd)) {
    *p = (idle_pool){.queue = q, .idle_ms = idle_ms, .max_idle = max_idle, .reject = reject, .ep = -1, .wake = -1};
    if (pthread_mutex_init(&p->mu, NULL)) return -1;
    p->ep = epoll_create1(EPOLL_CLOEXEC);
    p->wake = eventfd(0, EFD_CLOEXEC);
    if (p->ep < 0 || p->wake < 0) goto fail;
    struct epoll_event ev = {.events = EPOLLIN, .data.ptr = NULL};
    if (epoll_ctl(p->ep, EPOLL_CTL_ADD, p->wake, &ev) != 0) goto fail;
    if (pthread_create(&p->thr, NULL, poller, p)) goto fail;
    p->started = 1;
    return 0;
fail:
    if (p->ep >= 0) close(p->ep);
    if (p->wake >= 0) close(p->wake);
    pthread_mutex_destroy(&p->mu);
    return -1;
}

void idle_stop(idle_pool *p) {
    if (!p->started) return;
    pthread_mutex_lock(&p->mu);
    p->stopping = 1;
    pthread_mutex_unlock(&p->mu);
    uint64_t one = 1;
    ssize_t r = write(p->wake, &one, sizeof one);
    (void)r;
    pthread_join(p->thr, NULL);
    /* The thread is gone and park() now refuses, so the list is ours. */
    for (idle_entry *e = p->head, *next; e; e = next) {
        next = e->next;
        close(e->fd);
        free(e);
    }
    p->head = p->tail = NULL;
    p->count = 0;
    close(p->ep);
    close(p->wake);
    /* `started` stays 1 and the mutex stays alive: workers that are still finishing a request
     * call idle_park / idle_has_room, which see `stopping` and refuse. idle_destroy comes last. */
}

void idle_destroy(idle_pool *p) {
    if (!p->started) return;
    pthread_mutex_destroy(&p->mu);
    p->started = 0;
}

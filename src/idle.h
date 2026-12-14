#ifndef SF_IDLE_H
#define SF_IDLE_H

#include <pthread.h>
#include <stddef.h>

#include "queue.h"

/* Parking lot for idle keep-alive connections.
 *
 * A worker that has answered a keep-alive request does not wait for the next one
 * (that would pin a worker thread to a quiet client). It parks the socket here
 * and goes back to the queue. One epoll thread watches every parked socket:
 *   - data arrives  -> the fd goes back on the work queue (with its request count)
 *   - peer closes   -> closed silently (a normal end of a persistent connection)
 *   - idle too long -> closed (idle_ms, oldest first)
 *   - queue full    -> `reject` answers 503 and closes (same policy as a new connection)
 * Parked sockets are owned by this object until they are pushed or closed. */
typedef struct idle_entry idle_entry;

typedef struct {
    fdqueue        *queue;
    int             idle_ms, max_idle;
    void          (*reject)(int fd);
    int             ep, wake;               /* epoll fd, eventfd used to stop the thread */
    pthread_t       thr;
    int             started, stopping;
    pthread_mutex_t mu;                     /* guards the list and `count` */
    idle_entry     *head, *tail;            /* oldest first == earliest deadline first */
    size_t          count;
} idle_pool;

int    idle_start(idle_pool *p, fdqueue *q, int idle_ms, int max_idle, void (*reject)(int fd));
/* 0: parked (the pool owns fd now); -1: not parked, the caller must close fd. */
int    idle_park(idle_pool *p, int fd, int served);
int    idle_has_room(idle_pool *p);         /* advisory, decided before the response is sent */
size_t idle_count(idle_pool *p);
void   idle_stop(idle_pool *p);             /* closes every parked socket, joins the thread; later parks are refused */
void   idle_destroy(idle_pool *p);          /* only after every worker has exited */

#endif

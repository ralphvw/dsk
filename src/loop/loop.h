#ifndef FATHOM_LOOP_LOOP_H
#define FATHOM_LOOP_LOOP_H

#include "core/common.h"

/*
 * Single-threaded event loop: file descriptors, timers and signals.
 * Callbacks may freely add or remove watches and timers, including their own.
 */
typedef struct loop loop;
typedef uint64_t loop_timer_id; /* 0 is never a valid id */

enum { LOOP_READ = 1 << 0, LOOP_WRITE = 1 << 1 };

typedef void (*loop_io_fn)(loop *l, int fd, int events, void *ud);
typedef void (*loop_timer_fn)(loop *l, void *ud);
typedef void (*loop_signal_fn)(loop *l, int signo, void *ud);

loop *loop_new(void);
void loop_free(loop *l);

/* Watch an fd, replacing any existing watch on it. Unwatch before closing the fd. */
void loop_watch(loop *l, int fd, int events, loop_io_fn fn, void *ud);
void loop_unwatch(loop *l, int fd);

/* Fire after `delay_ms`, then every `interval_ms` if non-zero. */
loop_timer_id loop_timer(loop *l, uint64_t delay_ms, uint64_t interval_ms, loop_timer_fn fn,
                         void *ud);
void loop_cancel(loop *l, loop_timer_id id);

/* Deliver a signal through the loop instead of an async handler. */
void loop_on_signal(loop *l, int signo, loop_signal_fn fn, void *ud);

void loop_run(loop *l);
void loop_stop(loop *l);

/* Monotonic clock in milliseconds. */
uint64_t loop_now(void);

#endif

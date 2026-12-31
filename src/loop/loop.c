#include "loop/loop.h"

#include "core/vec.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

/*
 * select() rather than poll(): macOS poll() is unreliable on tty devices,
 * and the number of descriptors we watch is tiny.
 */

#define MAX_SIGNAL 64

typedef struct watch {
    int fd;
    int events;
    loop_io_fn fn;
    void *ud;
    bool live;
} watch;

typedef struct timer {
    loop_timer_id id;
    uint64_t due;
    uint64_t interval;
    loop_timer_fn fn;
    void *ud;
    bool live;
} timer;

VEC_DECLARE(watch_vec, watch);
VEC_DECLARE(timer_vec, timer);

struct sig_handler {
    loop_signal_fn fn;
    void *ud;
};

struct loop {
    watch_vec watches;
    timer_vec timers;
    loop_timer_id next_id;
    struct sig_handler signals[MAX_SIGNAL];
    int sigpipe[2];
    bool running;
};

static volatile sig_atomic_t g_sigpipe_wr = -1;

uint64_t loop_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

loop *loop_new(void) {
    loop *l = xcalloc(1, sizeof(*l));
    l->next_id = 1;
    l->sigpipe[0] = l->sigpipe[1] = -1;
    return l;
}

void loop_free(loop *l) {
    if (!l) return;
    for (int s = 1; s < MAX_SIGNAL; s++)
        if (l->signals[s].fn) signal(s, SIG_DFL);
    if (l->sigpipe[0] >= 0) {
        g_sigpipe_wr = -1;
        close(l->sigpipe[0]);
        close(l->sigpipe[1]);
    }
    watch_vec_free(&l->watches);
    timer_vec_free(&l->timers);
    free(l);
}

void loop_watch(loop *l, int fd, int events, loop_io_fn fn, void *ud) {
    if (fd < 0 || fd >= FD_SETSIZE) die("loop: fd %d out of range", fd);
    for (size_t i = 0; i < l->watches.n; i++) {
        watch *w = &l->watches.items[i];
        if (w->live && w->fd == fd) {
            *w = (watch){fd, events, fn, ud, true};
            return;
        }
    }
    watch_vec_push(&l->watches, (watch){fd, events, fn, ud, true});
}

void loop_unwatch(loop *l, int fd) {
    for (size_t i = 0; i < l->watches.n; i++)
        if (l->watches.items[i].live && l->watches.items[i].fd == fd)
            l->watches.items[i].live = false;
}

loop_timer_id loop_timer(loop *l, uint64_t delay_ms, uint64_t interval_ms, loop_timer_fn fn,
                         void *ud) {
    loop_timer_id id = l->next_id++;
    timer_vec_push(&l->timers, (timer){id, loop_now() + delay_ms, interval_ms, fn, ud, true});
    return id;
}

void loop_cancel(loop *l, loop_timer_id id) {
    if (!id) return;
    for (size_t i = 0; i < l->timers.n; i++)
        if (l->timers.items[i].id == id) l->timers.items[i].live = false;
}

static void on_signal_async(int signo) {
    int saved = errno;
    unsigned char b = (unsigned char)signo;
    if (g_sigpipe_wr >= 0) (void)!write(g_sigpipe_wr, &b, 1);
    errno = saved;
}

static void on_sigpipe_readable(loop *l, int fd, int events, void *ud) {
    UNUSED(events);
    UNUSED(ud);
    unsigned char sigs[64];
    ssize_t n;
    while ((n = read(fd, sigs, sizeof(sigs))) > 0) {
        for (ssize_t i = 0; i < n; i++) {
            int s = sigs[i];
            if (s < MAX_SIGNAL && l->signals[s].fn) l->signals[s].fn(l, s, l->signals[s].ud);
        }
    }
}

static void set_flags(int fd) {
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
}

void loop_on_signal(loop *l, int signo, loop_signal_fn fn, void *ud) {
    if (signo <= 0 || signo >= MAX_SIGNAL) die("loop: bad signal %d", signo);
    if (l->sigpipe[0] < 0) {
        if (pipe(l->sigpipe) < 0) die("pipe: %s", strerror(errno));
        set_flags(l->sigpipe[0]);
        set_flags(l->sigpipe[1]);
        g_sigpipe_wr = l->sigpipe[1];
        loop_watch(l, l->sigpipe[0], LOOP_READ, on_sigpipe_readable, NULL);
    }
    l->signals[signo] = (struct sig_handler){fn, ud};
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal_async;
    sa.sa_flags = SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(signo, &sa, NULL);
}

static void compact(loop *l) {
    size_t j = 0;
    for (size_t i = 0; i < l->watches.n; i++)
        if (l->watches.items[i].live) l->watches.items[j++] = l->watches.items[i];
    l->watches.n = j;
    j = 0;
    for (size_t i = 0; i < l->timers.n; i++)
        if (l->timers.items[i].live) l->timers.items[j++] = l->timers.items[i];
    l->timers.n = j;
}

static int timer_order(const void *pa, const void *pb) {
    const timer *a = pa, *b = pb;
    if (a->due != b->due) return a->due < b->due ? -1 : 1;
    return a->id < b->id ? -1 : (a->id > b->id);
}

static void run_timers(loop *l) {
    uint64_t now = loop_now();
    size_t n = l->timers.n; /* timers added by callbacks wait for the next pass */
    if (n > 1) qsort(l->timers.items, n, sizeof(timer), timer_order);
    for (size_t i = 0; i < n && l->running; i++) {
        timer *t = &l->timers.items[i];
        if (!t->live || t->due > now) continue;
        loop_timer_fn fn = t->fn;
        void *ud = t->ud;
        if (t->interval) {
            t->due += t->interval;
            if (t->due <= now) t->due = now + t->interval;
        } else {
            t->live = false;
        }
        fn(l, ud); /* may realloc l->timers; `t` is dead after this */
    }
}

void loop_run(loop *l) {
    l->running = true;
    while (l->running) {
        compact(l);
        run_timers(l);
        if (!l->running) break;

        fd_set rd, wr;
        FD_ZERO(&rd);
        FD_ZERO(&wr);
        int maxfd = -1;
        for (size_t i = 0; i < l->watches.n; i++) {
            watch *w = &l->watches.items[i];
            if (!w->live) continue;
            if (w->events & LOOP_READ) FD_SET(w->fd, &rd);
            if (w->events & LOOP_WRITE) FD_SET(w->fd, &wr);
            if (w->fd > maxfd) maxfd = w->fd;
        }

        struct timeval tv, *tvp = NULL;
        uint64_t now = loop_now(), next = UINT64_MAX;
        for (size_t i = 0; i < l->timers.n; i++)
            if (l->timers.items[i].live && l->timers.items[i].due < next)
                next = l->timers.items[i].due;
        if (next != UINT64_MAX) {
            uint64_t wait = next > now ? next - now : 0;
            tv.tv_sec = (time_t)(wait / 1000);
            tv.tv_usec = (suseconds_t)((wait % 1000) * 1000);
            tvp = &tv;
        }
        if (maxfd < 0 && !tvp) break; /* nothing left to wait for */

        int rc = select(maxfd + 1, &rd, &wr, NULL, tvp);
        if (rc < 0) {
            if (errno == EINTR) continue;
            die("select: %s", strerror(errno));
        }
        size_t n = l->watches.n;
        for (size_t i = 0; i < n && rc > 0 && l->running; i++) {
            watch w = l->watches.items[i];
            if (!w.live) continue;
            int ev = 0;
            if (FD_ISSET(w.fd, &rd)) ev |= LOOP_READ;
            if (FD_ISSET(w.fd, &wr)) ev |= LOOP_WRITE;
            ev &= w.events;
            if (ev) w.fn(l, w.fd, ev, w.ud);
        }
    }
    l->running = false;
}

void loop_stop(loop *l) {
    l->running = false;
}

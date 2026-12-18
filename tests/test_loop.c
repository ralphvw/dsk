#include "loop/loop.h"
#include "test.h"

#include <signal.h>
#include <unistd.h>

static char order[16];
static size_t norder;

static void mark(loop *l, void *ud) {
    UNUSED(l);
    order[norder++] = *(const char *)ud;
}

static void stop(loop *l, void *ud) {
    UNUSED(ud);
    loop_stop(l);
}

static void timers_fire_in_order(void) {
    loop *l = loop_new();
    norder = 0;
    loop_timer(l, 30, 0, mark, "c");
    loop_timer(l, 10, 0, mark, "a");
    loop_timer_id dead = loop_timer(l, 15, 0, mark, "x");
    loop_timer(l, 20, 0, mark, "b");
    loop_cancel(l, dead);
    loop_timer(l, 50, 0, stop, NULL);
    loop_run(l);
    CHECK_EQ(norder, 3);
    CHECK(memcmp(order, "abc", 3) == 0);
    loop_free(l);
}

static int ticks;
static loop_timer_id tick_id;

static void tick(loop *l, void *ud) {
    UNUSED(ud);
    if (++ticks == 3) loop_cancel(l, tick_id);
}

static void repeating_timer(void) {
    loop *l = loop_new();
    ticks = 0;
    tick_id = loop_timer(l, 1, 5, tick, NULL);
    loop_run(l); /* exits on its own once nothing is left */
    CHECK_EQ(ticks, 3);
    loop_free(l);
}

static void on_readable(loop *l, int fd, int events, void *ud) {
    char c;
    CHECK(events & LOOP_READ);
    CHECK_EQ(read(fd, &c, 1), 1);
    *(char *)ud = c;
    loop_unwatch(l, fd);
}

static void fd_watch(void) {
    loop *l = loop_new();
    int p[2];
    CHECK(pipe(p) == 0);
    char got = 0;
    loop_watch(l, p[0], LOOP_READ, on_readable, &got);
    CHECK_EQ(write(p[1], "w", 1), 1);
    loop_run(l);
    CHECK_EQ(got, 'w');
    close(p[0]);
    close(p[1]);
    loop_free(l);
}

static int got_signal;

static void on_usr1(loop *l, int signo, void *ud) {
    UNUSED(ud);
    got_signal = signo;
    loop_stop(l);
}

static void raise_later(loop *l, void *ud) {
    UNUSED(l);
    UNUSED(ud);
    raise(SIGUSR1);
}

static void signals_arrive_in_loop(void) {
    loop *l = loop_new();
    loop_on_signal(l, SIGUSR1, on_usr1, NULL);
    loop_timer(l, 5, 0, raise_later, NULL);
    loop_timer(l, 2000, 0, stop, NULL); /* safety net */
    loop_run(l);
    CHECK_EQ(got_signal, SIGUSR1);
    loop_free(l);
}

int main(void) {
    RUN(timers_fire_in_order);
    RUN(repeating_timer);
    RUN(fd_watch);
    RUN(signals_arrive_in_loop);
    return TEST_EXIT();
}

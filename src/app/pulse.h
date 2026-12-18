#ifndef DSK_APP_PULSE_H
#define DSK_APP_PULSE_H

#include "ui/screen.h"

/*
 * Ambient motion, like sonar: every so often a ping sends a ring of faint
 * dots rising from where you type (or from the whale, on the splash) through
 * the empty parts of the screen, and a glow running out along the input's
 * frame, which otherwise breathes slowly. Quiet when idle; quicker and
 * brighter while dsk is working.
 */
#define PULSE_MAX 8

typedef struct {
    uint64_t t;
    double strength;
    double life_ms;
    double speed; /* braille dots per millisecond */
} ping;

typedef struct {
    ping pings[PULSE_MAX];
    size_t n;
    uint64_t next;
    double energy; /* 0 idle ... 1 working, eased */
    uint64_t last;
    bool busy;
} pulse;

void pulse_init(pulse *p, uint64_t now);
/* Move time on: ease toward the busy level, retire old pings, send new ones. */
void pulse_update(pulse *p, uint64_t now, bool busy, int rows);
/* Rings around (ox, oy), in cells, drawn only into blank cells of rows [top, bottom). */
void pulse_draw_rings(const pulse *p, screen *s, int top, int bottom, double ox, double oy,
                      uint64_t now);
/* The input frame's color at column x, for a frame centred on `mid` reaching `half` each way. */
uint32_t pulse_frame_color(const pulse *p, int x, int mid, int half, uint64_t now);

#endif

#include "app/pulse.h"

#include "core/utf8.h"
#include "ui/theme.h"

#include <math.h>
#include <string.h>

#define FIRST_PING_MS  1700 /* once the splash has settled */
#define IDLE_PERIOD_MS 7500
#define BUSY_PERIOD_MS 2400
#define IDLE_LIFE_MS   6400
#define BUSY_LIFE_MS   3600
#define RING_WIDTH     2.4 /* dots */
#define BREATH_S       5.2 /* about a sleeping Mac's breath */
#define GLOW_MS        1100

/* Ordered dithering: which dots of a ring light up at a given strength. */
static const uint8_t BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
/* Braille dot bits by column and row within a cell. */
static const uint8_t DOT[2][4] = {{0x01, 0x02, 0x04, 0x40}, {0x08, 0x10, 0x20, 0x80}};

void pulse_init(pulse *p, uint64_t now) {
    memset(p, 0, sizeof(*p));
    p->next = now + FIRST_PING_MS;
    p->last = now;
}

void pulse_update(pulse *p, uint64_t now, bool busy, int rows) {
    double dt = (double)(now - p->last);
    p->last = now;
    p->energy += ((busy ? 1.0 : 0.0) - p->energy) * (1.0 - exp(-dt / 450.0));
    if (busy && !p->busy && p->next > now + 120) p->next = now + 120; /* answer the Enter key */
    p->busy = busy;

    size_t keep = 0;
    for (size_t i = 0; i < p->n; i++)
        if ((double)(now - p->pings[i].t) < p->pings[i].life_ms) p->pings[keep++] = p->pings[i];
    p->n = keep;

    if (now >= p->next) {
        double life = lerp(IDLE_LIFE_MS, BUSY_LIFE_MS, p->energy);
        ping g = {
            .t = now,
            .strength = lerp(0.34, 0.62, p->energy),
            .life_ms = life,
            .speed = (double)MAX(rows, 8) * 4.0 * 1.05 / life, /* reach the top as it fades */
        };
        if (p->n == PULSE_MAX) memmove(p->pings, p->pings + 1, (PULSE_MAX - 1) * sizeof(ping));
        p->pings[p->n < PULSE_MAX ? p->n++ : PULSE_MAX - 1] = g;
        p->next = now + (uint64_t)lerp(IDLE_PERIOD_MS, BUSY_PERIOD_MS, p->energy);
    }
}

void pulse_draw_rings(const pulse *p, screen *s, int top, int bottom, double ox, double oy,
                      uint64_t now) {
    if (!p->n) return;
    double cx = ox * 2.0, cy = oy * 4.0; /* in dots: cells are 2 dots wide and 4 tall */
    for (int y = MAX(top, 0); y < MIN(bottom, s->rows); y++) {
        /* keep clear of text: no dots between words or right beside them */
        int first = s->cols, last = -1;
        for (int x = 0; x < s->cols; x++) {
            if (!screen_blank(s, x, y)) {
                if (first == s->cols) first = x;
                last = x;
            }
        }
        for (int x = 0; x < s->cols; x++) {
            if (last >= 0 && x >= first - 2 && x <= last + 2) continue;
            if (!screen_blank(s, x, y)) continue;
            double mx = x * 2.0 + 1.0 - cx, my = y * 4.0 + 2.0 - cy;
            double dc = sqrt(mx * mx + my * my);
            uint8_t bits = 0;
            double peak = 0.0;
            for (size_t i = 0; i < p->n; i++) {
                const ping *g = &p->pings[i];
                double age = (double)(now - g->t);
                double r = age * g->speed;
                if (fabs(dc - r) > RING_WIDTH * 3.0 + 3.0) continue;
                double fade = 1.0 - age / g->life_ms;
                double k = g->strength * fade * fade;
                for (int dx = 0; dx < 2; dx++) {
                    for (int dy = 0; dy < 4; dy++) {
                        double px = x * 2.0 + dx + 0.5 - cx, py = y * 4.0 + dy + 0.5 - cy;
                        double off = (sqrt(px * px + py * py) - r) / RING_WIDTH;
                        double v = k * exp(-off * off);
                        int bx = (x * 2 + dx) & 3, by = (y * 4 + dy) & 3;
                        if (v > (BAYER[by][bx] + 0.5) / 16.0) bits |= DOT[dx][dy];
                        if (v > peak) peak = v;
                    }
                }
            }
            if (!bits) continue;
            char enc[4];
            size_t n = utf8_encode(0x2800u + bits, enc);
            uint32_t c =
                color_mix(RGB(0x10, 0x1A, 0x2A), THEME_ACCENT, 0.35 + 0.65 * fmin(peak * 1.6, 1.0));
            screen_put(s, x, y, str_make(enc, n), 1, STYLE_FG(c));
        }
    }
}

uint32_t pulse_frame_color(const pulse *p, int x, int mid, int half, uint64_t now) {
    double t = (double)now / 1000.0;
    double breath = 0.5 - 0.5 * cos(2.0 * M_PI * t / BREATH_S);
    double k = lerp(0.06 + 0.20 * breath, 0.30, p->energy);
    double from_mid = fabs((double)(x - mid));
    for (size_t i = 0; i < p->n; i++) {
        double age = (double)(now - p->pings[i].t);
        if (age >= GLOW_MS) continue;
        double travel = (double)half * ease_out_cubic(fmin(age / (GLOW_MS * 0.8), 1.0));
        double off = (from_mid - travel) / 5.0;
        double glow = exp(-off * off) * (1.0 - age / GLOW_MS) * lerp(0.55, 0.9, p->energy);
        k += (1.0 - k) * glow;
    }
    return color_mix(THEME_HAIRLINE, THEME_ACCENT_HI, fmin(k, 1.0));
}

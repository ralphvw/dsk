#include "ui/whale.h"

#include "core/utf8.h"
#include "ui/theme.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/*
 * The body is modelled in "body lengths": x runs from the nose (0) to the tip
 * of the flukes (1), v points up from the spine. Each braille dot is sampled
 * against that shape, so the whale scales to any box and moves smoothly.
 */

#define C_BACK      RGB(0x0A, 0x84, 0xFF)
#define C_BELLY     RGB(0x7C, 0xD3, 0xFF)
#define C_DEEP      RGB(0x0B, 0x3A, 0x7E)
#define C_GLINT     RGB(0xE6, 0xF6, 0xFF)
#define C_SPOUT     RGB(0xD6, 0xF1, 0xFF)
#define C_SPOUT_END RGB(0x1E, 0x4C, 0x7A)
#define C_SWELL     RGB(0x26, 0x4A, 0x75)

enum { DOT_NONE, DOT_BODY, DOT_SPOUT, DOT_SWELL };

typedef struct {
    double len;     /* body length in dots */
    double nose_x;  /* dot x of the nose */
    double spine_y; /* dot y of the spine at the nose */
    double bend;    /* how far the tail is lifted, in body lengths */
    double flipper; /* flipper angle, radians */
} pose;

static const uint8_t BRAILLE_BIT[4][2] = {{0x01, 0x08}, {0x02, 0x10}, {0x04, 0x20}, {0x40, 0x80}};

static double bayer(int x, int y) {
    static const uint8_t m[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    return (m[y & 3][x & 3] + 0.5) / 16.0;
}

static double hash01(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return (double)(x & 0xFFFFFF) / 16777216.0;
}

static double half_height(double x) {
    if (x < 0.30) {
        double k = (0.30 - x) / 0.30;
        return 0.15 * pow(fmax(0.0, 1.0 - k * k * k), 0.55); /* blunt, rounded head */
    }
    return 0.15 * (1.0 - 0.84 * smoothstep(0.30, 0.86, x));
}

static double spine(const pose *p, double x) {
    double k = fmax(0.0, (x - 0.42) / 0.58);
    return p->bend * k * k;
}

static double top_edge(double x) {
    return half_height(x) * 0.86;
}

/*
 * A tapered ellipse ("leaf") rooted at (rx, rv), pointing along `angle`:
 * `len` long, `wid` wide at the root, narrowing towards the tip.
 */
static bool in_leaf(double x, double v, double rx, double rv, double angle, double len,
                    double wid) {
    double ca = cos(angle), sa = sin(angle);
    double dx = x - rx, dv = v - rv;
    double along = dx * ca + dv * sa, across = -dx * sa + dv * ca;
    if (along < 0.0 || along > len) return false;
    double u = along / len;
    double half = wid * sqrt(u * (1.0 - u) * 4.0) * (1.15 - 0.55 * u);
    return fabs(across) <= half;
}

static bool in_body(const pose *p, double x, double v) {
    double dy = v - spine(p, x);
    if (x >= 0.0 && x <= 0.88) {
        double h = half_height(x);
        if (dy <= h * 0.86 && dy >= -h) return true;
    }
    /* flukes: two lobes splayed back from the tail stock, following its lift */
    const double jx = 0.84;
    double jv = spine(p, jx);
    double tilt = atan2(spine(p, jx + 0.01) - jv, 0.01);
    if (in_leaf(x, v, jx, jv, tilt + 0.66, 0.17, 0.056)) return true;
    if (in_leaf(x, v, jx, jv, tilt - 0.66, 0.17, 0.056)) return true;
    /* pectoral fin, sweeping down and back from the lower flank */
    double fx = 0.25, fv = spine(p, fx) - half_height(fx) * 0.62;
    if (in_leaf(x, v, fx, fv, p->flipper, 0.17, 0.035)) return true;
    return false;
}

/* Small carve-outs that give the face some character. */
static bool is_detail(const pose *p, double x, double v, double dot) {
    double eye_x = 0.13, eye_v = spine(p, eye_x) - 0.02;
    double ex = (x - eye_x) / dot, ev = (v - eye_v) / dot;
    if (ex * ex + ev * ev < 0.6) return true;
    if (x > 0.03 && x < 0.15) { /* the mouth line, a slight smile */
        double mouth = spine(p, x) - 0.035 - 0.22 * x + 0.9 * x * x;
        if (fabs(v - mouth) < 0.5 * dot) return true;
    }
    return false;
}

static double swell_y(double px, double t) {
    return 0.9 * sin(px * 0.19 - t * 1.6) + 0.5 * sin(px * 0.083 + t * 0.7);
}

/* Spout particles: a short fountain every few seconds. */
static void draw_spout(uint8_t *layer, double *age, int w, int h, const pose *p, double t) {
    const double period = 7.0, active = 2.2;
    double phase = fmod(t + 4.5, period);
    if (phase > active) return;
    double ox = p->nose_x - 0.20 * p->len;
    double oy = p->spine_y - (spine(p, 0.20) + top_edge(0.20)) * p->len;
    for (uint32_t i = 0; i < 72; i++) {
        double a = phase - hash01(i * 3 + 1) * 0.7;
        double life = 0.9 + 0.5 * hash01(i * 3 + 2);
        if (a < 0.0 || a > life) continue;
        double vx = (hash01(i * 3 + 3) - 0.5) * 0.28;
        double vy = 0.32 + 0.16 * hash01(i * 7 + 5);
        double g = 0.55;
        double fx = ox + vx * a * p->len;
        double fy = oy - (vy * a - 0.5 * g * a * a) * p->len;
        int px = (int)lround(fx), py = (int)lround(fy);
        if (px < 0 || py < 0 || px >= w || py >= h) continue;
        double fade = a / life;
        if (bayer(px, py) < fade * fade) continue; /* thin out as droplets age */
        size_t k = (size_t)py * (size_t)w + (size_t)px;
        if (layer[k] == DOT_NONE) {
            layer[k] = DOT_SPOUT;
            age[k] = fade;
        }
    }
}

void whale_draw(screen *s, int x0, int y0, int cols, int rows, double t, double alpha) {
    if (cols < 8 || rows < 3 || alpha <= 0.0) return;
    int w = cols * 2, h = rows * 4;
    size_t n = (size_t)w * (size_t)h;
    uint8_t *layer = xcalloc(n, 1);
    uint8_t *under = xcalloc(n, 1);
    double *age = xcalloc(n, sizeof(double));

    pose p;
    p.len = fmin(w * 0.80, h * 1.30);
    p.nose_x = (w + p.len) / 2.0 + 0.04 * p.len;
    p.spine_y = h * 0.60 + 0.012 * p.len * sin(t * 1.1);
    p.bend = 0.085 + 0.075 * sin(t * 1.25);
    p.flipper = -0.80 + 0.16 * sin(t * 1.25 + 0.8);
    double dot = 1.0 / p.len;
    double water = h * 0.60 + 0.07 * p.len;

    for (int py = 0; py < h; py++) {
        for (int px = 0; px < w; px++) {
            size_t k = (size_t)py * (size_t)w + (size_t)px;
            double x = (p.nose_x - px) / p.len;
            double v = (p.spine_y - py) / p.len;
            double sea = water + swell_y(px, t);
            if (in_body(&p, x, v)) {
                if (!is_detail(&p, x, v, dot)) {
                    layer[k] = DOT_BODY;
                    under[k] = py > sea;
                }
            } else if (py == (int)lround(sea)) {
                double edge = fabs(px - w / 2.0) / (w / 2.0); /* taper the swell's ends */
                if (bayer(px, py) > edge * edge * edge) layer[k] = DOT_SWELL;
            }
        }
    }
    draw_spout(layer, age, w, h, &p, t);

    double glint_at = fmod(t * 0.22, 1.6) - 0.3; /* a slow highlight running nose to tail */
    for (int cy = 0; cy < rows; cy++) {
        for (int cx = 0; cx < cols; cx++) {
            uint8_t bits = 0;
            int body = 0, submerged = 0, spout = 0, swell = 0;
            double spout_age = 0.0;
            for (int dy = 0; dy < 4; dy++) {
                for (int dx = 0; dx < 2; dx++) {
                    int px = cx * 2 + dx, py = cy * 4 + dy;
                    size_t k = (size_t)py * (size_t)w + (size_t)px;
                    if (!layer[k] || bayer(px, py) >= alpha) continue;
                    bits |= BRAILLE_BIT[dy][dx];
                    switch (layer[k]) {
                    case DOT_BODY:
                        body++;
                        submerged += under[k];
                        break;
                    case DOT_SPOUT:
                        spout++;
                        spout_age += age[k];
                        break;
                    default: swell++; break;
                    }
                }
            }
            if (!bits) continue;

            uint32_t color;
            if (body) {
                double x = (p.nose_x - (cx * 2 + 1)) / p.len;
                double v = (p.spine_y - (cy * 4 + 2)) / p.len;
                double hh = half_height(fmin(x, 0.86));
                double shade = clamp01((v - spine(&p, x) + hh) / (hh * 1.86 + 1e-9));
                color = color_mix(C_BELLY, C_BACK, smoothstep(0.15, 0.85, shade));
                double g = x - glint_at;
                color = color_mix(color, C_GLINT, 0.45 * exp(-g * g / 0.004) * shade);
                if (submerged * 2 > body) color = color_mix(color, C_DEEP, 0.75);
            } else if (spout) {
                color = color_mix(C_SPOUT, C_SPOUT_END, spout_age / spout);
            } else {
                UNUSED(swell);
                color = C_SWELL;
            }
            char enc[4];
            size_t len = utf8_encode(0x2800u + bits, enc);
            screen_put(s, x0 + cx, y0 + cy, str_make(enc, len), 1, STYLE_FG(color));
        }
    }
    free(layer);
    free(under);
    free(age);
}

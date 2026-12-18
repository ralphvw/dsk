#ifndef FATHOM_UI_ANIM_H
#define FATHOM_UI_ANIM_H

#include "core/common.h"

/* 24-bit colors as 0xRRGGBB. COLOR_DEFAULT means the terminal's own color. */
#define COLOR_DEFAULT 0xFF000000u
#define RGB(r, g, b)  (((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))
#define COLOR_R(c)    (((c) >> 16) & 0xFFu)
#define COLOR_G(c)    (((c) >> 8) & 0xFFu)
#define COLOR_B(c)    ((c) & 0xFFu)

double clamp01(double t);
double lerp(double a, double b, double t);
double smoothstep(double edge0, double edge1, double x);

double ease_out_cubic(double t);
double ease_in_out_cubic(double t);
double ease_out_expo(double t);

/* 0..1 progress of an animation that started at `start` and lasts `duration` ms. */
double anim_progress(uint64_t now, uint64_t start, uint64_t duration);

uint32_t color_mix(uint32_t a, uint32_t b, double t);

#endif

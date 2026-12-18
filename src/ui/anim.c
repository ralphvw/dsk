#include "ui/anim.h"

#include <math.h>

double clamp01(double t) {
    return t < 0.0 ? 0.0 : t > 1.0 ? 1.0 : t;
}

double lerp(double a, double b, double t) {
    return a + (b - a) * t;
}

double smoothstep(double edge0, double edge1, double x) {
    double t = clamp01((x - edge0) / (edge1 - edge0));
    return t * t * (3.0 - 2.0 * t);
}

double ease_out_cubic(double t) {
    double u = 1.0 - clamp01(t);
    return 1.0 - u * u * u;
}

double ease_in_out_cubic(double t) {
    t = clamp01(t);
    if (t < 0.5) return 4.0 * t * t * t;
    double u = -2.0 * t + 2.0;
    return 1.0 - u * u * u / 2.0;
}

double ease_out_expo(double t) {
    t = clamp01(t);
    return t >= 1.0 ? 1.0 : 1.0 - pow(2.0, -10.0 * t);
}

double anim_progress(uint64_t now, uint64_t start, uint64_t duration) {
    if (now <= start) return 0.0;
    if (!duration) return 1.0;
    return clamp01((double)(now - start) / (double)duration);
}

uint32_t color_mix(uint32_t a, uint32_t b, double t) {
    if (a == COLOR_DEFAULT || b == COLOR_DEFAULT) return t < 0.5 ? a : b;
    t = clamp01(t);
    double r = lerp(COLOR_R(a), COLOR_R(b), t);
    double g = lerp(COLOR_G(a), COLOR_G(b), t);
    double bl = lerp(COLOR_B(a), COLOR_B(b), t);
    return RGB((uint32_t)(r + 0.5), (uint32_t)(g + 0.5), (uint32_t)(bl + 0.5));
}

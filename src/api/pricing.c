#include "api/pricing.h"

#include <string.h>

/* Peak list prices from api-docs.deepseek.com, December 2026. Off-peak is half. */
static const struct {
    const char *prefix;
    ds_price peak;
} PRICES[] = {
    {"deepseek-v4-pro", {0.044, 1.32, 3.96}},
    {"deepseek-v4-flash", {0.006, 0.30, 1.20}}, /* retired id, billed as flash */
    {"deepseek-flash", {0.006, 0.30, 1.20}},
};

bool ds_is_peak(time_t when) {
    struct tm tm;
    gmtime_r(&when, &tm);
    if (tm.tm_wday == 0 || tm.tm_wday == 6) return false;
    return (tm.tm_hour >= 1 && tm.tm_hour < 4) || (tm.tm_hour >= 6 && tm.tm_hour < 10);
}

bool ds_price_for(const char *model, time_t when, ds_price *out) {
    for (size_t i = 0; i < ARRAY_LEN(PRICES); i++) {
        if (strncmp(model, PRICES[i].prefix, strlen(PRICES[i].prefix)) == 0) {
            double k = ds_is_peak(when) ? 1.0 : 0.5;
            *out = (ds_price){PRICES[i].peak.cache_hit * k, PRICES[i].peak.cache_miss * k,
                              PRICES[i].peak.output * k};
            return true;
        }
    }
    return false;
}

double ds_cost(const char *model, const ds_usage *u, time_t when) {
    ds_price p;
    if (!ds_price_for(model, when, &p)) return -1.0;
    long miss = u->cache_miss;
    if (!u->cache_hit && !miss) miss = u->prompt; /* older responses lack the split */
    return ((double)u->cache_hit * p.cache_hit + (double)miss * p.cache_miss +
            (double)u->completion * p.output) /
           1e6;
}

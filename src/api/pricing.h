#ifndef DSK_API_PRICING_H
#define DSK_API_PRICING_H

#include "api/types.h"

#include <time.h>

/* USD per million tokens. */
typedef struct {
    double cache_hit, cache_miss, output;
} ds_price;

/* Peak hours: 01:00-04:00 and 06:00-10:00 UTC, Monday to Friday. */
bool ds_is_peak(time_t when);
bool ds_price_for(const char *model, time_t when, ds_price *out);
/* Cost of one response in USD, or a negative number for an unknown model. */
double ds_cost(const char *model, const ds_usage *u, time_t when);

#endif

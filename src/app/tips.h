#ifndef DSK_APP_TIPS_H
#define DSK_APP_TIPS_H

#include "app/config.h"

#define TIP_MAX 160 /* room for the longest formatted tip, with its NUL */

/* The configurable keys a tip's text mentions. */
enum {
    TIP_KEY_NEW = 1u << 0,
    TIP_KEY_NEXT = 1u << 1,
    TIP_KEY_PREV = 1u << 2,
    TIP_KEY_PICK = 1u << 3,
};

/* How many tips there are. */
size_t tips_count(void);
/* Write tip `index` into `out`, with keys as `cfg` binds them (in the order new, next,
   prev, pick). False when the tip needs an unbound key or doesn't fit. */
bool tip_format(size_t index, const dsk_config *cfg, char *out, size_t size);
/* A random tip that applies to `cfg`, avoiding `last` when there's another. `state`
   advances on every call. -1 when no tip applies. */
long tip_pick(const dsk_config *cfg, uint32_t *state, long last);

#endif

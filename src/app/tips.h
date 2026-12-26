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

/* What the user has done already, so tips about it can be skipped. */
enum {
    TIP_USED_NEW = 1u << 0,     /* opened a new session */
    TIP_USED_SWITCH = 1u << 1,  /* switched or picked sessions */
    TIP_USED_AUTO = 1u << 2,    /* turned auto mode on */
    TIP_USED_SUGGEST = 1u << 3, /* accepted a suggested prompt */
    TIP_USED_COPY = 1u << 4,    /* copied a reply */
    TIP_USED_SLASH = 1u << 5,   /* ran a slash command */
};

/* How many tips there are. */
size_t tips_count(void);
/* Write tip `index` into `out`, with keys as `cfg` binds them (in the order new, next,
   prev, pick). False when the tip is about something in `used`, needs an unbound key
   or doesn't fit. */
bool tip_format(size_t index, const dsk_config *cfg, unsigned used, char *out, size_t size);
/* A random tip that applies to `cfg` and `used`, avoiding `last` when there's another.
   `state` advances on every call. -1 when no tip applies. */
long tip_pick(const dsk_config *cfg, unsigned used, uint32_t *state, long last);

#endif

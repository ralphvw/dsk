#ifndef DSK_CORE_STR_H
#define DSK_CORE_STR_H

#include "core/common.h"

#include <string.h>

/* A non-owning, length-delimited view of bytes. Not NUL-terminated. */
typedef struct {
    const char *p;
    size_t n;
} str;

#define S(lit) ((str){(lit), sizeof(lit) - 1})

static inline str str_from(const char *cstr) {
    return (str){cstr, cstr ? strlen(cstr) : 0};
}

static inline str str_make(const char *p, size_t n) {
    return (str){p, n};
}

static inline bool str_eq(str a, str b) {
    return a.n == b.n && (a.n == 0 || memcmp(a.p, b.p, a.n) == 0);
}

static inline str str_sub(str s, size_t from, size_t to) {
    if (to > s.n) to = s.n;
    if (from > to) from = to;
    return (str){s.p + from, to - from};
}

static inline bool str_starts_with(str s, str prefix) {
    return s.n >= prefix.n && memcmp(s.p, prefix.p, prefix.n) == 0;
}

/* Whether `s` starts with `prefix` at byte offset `at`. */
static inline bool str_starts_at(str s, size_t at, str prefix) {
    return at <= s.n && str_starts_with(str_sub(s, at, s.n), prefix);
}

/* First occurrence of `needle` in `hay`, or NULL. An empty needle never matches. */
static inline const char *str_find(str hay, str needle) {
    if (!needle.n || needle.n > hay.n) return NULL;
    const char *end = hay.p + hay.n - needle.n;
    for (const char *p = hay.p; p <= end; p++) {
        p = memchr(p, needle.p[0], (size_t)(end - p) + 1);
        if (!p) return NULL;
        if (!memcmp(p, needle.p, needle.n)) return p;
    }
    return NULL;
}

#endif

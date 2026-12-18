#ifndef FATHOM_CORE_STR_H
#define FATHOM_CORE_STR_H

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

#endif

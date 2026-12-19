#ifndef DSK_CORE_COMMON_H
#define DSK_CORE_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#define CLAMP(x, lo, hi) MIN(MAX((x), (lo)), (hi))
#define UNUSED(x)        ((void)(x))

#if defined(__GNUC__) || defined(__clang__)
#define DSK_PRINTF(fmt, args) __attribute__((format(printf, fmt, args)))
#define DSK_MAYBE_UNUSED      __attribute__((unused))
#else
#define DSK_PRINTF(fmt, args)
#define DSK_MAYBE_UNUSED
#endif

/* Grow a dynamic array so it holds at least `need` elements. */
#define ARRAY_GROW(ptr, cap, need)                                                                 \
    do {                                                                                           \
        if ((need) > (cap)) {                                                                      \
            size_t cap_ = (cap) ? (cap) * 2 : 8;                                                   \
            while (cap_ < (need))                                                                  \
                cap_ *= 2;                                                                         \
            (ptr) = xrealloc((ptr), cap_ * sizeof(*(ptr)));                                        \
            (cap) = cap_;                                                                          \
        }                                                                                          \
    } while (0)

void *xmalloc(size_t size);
void *xcalloc(size_t count, size_t size);
void *xrealloc(void *ptr, size_t size);
char *xstrndup(const char *s, size_t n);

/* Called by die() before printing, so the terminal can be restored first. */
void set_die_hook(void (*hook)(void));
_Noreturn void die(const char *fmt, ...) DSK_PRINTF(1, 2);

#endif

#ifndef FATHOM_CORE_BUF_H
#define FATHOM_CORE_BUF_H

#include "core/common.h"
#include "core/str.h"

/* Growable byte buffer. `data` is always NUL-terminated once allocated. */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} buf;

void buf_free(buf *b);
void buf_clear(buf *b);
void buf_reserve(buf *b, size_t extra);
void buf_append(buf *b, const void *p, size_t n);
void buf_puts(buf *b, const char *s);
void buf_putc(buf *b, char c);
void buf_printf(buf *b, const char *fmt, ...) FATHOM_PRINTF(2, 3);
void buf_insert(buf *b, size_t at, const void *p, size_t n);
void buf_remove(buf *b, size_t at, size_t n);

static inline str buf_str(const buf *b) {
    return (str){b->data ? b->data : "", b->len};
}
static inline void buf_append_str(buf *b, str s) {
    buf_append(b, s.p, s.n);
}

#endif

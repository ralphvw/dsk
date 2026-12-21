#ifndef DSK_CORE_UTF8_H
#define DSK_CORE_UTF8_H

#include "core/buf.h"
#include "core/str.h"

#define UTF8_REPLACEMENT 0xFFFDu

/* Decode one code point from n > 0 bytes. Invalid input yields U+FFFD and consumes 1 byte. */
size_t utf8_decode(const char *s, size_t n, uint32_t *cp);
/* Encode a code point; returns the byte count (1-4). */
size_t utf8_encode(uint32_t cp, char out[4]);

/*
 * Length in bytes of the grapheme cluster starting at byte `i`, and its display
 * width in terminal columns (0, 1 or 2). Returns 0 at the end of the string.
 */
size_t utf8_grapheme(str s, size_t i, int *width);
/* Start of the grapheme cluster that ends at byte `i`. */
size_t utf8_prev_grapheme(str s, size_t i);
/* Display width of a whole string, in columns. */
int utf8_width(str s);
/* Append `s` with every invalid byte sequence replaced by U+FFFD. */
void utf8_sanitize(str s, buf *out);
/* True if `s` is entirely valid UTF-8. */
bool utf8_valid(str s);
/* C0 controls other than \n and \t, DEL, and C1 controls: never safe to print. */
bool utf8_is_control(uint32_t cp);
/* True if `s` has invalid UTF-8 or any control character. */
bool utf8_has_control(str s);
/* Append `s`, replacing invalid bytes and control characters with U+FFFD. */
void utf8_sanitize_terminal(str s, buf *out);

#endif

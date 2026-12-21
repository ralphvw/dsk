#include "core/utf8.h"

#include "utf8proc.h"

size_t utf8_decode(const char *s, size_t n, uint32_t *cp) {
    utf8proc_int32_t c;
    utf8proc_ssize_t k = utf8proc_iterate((const utf8proc_uint8_t *)s, (utf8proc_ssize_t)n, &c);
    if (k <= 0) {
        *cp = UTF8_REPLACEMENT;
        return 1;
    }
    *cp = (uint32_t)c;
    return (size_t)k;
}

size_t utf8_encode(uint32_t cp, char out[4]) {
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = UTF8_REPLACEMENT;
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

static int cp_width(uint32_t cp) {
    if (cp >= 0x1F1E6 && cp <= 0x1F1FF) return 2; /* regional indicators render wide */
    int w = utf8proc_charwidth((utf8proc_int32_t)cp);
    return w < 0 ? 0 : (w > 2 ? 2 : w);
}

size_t utf8_grapheme(str s, size_t i, int *width) {
    if (i >= s.n) {
        if (width) *width = 0;
        return 0;
    }
    uint32_t prev;
    size_t j = i + utf8_decode(s.p + i, s.n - i, &prev);
    int w = cp_width(prev);
    bool emoji_presentation = false;
    utf8proc_int32_t state = 0;
    while (j < s.n) {
        uint32_t next;
        size_t k = utf8_decode(s.p + j, s.n - j, &next);
        if (utf8proc_grapheme_break_stateful((utf8proc_int32_t)prev, (utf8proc_int32_t)next,
                                             &state))
            break;
        if (next == 0xFE0F) emoji_presentation = true;
        int nw = cp_width(next);
        if (nw > w) w = nw;
        prev = next;
        j += k;
    }
    if (emoji_presentation && w == 1) w = 2;
    if (width) *width = w;
    return j - i;
}

size_t utf8_prev_grapheme(str s, size_t i) {
    if (i > s.n) i = s.n;
    size_t pos = 0, last = 0;
    while (pos < i) {
        last = pos;
        pos += utf8_grapheme(s, pos, NULL);
    }
    return last;
}

int utf8_width(str s) {
    int total = 0, w;
    for (size_t i = 0; i < s.n;) {
        i += utf8_grapheme(s, i, &w);
        total += w;
    }
    return total;
}

bool utf8_valid(str s) {
    for (size_t i = 0; i < s.n;) {
        if ((unsigned char)s.p[i] < 0x80) {
            i++;
            continue;
        }
        utf8proc_int32_t c;
        utf8proc_ssize_t k =
            utf8proc_iterate((const utf8proc_uint8_t *)s.p + i, (utf8proc_ssize_t)(s.n - i), &c);
        if (k <= 0) return false;
        i += (size_t)k;
    }
    return true;
}

void utf8_sanitize(str s, buf *out) {
    buf_reserve(out, s.n);
    size_t run = 0; /* start of the current stretch of valid bytes */
    for (size_t i = 0; i < s.n;) {
        if ((unsigned char)s.p[i] < 0x80) {
            i++;
            continue;
        }
        utf8proc_int32_t c;
        utf8proc_ssize_t k =
            utf8proc_iterate((const utf8proc_uint8_t *)s.p + i, (utf8proc_ssize_t)(s.n - i), &c);
        if (k > 0) {
            i += (size_t)k;
            continue;
        }
        buf_append(out, s.p + run, i - run);
        buf_puts(out, "\xEF\xBF\xBD");
        run = ++i;
    }
    buf_append(out, s.p + run, s.n - run);
}

bool utf8_is_control(uint32_t cp) {
    return (cp < 0x20 && cp != '\n' && cp != '\t') || cp == 0x7f || (cp >= 0x80 && cp <= 0x9f);
}

/* Invalid bytes decode as U+FFFD with length 1; a valid U+FFFD is 3 bytes. */
static bool invalid_byte(uint32_t cp, size_t k) {
    return cp == UTF8_REPLACEMENT && k == 1;
}

bool utf8_has_control(str s) {
    for (size_t i = 0; i < s.n;) {
        uint32_t cp;
        size_t k = utf8_decode(s.p + i, s.n - i, &cp);
        if (invalid_byte(cp, k) || utf8_is_control(cp)) return true;
        i += k;
    }
    return false;
}

void utf8_sanitize_terminal(str s, buf *out) {
    for (size_t i = 0; i < s.n;) {
        uint32_t cp;
        size_t k = utf8_decode(s.p + i, s.n - i, &cp);
        if (invalid_byte(cp, k) || utf8_is_control(cp))
            buf_puts(out, "\xEF\xBF\xBD");
        else
            buf_append(out, s.p + i, k);
        i += k;
    }
}

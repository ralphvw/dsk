#include "ui/text.h"

#include "core/utf8.h"

#define NO_BREAK ((size_t)-1)

static void emit(str s, size_t from, size_t to, text_line_fn fn, void *ud) {
    while (to > from && s.p[to - 1] == ' ')
        to--;
    fn(str_sub(s, from, to), ud);
}

void text_wrap(str s, int width, text_line_fn fn, void *ud) {
    if (width < 1) width = 1;
    /* the last break opportunity: the line ends at brk_end, the next starts at brk */
    size_t start = 0, brk = NO_BREAK, brk_end = 0, i = 0;
    int col = 0;
    bool vanished = false; /* spaces dropped at the edge: whatever follows starts a line */
    while (i < s.n) {
        if (s.p[i] == '\n') {
            emit(s, start, vanished ? brk_end : i, fn, ud);
            start = ++i;
            col = 0;
            brk = NO_BREAK;
            vanished = false;
            continue;
        }
        int w;
        size_t k = utf8_grapheme(s, i, &w);
        if (col > 0 && (col + w > width || vanished) && s.p[i] != ' ') {
            if (brk != NO_BREAK && brk > start) {
                emit(s, start, brk_end, fn, ud);
                start = brk;
                col = utf8_width(str_sub(s, start, i));
            } else {
                emit(s, start, i, fn, ud);
                start = i;
                col = 0;
            }
            brk = NO_BREAK;
            vanished = false;
            continue;
        }
        if (s.p[i] == ' ') {
            if (brk != i) brk_end = i; /* first space of a run */
            brk = i + k;
            if (col >= width) { /* spaces past the edge vanish into the break */
                vanished = true;
                i += k;
                continue;
            }
        }
        col += w;
        i += k;
    }
    emit(s, start, vanished ? brk_end : s.n, fn, ud);
}

void text_dedent(buf *b) {
    int common = -1;
    for (size_t i = 0; i < b->len;) {
        size_t end = i;
        while (end < b->len && b->data[end] != '\n')
            end++;
        size_t k = i;
        while (k < end && b->data[k] == ' ')
            k++;
        if (k < end && (common < 0 || (int)(k - i) < common)) common = (int)(k - i);
        i = end + 1;
    }
    buf out = {0};
    for (size_t i = 0; i < b->len;) {
        size_t end = i;
        while (end < b->len && b->data[end] != '\n')
            end++;
        size_t skip = MIN((size_t)MAX(common, 0), end - i);
        for (size_t k = 0; k < skip && b->data[i] == ' '; k++)
            i++;
        buf_append(&out, b->data + i, end - i);
        if (end < b->len) buf_putc(&out, '\n');
        i = end + 1;
    }
    while (out.len && out.data[out.len - 1] == '\n')
        out.len--;
    buf_clear(b);
    buf_append(b, out.data ? out.data : "", out.len);
    buf_free(&out);
}

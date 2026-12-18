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
    size_t start = 0, brk = NO_BREAK, i = 0;
    int col = 0;
    while (i < s.n) {
        if (s.p[i] == '\n') {
            emit(s, start, i, fn, ud);
            start = ++i;
            col = 0;
            brk = NO_BREAK;
            continue;
        }
        int w;
        size_t k = utf8_grapheme(s, i, &w);
        if (col > 0 && col + w > width && s.p[i] != ' ') {
            if (brk != NO_BREAK && brk > start) {
                emit(s, start, brk, fn, ud);
                start = brk;
                col = utf8_width(str_sub(s, start, i));
            } else {
                emit(s, start, i, fn, ud);
                start = i;
                col = 0;
            }
            brk = NO_BREAK;
            continue;
        }
        if (s.p[i] == ' ') {
            brk = i + k;
            if (col >= width) { /* spaces past the edge vanish into the break */
                i += k;
                continue;
            }
        }
        col += w;
        i += k;
    }
    emit(s, start, s.n, fn, ud);
}

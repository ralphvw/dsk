#include "render/rich.h"

#include "core/utf8.h"

#include <stdlib.h>
#include <string.h>

void rdoc_free(rdoc *d) {
    buf_free(&d->text);
    free(d->spans);
    free(d->lines);
    memset(d, 0, sizeof(*d));
}

void rdoc_clear(rdoc *d) {
    buf_clear(&d->text);
    d->nspans = 0;
    d->nlines = 0;
}

void rdoc_newline(rdoc *d) {
    ARRAY_GROW(d->lines, d->caplines, d->nlines + 1);
    d->lines[d->nlines++] = (rline){(uint32_t)d->nspans, 0};
}

static bool same_style(style a, style b) {
    return a.fg == b.fg && a.bg == b.bg && a.attr == b.attr;
}

void rdoc_add(rdoc *d, str text, style st) {
    if (!d->nlines) rdoc_newline(d);
    if (!text.n) return;
    rline *line = &d->lines[d->nlines - 1];
    uint32_t off = (uint32_t)d->text.len;
    buf_append_str(&d->text, text);
    if (line->count) {
        rspan *last = &d->spans[d->nspans - 1];
        if (same_style(last->st, st) && last->off + last->len == off) {
            last->len += (uint32_t)text.n; /* merge runs of the same style */
            return;
        }
    }
    ARRAY_GROW(d->spans, d->capspans, d->nspans + 1);
    d->spans[d->nspans++] = (rspan){off, (uint32_t)text.n, st};
    line->count++;
}

str rdoc_span_text(const rdoc *d, const rspan *s) {
    return str_make(d->text.data + s->off, s->len);
}

int rdoc_line_width(const rdoc *d, size_t line) {
    const rline *l = &d->lines[line];
    int w = 0;
    for (uint32_t i = 0; i < l->count; i++)
        w += utf8_width(rdoc_span_text(d, &d->spans[l->first + i]));
    return w;
}

void rdoc_line_text(const rdoc *d, size_t line, buf *out) {
    buf_clear(out);
    const rline *l = &d->lines[line];
    for (uint32_t i = 0; i < l->count; i++)
        buf_append_str(out, rdoc_span_text(d, &d->spans[l->first + i]));
}

int rdoc_draw_line(const rdoc *d, size_t line, screen *s, int x, int y, int max_x) {
    const rline *l = &d->lines[line];
    for (uint32_t i = 0; i < l->count && x < max_x; i++) {
        const rspan *sp = &d->spans[l->first + i];
        x = screen_text(s, x, y, rdoc_span_text(d, sp), sp->st, max_x);
    }
    return x;
}

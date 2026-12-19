#include "render/rich.h"

#include "core/utf8.h"

#include <stdlib.h>
#include <string.h>

void rdoc_free(rdoc *d) {
    buf_free(&d->text);
    rspan_vec_free(&d->spans);
    rline_vec_free(&d->lines);
    memset(d, 0, sizeof(*d));
}

void rdoc_clear(rdoc *d) {
    buf_clear(&d->text);
    d->spans.n = 0;
    d->lines.n = 0;
}

void rdoc_newline(rdoc *d) {
    rline_vec_push(&d->lines, (rline){(uint32_t)d->spans.n, 0});
}

static bool same_style(style a, style b) {
    return a.fg == b.fg && a.bg == b.bg && a.attr == b.attr;
}

void rdoc_add(rdoc *d, str text, style st) {
    if (!d->lines.n) rdoc_newline(d);
    if (!text.n) return;
    rline *line = &d->lines.items[d->lines.n - 1];
    uint32_t off = (uint32_t)d->text.len;
    buf_append_str(&d->text, text);
    if (line->count) {
        rspan *last = &d->spans.items[d->spans.n - 1];
        if (same_style(last->st, st) && last->off + last->len == off) {
            last->len += (uint32_t)text.n; /* merge runs of the same style */
            return;
        }
    }
    rspan_vec_push(&d->spans, (rspan){off, (uint32_t)text.n, st});
    line->count++;
}

str rdoc_span_text(const rdoc *d, const rspan *s) {
    return str_make(d->text.data + s->off, s->len);
}

int rdoc_line_width(const rdoc *d, size_t line) {
    const rline *l = &d->lines.items[line];
    int w = 0;
    for (uint32_t i = 0; i < l->count; i++)
        w += utf8_width(rdoc_span_text(d, &d->spans.items[l->first + i]));
    return w;
}

void rdoc_line_text(const rdoc *d, size_t line, buf *out) {
    buf_clear(out);
    const rline *l = &d->lines.items[line];
    for (uint32_t i = 0; i < l->count; i++)
        buf_append_str(out, rdoc_span_text(d, &d->spans.items[l->first + i]));
}

int rdoc_draw_line(const rdoc *d, size_t line, screen *s, int x, int y, int max_x) {
    const rline *l = &d->lines.items[line];
    for (uint32_t i = 0; i < l->count && x < max_x; i++) {
        const rspan *sp = &d->spans.items[l->first + i];
        x = screen_text(s, x, y, rdoc_span_text(d, sp), sp->st, max_x);
    }
    return x;
}

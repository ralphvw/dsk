#include "render/markdown.h"

#include "core/utf8.h"
#include "md4c.h"
#include "render/highlight.h"
#include "render/math.h"
#include "ui/text.h"
#include "ui/theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- palette ---------------------------------------------------------------
 * Text in the theme's greys, one blue accent, and Xcode's dark palette for
 * code, so it all reads like it belongs to the same system. */

#define MD_CODE_INLINE THEME_ACCENT_HI
#define MD_LINK        THEME_ACCENT
#define MD_MATH        RGB(0xBF, 0xD9, 0xFF)
#define MD_GUTTER      THEME_HAIRLINE
/* bars and labels are decoration: they show, but aren't copied */
#define DECOR(c) ((style){(c), COLOR_DEFAULT, ATTR_NOCOPY})

static const uint32_t HL_COLORS[HL_COUNT] = {
    [HL_PLAIN] = RGB(0xDF, 0xDF, 0xE0),
    [HL_KEYWORD] = RGB(0xFC, 0x5F, 0xA3),
    [HL_TYPE] = RGB(0x5D, 0xD8, 0xFF),
    [HL_STRING] = RGB(0xFC, 0x6A, 0x5D),
    [HL_NUMBER] = RGB(0xD0, 0xBF, 0x69),
    [HL_COMMENT] = RGB(0x6C, 0x79, 0x86),
    [HL_PREPROC] = RGB(0xFD, 0x8F, 0x3F),
    [HL_ADDED] = RGB(0x30, 0xD1, 0x58),
    [HL_REMOVED] = RGB(0xFF, 0x45, 0x3A),
    [HL_META] = THEME_ACCENT_HI,
    [HL_HEADER] = THEME_TEXT,
    [HL_PROMPT] = THEME_TERTIARY,
    [HL_OUTPUT] = THEME_SECONDARY,
};

/* ---- state ----------------------------------------------------------------- */

typedef enum { C_QUOTE, C_CALLOUT, C_LIST, C_ITEM } container_kind;

typedef struct {
    container_kind kind;
    bool ordered, tight;
    unsigned next;    /* list: next item number */
    int marker_width; /* item: columns taken by its marker */
    char marker[24];  /* item: "•", "3.", "✓" ... drawn on its first line only */
    style marker_st;
    bool marker_pending;
    uint32_t color; /* quote and callout bar */
} container;

typedef enum { LEAF_NONE, LEAF_PARA, LEAF_HEADING, LEAF_CODE, LEAF_CELL } leaf_kind;

/* Inline text collected for one leaf block, with styles by byte range. */
typedef struct {
    buf text;
    rspan *spans;
    size_t nspans, cap;
} runs;

typedef struct {
    runs content;
    MD_ALIGN align;
    bool header;
} tcell;

typedef struct {
    tcell *cells;
    size_t ncells, cap;
    unsigned cols;
    size_t row_start; /* first cell of the row being read */
} table;

typedef struct {
    rdoc *out;
    int width;
    container stack[32];
    int depth;
    int list_depth;
    int overflow; /* containers nested past the stack, ignored */

    leaf_kind leaf;
    bool implicit; /* a tight list item's text, with no paragraph around it */
    unsigned heading;
    runs inl;
    buf code;
    char lang[32];
    table tbl;
    bool in_table;

    int em, strong, code_span, link, del, math, img;
    bool need_gap;
    bool no_label; /* md_render_code: the block without its language line */
} md;

/* ---- runs ------------------------------------------------------------------ */

static void runs_add(runs *r, str text, style st) {
    if (!text.n) return;
    uint32_t off = (uint32_t)r->text.len;
    buf_append_str(&r->text, text);
    if (r->nspans) {
        rspan *last = &r->spans[r->nspans - 1];
        if (last->st.fg == st.fg && last->st.bg == st.bg && last->st.attr == st.attr) {
            last->len += (uint32_t)text.n;
            return;
        }
    }
    ARRAY_GROW(r->spans, r->cap, r->nspans + 1);
    r->spans[r->nspans++] = (rspan){off, (uint32_t)text.n, st};
}

/*
 * Move style boundaries onto grapheme boundaries: a cluster split across two
 * spans would be measured, and drawn, as two. Each cluster takes the style of
 * its first byte.
 */
static void runs_snap(runs *r) {
    str t = buf_str(&r->text);
    rspan *out = NULL;
    size_t n = 0, cap = 0, si = 0;
    for (size_t a = 0; a < t.n;) {
        int w;
        size_t k = utf8_grapheme(t, a, &w);
        while (si + 1 < r->nspans && r->spans[si].off + r->spans[si].len <= a)
            si++;
        style st = r->spans[si].st;
        if (n && out[n - 1].st.fg == st.fg && out[n - 1].st.bg == st.bg &&
            out[n - 1].st.attr == st.attr) {
            out[n - 1].len += (uint32_t)k;
        } else {
            ARRAY_GROW(out, cap, n + 1);
            out[n++] = (rspan){(uint32_t)a, (uint32_t)k, st};
        }
        a += k;
    }
    free(r->spans);
    r->spans = out;
    r->nspans = n;
    r->cap = cap;
}

static void runs_clear(runs *r) {
    buf_clear(&r->text);
    r->nspans = 0;
}

static void runs_free(runs *r) {
    buf_free(&r->text);
    free(r->spans);
    memset(r, 0, sizeof(*r));
}

/* Copy the styled bytes [lo, hi) of `r` onto the current output line. */
static void emit_slice(rdoc *out, const runs *r, size_t lo, size_t hi) {
    for (size_t i = 0; i < r->nspans; i++) {
        size_t a = MAX(lo, r->spans[i].off), b = MIN(hi, (size_t)r->spans[i].off + r->spans[i].len);
        if (a < b) rdoc_add(out, str_make(r->text.data + a, b - a), r->spans[i].st);
    }
}

/* Add text cut to at most `max` columns, on a grapheme boundary. */
static void add_clipped(rdoc *out, str text, style st, int max) {
    size_t i = 0;
    int col = 0, w;
    while (i < text.n) {
        size_t k = utf8_grapheme(text, i, &w);
        if (col + w > max) break;
        col += w;
        i += k;
    }
    rdoc_add(out, str_sub(text, 0, i), st);
}

static str rdoc_span_text_raw(const char *base, rspan sp) {
    return str_make(base + sp.off, sp.len);
}

static void pad(rdoc *out, int n) {
    for (int i = 0; i < n; i++)
        rdoc_add(out, S(" "), STYLE_DEFAULT);
}

/* ---- prefixes: the margins that containers draw ---------------------------- */

/*
 * Margins may take at most this much of a line, so content always keeps
 * MIN_CONTENT columns: room for a wide glyph next to a code gutter. When
 * nesting runs deeper than that, the innermost margins are left out.
 */
#define MIN_CONTENT 4

static int margin_budget(const md *m) {
    return m->width - MIN_CONTENT;
}

static int container_width(const container *c) {
    if (c->kind == C_QUOTE || c->kind == C_CALLOUT) return 2;
    if (c->kind == C_ITEM) return c->marker_width;
    return 0;
}

static int prefix_width(const md *m) {
    int w = 0;
    for (int i = 0; i < m->depth; i++) {
        int cw = container_width(&m->stack[i]);
        if (w + cw > margin_budget(m)) break;
        w += cw;
    }
    return w;
}

static int content_width(const md *m) {
    return m->width - prefix_width(m);
}

/* Start an output line with every container's margin. `first` consumes item markers. */
static void begin_line(md *m, bool first) {
    rdoc_newline(m->out);
    int used = 0;
    for (int i = 0; i < m->depth; i++) {
        container *c = &m->stack[i];
        int cw = container_width(c);
        if (used + cw > margin_budget(m)) break;
        used += cw;
        if (c->kind == C_QUOTE || c->kind == C_CALLOUT) {
            rdoc_add(m->out, S("│ "), DECOR(c->color));
        } else if (c->kind == C_ITEM) {
            int w = 0;
            if (first && c->marker_pending) {
                w = utf8_width(str_from(c->marker));
                rdoc_add(m->out, str_from(c->marker), c->marker_st);
                c->marker_pending = false;
            }
            for (int k = w; k < c->marker_width; k++)
                rdoc_add(m->out, S(" "), STYLE_DEFAULT);
        }
    }
}

static void blank_line(md *m) {
    rdoc_newline(m->out);
    int used = 0;
    for (int i = 0; i < m->depth; i++) {
        const container *c = &m->stack[i];
        int cw = container_width(c);
        if (used + cw > margin_budget(m)) break;
        used += cw;
        if (c->kind == C_QUOTE || c->kind == C_CALLOUT) rdoc_add(m->out, S("│"), DECOR(c->color));
        if (c->kind == C_ITEM) /* keep a bar further in aligned with the lines around it */
            for (int k = 0; k < c->marker_width && i + 1 < m->depth; k++)
                rdoc_add(m->out, S(" "), STYLE_DEFAULT);
    }
}

static void gap(md *m) {
    if (m->need_gap && m->out->nlines) blank_line(m);
    m->need_gap = false;
}

/* After a block: separate it from the next one, except between tight list items. */
static void block_done(md *m) {
    bool tight = false;
    for (int i = m->depth - 1; i >= 0; i--) {
        if (m->stack[i].kind == C_LIST) {
            tight = m->stack[i].tight;
            break;
        }
    }
    m->need_gap = !tight;
}

/* ---- styles ---------------------------------------------------------------- */

static bool in_quote(const md *m) {
    for (int i = 0; i < m->depth; i++)
        if (m->stack[i].kind == C_QUOTE) return true;
    return false;
}

static style text_style(const md *m) {
    style st = STYLE_FG(THEME_TEXT);
    if (m->leaf == LEAF_HEADING) {
        st.attr |= ATTR_BOLD;
        if (m->heading >= 3) st.fg = THEME_SECONDARY;
    }
    if (in_quote(m)) {
        st.fg = THEME_SECONDARY;
        st.attr |= ATTR_ITALIC;
    }
    if (m->leaf == LEAF_CELL && m->tbl.ncells > m->tbl.row_start &&
        m->tbl.cells[m->tbl.ncells - 1].header)
        st.attr |= ATTR_BOLD;
    if (m->strong) st.attr |= ATTR_BOLD;
    if (m->em) st.attr |= ATTR_ITALIC;
    if (m->del) {
        st.attr |= ATTR_STRIKE;
        st.fg = THEME_TERTIARY;
    }
    if (m->code_span) st.fg = MD_CODE_INLINE;
    if (m->math) {
        st.fg = MD_MATH;
        st.attr |= ATTR_ITALIC;
    }
    if (m->link) {
        st.fg = MD_LINK;
        st.attr |= ATTR_UNDERLINE;
    }
    if (m->img) {
        st.fg = THEME_TERTIARY;
        st.attr |= ATTR_ITALIC;
    }
    return st;
}

/* ---- leaves ---------------------------------------------------------------- */

typedef struct {
    md *m;
    bool first;
} wrap_state;

static void emit_wrapped_line(str line, void *ud) {
    wrap_state *w = ud;
    md *m = w->m;
    begin_line(m, w->first);
    w->first = false;
    size_t lo = (size_t)(line.p - m->inl.text.data);
    emit_slice(m->out, &m->inl, lo, lo + line.n);
}

static void flush_text_leaf(md *m) {
    gap(m);
    runs_snap(&m->inl);
    str text = buf_str(&m->inl.text);
    /* a heading or paragraph that is only whitespace still takes a line */
    wrap_state w = {m, true};
    text_wrap(text, content_width(m), emit_wrapped_line, &w);
    runs_clear(&m->inl);
}

/*
 * Fold a code line that doesn't fit; lines that do are never touched. The fold
 * goes at the last space in the back two-thirds of the row if there is one,
 * else at the edge. Continuations hang under the line's indentation (past a
 * diff's +/- marker) plus two, so they don't read as lines of their own.
 */
static void emit_code_line(md *m, const runs *r, size_t lo, size_t hi, int width, bool diff) {
    str s = str_make(r->text.data, hi);
    size_t ind = lo + (diff && lo < hi && strchr("+- ", s.p[lo]) ? 1 : 0);
    while (ind < hi && s.p[ind] == ' ')
        ind++;
    /* at most half the row, and never so much that a wide glyph can't fit after it */
    int hang = MIN(MIN((int)(ind - lo) + 2, width / 2), width - 2);

    size_t start = lo;
    bool first = true;
    do {
        int room = first ? width : width - hang;
        size_t i = start, cut = hi, space = 0;
        int col = 0, w;
        while (i < hi) {
            size_t k = utf8_grapheme(s, i, &w);
            if (col + w > room && col > 0) {
                cut = i;
                break;
            }
            if (s.p[i] == ' ' && col >= room / 3) space = i;
            col += w;
            i += k;
        }
        size_t next = cut;
        if (cut < hi && space > start) { /* fold at the space and drop it */
            cut = space;
            next = space + 1;
        }
        begin_line(m, false);
        rdoc_add(m->out, S("│ "), DECOR(MD_GUTTER));
        if (!first) pad(m->out, hang);
        emit_slice(m->out, r, start, cut);
        start = next;
        first = false;
    } while (start < hi);
}

static void flush_code(md *m) {
    gap(m);
    /* tabs become four spaces so columns line up */
    buf code = {0};
    for (size_t i = 0; i < m->code.len; i++) {
        if (m->code.data[i] == '\t')
            buf_puts(&code, "    ");
        else
            buf_putc(&code, m->code.data[i]);
    }
    while (code.len && code.data[code.len - 1] == '\n')
        code.len--;
    str lang = str_from(m->lang);

    hl_run *hl;
    size_t nhl = highlight(lang, buf_str(&code), &hl);
    runs r = {0};
    for (size_t i = 0; i < nhl; i++) {
        style st = STYLE_FG(HL_COLORS[hl[i].kind]);
        if (hl[i].kind == HL_COMMENT) st.attr |= ATTR_ITALIC;
        if (hl[i].kind == HL_HEADER) st.attr |= ATTR_BOLD;
        runs_add(&r, str_make(code.data + hl[i].off, hl[i].len), st);
    }
    /* folded diff lines hang past their +/- marker */
    bool diff = nhl && (hl[0].kind == HL_HEADER || hl[0].kind == HL_META ||
                        hl[0].kind == HL_ADDED || hl[0].kind == HL_REMOVED);
    free(hl);
    runs_snap(&r);

    if (lang.n && !m->no_label) {
        begin_line(m, true);
        rdoc_add(m->out, S("│ "), DECOR(MD_GUTTER));
        add_clipped(m->out, lang, (style){THEME_TERTIARY, COLOR_DEFAULT, ATTR_ITALIC | ATTR_NOCOPY},
                    MAX(content_width(m) - 2, 2));
    }
    int width = MAX(content_width(m) - 2, 2);
    size_t start = 0;
    for (size_t i = 0; i <= r.text.len; i++) {
        if (i == r.text.len || r.text.data[i] == '\n') {
            emit_code_line(m, &r, start, i, width, diff);
            start = i + 1;
        }
    }
    runs_free(&r);
    buf_free(&code);
    buf_clear(&m->code);
}

static void end_leaf(md *m) {
    switch (m->leaf) {
    case LEAF_PARA:
    case LEAF_HEADING:
        flush_text_leaf(m);
        block_done(m);
        break;
    case LEAF_CODE:
        flush_code(m);
        block_done(m);
        break;
    case LEAF_CELL:
    case LEAF_NONE: break;
    }
    m->leaf = LEAF_NONE;
    m->implicit = false;
}

/* Text in a tight list item arrives without a paragraph: open one implicitly. */
static void ensure_leaf(md *m) {
    if (m->leaf != LEAF_NONE) return;
    m->leaf = LEAF_PARA;
    m->implicit = true;
}

static void close_implicit(md *m) {
    if (m->implicit) end_leaf(m);
}

/* ---- tables ---------------------------------------------------------------- */

static void table_free(table *t) {
    for (size_t i = 0; i < t->ncells; i++)
        runs_free(&t->cells[i].content);
    free(t->cells);
    memset(t, 0, sizeof(*t));
}

typedef struct {
    size_t *starts, *ends; /* byte ranges of each wrapped line */
    size_t n, cap;
} line_ranges;

static void collect_range(str line, void *ud) {
    void **ctx = ud;
    line_ranges *lr = ctx[0];
    const char *base = ctx[1];
    if (lr->n == lr->cap) {
        lr->cap = lr->cap ? lr->cap * 2 : 4;
        lr->starts = xrealloc(lr->starts, lr->cap * sizeof(size_t));
        lr->ends = xrealloc(lr->ends, lr->cap * sizeof(size_t));
    }
    lr->starts[lr->n] = (size_t)(line.p - base);
    lr->ends[lr->n] = lr->starts[lr->n] + line.n;
    lr->n++;
}

/* Narrow screens: each row as "Header: value" lines, rows apart. */
static void flush_table_stacked(md *m) {
    table *t = &m->tbl;
    unsigned cols = t->cols;
    bool header = t->cells[0].header;
    size_t first_row = header ? 1 : 0;
    for (size_t idx = first_row * cols; idx < t->ncells; idx++) {
        unsigned c = (unsigned)(idx % cols);
        if (c == 0 && idx > first_row * cols) blank_line(m);
        if (header) {
            runs_add(&m->inl, buf_str(&t->cells[c].content.text),
                     (style){THEME_TERTIARY, COLOR_DEFAULT, 0});
            runs_add(&m->inl, S(": "), STYLE_FG(THEME_TERTIARY));
        }
        const runs *r = &t->cells[idx].content;
        for (size_t i = 0; i < r->nspans; i++)
            runs_add(&m->inl, rdoc_span_text_raw(r->text.data, r->spans[i]), r->spans[i].st);
        runs_snap(&m->inl);
        wrap_state w = {m, c == 0 && idx == first_row * cols};
        text_wrap(buf_str(&m->inl.text), content_width(m), emit_wrapped_line, &w);
        runs_clear(&m->inl);
    }
}

static void flush_table(md *m) {
    table *t = &m->tbl;
    unsigned cols = t->cols;
    if (!cols || !t->ncells) return;
    size_t rows = (t->ncells + cols - 1) / cols;
    gap(m);

    for (size_t i = 0; i < t->ncells; i++)
        runs_snap(&t->cells[i].content);
    int *width = xcalloc(cols, sizeof(int));
    for (size_t i = 0; i < t->ncells; i++) {
        str s = buf_str(&t->cells[i].content.text);
        width[i % cols] = MAX(width[i % cols], MAX(utf8_width(s), 1));
    }
    int avail = content_width(m) - 2 * ((int)cols - 1);
    /* columns squeezed under 6 wrap into confetti; list the rows instead */
    int need = 0;
    for (unsigned c = 0; c < cols; c++)
        need += MIN(width[c], 6);
    if (need > avail) {
        free(width);
        flush_table_stacked(m);
        return;
    }
    int total = 0;
    for (unsigned c = 0; c < cols; c++)
        total += width[c];
    /* too wide: shave the widest column a column at a time; cells then wrap */
    while (total > avail) {
        unsigned widest = 0;
        for (unsigned c = 1; c < cols; c++)
            if (width[c] > width[widest]) widest = c;
        if (width[widest] <= 2) break;
        width[widest]--;
        total--;
    }

    for (size_t row = 0; row < rows; row++) {
        line_ranges *lines = xcalloc(cols, sizeof(line_ranges));
        size_t height = 1;
        for (unsigned c = 0; c < cols; c++) {
            size_t idx = row * cols + c;
            if (idx >= t->ncells || !t->cells[idx].content.text.len) continue;
            void *ctx[2] = {&lines[c], t->cells[idx].content.text.data};
            text_wrap(buf_str(&t->cells[idx].content.text), width[c], collect_range, ctx);
            height = MAX(height, lines[c].n);
        }
        for (size_t l = 0; l < height; l++) {
            begin_line(m, row == 0 && l == 0);
            for (unsigned c = 0; c < cols; c++) {
                size_t idx = row * cols + c;
                if (c) pad(m->out, 2);
                if (idx >= t->ncells || l >= lines[c].n) {
                    if (c + 1 < cols) pad(m->out, width[c]);
                    continue;
                }
                const tcell *ce = &t->cells[idx];
                size_t lo = lines[c].starts[l], hi = lines[c].ends[l];
                int w = utf8_width(str_make(ce->content.text.data + lo, hi - lo));
                int space = MAX(width[c] - w, 0);
                int left = ce->align == MD_ALIGN_RIGHT    ? space
                           : ce->align == MD_ALIGN_CENTER ? space / 2
                                                          : 0;
                pad(m->out, left);
                emit_slice(m->out, &ce->content, lo, hi);
                if (c + 1 < cols) pad(m->out, space - left);
            }
        }
        if (row == 0 && t->cells[0].header) { /* hairline under the header */
            begin_line(m, false);
            for (unsigned c = 0; c < cols; c++) {
                if (c) pad(m->out, 2);
                for (int k = 0; k < width[c]; k++)
                    rdoc_add(m->out, S("─"), STYLE_FG(THEME_HAIRLINE));
            }
        }
        for (unsigned c = 0; c < cols; c++) {
            free(lines[c].starts);
            free(lines[c].ends);
        }
        free(lines);
    }
    free(width);
}

/* ---- md4c callbacks -------------------------------------------------------- */

static container *push(md *m, container_kind kind) {
    if (m->depth >= (int)ARRAY_LEN(m->stack)) {
        m->overflow++;
        return NULL;
    }
    container *c = &m->stack[m->depth++];
    memset(c, 0, sizeof(*c));
    c->kind = kind;
    return c;
}

static void pop(md *m) {
    if (m->overflow)
        m->overflow--;
    else if (m->depth)
        m->depth--;
}

static container *innermost(md *m, container_kind kind) {
    for (int i = m->depth - 1; i >= 0; i--)
        if (m->stack[i].kind == kind) return &m->stack[i];
    return NULL;
}

static uint32_t callout_color(str type) {
    if (str_eq(type, S("tip"))) return RGB(0x30, 0xD1, 0x58);
    if (str_eq(type, S("important"))) return RGB(0xBF, 0x5A, 0xF2);
    if (str_eq(type, S("warning"))) return RGB(0xFF, 0x9F, 0x0A);
    if (str_eq(type, S("caution"))) return THEME_ERROR;
    return THEME_ACCENT;
}

static void start_item(md *m, const MD_BLOCK_LI_DETAIL *d) {
    container *list = innermost(m, C_LIST);
    container *item = push(m, C_ITEM);
    if (!item) return;
    item->marker_pending = true;
    item->marker_st = STYLE_FG(THEME_TERTIARY);
    if (d->is_task) {
        bool done = d->task_mark == 'x' || d->task_mark == 'X';
        snprintf(item->marker, sizeof(item->marker), "%s", done ? "✓" : "○");
        item->marker_st = STYLE_FG(done ? THEME_ACCENT : THEME_TERTIARY);
        item->marker_width = 2;
    } else if (list && list->ordered) {
        snprintf(item->marker, sizeof(item->marker), "%u.", list->next++);
        item->marker_width = (int)strlen(item->marker) + 1;
    } else {
        static const char *bullets[] = {"•", "◦", "▪"};
        snprintf(item->marker, sizeof(item->marker), "%s", bullets[(m->list_depth - 1) % 3]);
        item->marker_width = 2;
    }
    if (list && list->ordered) item->marker_width = MAX(item->marker_width, 3);
}

static int enter_block(MD_BLOCKTYPE type, void *detail, void *ud) {
    md *m = ud;
    if (type != MD_BLOCK_DOC) close_implicit(m);
    switch (type) {
    case MD_BLOCK_QUOTE: {
        gap(m); /* before the bar starts, so the blank line has none */
        container *c = push(m, C_QUOTE);
        if (c) c->color = THEME_HAIRLINE;
        break;
    }
    case MD_BLOCK_ADMONITION: {
        const MD_BLOCK_ADMONITION_DETAIL *d = detail;
        str type_name = str_make(d->type.text, d->type.size);
        gap(m);
        container *c = push(m, C_CALLOUT);
        if (c) {
            c->color = callout_color(type_name);
            begin_line(m, false);
            char label[24];
            snprintf(label, sizeof(label), "%.*s", (int)MIN(type_name.n, 20), type_name.p);
            if (label[0] >= 'a' && label[0] <= 'z') label[0] = (char)(label[0] - 'a' + 'A');
            add_clipped(m->out, str_from(label), (style){c->color, COLOR_DEFAULT, ATTR_BOLD},
                        content_width(m));
        }
        break;
    }
    case MD_BLOCK_UL:
    case MD_BLOCK_OL: {
        bool ordered = type == MD_BLOCK_OL;
        gap(m);
        container *c = push(m, C_LIST);
        m->list_depth++;
        if (c) {
            c->ordered = ordered;
            c->tight = ordered ? ((MD_BLOCK_OL_DETAIL *)detail)->is_tight
                               : ((MD_BLOCK_UL_DETAIL *)detail)->is_tight;
            c->next = ordered ? ((MD_BLOCK_OL_DETAIL *)detail)->start : 1;
        }
        break;
    }
    case MD_BLOCK_LI: start_item(m, detail); break;
    case MD_BLOCK_HR: {
        gap(m);
        begin_line(m, true);
        int w = content_width(m);
        for (int i = 0; i < w; i++)
            rdoc_add(m->out, S("─"), STYLE_FG(THEME_HAIRLINE));
        block_done(m);
        break;
    }
    case MD_BLOCK_H:
        m->leaf = LEAF_HEADING;
        m->heading = ((MD_BLOCK_H_DETAIL *)detail)->level;
        break;
    case MD_BLOCK_CODE: {
        const MD_BLOCK_CODE_DETAIL *d = detail;
        m->leaf = LEAF_CODE;
        snprintf(m->lang, sizeof(m->lang), "%.*s", (int)MIN(d->lang.size, sizeof(m->lang) - 1),
                 d->lang.text ? d->lang.text : "");
        break;
    }
    case MD_BLOCK_P:
    case MD_BLOCK_HTML: m->leaf = LEAF_PARA; break;
    case MD_BLOCK_TABLE:
        table_free(&m->tbl);
        m->tbl.cols = ((MD_BLOCK_TABLE_DETAIL *)detail)->col_count;
        m->in_table = true;
        break;
    case MD_BLOCK_TR: m->tbl.row_start = m->tbl.ncells; break;
    case MD_BLOCK_TH:
    case MD_BLOCK_TD: {
        ARRAY_GROW(m->tbl.cells, m->tbl.cap, m->tbl.ncells + 1);
        tcell *c = &m->tbl.cells[m->tbl.ncells++];
        memset(c, 0, sizeof(*c));
        c->align = ((MD_BLOCK_TD_DETAIL *)detail)->align;
        c->header = type == MD_BLOCK_TH;
        m->leaf = LEAF_CELL;
        break;
    }
    default: break;
    }
    return 0;
}

static int leave_block(MD_BLOCKTYPE type, void *detail, void *ud) {
    UNUSED(detail);
    md *m = ud;
    close_implicit(m);
    switch (type) {
    case MD_BLOCK_QUOTE:
    case MD_BLOCK_ADMONITION:
        pop(m);
        block_done(m);
        break;
    case MD_BLOCK_UL:
    case MD_BLOCK_OL:
        pop(m);
        m->list_depth--;
        block_done(m); /* a list nested in a tight item stays tight */
        break;
    case MD_BLOCK_LI: pop(m); break;
    case MD_BLOCK_H:
    case MD_BLOCK_CODE:
    case MD_BLOCK_P:
    case MD_BLOCK_HTML: end_leaf(m); break;
    case MD_BLOCK_TH:
    case MD_BLOCK_TD: {
        tcell *c = &m->tbl.cells[m->tbl.ncells - 1];
        c->content = m->inl; /* hand the collected runs to the cell */
        memset(&m->inl, 0, sizeof(m->inl));
        m->leaf = LEAF_NONE;
        break;
    }
    case MD_BLOCK_TR: /* pad short rows so the grid stays rectangular */
        while (m->tbl.cols && m->tbl.ncells - m->tbl.row_start < m->tbl.cols) {
            ARRAY_GROW(m->tbl.cells, m->tbl.cap, m->tbl.ncells + 1);
            memset(&m->tbl.cells[m->tbl.ncells++], 0, sizeof(tcell));
        }
        break;
    case MD_BLOCK_TABLE:
        flush_table(m);
        table_free(&m->tbl);
        m->in_table = false;
        block_done(m);
        break;
    default: break;
    }
    return 0;
}

static int enter_span(MD_SPANTYPE type, void *detail, void *ud) {
    UNUSED(detail);
    md *m = ud;
    switch (type) {
    case MD_SPAN_EM: m->em++; break;
    case MD_SPAN_STRONG: m->strong++; break;
    case MD_SPAN_CODE: m->code_span++; break;
    case MD_SPAN_A: m->link++; break;
    case MD_SPAN_DEL: m->del++; break;
    case MD_SPAN_LATEXMATH:
    case MD_SPAN_LATEXMATH_DISPLAY: m->math++; break;
    case MD_SPAN_IMG:
        ensure_leaf(m);
        m->img++;
        runs_add(&m->inl, S("[image: "), text_style(m));
        break;
    default: break;
    }
    return 0;
}

static int leave_span(MD_SPANTYPE type, void *detail, void *ud) {
    UNUSED(detail);
    md *m = ud;
    switch (type) {
    case MD_SPAN_EM: m->em--; break;
    case MD_SPAN_STRONG: m->strong--; break;
    case MD_SPAN_CODE: m->code_span--; break;
    case MD_SPAN_A: m->link--; break;
    case MD_SPAN_DEL: m->del--; break;
    case MD_SPAN_LATEXMATH:
    case MD_SPAN_LATEXMATH_DISPLAY: m->math--; break;
    case MD_SPAN_IMG:
        runs_add(&m->inl, S("]"), text_style(m));
        m->img--;
        break;
    default: break;
    }
    return 0;
}

static void append_entity(md *m, str e) {
    static const struct {
        const char *name, *text;
    } named[] = {{"&amp;", "&"},   {"&lt;", "<"},    {"&gt;", ">"},    {"&quot;", "\""},
                 {"&apos;", "'"},  {"&nbsp;", " "},  {"&copy;", "©"},  {"&reg;", "®"},
                 {"&trade;", "™"}, {"&mdash;", "—"}, {"&ndash;", "–"}, {"&hellip;", "…"},
                 {"&rarr;", "→"},  {"&larr;", "←"},  {"&times;", "×"}, {"&deg;", "°"}};
    for (size_t i = 0; i < ARRAY_LEN(named); i++) {
        if (str_eq(e, str_from(named[i].name))) {
            runs_add(&m->inl, str_from(named[i].text), text_style(m));
            return;
        }
    }
    if (e.n > 3 && e.p[1] == '#') {
        bool hex = e.p[2] == 'x' || e.p[2] == 'X';
        unsigned long cp = strtoul(e.p + (hex ? 3 : 2), NULL, hex ? 16 : 10);
        char enc[4];
        if (cp && cp <= 0x10FFFF) {
            runs_add(&m->inl, str_make(enc, utf8_encode((uint32_t)cp, enc)), text_style(m));
            return;
        }
    }
    runs_add(&m->inl, e, text_style(m));
}

static int on_text(MD_TEXTTYPE type, const MD_CHAR *text, MD_SIZE size, void *ud) {
    md *m = ud;
    str s = str_make(text, size);
    if (m->leaf == LEAF_CODE) {
        buf_append_str(&m->code, s);
        return 0;
    }
    ensure_leaf(m);
    switch (type) {
    case MD_TEXT_NULLCHAR: runs_add(&m->inl, S("\xEF\xBF\xBD"), text_style(m)); break;
    case MD_TEXT_BR: runs_add(&m->inl, S("\n"), text_style(m)); break;
    case MD_TEXT_SOFTBR: runs_add(&m->inl, S(" "), text_style(m)); break;
    case MD_TEXT_ENTITY: append_entity(m, s); break;
    case MD_TEXT_LATEXMATH: {
        buf u = {0};
        math_to_unicode(s, &u);
        runs_add(&m->inl, buf_str(&u), text_style(m));
        buf_free(&u);
        break;
    }
    default: runs_add(&m->inl, s, text_style(m)); break;
    }
    return 0;
}

void md_render_code(str code, str lang, int width, rdoc *out) {
    rdoc_clear(out);
    md m;
    memset(&m, 0, sizeof(m));
    m.out = out;
    m.width = MAX(width, 10);
    m.no_label = true;
    snprintf(m.lang, sizeof(m.lang), "%.*s", (int)MIN(lang.n, sizeof(m.lang) - 1), lang.p);
    buf_append_str(&m.code, code);
    flush_code(&m);
    buf_free(&m.code);
}

void md_render(str markdown, int width, rdoc *out) {
    rdoc_clear(out);
    md m;
    memset(&m, 0, sizeof(m));
    m.out = out;
    m.width = MAX(width, 10);

    buf src = {0};
    math_normalize_delimiters(markdown, &src);
    MD_PARSER parser = {
        .abi_version = 0,
        .flags = MD_FLAG_PERMISSIVEAUTOLINKS | MD_FLAG_TABLES | MD_FLAG_STRIKETHROUGH |
                 MD_FLAG_TASKLISTS | MD_FLAG_ADMONITIONS | MD_FLAG_LATEXMATHSPANS | MD_FLAG_NOHTML,
        .enter_block = enter_block,
        .leave_block = leave_block,
        .enter_span = enter_span,
        .leave_span = leave_span,
        .text = on_text,
    };
    md_parse(src.data ? src.data : "", (MD_SIZE)src.len, &parser, &m);
    /* a stream cut mid-block still shows what has arrived */
    if (m.leaf == LEAF_CELL) m.leaf = LEAF_NONE;
    end_leaf(&m);

    runs_free(&m.inl);
    buf_free(&m.code);
    table_free(&m.tbl);
    buf_free(&src);
}

/* A fence line: up to three spaces, then three or more ` or ~. Returns its length, or 0. */
static size_t fence(str line, char *ch) {
    size_t i = 0;
    while (i < line.n && i < 3 && line.p[i] == ' ')
        i++;
    if (i >= line.n || (line.p[i] != '`' && line.p[i] != '~')) return 0;
    char c = line.p[i];
    size_t n = 0;
    while (i + n < line.n && line.p[i + n] == c)
        n++;
    if (n < 3) return 0;
    *ch = c;
    return n;
}

bool md_last_code(str markdown, str *code) {
    bool found = false, open = false;
    char open_ch = 0;
    size_t open_len = 0, body = 0;
    for (size_t i = 0; i <= markdown.n;) {
        size_t end = i;
        while (end < markdown.n && markdown.p[end] != '\n')
            end++;
        str line = str_make(markdown.p + i, end - i);
        char ch = 0;
        size_t n = fence(line, &ch);
        if (!open && n) {
            open = true;
            open_ch = ch;
            open_len = n;
            body = MIN(end + 1, markdown.n);
        } else if (open && n >= open_len && ch == open_ch) {
            size_t rest = i + n; /* a closing fence has nothing after it but spaces */
            while (rest < end && (markdown.p[rest] == ' ' || markdown.p[rest] == '\t'))
                rest++;
            if (rest == end) {
                open = false;
                found = true;
                *code = str_make(markdown.p + body, i > body ? i - 1 - body : 0);
            }
        }
        if (end >= markdown.n) break;
        i = end + 1;
    }
    if (open) { /* still streaming */
        found = true;
        size_t n = markdown.n - body;
        while (n && markdown.p[body + n - 1] == '\n')
            n--;
        *code = str_make(markdown.p + body, n);
    }
    return found;
}

#include "app/transcript.h"

#include "core/utf8.h"
#include "render/markdown.h"
#include "ui/text.h"
#include "ui/theme.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FADE_IN_MS      320
#define REASONING_LINES 3  /* how much live chain of thought to show */
#define DIFF_LINES      24 /* the most of a diff, file or output shown under a tool */
#define CODE_LINES      12
#define OUTPUT_LINES    12

void transcript_init(transcript *t) {
    memset(t, 0, sizeof(*t));
    arena_init(&t->frame, 16 * 1024);
}

static void entry_free(entry *e) {
    buf_free(&e->text);
    buf_free(&e->reasoning);
    buf_free(&e->subject);
    buf_free(&e->detail);
    rdoc_free(&e->md);
}

void transcript_free(transcript *t) {
    for (size_t i = 0; i < t->entries.n; i++)
        entry_free(&t->entries.items[i]);
    entry_vec_free(&t->entries);
    row_vec_free(&t->rows);
    arena_free(&t->frame);
    buf_free(&t->sel.text);
    screen_free(&t->scratch);
}

entry *transcript_add(transcript *t, entry_kind kind, str text, uint64_t now) {
    entry *e = entry_vec_add(&t->entries);
    *e = (entry){.kind = kind, .born = now};
    buf_append_str(&e->text, text);
    return e;
}

void transcript_drop_last(transcript *t) {
    if (t->entries.n) entry_free(&t->entries.items[--t->entries.n]);
}

void transcript_clear(transcript *t) {
    while (t->entries.n)
        transcript_drop_last(t);
    t->scroll = 0;
    t->ask.active = false;
    t->sel.on = false;
}

void entry_set_detail(entry *e, tool_show show, str text, const char *lang) {
    buf_clear(&e->detail);
    e->detail_more = 0;
    e->show = show;
    snprintf(e->lang, sizeof(e->lang), "%s", lang ? lang : "");
    e->md_width = -1; /* lay it out again */
    if (show == TOOL_SHOW_NONE) return;
    size_t keep = show == TOOL_SHOW_DIFF   ? DIFF_LINES
                  : show == TOOL_SHOW_CODE ? CODE_LINES
                                           : OUTPUT_LINES;
    size_t lines = 0, cut = text.n;
    for (size_t i = 0; i < text.n; i++) {
        if (text.p[i] != '\n') continue;
        if (++lines == keep) cut = i;
    }
    if (text.n && text.p[text.n - 1] != '\n') lines++;
    while (text.n && text.p[text.n - 1] == '\n')
        text.n--;
    buf_append_str(&e->detail, str_sub(text, 0, MIN(cut, text.n)));
    if (lines > keep) e->detail_more = lines - keep;
}

/* ---- layout ------------------------------------------------------------------ */

static str frame_printf(transcript *t, const char *fmt, ...) DSK_PRINTF(2, 3);
static str frame_printf(transcript *t, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char tmp[256];
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return S("");
    size_t len = MIN((size_t)n, sizeof(tmp) - 1);
    return str_make(arena_strndup(&t->frame, tmp, len), len);
}

static row *add_row(transcript *t, row r) {
    row_vec_push(&t->rows, r);
    return &t->rows.items[t->rows.n - 1];
}

typedef struct {
    transcript *t;
    style st;
    int x;
} wrap_ctx;

static void wrap_row(str line, void *ud) {
    wrap_ctx *w = ud;
    add_row(w->t, (row){.text = line, .st = w->st, .x = w->x});
}

static void add_wrapped(transcript *t, str text, style st, int x, int width) {
    wrap_ctx w = {t, st, x};
    text_wrap(text, width, wrap_row, &w);
}

static void layout_reasoning(transcript *t, const entry *e, int x, int width, style st) {
    size_t first = t->rows.n;
    add_wrapped(t, buf_str(&e->reasoning), st, x, width);
    /* keep only the newest few rows: a window onto the thinking, not a wall */
    size_t n = t->rows.n - first;
    if (n > REASONING_LINES) {
        memmove(&t->rows.items[first], &t->rows.items[t->rows.n - REASONING_LINES],
                REASONING_LINES * sizeof(row));
        t->rows.n = first + REASONING_LINES;
    }
}

/* Lay out an answer's markdown, or a tool's block, reusing the last layout when it still fits. */
static const rdoc *entry_doc(entry *e, int width) {
    size_t len = e->kind == ENTRY_TOOL ? e->detail.len : e->text.len;
    if (e->md_len != len || e->md_width != width || !e->md.lines.n) {
        if (e->kind == ENTRY_TOOL)
            md_render_code(buf_str(&e->detail), str_from(e->lang), width, &e->md);
        else
            md_render(buf_str(&e->text), width, &e->md);
        e->md_len = len;
        e->md_width = width;
    }
    return &e->md;
}

static void add_doc(transcript *t, const rdoc *doc, int x) {
    for (size_t i = 0; i < doc->lines.n; i++)
        add_row(t, (row){.kind = LINE_RICH, .doc = doc, .line = (uint32_t)i, .x = x});
}

static void layout_assistant(transcript *t, entry *e, int x, int width) {
    style dim = STYLE_FG(THEME_TERTIARY);
    bool words = e->text.len > 0;
    if (e->live && !words) {
        add_row(t, (row){.kind = LINE_SHIMMER,
                         .x = x,
                         .word = S("thinking"),
                         .since = e->think_start,
                         .text = e->status[0] ? str_from(e->status) : S("")});
        if (e->reasoning.len) layout_reasoning(t, e, x, width, dim);
    } else if (e->reasoning.len) {
        double secs = (double)(e->think_end - e->think_start) / 1000.0;
        add_row(t, (row){.text = secs < 1.0 ? S("thought briefly")
                                            : frame_printf(t, "thought for %.0fs", secs),
                         .st = dim,
                         .x = x});
    }
    if (words) {
        if (e->reasoning.len) add_row(t, (row){.text = S(""), .x = x});
        const rdoc *doc = entry_doc(e, width);
        add_doc(t, doc, x);
        if (e->live && doc->lines.n) t->rows.items[t->rows.n - 1].cursor = true;
    }
    if (e->interrupted) add_row(t, (row){.text = S("interrupted"), .st = dim, .x = x});
    if (!e->live && e->status[0]) add_row(t, (row){.text = str_from(e->status), .st = dim, .x = x});
}

static void layout_tool(transcript *t, entry *e, size_t index, int x, int width) {
    add_row(t, (row){.kind = LINE_TOOL, .e = e, .x = x});
    int inner = x + 2, iw = MAX(width - 2, 10);
    if (e->show != TOOL_SHOW_NONE && e->detail.len) {
        add_doc(t, entry_doc(e, iw), inner);
        if (e->detail_more)
            add_row(t, (row){.text = frame_printf(t, "… %zu more line%s", e->detail_more,
                                                  e->detail_more == 1 ? "" : "s"),
                             .st = STYLE_FG(THEME_TERTIARY),
                             .x = inner});
    }
    if (t->ask.active && t->ask.entry == index) {
        add_row(t,
                (row){.text = str_from(t->ask.question), .st = STYLE_FG(THEME_TEXT), .x = inner});
        for (int i = 0; i < t->ask.count; i++)
            add_row(t, (row){.kind = LINE_CHOICE,
                             .text = str_from(t->ask.options[i]),
                             .choice = i,
                             .x = inner});
        return;
    }
    if (e->text.len) {
        style st = STYLE_FG(e->tstate == TOOL_FAILED ? THEME_ERROR : THEME_TERTIARY);
        add_wrapped(t, buf_str(&e->text), st, inner, iw);
    }
}

static void layout_entry(transcript *t, size_t index, int width, uint64_t now) {
    entry *e = &t->entries.items[index];
    double k = ease_out_cubic(anim_progress(now, e->born, FADE_IN_MS));
    int x = UI_MARGIN + 2;
    switch (e->kind) {
    case ENTRY_USER: {
        size_t first = t->rows.n;
        add_wrapped(t, buf_str(&e->text), STYLE_FG(color_mix(THEME_FAINT, THEME_TEXT, k)), x,
                    width);
        t->rows.items[first].mark = S("›");
        t->rows.items[first].mark_st = STYLE_FG(color_mix(THEME_FAINT, THEME_TERTIARY, k));
        break;
    }
    case ENTRY_ASSISTANT: layout_assistant(t, e, x, width); break;
    case ENTRY_TOOL: layout_tool(t, e, index, x, width); break;
    case ENTRY_NOTE:
        add_wrapped(t, buf_str(&e->text), STYLE_FG(color_mix(THEME_FAINT, THEME_SECONDARY, k)), x,
                    width);
        break;
    case ENTRY_INFO: add_doc(t, entry_doc(e, width), x); break;
    case ENTRY_COMPACT:
        if (e->live)
            add_row(t, (row){.kind = LINE_SHIMMER,
                             .x = x,
                             .word = S("compacting"),
                             .since = e->think_start,
                             .text = str_from(e->status)});
        else
            add_wrapped(t, buf_str(&e->text), STYLE_FG(color_mix(THEME_FAINT, THEME_TERTIARY, k)),
                        x, width);
        break;
    case ENTRY_ERROR:
        add_wrapped(t, buf_str(&e->text), STYLE_FG(color_mix(THEME_FAINT, THEME_ERROR, k)), x,
                    width);
        break;
    }
}

/* ---- drawing ----------------------------------------------------------------- */

/* "thinking", with a soft highlight sweeping across it. */
static void draw_shimmer(screen *s, const row *r, int y, uint64_t now) {
    str word = r->word;
    double t = (double)(now - r->since) / 1000.0;
    double head = fmod(t * 9.0, (double)word.n + 9.0) - 4.0;
    int x = r->x;
    for (int i = 0; i < (int)word.n; i++) {
        double d = i - head;
        uint32_t c = color_mix(THEME_TERTIARY, THEME_ACCENT_HI, exp(-d * d / 3.0));
        screen_put(s, x++, y, str_make(&word.p[i], 1), 1, STYLE_FG(c));
    }
    if (r->text.n) screen_text(s, x + 3, y, r->text, STYLE_FG(THEME_TERTIARY), s->cols);
}

/* Draw text cut to fit before `max_x`, ending in an ellipsis if it doesn't. */
static int text_fitted(screen *s, int x, int y, str text, style st, int max_x) {
    if (x + utf8_width(text) <= max_x) return screen_text(s, x, y, text, st, max_x);
    int end = screen_text(s, x, y, text, st, max_x - 1);
    return screen_text(s, end, y, S("…"), st, max_x);
}

/* ● Verb subject: the dot breathes while the tool works. */
static void draw_tool(transcript *t, screen *s, const row *r, int y, uint64_t now) {
    const entry *e = r->e;
    uint32_t dot = THEME_TERTIARY;
    switch (e->tstate) {
    case TOOL_PLANNED: dot = THEME_HAIRLINE; break;
    case TOOL_ASKING: dot = THEME_ACCENT_HI; break;
    case TOOL_RUNNING: {
        double b = t->motion
                       ? 0.5 - 0.5 * cos((double)(now - e->tool_start) / 1000.0 * 2.0 * M_PI / 1.1)
                       : 1.0;
        dot = color_mix(RGB(0x1B, 0x3A, 0x66), THEME_ACCENT_HI, b);
        break;
    }
    case TOOL_DONE: dot = THEME_TERTIARY; break;
    case TOOL_FAILED: dot = THEME_ERROR; break;
    case TOOL_DECLINED: dot = THEME_HAIRLINE; break;
    }
    int max_x = s->cols - UI_MARGIN;
    screen_put(s, UI_MARGIN, y, S("●"), 1, (style){dot, COLOR_DEFAULT, ATTR_NOCOPY});
    bool dim = e->tstate == TOOL_DECLINED;
    style verb = {dim ? THEME_TERTIARY : THEME_TEXT, COLOR_DEFAULT, ATTR_BOLD};
    int x = screen_text(s, r->x, y, str_from(e->verb), verb, max_x);
    str subject = buf_str(&e->subject);
    const char *nl = memchr(subject.p, '\n', subject.n);
    bool more = nl != NULL;
    if (nl) subject.n = (size_t)(nl - subject.p);
    style st = STYLE_FG(dim ? THEME_TERTIARY : THEME_SECONDARY);
    if (more) { /* a multi-line command: show its first line and say there's more */
        buf tmp = {0};
        buf_append_str(&tmp, subject);
        buf_puts(&tmp, " …");
        str shown = str_from(arena_strndup(&t->frame, tmp.data, tmp.len));
        buf_free(&tmp);
        subject = shown;
    }
    text_fitted(s, x + 1, y, subject, st, max_x);
}

static void draw_choice(const transcript *t, screen *s, const row *r, int y) {
    bool on = t->ask.choice == r->choice;
    if (on)
        screen_put(s, r->x, y, S("›"), 1,
                   (style){THEME_ACCENT, COLOR_DEFAULT, ATTR_BOLD | ATTR_NOCOPY});
    style st = on ? STYLE_FG(THEME_TEXT) : STYLE_FG(THEME_SECONDARY);
    text_fitted(s, r->x + 2, y, r->text, st, s->cols - UI_MARGIN);
}

static void draw_row(transcript *t, screen *s, const row *r, int y, uint64_t now) {
    if (r->mark.n) {
        style mark = r->mark_st;
        mark.attr |= ATTR_NOCOPY;
        screen_text(s, UI_MARGIN, y, r->mark, mark, r->x);
    }
    int end = r->x, max_x = s->cols - UI_MARGIN;
    switch (r->kind) {
    case LINE_SHIMMER: draw_shimmer(s, r, y, now); break;
    case LINE_RICH: end = rdoc_draw_line(r->doc, r->line, s, r->x, y, max_x); break;
    case LINE_TOOL: draw_tool(t, s, r, y, now); break;
    case LINE_CHOICE: draw_choice(t, s, r, y); break;
    case LINE_TEXT: end = screen_text(s, r->x, y, r->text, r->st, max_x); break;
    }
    if (r->cursor)
        screen_put(s, end, y, S("▍"), 1, (style){THEME_ACCENT, COLOR_DEFAULT, ATTR_NOCOPY});
}

/* ---- selection ------------------------------------------------------------- */

static int row_at(const transcript *t, int y) {
    return CLAMP(t->first + y, 0, MAX((int)t->rows.n - 1, 0));
}

void transcript_select(transcript *t, int x, int y, sel_unit unit) {
    if (!t->rows.n) return;
    t->sel.on = true;
    t->sel.unit = unit;
    t->sel.anchor_row = t->sel.head_row = row_at(t, y);
    t->sel.anchor_col = t->sel.head_col = x;
    t->sel.width = t->width;
    t->sel.copy = false;
}

void transcript_select_to(transcript *t, int x, int y) {
    if (!t->sel.on) return;
    t->sel.head_row = row_at(t, y);
    t->sel.head_col = x;
}

void transcript_select_clear(transcript *t) {
    t->sel.on = false;
    t->sel.copy = false;
}

bool transcript_selecting(const transcript *t) {
    const selection *s = &t->sel;
    return s->on &&
           (s->unit != SEL_CHAR || s->anchor_row != s->head_row || s->anchor_col != s->head_col);
}

void transcript_select_copy(transcript *t) {
    if (transcript_selecting(t)) t->sel.copy = true;
}

bool transcript_copied(transcript *t, str *text) {
    if (!t->sel.copied) return false;
    t->sel.copied = false;
    *text = buf_str(&t->sel.text);
    return true;
}

/* Row i alone on the scratch screen, to read what it shows. */
static const screen *scratch_row(transcript *t, int i, int cols, uint64_t now) {
    if (!t->scratch.back || t->scratch.cols != cols) {
        screen_free(&t->scratch);
        screen_init(&t->scratch, cols, 1, true);
    }
    screen_clear(&t->scratch);
    draw_row(t, &t->scratch, &t->rows.items[i], 0, now);
    return &t->scratch;
}

typedef struct {
    int r0, c0, r1, c1; /* first and last cell, both included */
} span;

static span sel_span(transcript *t, int cols, uint64_t now) {
    const selection *s = &t->sel;
    span p = {s->anchor_row, s->anchor_col, s->head_row, s->head_col};
    if (p.r0 > p.r1 || (p.r0 == p.r1 && p.c0 > p.c1))
        p = (span){s->head_row, s->head_col, s->anchor_row, s->anchor_col};
    int last = (int)t->rows.n - 1;
    p.r0 = CLAMP(p.r0, 0, last);
    p.r1 = CLAMP(p.r1, 0, last);
    if (s->unit == SEL_LINE) {
        p.c0 = 0;
        p.c1 = cols - 1;
    } else if (s->unit == SEL_WORD) {
        int a, b;
        if (screen_word_at(scratch_row(t, p.r0, cols, now), 0, p.c0, &a, &b)) p.c0 = a;
        if (screen_word_at(scratch_row(t, p.r1, cols, now), 0, p.c1, &a, &b)) p.c1 = b;
    }
    return p;
}

/* Where a row's text starts, and whether it has decoration but no text at all. */
static int text_start(const screen *s, bool *only_decor) {
    bool decor = false;
    for (int x = 0; x < s->cols; x++) {
        const cell *c = &s->back[x];
        if (c->st.attr & ATTR_NOCOPY)
            decor = true;
        else if (c->width && !(c->len == 1 && c->ch[0] == ' ')) {
            *only_decor = false;
            return x;
        }
    }
    *only_decor = decor;
    return s->cols;
}

static void copy_selection(transcript *t, int cols, uint64_t now) {
    span p = sel_span(t, cols, now);
    buf *out = &t->sel.text;
    buf_clear(out);
    bool trim_first = false;
    for (int i = p.r0; i <= p.r1; i++) {
        const screen *s = scratch_row(t, i, cols, now);
        bool only_decor;
        int start = text_start(s, &only_decor);
        if (only_decor && p.r0 != p.r1) continue; /* a code block's label, say */
        int x0 = i == p.r0 ? p.c0 : 0, x1 = i == p.r1 ? p.c1 : cols - 1;
        if (i == p.r0 && x0 > start) { /* begun inside the line: its indent isn't wanted */
            trim_first = true;
        }
        if (out->len) buf_putc(out, '\n');
        for (int k = 0; i == p.r0 && k < x0; k++) /* keep columns, for a common dedent */
            buf_putc(out, ' ');
        screen_copy_text(s, 0, x0, x1, out);
    }
    if (p.r0 != p.r1) {
        /* the first line's own indent shouldn't count against the others' */
        size_t nl = 0;
        while (nl < out->len && out->data[nl] != '\n')
            nl++;
        if (trim_first) {
            size_t k = 0;
            while (k < nl && out->data[k] == ' ')
                k++;
            buf_remove(out, 0, k);
            buf rest = {0};
            size_t first_len = nl - k;
            buf_append(&rest, out->data + first_len, out->len - first_len);
            text_dedent(&rest);
            out->len = first_len;
            if (rest.len) buf_append(out, rest.data, rest.len);
            buf_free(&rest);
        } else {
            text_dedent(out);
        }
    } else {
        text_dedent(out);
        size_t k = 0;
        while (k < out->len && out->data[k] == ' ')
            k++;
        buf_remove(out, 0, k);
    }
    t->sel.copy = false;
    t->sel.copied = out->len > 0;
}

int transcript_draw(transcript *t, screen *s, int height, uint64_t now) {
    int width = s->cols - 2 * UI_MARGIN - 2;
    t->page = height;
    if (width < 8 || height < 1) return height;
    t->width = width;
    if (t->sel.on && t->sel.width != width) transcript_select_clear(t); /* rows moved */
    arena_reset(&t->frame);
    t->rows.n = 0;
    for (size_t i = 0; i < t->entries.n; i++) {
        if (i) add_row(t, (row){.text = S("")});
        layout_entry(t, i, width, now);
    }
    int total = (int)t->rows.n;
    if (t->scroll > 0 && t->total > 0 && total > t->total) t->scroll += total - t->total;
    t->total = total;
    t->scroll = CLAMP(t->scroll, 0, MAX(0, total - height));
    int first = total - height - t->scroll; /* top visible row; negative leaves space above */
    int last = MIN(total, first + height);  /* nothing past the bottom: the input bar is the edge */
    t->first = first;
    t->height = height;
    for (int i = MAX(first, 0); i < last; i++)
        draw_row(t, s, &t->rows.items[i], i - first, now);
    if (transcript_selecting(t) && total) {
        span p = sel_span(t, s->cols, now);
        for (int i = MAX(p.r0, MAX(first, 0)); i <= MIN(p.r1, last - 1); i++)
            screen_highlight(s, i - first, i == p.r0 ? p.c0 : 0, i == p.r1 ? p.c1 : s->cols - 1,
                             THEME_SELECTION);
        if (t->sel.copy) copy_selection(t, s->cols, now);
    }
    if (t->scroll > 0)
        screen_put(s, s->cols - UI_MARGIN - 1, height - 1, S("↓"), 1, STYLE_FG(THEME_ACCENT));
    return total ? MAX(-first, 0) : height;
}

bool transcript_fading(const transcript *t, uint64_t now) {
    return t->entries.n && now < t->entries.items[t->entries.n - 1].born + FADE_IN_MS;
}

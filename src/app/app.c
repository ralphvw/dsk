#include "app/app.h"

#include "api/client.h"
#include "api/pricing.h"
#include "core/arena.h"
#include "core/utf8.h"
#include "loop/loop.h"
#include "render/markdown.h"
#include "term/input.h"
#include "term/term.h"
#include "ui/editor.h"
#include "ui/screen.h"
#include "ui/text.h"
#include "ui/theme.h"
#include "ui/whale.h"

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define ESC_TIMEOUT_MS  25
#define FRAME_FAST_MS   16 /* while something is moving quickly */
#define FRAME_CALM_MS   33 /* ambient motion only */
#define FADE_IN_MS      320
#define SPLASH_IN_MS    1100
#define SPLASH_OUT_MS   520
#define MARGIN          2
#define REASONING_LINES 3 /* how much live chain of thought to show */

typedef enum { ENTRY_USER, ENTRY_ASSISTANT, ENTRY_NOTE, ENTRY_ERROR } entry_kind;

/* One block in the transcript. */
typedef struct {
    entry_kind kind;
    buf text;      /* the message, answer, note or error */
    buf reasoning; /* assistant: chain of thought */
    uint64_t born;
    uint64_t think_start, think_end;
    bool live; /* still streaming */
    bool interrupted;
    char status[80]; /* transient state such as a pending retry */
    rdoc md;         /* assistant: the answer laid out as markdown, cached */
    size_t md_len;   /* the text length and width it was laid out for */
    int md_width;
} entry;

typedef enum { LINE_TEXT, LINE_RICH, LINE_SHIMMER } line_kind;

/* A laid-out transcript row, rebuilt every frame. */
typedef struct {
    line_kind kind;
    str text;
    style st;
    int x;
    bool cursor; /* draw the streaming caret after the text */
    uint64_t since;
    str mark; /* drawn in the left margin, like the › before a prompt */
    style mark_st;
    const rdoc *doc; /* LINE_RICH: which line of which document */
    uint32_t line;
} row;

typedef struct {
    loop *loop;
    screen scr;
    input_decoder in;
    editor ed;
    buf out;
    arena frame;
    app_options opts;
    const dsk_config *cfg;

    uint64_t t0;
    uint64_t last_frame;
    uint64_t frame_due;
    loop_timer_id frame_timer;
    loop_timer_id esc_timer;

    entry *entries;
    size_t nentries, capentries;
    row *rows;
    size_t nrows, caprows;
    int scroll; /* rows scrolled up from the bottom */
    int page;   /* visible transcript height, for paging */

    ds_client *api;
    ds_stream *stream;
    size_t live; /* index of the streaming entry */
    ds_message *history;
    size_t nhistory, caphistory;
    ds_usage last_usage;
    bool have_usage;
    double spent; /* USD this session */

    uint64_t splash_out; /* when the splash began leaving; 0 while it stays */
    int input_scroll;

    char keylog[32][64];
    size_t nkeys;
} app;

static void request_frame(app *a, bool fast);
static void on_esc_timeout(loop *l, void *ud);

/* ---- state helpers ------------------------------------------------------ */

static entry *live_entry(app *a) {
    return a->stream ? &a->entries[a->live] : NULL;
}

static bool waiting_for_words(const app *a) {
    return a->stream && a->entries[a->live].text.len == 0;
}

static double splash_alpha(const app *a, uint64_t now) {
    double in = ease_out_cubic(anim_progress(now, a->t0 + 120, SPLASH_IN_MS));
    if (!a->splash_out) return in;
    return in * (1.0 - ease_in_out_cubic(anim_progress(now, a->splash_out, SPLASH_OUT_MS)));
}

static bool splash_gone(const app *a, uint64_t now) {
    return a->splash_out && now >= a->splash_out + SPLASH_OUT_MS;
}

/* Something is mid-transition and wants 60fps. */
static bool moving_fast(const app *a, uint64_t now) {
    if (now < a->t0 + SPLASH_IN_MS + 900) return true;
    if (a->splash_out && !splash_gone(a, now)) return true;
    if (a->nentries && now < a->entries[a->nentries - 1].born + FADE_IN_MS) return true;
    return waiting_for_words(a);
}

static bool animating(const app *a, uint64_t now) {
    if (a->opts.debug_keys) return false;
    return !splash_gone(a, now) || moving_fast(a, now);
}

static entry *add_entry(app *a, entry_kind kind, str text) {
    ARRAY_GROW(a->entries, a->capentries, a->nentries + 1);
    entry *e = &a->entries[a->nentries++];
    *e = (entry){.kind = kind, .born = loop_now()};
    buf_append_str(&e->text, text);
    a->scroll = 0;
    return e;
}

static void push_history(app *a, ds_message m) {
    ARRAY_GROW(a->history, a->caphistory, a->nhistory + 1);
    a->history[a->nhistory++] = m;
}

static void pop_history(app *a) {
    if (a->nhistory) ds_message_free(&a->history[--a->nhistory]);
}

/* ---- API events ----------------------------------------------------------- */

static void on_api_event(const ds_event *ev, void *ud) {
    app *a = ud;
    entry *e = &a->entries[a->live];
    uint64_t now = loop_now();
    switch (ev->kind) {
    case DS_EV_REASONING:
        buf_append_str(&e->reasoning, ev->text);
        e->status[0] = '\0';
        break;
    case DS_EV_CONTENT:
        if (!e->think_end) e->think_end = now;
        buf_append_str(&e->text, ev->text);
        e->status[0] = '\0';
        break;
    case DS_EV_RETRY:
        snprintf(e->status, sizeof(e->status), "reconnecting in %.0fs · %d of %d",
                 ceil((double)ev->delay_ms / 1000.0), ev->attempt, ev->max_attempts);
        break;
    case DS_EV_TOOL_CALL:
    case DS_EV_USAGE: break;
    case DS_EV_DONE:
        a->stream = NULL;
        e->live = false;
        if (!e->think_end) e->think_end = now;
        push_history(a, ds_message_clone(ev->message));
        if (ev->usage) {
            a->last_usage = *ev->usage;
            a->have_usage = true;
            double cost = ds_cost(a->cfg->model, ev->usage, time(NULL));
            if (cost > 0) a->spent += cost;
        }
        if (strcmp(ev->finish_reason, "stop") != 0 && strcmp(ev->finish_reason, "tool_calls") != 0)
            snprintf(e->status, sizeof(e->status), "stopped early: %s", ev->finish_reason);
        break;
    case DS_EV_ERROR:
        a->stream = NULL;
        e->live = false;
        e->status[0] = '\0';
        if (!e->think_end) e->think_end = now;
        pop_history(a); /* forget the unanswered prompt so the next one starts clean */
        if (!e->text.len && !e->reasoning.len) {
            e->kind = ENTRY_ERROR;
            buf_append_str(&e->text, ev->text);
        } else {
            add_entry(a, ENTRY_ERROR, ev->text);
        }
        break;
    }
    request_frame(a, true);
}

static void start_reply(app *a) {
    entry *e = add_entry(a, ENTRY_ASSISTANT, S(""));
    e->live = true;
    e->think_start = e->born;
    a->live = a->nentries - 1;
    ds_params p = config_params(a->cfg);
    a->stream = ds_chat(a->api, &p, a->history, a->nhistory, on_api_event, a);
}

static void stop_reply(app *a) {
    entry *e = live_entry(a);
    if (!e) return;
    ds_cancel(a->stream);
    a->stream = NULL;
    e->live = false;
    e->interrupted = true;
    e->status[0] = '\0';
    if (!e->think_end) e->think_end = loop_now();
    if (e->text.len)
        push_history(a, ds_message_text(DS_ASSISTANT, buf_str(&e->text)));
    else
        pop_history(a);
}

/* ---- layout --------------------------------------------------------------- */

static str frame_printf(app *a, const char *fmt, ...) DSK_PRINTF(2, 3);
static str frame_printf(app *a, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char tmp[256];
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return S("");
    size_t len = MIN((size_t)n, sizeof(tmp) - 1);
    return str_make(arena_strndup(&a->frame, tmp, len), len);
}

static row *add_row(app *a, row r) {
    ARRAY_GROW(a->rows, a->caprows, a->nrows + 1);
    a->rows[a->nrows] = r;
    return &a->rows[a->nrows++];
}

typedef struct {
    app *a;
    style st;
    int x;
} wrap_ctx;

static void wrap_row(str line, void *ud) {
    wrap_ctx *w = ud;
    add_row(w->a, (row){.text = line, .st = w->st, .x = w->x});
}

static void add_wrapped(app *a, str text, style st, int x, int width) {
    wrap_ctx w = {a, st, x};
    text_wrap(text, width, wrap_row, &w);
}

static void layout_reasoning(app *a, const entry *e, int x, int width, style st) {
    size_t first = a->nrows;
    add_wrapped(a, buf_str(&e->reasoning), st, x, width);
    /* keep only the newest few rows: a window onto the thinking, not a wall */
    size_t n = a->nrows - first;
    if (n > REASONING_LINES) {
        memmove(&a->rows[first], &a->rows[a->nrows - REASONING_LINES],
                REASONING_LINES * sizeof(row));
        a->nrows = first + REASONING_LINES;
    }
}

/* Lay the answer out as markdown, reusing the last layout unless text or width changed. */
static const rdoc *entry_markdown(entry *e, int width) {
    if (e->md_len != e->text.len || e->md_width != width || !e->md.nlines) {
        md_render(buf_str(&e->text), width, &e->md);
        e->md_len = e->text.len;
        e->md_width = width;
    }
    return &e->md;
}

static void layout_entry(app *a, entry *e, int width, uint64_t now) {
    double k = ease_out_cubic(anim_progress(now, e->born, FADE_IN_MS));
    int x = MARGIN + 2;
    switch (e->kind) {
    case ENTRY_USER: {
        size_t first = a->nrows;
        add_wrapped(a, buf_str(&e->text), STYLE_FG(color_mix(THEME_FAINT, THEME_TEXT, k)), x,
                    width);
        a->rows[first].mark = S("›");
        a->rows[first].mark_st = STYLE_FG(color_mix(THEME_FAINT, THEME_TERTIARY, k));
        break;
    }
    case ENTRY_ASSISTANT: {
        style dim = STYLE_FG(THEME_TERTIARY);
        bool words = e->text.len > 0;
        if (e->live && !words) {
            add_row(a, (row){.kind = LINE_SHIMMER,
                             .x = x,
                             .since = e->think_start,
                             .text = e->status[0] ? str_from(e->status) : S("")});
            if (e->reasoning.len) layout_reasoning(a, e, x, width, dim);
        } else if (e->reasoning.len) {
            double secs = (double)(e->think_end - e->think_start) / 1000.0;
            add_row(a, (row){.text = secs < 1.0 ? S("thought briefly")
                                                : frame_printf(a, "thought for %.0fs", secs),
                             .st = dim,
                             .x = x});
        }
        if (words) {
            if (e->reasoning.len) add_row(a, (row){.text = S(""), .x = x});
            const rdoc *doc = entry_markdown(e, width);
            for (size_t i = 0; i < doc->nlines; i++)
                add_row(a, (row){.kind = LINE_RICH, .doc = doc, .line = (uint32_t)i, .x = x});
            if (e->live && doc->nlines) a->rows[a->nrows - 1].cursor = true;
        }
        if (e->interrupted) add_row(a, (row){.text = S("interrupted"), .st = dim, .x = x});
        if (!e->live && e->status[0])
            add_row(a, (row){.text = str_from(e->status), .st = dim, .x = x});
        break;
    }
    case ENTRY_NOTE:
        add_wrapped(a, buf_str(&e->text), STYLE_FG(color_mix(THEME_FAINT, THEME_SECONDARY, k)), x,
                    width);
        break;
    case ENTRY_ERROR:
        add_wrapped(a, buf_str(&e->text), STYLE_FG(color_mix(THEME_FAINT, THEME_ERROR, k)), x,
                    width);
        break;
    }
}

/* ---- drawing -------------------------------------------------------------- */

static void draw_centered(screen *s, int y, str text, style st) {
    int w = utf8_width(text);
    screen_text(s, (s->cols - w) / 2, y, text, st, s->cols);
}

static void draw_title(app *a, int y, uint64_t now, double alpha) {
    static const char word[] = "dsk";
    const int n = (int)sizeof(word) - 1, spacing = 2;
    int x = (a->scr.cols - (n - 1) * spacing - 1) / 2;
    for (int i = 0; i < n; i++) {
        uint64_t start = a->t0 + 520 + (uint64_t)i * 70;
        double k = ease_out_cubic(anim_progress(now, start, 600)) * alpha;
        uint32_t c = color_mix(THEME_FAINT, THEME_TEXT, k);
        style st = {c, COLOR_DEFAULT, ATTR_BOLD};
        screen_put(&a->scr, x + i * spacing, y, str_make(&word[i], 1), 1, st);
    }
    double k = ease_out_cubic(anim_progress(now, a->t0 + 1100, 700)) * alpha;
    draw_centered(&a->scr, y + 2, S("deepseek, in your terminal"),
                  STYLE_FG(color_mix(THEME_FAINT, THEME_TERTIARY, k)));
}

static void draw_splash(app *a, int height, uint64_t now) {
    double alpha = splash_alpha(a, now);
    if (alpha <= 0.0 && a->splash_out) return;
    double t = (double)(now - a->t0) / 1000.0;
    int wcols = MIN(a->scr.cols - 2 * MARGIN, 46);
    int wrows = MIN(12, height - 6);
    if (wrows >= 6 && wcols >= 24) {
        int block = wrows + 4;
        int top = MAX(0, (height - block) / 2 - 1);
        /* the whale rises gently into place as it materializes */
        int rise =
            (int)lround((1.0 - ease_out_cubic(anim_progress(now, a->t0, SPLASH_IN_MS))) * 2.0);
        whale_draw(&a->scr, (a->scr.cols - wcols) / 2, top + rise, wcols, wrows, t, alpha);
        draw_title(a, top + wrows + 1, now, alpha);
    } else if (height >= 3) {
        draw_title(a, height / 2 - 1, now, alpha);
    }
}

/* "thinking", with a soft highlight sweeping across it. */
static void draw_shimmer(app *a, const row *r, int y, uint64_t now) {
    static const char word[] = "thinking";
    double t = (double)(now - r->since) / 1000.0;
    double head = fmod(t * 9.0, (double)sizeof(word) + 8.0) - 4.0;
    int x = r->x;
    for (int i = 0; i < (int)sizeof(word) - 1; i++) {
        double d = i - head;
        uint32_t c = color_mix(THEME_TERTIARY, THEME_ACCENT_HI, exp(-d * d / 3.0));
        screen_put(&a->scr, x++, y, str_make(&word[i], 1), 1, STYLE_FG(c));
    }
    if (r->text.n) screen_text(&a->scr, x + 3, y, r->text, STYLE_FG(THEME_TERTIARY), a->scr.cols);
}

static void draw_transcript(app *a, int height, uint64_t now) {
    int width = a->scr.cols - 2 * MARGIN - 2;
    a->page = height;
    if (width < 8 || height < 1) return;
    a->nrows = 0;
    for (size_t i = 0; i < a->nentries; i++) {
        if (i) add_row(a, (row){.text = S("")});
        layout_entry(a, &a->entries[i], width, now);
    }
    int total = (int)a->nrows;
    a->scroll = CLAMP(a->scroll, 0, MAX(0, total - height));
    int first = total - height - a->scroll; /* top visible row; negative leaves space above */
    for (int i = MAX(first, 0); i < total; i++) {
        const row *r = &a->rows[i];
        int y = i - first;
        if (r->mark.n) screen_text(&a->scr, MARGIN, y, r->mark, r->mark_st, r->x);
        int end = r->x, max_x = a->scr.cols - MARGIN;
        if (r->kind == LINE_SHIMMER)
            draw_shimmer(a, r, y, now);
        else if (r->kind == LINE_RICH)
            end = rdoc_draw_line(r->doc, r->line, &a->scr, r->x, y, max_x);
        else
            end = screen_text(&a->scr, r->x, y, r->text, r->st, max_x);
        if (r->cursor) screen_put(&a->scr, end, y, S("▍"), 1, STYLE_FG(THEME_ACCENT));
    }
    if (a->scroll > 0)
        screen_put(&a->scr, a->scr.cols - MARGIN - 1, height - 1, S("↓"), 1,
                   STYLE_FG(THEME_ACCENT));
}

static void draw_hairline(app *a, int y, uint64_t now) {
    int span = a->scr.cols - 2 * MARGIN;
    double k = ease_out_expo(anim_progress(now, a->t0 + 250, 900));
    int half = (int)lround(span / 2.0 * k);
    int mid = MARGIN + span / 2;
    for (int x = mid - half; x < mid + half; x++)
        screen_put(&a->scr, x, y, S("─"), 1, STYLE_FG(THEME_HAIRLINE));
}

static void draw_input(app *a, int y) {
    screen *s = &a->scr;
    screen_put(s, MARGIN, y, S("›"), 1, (style){THEME_ACCENT, COLOR_DEFAULT, ATTR_BOLD});
    int x0 = MARGIN + 2, field = s->cols - x0 - MARGIN;
    if (field < 4) return;
    str text = editor_text(&a->ed);
    if (!text.n) {
        screen_text(s, x0, y, S("Ask anything"), STYLE_FG(THEME_TERTIARY), x0 + field);
        screen_set_cursor(s, x0, y, true);
        return;
    }
    /* horizontal scroll so the cursor stays in view; newlines show as ↵ */
    int cur_col = 0, col = 0;
    for (size_t i = 0; i < text.n;) {
        if (i == a->ed.cursor) cur_col = col;
        int w;
        size_t k = utf8_grapheme(text, i, &w);
        col += text.p[i] == '\n' ? 1 : w;
        i += k;
    }
    if (a->ed.cursor >= text.n) cur_col = col;
    if (cur_col < a->input_scroll) a->input_scroll = cur_col;
    if (cur_col - a->input_scroll >= field) a->input_scroll = cur_col - field + 1;

    col = 0;
    for (size_t i = 0; i < text.n;) {
        int w;
        size_t k = utf8_grapheme(text, i, &w);
        str g = str_sub(text, i, i + k);
        style st = STYLE_FG(THEME_TEXT);
        if (g.p[0] == '\n') {
            g = S("↵");
            w = 1;
            st = STYLE_FG(THEME_TERTIARY);
        }
        int x = col - a->input_scroll;
        if (x >= 0 && x + w <= field) screen_put(s, x0 + x, y, g, w, st);
        col += w;
        i += k;
    }
    screen_set_cursor(s, x0 + cur_col - a->input_scroll, y, true);
}

static void fmt_tokens(long n, char *out, size_t size) {
    if (n < 1000)
        snprintf(out, size, "%ld", n);
    else if (n < 100000)
        snprintf(out, size, "%.1fk", (double)n / 1000.0);
    else
        snprintf(out, size, "%ldk", n / 1000);
}

static void draw_status(app *a, int y) {
    screen *s = &a->scr;
    style dim = STYLE_FG(THEME_TERTIARY);
    int x = screen_text(s, MARGIN, y, str_from(a->cfg->model), dim, s->cols);
    if (a->cfg->thinking == DS_THINK_OFF) screen_text(s, x, y, S(" · no thinking"), dim, s->cols);
    if (!a->api) screen_text(s, x, y, S(" · no api key"), STYLE_FG(THEME_ERROR), s->cols);

    char right[96];
    if (a->stream) {
        snprintf(right, sizeof(right), "esc to stop");
    } else if (a->have_usage) {
        char tok[16];
        fmt_tokens(a->last_usage.prompt + a->last_usage.completion, tok, sizeof(tok));
        snprintf(right, sizeof(right), "%s tokens · $%.*f", tok, a->spent < 0.01 ? 4 : 2, a->spent);
    } else {
        snprintf(right, sizeof(right), "⏎ send   ⌃C quit");
    }
    str r = str_from(right);
    screen_text(s, s->cols - MARGIN - utf8_width(r), y, r, dim, s->cols);
}

static void draw_keys(app *a) {
    screen *s = &a->scr;
    screen_text(s, MARGIN, 1, S("key events"), (style){THEME_TEXT, COLOR_DEFAULT, ATTR_BOLD},
                s->cols);
    screen_text(s, MARGIN, 2, S("press keys to see how they decode   ⌃Q quit"),
                STYLE_FG(THEME_TERTIARY), s->cols);
    int rows = s->rows - 5;
    size_t shown = MIN(a->nkeys, (size_t)MAX(rows, 0));
    for (size_t i = 0; i < shown; i++) {
        const char *line = a->keylog[(a->nkeys - shown + i) % ARRAY_LEN(a->keylog)];
        style st = STYLE_FG(i + 1 == shown ? THEME_ACCENT_HI : THEME_SECONDARY);
        screen_text(s, MARGIN, 4 + (int)i, str_from(line), st, s->cols);
    }
}

static void render(app *a) {
    uint64_t now = loop_now();
    screen *s = &a->scr;
    arena_reset(&a->frame);
    screen_clear(s);
    if (a->opts.debug_keys) {
        draw_keys(a);
    } else if (s->cols < 32 || s->rows < 8) {
        draw_centered(s, s->rows / 2, S("make me a little bigger"), STYLE_FG(THEME_TERTIARY));
    } else {
        int status_y = s->rows - 1, input_y = s->rows - 2, line_y = s->rows - 3;
        int content = line_y - 1;
        if (!splash_gone(a, now)) draw_splash(a, content, now);
        if (a->nentries) draw_transcript(a, content, now);
        draw_hairline(a, line_y, now);
        draw_input(a, input_y);
        draw_status(a, status_y);
    }
    buf_clear(&a->out);
    screen_flush(s, &a->out);
    term_write(a->out.data, a->out.len);
}

/* ---- frame scheduling ----------------------------------------------------- */

static void on_frame(loop *l, void *ud) {
    UNUSED(l);
    app *a = ud;
    a->frame_timer = 0;
    a->last_frame = loop_now();
    render(a);
    if (animating(a, a->last_frame)) request_frame(a, moving_fast(a, a->last_frame));
}

/* Coalesce redraw requests; a fast request can pull a calm one forward. */
static void request_frame(app *a, bool fast) {
    uint64_t now = loop_now();
    uint64_t due = a->last_frame + (fast ? FRAME_FAST_MS : FRAME_CALM_MS);
    if (due < now) due = now;
    if (a->frame_timer) {
        if (a->frame_due <= due) return;
        loop_cancel(a->loop, a->frame_timer);
    }
    a->frame_due = due;
    a->frame_timer = loop_timer(a->loop, due - now, 0, on_frame, a);
}

/* ---- input ---------------------------------------------------------------- */

static void submit(app *a) {
    str text = editor_text(&a->ed);
    if (!text.n || a->stream) return;
    if (!a->splash_out) a->splash_out = loop_now();
    add_entry(a, ENTRY_USER, text);
    if (!a->api) {
        add_entry(a, ENTRY_NOTE, S("Set DEEPSEEK_API_KEY to start talking to DeepSeek."));
    } else {
        push_history(a, ds_message_text(DS_USER, text));
        start_reply(a);
    }
    editor_clear(&a->ed);
    a->input_scroll = 0;
}

static void handle_debug_key(app *a, const input_event *ev) {
    if (ev->kind == INPUT_KEY && ev->key == KEY_CHAR && ev->cp == 'q' && ev->mods == MOD_CTRL) {
        loop_stop(a->loop);
        return;
    }
    char *slot = a->keylog[a->nkeys++ % ARRAY_LEN(a->keylog)];
    input_describe(ev, slot, sizeof(a->keylog[0]));
}

static void handle_event(app *a, const input_event *ev) {
    if (a->opts.debug_keys) {
        handle_debug_key(a, ev);
        return;
    }
    if (ev->kind == INPUT_KEY && ev->key == KEY_CHAR && ev->mods == MOD_CTRL) {
        switch (ev->cp) {
        case 'c':
            if (!editor_empty(&a->ed))
                editor_clear(&a->ed);
            else if (a->stream)
                stop_reply(a);
            else
                loop_stop(a->loop);
            return;
        case 'd':
            if (editor_empty(&a->ed)) {
                loop_stop(a->loop);
                return;
            }
            editor_delete(&a->ed);
            return;
        case 'l': screen_invalidate(&a->scr); return;
        case 'z':
            term_suspend();
            screen_invalidate(&a->scr);
            return;
        default: break;
        }
    }
    if (ev->kind == INPUT_KEY) {
        switch (ev->key) {
        case KEY_ESCAPE:
            if (a->stream) stop_reply(a);
            return;
        case KEY_PAGE_UP: a->scroll += MAX(1, a->page - 2); return;
        case KEY_PAGE_DOWN: a->scroll = MAX(0, a->scroll - MAX(1, a->page - 2)); return;
        case KEY_ENTER:
            if (!(ev->mods & (MOD_SHIFT | MOD_ALT))) {
                submit(a);
                return;
            }
            break;
        default: break;
        }
    }
    editor_handle(&a->ed, ev);
}

static void drain_input(app *a, bool flush) {
    input_event ev;
    while (input_next(&a->in, &ev, flush))
        handle_event(a, &ev);
    loop_cancel(a->loop, a->esc_timer);
    a->esc_timer = 0;
    if (input_pending(&a->in))
        a->esc_timer = loop_timer(a->loop, ESC_TIMEOUT_MS, 0, on_esc_timeout, a);
    request_frame(a, true);
}

static void on_esc_timeout(loop *l, void *ud) {
    UNUSED(l);
    app *a = ud;
    a->esc_timer = 0;
    drain_input(a, true);
}

static void on_stdin(loop *l, int fd, int events, void *ud) {
    UNUSED(events);
    app *a = ud;
    char chunk[4096];
    ssize_t n = read(fd, chunk, sizeof(chunk));
    if (n < 0) {
        if (errno == EINTR || errno == EAGAIN) return;
        die("read: %s", strerror(errno));
    }
    if (n == 0) { /* readable with nothing to read: the terminal hung up */
        loop_stop(l);
        return;
    }
    input_feed(&a->in, chunk, (size_t)n);
    drain_input(a, false);
}

/* ---- signals and lifecycle ----------------------------------------------- */

static void on_resize(loop *l, int signo, void *ud) {
    UNUSED(l);
    UNUSED(signo);
    app *a = ud;
    term_size sz = term_get_size();
    screen_resize(&a->scr, sz.cols, sz.rows);
    request_frame(a, true);
}

static void on_quit_signal(loop *l, int signo, void *ud) {
    UNUSED(signo);
    UNUSED(ud);
    loop_stop(l);
}

int app_run(const app_options *opts) {
    if (!term_open()) {
        fputs("dsk: needs an interactive terminal\n", stderr);
        return 1;
    }
    app a;
    memset(&a, 0, sizeof(a));
    a.opts = *opts;
    a.cfg = opts->config;
    a.loop = loop_new();
    a.t0 = loop_now();
    arena_init(&a.frame, 16 * 1024);
    input_init(&a.in);
    editor_init(&a.ed);
    term_size sz = term_get_size();
    screen_init(&a.scr, sz.cols, sz.rows, term_get_caps()->truecolor);
    if (a.cfg->api_key)
        a.api = ds_client_new(a.loop, &(ds_config){a.cfg->api_key, a.cfg->base_url, 0, 0});

    loop_watch(a.loop, term_input_fd(), LOOP_READ, on_stdin, &a);
    loop_on_signal(a.loop, SIGWINCH, on_resize, &a);
    loop_on_signal(a.loop, SIGTERM, on_quit_signal, &a);
    loop_on_signal(a.loop, SIGHUP, on_quit_signal, &a);
    loop_on_signal(a.loop, SIGINT, on_quit_signal, &a);
    request_frame(&a, true);
    loop_run(a.loop);

    term_close();
    ds_client_free(a.api);
    loop_free(a.loop);
    for (size_t i = 0; i < a.nentries; i++) {
        buf_free(&a.entries[i].text);
        buf_free(&a.entries[i].reasoning);
        rdoc_free(&a.entries[i].md);
    }
    free(a.entries);
    free(a.rows);
    for (size_t i = 0; i < a.nhistory; i++)
        ds_message_free(&a.history[i]);
    free(a.history);
    arena_free(&a.frame);
    screen_free(&a.scr);
    editor_free(&a.ed);
    input_free(&a.in);
    buf_free(&a.out);
    return 0;
}

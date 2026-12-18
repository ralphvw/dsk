#include "app/app.h"

#include "agent/agent.h"
#include "api/pricing.h"
#include "app/pulse.h"
#include "app/transcript.h"
#include "core/utf8.h"
#include "loop/loop.h"
#include "term/input.h"
#include "term/term.h"
#include "ui/editor.h"
#include "ui/screen.h"
#include "ui/theme.h"
#include "ui/whale.h"

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define ESC_TIMEOUT_MS   25
#define FRAME_FAST_MS    16 /* something is moving quickly */
#define FRAME_CALM_MS    33 /* steady motion: thinking, a working tool */
#define FRAME_AMBIENT_MS 50 /* only the background pulse */
#define SPLASH_IN_MS     1100
#define SPLASH_OUT_MS    520
#define MARGIN           UI_MARGIN

typedef struct {
    loop *loop;
    screen scr;
    input_decoder in;
    editor ed;
    buf out;
    app_options opts;
    const dsk_config *cfg;
    transcript tr;
    pulse pulse;
    bool focused;

    uint64_t t0;
    uint64_t last_frame;
    uint64_t frame_due;
    loop_timer_id frame_timer;
    loop_timer_id esc_timer;

    ds_client *api;
    agent *agent;
    size_t live; /* the assistant entry being streamed, or SIZE_MAX */
    size_t tool; /* the tool entry being worked on, or SIZE_MAX */
    ds_usage last_usage;
    bool have_usage;
    double spent;  /* USD this session */
    bool declined; /* the user said no: invite them to say what instead */

    uint64_t splash_out;    /* when the splash began leaving; 0 while it stays */
    int splash_x, splash_y; /* the whale's middle, where its pings start */
    int input_scroll;

    char keylog[32][64];
    size_t nkeys;
} app;

static void request_frame(app *a, bool fast);
static void on_esc_timeout(loop *l, void *ud);

/* ---- state helpers ------------------------------------------------------ */

static bool busy(const app *a) {
    return a->agent && agent_busy(a->agent);
}

static entry *live_entry(app *a) {
    return a->live < a->tr.n ? &a->tr.entries[a->live] : NULL;
}

static entry *tool_entry(app *a) {
    return a->tool < a->tr.n ? &a->tr.entries[a->tool] : NULL;
}

static bool waiting_for_words(app *a) {
    entry *e = live_entry(a);
    return e && e->live && !e->text.len;
}

static double splash_alpha(const app *a, uint64_t now) {
    double in = ease_out_cubic(anim_progress(now, a->t0 + 120, SPLASH_IN_MS));
    if (!a->splash_out) return in;
    return in * (1.0 - ease_in_out_cubic(anim_progress(now, a->splash_out, SPLASH_OUT_MS)));
}

static bool splash_gone(const app *a, uint64_t now) {
    return a->splash_out && now >= a->splash_out + SPLASH_OUT_MS;
}

static bool ambient(const app *a) {
    return a->cfg->motion && a->focused && !a->opts.debug_keys;
}

/* How soon the next frame is wanted, or 0 for not until something happens. */
static uint64_t frame_interval(app *a, uint64_t now) {
    if (a->opts.debug_keys) return 0;
    bool intro = now < a->t0 + SPLASH_IN_MS + 900;
    bool leaving = a->splash_out && !splash_gone(a, now);
    if (intro || leaving || transcript_fading(&a->tr, now) || waiting_for_words(a))
        return FRAME_FAST_MS;
    entry *t = tool_entry(a);
    if (t && t->tstate == TOOL_RUNNING) return FRAME_CALM_MS;
    if (!splash_gone(a, now)) return FRAME_CALM_MS; /* the whale swims */
    return ambient(a) ? FRAME_AMBIENT_MS : 0;
}

static void leave_splash(app *a) {
    if (!a->splash_out) a->splash_out = loop_now();
}

/* ---- agent events ---------------------------------------------------------- */

static void add_usage(app *a, const ds_usage *u) {
    a->last_usage = *u;
    a->have_usage = true;
    double cost = ds_cost(a->cfg->model, u, time(NULL));
    if (cost > 0) a->spent += cost;
}

static const char *question_for(const tool_plan *p) {
    if (!strcmp(p->verb, "Run")) return "Run this command?";
    if (!strcmp(p->verb, "Edit")) return "Make this edit?";
    if (!strcmp(p->verb, "Write")) return "Replace this file?";
    if (!strcmp(p->verb, "Create")) return "Create this file?";
    return "Allow access outside the project?";
}

static void open_prompt(app *a, const tool_plan *p) {
    ask_prompt *q = &a->tr.ask;
    *q = (ask_prompt){.active = true, .entry = a->tool};
    snprintf(q->question, sizeof(q->question), "%s", question_for(p));
    snprintf(q->options[q->count++], sizeof(q->options[0]), "Yes");
    if (p->allow_label.len)
        snprintf(q->options[q->count++], sizeof(q->options[0]), "Yes, and don't ask again for %s",
                 p->allow_label.data);
    snprintf(q->options[q->count++], sizeof(q->options[0]), "No, and tell dsk what to do instead");
}

static void on_agent(const ag_event *ev, void *ud) {
    app *a = ud;
    uint64_t now = loop_now();
    entry *e = live_entry(a);
    switch (ev->kind) {
    case AG_STEP:
        e = transcript_add(&a->tr, ENTRY_ASSISTANT, S(""), now);
        e->live = true;
        e->think_start = now;
        a->live = a->tr.n - 1;
        break;
    case AG_REASONING:
        if (!e) break;
        buf_append_str(&e->reasoning, ev->text);
        e->status[0] = '\0';
        break;
    case AG_CONTENT:
        if (!e) break;
        if (!e->think_end) e->think_end = now;
        buf_append_str(&e->text, ev->text);
        e->status[0] = '\0';
        break;
    case AG_RETRY:
        if (e)
            snprintf(e->status, sizeof(e->status), "reconnecting in %.0fs · %d of %d",
                     ceil((double)ev->delay_ms / 1000.0), ev->attempt, ev->max_attempts);
        break;
    case AG_STEP_DONE:
        if (ev->usage) add_usage(a, ev->usage);
        if (!e) break;
        e->live = false;
        if (!e->think_end) e->think_end = now;
        if (strcmp(ev->finish_reason, "stop") != 0 && strcmp(ev->finish_reason, "tool_calls") != 0)
            snprintf(e->status, sizeof(e->status), "stopped early: %s", ev->finish_reason);
        if (!e->text.len && !e->reasoning.len && !e->status[0] && a->live == a->tr.n - 1)
            transcript_drop_last(&a->tr); /* a silent step straight to tools */
        a->live = SIZE_MAX;
        break;
    case AG_TOOL: {
        const tool_plan *p = tool_plan_of(ev->job);
        entry *t = transcript_add(&a->tr, ENTRY_TOOL, S(""), now);
        snprintf(t->verb, sizeof(t->verb), "%s", p->verb);
        buf_append_str(&t->subject, buf_str(&p->subject));
        t->tstate = TOOL_PLANNED;
        a->tool = a->tr.n - 1;
        break;
    }
    case AG_ASK: {
        entry *t = tool_entry(a);
        const tool_plan *p = tool_plan_of(ev->job);
        if (!t) break;
        t->tstate = TOOL_ASKING;
        /* the command is already in the header line; only show it again if it's long */
        bool same = !strcmp(p->verb, "Run") && !memchr(p->preview.data, '\n', p->preview.len);
        entry_set_detail(t, same ? TOOL_SHOW_NONE : p->show, buf_str(&p->preview), p->lang);
        open_prompt(a, p);
        a->tr.scroll = 0;
        break;
    }
    case AG_TOOL_RUN: {
        entry *t = tool_entry(a);
        a->tr.ask.active = false;
        if (!t) break;
        t->tstate = TOOL_RUNNING;
        t->tool_start = now;
        entry_set_detail(t, TOOL_SHOW_NONE, S(""), NULL);
        break;
    }
    case AG_TOOL_DONE: {
        entry *t = tool_entry(a);
        a->tr.ask.active = false;
        if (!t) break;
        const tool_result *r = tool_result_of(ev->job);
        t->tool_end = now;
        bool refused = t->tstate != TOOL_RUNNING && r->is_error; /* never ran */
        t->tstate = refused ? TOOL_DECLINED : r->is_error ? TOOL_FAILED : TOOL_DONE;
        if (t->tstate == TOOL_FAILED && !r->summary.len) buf_puts(&t->text, "failed");
        buf_append_str(&t->text, buf_str(&r->summary));
        entry_set_detail(t, refused ? TOOL_SHOW_NONE : r->show, buf_str(&r->detail), r->lang);
        a->tool = SIZE_MAX;
        break;
    }
    case AG_ERROR:
        if (e && e->live && !e->text.len && !e->reasoning.len) {
            e->kind = ENTRY_ERROR; /* the reply never came: say why in its place */
            e->live = false;
            buf_append_str(&e->text, ev->text);
        } else {
            if (e) e->live = false;
            transcript_add(&a->tr, ENTRY_ERROR, ev->text, now);
        }
        a->live = SIZE_MAX;
        break;
    case AG_DONE:
        if (e && e->live) { /* stopped mid-reply */
            e->live = false;
            e->interrupted = true;
            e->status[0] = '\0';
            if (!e->think_end) e->think_end = now;
        }
        a->live = a->tool = SIZE_MAX;
        a->tr.ask.active = false;
        a->declined = ev->reason == AG_END_DECLINED;
        if (ev->reason == AG_END_LIMIT)
            transcript_add(&a->tr, ENTRY_NOTE,
                           S("Stopped after a long run of tool calls. Say \"go on\" to continue."),
                           now);
        break;
    }
    request_frame(a, true);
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
    a->splash_x = a->scr.cols / 2;
    a->splash_y = height / 2;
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
        a->splash_y = top + wrows / 2;
        draw_title(a, top + wrows + 1, now, alpha);
    } else if (height >= 3) {
        draw_title(a, height / 2 - 1, now, alpha);
    }
}

static void draw_frame_line(app *a, int y, uint64_t now) {
    int span = a->scr.cols - 2 * MARGIN;
    double k = ease_out_expo(anim_progress(now, a->t0 + 250, 900));
    int half = (int)lround(span / 2.0 * k);
    int mid = MARGIN + span / 2;
    for (int x = mid - half; x < mid + half; x++) {
        uint32_t c =
            a->cfg->motion ? pulse_frame_color(&a->pulse, x, mid, span / 2, now) : THEME_HAIRLINE;
        screen_put(&a->scr, x, y, S("─"), 1, STYLE_FG(c));
    }
}

static void draw_input(app *a, int y) {
    screen *s = &a->scr;
    bool asking = a->tr.ask.active;
    style mark = {asking ? THEME_TERTIARY : THEME_ACCENT, COLOR_DEFAULT, ATTR_BOLD};
    screen_put(s, MARGIN, y, S("›"), 1, mark);
    int x0 = MARGIN + 2, field = s->cols - x0 - MARGIN;
    if (field < 4) return;
    str text = editor_text(&a->ed);
    if (!text.n) {
        str hint = asking        ? S("Choose above")
                   : a->declined ? S("Tell dsk what to do instead")
                                 : S("Ask anything");
        screen_text(s, x0, y, hint, STYLE_FG(THEME_TERTIARY), x0 + field);
        screen_set_cursor(s, x0, y, !asking);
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
    screen_set_cursor(s, x0 + cur_col - a->input_scroll, y, !asking);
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
    if (a->tr.ask.active) {
        snprintf(right, sizeof(right), "↑↓ choose   ⏎ confirm   esc no");
    } else if (busy(a)) {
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
    screen_clear(s);
    if (a->opts.debug_keys) {
        draw_keys(a);
    } else if (s->cols < 32 || s->rows < 10) {
        draw_centered(s, s->rows / 2, S("make me a little bigger"), STYLE_FG(THEME_TERTIARY));
    } else {
        /* frame lines above and below the input, the status line under it all */
        int status_y = s->rows - 1, under_y = s->rows - 2, input_y = s->rows - 3;
        int over_y = s->rows - 4, content = over_y - 1;
        if (!splash_gone(a, now)) draw_splash(a, content, now);
        /* the pings travel only through the open water above the conversation */
        int open = a->tr.n ? transcript_draw(&a->tr, s, content, now) - 1 : content;
        if (a->cfg->motion) {
            pulse_update(&a->pulse, now, busy(a), input_y);
            /* pings come from the whale while it's there, then from where you type */
            double k = splash_alpha(a, now);
            double ox = lerp(s->cols / 2.0, a->splash_x, k), oy = lerp(input_y, a->splash_y, k);
            pulse_draw_rings(&a->pulse, s, 0, open, ox, oy, now);
        }
        draw_frame_line(a, over_y, now);
        draw_input(a, input_y);
        draw_frame_line(a, under_y, now);
        draw_status(a, status_y);
    }
    buf_clear(&a->out);
    screen_flush(s, &a->out);
    term_write(a->out.data, a->out.len);
}

/* ---- frame scheduling ----------------------------------------------------- */

static void on_frame(loop *l, void *ud);

/* Coalesce redraw requests; a sooner request pulls a later one forward. */
static void schedule_after(app *a, uint64_t interval) {
    uint64_t now = loop_now();
    uint64_t due = a->last_frame + interval;
    if (due < now) due = now;
    if (a->frame_timer) {
        if (a->frame_due <= due) return;
        loop_cancel(a->loop, a->frame_timer);
    }
    a->frame_due = due;
    a->frame_timer = loop_timer(a->loop, due - now, 0, on_frame, a);
}

static void on_frame(loop *l, void *ud) {
    UNUSED(l);
    app *a = ud;
    a->frame_timer = 0;
    a->last_frame = loop_now();
    render(a);
    uint64_t next = frame_interval(a, a->last_frame);
    if (next) schedule_after(a, next);
}

static void request_frame(app *a, bool fast) {
    schedule_after(a, fast ? FRAME_FAST_MS : FRAME_CALM_MS);
}

/* ---- input ---------------------------------------------------------------- */

static void submit(app *a) {
    str text = editor_text(&a->ed);
    if (!text.n || busy(a)) return;
    leave_splash(a);
    uint64_t now = loop_now();
    transcript_add(&a->tr, ENTRY_USER, text, now);
    a->declined = false;
    if (!a->agent)
        transcript_add(&a->tr, ENTRY_NOTE, S("Set DEEPSEEK_API_KEY to start talking to DeepSeek."),
                       now);
    else
        agent_send(a->agent, text);
    editor_clear(&a->ed);
    a->input_scroll = 0;
}

static void answer(app *a, int choice) {
    ask_prompt *q = &a->tr.ask;
    if (!q->active) return;
    bool last = choice == q->count - 1;
    ag_answer ans = last ? AG_DENY : (choice == 1 ? AG_ALLOW_SESSION : AG_ALLOW);
    q->active = false;
    agent_answer(a->agent, ans);
}

/* Keys while the permission prompt is up. */
static bool handle_prompt_key(app *a, const input_event *ev) {
    ask_prompt *q = &a->tr.ask;
    if (!q->active || ev->kind != INPUT_KEY) return false;
    switch (ev->key) {
    case KEY_UP: q->choice = (q->choice + q->count - 1) % q->count; return true;
    case KEY_DOWN:
    case KEY_TAB: q->choice = (q->choice + 1) % q->count; return true;
    case KEY_ENTER: answer(a, q->choice); return true;
    case KEY_ESCAPE: answer(a, q->count - 1); return true;
    case KEY_CHAR:
        if (ev->mods & (MOD_CTRL | MOD_ALT)) return false;
        if (ev->cp == 'y')
            answer(a, 0);
        else if (ev->cp == 'a' && q->count == 3)
            answer(a, 1);
        else if (ev->cp == 'n')
            answer(a, q->count - 1);
        else if (ev->cp >= '1' && ev->cp < (uint32_t)('1' + q->count))
            answer(a, (int)(ev->cp - '1'));
        return true; /* other letters don't fall through to the input */
    default: return false;
    }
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
    if (ev->kind == INPUT_FOCUS_IN || ev->kind == INPUT_FOCUS_OUT) {
        a->focused = ev->kind == INPUT_FOCUS_IN; /* in the background, the pulse rests */
        return;
    }
    if (a->opts.debug_keys) {
        handle_debug_key(a, ev);
        return;
    }
    if (handle_prompt_key(a, ev)) return;
    if (ev->kind == INPUT_KEY && ev->key == KEY_CHAR && ev->mods == MOD_CTRL) {
        switch (ev->cp) {
        case 'c':
            if (!editor_empty(&a->ed))
                editor_clear(&a->ed);
            else if (busy(a))
                agent_cancel(a->agent);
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
            if (busy(a)) agent_cancel(a->agent);
            return;
        case KEY_PAGE_UP: a->tr.scroll += MAX(1, a->tr.page - 2); return;
        case KEY_PAGE_DOWN: a->tr.scroll = MAX(0, a->tr.scroll - MAX(1, a->tr.page - 2)); return;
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
    a.focused = true;
    a.live = a.tool = SIZE_MAX;
    transcript_init(&a.tr);
    a.tr.motion = a.cfg->motion;
    pulse_init(&a.pulse, a.t0);
    input_init(&a.in);
    editor_init(&a.ed);
    term_size sz = term_get_size();
    screen_init(&a.scr, sz.cols, sz.rows, term_get_caps()->truecolor);
    if (a.cfg->api_key) {
        a.api = ds_client_new(a.loop, &(ds_config){a.cfg->api_key, a.cfg->base_url, 0, 0});
        agent_config ac = {
            .loop = a.loop,
            .client = a.api,
            .params = config_params(a.cfg),
            .cwd = ".",
            .policy = AG_ASK_USER,
        };
        a.agent = agent_new(&ac, on_agent, &a);
    }

    loop_watch(a.loop, term_input_fd(), LOOP_READ, on_stdin, &a);
    loop_on_signal(a.loop, SIGWINCH, on_resize, &a);
    loop_on_signal(a.loop, SIGTERM, on_quit_signal, &a);
    loop_on_signal(a.loop, SIGHUP, on_quit_signal, &a);
    loop_on_signal(a.loop, SIGINT, on_quit_signal, &a);
    request_frame(&a, true);
    loop_run(a.loop);

    term_close();
    agent_free(a.agent); /* stops a running command before anything else goes */
    ds_client_free(a.api);
    loop_free(a.loop);
    transcript_free(&a.tr);
    screen_free(&a.scr);
    editor_free(&a.ed);
    input_free(&a.in);
    buf_free(&a.out);
    return 0;
}

#include "app/app.h"

#include "core/utf8.h"
#include "loop/loop.h"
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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ESC_TIMEOUT_MS 25
#define FRAME_FAST_MS  16 /* while something is moving quickly */
#define FRAME_CALM_MS  33 /* ambient motion only */
#define FADE_IN_MS     320
#define SPLASH_IN_MS   1100
#define SPLASH_OUT_MS  520
#define MARGIN         2

typedef enum { ROLE_USER, ROLE_NOTE } role;

typedef struct {
    role who;
    char *text;
    size_t len;
    uint64_t born;
} message;

typedef struct {
    loop *loop;
    screen scr;
    input_decoder in;
    editor ed;
    buf out;
    app_options opts;

    uint64_t t0;
    uint64_t last_frame;
    uint64_t frame_due;
    loop_timer_id frame_timer;
    loop_timer_id esc_timer;
    loop_timer_id reply_timer;

    message *msgs;
    size_t nmsgs, capmsgs;

    uint64_t splash_out; /* when the splash began leaving; 0 while it stays */
    bool thinking;
    uint64_t thinking_since;
    int input_scroll;

    char keylog[32][64];
    size_t nkeys;
} app;

static void request_frame(app *a, bool fast);
static void on_esc_timeout(loop *l, void *ud);

/* ---- state helpers ------------------------------------------------------ */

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
    if (a->nmsgs && now < a->msgs[a->nmsgs - 1].born + FADE_IN_MS) return true;
    return false;
}

static bool animating(const app *a, uint64_t now) {
    if (a->opts.debug_keys) return false;
    return !splash_gone(a, now) || a->thinking || moving_fast(a, now);
}

static void add_message(app *a, role who, str text) {
    ARRAY_GROW(a->msgs, a->capmsgs, a->nmsgs + 1);
    a->msgs[a->nmsgs++] = (message){who, xstrndup(text.p, text.n), text.n, loop_now()};
}

/* ---- drawing ------------------------------------------------------------ */

static void draw_centered(screen *s, int y, str text, style st) {
    int w = utf8_width(text);
    screen_text(s, (s->cols - w) / 2, y, text, st, s->cols);
}

static void draw_title(app *a, int y, uint64_t now, double alpha) {
    static const char word[] = "fathom";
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

static void draw_thinking(app *a, int y, uint64_t now) {
    static const char word[] = "thinking";
    double t = (double)(now - a->thinking_since) / 1000.0;
    double head = fmod(t * 9.0, (double)sizeof(word) + 8.0) - 4.0;
    for (int i = 0; i < (int)sizeof(word) - 1; i++) {
        double d = i - head;
        uint32_t c = color_mix(THEME_TERTIARY, THEME_ACCENT_HI, exp(-d * d / 3.0));
        screen_put(&a->scr, MARGIN + 2 + i, y, str_make(&word[i], 1), 1, STYLE_FG(c));
    }
}

typedef struct {
    str lines[512];
    int n;
} line_list;

static void collect_line(str line, void *ud) {
    line_list *l = ud;
    if (l->n < (int)ARRAY_LEN(l->lines)) l->lines[l->n++] = line;
}

static void draw_transcript(app *a, int height, uint64_t now) {
    int width = a->scr.cols - 2 * MARGIN - 2;
    if (width < 8 || height < 2) return;
    int reserve = a->thinking ? 2 : 0;
    int y = height - 1 - reserve;
    /* newest at the bottom, walking upwards until the space runs out */
    for (size_t m = a->nmsgs; m-- > 0 && y >= 0;) {
        const message *msg = &a->msgs[m];
        line_list lines;
        lines.n = 0;
        text_wrap(str_make(msg->text, msg->len), width, collect_line, &lines);
        double k = ease_out_cubic(anim_progress(now, msg->born, FADE_IN_MS));
        uint32_t fg = msg->who == ROLE_USER ? THEME_TEXT : THEME_SECONDARY;
        style st = STYLE_FG(color_mix(THEME_FAINT, fg, k));
        int top = y - lines.n + 1;
        for (int i = lines.n - 1; i >= 0; i--, y--) {
            if (y < 0) break;
            screen_text(&a->scr, MARGIN + 2, y, lines.lines[i], st, a->scr.cols - MARGIN);
        }
        if (msg->who == ROLE_USER && top >= 0)
            screen_text(&a->scr, MARGIN, top, S("›"),
                        STYLE_FG(color_mix(THEME_FAINT, THEME_TERTIARY, k)), a->scr.cols);
        y--; /* blank line between messages */
    }
    if (a->thinking) draw_thinking(a, height - 1, now);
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

static void draw_status(app *a, int y) {
    screen *s = &a->scr;
    screen_text(s, MARGIN, y, S("deepseek-chat"), STYLE_FG(THEME_TERTIARY), s->cols);
    str hint = a->thinking ? S("esc to stop") : S("⏎ send   ⌃C quit");
    int w = utf8_width(hint);
    screen_text(s, s->cols - MARGIN - w, y, hint, STYLE_FG(THEME_TERTIARY), s->cols);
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
    } else if (s->cols < 32 || s->rows < 8) {
        draw_centered(s, s->rows / 2, S("make me a little bigger"), STYLE_FG(THEME_TERTIARY));
    } else {
        int status_y = s->rows - 1, input_y = s->rows - 2, line_y = s->rows - 3;
        int content = line_y - 1;
        if (!splash_gone(a, now)) draw_splash(a, content, now);
        if (a->nmsgs || a->thinking) draw_transcript(a, content, now);
        draw_hairline(a, line_y, now);
        draw_input(a, input_y);
        draw_status(a, status_y);
    }
    buf_clear(&a->out);
    screen_flush(s, &a->out);
    term_write(a->out.data, a->out.len);
}

/* ---- frame scheduling --------------------------------------------------- */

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

/* ---- input -------------------------------------------------------------- */

static void on_reply(loop *l, void *ud) {
    UNUSED(l);
    app *a = ud;
    a->reply_timer = 0;
    a->thinking = false;
    add_message(a, ROLE_NOTE, S("Not connected yet. The DeepSeek client is the next step."));
    request_frame(a, true);
}

static void submit(app *a) {
    str text = editor_text(&a->ed);
    if (!text.n || a->thinking) return;
    uint64_t now = loop_now();
    if (!a->splash_out) a->splash_out = now;
    add_message(a, ROLE_USER, text);
    editor_clear(&a->ed);
    a->input_scroll = 0;
    a->thinking = true;
    a->thinking_since = now;
    a->reply_timer = loop_timer(a->loop, 1600, 0, on_reply, a);
}

static void stop_thinking(app *a) {
    loop_cancel(a->loop, a->reply_timer);
    a->reply_timer = 0;
    a->thinking = false;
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
            else if (a->thinking)
                stop_thinking(a);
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
    if (ev->kind == INPUT_KEY && ev->key == KEY_ESCAPE && a->thinking) {
        stop_thinking(a);
        return;
    }
    if (ev->kind == INPUT_KEY && ev->key == KEY_ENTER && !(ev->mods & (MOD_SHIFT | MOD_ALT))) {
        submit(a);
        return;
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

/* ---- signals and lifecycle --------------------------------------------- */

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
        fputs("fathom: needs an interactive terminal\n", stderr);
        return 1;
    }
    app a;
    memset(&a, 0, sizeof(a));
    a.opts = *opts;
    a.loop = loop_new();
    a.t0 = loop_now();
    input_init(&a.in);
    editor_init(&a.ed);
    term_size sz = term_get_size();
    screen_init(&a.scr, sz.cols, sz.rows, term_get_caps()->truecolor);

    loop_watch(a.loop, term_input_fd(), LOOP_READ, on_stdin, &a);
    loop_on_signal(a.loop, SIGWINCH, on_resize, &a);
    loop_on_signal(a.loop, SIGTERM, on_quit_signal, &a);
    loop_on_signal(a.loop, SIGHUP, on_quit_signal, &a);
    loop_on_signal(a.loop, SIGINT, on_quit_signal, &a);
    request_frame(&a, true);
    loop_run(a.loop);

    term_close();
    loop_free(a.loop);
    for (size_t i = 0; i < a.nmsgs; i++)
        free(a.msgs[i].text);
    free(a.msgs);
    screen_free(&a.scr);
    editor_free(&a.ed);
    input_free(&a.in);
    buf_free(&a.out);
    return 0;
}

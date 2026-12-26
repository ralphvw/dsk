#include "app/app.h"

#include "agent/agent.h"
#include "app/commands.h"
#include "app/keymap.h"
#include "app/picker.h"
#include "app/pulse.h"
#include "app/review.h"
#include "app/suggest.h"
#include "app/tasks.h"
#include "app/tips.h"
#include "app/transcript.h"
#include "app/update.h"
#include "app/usage.h"
#include "core/utf8.h"
#include "loop/loop.h"
#include "net/http.h"
#include "render/markdown.h"
#include "session/session.h"
#include "term/clipboard.h"
#include "term/input.h"
#include "term/term.h"
#include "ui/editor.h"
#include "ui/screen.h"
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

#define ESC_TIMEOUT_MS   25
#define FRAME_FAST_MS    16           /* something is moving quickly */
#define AUTO_FADE_MS     420          /* the status line's "auto" coming and going */
#define WHEEL_ROWS       3            /* rows per notch of the mouse wheel */
#define CLICK_MS         400          /* a second click this soon on the same spot makes a double */
#define TOAST_MS         1600         /* how long "Copied" stays in the status line */
#define TIP_FIRST_MS     45000        /* the first status-line tip, once dsk has settled */
#define TIP_IDLE_MS      (3 * 60000)  /* then after this long without any input */
#define TIP_EVERY_MS     (10 * 60000) /* and no more often than this while left alone */
#define TIP_RETRY_MS     15000        /* busy or mid-prompt: look again soon */
#define TIP_MS           7000         /* how long a tip stays up */
#define TIP_FADE_MS      600          /* how long it takes to fade out at the end */
#define FRAME_CALM_MS    33           /* steady motion: thinking, a working tool */
#define FRAME_AMBIENT_MS 50           /* only the background pulse */
#define SPLASH_IN_MS     1100
#define SPLASH_OUT_MS    520
#define MARGIN           UI_MARGIN
#define LIST_ROWS        8   /* the most a list above the input shows at once */
#define SHOW_MAX         400 /* messages of a resumed conversation put back on screen */
#define REVIEW_MAX_STEPS 40  /* read-only review may inspect several files */
#define UPDATE_MAX_BODY  (64u * 1024u)
#define MAX_TABS         16 /* open sessions in one window */

typedef enum { MENU_NONE, MENU_RESUME, MENU_MODEL, MENU_SESSIONS } menu_kind;

typedef struct app app;

/* One open session: its conversation, input, transcript and background tasks. */
typedef struct tab {
    app *a;
    uint64_t id;
    editor ed;
    suggester suggest;
    task_manager *tasks;
    buf pending_reviews; /* finished reviews waiting for an idle main agent */
    transcript tr;

    uint64_t t0;

    char model[64];
    const llm_provider *provider;
    llm_client *client;
    agent *agent;
    session *session;
    bool save_warned;

    size_t live; /* the entry being streamed (a reply or a compaction), or SIZE_MAX */
    size_t tool; /* the tool entry being worked on, or SIZE_MAX */
    bool have_usage;
    bool balance_pending;
    bool auto_mode;   /* tool calls run without asking */
    uint64_t auto_at; /* when it last changed, for the status line's fade */
    bool auto_told;   /* what auto mode means has been said once */
    bool declined;    /* the user said no: invite them to say what instead */

    picker slash; /* commands matching what's typed after a / */
    char slash_for[64];
    picker menu;
    menu_kind menu_kind;

    uint64_t splash_out;    /* when the splash began leaving; 0 while it stays */
    int splash_x, splash_y; /* the whale's middle, where its pings start */
    int input_scroll;
} tab;

struct app {
    loop *loop;
    screen scr;
    input_decoder in;
    buf out;
    app_options opts;
    const dsk_config *cfg;
    pulse pulse;
    bool focused;

    uint64_t last_frame;
    uint64_t frame_due;
    loop_timer_id frame_timer;
    loop_timer_id esc_timer;

    tab *tabs[MAX_TABS];
    int ntabs;
    int active;
    uint64_t next_tab_id;

    double spent; /* USD since dsk started */
    usage_totals usage;
    http_client *update_http;
    long update_status;
    buf update_body;
    char update_tag[32];
    bool update_newer; /* a newer release was seen, show it until the first message */
    bool update_seen;
    bool key_prompt;   /* first run: asking for the API key before the conversation starts */
    int content_h;     /* rows the conversation had at the last frame */
    bool dragging;     /* the mouse button is down on the conversation */
    uint64_t click_at; /* the last click, to count double and triple ones */
    int click_x, click_y, clicks;
    char toast[64]; /* a word in the status line, like "Copied" */
    uint64_t toast_at;
    bool toast_ok;     /* draw the toast in green, for good news */
    char tip[TIP_MAX]; /* a tip in the status line, or "" */
    uint64_t tip_at;
    uint32_t tip_rng;
    long tip_last; /* the tip shown last, not to repeat it right away */
    loop_timer_id tip_timer;
    unsigned tip_used; /* TIP_USED_*: features the user has already used */

    char keylog[32][64];
    size_t nkeys;
};

static void request_frame(app *a, bool fast);
static void request_suggestion(tab *t);
static void toast(app *a, const char *text);
static void start_session(tab *t);
static void on_esc_timeout(loop *l, void *ud);
static void on_agent(const ag_event *ev, void *ud);

/* ---- state helpers ------------------------------------------------------ */

static tab *cur(app *a) {
    return a->ntabs ? a->tabs[a->active] : NULL;
}

static bool busy(const tab *t) {
    return t->agent && agent_busy(t->agent);
}

static entry *live_entry(tab *t) {
    return t->live < t->tr.entries.n ? &t->tr.entries.items[t->live] : NULL;
}

static entry *tool_entry(tab *t) {
    return t->tool < t->tr.entries.n ? &t->tr.entries.items[t->tool] : NULL;
}

static bool waiting_for_words(tab *t) {
    entry *e = live_entry(t);
    return e && e->live && !e->text.len;
}

typedef struct {
    str text;
    bool accept; /* Tab inserts it into the empty editor */
} input_hint;

static input_hint input_hint_for(const tab *t) {
    if (t->a->key_prompt)
        return (input_hint){S("Paste your DeepSeek API key (hidden) · ⏎ save · esc skip"), false};
    if (t->tr.ask.active || t->menu_kind != MENU_NONE)
        return (input_hint){S("Choose above"), false};
    if (t->declined) return (input_hint){S("Tell dsk what to do instead"), false};
    str suggestion = suggester_text(&t->suggest);
    if (suggestion.n) return (input_hint){suggestion, true};
    return (input_hint){S("Ask anything"), false};
}

static double splash_alpha(const tab *t, uint64_t now) {
    double in = ease_out_cubic(anim_progress(now, t->t0 + 120, SPLASH_IN_MS));
    if (!t->splash_out) return in;
    return in * (1.0 - ease_in_out_cubic(anim_progress(now, t->splash_out, SPLASH_OUT_MS)));
}

static bool splash_gone(const tab *t, uint64_t now) {
    return t->splash_out && now >= t->splash_out + SPLASH_OUT_MS;
}

static bool ambient(const tab *t) {
    return t->a->cfg->motion && t->a->focused && !t->a->opts.debug_keys;
}

/* How soon the next frame is wanted, or 0 for not until something happens. */
static uint64_t frame_interval(tab *t, uint64_t now) {
    app *a = t->a;
    if (a->opts.debug_keys) return 0;
    bool intro = now < t->t0 + SPLASH_IN_MS + 900;
    bool leaving = t->splash_out && !splash_gone(t, now);
    bool auto_fading = (t->auto_at && now < t->auto_at + AUTO_FADE_MS) ||
                       (a->toast_at && now < a->toast_at + TOAST_MS);
    if (intro || leaving || auto_fading || transcript_fading(&t->tr, now) || waiting_for_words(t))
        return FRAME_FAST_MS;
    entry *tool = tool_entry(t);
    if (tool && tool->tstate == TOOL_RUNNING) return FRAME_CALM_MS;
    if (!splash_gone(t, now)) return FRAME_CALM_MS; /* the whale swims */
    return ambient(t) ? FRAME_AMBIENT_MS : 0;
}

static void leave_splash(tab *t) {
    if (!t->splash_out) t->splash_out = loop_now();
}

static void note(tab *t, entry_kind kind, str text) {
    transcript_add(&t->tr, kind, text, loop_now());
}

static void notef(tab *t, entry_kind kind, const char *fmt, ...) DSK_PRINTF(3, 4);
static void notef(tab *t, entry_kind kind, const char *fmt, ...) {
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    note(t, kind, str_from(text));
}

static size_t history_len(const tab *t) {
    size_t n = 0;
    if (t->agent) agent_history(t->agent, &n);
    return n;
}

/* ---- sessions ------------------------------------------------------------- */

/* Write what's new in the conversation to its session file. */
static void save(tab *t) {
    if (!t->agent || !t->session) return;
    size_t n;
    const llm_message *h = agent_history(t->agent, &n);
    session_follow(t->session, h, n);
    if (session_error(t->session) && !t->save_warned) {
        t->save_warned = true;
        notef(t, ENTRY_ERROR, "This conversation isn't being saved: %s.",
              session_error(t->session));
    }
}

static tool_state restored_state(const llm_message *result) {
    static const char *const REFUSED[] = {"declined", "skipped", "cancelled",
                                          "not allowed without --yes", "not allowed"};
    if (!result) return TOOL_DECLINED;
    if (!result->is_error) return TOOL_DONE;
    for (size_t i = 0; i < ARRAY_LEN(REFUSED); i++)
        if (result->summary && !strcmp(result->summary, REFUSED[i])) return TOOL_DECLINED;
    return TOOL_FAILED;
}

/* The answer to call `id` among the tool messages after messages[i]. */
static const llm_message *result_for(const session_data *d, size_t i, const char *id) {
    for (size_t j = i + 1; j < d->n && d->messages[j].role == LLM_TOOL; j++)
        if (id && d->messages[j].tool_call_id && !strcmp(d->messages[j].tool_call_id, id))
            return &d->messages[j];
    return NULL;
}

static void show_tool_call(tab *t, const session_data *d, size_t i, const llm_tool_call *tc) {
    entry *e = transcript_add(&t->tr, ENTRY_TOOL, S(""), 0);
    tool_describe(str_from(tc->name ? tc->name : ""), str_from(tc->arguments ? tc->arguments : ""),
                  e->verb, &e->subject);
    const llm_message *r = result_for(d, i, tc->id);
    e->tstate = restored_state(r);
    if (r && r->summary)
        buf_puts(&e->text, r->summary);
    else if (e->tstate == TOOL_FAILED)
        buf_puts(&e->text, "failed");
}

/* Put a saved conversation back on screen, as it looked (less the thinking and previews). */
static void show_session(tab *t, const session_data *d) {
    transcript_clear(&t->tr);
    size_t from = d->n > SHOW_MAX ? d->n - SHOW_MAX : 0;
    if (from) {
        char text[96];
        snprintf(text, sizeof(text), "%zu earlier messages aren't shown.", from);
        transcript_add(&t->tr, ENTRY_NOTE, str_from(text), 0);
    }
    for (size_t i = from; i <= d->n; i++) {
        if (i == d->context_from && d->summary && i > 0)
            transcript_add(&t->tr, ENTRY_COMPACT,
                           S("Earlier messages were summarized to save context."), 0);
        if (i == d->n) break;
        const llm_message *m = &d->messages[i];
        if (m->role == LLM_USER && !agent_internal_message(m)) {
            transcript_add(&t->tr, ENTRY_USER, str_from(m->content ? m->content : ""), 0);
        } else if (m->role == LLM_ASSISTANT) {
            if (m->content && *m->content)
                transcript_add(&t->tr, ENTRY_ASSISTANT, str_from(m->content), 0);
            for (size_t k = 0; k < m->ntool_calls; k++)
                show_tool_call(t, d, i, &m->tool_calls[k]);
        }
    }
}

/* Make `s` the conversation in use, its messages (if any) the agent's history. */
static void adopt_session(tab *t, session *s, const session_data *d) {
    suggester_clear(&t->suggest);
    session_close(t->session);
    t->session = s;
    t->save_warned = false;
    t->declined = false;
    t->live = t->tool = SIZE_MAX;
    t->have_usage = false;
    if (!d || (!d->n && !d->summary)) return;
    show_session(t, d);
    leave_splash(t);
    if (!t->agent) return;
    agent_restore(t->agent, d->messages + d->context_from, d->n - d->context_from, d->summary);
    session_mark_saved(t->session, history_len(t));
    t->have_usage = true; /* show how big it is */
    request_suggestion(t);
}

/* ---- models ------------------------------------------------------------------ */

/* Talk to `model` from now on, opening a client for its provider if need be. */
static bool use_model(tab *t, const char *model, buf *why) {
    app *a = t->a;
    const llm_provider *p = llm_provider_for(model);
    const llm_model *info = llm_model_find(model);
    long window = info ? info->context : 0;
    if (t->client && t->provider == p) {
        agent_use(t->agent, NULL, model, window);
    } else {
        llm_config lc = config_provider(p);
        if (!lc.api_key) {
            buf_printf(why, "Set %s to talk to %s.", p->key_env, p->label);
            return false;
        }
        llm_client *client = llm_open(p, a->loop, &lc);
        if (t->agent) {
            agent_use(t->agent, client, model, window);
        } else {
            llm_params params = config_params(a->cfg);
            params.model = model;
            agent_config ac = {
                .loop = a->loop,
                .client = client,
                .params = params,
                .context_window = window,
                .cwd = ".",
                .policy = t->auto_mode ? AG_AUTO_ALLOW : AG_ASK_USER,
            };
            t->agent = agent_new(&ac, on_agent, t);
        }
        suggester_clear(&t->suggest); /* its stream belongs to the old client */
        t->balance_pending = false;   /* and so does any pending balance fetch */
        llm_close(t->client);
        t->client = client;
        t->provider = p;
    }
    snprintf(t->model, sizeof(t->model), "%s", model);
    if (t->session) session_model(t->session, model);
    request_suggestion(t);
    return true;
}

/* ---- agent events ---------------------------------------------------------- */

static void record_usage(tab *t, usage_kind kind, const char *model, const llm_usage *u) {
    if (!u) return;
    t->have_usage = true;
    double cost = llm_cost(model, u, time(NULL));
    usage_totals_add(&t->a->usage, kind, u, cost);
    if (cost > 0) t->a->spent += cost;
}

static const char *question_for(const tool_plan *p) {
    if (!strcmp(p->verb, "Run")) return "Run this command?";
    if (!strcmp(p->verb, "Edit")) return "Make this edit?";
    if (!strcmp(p->verb, "Write")) return "Replace this file?";
    if (!strcmp(p->verb, "Create")) return "Create this file?";
    return "Allow access outside the project?";
}

static void open_prompt(tab *t, const tool_plan *p) {
    ask_prompt *q = &t->tr.ask;
    *q = (ask_prompt){.active = true, .entry = t->tool};
    snprintf(q->question, sizeof(q->question), "%s", question_for(p));
    snprintf(q->options[q->count++], sizeof(q->options[0]), "Yes");
    if (p->allow_label.len)
        snprintf(q->options[q->count++], sizeof(q->options[0]), "Yes, and don't ask again for %s",
                 p->allow_label.data);
    snprintf(q->options[q->count++], sizeof(q->options[0]), "No, and tell dsk what to do instead");
}

static void fmt_tokens(long n, char *out, size_t size) {
    if (n < 1000)
        snprintf(out, size, "%ld", n);
    else if (n < 100000)
        snprintf(out, size, "%.1fk", (double)n / 1000.0);
    else
        snprintf(out, size, "%ldk", n / 1000);
}

static void request_suggestion(tab *t) {
    if (!t->agent || !t->client) return;
    size_t n;
    const llm_message *history = agent_history(t->agent, &n);
    llm_params params = {.model = t->model, .thinking = LLM_THINK_OFF, .max_tokens = 96};
    suggester_request(&t->suggest, t->client, &params, history, n,
                      str_from(agent_summary(t->agent)));
}

static void on_suggest(void *ud, const llm_usage *usage) {
    tab *t = ud;
    if (usage) record_usage(t, USAGE_SUGGESTION, t->model, usage);
    request_frame(t->a, true);
}

static void commit_review(tab *t, str text, uint64_t now) {
    transcript_add(&t->tr, ENTRY_ASSISTANT, text, now);
    if (t->agent && !agent_busy(t->agent) && agent_add_message(t->agent, LLM_ASSISTANT, text)) {
        save(t);
        request_suggestion(t); /* the review is new context for the next prompt */
    }
    request_frame(t->a, true);
}

static void queue_review(tab *t, str text) {
    if (t->pending_reviews.len) buf_puts(&t->pending_reviews, "\n\n");
    buf_append_str(&t->pending_reviews, text);
}

/* Put a review that finished while the main agent was busy into the chat once it's idle. */
static bool flush_pending_reviews(tab *t) {
    if (!t->pending_reviews.len || !t->agent || agent_busy(t->agent)) return false;
    if (!agent_add_message(t->agent, LLM_ASSISTANT, buf_str(&t->pending_reviews))) return false;
    transcript_add(&t->tr, ENTRY_ASSISTANT, buf_str(&t->pending_reviews), loop_now());
    buf_clear(&t->pending_reviews);
    return true;
}

static void deliver_review(tab *t, buf *shown, uint64_t now) {
    bool idle = !t->agent || !agent_busy(t->agent);
    if (idle && !t->pending_reviews.len)
        commit_review(t, buf_str(shown), now);
    else
        queue_review(t, buf_str(shown));
}

static void on_task(void *ud, const task *tk, const llm_usage *usage, bool finished) {
    tab *t = ud;
    if (usage) record_usage(t, USAGE_BACKGROUND, tk->model, usage);
    if (finished) {
        uint64_t now = loop_now();
        str title = tk->title.len ? buf_str(&tk->title) : str_from(tk->name);
        if (tk->state == TASK_DONE || (tk->state == TASK_FAILED && tk->output.len)) {
            buf shown = {0};
            if (tk->state == TASK_DONE) {
                buf_printf(&shown,
                           "Background review finished (read-only reviewer):\n\n**%.*s**\n\n",
                           (int)title.n, title.p);
                if (tk->output.len)
                    buf_append_str(&shown, buf_str(&tk->output));
                else
                    buf_puts(&shown, "The review came back empty.");
            } else {
                buf_printf(&shown,
                           "Background review stopped (read-only reviewer): %.*s\n\n**%.*s** "
                           "(incomplete)\n\n",
                           (int)MIN(tk->error.len, (size_t)300),
                           tk->error.len ? tk->error.data : "unknown error", (int)title.n, title.p);
                buf_append_str(&shown, buf_str(&tk->output));
            }
            deliver_review(t, &shown, now);
            buf_free(&shown);
        } else if (tk->state == TASK_FAILED) {
            buf msg = {0};
            buf_printf(&msg, "%.*s failed: %.*s", (int)title.n, title.p,
                       (int)MIN(tk->error.len, (size_t)400),
                       tk->error.len ? tk->error.data : "unknown error");
            transcript_add(&t->tr, ENTRY_ERROR, buf_str(&msg), now);
            buf_free(&msg);
        } else if (tk->state == TASK_CANCELLED) {
            buf msg = {0};
            buf_printf(&msg, "%.*s cancelled.", (int)title.n, title.p);
            transcript_add(&t->tr, ENTRY_NOTE, buf_str(&msg), now);
            buf_free(&msg);
        }
    }
    request_frame(t->a, true);
}

/* ---- release check -------------------------------------------------------- */

static void on_update_status(http_request *r, long status, void *ud) {
    UNUSED(r);
    app *a = ud;
    a->update_status = status;
}

static void on_update_data(http_request *r, const char *bytes, size_t n, void *ud) {
    UNUSED(r);
    app *a = ud;
    if (a->update_body.len < UPDATE_MAX_BODY)
        buf_append(&a->update_body, bytes, MIN(n, UPDATE_MAX_BODY - a->update_body.len));
}

static void on_update_done(http_request *r, const http_result *res, void *ud) {
    UNUSED(r);
    app *a = ud;
    char tag[32] = "";
    if (!res->error[0] && a->update_status == 200 &&
        update_parse_tag(buf_str(&a->update_body), tag, sizeof(tag))) {
        update_cache_write(tag);
        a->update_newer = update_is_newer(tag, DSK_VERSION);
        snprintf(a->update_tag, sizeof(a->update_tag), "%s", tag);
    } else if (!res->error[0] && a->update_status == 404) {
        update_cache_write(""); /* no releases yet (or no token for a private repo) */
        a->update_newer = false;
        a->update_tag[0] = '\0';
    }
    request_frame(a, true);
}

static void start_update_check(app *a) {
    const char *off = getenv("DSK_NO_UPDATE_CHECK");
    if (off && *off) return;
    char cached[32] = "";
    long long checked = 0;
    if (update_cache_read(cached, sizeof(cached), &checked)) {
        if (update_is_newer(cached, DSK_VERSION)) {
            snprintf(a->update_tag, sizeof(a->update_tag), "%s", cached);
            a->update_newer = true;
        }
        if ((long long)time(NULL) - checked < UPDATE_CHECK_TTL_S) return;
    }
    a->update_http = http_client_new(a->loop);
    const char *headers[3] = {"Accept: application/vnd.github+json", NULL, NULL};
    char auth[512];
    const char *token = getenv("GITHUB_TOKEN");
    if (!token || !*token) token = getenv("GH_TOKEN");
    if (token && *token && strlen(token) < sizeof(auth) - 32) {
        snprintf(auth, sizeof(auth), "Authorization: Bearer %s", token);
        headers[1] = auth;
    }
    http_callbacks cb = {on_update_status, on_update_data, on_update_done};
    http_get(a->update_http, UPDATE_API_URL, headers, &cb, a);
}

static void on_agent(const ag_event *ev, void *ud) {
    tab *t = ud;
    app *a = t->a;
    uint64_t now = loop_now();
    entry *e = live_entry(t);
    switch (ev->kind) {
    case AG_STEP:
        e = transcript_add(&t->tr, ENTRY_ASSISTANT, S(""), now);
        e->live = true;
        e->think_start = now;
        t->live = t->tr.entries.n - 1;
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
        if (ev->usage) record_usage(t, USAGE_CHAT, t->model, ev->usage);
        save(t);
        if (!e) break;
        e->live = false;
        if (!e->think_end) e->think_end = now;
        if (strcmp(ev->finish_reason, "stop") != 0 && strcmp(ev->finish_reason, "tool_calls") != 0)
            snprintf(e->status, sizeof(e->status), "stopped early: %s", ev->finish_reason);
        if (!e->text.len && !e->reasoning.len && !e->status[0] && t->live == t->tr.entries.n - 1)
            transcript_drop_last(&t->tr); /* a silent step straight to tools */
        t->live = SIZE_MAX;
        break;
    case AG_TOOL: {
        const tool_plan *p = tool_plan_of(ev->job);
        entry *tool = transcript_add(&t->tr, ENTRY_TOOL, S(""), now);
        snprintf(tool->verb, sizeof(tool->verb), "%s", p->verb);
        buf_append_str(&tool->subject, buf_str(&p->subject));
        tool->tstate = TOOL_PLANNED;
        t->tool = t->tr.entries.n - 1;
        break;
    }
    case AG_ASK: {
        entry *tool = tool_entry(t);
        const tool_plan *p = tool_plan_of(ev->job);
        if (!tool) break;
        tool->tstate = TOOL_ASKING;
        /* the command is already in the header line; only show it again if it's long */
        bool same = !strcmp(p->verb, "Run") && !memchr(p->preview.data, '\n', p->preview.len);
        entry_set_detail(tool, same ? TOOL_SHOW_NONE : p->show, buf_str(&p->preview), p->lang);
        open_prompt(t, p);
        t->tr.scroll = 0;
        break;
    }
    case AG_TOOL_RUN: {
        entry *tool = tool_entry(t);
        t->tr.ask.active = false;
        if (!tool) break;
        tool->tstate = TOOL_RUNNING;
        tool->tool_start = now;
        entry_set_detail(tool, TOOL_SHOW_NONE, S(""), NULL);
        break;
    }
    case AG_TOOL_DONE: {
        entry *tool = tool_entry(t);
        t->tr.ask.active = false;
        if (tool) {
            const tool_result *r = tool_result_of(ev->job);
            tool->tool_end = now;
            bool refused = tool->tstate != TOOL_RUNNING && r->is_error; /* never ran */
            tool->tstate = refused ? TOOL_DECLINED : r->is_error ? TOOL_FAILED : TOOL_DONE;
            if (tool->tstate == TOOL_FAILED && !r->summary.len) buf_puts(&tool->text, "failed");
            buf_append_str(&tool->text, buf_str(&r->summary));
            entry_set_detail(tool, refused ? TOOL_SHOW_NONE : r->show, buf_str(&r->detail),
                             r->lang);
            t->tool = SIZE_MAX;
        }
        save(t);
        break;
    }
    case AG_COMPACT:
        /* a reply that overflowed before saying anything gives way to the summary */
        if (e && e->live && !e->text.len && !e->reasoning.len && t->live == t->tr.entries.n - 1)
            transcript_drop_last(&t->tr);
        e = transcript_add(&t->tr, ENTRY_COMPACT, S(""), now);
        e->live = true;
        e->think_start = now;
        if (ev->automatic) snprintf(e->status, sizeof(e->status), "to make room");
        t->live = t->tr.entries.n - 1;
        leave_splash(t);
        break;
    case AG_COMPACTED: {
        if (ev->usage) record_usage(t, USAGE_CHAT, t->model, ev->usage);
        if (t->session) session_compacted(t->session, agent_summary(t->agent), history_len(t));
        if (!e) break;
        char before[32], after[32];
        fmt_tokens(ev->tokens_before, before, sizeof(before));
        fmt_tokens(agent_context(t->agent), after, sizeof(after));
        buf_clear(&e->text);
        if (ev->tokens_before > agent_context(t->agent))
            buf_printf(&e->text, "Compacted the conversation · %s → %s tokens", before, after);
        else
            buf_puts(&e->text, "Compacted the conversation");
        e->live = false;
        e->status[0] = '\0';
        t->live = SIZE_MAX;
        break;
    }
    case AG_QUEUED:
        t->declined = false;
        leave_splash(t);
        t->tr.scroll = 0;
        transcript_add(&t->tr, ENTRY_USER, ev->text, now);
        save(t);
        break;
    case AG_ERROR:
        if (e && e->live && !e->text.len && !e->reasoning.len) {
            e->kind = ENTRY_ERROR; /* the reply never came: say why in its place */
            e->live = false;
            buf_append_str(&e->text, ev->text);
        } else {
            if (e) e->live = false;
            transcript_add(&t->tr, ENTRY_ERROR, ev->text, now);
        }
        if (ev->error == LLM_ERR_CONTEXT)
            note(t, ENTRY_NOTE, S("The conversation is too long for the model. /compact or /new."));
        t->live = SIZE_MAX;
        break;
    case AG_DONE:
        if (e && e->live && e->kind == ENTRY_COMPACT) { /* stopped while summarizing */
            e->live = false;
            buf_puts(&e->text, "Stopped compacting; the conversation is as it was.");
        } else if (e && e->live) { /* stopped mid-reply */
            e->live = false;
            e->interrupted = true;
            e->status[0] = '\0';
            if (!e->think_end) e->think_end = now;
        }
        t->live = t->tool = SIZE_MAX;
        t->tr.ask.active = false;
        t->declined = ev->reason == AG_END_DECLINED;
        if (ev->reason == AG_END_LIMIT)
            note(t, ENTRY_NOTE,
                 S("Stopped after a long run of tool calls. Say \"go on\" to continue."));
        bool flushed = flush_pending_reviews(t);
        save(t);
        if (flushed || ev->reason == AG_END_ANSWERED || ev->reason == AG_END_LIMIT ||
            ev->reason == AG_END_COMPACTED)
            request_suggestion(t);
        break;
    }
    request_frame(a, true);
}

/* ---- commands ------------------------------------------------------------------ */

static void append_usage_report(tab *t, const llm_balance *balance, str unavailable) {
    app *a = t->a;
    buf md = {0}, report = {0};
    usage_balance_section(balance, unavailable, &md);
    buf_putc(&md, '\n');
    long context = t->agent ? agent_context(t->agent) : 0;
    const llm_model *info = llm_model_find(t->model);
    usage_report(&a->usage, t->model, context, info ? info->context : 0, &report);
    buf_append_str(&md, buf_str(&report));
    note(t, ENTRY_INFO, buf_str(&md));
    buf_free(&report);
    buf_free(&md);
    request_frame(a, true);
}

static void on_balance(const llm_balance *balance, str err, void *ud) {
    tab *t = ud;
    if (!t->balance_pending) return;
    t->balance_pending = false;
    buf why = {0};
    if (!balance)
        buf_printf(&why, "Couldn't fetch balance: %.*s", (int)err.n,
                   err.p ? err.p : "unknown error");
    append_usage_report(t, balance, buf_str(&why));
    buf_free(&why);
}

static void show_usage(tab *t) {
    if (t->balance_pending) {
        toast(t->a, "Fetching balance…");
        return;
    }
    if (t->provider && t->provider->balance && t->client) {
        t->balance_pending = true;
        toast(t->a, "Fetching balance…");
        if (t->provider->balance(t->client, on_balance, t)) {
            request_frame(t->a, true);
            return;
        }
        t->balance_pending = false;
    }
    str why = S("Account balance isn't available for this provider.");
    if (!t->provider)
        why = S("No model provider is configured.");
    else if (!t->provider->balance)
        why = S("This provider doesn't expose an account balance.");
    else if (!t->client)
        why = S("Set the API key to fetch the account balance.");
    append_usage_report(t, NULL, why);
}

static void show_help(tab *t) {
    buf md = {0};
    buf_puts(&md, "**Commands**\n\n");
    size_t n;
    const command *cmds = commands(&n);
    for (size_t i = 0; i < n; i++) {
        buf_printf(&md, "- `/%s%s%s` %s", cmds[i].name, cmds[i].args ? " " : "",
                   cmds[i].args ? cmds[i].args : "", cmds[i].about);
        if (cmds[i].alias) buf_printf(&md, " (or `/%s`)", cmds[i].alias);
        buf_putc(&md, '\n');
    }
    const dsk_config *cfg = t->a->cfg;
    char k_new[32], k_next[32], k_prev[32], k_pick[32];
    keymap_describe(&cfg->key_new, k_new, sizeof(k_new));
    keymap_describe(&cfg->key_next, k_next, sizeof(k_next));
    keymap_describe(&cfg->key_prev, k_prev, sizeof(k_prev));
    keymap_describe(&cfg->key_pick, k_pick, sizeof(k_pick));
    buf_puts(&md, "\n**Keys**\n\n"
                  "- `⏎` send, `⌥⏎` new line; while working, ⏎ queues the message\n"
                  "- `⇥` accept the suggested prompt when the input is empty\n"
                  "- `⇧⇥` auto mode: edits and commands run without asking\n");
    buf_printf(&md, "- `%s` new session, `%s` `%s` next, previous, `%s` pick a session\n", k_new,
               k_next, k_prev, k_pick);
    buf_puts(&md, "- `esc` stop dsk, `⌃C` clear the input or quit\n"
                  "- `PgUp` `PgDn` or the wheel scroll\n"
                  "- drag to select and copy (double-click a word, triple a line), `⌃V` pastes\n"
                  "\n"
                  "Conversations are saved as you go: `dsk -c` carries on the last one here.\n");
    note(t, ENTRY_INFO, buf_str(&md));
    buf_free(&md);
}

static void show_tip(tab *t) {
    app *a = t->a;
    char text[TIP_MAX];
    uint32_t state = a->tip_rng ^ (uint32_t)loop_now();
    long i = tip_pick(a->cfg, a->tip_used, &state, a->tip_last);
    if (i < 0 || !tip_format((size_t)i, a->cfg, a->tip_used, text, sizeof(text))) {
        note(t, ENTRY_NOTE, S("There's no tip to show right now."));
        return;
    }
    a->tip_last = i;
    notef(t, ENTRY_NOTE, "Tip: %s", text);
}

static void answer(tab *t, int choice);

static void toast_styled(app *a, const char *text, bool ok) {
    snprintf(a->toast, sizeof(a->toast), "%s", text);
    a->toast_at = loop_now();
    a->toast_ok = ok;
}

static void toast(app *a, const char *text) {
    toast_styled(a, text, false);
}

static void toast_ok(app *a, const char *text) {
    toast_styled(a, text, true);
}

/* Put text on the clipboard, by a local tool or else by asking the terminal. */
static void copy_text(app *a, str text, const char *what) {
    if (!text.n) return;
    if (!clipboard_copy(text)) {
        buf seq = {0};
        clipboard_osc52(text, getenv("TMUX") != NULL, &seq);
        term_write(seq.data, seq.len);
        buf_free(&seq);
    }
    size_t lines = 1;
    for (size_t i = 0; i < text.n; i++)
        lines += text.p[i] == '\n';
    char msg[64];
    if (what)
        snprintf(msg, sizeof(msg), "Copied %s", what);
    else if (lines > 1)
        snprintf(msg, sizeof(msg), "Copied %zu lines", lines);
    else
        snprintf(msg, sizeof(msg), "Copied");
    toast(a, msg);
}

/* /copy: the last reply as written (markdown), or the last code block in it. */
static void copy_reply(tab *t, const char *arg) {
    t->a->tip_used |= TIP_USED_COPY;
    const entry *e = NULL;
    for (size_t i = t->tr.entries.n; i-- > 0;)
        if (t->tr.entries.items[i].kind == ENTRY_ASSISTANT && t->tr.entries.items[i].text.len) {
            e = &t->tr.entries.items[i];
            break;
        }
    if (!e) {
        note(t, ENTRY_NOTE, S("There's no reply to copy yet."));
        return;
    }
    str text = buf_str(&e->text);
    if (!strcmp(arg, "code")) {
        str code;
        if (!md_last_code(text, &code)) {
            note(t, ENTRY_NOTE, S("The last reply has no code block."));
            return;
        }
        copy_text(t->a, code, "the code");
    } else if (arg[0]) {
        note(t, ENTRY_NOTE, S("Try /copy, or /copy code for the last code block."));
    } else {
        copy_text(t->a, text, "the reply");
    }
}

/* Paste what's on the clipboard into the input, as a paste. */
static void paste_clipboard(tab *t) {
    buf text = {0};
    if (clipboard_paste(&text) && text.len) {
        input_event ev = {.kind = INPUT_PASTE, .text = buf_str(&text)};
        editor_handle(&t->ed, &ev);
    }
    buf_free(&text);
}

/* Drag to select, double-click for a word, triple for a line; letting go copies it. */
static void handle_mouse(app *a, const input_event *ev) {
    tab *t = cur(a);
    if (!t) return;
    switch (ev->mouse) {
    case MOUSE_WHEEL_UP: t->tr.scroll += WHEEL_ROWS; break;
    case MOUSE_WHEEL_DOWN: t->tr.scroll = MAX(0, t->tr.scroll - WHEEL_ROWS); break;
    case MOUSE_PRESS: {
        if (ev->button != 0) break;
        if (ev->y >= a->content_h || !t->tr.entries.n) { /* below the conversation */
            transcript_select_clear(&t->tr);
            break;
        }
        uint64_t now = loop_now();
        bool again =
            now - a->click_at < CLICK_MS && abs(ev->x - a->click_x) <= 1 && ev->y == a->click_y;
        a->clicks = again ? a->clicks % 3 + 1 : 1;
        a->click_at = now;
        a->click_x = ev->x;
        a->click_y = ev->y;
        sel_unit unit = a->clicks == 3 ? SEL_LINE : a->clicks == 2 ? SEL_WORD : SEL_CHAR;
        transcript_select(&t->tr, ev->x, ev->y, unit);
        a->dragging = true;
        break;
    }
    case MOUSE_MOVE: {
        if (!a->dragging) break;
        int y = ev->y;
        if (y <= 0) { /* held at an edge: the conversation scrolls along */
            t->tr.scroll += 1;
            y = 0;
        } else if (y >= a->content_h) {
            t->tr.scroll = MAX(0, t->tr.scroll - 1);
            y = a->content_h - 1;
        }
        transcript_select_to(&t->tr, ev->x, y);
        break;
    }
    case MOUSE_RELEASE:
        if (!a->dragging) break;
        a->dragging = false;
        if (transcript_selecting(&t->tr))
            transcript_select_copy(&t->tr);
        else
            transcript_select_clear(&t->tr);
        break;
    }
}

/* Auto mode: edits and commands run without asking. Turning it on answers a pending prompt. */
static void set_auto(tab *t, bool on) {
    if (t->auto_mode == on) return;
    if (on) t->a->tip_used |= TIP_USED_AUTO;
    t->auto_mode = on;
    t->auto_at = loop_now();
    if (t->agent) agent_set_policy(t->agent, on ? AG_AUTO_ALLOW : AG_ASK_USER);
    if (on && !t->auto_told) {
        t->auto_told = true;
        note(t, ENTRY_NOTE,
             S("Auto mode: dsk edits files and runs commands without asking. ⇧⇥ to turn it off."));
    }
    if (on && t->tr.ask.active) answer(t, 0);
}

/* ---- open sessions ---------------------------------------------------------- */

static void free_tab(tab *t) {
    if (!t) return;
    if (t->agent && agent_busy(t->agent)) agent_cancel(t->agent);
    save(t);
    suggester_free(&t->suggest);
    tasks_free(t->tasks);
    agent_free(t->agent);
    session_close(t->session);
    llm_close(t->client);
    transcript_free(&t->tr);
    picker_free(&t->slash);
    picker_free(&t->menu);
    editor_free(&t->ed);
    buf_free(&t->pending_reviews);
    free(t);
}

/* Add a session to the window, after the current one, and switch to it. */
static tab *add_tab(app *a) {
    if (a->ntabs >= MAX_TABS) {
        notef(cur(a), ENTRY_NOTE, "There's room for %d open sessions at once.", MAX_TABS);
        return NULL;
    }
    tab *from = cur(a);
    tab *t = xcalloc(1, sizeof(*t));
    t->a = a;
    t->id = ++a->next_tab_id;
    t->live = t->tool = SIZE_MAX;
    t->t0 = loop_now();
    t->auto_mode = from ? from->auto_mode : a->opts.auto_mode;
    t->auto_told = from ? from->auto_told : a->opts.auto_mode;
    snprintf(t->model, sizeof(t->model), "%s", from ? from->model : a->cfg->model);
    t->provider = llm_provider_for(t->model);
    editor_init(&t->ed);
    transcript_init(&t->tr);
    t->tr.motion = a->cfg->motion;
    suggester_init(&t->suggest, on_suggest, t);
    picker_init(&t->slash, LIST_ROWS);
    picker_init(&t->menu, LIST_ROWS);
    t->tasks = tasks_new(a->loop, on_task, t);
    a->tabs[a->ntabs++] = t;
    a->active = a->ntabs - 1;
    return t;
}

/* Say which session a tab holds, for the picker. */
static const char *tab_title(const tab *t, char *out, size_t size) {
    for (size_t i = 0; i < t->tr.entries.n; i++) {
        const entry *e = &t->tr.entries.items[i];
        if (e->kind != ENTRY_USER || !e->text.len) continue;
        str text = buf_str(&e->text);
        size_t at = 0, n = 0;
        while (at < text.n && n + 4 < size) {
            int w = 0;
            size_t k = utf8_grapheme(text, at, &w);
            if (!k) break;
            for (size_t j = 0; j < k && n + 1 < size; j++) {
                char c = text.p[at + j];
                out[n++] = (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
            }
            at += k;
        }
        out[n] = '\0';
        if (n) return out;
    }
    snprintf(out, size, "%s", "New conversation");
    return out;
}

static int tab_index_for_id(const app *a, uint64_t id) {
    for (int i = 0; i < a->ntabs; i++)
        if (a->tabs[i]->id == id) return i;
    return -1;
}

static int tab_index_for_session(const app *a, const char *id) {
    for (int i = 0; i < a->ntabs; i++)
        if (a->tabs[i]->session && !strcmp(session_id(a->tabs[i]->session), id)) return i;
    return -1;
}

static void select_tab(app *a, int index) {
    if (!a->ntabs) return;
    a->tip_used |= TIP_USED_SWITCH;
    index = ((index % a->ntabs) + a->ntabs) % a->ntabs;
    if (index != a->active) {
        a->active = index;
        a->dragging = false;
        a->content_h = 0;
    }
    request_frame(a, true);
}

static void close_current_tab(app *a) {
    tab *t = cur(a);
    if (!t) return;
    if (a->ntabs == 1) {
        loop_stop(a->loop);
        return;
    }
    for (int i = a->active; i + 1 < a->ntabs; i++)
        a->tabs[i] = a->tabs[i + 1];
    a->tabs[--a->ntabs] = NULL;
    if (a->active >= a->ntabs) a->active = a->ntabs - 1;
    a->dragging = false;
    a->content_h = 0;
    free_tab(t);
    request_frame(a, true);
}

/* /new: a fresh conversation in its own session. */
static tab *new_session(app *a) {
    a->tip_used |= TIP_USED_NEW;
    tab *t = add_tab(a);
    if (!t) return NULL;
    buf why = {0};
    if (!use_model(t, t->model, &why)) notef(t, ENTRY_ERROR, "%.*s", (int)why.len, why.data);
    buf_free(&why);
    t->session = session_new(".", t->model);
    return t;
}

static void resume_session(app *a, const char *id) {
    session_data d;
    buf err = {0};
    session *s = session_open(".", id, &d, &err);
    if (!s) {
        notef(cur(a), ENTRY_ERROR, "Couldn't resume: %s.", err.data ? err.data : "unknown error");
        session_data_free(&d);
        buf_free(&err);
        return;
    }
    int open = tab_index_for_session(a, session_id(s));
    if (open >= 0) { /* already open: switch to it */
        session_close(s);
        session_data_free(&d);
        buf_free(&err);
        select_tab(a, open);
        return;
    }
    tab *t = cur(a);
    bool fresh = t && history_len(t) <= 1 && !busy(t);
    if (!fresh) {
        t = add_tab(a);
        if (!t) {
            session_close(s);
            session_data_free(&d);
            buf_free(&err);
            return;
        }
        buf why = {0};
        if (!use_model(t, t->model, &why)) notef(t, ENTRY_ERROR, "%.*s", (int)why.len, why.data);
        buf_free(&why);
    }
    if (t->agent) agent_reset(t->agent);
    adopt_session(t, s, &d);
    session_data_free(&d);
    buf_free(&err);
}

static void open_menu(tab *t, menu_kind kind) {
    app *a = t->a;
    picker_clear(&t->menu);
    t->menu_kind = kind;
    if (kind == MENU_RESUME || kind == MENU_SESSIONS) a->tip_used |= TIP_USED_SWITCH;
    if (kind == MENU_RESUME) {
        session_info *list;
        size_t n = session_list(".", &list);
        time_t now = time(NULL);
        for (size_t i = 0; i < n; i++) {
            if (tab_index_for_session(a, list[i].id) >= 0) continue;
            pick_item *it = picker_add(&t->menu);
            snprintf(it->label, sizeof(it->label), "%s", list[i].title);
            session_age(list[i].updated, now, it->right, sizeof(it->right));
            snprintf(it->key, sizeof(it->key), "%s", list[i].id);
        }
        free(list);
        snprintf(t->menu.title, sizeof(t->menu.title), "Resume a conversation");
        if (!t->menu.items.n)
            note(t, ENTRY_NOTE, S("There are no earlier conversations in this folder."));
    } else if (kind == MENU_SESSIONS) {
        char title[112]; /* room for "N  " before pick_item's label */
        for (int i = 0; i < a->ntabs; i++) {
            const tab *o = a->tabs[i];
            pick_item *it = picker_add(&t->menu);
            snprintf(it->label, sizeof(it->label), "%d  %s", i + 1,
                     tab_title(o, title, sizeof(title)));
            snprintf(it->key, sizeof(it->key), "%llu", (unsigned long long)o->id);
            if (i == a->active) {
                snprintf(it->right, sizeof(it->right), "current");
                t->menu.choice = i;
            } else if (busy(o)) {
                snprintf(it->right, sizeof(it->right), "working");
            }
        }
        snprintf(t->menu.title, sizeof(t->menu.title), "Switch sessions");
    } else {
        size_t n;
        const llm_model *models = llm_models(&n);
        for (size_t i = 0; i < n; i++) {
            pick_item *it = picker_add(&t->menu);
            snprintf(it->label, sizeof(it->label), "%s", models[i].id);
            snprintf(it->about, sizeof(it->about), "%s", models[i].about);
            snprintf(it->key, sizeof(it->key), "%s", models[i].id);
            if (!strcmp(models[i].id, t->model)) {
                snprintf(it->right, sizeof(it->right), "in use");
                t->menu.choice = (int)i;
            }
        }
        snprintf(t->menu.title, sizeof(t->menu.title), "Switch models");
    }
    if (!t->menu.items.n) t->menu_kind = MENU_NONE;
}

static void close_menu(tab *t) {
    t->menu_kind = MENU_NONE;
    picker_clear(&t->menu);
}

static void switch_model(tab *t, const char *model) {
    if (!strcmp(model, t->model)) {
        notef(t, ENTRY_NOTE, "Already using %s.", model);
        return;
    }
    buf why = {0};
    if (!use_model(t, model, &why)) {
        note(t, ENTRY_ERROR, buf_str(&why));
    } else if (!llm_model_find(model)) {
        notef(t, ENTRY_NOTE, "Using %s. It isn't a model dsk knows, so it may not work.", model);
    } else {
        notef(t, ENTRY_NOTE, "Using %s from now on.", model);
    }
    buf_free(&why);
}

static void choose_menu(tab *t) {
    app *a = t->a;
    const pick_item *it = picker_selected(&t->menu);
    menu_kind kind = t->menu_kind;
    char key[64];
    snprintf(key, sizeof(key), "%s", it ? it->key : "");
    close_menu(t);
    if (!key[0]) return;
    if (kind == MENU_RESUME) resume_session(a, key);
    if (kind == MENU_MODEL) switch_model(t, key);
    if (kind == MENU_SESSIONS) {
        int index = tab_index_for_id(a, strtoull(key, NULL, 10));
        if (index >= 0) select_tab(a, index);
    }
}

static void start_review(tab *t, str arg) {
    app *a = t->a;
    if (!t->provider) {
        note(t, ENTRY_ERROR, S("There's no model provider for reviews."));
        return;
    }
    llm_config lc = config_provider(t->provider);
    if (!lc.api_key) {
        notef(t, ENTRY_ERROR, "Set %s to start a review.", t->provider->key_env);
        return;
    }
    char base[260];
    if (arg.n)
        snprintf(base, sizeof(base), "%.*s", (int)MIN(arg.n, sizeof(base) - 1), arg.p);
    else
        snprintf(base, sizeof(base), "main");

    const llm_model *info = llm_model_find(t->model);
    long context_window = info ? info->context : 0;
    buf diff = {0}, err = {0};
    if (!review_collect_diff(".", base, review_diff_limit(context_window), &diff, &err)) {
        buf msg = {0};
        buf_printf(&msg, "Couldn't start review: %s", err.len ? err.data : "git failed");
        transcript_add(&t->tr, ENTRY_ERROR, buf_str(&msg), loop_now());
        buf_free(&msg);
        buf_free(&diff);
        buf_free(&err);
        return;
    }
    if (!diff.len) {
        notef(t, ENTRY_NOTE, "No changes in %s...HEAD to review.", base);
        buf_free(&diff);
        buf_free(&err);
        return;
    }

    buf prompt = {0}, title = {0};
    review_build_prompt(base, buf_str(&diff), &prompt);
    buf_printf(&title, "Review · %s...HEAD", base);
    size_t ntools;
    const char *const *tools = review_tools(&ntools);
    llm_params params = config_params(a->cfg);
    params.model = t->model;
    task_spec spec = {
        .name = "review",
        .title = buf_str(&title),
        .prompt = buf_str(&prompt),
        .system_prompt = review_system_prompt(),
        .cwd = ".",
        .model = t->model,
        .provider = t->provider,
        .llm = lc,
        .params = params,
        .context_window = context_window,
        .allowed_tools = tools,
        .nallowed_tools = ntools,
        .max_steps = REVIEW_MAX_STEPS,
    };
    if (!task_start(t->tasks, &spec))
        note(t, ENTRY_ERROR, S("Couldn't start the review task."));
    else
        notef(t, ENTRY_NOTE, "Reviewing changes since %s in the background…", base);
    buf_free(&diff);
    buf_free(&err);
    buf_free(&prompt);
    buf_free(&title);
}

static void run_command(tab *t, const command *cmd, str name, str args) {
    app *a = t->a;
    a->tip_used |= TIP_USED_SLASH;
    if (!cmd) {
        notef(t, ENTRY_NOTE, "There's no /%.*s. Type / to see the commands.", (int)name.n, name.p);
        return;
    }
    bool needs_quiet = cmd->id == CMD_COMPACT || cmd->id == CMD_REVIEW || cmd->id == CMD_MODEL;
    if (needs_quiet && busy(t)) {
        note(t, ENTRY_NOTE, S("dsk is still working. Press esc to stop it first."));
        return;
    }
    char arg[256];
    snprintf(arg, sizeof(arg), "%.*s", (int)MIN(args.n, sizeof(arg) - 1), args.p);
    switch (cmd->id) {
    case CMD_HELP: show_help(t); break;
    case CMD_TIP: show_tip(t); break;
    case CMD_USAGE: show_usage(t); break;
    case CMD_NEW: new_session(a); break;
    case CMD_CLOSE: close_current_tab(a); break;
    case CMD_SESSIONS: open_menu(t, MENU_SESSIONS); break;
    case CMD_RESUME:
        if (arg[0])
            resume_session(a, arg);
        else
            open_menu(t, MENU_RESUME);
        break;
    case CMD_COMPACT:
        if (!t->agent) {
            note(t, ENTRY_NOTE, S("There's no API key, so there's nothing to compact."));
        } else if (history_len(t) <= 1) {
            note(t, ENTRY_NOTE, S("There's nothing to compact yet."));
        } else {
            suggester_clear(&t->suggest);
            agent_compact(t->agent, args);
        }
        break;
    case CMD_REVIEW: start_review(t, args); break;
    case CMD_MODEL:
        if (arg[0])
            switch_model(t, arg);
        else
            open_menu(t, MENU_MODEL);
        break;
    case CMD_AUTO: set_auto(t, !t->auto_mode); break;
    case CMD_COPY: copy_reply(t, arg); break;
    case CMD_QUIT: loop_stop(a->loop); break;
    }
}

/* The slash commands matching what's in the input, when it's a / and a word being typed. */
static bool slash_active(tab *t) {
    str text = editor_text(&t->ed);
    if (text.n < 1 || text.p[0] != '/' || text.n > 32) return false;
    for (size_t i = 1; i < text.n; i++)
        if (text.p[i] == ' ' || text.p[i] == '\n' || text.p[i] == '/') return false;
    if (text.n != strlen(t->slash_for) || memcmp(text.p, t->slash_for, text.n) != 0) {
        snprintf(t->slash_for, sizeof(t->slash_for), "%.*s", (int)text.n, text.p);
        picker_clear(&t->slash);
        const command *found[16];
        size_t n = commands_matching(str_sub(text, 1, text.n), found, ARRAY_LEN(found));
        for (size_t i = 0; i < n; i++) {
            pick_item *it = picker_add(&t->slash);
            snprintf(it->label, sizeof(it->label), "/%s", found[i]->name);
            snprintf(it->hint, sizeof(it->hint), "%s", found[i]->args ? found[i]->args : "");
            snprintf(it->about, sizeof(it->about), "%s", found[i]->about);
            snprintf(it->key, sizeof(it->key), "%s", found[i]->name);
        }
    }
    return t->slash.items.n > 0;
}

static void draw_centered(screen *s, int y, str text, style st) {
    int w = utf8_width(text);
    screen_text(s, (s->cols - w) / 2, y, text, st, s->cols);
}

static void draw_title(tab *t, int y, uint64_t now, double alpha) {
    app *a = t->a;
    static const char word[] = "dsk";
    const int n = (int)sizeof(word) - 1, spacing = 2;
    int x = (a->scr.cols - (n - 1) * spacing - 1) / 2;
    for (int i = 0; i < n; i++) {
        uint64_t start = t->t0 + 520 + (uint64_t)i * 70;
        double k = ease_out_cubic(anim_progress(now, start, 600)) * alpha;
        uint32_t c = color_mix(THEME_FAINT, THEME_TEXT, k);
        style st = {c, COLOR_DEFAULT, ATTR_BOLD};
        screen_put(&a->scr, x + i * spacing, y, str_make(&word[i], 1), 1, st);
    }
    double k = ease_out_cubic(anim_progress(now, t->t0 + 1100, 700)) * alpha;
    draw_centered(&a->scr, y + 2, S("deepseek, in your terminal"),
                  STYLE_FG(color_mix(THEME_FAINT, THEME_TERTIARY, k)));
}

static void draw_splash(tab *t, int height, uint64_t now) {
    app *a = t->a;
    double alpha = splash_alpha(t, now);
    t->splash_x = a->scr.cols / 2;
    t->splash_y = height / 2;
    if (alpha <= 0.0 && t->splash_out) return;
    double time = (double)(now - t->t0) / 1000.0;
    int wcols = MIN(a->scr.cols - 2 * MARGIN, 46);
    int wrows = MIN(12, height - 6);
    if (wrows >= 6 && wcols >= 24) {
        int block = wrows + 4;
        int top = MAX(0, (height - block) / 2 - 1);
        /* the whale rises gently into place as it materializes */
        int rise =
            (int)lround((1.0 - ease_out_cubic(anim_progress(now, t->t0, SPLASH_IN_MS))) * 2.0);
        whale_draw(&a->scr, (a->scr.cols - wcols) / 2, top + rise, wcols, wrows, time, alpha);
        t->splash_y = top + wrows / 2;
        draw_title(t, top + wrows + 1, now, alpha);
    } else if (height >= 3) {
        draw_title(t, height / 2 - 1, now, alpha);
    }
}

static void draw_frame_line(tab *t, int y, uint64_t now) {
    app *a = t->a;
    int span = a->scr.cols - 2 * MARGIN;
    double k = ease_out_expo(anim_progress(now, t->t0 + 250, 900));
    int half = (int)lround(span / 2.0 * k);
    int mid = MARGIN + span / 2;
    for (int x = mid - half; x < mid + half; x++) {
        uint32_t c =
            a->cfg->motion ? pulse_frame_color(&a->pulse, x, mid, span / 2, now) : THEME_HAIRLINE;
        screen_put(&a->scr, x, y, S("─"), 1, STYLE_FG(c));
    }
}

static void draw_input(tab *t, int y) {
    app *a = t->a;
    screen *s = &a->scr;
    bool asking = t->tr.ask.active || t->menu_kind != MENU_NONE;
    style mark = {asking ? THEME_TERTIARY : THEME_ACCENT, COLOR_DEFAULT, ATTR_BOLD};
    screen_put(s, MARGIN, y, S("›"), 1, mark);
    int x0 = MARGIN + 2, field = s->cols - x0 - MARGIN;
    if (field < 4) return;
    str text = editor_text(&t->ed);
    if (!text.n) {
        input_hint hint = input_hint_for(t);
        int end = x0 + field;
        if (hint.accept && field > 6) {
            end -= 2;
            screen_put(s, x0 + field - 1, y, S("⇥"), 1, STYLE_FG(THEME_FAINT));
        }
        screen_text(s, x0, y, hint.text, STYLE_FG(THEME_TERTIARY), end);
        screen_set_cursor(s, x0, y, !asking);
        return;
    }
    if (a->key_prompt) { /* never draw the key itself, only dots */
        int shown = 0;
        for (size_t i = 0; i < text.n && shown < field - 1;) {
            int w;
            i += utf8_grapheme(text, i, &w);
            shown++;
        }
        for (int i = 0; i < shown; i++)
            screen_put(s, x0 + i, y, S("•"), 1, STYLE_FG(THEME_TEXT));
        screen_set_cursor(s, x0 + shown, y, true);
        return;
    }
    /* horizontal scroll so the cursor stays in view; newlines show as ↵ */
    int cur_col = 0, col = 0;
    for (size_t i = 0; i < text.n;) {
        if (i == t->ed.cursor) cur_col = col;
        int w;
        size_t k = utf8_grapheme(text, i, &w);
        col += text.p[i] == '\n' ? 1 : w;
        i += k;
    }
    if (t->ed.cursor >= text.n) cur_col = col;
    if (cur_col < t->input_scroll) t->input_scroll = cur_col;
    if (cur_col - t->input_scroll >= field) t->input_scroll = cur_col - field + 1;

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
        int x = col - t->input_scroll;
        if (x >= 0 && x + w <= field) screen_put(s, x0 + x, y, g, w, st);
        col += w;
        i += k;
    }
    screen_set_cursor(s, x0 + cur_col - t->input_scroll, y, !asking);
}

/* ---- tips in the status line ---------------------------------------------- */

static bool tip_eligible(app *a) {
    tab *t = cur(a);
    if (!t || !a->focused || a->opts.debug_keys || a->key_prompt) return false;
    if (busy(t) || t->tr.ask.active || t->menu_kind != MENU_NONE) return false;
    if (slash_active(t) || tasks_running(t->tasks)) return false;
    if (a->update_newer && !a->update_seen) return false; /* the release reminder has the spot */
    return !(a->toast_at && loop_now() < a->toast_at + TOAST_MS);
}

static bool pick_tip(app *a) {
    long i = tip_pick(a->cfg, a->tip_used, &a->tip_rng, a->tip_last);
    if (i < 0 || !tip_format((size_t)i, a->cfg, a->tip_used, a->tip, sizeof(a->tip))) return false;
    a->tip_last = i;
    return true;
}

static void on_tip_timer(loop *l, void *ud);

static void tip_arm(app *a, uint64_t delay) {
    if (a->tip_timer) loop_cancel(a->loop, a->tip_timer);
    a->tip_timer = loop_timer(a->loop, delay, 0, on_tip_timer, a);
}

static void on_tip_timer(loop *l, void *ud) {
    UNUSED(l);
    app *a = ud;
    a->tip_timer = 0;
    if (a->tip[0]) { /* it has had its moment */
        a->tip[0] = '\0';
        a->tip_at = 0;
        request_frame(a, true);
        tip_arm(a, TIP_EVERY_MS);
    } else if (!tip_eligible(a) || !pick_tip(a)) {
        tip_arm(a, TIP_RETRY_MS);
    } else {
        a->tip_at = loop_now();
        request_frame(a, true);
        tip_arm(a, TIP_MS);
    }
}

/* Any input dismisses a tip and pushes the next one out. */
static void tip_reset(app *a) {
    if (!a->cfg->tips || a->opts.debug_keys) return;
    a->tip[0] = '\0';
    a->tip_at = 0;
    tip_arm(a, TIP_IDLE_MS);
}

/* `text` in at most `width` columns, ending with an ellipsis when it had to be cut. */
static str clip_text(str text, int width, char *scratch, size_t size) {
    if (utf8_width(text) <= width) return text;
    size_t at = 0;
    int col = 0;
    for (size_t i = 0; i < text.n;) {
        int w;
        size_t k = utf8_grapheme(text, i, &w);
        if (!k || col + w > width - 1 || at + k + sizeof("…") > size) break;
        memcpy(scratch + at, text.p + i, k);
        at += k;
        col += w;
        i += k;
    }
    memcpy(scratch + at, "…", sizeof("…")); /* with its NUL */
    return str_make(scratch, at + sizeof("…") - 1);
}

static void draw_status_tip(tab *t, int y, int left, uint64_t now) {
    app *a = t->a;
    screen *s = &a->scr;
    char line[TIP_MAX + 8];
    snprintf(line, sizeof(line), "tip: %s", a->tip);
    int room = s->cols - MARGIN - left - 2;
    if (room < 12) return; /* no room beside the status text */
    char cut[TIP_MAX + 8];
    str msg = clip_text(str_from(line), room, cut, sizeof(cut));
    double fade = anim_progress(now, a->tip_at + TIP_MS - TIP_FADE_MS, TIP_FADE_MS);
    uint32_t c = color_mix(THEME_SECONDARY, THEME_FAINT, ease_out_cubic(fade));
    screen_text(s, s->cols - MARGIN - utf8_width(msg), y, msg, STYLE_FG(c), s->cols);
}

static void draw_status(tab *t, int y) {
    app *a = t->a;
    screen *s = &a->scr;
    style dim = STYLE_FG(THEME_TERTIARY);
    int x = MARGIN;
    if (a->ntabs > 1) { /* session list, current marked with a star, working ones with a dot */
        for (int i = 0; i < a->ntabs; i++) {
            const tab *o = a->tabs[i];
            char label[16];
            if (i == a->active)
                snprintf(label, sizeof(label), "%d*", i + 1);
            else if (busy(o))
                snprintf(label, sizeof(label), "%d•", i + 1);
            else
                snprintf(label, sizeof(label), "%d", i + 1);
            style st = i == a->active ? (style){THEME_ACCENT, COLOR_DEFAULT, ATTR_BOLD} : dim;
            x = screen_text(s, x, y, str_from(label), st, s->cols);
            x = screen_text(s, x, y, S(" "), dim, s->cols);
        }
        x = screen_text(s, x, y, S("· "), dim, s->cols);
    }
    x = screen_text(s, x, y, str_from(t->model), dim, s->cols);
    if (a->cfg->thinking == LLM_THINK_OFF)
        x = screen_text(s, x, y, S(" · no thinking"), dim, s->cols);
    if (!t->agent)
        x = screen_text(s, x, y, a->key_prompt ? S(" · API key needed") : S(" · no api key"),
                        STYLE_FG(THEME_ERROR), s->cols);
    uint64_t now = loop_now();
    double k = t->auto_at ? ease_out_cubic(anim_progress(now, t->auto_at, AUTO_FADE_MS)) : 1.0;
    if (t->auto_mode || k < 1.0) { /* fades in to the accent, and out the same way */
        double on = t->auto_mode ? k : 1.0 - k;
        x = screen_text(s, x, y, S(" · "), dim, s->cols);
        x = screen_text(s, x, y, S("auto"), STYLE_FG(color_mix(THEME_FAINT, THEME_ACCENT, on)),
                        s->cols);
    }
    size_t bg = tasks_running(t->tasks);
    if (bg) {
        char label[64];
        if (bg == 1)
            snprintf(label, sizeof(label), " · reviewing");
        else
            snprintf(label, sizeof(label), " · %zu reviews", bg);
        x = screen_text(s, x, y, str_from(label), dim, s->cols);
    } else if (t->pending_reviews.len) {
        x = screen_text(s, x, y, S(" · review ready"), dim, s->cols);
    }
    size_t queued = t->agent ? agent_queued(t->agent) : 0;
    if (queued) {
        char label[32];
        snprintf(label, sizeof(label), " · %zu queued", queued);
        screen_text(s, x, y, str_from(label), dim, s->cols);
    }

    char right[96];
    bool hint_update = false;
    if (a->toast_at && now < a->toast_at + TOAST_MS) { /* "Copied", fading out at the end */
        double fade = anim_progress(now, a->toast_at + TOAST_MS - 400, 400);
        str msg = str_from(a->toast);
        uint32_t base = a->toast_ok ? THEME_ADDED : THEME_ACCENT_HI;
        uint32_t c = color_mix(base, THEME_FAINT, ease_out_cubic(fade));
        screen_text(s, s->cols - MARGIN - utf8_width(msg), y, msg, STYLE_FG(c), s->cols);
        return;
    }
    if (t->tr.ask.active) {
        snprintf(right, sizeof(right), "↑↓ choose   ⏎ confirm   ⇧⇥ auto   esc no");
    } else if (t->menu_kind != MENU_NONE) {
        snprintf(right, sizeof(right), "↑↓ choose   ⏎ %s   esc cancel",
                 t->menu_kind == MENU_MODEL      ? "use"
                 : t->menu_kind == MENU_SESSIONS ? "switch"
                                                 : "open");
    } else if (a->key_prompt) {
        snprintf(right, sizeof(right), "⏎ save   esc skip");
    } else if (slash_active(t)) {
        snprintf(right, sizeof(right), "⇥ complete   ⏎ run");
    } else if (busy(t)) {
        snprintf(right, sizeof(right), "esc to stop");
    } else if (tasks_running(t->tasks)) {
        snprintf(right, sizeof(right), "esc to cancel review");
    } else if (a->update_newer && !a->update_seen) {
        snprintf(right, sizeof(right), "dsk update → %s", a->update_tag);
        hint_update = true;
    } else if (a->tip[0] && a->tip_at && now < a->tip_at + TIP_MS) {
        draw_status_tip(t, y, x, now);
        return;
    } else if (t->have_usage && (history_len(t) > 1 || a->spent > 0)) {
        char tok[32];
        fmt_tokens(t->agent ? agent_context(t->agent) : 0, tok, sizeof(tok));
        snprintf(right, sizeof(right), "%s tokens · $%.*f", tok, a->spent < 0.01 ? 4 : 2, a->spent);
    } else {
        snprintf(right, sizeof(right), "/ commands   ⏎ send");
    }
    str r = str_from(right);
    screen_text(s, s->cols - MARGIN - utf8_width(r), y, r,
                hint_update ? STYLE_FG(THEME_ACCENT_HI) : dim, s->cols);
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

static void answer(tab *t, int choice) {
    ask_prompt *q = &t->tr.ask;
    if (!q->active) return;
    bool last = choice == q->count - 1;
    ag_answer ans = last ? AG_DENY : (choice == 1 ? AG_ALLOW_SESSION : AG_ALLOW);
    q->active = false;
    agent_answer(t->agent, ans);
}

/* Keys while the permission prompt is up. */
static bool handle_prompt_key(tab *t, const input_event *ev) {
    ask_prompt *q = &t->tr.ask;
    if (!q->active || ev->kind != INPUT_KEY) return false;
    switch (ev->key) {
    case KEY_UP: q->choice = (q->choice + q->count - 1) % q->count; return true;
    case KEY_DOWN:
    case KEY_TAB: q->choice = (q->choice + 1) % q->count; return true;
    case KEY_ENTER: answer(t, q->choice); return true;
    case KEY_ESCAPE: answer(t, q->count - 1); return true;
    case KEY_CHAR:
        if (ev->mods & (MOD_CTRL | MOD_ALT)) return false;
        if (ev->cp == 'y')
            answer(t, 0);
        else if (ev->cp == 'a' && q->count == 3)
            answer(t, 1);
        else if (ev->cp == 'n')
            answer(t, q->count - 1);
        else if (ev->cp >= '1' && ev->cp < (uint32_t)('1' + q->count))
            answer(t, (int)(ev->cp - '1'));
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

static void render(app *a) {
    uint64_t now = loop_now();
    screen *s = &a->scr;
    screen_clear(s);
    if (a->opts.debug_keys) {
        draw_keys(a);
    } else if (s->cols < 32 || s->rows < 10) {
        draw_centered(s, s->rows / 2, S("make me a little bigger"), STYLE_FG(THEME_TERTIARY));
    } else if (cur(a)) {
        tab *t = cur(a);
        /* frame lines above and below the input, the status line under it all */
        int status_y = s->rows - 1, under_y = s->rows - 2, input_y = s->rows - 3;
        int over_y = s->rows - 4;
        /* a list to choose from sits on the frame line, the conversation above it */
        picker *list = t->menu_kind != MENU_NONE ? &t->menu : slash_active(t) ? &t->slash : NULL;
        int list_h = list ? MIN(picker_height(list), over_y - 4) : 0;
        int content = over_y - 1 - list_h;
        if (t->tr.entries.n && !t->splash_out)
            leave_splash(t); /* words on screen: the whale goes */
        if (!splash_gone(t, now)) draw_splash(t, content, now);
        /* the pings travel only through the open water above the conversation */
        int open = t->tr.entries.n ? transcript_draw(&t->tr, s, content, now) - 1 : content;
        a->content_h = content;
        str copied;
        if (transcript_copied(&t->tr, &copied)) copy_text(a, copied, NULL);
        if (a->cfg->motion) {
            pulse_update(&a->pulse, now, busy(t), input_y);
            /* pings come from the whale while it's there, then from where you type */
            double k = splash_alpha(t, now);
            double ox = lerp(s->cols / 2.0, t->splash_x, k), oy = lerp(input_y, t->splash_y, k);
            pulse_draw_rings(&a->pulse, s, 0, open, ox, oy, now);
        }
        if (list_h) {
            int y0 = over_y - list_h;
            for (int y = y0 - 1; y < over_y; y++) /* clear its space, and a line above */
                for (int x = 0; x < s->cols; x++)
                    screen_put(s, x, y, S(" "), 1, STYLE_DEFAULT);
            int keep = list->max_rows;
            list->max_rows = list_h - (list->title[0] ? 1 : 0);
            picker_draw(list, s, y0, MARGIN, s->cols - MARGIN);
            list->max_rows = keep;
        }
        draw_frame_line(t, over_y, now);
        draw_input(t, input_y);
        draw_frame_line(t, under_y, now);
        draw_status(t, status_y);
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
    tab *t = cur(a);
    uint64_t next = t ? frame_interval(t, a->last_frame) : 0;
    if (next) schedule_after(a, next);
}

static void request_frame(app *a, bool fast) {
    schedule_after(a, fast ? FRAME_FAST_MS : FRAME_CALM_MS);
}

/* ---- input ---------------------------------------------------------------- */

static void clear_input(tab *t) {
    editor_clear(&t->ed);
    t->input_scroll = 0;
}

static void submit(tab *t) {
    app *a = t->a;
    str text = editor_text(&t->ed);
    if (!text.n) return;
    a->update_seen = true; /* the release reminder has had its moment */
    t->tr.scroll = 0;      /* what you send, and what comes of it, is at the bottom */
    const command *cmd;
    str name, args;
    if (command_parse(text, &cmd, &name, &args)) {
        buf line = {0}; /* the editor's text goes away with the clear */
        buf_append_str(&line, text);
        clear_input(t);
        command_parse(buf_str(&line), &cmd, &name, &args);
        run_command(t, cmd, name, args);
        buf_free(&line);
        return;
    }
    if (busy(t)) {
        if (agent_queue(t->agent, text)) {
            clear_input(t);
            toast(a, "Queued");
        }
        return;
    }
    leave_splash(t);
    suggester_clear(&t->suggest);
    uint64_t now = loop_now();
    transcript_add(&t->tr, ENTRY_USER, text, now);
    t->declined = false;
    if (!t->agent)
        notef(t, ENTRY_NOTE, "Set %s to start talking to %s.", t->provider->key_env,
              t->provider->label);
    else
        agent_send(t->agent, text);
    clear_input(t);
}

/* Keys while a slash command is being typed. */
static bool handle_slash_key(tab *t, const input_event *ev) {
    if (ev->kind != INPUT_KEY || !slash_active(t)) return false;
    switch (ev->key) {
    case KEY_UP: picker_move(&t->slash, -1); return true;
    case KEY_DOWN: picker_move(&t->slash, 1); return true;
    case KEY_ESCAPE: clear_input(t); return true;
    case KEY_TAB: {
        const pick_item *it = picker_selected(&t->slash);
        const command *cmd;
        str name, args;
        char line[80];
        snprintf(line, sizeof(line), "/%s", it->key);
        command_parse(str_from(line), &cmd, &name, &args);
        clear_input(t);
        editor_insert(&t->ed, str_from(line));
        if (cmd && cmd->args) editor_insert(&t->ed, S(" "));
        return true;
    }
    case KEY_ENTER: {
        if (ev->mods & (MOD_SHIFT | MOD_ALT)) return false;
        const command *cmd;
        str name, args;
        command_parse(editor_text(&t->ed), &cmd, &name, &args);
        if (!cmd) { /* not a whole name yet: take the one picked in the list */
            char line[80];
            snprintf(line, sizeof(line), "/%s", picker_selected(&t->slash)->key);
            clear_input(t);
            editor_insert(&t->ed, str_from(line));
        }
        submit(t);
        return true;
    }
    default: return false;
    }
}

/* Keys while a menu is open. */
static bool handle_menu_key(tab *t, const input_event *ev) {
    if (t->menu_kind == MENU_NONE) return false;
    if (ev->kind != INPUT_KEY) return true;
    switch (ev->key) {
    case KEY_UP: picker_move(&t->menu, -1); break;
    case KEY_DOWN:
    case KEY_TAB: picker_move(&t->menu, 1); break;
    case KEY_PAGE_UP: picker_move(&t->menu, -LIST_ROWS); break;
    case KEY_PAGE_DOWN: picker_move(&t->menu, LIST_ROWS); break;
    case KEY_ENTER: choose_menu(t); break;
    case KEY_ESCAPE: close_menu(t); break;
    case KEY_CHAR:
        if (ev->mods == MOD_CTRL && (ev->cp == 'c' || ev->cp == 'g')) close_menu(t);
        if (!ev->mods && ev->cp >= '1' && ev->cp <= '9' &&
            ev->cp - '1' < (uint32_t)t->menu.items.n) {
            t->menu.choice = (int)(ev->cp - '1');
            choose_menu(t);
        }
        break;
    default: break;
    }
    return true;
}

static bool handle_suggestion_key(tab *t, const input_event *ev) {
    if (ev->kind != INPUT_KEY || ev->key != KEY_TAB || ev->mods != 0) return false;
    if (!editor_empty(&t->ed)) return false;
    input_hint hint = input_hint_for(t);
    if (!hint.accept || !hint.text.n) return false;
    editor_insert(&t->ed, hint.text);
    t->a->tip_used |= TIP_USED_SUGGEST;
    request_frame(t->a, true);
    return true;
}

/* ---- first run: asking for the API key ------------------------------------ */

/* Overwrite memory before freeing or clearing it: it may have held a key. */
static void wipe_bytes(void *p, size_t n) {
    volatile unsigned char *v = p;
    while (p && n--)
        *v++ = 0;
}

static void wipe_editor(editor *e) {
    wipe_bytes(e->text.data, e->text.cap);
    editor_clear(e);
}

static bool key_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static bool key_chars_ok(str key) {
    if (!key.n || key.n > 512) return false;
    for (size_t i = 0; i < key.n; i++) {
        unsigned char c = (unsigned char)key.p[i];
        if (c <= 0x20 || c >= 0x7f) return false;
    }
    return true;
}

/* ⏎ pressed while asking for the key: save it, open the client, and carry on. */
static void save_entered_key(app *a) {
    tab *t = cur(a);
    str text = editor_text(&t->ed);
    size_t from = 0, to = text.n;
    while (from < to && key_space(text.p[from]))
        from++;
    while (to > from && key_space(text.p[to - 1]))
        to--;
    str key = str_sub(text, from, to);
    if (!key.n) {
        toast(a, "Enter your API key, or esc to skip");
        request_frame(a, true);
        return;
    }
    if (!key_chars_ok(key)) {
        toast(a, "That doesn't look like an API key");
        request_frame(a, true);
        return;
    }
    buf entered = {0};
    buf_append(&entered, key.p, key.n); /* outlives wiping the editor */
    wipe_editor(&t->ed);
    t->input_scroll = 0;
    a->key_prompt = false;

    const llm_provider *p = t->provider;
    buf err = {0};
    bool saved = config_save_key(p, entered.data, &err);
    config_remember_key(p, entered.data);
    buf why = {0};
    bool opened = use_model(t, t->model, &why);
    start_session(t); /* after the client exists, so a saved conversation is restored */
    if (!saved)
        notef(t, ENTRY_ERROR, "Couldn't save the API key: %s. It's used for this session only.",
              err.data ? err.data : "unknown error");
    else if (opened)
        toast_ok(a, "✓ API key saved");
    if (!opened) note(t, ENTRY_ERROR, buf_str(&why));
    wipe_bytes(entered.data, entered.cap);
    buf_free(&entered);
    buf_free(&err);
    buf_free(&why);
    request_frame(a, true);
}

/* esc while asking for the key: carry on without one, as before. */
static void skip_key_prompt(app *a) {
    tab *t = cur(a);
    wipe_editor(&t->ed);
    t->input_scroll = 0;
    a->key_prompt = false;
    start_session(t);
    notef(t, ENTRY_NOTE, "No API key. Set %s, or run dsk again to enter one.",
          t->provider ? t->provider->key_env : "DEEPSEEK_API_KEY");
    request_frame(a, true);
}

/* Keys while dsk asks for the API key: edit as usual (the bar shows dots). */
static void handle_key_prompt(app *a, const input_event *ev) {
    tab *t = cur(a);
    if (ev->kind == INPUT_MOUSE || ev->kind == INPUT_FOCUS_IN || ev->kind == INPUT_FOCUS_OUT)
        return;
    if (ev->kind == INPUT_PASTE) {
        editor_insert(&t->ed, ev->text);
        request_frame(a, true);
        return;
    }
    if (ev->kind != INPUT_KEY) return;
    switch (ev->key) {
    case KEY_ENTER:
        if (!(ev->mods & (MOD_SHIFT | MOD_ALT))) save_entered_key(a);
        return; /* a key has no newlines */
    case KEY_ESCAPE: skip_key_prompt(a); return;
    default: break;
    }
    if (ev->key == KEY_CHAR && ev->mods == MOD_CTRL) {
        switch (ev->cp) {
        case 'c':
            if (!editor_empty(&t->ed))
                wipe_editor(&t->ed);
            else
                loop_stop(a->loop);
            request_frame(a, true);
            return;
        case 'v':
            paste_clipboard(t);
            request_frame(a, true);
            return;
        case 'l':
            screen_invalidate(&a->scr);
            request_frame(a, true);
            return;
        default: break;
        }
    }
    editor_handle(&t->ed, ev);
    request_frame(a, true);
}

/* Keys that open, switch or pick sessions. */
static bool handle_session_key(app *a, const input_event *ev) {
    if (ev->kind != INPUT_KEY) return false;
    const dsk_config *cfg = a->cfg;
    if (keymap_matches(&cfg->key_new, ev)) {
        new_session(a);
        request_frame(a, true);
        return true;
    }
    if (keymap_matches(&cfg->key_next, ev)) {
        select_tab(a, a->active + 1);
        return true;
    }
    if (keymap_matches(&cfg->key_prev, ev)) {
        select_tab(a, a->active - 1);
        return true;
    }
    if (keymap_matches(&cfg->key_pick, ev)) {
        tab *t = cur(a);
        if (t) open_menu(t, MENU_SESSIONS);
        request_frame(a, true);
        return true;
    }
    return false;
}

static void handle_event(app *a, const input_event *ev) {
    if (ev->kind == INPUT_KEY || ev->kind == INPUT_PASTE) tip_reset(a);
    if (ev->kind == INPUT_FOCUS_IN || ev->kind == INPUT_FOCUS_OUT) {
        a->focused = ev->kind == INPUT_FOCUS_IN; /* in the background, the pulse rests */
        a->scr.cursor_dim = !a->focused;
        return;
    }
    if (a->opts.debug_keys) {
        handle_debug_key(a, ev);
        return;
    }
    if (a->key_prompt) {
        handle_key_prompt(a, ev);
        return;
    }
    tab *t = cur(a);
    if (!t) return;
    if (handle_session_key(a, ev)) return;
    if (ev->kind == INPUT_MOUSE) {
        handle_mouse(a, ev);
        return;
    }
    if (ev->kind == INPUT_KEY && transcript_selecting(&t->tr)) {
        bool copy =
            ev->key == KEY_CHAR && ev->cp == 'c' &&
            (ev->mods == MOD_SUPER || ev->mods == MOD_CTRL || ev->mods == (MOD_CTRL | MOD_SHIFT));
        if (copy) { /* habit: copy it (again) */
            transcript_select_copy(&t->tr);
            return;
        }
        if (ev->key == KEY_ESCAPE) {
            transcript_select_clear(&t->tr);
            return;
        }
    }
    if (ev->kind == INPUT_KEY && ev->key == KEY_TAB && ev->mods == MOD_SHIFT) {
        set_auto(t, !t->auto_mode);
        return;
    }
    if (handle_prompt_key(t, ev)) return;
    if (handle_menu_key(t, ev)) return;
    if (ev->kind == INPUT_KEY && ev->key == KEY_CHAR && ev->mods == MOD_CTRL) {
        switch (ev->cp) {
        case 'c':
            if (!editor_empty(&t->ed))
                clear_input(t);
            else if (busy(t))
                agent_cancel(t->agent);
            else
                loop_stop(a->loop);
            return;
        case 'd':
            if (editor_empty(&t->ed)) {
                loop_stop(a->loop);
                return;
            }
            editor_delete(&t->ed);
            return;
        case 'l': screen_invalidate(&a->scr); return;
        case 'v': paste_clipboard(t); return;
        case 'z':
            term_suspend();
            screen_invalidate(&a->scr);
            return;
        default: break;
        }
    }
    if (handle_slash_key(t, ev)) return;
    if (handle_suggestion_key(t, ev)) return;
    if (ev->kind == INPUT_KEY) {
        switch (ev->key) {
        case KEY_ESCAPE:
            if (busy(t))
                agent_cancel(t->agent);
            else if (tasks_running(t->tasks))
                tasks_cancel_all(t->tasks);
            return;
        case KEY_PAGE_UP: t->tr.scroll += MAX(1, t->tr.page - 2); return;
        case KEY_PAGE_DOWN: t->tr.scroll = MAX(0, t->tr.scroll - MAX(1, t->tr.page - 2)); return;
        case KEY_ENTER:
            if (!(ev->mods & (MOD_SHIFT | MOD_ALT))) {
                submit(t);
                return;
            }
            break;
        default: break;
        }
    }
    editor_handle(&t->ed, ev);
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

/* The conversation to start with: a new one, or the one the flags asked for. */
static void start_session(tab *t) {
    app *a = t->a;
    session_data d;
    buf err = {0};
    session *s = resume_open(".", t->model, &a->opts.resume, &d, &err);
    if (!s) {
        notef(t, ENTRY_ERROR, "Couldn't resume: %s.", err.data ? err.data : "unknown error");
        s = session_new(".", t->model);
    }
    adopt_session(t, s, &d);
    session_model(s, t->model);
    session_data_free(&d);
    buf_free(&err);
    if (a->opts.resume.pick) open_menu(t, MENU_RESUME);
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
    a.focused = true;
    a.tip_last = -1;
    a.tip_rng = (uint32_t)time(NULL) ^ (uint32_t)getpid();
    pulse_init(&a.pulse, loop_now());
    input_init(&a.in);
    term_size sz = term_get_size();
    screen_init(&a.scr, sz.cols, sz.rows, term_get_caps()->truecolor);
    a.scr.cursor_drawn = term_get_caps()->multiplexed;

    if (!a.opts.debug_keys) {
        tab *t = add_tab(&a);
        buf why = {0};
        bool opened = use_model(t, t->model, &why);
        buf_free(&why);
        if (opened)
            start_session(t);
        else
            a.key_prompt = true; /* first run: ask for the key before the conversation */
    }

    loop_watch(a.loop, term_input_fd(), LOOP_READ, on_stdin, &a);
    loop_on_signal(a.loop, SIGWINCH, on_resize, &a);
    loop_on_signal(a.loop, SIGTERM, on_quit_signal, &a);
    loop_on_signal(a.loop, SIGHUP, on_quit_signal, &a);
    loop_on_signal(a.loop, SIGINT, on_quit_signal, &a);
    if (!a.opts.debug_keys) start_update_check(&a);
    if (!a.opts.debug_keys && a.cfg->tips) tip_arm(&a, TIP_FIRST_MS);
    request_frame(&a, true);
    loop_run(a.loop);

    term_close();
    for (int i = 0; i < a.ntabs; i++)
        free_tab(a.tabs[i]);
    http_client_free(a.update_http);
    buf_free(&a.update_body);
    loop_free(a.loop);
    screen_free(&a.scr);
    input_free(&a.in);
    buf_free(&a.out);
    return 0;
}

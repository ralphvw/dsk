#include "app/headless.h"

#include "agent/agent.h"
#include "core/utf8.h"
#include "session/session.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/*
 * One turn without a terminal UI: the answer goes to stdout, everything else
 * (tool calls, thinking, usage) to stderr, so `dsk -p ... > out.md` stays clean.
 */
typedef struct {
    loop *loop;
    const dsk_config *cfg;
    agent *agent;
    session *session;
    bool verbose;
    bool color; /* stderr is a terminal */
    bool in_reasoning;
    char last_out;
    llm_usage total;
    bool have_usage;
    int exit_code;
} run;

/* Model and tool text never gets to send control sequences to the terminal. */
static void write_safe(FILE *f, str text) {
    buf clean = {0};
    utf8_sanitize_terminal(text, &clean);
    if (clean.len) fwrite(clean.data, 1, clean.len, f);
    buf_free(&clean);
}

static void err_style(run *r, const char *sgr, str text) {
    if (r->color) fprintf(stderr, "\x1b[%sm", sgr);
    write_safe(stderr, text);
    if (r->color) fputs("\x1b[0m", stderr);
}

static void end_reasoning(run *r) {
    if (!r->in_reasoning) return;
    r->in_reasoning = false;
    fputs("\n\n", stderr);
}

/* Keep stdout's answer and stderr's notes from running into each other on a terminal. */
static void end_line(run *r) {
    if (r->last_out && r->last_out != '\n') {
        fputc('\n', stdout);
        r->last_out = '\n';
    }
    fflush(stdout);
}

static void print_usage(run *r) {
    const llm_usage *u = &r->total;
    double cost = llm_cost(r->cfg->model, u, time(NULL));
    char line[200];
    int n = snprintf(line, sizeof(line), "%ld in (%ld cached) · %ld out (%ld thinking)", u->input,
                     u->cached, u->output, u->reasoning);
    if (cost >= 0.0 && n > 0 && (size_t)n < sizeof(line))
        snprintf(line + n, sizeof(line) - (size_t)n, " · $%.4f", cost);
    err_style(r, "2", str_from(line));
    fputc('\n', stderr);
}

static void add_usage(run *r, const llm_usage *u) {
    r->total.input += u->input;
    r->total.cached += u->cached;
    r->total.output += u->output;
    r->total.reasoning += u->reasoning;
    r->have_usage = true;
}

/* Save what's new in the conversation. */
static void save(run *r) {
    size_t n;
    const llm_message *h = agent_history(r->agent, &n);
    session_follow(r->session, h, n);
}

static void on_event(const ag_event *ev, void *ud) {
    run *r = ud;
    switch (ev->kind) {
    case AG_STEP:
    case AG_QUEUED: break;
    case AG_REASONING:
        if (r->verbose) {
            r->in_reasoning = true;
            err_style(r, "2", ev->text);
        }
        break;
    case AG_CONTENT:
        end_reasoning(r);
        write_safe(stdout, ev->text);
        fflush(stdout);
        if (ev->text.n) r->last_out = ev->text.p[ev->text.n - 1];
        break;
    case AG_RETRY:
        end_reasoning(r);
        fprintf(stderr, "dsk: retrying in %.1fs (attempt %d of %d)\n",
                (double)ev->delay_ms / 1000.0, ev->attempt, ev->max_attempts);
        break;
    case AG_STEP_DONE:
        end_reasoning(r);
        if (strcmp(ev->finish_reason, "stop") != 0 &&
            strcmp(ev->finish_reason, "tool_calls") != 0) {
            end_line(r);
            fprintf(stderr, "dsk: the reply stopped early (%s)\n", ev->finish_reason);
        }
        if (ev->usage) add_usage(r, ev->usage);
        save(r);
        break;
    case AG_TOOL: {
        end_line(r);
        const tool_plan *p = tool_plan_of(ev->job);
        err_style(r, "34", S("● "));
        err_style(r, "1", str_from(p->verb));
        fputc(' ', stderr);
        str subject = buf_str(&p->subject);
        const char *nl = memchr(subject.p, '\n', subject.n);
        if (nl) subject.n = (size_t)(nl - subject.p);
        err_style(r, "0", subject);
        fputc('\n', stderr);
        break;
    }
    case AG_ASK:
    case AG_TOOL_RUN: break;
    case AG_TOOL_DONE: {
        const tool_result *res = tool_result_of(ev->job);
        err_style(r, res->is_error ? "31" : "2", S("  "));
        err_style(r, res->is_error ? "31" : "2", buf_str(&res->summary));
        fputc('\n', stderr);
        save(r);
        break;
    }
    case AG_COMPACT:
        end_line(r);
        err_style(r, "2", S("dsk: the conversation is nearly too long; summarizing it first\n"));
        break;
    case AG_COMPACTED: {
        if (ev->usage) add_usage(r, ev->usage);
        size_t n;
        agent_history(r->agent, &n);
        session_compacted(r->session, agent_summary(r->agent), n);
        break;
    }
    case AG_ERROR:
        end_reasoning(r);
        end_line(r);
        fputs("dsk: ", stderr);
        write_safe(stderr, ev->text);
        fputc('\n', stderr);
        r->exit_code = 1;
        break;
    case AG_DONE:
        end_reasoning(r);
        end_line(r);
        save(r);
        if (ev->reason == AG_END_LIMIT)
            fputs("dsk: stopped after too many tool rounds in one turn\n", stderr);
        if (r->verbose && r->have_usage) print_usage(r);
        if (session_error(r->session)) {
            fprintf(stderr, "dsk: not saved: %s\n", session_error(r->session));
        } else if (r->verbose) {
            err_style(r, "2", str_from(session_id(r->session)));
            fputc('\n', stderr);
        }
        loop_stop(r->loop);
        break;
    }
}

static void on_interrupt(loop *l, int signo, void *ud) {
    UNUSED(signo);
    run *r = ud;
    r->exit_code = 130;
    agent_cancel(r->agent);
    loop_stop(l);
}

static bool read_all(FILE *f, buf *out) {
    char chunk[8192];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
        buf_append(out, chunk, n);
    return !ferror(f);
}

int headless_run(const dsk_config *cfg, const char *prompt, const headless_options *opts) {
    const llm_provider *provider = llm_provider_for(cfg->model);
    llm_config lc = config_provider(provider);
    if (!lc.api_key) {
        fprintf(stderr, "dsk: set %s to your %s API key, or run dsk to enter it\n",
                provider->key_env, provider->label);
        return 1;
    }
    if (opts->resume.pick) {
        fputs("dsk: with -p, -r needs the id of the session to continue\n", stderr);
        return 2;
    }
    buf text = {0};
    if (!strcmp(prompt, "-")) {
        if (!read_all(stdin, &text)) {
            fputs("dsk: couldn't read stdin\n", stderr);
            buf_free(&text);
            return 1;
        }
    } else {
        buf_puts(&text, prompt);
    }
    if (!text.len) {
        fputs("dsk: the prompt is empty\n", stderr);
        buf_free(&text);
        return 2;
    }

    session_data saved;
    buf err = {0};
    run r = {.cfg = cfg, .verbose = opts->verbose, .color = isatty(STDERR_FILENO)};
    r.session = resume_open(".", cfg->model, &opts->resume, &saved, &err);
    if (!r.session) {
        fprintf(stderr, "dsk: %s\n", err.data);
        buf_free(&err);
        buf_free(&text);
        return 1;
    }
    r.loop = loop_new();
    llm_client *client = llm_open(provider, r.loop, &lc);
    const llm_model *model = llm_model_find(cfg->model);
    agent_config ac = {
        .loop = r.loop,
        .client = client,
        .params = config_params(cfg),
        .context_window = model ? model->context : 0,
        .cwd = ".",
        .policy = opts->yes ? AG_AUTO_ALLOW : AG_AUTO_DENY,
    };
    r.agent = agent_new(&ac, on_event, &r);
    if (saved.n || saved.summary) {
        agent_restore(r.agent, saved.messages + saved.context_from, saved.n - saved.context_from,
                      saved.summary);
        size_t n;
        agent_history(r.agent, &n);
        session_mark_saved(r.session, n);
    }
    session_model(r.session, cfg->model);
    session_data_free(&saved);
    loop_on_signal(r.loop, SIGINT, on_interrupt, &r);
    loop_on_signal(r.loop, SIGTERM, on_interrupt, &r);
    agent_send(r.agent, buf_str(&text));
    loop_run(r.loop);

    agent_free(r.agent);
    session_close(r.session);
    llm_close(client);
    loop_free(r.loop);
    buf_free(&err);
    buf_free(&text);
    return r.exit_code;
}

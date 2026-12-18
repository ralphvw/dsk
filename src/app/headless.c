#include "app/headless.h"

#include "api/client.h"
#include "api/pricing.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    loop *loop;
    const dsk_config *cfg;
    ds_stream *stream;
    bool verbose;
    bool color; /* stderr is a terminal */
    bool in_reasoning;
    char last_out;
    int exit_code;
} run;

static void err_dim(run *r, str text) {
    if (r->color) fputs("\x1b[2m", stderr);
    fwrite(text.p, 1, text.n, stderr);
    if (r->color) fputs("\x1b[0m", stderr);
}

static void end_reasoning(run *r) {
    if (!r->in_reasoning) return;
    r->in_reasoning = false;
    fputs("\n\n", stderr);
}

static void print_usage(run *r, const ds_usage *u) {
    double cost = ds_cost(r->cfg->model, u, time(NULL));
    char line[200];
    int n = snprintf(line, sizeof(line), "%ld in (%ld cached) · %ld out (%ld thinking)", u->prompt,
                     u->cache_hit, u->completion, u->reasoning);
    if (cost >= 0.0 && n > 0 && (size_t)n < sizeof(line))
        snprintf(line + n, sizeof(line) - (size_t)n, " · $%.4f", cost);
    err_dim(r, str_from(line));
    fputc('\n', stderr);
}

static void on_event(const ds_event *ev, void *ud) {
    run *r = ud;
    switch (ev->kind) {
    case DS_EV_REASONING:
        if (r->verbose) {
            r->in_reasoning = true;
            err_dim(r, ev->text);
        }
        break;
    case DS_EV_CONTENT:
        end_reasoning(r);
        fwrite(ev->text.p, 1, ev->text.n, stdout);
        fflush(stdout);
        r->last_out = ev->text.p[ev->text.n - 1];
        break;
    case DS_EV_TOOL_CALL:
    case DS_EV_USAGE: break;
    case DS_EV_RETRY:
        end_reasoning(r);
        fprintf(stderr, "dsk: retrying in %.1fs (attempt %d of %d)\n",
                (double)ev->delay_ms / 1000.0, ev->attempt, ev->max_attempts);
        break;
    case DS_EV_DONE:
        end_reasoning(r);
        if (r->last_out && r->last_out != '\n') fputc('\n', stdout);
        fflush(stdout);
        if (strcmp(ev->finish_reason, "stop") != 0 && strcmp(ev->finish_reason, "tool_calls") != 0)
            fprintf(stderr, "dsk: the reply stopped early (%s)\n", ev->finish_reason);
        if (r->verbose && ev->usage) print_usage(r, ev->usage);
        r->stream = NULL;
        loop_stop(r->loop);
        break;
    case DS_EV_ERROR:
        end_reasoning(r);
        if (r->last_out && r->last_out != '\n') fputc('\n', stdout);
        fflush(stdout);
        fprintf(stderr, "dsk: %.*s\n", (int)ev->text.n, ev->text.p);
        r->exit_code = 1;
        r->stream = NULL;
        loop_stop(r->loop);
        break;
    }
}

static void on_interrupt(loop *l, int signo, void *ud) {
    UNUSED(signo);
    run *r = ud;
    ds_cancel(r->stream);
    r->stream = NULL;
    r->exit_code = 130;
    loop_stop(l);
}

static bool read_all(FILE *f, buf *out) {
    char chunk[8192];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
        buf_append(out, chunk, n);
    return !ferror(f);
}

int headless_run(const dsk_config *cfg, const char *prompt, bool verbose) {
    if (!cfg->api_key) {
        fputs("dsk: set DEEPSEEK_API_KEY to your DeepSeek API key\n", stderr);
        return 1;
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

    run r = {.cfg = cfg, .verbose = verbose, .color = isatty(STDERR_FILENO)};
    r.loop = loop_new();
    ds_client *client = ds_client_new(r.loop, &(ds_config){cfg->api_key, cfg->base_url, 0, 0});
    ds_message msg = ds_message_text(DS_USER, buf_str(&text));
    ds_params params = config_params(cfg);
    loop_on_signal(r.loop, SIGINT, on_interrupt, &r);
    loop_on_signal(r.loop, SIGTERM, on_interrupt, &r);
    r.stream = ds_chat(client, &params, &msg, 1, on_event, &r);
    loop_run(r.loop);

    ds_client_free(client);
    loop_free(r.loop);
    ds_message_free(&msg);
    buf_free(&text);
    return r.exit_code;
}

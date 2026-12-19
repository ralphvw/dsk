#include "app/review.h"
#include "app/tasks.h"
#include "core/str.h"
#include "test.h"

#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---- fake provider --------------------------------------------------------- */

#define MAX_REQ 8

typedef struct {
    const char *content;
    const char *tool_name;
    const char *tool_args;
    llm_usage usage;
    bool has_usage;
    bool error;
    const char *error_text;
    int delay_ms;
} fake_reply;

typedef struct fake_ctx fake_ctx;

typedef struct {
    llm_stream base;
    fake_ctx *ctx;
    llm_event_fn fn;
    void *ud;
    loop_timer_id timer;
    size_t reply_index;
    bool cancelled;
} fake_stream;

typedef struct {
    llm_client base;
    fake_ctx *ctx;
} fake_client;

typedef struct {
    char model[64];
    size_t ntools;
    char tools[8][32];
    buf content;
} fake_request;

struct fake_ctx {
    loop *l;
    fake_client client;
    fake_stream streams[MAX_REQ];
    fake_request req[MAX_REQ];
    size_t nreq, nchats, opens, closes;
    const fake_reply *replies;
    size_t nreplies;
};

static fake_ctx *g_fake;

static llm_client *fake_open(loop *l, const llm_config *cfg) {
    UNUSED(l);
    UNUSED(cfg);
    g_fake->opens++;
    return &g_fake->client.base;
}

static void fake_close(llm_client *c) {
    UNUSED(c);
    g_fake->closes++;
}

static void on_fake_timer(loop *l, void *ud) {
    UNUSED(l);
    fake_stream *s = ud;
    s->timer = 0;
    if (s->cancelled) return;
    fake_ctx *ctx = s->ctx;
    static const fake_reply fallback = {.content = "done"};
    const fake_reply *r =
        s->reply_index < ctx->nreplies ? &ctx->replies[s->reply_index] : &fallback;
    if (r->error) {
        llm_event ev = {.kind = LLM_EV_ERROR,
                        .text = str_from(r->error_text ? r->error_text : "fake error")};
        s->fn(&ev, s->ud);
        return;
    }
    if (r->content && *r->content) {
        llm_event ev = {.kind = LLM_EV_CONTENT, .text = str_from(r->content)};
        s->fn(&ev, s->ud);
    }
    llm_tool_call call = {
        .id = (char *)"call_1", .name = (char *)r->tool_name, .arguments = (char *)r->tool_args};
    llm_message m = {.role = LLM_ASSISTANT, .content = (char *)(r->content ? r->content : "")};
    if (r->tool_name) {
        m.tool_calls = &call;
        m.ntool_calls = 1;
    }
    llm_event done = {.kind = LLM_EV_DONE,
                      .message = &m,
                      .finish_reason = r->tool_name ? "tool_calls" : "stop",
                      .usage = r->has_usage ? &r->usage : NULL};
    s->fn(&done, s->ud);
}

static llm_stream *fake_chat(llm_client *c, const llm_params *p, const llm_message *msgs, size_t n,
                             llm_event_fn fn, void *ud) {
    fake_ctx *ctx = g_fake;
    size_t index = ctx->nchats++;
    fake_stream *s = &ctx->streams[index % MAX_REQ];
    *s = (fake_stream){.ctx = ctx,
                       .reply_index = index,
                       .fn = fn,
                       .ud = ud,
                       .base = {.provider = &(llm_provider){0}}};
    s->base.provider = c->provider;
    if (index < MAX_REQ) {
        fake_request *rq = &ctx->req[ctx->nreq++];
        snprintf(rq->model, sizeof(rq->model), "%s", p->model ? p->model : "");
        rq->ntools = MIN(p->ntools, ARRAY_LEN(rq->tools));
        for (size_t i = 0; i < rq->ntools; i++)
            snprintf(rq->tools[i], sizeof(rq->tools[0]), "%s", p->tools[i].name);
        buf_clear(&rq->content);
        for (size_t i = 0; i < n; i++)
            if (msgs[i].content) {
                buf_puts(&rq->content, msgs[i].content);
                buf_putc(&rq->content, '\n');
            }
    }
    const fake_reply *r =
        index < ctx->nreplies ? &ctx->replies[index] : &(fake_reply){.content = "done"};
    s->timer = loop_timer(ctx->l, (uint64_t)r->delay_ms, 0, on_fake_timer, s);
    return &s->base;
}

static void fake_cancel(llm_stream *base) {
    fake_stream *s = (fake_stream *)base;
    s->cancelled = true;
    if (s->timer) {
        loop_cancel(s->ctx->l, s->timer);
        s->timer = 0;
    }
}

static double fake_cost(const char *model, const llm_usage *u, time_t when) {
    UNUSED(model);
    UNUSED(u);
    UNUSED(when);
    return -1;
}

static const llm_provider FAKE_PROVIDER = {
    .name = "fake",
    .label = "Fake",
    .key_env = "FAKE_KEY",
    .url_env = NULL,
    .open = fake_open,
    .close = fake_close,
    .chat = fake_chat,
    .cancel = fake_cancel,
    .cost = fake_cost,
    .balance = NULL,
};

/* ---- notifications --------------------------------------------------------- */

static loop *g_loop;
static bool g_finished;
static int g_finished_count;
static task_state g_state;
static buf g_output, g_error;
static llm_usage g_task_usage;
static llm_usage g_notified_usage;
static size_t g_usage_events;

static void on_notify(void *ud, const task *t, const llm_usage *usage, bool finished) {
    UNUSED(ud);
    if (usage) {
        g_usage_events++;
        g_notified_usage.input += usage->input;
        g_notified_usage.cached += usage->cached;
        g_notified_usage.output += usage->output;
        g_notified_usage.reasoning += usage->reasoning;
    }
    if (finished) {
        g_finished = true;
        g_finished_count++;
        g_state = t->state;
        buf_clear(&g_output);
        buf_append_str(&g_output, buf_str(&t->output));
        buf_clear(&g_error);
        buf_append_str(&g_error, buf_str(&t->error));
        g_task_usage = t->usage;
        if (g_loop) loop_stop(g_loop);
    }
}

static void reset_fake(fake_ctx *ctx, loop *l, const fake_reply *replies, size_t nreplies) {
    memset(ctx, 0, sizeof(*ctx));
    ctx->l = l;
    ctx->client.ctx = ctx;
    ctx->client.base.provider = &FAKE_PROVIDER;
    ctx->replies = replies;
    ctx->nreplies = nreplies;
    g_fake = ctx;
    g_loop = l;
    g_finished = false;
    g_finished_count = 0;
    g_state = TASK_RUNNING;
    buf_clear(&g_output);
    buf_clear(&g_error);
    memset(&g_task_usage, 0, sizeof(g_task_usage));
    memset(&g_notified_usage, 0, sizeof(g_notified_usage));
    g_usage_events = 0;
}

static void release_fake(fake_ctx *ctx) {
    for (size_t i = 0; i < ctx->nreq; i++)
        buf_free(&ctx->req[i].content);
    g_fake = NULL;
    g_loop = NULL;
}

/* ---- tests ----------------------------------------------------------------- */

static void read_only_task(void) {
    const char *const allowed[] = {"read_file", "glob", "grep"};
    fake_reply replies[] = {
        {.tool_name = "write_file",
         .tool_args = "{\"path\":\"should-not-exist\",\"content\":\"bad\"}",
         .has_usage = true,
         .usage = {.input = 10, .output = 2}},
        {.content = "Review looks good.", .has_usage = true, .usage = {.input = 20, .output = 5}},
    };
    loop *l = loop_new();
    fake_ctx ctx;
    reset_fake(&ctx, l, replies, ARRAY_LEN(replies));
    task_manager *m = tasks_new(l, on_notify, NULL);
    task_spec spec = {
        .name = "review",
        .title = S("Review · main...HEAD"),
        .prompt = S("please review"),
        .system_prompt = "system",
        .cwd = ".",
        .model = "fake-model",
        .provider = &FAKE_PROVIDER,
        .params = {.model = "fake-model"},
        .allowed_tools = allowed,
        .nallowed_tools = ARRAY_LEN(allowed),
        .max_steps = 4,
    };
    uint64_t id = task_start(m, &spec);
    CHECK(id != 0);
    CHECK_EQ(tasks_running(m), 1);
    loop_run(l);

    CHECK(g_finished);
    CHECK_EQ(g_finished_count, 1);
    CHECK_EQ(g_state, TASK_DONE);
    CHECK_STR(buf_str(&g_output), "Review looks good.");
    CHECK_EQ(g_error.len, 0);
    CHECK_EQ(tasks_running(m), 0);
    CHECK_EQ(ctx.nreq, 2);
    CHECK_EQ(ctx.req[0].ntools, 3);
    bool has_read = false, has_glob = false, has_grep = false, has_write = false;
    for (size_t i = 0; i < ctx.req[0].ntools; i++) {
        has_read |= !strcmp(ctx.req[0].tools[i], "read_file");
        has_glob |= !strcmp(ctx.req[0].tools[i], "glob");
        has_grep |= !strcmp(ctx.req[0].tools[i], "grep");
        has_write |= !strcmp(ctx.req[0].tools[i], "write_file");
    }
    CHECK(has_read && has_glob && has_grep && !has_write);
    CHECK_STR(str_from(ctx.req[0].model), "fake-model");
    CHECK(str_find(buf_str(&ctx.req[0].content), S("please review")) != NULL);
    CHECK(str_find(buf_str(&ctx.req[1].content), S("isn't available")) != NULL);

    CHECK_EQ(g_usage_events, 2);
    CHECK_EQ(g_notified_usage.input, 30);
    CHECK_EQ(g_notified_usage.output, 7);
    CHECK_EQ(g_task_usage.input, 30);
    CHECK_EQ(g_task_usage.output, 7);
    CHECK_EQ(ctx.opens, 1);

    tasks_free(m);
    CHECK_EQ(ctx.closes, 1);
    loop_free(l);
    release_fake(&ctx);
}

static void cancel_task(void) {
    fake_reply replies[] = {{.content = "late", .delay_ms = 5000}};
    loop *l = loop_new();
    fake_ctx ctx;
    reset_fake(&ctx, l, replies, ARRAY_LEN(replies));
    task_manager *m = tasks_new(l, on_notify, NULL);
    task_spec spec = {
        .name = "review",
        .prompt = S("review"),
        .model = "fake-model",
        .provider = &FAKE_PROVIDER,
        .params = {.model = "fake-model"},
        .max_steps = 2,
    };
    uint64_t id = task_start(m, &spec);
    CHECK(id != 0);
    CHECK(task_cancel(m, id));
    CHECK(g_finished);
    CHECK_EQ(g_state, TASK_CANCELLED);
    CHECK_EQ(tasks_running(m), 0);
    CHECK_EQ(ctx.nreq, 1);

    tasks_free(m);
    CHECK_EQ(ctx.closes, 1);
    loop_free(l);
    release_fake(&ctx);
}

static int g_queued_events, g_done_events;
static buf g_queued_text;

static void on_queue_event(const ag_event *ev, void *ud) {
    UNUSED(ud);
    switch (ev->kind) {
    case AG_QUEUED:
        g_queued_events++;
        buf_append_str(&g_queued_text, ev->text);
        break;
    case AG_DONE:
        g_done_events++;
        if (g_loop) loop_stop(g_loop);
        break;
    case AG_ERROR: CHECK(0); break;
    default: break;
    }
}

static void on_unused_event(const ag_event *ev, void *ud) {
    UNUSED(ev);
    UNUSED(ud);
}

static void queues_messages(void) {
    fake_reply replies[] = {
        {.content = "first answer", .delay_ms = 10},
        {.content = "second answer"},
    };
    loop *l = loop_new();
    fake_ctx ctx;
    reset_fake(&ctx, l, replies, ARRAY_LEN(replies));
    g_queued_events = g_done_events = 0;
    buf_clear(&g_queued_text);

    agent_config ac = {
        .loop = l,
        .client = &ctx.client.base,
        .params = {.model = "fake-model"},
        .cwd = ".",
        .max_steps = 4,
    };
    agent *a = agent_new(&ac, on_queue_event, NULL);
    agent_send(a, S("first"));
    CHECK(agent_busy(a));
    CHECK(agent_queue(a, S("extra context")));
    CHECK_EQ(agent_queued(a), 1);
    loop_run(l);

    CHECK_EQ(g_queued_events, 1);
    CHECK_STR(buf_str(&g_queued_text), "extra context");
    CHECK_EQ(g_done_events, 1);
    CHECK_EQ(agent_queued(a), 0);
    size_t n;
    const llm_message *h = agent_history(a, &n);
    CHECK_EQ(n, 5);
    CHECK_STR(str_from(h[1].content), "first");
    CHECK_STR(str_from(h[3].content), "extra context");
    CHECK_STR(str_from(h[4].content), "second answer");
    CHECK_EQ(ctx.nreq, 2);
    CHECK(str_find(buf_str(&ctx.req[1].content), S("extra context")) != NULL);

    agent_free(a);
    loop_free(l);
    release_fake(&ctx);
}

static void injects_message(void) {
    loop *l = loop_new();
    agent_config ac = {.loop = l, .params = {.model = "fake-model"}, .cwd = "."};
    agent *a = agent_new(&ac, on_unused_event, NULL);
    size_t n;
    const llm_message *h = agent_history(a, &n);
    CHECK_EQ(n, 1); /* system prompt */
    CHECK(agent_add_message(a, LLM_ASSISTANT, S("Review · main...HEAD")));
    h = agent_history(a, &n);
    CHECK_EQ(n, 2);
    CHECK_EQ(h[1].role, LLM_ASSISTANT);
    CHECK_STR(str_from(h[1].content), "Review · main...HEAD");
    agent_free(a);
    loop_free(l);
}

static void review_prompt(void) {
    buf out = {0};
    review_build_prompt("main", S("@@ -1 +1 @@\n-old\n+new\n"), &out);
    CHECK(str_find(buf_str(&out), S("main...HEAD")) != NULL);
    CHECK(str_find(buf_str(&out), S("-old")) != NULL);
    CHECK(str_find(buf_str(&out), S("+new")) != NULL);
    CHECK(str_find(buf_str(&out), S("```diff")) != NULL);
    CHECK(str_find(str_from(review_system_prompt()), S("read-only")) != NULL);

    /* A diff containing a code fence gets a longer delimiter. */
    review_build_prompt("main", S("+```c\n+int x;\n"), &out);
    CHECK(str_find(buf_str(&out), S("````diff")) != NULL);
    CHECK(str_find(buf_str(&out), S("````\n")) != NULL);
    CHECK_EQ(review_diff_limit(0), (size_t)1 << 20);
    CHECK_EQ(review_diff_limit(32000), (size_t)64000);

    size_t n;
    const char *const *tools = review_tools(&n);
    CHECK_EQ(n, 3);
    CHECK(!strcmp(tools[0], "read_file") && !strcmp(tools[1], "glob") && !strcmp(tools[2], "grep"));
    buf_free(&out);

    buf diff = {0}, err = {0};
    CHECK(!review_collect_diff(".", "-bad", review_diff_limit(0), &diff, &err));
    CHECK(err.len > 0);
    buf_free(&diff);
    buf_free(&err);
}

static void collects_git_diff(void) {
    char dir[] = "/tmp/dsk-review-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char cmd[1024];
    snprintf(cmd, sizeof(cmd),
             "cd '%s' && git init -q && printf 'a\\nb\\n' > f.txt && git add f.txt && "
             "git -c user.email=t@example.com -c user.name=tester -c commit.gpgsign=false "
             "commit -qm one && printf 'a\\nc\\n' > f.txt && git add f.txt && "
             "git -c user.email=t@example.com -c user.name=tester -c commit.gpgsign=false "
             "commit -qm two",
             dir);
    CHECK(system(cmd) == 0);
    buf diff = {0}, err = {0};
    CHECK(review_collect_diff(dir, "HEAD~1", review_diff_limit(0), &diff, &err));
    CHECK(str_find(buf_str(&diff), S("-b")) != NULL);
    CHECK(str_find(buf_str(&diff), S("+c")) != NULL);
    CHECK(review_collect_diff(dir, "HEAD~1", 20, &diff, &err));
    CHECK(str_find(buf_str(&diff), S("[diff truncated")) != NULL);
    buf_free(&diff);
    buf_free(&err);
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    CHECK(system(cmd) == 0);
}

int main(void) {
    RUN(read_only_task);
    RUN(cancel_task);
    RUN(queues_messages);
    RUN(injects_message);
    RUN(review_prompt);
    RUN(collects_git_diff);
    buf_free(&g_output);
    buf_free(&g_error);
    buf_free(&g_queued_text);
    return TEST_EXIT();
}

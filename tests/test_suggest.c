#include "app/suggest.h"

#include "core/utf8.h"
#include "test.h"

#include <string.h>

static str lit(const char *s) {
    return str_from(s);
}

static void cleans_model_output(void) {
    buf out = {0};
    CHECK(suggest_clean(S("  \"Run the tests\" \n"), &out));
    CHECK_STR(buf_str(&out), "Run the tests");

    CHECK(suggest_clean(S("\n\n- Add a test\nsecond line"), &out));
    CHECK_STR(buf_str(&out), "Add a test");

    CHECK(suggest_clean(S("1. Fix the bug"), &out));
    CHECK_STR(buf_str(&out), "Fix the bug");

    CHECK(suggest_clean(S("```\nRefactor the parser\n```"), &out));
    CHECK_STR(buf_str(&out), "Refactor the parser");

    CHECK(!suggest_clean(S(" \n\t\n"), &out));
    CHECK_EQ(out.len, 0);
    CHECK(!suggest_clean(S("```\n```"), &out));

    buf big = {0};
    for (int i = 0; i < 100; i++)
        buf_puts(&big, "é");
    CHECK(suggest_clean(buf_str(&big), &out));
    CHECK(out.len <= 120);
    CHECK(utf8_valid(buf_str(&out)));
    buf_free(&big);
    buf_free(&out);
}

static void builds_context(void) {
    buf out = {0};
    llm_message only_system[] = {{.role = LLM_SYSTEM, .content = (char *)"system prompt"}};
    suggest_user_prompt(only_system, ARRAY_LEN(only_system), S(""), &out);
    CHECK_EQ(out.len, 0);

    llm_message msgs[] = {
        {.role = LLM_SYSTEM, .content = (char *)"secret system prompt"},
        {.role = LLM_USER, .content = (char *)"fix the parser"},
        {.role = LLM_ASSISTANT, .content = (char *)"I updated parse.c."},
    };
    suggest_user_prompt(msgs, ARRAY_LEN(msgs), S(""), &out);
    CHECK(str_find(buf_str(&out), S("fix the parser")) != NULL);
    CHECK(str_find(buf_str(&out), S("I updated parse.c.")) != NULL);
    CHECK(str_find(buf_str(&out), S("secret system prompt")) == NULL);
    CHECK(str_find(buf_str(&out), S("Suggest the user's next message.")) != NULL);

    suggest_user_prompt(only_system, ARRAY_LEN(only_system), S("We fixed the tests."), &out);
    CHECK(str_find(buf_str(&out), S("We fixed the tests.")) != NULL);

    /* The context keeps a tail of a long conversation, not the oldest messages. */
    char big[5][601];
    for (size_t i = 0; i < ARRAY_LEN(big); i++) {
        big[i][0] = (char)('A' + (int)i);
        memset(big[i] + 1, 'x', 599);
        big[i][600] = '\0';
    }
    llm_message many[] = {
        {.role = LLM_SYSTEM, .content = (char *)"system"}, {.role = LLM_USER, .content = big[0]},
        {.role = LLM_ASSISTANT, .content = big[1]},        {.role = LLM_USER, .content = big[2]},
        {.role = LLM_ASSISTANT, .content = big[3]},        {.role = LLM_USER, .content = big[4]},
    };
    suggest_user_prompt(many, ARRAY_LEN(many), S(""), &out);
    CHECK(str_find(buf_str(&out), lit("Axxx")) == NULL);
    CHECK(str_find(buf_str(&out), lit("Exxx")) != NULL);
    buf_free(&out);
}

/* ---- async suggester ------------------------------------------------------ */

typedef struct {
    llm_stream base;
    llm_event_fn fn;
    void *ud;
    llm_params params;
    size_t nmsgs;
    buf system, user;
    int chats, cancels;
} fake;

static fake *g_fake;

static llm_client *fake_open(loop *l, const llm_config *cfg) {
    UNUSED(l);
    UNUSED(cfg);
    return NULL;
}
static void fake_close(llm_client *c) {
    UNUSED(c);
}
static double fake_cost(const char *model, const llm_usage *u, time_t when) {
    UNUSED(model);
    UNUSED(u);
    UNUSED(when);
    return -1;
}
static llm_stream *fake_chat(llm_client *c, const llm_params *p, const llm_message *msgs, size_t n,
                             llm_event_fn fn, void *ud) {
    UNUSED(c);
    fake *f = g_fake;
    f->chats++;
    f->fn = fn;
    f->ud = ud;
    f->params = *p;
    f->nmsgs = n;
    buf_clear(&f->system);
    buf_clear(&f->user);
    for (size_t i = 0; i < n; i++) {
        if (msgs[i].role == LLM_SYSTEM)
            buf_append_str(&f->system, str_from(msgs[i].content));
        else if (i == 1)
            buf_append_str(&f->user, str_from(msgs[i].content));
    }
    return &f->base;
}
static void fake_cancel(llm_stream *base) {
    fake *f = (fake *)base;
    f->cancels++;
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

static int ready_count;
static llm_usage ready_usage;
static bool have_ready_usage;
static void on_ready(void *ud, const llm_usage *usage) {
    UNUSED(ud);
    ready_count++;
    if (usage) {
        ready_usage = *usage;
        have_ready_usage = true;
    }
}

static void fake_event(fake *f, llm_event_kind kind, const char *text) {
    llm_event ev = {.kind = kind, .text = str_from(text)};
    f->fn(&ev, f->ud);
}

static void suggester_flow(void) {
    fake f = {0};
    f.base.provider = &FAKE_PROVIDER;
    g_fake = &f;
    ready_count = 0;

    suggester s;
    suggester_init(&s, on_ready, NULL);
    llm_client client = {.provider = &FAKE_PROVIDER};
    llm_message hist[] = {
        {.role = LLM_SYSTEM, .content = (char *)"system prompt"},
        {.role = LLM_USER, .content = (char *)"add a test"},
        {.role = LLM_ASSISTANT, .content = (char *)"Done."},
    };
    llm_params p = {.model = "test-model", .thinking = LLM_THINK_OFF, .max_tokens = 64};

    suggester_request(&s, &client, &p, hist, ARRAY_LEN(hist), S(""));
    CHECK_EQ(f.chats, 1);
    CHECK_EQ(f.nmsgs, 2);
    CHECK_EQ(f.params.thinking, LLM_THINK_OFF);
    CHECK_EQ(f.params.max_tokens, 64);
    CHECK(str_eq(str_from(f.params.model), S("test-model")));
    CHECK(f.system.len > 0);
    CHECK(str_find(buf_str(&f.user), S("Done.")) != NULL);
    CHECK_EQ(suggester_text(&s).n, 0);

    /* Content only becomes the suggestion once the reply is complete. */
    fake_event(&f, LLM_EV_CONTENT, "\"Run the new test\"");
    CHECK_EQ(suggester_text(&s).n, 0);
    fake_event(&f, LLM_EV_CONTENT, "\n");
    llm_usage usage = {.input = 20, .output = 8};
    llm_event done = {.kind = LLM_EV_DONE, .usage = &usage};
    f.fn(&done, f.ud);
    CHECK_STR(suggester_text(&s), "Run the new test");
    CHECK_EQ(ready_count, 1);
    CHECK(have_ready_usage);
    CHECK_EQ(ready_usage.input, 20);
    CHECK_EQ(ready_usage.output, 8);

    /* A new request cancels an unfinished one and drops the old suggestion. */
    suggester_request(&s, &client, &p, hist, ARRAY_LEN(hist), S(""));
    CHECK_EQ(f.chats, 2);
    CHECK_EQ(suggester_text(&s).n, 0);
    fake_event(&f, LLM_EV_ERROR, "nope");
    CHECK_EQ(f.cancels, 0); /* the old stream had already finished */
    CHECK_EQ(suggester_text(&s).n, 0);
    CHECK_EQ(ready_count, 2);

    /* Clearing cancels an unfinished request and drops partial content. */
    suggester_request(&s, &client, &p, hist, ARRAY_LEN(hist), S(""));
    fake_event(&f, LLM_EV_CONTENT, "partial");
    suggester_clear(&s);
    CHECK_EQ(f.cancels, 1);
    CHECK_EQ(suggester_text(&s).n, 0);

    /* No conversation (only the system prompt) means no request. */
    int chats = f.chats;
    suggester_request(&s, &client, &p, hist, 1, S(""));
    CHECK_EQ(f.chats, chats);
    CHECK_EQ(suggester_text(&s).n, 0);

    suggester_free(&s);
    buf_free(&f.system);
    buf_free(&f.user);
    g_fake = NULL;
}

int main(void) {
    RUN(cleans_model_output);
    RUN(builds_context);
    RUN(suggester_flow);
    return TEST_EXIT();
}

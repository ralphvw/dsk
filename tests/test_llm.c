#include "llm/deepseek/deepseek.h"
#include "llm/llm.h"
#include "test.h"
#include "yyjson.h"

#include <stdlib.h>
#include <time.h>

/* ---- decoder -------------------------------------------------------------- */

typedef struct {
    buf reasoning, content, tools, log;
    int dones, errors, usages;
    llm_usage usage;
    llm_message message;
    char finish[32];
} sink;

static void on_event(const llm_event *ev, void *ud) {
    sink *s = ud;
    switch (ev->kind) {
    case LLM_EV_REASONING: buf_append_str(&s->reasoning, ev->text); break;
    case LLM_EV_CONTENT: buf_append_str(&s->content, ev->text); break;
    case LLM_EV_TOOL_CALL:
        buf_printf(&s->tools, "%d:%.*s ", ev->index, (int)ev->text.n, ev->text.p);
        break;
    case LLM_EV_USAGE:
        s->usages++;
        s->usage = *ev->usage;
        break;
    case LLM_EV_DONE:
        s->dones++;
        s->message = llm_message_clone(ev->message);
        snprintf(s->finish, sizeof(s->finish), "%s", ev->finish_reason);
        break;
    case LLM_EV_ERROR:
        s->errors++;
        buf_append_str(&s->log, ev->text);
        break;
    case LLM_EV_RETRY: break;
    }
}

static void sink_free(sink *s) {
    buf_free(&s->reasoning);
    buf_free(&s->content);
    buf_free(&s->tools);
    buf_free(&s->log);
    llm_message_free(&s->message);
}

static void decode(sink *s, const char *stream, size_t chunk) {
    memset(s, 0, sizeof(*s));
    ds_decoder d;
    ds_decoder_init(&d, on_event, s);
    size_t n = strlen(stream);
    for (size_t i = 0; i < n; i += chunk)
        ds_decoder_feed(&d, stream + i, MIN(chunk, n - i));
    ds_decoder_finish(&d);
    ds_decoder_free(&d);
}

#define CHUNK(json) "data: " json "\n\n"

static const char THINKING_STREAM[] = CHUNK(
    "{\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\",\"content\":\"\"},"
    "\"finish_reason\":null}],\"usage\":null}") ": keep-alive\n\n" CHUNK("{\"choices\":[{\"delta\":"
                                                                         "{\"reasoning_content\":"
                                                                         "\"Let me \"}}]}")
    CHUNK("{\"choices\":[{\"delta\":{\"reasoning_content\":\"think.\",\"content\":null}}]}")
        CHUNK("{\"choices\":[{\"delta\":{\"content\":\"Hel\"}}]}")
            CHUNK("{\"choices\":[{\"delta\":{\"content\":\"lo! \\u00e9\"}}]}") CHUNK(
                "{\"choices\":[{\"delta\":{\"content\":\"\"},\"finish_reason\":\"stop\"}],"
                "\"usage\":{\"prompt_tokens\":7,\"completion_tokens\":11,\"total_tokens\":18,"
                "\"prompt_cache_hit_tokens\":3,\"prompt_cache_miss_tokens\":4,"
                "\"completion_tokens_details\":{\"reasoning_tokens\":5}}}") "data: [DONE]\n\n";

static void streams_thinking_and_answer(void) {
    size_t chunks[] = {1, 7, sizeof(THINKING_STREAM)};
    for (size_t i = 0; i < ARRAY_LEN(chunks); i++) {
        sink s;
        decode(&s, THINKING_STREAM, chunks[i]);
        CHECK_STR(buf_str(&s.reasoning), "Let me think.");
        CHECK_STR(buf_str(&s.content), "Hello! é");
        CHECK_EQ(s.dones, 1);
        CHECK_EQ(s.errors, 0);
        CHECK_EQ(s.usages, 1);
        CHECK_EQ(s.usage.input, 7);
        CHECK_EQ(s.usage.cached, 3);
        CHECK_EQ(s.usage.output, 11);
        CHECK_EQ(s.usage.reasoning, 5);
        CHECK_STR(str_from(s.message.content), "Hello! é");
        CHECK_STR(str_from(s.message.reasoning), "Let me think.");
        CHECK_EQ(s.message.role, LLM_ASSISTANT);
        CHECK_STR(str_from(s.finish), "stop");
        sink_free(&s);
    }
}

static const char TOOL_STREAM[] = CHUNK(
    "{\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_a\","
    "\"type\":\"function\",\"function\":{\"name\":\"read_file\",\"arguments\":\"\"}}]}}]}")
    CHUNK("{\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,"
          "\"function\":{\"arguments\":\"{\\\"path\\\":\"}}]}}]}")
        CHUNK("{\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":1,\"id\":\"call_b\","
              "\"function\":{\"name\":\"bash\",\"arguments\":\"{}\"}}]}}]}")
            CHUNK("{\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,"
                  "\"function\":{\"arguments\":\"\\\"a.c\\\"}\"}}]}}]}")
                CHUNK(
                    "{\"choices\":[{\"delta\":{},\"finish_reason\":\"tool_calls\"}]}") "data: "
                                                                                       "[DONE]\n\n";

static void assembles_tool_calls(void) {
    sink s;
    decode(&s, TOOL_STREAM, 5);
    CHECK_STR(buf_str(&s.tools), "0:read_file 1:bash ");
    CHECK_EQ(s.dones, 1);
    CHECK_EQ(s.message.ntool_calls, 2);
    if (s.message.ntool_calls == 2) {
        CHECK_STR(str_from(s.message.tool_calls[0].id), "call_a");
        CHECK_STR(str_from(s.message.tool_calls[0].arguments), "{\"path\":\"a.c\"}");
        CHECK_STR(str_from(s.message.tool_calls[1].name), "bash");
    }
    CHECK(s.message.content == NULL);
    CHECK_STR(str_from(s.finish), "tool_calls");
    sink_free(&s);
}

static void detects_broken_streams(void) {
    sink s;
    decode(&s, CHUNK("{\"choices\":[{\"delta\":{\"content\":\"partial\"}}]}"), 64);
    CHECK_EQ(s.dones, 0);
    CHECK_EQ(s.errors, 1);
    CHECK_STR(buf_str(&s.content), "partial");
    sink_free(&s);

    decode(&s,
           CHUNK("{\"error\":{\"message\":\"overloaded\",\"type\":\"server_error\"}}")
               CHUNK("{\"choices\":[{\"delta\":{\"content\":\"ignored\"}}]}"),
           64);
    CHECK_EQ(s.errors, 1);
    CHECK_EQ(s.dones, 0);
    CHECK_STR(buf_str(&s.log), "overloaded");
    CHECK_EQ(s.content.len, 0);
    sink_free(&s);

    /* a finish_reason is enough even if [DONE] never arrives; junk chunks are skipped */
    decode(&s,
           CHUNK("not json") CHUNK("{\"choices\":[{\"delta\":{\"content\":\"ok\"},"
                                   "\"finish_reason\":\"length\"}]}"),
           64);
    CHECK_EQ(s.dones, 1);
    CHECK_STR(str_from(s.finish), "length");
    sink_free(&s);
}

static void error_messages(void) {
    buf b = {0};
    CHECK_EQ(ds_error_message(401, S("{\"error\":{\"message\":\"Authentication Fails\"}}"), &b),
             LLM_ERR_AUTH);
    CHECK(strstr(b.data, "API key") && strstr(b.data, "401") &&
          strstr(b.data, "Authentication Fails"));
    CHECK_EQ(ds_error_message(503, S("<html>bad gateway</html>"), &b), LLM_ERR_OVERLOADED);
    CHECK(strstr(b.data, "overloaded") && strstr(b.data, "503"));
    CHECK_EQ(ds_error_message(418, S(""), &b), LLM_ERR_OTHER);
    CHECK(strstr(b.data, "418") != NULL);
    CHECK_EQ(ds_error_message(402, S(""), &b), LLM_ERR_BILLING);
    CHECK_EQ(ds_error_message(429, S(""), &b), LLM_ERR_RATE);
    /* an overflowing conversation is worth telling apart: it can be compacted */
    CHECK_EQ(ds_error_message(400,
                              S("{\"error\":{\"message\":\"This model's maximum context length "
                                "is 1000000 tokens. However, you requested 1200000 tokens.\"}}"),
                              &b),
             LLM_ERR_CONTEXT);
    CHECK_EQ(ds_error_message(400, S("{\"error\":{\"message\":\"Invalid Format\"}}"), &b),
             LLM_ERR_BAD_REQUEST);
    buf_free(&b);
}

/* ---- request builder ----------------------------------------------------- */

static yyjson_val *at(yyjson_val *v, const char *path) {
    return yyjson_ptr_get(v, path);
}

static void builds_requests(void) {
    llm_tool_call call = {"call_1", "bash", "{\"cmd\":\"ls\"}"};
    llm_message msgs[] = {
        {.role = LLM_SYSTEM, .content = "be brief"},
        {.role = LLM_USER, .content = "hi"},
        {.role = LLM_ASSISTANT, .reasoning = "hmm", .tool_calls = &call, .ntool_calls = 1},
        {.role = LLM_TOOL, .content = "a.c", .tool_call_id = "call_1"},
    };
    llm_params p = {
        .model = "deepseek-v4-pro", .thinking = LLM_THINK_OFF, .effort = "low", .max_tokens = 100};
    size_t len;
    char *json = ds_build_request(&p, msgs, ARRAY_LEN(msgs), &len);
    yyjson_doc *doc = yyjson_read(json, len, 0);
    yyjson_val *root = yyjson_doc_get_root(doc);
    CHECK_STR(str_from(yyjson_get_str(at(root, "/model"))), "deepseek-v4-pro");
    CHECK(yyjson_get_bool(at(root, "/stream")));
    CHECK(yyjson_get_bool(at(root, "/stream_options/include_usage")));
    CHECK_STR(str_from(yyjson_get_str(at(root, "/thinking/type"))), "disabled");
    CHECK_STR(str_from(yyjson_get_str(at(root, "/reasoning_effort"))), "low");
    CHECK_EQ(yyjson_get_int(at(root, "/max_tokens")), 100);
    CHECK_STR(str_from(yyjson_get_str(at(root, "/messages/0/role"))), "system");
    CHECK(yyjson_is_null(at(root, "/messages/2/content")));
    CHECK(at(root, "/messages/2/reasoning_content") == NULL); /* no tools: not sent */
    CHECK_STR(str_from(yyjson_get_str(at(root, "/messages/2/tool_calls/0/function/arguments"))),
              "{\"cmd\":\"ls\"}");
    CHECK_STR(str_from(yyjson_get_str(at(root, "/messages/3/tool_call_id"))), "call_1");
    CHECK(at(root, "/tools") == NULL);
    yyjson_doc_free(doc);
    free(json);

    /* with tools, earlier chain of thought must travel back */
    llm_tool tools[] = {
        {"bash", "Run a command",
         "{\"type\":\"object\",\"properties\":{\"command\":{\"type\":\"string\"}}}"}};
    p = (llm_params){.tools = tools, .ntools = 1};
    json = ds_build_request(&p, msgs, ARRAY_LEN(msgs), &len);
    doc = yyjson_read(json, len, 0);
    root = yyjson_doc_get_root(doc);
    CHECK_STR(str_from(yyjson_get_str(at(root, "/model"))), LLM_DEFAULT_MODEL);
    CHECK_STR(str_from(yyjson_get_str(at(root, "/messages/2/reasoning_content"))), "hmm");
    CHECK_STR(str_from(yyjson_get_str(at(root, "/tools/0/type"))), "function");
    CHECK_STR(str_from(yyjson_get_str(at(root, "/tools/0/function/name"))), "bash");
    CHECK_STR(str_from(yyjson_get_str(at(root, "/tools/0/function/description"))), "Run a command");
    CHECK_STR(
        str_from(yyjson_get_str(at(root, "/tools/0/function/parameters/properties/command/type"))),
        "string");
    CHECK(at(root, "/thinking") == NULL);
    yyjson_doc_free(doc);
    free(json);

    /* ...even when a reply called tools without thinking: an empty one, not a missing one */
    msgs[2].reasoning = NULL;
    json = ds_build_request(&p, msgs, ARRAY_LEN(msgs), &len);
    doc = yyjson_read(json, len, 0);
    root = yyjson_doc_get_root(doc);
    CHECK_STR(str_from(yyjson_get_str(at(root, "/messages/2/reasoning_content"))), "");
    yyjson_doc_free(doc);
    free(json);

    /* a schema that isn't a JSON object can't be sent */
    tools[0].schema = "{not json";
    CHECK(ds_build_request(&p, msgs, 1, &len) == NULL);
    tools[0].schema = "[]";
    CHECK(ds_build_request(&p, msgs, 1, &len) == NULL);
}

/* ---- pricing ------------------------------------------------------------- */

static time_t utc(int y, int mo, int d, int h) {
    struct tm tm = {.tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d, .tm_hour = h};
    return timegm(&tm);
}

static void prices(void) {
    time_t wed_peak = utc(2026, 12, 16, 2), wed_off = utc(2026, 12, 16, 5),
           sat = utc(2026, 12, 19, 2);
    CHECK(ds_is_peak(wed_peak));
    CHECK(!ds_is_peak(wed_off));
    CHECK(!ds_is_peak(sat));
    CHECK(ds_is_peak(utc(2026, 12, 18, 9)));
    CHECK(!ds_is_peak(utc(2026, 12, 18, 10)));

    llm_usage million_miss = {.input = 1000000};
    double peak = ds_cost("deepseek-flash", &million_miss, wed_peak);
    double off = ds_cost("deepseek-flash", &million_miss, sat);
    CHECK(peak > 0.2999 && peak < 0.3001);
    CHECK(off > 0.1499 && off < 0.1501);
    llm_usage out = {.output = 1000000};
    double pro = ds_cost("deepseek-v4-pro", &out, wed_peak);
    CHECK(pro > 3.959 && pro < 3.961);
    CHECK(ds_cost("gpt-9", &out, wed_peak) < 0);
    /* cached input is billed at the cache rate */
    llm_usage hits = {.input = 1000000, .cached = 1000000};
    CHECK(ds_cost("deepseek-flash", &hits, wed_peak) < peak / 10);
    CHECK(llm_cost("deepseek-flash", &million_miss, wed_peak) == peak);
}

static void parses_balance(void) {
    llm_balance b;
    buf err = {0};
    CHECK(ds_parse_balance(S("{\"is_available\":true,\"balance_infos\":[{\"currency\":\"CNY\","
                             "\"total_balance\":\"110.00\",\"granted_balance\":\"10.00\","
                             "\"topped_up_balance\":\"100.00\"}]}"),
                           &b, &err));
    CHECK(b.available);
    CHECK_EQ(b.ninfos, 1);
    if (b.ninfos == 1) {
        CHECK_STR(str_from(b.infos[0].currency), "CNY");
        CHECK(b.infos[0].total > 109.99 && b.infos[0].total < 110.01);
        CHECK(b.infos[0].granted > 9.99 && b.infos[0].granted < 10.01);
        CHECK(b.infos[0].topped_up > 99.99 && b.infos[0].topped_up < 100.01);
    }
    llm_balance_free(&b);

    CHECK(ds_parse_balance(
        S("{\"is_available\":false,\"balance_infos\":[{\"currency\":\"USD\","
          "\"total_balance\":5.5,\"granted_balance\":0,\"topped_up_balance\":5.5}]}"),
        &b, &err));
    CHECK(!b.available);
    CHECK_EQ(b.ninfos, 1);
    if (b.ninfos == 1) CHECK_STR(str_from(b.infos[0].currency), "USD");
    llm_balance_free(&b);

    CHECK(!ds_parse_balance(S("not json"), &b, &err));
    CHECK(err.len > 0);
    buf_free(&err);
}

/* ---- the model layer ------------------------------------------------------ */

static void registry(void) {
    size_t n;
    const llm_model *models = llm_models(&n);
    CHECK(n >= 2);
    for (size_t i = 0; i < n; i++) {
        CHECK(llm_provider_find(models[i].provider) != NULL);
        CHECK(models[i].context > 0);
    }
    CHECK(llm_model_find(LLM_DEFAULT_MODEL) != NULL);
    CHECK(llm_model_find("nope") == NULL);
    CHECK(llm_provider_for("deepseek-v4-pro") == &LLM_DEEPSEEK);
    CHECK(llm_provider_for("some-future-model") == &LLM_DEEPSEEK); /* the default */
    CHECK_STR(str_from(LLM_DEEPSEEK.key_env), "DEEPSEEK_API_KEY");

    llm_tool_call call = {"id", "bash", "{}"};
    llm_message m = {.role = LLM_TOOL,
                     .content = "x",
                     .tool_calls = &call,
                     .ntool_calls = 1,
                     .summary = "exit 0",
                     .is_error = true};
    llm_message c = llm_message_clone(&m);
    CHECK_STR(str_from(c.summary), "exit 0");
    CHECK(c.is_error && c.ntool_calls == 1 && c.tool_calls[0].name != call.name);
    llm_message_free(&c);
}

int main(void) {
    RUN(streams_thinking_and_answer);
    RUN(assembles_tool_calls);
    RUN(detects_broken_streams);
    RUN(error_messages);
    RUN(builds_requests);
    RUN(prices);
    RUN(parses_balance);
    RUN(registry);
    return TEST_EXIT();
}

#include "api/decode.h"
#include "api/pricing.h"
#include "api/request.h"
#include "test.h"
#include "yyjson.h"

#include <stdlib.h>
#include <time.h>

/* ---- decoder -------------------------------------------------------------- */

typedef struct {
    buf reasoning, content, tools, log;
    int dones, errors, usages;
    ds_usage usage;
    ds_message message;
    char finish[32];
} sink;

static void on_event(const ds_event *ev, void *ud) {
    sink *s = ud;
    switch (ev->kind) {
    case DS_EV_REASONING: buf_append_str(&s->reasoning, ev->text); break;
    case DS_EV_CONTENT: buf_append_str(&s->content, ev->text); break;
    case DS_EV_TOOL_CALL:
        buf_printf(&s->tools, "%d:%.*s ", ev->index, (int)ev->text.n, ev->text.p);
        break;
    case DS_EV_USAGE:
        s->usages++;
        s->usage = *ev->usage;
        break;
    case DS_EV_DONE:
        s->dones++;
        s->message = ds_message_clone(ev->message);
        snprintf(s->finish, sizeof(s->finish), "%s", ev->finish_reason);
        break;
    case DS_EV_ERROR:
        s->errors++;
        buf_append_str(&s->log, ev->text);
        break;
    case DS_EV_RETRY: break;
    }
}

static void sink_free(sink *s) {
    buf_free(&s->reasoning);
    buf_free(&s->content);
    buf_free(&s->tools);
    buf_free(&s->log);
    ds_message_free(&s->message);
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
        CHECK_EQ(s.usage.prompt, 7);
        CHECK_EQ(s.usage.cache_hit, 3);
        CHECK_EQ(s.usage.cache_miss, 4);
        CHECK_EQ(s.usage.reasoning, 5);
        CHECK_STR(str_from(s.message.content), "Hello! é");
        CHECK_STR(str_from(s.message.reasoning), "Let me think.");
        CHECK_EQ(s.message.role, DS_ASSISTANT);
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
    ds_error_message(401, S("{\"error\":{\"message\":\"Authentication Fails\"}}"), &b);
    CHECK(strstr(b.data, "API key") && strstr(b.data, "401") &&
          strstr(b.data, "Authentication Fails"));
    ds_error_message(503, S("<html>bad gateway</html>"), &b);
    CHECK(strstr(b.data, "overloaded") && strstr(b.data, "503"));
    ds_error_message(418, S(""), &b);
    CHECK(strstr(b.data, "418") != NULL);
    buf_free(&b);
}

/* ---- request builder ----------------------------------------------------- */

static yyjson_val *at(yyjson_val *v, const char *path) {
    return yyjson_ptr_get(v, path);
}

static void builds_requests(void) {
    ds_tool_call call = {"call_1", "bash", "{\"cmd\":\"ls\"}"};
    ds_message msgs[] = {
        {.role = DS_SYSTEM, .content = "be brief"},
        {.role = DS_USER, .content = "hi"},
        {.role = DS_ASSISTANT, .reasoning = "hmm", .tool_calls = &call, .ntool_calls = 1},
        {.role = DS_TOOL, .content = "a.c", .tool_call_id = "call_1"},
    };
    ds_params p = {
        .model = "deepseek-v4-pro", .thinking = DS_THINK_OFF, .effort = "low", .max_tokens = 100};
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
    p = (ds_params){.tools_json = "[{\"type\":\"function\",\"function\":{\"name\":\"bash\"}}]"};
    json = ds_build_request(&p, msgs, ARRAY_LEN(msgs), &len);
    doc = yyjson_read(json, len, 0);
    root = yyjson_doc_get_root(doc);
    CHECK_STR(str_from(yyjson_get_str(at(root, "/model"))), DS_DEFAULT_MODEL);
    CHECK_STR(str_from(yyjson_get_str(at(root, "/messages/2/reasoning_content"))), "hmm");
    CHECK_STR(str_from(yyjson_get_str(at(root, "/tools/0/function/name"))), "bash");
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

    p.tools_json = "{not json";
    CHECK(ds_build_request(&p, msgs, 1, &len) == NULL);
    p.tools_json = "{}";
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

    ds_usage million_miss = {.prompt = 1000000, .cache_miss = 1000000};
    double peak = ds_cost("deepseek-flash", &million_miss, wed_peak);
    double off = ds_cost("deepseek-flash", &million_miss, sat);
    CHECK(peak > 0.2999 && peak < 0.3001);
    CHECK(off > 0.1499 && off < 0.1501);
    ds_usage out = {.completion = 1000000};
    double pro = ds_cost("deepseek-v4-pro", &out, wed_peak);
    CHECK(pro > 3.959 && pro < 3.961);
    CHECK(ds_cost("gpt-9", &out, wed_peak) < 0);
}

int main(void) {
    RUN(streams_thinking_and_answer);
    RUN(assembles_tool_calls);
    RUN(detects_broken_streams);
    RUN(error_messages);
    RUN(builds_requests);
    RUN(prices);
    return TEST_EXIT();
}

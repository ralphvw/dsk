#include "llm/deepseek/deepseek.h"

#include "yyjson.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_TOOL_CALLS 128

static void emit(ds_decoder *d, llm_event ev) {
    if (!d->failed) d->fn(&ev, d->ud);
}

/* Does the error text say the conversation is too long for the model? */
static bool mentions_context(str detail) {
    static const char *const WORDS[] = {"context length", "context_length",  "maximum context",
                                        "context window", "too many tokens", "prompt is too long"};
    for (size_t i = 0; i < ARRAY_LEN(WORDS); i++) {
        size_t k = strlen(WORDS[i]);
        for (size_t j = 0; j + k <= detail.n; j++)
            if (!strncasecmp(detail.p + j, WORDS[i], k)) return true;
    }
    return false;
}

static void fail(ds_decoder *d, str message, llm_error kind) {
    if (d->failed) return;
    emit(d, (llm_event){.kind = LLM_EV_ERROR, .text = message, .error = kind});
    d->failed = true;
}

static str json_str(yyjson_val *v) {
    return yyjson_is_str(v) ? str_make(yyjson_get_str(v), yyjson_get_len(v)) : S("");
}

static long json_long(yyjson_val *obj, const char *key) {
    return (long)yyjson_get_sint(yyjson_obj_get(obj, key));
}

static void read_usage(ds_decoder *d, yyjson_val *u) {
    d->usage.input = json_long(u, "prompt_tokens");
    d->usage.output = json_long(u, "completion_tokens");
    d->usage.cached = json_long(u, "prompt_cache_hit_tokens");
    d->usage.reasoning =
        json_long(yyjson_obj_get(u, "completion_tokens_details"), "reasoning_tokens");
    d->have_usage = true;
    emit(d, (llm_event){.kind = LLM_EV_USAGE, .usage = &d->usage});
}

static void read_tool_calls(ds_decoder *d, yyjson_val *calls) {
    size_t i, max;
    yyjson_val *tc;
    yyjson_arr_foreach(calls, i, max, tc) {
        yyjson_val *jidx = yyjson_obj_get(tc, "index");
        int64_t idx = yyjson_is_int(jidx) ? yyjson_get_sint(jidx) : (int64_t)i;
        if (idx < 0 || idx >= MAX_TOOL_CALLS) continue;
        ARRAY_GROW(d->calls, d->capcalls, (size_t)idx + 1);
        while (d->ncalls <= (size_t)idx)
            d->calls[d->ncalls++] = (ds_call_acc){0};
        ds_call_acc *acc = &d->calls[idx];
        buf_append_str(&acc->id, json_str(yyjson_obj_get(tc, "id")));
        yyjson_val *fn = yyjson_obj_get(tc, "function");
        buf_append_str(&acc->name, json_str(yyjson_obj_get(fn, "name")));
        buf_append_str(&acc->args, json_str(yyjson_obj_get(fn, "arguments")));
        if (!acc->announced && acc->name.len) {
            acc->announced = true;
            d->emitted = true;
            emit(d, (llm_event){
                        .kind = LLM_EV_TOOL_CALL, .text = buf_str(&acc->name), .index = (int)idx});
        }
    }
}

static void read_chunk(ds_decoder *d, str data) {
    yyjson_doc *doc = yyjson_read(data.p, data.n, 0);
    if (!doc) return; /* tolerate the odd malformed chunk */
    yyjson_val *root = yyjson_doc_get_root(doc);

    yyjson_val *err = yyjson_obj_get(root, "error");
    if (err) {
        str msg = json_str(yyjson_obj_get(err, "message"));
        fail(d, msg.n ? msg : S("the API reported an error mid-stream"),
             mentions_context(msg) ? LLM_ERR_CONTEXT : LLM_ERR_OTHER);
        yyjson_doc_free(doc);
        return;
    }

    yyjson_val *choice = yyjson_arr_get(yyjson_obj_get(root, "choices"), 0);
    yyjson_val *delta = yyjson_obj_get(choice, "delta");
    str reasoning = json_str(yyjson_obj_get(delta, "reasoning_content"));
    if (reasoning.n) {
        buf_append_str(&d->reasoning, reasoning);
        d->emitted = true;
        emit(d, (llm_event){.kind = LLM_EV_REASONING, .text = reasoning});
    }
    str content = json_str(yyjson_obj_get(delta, "content"));
    if (content.n) {
        buf_append_str(&d->content, content);
        d->emitted = true;
        emit(d, (llm_event){.kind = LLM_EV_CONTENT, .text = content});
    }
    yyjson_val *calls = yyjson_obj_get(delta, "tool_calls");
    if (yyjson_is_arr(calls)) read_tool_calls(d, calls);

    str finish = json_str(yyjson_obj_get(choice, "finish_reason"));
    if (finish.n)
        snprintf(d->finish_reason, sizeof(d->finish_reason), "%.*s", (int)finish.n, finish.p);

    yyjson_val *usage = yyjson_obj_get(root, "usage");
    if (yyjson_is_obj(usage)) read_usage(d, usage);
    yyjson_doc_free(doc);
}

static void on_sse(str event, str data, void *ud) {
    ds_decoder *d = ud;
    if (d->failed || d->saw_done) return;
    if (!str_eq(event, S("message"))) return;
    if (str_eq(data, S("[DONE]"))) {
        d->saw_done = true;
        return;
    }
    read_chunk(d, data);
}

void ds_decoder_init(ds_decoder *d, llm_event_fn fn, void *ud) {
    memset(d, 0, sizeof(*d));
    d->fn = fn;
    d->ud = ud;
    sse_init(&d->sse, on_sse, d);
}

void ds_decoder_free(ds_decoder *d) {
    sse_free(&d->sse);
    buf_free(&d->content);
    buf_free(&d->reasoning);
    for (size_t i = 0; i < d->ncalls; i++) {
        buf_free(&d->calls[i].id);
        buf_free(&d->calls[i].name);
        buf_free(&d->calls[i].args);
    }
    free(d->calls);
    llm_message_free(&d->message);
}

void ds_decoder_feed(ds_decoder *d, const char *bytes, size_t n) {
    sse_feed(&d->sse, bytes, n);
}

static char *take(buf *b) {
    if (!b->len) return NULL;
    char *s = xstrndup(b->data, b->len);
    return s;
}

void ds_decoder_finish(ds_decoder *d) {
    sse_finish(&d->sse);
    if (d->failed) return;
    if (!d->saw_done && !d->finish_reason[0]) {
        fail(d, S("the response stream ended early"), LLM_ERR_NETWORK);
        return;
    }
    llm_message *m = &d->message;
    llm_message_free(m);
    m->role = LLM_ASSISTANT;
    m->content = take(&d->content);
    m->reasoning = take(&d->reasoning);
    if (d->ncalls) {
        m->tool_calls = xcalloc(d->ncalls, sizeof(llm_tool_call));
        for (size_t i = 0; i < d->ncalls; i++) {
            m->tool_calls[m->ntool_calls++] = (llm_tool_call){
                .id = take(&d->calls[i].id),
                .name = take(&d->calls[i].name),
                .arguments = take(&d->calls[i].args),
            };
        }
    }
    emit(d, (llm_event){.kind = LLM_EV_DONE,
                        .message = m,
                        .usage = d->have_usage ? &d->usage : NULL,
                        .finish_reason = d->finish_reason[0] ? d->finish_reason : "stop"});
}

static llm_error error_kind(long status, str detail) {
    if ((status == 400 || status == 413 || status == 422) && mentions_context(detail))
        return LLM_ERR_CONTEXT;
    switch (status) {
    case 400:
    case 404:
    case 413:
    case 422: return LLM_ERR_BAD_REQUEST;
    case 401:
    case 403: return LLM_ERR_AUTH;
    case 402: return LLM_ERR_BILLING;
    case 429: return LLM_ERR_RATE;
    case 500:
    case 502:
    case 503:
    case 504: return LLM_ERR_OVERLOADED;
    default: return LLM_ERR_OTHER;
    }
}

static const char *status_hint(long status) {
    switch (status) {
    case 400: return "the request was malformed";
    case 401: return "the API key was rejected; check DEEPSEEK_API_KEY";
    case 402: return "the account is out of balance";
    case 422: return "a request parameter was invalid";
    case 429: return "rate limited; slow down a little";
    case 500: return "DeepSeek had a server error";
    case 503: return "DeepSeek is overloaded right now";
    case 504: return "DeepSeek timed out";
    default: return "the request failed";
    }
}

llm_error ds_error_message(long status, str body, buf *out) {
    buf_clear(out);
    str detail = S("");
    yyjson_doc *doc = yyjson_read(body.p, body.n, 0);
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *err = yyjson_obj_get(root, "error");
    detail = json_str(yyjson_is_obj(err) ? yyjson_obj_get(err, "message") : err);
    if (!detail.n) detail = json_str(yyjson_obj_get(root, "message"));
    buf_printf(out, "%s (HTTP %ld)", status_hint(status), status);
    if (detail.n) buf_printf(out, ": %.*s", (int)MIN(detail.n, 300), detail.p);
    llm_error kind = error_kind(status, detail);
    yyjson_doc_free(doc);
    return kind;
}

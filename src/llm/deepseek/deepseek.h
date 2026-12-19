#ifndef DSK_LLM_DEEPSEEK_H
#define DSK_LLM_DEEPSEEK_H

#include "core/vec.h"
#include "llm/llm.h"
#include "net/sse.h"

/*
 * DeepSeek, over its OpenAI-style chat-completions API. The rest of dsk sees
 * only LLM_DEEPSEEK; the pieces below are exposed for tests and fuzzers.
 */
extern const llm_provider LLM_DEEPSEEK;

#define DS_DEFAULT_BASE_URL "https://api.deepseek.com"

/* The request body: a malloc'd JSON string, or NULL if a tool's schema isn't valid JSON. */
char *ds_build_request(const llm_params *p, const llm_message *msgs, size_t n, size_t *len);

typedef struct {
    buf id, name, args;
    bool announced;
} ds_call_acc;

VEC_DECLARE(ds_call_vec, ds_call_acc);

/*
 * Turns a chat-completion event stream into llm_events and assembles the
 * final assistant message. Pure: feed it bytes, get callbacks.
 */
typedef struct {
    sse_parser sse;
    llm_event_fn fn;
    void *ud;
    buf content, reasoning;
    ds_call_vec calls;
    llm_usage usage;
    bool have_usage;
    char finish_reason[40];
    bool saw_done;
    bool failed;
    bool emitted; /* any content reached the caller: no silent retry after this */
    llm_message message;
} ds_decoder;

void ds_decoder_init(ds_decoder *d, llm_event_fn fn, void *ud);
void ds_decoder_free(ds_decoder *d);
void ds_decoder_feed(ds_decoder *d, const char *bytes, size_t n);
/* The transfer ended cleanly: emit DONE, or ERROR if the stream was cut short. */
void ds_decoder_finish(ds_decoder *d);

/* A readable message for a failed HTTP response, and what kind of failure it was. */
llm_error ds_error_message(long status, str body, buf *out);

/* Parse GET /user/balance. Exposed for tests. */
bool ds_parse_balance(str body, llm_balance *out, buf *err);

/* USD per million tokens. */
typedef struct {
    double cache_hit, cache_miss, output;
} ds_price;

/* Peak hours: 01:00-04:00 and 06:00-10:00 UTC, Monday to Friday. */
bool ds_is_peak(time_t when);
bool ds_price_for(const char *model, time_t when, ds_price *out);
double ds_cost(const char *model, const llm_usage *u, time_t when);

#endif

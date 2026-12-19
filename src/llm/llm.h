#ifndef DSK_LLM_LLM_H
#define DSK_LLM_LLM_H

#include "core/buf.h"
#include "loop/loop.h"

#include <time.h>

/*
 * The model layer: what the rest of dsk knows about talking to a language
 * model. Conversations, tool calls, usage and streamed replies are described
 * here in neutral terms; a provider (src/llm/<name>/) turns them into its own
 * wire format and back. Adding a provider means writing one llm_provider and
 * listing its models in llm.c: nothing above this layer changes.
 */

typedef enum { LLM_SYSTEM, LLM_USER, LLM_ASSISTANT, LLM_TOOL } llm_role;

typedef struct {
    char *id;
    char *name;
    char *arguments; /* raw JSON text, as the model wrote it */
} llm_tool_call;

/* One message of a conversation. Strings are owned (heap) and may be NULL. */
typedef struct {
    llm_role role;
    char *content;
    char *reasoning; /* assistant: its chain of thought, for models that show one */
    llm_tool_call *tool_calls;
    size_t ntool_calls;
    char *tool_call_id; /* tool: the call this answers */

    /* dsk's own notes, never sent to a model: how a tool result was shown, so a
       resumed conversation looks the way it did */
    char *summary;
    bool is_error;
} llm_message;

llm_message llm_text(llm_role role, str text);
llm_message llm_message_clone(const llm_message *m);
void llm_message_free(llm_message *m);

typedef struct {
    long input;     /* prompt tokens, cached ones included */
    long cached;    /* of those, read from the provider's cache */
    long output;    /* reply tokens, thinking included */
    long reasoning; /* of those, thinking */
} llm_usage;

typedef struct {
    char currency[16];
    double total, granted, topped_up;
} llm_balance_info;

typedef struct {
    bool available;
    llm_balance_info *infos;
    size_t ninfos;
} llm_balance;

void llm_balance_free(llm_balance *b);

/* One callback with the account balance, or an error. Never called before the fetch returns. */
typedef void (*llm_balance_fn)(const llm_balance *balance, str error, void *ud);

typedef enum { LLM_THINK_DEFAULT, LLM_THINK_ON, LLM_THINK_OFF } llm_thinking;

/* A tool the model may call. */
typedef struct {
    const char *name;
    const char *description;
    const char *schema; /* JSON Schema of its arguments, as text */
} llm_tool;

typedef struct {
    const char *model;
    llm_thinking thinking;
    const char *effort; /* reasoning effort, in the provider's words ("low", "high"...), or NULL */
    long max_tokens;    /* 0 for the provider's default */
    const llm_tool *tools;
    size_t ntools;
} llm_params;

/* Why a request failed, for deciding what to do next. */
typedef enum {
    LLM_ERR_OTHER,
    LLM_ERR_NETWORK,     /* couldn't connect, or the connection dropped */
    LLM_ERR_AUTH,        /* the key was rejected */
    LLM_ERR_BILLING,     /* out of credit */
    LLM_ERR_RATE,        /* too many requests */
    LLM_ERR_OVERLOADED,  /* the service is busy or failing */
    LLM_ERR_CONTEXT,     /* the conversation no longer fits the model */
    LLM_ERR_BAD_REQUEST, /* the request itself was wrong */
} llm_error;

typedef enum {
    LLM_EV_REASONING, /* text: a piece of chain of thought */
    LLM_EV_CONTENT,   /* text: a piece of the answer */
    LLM_EV_TOOL_CALL, /* text: function name, index: which call; arguments still streaming */
    LLM_EV_USAGE,     /* usage */
    LLM_EV_RETRY,     /* attempt/max_attempts/delay_ms: transient failure, trying again */
    LLM_EV_DONE,      /* message, usage, finish_reason: the reply is complete */
    LLM_EV_ERROR,     /* text, status (HTTP or 0), error: the request failed */
} llm_event_kind;

typedef struct {
    llm_event_kind kind;
    str text;
    int index;
    int status;
    llm_error error;
    int attempt, max_attempts;
    uint64_t delay_ms;
    const llm_usage *usage;
    const llm_message *message; /* clone it to keep it */
    const char *finish_reason;  /* "stop", "tool_calls", "length"... */
} llm_event;

typedef void (*llm_event_fn)(const llm_event *ev, void *ud);

typedef struct {
    const char *api_key;
    const char *base_url; /* NULL for the provider's own */
    int max_attempts;     /* 0 for the default (4) */
    uint64_t backoff_ms;  /* first retry delay; 0 for the default (1000) */
} llm_config;

/* Every provider's client and stream begin with these, so calls can be routed. */
typedef struct llm_provider llm_provider;
typedef struct {
    const llm_provider *provider;
} llm_client;
typedef struct {
    const llm_provider *provider;
} llm_stream;

struct llm_provider {
    const char *name;    /* "deepseek" */
    const char *label;   /* "DeepSeek" */
    const char *key_env; /* where its API key comes from */
    const char *url_env; /* an optional base-URL override, for proxies and tests */
    llm_client *(*open)(loop *l, const llm_config *cfg);
    void (*close)(llm_client *c);
    /* One streamed reply: exactly one DONE or ERROR ends it unless it's cancelled.
       Reads `msgs` only during the call, and never calls back before returning. */
    llm_stream *(*chat)(llm_client *c, const llm_params *p, const llm_message *msgs, size_t n,
                        llm_event_fn fn, void *ud);
    /* No events follow, even when called from inside a callback. */
    void (*cancel)(llm_stream *s);
    /* USD, or negative when the price isn't known. */
    double (*cost)(const char *model, const llm_usage *u, time_t when);
    /* Fetch the account balance; NULL when the provider doesn't expose one. */
    bool (*balance)(llm_client *c, llm_balance_fn fn, void *ud);
};

/* A model dsk knows about. Other names still work; they just go to the default provider. */
typedef struct {
    const char *id;
    const char *provider;
    const char *about; /* a few words, for choosing */
    long context;      /* tokens it can take in */
    long max_output;
} llm_model;

#define LLM_DEFAULT_MODEL "deepseek-flash"

const llm_model *llm_models(size_t *n);
const llm_model *llm_model_find(const char *id);
const llm_provider *llm_provider_find(const char *name);
/* The provider that serves a model: its listed one, or the default for names dsk doesn't know. */
const llm_provider *llm_provider_for(const char *model);

static inline llm_client *llm_open(const llm_provider *p, loop *l, const llm_config *cfg) {
    return p->open(l, cfg);
}
static inline void llm_close(llm_client *c) {
    if (c) c->provider->close(c);
}
static inline llm_stream *llm_chat(llm_client *c, const llm_params *p, const llm_message *msgs,
                                   size_t n, llm_event_fn fn, void *ud) {
    return c->provider->chat(c, p, msgs, n, fn, ud);
}
static inline void llm_cancel(llm_stream *s) {
    if (s) s->provider->cancel(s);
}
/* USD for one reply, or negative when the model's price isn't known. */
double llm_cost(const char *model, const llm_usage *u, time_t when);

#endif

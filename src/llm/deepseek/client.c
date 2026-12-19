#include "llm/deepseek/deepseek.h"
#include "net/http.h"

#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ERROR_BODY   (64u * 1024u)
#define MAX_BALANCE_BODY (64u * 1024u)
#define MAX_RETRY_WAIT   60000u

typedef struct ds_client ds_client;
typedef struct ds_stream ds_stream;
typedef struct ds_balance_req ds_balance_req;

struct ds_balance_req {
    ds_client *client;
    llm_balance_fn fn;
    void *ud;
    http_request *req;
    long status;
    buf body;
    ds_balance_req *next;
};

struct ds_stream {
    llm_stream base;
    ds_client *client;
    ds_stream *next;
    llm_event_fn fn;
    void *ud;
    char *body;
    size_t body_len;
    http_request *req;
    loop_timer_id timer; /* retry delay, or the deferred free after a cancel */
    ds_decoder dec;
    bool dec_live;
    long status;
    buf error_body;
    int attempt;
    bool cancelled;
    bool finished;
};

struct ds_client {
    llm_client base;
    loop *loop;
    http_client *http;
    char *url;
    char *balance_url;
    char *auth;
    int max_attempts;
    uint64_t backoff_ms;
    ds_stream *streams;
    ds_balance_req *balances;
    uint32_t rng;
};

static void start_attempt(ds_stream *s);

static void unlink_stream(ds_client *c, ds_stream *s) {
    for (ds_stream **pp = &c->streams; *pp; pp = &(*pp)->next) {
        if (*pp == s) {
            *pp = s->next;
            return;
        }
    }
}

static void destroy_stream(ds_stream *s) {
    if (s->dec_live) ds_decoder_free(&s->dec);
    buf_free(&s->error_body);
    free(s->body);
    free(s);
}

/* Forward decoder events unless the caller has cancelled. */
static void relay(const llm_event *ev, void *ud) {
    ds_stream *s = ud;
    if (s->cancelled || s->finished) return;
    if (ev->kind == LLM_EV_DONE || ev->kind == LLM_EV_ERROR) s->finished = true;
    s->fn(ev, s->ud);
}

static void finish_with_error(ds_stream *s, str message, int status, llm_error kind) {
    llm_event ev = {.kind = LLM_EV_ERROR, .text = message, .status = status, .error = kind};
    relay(&ev, s);
}

static bool retryable(const http_result *res, long status) {
    if (res->curl_code != CURLE_OK) {
        switch (res->curl_code) {
        case CURLE_COULDNT_RESOLVE_HOST:
        case CURLE_COULDNT_CONNECT:
        case CURLE_OPERATION_TIMEDOUT:
        case CURLE_SEND_ERROR:
        case CURLE_RECV_ERROR:
        case CURLE_GOT_NOTHING:
        case CURLE_PARTIAL_FILE:
        case CURLE_HTTP2:
        case CURLE_HTTP2_STREAM:
        case CURLE_SSL_CONNECT_ERROR: return true;
        default: return false;
        }
    }
    return status == 408 || status == 429 || status == 500 || status == 502 || status == 503 ||
           status == 504;
}

static uint64_t retry_delay(ds_stream *s, const http_result *res) {
    ds_client *c = s->client;
    if (res->retry_after_s > 0) return MIN((uint64_t)res->retry_after_s * 1000u, MAX_RETRY_WAIT);
    uint64_t base = c->backoff_ms << (s->attempt - 1);
    c->rng = c->rng * 1664525u + 1013904223u; /* jitter: 75%..125% */
    double jitter = 0.75 + 0.5 * (double)(c->rng >> 8) / (double)(1u << 24);
    return MIN((uint64_t)((double)base * jitter), MAX_RETRY_WAIT);
}

static void on_retry_timer(loop *l, void *ud) {
    UNUSED(l);
    ds_stream *s = ud;
    s->timer = 0;
    start_attempt(s);
}

static void on_status(http_request *r, long status, void *ud) {
    UNUSED(r);
    ds_stream *s = ud;
    s->status = status;
}

static void on_data(http_request *r, const char *bytes, size_t n, void *ud) {
    UNUSED(r);
    ds_stream *s = ud;
    if (s->status == 200) {
        ds_decoder_feed(&s->dec, bytes, n);
    } else if (s->error_body.len < MAX_ERROR_BODY) {
        buf_append(&s->error_body, bytes, MIN(n, MAX_ERROR_BODY - s->error_body.len));
    }
}

static void on_done(http_request *r, const http_result *res, void *ud) {
    UNUSED(r);
    ds_stream *s = ud;
    ds_client *c = s->client;
    s->req = NULL;
    long status = res->status;

    if (res->curl_code == CURLE_OK && status == 200) {
        ds_decoder_finish(&s->dec); /* emits DONE or ERROR */
    } else if (!s->dec.emitted && s->attempt < c->max_attempts && retryable(res, status)) {
        uint64_t delay = retry_delay(s, res);
        llm_event ev = {.kind = LLM_EV_RETRY,
                        .attempt = s->attempt + 1,
                        .max_attempts = c->max_attempts,
                        .delay_ms = delay,
                        .status = (int)status};
        relay(&ev, s);
        if (!s->cancelled) {
            s->timer = loop_timer(c->loop, delay, 0, on_retry_timer, s);
            return;
        }
    } else if (res->curl_code == CURLE_OK) {
        buf msg = {0};
        llm_error kind = ds_error_message(status, buf_str(&s->error_body), &msg);
        finish_with_error(s, buf_str(&msg), (int)status, kind);
        buf_free(&msg);
    } else {
        char msg[CURL_ERROR_SIZE + 64];
        snprintf(msg, sizeof(msg), "%s: %s",
                 s->dec.emitted ? "connection lost" : "couldn't connect", res->error);
        finish_with_error(s, str_from(msg), 0, LLM_ERR_NETWORK);
    }
    if (s->cancelled) return; /* a deferred free is already scheduled */
    if (!s->finished) finish_with_error(s, S("the request ended unexpectedly"), 0, LLM_ERR_OTHER);
    unlink_stream(c, s);
    destroy_stream(s);
}

static void start_attempt(ds_stream *s) {
    ds_client *c = s->client;
    s->attempt++;
    s->status = 0;
    buf_clear(&s->error_body);
    if (s->dec_live) ds_decoder_free(&s->dec);
    ds_decoder_init(&s->dec, relay, s);
    s->dec_live = true;
    const char *headers[] = {c->auth, "Content-Type: application/json", "Accept: text/event-stream",
                             NULL};
    http_callbacks cb = {on_status, on_data, on_done};
    s->req = http_post(c->http, c->url, headers, str_make(s->body, s->body_len), &cb, s);
}

static llm_client *ds_open(loop *l, const llm_config *cfg) {
    ds_client *c = xcalloc(1, sizeof(*c));
    c->base.provider = &LLM_DEEPSEEK;
    c->loop = l;
    c->http = http_client_new(l);
    const char *base = cfg->base_url && *cfg->base_url ? cfg->base_url : DS_DEFAULT_BASE_URL;
    size_t blen = strlen(base);
    while (blen && base[blen - 1] == '/')
        blen--;
    buf b = {0};
    buf_printf(&b, "%.*s/chat/completions", (int)blen, base);
    c->url = b.data;
    b = (buf){0};
    buf_printf(&b, "%.*s/user/balance", (int)blen, base);
    c->balance_url = b.data;
    b = (buf){0};
    buf_printf(&b, "Authorization: Bearer %s", cfg->api_key ? cfg->api_key : "");
    c->auth = b.data;
    c->max_attempts = cfg->max_attempts > 0 ? cfg->max_attempts : 4;
    c->backoff_ms = cfg->backoff_ms ? cfg->backoff_ms : 1000;
    c->rng = (uint32_t)loop_now() | 1u;
    return &c->base;
}

/* ---- balance ------------------------------------------------------------------ */

static void balance_unlink(ds_client *c, ds_balance_req *b) {
    for (ds_balance_req **pp = &c->balances; *pp; pp = &(*pp)->next) {
        if (*pp == b) {
            *pp = b->next;
            return;
        }
    }
}

static void balance_destroy(ds_balance_req *b) {
    buf_free(&b->body);
    free(b);
}

static void on_balance_status(http_request *r, long status, void *ud) {
    UNUSED(r);
    ds_balance_req *b = ud;
    b->status = status;
}

static void on_balance_data(http_request *r, const char *bytes, size_t n, void *ud) {
    UNUSED(r);
    ds_balance_req *b = ud;
    if (b->body.len < MAX_BALANCE_BODY)
        buf_append(&b->body, bytes, MIN(n, MAX_BALANCE_BODY - b->body.len));
}

static void on_balance_done(http_request *r, const http_result *res, void *ud) {
    UNUSED(r);
    ds_balance_req *b = ud;
    ds_client *c = b->client;
    llm_balance_fn fn = b->fn;
    void *fn_ud = b->ud;
    llm_balance balance = {0};
    buf err = {0};
    if (res->curl_code != CURLE_OK) {
        buf_printf(&err, "couldn't connect: %s", res->error);
    } else if (b->status != 200) {
        llm_error kind = ds_error_message(b->status, buf_str(&b->body), &err);
        UNUSED(kind);
    } else if (!ds_parse_balance(buf_str(&b->body), &balance, &err)) {
        /* err was filled in by the parser */
    }
    balance_unlink(c, b);
    balance_destroy(b);
    if (fn) fn(err.len ? NULL : &balance, buf_str(&err), fn_ud);
    llm_balance_free(&balance);
    buf_free(&err);
}

static bool ds_fetch_balance(llm_client *base, llm_balance_fn fn, void *ud) {
    ds_client *c = (ds_client *)base;
    ds_balance_req *b = xcalloc(1, sizeof(*b));
    b->client = c;
    b->fn = fn;
    b->ud = ud;
    const char *headers[] = {c->auth, "Accept: application/json", NULL};
    http_callbacks cb = {on_balance_status, on_balance_data, on_balance_done};
    b->req = http_get(c->http, c->balance_url, headers, &cb, b);
    b->next = c->balances;
    c->balances = b;
    return true;
}

static void ds_close(llm_client *base) {
    ds_client *c = (ds_client *)base;
    while (c->streams) {
        ds_stream *s = c->streams;
        c->streams = s->next;
        loop_cancel(c->loop, s->timer);
        destroy_stream(s); /* its request dies with the http client below */
    }
    http_client_free(c->http);
    while (c->balances) {
        ds_balance_req *b = c->balances;
        c->balances = b->next;
        balance_destroy(b);
    }
    if (c->auth) memset(c->auth, 0, strlen(c->auth));
    free(c->auth);
    free(c->url);
    free(c->balance_url);
    free(c);
}

static void on_bad_request(loop *l, void *ud) {
    UNUSED(l);
    ds_stream *s = ud;
    s->timer = 0;
    finish_with_error(s, S("a tool's argument schema isn't valid JSON"), 0, LLM_ERR_BAD_REQUEST);
    unlink_stream(s->client, s);
    destroy_stream(s);
}

static llm_stream *ds_chat(llm_client *base, const llm_params *p, const llm_message *msgs, size_t n,
                           llm_event_fn fn, void *ud) {
    ds_client *c = (ds_client *)base;
    ds_stream *s = xcalloc(1, sizeof(*s));
    s->base.provider = &LLM_DEEPSEEK;
    s->client = c;
    s->fn = fn;
    s->ud = ud;
    s->body = ds_build_request(p, msgs, n, &s->body_len);
    s->next = c->streams;
    c->streams = s;
    if (!s->body) {
        /* report on the next tick so callers never get events before llm_chat returns */
        s->timer = loop_timer(c->loop, 0, 0, on_bad_request, s);
        return &s->base;
    }
    start_attempt(s);
    return &s->base;
}

static void on_deferred_free(loop *l, void *ud) {
    UNUSED(l);
    ds_stream *s = ud;
    unlink_stream(s->client, s);
    destroy_stream(s);
}

static void ds_cancel(llm_stream *base) {
    ds_stream *s = (ds_stream *)base;
    if (!s || s->cancelled || s->finished) return;
    s->cancelled = true;
    http_cancel(s->req);
    s->req = NULL;
    loop_cancel(s->client->loop, s->timer);
    /* we may be deep inside this stream's own callbacks: free it from the loop */
    s->timer = loop_timer(s->client->loop, 0, 0, on_deferred_free, s);
}

const llm_provider LLM_DEEPSEEK = {
    .name = "deepseek",
    .label = "DeepSeek",
    .key_env = "DEEPSEEK_API_KEY",
    .url_env = "DEEPSEEK_BASE_URL",
    .open = ds_open,
    .close = ds_close,
    .chat = ds_chat,
    .cancel = ds_cancel,
    .cost = ds_cost,
    .balance = ds_fetch_balance,
};

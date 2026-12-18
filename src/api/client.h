#ifndef DSK_API_CLIENT_H
#define DSK_API_CLIENT_H

#include "api/decode.h"
#include "loop/loop.h"

/*
 * DeepSeek chat client. One ds_chat() call is one streamed assistant reply,
 * delivered as ds_events on the loop. Transient failures before anything has
 * streamed are retried with backoff (reported as DS_EV_RETRY); once output has
 * started, a failure is final, so text is never duplicated.
 */
typedef struct ds_client ds_client;
typedef struct ds_stream ds_stream;

typedef struct {
    const char *api_key;
    const char *base_url; /* NULL for DS_DEFAULT_BASE_URL */
    int max_attempts;     /* 0 for the default (4) */
    uint64_t backoff_ms;  /* first retry delay; 0 for the default (1000) */
} ds_config;

ds_client *ds_client_new(loop *l, const ds_config *cfg);
/* Cancels any streams still running, without calling them back. */
void ds_client_free(ds_client *c);

/*
 * Start a reply. Exactly one DONE or ERROR ends every stream unless it is
 * cancelled; the stream is freed right after that event, so drop the pointer.
 */
ds_stream *ds_chat(ds_client *c, const ds_params *p, const ds_message *msgs, size_t n,
                   ds_event_fn fn, void *ud);

/* Stop a stream. No events follow, even if called from inside a callback. */
void ds_cancel(ds_stream *s);

#endif

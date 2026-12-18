#ifndef DSK_API_DECODE_H
#define DSK_API_DECODE_H

#include "api/types.h"
#include "net/sse.h"

typedef enum {
    DS_EV_REASONING, /* text: a piece of chain of thought */
    DS_EV_CONTENT,   /* text: a piece of the answer */
    DS_EV_TOOL_CALL, /* text: function name, index: which call; arguments still streaming */
    DS_EV_USAGE,     /* usage */
    DS_EV_RETRY,     /* attempt/max_attempts/delay_ms: transient failure, trying again */
    DS_EV_DONE,      /* message, usage, finish_reason: the stream finished */
    DS_EV_ERROR,     /* text: message, status: HTTP status or 0 */
} ds_event_kind;

typedef struct {
    ds_event_kind kind;
    str text;
    int index;
    int status;
    int attempt, max_attempts;
    uint64_t delay_ms;
    const ds_usage *usage;
    const ds_message *message; /* clone it to keep it */
    const char *finish_reason;
} ds_event;

typedef void (*ds_event_fn)(const ds_event *ev, void *ud);

typedef struct {
    buf id, name, args;
    bool announced;
} ds_call_acc;

/*
 * Turns a chat-completion event stream into ds_events and assembles the
 * final assistant message. Pure: feed it bytes, get callbacks.
 */
typedef struct {
    sse_parser sse;
    ds_event_fn fn;
    void *ud;
    buf content, reasoning;
    ds_call_acc *calls;
    size_t ncalls, capcalls;
    ds_usage usage;
    bool have_usage;
    char finish_reason[40];
    bool saw_done;
    bool failed;
    bool emitted; /* any content reached the caller: no silent retry after this */
    ds_message message;
} ds_decoder;

void ds_decoder_init(ds_decoder *d, ds_event_fn fn, void *ud);
void ds_decoder_free(ds_decoder *d);
void ds_decoder_feed(ds_decoder *d, const char *bytes, size_t n);
/* The transfer ended cleanly: emit DONE, or ERROR if the stream was cut short. */
void ds_decoder_finish(ds_decoder *d);

/* A readable message for a failed HTTP response, using the error body if it has one. */
void ds_error_message(long status, str body, buf *out);

#endif

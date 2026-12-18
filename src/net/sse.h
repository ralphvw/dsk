#ifndef DSK_NET_SSE_H
#define DSK_NET_SSE_H

#include "core/buf.h"

/*
 * Incremental Server-Sent Events parser (WHATWG event-stream format). Accepts
 * arbitrary chunk boundaries and any of CRLF, LF or CR line endings. Pure: no
 * I/O, so it can be unit tested and fuzzed.
 */

/* `event` is "message" unless the stream named it. Both views die after the call. */
typedef void (*sse_event_fn)(str event, str data, void *ud);

typedef struct {
    buf line;
    buf data;
    buf event;
    bool has_data;
    bool after_cr;
    bool overflow;
    sse_event_fn fn;
    void *ud;
} sse_parser;

void sse_init(sse_parser *p, sse_event_fn fn, void *ud);
void sse_free(sse_parser *p);
void sse_feed(sse_parser *p, const char *bytes, size_t n);
/* End of stream: dispatch an event left without its closing blank line. */
void sse_finish(sse_parser *p);

#endif

#ifndef DSK_NET_HTTP_H
#define DSK_NET_HTTP_H

#include "core/str.h"
#include "loop/loop.h"

/*
 * Non-blocking HTTP on top of the event loop, using libcurl's multi-socket
 * interface: curl tells us which sockets and timeouts to watch, and the loop
 * drives it. No threads.
 */
typedef struct http_client http_client;
typedef struct http_request http_request;

typedef struct {
    long status;        /* HTTP status, 0 if none was received */
    int curl_code;      /* CURLE_OK on a completed transfer */
    const char *error;  /* human-readable transport error, "" if none */
    long retry_after_s; /* Retry-After header in seconds, 0 if absent */
} http_result;

typedef struct {
    /* Response headers are in; called once, before any body bytes. */
    void (*on_status)(http_request *r, long status, void *ud);
    void (*on_data)(http_request *r, const char *bytes, size_t n, void *ud);
    /* The request is freed right after this returns. */
    void (*on_done)(http_request *r, const http_result *res, void *ud);
} http_callbacks;

http_client *http_client_new(loop *l);
/* Abandons any requests still in flight without calling them back. */
void http_client_free(http_client *c);

/* `headers` is a NULL-terminated list of "Name: value" lines. The body is copied. */
http_request *http_post(http_client *c, const char *url, const char *const *headers, str body,
                        const http_callbacks *cb, void *ud);
/* A GET request with a short deadline; for small account/data endpoints. */
http_request *http_get(http_client *c, const char *url, const char *const *headers,
                       const http_callbacks *cb, void *ud);

/*
 * Stop a request. No callbacks fire after this, even from inside one of its
 * own callbacks. Must not be called once on_done has started.
 */
void http_cancel(http_request *r);

#endif

#include "net/http.h"

#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>

struct http_request {
    http_client *client;
    CURL *easy;
    struct curl_slist *headers;
    http_callbacks cb;
    void *ud;
    long status;
    bool got_status;
    bool cancelled;
    http_request *next;
    char errbuf[CURL_ERROR_SIZE];
};

struct http_client {
    loop *loop;
    CURLM *multi;
    loop_timer_id timer;
    loop_timer_id reap_timer;
    http_request *requests;
    int running;
};

static bool g_curl_ready;

static void unlink_request(http_client *c, http_request *r) {
    for (http_request **pp = &c->requests; *pp; pp = &(*pp)->next) {
        if (*pp == r) {
            *pp = r->next;
            return;
        }
    }
}

static void destroy_request(http_request *r) {
    curl_multi_remove_handle(r->client->multi, r->easy);
    curl_easy_cleanup(r->easy);
    curl_slist_free_all(r->headers);
    free(r);
}

/* Completed transfers: hand results back. Always runs outside curl callbacks. */
static void check_done(http_client *c) {
    CURLMsg *msg;
    int queued;
    while ((msg = curl_multi_info_read(c->multi, &queued))) {
        if (msg->msg != CURLMSG_DONE) continue;
        CURL *easy = msg->easy_handle;
        CURLcode code = msg->data.result; /* `msg` dies with remove_handle */
        http_request *r = NULL;
        curl_easy_getinfo(easy, CURLINFO_PRIVATE, (char **)&r);
        unlink_request(c, r);
        if (!r->cancelled && r->cb.on_done) {
            http_result res = {0};
            curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &res.status);
            curl_off_t retry = 0;
            curl_easy_getinfo(easy, CURLINFO_RETRY_AFTER, &retry);
            res.retry_after_s = (long)retry;
            res.curl_code = (int)code;
            res.error = code == CURLE_OK ? "" : r->errbuf[0] ? r->errbuf : curl_easy_strerror(code);
            r->cb.on_done(r, &res, r->ud);
        }
        destroy_request(r);
    }
}

static void on_io(loop *l, int fd, int events, void *ud) {
    UNUSED(l);
    http_client *c = ud;
    int flags =
        (events & LOOP_READ ? CURL_CSELECT_IN : 0) | (events & LOOP_WRITE ? CURL_CSELECT_OUT : 0);
    curl_multi_socket_action(c->multi, fd, flags, &c->running);
    check_done(c);
}

static int on_socket(CURL *easy, curl_socket_t s, int what, void *userp, void *socketp) {
    UNUSED(easy);
    UNUSED(socketp);
    http_client *c = userp;
    if (what == CURL_POLL_REMOVE) {
        loop_unwatch(c->loop, s);
    } else {
        int ev = (what & CURL_POLL_IN ? LOOP_READ : 0) | (what & CURL_POLL_OUT ? LOOP_WRITE : 0);
        loop_watch(c->loop, s, ev, on_io, c);
    }
    return 0;
}

static void on_timeout(loop *l, void *ud) {
    UNUSED(l);
    http_client *c = ud;
    c->timer = 0;
    curl_multi_socket_action(c->multi, CURL_SOCKET_TIMEOUT, 0, &c->running);
    check_done(c);
}

static int on_timer_change(CURLM *multi, long timeout_ms, void *userp) {
    UNUSED(multi);
    http_client *c = userp;
    loop_cancel(c->loop, c->timer);
    c->timer = 0;
    if (timeout_ms >= 0) c->timer = loop_timer(c->loop, (uint64_t)timeout_ms, 0, on_timeout, c);
    return 0;
}

static size_t on_write(char *bytes, size_t size, size_t nmemb, void *ud) {
    http_request *r = ud;
    size_t n = size * nmemb;
    if (r->cancelled) return 0; /* aborts the transfer */
    if (!r->got_status) {
        r->got_status = true;
        curl_easy_getinfo(r->easy, CURLINFO_RESPONSE_CODE, &r->status);
        if (r->cb.on_status) r->cb.on_status(r, r->status, r->ud);
        if (r->cancelled) return 0;
    }
    if (r->cb.on_data) r->cb.on_data(r, bytes, n, r->ud);
    return r->cancelled ? 0 : n;
}

http_client *http_client_new(loop *l) {
    if (!g_curl_ready) {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) die("curl: global init failed");
        g_curl_ready = true;
    }
    http_client *c = xcalloc(1, sizeof(*c));
    c->loop = l;
    c->multi = curl_multi_init();
    if (!c->multi) die("curl: multi init failed");
    curl_multi_setopt(c->multi, CURLMOPT_SOCKETFUNCTION, on_socket);
    curl_multi_setopt(c->multi, CURLMOPT_SOCKETDATA, c);
    curl_multi_setopt(c->multi, CURLMOPT_TIMERFUNCTION, on_timer_change);
    curl_multi_setopt(c->multi, CURLMOPT_TIMERDATA, c);
    return c;
}

void http_client_free(http_client *c) {
    if (!c) return;
    while (c->requests) {
        http_request *r = c->requests;
        c->requests = r->next;
        destroy_request(r);
    }
    loop_cancel(c->loop, c->timer);
    loop_cancel(c->loop, c->reap_timer);
    curl_multi_cleanup(c->multi);
    free(c);
}

static http_request *http_start(http_client *c, const char *url, const char *const *headers,
                                const http_callbacks *cb, void *ud, bool get, str body) {
    http_request *r = xcalloc(1, sizeof(*r));
    r->client = c;
    r->cb = *cb;
    r->ud = ud;
    r->easy = curl_easy_init();
    if (!r->easy) die("curl: easy init failed");
    for (size_t i = 0; headers && headers[i]; i++) {
        struct curl_slist *h = curl_slist_append(r->headers, headers[i]);
        if (!h) die("curl: out of memory");
        r->headers = h;
    }
    CURL *e = r->easy;
    curl_easy_setopt(e, CURLOPT_URL, url);
    curl_easy_setopt(e, CURLOPT_HTTPHEADER, r->headers);
    if (get) {
        curl_easy_setopt(e, CURLOPT_HTTPGET, 1L);
        curl_easy_setopt(e, CURLOPT_TIMEOUT_MS, 15000L);
    } else {
        curl_easy_setopt(e, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body.n);
        curl_easy_setopt(e, CURLOPT_COPYPOSTFIELDS, body.p);
    }
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_write);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, r);
    curl_easy_setopt(e, CURLOPT_PRIVATE, r);
    curl_easy_setopt(e, CURLOPT_ERRORBUFFER, r->errbuf);
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT, 20L);
    /* thinking models can be silent for a long time, but not forever */
    curl_easy_setopt(e, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(e, CURLOPT_LOW_SPEED_TIME, 300L);
    curl_easy_setopt(e, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(e, CURLOPT_USERAGENT, "dsk/" DSK_VERSION);
    r->next = c->requests;
    c->requests = r;
    if (curl_multi_add_handle(c->multi, e) != CURLM_OK) die("curl: add handle failed");
    return r;
}

http_request *http_post(http_client *c, const char *url, const char *const *headers, str body,
                        const http_callbacks *cb, void *ud) {
    return http_start(c, url, headers, cb, ud, false, body);
}

http_request *http_get(http_client *c, const char *url, const char *const *headers,
                       const http_callbacks *cb, void *ud) {
    return http_start(c, url, headers, cb, ud, true, (str){0});
}

static void reap(loop *l, void *ud) {
    UNUSED(l);
    http_client *c = ud;
    c->reap_timer = 0;
    for (http_request **pp = &c->requests; *pp;) {
        http_request *r = *pp;
        if (r->cancelled) {
            *pp = r->next;
            destroy_request(r);
        } else {
            pp = &r->next;
        }
    }
}

void http_cancel(http_request *r) {
    if (!r || r->cancelled) return;
    r->cancelled = true;
    /* curl handles can't be removed from inside curl callbacks; do it from the loop */
    http_client *c = r->client;
    if (!c->reap_timer) c->reap_timer = loop_timer(c->loop, 0, 0, reap, c);
}

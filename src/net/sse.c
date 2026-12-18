#include "net/sse.h"

#include <string.h>

#define MAX_LINE (8u << 20) /* longer lines are dropped, not buffered forever */

void sse_init(sse_parser *p, sse_event_fn fn, void *ud) {
    memset(p, 0, sizeof(*p));
    p->fn = fn;
    p->ud = ud;
}

void sse_free(sse_parser *p) {
    buf_free(&p->line);
    buf_free(&p->data);
    buf_free(&p->event);
}

static void dispatch(sse_parser *p) {
    if (p->has_data) {
        str data = buf_str(&p->data);
        if (data.n && data.p[data.n - 1] == '\n') data.n--;
        str event = p->event.len ? buf_str(&p->event) : S("message");
        p->fn(event, data, p->ud);
    }
    buf_clear(&p->data);
    buf_clear(&p->event);
    p->has_data = false;
}

static void process_line(sse_parser *p, str line) {
    if (line.n == 0) {
        dispatch(p);
        return;
    }
    if (line.p[0] == ':') return; /* comment, often a keep-alive */
    const char *colon = memchr(line.p, ':', line.n);
    str field = colon ? str_sub(line, 0, (size_t)(colon - line.p)) : line;
    str value = colon ? str_sub(line, (size_t)(colon - line.p) + 1, line.n) : S("");
    if (value.n && value.p[0] == ' ') value = str_sub(value, 1, value.n);

    if (str_eq(field, S("data"))) {
        buf_append_str(&p->data, value);
        buf_putc(&p->data, '\n');
        p->has_data = true;
    } else if (str_eq(field, S("event"))) {
        buf_clear(&p->event);
        buf_append_str(&p->event, value);
    }
    /* "id" and "retry" are irrelevant for one-shot API streams */
}

static void end_line(sse_parser *p) {
    if (!p->overflow) process_line(p, buf_str(&p->line));
    buf_clear(&p->line);
    p->overflow = false;
}

void sse_feed(sse_parser *p, const char *bytes, size_t n) {
    size_t i = 0;
    while (i < n) {
        char c = bytes[i];
        if (p->after_cr) {
            p->after_cr = false;
            if (c == '\n') {
                i++;
                continue;
            }
        }
        if (c == '\r' || c == '\n') {
            p->after_cr = c == '\r';
            end_line(p);
            i++;
            continue;
        }
        size_t j = i;
        while (j < n && bytes[j] != '\r' && bytes[j] != '\n')
            j++;
        if (!p->overflow) {
            if (p->line.len + (j - i) > MAX_LINE) {
                p->overflow = true;
                buf_clear(&p->line);
            } else {
                buf_append(&p->line, bytes + i, j - i);
            }
        }
        i = j;
    }
}

void sse_finish(sse_parser *p) {
    if (p->line.len || p->overflow) end_line(p);
    dispatch(p);
    p->after_cr = false;
}

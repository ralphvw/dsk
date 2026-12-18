#include "net/sse.h"
#include "test.h"

static char got[1024];

static void collect(str event, str data, void *ud) {
    UNUSED(ud);
    size_t room = sizeof(got) - strlen(got) - 1;
    snprintf(got + strlen(got), room, "[%.*s:%.*s]", (int)event.n, event.p, (int)data.n, data.p);
}

static const char *parse(const char *input, size_t chunk) {
    got[0] = '\0';
    sse_parser p;
    sse_init(&p, collect, NULL);
    size_t n = strlen(input);
    for (size_t i = 0; i < n; i += chunk)
        sse_feed(&p, input + i, MIN(chunk, n - i));
    sse_finish(&p);
    sse_free(&p);
    return got;
}

/* Every input must parse the same whole, in pairs of bytes and byte by byte. */
#define CHECK_SSE(input, expected)                                                                 \
    do {                                                                                           \
        CHECK_STR(str_from(parse((input), 1 << 20)), expected);                                    \
        CHECK_STR(str_from(parse((input), 2)), expected);                                          \
        CHECK_STR(str_from(parse((input), 1)), expected);                                          \
    } while (0)

static void basics(void) {
    CHECK_SSE("data: hello\n\n", "[message:hello]");
    CHECK_SSE("data: a\n\ndata: b\n\n", "[message:a][message:b]");
    CHECK_SSE("data:no-space\n\n", "[message:no-space]");
    CHECK_SSE("data:  two spaces\n\n", "[message: two spaces]");
}

static void line_endings(void) {
    CHECK_SSE("data: crlf\r\n\r\n", "[message:crlf]");
    CHECK_SSE("data: cr\r\rdata: x\r\r", "[message:cr][message:x]");
    CHECK_SSE("data: a\r\n\ndata: b\n\r\n", "[message:a][message:b]");
}

static void fields(void) {
    CHECK_SSE("data: one\ndata: two\n\n", "[message:one\ntwo]");
    CHECK_SSE(": keep-alive\n\ndata: x\n\n", "[message:x]");
    CHECK_SSE("event: ping\ndata: {}\n\n", "[ping:{}]");
    CHECK_SSE("event: ping\n\ndata: y\n\n", "[message:y]"); /* no data: nothing dispatched */
    CHECK_SSE("data\n\n", "[message:]");
    CHECK_SSE("id: 7\nretry: 100\nbogus: 1\ndata: z\n\n", "[message:z]");
}

static void end_of_stream(void) {
    CHECK_SSE("data: [DONE]", "[message:[DONE]]");
    CHECK_SSE("data: a\n", "[message:a]");
    CHECK_SSE("", "");
}

int main(void) {
    RUN(basics);
    RUN(line_endings);
    RUN(fields);
    RUN(end_of_stream);
    return TEST_EXIT();
}

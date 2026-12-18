/* The diff must be faithful: with all the context, its old and new sides are the two inputs. */
#include "tools/diff.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

/* The lines of s, each ended by \n: how the diff sees a file. */
static void normalize(str s, buf *out) {
    size_t start = 0;
    for (size_t i = 0; i <= s.n; i++) {
        if (i < s.n && s.p[i] != '\n') continue;
        if (i == s.n && start == s.n) break;
        buf_append(out, s.p + start, i - start);
        buf_putc(out, '\n');
        start = i + 1;
    }
}

static void add_line(buf *to, str marked) {
    buf_append(to, marked.p + 1, marked.n - 1);
    buf_putc(to, '\n');
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    const char *p = (const char *)data;
    const char *mid = memchr(p, 0, size);
    size_t na = mid ? (size_t)(mid - p) : size / 2;
    str a = str_make(p, na), b = str_make(p + na + (mid ? 1 : 0), size - na - (mid ? 1 : 0));

    buf out = {0}, olds = {0}, news = {0}, wa = {0}, wb = {0};
    int added = -1, removed = -1;
    diff_unified(a, b, 1 << 20, &out, &added, &removed);
    normalize(a, &wa);
    normalize(b, &wb);

    int plus = 0, minus = 0, hunks = 0;
    str d = buf_str(&out);
    for (size_t i = 0; i < d.n;) {
        const char *nl = memchr(d.p + i, '\n', d.n - i);
        size_t end = nl ? (size_t)(nl - d.p) : d.n;
        str line = str_sub(d, i, end);
        i = end + 1;
        if (!line.n) abort(); /* every line has its marker */
        switch (line.p[0]) {
        case '@': hunks++; break;
        case ' ':
            add_line(&olds, line);
            add_line(&news, line);
            break;
        case '-':
            minus++;
            add_line(&olds, line);
            break;
        case '+':
            plus++;
            add_line(&news, line);
            break;
        default: abort();
        }
    }
    if (plus != added || minus != removed) abort();
    if (str_eq(buf_str(&wa), buf_str(&wb))) {
        if (d.n) abort(); /* same lines: no diff */
    } else {
        if (hunks != 1) abort(); /* everything is in context: one hunk */
        if (!str_eq(buf_str(&olds), buf_str(&wa)) || !str_eq(buf_str(&news), buf_str(&wb))) abort();
    }
    buf_free(&out);
    buf_free(&olds);
    buf_free(&news);
    buf_free(&wa);
    buf_free(&wb);
    return 0;
}

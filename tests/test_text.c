#include "test.h"
#include "ui/text.h"

static char joined[512];

static void collect(str line, void *ud) {
    UNUSED(ud);
    if (joined[0]) strncat(joined, "|", sizeof(joined) - strlen(joined) - 1);
    size_t room = sizeof(joined) - strlen(joined) - 1;
    strncat(joined, line.p, line.n < room ? line.n : room);
}

static const char *wrap(const char *s, int width) {
    joined[0] = '\0';
    text_wrap(str_from(s), width, collect, NULL);
    return joined;
}

#define CHECK_WRAP(s, w, ex) CHECK_STR(str_from(wrap((s), (w))), ex)

static void wraps_at_spaces(void) {
    CHECK_WRAP("hello world", 5, "hello|world");
    CHECK_WRAP("hello world", 11, "hello world");
    CHECK_WRAP("ab cd ef", 5, "ab cd|ef");
    CHECK_WRAP("a  b", 1, "a|b");
    /* a zero-width glyph after a space at the edge must not drag the space along */
    CHECK_WRAP("hello \x01", 5, "hello|\x01");
    CHECK_WRAP("hello \xcc\x81x", 5, "hello|x"); /* the mark goes with its space */
    CHECK_WRAP("hello \xcc\x81", 5, "hello");
    CHECK_WRAP("hello \xcc\x81\nab", 5, "hello|ab");
}

static void splits_long_words(void) {
    CHECK_WRAP("abcdefgh", 3, "abc|def|gh");
    CHECK_WRAP("hi abcdefgh", 4, "hi|abcd|efgh");
}

static void respects_newlines(void) {
    CHECK_WRAP("a\nb", 10, "a|b");
    CHECK_WRAP("a\n\nb", 10, "a||b");
    CHECK_WRAP("", 10, "");
}

static void counts_columns_not_bytes(void) {
    CHECK_WRAP("日本語 日本", 6, "日本語|日本");
    CHECK_WRAP("日本語", 4, "日本|語");
}

static const char *dedent(const char *s) {
    static char out[256];
    buf b = {0};
    buf_puts(&b, s);
    text_dedent(&b);
    snprintf(out, sizeof(out), "%.*s", (int)b.len, b.data ? b.data : "");
    buf_free(&b);
    return out;
}

static void dedents(void) {
    CHECK_STR(str_from(dedent("    if x:\n        y()\n\n    z\n\n")), "if x:\n    y()\n\nz");
    CHECK_STR(str_from(dedent("a\n  b")), "a\n  b");
    CHECK_STR(str_from(dedent("   ")), "   ");
    CHECK_STR(str_from(dedent("")), "");
}

int main(void) {
    RUN(wraps_at_spaces);
    RUN(splits_long_words);
    RUN(respects_newlines);
    RUN(counts_columns_not_bytes);
    RUN(dedents);
    return TEST_EXIT();
}

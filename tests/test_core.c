#include "core/arena.h"
#include "core/buf.h"
#include "core/utf8.h"
#include "test.h"

static void arena_basics(void) {
    arena a;
    arena_init(&a, 64);
    int *xs = arena_new(&a, int, 4);
    CHECK(((uintptr_t)xs % _Alignof(int)) == 0);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(xs[i], 0);
    char *big = arena_alloc(&a, 1000, 1); /* bigger than a block */
    CHECK(big != NULL);
    arena_free(&a);

    arena_init(&a, 4096);
    (void)arena_alloc(&a, 3, 1);
    arena_mark m = arena_save(&a);
    double *d = arena_new(&a, double, 1);
    CHECK(((uintptr_t)d % _Alignof(double)) == 0);
    (void)arena_alloc(&a, 8000, 16); /* spills into a second block */
    arena_rewind(&a, m);
    CHECK(arena_new(&a, double, 1) == d);
    CHECK_STR(str_from(arena_strndup(&a, "whale!", 5)), "whale");
    arena_reset(&a);
    arena_free(&a);
}

static void buf_ops(void) {
    buf b = {0};
    CHECK_STR(buf_str(&b), "");
    buf_puts(&b, "deep");
    buf_printf(&b, "%s-%d", "seek", 3);
    CHECK_STR(buf_str(&b), "deepseek-3");
    buf_insert(&b, 4, " ", 1);
    CHECK_STR(buf_str(&b), "deep seek-3");
    buf_remove(&b, 9, 100);
    CHECK_STR(buf_str(&b), "deep seek");
    CHECK_EQ(b.data[b.len], '\0');
    buf_free(&b);
}

static void utf8_widths(void) {
    CHECK_EQ(utf8_width(S("abc")), 3);
    CHECK_EQ(utf8_width(S("日本")), 4);
    CHECK_EQ(utf8_width(S("e\xCC\x81")), 1);                        /* e + combining acute */
    CHECK_EQ(utf8_width(S("\xF0\x9F\x90\x8B")), 2);                 /* whale emoji */
    CHECK_EQ(utf8_width(S("\xF0\x9F\x87\xAC\xF0\x9F\x87\xA7")), 2); /* flag: one cluster */
    CHECK_EQ(utf8_width(S("\xE2\x98\xBA\xEF\xB8\x8F")), 2);         /* ☺ + VS16 */
}

static void utf8_clusters(void) {
    str s = S("a\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x92\xBB"
              "b"); /* a, woman-technologist ZWJ, b */
    int w;
    size_t k = utf8_grapheme(s, 1, &w);
    CHECK_EQ(k, 11);
    CHECK_EQ(w, 2);
    CHECK_EQ(utf8_prev_grapheme(s, 12), 1);
    CHECK_EQ(utf8_prev_grapheme(s, 1), 0);
    CHECK_EQ(utf8_grapheme(s, s.n, &w), 0);
}

static void utf8_invalid(void) {
    uint32_t cp;
    CHECK_EQ(utf8_decode("\xFF", 1, &cp), 1);
    CHECK_EQ(cp, UTF8_REPLACEMENT);
    CHECK_EQ(utf8_decode("\xE2\x82", 2, &cp), 1); /* truncated */
    char out[4];
    CHECK_EQ(utf8_encode(0x1F40B, out), 4);
    CHECK_EQ(utf8_decode(out, 4, &cp), 4);
    CHECK_EQ(cp, 0x1F40B);
    CHECK_EQ(utf8_width(S("a\xFF"
                          "b")),
             3);
}

int main(void) {
    RUN(arena_basics);
    RUN(buf_ops);
    RUN(utf8_widths);
    RUN(utf8_clusters);
    RUN(utf8_invalid);
    return TEST_EXIT();
}

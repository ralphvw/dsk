#include "core/arena.h"
#include "core/buf.h"
#include "core/str.h"
#include "core/utf8.h"
#include "core/vec.h"
#include "test.h"

VEC_DECLARE(int_vec, int);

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

static void vec_ops(void) {
    int_vec v = {0};
    for (int i = 0; i < 100; i++)
        int_vec_push(&v, i);
    CHECK_EQ(v.n, 100);
    CHECK_EQ(v.items[0], 0);
    CHECK_EQ(v.items[99], 99);
    int *slot = int_vec_add(&v);
    CHECK_EQ(*slot, 0);
    CHECK_EQ(v.n, 101);
    int_vec_clear(&v);
    CHECK_EQ(v.n, 0);
    int_vec_free(&v);
    CHECK(v.items == NULL);
    CHECK_EQ(v.n, 0);
}

static void str_search(void) {
    CHECK(str_starts_with(S("deepseek"), S("deep")));
    CHECK(!str_starts_with(S("deep"), S("deepseek")));
    CHECK(str_starts_at(S("a diff "), 2, S("diff")));
    CHECK(!str_starts_at(S("diff"), 5, S("diff")));
    str hay = S("hello world");
    const char *hit = str_find(hay, S("wor"));
    CHECK(hit == hay.p + 6);
    CHECK_EQ(str_find(hay, S("world")), hay.p + 6);
    CHECK(str_find(hay, S("")) == NULL);
    CHECK(str_find(hay, S("hello world!")) == NULL);
    CHECK(str_find(hay, S("xyz")) == NULL);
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

static void utf8_terminal_safety(void) {
    CHECK(utf8_is_control(0x1b));
    CHECK(utf8_is_control(0x01));
    CHECK(utf8_is_control(0x7f));
    CHECK(utf8_is_control(0x9b));
    CHECK(!utf8_is_control('\n') && !utf8_is_control('\t'));
    CHECK(!utf8_is_control('a'));
    CHECK(utf8_has_control(S("a\x1b[31mred")));
    CHECK(utf8_has_control(S("\xc2\x9b"
                             "2J")));
    CHECK(utf8_has_control(S("a\xFF"
                             "b"))); /* invalid utf8 */
    CHECK(!utf8_has_control(S("plain 日本 🐋")));

    buf out = {0};
    utf8_sanitize_terminal(S("a\x1b[31mred\x1b[0m\n\tb\xc2\x9b"), &out);
    CHECK_STR(buf_str(&out), "a\xEF\xBF\xBD[31mred\xEF\xBF\xBD[0m\n\tb\xEF\xBF\xBD");
    buf_clear(&out);
    utf8_sanitize_terminal(S("ok 日本"), &out);
    CHECK_STR(buf_str(&out), "ok 日本");
    buf_clear(&out);
    utf8_sanitize_terminal(S("bad\xFF"), &out);
    CHECK_STR(buf_str(&out), "bad\xEF\xBF\xBD");
    buf_free(&out);
}

int main(void) {
    RUN(arena_basics);
    RUN(buf_ops);
    RUN(vec_ops);
    RUN(str_search);
    RUN(utf8_widths);
    RUN(utf8_clusters);
    RUN(utf8_invalid);
    RUN(utf8_terminal_safety);
    return TEST_EXIT();
}

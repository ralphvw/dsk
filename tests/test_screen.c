#include "test.h"
#include "ui/screen.h"

static bool contains(const buf *b, const char *needle) {
    return b->data && strstr(b->data, needle) != NULL;
}

static void only_changes_are_written(void) {
    screen s;
    screen_init(&s, 10, 2, true);
    buf out = {0};
    screen_clear(&s);
    screen_text(&s, 0, 0, S("hello"), STYLE_DEFAULT, 10);
    screen_flush(&s, &out);
    CHECK(contains(&out, "hello"));

    buf_clear(&out);
    screen_clear(&s);
    screen_text(&s, 0, 0, S("help"), STYLE_DEFAULT, 10);
    screen_flush(&s, &out);
    CHECK(!contains(&out, "hel"));        /* unchanged prefix is skipped */
    CHECK(contains(&out, "\x1b[1;4Hp ")); /* jump to the change, erase the stale 'o' */
    buf_free(&out);
    screen_free(&s);
}

static void wide_cells_keep_invariant(void) {
    screen s;
    screen_init(&s, 6, 1, true);
    screen_clear(&s);
    CHECK_EQ(screen_text(&s, 0, 0, S("日本"), STYLE_DEFAULT, 6), 4);
    CHECK_EQ(s.back[1].width, 0);
    screen_put(&s, 1, 0, S("x"), 1, STYLE_DEFAULT); /* lands on a continuation */
    CHECK_EQ(s.back[0].width, 1);
    CHECK(s.back[0].ch[0] == ' ');
    CHECK(s.back[1].ch[0] == 'x');
    screen_put(&s, 5, 0, S("日"), 2, STYLE_DEFAULT); /* no room at the edge */
    CHECK_EQ(s.back[5].width, 1);
    CHECK_EQ(screen_text(&s, 4, 0, S("ab日"), STYLE_DEFAULT, 6), 6);
    screen_free(&s);
}

static void colors_fall_back_to_256(void) {
    screen s;
    screen_init(&s, 4, 1, false);
    buf out = {0};
    screen_clear(&s);
    screen_text(&s, 0, 0, S("a"), STYLE_FG(RGB(0x0A, 0x84, 0xFF)), 4);
    screen_flush(&s, &out);
    CHECK(contains(&out, "38;5;"));
    CHECK(!contains(&out, "38;2;"));
    buf_free(&out);
    screen_free(&s);
}

static void cursor_can_be_drawn(void) {
    screen s;
    screen_init(&s, 6, 1, true);
    buf out = {0};
    screen_clear(&s);
    screen_text(&s, 0, 0, S("ab"), STYLE_DEFAULT, 6);
    screen_set_cursor(&s, 2, 0, true);
    screen_flush(&s, &out);
    CHECK(contains(&out, "\x1b[1;3H\x1b[?25h")); /* the terminal's own */

    s.cursor_drawn = true;
    buf_clear(&out);
    screen_clear(&s);
    screen_text(&s, 0, 0, S("ab"), STYLE_DEFAULT, 6);
    screen_set_cursor(&s, 1, 0, true);
    screen_flush(&s, &out);
    CHECK(!contains(&out, "?25h"));             /* never shown, so never seen elsewhere */
    CHECK(contains(&out, "\x1b[1;2H\x1b[7mb")); /* the cell under it, inverted */

    buf_clear(&out);
    screen_clear(&s);
    screen_text(&s, 0, 0, S("ab"), STYLE_DEFAULT, 6);
    screen_set_cursor(&s, 1, 0, false);
    screen_flush(&s, &out);
    CHECK(contains(&out, "\x1b[1;2Hb")); /* hidden again: the cell goes back to plain */

    buf_clear(&out);
    screen_clear(&s);
    screen_text(&s, 0, 0, S("日"), STYLE_DEFAULT, 6);
    screen_set_cursor(&s, 1, 0, true); /* the right half of a wide character */
    screen_flush(&s, &out);
    CHECK(contains(&out, "\x1b[7m日"));
    buf_free(&out);
    screen_free(&s);
}

static void copies_text_without_decoration(void) {
    screen s;
    screen_init(&s, 12, 1, true);
    screen_clear(&s);
    screen_text(&s, 0, 0, S("│ "), (style){COLOR_DEFAULT, COLOR_DEFAULT, ATTR_NOCOPY}, 12);
    screen_text(&s, 2, 0, S("int 日 x"), STYLE_DEFAULT, 12);
    buf out = {0};
    screen_copy_text(&s, 0, 0, 11, &out);
    CHECK_STR(buf_str(&out), "  int 日 x"); /* the gutter as spaces, no trailing ones */
    buf_clear(&out);
    screen_copy_text(&s, 0, 3, 7, &out);
    CHECK_STR(buf_str(&out), "nt 日");

    int a = -1, b = -1;
    CHECK(screen_word_at(&s, 0, 3, &a, &b) && a == 2 && b == 4);
    CHECK(screen_word_at(&s, 0, 7, &a, &b) && a == 6 && b == 7); /* on the right half of 日 */
    CHECK(!screen_word_at(&s, 0, 5, &a, &b));                    /* a space */
    CHECK(!screen_word_at(&s, 0, 0, &a, &b));                    /* the gutter */

    screen_highlight(&s, 0, 0, 11, RGB(1, 2, 3));
    CHECK(s.back[0].st.bg == COLOR_DEFAULT); /* decoration keeps its own */
    CHECK(s.back[2].st.bg == RGB(1, 2, 3));
    CHECK(s.back[9].st.bg == RGB(1, 2, 3));   /* the x */
    CHECK(s.back[10].st.bg == COLOR_DEFAULT); /* not past the text */
    buf_free(&out);
    screen_free(&s);
}

static void controls_never_reach_cells(void) {
    screen s;
    screen_init(&s, 20, 1, true);
    screen_clear(&s);
    CHECK_EQ(screen_text(&s, 0, 0, S("a\x1b[31mred\x1b]52;c;x\x07"), STYLE_DEFAULT, 20), 15);
    buf copied = {0};
    screen_copy_text(&s, 0, 0, 19, &copied);
    CHECK_STR(buf_str(&copied), "a[31mred]52;c;x"); /* the controls themselves are gone */
    buf_free(&copied);

    /* even a raw screen_put can't smuggle an escape into a cell */
    screen_put(&s, 5, 0, S("\x1b[2J"), 1, STYLE_DEFAULT);
    CHECK_EQ(s.back[5].len, 3);
    CHECK(memcmp(s.back[5].ch, "\xEF\xBF\xBD", 3) == 0);
    screen_put(&s, 6, 0,
               S("\xc2\x9b"
                 "2J"),
               1, STYLE_DEFAULT); /* C1 CSI */
    CHECK(memcmp(s.back[6].ch, "\xEF\xBF\xBD", 3) == 0);
    screen_put(&s, 7, 0,
               S("a\x01"
                 "b"),
               1, STYLE_DEFAULT);
    CHECK_EQ(s.back[7].len, 3);
    CHECK(memcmp(s.back[7].ch, "\xEF\xBF\xBD", 3) == 0);
    screen_free(&s);
}

int main(void) {
    RUN(only_changes_are_written);
    RUN(wide_cells_keep_invariant);
    RUN(colors_fall_back_to_256);
    RUN(cursor_can_be_drawn);
    RUN(copies_text_without_decoration);
    RUN(controls_never_reach_cells);
    return TEST_EXIT();
}

#include "test.h"
#include "ui/editor.h"

static input_event ctrl(char c) {
    return (input_event){.kind = INPUT_KEY, .key = KEY_CHAR, .cp = (uint32_t)c, .mods = MOD_CTRL};
}

static input_event keyev(key_code k, unsigned mods) {
    return (input_event){.kind = INPUT_KEY, .key = k, .mods = mods};
}

static void insert_and_move(void) {
    editor e;
    editor_init(&e);
    editor_insert(&e, S("héllo"));
    CHECK_EQ(e.cursor, 6);
    editor_left(&e);
    editor_left(&e);
    editor_left(&e);
    editor_left(&e);
    CHECK_EQ(e.cursor, 1);
    editor_insert(&e, S("_"));
    CHECK_STR(editor_text(&e), "h_éllo");
    editor_right(&e);
    CHECK_EQ(e.cursor, 4); /* stepped over the 2-byte é */
    editor_free(&e);
}

static void graphemes_delete_whole(void) {
    editor e;
    editor_init(&e);
    editor_insert(&e, S("a\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x92\xBB"));
    editor_backspace(&e);
    CHECK_STR(editor_text(&e), "a");
    editor_home(&e);
    editor_delete(&e);
    CHECK(editor_empty(&e));
    editor_backspace(&e); /* no-op at start */
    editor_free(&e);
}

static void sanitizes_input(void) {
    editor e;
    editor_init(&e);
    editor_insert(&e, S("a\r\nb\rc\td\x07"));
    CHECK_STR(editor_text(&e), "a\nb\nc    d");
    editor_free(&e);
}

static void words_and_kills(void) {
    editor e;
    editor_init(&e);
    editor_insert(&e, S("the quick  brown fox"));
    input_event ev = ctrl('w');
    CHECK(editor_handle(&e, &ev));
    CHECK_STR(editor_text(&e), "the quick  brown ");
    editor_word_left(&e);
    CHECK_EQ(e.cursor, 11);
    editor_word_left(&e);
    CHECK_EQ(e.cursor, 4);
    editor_word_right(&e);
    CHECK_EQ(e.cursor, 9);
    ev = ctrl('k');
    editor_handle(&e, &ev);
    CHECK_STR(editor_text(&e), "the quick");
    ev = ctrl('a');
    editor_handle(&e, &ev);
    CHECK_EQ(e.cursor, 0);
    ev = ctrl('e');
    editor_handle(&e, &ev);
    ev = ctrl('u');
    editor_handle(&e, &ev);
    CHECK(editor_empty(&e));
    editor_free(&e);
}

static void bindings(void) {
    editor e;
    editor_init(&e);
    input_event ev = {.kind = INPUT_KEY, .key = KEY_CHAR, .cp = 0x1F40B};
    CHECK(editor_handle(&e, &ev));
    ev = keyev(KEY_ENTER, MOD_SHIFT);
    CHECK(editor_handle(&e, &ev));
    ev = keyev(KEY_ENTER, 0);
    CHECK(!editor_handle(&e, &ev)); /* plain enter submits; not the editor's job */
    ev = (input_event){.kind = INPUT_PASTE, .text = S("x")};
    CHECK(editor_handle(&e, &ev));
    CHECK_STR(editor_text(&e), "\xF0\x9F\x90\x8B\nx");
    ev = keyev(KEY_BACKSPACE, MOD_ALT);
    CHECK(editor_handle(&e, &ev));
    CHECK_STR(editor_text(&e), "\xF0\x9F\x90\x8B\n");
    ev = ctrl('x');
    CHECK(!editor_handle(&e, &ev));
    editor_free(&e);
}

int main(void) {
    RUN(insert_and_move);
    RUN(graphemes_delete_whole);
    RUN(sanitizes_input);
    RUN(words_and_kills);
    RUN(bindings);
    return TEST_EXIT();
}

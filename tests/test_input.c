#include "term/clipboard.h"
#include "term/input.h"
#include "test.h"

/* Feed bytes, drain with optional flush, and describe the events as one string. */
static const char *decode(const char *bytes, size_t n, bool flush) {
    static char out[512];
    input_decoder d;
    input_init(&d);
    input_feed(&d, bytes, n);
    out[0] = '\0';
    input_event ev;
    while (input_next(&d, &ev, flush)) {
        char one[64];
        input_describe(&ev, one, sizeof(one));
        if (out[0]) strncat(out, " ", sizeof(out) - strlen(out) - 1);
        strncat(out, one, sizeof(out) - strlen(out) - 1);
    }
    input_free(&d);
    return out;
}

#define DECODE(lit)       decode((lit), sizeof(lit) - 1, true)
#define CHECK_KEYS(b, ex) CHECK_STR(str_from(DECODE(b)), ex)

static void plain_keys(void) {
    CHECK_KEYS("hi", "h i");
    CHECK_KEYS("\r\t\x7f", "enter tab backspace");
    CHECK_KEYS("\x01\x03\x17", "ctrl+a ctrl+c ctrl+w");
    CHECK_KEYS("\x00", "ctrl+space");
    CHECK_KEYS("\xC3\xA9\xF0\x9F\x90\x8B", "é 🐋");
}

static void escape_sequences(void) {
    CHECK_KEYS("\x1b[A\x1b[B\x1b[C\x1b[D", "up down right left");
    CHECK_KEYS("\x1b[1;5C\x1b[1;3D", "ctrl+right alt+left");
    CHECK_KEYS("\x1b[3~\x1b[5~\x1b[H\x1bOF", "delete pageup home end");
    CHECK_KEYS("\x1bOP\x1b[15~\x1b[24~", "f1 f5 f12");
    CHECK_KEYS("\x1b[Z", "shift+tab");
    CHECK_KEYS("\x1b[I\x1b[Oa", "focus in focus out a"); /* not SS3 O */
    CHECK_KEYS("\x1bOA", "up");
    CHECK_KEYS("\x1b"
               "b\x1b\x7f",
               "alt+b alt+backspace");
}

static void kitty_protocol(void) {
    CHECK_KEYS("\x1b[27u", "esc");
    CHECK_KEYS("\x1b[99;5u", "ctrl+c");
    CHECK_KEYS("\x1b[13;2u", "shift+enter");
    CHECK_KEYS("\x1b[97:65;6u", "ctrl+shift+a");
    CHECK_KEYS("\x1b[?1u", ""); /* query reply is ignored */
}

static void lone_escape_needs_flush(void) {
    CHECK_STR(str_from(decode("\x1b", 1, false)), "");
    CHECK_STR(str_from(decode("\x1b", 1, true)), "esc");
    CHECK_STR(str_from(decode("\x1b[", 2, true)), "alt+[");
    CHECK_STR(str_from(decode("\x1b\x1b[A", 4, false)), "esc up");
}

static void split_feeds(void) {
    input_decoder d;
    input_init(&d);
    input_event ev;
    input_feed(&d, "\x1b[1;", 4);
    CHECK(!input_next(&d, &ev, false));
    CHECK(input_pending(&d));
    input_feed(&d, "5A\xE2\x82", 4);
    CHECK(input_next(&d, &ev, false));
    CHECK_EQ(ev.key, KEY_UP);
    CHECK_EQ(ev.mods, MOD_CTRL);
    CHECK(!input_next(&d, &ev, false)); /* half a euro sign */
    input_feed(&d, "\xAC", 1);
    CHECK(input_next(&d, &ev, false));
    CHECK_EQ(ev.cp, 0x20AC);
    CHECK(!input_pending(&d));
    input_free(&d);
}

static void bracketed_paste(void) {
    CHECK_KEYS("a\x1b[200~line1\r\nline2\x1b[201~b", "a paste (12 bytes) b");
    input_decoder d;
    input_init(&d);
    input_event ev;
    input_feed(&d, "\x1b[200~he", 8);
    CHECK(!input_next(&d, &ev, false));
    input_feed(&d, "llo\x1b[20", 7);
    CHECK(!input_next(&d, &ev, false));
    input_feed(&d, "1~x", 3);
    CHECK(input_next(&d, &ev, false));
    CHECK_EQ(ev.kind, INPUT_PASTE);
    CHECK_STR(ev.text, "hello");
    CHECK(input_next(&d, &ev, false));
    CHECK_EQ(ev.cp, 'x');
    input_free(&d);
}

static void mouse_reports(void) {
    CHECK_KEYS("\x1b[<64;20;10M\x1b[<65;1;1M", "wheel up at 19,9 wheel down at 0,0");
    CHECK_KEYS("\x1b[<0;5;6M\x1b[<0;5;6m", "press 1 at 4,5 release 1 at 4,5");
    CHECK_KEYS("\x1b[<16;3;3M\x1b[<32;4;3M", "ctrl+press 1 at 2,2 move 1 at 3,2");
    CHECK_KEYS("\x1b[<66;3;3M\x1b[<64;3M\x1b[<6:4;1;1M", ""); /* sideways, short, bad */
    CHECK_KEYS("\x1b[M`!!\x1b[Ma+*", "wheel up at 0,0 wheel down at 10,9"); /* X10 */
    CHECK_KEYS("\x1b[M #$", "press 1 at 2,3");
    CHECK_STR(str_from(decode("\x1b[M`", 4, false)), ""); /* waits for the rest */
    CHECK_KEYS("\x1b[<64;20;10M\x1b[A", "wheel up at 19,9 up");
}

static void garbage_is_survivable(void) {
    CHECK_KEYS("\xFF\xFE", "\xEF\xBF\xBD \xEF\xBF\xBD");
    CHECK_KEYS("\x1b[999999999999~", "");
    char runaway[100];
    memset(runaway, '1', sizeof(runaway));
    runaway[0] = '\x1b';
    runaway[1] = '[';
    CHECK_STR(str_from(decode(runaway, sizeof(runaway), false)), "");
}

static void osc52(void) {
    buf b = {0};
    clipboard_osc52(S("hi!"), false, &b);
    CHECK_STR(buf_str(&b), "\x1b]52;c;aGkh\x07");
    buf_clear(&b);
    clipboard_osc52(S("ab"), true, &b);
    CHECK_STR(buf_str(&b), "\x1b]52;c;YWI=\x07\x1bPtmux;\x1b\x1b]52;c;YWI=\x07\x1b\\");
    buf_clear(&b);
    clipboard_osc52(S("a"), false, &b);
    CHECK_STR(buf_str(&b), "\x1b]52;c;YQ==\x07");
    buf_free(&b);
}

int main(void) {
    RUN(plain_keys);
    RUN(escape_sequences);
    RUN(kitty_protocol);
    RUN(lone_escape_needs_flush);
    RUN(split_feeds);
    RUN(bracketed_paste);
    RUN(mouse_reports);
    RUN(garbage_is_survivable);
    RUN(osc52);
    return TEST_EXIT();
}

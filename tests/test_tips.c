#include "app/tips.h"
#include "test.h"

static dsk_config default_config(void) {
    dsk_config cfg = {0};
    cfg.key_new = (key_binding){.key = KEY_CHAR, .cp = 'o', .mods = MOD_CTRL};
    cfg.key_next = (key_binding){.key = KEY_CHAR, .cp = 'n', .mods = MOD_ALT};
    cfg.key_prev = (key_binding){.key = KEY_CHAR, .cp = 'p', .mods = MOD_ALT};
    cfg.key_pick = (key_binding){.key = KEY_CHAR, .cp = 't', .mods = MOD_CTRL};
    return cfg;
}

static void formats_every_tip(void) {
    dsk_config cfg = default_config();
    CHECK(tips_count() > 0);
    for (size_t i = 0; i < tips_count(); i++) {
        char out[TIP_MAX];
        CHECK(tip_format(i, &cfg, 0, out, sizeof(out)));
        CHECK(out[0] != '\0');
    }
    char out[TIP_MAX];
    CHECK(!tip_format(tips_count(), &cfg, 0, out, sizeof(out)));
    CHECK_STR(str_from(out), "");
    CHECK(!tip_format(0, &cfg, 0, out, 8)); /* too small to hold "ctrl+o opens a new session." */
    CHECK_STR(str_from(out), "");
}

static void follows_the_configured_keys(void) {
    dsk_config cfg = default_config();
    char out[TIP_MAX];
    CHECK(tip_format(0, &cfg, 0, out, sizeof(out)));
    CHECK_STR(str_from(out), "ctrl+o opens a new session.");
    CHECK(tip_format(1, &cfg, 0, out, sizeof(out)));
    CHECK_STR(str_from(out), "alt+n and alt+p switch between open sessions.");
    CHECK(tip_format(2, &cfg, 0, out, sizeof(out)));
    CHECK_STR(str_from(out), "ctrl+t picks an open session from a list.");

    CHECK(keymap_parse(S("f2"), &cfg.key_new));
    CHECK(keymap_parse(S("ctrl+shift+n"), &cfg.key_next));
    CHECK(keymap_parse(S("none"), &cfg.key_prev));
    CHECK(tip_format(0, &cfg, 0, out, sizeof(out)));
    CHECK_STR(str_from(out), "f2 opens a new session.");
    CHECK(!tip_format(1, &cfg, 0, out, sizeof(out))); /* key_prev unbound: the tip doesn't apply */
    CHECK_STR(str_from(out), "");
}

static void skips_what_the_user_has_used(void) {
    dsk_config cfg = default_config();
    char out[TIP_MAX];
    CHECK(!tip_format(0, &cfg, TIP_USED_NEW, out, sizeof(out)));
    CHECK(!tip_format(1, &cfg, TIP_USED_SWITCH, out, sizeof(out)));
    CHECK(!tip_format(2, &cfg, TIP_USED_SWITCH, out, sizeof(out)));
    CHECK(!tip_format(3, &cfg, TIP_USED_AUTO, out, sizeof(out)));
    CHECK(!tip_format(4, &cfg, TIP_USED_SUGGEST, out, sizeof(out)));
    CHECK(!tip_format(5, &cfg, TIP_USED_SLASH, out, sizeof(out)));
    CHECK(!tip_format(12, &cfg, TIP_USED_COPY, out, sizeof(out)));
    CHECK(tip_format(1, &cfg, TIP_USED_NEW, out, sizeof(out))); /* only what it's about */

    unsigned all = TIP_USED_NEW | TIP_USED_SWITCH | TIP_USED_AUTO | TIP_USED_SUGGEST |
                   TIP_USED_COPY | TIP_USED_SLASH;
    for (size_t i = 0; i < tips_count(); i++) {
        bool expected = i != 0 && i != 1 && i != 2 && i != 3 && i != 4 && i != 5 && i != 12;
        CHECK_EQ(tip_format(i, &cfg, all, out, sizeof(out)), expected);
    }
}

static void picks_around_unbound_keys(void) {
    dsk_config cfg = default_config();
    cfg.key_new = (key_binding){0};
    uint32_t state = 7;
    for (int i = 0; i < 100; i++) {
        long picked = tip_pick(&cfg, 0, &state, -1);
        CHECK(picked >= 0);
        CHECK(picked != 0); /* the only tip that mentions key_new */
    }
}

static void picks_avoiding_the_last(void) {
    dsk_config cfg = default_config();
    uint32_t state = 42;
    long first = tip_pick(&cfg, 0, &state, -1);
    CHECK(first >= 0);
    CHECK(first < (long)tips_count());
    for (int i = 0; i < 100; i++) {
        uint32_t s = (uint32_t)i + 1;
        long picked = tip_pick(&cfg, 0, &s, first);
        CHECK(picked >= 0);
        CHECK(picked != first);
    }
    dsk_config none = {0};
    uint32_t s = 1;
    long picked = tip_pick(&none, 0, &s, -1);
    CHECK(picked >= 0); /* static tips still apply with every key unbound */
    char out[TIP_MAX];
    CHECK(tip_format((size_t)picked, &none, 0, out, sizeof(out)));
    CHECK(out[0] != '\0');

    unsigned all = TIP_USED_NEW | TIP_USED_SWITCH | TIP_USED_AUTO | TIP_USED_SUGGEST |
                   TIP_USED_COPY | TIP_USED_SLASH;
    s = 3;
    picked = tip_pick(&cfg, all, &s, -1);
    CHECK(picked >= 0);
    CHECK(picked != 0 && picked != 1 && picked != 2 && picked != 3 && picked != 4 && picked != 5 &&
          picked != 12);
}

int main(void) {
    RUN(formats_every_tip);
    RUN(follows_the_configured_keys);
    RUN(skips_what_the_user_has_used);
    RUN(picks_around_unbound_keys);
    RUN(picks_avoiding_the_last);
    return TEST_EXIT();
}

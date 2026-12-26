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
        CHECK(tip_format(i, &cfg, out, sizeof(out)));
        CHECK(out[0] != '\0');
    }
    char out[TIP_MAX];
    CHECK(!tip_format(tips_count(), &cfg, out, sizeof(out)));
    CHECK_STR(str_from(out), "");
    CHECK(!tip_format(0, &cfg, out, 8)); /* too small to hold "ctrl+o opens a new session." */
    CHECK_STR(str_from(out), "");
}

static void follows_the_configured_keys(void) {
    dsk_config cfg = default_config();
    char out[TIP_MAX];
    CHECK(tip_format(0, &cfg, out, sizeof(out)));
    CHECK_STR(str_from(out), "ctrl+o opens a new session.");
    CHECK(tip_format(1, &cfg, out, sizeof(out)));
    CHECK_STR(str_from(out), "alt+n and alt+p switch between open sessions.");
    CHECK(tip_format(2, &cfg, out, sizeof(out)));
    CHECK_STR(str_from(out), "ctrl+t picks an open session from a list.");

    CHECK(keymap_parse(S("f2"), &cfg.key_new));
    CHECK(keymap_parse(S("ctrl+shift+n"), &cfg.key_next));
    CHECK(keymap_parse(S("none"), &cfg.key_prev));
    CHECK(tip_format(0, &cfg, out, sizeof(out)));
    CHECK_STR(str_from(out), "f2 opens a new session.");
    CHECK(!tip_format(1, &cfg, out, sizeof(out))); /* key_prev unbound: the tip doesn't apply */
    CHECK_STR(str_from(out), "");
}

static void picks_around_unbound_keys(void) {
    dsk_config cfg = default_config();
    cfg.key_new = (key_binding){0};
    uint32_t state = 7;
    for (int i = 0; i < 100; i++) {
        long picked = tip_pick(&cfg, &state, -1);
        CHECK(picked >= 0);
        CHECK(picked != 0); /* the only tip that mentions key_new */
    }
}

static void picks_avoiding_the_last(void) {
    dsk_config cfg = default_config();
    uint32_t state = 42;
    long first = tip_pick(&cfg, &state, -1);
    CHECK(first >= 0);
    CHECK(first < (long)tips_count());
    for (int i = 0; i < 100; i++) {
        uint32_t s = (uint32_t)i + 1;
        long picked = tip_pick(&cfg, &s, first);
        CHECK(picked >= 0);
        CHECK(picked != first);
    }
    dsk_config none = {0};
    uint32_t s = 1;
    long picked = tip_pick(&none, &s, -1);
    CHECK(picked >= 0); /* static tips still apply with every key unbound */
    char out[TIP_MAX];
    CHECK(tip_format((size_t)picked, &none, out, sizeof(out)));
    CHECK(out[0] != '\0');
}

int main(void) {
    RUN(formats_every_tip);
    RUN(follows_the_configured_keys);
    RUN(picks_around_unbound_keys);
    RUN(picks_avoiding_the_last);
    return TEST_EXIT();
}

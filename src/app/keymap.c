#include "app/keymap.h"

#include "core/utf8.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static bool ieq(str s, const char *lit) {
    size_t n = strlen(lit);
    if (s.n != n) return false;
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)s.p[i]) != tolower((unsigned char)lit[i])) return false;
    return true;
}

static bool mod_named(str name, unsigned *mods) {
    static const struct {
        const char *name;
        unsigned bit;
    } MODS[] = {
        {"ctrl", MOD_CTRL}, {"control", MOD_CTRL},  {"alt", MOD_ALT},     {"meta", MOD_ALT},
        {"opt", MOD_ALT},   {"option", MOD_ALT},    {"shift", MOD_SHIFT}, {"super", MOD_SUPER},
        {"cmd", MOD_SUPER}, {"command", MOD_SUPER}, {"win", MOD_SUPER},
    };
    for (size_t i = 0; i < ARRAY_LEN(MODS); i++) {
        if (!ieq(name, MODS[i].name)) continue;
        *mods |= MODS[i].bit;
        return true;
    }
    return false;
}

static bool named_key(str name, key_binding *out) {
    static const struct {
        const char *name;
        key_code key;
    } KEYS[] = {
        {"enter", KEY_ENTER},
        {"return", KEY_ENTER},
        {"tab", KEY_TAB},
        {"backspace", KEY_BACKSPACE},
        {"esc", KEY_ESCAPE},
        {"escape", KEY_ESCAPE},
        {"up", KEY_UP},
        {"down", KEY_DOWN},
        {"left", KEY_LEFT},
        {"right", KEY_RIGHT},
        {"home", KEY_HOME},
        {"end", KEY_END},
        {"pgup", KEY_PAGE_UP},
        {"pageup", KEY_PAGE_UP},
        {"page_up", KEY_PAGE_UP},
        {"pgdn", KEY_PAGE_DOWN},
        {"pagedown", KEY_PAGE_DOWN},
        {"page_down", KEY_PAGE_DOWN},
        {"insert", KEY_INSERT},
        {"ins", KEY_INSERT},
        {"delete", KEY_DELETE},
        {"del", KEY_DELETE},
    };
    if (ieq(name, "space")) {
        out->key = KEY_CHAR;
        out->cp = ' ';
        return true;
    }
    for (size_t i = 0; i < ARRAY_LEN(KEYS); i++) {
        if (!ieq(name, KEYS[i].name)) continue;
        out->key = KEYS[i].key;
        return true;
    }
    if (name.n >= 2 && (name.p[0] == 'f' || name.p[0] == 'F')) {
        int n = 0;
        for (size_t i = 1; i < name.n; i++) {
            if (!isdigit((unsigned char)name.p[i])) return false;
            n = n * 10 + (name.p[i] - '0');
        }
        if (n < 1 || n > 12) return false;
        out->key = (key_code)(KEY_F1 + n - 1);
        return true;
    }
    return false;
}

bool keymap_parse(str spec, key_binding *out) {
    *out = (key_binding){0};
    while (spec.n && (spec.p[0] == ' ' || spec.p[0] == '\t'))
        spec = str_sub(spec, 1, spec.n);
    while (spec.n && (spec.p[spec.n - 1] == ' ' || spec.p[spec.n - 1] == '\t'))
        spec.n--;
    if (!spec.n) return false;
    if (ieq(spec, "none") || ieq(spec, "off")) return true;
    unsigned mods = 0;
    while (spec.n > 1) {
        const char *plus = memchr(spec.p, '+', spec.n);
        if (!plus) break;
        size_t at = (size_t)(plus - spec.p);
        if (!mod_named(str_sub(spec, 0, at), &mods)) break;
        spec = str_sub(spec, at + 1, spec.n);
    }
    if (!spec.n) return false;
    out->mods = mods;
    if (named_key(spec, out)) return true;
    if (!utf8_valid(spec)) return false;
    uint32_t cp = 0;
    if (utf8_decode(spec.p, spec.n, &cp) != spec.n) return false;
    if ((mods & MOD_CTRL) && cp >= 'A' && cp <= 'Z') cp = cp - 'A' + 'a';
    out->key = KEY_CHAR;
    out->cp = cp;
    return true;
}

bool keymap_matches(const key_binding *binding, const input_event *ev) {
    if (!binding || binding->key == KEY_NONE || ev->kind != INPUT_KEY) return false;
    if (ev->key != binding->key || ev->mods != binding->mods) return false;
    return binding->key != KEY_CHAR || ev->cp == binding->cp;
}

void keymap_describe(const key_binding *binding, char *out, size_t size) {
    if (!binding || binding->key == KEY_NONE) {
        snprintf(out, size, "none");
        return;
    }
    static const char *const KEY_NAMES[] = {
        [KEY_ENTER] = "enter",   [KEY_TAB] = "tab",        [KEY_BACKSPACE] = "backspace",
        [KEY_ESCAPE] = "esc",    [KEY_UP] = "up",          [KEY_DOWN] = "down",
        [KEY_LEFT] = "left",     [KEY_RIGHT] = "right",    [KEY_HOME] = "home",
        [KEY_END] = "end",       [KEY_PAGE_UP] = "pageup", [KEY_PAGE_DOWN] = "pagedown",
        [KEY_INSERT] = "insert", [KEY_DELETE] = "delete",
    };
    char name[16];
    if (binding->key == KEY_CHAR) {
        if (binding->cp == ' ') {
            snprintf(name, sizeof(name), "space");
        } else {
            char enc[4];
            size_t n = utf8_encode(binding->cp, enc);
            snprintf(name, sizeof(name), "%.*s", (int)n, enc);
        }
    } else if (binding->key >= KEY_F1 && binding->key <= KEY_F12) {
        snprintf(name, sizeof(name), "f%d", (int)(binding->key - KEY_F1 + 1));
    } else if ((size_t)binding->key < ARRAY_LEN(KEY_NAMES) && KEY_NAMES[binding->key]) {
        snprintf(name, sizeof(name), "%s", KEY_NAMES[binding->key]);
    } else {
        snprintf(name, sizeof(name), "?");
    }
    snprintf(out, size, "%s%s%s%s%s", binding->mods & MOD_CTRL ? "ctrl+" : "",
             binding->mods & MOD_ALT ? "alt+" : "", binding->mods & MOD_SUPER ? "super+" : "",
             binding->mods & MOD_SHIFT ? "shift+" : "", name);
}

#include "app/tips.h"

#include <string.h>

typedef struct {
    const char *text; /* a %s for each key in `keys`, in TIP_KEY_* order */
    unsigned keys;
    unsigned skip; /* TIP_USED_* flags that make the tip unnecessary */
} tip;

static const tip TIPS[] = {
    {"%s opens a new session.", TIP_KEY_NEW, TIP_USED_NEW},
    {"%s and %s switch between open sessions.", TIP_KEY_NEXT | TIP_KEY_PREV, TIP_USED_SWITCH},
    {"%s picks an open session from a list.", TIP_KEY_PICK, TIP_USED_SWITCH},
    {"⇧⇥ turns auto mode on and off.", 0, TIP_USED_AUTO},
    {"⇥ accepts the suggested prompt when the input is empty.", 0, TIP_USED_SUGGEST},
    {"Type / to see every command; /help shows them too.", 0, TIP_USED_SLASH},
    {"While dsk works, ⏎ queues your next message.", 0, 0},
    {"esc stops dsk while it's working.", 0, 0},
    {"Drag to select text; letting go copies it.", 0, 0},
    {"Double-click a word, or triple-click a line, to copy it.", 0, 0},
    {"PgUp and PgDn scroll the conversation; so does the wheel.", 0, 0},
    {"⌃L redraws the screen, ⌃V pastes from the clipboard.", 0, 0},
    {"/copy copies the last reply; /copy code, its last code block.", 0, TIP_USED_COPY},
    {"/compact summarizes the conversation to free up context.", 0, 0},
    {"/review reviews your committed changes in the background.", 0, 0},
    {"/model switches models, like deepseek-v4-pro.", 0, 0},
    {"/usage shows your balance and what this run has cost.", 0, 0},
    {"dsk -c carries on the last conversation in this folder.", 0, 0},
    {"dsk -r picks an earlier conversation to resume.", 0, 0},
};

static const unsigned KEY_ORDER[] = {TIP_KEY_NEW, TIP_KEY_NEXT, TIP_KEY_PREV, TIP_KEY_PICK};

size_t tips_count(void) {
    return ARRAY_LEN(TIPS);
}

static const key_binding *key_for(const dsk_config *cfg, unsigned bit) {
    switch (bit) {
    case TIP_KEY_NEW: return &cfg->key_new;
    case TIP_KEY_NEXT: return &cfg->key_next;
    case TIP_KEY_PREV: return &cfg->key_prev;
    case TIP_KEY_PICK: return &cfg->key_pick;
    default: return NULL;
    }
}

/* Append `s` to `out` at `at`, leaving room for the NUL; false when it doesn't fit. */
static bool append(char *out, size_t size, size_t *at, const char *s, size_t n) {
    if (*at + n >= size) return false;
    memcpy(out + *at, s, n);
    *at += n;
    return true;
}

bool tip_format(size_t index, const dsk_config *cfg, unsigned used, char *out, size_t size) {
    if (!cfg || !out || !size) return false;
    out[0] = '\0';
    if (index >= ARRAY_LEN(TIPS)) return false;
    const tip *t = &TIPS[index];
    if (t->skip & used) return false;
    char keys[ARRAY_LEN(KEY_ORDER)][32];
    const char *args[ARRAY_LEN(KEY_ORDER)];
    size_t n = 0;
    for (size_t i = 0; i < ARRAY_LEN(KEY_ORDER); i++) {
        if (!(t->keys & KEY_ORDER[i])) continue;
        const key_binding *b = key_for(cfg, KEY_ORDER[i]);
        if (!b || b->key == KEY_NONE) return false;
        keymap_describe(b, keys[n], sizeof(keys[n]));
        args[n] = keys[n];
        n++;
    }
    size_t at = 0, used_keys = 0;
    bool fits = true;
    for (const char *p = t->text; *p && fits;) {
        if (p[0] == '%' && p[1] == 's') {
            const char *k = used_keys < n ? args[used_keys++] : "";
            fits = append(out, size, &at, k, strlen(k));
            p += 2;
        } else {
            fits = append(out, size, &at, p, 1);
            p++;
        }
    }
    if (!fits) {
        out[0] = '\0';
        return false;
    }
    out[at] = '\0';
    return true;
}

static uint32_t next_random(uint32_t *state) {
    uint32_t x = *state ? *state : 0x9e3779b9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

long tip_pick(const dsk_config *cfg, unsigned used, uint32_t *state, long last) {
    size_t ok[ARRAY_LEN(TIPS)];
    size_t n = 0;
    for (size_t i = 0; i < ARRAY_LEN(TIPS); i++) {
        char text[TIP_MAX];
        if (tip_format(i, cfg, used, text, sizeof(text))) ok[n++] = i;
    }
    if (!n) return -1;
    size_t start = next_random(state) % n;
    for (size_t i = 0; i < n; i++) {
        long pick = (long)ok[(start + i) % n];
        if (pick != last) return pick;
    }
    return (long)ok[start];
}

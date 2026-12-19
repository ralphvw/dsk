#include "term/input.h"

#include "core/utf8.h"

#include <stdio.h>
#include <string.h>

#define ESC     0x1b
#define MAX_SEQ 64

static const char PASTE_END[] = "\x1b[201~";
#define PASTE_END_LEN (sizeof(PASTE_END) - 1)

enum { NEED_MORE, EVENT, SKIP };

void input_init(input_decoder *d) {
    memset(d, 0, sizeof(*d));
}

void input_free(input_decoder *d) {
    buf_free(&d->pending);
    buf_free(&d->paste);
}

void input_feed(input_decoder *d, const char *bytes, size_t n) {
    if (d->pos) {
        buf_remove(&d->pending, 0, d->pos);
        d->pos = 0;
    }
    buf_append(&d->pending, bytes, n);
}

bool input_pending(const input_decoder *d) {
    return d->pending.len > d->pos;
}

static int key(input_event *ev, key_code k, uint32_t cp, unsigned mods) {
    *ev = (input_event){.kind = INPUT_KEY, .key = k, .cp = cp, .mods = mods};
    return EVENT;
}

static const char *find(const char *hay, size_t n, const char *needle, size_t m) {
    if (m > n) return NULL;
    for (size_t i = 0; i + m <= n; i++)
        if (hay[i] == needle[0] && memcmp(hay + i, needle, m) == 0) return hay + i;
    return NULL;
}

/* A single key without an ESC prefix. */
static int decode_plain(const unsigned char *p, size_t n, bool flush, input_event *ev,
                        size_t *used) {
    unsigned char b = p[0];
    *used = 1;
    switch (b) {
    case '\r': return key(ev, KEY_ENTER, 0, 0);
    case '\t': return key(ev, KEY_TAB, 0, 0);
    case 0x7f:
    case 0x08: return key(ev, KEY_BACKSPACE, 0, 0);
    case ESC: return key(ev, KEY_ESCAPE, 0, 0);
    case 0x00: return key(ev, KEY_CHAR, ' ', MOD_CTRL);
    default: break;
    }
    if (b < 0x1b) return key(ev, KEY_CHAR, 'a' + b - 1u, MOD_CTRL);
    if (b < 0x20) return key(ev, KEY_CHAR, b + 0x40u, MOD_CTRL);
    if (b < 0x80) return key(ev, KEY_CHAR, b, 0);

    size_t len = b >= 0xC2 && b <= 0xDF   ? 2
                 : b >= 0xE0 && b <= 0xEF ? 3
                 : b >= 0xF0 && b <= 0xF4 ? 4
                                          : 0;
    if (len && n < len && !flush) {
        /* Wait for the rest unless a byte already proves the sequence invalid. */
        bool ok = true;
        for (size_t i = 1; i < n; i++)
            if ((p[i] & 0xC0) != 0x80) ok = false;
        if (ok) return NEED_MORE;
    }
    uint32_t cp = UTF8_REPLACEMENT;
    if (len && n >= len) {
        size_t k = utf8_decode((const char *)p, len, &cp);
        if (k == len)
            *used = len;
        else
            cp = UTF8_REPLACEMENT;
    }
    return key(ev, KEY_CHAR, cp, 0);
}

static int kitty_key(int code, unsigned mods, input_event *ev) {
    switch (code) {
    case 13:
    case 57414: return key(ev, KEY_ENTER, 0, mods);
    case 9: return key(ev, KEY_TAB, 0, mods);
    case 8:
    case 127: return key(ev, KEY_BACKSPACE, 0, mods);
    case 27: return key(ev, KEY_ESCAPE, 0, mods);
    default: break;
    }
    if (code >= 57399 && code <= 57408)
        return key(ev, KEY_CHAR, '0' + (uint32_t)(code - 57399), mods);
    if (code <= 0 || code > 0x10FFFF || (code >= 57344 && code <= 63743)) return SKIP;
    return key(ev, KEY_CHAR, (uint32_t)code, mods);
}

static int tilde_key(int code, unsigned mods, input_event *ev) {
    switch (code) {
    case 1:
    case 7: return key(ev, KEY_HOME, 0, mods);
    case 2: return key(ev, KEY_INSERT, 0, mods);
    case 3: return key(ev, KEY_DELETE, 0, mods);
    case 4:
    case 8: return key(ev, KEY_END, 0, mods);
    case 5: return key(ev, KEY_PAGE_UP, 0, mods);
    case 6: return key(ev, KEY_PAGE_DOWN, 0, mods);
    case 11:
    case 12:
    case 13:
    case 14:
    case 15: return key(ev, (key_code)(KEY_F1 + code - 11), 0, mods);
    case 17:
    case 18:
    case 19:
    case 20:
    case 21: return key(ev, (key_code)(KEY_F1 + 5 + code - 17), 0, mods);
    case 23:
    case 24: return key(ev, (key_code)(KEY_F1 + 10 + code - 23), 0, mods);
    default: return SKIP;
    }
}

static int letter_key(unsigned char final, unsigned mods, input_event *ev) {
    switch (final) {
    case 'A': return key(ev, KEY_UP, 0, mods);
    case 'B': return key(ev, KEY_DOWN, 0, mods);
    case 'C': return key(ev, KEY_RIGHT, 0, mods);
    case 'D': return key(ev, KEY_LEFT, 0, mods);
    case 'H': return key(ev, KEY_HOME, 0, mods);
    case 'F': return key(ev, KEY_END, 0, mods);
    case 'P': return key(ev, KEY_F1, 0, mods);
    case 'Q': return key(ev, (key_code)(KEY_F1 + 1), 0, mods);
    case 'R': return key(ev, (key_code)(KEY_F1 + 2), 0, mods);
    case 'S': return key(ev, (key_code)(KEY_F1 + 3), 0, mods);
    case 'M': return key(ev, KEY_ENTER, 0, mods); /* SS3 keypad enter */
    default: return SKIP;
    }
}

/* A mouse report: xterm's button byte, and the cell from 0. */
static int mouse_event(input_event *ev, int b, int x, int y, bool release) {
    if (b < 0 || x < 0 || y < 0) return SKIP;
    unsigned mods = (b & 4 ? MOD_SHIFT : 0) | (b & 8 ? MOD_ALT : 0) | (b & 16 ? MOD_CTRL : 0);
    int base = b & ~(4 | 8 | 16 | 32);
    mouse_action act;
    int button = base & 3;
    if (base >= 128 || (base & 64 && button >= 2)) return SKIP; /* sideways and extra buttons */
    if (base & 64)
        act = button == 0 ? MOUSE_WHEEL_UP : MOUSE_WHEEL_DOWN;
    else if (b & 32)
        act = MOUSE_MOVE;
    else if (release || button == 3) /* X10 has no button for a release */
        act = MOUSE_RELEASE;
    else
        act = MOUSE_PRESS;
    *ev = (input_event){.kind = INPUT_MOUSE,
                        .mouse = act,
                        .mods = mods,
                        .x = x,
                        .y = y,
                        .button = button == 3 ? 0 : button};
    return EVENT;
}

/* "ESC [ < b ; x ; y M" (press) or "... m" (release), cells counted from 1. */
static int sgr_mouse(const unsigned char *p, size_t n, bool release, input_event *ev) {
    int v[3] = {0};
    int k = 0;
    for (size_t j = 0; j < n; j++) {
        if (p[j] >= '0' && p[j] <= '9') {
            if (v[k] < 100000) v[k] = v[k] * 10 + (p[j] - '0');
        } else if (p[j] == ';' && k < 2) {
            k++;
        } else {
            return SKIP;
        }
    }
    if (k != 2) return SKIP;
    return mouse_event(ev, v[0], v[1] - 1, v[2] - 1, release);
}

static int decode_csi(input_decoder *d, const unsigned char *p, size_t n, bool flush,
                      input_event *ev, size_t *used) {
    size_t i = 2;
    while (i < n && p[i] >= 0x20 && p[i] <= 0x3F)
        i++;
    if (i == n) {
        if (n > MAX_SEQ) {
            *used = n; /* runaway sequence: drop it */
            return SKIP;
        }
        if (!flush) return NEED_MORE;
        *used = 2;
        return key(ev, KEY_CHAR, '[', MOD_ALT);
    }
    unsigned char final = p[i];
    if (final < 0x40 || final > 0x7E) {
        *used = 2; /* malformed: drop ESC [ and decode the rest as plain bytes */
        return SKIP;
    }
    *used = i + 1;
    if (i == 2 && final == 'M') { /* X10 mouse: ESC [ M, then three bytes offset by 32 */
        if (n < 6) {
            if (!flush) return NEED_MORE;
            *used = n;
            return SKIP;
        }
        *used = 6;
        return mouse_event(ev, p[3] - 32, p[4] - 33, p[5] - 33, false);
    }
    if (p[2] == '<' && (final == 'M' || final == 'm'))
        return sgr_mouse(p + 3, i - 3, final == 'm', ev);

    int params[4] = {0};
    int np = 0;
    size_t j = 2;
    if (j < i && (p[j] == '?' || p[j] == '<' || p[j] == '>' || p[j] == '=')) return SKIP;
    long v = 0;
    int sub = 0;
    bool any = false;
    for (; j < i; j++) {
        unsigned char c = p[j];
        if (c >= '0' && c <= '9') {
            if (sub == 0 && v < 10000000) v = v * 10 + (c - '0');
            any = true;
        } else if (c == ':') {
            sub++;
        } else if (c == ';') {
            if (np < 4) params[np++] = (int)v;
            v = 0;
            sub = 0;
            any = true;
        }
    }
    if (any && np < 4) params[np++] = (int)v;
    unsigned mods = np >= 2 && params[1] > 0 ? (unsigned)(params[1] - 1) & 0x0Fu : 0;

    switch (final) {
    case '~':
        if (params[0] == 200) {
            d->in_paste = true;
            return SKIP;
        }
        return tilde_key(params[0], mods, ev);
    case 'u': return kitty_key(params[0], mods, ev);
    case 'Z': return key(ev, KEY_TAB, 0, MOD_SHIFT);
    case 'I':
    case 'O':
        if (np) return SKIP;
        *ev = (input_event){.kind = final == 'I' ? INPUT_FOCUS_IN : INPUT_FOCUS_OUT};
        return EVENT;
    default: return letter_key(final, mods, ev);
    }
}

static int decode_one(input_decoder *d, const unsigned char *p, size_t n, bool flush,
                      input_event *ev, size_t *used) {
    if (p[0] != ESC) return decode_plain(p, n, flush, ev, used);
    if (n == 1) {
        if (!flush) return NEED_MORE;
        *used = 1;
        return key(ev, KEY_ESCAPE, 0, 0);
    }
    if (p[1] == '[') return decode_csi(d, p, n, flush, ev, used);
    if (p[1] == 'O') {
        if (n < 3) {
            if (!flush) return NEED_MORE;
            *used = 2;
            return key(ev, KEY_CHAR, 'O', MOD_ALT);
        }
        *used = 3;
        return letter_key(p[2], 0, ev);
    }
    if (p[1] == ESC) {
        *used = 1;
        return key(ev, KEY_ESCAPE, 0, 0);
    }
    size_t u = 0;
    int r = decode_plain(p + 1, n - 1, flush, ev, &u);
    if (r != EVENT) return r;
    ev->mods |= MOD_ALT;
    *used = u + 1;
    return EVENT;
}

static bool take_paste(input_decoder *d, input_event *ev) {
    buf_append(&d->paste, d->pending.data + d->pos, d->pending.len - d->pos);
    d->pos = 0;
    buf_clear(&d->pending);
    const char *end = find(d->paste.data, d->paste.len, PASTE_END, PASTE_END_LEN);
    if (!end) return false;
    size_t text_len = (size_t)(end - d->paste.data);
    size_t rest = d->paste.len - text_len - PASTE_END_LEN;
    buf_append(&d->pending, end + PASTE_END_LEN, rest);
    d->paste.len = text_len;
    d->paste.data[text_len] = '\0';
    d->in_paste = false;
    d->paste_emitted = true;
    *ev = (input_event){.kind = INPUT_PASTE, .text = {d->paste.data, text_len}};
    return true;
}

bool input_next(input_decoder *d, input_event *ev, bool flush) {
    if (d->paste_emitted) {
        buf_clear(&d->paste);
        d->paste_emitted = false;
    }
    for (;;) {
        if (d->in_paste) return take_paste(d, ev);
        size_t avail = d->pending.len - d->pos;
        if (!avail) return false;
        size_t used = 0;
        int r =
            decode_one(d, (const unsigned char *)d->pending.data + d->pos, avail, flush, ev, &used);
        if (r == NEED_MORE) return false;
        d->pos += used;
        if (d->pos == d->pending.len) {
            d->pos = 0;
            buf_clear(&d->pending);
        }
        if (r == EVENT) return true;
    }
}

static const char *key_names[] = {
    [KEY_ENTER] = "enter",   [KEY_TAB] = "tab",        [KEY_BACKSPACE] = "backspace",
    [KEY_ESCAPE] = "esc",    [KEY_UP] = "up",          [KEY_DOWN] = "down",
    [KEY_LEFT] = "left",     [KEY_RIGHT] = "right",    [KEY_HOME] = "home",
    [KEY_END] = "end",       [KEY_PAGE_UP] = "pageup", [KEY_PAGE_DOWN] = "pagedown",
    [KEY_INSERT] = "insert", [KEY_DELETE] = "delete",
};

void input_describe(const input_event *ev, char *out, size_t size) {
    if (ev->kind == INPUT_PASTE) {
        snprintf(out, size, "paste (%zu bytes)", ev->text.n);
        return;
    }
    if (ev->kind == INPUT_FOCUS_IN || ev->kind == INPUT_FOCUS_OUT) {
        snprintf(out, size, ev->kind == INPUT_FOCUS_IN ? "focus in" : "focus out");
        return;
    }
    if (ev->kind == INPUT_MOUSE) {
        static const char *const what[] = {"press", "release", "move", "wheel up", "wheel down"};
        snprintf(out, size, "%s%s%s%s", ev->mods & MOD_CTRL ? "ctrl+" : "",
                 ev->mods & MOD_ALT ? "alt+" : "", ev->mods & MOD_SHIFT ? "shift+" : "",
                 what[ev->mouse]);
        size_t k = strlen(out);
        if (ev->mouse <= MOUSE_MOVE && k < size) snprintf(out + k, size - k, " %d", ev->button + 1);
        k = strlen(out);
        if (k < size) snprintf(out + k, size - k, " at %d,%d", ev->x, ev->y);
        return;
    }
    char name[16];
    if (ev->key == KEY_CHAR) {
        if (ev->cp == ' ') {
            snprintf(name, sizeof(name), "space");
        } else {
            char enc[4];
            size_t k = utf8_encode(ev->cp, enc);
            snprintf(name, sizeof(name), "%.*s", (int)k, enc);
        }
    } else if (ev->key >= KEY_F1 && ev->key <= KEY_F12) {
        snprintf(name, sizeof(name), "f%d", (int)(ev->key - KEY_F1 + 1));
    } else if ((size_t)ev->key < ARRAY_LEN(key_names) && key_names[ev->key]) {
        snprintf(name, sizeof(name), "%s", key_names[ev->key]);
    } else {
        snprintf(name, sizeof(name), "?");
    }
    snprintf(out, size, "%s%s%s%s%s", ev->mods & MOD_CTRL ? "ctrl+" : "",
             ev->mods & MOD_ALT ? "alt+" : "", ev->mods & MOD_SUPER ? "super+" : "",
             ev->mods & MOD_SHIFT ? "shift+" : "", name);
}

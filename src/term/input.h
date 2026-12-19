#ifndef DSK_TERM_INPUT_H
#define DSK_TERM_INPUT_H

#include "core/buf.h"
#include "core/str.h"

/*
 * Turns raw terminal bytes into key, paste and mouse events. Understands legacy
 * xterm sequences, the kitty keyboard protocol, bracketed paste and mouse
 * reports (SGR, and the older X10 form). Pure: no
 * I/O, so it can be unit tested and fuzzed.
 */

typedef enum {
    KEY_NONE = 0,
    KEY_CHAR, /* printable or Ctrl/Alt-modified code point in `cp` */
    KEY_ENTER,
    KEY_TAB,
    KEY_BACKSPACE,
    KEY_ESCAPE,
    KEY_UP,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_HOME,
    KEY_END,
    KEY_PAGE_UP,
    KEY_PAGE_DOWN,
    KEY_INSERT,
    KEY_DELETE,
    KEY_F1,
    KEY_F12 = KEY_F1 + 11,
} key_code;

enum { MOD_SHIFT = 1, MOD_ALT = 2, MOD_CTRL = 4, MOD_SUPER = 8 };

typedef enum { INPUT_KEY, INPUT_PASTE, INPUT_FOCUS_IN, INPUT_FOCUS_OUT, INPUT_MOUSE } input_kind;

typedef enum {
    MOUSE_PRESS,
    MOUSE_RELEASE,
    MOUSE_MOVE,
    MOUSE_WHEEL_UP,
    MOUSE_WHEEL_DOWN
} mouse_action;

typedef struct {
    input_kind kind;
    key_code key;
    uint32_t cp;        /* for KEY_CHAR: lowercase letter when Ctrl is held */
    unsigned mods;      /* MOD_* bits */
    str text;           /* for INPUT_PASTE: valid until the next input_next() call */
    mouse_action mouse; /* for INPUT_MOUSE, with the cell (from 0) and button (0-2) */
    int x, y, button;
} input_event;

typedef struct {
    buf pending;
    size_t pos;
    buf paste;
    bool in_paste;
    bool paste_emitted;
} input_decoder;

void input_init(input_decoder *d);
void input_free(input_decoder *d);
void input_feed(input_decoder *d, const char *bytes, size_t n);

/*
 * Pull the next event. Returns false when more bytes are needed. A lone ESC is
 * ambiguous (Escape key or the start of a sequence): pass flush=true once a
 * short timeout has passed to resolve it as a key.
 */
bool input_next(input_decoder *d, input_event *ev, bool flush);
/* True if undecoded bytes are waiting; schedule a flush timeout if so. */
bool input_pending(const input_decoder *d);

/* Human-readable form, e.g. "ctrl+alt+left" or "paste (12 bytes)". */
void input_describe(const input_event *ev, char *out, size_t size);

#endif

#include "ui/editor.h"

#include "core/utf8.h"

void editor_init(editor *e) {
    *e = (editor){0};
}

void editor_free(editor *e) {
    buf_free(&e->text);
}

void editor_clear(editor *e) {
    buf_clear(&e->text);
    e->cursor = 0;
}

void editor_insert(editor *e, str s) {
    buf clean = {0};
    for (size_t i = 0; i < s.n; i++) {
        unsigned char c = (unsigned char)s.p[i];
        if (c == '\r') {
            buf_putc(&clean, '\n');
            if (i + 1 < s.n && s.p[i + 1] == '\n') i++;
        } else if (c == '\t') {
            buf_puts(&clean, "    ");
        } else if (c >= 0x20 && c != 0x7f) {
            buf_putc(&clean, (char)c);
        } else if (c == '\n') {
            buf_putc(&clean, '\n');
        }
    }
    buf_insert(&e->text, e->cursor, clean.data ? clean.data : "", clean.len);
    e->cursor += clean.len;
    buf_free(&clean);
}

static size_t prev_boundary(const editor *e, size_t at) {
    return utf8_prev_grapheme(editor_text(e), at);
}

static size_t next_boundary(const editor *e, size_t at) {
    return at + utf8_grapheme(editor_text(e), at, NULL);
}

static bool is_space_at(const editor *e, size_t at) {
    char c = e->text.data[at];
    return c == ' ' || c == '\n';
}

void editor_left(editor *e) {
    e->cursor = prev_boundary(e, e->cursor);
}

void editor_right(editor *e) {
    e->cursor = next_boundary(e, e->cursor);
}

void editor_home(editor *e) {
    e->cursor = 0;
}

void editor_end(editor *e) {
    e->cursor = e->text.len;
}

void editor_backspace(editor *e) {
    size_t from = prev_boundary(e, e->cursor);
    buf_remove(&e->text, from, e->cursor - from);
    e->cursor = from;
}

void editor_delete(editor *e) {
    size_t to = next_boundary(e, e->cursor);
    buf_remove(&e->text, e->cursor, to - e->cursor);
}

static size_t word_start(const editor *e, size_t at) {
    while (at > 0) {
        size_t p = prev_boundary(e, at);
        if (!is_space_at(e, p)) break;
        at = p;
    }
    while (at > 0) {
        size_t p = prev_boundary(e, at);
        if (is_space_at(e, p)) break;
        at = p;
    }
    return at;
}

void editor_word_left(editor *e) {
    e->cursor = word_start(e, e->cursor);
}

void editor_word_right(editor *e) {
    size_t at = e->cursor;
    while (at < e->text.len && is_space_at(e, at))
        at = next_boundary(e, at);
    while (at < e->text.len && !is_space_at(e, at))
        at = next_boundary(e, at);
    e->cursor = at;
}

void editor_delete_word_back(editor *e) {
    size_t from = word_start(e, e->cursor);
    buf_remove(&e->text, from, e->cursor - from);
    e->cursor = from;
}

void editor_kill_to_start(editor *e) {
    buf_remove(&e->text, 0, e->cursor);
    e->cursor = 0;
}

void editor_kill_to_end(editor *e) {
    buf_remove(&e->text, e->cursor, e->text.len - e->cursor);
}

bool editor_handle(editor *e, const input_event *ev) {
    if (ev->kind == INPUT_PASTE) {
        editor_insert(e, ev->text);
        return true;
    }
    unsigned m = ev->mods & (unsigned)~MOD_SHIFT;
    bool word = m & (MOD_ALT | MOD_CTRL);
    switch (ev->key) {
    case KEY_CHAR:
        if (m == 0) {
            char enc[4];
            editor_insert(e, str_make(enc, utf8_encode(ev->cp, enc)));
            return true;
        }
        if (m == MOD_CTRL) {
            switch (ev->cp) {
            case 'a': editor_home(e); return true;
            case 'e': editor_end(e); return true;
            case 'b': editor_left(e); return true;
            case 'f': editor_right(e); return true;
            case 'u': editor_kill_to_start(e); return true;
            case 'k': editor_kill_to_end(e); return true;
            case 'w': editor_delete_word_back(e); return true;
            case 'j': editor_insert(e, S("\n")); return true;
            default: return false;
            }
        }
        if (m == MOD_ALT) {
            switch (ev->cp) {
            case 'b': editor_word_left(e); return true;
            case 'f': editor_word_right(e); return true;
            default: return false;
            }
        }
        return false;
    case KEY_ENTER:
        if (ev->mods & (MOD_SHIFT | MOD_ALT)) {
            editor_insert(e, S("\n"));
            return true;
        }
        return false;
    case KEY_BACKSPACE:
        if (word)
            editor_delete_word_back(e);
        else
            editor_backspace(e);
        return true;
    case KEY_DELETE: editor_delete(e); return true;
    case KEY_LEFT:
        if (word)
            editor_word_left(e);
        else
            editor_left(e);
        return true;
    case KEY_RIGHT:
        if (word)
            editor_word_right(e);
        else
            editor_right(e);
        return true;
    case KEY_HOME: editor_home(e); return true;
    case KEY_END: editor_end(e); return true;
    default: return false;
    }
}

#ifndef FATHOM_UI_EDITOR_H
#define FATHOM_UI_EDITOR_H

#include "core/buf.h"
#include "term/input.h"

/* The prompt's text model. The cursor is a byte offset, always on a grapheme boundary. */
typedef struct {
    buf text;
    size_t cursor;
} editor;

void editor_init(editor *e);
void editor_free(editor *e);
static inline str editor_text(const editor *e) {
    return buf_str(&e->text);
}
static inline bool editor_empty(const editor *e) {
    return e->text.len == 0;
}

/* Insert at the cursor. Normalizes CRLF/CR to LF and drops other control characters. */
void editor_insert(editor *e, str s);
void editor_clear(editor *e);

void editor_backspace(editor *e);
void editor_delete(editor *e);
void editor_left(editor *e);
void editor_right(editor *e);
void editor_home(editor *e);
void editor_end(editor *e);
void editor_word_left(editor *e);
void editor_word_right(editor *e);
void editor_delete_word_back(editor *e);
void editor_kill_to_start(editor *e);
void editor_kill_to_end(editor *e);

/* Apply standard readline-style bindings. Returns false if the key is not an edit. */
bool editor_handle(editor *e, const input_event *ev);

#endif

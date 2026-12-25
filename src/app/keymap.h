#ifndef DSK_APP_KEYMAP_H
#define DSK_APP_KEYMAP_H

#include "term/input.h"

/* A key press to match against an event, as configured in the config file. */
typedef struct {
    key_code key;
    uint32_t cp; /* for KEY_CHAR */
    unsigned mods;
} key_binding;

/* Parse "ctrl+shift+n", "alt+p", "f2", "space", "enter" or "none" (unbound).
   False if the spec isn't a key dsk understands. */
bool keymap_parse(str spec, key_binding *out);
bool keymap_matches(const key_binding *binding, const input_event *ev);
/* Write `binding` back in the form keymap_parse() reads, e.g. "ctrl+n" or "none". */
void keymap_describe(const key_binding *binding, char *out, size_t size);

#endif

#ifndef DSK_TERM_CLIPBOARD_H
#define DSK_TERM_CLIPBOARD_H

#include "core/buf.h"
#include "core/str.h"

/*
 * The system clipboard. Locally it goes through the platform's own tool
 * (pbcopy, wl-copy, xclip or xsel), which works inside tmux too. Over SSH, or
 * without one, the terminal is asked to do it with OSC 52.
 */

/* Put `text` on the clipboard with a local tool. False if there's none to use. */
bool clipboard_copy(str text);
/* What's on the clipboard, appended to `out`. False if it can't be read. */
bool clipboard_paste(buf *out);
/* The OSC 52 sequence that asks the terminal to copy `text`; with `tmux`, also wrapped
   so it can pass through tmux. */
void clipboard_osc52(str text, bool tmux, buf *out);

#endif

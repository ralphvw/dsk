#ifndef DSK_UI_THEME_H
#define DSK_UI_THEME_H

#include "ui/anim.h"

/* One accent, a few greys. Everything else is restraint. */
#define THEME_ACCENT    RGB(0x0A, 0x84, 0xFF)
#define THEME_ACCENT_HI RGB(0x64, 0xD2, 0xFF)
#define THEME_TEXT      RGB(0xF5, 0xF5, 0xF7)
#define THEME_SECONDARY RGB(0x8E, 0x8E, 0x93)
#define THEME_TERTIARY  RGB(0x63, 0x63, 0x66)
#define THEME_HAIRLINE  RGB(0x3A, 0x3A, 0x3C)
#define THEME_ERROR     RGB(0xFF, 0x45, 0x3A)
#define THEME_ADDED     RGB(0x30, 0xD1, 0x58) /* diff: new lines */
#define THEME_REMOVED   THEME_ERROR           /* diff: removed lines */
#define THEME_FAINT     RGB(0x1C, 0x1C, 0x1E)
#define THEME_SELECTION RGB(0x14, 0x48, 0x7C) /* selected text: the accent, deep */

#endif

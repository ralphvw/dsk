#ifndef DSK_UI_SCREEN_H
#define DSK_UI_SCREEN_H

#include "core/buf.h"
#include "core/str.h"
#include "ui/anim.h"

enum {
    ATTR_BOLD = 1,
    ATTR_DIM = 2,
    ATTR_ITALIC = 4,
    ATTR_UNDERLINE = 8,
    ATTR_REVERSE = 16,
    ATTR_STRIKE = 32,
    ATTR_NOCOPY = 64, /* decoration (a gutter, a bullet): shown, but left out of copied text */
};

typedef struct {
    uint32_t fg, bg;
    uint8_t attr;
} style;

#define STYLE_DEFAULT ((style){COLOR_DEFAULT, COLOR_DEFAULT, 0})
#define STYLE_FG(c)   ((style){(c), COLOR_DEFAULT, 0})

/* One terminal cell: a grapheme cluster. A wide cluster is followed by a width-0 cell. */
typedef struct {
    char ch[15];
    uint8_t len;
    uint8_t width;
    style st;
} cell;

/*
 * Double-buffered cell grid. Draw a whole frame into the back buffer, then
 * screen_flush() writes only the cells that changed since the last frame.
 */
typedef struct {
    int cols, rows;
    cell *front, *back;
    bool truecolor;
    bool full_redraw;
    int cursor_x, cursor_y;
    bool cursor_visible;
    /* Draw the cursor as a cell instead of showing the terminal's, for
       multiplexers that would otherwise show theirs wherever cells change. */
    bool cursor_drawn;
    bool cursor_dim; /* the drawn cursor, while the terminal isn't focused */
} screen;

void screen_init(screen *s, int cols, int rows, bool truecolor);
void screen_free(screen *s);
void screen_resize(screen *s, int cols, int rows);
void screen_invalidate(screen *s);

void screen_clear(screen *s);
void screen_put(screen *s, int x, int y, str grapheme, int width, style st);
/* Draw text on one row, clipped at `max_x` (exclusive). Returns the x after the text. */
int screen_text(screen *s, int x, int y, str text, style st, int max_x);
/* Where the cursor goes once the frame is drawn, if it shows. */
void screen_set_cursor(screen *s, int x, int y, bool visible);
/* Nothing drawn at this cell in the frame being built (out of bounds counts as not blank). */
bool screen_blank(const screen *s, int x, int y);

/* The text of cells [x0, x1] on row y of the frame being built, appended to `out`, with
   decoration as spaces (so columns stay put) and no trailing spaces. */
void screen_copy_text(const screen *s, int y, int x0, int x1, buf *out);
/* The run of non-space cells around (x, y), as [*x0, *x1]. False on a space or decoration. */
bool screen_word_at(const screen *s, int y, int x, int *x0, int *x1);
/* Give cells [x0, x1] of row y this background, up to the last one with text in it. */
void screen_highlight(screen *s, int y, int x0, int x1, uint32_t bg);

/* Append the escape sequences for this frame to `out` and swap buffers. */
void screen_flush(screen *s, buf *out);

#endif

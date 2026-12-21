#include "ui/screen.h"

#include "core/utf8.h"

#include <stdlib.h>
#include <string.h>

static const cell BLANK = {
    .ch = " ", .len = 1, .width = 1, .st = {COLOR_DEFAULT, COLOR_DEFAULT, 0}};

static void fill(cell *cells, size_t n, cell c) {
    for (size_t i = 0; i < n; i++)
        cells[i] = c;
}

void screen_init(screen *s, int cols, int rows, bool truecolor) {
    memset(s, 0, sizeof(*s));
    s->truecolor = truecolor;
    screen_resize(s, cols, rows);
}

void screen_free(screen *s) {
    free(s->front);
    free(s->back);
    s->front = s->back = NULL;
}

void screen_resize(screen *s, int cols, int rows) {
    cols = MAX(cols, 1);
    rows = MAX(rows, 1);
    size_t n = (size_t)cols * (size_t)rows;
    free(s->front);
    free(s->back);
    s->front = xmalloc(n * sizeof(cell));
    s->back = xmalloc(n * sizeof(cell));
    s->cols = cols;
    s->rows = rows;
    fill(s->front, n, BLANK);
    fill(s->back, n, BLANK);
    s->full_redraw = true;
}

void screen_invalidate(screen *s) {
    s->full_redraw = true;
}

void screen_clear(screen *s) {
    fill(s->back, (size_t)s->cols * (size_t)s->rows, BLANK);
    s->cursor_visible = false;
}

bool screen_blank(const screen *s, int x, int y) {
    if (x < 0 || y < 0 || x >= s->cols || y >= s->rows) return false;
    const cell *c = &s->back[(size_t)y * (size_t)s->cols + (size_t)x];
    return c->len == 1 && c->ch[0] == ' ' && c->width == 1 && c->st.bg == COLOR_DEFAULT;
}

static void blank_at(cell *c) {
    style st = c->st;
    *c = BLANK;
    c->st = st;
}

void screen_put(screen *s, int x, int y, str g, int width, style st) {
    if (x < 0 || y < 0 || x >= s->cols || y >= s->rows || width <= 0) return;
    if (width > 2) width = 2;
    if (width == 2 && x == s->cols - 1) {
        g = S(" ");
        width = 1;
    }
    if (g.n == 0 || g.n > sizeof(((cell *)0)->ch) || utf8_has_control(g)) {
        g = S("\xEF\xBF\xBD");
        width = 1;
    }

    cell *row = s->back + (size_t)y * (size_t)s->cols;
    /* Keep the invariant: a wide cell is always followed by its continuation. */
    if (row[x].width == 0 && x > 0) blank_at(&row[x - 1]);
    if (row[x].width == 2 && x + 1 < s->cols) blank_at(&row[x + 1]);
    if (width == 2) {
        if (row[x + 1].width == 2 && x + 2 < s->cols) blank_at(&row[x + 2]);
        row[x + 1] = (cell){.len = 0, .width = 0, .st = st};
    }
    cell *c = &row[x];
    memset(c->ch, 0, sizeof(c->ch));
    memcpy(c->ch, g.p, g.n);
    c->len = (uint8_t)g.n;
    c->width = (uint8_t)width;
    c->st = st;
}

int screen_text(screen *s, int x, int y, str text, style st, int max_x) {
    if (max_x > s->cols) max_x = s->cols;
    for (size_t i = 0; i < text.n && x < max_x;) {
        int w;
        size_t k = utf8_grapheme(text, i, &w);
        str g = str_sub(text, i, i + k);
        i += k;
        if (g.n == 1 && g.p[0] == '\t') {
            g = S(" ");
            w = 1;
        }
        if (w == 0) continue; /* controls and stray combining marks */
        if (x + w > max_x) break;
        screen_put(s, x, y, g, w, st);
        x += w;
    }
    return x;
}

void screen_set_cursor(screen *s, int x, int y, bool visible) {
    s->cursor_x = x;
    s->cursor_y = y;
    s->cursor_visible = visible;
}

static bool style_eq(style a, style b) { /* as the terminal sees them */
    return a.fg == b.fg && a.bg == b.bg && (a.attr & ~ATTR_NOCOPY) == (b.attr & ~ATTR_NOCOPY);
}

static const cell *cell_at(const screen *s, int x, int y) {
    return &s->back[(size_t)y * (size_t)s->cols + (size_t)x];
}

static bool is_text(const cell *c) {
    return c->width > 0 && !(c->st.attr & ATTR_NOCOPY) && !(c->len == 1 && c->ch[0] == ' ');
}

void screen_copy_text(const screen *s, int y, int x0, int x1, buf *out) {
    if (y < 0 || y >= s->rows) return;
    size_t start = out->len;
    for (int x = MAX(x0, 0); x <= MIN(x1, s->cols - 1); x++) {
        const cell *c = cell_at(s, x, y);
        if (c->width == 0) continue;
        if (c->st.attr & ATTR_NOCOPY)
            for (int k = 0; k < c->width; k++)
                buf_putc(out, ' ');
        else
            buf_append(out, c->ch, c->len);
    }
    while (out->len > start && out->data[out->len - 1] == ' ')
        out->len--;
    if (out->data) out->data[out->len] = '\0';
}

bool screen_word_at(const screen *s, int y, int x, int *x0, int *x1) {
    if (y < 0 || y >= s->rows || x < 0 || x >= s->cols) return false;
    while (x > 0 && cell_at(s, x, y)->width == 0)
        x--;
    if (!is_text(cell_at(s, x, y))) return false;
    int a = x, b = x;
    while (a > 0 && (cell_at(s, a - 1, y)->width == 0 || is_text(cell_at(s, a - 1, y))))
        a--;
    while (a < x && cell_at(s, a, y)->width == 0)
        a++;
    while (b + 1 < s->cols && (cell_at(s, b + 1, y)->width == 0 || is_text(cell_at(s, b + 1, y))))
        b++;
    *x0 = a;
    *x1 = b;
    return true;
}

void screen_highlight(screen *s, int y, int x0, int x1, uint32_t bg) {
    if (y < 0 || y >= s->rows) return;
    int last = -1;
    for (int x = 0; x < s->cols; x++)
        if (is_text(cell_at(s, x, y))) last = x;
    for (int x = MAX(x0, 0); x <= MIN(x1, last); x++) {
        cell *c = &s->back[(size_t)y * (size_t)s->cols + (size_t)x];
        if (!(c->st.attr & ATTR_NOCOPY)) c->st.bg = bg;
        if (c->width == 2 && x + 1 < s->cols) c[1].st.bg = c->st.bg;
    }
}

static bool cell_eq(const cell *a, const cell *b) {
    return a->len == b->len && a->width == b->width && style_eq(a->st, b->st) &&
           memcmp(a->ch, b->ch, a->len) == 0;
}

static int cube_level(uint32_t v) {
    return v < 48 ? 0 : v < 115 ? 1 : (int)(v - 35) / 40;
}

static int to_xterm256(uint32_t c) {
    static const int levels[6] = {0, 95, 135, 175, 215, 255};
    int r = (int)COLOR_R(c), g = (int)COLOR_G(c), b = (int)COLOR_B(c);
    int cr = cube_level((uint32_t)r), cg = cube_level((uint32_t)g), cb = cube_level((uint32_t)b);
    int dr = r - levels[cr], dg = g - levels[cg], db = b - levels[cb];
    int cube_dist = dr * dr + dg * dg + db * db;
    int avg = (r + g + b) / 3;
    int gi = avg < 8 ? 0 : avg > 238 ? 23 : (avg - 8) / 10;
    int gv = 8 + gi * 10;
    int gray_dist = (r - gv) * (r - gv) + (g - gv) * (g - gv) + (b - gv) * (b - gv);
    if (gray_dist < cube_dist) return 232 + gi;
    return 16 + 36 * cr + 6 * cg + cb;
}

static void sgr_sep(buf *out, bool *first) {
    if (!*first) buf_putc(out, ';');
    *first = false;
}

static void put_color(buf *out, bool *first, uint32_t c, bool fg, bool truecolor) {
    sgr_sep(out, first);
    if (c == COLOR_DEFAULT)
        buf_puts(out, fg ? "39" : "49");
    else if (truecolor)
        buf_printf(out, "%d;2;%u;%u;%u", fg ? 38 : 48, COLOR_R(c), COLOR_G(c), COLOR_B(c));
    else
        buf_printf(out, "%d;5;%d", fg ? 38 : 48, to_xterm256(c));
}

/* Emit the shortest SGR that turns `cur` into `want`. */
static void set_style(buf *out, style *cur, style want, bool truecolor) {
    if (style_eq(*cur, want)) return;
    static const struct {
        uint8_t bit;
        const char *code;
    } attrs[] = {{ATTR_BOLD, "1"},      {ATTR_DIM, "2"},     {ATTR_ITALIC, "3"},
                 {ATTR_UNDERLINE, "4"}, {ATTR_REVERSE, "7"}, {ATTR_STRIKE, "9"}};
    bool first = true;
    buf_puts(out, "\x1b[");
    if (cur->attr & ~want.attr) { /* attributes can only be dropped by a reset */
        sgr_sep(out, &first);
        buf_putc(out, '0');
        *cur = STYLE_DEFAULT;
    }
    for (size_t i = 0; i < ARRAY_LEN(attrs); i++) {
        if ((want.attr & attrs[i].bit) && !(cur->attr & attrs[i].bit)) {
            sgr_sep(out, &first);
            buf_puts(out, attrs[i].code);
        }
    }
    if (cur->fg != want.fg) put_color(out, &first, want.fg, true, truecolor);
    if (cur->bg != want.bg) put_color(out, &first, want.bg, false, truecolor);
    buf_putc(out, 'm');
    *cur = want;
}

/* Mark the cursor's cell in the frame: inverted, like a block cursor, or underlined. */
static void draw_cursor(screen *s) {
    int x = s->cursor_x, y = s->cursor_y;
    if (x < 0 || y < 0 || x >= s->cols || y >= s->rows) return;
    cell *c = &s->back[(size_t)y * (size_t)s->cols + (size_t)x];
    while (c->width == 0 && x > 0) /* the right half of a wide character */
        c--, x--;
    c->st.attr ^= s->cursor_dim ? ATTR_UNDERLINE : ATTR_REVERSE;
}

void screen_flush(screen *s, buf *out) {
    bool drawn = s->cursor_visible && s->cursor_drawn;
    if (drawn) draw_cursor(s);
    buf_puts(out, "\x1b[?2026h\x1b[?25l\x1b[0m"); /* synchronized update begins */
    if (s->full_redraw) buf_puts(out, "\x1b[2J");
    style cur = STYLE_DEFAULT;
    int cx = -1, cy = -1;
    for (int y = 0; y < s->rows; y++) {
        for (int x = 0; x < s->cols; x++) {
            size_t i = (size_t)y * (size_t)s->cols + (size_t)x;
            cell *b = &s->back[i];
            if (b->width == 0) continue;
            if (!s->full_redraw && cell_eq(b, &s->front[i])) continue;
            if (cx != x || cy != y) buf_printf(out, "\x1b[%d;%dH", y + 1, x + 1);
            set_style(out, &cur, b->st, s->truecolor);
            buf_append(out, b->ch, b->len);
            cx = x + b->width;
            cy = y;
        }
    }
    buf_puts(out, "\x1b[0m");
    if (s->cursor_visible && !drawn)
        buf_printf(out, "\x1b[%d;%dH\x1b[?25h", s->cursor_y + 1, s->cursor_x + 1);
    buf_puts(out, "\x1b[?2026l");
    cell *t = s->front;
    s->front = s->back;
    s->back = t;
    s->full_redraw = false;
}

#include "app/picker.h"

#include "core/utf8.h"
#include "ui/theme.h"

#include <stdlib.h>
#include <string.h>

void picker_init(picker *p, int max_rows) {
    memset(p, 0, sizeof(*p));
    p->max_rows = max_rows;
}

void picker_free(picker *p) {
    pick_vec_free(&p->items);
    memset(p, 0, sizeof(*p));
}

void picker_clear(picker *p) {
    p->items.n = 0;
    p->choice = p->top = 0;
    p->title[0] = '\0';
}

pick_item *picker_add(picker *p) {
    return pick_vec_add(&p->items);
}

void picker_move(picker *p, int delta) {
    if (!p->items.n) return;
    int n = (int)p->items.n;
    p->choice = ((p->choice + delta) % n + n) % n;
}

const pick_item *picker_selected(const picker *p) {
    return p->items.n ? &p->items.items[CLAMP(p->choice, 0, (int)p->items.n - 1)] : NULL;
}

static int visible(const picker *p) {
    return MIN((int)p->items.n, p->max_rows);
}

int picker_height(const picker *p) {
    if (!p->items.n) return 0;
    return visible(p) + (p->title[0] ? 1 : 0);
}

/* Text cut to end before max_x, with an ellipsis if it had to be. */
static int fitted(screen *s, int x, int y, str text, style st, int max_x) {
    if (x >= max_x) return x;
    if (x + utf8_width(text) <= max_x) return screen_text(s, x, y, text, st, max_x);
    int end = screen_text(s, x, y, text, st, max_x - 1);
    return screen_text(s, end, y, S("…"), st, max_x);
}

void picker_draw(picker *p, screen *s, int y, int x, int max_x) {
    if (!p->items.n) return;
    style dim = STYLE_FG(THEME_TERTIARY);
    if (p->title[0]) fitted(s, x, y++, str_from(p->title), dim, max_x);
    int rows = visible(p);
    if (p->choice < p->top) p->top = p->choice;
    if (p->choice >= p->top + rows) p->top = p->choice - rows + 1;

    /* the labels make a column, so the descriptions line up after them */
    int col = 0;
    for (size_t i = 0; i < p->items.n; i++) {
        int w = utf8_width(str_from(p->items.items[i].label));
        if (p->items.items[i].hint[0]) w += 1 + utf8_width(str_from(p->items.items[i].hint));
        col = MAX(col, w);
    }
    col = MIN(col, (max_x - x) / 2);

    for (int r = 0; r < rows; r++) {
        const pick_item *it = &p->items.items[p->top + r];
        bool on = p->top + r == p->choice;
        int yy = y + r;
        if (on) screen_put(s, x, yy, S("›"), 1, (style){THEME_ACCENT, COLOR_DEFAULT, ATTR_BOLD});
        int right_x = max_x;
        if (it->right[0]) {
            str rt = str_from(it->right);
            right_x = max_x - utf8_width(rt);
            screen_text(s, right_x, yy, rt, dim, max_x);
            right_x -= 2;
        }
        int lx = x + 2;
        style label =
            on ? (style){THEME_TEXT, COLOR_DEFAULT, ATTR_BOLD} : STYLE_FG(THEME_SECONDARY);
        int end = fitted(s, lx, yy, str_from(it->label), label, right_x);
        if (it->hint[0]) end = fitted(s, end + 1, yy, str_from(it->hint), dim, right_x);
        if (it->about[0]) fitted(s, MAX(end, lx + col) + 3, yy, str_from(it->about), dim, right_x);
    }
    /* say when there's more than shows */
    if (p->top > 0) screen_put(s, max_x - 1, y, S("↑"), 1, dim);
    if (p->top + rows < (int)p->items.n) screen_put(s, max_x - 1, y + rows - 1, S("↓"), 1, dim);
}

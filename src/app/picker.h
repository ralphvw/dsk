#ifndef DSK_APP_PICKER_H
#define DSK_APP_PICKER_H

#include "core/vec.h"
#include "ui/screen.h"

/*
 * A short list to choose from, drawn just above the input: slash commands as
 * they're typed, earlier conversations, models.
 */
typedef struct {
    char label[128];
    char hint[32];  /* dim, right after the label: "[focus]" */
    char about[96]; /* in a column after the labels */
    char right[48]; /* against the right edge: "2h ago" */
    char key[64];   /* what choosing it means to the caller */
} pick_item;

VEC_DECLARE(pick_vec, pick_item);

typedef struct {
    pick_vec items;
    int choice;
    int top; /* first item shown, when there are more than fit */
    char title[64];
    int max_rows;
} picker;

void picker_init(picker *p, int max_rows);
void picker_free(picker *p);
void picker_clear(picker *p);
pick_item *picker_add(picker *p);
void picker_move(picker *p, int delta);
const pick_item *picker_selected(const picker *p);
/* Rows it needs: its title and as many items as fit. */
int picker_height(const picker *p);
/* Draw it in rows [y, y + picker_height) between x and max_x. */
void picker_draw(picker *p, screen *s, int y, int x, int max_x);

#endif

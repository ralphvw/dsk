/* Print whale frames as plain text, for tuning the art without a TUI. */
#include "ui/whale.h"

#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    int cols = argc > 1 ? atoi(argv[1]) : 44;
    int rows = argc > 2 ? atoi(argv[2]) : 12;
    double t = argc > 3 ? atof(argv[3]) : 0.0;
    double alpha = argc > 4 ? atof(argv[4]) : 1.0;
    screen s;
    screen_init(&s, cols, rows, true);
    screen_clear(&s);
    whale_draw(&s, 0, 0, cols, rows, t, alpha);
    for (int y = 0; y < rows; y++) {
        for (int x = 0; x < cols; x++) {
            const cell *c = &s.back[(size_t)y * (size_t)cols + (size_t)x];
            if (c->width) fwrite(c->ch, 1, c->len, stdout);
        }
        putchar('\n');
    }
    screen_free(&s);
    return 0;
}

/* Render markdown from stdin at a given width, with colors, for tuning the renderer. */
#include "render/markdown.h"

#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    int width = argc > 1 ? atoi(argv[1]) : 80;
    bool plain = argc > 2;
    buf in = {0};
    char chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), stdin)) > 0)
        buf_append(&in, chunk, n);
    rdoc doc = {0};
    md_render(buf_str(&in), width, &doc);
    screen s;
    buf out = {0};
    for (size_t i = 0; i < doc.lines.n; i++) {
        if (plain) {
            rdoc_line_text(&doc, i, &out);
            printf("%s\n", out.data ? out.data : "");
            continue;
        }
        screen_init(&s, width + 4, 1, true);
        screen_clear(&s);
        rdoc_draw_line(&doc, i, &s, 0, 0, width + 4);
        buf_clear(&out);
        screen_flush(&s, &out);
        /* strip cursor positioning so lines print in sequence */
        printf("\r%s\x1b[0m\n", out.data);
        screen_free(&s);
    }
    rdoc_free(&doc);
    buf_free(&in);
    buf_free(&out);
    return 0;
}

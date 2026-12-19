/* libFuzzer target: any text, at any width, must render without crashing or overflowing. */
#include "render/markdown.h"

#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (!size) return 0;
    int width = 10 + data[0] % 120;
    rdoc doc = {0};
    md_render(str_make((const char *)data + 1, size - 1), width, &doc);
    for (size_t i = 0; i < doc.lines.n; i++)
        if (rdoc_line_width(&doc, i) > width) abort();
    rdoc_free(&doc);
    return 0;
}

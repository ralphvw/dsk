#ifndef DSK_RENDER_RICH_H
#define DSK_RENDER_RICH_H

#include "core/vec.h"
#include "ui/screen.h"

/*
 * Laid-out rich text: lines made of styled spans. Renderers (markdown, diffs,
 * tool output) produce an rdoc once per width; drawing it is then cheap.
 */
typedef struct {
    uint32_t off, len; /* bytes in rdoc.text */
    style st;
} rspan;

typedef struct {
    uint32_t first, count; /* range in rdoc.spans */
} rline;

VEC_DECLARE(rspan_vec, rspan);
VEC_DECLARE(rline_vec, rline);

typedef struct {
    buf text;
    rspan_vec spans;
    rline_vec lines;
} rdoc;

void rdoc_free(rdoc *d);
void rdoc_clear(rdoc *d);
/* Start a new, empty line. */
void rdoc_newline(rdoc *d);
/* Append text to the current line (starting one if needed). Must not contain '\n'. */
void rdoc_add(rdoc *d, str text, style st);

str rdoc_span_text(const rdoc *d, const rspan *s);
int rdoc_line_width(const rdoc *d, size_t line);
/* Plain text of a line, for tests and copying. */
void rdoc_line_text(const rdoc *d, size_t line, buf *out);
/* Draw a line at (x, y), clipped at max_x. Returns the x after it. */
int rdoc_draw_line(const rdoc *d, size_t line, screen *s, int x, int y, int max_x);

#endif

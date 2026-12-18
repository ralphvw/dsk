#ifndef DSK_RENDER_MARKDOWN_H
#define DSK_RENDER_MARKDOWN_H

#include "render/rich.h"

/*
 * Lay out GitHub-flavored markdown at `width` columns: headings, emphasis,
 * lists and task lists, quotes and callouts, tables, rules, highlighted code
 * and TeX math. Robust to partial input, so it can re-render a reply as it
 * streams in. Replaces the contents of `out`.
 */
void md_render(str markdown, int width, rdoc *out);

#endif

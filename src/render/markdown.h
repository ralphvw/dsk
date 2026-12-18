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

/* One code block, highlighted and folded like a fenced block, without the language line.
   "output" shows a command's output; "diff" a patch. */
void md_render_code(str code, str lang, int width, rdoc *out);

#endif

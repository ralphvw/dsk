#ifndef DSK_RENDER_MATH_H
#define DSK_RENDER_MATH_H

#include "core/buf.h"

/*
 * Approximate TeX math with Unicode: \alpha → α, x^2 → x², \frac{a}{b} → a/b,
 * \mathbb{R} → ℝ. Unknown commands pass through, so nothing is ever lost.
 */
void math_to_unicode(str tex, buf *out);

/*
 * Rewrite \( … \) and \[ … \] as $ … $ and $$ … $$ so the markdown parser sees
 * them, leaving code spans and fenced code untouched.
 */
void math_normalize_delimiters(str markdown, buf *out);

#endif

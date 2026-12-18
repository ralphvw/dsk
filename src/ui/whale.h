#ifndef FATHOM_UI_WHALE_H
#define FATHOM_UI_WHALE_H

#include "ui/screen.h"

/*
 * A procedural whale drawn in braille dots: it rides a swell, flexes its
 * flukes and spouts now and then. `t` is seconds since start; `alpha` (0..1)
 * dissolves it in and out with an ordered dither.
 */
void whale_draw(screen *s, int x, int y, int cols, int rows, double t, double alpha);

#endif

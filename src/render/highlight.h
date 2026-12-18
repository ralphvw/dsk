#ifndef DSK_RENDER_HIGHLIGHT_H
#define DSK_RENDER_HIGHLIGHT_H

#include "core/str.h"

typedef enum {
    HL_PLAIN,
    HL_KEYWORD,
    HL_TYPE,
    HL_STRING,
    HL_NUMBER,
    HL_COMMENT,
    HL_PREPROC,
    HL_ADDED,   /* diff */
    HL_REMOVED, /* diff */
    HL_META,    /* diff hunk headers */
    HL_COUNT
} hl_kind;

typedef struct {
    uint32_t off, len;
    hl_kind kind;
} hl_run;

/*
 * Split `code` into runs covering every byte, using a small lexer chosen by
 * `lang` (a fence info word such as "c", "py" or "diff"). Unknown languages
 * come back as a single plain run. Caller frees *runs.
 */
size_t highlight(str lang, str code, hl_run **runs);

/* Whether `lang` names a language we know how to color. */
bool highlight_known(str lang);

#endif

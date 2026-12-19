#ifndef DSK_APP_TRANSCRIPT_H
#define DSK_APP_TRANSCRIPT_H

#include "core/arena.h"
#include "render/rich.h"
#include "tools/tool.h"
#include "ui/screen.h"

/*
 * The conversation as shown: prompts, answers, tool calls with their previews
 * and results, notes and errors. Laid out afresh each frame (markdown is
 * cached per entry), scrolled from the bottom.
 */

#define UI_MARGIN 2

typedef enum {
    ENTRY_USER,
    ENTRY_ASSISTANT,
    ENTRY_TOOL,
    ENTRY_NOTE,    /* a line from dsk itself */
    ENTRY_INFO,    /* dsk's own markdown, like /help */
    ENTRY_COMPACT, /* the conversation being summarized, then how it went */
    ENTRY_ERROR,
} entry_kind;

typedef enum {
    TOOL_PLANNED, /* waiting its turn */
    TOOL_ASKING,  /* the permission prompt is up */
    TOOL_RUNNING,
    TOOL_DONE,
    TOOL_FAILED,
    TOOL_DECLINED, /* said no to, cancelled, or not allowed */
} tool_state;

typedef struct {
    entry_kind kind;
    buf text; /* the words; for a tool, its one-line result summary */
    buf reasoning;
    uint64_t born;
    uint64_t think_start, think_end;
    bool live;
    bool interrupted;
    char status[80]; /* transient state such as a pending retry */

    /* markdown for an answer, or a highlighted block for a tool: laid out once per width */
    rdoc md;
    size_t md_len;
    int md_width;

    /* tools */
    tool_state tstate;
    char verb[16];
    buf subject;
    tool_show show; /* what `detail` holds: a preview while asking, then the result */
    char lang[16];
    buf detail;
    size_t detail_more; /* lines left out of `detail` */
    uint64_t tool_start, tool_end;
} entry;

/* The permission prompt under the tool entry that asked. */
typedef struct {
    bool active;
    size_t entry;
    int choice;
    int count;
    char question[64];
    char options[3][128];
} ask_prompt;

typedef enum { LINE_TEXT, LINE_RICH, LINE_SHIMMER, LINE_TOOL, LINE_CHOICE } line_kind;

/* A laid-out row, rebuilt every frame. */
typedef struct {
    line_kind kind;
    str text;
    style st;
    int x;
    bool cursor; /* the streaming caret goes after the text */
    uint64_t since;
    str word; /* LINE_SHIMMER: what's happening */
    str mark; /* drawn in the left margin, like the › before a prompt */
    style mark_st;
    const rdoc *doc; /* LINE_RICH: which line of which document */
    uint32_t line;
    const entry *e; /* LINE_TOOL */
    int choice;     /* LINE_CHOICE */
} row;

VEC_DECLARE(entry_vec, entry);
VEC_DECLARE(row_vec, row);

/* Text selected with the mouse, by laid-out row and screen column. */
typedef enum { SEL_CHAR, SEL_WORD, SEL_LINE } sel_unit;

typedef struct {
    bool on;
    sel_unit unit; /* what a double or triple click grows it to */
    int anchor_row, anchor_col, head_row, head_col;
    int width;   /* the layout it was made in: a new one drops it */
    bool copy;   /* wanted as text at the next draw */
    bool copied; /* `text` holds it */
    buf text;
} selection;

typedef struct {
    entry_vec entries;
    row_vec rows;
    int scroll; /* rows up from the bottom */
    int total;  /* rows at the last draw: while scrolled up, new ones don't move the view */
    int page;   /* visible height, for paging */
    ask_prompt ask;
    bool motion; /* animate the working dot */
    arena frame;
    selection sel;
    int first, height; /* the top row shown, and how many, at the last draw */
    int width;
    screen scratch; /* one row drawn on its own, to read its text */
} transcript;

void transcript_init(transcript *t);
void transcript_free(transcript *t);

/* Add an entry at the bottom. A view scrolled up stays where it is. */
entry *transcript_add(transcript *t, entry_kind kind, str text, uint64_t now);
void transcript_drop_last(transcript *t);
void transcript_clear(transcript *t);

/* Show code, a diff or output under a tool entry, cut to a sensible length. */
void entry_set_detail(entry *e, tool_show show, str text, const char *lang);

/* Draw rows [0, height) of the screen. Returns the first row it used (height if none). */
int transcript_draw(transcript *t, screen *s, int height, uint64_t now);
/* Select from the cell at (x, y), in rows drawn by the last transcript_draw. */
void transcript_select(transcript *t, int x, int y, sel_unit unit);
/* Move the selection's loose end to (x, y). */
void transcript_select_to(transcript *t, int x, int y);
void transcript_select_clear(transcript *t);
/* Something is selected: more than an empty click. */
bool transcript_selecting(const transcript *t);
/* Ask for the selection as text. transcript_copied() has it after the next draw. */
void transcript_select_copy(transcript *t);
/* The text asked for, once; valid until the next transcript_select_copy(). */
bool transcript_copied(transcript *t, str *text);

/* Something in it is fading in and wants smooth frames. */
bool transcript_fading(const transcript *t, uint64_t now);

#endif

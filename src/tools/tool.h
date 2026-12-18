#ifndef DSK_TOOLS_TOOL_H
#define DSK_TOOLS_TOOL_H

#include "core/buf.h"
#include "loop/loop.h"

/*
 * The model's tools: read, write and edit files, find files and text, and run
 * commands. A call is first prepared, which checks its arguments and works out
 * what it would do (and whether to ask first), then run. Knows nothing of the
 * UI or the agent: the plan and result carry everything either needs to show.
 */

typedef enum {
    TOOL_SHOW_NONE,
    TOOL_SHOW_DIFF,   /* unified diff hunks */
    TOOL_SHOW_CODE,   /* source text, in `lang` */
    TOOL_SHOW_OUTPUT, /* what a command printed */
} tool_show;

typedef struct {
    char verb[16]; /* "Read", "Edit", "Run": what a person would call it */
    buf subject;   /* the path, pattern or command */
    bool ask;      /* needs the user's go-ahead */
    /* Calls with the same non-empty key may share a "don't ask again" grant. */
    buf allow_key;
    buf allow_label; /* finishes "don't ask again for ...", e.g. "edits" */
    tool_show show;  /* the preview for the permission prompt */
    buf preview;
    char lang[16];
} tool_plan;

typedef struct {
    bool is_error;
    buf output;     /* for the model */
    buf summary;    /* a few words for people: "120 lines", "exit 1 · 0.4s" */
    tool_show show; /* what to show under the call once it's done */
    buf detail;
    char lang[16];
} tool_result;

typedef struct {
    const char *cwd; /* the project: relative paths resolve here; writes outside ask */
    loop *loop;
} tool_env;

typedef struct tool_job tool_job;
typedef void (*tool_done_fn)(tool_job *job, void *ud);

/* A tool as a model sees it. */
typedef struct {
    const char *name;
    const char *description;
    const char *schema; /* JSON Schema of the arguments */
} tool_spec;

const tool_spec *tool_specs(size_t *n);

/* The header a call is shown under ("Edit", "src/main.c"), from its arguments alone:
   for showing a past conversation, without touching the files. */
void tool_describe(str name, str args, char verb[16], buf *subject);

/*
 * Parse one call and plan it. Never NULL: an unknown tool, bad arguments or
 * an impossible edit come back as a job that has already finished with an
 * error, so the model can be told why.
 */
tool_job *tool_prepare(const tool_env *env, str name, str args_json);
const tool_plan *tool_plan_of(const tool_job *job);
bool tool_finished(const tool_job *job);

/* Run it. `done` is called once, later, on the loop; never from inside this call. */
void tool_run(tool_job *job, tool_done_fn done, void *ud);
/* Stop: finishes with a cancelled result and kills a running command. `done` is not called. */
void tool_cancel(tool_job *job);
/* Finish without running, because someone said no: `why` goes to the model. */
void tool_refuse(tool_job *job, const char *why, const char *summary);
const tool_result *tool_result_of(const tool_job *job);
void tool_free(tool_job *job);

#endif

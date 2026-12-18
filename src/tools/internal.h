#ifndef DSK_TOOLS_INTERNAL_H
#define DSK_TOOLS_INTERNAL_H

/* Shared between the tool implementations; not part of the public interface. */

#include "tools/tool.h"
#include "yyjson.h"

typedef struct {
    const char *name;
    const char *description;
    const char *schema; /* JSON Schema of the arguments */
    /* Fill job->plan; or finish with an error and return false. */
    bool (*prepare)(tool_job *job);
    /* Do the work. Synchronous tools fill job->result and return; asynchronous
       ones start and call tool_finish() later. */
    void (*run)(tool_job *job);
    void (*cancel)(tool_job *job); /* asynchronous tools: stop the work */
    void (*free_state)(void *state);
} tool_def;

struct tool_job {
    const tool_def *def;
    tool_env env;
    yyjson_doc *args;
    tool_plan plan;
    tool_result result;
    bool finished;
    bool running;
    tool_done_fn done;
    void *ud;
    loop_timer_id timer;
    void *state;
};

extern const tool_def TOOL_READ_FILE, TOOL_WRITE_FILE, TOOL_EDIT_FILE, TOOL_GLOB, TOOL_GREP,
    TOOL_BASH;

/* Arguments. Strings are NULL when missing or not strings. */
const char *arg_str(const tool_job *job, const char *key);
size_t arg_len(const tool_job *job, const char *key);
long arg_int(const tool_job *job, const char *key, long fallback);
bool arg_bool(const tool_job *job, const char *key);

/* Set the error result for a job that can't go ahead; returns false for prepare(). */
bool tool_fail(tool_job *job, const char *fmt, ...) DSK_PRINTF(2, 3);
/* An asynchronous tool is done: call back. */
void tool_finish(tool_job *job);

/*
 * Resolve a path argument against the project. `abs` gets an absolute,
 * normalized path; `shown` how to show it (relative inside the project, ~ for
 * home). Returns whether it lies inside the project.
 */
bool tool_path(const tool_env *env, const char *raw, buf *abs, buf *shown);

/* Read a whole file. False with errno set on failure. */
bool read_file_all(const char *path, buf *out);
/* Write atomically (temp file, then rename), keeping the old file's mode. */
bool write_file_atomic(const char *path, str content, buf *err);

/* Shell-style match of a relative path; see the glob tool's description. */
bool glob_match(const char *pattern, const char *path);
/* Perl-style \d \w \s (and negations) as POSIX bracket classes. */
void regex_translate(const char *in, buf *out);

/* The fence language for a path, from its extension ("c", "py"...), or "". */
void lang_for_path(const char *path, char out[16]);

#endif

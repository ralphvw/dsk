#ifndef DSK_SESSION_SESSION_H
#define DSK_SESSION_SESSION_H

#include "llm/llm.h"

#include <time.h>

/*
 * Saved conversations. Each is a JSON Lines file, appended to as the
 * conversation goes, under $DSK_HOME/sessions/<project>/ (DSK_HOME defaults to
 * $XDG_DATA_HOME/dsk, else ~/.local/share/dsk). One line per record:
 *
 *   {"type":"session","version":1,"id":...,"cwd":...,"model":...,"time":...}
 *   {"type":"message","role":"user","content":...,"time":...}
 *   {"type":"compact","summary":...,"time":...}
 *
 * Unknown record types and torn lines are skipped, so old dsk can read new
 * files and a crash costs at most the line being written.
 */

typedef struct session session;

typedef struct {
    char id[40];
    char title[120]; /* the first thing the user said, on one line */
    time_t updated;
} session_info;

/* What a saved conversation holds. */
typedef struct {
    llm_message *messages; /* all of it, for showing */
    size_t n;
    size_t context_from; /* where the model's context starts: after the last compaction */
    char *summary;       /* the summary standing in for messages[0, context_from), or NULL */
    char model[64];      /* the model it was last using */
} session_data;

void session_data_free(session_data *d);

/* Where this project's sessions are kept. False if there's no home folder to put them in. */
bool session_dir(const char *cwd, buf *out);

/* A new conversation. Nothing is written until it has something to keep. */
session *session_new(const char *cwd, const char *model);
/* Carry on a saved one: `id` is a whole id or an unambiguous start of one. On success
   `data` holds what it has said so far. On failure, `err` says why. */
session *session_open(const char *cwd, const char *id, session_data *data, buf *err);
void session_close(session *s);

const char *session_id(const session *s);
/* Why saving stopped working, or NULL while it works. */
const char *session_error(const session *s);

/* Save whatever is new in the conversation: `history` is the agent's, system prompt first.
   Call at points where it's consistent (a reply finished, a tool answered, a turn ended). */
void session_follow(session *s, const llm_message *history, size_t n);
/* The first `n` messages of the history are already in the file (after a restore). */
void session_mark_saved(session *s, size_t n);
/* The conversation was compacted: it's now `n` messages, standing on `summary`. */
void session_compacted(session *s, const char *summary, size_t n);
/* Later records say which model was in use. */
void session_model(session *s, const char *model);

/* Read a session file's text (exposed for the fuzzer). */
void session_parse(str text, session_data *data);

/* This project's sessions, newest first. Free with free(). */
size_t session_list(const char *cwd, session_info **out);

/* "just now", "5m ago", "yesterday", "12 Mar"... */
void session_age(time_t then, time_t now, char *out, size_t size);

#endif

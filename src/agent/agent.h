#ifndef DSK_AGENT_AGENT_H
#define DSK_AGENT_AGENT_H

#include "llm/llm.h"
#include "tools/tool.h"

/*
 * The agent loop. A turn starts with the user's words and runs until the
 * model answers without asking for tools: each reply that asks for tools has
 * them planned, approved (by policy, a standing grant or the user), run, and
 * their results sent back. Owns the conversation. Reports progress as events
 * and knows nothing of how they're shown.
 */
typedef struct agent agent;

typedef enum {
    AG_STEP,      /* a model reply begins */
    AG_REASONING, /* text: chain of thought */
    AG_CONTENT,   /* text: the answer */
    AG_RETRY,     /* attempt, max_attempts, delay_ms: reconnecting */
    AG_STEP_DONE, /* usage, finish_reason: the reply is complete */
    AG_TOOL,      /* job: a call was planned (or failed to plan) */
    AG_ASK,       /* job: waiting for agent_answer() */
    AG_TOOL_RUN,  /* job: approved and running */
    AG_TOOL_DONE, /* job: finished; its result is ready */
    AG_COMPACT,   /* automatic: summarizing the conversation to make room has begun */
    AG_COMPACTED, /* text: the summary, usage: what it cost; the history is now just that */
    AG_QUEUED,    /* text: a queued user message has been added to the history */
    AG_ERROR,     /* text, status, error: the request failed */
    AG_DONE,      /* reason: the turn is over */
} ag_event_kind;

typedef enum {
    AG_END_ANSWERED,  /* the model answered */
    AG_END_DECLINED,  /* the user said no to a tool: waiting for their direction */
    AG_END_CANCELLED, /* the user stopped it */
    AG_END_FAILED,    /* the request failed */
    AG_END_LIMIT,     /* too many tool rounds in one turn */
    AG_END_COMPACTED, /* agent_compact() finished */
} ag_end;

typedef struct {
    ag_event_kind kind;
    str text;
    int status;
    llm_error error;
    bool automatic;
    int attempt, max_attempts;
    uint64_t delay_ms;
    const llm_usage *usage;
    const char *finish_reason;
    long tokens_before;  /* AG_COMPACTED: the context it replaced */
    const tool_job *job; /* valid until the event after its AG_TOOL_DONE */
    ag_end reason;
} ag_event;

typedef void (*ag_event_fn)(const ag_event *ev, void *ud);

typedef enum {
    AG_ASK_USER,   /* raise AG_ASK and wait (interactive) */
    AG_AUTO_ALLOW, /* run everything (--yes) */
    AG_AUTO_DENY,  /* refuse, tell the model, and carry on (non-interactive) */
} ag_policy;

typedef enum {
    AG_ALLOW,         /* once */
    AG_ALLOW_SESSION, /* and don't ask again for calls with the same allow key */
    AG_DENY,          /* refuse and end the turn */
} ag_answer;

typedef struct {
    loop *loop;
    llm_client *client;
    llm_params params;   /* tools are added by the agent */
    long context_window; /* the model's, in tokens; 0 if unknown: no automatic compaction */
    const char *cwd;
    ag_policy policy;
    const char *system_prompt; /* NULL for the built-in one */
    int max_steps;             /* model replies per turn; 0 for the default */
    /* Tools the model may see and call; NULL means all of them. */
    const char *const *allowed_tools;
    size_t nallowed_tools;
} agent_config;

agent *agent_new(const agent_config *cfg, ag_event_fn fn, void *ud);
void agent_free(agent *a);

/* Start a turn. Ignored while one is running. Compacts first if the context is nearly full. */
void agent_send(agent *a, str text);
/* Queue a user message to be added at the next model step (between tools, or as
   the next turn after the current answer). Useful for steering while busy. */
bool agent_queue(agent *a, str text);
size_t agent_queued(const agent *a);
/* Summarize the conversation and carry on from the summary alone, to free up context.
   `focus` (may be empty) says what the summary should keep. Ends with AG_END_COMPACTED. */
void agent_compact(agent *a, str focus);
/* Answer the pending AG_ASK. */
void agent_answer(agent *a, ag_answer answer);
/* Stop the turn: the stream, the prompt or the running command. */
void agent_cancel(agent *a);

/* The conversation so far, the system prompt first. Only appended to, except by
   agent_compact (which leaves just the system prompt), restore and reset. */
const llm_message *agent_history(const agent *a, size_t *n);
/* The summary standing in for the conversation before the last compaction, or NULL. */
const char *agent_summary(const agent *a);
/* About how many tokens the next request will send. */
long agent_context(const agent *a);

/* While idle: carry on an earlier conversation (system messages in it are ignored;
   calls left unanswered are marked as never run). */
void agent_restore(agent *a, const llm_message *msgs, size_t n, const char *summary);
/* While idle: forget the conversation and any "don't ask again" grants. */
void agent_reset(agent *a);
/* While idle: talk to another model from now on. */
void agent_use(agent *a, llm_client *client, const char *model, long context_window);

/* While idle: add a message to the history without starting a turn (for out-of-band
   results such as a background review). Returns false if the agent is busy. */
bool agent_add_message(agent *a, llm_role role, str text);

/* A message the agent wrote itself (a nudge to carry on after compacting), not the user. */
bool agent_internal_message(const llm_message *m);

/* Whether tool calls that need a go-ahead ask, run or are refused, from the next call on. */
void agent_set_policy(agent *a, ag_policy policy);

bool agent_busy(const agent *a);
bool agent_asking(const agent *a);
/* Has the user granted this allow key for the session? */
bool agent_granted(const agent *a, str allow_key);

/* The system prompt for a project folder. */
void agent_default_prompt(const char *cwd, buf *out);

#endif

#ifndef DSK_AGENT_AGENT_H
#define DSK_AGENT_AGENT_H

#include "api/client.h"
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
    AG_ERROR,     /* text, status: the request failed */
    AG_DONE,      /* reason: the turn is over */
} ag_event_kind;

typedef enum {
    AG_END_ANSWERED,  /* the model answered */
    AG_END_DECLINED,  /* the user said no to a tool: waiting for their direction */
    AG_END_CANCELLED, /* the user stopped it */
    AG_END_FAILED,    /* the request failed */
    AG_END_LIMIT,     /* too many tool rounds in one turn */
} ag_end;

typedef struct {
    ag_event_kind kind;
    str text;
    int status;
    int attempt, max_attempts;
    uint64_t delay_ms;
    const ds_usage *usage;
    const char *finish_reason;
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
    ds_client *client;
    ds_params params; /* tools are added by the agent */
    const char *cwd;
    ag_policy policy;
    const char *system_prompt; /* NULL for the built-in one */
    int max_steps;             /* model replies per turn; 0 for the default */
} agent_config;

agent *agent_new(const agent_config *cfg, ag_event_fn fn, void *ud);
void agent_free(agent *a);

/* Start a turn. Ignored while one is running. */
void agent_send(agent *a, str text);
/* Answer the pending AG_ASK. */
void agent_answer(agent *a, ag_answer answer);
/* Stop the turn: the stream, the prompt or the running command. */
void agent_cancel(agent *a);

bool agent_busy(const agent *a);
bool agent_asking(const agent *a);
/* Has the user granted this allow key for the session? */
bool agent_granted(const agent *a, str allow_key);

/* The system prompt for a project folder. */
void agent_default_prompt(const char *cwd, buf *out);

#endif

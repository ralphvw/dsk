#include "agent/agent.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_MAX_STEPS 60

typedef enum {
    ST_IDLE,
    ST_STREAMING, /* a model reply is coming in */
    ST_BETWEEN,   /* a continuation is scheduled on the loop */
    ST_ASKING,    /* waiting for agent_answer() */
    ST_RUNNING,   /* a tool is working */
} state;

struct agent {
    agent_config cfg;
    char *cwd;
    char *system_prompt;
    ag_event_fn fn;
    void *ud;
    tool_env env;

    ds_message *msgs;
    size_t nmsgs, capmsgs;
    state st;
    ds_stream *stream;
    loop_timer_id kick;
    int steps;    /* model replies in this turn */
    buf partial;  /* the answer so far in this reply, kept if it's interrupted */
    size_t asker; /* the assistant message whose tool calls are being worked through */
    size_t call;  /* which of them */
    tool_job *job;

    char **grants;
    size_t ngrants, capgrants;
};

static void emit(agent *a, ag_event ev) {
    a->fn(&ev, a->ud);
}

static void push(agent *a, ds_message m) {
    ARRAY_GROW(a->msgs, a->capmsgs, a->nmsgs + 1);
    a->msgs[a->nmsgs++] = m;
}

static void end_turn(agent *a, ag_end reason) {
    a->st = ST_IDLE;
    a->job = NULL;
    emit(a, (ag_event){.kind = AG_DONE, .reason = reason});
}

/* ---- tool results ------------------------------------------------------------- */

static const ds_tool_call *current_call(const agent *a) {
    return &a->msgs[a->asker].tool_calls[a->call];
}

static size_t ncalls(const agent *a) {
    return a->msgs[a->asker].ntool_calls;
}

static void push_result(agent *a, const ds_tool_call *tc, str content) {
    ds_message m = ds_message_text(DS_TOOL, content.n ? content : S("(no output)"));
    m.tool_call_id = xstrndup(tc->id ? tc->id : "", tc->id ? strlen(tc->id) : 0);
    push(a, m);
}

/* Record the finished job's result for the model, tell the listener, let it go. */
static void settle_job(agent *a) {
    tool_job *job = a->job;
    push_result(a, current_call(a), buf_str(&tool_result_of(job)->output));
    emit(a, (ag_event){.kind = AG_TOOL_DONE, .job = job});
    tool_free(job);
    a->job = NULL;
    a->call++;
}

/* The API wants an answer to every call, even ones that never ran. */
static void skip_remaining(agent *a, const char *why) {
    for (; a->call < ncalls(a); a->call++)
        push_result(a, current_call(a), str_from(why));
}

/* ---- the loop ----------------------------------------------------------------- */

static void step(agent *a);
static void advance(agent *a);

static void on_kick(loop *l, void *ud) {
    UNUSED(l);
    agent *a = ud;
    a->kick = 0;
    advance(a);
}

static void schedule(agent *a) {
    a->st = ST_BETWEEN;
    if (!a->kick) a->kick = loop_timer(a->cfg.loop, 0, 0, on_kick, a);
}

static void on_tool_done(tool_job *job, void *ud) {
    UNUSED(job);
    schedule(ud); /* settle outside the tool's own callback */
}

static void run_job(agent *a) {
    a->st = ST_RUNNING;
    emit(a, (ag_event){.kind = AG_TOOL_RUN, .job = a->job});
    tool_run(a->job, on_tool_done, a);
}

/* Work through the tool calls of the last reply; when they're all answered, ask the model again. */
static void advance(agent *a) {
    if (a->job) {
        if (!tool_finished(a->job)) return;
        settle_job(a);
    }
    while (a->call < ncalls(a)) {
        const ds_tool_call *tc = current_call(a);
        a->job = tool_prepare(&a->env, str_from(tc->name), str_from(tc->arguments));
        emit(a, (ag_event){.kind = AG_TOOL, .job = a->job});
        if (tool_finished(a->job)) { /* couldn't even plan it: tell the model why */
            settle_job(a);
            continue;
        }
        const tool_plan *plan = tool_plan_of(a->job);
        bool granted = plan->allow_key.len && agent_granted(a, buf_str(&plan->allow_key));
        if (plan->ask && !granted && a->cfg.policy != AG_AUTO_ALLOW) {
            if (a->cfg.policy == AG_AUTO_DENY) {
                tool_refuse(a->job,
                            "Not allowed: this run can't ask the user for permission. Tell the "
                            "user what you would have done instead.",
                            "not allowed without --yes");
                settle_job(a);
                continue;
            }
            a->st = ST_ASKING;
            emit(a, (ag_event){.kind = AG_ASK, .job = a->job});
            return;
        }
        run_job(a);
        return;
    }
    step(a);
}

static void on_ds_event(const ds_event *ev, void *ud) {
    agent *a = ud;
    switch (ev->kind) {
    case DS_EV_REASONING: emit(a, (ag_event){.kind = AG_REASONING, .text = ev->text}); break;
    case DS_EV_CONTENT:
        buf_append_str(&a->partial, ev->text);
        emit(a, (ag_event){.kind = AG_CONTENT, .text = ev->text});
        break;
    case DS_EV_RETRY:
        emit(a, (ag_event){.kind = AG_RETRY,
                           .attempt = ev->attempt,
                           .max_attempts = ev->max_attempts,
                           .delay_ms = ev->delay_ms});
        break;
    case DS_EV_TOOL_CALL:
    case DS_EV_USAGE: break;
    case DS_EV_DONE:
        a->stream = NULL;
        push(a, ds_message_clone(ev->message));
        emit(a, (ag_event){
                    .kind = AG_STEP_DONE, .usage = ev->usage, .finish_reason = ev->finish_reason});
        if (ev->message->ntool_calls) {
            a->asker = a->nmsgs - 1;
            a->call = 0;
            schedule(a);
        } else {
            end_turn(a, AG_END_ANSWERED);
        }
        break;
    case DS_EV_ERROR:
        a->stream = NULL;
        /* a first reply that never came: forget the prompt, so the next one starts clean */
        if (a->steps == 1 && a->nmsgs && a->msgs[a->nmsgs - 1].role == DS_USER)
            ds_message_free(&a->msgs[--a->nmsgs]);
        emit(a, (ag_event){.kind = AG_ERROR, .text = ev->text, .status = ev->status});
        end_turn(a, AG_END_FAILED);
        break;
    }
}

static void step(agent *a) {
    if (++a->steps > a->cfg.max_steps) {
        end_turn(a, AG_END_LIMIT);
        return;
    }
    buf_clear(&a->partial);
    a->st = ST_STREAMING;
    emit(a, (ag_event){.kind = AG_STEP});
    ds_params p = a->cfg.params;
    p.tools_json = tools_json();
    a->stream = ds_chat(a->cfg.client, &p, a->msgs, a->nmsgs, on_ds_event, a);
}

/* ---- public ------------------------------------------------------------------- */

agent *agent_new(const agent_config *cfg, ag_event_fn fn, void *ud) {
    agent *a = xcalloc(1, sizeof(*a));
    a->cfg = *cfg;
    if (a->cfg.max_steps <= 0) a->cfg.max_steps = DEFAULT_MAX_STEPS;
    char real[PATH_MAX];
    const char *cwd = cfg->cwd ? cfg->cwd : ".";
    if (!realpath(cwd, real)) snprintf(real, sizeof(real), "%s", cwd);
    a->cwd = xstrndup(real, strlen(real));
    a->fn = fn;
    a->ud = ud;
    a->env = (tool_env){a->cwd, cfg->loop};
    buf prompt = {0};
    if (cfg->system_prompt)
        buf_puts(&prompt, cfg->system_prompt);
    else
        agent_default_prompt(a->cwd, &prompt);
    push(a, ds_message_text(DS_SYSTEM, buf_str(&prompt)));
    buf_free(&prompt);
    return a;
}

void agent_free(agent *a) {
    if (!a) return;
    if (a->stream) ds_cancel(a->stream);
    loop_cancel(a->cfg.loop, a->kick);
    tool_free(a->job);
    for (size_t i = 0; i < a->nmsgs; i++)
        ds_message_free(&a->msgs[i]);
    free(a->msgs);
    for (size_t i = 0; i < a->ngrants; i++)
        free(a->grants[i]);
    free(a->grants);
    buf_free(&a->partial);
    free(a->cwd);
    free(a);
}

void agent_send(agent *a, str text) {
    if (a->st != ST_IDLE) return;
    push(a, ds_message_text(DS_USER, text));
    a->steps = 0;
    step(a);
}

void agent_answer(agent *a, ag_answer answer) {
    if (a->st != ST_ASKING) return;
    const tool_plan *plan = tool_plan_of(a->job);
    if (answer == AG_DENY) {
        tool_refuse(a->job,
                    "The user declined this. Don't try it again another way; stop and wait for "
                    "their direction.",
                    "declined");
        settle_job(a);
        skip_remaining(a, "Skipped: the user declined an earlier call.");
        end_turn(a, AG_END_DECLINED);
        return;
    }
    if (answer == AG_ALLOW_SESSION && plan->allow_key.len &&
        !agent_granted(a, buf_str(&plan->allow_key))) {
        ARRAY_GROW(a->grants, a->capgrants, a->ngrants + 1);
        a->grants[a->ngrants++] = xstrndup(plan->allow_key.data, plan->allow_key.len);
    }
    run_job(a);
}

void agent_cancel(agent *a) {
    switch (a->st) {
    case ST_IDLE: return;
    case ST_STREAMING:
        ds_cancel(a->stream);
        a->stream = NULL;
        if (a->partial.len) /* keep what was said, so the model knows where it stopped */
            push(a, ds_message_text(DS_ASSISTANT, buf_str(&a->partial)));
        else if (a->steps == 1 && a->msgs[a->nmsgs - 1].role == DS_USER)
            ds_message_free(&a->msgs[--a->nmsgs]);
        break;
    case ST_BETWEEN:
    case ST_ASKING:
    case ST_RUNNING:
        loop_cancel(a->cfg.loop, a->kick);
        a->kick = 0;
        if (a->job) {
            tool_cancel(a->job); /* a no-op if it already finished */
            settle_job(a);
        }
        skip_remaining(a, "Skipped: the user stopped this turn.");
        break;
    }
    end_turn(a, AG_END_CANCELLED);
}

bool agent_busy(const agent *a) {
    return a->st != ST_IDLE;
}
bool agent_asking(const agent *a) {
    return a->st == ST_ASKING;
}

bool agent_granted(const agent *a, str key) {
    for (size_t i = 0; i < a->ngrants; i++)
        if (str_eq(str_from(a->grants[i]), key)) return true;
    return false;
}

/* ---- the system prompt ----------------------------------------------------------- */

static bool in_git_repo(const char *cwd) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s", cwd);
    for (;;) {
        char probe[PATH_MAX + 8];
        snprintf(probe, sizeof(probe), "%s/.git", path);
        struct stat st;
        if (stat(probe, &st) == 0) return true;
        char *slash = strrchr(path, '/');
        if (!slash || slash == path) return false;
        *slash = '\0';
    }
}

void agent_default_prompt(const char *cwd, buf *out) {
    struct utsname u;
    char os[200] = "unknown";
    if (uname(&u) == 0) snprintf(os, sizeof(os), "%s %s (%s)", u.sysname, u.release, u.machine);
    char date[32];
    time_t now = time(NULL);
    strftime(date, sizeof(date), "%Y-%m-%d", localtime(&now));
    buf_printf(out,
               "You are dsk, a coding agent in the user's terminal, powered by DeepSeek. You "
               "help with software work in their project: reading and changing code, running "
               "builds and tests, explaining and debugging.\n"
               "\n"
               "Environment\n"
               "- Project folder (the working directory): %s\n"
               "- Git repository: %s\n"
               "- Platform: %s\n"
               "- Today: %s\n"
               "\n"
               "How to work\n"
               "- Look before you act: find files with glob, search with grep, and read a file "
               "before you edit it. Don't guess at paths or contents.\n"
               "- Change files with edit_file; use write_file only for new files or complete "
               "rewrites. Keep changes focused on what was asked, in the code's existing style.\n"
               "- Use bash to build, test and run things, and to check your work when that's "
               "useful. Don't use it for what the file tools do.\n"
               "- The user sees every tool call and approves edits and commands. If they "
               "decline one, stop and wait for their direction rather than working around it.\n"
               "- Never run destructive commands (deleting data, force-pushing, resetting work) "
               "unless the user clearly asked for exactly that.\n"
               "\n"
               "How to answer\n"
               "- Be brief and direct; skip preamble and filler. When you've made changes, say "
               "what changed and anything the user should check.\n"
               "- Write GitHub-flavored markdown. Put code in fenced blocks with a language.\n",
               cwd, in_git_repo(cwd) ? "yes" : "no", os, date);
}

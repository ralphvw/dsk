#ifndef DSK_APP_TASKS_H
#define DSK_APP_TASKS_H

#include "agent/agent.h"
#include "core/buf.h"
#include "llm/llm.h"

/*
 * Background agent tasks on the app's event loop. Each task has its own agent,
 * model client and read-only tool allowlist; events stay in the task instead
 * of touching the main conversation.
 */
typedef enum { TASK_RUNNING, TASK_DONE, TASK_FAILED, TASK_CANCELLED } task_state;

typedef struct task_manager task_manager;

typedef struct task {
    uint64_t id;
    char name[32];
    buf title;      /* how notes call it */
    char model[64]; /* model used for cost */
    task_state state;
    buf output; /* assistant text, streamed */
    buf status; /* latest activity */
    buf error;
    llm_usage usage;
    bool have_usage;
    uint64_t started, ended;

    /* internal */
    task_manager *manager;
    agent *agent;
    llm_client *client;
    loop_timer_id reap_timer;
} task;

typedef struct {
    const char *name;
    str title; /* copied into task->title; defaults to name */
    str prompt;
    const char *system_prompt;
    const char *cwd;
    const char *model;
    const llm_provider *provider;
    llm_config llm;
    llm_params params; /* model is replaced with `model` */
    long context_window;
    const char *const *allowed_tools;
    size_t nallowed_tools;
    int max_steps;
} task_spec;

/* `new_usage` is a request's usage as it arrives (for the cost display); `finished` is once. */
typedef void (*task_notify_fn)(void *ud, const task *t, const llm_usage *new_usage, bool finished);

task_manager *tasks_new(loop *l, task_notify_fn notify, void *ud);
void tasks_free(task_manager *m);
/* Returns the new task's id, or 0 if it couldn't start. */
uint64_t task_start(task_manager *m, const task_spec *spec);
bool task_cancel(task_manager *m, uint64_t id);
/* Cancel every running task; returns how many were cancelled. */
size_t tasks_cancel_all(task_manager *m);
size_t tasks_running(const task_manager *m);

#endif

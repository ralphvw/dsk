#include "app/tasks.h"

#include "core/vec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

VEC_DECLARE(task_vec, task *);

struct task_manager {
    loop *l;
    task_notify_fn notify;
    void *ud;
    task_vec tasks;
    uint64_t next_id;
};

static task *find_task(task_manager *m, uint64_t id) {
    for (size_t i = 0; i < m->tasks.n; i++)
        if (m->tasks.items[i]->id == id) return m->tasks.items[i];
    return NULL;
}

static void notify_task(task *t, const llm_usage *usage, bool finished) {
    task_manager *m = t->manager;
    if (!m || !m->notify) return;
    m->notify(m->ud, t, usage, finished);
}

static void add_usage(task *t, const llm_usage *u) {
    t->usage.input += u->input;
    t->usage.cached += u->cached;
    t->usage.output += u->output;
    t->usage.reasoning += u->reasoning;
    t->have_usage = true;
}

static void release_task_resources(task *t) {
    if (t->agent) {
        agent_free(t->agent);
        t->agent = NULL;
    }
    if (t->client) {
        llm_close(t->client);
        t->client = NULL;
    }
}

static void free_task(task *t);

static void on_task_reap(loop *l, void *ud) {
    UNUSED(l);
    task *t = ud;
    task_manager *m = t->manager;
    t->reap_timer = 0;
    release_task_resources(t);
    if (m) {
        for (size_t i = 0; i < m->tasks.n; i++) {
            if (m->tasks.items[i] != t) continue;
            m->tasks.items[i] = m->tasks.items[--m->tasks.n];
            break;
        }
    }
    free_task(t);
}

static void on_task_event(const ag_event *ev, void *ud) {
    task *t = ud;
    if (!t->manager) return;
    switch (ev->kind) {
    case AG_STEP:
        buf_clear(&t->status);
        buf_puts(&t->status, "thinking");
        notify_task(t, NULL, false);
        break;
    case AG_CONTENT:
        buf_append_str(&t->output, ev->text);
        notify_task(t, NULL, false);
        break;
    case AG_RETRY:
        buf_clear(&t->status);
        buf_printf(&t->status, "retrying in %.0fs", (double)ev->delay_ms / 1000.0);
        notify_task(t, NULL, false);
        break;
    case AG_TOOL:
    case AG_TOOL_RUN: {
        const tool_plan *p = tool_plan_of(ev->job);
        buf_clear(&t->status);
        buf_printf(&t->status, "%s %.*s", p->verb, (int)MIN(p->subject.len, (size_t)80),
                   p->subject.data ? p->subject.data : "");
        notify_task(t, NULL, false);
        break;
    }
    case AG_STEP_DONE:
        if (ev->usage) {
            add_usage(t, ev->usage);
            notify_task(t, ev->usage, false);
        } else {
            notify_task(t, NULL, false);
        }
        break;
    case AG_COMPACTED:
        buf_clear(&t->status);
        buf_puts(&t->status, "compacted");
        if (ev->usage) {
            add_usage(t, ev->usage);
            notify_task(t, ev->usage, false);
        } else {
            notify_task(t, NULL, false);
        }
        break;
    case AG_ERROR:
        if (ev->text.n) {
            if (t->error.len) buf_putc(&t->error, '\n');
            buf_append_str(&t->error, ev->text);
        }
        notify_task(t, NULL, false);
        break;
    case AG_DONE:
        t->ended = loop_now();
        switch (ev->reason) {
        case AG_END_ANSWERED: t->state = TASK_DONE; break;
        case AG_END_CANCELLED: t->state = TASK_CANCELLED; break;
        default:
            t->state = TASK_FAILED;
            if (!t->error.len) {
                switch (ev->reason) {
                case AG_END_DECLINED:
                    buf_puts(&t->error, "stopped: a tool needs permission");
                    break;
                case AG_END_LIMIT: buf_puts(&t->error, "stopped after too many tool rounds"); break;
                case AG_END_COMPACTED: buf_puts(&t->error, "stopped: compacted"); break;
                default: buf_puts(&t->error, "the request failed");
                }
            }
            break;
        }
        buf_clear(&t->status);
        if (!t->reap_timer) t->reap_timer = loop_timer(t->manager->l, 0, 0, on_task_reap, t);
        notify_task(t, NULL, true);
        break;
    default: break;
    }
}

static void free_task(task *t) {
    task_manager *m = t->manager;
    t->manager = NULL;
    if (t->reap_timer) {
        loop_cancel(m->l, t->reap_timer);
        t->reap_timer = 0;
    }
    if (t->agent && agent_busy(t->agent)) agent_cancel(t->agent);
    release_task_resources(t);
    buf_free(&t->title);
    buf_free(&t->output);
    buf_free(&t->status);
    buf_free(&t->error);
    free(t);
}

task_manager *tasks_new(loop *l, task_notify_fn notify, void *ud) {
    task_manager *m = xcalloc(1, sizeof(*m));
    m->l = l;
    m->notify = notify;
    m->ud = ud;
    m->next_id = 1;
    return m;
}

void tasks_free(task_manager *m) {
    if (!m) return;
    m->notify = NULL;
    for (size_t i = 0; i < m->tasks.n; i++)
        free_task(m->tasks.items[i]);
    task_vec_free(&m->tasks);
    free(m);
}

uint64_t task_start(task_manager *m, const task_spec *spec) {
    if (!m || !spec || !spec->provider || !spec->provider->open || !spec->provider->chat) return 0;
    const char *model = spec->model ? spec->model : spec->params.model;
    if (!model || !*model) model = LLM_DEFAULT_MODEL;
    task *t = xcalloc(1, sizeof(*t));
    t->id = m->next_id++;
    t->state = TASK_RUNNING;
    t->started = loop_now();
    t->manager = m;
    snprintf(t->name, sizeof(t->name), "%s", spec->name ? spec->name : "task");
    snprintf(t->model, sizeof(t->model), "%s", model);
    buf_append_str(&t->title, spec->title.n ? spec->title : str_from(t->name));
    t->client = llm_open(spec->provider, m->l, &spec->llm);
    if (!t->client) {
        free_task(t);
        return 0;
    }
    llm_params params = spec->params;
    params.model = model;
    params.tools = NULL;
    params.ntools = 0;
    agent_config ac = {
        .loop = m->l,
        .client = t->client,
        .params = params,
        .context_window = spec->context_window,
        .cwd = spec->cwd ? spec->cwd : ".",
        .policy = AG_AUTO_DENY,
        .system_prompt = spec->system_prompt,
        .max_steps = spec->max_steps,
        .allowed_tools = spec->allowed_tools,
        .nallowed_tools = spec->nallowed_tools,
    };
    t->agent = agent_new(&ac, on_task_event, t);
    if (!t->agent) {
        free_task(t);
        return 0;
    }
    task_vec_push(&m->tasks, t);
    agent_send(t->agent, spec->prompt);
    return t->id;
}

bool task_cancel(task_manager *m, uint64_t id) {
    task *t = m ? find_task(m, id) : NULL;
    if (!t || t->state != TASK_RUNNING || !t->agent) return false;
    if (!agent_busy(t->agent)) return false;
    agent_cancel(t->agent);
    return true;
}

size_t tasks_cancel_all(task_manager *m) {
    size_t n = 0;
    if (!m) return 0;
    size_t count = m->tasks.n;
    for (size_t i = 0; i < count; i++) {
        task *t = m->tasks.items[i];
        if (t->state != TASK_RUNNING || !t->agent || !agent_busy(t->agent)) continue;
        agent_cancel(t->agent);
        n++;
    }
    return n;
}

size_t tasks_running(const task_manager *m) {
    size_t n = 0;
    if (!m) return 0;
    for (size_t i = 0; i < m->tasks.n; i++)
        n += m->tasks.items[i]->state == TASK_RUNNING;
    return n;
}

/* Any session file, however torn or hand-edited, loads and restores into a valid conversation. */
#include "agent/agent.h"
#include "session/session.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void ignore(const ag_event *ev, void *ud) {
    UNUSED(ev);
    UNUSED(ud);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static loop *l;
    static agent *a;
    if (!a) {
        l = loop_new();
        agent_config cfg = {.loop = l, .cwd = "/", .system_prompt = "sys"};
        a = agent_new(&cfg, ignore, NULL);
    }
    session_data d;
    session_parse(str_make((const char *)data, size), &d);
    if (d.context_from > d.n) abort();
    agent_restore(a, d.messages + d.context_from, d.n - d.context_from, d.summary);

    /* what the API will be sent: the system prompt, then every call answered right after it */
    size_t n;
    const llm_message *h = agent_history(a, &n);
    if (!n || h[0].role != LLM_SYSTEM) abort();
    for (size_t i = 1; i < n; i++) {
        if (h[i].role == LLM_SYSTEM) abort();
        if (h[i].role == LLM_USER && h[i - 1].role == LLM_USER) abort();
        if (h[i].role == LLM_TOOL && h[i - 1].role != LLM_TOOL && h[i - 1].role != LLM_ASSISTANT)
            abort();
        if (h[i].role != LLM_ASSISTANT) continue;
        for (size_t k = 0; k < h[i].ntool_calls; k++) {
            if (i + 1 + k >= n || h[i + 1 + k].role != LLM_TOOL) abort();
            const char *want = h[i].tool_calls[k].id ? h[i].tool_calls[k].id : "";
            const char *got = h[i + 1 + k].tool_call_id ? h[i + 1 + k].tool_call_id : "";
            if (strcmp(want, got) != 0) abort();
        }
    }
    if (n > 1 && h[n - 1].role == LLM_USER) abort();
    session_data_free(&d);
    return 0;
}

#include "api/types.h"

#include <stdlib.h>
#include <string.h>

static char *dup_or_null(const char *s) {
    return s ? xstrndup(s, strlen(s)) : NULL;
}

ds_message ds_message_text(ds_role role, str text) {
    return (ds_message){.role = role, .content = xstrndup(text.p, text.n)};
}

ds_message ds_message_clone(const ds_message *m) {
    ds_message c = {
        .role = m->role,
        .content = dup_or_null(m->content),
        .reasoning = dup_or_null(m->reasoning),
        .tool_call_id = dup_or_null(m->tool_call_id),
        .ntool_calls = m->ntool_calls,
    };
    if (m->ntool_calls) {
        c.tool_calls = xcalloc(m->ntool_calls, sizeof(ds_tool_call));
        for (size_t i = 0; i < m->ntool_calls; i++) {
            c.tool_calls[i].id = dup_or_null(m->tool_calls[i].id);
            c.tool_calls[i].name = dup_or_null(m->tool_calls[i].name);
            c.tool_calls[i].arguments = dup_or_null(m->tool_calls[i].arguments);
        }
    }
    return c;
}

void ds_message_free(ds_message *m) {
    free(m->content);
    free(m->reasoning);
    free(m->tool_call_id);
    for (size_t i = 0; i < m->ntool_calls; i++) {
        free(m->tool_calls[i].id);
        free(m->tool_calls[i].name);
        free(m->tool_calls[i].arguments);
    }
    free(m->tool_calls);
    memset(m, 0, sizeof(*m));
}

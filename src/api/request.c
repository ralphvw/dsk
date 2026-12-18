#include "api/request.h"

#include "yyjson.h"

#include <string.h>

static const char *role_name(ds_role r) {
    switch (r) {
    case DS_SYSTEM: return "system";
    case DS_USER: return "user";
    case DS_ASSISTANT: return "assistant";
    case DS_TOOL: return "tool";
    }
    return "user";
}

static void add_message(yyjson_mut_doc *doc, yyjson_mut_val *arr, const ds_message *m,
                        bool with_reasoning) {
    yyjson_mut_val *o = yyjson_mut_arr_add_obj(doc, arr);
    yyjson_mut_obj_add_str(doc, o, "role", role_name(m->role));
    if (m->content)
        yyjson_mut_obj_add_str(doc, o, "content", m->content);
    else
        yyjson_mut_obj_add_null(doc, o, "content"); /* required, but nullable */

    if (m->role == DS_ASSISTANT) {
        /* With tools, the API needs every earlier chain of thought sent back: even an
           empty one, or a reply that called tools without thinking is rejected. */
        if (with_reasoning)
            yyjson_mut_obj_add_str(doc, o, "reasoning_content", m->reasoning ? m->reasoning : "");
        if (m->ntool_calls) {
            yyjson_mut_val *calls = yyjson_mut_obj_add_arr(doc, o, "tool_calls");
            for (size_t i = 0; i < m->ntool_calls; i++) {
                const ds_tool_call *tc = &m->tool_calls[i];
                yyjson_mut_val *c = yyjson_mut_arr_add_obj(doc, calls);
                yyjson_mut_obj_add_str(doc, c, "id", tc->id ? tc->id : "");
                yyjson_mut_obj_add_str(doc, c, "type", "function");
                yyjson_mut_val *fn = yyjson_mut_obj_add_obj(doc, c, "function");
                yyjson_mut_obj_add_str(doc, fn, "name", tc->name ? tc->name : "");
                yyjson_mut_obj_add_str(doc, fn, "arguments", tc->arguments ? tc->arguments : "{}");
            }
        }
    }
    if (m->role == DS_TOOL && m->tool_call_id)
        yyjson_mut_obj_add_str(doc, o, "tool_call_id", m->tool_call_id);
}

char *ds_build_request(const ds_params *p, const ds_message *msgs, size_t n, size_t *len) {
    yyjson_doc *tools = NULL;
    if (p->tools_json) {
        tools = yyjson_read(p->tools_json, strlen(p->tools_json), 0);
        if (!tools || !yyjson_is_arr(yyjson_doc_get_root(tools))) {
            yyjson_doc_free(tools);
            return NULL;
        }
    }
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) die("out of memory");
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);

    yyjson_mut_obj_add_str(doc, root, "model", p->model ? p->model : DS_DEFAULT_MODEL);
    yyjson_mut_val *arr = yyjson_mut_obj_add_arr(doc, root, "messages");
    for (size_t i = 0; i < n; i++)
        add_message(doc, arr, &msgs[i], tools != NULL);

    yyjson_mut_obj_add_bool(doc, root, "stream", true);
    yyjson_mut_val *so = yyjson_mut_obj_add_obj(doc, root, "stream_options");
    yyjson_mut_obj_add_bool(doc, so, "include_usage", true);

    if (p->thinking != DS_THINK_DEFAULT) {
        yyjson_mut_val *th = yyjson_mut_obj_add_obj(doc, root, "thinking");
        yyjson_mut_obj_add_str(doc, th, "type",
                               p->thinking == DS_THINK_ON ? "enabled" : "disabled");
    }
    if (p->effort) yyjson_mut_obj_add_str(doc, root, "reasoning_effort", p->effort);
    if (p->max_tokens > 0) yyjson_mut_obj_add_int(doc, root, "max_tokens", p->max_tokens);
    if (tools)
        yyjson_mut_obj_add_val(doc, root, "tools",
                               yyjson_val_mut_copy(doc, yyjson_doc_get_root(tools)));

    char *out = yyjson_mut_write(doc, 0, len);
    if (!out) die("out of memory");
    yyjson_mut_doc_free(doc);
    yyjson_doc_free(tools);
    return out;
}

#include "llm/deepseek/deepseek.h"

#include "yyjson.h"

#include <string.h>

static const char *role_name(llm_role r) {
    switch (r) {
    case LLM_SYSTEM: return "system";
    case LLM_USER: return "user";
    case LLM_ASSISTANT: return "assistant";
    case LLM_TOOL: return "tool";
    }
    return "user";
}

/* The tool definitions, in the chat-completions shape; false if a schema isn't a JSON object. */
static bool add_tools(yyjson_mut_doc *doc, yyjson_mut_val *root, const llm_params *p) {
    yyjson_mut_val *arr = yyjson_mut_obj_add_arr(doc, root, "tools");
    for (size_t i = 0; i < p->ntools; i++) {
        const llm_tool *t = &p->tools[i];
        const char *schema = t->schema ? t->schema : "{\"type\":\"object\"}";
        yyjson_doc *sd = yyjson_read(schema, strlen(schema), 0);
        if (!sd || !yyjson_is_obj(yyjson_doc_get_root(sd))) {
            yyjson_doc_free(sd);
            return false;
        }
        yyjson_mut_val *o = yyjson_mut_arr_add_obj(doc, arr);
        yyjson_mut_obj_add_str(doc, o, "type", "function");
        yyjson_mut_val *fn = yyjson_mut_obj_add_obj(doc, o, "function");
        yyjson_mut_obj_add_strcpy(doc, fn, "name", t->name ? t->name : "");
        yyjson_mut_obj_add_strcpy(doc, fn, "description", t->description ? t->description : "");
        yyjson_mut_obj_add_val(doc, fn, "parameters",
                               yyjson_val_mut_copy(doc, yyjson_doc_get_root(sd)));
        yyjson_doc_free(sd);
    }
    return true;
}

static void add_message(yyjson_mut_doc *doc, yyjson_mut_val *arr, const llm_message *m,
                        bool with_reasoning) {
    yyjson_mut_val *o = yyjson_mut_arr_add_obj(doc, arr);
    yyjson_mut_obj_add_str(doc, o, "role", role_name(m->role));
    if (m->content)
        yyjson_mut_obj_add_str(doc, o, "content", m->content);
    else
        yyjson_mut_obj_add_null(doc, o, "content"); /* required, but nullable */

    if (m->role == LLM_ASSISTANT) {
        /* With tools, the API needs every earlier chain of thought sent back: even an
           empty one, or a reply that called tools without thinking is rejected. */
        if (with_reasoning)
            yyjson_mut_obj_add_str(doc, o, "reasoning_content", m->reasoning ? m->reasoning : "");
        if (m->ntool_calls) {
            yyjson_mut_val *calls = yyjson_mut_obj_add_arr(doc, o, "tool_calls");
            for (size_t i = 0; i < m->ntool_calls; i++) {
                const llm_tool_call *tc = &m->tool_calls[i];
                yyjson_mut_val *c = yyjson_mut_arr_add_obj(doc, calls);
                yyjson_mut_obj_add_str(doc, c, "id", tc->id ? tc->id : "");
                yyjson_mut_obj_add_str(doc, c, "type", "function");
                yyjson_mut_val *fn = yyjson_mut_obj_add_obj(doc, c, "function");
                yyjson_mut_obj_add_str(doc, fn, "name", tc->name ? tc->name : "");
                yyjson_mut_obj_add_str(doc, fn, "arguments", tc->arguments ? tc->arguments : "{}");
            }
        }
    }
    if (m->role == LLM_TOOL && m->tool_call_id)
        yyjson_mut_obj_add_str(doc, o, "tool_call_id", m->tool_call_id);
}

char *ds_build_request(const llm_params *p, const llm_message *msgs, size_t n, size_t *len) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) die("out of memory");
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);

    bool tools = p->ntools > 0;
    yyjson_mut_obj_add_str(doc, root, "model", p->model ? p->model : LLM_DEFAULT_MODEL);
    yyjson_mut_val *arr = yyjson_mut_obj_add_arr(doc, root, "messages");
    for (size_t i = 0; i < n; i++)
        add_message(doc, arr, &msgs[i], tools);

    yyjson_mut_obj_add_bool(doc, root, "stream", true);
    yyjson_mut_val *so = yyjson_mut_obj_add_obj(doc, root, "stream_options");
    yyjson_mut_obj_add_bool(doc, so, "include_usage", true);

    if (p->thinking != LLM_THINK_DEFAULT) {
        yyjson_mut_val *th = yyjson_mut_obj_add_obj(doc, root, "thinking");
        yyjson_mut_obj_add_str(doc, th, "type",
                               p->thinking == LLM_THINK_ON ? "enabled" : "disabled");
    }
    if (p->effort) yyjson_mut_obj_add_str(doc, root, "reasoning_effort", p->effort);
    if (p->max_tokens > 0) yyjson_mut_obj_add_int(doc, root, "max_tokens", p->max_tokens);
    if (tools && !add_tools(doc, root, p)) {
        yyjson_mut_doc_free(doc);
        return NULL;
    }

    char *out = yyjson_mut_write(doc, 0, len);
    if (!out) die("out of memory");
    yyjson_mut_doc_free(doc);
    return out;
}

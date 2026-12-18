#ifndef DSK_API_TYPES_H
#define DSK_API_TYPES_H

#include "core/str.h"

#define DS_DEFAULT_MODEL    "deepseek-flash"
#define DS_DEFAULT_BASE_URL "https://api.deepseek.com"

typedef enum { DS_SYSTEM, DS_USER, DS_ASSISTANT, DS_TOOL } ds_role;

typedef struct {
    char *id;
    char *name;
    char *arguments; /* raw JSON text, as the model wrote it */
} ds_tool_call;

/* One chat message. Strings are owned (heap) and may be NULL. */
typedef struct {
    ds_role role;
    char *content;
    char *reasoning; /* assistant: chain of thought (reasoning_content) */
    ds_tool_call *tool_calls;
    size_t ntool_calls;
    char *tool_call_id; /* tool: the call this answers */
} ds_message;

ds_message ds_message_text(ds_role role, str text);
ds_message ds_message_clone(const ds_message *m);
void ds_message_free(ds_message *m);

typedef struct {
    long prompt;
    long completion;
    long cache_hit;
    long cache_miss;
    long reasoning;
} ds_usage;

typedef enum { DS_THINK_DEFAULT, DS_THINK_ON, DS_THINK_OFF } ds_thinking;

typedef struct {
    const char *model;
    ds_thinking thinking;
    const char *effort;     /* reasoning_effort: "low", "high", "max", or NULL */
    long max_tokens;        /* 0 for the API default */
    const char *tools_json; /* JSON array of tool definitions, or NULL */
} ds_params;

#endif

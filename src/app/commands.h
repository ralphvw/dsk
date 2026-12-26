#ifndef DSK_APP_COMMANDS_H
#define DSK_APP_COMMANDS_H

#include "core/str.h"

/* Slash commands: what can be typed after a / in the prompt. */
typedef enum {
    CMD_HELP,
    CMD_TIP,
    CMD_NEW,
    CMD_RESUME,
    CMD_SESSIONS,
    CMD_CLOSE,
    CMD_COMPACT,
    CMD_REVIEW,
    CMD_MODEL,
    CMD_AUTO,
    CMD_COPY,
    CMD_USAGE,
    CMD_QUIT,
} cmd_id;

typedef struct {
    cmd_id id;
    const char *name;  /* without the slash */
    const char *alias; /* or NULL */
    const char *args;  /* how its argument reads, or NULL */
    const char *about;
} command;

const command *commands(size_t *n);

/* Commands whose name (or alias) starts with `prefix`, in table order. Returns how many. */
size_t commands_matching(str prefix, const command **out, size_t max);

/* Split "/name args": false if `line` isn't a command at all. `*cmd` is NULL for an unknown
   name; `*name` is what was typed after the slash. */
bool command_parse(str line, const command **cmd, str *name, str *args);

#endif

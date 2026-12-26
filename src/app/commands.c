#include "app/commands.h"

#include <string.h>

static const command COMMANDS[] = {
    {CMD_HELP, "help", NULL, NULL, "keys and commands"},
    {CMD_TIP, "tip", NULL, NULL, "show a tip for using dsk"},
    {CMD_NEW, "new", "clear", NULL, "start a fresh conversation in a new session"},
    {CMD_RESUME, "resume", NULL, NULL, "pick up an earlier conversation"},
    {CMD_SESSIONS, "sessions", NULL, NULL, "switch between open sessions"},
    {CMD_CLOSE, "close", NULL, NULL, "close this session"},
    {CMD_COMPACT, "compact", NULL, "[focus]", "summarize the conversation to free up context"},
    {CMD_REVIEW, "review", NULL, "[base]", "review changes since base in the background"},
    {CMD_MODEL, "model", NULL, "[name]", "switch models"},
    {CMD_AUTO, "auto", NULL, NULL, "edit and run commands without asking, or ask again"},
    {CMD_COPY, "copy", NULL, "[code]", "copy the last reply, or its last code block"},
    {CMD_USAGE, "usage", NULL, NULL, "show token usage and cost"},
    {CMD_QUIT, "quit", "exit", NULL, "leave dsk"},
};

const command *commands(size_t *n) {
    *n = ARRAY_LEN(COMMANDS);
    return COMMANDS;
}

static bool starts(const char *name, str prefix) {
    return name && str_starts_with(str_from(name), prefix);
}

size_t commands_matching(str prefix, const command **out, size_t max) {
    size_t n = 0;
    for (size_t i = 0; i < ARRAY_LEN(COMMANDS) && n < max; i++)
        if (starts(COMMANDS[i].name, prefix) || starts(COMMANDS[i].alias, prefix))
            out[n++] = &COMMANDS[i];
    return n;
}

static bool space(char c) {
    return c == ' ' || c == '\t' || c == '\n';
}

bool command_parse(str line, const command **cmd, str *name, str *args) {
    while (line.n && space(line.p[0]))
        line = str_sub(line, 1, line.n);
    while (line.n && space(line.p[line.n - 1]))
        line.n--;
    if (line.n < 2 || line.p[0] != '/' || line.p[1] == '/' || space(line.p[1])) return false;
    size_t end = 1;
    while (end < line.n && !space(line.p[end]))
        end++;
    if (memchr(line.p + 1, '/', end - 1)) return false; /* a path, like /usr/bin: not a command */
    *name = str_sub(line, 1, end);
    str rest = str_sub(line, end, line.n);
    while (rest.n && space(rest.p[0]))
        rest = str_sub(rest, 1, rest.n);
    *args = rest;
    *cmd = NULL;
    for (size_t i = 0; i < ARRAY_LEN(COMMANDS); i++) {
        if (str_eq(*name, str_from(COMMANDS[i].name)) ||
            (COMMANDS[i].alias && str_eq(*name, str_from(COMMANDS[i].alias))))
            *cmd = &COMMANDS[i];
    }
    return true;
}

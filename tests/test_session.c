#include "agent/agent.h"
#include "app/commands.h"
#include "session/session.h"
#include "test.h"

#include <dirent.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static char home[PATH_MAX + 32], project[PATH_MAX + 32];

static size_t files_in(const char *dir) {
    DIR *d = opendir(dir);
    size_t n = 0;
    for (struct dirent *e; d && (e = readdir(d));)
        n += e->d_name[0] != '.';
    if (d) closedir(d);
    return n;
}

static llm_message msg(llm_role role, const char *content) {
    return llm_text(role, str_from(content));
}

/* ---- the store ----------------------------------------------------------------- */

static void saves_and_loads(void) {
    buf dir = {0};
    CHECK(session_dir(project, &dir));
    CHECK(strstr(dir.data, home) == dir.data && strstr(dir.data, "/sessions/-") != NULL);

    session *s = session_new(project, "deepseek-flash");
    CHECK_EQ(files_in(dir.data), 0); /* nothing to keep yet */

    llm_tool_call call = {"c1", "read_file", "{\"path\":\"a.c\"}"};
    llm_message h[] = {
        msg(LLM_SYSTEM, "system prompt: never saved"),
        msg(LLM_USER, "  read\n\ta.c   please "),
        {.role = LLM_ASSISTANT, .reasoning = "hmm", .tool_calls = &call, .ntool_calls = 1},
        {.role = LLM_TOOL, .content = "1\tint x;", .tool_call_id = "c1", .summary = "1 line"},
        msg(LLM_ASSISTANT, "It declares x."),
    };
    session_follow(s, h, 3);
    session_follow(s, h, 3); /* nothing new: nothing written twice */
    session_follow(s, h, 5);
    CHECK(session_error(s) == NULL);
    CHECK_EQ(files_in(dir.data), 1);
    char id[40];
    snprintf(id, sizeof(id), "%s", session_id(s));
    session_close(s);

    struct stat st;
    buf path = {0};
    buf_printf(&path, "%s/%s.jsonl", dir.data, id);
    CHECK(stat(path.data, &st) == 0 && (st.st_mode & 0777) == 0600); /* it's private */

    session_data d;
    buf err = {0};
    s = session_open(project, id, &d, &err);
    CHECK(s != NULL);
    CHECK_EQ(d.n, 4);
    CHECK_STR(str_from(d.model), "deepseek-flash");
    CHECK(d.messages[0].role == LLM_USER && d.messages[3].role == LLM_ASSISTANT);
    CHECK_STR(str_from(d.messages[1].reasoning), "hmm");
    CHECK_STR(str_from(d.messages[1].tool_calls[0].arguments), "{\"path\":\"a.c\"}");
    CHECK_STR(str_from(d.messages[2].summary), "1 line");
    CHECK_EQ(d.context_from, 0);
    CHECK(d.summary == NULL);

    /* carrying on appends to the same file; a compaction starts the context afresh */
    session_mark_saved(s, 5);
    llm_message more[] = {h[0], h[1], h[2], h[3], h[4], msg(LLM_USER, "and now?")};
    session_follow(s, more, 6);
    session_compacted(s, "they read a.c", 1);
    llm_message after[] = {h[0], msg(LLM_USER, "next")};
    session_follow(s, after, 2);
    session_model(s, "deepseek-v4-pro");
    session_close(s);
    session_data_free(&d);

    s = session_open(project, id, &d, &err);
    CHECK_EQ(d.n, 6);
    CHECK_EQ(d.context_from, 5);
    CHECK_STR(str_from(d.summary), "they read a.c");
    CHECK_STR(str_from(d.messages[5].content), "next");
    CHECK_STR(str_from(d.model), "deepseek-v4-pro");
    session_close(s);
    session_data_free(&d);

    for (size_t i = 0; i < ARRAY_LEN(h); i++)
        if (i != 2 && i != 3) llm_message_free(&h[i]);
    llm_message_free(&more[5]);
    llm_message_free(&after[1]);
    buf_free(&path);
    buf_free(&err);
    buf_free(&dir);
}

static void lists_and_finds(void) {
    session_info *list;
    size_t n = session_list(project, &list);
    CHECK_EQ(n, 1);
    CHECK_STR(str_from(list[0].title), "read a.c please"); /* one line, spaces folded */
    char first[40];
    snprintf(first, sizeof(first), "%s", list[0].id);
    free(list);

    /* a second conversation, with a long title; it's the newest */
    sleep(1);
    session *s = session_new(project, "deepseek-flash");
    char longer[400];
    memset(longer, 'w', sizeof(longer) - 1);
    longer[sizeof(longer) - 1] = '\0';
    llm_message h[] = {msg(LLM_SYSTEM, "sys"), msg(LLM_USER, longer)};
    session_follow(s, h, 2);
    char second[40];
    snprintf(second, sizeof(second), "%s", session_id(s));
    session_close(s);
    llm_message_free(&h[0]);
    llm_message_free(&h[1]);

    n = session_list(project, &list);
    CHECK_EQ(n, 2);
    CHECK_STR(str_from(list[0].id), second);
    CHECK(strlen(list[0].title) < 120 && strstr(list[0].title, "…") != NULL);
    free(list);

    /* a whole id, or the one that starts that way */
    session_data d;
    buf err = {0};
    s = session_open(project, "2", &d, &err); /* both start with the year */
    CHECK(s == NULL && strstr(err.data, "more than one"));
    buf_clear(&err);
    char start[32];
    snprintf(start, sizeof(start), "%.*s", (int)strlen(second) - 1, second);
    s = session_open(project, start, &d, &err);
    CHECK(s != NULL && !strcmp(session_id(s), second));
    session_close(s);
    session_data_free(&d);
    s = session_open(project, "nope", &d, &err);
    CHECK(s == NULL && strstr(err.data, "no session"));
    session_data_free(&d);
    buf_free(&err);
    UNUSED(first);

    /* another folder has its own */
    char other[PATH_MAX + 64];
    snprintf(other, sizeof(other), "%s/elsewhere", home);
    mkdir(other, 0700);
    CHECK_EQ(session_list(other, &list), 0);
    free(list);
}

static void refuses_unsafe_session_files(void) {
    char dirpath[PATH_MAX + 64];
    snprintf(dirpath, sizeof(dirpath), "%s/secure", home);
    CHECK(mkdir(dirpath, 0700) == 0);

    session *s = session_new(dirpath, "deepseek-flash");
    llm_message h[] = {msg(LLM_SYSTEM, "sys"), msg(LLM_USER, "hello private")};
    session_follow(s, h, 2);
    CHECK(session_error(s) == NULL);
    char id[40];
    snprintf(id, sizeof(id), "%s", session_id(s));
    session_close(s);
    llm_message_free(&h[0]);
    llm_message_free(&h[1]);

    buf sdir = {0};
    CHECK(session_dir(dirpath, &sdir));
    buf path = {0};
    buf_printf(&path, "%s/%s.jsonl", sdir.data, id);
    buf err = {0};
    session_data d;

    /* a session file other users can read is refused and not listed */
    CHECK(chmod(path.data, 0644) == 0);
    s = session_open(dirpath, id, &d, &err);
    CHECK(s == NULL);
    CHECK(strstr(err.data, "other users can access it") != NULL);
    session_data_free(&d);
    buf_clear(&err);
    session_info *list = NULL;
    CHECK_EQ(session_list(dirpath, &list), 0);
    free(list);
    CHECK(chmod(path.data, 0600) == 0);

    /* a symlink in place of a session is never followed */
    buf target = {0};
    buf_printf(&target, "%s/elsewhere.jsonl", home);
    CHECK(rename(path.data, target.data) == 0);
    CHECK(symlink(target.data, path.data) == 0);
    s = session_open(dirpath, id, &d, &err);
    CHECK(s == NULL);
    CHECK(strstr(err.data, "symbolic link") != NULL);
    session_data_free(&d);
    buf_clear(&err);
    list = NULL;
    CHECK_EQ(session_list(dirpath, &list), 0);
    free(list);
    CHECK(unlink(path.data) == 0 && rename(target.data, path.data) == 0);

    /* a sessions folder other users can enter is refused too */
    CHECK(chmod(sdir.data, 0755) == 0);
    s = session_open(dirpath, id, &d, &err);
    CHECK(s == NULL);
    CHECK(strstr(err.data, "isn't private") != NULL);
    session_data_free(&d);
    buf_clear(&err);
    s = session_new(dirpath, "deepseek-flash");
    llm_message h2[] = {msg(LLM_SYSTEM, "sys"), msg(LLM_USER, "won't save")};
    session_follow(s, h2, 2);
    CHECK(session_error(s) != NULL && strstr(session_error(s), "isn't private") != NULL);
    session_close(s);
    llm_message_free(&h2[0]);
    llm_message_free(&h2[1]);
    CHECK(chmod(sdir.data, 0700) == 0);

    /* once private again, the session opens and can be added to */
    s = session_open(dirpath, id, &d, &err);
    CHECK(s != NULL);
    CHECK(session_error(s) == NULL);
    session_close(s);
    session_data_free(&d);

    buf_free(&target);
    buf_free(&path);
    buf_free(&sdir);
    buf_free(&err);
}

static void ages(void) {
    char out[32];
    time_t now = 1797000000;
    session_age(now - 5, now, out, sizeof(out));
    CHECK_STR(str_from(out), "just now");
    session_age(now - 300, now, out, sizeof(out));
    CHECK_STR(str_from(out), "5m ago");
    session_age(now - 3 * 3600, now, out, sizeof(out));
    CHECK_STR(str_from(out), "3h ago");
    session_age(now - 30 * 3600, now, out, sizeof(out));
    CHECK_STR(str_from(out), "yesterday");
    session_age(now - 4 * 86400, now, out, sizeof(out));
    CHECK_STR(str_from(out), "4d ago");
    session_age(now - 40 * 86400, now, out, sizeof(out));
    CHECK(out[0] >= '1' && out[0] <= '9'); /* a date */
}

/* ---- slash commands ----------------------------------------------------------- */

static void parses_commands(void) {
    const command *cmd;
    str name, args;
    CHECK(command_parse(S("/compact keep the API notes "), &cmd, &name, &args));
    CHECK(cmd && cmd->id == CMD_COMPACT);
    CHECK_STR(args, "keep the API notes");
    CHECK(command_parse(S("  /clear"), &cmd, &name, &args) && cmd && cmd->id == CMD_NEW);
    CHECK(command_parse(S("/exit"), &cmd, &name, &args) && cmd && cmd->id == CMD_QUIT);
    CHECK(command_parse(S("/tip"), &cmd, &name, &args) && cmd && cmd->id == CMD_TIP);
    CHECK(command_parse(S("/frobnicate now"), &cmd, &name, &args) && cmd == NULL);
    CHECK_STR(name, "frobnicate");
    /* not commands: a path, a doubled slash, a lone slash, words */
    CHECK(!command_parse(S("/usr/bin/env what is this"), &cmd, &name, &args));
    CHECK(!command_parse(S("//comment"), &cmd, &name, &args));
    CHECK(!command_parse(S("/"), &cmd, &name, &args));
    CHECK(!command_parse(S("/ x"), &cmd, &name, &args));
    CHECK(!command_parse(S("what does /help do"), &cmd, &name, &args));

    const command *found[16];
    CHECK_EQ(commands_matching(S(""), found, 16), 13);
    CHECK_EQ(commands_matching(S("c"), found, 16), 4); /* clear for new, close, compact, copy */
    CHECK(found[0]->id == CMD_NEW && found[1]->id == CMD_CLOSE && found[2]->id == CMD_COMPACT &&
          found[3]->id == CMD_COPY);
    CHECK_EQ(commands_matching(S("mo"), found, 16), 1);
    CHECK_EQ(commands_matching(S("sess"), found, 16), 1);
    CHECK_EQ(commands_matching(S("zz"), found, 16), 0);
}

/* ---- restoring a conversation -------------------------------------------------- */

static void ignore(const ag_event *ev, void *ud) {
    UNUSED(ev);
    UNUSED(ud);
}

static void restores_a_conversation(void) {
    loop *l = loop_new();
    agent_config cfg = {.loop = l, .cwd = project, .system_prompt = "base"};
    agent *a = agent_new(&cfg, ignore, NULL);

    llm_tool_call calls[] = {{"c1", "bash", "{}"}, {"c2", "bash", "{}"}};
    llm_message saved[] = {
        msg(LLM_SYSTEM, "an old system prompt"),
        msg(LLM_USER, "go"),
        {.role = LLM_ASSISTANT, .tool_calls = calls, .ntool_calls = 2},
        {.role = LLM_TOOL, .content = "two", .tool_call_id = "c2"}, /* c1 was never answered */
        msg(LLM_USER, "left hanging"),                              /* a crash before the reply */
        msg(LLM_USER, "and again"),
    };
    agent_restore(a, saved, ARRAY_LEN(saved), "earlier: they said hi");
    size_t n;
    const llm_message *h = agent_history(a, &n);
    CHECK_EQ(n, 5);
    CHECK(h[0].role == LLM_SYSTEM && strstr(h[0].content, "base") &&
          strstr(h[0].content, "earlier: they said hi"));
    CHECK(h[2].role == LLM_ASSISTANT);
    /* every call answered, in the order asked */
    CHECK(h[3].role == LLM_TOOL && !strcmp(h[3].tool_call_id, "c1") &&
          strstr(h[3].content, "Skipped"));
    CHECK(h[4].role == LLM_TOOL && !strcmp(h[4].tool_call_id, "c2"));
    /* the two unanswered questions became one, and that one was dropped as unanswered */
    CHECK(h[n - 1].role != LLM_USER);
    CHECK_STR(str_from(agent_summary(a)), "earlier: they said hi");
    CHECK(agent_context(a) > 0);

    agent_reset(a);
    h = agent_history(a, &n);
    CHECK_EQ(n, 1);
    CHECK(agent_summary(a) == NULL && !strstr(h[0].content, "earlier"));

    for (size_t i = 0; i < ARRAY_LEN(saved); i++)
        if (i != 2 && i != 3) llm_message_free(&saved[i]);
    agent_free(a);
    loop_free(l);
}

static void rm_rf(const char *path) {
    char cmd[PATH_MAX + 128];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", path);
    if (system(cmd) != 0) fprintf(stderr, "couldn't clean up %s\n", path);
}

int main(void) {
    char tmpl[] = "/tmp/dsk-session-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) return 1;
    char real[PATH_MAX];
    if (!realpath(dir, real)) return 1;
    snprintf(home, sizeof(home), "%s/home", real);
    snprintf(project, sizeof(project), "%s/project", real);
    mkdir(project, 0700);
    setenv("DSK_HOME", home, 1);

    RUN(saves_and_loads);
    RUN(lists_and_finds);
    RUN(refuses_unsafe_session_files);
    RUN(ages);
    RUN(parses_commands);
    RUN(restores_a_conversation);

    rm_rf(real);
    return TEST_EXIT();
}

#include "core/utf8.h"
#include "test.h"
#include "tools/diff.h"
#include "tools/internal.h"
#include "tools/tool.h"

#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static char root[PATH_MAX];
static loop *lp;
static tool_env env;

static void put(const char *rel, const char *content) {
    char path[PATH_MAX * 2];
    snprintf(path, sizeof(path), "%s/%s", root, rel);
    buf err = {0};
    CHECK(write_file_atomic(path, str_from(content), &err));
    buf_free(&err);
}

static char *get(const char *rel) {
    static buf b;
    char path[PATH_MAX * 2];
    snprintf(path, sizeof(path), "%s/%s", root, rel);
    if (!read_file_all(path, &b)) return NULL;
    return b.data;
}

static void on_done(tool_job *job, void *ud) {
    UNUSED(job);
    *(bool *)ud = true;
    loop_stop(lp);
}

static void stop_loop(loop *l, void *ud) {
    UNUSED(ud);
    loop_stop(l);
}

static tool_job *prepare(const char *name, const char *args) {
    return tool_prepare(&env, str_from(name), str_from(args));
}

/* Prepare and run to completion. */
static tool_job *run(const char *name, const char *args) {
    tool_job *job = prepare(name, args);
    bool done = false;
    tool_run(job, on_done, &done);
    loop_run(lp);
    CHECK(done);
    CHECK(tool_finished(job));
    return job;
}

static str out(tool_job *job) {
    return buf_str(&tool_result_of(job)->output);
}
static bool contains(str hay, const char *needle) {
    size_t n = strlen(needle);
    for (size_t i = 0; i + n <= hay.n; i++)
        if (!memcmp(hay.p + i, needle, n)) return true;
    return false;
}

static void definitions(void) {
    size_t nspecs;
    const tool_spec *specs = tool_specs(&nspecs);
    CHECK_EQ(nspecs, 6);
    for (size_t i = 0; i < nspecs; i++) { /* every schema is a JSON object */
        yyjson_doc *doc = yyjson_read(specs[i].schema, strlen(specs[i].schema), 0);
        CHECK(doc && yyjson_is_obj(yyjson_doc_get_root(doc)) && specs[i].description[0]);
        yyjson_doc_free(doc);
    }
    CHECK_STR(str_from(specs[0].name), "read_file");
    CHECK_STR(str_from(specs[nspecs - 1].name), "bash");

    /* a call's header from its arguments alone */
    char verb[16];
    buf subject = {0};
    tool_describe(S("edit_file"), S("{\"path\":\"src/a.c\",\"old_string\":\"x\"}"), verb, &subject);
    CHECK_STR(str_from(verb), "Edit");
    CHECK_STR(buf_str(&subject), "src/a.c");
    tool_describe(S("bash"), S("{\"command\":\"make test\"}"), verb, &subject);
    CHECK_STR(str_from(verb), "Run");
    CHECK_STR(buf_str(&subject), "make test");
    tool_describe(S("teleport"), S("{not json"), verb, &subject);
    CHECK_STR(str_from(verb), "Use");
    CHECK_STR(buf_str(&subject), "teleport");
    buf_free(&subject);

    tool_job *job = prepare("teleport", "{}");
    CHECK(tool_finished(job) && tool_result_of(job)->is_error);
    CHECK(contains(out(job), "no tool named"));
    tool_free(job);
    job = prepare("read_file", "{not json");
    CHECK(tool_finished(job) && contains(out(job), "JSON"));
    tool_free(job);
    job = prepare("read_file", "{}");
    CHECK(tool_finished(job) && contains(out(job), "\"path\""));
    tool_free(job);
}

static void paths(void) {
    buf abs = {0}, shown = {0};
    CHECK(tool_path(&env, "src/a.c", &abs, &shown));
    CHECK_STR(buf_str(&shown), "src/a.c");
    CHECK(tool_path(&env, "./src/../b.c", &abs, &shown));
    CHECK_STR(buf_str(&shown), "b.c");
    CHECK(!tool_path(&env, "../elsewhere", &abs, &shown));
    CHECK(!tool_path(&env, "/etc/hosts", &abs, &shown));
    CHECK_STR(buf_str(&shown), "/etc/hosts");
    CHECK(tool_path(&env, ".", &abs, &shown));
    CHECK_STR(buf_str(&shown), ".");
    /* a symlink inside the project that points out of it counts as outside */
    char link[PATH_MAX * 2];
    snprintf(link, sizeof(link), "%s/escape", root);
    CHECK(symlink("/tmp", link) == 0);
    CHECK(!tool_path(&env, "escape/x", &abs, &shown));
    unlink(link);
    buf_free(&abs);
    buf_free(&shown);
}

static void reading(void) {
    put("r.txt", "one\ntwo\nthree\n");
    tool_job *job = run("read_file", "{\"path\":\"r.txt\"}");
    CHECK_STR(out(job), "     1\tone\n     2\ttwo\n     3\tthree\n");
    CHECK_STR(buf_str(&tool_result_of(job)->summary), "3 lines");
    CHECK(!tool_plan_of(job)->ask);
    CHECK_STR(str_from(tool_plan_of(job)->verb), "Read");
    tool_free(job);

    job = run("read_file", "{\"path\":\"r.txt\",\"offset\":2,\"limit\":1}");
    CHECK(contains(out(job), "     2\ttwo\n") && !contains(out(job), "one"));
    CHECK(contains(out(job), "lines 2-2 of 3"));
    tool_free(job);
    job = run("read_file", "{\"path\":\"r.txt\",\"offset\":\"9\"}");
    CHECK(tool_result_of(job)->is_error && contains(out(job), "only 3 lines"));
    tool_free(job);

    job = run("read_file", "{\"path\":\"missing.txt\"}");
    CHECK(tool_result_of(job)->is_error && contains(out(job), "doesn't exist"));
    tool_free(job);
    job = run("read_file", "{\"path\":\".\"}");
    CHECK(contains(out(job), "is a directory"));
    tool_free(job);
    put("bin.dat", "ab");
    char path[PATH_MAX * 2];
    snprintf(path, sizeof(path), "%s/bin.dat", root);
    FILE *f = fopen(path, "wb");
    fwrite("a\0b", 1, 3, f);
    fclose(f);
    job = run("read_file", "{\"path\":\"bin.dat\"}");
    CHECK(contains(out(job), "binary"));
    tool_free(job);
    put("empty.txt", "");
    job = run("read_file", "{\"path\":\"empty.txt\"}");
    CHECK_STR(out(job), "(empty file)");
    tool_free(job);
    /* not UTF-8: the model still gets valid text */
    put("latin1.txt", "caf\xe9\n");
    job = run("read_file", "{\"path\":\"latin1.txt\"}");
    CHECK(utf8_valid(out(job)) && contains(out(job), "caf\xEF\xBF\xBD"));
    tool_free(job);
    /* outside the project: ask, and a grant covers all such reads */
    job = prepare("read_file", "{\"path\":\"/etc/hosts\"}");
    CHECK(tool_plan_of(job)->ask);
    CHECK_STR(buf_str(&tool_plan_of(job)->allow_key), "read-outside");
    tool_free(job);
}

static void writing(void) {
    tool_job *job = prepare("write_file", "{\"path\":\"new/dir/w.c\",\"content\":\"int x;\\n\"}");
    const tool_plan *p = tool_plan_of(job);
    CHECK(!tool_finished(job) && p->ask);
    CHECK_STR(str_from(p->verb), "Create");
    CHECK_STR(buf_str(&p->allow_key), "edit");
    CHECK_EQ(p->show, TOOL_SHOW_CODE);
    CHECK_STR(str_from(p->lang), "c");
    CHECK(get("new/dir/w.c") == NULL); /* nothing happens before it runs */
    bool done = false;
    tool_run(job, on_done, &done);
    loop_run(lp);
    CHECK_STR(str_from(get("new/dir/w.c")), "int x;\n");
    CHECK_STR(buf_str(&tool_result_of(job)->summary), "1 line");
    tool_free(job);

    job = run("write_file", "{\"path\":\"new/dir/w.c\",\"content\":\"int y;\\n\"}");
    CHECK_STR(str_from(tool_plan_of(job)->verb), "Write");
    CHECK_EQ(tool_plan_of(job)->show, TOOL_SHOW_DIFF);
    CHECK_STR(buf_str(&tool_plan_of(job)->preview), "@@ -1 +1 @@\n-int x;\n+int y;\n");
    CHECK_STR(str_from(tool_plan_of(job)->lang), "diff");
    CHECK_STR(str_from(tool_result_of(job)->lang), "diff");
    CHECK_STR(buf_str(&tool_result_of(job)->summary), "+1 −1");
    tool_free(job);

    /* outside the project: always asks, never offers a standing grant */
    job = prepare("write_file", "{\"path\":\"/tmp/dsk-test-outside\",\"content\":\"x\"}");
    CHECK(tool_plan_of(job)->ask && !tool_plan_of(job)->allow_key.len);
    tool_free(job);
}

static void editing(void) {
    put("e.py", "def f():\n    return 1\n\ndef g():\n    return 1\n");
    tool_job *job = prepare("edit_file", "{\"path\":\"e.py\",\"old_string\":\"def f():\\n    "
                                         "return 1\",\"new_string\":\"def f():\\n    return 2\"}");
    CHECK(!tool_finished(job));
    CHECK_STR(
        buf_str(&tool_plan_of(job)->preview),
        "@@ -1,5 +1,5 @@\n def f():\n-    return 1\n+    return 2\n \n def g():\n     return 1\n");
    CHECK_STR(str_from(tool_plan_of(job)->lang), "diff");
    bool done = false;
    tool_run(job, on_done, &done);
    loop_run(lp);
    CHECK(!tool_result_of(job)->is_error);
    CHECK_STR(str_from(get("e.py")), "def f():\n    return 2\n\ndef g():\n    return 1\n");
    CHECK_STR(buf_str(&tool_result_of(job)->summary), "+1 −1");
    CHECK(contains(out(job), "replaced 1 occurrence"));
    tool_free(job);

    job = prepare("edit_file",
                  "{\"path\":\"e.py\",\"old_string\":\"return 9\",\"new_string\":\"x\"}");
    CHECK(tool_finished(job) && contains(out(job), "wasn't found"));
    tool_free(job);
    job = prepare("edit_file",
                  "{\"path\":\"e.py\",\"old_string\":\"return\",\"new_string\":\"yield\"}");
    CHECK(tool_finished(job) && contains(out(job), "appears 2 times"));
    tool_free(job);
    job = run("edit_file", "{\"path\":\"e.py\",\"old_string\":\"return\",\"new_string\":\"yield\","
                           "\"replace_all\":true}");
    CHECK_STR(str_from(get("e.py")), "def f():\n    yield 2\n\ndef g():\n    yield 1\n");
    tool_free(job);
    job = prepare("edit_file", "{\"path\":\"e.py\",\"old_string\":\"\",\"new_string\":\"x\"}");
    CHECK(tool_finished(job) && contains(out(job), "empty"));
    tool_free(job);

    /* the file changes between planning and running: refuse rather than clobber */
    job =
        prepare("edit_file", "{\"path\":\"e.py\",\"old_string\":\"yield 2\",\"new_string\":\"z\"}");
    put("e.py", "someone else's edit\nyield 2\n");
    done = false;
    tool_run(job, on_done, &done);
    loop_run(lp);
    CHECK(tool_result_of(job)->is_error && contains(out(job), "changed on disk"));
    CHECK_STR(str_from(get("e.py")), "someone else's edit\nyield 2\n");
    tool_free(job);
}

static void globbing(void) {
    CHECK(glob_match("*.c", "a.c"));
    CHECK(glob_match("*.c", "src/deep/a.c")); /* no slash: any depth */
    CHECK(!glob_match("*.c", "a.h"));
    CHECK(glob_match("src/*.h", "src/a.h"));
    CHECK(!glob_match("src/*.h", "src/x/a.h"));
    CHECK(glob_match("src/**/*.h", "src/a.h"));
    CHECK(glob_match("src/**/*.h", "src/x/y/a.h"));
    CHECK(glob_match("**/test_*.c", "tests/test_core.c"));
    CHECK(glob_match("?.[ch]", "a.h") && !glob_match("?.[ch]", "ab.h"));
    CHECK(glob_match("[!a]*", "b") && !glob_match("[!a]*", "a"));
    CHECK(glob_match("./src/*.c", "src/x.c"));
    CHECK(!glob_match("a*a*a*a*a*a*a*a*b",
                      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa")); /* fast */

    put("g/src/one.c", "x");
    put("g/src/sub/two.c", "x");
    put("g/src/sub/two.h", "x");
    put("g/.git/three.c", "x");
    put("g/node_modules/four.c", "x");
    tool_job *job = run("glob", "{\"pattern\":\"*.c\",\"path\":\"g\"}");
    CHECK(contains(out(job), "g/src/one.c") && contains(out(job), "g/src/sub/two.c"));
    CHECK(!contains(out(job), "three.c") && !contains(out(job), "four.c"));
    CHECK_STR(buf_str(&tool_result_of(job)->summary), "2 files");
    CHECK_STR(buf_str(&tool_plan_of(job)->subject), "*.c in g");
    tool_free(job);
    job = run("glob", "{\"pattern\":\"*.zig\"}");
    CHECK(contains(out(job), "No files match"));
    tool_free(job);
}

static void searching(void) {
    buf b = {0};
    regex_translate("\\d+\\s[\\w-]", &b);
    CHECK_STR(buf_str(&b), "[0-9]+[[:space:]][[:alnum:]_-]");
    buf_clear(&b);
    regex_translate("\\D\\.x", &b);
    CHECK_STR(buf_str(&b), "[^0-9]\\.x");
    buf_free(&b);

    put("s/a.c", "int main(void) {\n    return 42;\n}\n");
    put("s/b.txt", "Return 7\n");
    tool_job *job = run("grep", "{\"pattern\":\"return \\\\d+\",\"path\":\"s\"}");
    CHECK_STR(out(job), "s/a.c:2:    return 42;\n");
    CHECK_STR(buf_str(&tool_result_of(job)->summary), "1 match in 1 file");
    tool_free(job);
    job = run("grep", "{\"pattern\":\"return\",\"path\":\"s\",\"ignore_case\":true}");
    CHECK(contains(out(job), "s/b.txt:1:Return 7"));
    tool_free(job);
    job = run("grep",
              "{\"pattern\":\"return\",\"path\":\"s\",\"ignore_case\":true,\"glob\":\"*.c\"}");
    CHECK(!contains(out(job), "b.txt"));
    tool_free(job);
    job = run("grep", "{\"pattern\":\"nothing-here\",\"path\":\"s\"}");
    CHECK_STR(out(job), "No matches.");
    tool_free(job);
    job = prepare("grep", "{\"pattern\":\"(\"}");
    CHECK(tool_finished(job) && contains(out(job), "regular expression"));
    tool_free(job);
}

static void commands(void) {
    tool_job *job = run("bash", "{\"command\":\"echo hi; echo err >&2\"}");
    const tool_result *r = tool_result_of(job);
    CHECK(!r->is_error);
    CHECK_STR(out(job), "hi\nerr\n\nExit code: 0");
    CHECK(str_starts_with(buf_str(&r->summary), S("exit 0 · ")));
    CHECK_EQ(r->show, TOOL_SHOW_OUTPUT);
    tool_free(job);

    job = run("bash", "{\"command\":\"exit 3\"}");
    CHECK(tool_result_of(job)->is_error && contains(out(job), "Exit code: 3"));
    CHECK(contains(out(job), "(no output)"));
    tool_free(job);

    /* runs in the project, with escapes and progress bars cleaned up */
    job = run("bash",
              "{\"command\":\"pwd; printf '\\\\033[31mred\\\\033[0m\\\\n10%%\\\\r100%%\\\\n'\"}");
    CHECK(contains(out(job), root));
    CHECK(contains(out(job), "red\n100%\n") || contains(out(job), "red\n100%\n\n"));
    tool_free(job);

    job = run("bash", "{\"command\":\"sleep 5\",\"timeout\":1}");
    CHECK(tool_result_of(job)->is_error && contains(out(job), "Timed out after 1s"));
    tool_free(job);

    /* no terminal for the command, and nothing to read on stdin */
    job = run("bash", "{\"command\":\"cat; tty || true\"}");
    CHECK(contains(out(job), "not a tty"));
    tool_free(job);

    /* dsk's credentials are kept out of commands */
    setenv("DEEPSEEK_API_KEY", "sk-dsk-test-secret", 1);
    setenv("GITHUB_TOKEN", "ghp_dsk-test-secret", 1);
    setenv("GH_TOKEN", "ghp_dsk-test-secret", 1);
    job = run("bash",
              "{\"command\":\"printf '%s|%s|%s' \\\"$DEEPSEEK_API_KEY\\\" \\\"$GITHUB_TOKEN\\\" "
              "\\\"$GH_TOKEN\\\"\"}");
    CHECK_STR(out(job), "||\n\nExit code: 0");
    CHECK(!contains(out(job), "secret"));
    tool_free(job);
    unsetenv("DEEPSEEK_API_KEY");
    unsetenv("GITHUB_TOKEN");
    unsetenv("GH_TOKEN");

    /* a cancelled command is gone, children included, and leaves no zombie */
    job = prepare("bash", "{\"command\":\"sleep 30 & sleep 30\"}");
    bool done = false;
    tool_run(job, on_done, &done);
    loop_timer(lp, 200, 0, stop_loop, NULL);
    loop_run(lp);
    CHECK(!done);
    uint64_t t = loop_now();
    tool_cancel(job);
    CHECK(loop_now() - t < 1000);
    CHECK(tool_finished(job) && contains(out(job), "Cancelled"));
    CHECK(waitpid(-1, NULL, WNOHANG) <= 0);
    tool_free(job);

    /* lots of output keeps its head and tail */
    job = run("bash", "{\"command\":\"seq 1 100000\"}");
    CHECK(contains(out(job), "\n1\n2\n") || str_starts_with(out(job), S("1\n2\n")));
    CHECK(contains(out(job), "100000\n\nExit code: 0") && contains(out(job), "omitted"));
    CHECK(contains(buf_str(&tool_result_of(job)->detail), "earlier lines"));
    tool_free(job);

    struct {
        const char *cmd, *key;
    } keys[] = {
        {"git status", "bash:git status"},
        {"git status --short", "bash:git status"},
        {"ls -la", "bash:ls"},
        {"make", "bash:make"},
        {"npm test", "bash:npm test"},
        {"cat a.txt", "bash:cat"},
        {"rm -rf build; ls", ""},
        {"echo $HOME", ""},
        {"ls | wc", ""},
        {"FOO=1 make", ""},
        /* interpreters and wrappers run whatever their arguments say: always ask */
        {"python3 calc.py", ""},
        {"/usr/bin/python3.12 x.py", ""},
        {"sh run.sh", ""},
        {"env ls", ""},
        {"xargs rm", ""},
        {"find . -delete", ""},
        {"sudo ls", ""},
        {"git -c core.pager=x log", ""},
        {"pythonic lint", "bash:pythonic lint"},
    };
    for (size_t i = 0; i < ARRAY_LEN(keys); i++) {
        char args[256];
        snprintf(args, sizeof(args), "{\"command\":\"%s\"}", keys[i].cmd);
        job = prepare("bash", args);
        CHECK(tool_plan_of(job)->ask);
        CHECK_STR(buf_str(&tool_plan_of(job)->allow_key), keys[i].key);
        tool_free(job);
    }
}

static void diffs(void) {
    buf b = {0};
    int add, rem;
    diff_unified(S("a\nb\nc\n"), S("a\nb\nc\n"), 3, &b, &add, &rem);
    CHECK_EQ(b.len, 0);
    CHECK_EQ(add + rem, 0);
    diff_unified(S("a\nb\nc\n"), S("a\nB\nc\n"), 3, &b, &add, &rem);
    CHECK_STR(buf_str(&b), "@@ -1,3 +1,3 @@\n a\n-b\n+B\n c\n");
    CHECK(add == 1 && rem == 1);
    buf_clear(&b);
    diff_unified(S(""), S("x\ny\n"), 3, &b, &add, &rem);
    CHECK_STR(buf_str(&b), "@@ -0,0 +1,2 @@\n+x\n+y\n");
    buf_clear(&b);
    diff_unified(S("x\ny\n"), S("y\n"), 0, &b, &add, &rem);
    CHECK_STR(buf_str(&b), "@@ -1 +0,0 @@\n-x\n");
    buf_clear(&b);
    /* far-apart changes make separate hunks */
    diff_unified(S("1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n"), S("one\n2\n3\n4\n5\n6\n7\n8\n9\nten\n"), 1,
                 &b, &add, &rem);
    CHECK_STR(buf_str(&b), "@@ -1,2 +1,2 @@\n-1\n+one\n 2\n@@ -9,2 +9,2 @@\n 9\n-10\n+ten\n");
    buf_clear(&b);
    /* a moved line is a delete and an add */
    diff_unified(S("a\nb\nc\nd\n"), S("b\nc\na\nd\n"), 0, &b, &add, &rem);
    CHECK(add == 1 && rem == 1);
    buf_clear(&b);
    /* a total rewrite past the edit cap still diffs correctly */
    buf x = {0}, y = {0};
    for (int i = 0; i < 4000; i++) {
        buf_printf(&x, "old %d\n", i);
        buf_printf(&y, "new %d\n", i);
    }
    diff_unified(buf_str(&x), buf_str(&y), 3, &b, &add, &rem);
    CHECK(add == 4000 && rem == 4000);
    buf_free(&x);
    buf_free(&y);
    buf_free(&b);
}

int main(void) {
    char tmpl[] = "/tmp/dsk-tools-XXXXXX";
    CHECK(mkdtemp(tmpl) != NULL);
    CHECK(realpath(tmpl, root) != NULL);
    lp = loop_new();
    env = (tool_env){root, lp};
    RUN(definitions);
    RUN(paths);
    RUN(reading);
    RUN(writing);
    RUN(editing);
    RUN(globbing);
    RUN(searching);
    RUN(commands);
    RUN(diffs);
    loop_free(lp);
    char cmd[PATH_MAX + 16];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
    CHECK(system(cmd) == 0);
    unlink("/tmp/dsk-test-outside");
    return TEST_EXIT();
}

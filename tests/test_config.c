#include "app/config.h"
#include "test.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const llm_provider PROVIDER = {
    .name = "test",
    .label = "Test",
    .key_env = "DSK_TEST_KEY",
    .url_env = "DSK_TEST_URL",
};

static char cfg_root[PATH_MAX + 32], home_root[PATH_MAX + 32];

static buf config_path(void) {
    buf p = {0};
    CHECK(config_file_path(&p));
    return p;
}

static void write_raw(const char *path, const char *text, mode_t mode) {
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f) return;
    fputs(text, f);
    fclose(f);
    CHECK(chmod(path, mode) == 0);
}

static void reads_or_not(const char *name, const char *want) {
    buf v = {0};
    bool got = config_file_read(name, &v);
    if (want) {
        CHECK(got);
        CHECK_STR(buf_str(&v), want);
    } else {
        CHECK(!got);
    }
    buf_free(&v);
}

static void writes_and_reads(void) {
    buf path = config_path();
    buf err = {0};
    CHECK(config_file_write("DSK_TEST_KEY", "sk-abc123", &err));
    CHECK(err.len == 0);
    reads_or_not("DSK_TEST_KEY", "sk-abc123");
    reads_or_not("DSK_OTHER", NULL);

    /* the file and its directory are private */
    struct stat st;
    CHECK(stat(path.data, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
    char dir[PATH_MAX + 64];
    snprintf(dir, sizeof(dir), "%s/dsk", cfg_root);
    CHECK(stat(dir, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 0777) == 0700);

    /* updating keeps other settings, comments and blank lines */
    write_raw(path.data,
              "# my settings\n"
              "DSK_OTHER = first\n"
              "\n"
              "DSK_TEST_KEY=old\n",
              0600);
    CHECK(config_file_write("DSK_TEST_KEY", "new-value", &err));
    reads_or_not("DSK_TEST_KEY", "new-value");
    reads_or_not("DSK_OTHER", "first");
    char content[512] = {0};
    FILE *f = fopen(path.data, "r");
    CHECK(f != NULL && fread(content, 1, sizeof(content) - 1, f) > 0);
    if (f) fclose(f);
    CHECK_STR(str_from(content), "# my settings\nDSK_OTHER = first\n\nDSK_TEST_KEY=new-value\n");

    /* a new file gets a private byline */
    unlink(path.data);
    CHECK(config_file_write("DSK_TEST_KEY", "fresh", &err));
    reads_or_not("DSK_TEST_KEY", "fresh");
    f = fopen(path.data, "r");
    memset(content, 0, sizeof(content));
    CHECK(f != NULL && fread(content, 1, sizeof(content) - 1, f) > 0);
    if (f) fclose(f);
    CHECK(strstr(content, "# dsk settings") == content);
    CHECK(strstr(content, "DSK_TEST_KEY=fresh\n") != NULL);

    buf_free(&err);
    buf_free(&path);
}

static void refuses_unsafe_values(void) {
    buf path = config_path();
    unlink(path.data);
    buf err = {0};
    CHECK(!config_file_write("DSK_TEST_KEY", "", &err));
    CHECK(err.len > 0);
    buf_clear(&err);
    CHECK(!config_file_write("DSK_TEST_KEY", "has space", &err));
    buf_clear(&err);
    CHECK(!config_file_write("DSK_TEST_KEY", "line\nbreak", &err));
    buf_clear(&err);
    CHECK(!config_file_write("DSK_TEST_KEY", "tab\there", &err));
    reads_or_not("DSK_TEST_KEY", NULL); /* nothing was written */

    write_raw(path.data, "DSK_TEST_KEY=not a key\n", 0600);
    reads_or_not("DSK_TEST_KEY", NULL);
    buf_free(&path);
    buf_free(&err);
}

static void refuses_loose_files(void) {
    buf path = config_path();
    buf err = {0};
    write_raw(path.data, "DSK_TEST_KEY=loose\n", 0644);
    reads_or_not("DSK_TEST_KEY", NULL);
    CHECK(!config_provider(&PROVIDER).api_key); /* not trusted */

    write_raw(path.data, "DSK_TEST_KEY=group\n", 0640);
    reads_or_not("DSK_TEST_KEY", NULL);

    /* a symlink is never followed */
    buf target = {0};
    buf_printf(&target, "%s/elsewhere", cfg_root);
    write_raw(target.data, "DSK_TEST_KEY=linked\n", 0600);
    unlink(path.data);
    CHECK(symlink(target.data, path.data) == 0);
    reads_or_not("DSK_TEST_KEY", NULL);
    CHECK(!config_provider(&PROVIDER).api_key);

    /* saving replaces a symlink with a real private file, not through it */
    CHECK(config_file_write("DSK_TEST_KEY", "real", &err));
    struct stat st;
    CHECK(lstat(path.data, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
    reads_or_not("DSK_TEST_KEY", "real");
    char content[128] = {0};
    FILE *f = fopen(target.data, "r");
    CHECK(f != NULL && fread(content, 1, sizeof(content) - 1, f) > 0);
    if (f) fclose(f);
    CHECK_STR(str_from(content), "DSK_TEST_KEY=linked\n"); /* untouched */

    /* a directory where the file should be is refused */
    unlink(path.data);
    CHECK(mkdir(path.data, 0700) == 0);
    reads_or_not("DSK_TEST_KEY", NULL);
    rmdir(path.data);

    buf_free(&target);
    buf_free(&path);
    buf_free(&err);
}

static void finds_the_path(void) {
    buf path = config_path();
    char want[PATH_MAX + 64];
    snprintf(want, sizeof(want), "%s/dsk/config", cfg_root);
    CHECK_STR(buf_str(&path), want);
    buf_free(&path);

    unsetenv("XDG_CONFIG_HOME");
    setenv("HOME", home_root, 1);
    path = config_path();
    snprintf(want, sizeof(want), "%s/.config/dsk/config", home_root);
    CHECK_STR(buf_str(&path), want);
    buf_free(&path);

    unsetenv("HOME");
    buf p = {0};
    CHECK(!config_file_path(&p));
    buf_free(&p);

    setenv("XDG_CONFIG_HOME", cfg_root, 1); /* leave it as the other tests expect */
}

static void provider_uses_env_then_remembered_then_file(void) {
    buf err = {0};
    buf path = config_path();
    unlink(path.data);
    unsetenv("DSK_TEST_KEY");
    setenv("DSK_TEST_URL", "http://localhost:1", 1);

    llm_config lc = config_provider(&PROVIDER);
    CHECK(lc.api_key == NULL);
    CHECK_STR(str_from(lc.base_url), "http://localhost:1");

    CHECK(config_save_key(&PROVIDER, "from-file", &err));
    lc = config_provider(&PROVIDER);
    CHECK(lc.api_key != NULL);
    CHECK_STR(str_from(lc.api_key), "from-file");

    config_remember_key(&PROVIDER, "from-session");
    lc = config_provider(&PROVIDER);
    CHECK_STR(str_from(lc.api_key), "from-session");

    setenv("DSK_TEST_KEY", "from-env", 1);
    lc = config_provider(&PROVIDER);
    CHECK_STR(str_from(lc.api_key), "from-env");
    unsetenv("DSK_TEST_KEY");

    config_remember_key(&PROVIDER, NULL);
    lc = config_provider(&PROVIDER);
    CHECK_STR(str_from(lc.api_key), "from-file");
    unsetenv("DSK_TEST_URL");

    /* a saved key is used after the run that saved it too */
    CHECK(config_save_key(&PROVIDER, "next-run", &err));
    unsetenv("DSK_TEST_KEY");
    config_remember_key(&PROVIDER, NULL);
    lc = config_provider(&PROVIDER);
    CHECK_STR(str_from(lc.api_key), "next-run");

    buf_free(&path);
    buf_free(&err);
}

static void keymaps_parse_and_match(void) {
    key_binding b;
    CHECK(keymap_parse(S("ctrl+n"), &b));
    input_event ev = {.kind = INPUT_KEY, .key = KEY_CHAR, .cp = 'n', .mods = MOD_CTRL};
    CHECK(keymap_matches(&b, &ev));
    ev.mods = 0;
    CHECK(!keymap_matches(&b, &ev));
    CHECK(keymap_parse(S("alt+left"), &b));
    ev = (input_event){.kind = INPUT_KEY, .key = KEY_LEFT, .mods = MOD_ALT};
    CHECK(keymap_matches(&b, &ev));
    CHECK(keymap_parse(S("f5"), &b));
    ev = (input_event){.kind = INPUT_KEY, .key = KEY_F1 + 4};
    CHECK(keymap_matches(&b, &ev));
    CHECK(keymap_parse(S("space"), &b));
    ev = (input_event){.kind = INPUT_KEY, .key = KEY_CHAR, .cp = ' '};
    CHECK(keymap_matches(&b, &ev));
    CHECK(keymap_parse(S("none"), &b));
    CHECK(!keymap_matches(&b, &ev));
    CHECK(!keymap_parse(S("ctrl+bogus"), &b));
    CHECK(!keymap_parse(S("f13"), &b));
    CHECK(!keymap_parse(S(""), &b));
    char out[32];
    CHECK(keymap_parse(S("ctrl+shift+p"), &b));
    keymap_describe(&b, out, sizeof(out));
    CHECK_STR(str_from(out), "ctrl+shift+p");
    CHECK(keymap_parse(S("alt+space"), &b));
    keymap_describe(&b, out, sizeof(out));
    CHECK_STR(str_from(out), "alt+space");
}

static void reads_shortcuts_from_config(void) {
    buf path = config_path();
    write_raw(path.data, "key_new=alt+n\nkey_next=f2\nkey_prev=none\nkey_pick=ctrl+shift+t\n",
              0600);
    dsk_config cfg;
    config_load(&cfg);
    input_event ev = {.kind = INPUT_KEY, .key = KEY_CHAR, .cp = 'n', .mods = MOD_ALT};
    CHECK(keymap_matches(&cfg.key_new, &ev));
    ev = (input_event){.kind = INPUT_KEY, .key = KEY_F1 + 1};
    CHECK(keymap_matches(&cfg.key_next, &ev));
    ev = (input_event){.kind = INPUT_KEY, .key = KEY_CHAR, .cp = 'p', .mods = MOD_CTRL};
    CHECK(!keymap_matches(&cfg.key_prev, &ev));
    ev = (input_event){.kind = INPUT_KEY, .key = KEY_CHAR, .cp = 't', .mods = MOD_CTRL | MOD_SHIFT};
    CHECK(keymap_matches(&cfg.key_pick, &ev));

    unlink(path.data);
    config_load(&cfg);
    ev = (input_event){.kind = INPUT_KEY, .key = KEY_CHAR, .cp = 'o', .mods = MOD_CTRL};
    CHECK(keymap_matches(&cfg.key_new, &ev));
    ev = (input_event){.kind = INPUT_KEY, .key = KEY_CHAR, .cp = 'n', .mods = MOD_ALT};
    CHECK(keymap_matches(&cfg.key_next, &ev));
    ev = (input_event){.kind = INPUT_KEY, .key = KEY_CHAR, .cp = 'p', .mods = MOD_ALT};
    CHECK(keymap_matches(&cfg.key_prev, &ev));
    ev = (input_event){.kind = INPUT_KEY, .key = KEY_CHAR, .cp = 't', .mods = MOD_CTRL};
    CHECK(keymap_matches(&cfg.key_pick, &ev));

    CHECK(cfg.tips);
    setenv("DSK_NO_TIPS", "1", 1);
    config_load(&cfg);
    CHECK(!cfg.tips);
    unsetenv("DSK_NO_TIPS");
    buf_free(&path);
}

int main(void) {
    char tmpl[] = "/tmp/dsk-config-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) return 1;
    char real[PATH_MAX];
    if (!realpath(dir, real)) return 1;
    snprintf(cfg_root, sizeof(cfg_root), "%s/config", real);
    snprintf(home_root, sizeof(home_root), "%s/home", real);
    if (mkdir(cfg_root, 0700) != 0 || mkdir(home_root, 0700) != 0) return 1;
    setenv("XDG_CONFIG_HOME", cfg_root, 1);
    setenv("HOME", home_root, 1);
    unsetenv("DSK_TEST_KEY");
    unsetenv("DSK_TEST_URL");

    RUN(writes_and_reads);
    RUN(refuses_unsafe_values);
    RUN(refuses_loose_files);
    RUN(finds_the_path);
    RUN(provider_uses_env_then_remembered_then_file);
    RUN(keymaps_parse_and_match);
    RUN(reads_shortcuts_from_config);

    char cmd[PATH_MAX + 128];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", real);
    if (system(cmd) != 0) fprintf(stderr, "couldn't clean up %s\n", real);
    return TEST_EXIT();
}

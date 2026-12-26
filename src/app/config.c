#include "app/config.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_CONFIG (64u * 1024u)
#define MAX_VALUE  512u

static const char *env(const char *name) {
    const char *v = name ? getenv(name) : NULL;
    return v && *v ? v : NULL;
}

/* Overwrite bytes before freeing them: they may have held a key. */
static void wipe(void *p, size_t n) {
    volatile unsigned char *v = p;
    while (p && n--)
        *v++ = 0;
}

static void wipe_buf(buf *b) {
    wipe(b->data, b->cap);
    buf_clear(b);
}

/* Keys are one printable, non-space token. Reject anything else so a pasted
   newline or control character can't end up mangling the config file. */
static bool valid_value(str v) {
    if (!v.n || v.n > MAX_VALUE) return false;
    for (size_t i = 0; i < v.n; i++) {
        unsigned char c = (unsigned char)v.p[i];
        if (c <= 0x20 || c >= 0x7f) return false;
    }
    return true;
}

static void load_key(const char *name, key_binding *binding) {
    buf value = {0};
    if (!config_file_read(name, &value)) {
        buf_free(&value);
        return;
    }
    key_binding parsed;
    if (keymap_parse(buf_str(&value), &parsed)) {
        *binding = parsed;
    } else {
        fprintf(stderr, "dsk: %s=%.*s in the config file isn't a key; keeping the default\n", name,
                (int)value.len, value.data);
    }
    buf_free(&value);
}

void config_load(dsk_config *cfg) {
    *cfg = (dsk_config){
        .model = LLM_DEFAULT_MODEL, .thinking = LLM_THINK_DEFAULT, .motion = true, .tips = true};
    if (env("DSK_MODEL")) cfg->model = env("DSK_MODEL");
    if (env("DSK_REDUCE_MOTION")) cfg->motion = false;
    if (env("DSK_NO_TIPS")) cfg->tips = false;
    cfg->key_new = (key_binding){.key = KEY_CHAR, .cp = 'o', .mods = MOD_CTRL};
    cfg->key_next = (key_binding){.key = KEY_CHAR, .cp = 'n', .mods = MOD_ALT};
    cfg->key_prev = (key_binding){.key = KEY_CHAR, .cp = 'p', .mods = MOD_ALT};
    cfg->key_pick = (key_binding){.key = KEY_CHAR, .cp = 't', .mods = MOD_CTRL};
    load_key("key_new", &cfg->key_new);
    load_key("key_next", &cfg->key_next);
    load_key("key_prev", &cfg->key_prev);
    load_key("key_pick", &cfg->key_pick);
}

/* ---- the config file ---------------------------------------------------------- */

bool config_file_path(buf *out) {
    buf_clear(out);
    if (env("XDG_CONFIG_HOME"))
        buf_printf(out, "%s/dsk", env("XDG_CONFIG_HOME"));
    else if (env("HOME"))
        buf_printf(out, "%s/.config/dsk", env("HOME"));
    else
        return false;
    buf_puts(out, "/config");
    return true;
}

static str trim(str s) {
    while (s.n && (s.p[0] == ' ' || s.p[0] == '\t')) {
        s.p++;
        s.n--;
    }
    while (s.n && (s.p[s.n - 1] == ' ' || s.p[s.n - 1] == '\t' || s.p[s.n - 1] == '\r'))
        s.n--;
    return s;
}

/* A line's `name = value`, if its name matches. Blank lines and # comments don't. */
static bool entry_line(str line, const char *name, str *value) {
    line = trim(line);
    if (!line.n || line.p[0] == '#') return false;
    const char *eq = memchr(line.p, '=', line.n);
    if (!eq) return false;
    size_t at = (size_t)(eq - line.p);
    str key = trim(str_sub(line, 0, at));
    if (key.n != strlen(name) || memcmp(key.p, name, key.n) != 0) return false;
    *value = trim(str_sub(line, at + 1, line.n));
    return true;
}

/* Open the config file, refusing anything that isn't a private regular file of ours. */
static int open_private(const char *path, buf *why) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        if (why) {
            if (errno == ELOOP)
                buf_printf(why, "%s: it's a symbolic link", path);
            else if (errno != ENOENT)
                buf_printf(why, "couldn't open %s: %s", path, strerror(errno));
        }
        return -1;
    }
    struct stat st;
    const char *bad = NULL;
    if (fstat(fd, &st) != 0)
        bad = strerror(errno);
    else if (!S_ISREG(st.st_mode))
        bad = "it isn't a regular file";
    else if (st.st_uid != geteuid())
        bad = "it isn't owned by you";
    else if ((st.st_mode & 0077) != 0)
        bad = "other users can access it; chmod 600 it";
    else if (st.st_size < 0 || (uint64_t)st.st_size > MAX_CONFIG)
        bad = "it's too large";
    if (bad) {
        if (why) buf_printf(why, "%s: %s", path, bad);
        close(fd);
        return -1;
    }
    return fd;
}

static bool read_config(const char *path, buf *out, buf *why) {
    int fd = open_private(path, why);
    if (fd < 0) return false;
    bool ok = true;
    for (;;) {
        char chunk[4096];
        ssize_t n = read(fd, chunk, sizeof(chunk));
        if (n < 0) {
            if (errno == EINTR) continue;
            if (why) buf_printf(why, "%s: %s", path, strerror(errno));
            ok = false;
            break;
        }
        if (n == 0) break;
        if (out->len + (size_t)n > MAX_CONFIG) {
            if (why) buf_printf(why, "%s: it's too large", path);
            ok = false;
            break;
        }
        buf_append(out, chunk, (size_t)n);
    }
    close(fd);
    return ok;
}

bool config_file_read(const char *name, buf *out) {
    buf_clear(out);
    if (!name || !*name) return false;
    buf path = {0};
    if (!config_file_path(&path)) {
        buf_free(&path);
        return false;
    }
    buf content = {0};
    bool ok = read_config(path.data, &content, NULL);
    buf_free(&path);
    bool found = false;
    if (ok) {
        str data = buf_str(&content);
        for (size_t i = 0; i < data.n;) {
            size_t end = i;
            while (end < data.n && data.p[end] != '\n')
                end++;
            str value;
            if (entry_line(str_sub(data, i, end), name, &value) && valid_value(value)) {
                buf_clear(out);
                buf_append(out, value.p, value.n);
                found = true;
                break;
            }
            i = end + 1;
        }
    }
    wipe_buf(&content);
    buf_free(&content);
    return found;
}

static bool make_parents(const char *file, buf *err) {
    const char *slash = strrchr(file, '/');
    if (!slash || slash == file) return true;
    buf dir = {0};
    buf_append(&dir, file, (size_t)(slash - file));
    for (size_t i = 1; i < dir.len; i++) {
        if (dir.data[i] != '/') continue;
        dir.data[i] = '\0';
        bool ok = mkdir(dir.data, 0700) == 0 || errno == EEXIST;
        int e = errno;
        dir.data[i] = '/';
        if (!ok) {
            buf_printf(err, "couldn't create %s: %s", dir.data, strerror(e));
            buf_free(&dir);
            return false;
        }
    }
    if (mkdir(dir.data, 0700) != 0 && errno != EEXIST) {
        buf_printf(err, "couldn't create %s: %s", dir.data, strerror(errno));
        buf_free(&dir);
        return false;
    }
    buf_free(&dir);
    return true;
}

/* Write the whole file to a private temporary file beside it, then rename it in. */
static bool write_private(const char *path, str content, buf *err) {
    if (!make_parents(path, err)) return false;
    buf tmp = {0};
    buf_printf(&tmp, "%s.tmp.XXXXXX", path);
    int fd = mkstemp(tmp.data);
    if (fd < 0) {
        buf_printf(err, "couldn't create %s: %s", tmp.data, strerror(errno));
        buf_free(&tmp);
        return false;
    }
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    int failed = 0;
    if (fchmod(fd, 0600) != 0) failed = errno;
    for (size_t off = 0; !failed && off < content.n;) {
        ssize_t n = write(fd, content.p + off, content.n - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            failed = errno;
            break;
        }
        if (n == 0) {
            failed = EIO;
            break;
        }
        off += (size_t)n;
    }
    if (!failed && fsync(fd) != 0) failed = errno;
    if (close(fd) != 0 && !failed) failed = errno;
    if (!failed && rename(tmp.data, path) != 0) failed = errno;
    if (failed) {
        buf_printf(err, "couldn't save %s: %s", path, strerror(failed));
        unlink(tmp.data);
    }
    buf_free(&tmp);
    return !failed;
}

bool config_file_write(const char *name, const char *value, buf *err) {
    if (!name || !*name || !value || !valid_value(str_from(value))) {
        buf_puts(err, "the value isn't a valid setting");
        return false;
    }
    buf path = {0};
    if (!config_file_path(&path)) {
        buf_puts(err, "no config directory (set HOME or XDG_CONFIG_HOME)");
        buf_free(&path);
        return false;
    }
    buf old = {0};
    read_config(path.data, &old, NULL); /* an unreadable old file is simply replaced */
    buf out = {0};
    bool replaced = false;
    str data = buf_str(&old);
    for (size_t i = 0; i < data.n;) {
        size_t end = i;
        while (end < data.n && data.p[end] != '\n')
            end++;
        str line = str_sub(data, i, end);
        str ignored;
        if (entry_line(line, name, &ignored)) {
            if (!replaced) {
                buf_printf(&out, "%s=%s\n", name, value);
                replaced = true;
            }
        } else {
            buf_append(&out, line.p, line.n);
            if (end < data.n || line.n) buf_putc(&out, '\n');
        }
        i = end + 1;
    }
    if (!replaced) {
        if (!out.len) buf_puts(&out, "# dsk settings. Keep this file private (chmod 600).\n");
        buf_printf(&out, "%s=%s\n", name, value);
    }
    bool ok = write_private(path.data, buf_str(&out), err);
    wipe_buf(&old);
    wipe_buf(&out);
    buf_free(&old);
    buf_free(&out);
    buf_free(&path);
    return ok;
}

/* ---- provider settings -------------------------------------------------------- */

static buf g_file_key; /* the key last read from the config file */
static char *g_session_name;
static char *g_session_key;

void config_remember_key(const llm_provider *p, const char *key) {
    if (g_session_key) {
        wipe(g_session_key, strlen(g_session_key));
        free(g_session_key);
        g_session_key = NULL;
    }
    free(g_session_name);
    g_session_name = NULL;
    if (!p || !p->key_env || !key || !*key) return;
    g_session_name = xstrndup(p->key_env, strlen(p->key_env));
    g_session_key = xstrndup(key, strlen(key));
}

bool config_save_key(const llm_provider *p, const char *key, buf *err) {
    if (!p || !p->key_env) {
        buf_puts(err, "the provider has no key setting");
        return false;
    }
    return config_file_write(p->key_env, key, err);
}

llm_config config_provider(const llm_provider *p) {
    const char *key = env(p->key_env);
    if (!key && g_session_name && g_session_key && !strcmp(g_session_name, p->key_env))
        key = g_session_key;
    if (!key) {
        wipe_buf(&g_file_key);
        if (config_file_read(p->key_env, &g_file_key)) key = g_file_key.data;
    }
    return (llm_config){.api_key = key, .base_url = env(p->url_env)};
}

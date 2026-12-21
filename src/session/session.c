#include "session/session.h"

#include "core/vec.h"
#include "yyjson.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#define VERSION     1
#define TITLE_BYTES 100
#define SCAN_BYTES  (64u * 1024u) /* how far into a file to look for its title */
#define MAX_FILE    (512u << 20)

struct session {
    char *dir;
    char *path;
    char *cwd;
    char *model;
    char id[40];
    int fd;       /* -1 until there's something to write */
    size_t saved; /* history messages already written; the system prompt counts as saved */
    char error[160];
};

/* ---- places ----------------------------------------------------------------- */

static const char *env(const char *name) {
    const char *v = getenv(name);
    return v && *v ? v : NULL;
}

static bool data_home(buf *out) {
    if (env("DSK_HOME")) {
        buf_puts(out, env("DSK_HOME"));
    } else if (env("XDG_DATA_HOME")) {
        buf_printf(out, "%s/dsk", env("XDG_DATA_HOME"));
    } else if (env("HOME")) {
        buf_printf(out, "%s/.local/share/dsk", env("HOME"));
    } else {
        return false;
    }
    return true;
}

bool session_dir(const char *cwd, buf *out) {
    buf_clear(out);
    if (!data_home(out)) return false;
    char real[PATH_MAX];
    if (!realpath(cwd ? cwd : ".", real)) snprintf(real, sizeof(real), "%s", cwd ? cwd : ".");
    buf_puts(out, "/sessions/");
    for (const char *p = real; *p; p++) /* one folder per project: /a/b -> -a-b */
        buf_putc(out, *p == '/' ? '-' : *p);
    return true;
}

static bool make_dirs(char *path) {
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        bool ok = mkdir(path, 0700) == 0 || errno == EEXIST;
        *p = '/';
        if (!ok) return false;
    }
    return mkdir(path, 0700) == 0 || errno == EEXIST;
}

/* A session file or folder is ours, regular, and closed to other users. */
static bool private_file(int fd, struct stat *st, buf *why) {
    if (fstat(fd, st) != 0) {
        if (why) buf_printf(why, "%s", strerror(errno));
        return false;
    }
    const char *bad = NULL;
    if (!S_ISREG(st->st_mode))
        bad = "it isn't a regular file";
    else if (st->st_uid != geteuid())
        bad = "it isn't owned by you";
    else if ((st->st_mode & 0077) != 0)
        bad = "other users can access it; chmod 600 it";
    if (bad) {
        if (why) buf_puts(why, bad);
        return false;
    }
    return true;
}

/* A folder that exists must be ours and private. A missing one is fine. */
static bool private_dir(const char *path, buf *why) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        if (errno == ENOENT) return true;
        if (why) buf_printf(why, "%s", strerror(errno));
        return false;
    }
    const char *bad = NULL;
    if (S_ISLNK(st.st_mode))
        bad = "it's a symbolic link";
    else if (!S_ISDIR(st.st_mode))
        bad = "it isn't a directory";
    else if (st.st_uid != geteuid())
        bad = "it isn't owned by you";
    else if ((st.st_mode & 0077) != 0)
        bad = "other users can access it; chmod 700 it";
    if (bad) {
        if (why) buf_puts(why, bad);
        return false;
    }
    return true;
}

static void new_id(char *out, size_t size) {
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char stamp[20];
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm);
    unsigned rnd = (unsigned)getpid() ^ (unsigned)now;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        unsigned char b[2];
        if (read(fd, b, sizeof(b)) == (ssize_t)sizeof(b)) rnd = (unsigned)(b[0] << 8 | b[1]);
        close(fd);
    }
    snprintf(out, size, "%s-%04x", stamp, rnd & 0xFFFFu);
}

/* ---- writing ------------------------------------------------------------------ */

static void set_error(session *s, const char *what) {
    if (!s->error[0]) snprintf(s->error, sizeof(s->error), "%s: %s", what, strerror(errno));
}

static void set_error_msg(session *s, const char *msg) {
    if (!s->error[0]) snprintf(s->error, sizeof(s->error), "%s", msg);
}

/* One writev so the record and its newline land together. */
static bool write_line(int fd, const char *p, size_t n) {
    const char nl = '\n';
    struct iovec iov[2] = {{(void *)p, n}, {(void *)&nl, 1}};
    int count = 2;
    while (count > 0) {
        ssize_t k = writev(fd, iov, count);
        if (k < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        size_t done = (size_t)k;
        while (count > 0 && done >= iov[0].iov_len) {
            done -= iov[0].iov_len;
            iov[0] = iov[1];
            count--;
        }
        if (count > 0) {
            iov[0].iov_base = (char *)iov[0].iov_base + done;
            iov[0].iov_len -= done;
        }
    }
    return true;
}

/* Append one record as one line, in one write: whole or (on a crash) torn, never interleaved. */
static void write_record(session *s, yyjson_mut_doc *doc);

static void write_header(session *s) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, o);
    yyjson_mut_obj_add_str(doc, o, "type", "session");
    yyjson_mut_obj_add_int(doc, o, "version", VERSION);
    yyjson_mut_obj_add_str(doc, o, "id", s->id);
    yyjson_mut_obj_add_str(doc, o, "cwd", s->cwd);
    yyjson_mut_obj_add_str(doc, o, "model", s->model);
    yyjson_mut_obj_add_int(doc, o, "time", (int64_t)time(NULL));
    write_record(s, doc);
}

static bool ensure_open(session *s) {
    if (s->fd >= 0) return true;
    if (s->error[0] || !s->dir) return false;
    if (!make_dirs(s->dir)) {
        set_error(s, "couldn't make the sessions folder");
        return false;
    }
    buf why = {0}, msg = {0};
    if (!private_dir(s->dir, &why)) {
        buf_printf(&msg, "the sessions folder isn't private: %.*s", (int)why.len, why.data);
        set_error_msg(s, msg.data);
        buf_free(&why);
        buf_free(&msg);
        return false;
    }
    int fd = open(s->path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        set_error(s, "couldn't create the session file");
        buf_free(&why);
        return false;
    }
    struct stat st;
    if (!private_file(fd, &st, &why)) {
        close(fd);
        buf_printf(&msg, "the session file isn't private: %.*s", (int)why.len, why.data);
        set_error_msg(s, msg.data);
        buf_free(&why);
        buf_free(&msg);
        return false;
    }
    buf_free(&why);
    buf_free(&msg);
    s->fd = fd;
    write_header(s);
    return true;
}

static void write_record(session *s, yyjson_mut_doc *doc) {
    size_t len = 0;
    char *json = yyjson_mut_write(doc, 0, &len);
    yyjson_mut_doc_free(doc);
    if (!json) die("out of memory");
    if (s->fd >= 0 || ensure_open(s))
        if (!write_line(s->fd, json, len)) set_error(s, "couldn't save the session");
    free(json);
}

static const char *role_name(llm_role r) {
    switch (r) {
    case LLM_SYSTEM: return "system";
    case LLM_USER: return "user";
    case LLM_ASSISTANT: return "assistant";
    case LLM_TOOL: return "tool";
    }
    return "user";
}

static void add_opt(yyjson_mut_doc *doc, yyjson_mut_val *o, const char *key, const char *v) {
    if (v) yyjson_mut_obj_add_str(doc, o, key, v);
}

static void write_message(session *s, const llm_message *m) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, o);
    yyjson_mut_obj_add_str(doc, o, "type", "message");
    yyjson_mut_obj_add_str(doc, o, "role", role_name(m->role));
    add_opt(doc, o, "content", m->content);
    add_opt(doc, o, "reasoning", m->reasoning);
    if (m->ntool_calls) {
        yyjson_mut_val *calls = yyjson_mut_obj_add_arr(doc, o, "tool_calls");
        for (size_t i = 0; i < m->ntool_calls; i++) {
            yyjson_mut_val *c = yyjson_mut_arr_add_obj(doc, calls);
            add_opt(doc, c, "id", m->tool_calls[i].id);
            add_opt(doc, c, "name", m->tool_calls[i].name);
            add_opt(doc, c, "arguments", m->tool_calls[i].arguments);
        }
    }
    add_opt(doc, o, "tool_call_id", m->tool_call_id);
    add_opt(doc, o, "summary", m->summary);
    if (m->is_error) yyjson_mut_obj_add_bool(doc, o, "error", true);
    yyjson_mut_obj_add_int(doc, o, "time", (int64_t)time(NULL));
    write_record(s, doc);
}

/* ---- reading ------------------------------------------------------------------ */

static char *json_dup(yyjson_val *obj, const char *key) {
    yyjson_val *v = yyjson_obj_get(obj, key);
    return yyjson_is_str(v) ? xstrndup(yyjson_get_str(v), yyjson_get_len(v)) : NULL;
}

static bool parse_role(const char *name, llm_role *out) {
    static const char *const NAMES[] = {"system", "user", "assistant", "tool"};
    for (int i = 0; i < 4; i++) {
        if (name && !strcmp(name, NAMES[i])) {
            *out = (llm_role)i;
            return true;
        }
    }
    return false;
}

static bool parse_message(yyjson_val *o, llm_message *m) {
    *m = (llm_message){0};
    if (!parse_role(yyjson_get_str(yyjson_obj_get(o, "role")), &m->role)) return false;
    m->content = json_dup(o, "content");
    m->reasoning = json_dup(o, "reasoning");
    m->tool_call_id = json_dup(o, "tool_call_id");
    m->summary = json_dup(o, "summary");
    m->is_error = yyjson_get_bool(yyjson_obj_get(o, "error"));
    yyjson_val *calls = yyjson_obj_get(o, "tool_calls");
    size_t n = yyjson_arr_size(calls);
    if (n) {
        m->tool_calls = xcalloc(n, sizeof(llm_tool_call));
        size_t i, max;
        yyjson_val *c;
        yyjson_arr_foreach(calls, i, max, c) {
            m->tool_calls[m->ntool_calls++] = (llm_tool_call){
                .id = json_dup(c, "id"),
                .name = json_dup(c, "name"),
                .arguments = json_dup(c, "arguments"),
            };
        }
    }
    return true;
}

static bool read_file(const char *path, size_t limit, buf *out, struct stat *st_out, buf *why) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        if (why) {
            if (errno == ELOOP)
                buf_puts(why, "it's a symbolic link");
            else
                buf_printf(why, "%s", strerror(errno));
        }
        return false;
    }
    struct stat st;
    if (!private_file(fd, &st, why)) {
        close(fd);
        return false;
    }
    if (st_out) *st_out = st;
    char chunk[16384];
    ssize_t n;
    while (out->len < limit && (n = read(fd, chunk, sizeof(chunk))) != 0) {
        if (n < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            close(fd);
            if (why) buf_printf(why, "%s", strerror(e));
            return false;
        }
        buf_append(out, chunk, MIN((size_t)n, limit - out->len));
    }
    close(fd);
    return true;
}

typedef void (*record_fn)(yyjson_val *rec, const char *type, void *ud);

/* Call `fn` for each record that parses; a line that doesn't is skipped. */
static void each_record(str text, record_fn fn, void *ud) {
    size_t start = 0;
    for (size_t i = 0; i <= text.n; i++) {
        if (i < text.n && text.p[i] != '\n') continue;
        if (i > start) {
            yyjson_doc *doc = yyjson_read(text.p + start, i - start, 0);
            yyjson_val *rec = yyjson_doc_get_root(doc);
            const char *type = yyjson_get_str(yyjson_obj_get(rec, "type"));
            if (type) fn(rec, type, ud);
            yyjson_doc_free(doc);
        }
        start = i + 1;
    }
}

VEC_DECLARE(llm_message_vec, llm_message);

typedef struct {
    session_data *d;
    llm_message_vec messages;
} loader;

static void load_record(yyjson_val *rec, const char *type, void *ud) {
    loader *l = ud;
    session_data *d = l->d;
    if (!strcmp(type, "message")) {
        llm_message m;
        if (!parse_message(rec, &m)) return;
        llm_message_vec_push(&l->messages, m);
        d->n = l->messages.n;
    } else if (!strcmp(type, "compact")) {
        char *summary = json_dup(rec, "summary");
        if (!summary) return;
        free(d->summary);
        d->summary = summary;
        d->context_from = l->messages.n;
    } else if (!strcmp(type, "session") || !strcmp(type, "model")) {
        const char *model = yyjson_get_str(yyjson_obj_get(rec, "model"));
        if (model) snprintf(d->model, sizeof(d->model), "%s", model);
    }
}

void session_parse(str text, session_data *data) {
    memset(data, 0, sizeof(*data));
    loader l = {.d = data};
    each_record(text, load_record, &l);
    data->messages = l.messages.items;
    data->n = l.messages.n;
}

void session_data_free(session_data *d) {
    for (size_t i = 0; i < d->n; i++)
        llm_message_free(&d->messages[i]);
    free(d->messages);
    free(d->summary);
    memset(d, 0, sizeof(*d));
}

/* ---- sessions -------------------------------------------------------------------- */

static session *alloc_session(const char *cwd, const char *model, const char *id) {
    session *s = xcalloc(1, sizeof(*s));
    s->fd = -1;
    s->saved = 1;
    char real[PATH_MAX];
    if (!realpath(cwd ? cwd : ".", real)) snprintf(real, sizeof(real), "%s", cwd ? cwd : ".");
    s->cwd = xstrndup(real, strlen(real));
    s->model = xstrndup(model ? model : "", model ? strlen(model) : 0);
    snprintf(s->id, sizeof(s->id), "%s", id);
    buf dir = {0};
    if (session_dir(cwd, &dir)) {
        buf path = {0};
        buf_printf(&path, "%s/%s.jsonl", dir.data, s->id);
        s->dir = dir.data;
        s->path = path.data;
    } else {
        snprintf(s->error, sizeof(s->error), "there's no home folder to save sessions in");
    }
    return s;
}

session *session_new(const char *cwd, const char *model) {
    char id[40];
    new_id(id, sizeof(id));
    return alloc_session(cwd, model, id);
}

static bool is_session_file(const char *name, size_t *stem) {
    size_t n = strlen(name);
    if (n <= 6 || strcmp(name + n - 6, ".jsonl") != 0 || name[0] == '.') return false;
    *stem = n - 6;
    return true;
}

session *session_open(const char *cwd, const char *id, session_data *data, buf *err) {
    memset(data, 0, sizeof(*data));
    buf dir = {0};
    if (!session_dir(cwd, &dir)) {
        buf_puts(err, "there's no home folder to keep sessions in");
        buf_free(&dir);
        return NULL;
    }
    buf why = {0};
    if (!private_dir(dir.data, &why)) {
        buf_printf(err, "the sessions folder isn't private: %.*s", (int)why.len, why.data);
        buf_free(&why);
        buf_free(&dir);
        return NULL;
    }
    buf_free(&why);
    /* find it: the whole id, or the one id that starts this way */
    char found[40] = "";
    int matches = 0;
    size_t want = strlen(id);
    DIR *d = opendir(dir.data);
    for (struct dirent *e; d && (e = readdir(d));) {
        size_t stem;
        if (!is_session_file(e->d_name, &stem) || stem >= sizeof(found)) continue;
        if (stem == want && !strncmp(e->d_name, id, want)) { /* exact wins outright */
            snprintf(found, sizeof(found), "%.*s", (int)stem, e->d_name);
            matches = 1;
            break;
        }
        if (want && want < stem && !strncmp(e->d_name, id, want)) {
            snprintf(found, sizeof(found), "%.*s", (int)stem, e->d_name);
            matches++;
        }
    }
    if (d) closedir(d);
    buf_free(&dir);
    if (matches != 1) {
        buf_printf(err,
                   matches ? "more than one session starts with \"%s\""
                           : "there's no session \"%s\" for this folder",
                   id);
        return NULL;
    }

    session *s = alloc_session(cwd, NULL, found);
    buf text = {0};
    struct stat st;
    if (!read_file(s->path, MAX_FILE, &text, &st, &why)) {
        buf_printf(err, "couldn't read session %s: %.*s", found, (int)why.len, why.data);
        buf_free(&why);
        buf_free(&text);
        session_close(s);
        return NULL;
    }
    buf_free(&why);
    session_parse(buf_str(&text), data);
    buf_free(&text);
    free(s->model);
    s->model = xstrndup(data->model, strlen(data->model));
    s->fd = open(s->path, O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW);
    if (s->fd < 0) {
        if (errno == ELOOP)
            set_error_msg(s, "couldn't open the session to add to it: it's a symbolic link");
        else
            set_error(s, "couldn't open the session to add to it");
    } else if (!private_file(s->fd, &st, &why)) {
        buf msg = {0};
        buf_printf(&msg, "couldn't add to the session: %.*s", (int)why.len, why.data);
        close(s->fd);
        s->fd = -1;
        set_error_msg(s, msg.data);
        buf_free(&msg);
    }
    buf_free(&why);
    return s;
}

void session_close(session *s) {
    if (!s) return;
    if (s->fd >= 0) close(s->fd);
    free(s->dir);
    free(s->path);
    free(s->cwd);
    free(s->model);
    free(s);
}

const char *session_id(const session *s) {
    return s->id;
}

const char *session_error(const session *s) {
    return s->error[0] ? s->error : NULL;
}

void session_follow(session *s, const llm_message *history, size_t n) {
    if (n < s->saved) s->saved = n; /* the agent took back a message it hadn't kept */
    for (size_t i = MAX(s->saved, 1); i < n; i++)
        if (history[i].role != LLM_SYSTEM) write_message(s, &history[i]);
    s->saved = n;
}

void session_mark_saved(session *s, size_t n) {
    s->saved = n;
}

void session_compacted(session *s, const char *summary, size_t n) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, o);
    yyjson_mut_obj_add_str(doc, o, "type", "compact");
    yyjson_mut_obj_add_str(doc, o, "summary", summary ? summary : "");
    yyjson_mut_obj_add_int(doc, o, "time", (int64_t)time(NULL));
    write_record(s, doc);
    s->saved = n;
}

void session_model(session *s, const char *model) {
    if (!model || !strcmp(model, s->model)) return;
    free(s->model);
    s->model = xstrndup(model, strlen(model));
    if (s->fd < 0) return; /* the header will say */
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, o);
    yyjson_mut_obj_add_str(doc, o, "type", "model");
    yyjson_mut_obj_add_str(doc, o, "model", model);
    yyjson_mut_obj_add_int(doc, o, "time", (int64_t)time(NULL));
    write_record(s, doc);
}

/* ---- listing ---------------------------------------------------------------------- */

/* One line of at most TITLE_BYTES, whitespace runs folded to a space. */
static void make_title(const char *text, char *out, size_t size) {
    buf b = {0};
    bool space = false;
    for (const char *p = text; *p && b.len < TITLE_BYTES + 8; p++) {
        if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
            space = b.len > 0;
            continue;
        }
        if (space) buf_putc(&b, ' ');
        space = false;
        buf_putc(&b, *p);
    }
    str t = buf_str(&b);
    if (t.n > TITLE_BYTES) {
        size_t cut = TITLE_BYTES;
        while (cut && ((unsigned char)t.p[cut] & 0xC0) == 0x80) /* not mid-character */
            cut--;
        snprintf(out, size, "%.*s…", (int)cut, t.p);
    } else {
        snprintf(out, size, "%.*s", (int)t.n, t.p ? t.p : "");
    }
    buf_free(&b);
}

typedef struct {
    session_info *info;
    bool have_title;
} titler;

static void title_record(yyjson_val *rec, const char *type, void *ud) {
    titler *t = ud;
    if (t->have_title || strcmp(type, "message") != 0) return;
    const char *role = yyjson_get_str(yyjson_obj_get(rec, "role"));
    if (!role || strcmp(role, "user") != 0) return;
    const char *content = yyjson_get_str(yyjson_obj_get(rec, "content"));
    if (!content) return;
    make_title(content, t->info->title, sizeof(t->info->title));
    t->have_title = true;
}

static int newest_first(const void *a, const void *b) {
    const session_info *x = a, *y = b;
    if (x->updated != y->updated) return x->updated < y->updated ? 1 : -1;
    return strcmp(y->id, x->id);
}

VEC_DECLARE(session_info_vec, session_info);

size_t session_list(const char *cwd, session_info **out) {
    *out = NULL;
    buf dir = {0};
    if (!session_dir(cwd, &dir)) {
        buf_free(&dir);
        return 0;
    }
    buf why = {0};
    if (!private_dir(dir.data, &why)) {
        buf_free(&why);
        buf_free(&dir);
        return 0;
    }
    buf_free(&why);
    session_info_vec found = {0};
    DIR *d = opendir(dir.data);
    for (struct dirent *e; d && (e = readdir(d));) {
        size_t stem;
        if (!is_session_file(e->d_name, &stem) || stem >= sizeof(found.items[0].id)) continue;
        buf path = {0};
        buf_printf(&path, "%s/%s", dir.data, e->d_name);
        struct stat st;
        buf head = {0};
        if (read_file(path.data, SCAN_BYTES, &head, &st, NULL)) {
            session_info info = {.updated = st.st_mtime};
            snprintf(info.id, sizeof(info.id), "%.*s", (int)stem, e->d_name);
            titler t = {&info, false};
            each_record(buf_str(&head), title_record, &t);
            if (t.have_title) /* a session that never got a word in isn't worth listing */
                session_info_vec_push(&found, info);
        }
        buf_free(&head);
        buf_free(&path);
    }
    if (d) closedir(d);
    buf_free(&dir);
    if (found.n) qsort(found.items, found.n, sizeof(*found.items), newest_first);
    *out = found.items;
    return found.n;
}

void session_age(time_t then, time_t now, char *out, size_t size) {
    long d = (long)(now - then);
    if (d < 60) {
        snprintf(out, size, "just now");
    } else if (d < 3600) {
        snprintf(out, size, "%ldm ago", d / 60);
    } else if (d < 86400) {
        snprintf(out, size, "%ldh ago", d / 3600);
    } else if (d < 2 * 86400) {
        snprintf(out, size, "yesterday");
    } else if (d < 7 * 86400) {
        snprintf(out, size, "%ldd ago", d / 86400);
    } else {
        struct tm a, b;
        localtime_r(&then, &a);
        localtime_r(&now, &b);
        strftime(out, size, a.tm_year == b.tm_year ? "%e %b" : "%e %b %Y", &a);
        if (out[0] == ' ') memmove(out, out + 1, strlen(out));
    }
}

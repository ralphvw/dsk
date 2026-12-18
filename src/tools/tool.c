#include "core/utf8.h"
#include "tools/internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_FILE_BYTES (16u << 20)

static const tool_def *const TOOLS[] = {&TOOL_READ_FILE, &TOOL_EDIT_FILE, &TOOL_WRITE_FILE,
                                        &TOOL_GLOB,      &TOOL_GREP,      &TOOL_BASH};

/* ---- definitions ----------------------------------------------------------- */

const tool_spec *tool_specs(size_t *n) {
    static tool_spec specs[ARRAY_LEN(TOOLS)];
    if (!specs[0].name) {
        for (size_t i = 0; i < ARRAY_LEN(TOOLS); i++)
            specs[i] = (tool_spec){TOOLS[i]->name, TOOLS[i]->description, TOOLS[i]->schema};
    }
    *n = ARRAY_LEN(TOOLS);
    return specs;
}

void tool_describe(str name, str args, char verb[16], buf *subject) {
    static const struct {
        const char *name, *verb, *arg;
    } HEADS[] = {
        {"read_file", "Read", "path"},   {"edit_file", "Edit", "path"},
        {"write_file", "Write", "path"}, {"glob", "Find", "pattern"},
        {"grep", "Search", "pattern"},   {"bash", "Run", "command"},
    };
    buf_clear(subject);
    snprintf(verb, 16, "Use");
    const char *arg = NULL;
    for (size_t i = 0; i < ARRAY_LEN(HEADS); i++) {
        if (str_eq(name, str_from(HEADS[i].name))) {
            snprintf(verb, 16, "%s", HEADS[i].verb);
            arg = HEADS[i].arg;
        }
    }
    yyjson_doc *doc = arg ? yyjson_read(args.p, args.n, 0) : NULL;
    yyjson_val *v = yyjson_obj_get(yyjson_doc_get_root(doc), arg ? arg : "");
    if (yyjson_is_str(v))
        buf_append(subject, yyjson_get_str(v), yyjson_get_len(v));
    else
        buf_append_str(subject, name);
    yyjson_doc_free(doc);
}

/* ---- jobs ------------------------------------------------------------------ */

static tool_job *job_new(const tool_env *env) {
    tool_job *job = xcalloc(1, sizeof(*job));
    job->env = *env;
    return job;
}

/* Everything the model sees must be valid UTF-8. */
static void seal(tool_job *job) {
    if (utf8_valid(buf_str(&job->result.output)) && utf8_valid(buf_str(&job->result.detail)))
        return;
    buf clean = {0};
    utf8_sanitize(buf_str(&job->result.output), &clean);
    buf_free(&job->result.output);
    job->result.output = clean;
    buf detail = {0};
    utf8_sanitize(buf_str(&job->result.detail), &detail);
    buf_free(&job->result.detail);
    job->result.detail = detail;
}

bool tool_fail(tool_job *job, const char *fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    job->result.is_error = true;
    buf_clear(&job->result.output);
    buf_puts(&job->result.output, msg);
    if (!job->result.summary.len) buf_puts(&job->result.summary, msg);
    job->finished = true;
    seal(job);
    return false;
}

tool_job *tool_prepare(const tool_env *env, str name, str args_json) {
    tool_job *job = job_new(env);
    for (size_t i = 0; i < ARRAY_LEN(TOOLS); i++)
        if (str_eq(name, str_from(TOOLS[i]->name))) job->def = TOOLS[i];
    if (!job->def) {
        snprintf(job->plan.verb, sizeof(job->plan.verb), "Use");
        buf_append_str(&job->plan.subject, name);
        tool_fail(job, "There is no tool named \"%.*s\".", (int)MIN(name.n, 64), name.p);
        return job;
    }
    snprintf(job->plan.verb, sizeof(job->plan.verb), "%s", job->def->name);
    if (!args_json.n) args_json = S("{}");
    yyjson_read_err err;
    job->args = yyjson_read_opts((char *)args_json.p, args_json.n, 0, NULL, &err);
    if (!job->args || !yyjson_is_obj(yyjson_doc_get_root(job->args))) {
        tool_fail(job, "The arguments for %s aren't a JSON object (%s).", job->def->name,
                  job->args ? "not an object" : err.msg);
        return job;
    }
    job->def->prepare(job);
    return job;
}

const tool_plan *tool_plan_of(const tool_job *job) {
    return &job->plan;
}
bool tool_finished(const tool_job *job) {
    return job->finished;
}
const tool_result *tool_result_of(const tool_job *job) {
    return &job->result;
}

void tool_finish(tool_job *job) {
    job->finished = true;
    job->running = false;
    seal(job);
    if (job->done) job->done(job, job->ud);
}

static void on_start(loop *l, void *ud) {
    UNUSED(l);
    tool_job *job = ud;
    job->timer = 0;
    if (job->finished) {
        if (job->done) job->done(job, job->ud);
        return;
    }
    job->running = true;
    job->def->run(job);
    /* a synchronous tool is done now; so is an asynchronous one that couldn't start */
    if (!job->def->cancel || (job->finished && job->running)) tool_finish(job);
}

void tool_run(tool_job *job, tool_done_fn done, void *ud) {
    job->done = done;
    job->ud = ud;
    job->timer = loop_timer(job->env.loop, 0, 0, on_start, job);
}

void tool_refuse(tool_job *job, const char *why, const char *summary) {
    loop_cancel(job->env.loop, job->timer);
    job->timer = 0;
    job->done = NULL;
    if (job->running && job->def->cancel) job->def->cancel(job);
    job->running = false;
    if (job->finished) return;
    job->result.is_error = true;
    buf_clear(&job->result.output);
    buf_puts(&job->result.output, why);
    buf_clear(&job->result.summary);
    buf_puts(&job->result.summary, summary);
    job->result.show = TOOL_SHOW_NONE;
    job->finished = true;
}

void tool_cancel(tool_job *job) {
    tool_refuse(job, "Cancelled by the user.", "cancelled");
}

static void plan_free(tool_plan *p) {
    buf_free(&p->subject);
    buf_free(&p->allow_key);
    buf_free(&p->allow_label);
    buf_free(&p->preview);
}

void tool_free(tool_job *job) {
    if (!job) return;
    if (job->running || job->timer) tool_cancel(job);
    if (job->def && job->def->free_state && job->state) job->def->free_state(job->state);
    yyjson_doc_free(job->args);
    plan_free(&job->plan);
    buf_free(&job->result.output);
    buf_free(&job->result.summary);
    buf_free(&job->result.detail);
    free(job);
}

/* ---- arguments --------------------------------------------------------------- */

static yyjson_val *arg(const tool_job *job, const char *key) {
    return job->args ? yyjson_obj_get(yyjson_doc_get_root(job->args), key) : NULL;
}

const char *arg_str(const tool_job *job, const char *key) {
    yyjson_val *v = arg(job, key);
    return yyjson_is_str(v) ? yyjson_get_str(v) : NULL;
}

size_t arg_len(const tool_job *job, const char *key) {
    yyjson_val *v = arg(job, key);
    return yyjson_is_str(v) ? yyjson_get_len(v) : 0;
}

long arg_int(const tool_job *job, const char *key, long fallback) {
    yyjson_val *v = arg(job, key);
    if (yyjson_is_int(v)) return (long)yyjson_get_sint(v);
    if (yyjson_is_real(v)) return (long)yyjson_get_real(v);
    if (yyjson_is_str(v)) { /* models sometimes quote numbers */
        char *end;
        long n = strtol(yyjson_get_str(v), &end, 10);
        if (end != yyjson_get_str(v) && !*end) return n;
    }
    return fallback;
}

bool arg_bool(const tool_job *job, const char *key) {
    yyjson_val *v = arg(job, key);
    if (yyjson_is_bool(v)) return yyjson_get_bool(v);
    if (yyjson_is_str(v)) return !strcmp(yyjson_get_str(v), "true");
    return false;
}

/* ---- paths ------------------------------------------------------------------- */

/* Collapse ".", ".." and repeated slashes in an absolute path, in place. */
static void normalize(buf *path) {
    char *p = path->data;
    size_t n = path->len, out = 0;
    for (size_t i = 0; i < n;) {
        while (i < n && p[i] == '/')
            i++;
        size_t start = i;
        while (i < n && p[i] != '/')
            i++;
        size_t len = i - start;
        if (!len || (len == 1 && p[start] == '.')) continue;
        if (len == 2 && p[start] == '.' && p[start + 1] == '.') {
            while (out > 0 && p[out - 1] != '/')
                out--;
            if (out > 0) out--; /* drop the slash too */
            continue;
        }
        p[out++] = '/';
        memmove(p + out, p + start, len);
        out += len;
    }
    if (!out) p[out++] = '/';
    path->len = out;
    p[out] = '\0';
}

static bool under(str path, str dir) {
    if (str_eq(dir, S("/"))) return true;
    return str_starts_with(path, dir) && (path.n == dir.n || path.p[dir.n] == '/');
}

/* The real location of a path that may not exist yet: resolve its deepest existing parent. */
static void resolve_real(const char *abs, buf *out) {
    char real[PATH_MAX];
    buf tmp = {0};
    buf_puts(&tmp, abs);
    size_t cut = tmp.len;
    while (cut > 0) {
        tmp.data[cut] = '\0';
        if (realpath(tmp.data, real)) {
            buf_puts(out, real);
            if (cut < tmp.len) {
                if (out->len && out->data[out->len - 1] == '/') out->len--;
                buf_append(out, abs + cut, strlen(abs + cut));
            }
            buf_free(&tmp);
            return;
        }
        while (cut > 0 && tmp.data[cut - 1] != '/')
            cut--;
        if (cut > 0) cut--;
    }
    buf_puts(out, abs);
    buf_free(&tmp);
}

bool tool_path(const tool_env *env, const char *raw, buf *abs, buf *shown) {
    buf_clear(abs);
    const char *home = getenv("HOME");
    if (raw[0] == '~' && (raw[1] == '/' || !raw[1]) && home) {
        buf_puts(abs, home);
        buf_puts(abs, raw + 1);
    } else if (raw[0] != '/') {
        buf_puts(abs, env->cwd);
        buf_putc(abs, '/');
        buf_puts(abs, raw);
    } else {
        buf_puts(abs, raw);
    }
    normalize(abs);

    /* inside-ness is decided on real paths, so a symlink can't smuggle a write out */
    buf real = {0}, root = {0};
    resolve_real(abs->data, &real);
    resolve_real(env->cwd, &root);
    bool inside = under(buf_str(&real), buf_str(&root));
    buf_free(&real);
    buf_free(&root);

    if (shown) {
        buf_clear(shown);
        str cwd = str_from(env->cwd), a = buf_str(abs);
        if (under(a, cwd)) {
            str rest = str_sub(a, cwd.n + (str_eq(cwd, S("/")) ? 0 : 1), a.n);
            buf_append_str(shown, rest.n ? rest : S("."));
        } else if (home && under(a, str_from(home))) {
            buf_putc(shown, '~');
            buf_append_str(shown, str_sub(a, strlen(home), a.n));
        } else {
            buf_append_str(shown, a);
        }
    }
    return inside;
}

/* ---- files ------------------------------------------------------------------- */

bool read_file_all(const char *path, buf *out) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) < 0) {
        close(fd);
        return false;
    }
    if (S_ISDIR(st.st_mode)) {
        close(fd);
        errno = EISDIR;
        return false;
    }
    if (st.st_size > (off_t)MAX_FILE_BYTES) {
        close(fd);
        errno = EFBIG;
        return false;
    }
    buf_clear(out);
    buf_reserve(out, (size_t)st.st_size + 1);
    char chunk[65536];
    for (;;) {
        ssize_t n = read(fd, chunk, sizeof(chunk));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            int e = errno;
            close(fd);
            errno = e;
            return false;
        }
        if (n == 0) break;
        buf_append(out, chunk, (size_t)n);
        if (out->len > MAX_FILE_BYTES) {
            close(fd);
            errno = EFBIG;
            return false;
        }
    }
    close(fd);
    if (!out->data) buf_reserve(out, 1); /* an empty file is still a valid, empty buffer */
    return true;
}

static bool mkdirs_for(const char *path) {
    buf dir = {0};
    buf_puts(&dir, path);
    for (size_t i = 1; i < dir.len; i++) {
        if (dir.data[i] != '/') continue;
        dir.data[i] = '\0';
        if (mkdir(dir.data, 0777) < 0 && errno != EEXIST) {
            buf_free(&dir);
            return false;
        }
        dir.data[i] = '/';
    }
    buf_free(&dir);
    return true;
}

bool write_file_atomic(const char *path, str content, buf *err) {
    /* write through a symlink to its target rather than replacing the link */
    char real[PATH_MAX];
    const char *target = realpath(path, real) ? real : path;
    if (!mkdirs_for(target)) {
        buf_printf(err, "couldn't create the folders for it (%s)", strerror(errno));
        return false;
    }
    struct stat st;
    mode_t mode;
    if (stat(target, &st) == 0) {
        mode = st.st_mode & 07777;
    } else {
        mode_t mask = umask(0);
        umask(mask);
        mode = 0666 & ~mask;
    }
    buf tmp = {0};
    buf_printf(&tmp, "%s.dsk-XXXXXX", target);
    int fd = mkstemp(tmp.data);
    if (fd < 0) {
        buf_printf(err, "%s", strerror(errno));
        buf_free(&tmp);
        return false;
    }
    bool ok = true;
    for (size_t off = 0; off < content.n && ok;) {
        ssize_t n = write(fd, content.p + off, content.n - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0)
            ok = false;
        else
            off += (size_t)n;
    }
    if (ok && fchmod(fd, mode) < 0) ok = false;
    if (close(fd) < 0) ok = false;
    if (ok && rename(tmp.data, target) < 0) ok = false;
    if (!ok) {
        buf_printf(err, "%s", strerror(errno));
        unlink(tmp.data);
    }
    buf_free(&tmp);
    return ok;
}

void lang_for_path(const char *path, char out[16]) {
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    out[0] = '\0';
    if (!strcmp(base, "Makefile") || !strcmp(base, "GNUmakefile")) {
        snprintf(out, 16, "make");
        return;
    }
    if (!strcmp(base, "meson.build") || !strcmp(base, "CMakeLists.txt")) {
        snprintf(out, 16, "meson");
        return;
    }
    const char *dot = strrchr(base, '.');
    if (!dot || dot == base || strlen(dot + 1) >= 15) return;
    size_t i = 0;
    for (const char *c = dot + 1; *c; c++)
        out[i++] = (char)tolower((unsigned char)*c);
    out[i] = '\0';
}

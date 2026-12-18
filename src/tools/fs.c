#include "tools/diff.h"
#include "tools/internal.h"

#include <dirent.h>
#include <errno.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define READ_DEFAULT_LINES 2000
#define READ_MAX_LINE      2000 /* bytes of one line shown before it's cut */
#define READ_MAX_OUTPUT    (256u << 10)
#define GLOB_MAX_RESULTS   300
#define GREP_MAX_MATCHES   200
#define GREP_MAX_FILE      (4u << 20)
#define GREP_MAX_LINE      240
#define WALK_MAX_ENTRIES   200000
#define DIFF_CONTEXT       3

/* ---- shared ------------------------------------------------------------------ */

static const char *errno_text(int e, const char *shown) {
    static char msg[512];
    switch (e) {
    case ENOENT: snprintf(msg, sizeof(msg), "%s doesn't exist.", shown); break;
    case EISDIR:
        snprintf(msg, sizeof(msg), "%s is a directory; use glob to list files.", shown);
        break;
    case EFBIG: snprintf(msg, sizeof(msg), "%s is too large to read (over 16 MB).", shown); break;
    case EACCES: snprintf(msg, sizeof(msg), "Permission denied reading %s.", shown); break;
    default: snprintf(msg, sizeof(msg), "Couldn't read %s: %s.", shown, strerror(e)); break;
    }
    return msg;
}

static bool looks_binary(str s) {
    return memchr(s.p, '\0', MIN(s.n, 8000)) != NULL;
}

static size_t count_lines(str s) {
    if (!s.n) return 0;
    size_t n = 0;
    for (size_t i = 0; i < s.n; i++)
        n += s.p[i] == '\n';
    return n + (s.p[s.n - 1] != '\n');
}

/* A path argument resolved; fails the job if it's missing. */
typedef struct {
    buf abs, shown;
    bool inside;
} path_arg;

static bool get_path(tool_job *job, const char *key, const char *fallback, path_arg *out) {
    const char *raw = arg_str(job, key);
    if (!raw || !*raw) raw = fallback;
    if (!raw) return tool_fail(job, "%s needs a \"%s\" argument.", job->def->name, key);
    out->inside = tool_path(&job->env, raw, &out->abs, &out->shown);
    return true;
}

static void path_arg_free(path_arg *p) {
    buf_free(&p->abs);
    buf_free(&p->shown);
}

/* Reads outside the project ask first; a grant covers all of them for the session. */
static void ask_if_outside(tool_job *job, bool inside) {
    if (inside) return;
    job->plan.ask = true;
    buf_puts(&job->plan.allow_key, "read-outside");
    buf_puts(&job->plan.allow_label, "reading outside the project");
}

/* ---- glob matching -------------------------------------------------------------- */

static bool class_match(const char **pp, char c) {
    const char *p = *pp + 1;
    bool negate = *p == '!' || *p == '^';
    if (negate) p++;
    bool hit = false;
    const char *first = p;
    while (*p && (*p != ']' || p == first)) {
        if (p[1] == '-' && p[2] && p[2] != ']') {
            if (c >= p[0] && c <= p[2]) hit = true;
            p += 3;
        } else {
            if (c == *p) hit = true;
            p++;
        }
    }
    if (*p != ']') return false; /* unterminated: treat as no match */
    *pp = p + 1;
    return hit != negate;
}

static bool match_from(const char *p, const char *s, int *budget) {
    if (--*budget < 0) return false; /* pathological patterns give up rather than spin */
    while (*p) {
        if (p[0] == '*' && p[1] == '*' && (p[2] == '/' || !p[2])) {
            p += p[2] ? 3 : 2;
            if (!*p) return true;
            for (const char *t = s;;) {
                if (match_from(p, t, budget)) return true;
                t = strchr(t, '/');
                if (!t) return false;
                t++;
            }
        }
        if (*p == '*') {
            while (*p == '*')
                p++;
            for (const char *t = s;; t++) {
                if (match_from(p, t, budget)) return true;
                if (!*t || *t == '/') return false;
            }
        }
        if (!*s) return false;
        if (*p == '?') {
            if (*s == '/') return false;
        } else if (*p == '[') {
            if (*s == '/' || !class_match(&p, *s)) return false;
            s++;
            continue;
        } else if (*p != *s) {
            return false;
        }
        p++;
        s++;
    }
    return !*s;
}

/*
 * Shell-style matching of a relative path: * and ? stay within a path segment,
 * ** spans any number of them, [abc] is a class. A pattern with no slash
 * matches the file name at any depth, like .gitignore.
 */
bool glob_match(const char *pattern, const char *path) {
    int budget = 100000;
    if (!strchr(pattern, '/')) {
        const char *base = strrchr(path, '/');
        return match_from(pattern, base ? base + 1 : path, &budget);
    }
    if (pattern[0] == '/') pattern++;
    if (pattern[0] == '.' && pattern[1] == '/') pattern += 2;
    return match_from(pattern, path, &budget);
}

/* ---- walking ------------------------------------------------------------------- */

static bool skip_dir(const char *name) {
    static const char *const skip[] = {".git",  ".hg",  ".svn",   "node_modules", "__pycache__",
                                       ".venv", ".tox", ".cache", ".mypy_cache",  ".DS_Store"};
    for (size_t i = 0; i < ARRAY_LEN(skip); i++)
        if (!strcmp(name, skip[i])) return true;
    return false;
}

typedef bool (*walk_fn)(const char *abs, const char *rel, const struct stat *st, void *ud);

/* Visit every regular file under `root`, depth first, without following directory links. */
static void walk(const char *root, walk_fn fn, void *ud) {
    buf *stack = NULL; /* relative directory paths still to visit */
    size_t n = 0, cap = 0, seen = 0;
    ARRAY_GROW(stack, cap, 1);
    stack[n++] = (buf){0};
    buf abs = {0}, rel = {0};
    bool stop = false;
    while (n && !stop) {
        buf dir = stack[--n];
        buf_clear(&abs);
        buf_puts(&abs, root);
        if (dir.len) buf_printf(&abs, "/%s", dir.data);
        DIR *d = opendir(abs.data);
        if (d) {
            struct dirent *de;
            while (!stop && (de = readdir(d))) {
                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
                if (++seen > WALK_MAX_ENTRIES) {
                    stop = true;
                    break;
                }
                buf_clear(&rel);
                if (dir.len) buf_printf(&rel, "%s/", dir.data);
                buf_puts(&rel, de->d_name);
                buf full = {0};
                buf_printf(&full, "%s/%s", root, rel.data);
                struct stat st;
                if (lstat(full.data, &st) == 0) {
                    if (S_ISDIR(st.st_mode)) {
                        if (!skip_dir(de->d_name)) {
                            ARRAY_GROW(stack, cap, n + 1);
                            stack[n] = (buf){0};
                            buf_append_str(&stack[n++], buf_str(&rel));
                        }
                    } else if (S_ISREG(st.st_mode) ||
                               (S_ISLNK(st.st_mode) && stat(full.data, &st) == 0 &&
                                S_ISREG(st.st_mode))) {
                        if (!fn(full.data, rel.data, &st, ud)) stop = true;
                    }
                }
                buf_free(&full);
            }
            closedir(d);
        }
        buf_free(&dir);
    }
    while (n)
        buf_free(&stack[--n]);
    free(stack);
    buf_free(&abs);
    buf_free(&rel);
}

/* A path relative to the project, for output: the base as shown, then the walk's part. */
static void join_shown(buf *out, const char *shown_base, const char *rel) {
    if (strcmp(shown_base, ".") != 0) buf_printf(out, "%s/", shown_base);
    buf_puts(out, rel);
}

/* ---- read_file ------------------------------------------------------------------ */

static bool read_prepare(tool_job *job) {
    path_arg p = {0};
    if (!get_path(job, "path", NULL, &p)) return false;
    snprintf(job->plan.verb, sizeof(job->plan.verb), "Read");
    buf_append_str(&job->plan.subject, buf_str(&p.shown));
    ask_if_outside(job, p.inside);
    job->state = p.abs.data; /* keep the absolute path */
    p.abs = (buf){0};
    path_arg_free(&p);
    return true;
}

static void read_run(tool_job *job) {
    const char *path = job->state;
    const char *shown = job->plan.subject.data;
    buf data = {0};
    if (!read_file_all(path, &data)) {
        tool_fail(job, "%s", errno_text(errno, shown));
        buf_free(&data);
        return;
    }
    str s = buf_str(&data);
    if (looks_binary(s)) {
        tool_fail(job, "%s looks like a binary file (%zu bytes); it can't be shown as text.", shown,
                  s.n);
        buf_free(&data);
        return;
    }
    size_t total = count_lines(s);
    long offset = MAX(arg_int(job, "offset", 1), 1);
    long limit = arg_int(job, "limit", READ_DEFAULT_LINES);
    if (limit <= 0) limit = READ_DEFAULT_LINES;
    if (!total) {
        buf_puts(&job->result.output, "(empty file)");
        buf_puts(&job->result.summary, "empty");
        buf_free(&data);
        return;
    }
    if ((size_t)offset > total) {
        tool_fail(job, "%s has only %zu lines; offset %ld is past the end.", shown, total, offset);
        buf_free(&data);
        return;
    }
    buf *out = &job->result.output;
    size_t line = 1, shown_from = (size_t)offset, shown_to = 0;
    for (size_t i = 0; i < s.n && line < (size_t)offset + (size_t)limit;) {
        size_t e = i;
        while (e < s.n && s.p[e] != '\n')
            e++;
        if (line >= (size_t)offset) {
            if (out->len > READ_MAX_OUTPUT) break;
            size_t n = e - i;
            buf_printf(out, "%6zu\t", line);
            buf_append(out, s.p + i, MIN(n, (size_t)READ_MAX_LINE));
            if (n > READ_MAX_LINE) buf_puts(out, " [line cut]");
            buf_putc(out, '\n');
            shown_to = line;
        }
        line++;
        i = e + 1;
    }
    if (shown_from > 1 || shown_to < total) {
        buf_printf(out, "(lines %zu-%zu of %zu; use offset and limit to read more)\n", shown_from,
                   shown_to, total);
        buf_printf(&job->result.summary, "lines %zu–%zu of %zu", shown_from, shown_to, total);
    } else {
        buf_printf(&job->result.summary, "%zu line%s", total, total == 1 ? "" : "s");
    }
    buf_free(&data);
}

const tool_def TOOL_READ_FILE = {
    .name = "read_file",
    .description = "Read a text file. Lines come back numbered, like cat -n; the numbers are not "
                   "part of the file. Reads up to 2000 lines unless offset/limit say otherwise. "
                   "Read a file before editing it.",
    .schema = "{\"type\":\"object\",\"properties\":{"
              "\"path\":{\"type\":\"string\",\"description\":\"File path, relative to the "
              "project or absolute\"},"
              "\"offset\":{\"type\":\"integer\",\"description\":\"First line to read, from 1\"},"
              "\"limit\":{\"type\":\"integer\",\"description\":\"Number of lines to read\"}},"
              "\"required\":[\"path\"]}",
    .prepare = read_prepare,
    .run = read_run,
    .free_state = free,
};

/* ---- write_file and edit_file ------------------------------------------------------ */

typedef struct {
    char *abs;
    buf before; /* the file as planned against; checked again before writing */
    bool existed;
    buf after;
    int added, removed;
    size_t replaced;
} change;

static void change_free(void *p) {
    change *c = p;
    free(c->abs);
    buf_free(&c->before);
    buf_free(&c->after);
    free(c);
}

/* Edits inside the project can be granted for the session; outside, every one asks. */
static void plan_change(tool_job *job, const char *verb, const path_arg *p) {
    snprintf(job->plan.verb, sizeof(job->plan.verb), "%s", verb);
    buf_append_str(&job->plan.subject, buf_str(&p->shown));
    job->plan.ask = true;
    if (p->inside) {
        buf_puts(&job->plan.allow_key, "edit");
        buf_puts(&job->plan.allow_label, "edits this session");
    }
    lang_for_path(p->abs.data, job->plan.lang);
}

static void diff_preview(tool_job *job, change *c) {
    diff_unified(buf_str(&c->before), buf_str(&c->after), DIFF_CONTEXT, &job->plan.preview,
                 &c->added, &c->removed);
    job->plan.show = TOOL_SHOW_DIFF;
}

static bool write_prepare(tool_job *job) {
    const char *content = arg_str(job, "content");
    if (!content) return tool_fail(job, "write_file needs a \"content\" argument.");
    path_arg p = {0};
    if (!get_path(job, "path", NULL, &p)) return false;
    change *c = xcalloc(1, sizeof(*c));
    job->state = c;
    c->abs = xstrndup(p.abs.data, p.abs.len);
    buf_append(&c->after, content, arg_len(job, "content"));
    if (read_file_all(c->abs, &c->before)) {
        c->existed = true;
    } else if (errno == EISDIR) {
        tool_fail(job, "%s is a directory.", p.shown.data);
        path_arg_free(&p);
        return false;
    }
    plan_change(job, c->existed ? "Write" : "Create", &p);
    if (c->existed) {
        diff_preview(job, c);
    } else {
        job->plan.show = TOOL_SHOW_CODE;
        buf_append_str(&job->plan.preview, buf_str(&c->after));
        c->added = (int)count_lines(buf_str(&c->after));
    }
    path_arg_free(&p);
    return true;
}

/* The file must still be what the plan was made against. */
static bool unchanged_since_plan(tool_job *job, change *c) {
    buf now = {0};
    bool exists = read_file_all(c->abs, &now);
    bool same = exists == c->existed && (!exists || str_eq(buf_str(&now), buf_str(&c->before)));
    buf_free(&now);
    if (!same)
        tool_fail(job, "%s changed on disk after this change was planned. Read it again first.",
                  job->plan.subject.data);
    return same;
}

static void finish_change(tool_job *job, change *c) {
    buf err = {0};
    if (!write_file_atomic(c->abs, buf_str(&c->after), &err)) {
        tool_fail(job, "Couldn't write %s: %s.", job->plan.subject.data, err.data);
        buf_free(&err);
        return;
    }
    buf_free(&err);
    tool_result *r = &job->result;
    r->show = job->plan.show;
    buf_append_str(&r->detail, buf_str(&job->plan.preview));
    snprintf(r->lang, sizeof(r->lang), "%s", job->plan.lang);
    if (job->plan.show == TOOL_SHOW_CODE)
        buf_printf(&r->summary, "%d line%s", c->added, c->added == 1 ? "" : "s");
    else if (c->added || c->removed)
        buf_printf(&r->summary, "+%d −%d", c->added, c->removed);
    else
        buf_puts(&r->summary, "no changes");
}

static void write_run(tool_job *job) {
    change *c = job->state;
    if (!unchanged_since_plan(job, c)) return;
    finish_change(job, c);
    if (job->finished) return;
    buf_printf(&job->result.output, "%s %s (%zu lines).", c->existed ? "Wrote" : "Created",
               job->plan.subject.data, count_lines(buf_str(&c->after)));
}

const tool_def TOOL_WRITE_FILE = {
    .name = "write_file",
    .description = "Create a file, or replace one completely. Parent folders are created. "
                   "Prefer edit_file for changes to an existing file.",
    .schema = "{\"type\":\"object\",\"properties\":{"
              "\"path\":{\"type\":\"string\",\"description\":\"File path, relative to the "
              "project or absolute\"},"
              "\"content\":{\"type\":\"string\",\"description\":\"The whole new file\"}},"
              "\"required\":[\"path\",\"content\"]}",
    .prepare = write_prepare,
    .run = write_run,
    .free_state = change_free,
};

/* memmem, which not every libc declares by default. */
static const char *find_bytes(const char *hay, size_t n, str needle) {
    if (!needle.n || needle.n > n) return NULL;
    const char *end = hay + n - needle.n;
    for (const char *p = hay; p <= end; p++) {
        p = memchr(p, needle.p[0], (size_t)(end - p) + 1);
        if (!p) return NULL;
        if (!memcmp(p, needle.p, needle.n)) return p;
    }
    return NULL;
}

static size_t count_occurrences(str hay, str needle) {
    size_t n = 0;
    for (size_t i = 0; needle.n && i + needle.n <= hay.n;) {
        const char *hit = find_bytes(hay.p + i, hay.n - i, needle);
        if (!hit) break;
        n++;
        i = (size_t)(hit - hay.p) + needle.n;
    }
    return n;
}

static void replace_all(str hay, str old, str with, bool all, buf *out) {
    size_t i = 0;
    while (i <= hay.n) {
        const char *hit = find_bytes(hay.p + i, hay.n - i, old);
        if (!hit) break;
        size_t at = (size_t)(hit - hay.p);
        buf_append(out, hay.p + i, at - i);
        buf_append_str(out, with);
        i = at + old.n;
        if (!all) break;
    }
    buf_append(out, hay.p + i, hay.n - i);
}

static bool edit_prepare(tool_job *job) {
    const char *old_s = arg_str(job, "old_string"), *new_s = arg_str(job, "new_string");
    if (!old_s || !new_s)
        return tool_fail(job, "edit_file needs \"old_string\" and \"new_string\" arguments.");
    str old_text = str_make(old_s, arg_len(job, "old_string"));
    str new_text = str_make(new_s, arg_len(job, "new_string"));
    path_arg p = {0};
    if (!get_path(job, "path", NULL, &p)) return false;
    change *c = xcalloc(1, sizeof(*c));
    job->state = c;
    c->abs = xstrndup(p.abs.data, p.abs.len);
    plan_change(job, "Edit", &p);
    bool ok = false;
    if (!read_file_all(c->abs, &c->before)) {
        tool_fail(job, "%s", errno_text(errno, p.shown.data));
    } else if (!old_text.n) {
        tool_fail(job, "old_string is empty. Use write_file to create or replace a whole file.");
    } else if (str_eq(old_text, new_text)) {
        tool_fail(job, "old_string and new_string are the same, so there's nothing to change.");
    } else {
        c->existed = true;
        size_t n = count_occurrences(buf_str(&c->before), old_text);
        bool all = arg_bool(job, "replace_all");
        if (n == 0) {
            tool_fail(job,
                      "old_string wasn't found in %s. It must match the file exactly, including "
                      "whitespace and indentation; read the file again to copy it.",
                      p.shown.data);
        } else if (n > 1 && !all) {
            tool_fail(job,
                      "old_string appears %zu times in %s. Include more surrounding lines to "
                      "pick one, or set replace_all to change every one.",
                      n, p.shown.data);
        } else {
            c->replaced = all ? n : 1;
            replace_all(buf_str(&c->before), old_text, new_text, all, &c->after);
            diff_preview(job, c);
            ok = true;
        }
    }
    path_arg_free(&p);
    return ok;
}

static void edit_run(tool_job *job) {
    change *c = job->state;
    if (!unchanged_since_plan(job, c)) return;
    finish_change(job, c);
    if (job->finished) return;
    buf_printf(&job->result.output, "Edited %s: replaced %zu occurrence%s (+%d -%d lines).",
               job->plan.subject.data, c->replaced, c->replaced == 1 ? "" : "s", c->added,
               c->removed);
}

const tool_def TOOL_EDIT_FILE = {
    .name = "edit_file",
    .description = "Replace exact text in a file. old_string must match the file exactly, "
                   "including indentation, and appear once unless replace_all is set; include "
                   "enough surrounding lines to make it unique. Read the file first.",
    .schema = "{\"type\":\"object\",\"properties\":{"
              "\"path\":{\"type\":\"string\",\"description\":\"File path, relative to the "
              "project or absolute\"},"
              "\"old_string\":{\"type\":\"string\",\"description\":\"Exact text to replace\"},"
              "\"new_string\":{\"type\":\"string\",\"description\":\"Text to put in its place\"},"
              "\"replace_all\":{\"type\":\"boolean\",\"description\":\"Replace every "
              "occurrence\"}},"
              "\"required\":[\"path\",\"old_string\",\"new_string\"]}",
    .prepare = edit_prepare,
    .run = edit_run,
    .free_state = change_free,
};

/* ---- glob ------------------------------------------------------------------------- */

typedef struct {
    char *base, *shown_base;
    char *pattern;
} search_base;

static void search_base_free(search_base *b) {
    free(b->base);
    free(b->shown_base);
    free(b->pattern);
}

static void glob_state_free(void *p) {
    search_base_free(p);
    free(p);
}

static bool glob_prepare(tool_job *job) {
    const char *pattern = arg_str(job, "pattern");
    if (!pattern || !*pattern) return tool_fail(job, "glob needs a \"pattern\" argument.");
    path_arg p = {0};
    get_path(job, "path", ".", &p);
    snprintf(job->plan.verb, sizeof(job->plan.verb), "Find");
    buf_puts(&job->plan.subject, pattern);
    if (strcmp(p.shown.data, ".") != 0) buf_printf(&job->plan.subject, " in %s", p.shown.data);
    ask_if_outside(job, p.inside);
    search_base *b = xcalloc(1, sizeof(*b));
    b->base = xstrndup(p.abs.data, p.abs.len);
    b->shown_base = xstrndup(p.shown.data, p.shown.len);
    b->pattern = xstrndup(pattern, strlen(pattern));
    job->state = b;
    path_arg_free(&p);
    return true;
}

typedef struct {
    char *path;
    long long mtime;
} found;

typedef struct {
    const search_base *b;
    found *items;
    size_t n, cap;
} glob_ctx;

static bool glob_visit(const char *abs, const char *rel, const struct stat *st, void *ud) {
    UNUSED(abs);
    glob_ctx *g = ud;
    if (!glob_match(g->b->pattern, rel)) return true;
    ARRAY_GROW(g->items, g->cap, g->n + 1);
    buf shown = {0};
    join_shown(&shown, g->b->shown_base, rel);
#ifdef __APPLE__
    long long mt = (long long)st->st_mtimespec.tv_sec;
#else
    long long mt = (long long)st->st_mtim.tv_sec;
#endif
    g->items[g->n++] = (found){shown.data, mt};
    return true;
}

static int by_recent(const void *a, const void *b) {
    const found *x = a, *y = b;
    if (x->mtime != y->mtime) return x->mtime < y->mtime ? 1 : -1;
    return strcmp(x->path, y->path);
}

static void glob_run(tool_job *job) {
    search_base *b = job->state;
    struct stat st;
    if (stat(b->base, &st) < 0 || !S_ISDIR(st.st_mode)) {
        tool_fail(job, "%s isn't a directory.", b->shown_base);
        return;
    }
    glob_ctx g = {b, NULL, 0, 0};
    walk(b->base, glob_visit, &g);
    qsort(g.items, g.n, sizeof(found), by_recent);
    buf *out = &job->result.output;
    for (size_t i = 0; i < g.n && i < GLOB_MAX_RESULTS; i++)
        buf_printf(out, "%s\n", g.items[i].path);
    if (g.n > GLOB_MAX_RESULTS)
        buf_printf(out, "(%zu more not shown; narrow the pattern)\n", g.n - GLOB_MAX_RESULTS);
    if (!g.n) buf_printf(out, "No files match %s.", b->pattern);
    buf_printf(&job->result.summary, "%zu file%s", g.n, g.n == 1 ? "" : "s");
    for (size_t i = 0; i < g.n; i++)
        free(g.items[i].path);
    free(g.items);
}

const tool_def TOOL_GLOB = {
    .name = "glob",
    .description = "Find files by name pattern, newest first. * and ? match within a folder, ** "
                   "across folders; a pattern without a slash matches file names at any depth "
                   "(\"*.c\"), one with a slash matches from the search folder "
                   "(\"src/**/*.h\"). Skips .git and node_modules.",
    .schema = "{\"type\":\"object\",\"properties\":{"
              "\"pattern\":{\"type\":\"string\",\"description\":\"Glob pattern\"},"
              "\"path\":{\"type\":\"string\",\"description\":\"Folder to search; the project by "
              "default\"}},"
              "\"required\":[\"pattern\"]}",
    .prepare = glob_prepare,
    .run = glob_run,
    .free_state = glob_state_free,
};

/* ---- grep -------------------------------------------------------------------------- */

/*
 * Rewrite the Perl-style shorthands models reach for (\d \w \s and their
 * negations) as POSIX classes, inside and outside brackets.
 */
void regex_translate(const char *in, buf *out) {
    bool in_class = false;
    for (const char *p = in; *p; p++) {
        if (*p == '\\' && p[1]) {
            const char *cls = NULL;
            bool neg = false;
            switch (p[1]) {
            case 'd': cls = "0-9"; break;
            case 'D': cls = "0-9", neg = true; break;
            case 'w': cls = "[:alnum:]_"; break;
            case 'W': cls = "[:alnum:]_", neg = true; break;
            case 's': cls = "[:space:]"; break;
            case 'S': cls = "[:space:]", neg = true; break;
            default: break;
            }
            if (cls && in_class && !neg) {
                buf_puts(out, cls);
                p++;
                continue;
            }
            if (cls && !in_class) {
                buf_printf(out, "[%s%s]", neg ? "^" : "", cls);
                p++;
                continue;
            }
            buf_putc(out, *p);
            buf_putc(out, *++p);
            continue;
        }
        if (*p == '[' && !in_class) {
            in_class = true;
            buf_putc(out, *p);
            if (p[1] == '^') buf_putc(out, *++p);
            if (p[1] == ']') buf_putc(out, *++p); /* a leading ] is literal */
            continue;
        }
        if (*p == ']' && in_class) in_class = false;
        buf_putc(out, *p);
    }
}

typedef struct {
    search_base b;
    char *file_glob;
    regex_t re;
    bool compiled;
} grep_state;

static void grep_state_free(void *p) {
    grep_state *g = p;
    search_base_free(&g->b);
    free(g->file_glob);
    if (g->compiled) regfree(&g->re);
    free(g);
}

static bool grep_prepare(tool_job *job) {
    const char *pattern = arg_str(job, "pattern");
    if (!pattern || !*pattern) return tool_fail(job, "grep needs a \"pattern\" argument.");
    grep_state *g = xcalloc(1, sizeof(*g));
    job->state = g;
    buf re = {0};
    regex_translate(pattern, &re);
    int flags = REG_EXTENDED | REG_NEWLINE;
#ifdef REG_ENHANCED
    flags |= REG_ENHANCED; /* macOS: \b, \< and friends */
#endif
    if (arg_bool(job, "ignore_case")) flags |= REG_ICASE;
    int rc = regcomp(&g->re, re.data, flags);
    buf_free(&re);
    if (rc != 0) {
        char msg[256];
        regerror(rc, &g->re, msg, sizeof(msg));
        return tool_fail(job, "The pattern isn't a valid regular expression: %s.", msg);
    }
    g->compiled = true;
    path_arg p = {0};
    get_path(job, "path", ".", &p);
    snprintf(job->plan.verb, sizeof(job->plan.verb), "Search");
    buf_puts(&job->plan.subject, pattern);
    if (strcmp(p.shown.data, ".") != 0) buf_printf(&job->plan.subject, " in %s", p.shown.data);
    ask_if_outside(job, p.inside);
    g->b.base = xstrndup(p.abs.data, p.abs.len);
    g->b.shown_base = xstrndup(p.shown.data, p.shown.len);
    const char *fg = arg_str(job, "glob");
    if (fg && *fg) g->file_glob = xstrndup(fg, strlen(fg));
    path_arg_free(&p);
    return true;
}

typedef struct {
    grep_state *g;
    buf *out;
    size_t matches, files;
    bool full;
} grep_ctx;

static void grep_file(grep_ctx *c, const char *abs, const char *shown) {
    buf data = {0};
    if (!read_file_all(abs, &data) || data.len > GREP_MAX_FILE || looks_binary(buf_str(&data))) {
        buf_free(&data);
        return;
    }
    bool counted = false;
    size_t line = 1;
    for (size_t i = 0; i < data.len && !c->full;) {
        size_t e = i;
        while (e < data.len && data.data[e] != '\n')
            e++;
        char saved = data.data[e];
        data.data[e] = '\0'; /* regexec wants a C string; the buffer always has room */
        if (regexec(&c->g->re, data.data + i, 0, NULL, 0) == 0) {
            if (!counted) {
                c->files++;
                counted = true;
            }
            if (c->matches < GREP_MAX_MATCHES) {
                size_t n = e - i;
                buf_printf(c->out, "%s:%zu:", shown, line);
                buf_append(c->out, data.data + i, MIN(n, (size_t)GREP_MAX_LINE));
                if (n > GREP_MAX_LINE) buf_puts(c->out, "…");
                buf_putc(c->out, '\n');
            }
            c->matches++;
        }
        data.data[e] = saved;
        line++;
        i = e + 1;
    }
    buf_free(&data);
}

static bool grep_visit(const char *abs, const char *rel, const struct stat *st, void *ud) {
    UNUSED(st);
    grep_ctx *c = ud;
    if (c->g->file_glob && !glob_match(c->g->file_glob, rel)) return true;
    buf shown = {0};
    join_shown(&shown, c->g->b.shown_base, rel);
    grep_file(c, abs, shown.data);
    buf_free(&shown);
    return true;
}

static void grep_run(tool_job *job) {
    grep_state *g = job->state;
    grep_ctx c = {g, &job->result.output, 0, 0, false};
    struct stat st;
    if (stat(g->b.base, &st) < 0) {
        tool_fail(job, "%s doesn't exist.", g->b.shown_base);
        return;
    }
    if (S_ISDIR(st.st_mode))
        walk(g->b.base, grep_visit, &c);
    else
        grep_file(&c, g->b.base, g->b.shown_base);
    if (c.matches > GREP_MAX_MATCHES)
        buf_printf(c.out, "(%zu more matches not shown; narrow the search)\n",
                   c.matches - GREP_MAX_MATCHES);
    if (!c.matches) buf_puts(c.out, "No matches.");
    buf_printf(&job->result.summary, "%zu match%s in %zu file%s", c.matches,
               c.matches == 1 ? "" : "es", c.files, c.files == 1 ? "" : "s");
}

const tool_def TOOL_GREP = {
    .name = "grep",
    .description = "Search file contents with an extended regular expression (\\d \\w \\s work). "
                   "Returns path:line:text for each matching line, up to 200. Skips binary "
                   "files, .git and node_modules.",
    .schema = "{\"type\":\"object\",\"properties\":{"
              "\"pattern\":{\"type\":\"string\",\"description\":\"Regular expression\"},"
              "\"path\":{\"type\":\"string\",\"description\":\"File or folder to search; the "
              "project by default\"},"
              "\"glob\":{\"type\":\"string\",\"description\":\"Only files matching this, e.g. "
              "\\\"*.c\\\"\"},"
              "\"ignore_case\":{\"type\":\"boolean\"}},"
              "\"required\":[\"pattern\"]}",
    .prepare = grep_prepare,
    .run = grep_run,
    .free_state = grep_state_free,
};

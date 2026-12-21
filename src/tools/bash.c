#include "tools/internal.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#define DEFAULT_TIMEOUT_S 120
#define MAX_TIMEOUT_S     600
#define HEAD_BYTES        (8u << 10)  /* the start of the output is kept... */
#define TAIL_BYTES        (24u << 10) /* ...and the end; the middle is dropped */
#define EXIT_GRACE_MS     300         /* background children may hold the pipe open */
#define KILL_AFTER_MS     2000
#define DETAIL_LINES      10

typedef struct bash_state {
    char *command;
    long timeout_s;
    pid_t pid;
    int fd;
    bool exited, eof, timed_out;
    int status;
    uint64_t started, ended;
    buf head, tail;
    size_t total;
    loop_timer_id timeout_timer, kill_timer, grace_timer;
    tool_job *job;
    struct bash_state *next;
} bash_state;

/* Running commands, for the SIGCHLD handler to reap. */
static bash_state *running;

static void unlink_running(bash_state *b) {
    for (bash_state **p = &running; *p; p = &(*p)->next) {
        if (*p == b) {
            *p = b->next;
            return;
        }
    }
}

/* ---- output -------------------------------------------------------------------- */

static void capture(bash_state *b, const char *p, size_t n) {
    b->total += n;
    if (b->head.len < HEAD_BYTES) {
        size_t take = MIN(n, HEAD_BYTES - b->head.len);
        buf_append(&b->head, p, take);
        p += take;
        n -= take;
    }
    buf_append(&b->tail, p, n);
    if (b->tail.len > 2 * TAIL_BYTES) buf_remove(&b->tail, 0, b->tail.len - TAIL_BYTES);
}

/*
 * What a terminal would end up showing: escape sequences dropped, a bare \r
 * rewinds the line (progress bars), backspace erases, other controls vanish.
 */
static void clean_output(str in, buf *out) {
    size_t line_start = out->len;
    for (size_t i = 0; i < in.n; i++) {
        unsigned char c = (unsigned char)in.p[i];
        if (c == 0x1b && i + 1 < in.n) {
            char kind = in.p[++i];
            if (kind == '[') { /* CSI: parameters, then a final byte */
                while (i + 1 < in.n &&
                       !((unsigned char)in.p[i + 1] >= 0x40 && (unsigned char)in.p[i + 1] <= 0x7e))
                    i++;
                i++;
            } else if (kind == ']') { /* OSC: until BEL or ESC \ */
                while (i + 1 < in.n && in.p[i + 1] != '\a' &&
                       !(in.p[i + 1] == 0x1b && i + 2 < in.n && in.p[i + 2] == '\\'))
                    i++;
                i += (i + 1 < in.n && in.p[i + 1] == 0x1b) ? 2 : 1;
            }
            continue;
        }
        if (c == '\r') {
            if (i + 1 < in.n && in.p[i + 1] == '\n') continue;
            out->len = line_start;
            continue;
        }
        if (c == '\b') {
            if (out->len > line_start) out->len--;
            continue;
        }
        if (c == '\n') {
            buf_putc(out, '\n');
            line_start = out->len;
            continue;
        }
        if (c < 0x20 && c != '\t') continue;
        buf_putc(out, (char)c);
    }
    if (out->data) out->data[out->len] = '\0';
}

static void build_result(tool_job *job) {
    bash_state *b = job->state;
    buf raw = {0}, text = {0};
    buf_append_str(&raw, buf_str(&b->head));
    size_t kept = b->head.len + b->tail.len;
    if (b->total > kept)
        buf_printf(&raw, "\n[... %zu bytes of output omitted ...]\n", b->total - kept);
    buf_append_str(&raw, buf_str(&b->tail));
    clean_output(buf_str(&raw), &text);
    while (text.len && (text.data[text.len - 1] == '\n' || text.data[text.len - 1] == ' '))
        text.data[--text.len] = '\0';

    int code = -1;
    if (b->exited && WIFEXITED(b->status)) code = WEXITSTATUS(b->status);
    if (b->exited && WIFSIGNALED(b->status)) code = 128 + WTERMSIG(b->status);
    double secs = (double)(b->ended - b->started) / 1000.0;

    tool_result *r = &job->result;
    buf_append_str(&r->output, text.len ? buf_str(&text) : S("(no output)"));
    if (b->timed_out) {
        buf_printf(&r->output, "\n\nTimed out after %lds; the command was stopped.", b->timeout_s);
        buf_printf(&r->summary, "timed out after %lds", b->timeout_s);
        r->is_error = true;
    } else {
        buf_printf(&r->output, "\n\nExit code: %d", code);
        buf_printf(&r->summary, "exit %d · %.1fs", code, secs);
        r->is_error = code != 0;
    }

    /* people see the last few lines; the model gets all of it */
    size_t lines = 0, from = text.len;
    while (from > 0 && lines < DETAIL_LINES) {
        from--;
        if (text.data[from] == '\n' && ++lines == DETAIL_LINES) {
            from++;
            break;
        }
    }
    size_t hidden = 0;
    for (size_t i = 0; i < from; i++)
        hidden += text.data[i] == '\n';
    if (from > 0) buf_printf(&r->detail, "… %zu earlier line%s\n", hidden + 1, hidden ? "s" : "");
    buf_append(&r->detail, text.data ? text.data + from : "", text.len - from);
    r->show = text.len ? TOOL_SHOW_OUTPUT : TOOL_SHOW_NONE;
    buf_free(&raw);
    buf_free(&text);
}

/* ---- process lifecycle ------------------------------------------------------------ */

static void stop_watching(bash_state *b) {
    loop *l = b->job->env.loop;
    if (b->fd >= 0) {
        loop_unwatch(l, b->fd);
        close(b->fd);
        b->fd = -1;
    }
    loop_cancel(l, b->timeout_timer);
    loop_cancel(l, b->kill_timer);
    loop_cancel(l, b->grace_timer);
    b->timeout_timer = b->kill_timer = b->grace_timer = 0;
    unlink_running(b);
}

static void complete(bash_state *b) {
    b->ended = loop_now();
    stop_watching(b);
    b->pid = 0;
    build_result(b->job);
    tool_finish(b->job);
}

static void on_grace(loop *l, void *ud) {
    UNUSED(l);
    bash_state *b = ud;
    b->grace_timer = 0;
    complete(b); /* the command exited; whatever still holds the pipe is left running */
}

static void check_done(bash_state *b) {
    if (b->exited && b->eof)
        complete(b);
    else if (b->exited && !b->grace_timer)
        b->grace_timer = loop_timer(b->job->env.loop, EXIT_GRACE_MS, 0, on_grace, b);
}

static void on_readable(loop *l, int fd, int events, void *ud) {
    UNUSED(l);
    UNUSED(events);
    bash_state *b = ud;
    char chunk[16384];
    for (;;) {
        ssize_t n = read(fd, chunk, sizeof(chunk));
        if (n > 0) {
            capture(b, chunk, (size_t)n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n == 0) {
            b->eof = true;
            loop_unwatch(b->job->env.loop, b->fd);
            check_done(b);
        }
        return; /* EAGAIN: wait for more */
    }
}

static void on_sigchld(loop *l, int signo, void *ud) {
    UNUSED(l);
    UNUSED(signo);
    UNUSED(ud);
    for (bash_state *b = running, *next; b; b = next) {
        next = b->next;
        int status;
        if (!b->exited && b->pid > 0 && waitpid(b->pid, &status, WNOHANG) == b->pid) {
            b->exited = true;
            b->status = status;
            check_done(b);
        }
    }
}

static void on_kill(loop *l, void *ud) {
    UNUSED(l);
    bash_state *b = ud;
    b->kill_timer = 0;
    if (b->pid > 0) kill(-b->pid, SIGKILL);
}

static void on_timeout(loop *l, void *ud) {
    bash_state *b = ud;
    b->timeout_timer = 0;
    b->timed_out = true;
    if (b->pid > 0) kill(-b->pid, SIGTERM);
    b->kill_timer = loop_timer(l, KILL_AFTER_MS, 0, on_kill, b);
}

static bool secret_env(const char *entry) {
    static const char *const drop[] = {"DEEPSEEK_API_KEY=", "GITHUB_TOKEN=", "GH_TOKEN="};
    for (size_t i = 0; i < ARRAY_LEN(drop); i++)
        if (!strncmp(entry, drop[i], strlen(drop[i]))) return true;
    return false;
}

/* The child's environment, built before fork: after it, only async-signal-safe calls.
   dsk's own credentials never make it into commands. */
static char **child_env(void) {
    static const char *const set[] = {"PAGER=cat", "GIT_PAGER=cat", "TERM=dumb",
                                      "GIT_TERMINAL_PROMPT=0"};
    size_t n = 0;
    while (environ[n])
        n++;
    char **env = xcalloc(n + ARRAY_LEN(set) + 1, sizeof(char *));
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        bool drop = secret_env(environ[i]);
        for (size_t j = 0; j < ARRAY_LEN(set); j++) {
            size_t len = (size_t)(strchr(set[j], '=') - set[j]) + 1;
            if (!strncmp(environ[i], set[j], len)) drop = true;
        }
        if (!drop) env[k++] = environ[i];
    }
    for (size_t j = 0; j < ARRAY_LEN(set); j++)
        env[k++] = (char *)set[j];
    env[k] = NULL;
    return env;
}

static void bash_run(tool_job *job) {
    bash_state *b = job->state;
    b->job = job;
    int fds[2];
    if (pipe(fds) < 0) {
        tool_fail(job, "Couldn't start the command: %s.", strerror(errno));
        return;
    }
    char **env = child_env();
    char *argv[] = {"sh", "-c", b->command, NULL};
    b->started = loop_now();
    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        close(fds[0]);
        close(fds[1]);
        free(env);
        tool_fail(job, "Couldn't start the command: %s.", strerror(e));
        return;
    }
    if (pid == 0) {
        /* A new session: no controlling terminal, so nothing can take over the TUI,
           and its own process group, so a stop reaches everything it started. */
        setsid();
        int null = open("/dev/null", O_RDONLY);
        if (null >= 0) dup2(null, 0);
        dup2(fds[1], 1);
        dup2(fds[1], 2);
        for (int fd = 3; fd < 1024; fd++)
            close(fd);
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = SIG_DFL;
        for (int s = 1; s < 32; s++)
            sigaction(s, &sa, NULL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        if (chdir(job->env.cwd) < 0) _exit(126);
        execve("/bin/sh", argv, env);
        _exit(127);
    }
    free(env);
    close(fds[1]);
    b->pid = pid;
    b->fd = fds[0];
    fcntl(b->fd, F_SETFL, fcntl(b->fd, F_GETFL) | O_NONBLOCK);
    fcntl(b->fd, F_SETFD, FD_CLOEXEC);
    b->next = running;
    running = b;
    loop *l = job->env.loop;
    loop_on_signal(l, SIGCHLD, on_sigchld, NULL);
    loop_watch(l, b->fd, LOOP_READ, on_readable, b);
    b->timeout_timer = loop_timer(l, (uint64_t)b->timeout_s * 1000, 0, on_timeout, b);
    on_sigchld(l, SIGCHLD, NULL); /* it may already be gone */
}

static void bash_cancel(tool_job *job) {
    bash_state *b = job->state;
    if (b->pid > 0) {
        kill(-b->pid, SIGKILL);
        waitpid(b->pid, NULL, 0);
        b->pid = 0;
    }
    stop_watching(b);
}

static void bash_free(void *p) {
    bash_state *b = p;
    if (b->pid > 0) { /* still running: never leave it behind */
        kill(-b->pid, SIGKILL);
        waitpid(b->pid, NULL, 0);
    }
    if (b->job) stop_watching(b);
    free(b->command);
    buf_free(&b->head);
    buf_free(&b->tail);
    free(b);
}

/* ---- planning ------------------------------------------------------------------- */

/*
 * "Don't ask again" covers a command's first word, and its second when that
 * looks like a subcommand ("git status", "npm test"), but only for simple
 * commands: anything chaining, piping, redirecting or substituting asks every
 * time, since the prefix says nothing about the rest.
 */
/* Programs whose arguments can be any code at all: "don't ask again" would mean anything. */
static bool runs_anything(const char *w, size_t n) {
    static const char *const ANY[] = {
        "sh",      "bash", "zsh",    "fish",    "dash",   "ksh",     "python",    "python3", "node",
        "deno",    "bun",  "ruby",   "perl",    "php",    "lua",     "osascript", "env",     "sudo",
        "doas",    "su",   "xargs",  "exec",    "eval",   "command", "builtin",   "nohup",   "time",
        "timeout", "nice", "watch",  "find",    "awk",    "gawk",    "sed",       "npx",     "uvx",
        "pipx",    "ssh",  "docker", "kubectl", "screen", "tmux",
    };
    const char *base = w;
    for (size_t i = 0; i < n; i++)
        if (w[i] == '/') base = w + i + 1;
    size_t bn = n - (size_t)(base - w);
    for (size_t i = 0; i < ARRAY_LEN(ANY); i++)
        if (strlen(ANY[i]) == bn && !memcmp(ANY[i], base, bn)) return true;
    if (bn <= 6 || memcmp(base, "python", 6) != 0) return false;
    for (size_t i = 6; i < bn; i++) /* python3.12 */
        if (!((base[i] >= '0' && base[i] <= '9') || base[i] == '.')) return false;
    return true;
}

static void allow_key_for(const char *cmd, buf *key, buf *label) {
    if (strpbrk(cmd, ";&|`$<>(){}\n\\")) return;
    const char *p = cmd;
    while (*p == ' ' || *p == '\t')
        p++;
    const char *w1 = p;
    while (*p && *p != ' ' && *p != '\t')
        p++;
    size_t n1 = (size_t)(p - w1);
    if (!n1 || memchr(w1, '=', n1)) return; /* VAR=x cmd: too clever to grant */
    if (runs_anything(w1, n1)) return;
    while (*p == ' ' || *p == '\t')
        p++;
    const char *w2 = p;
    while (*p && ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-'))
        p++;
    size_t n2 =
        (*w2 >= 'a' && *w2 <= 'z' && (!*p || *p == ' ' || *p == '\t')) ? (size_t)(p - w2) : 0;
    if (!n2 && n1 == 3 && !memcmp(w1, "git", 3)) return; /* git -c can run anything */
    buf_puts(key, "bash:");
    buf_append(key, w1, n1);
    if (n2) {
        buf_putc(key, ' ');
        buf_append(key, w2, n2);
    }
    buf_printf(label, "%.*s commands", (int)(key->len - 5), key->data + 5);
}

static bool bash_prepare(tool_job *job) {
    const char *cmd = arg_str(job, "command");
    if (!cmd || !*cmd) return tool_fail(job, "bash needs a \"command\" argument.");
    bash_state *b = xcalloc(1, sizeof(*b));
    job->state = b;
    b->fd = -1;
    b->command = xstrndup(cmd, arg_len(job, "command"));
    b->timeout_s = CLAMP(arg_int(job, "timeout", DEFAULT_TIMEOUT_S), 1, MAX_TIMEOUT_S);
    tool_plan *p = &job->plan;
    snprintf(p->verb, sizeof(p->verb), "Run");
    buf_puts(&p->subject, b->command);
    p->ask = true;
    allow_key_for(b->command, &p->allow_key, &p->allow_label);
    p->show = TOOL_SHOW_CODE;
    snprintf(p->lang, sizeof(p->lang), "bash");
    buf_puts(&p->preview, b->command);
    return true;
}

const tool_def TOOL_BASH = {
    .name = "bash",
    .description = "Run a shell command in the project folder with /bin/sh and return its "
                   "output and exit code. For builds, tests, git and other programs; use the "
                   "file tools rather than cat, sed, grep or find. No input can be typed, so "
                   "avoid interactive commands. Times out after 120s unless timeout (seconds, "
                   "up to 600) says otherwise.",
    .schema = "{\"type\":\"object\",\"properties\":{"
              "\"command\":{\"type\":\"string\",\"description\":\"The command line\"},"
              "\"timeout\":{\"type\":\"integer\",\"description\":\"Seconds before it's "
              "stopped\"}},"
              "\"required\":[\"command\"]}",
    .prepare = bash_prepare,
    .run = bash_run,
    .cancel = bash_cancel,
    .free_state = bash_free,
};

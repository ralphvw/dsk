#include "term/clipboard.h"

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#define PASTE_MAX (8u << 20)

static bool remote(void) {
    return getenv("SSH_CONNECTION") || getenv("SSH_TTY");
}

/* The tool for this platform: copy or paste. NULL when there's none worth trying. */
static const char *const *tool(bool copy) {
    if (remote()) return NULL; /* that clipboard would be the other machine's */
#ifdef __APPLE__
    static const char *const pbcopy[] = {"pbcopy", NULL}, *const pbpaste[] = {"pbpaste", NULL};
    return copy ? pbcopy : pbpaste;
#else
    static const char *const wlcopy[] = {"wl-copy", NULL};
    static const char *const wlpaste[] = {"wl-paste", "--no-newline", NULL};
    static const char *const xcopy[] = {"xclip", "-selection", "clipboard", NULL};
    static const char *const xpaste[] = {"xclip", "-selection", "clipboard", "-o", NULL};
    if (getenv("WAYLAND_DISPLAY")) return copy ? wlcopy : wlpaste;
    if (getenv("DISPLAY")) return copy ? xcopy : xpaste;
    return NULL;
#endif
}

/* Run `argv` with `in` on its stdin (if not NULL) and its stdout into `out` (if not NULL). */
static bool run(const char *const *argv, str in, buf *out) {
    int to[2] = {-1, -1}, from[2] = {-1, -1};
    if (pipe(to) != 0) return false;
    if (pipe(from) != 0) {
        close(to[0]);
        close(to[1]);
        return false;
    }
    fcntl(to[1], F_SETFD, FD_CLOEXEC);
    fcntl(from[0], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, to[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&fa, from[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    pid_t pid;
    int err = posix_spawnp(&pid, argv[0], &fa, NULL, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(to[0]);
    close(from[1]);
    if (err != 0) {
        close(to[1]);
        close(from[0]);
        return false;
    }
    /* a tool that quits early mustn't take dsk with it */
    struct sigaction ign = {.sa_handler = SIG_IGN}, old;
    sigaction(SIGPIPE, &ign, &old);
    for (size_t off = 0; off < in.n;) {
        ssize_t k = write(to[1], in.p + off, in.n - off);
        if (k <= 0) break;
        off += (size_t)k;
    }
    close(to[1]);
    sigaction(SIGPIPE, &old, NULL);
    char chunk[4096];
    ssize_t k;
    while ((k = read(from[0], chunk, sizeof(chunk))) > 0)
        if (out && out->len < PASTE_MAX) buf_append(out, chunk, (size_t)k);
    close(from[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0)
        ;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool clipboard_copy(str text) {
    const char *const *argv = tool(true);
    if (!argv) return false;
    if (run(argv, text, NULL)) return true;
#ifndef __APPLE__
    static const char *const xsel[] = {"xsel", "--clipboard", "--input", NULL};
    if (getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY")) return run(xsel, text, NULL);
#endif
    return false;
}

bool clipboard_paste(buf *out) {
    const char *const *argv = tool(false);
    if (!argv) return false;
    size_t start = out->len;
    if (run(argv, S(""), out)) return true;
    out->len = start;
#ifndef __APPLE__
    static const char *const xsel[] = {"xsel", "--clipboard", "--output", NULL};
    if (getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY") && run(xsel, S(""), out)) return true;
    out->len = start;
#endif
    return false;
}

static void base64(str in, buf *out) {
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const unsigned char *p = (const unsigned char *)in.p;
    size_t i = 0;
    for (; i + 2 < in.n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (uint32_t)p[i + 1] << 8 | p[i + 2];
        char q[4] = {abc[v >> 18], abc[(v >> 12) & 63], abc[(v >> 6) & 63], abc[v & 63]};
        buf_append(out, q, 4);
    }
    if (i < in.n) {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < in.n ? (uint32_t)p[i + 1] << 8 : 0);
        char q[4] = {abc[v >> 18], abc[(v >> 12) & 63], i + 1 < in.n ? abc[(v >> 6) & 63] : '=',
                     '='};
        buf_append(out, q, 4);
    }
}

void clipboard_osc52(str text, bool tmux, buf *out) {
    buf seq = {0};
    buf_puts(&seq, "\x1b]52;c;");
    base64(text, &seq);
    buf_puts(&seq, "\x07");
    buf_append(out, seq.data, seq.len);
    if (tmux) { /* passed on only with allow-passthrough; harmless otherwise */
        buf_puts(out, "\x1bPtmux;");
        for (size_t i = 0; i < seq.len; i++) {
            if (seq.data[i] == '\x1b') buf_putc(out, '\x1b');
            buf_putc(out, seq.data[i]);
        }
        buf_puts(out, "\x1b\\");
    }
    buf_free(&seq);
}

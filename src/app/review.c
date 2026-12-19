#include "app/review.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define REVIEW_DIFF_MAX (1u << 20)
#define REVIEW_ERR_MAX  (4u << 10)

static char REVIEW_SYSTEM[] =
    "You are an independent code reviewer. Review the change the user provides for bugs, "
    "regressions, security issues, edge cases and missing tests. Use the read-only tools to "
    "inspect files in the project when you need context, but stay focused and only read what "
    "is needed to judge the change. Never try to edit files or run commands. Reply in markdown, "
    "citing file paths and line numbers, with the most important findings first. If the change "
    "looks good, say so and note anything worth double-checking.";

static const char *const REVIEW_TOOLS[] = {"read_file", "glob", "grep"};

const char *review_system_prompt(void) {
    return REVIEW_SYSTEM;
}

const char *const *review_tools(size_t *n) {
    *n = ARRAY_LEN(REVIEW_TOOLS);
    return REVIEW_TOOLS;
}

void review_build_prompt(const char *base, str diff, buf *out) {
    buf_clear(out);
    buf_printf(out, "Please review the changes since `%s` (`%s...HEAD`).\n\n", base, base);
    buf_puts(out, "```diff\n");
    buf_append(out, diff.p, diff.n);
    if (!diff.n || diff.p[diff.n - 1] != '\n') buf_putc(out, '\n');
    buf_puts(out, "```\n");
}

static bool valid_ref(const char *ref) {
    if (!ref || !*ref || ref[0] == '-' || strlen(ref) > 255) return false;
    for (const char *p = ref; *p; p++)
        if (isspace((unsigned char)*p)) return false;
    return true;
}

static void trim_err(buf *err) {
    while (err->len && (err->data[err->len - 1] == '\n' || err->data[err->len - 1] == '\r' ||
                        err->data[err->len - 1] == ' '))
        err->data[--err->len] = '\0';
}

bool review_collect_diff(const char *cwd, const char *base, buf *diff, buf *err) {
    buf_clear(diff);
    buf_clear(err);
    if (!valid_ref(base)) {
        buf_puts(err, "The review base must be one branch, tag or commit name.");
        return false;
    }
    char spec[260];
    snprintf(spec, sizeof(spec), "%s...HEAD", base);
    int out[2] = {-1, -1}, errp[2] = {-1, -1};
    if (pipe(out) < 0 || pipe(errp) < 0) {
        for (int i = 0; i < 2; i++) {
            if (out[i] >= 0) close(out[i]);
            if (errp[i] >= 0) close(errp[i]);
        }
        buf_printf(err, "Couldn't start git: %s", strerror(errno));
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(out[0]);
        close(out[1]);
        close(errp[0]);
        close(errp[1]);
        buf_printf(err, "Couldn't start git: %s", strerror(errno));
        return false;
    }
    if (pid == 0) {
        if (cwd && chdir(cwd) < 0) _exit(126);
        dup2(out[1], STDOUT_FILENO);
        dup2(errp[1], STDERR_FILENO);
        int null = open("/dev/null", O_RDONLY);
        if (null >= 0) {
            dup2(null, STDIN_FILENO);
            close(null);
        }
        close(out[0]);
        close(out[1]);
        close(errp[0]);
        close(errp[1]);
        char *argv[] = {"git",           "--no-pager",     "diff", "--no-color",
                        "--no-ext-diff", "--find-renames", spec,   NULL};
        execvp("git", argv);
        _exit(127);
    }
    close(out[1]);
    close(errp[1]);

    int fds[2] = {out[0], errp[0]};
    bool open_fd[2] = {true, true};
    bool truncated = false;
    while (open_fd[0] || open_fd[1]) {
        struct pollfd pfd[2] = {{fds[0], POLLIN, 0}, {fds[1], POLLIN, 0}};
        int ready = poll(pfd, 2, -1);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < 2; i++) {
            if (!open_fd[i] || !(pfd[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            char chunk[8192];
            ssize_t n = read(fds[i], chunk, sizeof(chunk));
            if (n > 0) {
                size_t cap = i == 0 ? (size_t)REVIEW_DIFF_MAX : (size_t)REVIEW_ERR_MAX;
                buf *dst = i == 0 ? diff : err;
                size_t take = dst->len < cap ? MIN((size_t)n, cap - dst->len) : 0;
                if (take) buf_append(dst, chunk, take);
                if ((size_t)n > take) truncated |= i == 0;
            } else if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
                close(fds[i]);
                fds[i] = -1;
                open_fd[i] = false;
            }
        }
    }
    for (int i = 0; i < 2; i++)
        if (fds[i] >= 0) close(fds[i]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        ;
    if (truncated) buf_puts(diff, "\n[diff truncated]\n");
    trim_err(err);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        if (!err->len)
            buf_printf(err, "git diff failed (exit %d)",
                       WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status));
        return false;
    }
    return true;
}

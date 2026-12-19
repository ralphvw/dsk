#include "term/term.h"

#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define DSK_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#define DSK_ASAN 1
#endif

/* alt screen, no autowrap, hide cursor, bracketed paste, focus reports, mouse buttons, drags
   and wheel (SGR form), kitty keys (disambiguate), clear. The cursor's shape is left alone: it
   stays the user's own. */
#define ENTER_SEQ                                                                                  \
    "\x1b[?1049h\x1b[?7l\x1b[?25l\x1b[?2004h\x1b[?1004h\x1b[?1002h\x1b[?1006h\x1b[>1u\x1b[H"       \
    "\x1b[2J"
#define LEAVE_SEQ                                                                                  \
    "\x1b[<u\x1b[?1006l\x1b[?1002l\x1b[?1004l\x1b[?2004l\x1b[0m\x1b[?7h\x1b[?25h\x1b[?1049l"

static struct termios g_orig;
static volatile sig_atomic_t g_raw;
static volatile sig_atomic_t g_screen;
static bool g_hooks_installed;
static term_caps g_caps;

static void write_all(int fd, const char *s, size_t n) {
    while (n) {
        ssize_t k = write(fd, s, n);
        if (k < 0) {
            if (errno == EINTR) continue;
            return;
        }
        s += k;
        n -= (size_t)k;
    }
}

void term_write(const char *s, size_t n) {
    write_all(STDOUT_FILENO, s, n);
}

int term_input_fd(void) {
    return STDIN_FILENO;
}

const term_caps *term_get_caps(void) {
    return &g_caps;
}

term_size term_get_size(void) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0)
        return (term_size){ws.ws_col, ws.ws_row};
    return (term_size){80, 24};
}

static bool env_has(const char *name, const char *needle) {
    const char *v = getenv(name);
    return v && strstr(v, needle);
}

static void detect_caps(void) {
    g_caps.truecolor = env_has("COLORTERM", "truecolor") || env_has("COLORTERM", "24bit") ||
                       env_has("TERM", "direct") || env_has("TERM", "kitty") ||
                       env_has("TERM", "ghostty") || env_has("TERM_PROGRAM", "ghostty") ||
                       env_has("TERM_PROGRAM", "iTerm") || env_has("TERM_PROGRAM", "WezTerm") ||
                       env_has("TERM_PROGRAM", "vscode");
    g_caps.multiplexed = getenv("TMUX") || getenv("STY") || getenv("ZELLIJ") ||
                         env_has("TERM", "tmux") || env_has("TERM", "screen");
}

void term_close(void) {
    if (g_screen) {
        write_all(STDOUT_FILENO, LEAVE_SEQ, sizeof(LEAVE_SEQ) - 1);
        g_screen = 0;
    }
    if (g_raw) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_orig);
        g_raw = 0;
    }
}

static void on_exit_restore(void) {
    term_close();
}

#ifndef DSK_ASAN
static void on_crash(int signo) {
    term_close();
    signal(signo, SIG_DFL);
    raise(signo);
}
#endif

static void install_hooks(void) {
    if (g_hooks_installed) return;
    g_hooks_installed = true;
    atexit(on_exit_restore);
    set_die_hook(on_exit_restore);
#ifndef DSK_ASAN
    const int sigs[] = {SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGILL};
    for (size_t i = 0; i < ARRAY_LEN(sigs); i++)
        signal(sigs[i], on_crash);
#endif
}

static bool enter(void) {
    struct termios raw = g_orig;
    raw.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    raw.c_oflag &= ~(tcflag_t)OPOST;
    raw.c_cflag |= CS8;
    raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) < 0) return false;
    g_raw = 1;
    write_all(STDOUT_FILENO, ENTER_SEQ, sizeof(ENTER_SEQ) - 1);
    g_screen = 1;
    return true;
}

bool term_open(void) {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) return false;
    if (tcgetattr(STDIN_FILENO, &g_orig) < 0) return false;
    detect_caps();
    install_hooks();
    return enter();
}

void term_suspend(void) {
    term_close();
    raise(SIGTSTP); /* default action stops us; returns once resumed with fg */
    enter();
}

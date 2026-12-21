#include "app/app.h"
#include "app/config.h"
#include "app/headless.h"
#include "app/update.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void usage(FILE *f) {
    fputs("usage: dsk [options] [-p prompt]\n"
          "       dsk update\n"
          "\n"
          "  -p, --print PROMPT  answer once and exit; '-' reads the prompt from stdin\n"
          "  -c, --continue      carry on the latest conversation in this folder\n"
          "  -r, --resume [ID]   carry on an earlier one: pick from a list, or give its id\n"
          "  -m, --model NAME    deepseek-flash (default) or deepseek-v4-pro\n"
          "      --effort LEVEL  reasoning effort: low, high or max\n"
          "      --no-think      answer without thinking first\n"
          "  -y, --yes, --auto   allow edits and commands without asking (⇧⇥ in dsk)\n"
          "  -v, --verbose       with -p: show thinking and token usage on stderr\n"
          "      --keys          show how key presses decode, for debugging terminals\n"
          "      --version       print the version\n"
          "      update          install the latest release from GitHub\n"
          "\n"
          "environment: DEEPSEEK_API_KEY (or enter it on first run), DEEPSEEK_BASE_URL,\n"
          "             DSK_MODEL, DSK_HOME (where sessions are kept), DSK_REDUCE_MOTION\n"
          "             (calmer screen), DSK_NO_UPDATE_CHECK (skip release checks)\n",
          f);
}

static bool is(const char *arg, const char *s, const char *l) {
    return (s && !strcmp(arg, s)) || !strcmp(arg, l);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "update") == 0) {
        if (argc > 2) {
            fputs("dsk: update takes no arguments\n", stderr);
            return 2;
        }
        return update_run(argv[0]);
    }
    dsk_config cfg;
    config_load(&cfg);
    app_options opts = {0};
    const char *prompt = NULL;
    headless_options hopts = {0};
    resume_options resume = {0};

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        bool has_value = i + 1 < argc;
        if (is(a, "-p", "--print") && has_value) {
            prompt = argv[++i];
        } else if (is(a, "-c", "--continue")) {
            resume.last = true;
        } else if (is(a, "-r", "--resume")) {
            if (has_value && argv[i + 1][0] != '-')
                resume.id = argv[++i];
            else
                resume.pick = true;
        } else if (is(a, "-m", "--model") && has_value) {
            cfg.model = argv[++i];
        } else if (is(a, NULL, "--effort") && has_value) {
            cfg.effort = argv[++i];
        } else if (is(a, NULL, "--no-think")) {
            cfg.thinking = LLM_THINK_OFF;
        } else if (is(a, "-v", "--verbose")) {
            hopts.verbose = true;
        } else if (is(a, "-y", "--yes") || is(a, NULL, "--auto")) {
            hopts.yes = opts.auto_mode = true;
        } else if (is(a, NULL, "--keys")) {
            opts.debug_keys = true;
        } else if (is(a, NULL, "--version")) {
            puts("dsk " DSK_VERSION);
            return 0;
        } else if (is(a, "-h", "--help")) {
            usage(stdout);
            return 0;
        } else {
            fprintf(stderr, "dsk: unknown or incomplete option '%s'\n", a);
            usage(stderr);
            return 2;
        }
    }
    if (!prompt && !isatty(STDIN_FILENO)) prompt = "-"; /* echo hi | dsk */
    hopts.resume = opts.resume = resume;
    if (prompt) return headless_run(&cfg, prompt, &hopts);
    opts.config = &cfg;
    return app_run(&opts);
}

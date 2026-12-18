#include "app/app.h"

#include <stdio.h>
#include <string.h>

static void usage(FILE *f) {
    fputs("usage: fathom [--keys] [--version] [--help]\n"
          "\n"
          "  --keys     show how key presses decode, for debugging terminals\n"
          "  --version  print the version\n",
          f);
}

int main(int argc, char **argv) {
    app_options opts = {0};
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--keys")) {
            opts.debug_keys = true;
        } else if (!strcmp(argv[i], "--version")) {
            puts("fathom " FATHOM_VERSION);
            return 0;
        } else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            usage(stdout);
            return 0;
        } else {
            fprintf(stderr, "fathom: unknown option '%s'\n", argv[i]);
            usage(stderr);
            return 2;
        }
    }
    return app_run(&opts);
}

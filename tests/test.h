#ifndef FATHOM_TEST_H
#define FATHOM_TEST_H

/* A deliberately tiny test harness: CHECK macros and a runner. */

#include <stdio.h>
#include <string.h>

static int test_failures;
static const char *test_current;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "  %s:%d: %s: CHECK(%s)\n", __FILE__, __LINE__, test_current, #cond);  \
            test_failures++;                                                                       \
        }                                                                                          \
    } while (0)

#define CHECK_EQ(a, b)                                                                             \
    do {                                                                                           \
        long long a_ = (long long)(a), b_ = (long long)(b);                                        \
        if (a_ != b_) {                                                                            \
            fprintf(stderr, "  %s:%d: %s: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__,          \
                    test_current, #a, #b, a_, b_);                                                 \
            test_failures++;                                                                       \
        }                                                                                          \
    } while (0)

#define CHECK_STR(s, lit)                                                                          \
    do {                                                                                           \
        str s_ = (s);                                                                              \
        if (s_.n != strlen(lit) || memcmp(s_.p, (lit), s_.n) != 0) {                               \
            fprintf(stderr, "  %s:%d: %s: \"%.*s\" != \"%s\"\n", __FILE__, __LINE__, test_current, \
                    (int)s_.n, s_.p, (lit));                                                       \
            test_failures++;                                                                       \
        }                                                                                          \
    } while (0)

#define RUN(fn)                                                                                    \
    do {                                                                                           \
        test_current = #fn;                                                                        \
        fn();                                                                                      \
    } while (0)

#define TEST_EXIT() (test_failures ? (fprintf(stderr, "%d failure(s)\n", test_failures), 1) : 0)

#endif

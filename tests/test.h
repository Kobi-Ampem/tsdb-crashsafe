/* A minimal test harness: CHECK records a failure and carries on; DONE reports and returns the
 * exit status. */
#ifndef TEST_H
#define TEST_H

#include <stdio.h>

static int t_checks, t_failures;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        t_checks++;                                                                      \
        if (!(cond)) {                                                                   \
            t_failures++;                                                                \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);     \
        }                                                                                \
    } while (0)

#define DONE() (printf("%s: %d checks, %d failed\n", __FILE__, t_checks, t_failures), t_failures != 0)

#endif

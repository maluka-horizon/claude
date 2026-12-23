// Minimal test helpers for programs that run inside Nordlys.
// Every check prints a line; the program exits non-zero if any check failed.
#pragma once
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int t_pass, t_fail;

#define CHECK(cond)                                                                             \
    do {                                                                                        \
        if (cond) {                                                                             \
            t_pass++;                                                                           \
        } else {                                                                                \
            t_fail++;                                                                           \
            printf("  not ok: %s:%d: %s (errno %d: %s)\n", __FILE__, __LINE__, #cond, errno,    \
                   strerror(errno));                                                            \
            fflush(stdout);                                                                     \
        }                                                                                       \
    } while (0)

#define CHECK_EQ(a, b)                                                                          \
    do {                                                                                        \
        long long _a = (long long)(a), _b = (long long)(b);                                     \
        if (_a == _b) {                                                                         \
            t_pass++;                                                                           \
        } else {                                                                                \
            t_fail++;                                                                           \
            printf("  not ok: %s:%d: %s == %s (%lld != %lld, errno %d)\n", __FILE__, __LINE__, #a, \
                   #b, _a, _b, errno);                                                          \
            fflush(stdout);                                                                     \
        }                                                                                       \
    } while (0)

#define SECTION(name)                      \
    do {                                   \
        printf("  section: %s\n", name);   \
        fflush(stdout);                    \
    } while (0)

// The same sources are also built as i386 programs (t_*32) to exercise the
// 32-bit Linux system call layer.
#if defined(__i386__)
#define T_SUFFIX "32"
#else
#define T_SUFFIX ""
#endif

static inline int t_done(const char* name) {
    printf("  %s%s: %d checks passed, %d failed\n", name, T_SUFFIX, t_pass, t_fail);
    fflush(stdout);
    return t_fail ? 1 : 0;
}

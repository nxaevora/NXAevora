/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The test stop switches' parse (runtime/test_stop.h): its seconds, and every value outside 1 to 600. The expected
   values come from the p75-r3b brief, not from the code under test. Only the parse is tested, so the runtime calls
   that the thread would make are no-ops here. */
#include "nx/runtime/test_stop.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include <stddef.h>
#include <stdio.h>

void logf_(int lvl, const char* fmt, ...) {
    (void)lvl;
    (void)fmt;
}

void fatal(const char* fmt, ...) {
    (void)fmt;
    for (;;) { }
}

void plat_sleep_ns(i64 ns) { (void)ns; }

int plat_thread(PThreadFn fn, void* arg, size_t stack) {
    (void)fn;
    (void)arg;
    (void)stack;
    return 0;
}

static int same(const char* text, int actual, int expected) {
    if (actual != expected) {
        printf("test_stop_test: [%s]: got %d, wanted %d\n", text ? text : "(null)", actual, expected);
        return 0;
    }
    return 1;
}

int main(void) {
    struct {
        const char* text;
        int expected;
    } cases[] = {
        {"5", 5}, {"600", 600}, {"601", 0}, {"0", 0}, {"-3", 0}, {"", 0}, {"5s", 0}, {" 5", 0},
    };
    size_t i;

    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        if (!same(cases[i].text, test_stop_seconds(cases[i].text), cases[i].expected)) return 1;
    }
    if (!same("(null)", test_stop_seconds(NULL), 0)) return 1;

    printf("test_stop_test: all cases passed\n");
    return 0;
}

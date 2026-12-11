// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
/* These switches exist so a user run can show the crash page C2 and the host exception box: SNX_TEST_FATAL calls fatal
   and SNX_TEST_CRASH makes an access violation, each on a host thread of its own. A whole number from 1 to 600 is the
   wait in seconds. Nothing runs unless one of the two variables is set. */
#include "nx/runtime/test_stop.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include <stdlib.h>

#define TEST_STOP_MAX_SECONDS 600

int test_stop_seconds(const char* text) {
    long seconds = 0;
    const char* p;

    if (!text || !text[0]) return 0;
    for (p = text; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
        seconds = seconds * 10 + (*p - '0');
        if (seconds > TEST_STOP_MAX_SECONDS) return 0;
    }
    return seconds >= 1 ? (int)seconds : 0;
}

typedef struct {
    int seconds;
    int crash;
} TestStop;

static void test_stop_thread(void* arg) {
    TestStop* stop = (TestStop*)arg;

    plat_sleep_ns((i64)stop->seconds * 1000000000);
    if (stop->crash) {
        volatile int* address = NULL;
        *address = 1;
        return;
    }
    fatal("Test stop (SNX_TEST_FATAL): the engine stopped on purpose to show the error page.");
}

static void test_stop_begin(const char* name, const char* text, int crash, TestStop* stop) {
    int seconds = test_stop_seconds(text);

    if (seconds <= 0) return;
    stop->seconds = seconds;
    stop->crash = crash;
    LOG("test: %s in %d s\n", name, seconds);
    if (plat_thread(test_stop_thread, stop, 0) != 0) LOG("test: %s thread did not start\n", name);
}

void test_stop_start(void) {
    static TestStop fatal_stop;
    static TestStop crash_stop;

    test_stop_begin("SNX_TEST_FATAL", getenv("SNX_TEST_FATAL"), 0, &fatal_stop);
    test_stop_begin("SNX_TEST_CRASH", getenv("SNX_TEST_CRASH"), 1, &crash_stop);
}

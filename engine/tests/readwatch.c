/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The read probe's table (vk/readwatch.c) over a fake page backend: a first access by kind and thread class, two
   entries on one page, a shared access, a rewrite, a full table, the line's window and a fault that is not ours. */
#include "nx/gpu/vk/readwatch.h"
#include "nx/runtime/platform/log.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the fake backend: the guest pages it has guarded now */
#define FAKE_MAX 20000u
static uint64_t g_fake[FAKE_MAX];
static unsigned g_fake_n;

static int fake_has(uint64_t page) {
    for (unsigned i = 0; i < g_fake_n; i++)
        if (g_fake[i] == page) return 1;
    return 0;
}
int readwatch_arm_page(uint64_t page) {
    if (!fake_has(page) && g_fake_n < FAKE_MAX) g_fake[g_fake_n++] = page;
    return 1;
}
void readwatch_disarm_page(uint64_t page) {
    for (unsigned i = 0; i < g_fake_n; i++)
        if (g_fake[i] == page) {
            g_fake[i] = g_fake[--g_fake_n];
            return;
        }
}
static void fake_clear(void) { g_fake_n = 0; }

void logf_(int level, const char* fmt, ...) {
    (void)level;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}
void fatal(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    exit(2);
}

static int failures;
static void check(int ok, const char* what) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}
static ReadWatchCounts counts(unsigned kind) {
    ReadWatchCounts c;
    readwatch_counts(kind, &c);
    return c;
}
static unsigned open_count(void) {
    unsigned open;
    readwatch_totals(NULL, NULL, &open);
    return open;
}

int main(void) {
    readwatch_start(1); /* the switch is on for the test; readwatch_reset clears the tables before each case */
    check(g_readwatch_on == 1, "the switch is on");

    /* one entry of two pages, a game read: one count for its kind, both pages disarmed */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x100000, 0x2000, RW_XFB);
    check(fake_has(0x100) && fake_has(0x101), "both pages of the result are guarded");
    check(readwatch_fault(0x101234, 0, 0) == 1, "the game read is ours");
    {
        ReadWatchCounts c = counts(RW_XFB);
        check(c.cpu_r == 1 && c.cpu_w == 0 && c.rt == 0, "the game's first read is counted");
    }
    check(!fake_has(0x100) && !fake_has(0x101), "both pages are disarmed");
    check(open_count() == 0, "the entry is closed");

    /* a fault in the second page of a two-page entry: ours, and the entry closes */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0xA0000, 0x2000, RW_XFB);
    check(readwatch_fault(0xA1100, 0, 0) == 1, "the second page's fault is ours");
    check(counts(RW_XFB).cpu_r == 1, "the second page's first read is counted");
    check(!fake_has(0xA0) && !fake_has(0xA1), "both pages are disarmed");
    check(open_count() == 0, "the two-page entry is closed");

    /* two entries on one page: the holder counts, the other closes as lost */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x200000, 0x100, RW_XFB);
    readwatch_arm(0x200800, 0x100, RW_DISPATCH);
    check(readwatch_fault(0x200040, 0, 0) == 1, "a fault in the first entry");
    check(counts(RW_XFB).cpu_r == 1, "the entry that holds the address counts");
    check(counts(RW_DISPATCH).lost == 1, "the entry beside it closes as lost");
    check(!fake_has(0x200) && open_count() == 0, "the page is disarmed and both entries closed");

    /* a guarded page with no entry over the address: shared, the entries close as lost */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x300800, 0x100, RW_ATLAS);
    check(readwatch_fault(0x300000, 0, 0) == 1, "a fault on a guarded page outside every entry is ours");
    {
        uint64_t shared;
        readwatch_totals(&shared, NULL, NULL);
        check(shared == 1, "a shared access is counted");
    }
    check(counts(RW_ATLAS).lost == 1, "the page's entry closes as lost");
    check(!fake_has(0x300), "the page is disarmed");

    /* a write by the game, then a read by a runtime thread */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x400000, 0x100, RW_XFB);
    check(readwatch_fault(0x400000, 1, 0) == 1, "a game write");
    check(counts(RW_XFB).cpu_w == 1 && counts(RW_XFB).cpu_r == 0, "the write is counted as cpu_w");
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x410000, 0x100, RW_XFB);
    check(readwatch_fault(0x410000, 0, 1) == 1, "a runtime read");
    check(counts(RW_XFB).rt == 1 && counts(RW_XFB).cpu_r == 0, "a runtime thread's access is counted as rt");

    /* a GPU write over one page rewrites the result there and releases only the pages no entry needs */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x500000, 0x2000, RW_XFB);
    readwatch_arm(0x501000, 0x1000, RW_DISPATCH);
    readwatch_rewrite(0x500000, 0x1000);
    check(counts(RW_XFB).rw == 1 && counts(RW_DISPATCH).rw == 0, "only the overlapping result is rewritten");
    check(!fake_has(0x500) && fake_has(0x501), "a page another entry needs keeps its guard");
    check(open_count() == 1, "the other entry stays open");

    /* a result the probe could not guard: counted, with no page guarded */
    fake_clear();
    readwatch_reset();
    readwatch_skip(0x3000, RW_ATLAS);
    {
        ReadWatchCounts c = counts(RW_ATLAS);
        check(c.out == 1 && c.frag == 1 && c.bytes == 0x3000, "the skipped result is counted as frag");
    }
    check(g_fake_n == 0 && open_count() == 0, "a skipped result guards no page");

    /* a host OS call over one entry's range: it closes as a runtime access, the other entry stays */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0xB0000, 0x1000, RW_XFB);
    readwatch_arm(0xB1000, 0x1000, RW_XFB);
    readwatch_host_access(0xB0200, 0x10);
    check(counts(RW_XFB).rt == 1, "the host access is counted as rt");
    check(!fake_has(0xB0) && fake_has(0xB1), "only the overlapped entry's page is disarmed");
    check(open_count() == 1, "the entry outside the range stays open");

    /* two entries on one page, the host range overlaps the bytes of the first only */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0xC0000, 0x100, RW_XFB);
    readwatch_arm(0xC0800, 0x100, RW_DISPATCH);
    readwatch_host_access(0xC0040, 0x10);
    check(counts(RW_XFB).rt == 1, "the overlapped entry counts as rt");
    check(counts(RW_DISPATCH).lost == 1, "the entry beside it on the page closes as lost");
    check(!fake_has(0xC0) && open_count() == 0, "the page is disarmed and both entries closed");

    /* a full table: the next landing is ignored and guards nothing */
    fake_clear();
    readwatch_reset();
    for (unsigned i = 0; i < READWATCH_ENTRIES; i++) readwatch_arm(0x600000, 0x1000, RW_OTHER);
    check(open_count() == READWATCH_ENTRIES, "the table is full");
    readwatch_arm(0x700000, 0x1000, RW_OTHER);
    {
        uint64_t ignored;
        readwatch_totals(NULL, &ignored, NULL);
        check(ignored == 1 && open_count() == READWATCH_ENTRIES, "the next landing is ignored");
    }
    check(!fake_has(0x700), "the ignored landing arms nothing");

    /* the line prints the window's counts, starts them again, and keeps open */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x800000, 0x100, RW_XFB);
    readwatch_arm(0x810000, 0x100, RW_XFB);
    check(readwatch_fault(0x800000, 0, 0) == 1, "one read before the line");
    {
        char line[READWATCH_LINE_SIZE];
        readwatch_line(line, sizeof line);
        check(strstr(line, "perf-read:") != NULL, "the line's prefix");
        check(strstr(line, "rw_xfb: out=2") != NULL, "the kind's landed count");
        check(strstr(line, "cpu_r=1") != NULL, "the window's read count");
        check(strstr(line, "open=1") != NULL, "the open count");
    }
    check(counts(RW_XFB).cpu_r == 0 && counts(RW_XFB).out == 0, "the line starts the counts again");
    check(open_count() == 1, "the line does not close an entry");

    /* a fault on no guarded page is not ours */
    readwatch_reset();
    check(readwatch_fault(0x900000, 0, 0) == 0, "a page we did not guard is not ours");

    if (failures) return 1;
    printf("readwatch: kinds, thread classes, shared, rewrite, full table and the line\n");
    return 0;
}

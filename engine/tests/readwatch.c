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

/* the host clock the test controls; the line's window length uses it */
static uint64_t g_test_now;
uint64_t plat_ns(void) { return g_test_now; }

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
/* the OS removes the guard of the fault page before the handler runs */
static void fake_fault(uint64_t page) { readwatch_disarm_page(page); }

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
static int line_has(const char* needle) {
    char line[READWATCH_LINE_SIZE];
    readwatch_line(line, sizeof line);
    return strstr(line, needle) != NULL;
}

int main(void) {
    readwatch_start(1); /* the switch is on for the test; readwatch_reset clears the tables before each case */
    check(g_readwatch_on == 1, "the switch is on");
    check(readwatch_step() == 0, "a step with no pending page returns 0");

    /* one entry of two pages, a game read: the only entry closes, DONE, and nothing stays pending (decision 4) */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x100000, 0x2000, RW_XFB);
    check(fake_has(0x100) && fake_has(0x101), "both pages of the result are guarded");
    fake_fault(0x101);
    check(readwatch_fault(0x101234, 0, 0) == RW_FAULT_DONE, "the game read closes the only entry");
    {
        ReadWatchCounts c = counts(RW_XFB);
        check(c.cpu_r == 1 && c.cpu_w == 0 && c.rt == 0, "the game's first read is counted");
    }
    check(!fake_has(0x100) && !fake_has(0x101), "both pages are unguarded");
    check(open_count() == 0, "the entry is closed");
    check(readwatch_step() == 0, "a done fault leaves no pending page");

    /* a fault in the second page of a two-page entry: the entry closes, DONE (decision 4) */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0xA0000, 0x2000, RW_XFB);
    fake_fault(0xA1);
    check(readwatch_fault(0xA1100, 0, 0) == RW_FAULT_DONE, "the second page's fault closes the only entry");
    check(counts(RW_XFB).cpu_r == 1, "the second page's first read is counted");
    check(!fake_has(0xA0) && !fake_has(0xA1), "both pages are unguarded");
    check(open_count() == 0, "the two-page entry is closed");
    check(readwatch_step() == 0, "the closed entry leaves no pending page");

    /* two entries A and B on one page, a game read inside A: A closes, B stays open, the page re-guards (4, 5) */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x200000, 0x100, RW_XFB);
    readwatch_arm(0x200800, 0x100, RW_DISPATCH);
    fake_fault(0x200);
    check(readwatch_fault(0x200040, 0, 0) == RW_FAULT_STEP, "another entry on the page needs the step");
    check(counts(RW_XFB).cpu_r == 1, "the entry that holds the address counts");
    check(counts(RW_DISPATCH).lost == 0, "the entry beside it stays open, not lost");
    check(open_count() == 1, "only the holder is closed");
    check(!fake_has(0x200), "the fault page is unguarded before the step");
    check(readwatch_step() == 1, "the thread has a pending page");
    check(fake_has(0x200), "the page is guarded again after the step");
    check(open_count() == 1, "the other entry stays open after the step");

    /* a guarded page with no entry over the address: shared, entries stay open, the page re-guards (decision 4) */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x300800, 0x100, RW_ATLAS);
    fake_fault(0x300);
    check(readwatch_fault(0x300000, 0, 0) == RW_FAULT_STEP, "a shared access needs the step");
    {
        uint64_t shared;
        readwatch_totals(&shared, NULL, NULL);
        check(shared == 1, "a shared access is counted");
    }
    check(counts(RW_ATLAS).lost == 0, "a fault never counts lost");
    check(open_count() == 1, "the entry stays open");
    check(readwatch_step() == 1, "the shared page is pending");
    check(fake_has(0x300), "the shared page is guarded again after the step");

    /* a runtime fault on a guarded page with no entry over the address: STEP, no shared, nothing closes,
       the page re-guards (decision 4) */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x310800, 0x100, RW_ATLAS);
    fake_fault(0x310);
    check(readwatch_fault(0x310000, 0, 1) == RW_FAULT_STEP, "a runtime access with no entry needs the step");
    {
        uint64_t shared;
        readwatch_totals(&shared, NULL, NULL);
        check(shared == 0, "a runtime thread counts no shared access");
    }
    check(open_count() == 1, "the runtime access closes nothing");
    check(readwatch_step() == 1, "the runtime shared page is pending");
    check(fake_has(0x310), "the runtime shared page is guarded again after the step");

    /* a game write inside the only entry: cpu_w, DONE (decision 4) */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x400000, 0x100, RW_XFB);
    fake_fault(0x400);
    check(readwatch_fault(0x400000, 1, 0) == RW_FAULT_DONE, "a game write closes the only entry");
    check(counts(RW_XFB).cpu_w == 1 && counts(RW_XFB).cpu_r == 0, "the write is counted as cpu_w");
    check(open_count() == 0 && !fake_has(0x400), "the entry closes and the page is unguarded");

    /* a runtime read inside an entry: rt once, the entry stays open and the page re-guards (decisions 4, 5) */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x410000, 0x100, RW_XFB);
    fake_fault(0x410);
    check(readwatch_fault(0x410000, 0, 1) == RW_FAULT_STEP, "a runtime read needs the step");
    check(counts(RW_XFB).rt == 1 && counts(RW_XFB).cpu_r == 0, "a runtime thread's access is counted as rt");
    check(open_count() == 1, "the runtime read closes nothing");
    check(readwatch_step() == 1 && fake_has(0x410), "the page is guarded again after the step");
    fake_fault(0x410);
    check(readwatch_fault(0x410000, 0, 1) == RW_FAULT_STEP, "a second runtime read needs the step");
    check(counts(RW_XFB).rt == 1, "the second runtime read does not add rt again");
    check(readwatch_step() == 1 && fake_has(0x410), "the page is guarded again after the second step");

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

    /* a full result table: the next landing is ignored and guards nothing */
    fake_clear();
    readwatch_reset();
    for (unsigned i = 0; i < READWATCH_ENTRIES; i++)
        readwatch_arm(0x600000ull + (uint64_t)i * 0x1000, 0x1000, RW_OTHER);
    check(open_count() == READWATCH_ENTRIES, "the table is full");
    readwatch_arm(0x3000000, 0x1000, RW_OTHER);
    {
        uint64_t ignored;
        readwatch_totals(NULL, &ignored, NULL);
        check(ignored == 1 && open_count() == READWATCH_ENTRIES, "the next landing is ignored");
    }
    check(!fake_has(0x3000), "the ignored landing arms nothing");

    /* the line prints the window's counts, starts them again, and keeps open */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x800000, 0x100, RW_XFB);
    readwatch_arm(0x810000, 0x100, RW_XFB);
    fake_fault(0x800);
    check(readwatch_fault(0x800000, 0, 0) == RW_FAULT_DONE, "one read before the line");
    {
        char line[READWATCH_LINE_SIZE];
        readwatch_line(line, sizeof line);
        check(strstr(line, "perf-read:") != NULL, "the line's prefix");
        check(strstr(line, "rw_xfb: out=2") != NULL, "the kind's landed count");
        check(strstr(line, "cpu_r=1") != NULL, "the window's read count");
        check(strstr(line, "stray=0") != NULL && strstr(line, "unarmed=0") != NULL, "the new window counts");
        check(strstr(line, "open=1") != NULL, "the open count");
    }
    check(counts(RW_XFB).cpu_r == 0 && counts(RW_XFB).out == 0, "the line starts the counts again");
    check(open_count() == 1, "the line does not close an entry");

    /* a fault on a page in guest memory that the table does not know: handled, stray, no pending page */
    fake_clear();
    readwatch_reset();
    check(readwatch_fault(0x900000, 0, 0) == RW_FAULT_DONE, "an unknown guest page is handled");
    check(readwatch_step() == 0, "an unknown page adds no pending page");
    check(line_has("stray=1"), "an unknown page is counted as stray");

    /* five STEP faults before one step: the first four pages re-guard, the fifth counts unarmed (decision 5) */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0xD0000, 0x5000, RW_XFB); /* pages 0xD0 to 0xD4 */
    for (uint64_t page = 0xD0; page <= 0xD4; page++) {
        fake_fault(page);
        check(readwatch_fault(page << 12, 0, 1) == RW_FAULT_STEP, "each runtime fault needs the step");
    }
    check(counts(RW_XFB).rt == 1, "the runtime access counts rt once");
    check(readwatch_step() == 1, "the thread has pending pages");
    check(fake_has(0xD0) && fake_has(0xD1) && fake_has(0xD2) && fake_has(0xD3), "the first four pages re-guard");
    check(!fake_has(0xD4), "the fifth pending page does not re-guard");
    check(line_has("unarmed=1"), "a page past the fourth counts unarmed");

    /* reuse without tombstones: 3 x 16384 single-page entries on different pages, one by one (decision 6) */
    fake_clear();
    readwatch_reset();
    for (unsigned i = 0; i < 3u * READWATCH_PAGES; i++) {
        const uint64_t addr = 0x1000000ull + (uint64_t)i * 0x1000;
        readwatch_arm(addr, 0x1000, RW_OTHER);
        readwatch_rewrite(addr, 0x1000);
    }
    readwatch_arm(0x20000000, 0x1000, RW_OTHER);
    fake_fault(0x20000);
    check(readwatch_fault(0x20000000, 0, 0) == RW_FAULT_DONE, "a page reused after the deletions is found");
    check(counts(RW_OTHER).cpu_r == 1, "the fault on the reused page is counted");

    /* backward-shift deletion: 4000 single-page entries on different pages are all open at the same time, a
       probe cluster forms; close every second one, then fault the 2000 that stay open (decision 6) */
    fake_clear();
    readwatch_reset();
    for (unsigned i = 0; i < 4000u; i++)
        readwatch_arm(0x30000000ull + (uint64_t)i * 0x1000, 0x1000, RW_OTHER);
    check(open_count() == 4000, "4000 entries are open at the same time");
    {
        int closed_unguarded = 1;
        for (unsigned i = 0; i < 4000u; i += 2) {
            const uint64_t addr = 0x30000000ull + (uint64_t)i * 0x1000;
            readwatch_rewrite(addr, 0x1000);
            if (fake_has(addr >> 12)) closed_unguarded = 0;
        }
        check(closed_unguarded, "every closed page is unguarded");
    }
    check(open_count() == 2000, "every second entry is closed");
    for (unsigned i = 1; i < 4000u; i += 2) {
        const uint64_t addr = 0x30000000ull + (uint64_t)i * 0x1000;
        fake_fault(addr >> 12);
        check(readwatch_fault(addr + 0x100, 0, 0) == RW_FAULT_DONE, "the game read closes the open entry");
    }
    check(counts(RW_OTHER).cpu_r == 2000, "the game reads count 2000");
    check(open_count() == 0, "all 4000 entries are closed");

    /* page entry limit: 64 entries on one page are accepted, the 65th is ignored (decision 6) */
    fake_clear();
    readwatch_reset();
    for (unsigned i = 0; i < READWATCH_PAGE_ENTRIES; i++)
        readwatch_arm(0xE00000ull + (uint64_t)i * 0x10, 0x8, RW_OTHER);
    check(open_count() == READWATCH_PAGE_ENTRIES, "64 entries on one page are accepted");
    check(fake_has(0xE00), "the page is guarded");
    readwatch_arm(0xE00000ull + (uint64_t)READWATCH_PAGE_ENTRIES * 0x10, 0x8, RW_OTHER);
    {
        uint64_t ignored;
        readwatch_totals(NULL, &ignored, NULL);
        check(ignored == 1, "the 65th entry is ignored");
    }
    check(open_count() == READWATCH_PAGE_ENTRIES, "the 65th entry changes nothing");
    check(fake_has(0xE00), "the page keeps its guard");

    /* the runtime's own access: begin removes the guard of a page with an open entry, the entry stays open; the end
       guards it again */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x10000000ull, 0x100, RW_XFB);
    check(fake_has(0x10000), "the result's page is guarded before the runtime's access");
    readwatch_runtime_begin(0x10000000ull, 0x100);
    check(!fake_has(0x10000), "begin removes the guard of a page with an open entry");
    check(open_count() == 1, "the entry stays open through the runtime's access");
    readwatch_runtime_end(0x10000000ull, 0x100);
    check(fake_has(0x10000), "end guards the page again");
    check(open_count() == 1, "the entry is still open after the end");

    /* a page whose entry closed during the pause is not guarded again, and its record is gone */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x11000000ull, 0x100, RW_XFB);
    readwatch_runtime_begin(0x11000000ull, 0x100);
    readwatch_rewrite(0x11000000ull, 0x100);
    check(open_count() == 0, "the rewrite closes the entry during the pause");
    check(!fake_has(0x11000), "the page stays unguarded during the pause");
    readwatch_runtime_end(0x11000000ull, 0x100);
    check(!fake_has(0x11000), "a page with no open entry is not guarded at the end");
    check(readwatch_fault(0x11000000ull, 0, 1) == RW_FAULT_DONE, "the page's record is gone after the end");

    /* a page record stays while the runtime's bracket is open, also after its last entry closed: an arm during
       the pause adds the entry without a guard, and the end guards the page */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x16000000ull, 0x100, RW_XFB);
    readwatch_runtime_begin(0x16000000ull, 0x100);
    readwatch_rewrite(0x16000000ull, 0x100);
    readwatch_arm(0x16000040ull, 0x10, RW_XFB);
    check(!fake_has(0x16000), "an arm on a paused page guards nothing");
    readwatch_runtime_end(0x16000000ull, 0x100);
    check(fake_has(0x16000), "the end guards the page the record kept");
    check(open_count() == 1, "the armed entry is open after the end");

    /* nested brackets on one page: each end keeps the guard off until the last */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x12000000ull, 0x100, RW_XFB);
    readwatch_runtime_begin(0x12000000ull, 0x100);
    readwatch_runtime_begin(0x12000040ull, 0x20);
    check(!fake_has(0x12000), "the page stays unguarded through the second begin");
    readwatch_runtime_end(0x12000000ull, 0x100);
    check(!fake_has(0x12000), "the first end keeps the page unguarded");
    readwatch_runtime_end(0x12000040ull, 0x20);
    check(fake_has(0x12000), "the last end guards the page");

    /* an arm during the pause adds its entry but guards nothing until the pause ends */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x13000000ull, 0x100, RW_XFB);
    readwatch_runtime_begin(0x13000000ull, 0x100);
    readwatch_arm(0x13000040ull, 0x10, RW_DISPATCH);
    check(!fake_has(0x13000), "a result armed during the pause is not guarded then");
    check(open_count() == 2, "the armed entry is open during the pause");
    readwatch_runtime_end(0x13000000ull, 0x100);
    check(fake_has(0x13000), "the end guards the page once");
    check(open_count() == 2, "both entries stay open");

    /* an end with no begin changes no guard and keeps the entry */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x14000000ull, 0x100, RW_XFB);
    readwatch_runtime_end(0x14000000ull, 0x100);
    check(fake_has(0x14000), "an end with no begin keeps the guard");
    check(open_count() == 1, "an end with no begin keeps the entry");

    /* the line's window: the first call starts it, 10 s of host time makes the next due, then a new window starts */
    readwatch_reset();
    check(readwatch_window_due(1000000000ull) == 0, "the first window call is not due");
    check(readwatch_window_due(1000000000ull + READWATCH_WINDOW_NS - 1) == 0, "one ns before 10 s is not due");
    check(readwatch_window_due(1000000000ull + READWATCH_WINDOW_NS) == 1, "10 s is due");
    check(readwatch_window_due(1000000000ull + READWATCH_WINDOW_NS) == 0, "the new window starts at that call");
    check(readwatch_window_due(1000000000ull + 2 * READWATCH_WINDOW_NS) == 1, "10 s later is due again");

    /* the line counts the guard faults by thread class, the steps that guarded, and resets them */
    fake_clear();
    readwatch_reset();
    readwatch_arm(0x15000000ull, 0x100, RW_XFB);
    readwatch_arm(0x15000040ull, 0x10, RW_DISPATCH);
    fake_fault(0x15000);
    check(readwatch_fault(0x15000000ull, 0, 0) == RW_FAULT_STEP, "a guest fault with another entry steps");
    fake_fault(0x15000);
    check(readwatch_fault(0x15000040ull, 0, 1) == RW_FAULT_STEP, "a runtime fault steps");
    check(readwatch_step() == 1, "the step guards the page");
    {
        char line[READWATCH_LINE_SIZE];
        readwatch_line(line, sizeof line);
        check(strstr(line, "faults_guest=1") != NULL, "the line counts the guest faults");
        check(strstr(line, "faults_rt=1") != NULL, "the line counts the runtime faults");
        check(strstr(line, "steps=1") != NULL, "the line counts the steps that guarded");
        check(strstr(line, "window_ms=") != NULL, "the line shows the window length");
    }
    {
        char line[READWATCH_LINE_SIZE];
        readwatch_line(line, sizeof line);
        check(strstr(line, "faults_guest=0") != NULL && strstr(line, "faults_rt=0") != NULL,
              "the line starts the fault counts again");
        check(strstr(line, "steps=0") != NULL, "the line starts the step count again");
    }

    /* spread pages from an LCG: some share a hash slot; after every second record is removed each remaining page is
       still found, which needs the backward shift of page_remove_slot */
    fake_clear();
    readwatch_reset();
    {
        uint64_t page[400];
        uint32_t x = 0x12345678u;
        for (unsigned i = 0; i < 400u; i++) {
            x = x * 1664525u + 1013904223u;
            page[i] = x;
            readwatch_arm(page[i] << 12, 0x1000, RW_OTHER);
        }
        for (unsigned i = 0; i < 400u; i += 2) readwatch_rewrite(page[i] << 12, 0x1000);
        check(open_count() == 200, "half the spread records are closed");
        for (unsigned i = 1; i < 400u; i += 2) {
            fake_fault(page[i]);
            check(readwatch_fault(page[i] << 12, 0, 0) == RW_FAULT_DONE, "a remaining spread page closes its entry");
        }
        check(counts(RW_OTHER).cpu_r == 200, "every remaining spread page is still found");
    }

    if (failures) return 1;
    printf("readwatch: kinds, thread classes, shared, rewrite, full table, runtime brackets and the line\n");
    return 0;
}

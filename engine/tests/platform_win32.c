/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Windows platform layer's placeholder reservation (platform/plat_win32.c): 64 KiB units, a commit that crosses a
   unit boundary, the write watch one unit at a time, decommit zeroing and the single reservation */
#include "nx/runtime/platform/plat_win32.c"
#include <stdarg.h>
#include <stdio.h>

void logf_(int lvl, const char* fmt, ...) {
    va_list ap;
    (void)lvl;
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
void log_crash_mode(void) {}
void crash_report(void* host_pc, void* fault, int sig) {
    (void)host_pc;
    (void)fault;
    (void)sig;
}
void plat_prof_add_thread(HANDLE h) { (void)h; }

static unsigned checks, failures;
#define CHECK(c, what)                                                                                                 \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(c)) {                                                                                                    \
            failures++;                                                                                                \
            printf("FAIL line %d: %s\n", __LINE__, what);                                                              \
        }                                                                                                              \
    } while (0)

static u8* g_base;
static u64 g_pages[8]; /* the offsets of the reported pages */
static unsigned g_count;
static void on_written(u8* p, u64 size) {
    (void)size;
    if (g_count < sizeof g_pages / sizeof *g_pages) g_pages[g_count++] = (u64)(p - g_base);
}
static int has_page(u64 off) {
    unsigned i;
    for (i = 0; i < g_count; i++)
        if (g_pages[i] == off) return 1;
    return 0;
}
static int scan_all(u64 size) {
    g_count = 0;
    return plat_ww_scan(g_base, size, on_written);
}

int main(void) {
    MEMORY_BASIC_INFORMATION info;
    u8* base;
    u64 last;

    setvbuf(stdout, NULL, _IONBF, 0); /* each section says it started, so a crash shows where it happened */
    printf("placeholder reservation and commit\n");
    base = plat_vm_reserve((u64)1 << 20);
    CHECK(base != NULL, "no reservation");
    if (!base) return 1;
    g_base = base;
    CHECK(plat_alias_unit() == 65536, "the unit is not 64 KiB");
    last = 2 * 65536 - 4096; /* the last page of unit 1 */
    CHECK(VirtualQuery(base + 2 * 65536, &info, sizeof info) == sizeof info && info.State == MEM_RESERVE,
          "unit 2 is not reserved before a commit");
    CHECK(!plat_vm_commit(base + last, 2 * 4096), "commit across the unit 1 and unit 2 boundary failed");
    base[last] = 1;
    base[2 * 65536] = 2;
    CHECK(!scan_all((u64)1 << 20), "scan of the whole reservation failed");
    CHECK(g_count == 2, "not exactly two pages reported");
    CHECK(has_page(last) && has_page(2 * 65536), "the written pages were not the two committed ones");
    CHECK(!scan_all((u64)1 << 20) && g_count == 0, "a second scan reported pages again");
    /* Page 15 is bit 15, 0x8000, the last page of unit 1; page 0 is bit 0, 0x1, the first page of unit 2.
       The commit touches only these pages, so each unit's mask is exactly that bit. */
    CHECK(unit_state(g_unit_table[1]) == UNIT_PRIVATE && unit_commit(g_unit_table[1]) == 0x8000,
          "unit 1 is not private with only page 15 committed");
    CHECK(unit_state(g_unit_table[2]) == UNIT_PRIVATE && unit_commit(g_unit_table[2]) == 0x1,
          "unit 2 is not private with only page 0 committed");
    CHECK(unit_state(g_unit_table[0]) == UNIT_PLACEHOLDER, "unit 0 is not a placeholder");
    CHECK(unit_state(g_unit_table[3]) == UNIT_PLACEHOLDER, "unit 3 is not a placeholder");

    printf("decommit and commit again\n");
    plat_vm_decommit(base + 2 * 65536, 4096); /* page 0 of unit 2, written above */
    CHECK(unit_state(g_unit_table[2]) == UNIT_PRIVATE && unit_commit(g_unit_table[2]) == 0,
          "unit 2 is not private with an empty mask after the decommit");
    CHECK(!plat_vm_commit(base + 2 * 65536, 4096), "the decommitted page did not commit again");
    CHECK(base[2 * 65536] == 0, "the page is not zero after decommit and commit");
    CHECK(!scan_all(4096) && g_count == 0, "a scan of placeholder units reported pages"); /* unit 0 only */

    printf("split order\n");
    CHECK(!plat_vm_commit(base + 6 * 65536, 4096), "commit of unit 6 failed");
    CHECK(unit_state(g_unit_table[6]) == UNIT_PRIVATE, "unit 6 is not private");
    if (unit_state(g_unit_table[6]) == UNIT_PRIVATE) {
        base[6 * 65536] = 6;
        CHECK(base[6 * 65536] == 6, "the byte of unit 6 did not read back");
    }
    /* a second commit in the same unit adds page 1 (bit 1) to page 0 (bit 0): 0x3 */
    CHECK(!plat_vm_commit(base + 6 * 65536 + 4096, 4096) && unit_commit(g_unit_table[6]) == 0x3,
          "a second commit in unit 6 did not keep the first page in the mask");
    CHECK(!plat_vm_commit(base + 5 * 65536, 4096), "commit of unit 5 failed");
    CHECK(unit_state(g_unit_table[5]) == UNIT_PRIVATE, "unit 5 is not private");
    if (unit_state(g_unit_table[5]) == UNIT_PRIVATE) {
        base[5 * 65536] = 5;
        CHECK(base[5 * 65536] == 5, "the byte of unit 5 did not read back");
    }
    CHECK(!plat_vm_commit(base + 15 * 65536, 4096), "commit of unit 15 failed");
    CHECK(unit_state(g_unit_table[15]) == UNIT_PRIVATE, "unit 15 is not private");
    if (unit_state(g_unit_table[15]) == UNIT_PRIVATE) {
        base[15 * 65536] = 15;
        CHECK(base[15 * 65536] == 15, "the byte of unit 15 did not read back");
    }

    printf("one reservation only\n");
    errno = 0;
    CHECK(plat_vm_reserve(4096) == NULL && errno == EBUSY, "a second reservation was not refused with EBUSY");

    printf("%u checks, %u failed\n", checks, failures);
    return failures != 0;
}

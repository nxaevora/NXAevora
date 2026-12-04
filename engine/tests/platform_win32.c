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
static int scan_unit(u8* p) {
    g_count = 0;
    return plat_ww_scan(p, UNIT_BYTES, on_written);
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

    printf("alias pool init\n");
    CHECK(!plat_alias_init((u64)4 * UNIT_BYTES), "init failed");
    CHECK(plat_alias_mirror() != NULL, "no mirror after init");
    if (plat_alias_mirror()) {
        u8* mirror = plat_alias_mirror();
        u32 a = 0x11223344u, b = 0x55667788u, c = 0x99aabbu;
        u8 marker[16];
        u8* host;
        u64 rec7;

        printf("alias pool views\n");
        CHECK(!plat_alias_map(base + 3 * UNIT_BYTES, 0, 2 * UNIT_BYTES), "map of units 3 and 4 failed");
        CHECK(!plat_alias_map(base + 10 * UNIT_BYTES, 0, UNIT_BYTES), "map of unit 10 failed");
        CHECK(unit_state(g_unit_table[3]) == UNIT_VIEW && unit_section(g_unit_table[3]) == 0,
              "unit 3 is not a view at pool offset 0");
        CHECK(unit_state(g_unit_table[4]) == UNIT_VIEW && unit_section(g_unit_table[4]) == 16,
              "unit 4 is not a view at pool page 16");
        CHECK(unit_commit(g_unit_table[3]) == 0xFFFF, "unit 3 does not record all 16 committed pages");
        CHECK(!plat_alias_write(0, &a, sizeof a), "pool write at offset 0 failed");
        CHECK(*(volatile u32*)(void*)(base + 3 * UNIT_BYTES) == a, "unit 3 does not show the pool write");
        CHECK(*(volatile u32*)(void*)(base + 10 * UNIT_BYTES) == a, "unit 10 does not show the pool write");
        CHECK(((volatile u32*)(void*)mirror)[0] == a, "the mirror does not show the pool write");
        CHECK(!plat_alias_write(UNIT_BYTES, &b, sizeof b), "pool write at one unit failed");
        CHECK(*(volatile u32*)(void*)(base + 4 * UNIT_BYTES) == b, "unit 4 does not show its pool write");
        CHECK(((volatile u32*)(void*)(mirror + UNIT_BYTES))[0] == b, "the mirror does not show the unit 4 write");
        *(volatile u32*)(void*)(base + 10 * UNIT_BYTES) = c;
        CHECK(*(volatile u32*)(void*)(base + 3 * UNIT_BYTES) == c, "a write at unit 10 does not show at unit 3");
        CHECK(((volatile u32*)(void*)mirror)[0] == c, "the mirror does not show the write at unit 10");

        printf("alias pool write tracking\n");
        CHECK(!plat_alias_map(base + 9 * UNIT_BYTES, UNIT_BYTES, UNIT_BYTES), "map of the tracking unit 9 failed");
        CHECK(!scan_unit(base + 9 * UNIT_BYTES) && g_count == 0, "the first scan after a map reported a page");
        *(volatile u8*)(void*)(base + 9 * UNIT_BYTES) = 0x31;
        CHECK(!scan_unit(base + 9 * UNIT_BYTES) && g_count == 1 && has_page(9 * UNIT_BYTES),
              "a write through the view was not reported");
        CHECK(!has_page(9 * UNIT_BYTES + 4096), "the neighbour page of the view was reported");
        CHECK(!scan_unit(base + 9 * UNIT_BYTES) && g_count == 0, "a second scan reported a page again");
        CHECK(!plat_alias_write(UNIT_BYTES, &a, sizeof a), "the mirror write failed");
        CHECK(!scan_unit(base + 9 * UNIT_BYTES) && g_count == 1 && has_page(9 * UNIT_BYTES),
              "a mirror write was not reported through the view");
        CHECK(!plat_alias_unmap(base + 9 * UNIT_BYTES, UNIT_BYTES), "unmap of the tracking unit 9 failed");
        CHECK(!plat_alias_map(base + 9 * UNIT_BYTES, UNIT_BYTES, UNIT_BYTES), "map of unit 9 again failed");
        CHECK(!scan_unit(base + 9 * UNIT_BYTES) && g_count == 0, "the first scan after a remap reported a page");

        printf("alias pool host view\n");
        host = plat_alias_host(0, UNIT_BYTES);
        CHECK(host != NULL, "host view of offset 0 failed");
        if (host) {
            CHECK(((volatile u32*)(void*)host)[0] == c, "the host view does not show the pool data");
            plat_alias_host_free(host, UNIT_BYTES);
        }

        printf("alias pool unit rule\n");
        rec7 = g_unit_table[7];
        CHECK(plat_alias_map(base + 7 * UNIT_BYTES, 0, 4096) == -1, "a 4 KiB map size was accepted");
        CHECK(g_unit_table[7] == rec7, "the record changed after a refused map size");
        CHECK(plat_alias_map(base + 7 * UNIT_BYTES, 4096, UNIT_BYTES) == -1, "a 4 KiB map offset was accepted");
        CHECK(g_unit_table[7] == rec7, "the record changed after a refused map offset");

        printf("alias pool over a private unit\n");
        /* the whole unit: a partly committed one is split out with the same release the map must do */
        CHECK(!plat_vm_commit(base + 8 * UNIT_BYTES, UNIT_BYTES), "commit of unit 8 failed");
        base[8 * UNIT_BYTES] = 0x5a;
        CHECK(unit_state(g_unit_table[8]) == UNIT_PRIVATE, "unit 8 is not private before the map");
        CHECK(!plat_alias_map(base + 8 * UNIT_BYTES, 0, UNIT_BYTES), "map over the private unit 8 failed");
        CHECK(unit_state(g_unit_table[8]) == UNIT_VIEW, "unit 8 is not a view after the map");
        CHECK(base[8 * UNIT_BYTES] == (u8)c, "the private data survived the map");

        printf("alias pool unmap\n");
        CHECK(!plat_alias_unmap(base + 3 * UNIT_BYTES, UNIT_BYTES), "unmap of unit 3 failed");
        CHECK(unit_state(g_unit_table[3]) == UNIT_PLACEHOLDER && unit_commit(g_unit_table[3]) == 0 &&
                  unit_section(g_unit_table[3]) == 0,
              "unit 3 is not a placeholder with an empty record after the unmap");
        CHECK(!plat_vm_commit(base + 3 * UNIT_BYTES, 4096), "commit after the unmap failed");
        CHECK(base[3 * UNIT_BYTES] == 0, "the page is not zero after the unmap and commit");

        printf("alias pool offset\n");
        {
            u64 off = ~0ull;
            CHECK(plat_alias_offset(base + 4 * UNIT_BYTES + 0x123, &off) == 0 && off == UNIT_BYTES + 0x123,
                  "unit 4's view offset is not one unit plus 0x123");
            CHECK(plat_alias_offset(base, &off) == 1, "a placeholder unit is reported as a view");
            CHECK(plat_alias_offset(base + 3 * UNIT_BYTES + 0x123, &off) == 1, "unit 3 is a view after the unmap");
        }

        printf("alias pool free and zero\n");
        CHECK(!plat_alias_map(base + 11 * UNIT_BYTES, 2 * UNIT_BYTES, UNIT_BYTES), "map of unit 11 failed");
        memset(marker, 0xAB, sizeof marker);
        CHECK(!plat_alias_write(2 * UNIT_BYTES, marker, sizeof marker), "the marker write failed");
        CHECK(((volatile u8*)(void*)(mirror + 2 * UNIT_BYTES))[0] == 0xAB, "the marker did not land in the pool");
        plat_alias_free(2 * UNIT_BYTES, 4096);
        plat_alias_zero(2 * UNIT_BYTES, 4096);
        CHECK(((volatile u8*)(void*)(mirror + 2 * UNIT_BYTES))[0] == 0, "the mirror is not zero after free and zero");
        CHECK(*(volatile u8*)(void*)(base + 11 * UNIT_BYTES) == 0, "the view is not zero after free and zero");

        printf("alias pool zero without a free\n");
        CHECK(!plat_alias_map(base + 12 * UNIT_BYTES, 3 * UNIT_BYTES, UNIT_BYTES), "map of unit 12 failed");
        CHECK(!plat_alias_write(3 * UNIT_BYTES, marker, sizeof marker), "the second marker write failed");
        plat_alias_zero(3 * UNIT_BYTES, 4096);
        CHECK(((volatile u8*)(void*)(mirror + 3 * UNIT_BYTES))[0] == 0, "the mirror is not zero after zero");
        CHECK(*(volatile u8*)(void*)(base + 12 * UNIT_BYTES) == 0, "the view is not zero after zero");
    }

    printf("%u checks, %u failed\n", checks, failures);
    return failures != 0;
}

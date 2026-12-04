/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The unit record's bit helpers (platform/plat_unit.h): the state, the commit mask, the page mask of a range and the
   unit index. Every host compiles the same bits */
#include "nx/runtime/platform/plat_unit.h"
#include <stdio.h>

static unsigned checks, failures;
#define CHECK(c, what)                                                                                                 \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(c)) {                                                                                                    \
            failures++;                                                                                                \
            printf("FAIL line %d: %s\n", __LINE__, what);                                                              \
        }                                                                                                              \
    } while (0)

int main(void) {
    uint64_t record, base;

    /* bits 0-1 hold the state: private is 01, so 1 */
    record = unit_set_state(0, UNIT_PRIVATE);
    CHECK(record == 1, "set state private");
    CHECK(unit_state(record) == UNIT_PRIVATE, "get state private");
    /* bits 2-17 hold the commit mask: page 1 is bit 1, at 0x2 << 2 = 0x8 */
    record = unit_set_commit(record, 0x2);
    CHECK(record == 0x9, "set commit page 1 kept the state");
    CHECK(unit_commit(record) == 0x2, "get commit page 1");
    CHECK(unit_state(record) == UNIT_PRIVATE, "the commit kept the state");
    /* bits 18-41 hold the section offset: 1 is 1 << 18 = 0x40000, which neither setter touches */
    record = 1ull << UNIT_SECTION_SHIFT;
    record = unit_set_state(record, UNIT_VIEW);
    record = unit_set_commit(record, 0x2);
    CHECK(record == ((1ull << UNIT_SECTION_SHIFT) | (0x2 << UNIT_COMMIT_SHIFT) | UNIT_VIEW), "other fields kept");
    CHECK((record & UNIT_SECTION_MASK) == (1ull << UNIT_SECTION_SHIFT), "section offset kept");
    CHECK(unit_state(record) == UNIT_VIEW && unit_commit(record) == 0x2, "state and mask set and get");

    /* one byte inside page 1 covers that page: bit 1, 0x2 */
    CHECK(unit_range_pages(0x1000, 1) == 0x2, "one page");
    /* 0x1234 to 0x2233 covers pages 1 and 2: 0x2 | 0x4 = 0x6 */
    CHECK(unit_range_pages(0x1234, 0x1000) == 0x6, "a range inside pages");
    CHECK(unit_range_pages(0, UNIT_BYTES) == 0xFFFF, "the whole unit");
    CHECK(unit_range_pages(0, 0) == 0, "an empty range");

    /* the first byte of unit 3 is 3 * 64 KiB, its last one byte less */
    base = 0x10000000;
    CHECK(unit_index(base, base + 3 * UNIT_BYTES) == 3, "the first byte of unit 3");
    CHECK(unit_index(base, base + 4 * UNIT_BYTES - 1) == 3, "the last byte of unit 3");

    printf("%u checks, %u failed\n", checks, failures);
    return failures != 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The record of one unit of the guest's address space: its state, the 4 KiB pages committed in it and, for a later
   view, the pool's offset. Pure bit work, no OS call, so every host compiles it (tests/plat_unit.c) */
#ifndef SNX_RUNTIME_PLATFORM_PLAT_UNIT_H
#define SNX_RUNTIME_PLATFORM_PLAT_UNIT_H
#include <stdint.h>

#define UNIT_STATE_SHIFT 0
#define UNIT_STATE_WIDTH 2
#define UNIT_STATE_MASK ((1ull << UNIT_STATE_WIDTH) - 1)
#define UNIT_COMMIT_SHIFT 2
#define UNIT_COMMIT_WIDTH 16 /* one bit for each 4 KiB page of the unit */
#define UNIT_COMMIT_MASK (((1ull << UNIT_COMMIT_WIDTH) - 1) << UNIT_COMMIT_SHIFT)
#define UNIT_SECTION_SHIFT 18
#define UNIT_SECTION_WIDTH 24 /* the pool's offset, in 4 KiB pages, of a view's first page */
#define UNIT_SECTION_MASK (((1ull << UNIT_SECTION_WIDTH) - 1) << UNIT_SECTION_SHIFT)
#define UNIT_ARMED_SHIFT 42
#define UNIT_ARMED_WIDTH 16 /* one bit for each 4 KiB page of the unit, a trapped page at its index */
#define UNIT_ARMED_MASK (((1ull << UNIT_ARMED_WIDTH) - 1) << UNIT_ARMED_SHIFT)

#define UNIT_PLACEHOLDER 0
#define UNIT_PRIVATE 1
#define UNIT_VIEW 2 /* the unit is mapped as a view of the pool */

#define UNIT_PAGE_SHIFT 12
#define UNIT_PAGE_MASK ((1ull << UNIT_PAGE_SHIFT) - 1)
#define UNIT_BYTES (1ull << 16) /* 64 KiB: the placeholder layout's unit */
#define UNIT_PAGES (UNIT_BYTES >> UNIT_PAGE_SHIFT)

static inline uint64_t unit_state(uint64_t record) { return record & UNIT_STATE_MASK; }
static inline uint64_t unit_set_state(uint64_t record, uint64_t state) {
    return (record & ~UNIT_STATE_MASK) | ((state << UNIT_STATE_SHIFT) & UNIT_STATE_MASK);
}
static inline uint64_t unit_commit(uint64_t record) { return (record & UNIT_COMMIT_MASK) >> UNIT_COMMIT_SHIFT; }
static inline uint64_t unit_set_commit(uint64_t record, uint64_t mask) {
    return (record & ~UNIT_COMMIT_MASK) | ((mask << UNIT_COMMIT_SHIFT) & UNIT_COMMIT_MASK);
}
static inline uint64_t unit_section(uint64_t record) { return (record & UNIT_SECTION_MASK) >> UNIT_SECTION_SHIFT; }
static inline uint64_t unit_set_section(uint64_t record, uint64_t page) {
    return (record & ~UNIT_SECTION_MASK) | ((page << UNIT_SECTION_SHIFT) & UNIT_SECTION_MASK);
}
static inline uint64_t unit_armed(uint64_t record) { return (record & UNIT_ARMED_MASK) >> UNIT_ARMED_SHIFT; }
static inline uint64_t unit_set_armed(uint64_t record, uint64_t mask) {
    return (record & ~UNIT_ARMED_MASK) | ((mask << UNIT_ARMED_SHIFT) & UNIT_ARMED_MASK);
}
/* The 4 KiB pages that [offset, offset + size), inside one unit, covers once its ends are rounded to whole pages */
static inline uint64_t unit_range_pages(uint64_t offset, uint64_t size) {
    uint64_t first, end;
    if (!size || offset >= UNIT_BYTES) return 0;
    first = offset >> UNIT_PAGE_SHIFT;
    end = (offset + size + UNIT_PAGE_MASK) >> UNIT_PAGE_SHIFT;
    if (first >= UNIT_PAGES) return 0;
    if (end > UNIT_PAGES) end = UNIT_PAGES;
    return ((1ull << (end - first)) - 1) << first;
}
/* The index of address in the table, whose base is the reservation's first byte */
static inline uint64_t unit_index(uint64_t base, uint64_t address) { return (address - base) / UNIT_BYTES; }
#endif

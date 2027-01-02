/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* Guest bytes waiting for Asagiri readback. These writes have no VkOwnRes
   and cannot use own_begin's page traps on Windows. A CPU access can land
   a slice early. Flush lands all remaining bytes before guest synchronization
   makes the submission visible, including to direct recompiled loads. */
#include "nx/w23.h"
#include "nx/w26_bridge.h"
WDiag* w_watch;
#include "nx/memory/own.h"
#include "common/filesystem/host.h"
#include "nx/runtime/platform/log.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct Watch {
    u64 cpu, end, gva;
    OwnWatchLand land;
    void* ctx;
    u32 wseen;
    size_t bound_idx;
    size_t multi_idx;
    struct Watch *prev, *next;
    struct Watch *pg_prev, *pg_next;
} Watch;

typedef struct {
    u64 cpu, end;
} LiveBound;

typedef struct {
    u64 cpu, end, gva;
    OwnWatchLand land;
    void* ctx;
    u64 seq;
} WatchSpan;

enum {
    PENDING_INLINE_CAP = 64,
    PENDING_STASH_MAX = 65536,
    BULK_STACK_CAP = 64,
    LANDING_SLOTS_MAX = 16,
    LIVE_REGION_SHIFT = 12,
    LIVE_REGION_SLOTS = 262144,
    LIVE_REGION_MASK = LIVE_REGION_SLOTS - 1,
    LIVE_LINE_SHIFT = 4,
    LIVE_LINE_SLOTS = 262144,
    LIVE_LINE_MASK = LIVE_LINE_SLOTS - 1,
    LIVE_LINE_MAX_SPAN = 256,
    LIVE_SUBLINE_SHIFT = 6,
    LIVE_SUBLINE_SLOTS = 65536,
    LIVE_SUBLINE_MASK = LIVE_SUBLINE_SLOTS - 1,
    LIVE_SUBLINE_PRECISE_SHIFT = 5,
    LIVE_SUBLINE_PRECISE_SLOTS = 262144,
    LIVE_SUBLINE_PRECISE_MASK = LIVE_SUBLINE_PRECISE_SLOTS - 1,
    LIVE_SUBLINE_MAX_SPAN = 4096,
    LIVE_HUGE_SLOTS = 65536,
    LIVE_HUGE_MASK = LIVE_HUGE_SLOTS - 1,
    LIVE_HUGE_PRECISE_SLOTS = 262144,
    LIVE_HUGE_PRECISE_MASK = LIVE_HUGE_PRECISE_SLOTS - 1,
    LIVE_PAGE_BUCKETS = 4096,
    LIVE_PAGE_MASK = LIVE_PAGE_BUCKETS - 1,
    LIVE_MULTI_SLOTS = 16384,
    LIVE_MULTI_MASK = LIVE_MULTI_SLOTS - 1,
    LIVE_EXACT_MIN_CAP = 256,
    WATCH_FREE_MAX = 4096,
};

typedef struct {
    u64 lo, hi;
    int active;
    int is_wide;
} LandingSlot;

typedef struct {
    WatchSpan* items;
    size_t count, cap;
    WatchSpan inline_items[PENDING_INLINE_CAP];
} PendingBuf;

typedef struct {
    Watch** slots;
    size_t cap, count;
} LiveExactTab;

int g_own_watch_any;
int g_w27_watch_fast;
int g_w28_watch_single_tier;
int g_w29_watch_precise;
static int g_own_watch_landing_full;
/* Writers hold ranges. Replacements publish the new coverage before removing the old.
   Mark removals and rebuilds odd so readers cannot combine misses from different tiers. */
static u64 filter_seq;
static void filter_seq_step(void) {
    const u64 seq = __atomic_load_n(&filter_seq, __ATOMIC_RELAXED);
    __atomic_store_n(&filter_seq, seq + 1, __ATOMIC_RELEASE);
}
static u32 live_region[LIVE_REGION_SLOTS];
static u32 live_large_region[LIVE_REGION_SLOTS];
static u32 live_line[LIVE_LINE_SLOTS];
static u32 live_subline[LIVE_SUBLINE_PRECISE_SLOTS];
static u32 live_huge_region[LIVE_HUGE_PRECISE_SLOTS];
typedef struct {
    Watch *head, *tail;
    size_t count;
} WatchQueue;
static WatchQueue live;
static LiveExactTab live_exact;
static LiveBound* live_bounds;
static Watch** live_vec;
static size_t live_bounds_count, live_bounds_cap;
static Watch* live_page_head[LIVE_PAGE_BUCKETS];
static LiveBound* live_multi_bounds;
static Watch** live_multi_vec;
static size_t live_multi_count, live_multi_cap;
static u32 live_multi_region[LIVE_MULTI_SLOTS];
static int live_has_alias;
static u64 live_insert_gen;
static int g_watch_profile_on;
static u64 g_watch_prof_ns, g_watch_prof_lock_ns, g_watch_prof_wait_ns, g_watch_prof_land_ns;
static u64 g_watch_prof_calls, g_watch_prof_fp, g_watch_prof_hits;
static u64 g_watch_prof_fp_wide_read, g_watch_prof_fp_large_reg, g_watch_prof_fp_same_line;
static LandingSlot landing_slots[LANDING_SLOTS_MAX];
static u32 landing_active_count;
static u32 landing_waiters;
#if defined(_WIN32)
static CONDITION_VARIABLE landing_cv = CONDITION_VARIABLE_INIT;
#else
static pthread_cond_t landing_cv = PTHREAD_COND_INITIALIZER;
#endif
static WatchSpan* pending_stash;
static size_t pending_stash_cap;
static int pending_stash_avail;
static OwnWatchSpan* bulk_spans;
static size_t bulk_spans_cap;
static OwnWatchAcquireBulkFn g_acquire_bulk_fn;
static Watch* watch_free_head;
static size_t watch_free_count;
static PMutex ranges = PMUTEX_INIT;
/* Keep unaccepted ranges private. A submission that gets rejected will
   never signal its fence. Neither the producer nor a reader may wait on it. */
static _Thread_local PendingBuf pending;
static _Thread_local int submitting, reading, pending_merged;

void own_watch_begin(void) {
    submitting = submitting ? 2 : 1; /* Nested begin cannot use private radix scratch. */
    pending_merged = 0;
}

static Watch* watch_new(void) {
    Watch* w = malloc(sizeof *w);
    if (!w) fatal("Out of memory tracking an Asagiri GPU write");
    return w;
}

static Watch* watch_alloc_locked(void) {
    if (watch_free_head) {
        Watch* w = watch_free_head;
        watch_free_head = w->next;
        watch_free_count--;
        return w;
    }
    return watch_new();
}

static void watch_free_locked(Watch* w) {
    if (watch_free_count < WATCH_FREE_MAX) {
        w->next = watch_free_head;
        watch_free_head = w;
        watch_free_count++;
        return;
    }
    free(w);
}

static size_t live_exact_home(u64 cpu, u64 end, u64 gva, size_t cap) {
    u64 h = cpu * UINT64_C(0x9e3779b97f4a7c15);
    h ^= (end * UINT64_C(0xbf58476d1ce4e5b9)) >> 17;
    h ^= gva * UINT64_C(0x94d049bb133111eb);
    h ^= h >> 31;
    return (size_t)(h & (u64)(cap - 1));
}

static void live_exact_grow(void) {
    const size_t new_cap = live_exact.cap ? live_exact.cap * 2u : LIVE_EXACT_MIN_CAP;
    if (new_cap > SIZE_MAX / sizeof *live_exact.slots) fatal("Out of memory tracking an Asagiri GPU write");
    Watch** slots = calloc(new_cap, sizeof *slots);
    if (!slots) fatal("Out of memory tracking an Asagiri GPU write");
    const size_t mask = new_cap - 1;
    for (size_t i = 0; i < live_exact.cap; i++) {
        Watch* w = live_exact.slots[i];
        if (!w) continue;
        size_t pos = live_exact_home(w->cpu, w->end, w->gva, new_cap);
        while (slots[pos]) pos = (pos + 1) & mask;
        slots[pos] = w;
    }
    free(live_exact.slots);
    live_exact.slots = slots;
    live_exact.cap = new_cap;
}

static void live_exact_insert(Watch* w) {
    if ((live_exact.count + 1) * 2u > live_exact.cap) live_exact_grow();
    const size_t mask = live_exact.cap - 1;
    size_t pos = live_exact_home(w->cpu, w->end, w->gva, live_exact.cap);
    while (live_exact.slots[pos]) pos = (pos + 1) & mask;
    live_exact.slots[pos] = w;
    live_exact.count++;
}

static Watch* live_exact_find(u64 cpu, u64 end, u64 gva, OwnWatchLand land, void* ctx) {
    if (!live_exact.count) return NULL;
    const size_t mask = live_exact.cap - 1;
    size_t pos = live_exact_home(cpu, end, gva, live_exact.cap);
    while (live_exact.slots[pos]) {
        Watch* w = live_exact.slots[pos];
        if (w->cpu == cpu && w->end == end && w->gva == gva && w->land == land && w->ctx == ctx) return w;
        pos = (pos + 1) & mask;
    }
    return NULL;
}

static Watch* live_exact_find_wseen(u64 cpu, u64 end, u64 gva, u32 wseen) {
    if (!live_exact.count) return NULL;
    const size_t mask = live_exact.cap - 1;
    size_t pos = live_exact_home(cpu, end, gva, live_exact.cap);
    while (live_exact.slots[pos]) {
        Watch* w = live_exact.slots[pos];
        if (w->cpu == cpu && w->end == end && w->gva == gva && w->wseen == wseen) return w;
        pos = (pos + 1) & mask;
    }
    return NULL;
}

static void live_exact_remove(Watch* target) {
    if (!live_exact.count) return;
    const size_t mask = live_exact.cap - 1;
    size_t hole = live_exact_home(target->cpu, target->end, target->gva, live_exact.cap);
    while (live_exact.slots[hole] && live_exact.slots[hole] != target) hole = (hole + 1) & mask;
    if (!live_exact.slots[hole]) return;
    live_exact.count--;
    for (size_t i = (hole + 1) & mask; live_exact.slots[i]; i = (i + 1) & mask) {
        Watch* w = live_exact.slots[i];
        const size_t start = live_exact_home(w->cpu, w->end, w->gva, live_exact.cap);
        if (((hole - start) & mask) < ((i - start) & mask)) {
            live_exact.slots[hole] = w;
            hole = i;
        }
    }
    live_exact.slots[hole] = NULL;
}

static inline size_t live_line_slot(u64 line) {
    return (size_t)(((line * UINT64_C(0x9e3779b97f4a7c15)) >> 46) & LIVE_LINE_MASK);
}

static void live_region_table_add(u32* table, u64 lo, u64 hi, u32 delta) {
    if (lo >= hi) return;
    const u64 r0 = lo >> LIVE_REGION_SHIFT;
    const u64 r1 = (hi - 1u) >> LIVE_REGION_SHIFT;
    /* All writers hold ranges exclusively; release stores pair with acquire loads. */
    if (r1 - r0 >= LIVE_REGION_SLOTS) {
        for (size_t r = 0; r < LIVE_REGION_SLOTS; r++) {
            const u32 cur = __atomic_load_n(&table[r], __ATOMIC_RELAXED);
            __atomic_store_n(&table[r], cur + delta, __ATOMIC_RELEASE);
        }
        return;
    }
    for (u64 r = r0; r <= r1; r++) {
        const size_t idx = (size_t)(r & LIVE_REGION_MASK);
        const u32 cur = __atomic_load_n(&table[idx], __ATOMIC_RELAXED);
        __atomic_store_n(&table[idx], cur + delta, __ATOMIC_RELEASE);
    }
}

static void live_line_add(u64 lo, u64 hi, u32 delta) {
    if (lo >= hi) return;
    const u64 l0 = lo >> LIVE_LINE_SHIFT;
    const u64 l1 = (hi - 1u) >> LIVE_LINE_SHIFT;
    for (u64 l = l0; l <= l1; l++) {
        const size_t idx = live_line_slot(l);
        const u32 cur = __atomic_load_n(&live_line[idx], __ATOMIC_RELAXED);
        __atomic_store_n(&live_line[idx], cur + delta, __ATOMIC_RELEASE);
    }
}

static inline size_t live_subline_precise_slot(u64 line) {
    return (size_t)(((line * UINT64_C(0x9e3779b97f4a7c15)) >> 46) & LIVE_SUBLINE_PRECISE_MASK);
}

static void live_subline_add(u64 lo, u64 hi, u32 delta, int precise) {
    if (lo >= hi) return;
    const unsigned shift = precise ? LIVE_SUBLINE_PRECISE_SHIFT : LIVE_SUBLINE_SHIFT;
    const size_t slots = precise ? LIVE_SUBLINE_PRECISE_SLOTS : LIVE_SUBLINE_SLOTS;
    const u64 l0 = lo >> shift;
    const u64 l1 = (hi - 1u) >> shift;
    if (l1 - l0 >= slots) {
        for (size_t i = 0; i < slots; i++) {
            const u32 cur = __atomic_load_n(&live_subline[i], __ATOMIC_RELAXED);
            __atomic_store_n(&live_subline[i], cur + delta, __ATOMIC_RELEASE);
        }
        return;
    }
    for (u64 l = l0; l <= l1; l++) {
        const size_t idx = precise ? live_subline_precise_slot(l) : (size_t)(l & LIVE_SUBLINE_MASK);
        const u32 cur = __atomic_load_n(&live_subline[idx], __ATOMIC_RELAXED);
        __atomic_store_n(&live_subline[idx], cur + delta, __ATOMIC_RELEASE);
    }
}

static void live_huge_region_add(u64 lo, u64 hi, u32 delta, int precise) {
    if (lo >= hi) return;
    const size_t slots = precise ? LIVE_HUGE_PRECISE_SLOTS : LIVE_HUGE_SLOTS;
    const size_t mask = precise ? LIVE_HUGE_PRECISE_MASK : LIVE_HUGE_MASK;
    const u64 r0 = lo >> LIVE_REGION_SHIFT;
    const u64 r1 = (hi - 1u) >> LIVE_REGION_SHIFT;
    if (r1 - r0 >= slots) {
        for (size_t r = 0; r < slots; r++) {
            const u32 cur = __atomic_load_n(&live_huge_region[r], __ATOMIC_RELAXED);
            __atomic_store_n(&live_huge_region[r], cur + delta, __ATOMIC_RELEASE);
        }
        return;
    }
    for (u64 r = r0; r <= r1; r++) {
        const size_t idx = (size_t)(r & mask);
        const u32 cur = __atomic_load_n(&live_huge_region[idx], __ATOMIC_RELAXED);
        __atomic_store_n(&live_huge_region[idx], cur + delta, __ATOMIC_RELEASE);
    }
}

static void live_w27_filter_add(u64 lo, u64 hi, u32 delta, int is_landing, int precise) {
    if (lo >= hi) return;
    if (is_landing || (hi - lo) > LIVE_SUBLINE_MAX_SPAN)
        live_huge_region_add(lo, hi, delta, precise);
    else
        live_subline_add(lo, hi, delta, precise);
}

/* Unified filter update across all link, unlink, trim, extend and landing transitions.
   Small non-landing watches populate live_line; wide watches and landing slots populate live_large_region.
   When w27_watch_fast and w28_watch_single_tier are both active, skip the redundant middle tier. */
static void live_filter_add(u64 lo, u64 hi, u32 delta, int is_landing) {
    if (lo >= hi) return;
    const int w27 = __atomic_load_n(&g_w27_watch_fast, __ATOMIC_RELAXED);
    const int single = w27 && __atomic_load_n(&g_w28_watch_single_tier, __ATOMIC_RELAXED);
    const int precise = w27 && __atomic_load_n(&g_w29_watch_precise, __ATOMIC_RELAXED);
    if (delta == 1u) {
        if (w27) live_w27_filter_add(lo, hi, delta, is_landing, precise);
        if (!single) {
            if (is_landing || (hi - lo) > LIVE_LINE_MAX_SPAN)
                live_region_table_add(live_large_region, lo, hi, delta);
            else
                live_line_add(lo, hi, delta);
        }
        live_region_table_add(live_region, lo, hi, delta);
    } else {
        filter_seq_step();
        if (!single) {
            if (is_landing || (hi - lo) > LIVE_LINE_MAX_SPAN)
                live_region_table_add(live_large_region, lo, hi, delta);
            else
                live_line_add(lo, hi, delta);
        }
        if (w27) live_w27_filter_add(lo, hi, delta, is_landing, precise);
        live_region_table_add(live_region, lo, hi, delta);
        filter_seq_step();
    }
}

static int live_region_table_any(const u32* table, u64 lo, u64 hi) {
    if (lo >= hi) return 0;
    const u64 r0 = lo >> LIVE_REGION_SHIFT;
    const u64 r1 = (hi - 1u) >> LIVE_REGION_SHIFT;
    if (r1 - r0 >= LIVE_REGION_SLOTS) return 1;
    for (u64 r = r0; r <= r1; r++)
        if (__atomic_load_n(&table[r & LIVE_REGION_MASK], __ATOMIC_ACQUIRE)) return 1;
    return 0;
}

static int live_region_any(u64 lo, u64 hi) { return live_region_table_any(live_region, lo, hi); }

static int live_large_region_any(u64 lo, u64 hi) { return live_region_table_any(live_large_region, lo, hi); }

static int live_huge_region_any(u64 lo, u64 hi, int precise) {
    if (lo >= hi) return 0;
    const size_t slots = precise ? LIVE_HUGE_PRECISE_SLOTS : LIVE_HUGE_SLOTS;
    const size_t mask = precise ? LIVE_HUGE_PRECISE_MASK : LIVE_HUGE_MASK;
    const u64 r0 = lo >> LIVE_REGION_SHIFT;
    const u64 r1 = (hi - 1u) >> LIVE_REGION_SHIFT;
    if (r1 - r0 >= slots) return 1;
    for (u64 r = r0; r <= r1; r++)
        if (__atomic_load_n(&live_huge_region[r & mask], __ATOMIC_ACQUIRE)) return 1;
    return 0;
}

static int live_line_any(u64 lo, u64 hi) {
    if (lo >= hi) return 0;
    const u64 l0 = lo >> LIVE_LINE_SHIFT;
    const u64 l1 = (hi - 1u) >> LIVE_LINE_SHIFT;
    for (u64 l = l0; l <= l1; l++)
        if (__atomic_load_n(&live_line[live_line_slot(l)], __ATOMIC_ACQUIRE)) return 1;
    return 0;
}

static int live_subline_any(u64 lo, u64 hi, int precise) {
    if (lo >= hi) return 0;
    const unsigned shift = precise ? LIVE_SUBLINE_PRECISE_SHIFT : LIVE_SUBLINE_SHIFT;
    const size_t slots = precise ? LIVE_SUBLINE_PRECISE_SLOTS : LIVE_SUBLINE_SLOTS;
    const u64 l0 = lo >> shift;
    const u64 l1 = (hi - 1u) >> shift;
    if (l1 - l0 >= slots) return 1;
    for (u64 l = l0; l <= l1; l++) {
        const size_t idx = precise ? live_subline_precise_slot(l) : (size_t)(l & LIVE_SUBLINE_MASK);
        if (__atomic_load_n(&live_subline[idx], __ATOMIC_ACQUIRE)) return 1;
    }
    return 0;
}

/* A reader that observes a removal via an acquire load also sees its sequence change.
   Fall back to ranges rather than retrying when a writer crosses the snapshot. */
static int watch_fast_miss(u64 lo, u64 hi, u64 size, int w27_fast, int single_tier, int precise) {
    if (size >= (UINT64_C(1) << 30)) return 0;
    const u64 seq = __atomic_load_n(&filter_seq, __ATOMIC_ACQUIRE);
    if (seq & 1u) return 0;
    if (live_region_any(lo, hi)) {
        if (w27_fast != __atomic_load_n(&g_w27_watch_fast, __ATOMIC_ACQUIRE)) return 0;
        if (w27_fast && single_tier != __atomic_load_n(&g_w28_watch_single_tier, __ATOMIC_ACQUIRE)) return 0;
        if (w27_fast && precise != __atomic_load_n(&g_w29_watch_precise, __ATOMIC_ACQUIRE)) return 0;
        const int middle_miss = !single_tier && size <= LIVE_LINE_MAX_SPAN &&
                                !live_line_any(lo, hi) && !live_large_region_any(lo, hi);
        if (!middle_miss && (!w27_fast || size > LIVE_SUBLINE_MAX_SPAN ||
                             live_subline_any(lo, hi, precise) || live_huge_region_any(lo, hi, precise)))
            return 0;
    }
    return !__atomic_load_n(&g_own_watch_landing_full, __ATOMIC_ACQUIRE) &&
           seq == __atomic_load_n(&filter_seq, __ATOMIC_ACQUIRE);
}

static void live_w27_filter_rebuild_locked(int precise) {
    for (size_t i = 0; i < LIVE_SUBLINE_PRECISE_SLOTS; i++) __atomic_store_n(&live_subline[i], 0u, __ATOMIC_RELEASE);
    for (size_t i = 0; i < LIVE_HUGE_PRECISE_SLOTS; i++) __atomic_store_n(&live_huge_region[i], 0u, __ATOMIC_RELEASE);
    for (const Watch* w = live.head; w; w = w->next) live_w27_filter_add(w->cpu, w->end, 1u, 0, precise);
    for (int i = 0; i < LANDING_SLOTS_MAX; i++)
        if (landing_slots[i].active && !landing_slots[i].is_wide)
            live_w27_filter_add(landing_slots[i].lo, landing_slots[i].hi, 1u, 1, precise);
}

static void live_middle_filter_rebuild_locked(void) {
    for (size_t i = 0; i < LIVE_LINE_SLOTS; i++) __atomic_store_n(&live_line[i], 0u, __ATOMIC_RELEASE);
    for (size_t i = 0; i < LIVE_REGION_SLOTS; i++) __atomic_store_n(&live_large_region[i], 0u, __ATOMIC_RELEASE);
    for (const Watch* w = live.head; w; w = w->next) {
        if ((w->end - w->cpu) > LIVE_LINE_MAX_SPAN) live_region_table_add(live_large_region, w->cpu, w->end, 1u);
        else live_line_add(w->cpu, w->end, 1u);
    }
    for (int i = 0; i < LANDING_SLOTS_MAX; i++) {
        if (landing_slots[i].active && !landing_slots[i].is_wide)
            live_region_table_add(live_large_region, landing_slots[i].lo, landing_slots[i].hi, 1u);
    }
}

void own_watch_w27_fast_set(int on) {
    const int want = on ? 1 : 0;
    pm_lock(&ranges);
    const int cur = __atomic_load_n(&g_w27_watch_fast, __ATOMIC_RELAXED);
    filter_seq_step();
    if (want && !cur) {
        const int precise = __atomic_load_n(&g_w29_watch_precise, __ATOMIC_RELAXED);
        live_w27_filter_rebuild_locked(precise);
        __atomic_store_n(&g_w27_watch_fast, 1, __ATOMIC_RELEASE);
    } else if (!want && cur) {
        if (__atomic_load_n(&g_w28_watch_single_tier, __ATOMIC_RELAXED)) live_middle_filter_rebuild_locked();
        __atomic_store_n(&g_w27_watch_fast, 0, __ATOMIC_RELEASE);
    }
    filter_seq_step();
    pm_unlock(&ranges);
}

void own_watch_w28_single_tier_set(int on) {
    const int want = on ? 1 : 0;
    pm_lock(&ranges);
    const int cur = __atomic_load_n(&g_w28_watch_single_tier, __ATOMIC_RELAXED);
    filter_seq_step();
    if (want && !cur) {
        __atomic_store_n(&g_w28_watch_single_tier, 1, __ATOMIC_RELEASE);
    } else if (!want && cur) {
        if (__atomic_load_n(&g_w27_watch_fast, __ATOMIC_RELAXED)) live_middle_filter_rebuild_locked();
        __atomic_store_n(&g_w28_watch_single_tier, 0, __ATOMIC_RELEASE);
    }
    filter_seq_step();
    pm_unlock(&ranges);
}

void own_watch_w29_precise_set(int on) {
    const int want = on ? 1 : 0;
    pm_lock(&ranges);
    const int cur = __atomic_load_n(&g_w29_watch_precise, __ATOMIC_RELAXED);
    filter_seq_step();
    if (want != cur) {
        if (__atomic_load_n(&g_w27_watch_fast, __ATOMIC_RELAXED)) live_w27_filter_rebuild_locked(want);
        __atomic_store_n(&g_w29_watch_precise, want, __ATOMIC_RELEASE);
    }
    filter_seq_step();
    pm_unlock(&ranges);
}

static u64 watch_mono_ns(void) {
#if defined(_WIN32)
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    const u64 f = (u64)freq.QuadPart, q = (u64)now.QuadPart;
    return f ? (q / f) * 1000000000u + ((q % f) * 1000000000u) / f : 0;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000000u + (u64)ts.tv_nsec;
#endif
}

void own_watch_profile_set(int on) {
    __atomic_store_n(&g_watch_profile_on, on ? 1 : 0, __ATOMIC_RELEASE);
}

void own_watch_profile_take(OwnWatchProfile* out) {
    if (!out) return;
    out->acq_ns = __atomic_exchange_n(&g_watch_prof_ns, 0, __ATOMIC_RELAXED);
    out->acq_lock_ns = __atomic_exchange_n(&g_watch_prof_lock_ns, 0, __ATOMIC_RELAXED);
    out->acq_wait_ns = __atomic_exchange_n(&g_watch_prof_wait_ns, 0, __ATOMIC_RELAXED);
    out->acq_land_ns = __atomic_exchange_n(&g_watch_prof_land_ns, 0, __ATOMIC_RELAXED);
    out->acq_calls = __atomic_exchange_n(&g_watch_prof_calls, 0, __ATOMIC_RELAXED);
    out->acq_fp = __atomic_exchange_n(&g_watch_prof_fp, 0, __ATOMIC_RELAXED);
    out->acq_hits = __atomic_exchange_n(&g_watch_prof_hits, 0, __ATOMIC_RELAXED);
    out->acq_fp_wide_read = __atomic_exchange_n(&g_watch_prof_fp_wide_read, 0, __ATOMIC_RELAXED);
    out->acq_fp_large_reg = __atomic_exchange_n(&g_watch_prof_fp_large_reg, 0, __ATOMIC_RELAXED);
    out->acq_fp_same_line = __atomic_exchange_n(&g_watch_prof_fp_same_line, 0, __ATOMIC_RELAXED);
}

static void live_bounds_push(Watch* w) {
    if (live_bounds_count == live_bounds_cap) {
        const size_t next_cap = live_bounds_cap ? live_bounds_cap * 2u : LIVE_EXACT_MIN_CAP;
        if (next_cap > SIZE_MAX / sizeof *live_bounds || next_cap > SIZE_MAX / sizeof *live_vec)
            fatal("Out of memory tracking an Asagiri GPU write");
        LiveBound* nb = realloc(live_bounds, next_cap * sizeof *nb);
        if (!nb) fatal("Out of memory tracking an Asagiri GPU write");
        live_bounds = nb;
        Watch** nv = realloc(live_vec, next_cap * sizeof *nv);
        if (!nv) fatal("Out of memory tracking an Asagiri GPU write");
        live_vec = nv;
        live_bounds_cap = next_cap;
    }
    const size_t idx = live_bounds_count++;
    live_bounds[idx] = (LiveBound){w->cpu, w->end};
    live_vec[idx] = w;
    w->bound_idx = idx;
}

static void live_bounds_remove(Watch* w) {
    const size_t idx = w->bound_idx;
    const size_t last = --live_bounds_count;
    if (idx != last) {
        live_bounds[idx] = live_bounds[last];
        live_vec[idx] = live_vec[last];
        live_vec[idx]->bound_idx = idx;
    }
    w->bound_idx = SIZE_MAX;
}

static inline int watch_is_single_page(u64 lo, u64 hi) {
    return hi > lo && (lo >> 12) == ((hi - 1u) >> 12);
}

static inline int watch_is_small_multi(u64 lo, u64 hi) {
    return hi > lo && ((hi - 1u) >> 12) - (lo >> 12) < 16u;
}

static inline size_t live_page_bucket(u64 page) {
    return (size_t)(((page * UINT64_C(0x9e3779b97f4a7c15)) >> 52) & LIVE_PAGE_MASK);
}

static void live_multi_region_add(u64 lo, u64 hi, u32 delta) {
    if (lo >= hi) return;
    const u64 r0 = lo >> 12;
    const u64 r1 = (hi - 1u) >> 12;
    if (r1 - r0 >= LIVE_MULTI_SLOTS) {
        for (size_t r = 0; r < LIVE_MULTI_SLOTS; r++) live_multi_region[r] += delta;
        return;
    }
    for (u64 r = r0; r <= r1; r++) live_multi_region[r & LIVE_MULTI_MASK] += delta;
}

static void live_page_index_add(Watch* w) {
    if (watch_is_single_page(w->cpu, w->end)) {
        const size_t b = live_page_bucket(w->cpu >> 12);
        Watch* head = live_page_head[b];
        w->pg_prev = NULL;
        w->pg_next = head;
        if (head) head->pg_prev = w;
        live_page_head[b] = w;
        w->multi_idx = SIZE_MAX;
        return;
    }
    w->pg_prev = w->pg_next = NULL;
    if (live_multi_count == live_multi_cap) {
        const size_t next_cap = live_multi_cap ? live_multi_cap * 2u : 64u;
        if (next_cap > SIZE_MAX / sizeof *live_multi_bounds || next_cap > SIZE_MAX / sizeof *live_multi_vec)
            fatal("Out of memory tracking an Asagiri GPU write");
        LiveBound* nb = realloc(live_multi_bounds, next_cap * sizeof *nb);
        if (!nb) fatal("Out of memory tracking an Asagiri GPU write");
        live_multi_bounds = nb;
        Watch** nv = realloc(live_multi_vec, next_cap * sizeof *nv);
        if (!nv) fatal("Out of memory tracking an Asagiri GPU write");
        live_multi_vec = nv;
        live_multi_cap = next_cap;
    }
    const size_t idx = live_multi_count++;
    live_multi_bounds[idx] = (LiveBound){w->cpu, w->end};
    live_multi_vec[idx] = w;
    w->multi_idx = idx;
    live_multi_region_add(w->cpu, w->end, 1u);
}

static void live_page_index_remove(Watch* w) {
    if (w->multi_idx == SIZE_MAX) {
        const size_t b = live_page_bucket(w->cpu >> 12);
        if (w->pg_prev) w->pg_prev->pg_next = w->pg_next;
        else live_page_head[b] = w->pg_next;
        if (w->pg_next) w->pg_next->pg_prev = w->pg_prev;
        w->pg_prev = w->pg_next = NULL;
        return;
    }
    const size_t idx = w->multi_idx;
    const size_t last = --live_multi_count;
    if (idx != last) {
        live_multi_bounds[idx] = live_multi_bounds[last];
        live_multi_vec[idx] = live_multi_vec[last];
        live_multi_vec[idx]->multi_idx = idx;
    }
    w->multi_idx = SIZE_MAX;
    live_multi_region_add(w->cpu, w->end, (u32)-1);
}

static void live_link_node(Watch* w) {
    w->prev = live.tail;
    w->next = NULL;
    if (live.tail) live.tail->next = w;
    else live.head = w;
    live.tail = w;
    live.count++;
    live_insert_gen++;
    live_exact_insert(w);
    live_bounds_push(w);
    live_page_index_add(w);
    live_filter_add(w->cpu, w->end, 1u, 0);
}

static void live_unlink_node(Watch* w) {
    live_exact_remove(w);
    live_page_index_remove(w);
    live_bounds_remove(w);
    live_filter_add(w->cpu, w->end, (u32)-1, 0);
    if (w->prev) w->prev->next = w->next;
    else live.head = w->next;
    if (w->next) w->next->prev = w->prev;
    else live.tail = w->prev;
    w->prev = w->next = NULL;
    live.count--;
}

B26_INLINE int live_overlaps_diff_gva_impl(u64 cpu, u64 end, u64 delta, B26Job* b) {
    if (!live_region_any(cpu, end)) return 0;
    if (watch_is_small_multi(cpu, end)) {
        const u64 p0 = cpu >> 12;
        const u64 p1 = (end - 1u) >> 12;
        int check_multi = 0;
        for (u64 p = p0; p <= p1; p++) {
            for (const Watch* w = live_page_head[live_page_bucket(p)]; w; w = w->pg_next) {
                if (b) ++b->c.page_tests;
                if (w->end > cpu && w->cpu < end) {
                    if (w->gva - w->cpu != delta) return 1;
                    if (b) b->overlap = 1;
                }
            }
            if (live_multi_region[p & LIVE_MULTI_MASK]) check_multi = 1;
        }
        if (check_multi) {
            for (size_t i = 0; i < live_multi_count; i++) {
                if (b) ++b->c.multi_tests;
                if (live_multi_bounds[i].end <= cpu || live_multi_bounds[i].cpu >= end) continue;
                const Watch* w = live_multi_vec[i];
                if (w->gva - w->cpu != delta) return 1;
                if (b) b->overlap = 1;
            }
        }
        return 0;
    }
    for (size_t i = 0; i < live_bounds_count; i++) {
        if (b) ++b->c.wide_tests;
        if (live_bounds[i].end <= cpu || live_bounds[i].cpu >= end) continue;
        const Watch* w = live_vec[i];
        if (w->gva - w->cpu != delta) return 1;
        if (b) b->overlap = 1;
    }
    return 0;
}

static int live_overlaps_diff_gva(u64 cpu, u64 end, u64 delta) {
    return live_overlaps_diff_gva_impl(cpu, end, delta, NULL);
}

static void pending_ensure_buf(void) {
    if (pending.items) return;
    if (__atomic_load_n(&pending_stash_avail, __ATOMIC_ACQUIRE)) {
        pm_lock(&ranges);
        if (pending_stash) {
            pending.items = pending_stash;
            pending.cap = pending_stash_cap;
            pending_stash = NULL;
            pending_stash_cap = 0;
            __atomic_store_n(&pending_stash_avail, 0, __ATOMIC_RELEASE);
        }
        pm_unlock(&ranges);
    }
    if (!pending.items) {
        pending.items = pending.inline_items;
        pending.cap = PENDING_INLINE_CAP;
    }
}

static void pending_reserve(size_t need) {
    pending_ensure_buf();
    if (need <= pending.cap) return;
    if (need > SIZE_MAX / sizeof *pending.items) fatal("Out of memory tracking an Asagiri GPU write");
    size_t new_cap = pending.cap ? pending.cap : PENDING_INLINE_CAP;
    while (new_cap < need) {
        if (new_cap > SIZE_MAX / 2u / sizeof *pending.items) {
            new_cap = need;
            break;
        }
        new_cap *= 2u;
    }
    WatchSpan* next = NULL;
    if (pending.items == pending.inline_items) {
        next = malloc(new_cap * sizeof *next);
        if (!next) fatal("Out of memory tracking an Asagiri GPU write");
        if (pending.count) memcpy(next, pending.inline_items, pending.count * sizeof *next);
    } else {
        next = realloc(pending.items, new_cap * sizeof *next);
        if (!next) fatal("Out of memory tracking an Asagiri GPU write");
    }
    pending.items = next;
    pending.cap = new_cap;
}

/* Return any heap-backed pending array to the global stash so steady-state
   frames avoid malloc/free and worker threads never leak TLS buffers. */
static void pending_release_locked(void) {
    pending.count = 0;
    pending_merged = 0;
    if (!pending.items) return;
    if (pending.items != pending.inline_items) {
        WatchSpan* buf = pending.items;
        const size_t cap = pending.cap;
        if (cap <= PENDING_STASH_MAX && cap > pending_stash_cap) {
            free(pending_stash);
            pending_stash = buf;
            pending_stash_cap = cap;
            __atomic_store_n(&pending_stash_avail, 1, __ATOMIC_RELEASE);
        } else {
            free(buf);
        }
    }
    pending.items = NULL;
    pending.cap = 0;
}

static void pending_release(void) {
    pending.count = 0;
    pending_merged = 0;
    if (!pending.items) return;
    if (pending.items != pending.inline_items) {
        pm_lock(&ranges);
        pending_release_locked();
        pm_unlock(&ranges);
        return;
    }
    pending.items = NULL;
    pending.cap = 0;
}

static int watch_take_node(WatchQueue* queue, Watch* w, int is_live, u64 lo, u64 hi, const Watch* replacement,
                           Watch* out) {
    const u64 a = lo > w->cpu ? lo : w->cpu;
    const u64 b = hi < w->end ? hi : w->end;
    const u64 gva = w->gva + (a - w->cpu);
    if (replacement && (replacement->gva + (a - lo) != gva || replacement->ctx != w->ctx ||
                        replacement->land != w->land)) return 0;
    if (out) *out = (Watch){a, b, gva, w->land, w->ctx, w->wseen, SIZE_MAX, SIZE_MAX, NULL, NULL, NULL, NULL};
    const u64 old_cpu = w->cpu, old_end = w->end;
    if (is_live) {
        live_exact_remove(w);
        live_page_index_remove(w);
    }
    if (a > w->cpu) {
        if (b < w->end) {
            Watch* right = is_live ? watch_alloc_locked() : watch_new();
            *right = (Watch){b, w->end, w->gva + (b - w->cpu), w->land, w->ctx, w->wseen, SIZE_MAX, SIZE_MAX, w,
                             w->next, NULL, NULL};
            if (w->next) w->next->prev = right;
            w->next = right;
            if (queue->tail == w) queue->tail = right;
            queue->count++;
            if (is_live) {
                live_exact_insert(right);
                live_bounds_push(right);
                live_page_index_add(right);
                live_filter_add(right->cpu, right->end, 1u, 0);
            }
        }
        w->end = a;
        if (is_live) {
            live_exact_insert(w);
            live_bounds[w->bound_idx] = (LiveBound){w->cpu, w->end};
            live_page_index_add(w);
            live_filter_add(w->cpu, w->end, 1u, 0);
            live_filter_add(old_cpu, old_end, (u32)-1, 0);
        }
    } else if (b < w->end) {
        w->gva += b - w->cpu;
        w->cpu = b;
        if (is_live) {
            live_exact_insert(w);
            live_bounds[w->bound_idx] = (LiveBound){w->cpu, w->end};
            live_page_index_add(w);
            live_filter_add(w->cpu, w->end, 1u, 0);
            live_filter_add(old_cpu, old_end, (u32)-1, 0);
        }
    } else {
        if (is_live) {
            live_bounds_remove(w);
            live_filter_add(old_cpu, old_end, (u32)-1, 0);
        }
        if (w->prev) w->prev->next = w->next;
        else queue->head = w->next;
        if (w->next) w->next->prev = w->prev;
        else queue->tail = w->prev;
        queue->count--;
        if (is_live) watch_free_locked(w);
        else free(w);
    }
    return 1;
}

/* Snapshot endpoints before a successful removal can recycle the node. */
B26_INLINE int watch_take_measured(WatchQueue* q, Watch* w, int is_live, u64 lo, u64 hi,
                                   const Watch* replacement, Watch* out, B26Job* b) {
    if (!b) return watch_take_node(q, w, is_live, lo, hi, replacement, out);
    const unsigned ends = (lo > w->cpu) + (hi < w->end);
    if (!watch_take_node(q, w, is_live, lo, hi, replacement, out)) return 0;
    if (ends == 2) ++b->c.splits;
    else if (ends) ++b->c.trims;
    else ++b->c.removes;
    b->c.filter_updates += 1 + ends;
    return 1;
}

/* Remove exactly the intersection. A CPU access takes the oldest matching
   slice. A newer write replaces only slices through the same GPU alias. */
B26_INLINE int watch_take_impl(WatchQueue* queue, u64 lo, u64 hi, const Watch* replacement, Watch* out, B26Job* b) {
    const int is_live = queue == &live;
    if (is_live && !live_has_alias) {
        if (watch_is_small_multi(lo, hi)) {
            const u64 p0 = lo >> 12;
            const u64 p1 = (hi - 1u) >> 12;
            int check_multi = 0;
            for (u64 p = p0; p <= p1; p++) {
                for (Watch* w = live_page_head[live_page_bucket(p)]; w;) {
                    Watch* next = w->pg_next;
                    if (w->end > lo && w->cpu < hi && watch_take_measured(queue, w, 1, lo, hi, replacement, out, b)) return 1;
                    w = next;
                }
                if (live_multi_region[p & LIVE_MULTI_MASK]) check_multi = 1;
            }
            if (check_multi) {
                for (size_t i = 0; i < live_multi_count; i++) {
                    if (live_multi_bounds[i].end <= lo || live_multi_bounds[i].cpu >= hi) continue;
                    if (watch_take_measured(queue, live_multi_vec[i], 1, lo, hi, replacement, out, b)) return 1;
                }
            }
            return 0;
        }
        for (size_t i = 0; i < live_bounds_count; i++) {
            if (live_bounds[i].end <= lo || live_bounds[i].cpu >= hi) continue;
            if (watch_take_measured(queue, live_vec[i], 1, lo, hi, replacement, out, b)) return 1;
        }
        return 0;
    }
    for (Watch* w = queue->head; w; w = w->next) {
        if (w->end <= lo || w->cpu >= hi) continue;
        if (watch_take_measured(queue, w, is_live, lo, hi, replacement, out, b)) return 1;
    }
    return 0;
}

static int watch_take(WatchQueue* queue, u64 lo, u64 hi, const Watch* replacement, Watch* out) {
    return watch_take_impl(queue, lo, hi, replacement, out, NULL);
}

B26_INLINE void watch_append_dedup_ex_impl(WatchQueue* queue, u64 cpu, u64 end, u64 gva, OwnWatchLand land, void* ctx, u32 wseen,
                                  int skip_overlap, B26Job* b) {
    const int is_live = queue == &live;
    const Watch added = {cpu, end, gva, land, ctx, wseen, SIZE_MAX, SIZE_MAX, NULL, NULL, NULL, NULL};
    /* Reading a GVA consumes its latest result. For alias writes A, B, A,
       reading A early would leave the final A clean and B in guest RAM. */
    int replace_guard = 0;
    if (!skip_overlap && (!is_live || live_region_any(cpu, end))) {
        if (is_live) {
            live_filter_add(cpu, end, 1u, 0);
            replace_guard = 1;
        }
        while (watch_take_impl(queue, cpu, end, &added, NULL, b)) {}
    }
    Watch* tail = queue->tail;
    if (tail && tail->end == cpu && tail->gva + (cpu - tail->cpu) == gva && tail->land == land && tail->ctx == ctx &&
        tail->wseen == wseen) {
        if (b) { ++b->c.extends; b->c.filter_updates += 2; }
        const u64 old_cpu = tail->cpu, old_end = tail->end;
        if (is_live) {
            live_exact_remove(tail);
            live_page_index_remove(tail);
        }
        tail->end = end;
        if (is_live) {
            live_insert_gen++;
            live_exact_insert(tail);
            live_bounds[tail->bound_idx].end = end;
            live_page_index_add(tail);
            live_filter_add(tail->cpu, tail->end, 1u, 0);
            live_filter_add(old_cpu, old_end, (u32)-1, 0);
        }
    } else {
        if (b) { ++b->c.inserts; ++b->c.filter_updates; }
        Watch* w = is_live ? watch_alloc_locked() : watch_new();
        *w = added;
        if (is_live) {
            live_link_node(w);
        } else {
            w->prev = tail;
            if (tail) tail->next = w;
            else queue->head = w;
            queue->tail = w;
            queue->count++;
        }
    }
    if (replace_guard) live_filter_add(cpu, end, (u32)-1, 0);
}

static void watch_append_dedup_ex(WatchQueue* queue, u64 cpu, u64 end, u64 gva, OwnWatchLand land, void* ctx, u32 wseen,
                                  int skip_overlap) {
    watch_append_dedup_ex_impl(queue, cpu, end, gva, land, ctx, wseen, skip_overlap, NULL);
}

static void watch_append_dedup(WatchQueue* queue, u64 cpu, u64 end, u64 gva, OwnWatchLand land, void* ctx, u32 wseen) {
    watch_append_dedup_ex(queue, cpu, end, gva, land, ctx, wseen, 0);
}

void own_watch_write(u64 cpu, u64 size, u64 gva, OwnWatchLand land, void* ctx) {
    if (!size || !cpu || !gva || size > UINT64_MAX - cpu || size > UINT64_MAX - gva || !land) return;
    if (submitting) {
        pending_merged = 0;
        if (pending.count) {
            WatchSpan* last = &pending.items[pending.count - 1];
            if (last->end == cpu && last->gva + (cpu - last->cpu) == gva && last->land == land && last->ctx == ctx) {
                last->end += size;
                return;
            }
        }
        pending_reserve(pending.count + 1);
        pending.items[pending.count] = (WatchSpan){cpu, cpu + size, gva, land, ctx, (u64)pending.count};
        pending.count++;
        return;
    }
    pm_lock(&ranges);
    if (!live_has_alias && live_overlaps_diff_gva(cpu, cpu + size, gva - cpu)) live_has_alias = 1;
    watch_append_dedup(&live, cpu, cpu + size, gva, land, ctx, 0);
    __atomic_store_n(&g_own_watch_any, 1, __ATOMIC_RELEASE);
    pm_unlock(&ranges);
}

void own_watch_set_acquire_bulk(OwnWatchAcquireBulkFn bulk_fn) {
    __atomic_store_n(&g_acquire_bulk_fn, bulk_fn, __ATOMIC_RELEASE);
}

static void landing_cv_wait_locked(void) {
    landing_waiters++;
    pm_wait_note(&ranges, __builtin_return_address(0), 1);
#if defined(_WIN32)
    (void)SleepConditionVariableSRW(&landing_cv, &ranges.l, INFINITE, 0);
#else
    (void)pthread_cond_wait(&landing_cv, &ranges.l);
#endif
    pm_wait_note(NULL, NULL, 0);
    landing_waiters--;
}

static void landing_cv_broadcast_locked(void) {
#if defined(_WIN32)
    WakeAllConditionVariable(&landing_cv);
#else
    (void)pthread_cond_broadcast(&landing_cv);
#endif
}

static int landing_overlaps_locked(u64 lo, u64 hi) {
    if (!landing_active_count) return 0;
    for (int i = 0; i < LANDING_SLOTS_MAX; i++)
        if (landing_slots[i].active && lo < landing_slots[i].hi && hi > landing_slots[i].lo) return 1;
    return 0;
}

static int landing_slot_claim_locked(u64 lo, u64 hi) {
    const int is_wide = (hi - lo) >= (UINT64_C(1) << 30);
    for (int i = 0; i < LANDING_SLOTS_MAX; i++) {
        if (!landing_slots[i].active) {
            landing_slots[i] = (LandingSlot){lo, hi, 1, is_wide};
            landing_active_count++;
            if (is_wide) __atomic_add_fetch(&g_own_watch_landing_full, 1, __ATOMIC_RELEASE);
            else live_filter_add(lo, hi, 1u, 1);
            return i;
        }
    }
    fatal("Out of own_watch landing slots");
}

static void landing_slot_tighten_locked(int idx, u64 new_lo, u64 new_hi) {
    const LandingSlot old = landing_slots[idx];
    if (old.lo == new_lo && old.hi == new_hi) return;
    /* A reader may have checked live_region already. Keep the wide guard until the callback
       completes, but tighten the locked overlap check so disjoint landings can proceed. */
    if (old.is_wide) {
        landing_slots[idx].lo = new_lo;
        landing_slots[idx].hi = new_hi;
        return;
    }
    const int new_wide = (new_hi - new_lo) >= (UINT64_C(1) << 30);
    /* Publish the tighter range BEFORE removing the broader range so filters never drop to 0. */
    if (new_wide) __atomic_add_fetch(&g_own_watch_landing_full, 1, __ATOMIC_RELEASE);
    else live_filter_add(new_lo, new_hi, 1u, 1);
    landing_slots[idx] = (LandingSlot){new_lo, new_hi, 1, new_wide};
    live_filter_add(old.lo, old.hi, (u32)-1, 1);
}

static void landing_slot_release_locked(int idx) {
    const LandingSlot s = landing_slots[idx];
    landing_slots[idx] = (LandingSlot){0};
    landing_active_count--;
    if (s.is_wide) __atomic_sub_fetch(&g_own_watch_landing_full, 1, __ATOMIC_RELEASE);
    else live_filter_add(s.lo, s.hi, (u32)-1, 1);
    if (!live.head && !landing_active_count) {
        live_has_alias = 0;
        __atomic_store_n(&g_own_watch_any, 0, __ATOMIC_RELEASE);
    }
    if (landing_waiters) landing_cv_broadcast_locked();
}

static int live_overlaps_locked(u64 lo, u64 hi) {
    if (!live.head) return 0;
    if (lo == 0 && hi == UINT64_MAX) return 1;
    if (watch_is_small_multi(lo, hi)) {
        const u64 p0 = lo >> 12;
        const u64 p1 = (hi - 1u) >> 12;
        int check_multi = 0;
        for (u64 p = p0; p <= p1; p++) {
            for (const Watch* w = live_page_head[live_page_bucket(p)]; w; w = w->pg_next)
                if (lo < w->end && hi > w->cpu) return 1;
            if (live_multi_region[p & LIVE_MULTI_MASK]) check_multi = 1;
        }
        if (check_multi) {
            for (size_t i = 0; i < live_multi_count; i++)
                if (lo < live_multi_bounds[i].end && hi > live_multi_bounds[i].cpu) return 1;
        }
        return 0;
    }
    for (size_t i = 0; i < live_bounds_count; i++)
        if (lo < live_bounds[i].end && hi > live_bounds[i].cpu) return 1;
    return 0;
}

int own_watch_overlaps(u64 cpu, u64 size) {
    if (!size || cpu > UINT64_MAX - size) return 1;
    if (!__atomic_load_n(&g_own_watch_any, __ATOMIC_ACQUIRE)) return 0;
    const int w27_fast = __atomic_load_n(&g_w27_watch_fast, __ATOMIC_ACQUIRE);
    const int single = w27_fast && __atomic_load_n(&g_w28_watch_single_tier, __ATOMIC_ACQUIRE);
    const int precise = w27_fast && __atomic_load_n(&g_w29_watch_precise, __ATOMIC_ACQUIRE);
    if (w27_fast && watch_fast_miss(cpu, cpu + size, size, 1, single, precise))
        return 0;
    pm_lock(&ranges);
    const int hit = landing_overlaps_locked(cpu, cpu + size) || live_overlaps_locked(cpu, cpu + size);
    pm_unlock(&ranges);
    return hit;
}

/* Caller holds ranges on entry; ranges is unlocked on return. Disjoint ranges
   land concurrently via landing_slots, while overlapping ranges and alias writes
   serialize on landing_cv. */
static int watch_finish_locked(u64 lo, u64 hi, OwnWatchAcquireBulkFn bulk_fn, void* bulk_ctx, u64 req_gva, u64 req_len,
                               int prof, int* out_hit) {
    OwnWatchAcquireBulkFn fn = bulk_fn ? bulk_fn : __atomic_load_n(&g_acquire_bulk_fn, __ATOMIC_ACQUIRE);
    int covered_req = 0, did_hit = 0, waited = 0;
    Watch stack_w[BULK_STACK_CAP];
    Watch* taken = stack_w;
    size_t taken_cap = BULK_STACK_CAP;
    OwnWatchSpan stack_s[BULK_STACK_CAP];
    OwnWatchSpan* spans = stack_s;
    size_t spans_cap = BULK_STACK_CAP;

    for (;;) {
        for (;;) {
            if (landing_overlaps_locked(lo, hi)) {
                waited = 1;
                const u64 tw0 = prof ? watch_mono_ns() : 0;
                landing_cv_wait_locked();
                if (prof) __atomic_fetch_add(&g_watch_prof_wait_ns, watch_mono_ns() - tw0, __ATOMIC_RELAXED);
                continue;
            }
            if (!live_overlaps_locked(lo, hi)) goto done;
            if ((live_has_alias && landing_active_count > 0) || landing_active_count >= LANDING_SLOTS_MAX) {
                waited = 1;
                const u64 tw0 = prof ? watch_mono_ns() : 0;
                landing_cv_wait_locked();
                if (prof) __atomic_fetch_add(&g_watch_prof_wait_ns, watch_mono_ns() - tw0, __ATOMIC_RELAXED);
                continue;
            }
            break;
        }
        did_hit = 1;
        /* Claim the landing slot (incrementing live_region / g_own_watch_landing_full) BEFORE
           watch_take_node decrements live_region so concurrent readers never observe 0. */
        const int slot_idx = landing_slot_claim_locked(lo, hi);

        if (fn && !live_has_alias) {
            size_t n = 0;
            if (lo == 0 && hi == UINT64_MAX) {
                for (Watch* cur = live.head; cur;) {
                    Watch* next = cur->next;
                    Watch w;
                    if (watch_take_node(&live, cur, 1, lo, hi, NULL, &w)) {
                        if (n == taken_cap) {
                            const size_t next_cap = taken_cap * 2u;
                            Watch* nw = taken == stack_w ? malloc(next_cap * sizeof *nw) :
                                                           realloc(taken, next_cap * sizeof *nw);
                            if (!nw) fatal("Out of memory landing Asagiri GPU writes");
                            if (taken == stack_w) memcpy(nw, stack_w, n * sizeof *nw);
                            taken = nw;
                            taken_cap = next_cap;
                        }
                        taken[n++] = w;
                    }
                    cur = next;
                }
            } else if (watch_is_small_multi(lo, hi)) {
                const u64 p0 = lo >> 12;
                const u64 p1 = (hi - 1u) >> 12;
                int check_multi = 0;
                for (u64 p = p0; p <= p1; p++) {
                    for (Watch* cur = live_page_head[live_page_bucket(p)]; cur;) {
                        Watch* next = cur->pg_next;
                        if (cur->end > lo && cur->cpu < hi) {
                            Watch w;
                            if (watch_take_node(&live, cur, 1, lo, hi, NULL, &w)) {
                                if (n == taken_cap) {
                                    const size_t next_cap = taken_cap * 2u;
                                    Watch* nw = taken == stack_w ? malloc(next_cap * sizeof *nw) :
                                                                   realloc(taken, next_cap * sizeof *nw);
                                    if (!nw) fatal("Out of memory landing Asagiri GPU writes");
                                    if (taken == stack_w) memcpy(nw, stack_w, n * sizeof *nw);
                                    taken = nw;
                                    taken_cap = next_cap;
                                }
                                taken[n++] = w;
                            }
                        }
                        cur = next;
                    }
                    if (live_multi_region[p & LIVE_MULTI_MASK]) check_multi = 1;
                }
                if (check_multi) {
                    for (size_t i = live_multi_count; i-- > 0;) {
                        if (live_multi_bounds[i].end <= lo || live_multi_bounds[i].cpu >= hi) continue;
                        Watch w;
                        if (watch_take_node(&live, live_multi_vec[i], 1, lo, hi, NULL, &w)) {
                            if (n == taken_cap) {
                                const size_t next_cap = taken_cap * 2u;
                                Watch* nw = taken == stack_w ? malloc(next_cap * sizeof *nw) :
                                                               realloc(taken, next_cap * sizeof *nw);
                                if (!nw) fatal("Out of memory landing Asagiri GPU writes");
                                if (taken == stack_w) memcpy(nw, stack_w, n * sizeof *nw);
                                taken = nw;
                                taken_cap = next_cap;
                            }
                            taken[n++] = w;
                        }
                    }
                }
            } else {
                /* Reverse scan stays exact under swap-remove and right-split pushes at the end. */
                for (size_t i = live_bounds_count; i-- > 0;) {
                    if (live_bounds[i].end <= lo || live_bounds[i].cpu >= hi) continue;
                    Watch w;
                    if (watch_take_node(&live, live_vec[i], 1, lo, hi, NULL, &w)) {
                        if (n == taken_cap) {
                            const size_t next_cap = taken_cap * 2u;
                            Watch* nw = taken == stack_w ? malloc(next_cap * sizeof *nw) :
                                                           realloc(taken, next_cap * sizeof *nw);
                            if (!nw) fatal("Out of memory landing Asagiri GPU writes");
                            if (taken == stack_w) memcpy(nw, stack_w, n * sizeof *nw);
                            taken = nw;
                            taken_cap = next_cap;
                        }
                        taken[n++] = w;
                    }
                }
                for (size_t a = 0, b = n ? n - 1 : 0; a < b; a++, b--) {
                    const Watch tmp = taken[a];
                    taken[a] = taken[b];
                    taken[b] = tmp;
                }
            }
            if (!n) {
                landing_slot_release_locked(slot_idx);
                break;
            }
            const u64 gen_before = live_insert_gen;
            const int full_drain = lo == 0 && hi == UINT64_MAX;
            const int has_req = req_len > 0 && req_gva <= UINT64_MAX - req_len;
            const u64 ref_delta = has_req ? req_gva - lo : taken[0].gva - taken[0].cpu;
            int uniform = !live_has_alias && (has_req || n > 1);
            u64 min_cpu = has_req ? lo : taken[0].cpu;
            u64 max_end = has_req ? hi : taken[0].end;
            u64 min_gva = has_req ? req_gva : taken[0].gva;
            u64 max_gva_end = has_req ? req_gva + req_len : taken[0].gva + (taken[0].end - taken[0].cpu);
            for (size_t i = 0; i < n; i++) {
                if (taken[i].cpu < min_cpu) min_cpu = taken[i].cpu;
                if (taken[i].end > max_end) max_end = taken[i].end;
                if (!uniform) continue;
                if (taken[i].land != taken[0].land || taken[i].ctx != taken[0].ctx) {
                    uniform = 0;
                    continue;
                }
                if (!full_drain) {
                    const u64 sz = taken[i].end - taken[i].cpu;
                    if (taken[i].gva - taken[i].cpu != ref_delta || taken[i].gva > UINT64_MAX - sz) {
                        uniform = 0;
                        continue;
                    }
                    if (taken[i].gva < min_gva) min_gva = taken[i].gva;
                    if (taken[i].gva + sz > max_gva_end) max_gva_end = taken[i].gva + sz;
                }
            }
            landing_slot_tighten_locked(slot_idx, min_cpu, max_end);
            if (uniform) {
                if (n > spans_cap) {
                    OwnWatchSpan* ns =
                        spans == stack_s ? malloc(n * sizeof *ns) : realloc(spans, n * sizeof *ns);
                    if (!ns) fatal("Out of memory landing Asagiri GPU writes");
                    spans = ns;
                    spans_cap = n;
                }
                for (size_t i = 0; i < n; i++)
                    spans[i] = (OwnWatchSpan){taken[i].cpu, taken[i].end - taken[i].cpu, taken[i].gva};
                const u64 r_gva = full_drain ? 0 : min_gva;
                const u64 r_len = full_drain ? UINT64_MAX : (max_gva_end - min_gva);
                reading = 1;
                pm_unlock(&ranges);
                const u64 tl0 = prof ? watch_mono_ns() : 0;
                const uint64_t start = w_start(w_watch);
                const int ok = fn(bulk_fn ? bulk_ctx : taken[0].ctx, spans, n, r_gva, r_len);
                w_end(w_watch, W_LAND, start, r_len);
                if (prof) __atomic_fetch_add(&g_watch_prof_land_ns, watch_mono_ns() - tl0, __ATOMIC_RELAXED);
                if (!ok) fatal("Could not read back Asagiri GPU bytes at %llx", (unsigned long long)r_gva);
                covered_req = ok == 2 && has_req;
                reading = 0;
                pm_lock(&ranges);
            } else {
                covered_req = 0;
                reading = 1;
                pm_unlock(&ranges);
                for (size_t i = 0; i < n; i++) {
                    const u64 tl0 = prof ? watch_mono_ns() : 0;
                    const uint64_t start = w_start(w_watch);
                    const int ok = taken[i].land(taken[i].ctx, taken[i].gva, taken[i].cpu, taken[i].end - taken[i].cpu);
                    w_end(w_watch, W_LAND, start, taken[i].end - taken[i].cpu);
                    if (prof) __atomic_fetch_add(&g_watch_prof_land_ns, watch_mono_ns() - tl0, __ATOMIC_RELAXED);
                    if (!ok) fatal("Could not read back Asagiri GPU bytes at %llx", (unsigned long long)taken[i].gva);
                }
                reading = 0;
                pm_lock(&ranges);
            }
            landing_slot_release_locked(slot_idx);
            if (!live_has_alias && live_insert_gen == gen_before) break;
        } else {
            covered_req = 0;
            Watch w;
            if (!watch_take(&live, lo, hi, NULL, &w)) {
                landing_slot_release_locked(slot_idx);
                break;
            }
            landing_slot_tighten_locked(slot_idx, w.cpu, w.end);
            reading = 1;
            pm_unlock(&ranges);
            const u64 tl0 = prof ? watch_mono_ns() : 0;
            const uint64_t start = w_start(w_watch);
            const int ok = w.land(w.ctx, w.gva, w.cpu, w.end - w.cpu);
            w_end(w_watch, W_LAND, start, w.end - w.cpu);
            if (prof) __atomic_fetch_add(&g_watch_prof_land_ns, watch_mono_ns() - tl0, __ATOMIC_RELAXED);
            if (!ok) fatal("Could not read back Asagiri GPU bytes at %llx", (unsigned long long)w.gva);
            reading = 0;
            pm_lock(&ranges);
            landing_slot_release_locked(slot_idx);
        }
    }

done:
    if (taken != stack_w) free(taken);
    if (spans != stack_s) free(spans);
    if (!live.head && !landing_active_count) {
        live_has_alias = 0;
        __atomic_store_n(&g_own_watch_any, 0, __ATOMIC_RELEASE);
    }
    pm_unlock(&ranges);
    if (out_hit) *out_hit = did_hit || waited;
    return covered_req;
}

static void watch_finish(u64 lo, u64 hi) {
    if (reading || !__atomic_load_n(&g_own_watch_any, __ATOMIC_ACQUIRE)) return;
    pm_lock(&ranges);
    (void)watch_finish_locked(lo, hi, NULL, NULL, 0, 0, 0, NULL);
}

int own_watch_acquire_bulk(u64 cpu, u64 size, OwnWatchAcquireBulkFn bulk_fn, void* bulk_ctx, u64 req_gva, u64 req_len) {
    if (reading || !size || size > UINT64_MAX - cpu || !__atomic_load_n(&g_own_watch_any, __ATOMIC_ACQUIRE)) return 0;
    const int prof = __atomic_load_n(&g_watch_profile_on, __ATOMIC_RELAXED);
    if (prof) __atomic_fetch_add(&g_watch_prof_calls, 1, __ATOMIC_RELAXED);
    /* An unrelated CPU access stays lock-free even while other ranges land. Check live_region
       before g_own_watch_landing_full to pair with landing_slot_claim_locked's release ordering. */
    const u64 end = cpu + size;
    const int w27_fast = __atomic_load_n(&g_w27_watch_fast, __ATOMIC_ACQUIRE);
    const int single = w27_fast && __atomic_load_n(&g_w28_watch_single_tier, __ATOMIC_ACQUIRE);
    const int precise = w27_fast && __atomic_load_n(&g_w29_watch_precise, __ATOMIC_ACQUIRE);
    if (watch_fast_miss(cpu, end, size, w27_fast, single, precise)) return 0;
    const u64 t0 = prof ? watch_mono_ns() : 0;
    pm_lock(&ranges);
    const u64 tl_end = prof ? watch_mono_ns() : 0;
    int hit = 0;
    const int res = watch_finish_locked(cpu, end, bulk_fn, bulk_ctx, req_gva, req_len, prof, &hit);
    if (prof) {
        const u64 t1 = watch_mono_ns();
        if (hit) {
            __atomic_fetch_add(&g_watch_prof_lock_ns, tl_end - t0, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_watch_prof_hits, 1, __ATOMIC_RELAXED);
        } else {
            const u64 max_span = w27_fast ? LIVE_SUBLINE_MAX_SPAN : LIVE_LINE_MAX_SPAN;
            __atomic_fetch_add(&g_watch_prof_lock_ns, t1 - t0, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_watch_prof_fp, 1, __ATOMIC_RELAXED);
            if (size > max_span)
                __atomic_fetch_add(&g_watch_prof_fp_wide_read, 1, __ATOMIC_RELAXED);
            else if ((w27_fast ? live_huge_region_any(cpu, end, precise) : live_large_region_any(cpu, end)) ||
                     __atomic_load_n(&g_own_watch_landing_full, __ATOMIC_ACQUIRE))
                __atomic_fetch_add(&g_watch_prof_fp_large_reg, 1, __ATOMIC_RELAXED);
            else
                __atomic_fetch_add(&g_watch_prof_fp_same_line, 1, __ATOMIC_RELAXED);
        }
        __atomic_fetch_add(&g_watch_prof_ns, t1 - t0, __ATOMIC_RELAXED);
    }
    return res;
}

void own_watch_acquire(u64 cpu, u64 size) { (void)own_watch_acquire_bulk(cpu, size, NULL, NULL, 0, 0); }

/* Publish pending spans into live in original seq order, applying the exact
   same-GVA deduplication rules that preserve A->B->A alias ordering. */
static void pending_publish_to_live(void) {
    if (!pending.count) {
        pending_release();
        return;
    }
    WatchQueue q = {0};
    for (size_t i = 0; i < pending.count; i++) {
        const WatchSpan* s = &pending.items[i];
        watch_append_dedup(&q, s->cpu, s->end, s->gva, s->land, s->ctx, 0);
    }
    pm_lock(&ranges);
    Watch* w = q.head;
    if (w) {
        live_has_alias = 1;
        while (w) {
            Watch* next = w->next;
            live_link_node(w);
            w = next;
        }
        __atomic_store_n(&g_own_watch_any, 1, __ATOMIC_RELEASE);
    }
    pending_release_locked();
    pm_unlock(&ranges);
}

void own_watch_flush(void) {
    submitting = 0;
    pending_publish_to_live();
    watch_finish(0, UINT64_MAX);
}

static int watch_span_cmp_cpu(const void* pa, const void* pb) {
    const WatchSpan* a = pa;
    const WatchSpan* b = pb;
    if (a->cpu != b->cpu) return a->cpu < b->cpu ? -1 : 1;
    if (a->seq != b->seq) return a->seq < b->seq ? -1 : 1;
    return 0;
}

static int watch_span_cmp_seq(const void* pa, const void* pb) {
    const WatchSpan* a = pa;
    const WatchSpan* b = pb;
    if (a->seq != b->seq) return a->seq < b->seq ? -1 : 1;
    return 0;
}

/* Sweep sorted pending spans to detect any cross-GVA CPU overlap and compute
   the merged span count plus [min_cpu, max_end). Returns 1 on alias overlap. */
static int pending_check_alias_and_bounds(const WatchSpan* items, size_t count, size_t* out_merged, u64* out_min,
                                          u64* out_max) {
    u64 run_end = items[0].end;
    u64 run_delta = items[0].gva - items[0].cpu;
    u64 max_end = run_end;
    size_t merged = 1;
    for (size_t i = 1; i < count; i++) {
        const WatchSpan* s = &items[i];
        const u64 s_delta = s->gva - s->cpu;
        if (s->cpu < run_end) {
            if (s_delta != run_delta) return 1;
            if (s->end > run_end) run_end = s->end;
        } else if (s->cpu == run_end && s_delta == run_delta) {
            run_end = s->end;
        } else {
            merged++;
            run_end = s->end;
            run_delta = s_delta;
        }
        if (run_end > max_end) max_end = run_end;
    }
    *out_merged = merged;
    *out_min = items[0].cpu;
    *out_max = max_end;
    return 0;
}

static size_t pending_merge_spans(const WatchSpan* items, size_t count, OwnWatchSpan* out) {
    u64 run_cpu = items[0].cpu;
    u64 run_end = items[0].end;
    u64 run_gva = items[0].gva;
    u64 run_delta = run_gva - run_cpu;
    size_t n = 0;
    for (size_t i = 1; i < count; i++) {
        const WatchSpan* s = &items[i];
        const u64 s_delta = s->gva - s->cpu;
        if (s->cpu < run_end || (s->cpu == run_end && s_delta == run_delta)) {
            if (s->end > run_end) run_end = s->end;
        } else {
            out[n++] = (OwnWatchSpan){run_cpu, run_end - run_cpu, run_gva};
            run_cpu = s->cpu;
            run_end = s->end;
            run_gva = s->gva;
            run_delta = s_delta;
        }
    }
    out[n++] = (OwnWatchSpan){run_cpu, run_end - run_cpu, run_gva};
    return n;
}

static OwnWatchSpan* bulk_spans_get(size_t need, OwnWatchSpan* stack_buf) {
    if (need <= BULK_STACK_CAP) return stack_buf;
    if (need <= bulk_spans_cap) return bulk_spans;
    if (need > SIZE_MAX / sizeof *bulk_spans) fatal("Out of memory tracking an Asagiri GPU write");
    size_t new_cap = bulk_spans_cap ? bulk_spans_cap : 256u;
    while (new_cap < need) {
        if (new_cap > SIZE_MAX / 2u / sizeof *bulk_spans) {
            new_cap = need;
            break;
        }
        new_cap *= 2u;
    }
    OwnWatchSpan* next = realloc(bulk_spans, new_cap * sizeof *next);
    if (!next) fatal("Out of memory tracking an Asagiri GPU write");
    bulk_spans = next;
    bulk_spans_cap = new_cap;
    return bulk_spans;
}

static void span_list_push(OwnWatchSpan** buf, size_t* cap, size_t* count, u64 cpu, u64 size, u64 gva) {
    if (!buf || !cap) {
        (*count)++;
        return;
    }
    if (*count == *cap) {
        size_t next_cap = *cap ? *cap * 2u : 64u;
        if (next_cap > SIZE_MAX / sizeof **buf) fatal("Out of memory tracking an Asagiri GPU write");
        OwnWatchSpan* next = realloc(*buf, next_cap * sizeof *next);
        if (!next) fatal("Out of memory tracking an Asagiri GPU write");
        *buf = next;
        *cap = next_cap;
    }
    (*buf)[(*count)++] = (OwnWatchSpan){cpu, size, gva};
}

void own_watch_flush_bulk(OwnWatchBulkFn bulk_land, void* ctx) {
    submitting = 0;
    if (!pending.count) {
        pending_release();
        if (__atomic_load_n(&g_own_watch_any, __ATOMIC_ACQUIRE)) watch_finish(0, UINT64_MAX);
        return;
    }
    if (!bulk_land || reading) {
        pending_publish_to_live();
        watch_finish(0, UINT64_MAX);
        return;
    }
    const OwnWatchLand first_land = pending.items[0].land;
    int sorted = 1;
    for (size_t i = 0; i < pending.count; i++) {
        if (pending.items[i].ctx != ctx || pending.items[i].land != first_land) {
            pending_publish_to_live();
            watch_finish(0, UINT64_MAX);
            return;
        }
        if (i && pending.items[i].cpu < pending.items[i - 1].cpu) sorted = 0;
    }
    if (!sorted) qsort(pending.items, pending.count, sizeof *pending.items, watch_span_cmp_cpu);
    size_t merged = 0;
    u64 min_cpu = 0, max_end = 0;
    if (pending_check_alias_and_bounds(pending.items, pending.count, &merged, &min_cpu, &max_end) ||
        __atomic_load_n(&g_own_watch_any, __ATOMIC_ACQUIRE)) {
        if (!sorted) qsort(pending.items, pending.count, sizeof *pending.items, watch_span_cmp_seq);
        pending_publish_to_live();
        watch_finish(0, UINT64_MAX);
        return;
    }
    pm_lock(&ranges);
    if (live.head || landing_active_count) {
        pm_unlock(&ranges);
        if (!sorted) qsort(pending.items, pending.count, sizeof *pending.items, watch_span_cmp_seq);
        pending_publish_to_live();
        watch_finish(0, UINT64_MAX);
        return;
    }
    const int slot_idx = landing_slot_claim_locked(min_cpu, max_end);
    __atomic_store_n(&g_own_watch_any, 1, __ATOMIC_RELEASE);
    pm_unlock(&ranges);

    OwnWatchSpan stack_spans[BULK_STACK_CAP];
    OwnWatchSpan* out = bulk_spans_get(merged, stack_spans);
    const size_t n = pending_merge_spans(pending.items, pending.count, out);
    reading = 1;
    if (!bulk_land(ctx, out, n)) fatal("Could not read back Asagiri GPU bytes");
    reading = 0;
    pm_lock(&ranges);
    landing_slot_release_locked(slot_idx);
    pending_release_locked();
    pm_unlock(&ranges);
}

/* Publish pending spans into live lazily without landing them. Returns the
   newly-inserted spans so callers can absorb pre-existing write-watch bits. */
B26_INLINE size_t own_watch_publish_impl(u32 wseen, OwnWatchSpan** out_new, size_t* out_new_cap, B26Job* b) {
    submitting = 0;
    if (!pending.count) {
        pending_release();
        return 0;
    }
    const OwnWatchLand first_land = pending.items[0].land;
    void* first_ctx = pending.items[0].ctx;
    size_t new_count = 0;
    if (pending_merged) {
        pm_lock(&ranges);
        B26_END(b, ranges_wait_ns);
        if (b && landing_active_count) ++b->c.landing;
        const size_t prev_cap = b ? live_exact.cap : 0;
        if (!live_has_alias) {
            for (size_t i = 0; i < pending.count; i++) {
                const WatchSpan* s = &pending.items[i];
                Watch* existing =
                    !live_has_alias ? live_exact_find(s->cpu, s->end, s->gva, first_land, first_ctx) : NULL;
                if (existing) {
                    if (b) ++b->c.exact;
                    existing->wseen = wseen;
                    continue;
                }
                const int reg_any = live_region_any(s->cpu, s->end);
                if (b) b->overlap = 0;
                if (reg_any && !live_has_alias) {
                    if (b) ++b->c.positive;
                    if (live_overlaps_diff_gva_impl(s->cpu, s->end, s->gva - s->cpu, b)) {
                        if (b) ++b->c.diff;
                        live_has_alias = 1;
                    } else if (b) {
                        if (b->overlap) ++b->c.same;
                        else ++b->c.disjoint;
                    }
                } else if (b) {
                    if (!reg_any) ++b->c.negative;
                    else ++b->c.legacy;
                }
                watch_append_dedup_ex_impl(&live, s->cpu, s->end, s->gva, first_land, first_ctx, wseen, !reg_any, b);
                span_list_push(out_new, out_new_cap, &new_count, s->cpu, s->end - s->cpu, s->gva);
            }
        } else {
            if (b) b->c.legacy += pending.count;
            for (size_t i = 0; i < pending.count; i++) {
                const WatchSpan* s = &pending.items[i];
                watch_append_dedup(&live, s->cpu, s->end, s->gva, s->land, s->ctx, wseen);
                span_list_push(out_new, out_new_cap, &new_count, s->cpu, s->end - s->cpu, s->gva);
            }
        }
        if (live.head) __atomic_store_n(&g_own_watch_any, 1, __ATOMIC_RELEASE);
        if (b) b->c.grows += prev_cap != live_exact.cap;
        pending_release_locked();
        pm_unlock(&ranges);
        B26_END(b, ranges_hold_ns);
        return new_count;
    }
    if (b) b->c.legacy += pending.count;
    int uniform = 1, sorted = 1;
    for (size_t i = 0; i < pending.count; i++) {
        if (pending.items[i].land != first_land || pending.items[i].ctx != first_ctx) uniform = 0;
        if (i && pending.items[i].cpu < pending.items[i - 1].cpu) sorted = 0;
    }
    int pend_alias = !uniform;
    size_t merged = 0;
    u64 min_cpu = 0, max_end = 0;
    if (!pend_alias) {
        if (!sorted) qsort(pending.items, pending.count, sizeof *pending.items, watch_span_cmp_cpu);
        pend_alias = pending_check_alias_and_bounds(pending.items, pending.count, &merged, &min_cpu, &max_end);
        if (pend_alias && !sorted) qsort(pending.items, pending.count, sizeof *pending.items, watch_span_cmp_seq);
    }
    B26_END(b, pub_tail_ns);
    pm_lock(&ranges);
    B26_END(b, ranges_wait_ns);
    if (!live_has_alias && !pend_alias) {
        u64 run_cpu = pending.items[0].cpu;
        u64 run_end = pending.items[0].end;
        u64 run_gva = pending.items[0].gva;
        u64 run_delta = run_gva - run_cpu;
        for (size_t i = 1; i <= pending.count; i++) {
            int emit = i == pending.count;
            if (!emit) {
                const WatchSpan* s = &pending.items[i];
                const u64 s_delta = s->gva - s->cpu;
                if (s->cpu < run_end || (s->cpu == run_end && s_delta == run_delta)) {
                    if (s->end > run_end) run_end = s->end;
                } else {
                    emit = 1;
                }
            }
            if (emit) {
                Watch* existing = !live_has_alias ? live_exact_find(run_cpu, run_end, run_gva, first_land, first_ctx) : NULL;
                if (existing) {
                    existing->wseen = wseen;
                } else {
                    const int reg_any = live_region_any(run_cpu, run_end);
                    if (reg_any && !live_has_alias && live_overlaps_diff_gva(run_cpu, run_end, run_delta))
                        live_has_alias = 1;
                    watch_append_dedup_ex(&live, run_cpu, run_end, run_gva, first_land, first_ctx, wseen, !reg_any);
                    span_list_push(out_new, out_new_cap, &new_count, run_cpu, run_end - run_cpu, run_gva);
                }
                if (i < pending.count) {
                    run_cpu = pending.items[i].cpu;
                    run_end = pending.items[i].end;
                    run_gva = pending.items[i].gva;
                    run_delta = run_gva - run_cpu;
                }
            }
        }
    } else {
        if (!pend_alias && !sorted) qsort(pending.items, pending.count, sizeof *pending.items, watch_span_cmp_seq);
        if (pend_alias) live_has_alias = 1;
        for (size_t i = 0; i < pending.count; i++) {
            const WatchSpan* s = &pending.items[i];
            if (!live_has_alias && live_overlaps_diff_gva(s->cpu, s->end, s->gva - s->cpu)) live_has_alias = 1;
            watch_append_dedup(&live, s->cpu, s->end, s->gva, s->land, s->ctx, wseen);
            span_list_push(out_new, out_new_cap, &new_count, s->cpu, s->end - s->cpu, s->gva);
        }
    }
    if (live.head) __atomic_store_n(&g_own_watch_any, 1, __ATOMIC_RELEASE);
    pending_release_locked();
    pm_unlock(&ranges);
    B26_END(b, ranges_hold_ns);
    return new_count;
}

size_t own_watch_publish(u32 wseen, OwnWatchSpan** out_new, size_t* out_new_cap) {
    return own_watch_publish_impl(wseen, out_new, out_new_cap, NULL);
}

size_t own_watch_publish_diag(u32 wseen, OwnWatchSpan** out_new, size_t* out_new_cap, B26Job* b) {
    return own_watch_publish_impl(wseen, out_new, out_new_cap, b);
}

/* Copy the current thread-local pending spans without taking any lock so callers
   can sweep write-watch before publishing with the final clean_wseen in one lock. */
size_t own_watch_pending_snapshot(OwnWatchSpan** out_spans, size_t* out_cap) {
    if (!out_spans || !out_cap || !pending.count) return 0;
    const size_t n = pending.count;
    if (n > *out_cap) {
        size_t next_cap = *out_cap ? *out_cap : 64u;
        while (next_cap < n) {
            if (next_cap > SIZE_MAX / 2u / sizeof **out_spans) {
                next_cap = n;
                break;
            }
            next_cap *= 2u;
        }
        if (next_cap > SIZE_MAX / sizeof **out_spans) fatal("Out of memory tracking an Asagiri GPU write");
        OwnWatchSpan* next = realloc(*out_spans, next_cap * sizeof *next);
        if (!next) fatal("Out of memory tracking an Asagiri GPU write");
        *out_spans = next;
        *out_cap = next_cap;
    }
    for (size_t i = 0; i < n; i++) {
        const WatchSpan* s = &pending.items[i];
        (*out_spans)[i] = (OwnWatchSpan){s->cpu, s->end - s->cpu, s->gva};
    }
    return n;
}

enum { RADIX_LIMIT = 2048 };
struct OwnWatchRadix {
    int busy;
    uint16_t ids[2][RADIX_LIMIT];
    unsigned histogram[256];
    WatchSpan merged[RADIX_LIMIT];
};

OwnWatchRadix* own_watch_radix_create(void) {
    OwnWatchRadix* r = malloc(sizeof *r);
    if (r) r->busy = 0;
    return r;
}

/* Strictly increasing seq makes a stable CPU sort equivalent to watch_span_cmp_cpu.
   Keep even the sorted permutation private until every alias has been checked. */
static size_t pending_radix_merge(OwnWatchRadix* r, const WatchSpan* items, size_t n) {
    const WatchSpan* first = items;
    u64 varying = 0;
    int sorted = 1;
    uint16_t* src = r->ids[0];
    uint16_t* dst = r->ids[1];
    for (size_t i = 0; i < n; ++i) {
        const WatchSpan* s = &items[i];
        if (!s->cpu || !s->gva || s->end <= s->cpu || s->end - s->cpu > UINT64_MAX - s->gva ||
            !s->land || s->land != first->land || s->ctx != first->ctx ||
            (i && items[i - 1].seq >= s->seq)) return 0;
        if (i && s->cpu < items[i - 1].cpu) sorted = 0;
        varying |= s->cpu ^ first->cpu;
        src[i] = (uint16_t)i;
    }
    if (sorted) return 0;
    for (unsigned shift = 0; shift < 64; shift += 8) {
        if (!((varying >> shift) & 255u)) continue;
        unsigned* hist = r->histogram;
        memset(hist, 0, sizeof r->histogram);
        for (size_t i = 0; i < n; ++i) ++hist[(items[i].cpu >> shift) & 255u];
        unsigned pos = 0;
        for (unsigned j = 0; j < 256; ++j) {
            unsigned count = hist[j];
            hist[j] = pos;
            pos += count;
        }
        for (size_t i = 0; i < n; ++i) {
            uint16_t id = src[i];
            dst[hist[(items[id].cpu >> shift) & 255u]++] = id;
        }
        uint16_t* swap = src;
        src = dst;
        dst = swap;
    }

    size_t count = 0;
    WatchSpan run = items[src[0]];
    for (size_t i = 1; i < n; ++i) {
        const WatchSpan* s = &items[src[i]];
        const int same = s->gva - s->cpu == run.gva - run.cpu;
        if (s->cpu < run.end && !same) return 0;
        if (s->cpu <= run.end && same) {
            if (s->end > run.end) run.end = s->end;
        } else {
            run.seq = count;
            r->merged[count++] = run;
            run = *s;
        }
    }
    run.seq = count;
    r->merged[count++] = run;
    return count;
}

int own_watch_pending_try_radix(OwnWatchRadix* r) {
    if (!r || submitting != 1 || reading || pending_merged || pending.count < 2 || pending.count > RADIX_LIMIT ||
        __atomic_exchange_n(&r->busy, 1, __ATOMIC_ACQUIRE)) return 0;
    const size_t n = pending_radix_merge(r, pending.items, pending.count);
    if (n) {
        memcpy(pending.items, r->merged, n * sizeof *pending.items);
        pending.count = n;
        pending_merged = 1;
    }
    __atomic_store_n(&r->busy, 0, __ATOMIC_RELEASE);
    return n != 0;
}

/* Sort and merge uniform non-aliased pending spans in place before write-watch sweep so
   both the sweep and own_watch_publish() avoid duplicate work. Aliased lists preserve seq order. */
B26_INLINE size_t own_watch_pending_prepare_merged_impl(OwnWatchSpan** out_spans, size_t* out_cap, B26Job* b) {
    if (!out_spans || !out_cap || !pending.count) return 0;
    if (b) { b->c.pending += pending.count; ++b->c.cpu_runs; }
    if (!pending_merged) {
        const OwnWatchLand first_land = pending.items[0].land;
        void* first_ctx = pending.items[0].ctx;
        int uniform = 1, sorted = 1;
        for (size_t i = 0; i < pending.count; i++) {
            if (pending.items[i].land != first_land || pending.items[i].ctx != first_ctx) uniform = 0;
            if (i && pending.items[i].cpu < pending.items[i - 1].cpu) {
                sorted = 0;
                if (b) ++b->c.cpu_runs;
            }
        }
        if (b && !uniform) ++b->c.mixed;
        if (uniform) {
            if (!sorted) qsort(pending.items, pending.count, sizeof *pending.items, watch_span_cmp_cpu);
            size_t merged = 0;
            u64 min_cpu = 0, max_end = 0;
            if (!pending_check_alias_and_bounds(pending.items, pending.count, &merged, &min_cpu, &max_end)) {
                u64 run_cpu = pending.items[0].cpu;
                u64 run_end = pending.items[0].end;
                u64 run_gva = pending.items[0].gva;
                u64 run_delta = run_gva - run_cpu;
                size_t out_n = 0;
                for (size_t i = 1; i < pending.count; i++) {
                    const WatchSpan* s = &pending.items[i];
                    const u64 s_delta = s->gva - s->cpu;
                    if (s->cpu < run_end || (s->cpu == run_end && s_delta == run_delta)) {
                        if (s->end > run_end) run_end = s->end;
                    } else {
                        pending.items[out_n] = (WatchSpan){run_cpu, run_end, run_gva, first_land, first_ctx, (u64)out_n};
                        out_n++;
                        run_cpu = s->cpu;
                        run_end = s->end;
                        run_gva = s->gva;
                        run_delta = s_delta;
                    }
                }
                pending.items[out_n] = (WatchSpan){run_cpu, run_end, run_gva, first_land, first_ctx, (u64)out_n};
                pending.count = out_n + 1u;
                pending_merged = 1;
            } else if (!sorted) {
                if (b) ++b->c.alias_restore;
                qsort(pending.items, pending.count, sizeof *pending.items, watch_span_cmp_seq);
            }
        }
    }
    return own_watch_pending_snapshot(out_spans, out_cap);
}

size_t own_watch_pending_prepare_merged(OwnWatchSpan** out_spans, size_t* out_cap) {
    return own_watch_pending_prepare_merged_impl(out_spans, out_cap, NULL);
}

size_t own_watch_pending_prepare_merged_diag(OwnWatchSpan** out_spans, size_t* out_cap, B26Job* b) {
    return own_watch_pending_prepare_merged_impl(out_spans, out_cap, b);
}

B26_INLINE size_t own_watch_snapshot_live_impl(OwnWatchLiveSpan** out_buf, size_t* out_cap, B26Job* b) {
    if (!out_buf || !out_cap) return 0;
    pm_lock(&ranges);
    B26_END(b, snapshot_wait_ns);
    const size_t n = live.count;
    if (n > *out_cap) {
        size_t next_cap = *out_cap ? *out_cap : 64u;
        while (next_cap < n) {
            if (next_cap > SIZE_MAX / 2u / sizeof **out_buf) {
                next_cap = n;
                break;
            }
            next_cap *= 2u;
        }
        if (next_cap > SIZE_MAX / sizeof **out_buf) fatal("Out of memory tracking an Asagiri GPU write");
        OwnWatchLiveSpan* next = realloc(*out_buf, next_cap * sizeof *next);
        if (!next) fatal("Out of memory tracking an Asagiri GPU write");
        *out_buf = next;
        *out_cap = next_cap;
    }
    size_t i = 0;
    for (Watch* w = live.head; w; w = w->next) (*out_buf)[i++] = (OwnWatchLiveSpan){w->cpu, w->end - w->cpu, w->gva, w->wseen};
    pm_unlock(&ranges);
    B26_END(b, snapshot_hold_ns);
    return i;
}

size_t own_watch_snapshot_live(OwnWatchLiveSpan** out_buf, size_t* out_cap) {
    return own_watch_snapshot_live_impl(out_buf, out_cap, NULL);
}

size_t own_watch_snapshot_live_diag(OwnWatchLiveSpan** out_buf, size_t* out_cap, B26Job* b) {
    return own_watch_snapshot_live_impl(out_buf, out_cap, b);
}

void own_watch_refresh_wseen(const OwnWatchSpan* spans, size_t count, u32 expected_wseen, u32 new_wseen) {
    if (!spans || !count) return;
    pm_lock(&ranges);
    for (size_t i = 0; i < count; i++) {
        Watch* w = live_exact_find_wseen(spans[i].cpu, spans[i].cpu + spans[i].size, spans[i].gva, expected_wseen);
        if (w) w->wseen = new_wseen;
    }
    pm_unlock(&ranges);
}

int own_watch_drop_exact(u64 cpu, u64 size, u64 gva, u32 wseen) {
    if (!size || size > UINT64_MAX - cpu) return 0;
    int dropped = 0;
    pm_lock(&ranges);
    Watch* w = live_exact_find_wseen(cpu, cpu + size, gva, wseen);
    if (w) {
        live_unlink_node(w);
        watch_free_locked(w);
        if (!live.head) {
            live_has_alias = 0;
            if (!landing_active_count) __atomic_store_n(&g_own_watch_any, 0, __ATOMIC_RELEASE);
        }
        dropped = 1;
    }
    pm_unlock(&ranges);
    return dropped;
}

B26_INLINE size_t own_watch_drop_exact_batch_impl(OwnWatchLiveSpan* spans, size_t count, B26Job* b) {
    if (!spans || !count) return 0;
    size_t dropped_n = 0;
    pm_lock(&ranges);
    B26_END(b, drop_wait_ns);
    for (size_t i = 0; i < count; i++) {
        const OwnWatchLiveSpan s = spans[i];
        if (!s.size || s.size > UINT64_MAX - s.cpu) continue;
        Watch* w = live_exact_find_wseen(s.cpu, s.cpu + s.size, s.gva, s.wseen);
        if (!w) continue;
        live_unlink_node(w);
        watch_free_locked(w);
        if (b && (!dropped_n || spans[dropped_n - 1].gva > s.gva ||
                  (spans[dropped_n - 1].gva == s.gva && spans[dropped_n - 1].size > s.size)))
            ++b->c.dirty_runs;
        spans[dropped_n++] = s;
    }
    if (dropped_n && !live.head) {
        live_has_alias = 0;
        if (!landing_active_count) __atomic_store_n(&g_own_watch_any, 0, __ATOMIC_RELEASE);
    }
    pm_unlock(&ranges);
    B26_END(b, drop_hold_ns);
    return dropped_n;
}

size_t own_watch_drop_exact_batch(OwnWatchLiveSpan* spans, size_t count) {
    return own_watch_drop_exact_batch_impl(spans, count, NULL);
}

size_t own_watch_drop_exact_batch_diag(OwnWatchLiveSpan* spans, size_t count, B26Job* b) {
    return own_watch_drop_exact_batch_impl(spans, count, b);
}

void own_watch_cancel(void) {
    submitting = 0;
    pending_release();
}

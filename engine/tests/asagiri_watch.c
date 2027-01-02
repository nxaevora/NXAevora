/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* GPU-written bytes are tracked independently of the optional page probe. */
#include "common/filesystem/host.h"
#include "nx/memory/mem.h"
#include "nx/memory/own.h"
#include "nx/gpu/vk/readwatch.h"
#include "nx/runtime/platform/log.h"
#include <assert.h>
#include "nx/w26_bridge.h"
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sched.h>
#endif
static void watch_yield(void) {
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
}

static u8 guest[256];
u8* g_mem = guest;
static unsigned calls;
static u64 last_gpu, last_cpu, last_size;
static u8 clean[8];
static int paused, entered, second_done;
static unsigned bulk_calls;
static size_t bulk_span_count;
static OwnWatchSpan bulk_spans_seen[1024];
static int bulk_paused, bulk_entered, bulk_second_done;

void logf_(int level, const char* fmt, ...) {
    (void)level;
    (void)fmt;
}

void fatal(const char* fmt, ...) {
    (void)fmt;
    abort();
}

static int land(void* ctx, u64 gva, u64 cpu, u64 size) {
    assert(ctx == guest && cpu < sizeof guest && size <= sizeof guest - cpu);
    calls++;
    last_gpu = gva;
    last_cpu = cpu;
    last_size = size;
    if ((gva >> 12) == 4) {
        /* Once read back, a GPU range stays clean for this submission. */
        for (u64 i = 0; i < size; ++i) assert(!clean[gva - 0x4000 + i]++);
    }
    /* A readback can bracket its own copy. This cannot start a second landing. */
    readwatch_runtime_begin(cpu, size);
    if (__atomic_load_n(&paused, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&entered, 1, __ATOMIC_RELEASE);
        while (__atomic_load_n(&paused, __ATOMIC_ACQUIRE)) {}
    }
    memset(guest + cpu, (int)(gva >> 12), size);
    readwatch_runtime_end(cpu, size);
    return 1;
}

static void partial_access(void) {
    assert(!g_readwatch_on);
    own_watch_write(64, 16, 0x1000, land, guest);
    own_watch_write(80, 16, 0x1010, land, guest);
    own_watch_write(4, 0, 0x1000, land, guest);
    own_watch_write(UINT64_MAX - 1, 4, 0x1000, land, guest);
    own_watch_write(32, 4, UINT64_MAX - 1, land, guest);
    own_watch_acquire(UINT64_MAX - 1, 4);
    assert(!gr32(60) && !gr64(96) && !calls);
    assert(gr32(72) == 0x01010101 && calls == 1);
    assert(last_gpu == 0x1008 && last_cpu == 72 && last_size == 4);
    assert(gr32(72) == 0x01010101 && calls == 1);
    /* A short host write must preserve GPU data in the unwritten suffix. */
    const int token = readwatch_host_begin(76, 8, 1, "test");
    assert(calls == 2 && last_gpu == 0x100c && last_size == 8);
    guest[76] = 99;
    readwatch_host_end(token);
    gw16(70, 0x0302);
    assert(calls == 3 && last_gpu == 0x1006 && last_size == 2);
    readwatch_copy_begin(84, 12, 0, "test");
    assert(calls == 4 && last_gpu == 0x1014 && last_size == 12);
    readwatch_runtime_end(84, 12);
    own_watch_flush();
    assert(calls == 5 && last_gpu == 0x1000 && last_size == 6);
    assert(guest[70] == 2 && guest[71] == 3 && guest[76] == 99 && guest[77] == 1);
    assert(!g_own_watch_any);
}

static void submission(void) {
    own_watch_begin();
    own_watch_write(16, 8, 0x3000, land, guest);
    assert(!gr32(16));
    own_watch_cancel();
    own_watch_flush();
    assert(!gr32(16) && !g_own_watch_any);
    own_watch_begin();
    own_watch_write(16, 8, 0x4000, land, guest);
    own_watch_write(20, 8, 0x5000, land, guest);
    own_watch_write(20, 2, 0x4004, land, guest);
    own_watch_flush();
    /* Raw guest loads now see the last writer through each alias. */
    assert(guest[16] == 4 && guest[19] == 4 && guest[20] == 4 && guest[21] == 4);
    assert(guest[22] == 5 && guest[27] == 5 && !g_own_watch_any);
}

#ifdef _WIN32
static DWORD WINAPI worker(void* submit)
#else
static void* worker(void* submit)
#endif
{
    if (submit) {
        own_watch_begin();
        own_watch_write(128, 8, 0x6000, land, guest);
        own_watch_flush();
    } else {
        assert(gr64(128) == UINT64_C(0x0606060606060606));
        __atomic_store_n(&second_done, 1, __ATOMIC_RELEASE);
    }
    return 0;
}
static void concurrent_access(void) {
    const unsigned before = calls;
    pm_wait_hook_set(NULL); /* enable contention records for pm_waits */
    __atomic_store_n(&paused, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
    HANDLE submitter = CreateThread(NULL, 0, worker, guest, 0, NULL);
    assert(submitter);
#else
    pthread_t submitter, reader;
    assert(!pthread_create(&submitter, NULL, worker, guest));
#endif
    while (!__atomic_load_n(&entered, __ATOMIC_ACQUIRE)) {}
#ifdef _WIN32
    HANDLE reader = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    assert(reader);
#else
    assert(!pthread_create(&reader, NULL, worker, NULL));
#endif
    PmWait waiter;
    while (!pm_waits(&waiter, 1)) assert(!__atomic_load_n(&second_done, __ATOMIC_ACQUIRE));
    assert(!gr64(136)); /* An unrelated access can proceed during the copy. */
    assert(!__atomic_load_n(&second_done, __ATOMIC_ACQUIRE));
    __atomic_store_n(&paused, 0, __ATOMIC_RELEASE);
#ifdef _WIN32
    assert(WaitForSingleObject(submitter, INFINITE) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(reader, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(submitter);
    CloseHandle(reader);
#else
    assert(!pthread_join(submitter, NULL) && !pthread_join(reader, NULL));
#endif
    assert(calls == before + 1 && !g_own_watch_any);
}

static int bulk_land(void* ctx, const OwnWatchSpan* spans, size_t count) {
    assert(ctx == guest && spans && count > 0);
    bulk_calls++;
    bulk_span_count = count;
    if (count <= sizeof bulk_spans_seen / sizeof *bulk_spans_seen)
        memcpy(bulk_spans_seen, spans, count * sizeof *spans);
    /* Re-entrant acquire while reading=1 must not deadlock. */
    readwatch_runtime_begin(spans[0].cpu, spans[0].size);
    if (__atomic_load_n(&bulk_paused, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&bulk_entered, 1, __ATOMIC_RELEASE);
        while (__atomic_load_n(&bulk_paused, __ATOMIC_ACQUIRE)) {}
    }
    for (size_t i = 0; i < count; i++) {
        if (spans[i].cpu < sizeof guest && spans[i].size <= sizeof guest - spans[i].cpu)
            memset(guest + spans[i].cpu, (int)(spans[i].gva >> 12), spans[i].size);
    }
    readwatch_runtime_end(spans[0].cpu, spans[0].size);
    return 1;
}

static void bulk_disjoint_and_coalesce(void) {
    /* 1,000 disjoint spans pushed in reverse order, run twice to exercise stash reuse. */
    for (int round = 0; round < 2; round++) {
        const unsigned calls_before = calls;
        bulk_calls = 0;
        bulk_span_count = 0;
        own_watch_begin();
        for (int i = 999; i >= 0; i--)
            own_watch_write(4096u + (u64)i * 8u, 4u, 0x100000u + (u64)i * 8u, land, guest);
        own_watch_flush_bulk(bulk_land, guest);
        assert(bulk_calls == 1 && calls == calls_before && bulk_span_count == 1000 && !g_own_watch_any);
        for (size_t i = 0; i < 1000; i++) {
            assert(bulk_spans_seen[i].cpu == 4096u + (u64)i * 8u);
            assert(bulk_spans_seen[i].size == 4u);
            assert(bulk_spans_seen[i].gva == 0x100000u + (u64)i * 8u);
        }
    }

    /* Same-GVA overlapping and adjacent spans merge into one span. Different-GVA adjacent spans stay separate. */
    bulk_calls = 0;
    bulk_span_count = 0;
    own_watch_begin();
    own_watch_write(32, 16, 0x2000, land, guest);
    own_watch_write(40, 16, 0x2008, land, guest);
    own_watch_write(56, 8, 0x2018, land, guest);
    own_watch_write(24, 8, 0x1ff8, land, guest);
    own_watch_write(64, 8, 0x9000, land, guest);
    own_watch_flush_bulk(bulk_land, guest);
    assert(bulk_calls == 1 && bulk_span_count == 2 && !g_own_watch_any);
    assert(bulk_spans_seen[0].cpu == 24 && bulk_spans_seen[0].size == 40 && bulk_spans_seen[0].gva == 0x1ff8);
    assert(bulk_spans_seen[1].cpu == 64 && bulk_spans_seen[1].size == 8 && bulk_spans_seen[1].gva == 0x9000);
}

static void bulk_cross_gva_alias_fallback(void) {
    /* Direct A -> B -> A alias must fall back to exact publication order. */
    memset(guest, 0, sizeof guest);
    memset(clean, 0, sizeof clean);
    bulk_calls = 0;
    own_watch_begin();
    own_watch_write(16, 8, 0x4000, land, guest);
    own_watch_write(20, 8, 0x5000, land, guest);
    own_watch_write(20, 2, 0x4004, land, guest);
    own_watch_flush_bulk(bulk_land, guest);
    assert(bulk_calls == 0);
    assert(guest[16] == 4 && guest[19] == 4 && guest[20] == 4 && guest[21] == 4);
    assert(guest[22] == 5 && guest[27] == 5 && !g_own_watch_any);

    /* Transitive out-of-order overlap: S2 overlaps S0 across same-GVA S1.
       S2 written first, then S0, then S1: fallback must restore seq order so S0 wins over S2. */
    memset(guest, 0, sizeof guest);
    bulk_calls = 0;
    own_watch_begin();
    own_watch_write(70, 10, 0x8000, land, guest);
    own_watch_write(40, 60, 0x7000, land, guest);
    own_watch_write(50, 10, 0x700a, land, guest);
    own_watch_flush_bulk(bulk_land, guest);
    assert(bulk_calls == 0 && !g_own_watch_any);
    assert(guest[40] == 7 && guest[55] == 7 && guest[70] == 7 && guest[79] == 7 && guest[99] == 7);

    /* Reverse seq order (S0, S1, S2): S2 written last must win at [70, 80). */
    memset(guest, 0, sizeof guest);
    bulk_calls = 0;
    own_watch_begin();
    own_watch_write(40, 60, 0x7000, land, guest);
    own_watch_write(50, 10, 0x700a, land, guest);
    own_watch_write(70, 10, 0x8000, land, guest);
    own_watch_flush_bulk(bulk_land, guest);
    assert(bulk_calls == 0 && !g_own_watch_any);
    assert(guest[40] == 7 && guest[69] == 7 && guest[70] == 8 && guest[79] == 8 && guest[80] == 7);
}

static void bulk_live_and_empty_paths(void) {
    /* Empty pending flush does not call bulk_land. */
    bulk_calls = 0;
    own_watch_begin();
    own_watch_flush_bulk(bulk_land, guest);
    assert(bulk_calls == 0 && !g_own_watch_any);

    /* Pre-existing live watch forces fallback to per-item ordering. */
    memset(guest, 0, sizeof guest);
    bulk_calls = 0;
    own_watch_write(8, 4, 0x1000, land, guest);
    own_watch_begin();
    own_watch_write(32, 4, 0x2000, land, guest);
    own_watch_flush_bulk(bulk_land, guest);
    assert(bulk_calls == 0 && guest[8] == 1 && guest[32] == 2 && !g_own_watch_any);

    /* Context mismatch forces fallback. */
    memset(guest, 0, sizeof guest);
    bulk_calls = 0;
    own_watch_begin();
    own_watch_write(32, 4, 0x2000, land, guest);
    own_watch_flush_bulk(bulk_land, guest + 1);
    assert(bulk_calls == 0 && guest[32] == 2 && !g_own_watch_any);
}

#ifdef _WIN32
static DWORD WINAPI bulk_worker(void* submit)
#else
static void* bulk_worker(void* submit)
#endif
{
    if (submit) {
        own_watch_begin();
        /* 80 non-coalescing spans cross PENDING_INLINE_CAP=64 so worker heap stash is exercised. */
        for (int i = 79; i >= 0; i--) own_watch_write(128u + (u64)i, 1u, 0x6000u + (u64)i * 4u, land, guest);
        own_watch_flush_bulk(bulk_land, guest);
    } else {
        assert(gr64(128) == UINT64_C(0x0606060606060606));
        __atomic_store_n(&bulk_second_done, 1, __ATOMIC_RELEASE);
    }
    return 0;
}

static void bulk_concurrent_access(void) {
    memset(guest, 0, sizeof guest);
    bulk_calls = 0;
    __atomic_store_n(&bulk_entered, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&bulk_second_done, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&bulk_paused, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
    HANDLE submitter = CreateThread(NULL, 0, bulk_worker, guest, 0, NULL);
    assert(submitter);
#else
    pthread_t submitter, reader;
    assert(!pthread_create(&submitter, NULL, bulk_worker, guest));
#endif
    while (!__atomic_load_n(&bulk_entered, __ATOMIC_ACQUIRE)) {}
#ifdef _WIN32
    HANDLE reader = CreateThread(NULL, 0, bulk_worker, NULL, 0, NULL);
    assert(reader);
#else
    assert(!pthread_create(&reader, NULL, bulk_worker, NULL));
#endif
    PmWait waiter;
    while (!pm_waits(&waiter, 1)) assert(!__atomic_load_n(&bulk_second_done, __ATOMIC_ACQUIRE));
    assert(!gr64(216)); /* An unrelated access outside [128, 208) proceeds during bulk readback. */
    assert(!__atomic_load_n(&bulk_second_done, __ATOMIC_ACQUIRE));
    __atomic_store_n(&bulk_paused, 0, __ATOMIC_RELEASE);
#ifdef _WIN32
    assert(WaitForSingleObject(submitter, INFINITE) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(reader, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(submitter);
    CloseHandle(reader);
#else
    assert(!pthread_join(submitter, NULL) && !pthread_join(reader, NULL));
#endif
    assert(bulk_calls == 1 && !g_own_watch_any);
}

static void lazy_publish_exact_supersede(void) {
    memset(guest, 0, sizeof guest);
    OwnWatchSpan* newly = NULL;
    size_t newly_cap = 0;
    OwnWatchLiveSpan* snap = NULL;
    size_t snap_cap = 0;

    /* Frame 1 publishes 1,000 disjoint spans lazily (0 landings, all 1,000 reported as new). */
    const unsigned calls_before = calls;
    own_watch_begin();
    for (int i = 999; i >= 0; i--)
        own_watch_write(4096u + (u64)i * 8u, 4u, 0x100000u + (u64)i * 8u, land, guest);
    size_t new_n = own_watch_publish(10u, &newly, &newly_cap);
    assert(new_n == 1000 && calls == calls_before && g_own_watch_any);
    assert(own_watch_snapshot_live(&snap, &snap_cap) == 1000);
    own_watch_refresh_wseen(newly, new_n, 10u, 11u);
    assert(own_watch_snapshot_live(&snap, &snap_cap) == 1000 && snap[0].wseen == 11u);

    /* Frames 2..5 republish the exact same 1,000 spans: 0 new spans, bounded at 1,000 nodes. */
    for (u32 f = 2; f <= 5; f++) {
        own_watch_begin();
        for (int i = 0; i < 1000; i++)
            own_watch_write(4096u + (u64)i * 8u, 4u, 0x100000u + (u64)i * 8u, land, guest);
        new_n = own_watch_publish(10u + f, &newly, &newly_cap);
        assert(new_n == 0 && calls == calls_before);
        assert(own_watch_snapshot_live(&snap, &snap_cap) == 1000 && snap[0].wseen == 10u + f);
    }

    /* Unrelated acquire hits region filter without landing; exact drop checks wseen. */
    own_watch_acquire(0x4000000u, 64u);
    assert(calls == calls_before);
    assert(!own_watch_drop_exact(4096u, 4u, 0x100000u, 999u));
    assert(own_watch_drop_exact(4096u, 4u, 0x100000u, 15u));
    assert(own_watch_snapshot_live(&snap, &snap_cap) == 999);

    /* Drop remaining 999 spans cleanly via exact drop so guest[256] is not touched. */
    for (size_t i = 1; i < 1000; i++)
        assert(own_watch_drop_exact(4096u + (u64)i * 8u, 4u, 0x100000u + (u64)i * 8u, 15u));
    assert(!g_own_watch_any && own_watch_snapshot_live(&snap, &snap_cap) == 0);
    free(newly);
    free(snap);
}

static void lazy_publish_cross_gva_alias(void) {
    /* Publish A=[16,24) gva=0x4000 and B=[20,28) gva=0x5000, then overwrite A in a second
       lazy publish. live_has_alias must move A to live.tail instead of refreshing in place. */
    memset(guest, 0, sizeof guest);
    memset(clean, 0, sizeof clean);
    OwnWatchSpan* newly = NULL;
    size_t newly_cap = 0;

    own_watch_begin();
    own_watch_write(16, 8, 0x4000, land, guest);
    own_watch_write(20, 8, 0x5000, land, guest);
    assert(own_watch_publish(20u, &newly, &newly_cap) == 2 && g_own_watch_any);

    own_watch_begin();
    own_watch_write(16, 8, 0x4000, land, guest);
    assert(own_watch_publish(21u, &newly, &newly_cap) == 1 && g_own_watch_any);

    /* Partial acquire on [20, 24) must land B first and second A last so A wins at [20..23]. */
    own_watch_flush();
    assert(!g_own_watch_any);
    assert(guest[16] == 4 && guest[19] == 4 && guest[20] == 4 && guest[23] == 4);
    assert(guest[24] == 5 && guest[27] == 5);
    free(newly);
}

static unsigned acq_bulk_calls;
static size_t acq_bulk_spans;
static u64 acq_bulk_last_gva, acq_bulk_last_len;

static int acq_bulk_land(void* ctx, const OwnWatchSpan* spans, size_t count, u64 range_gva, u64 range_len) {
    u8* base = ctx;
    acq_bulk_calls++;
    acq_bulk_spans += count;
    acq_bulk_last_gva = range_gva;
    acq_bulk_last_len = range_len;
    for (size_t i = 0; i < count; i++) memset(base + spans[i].cpu, (u8)(spans[i].gva >> 12), (size_t)spans[i].size);
    return 2;
}

static void acquire_bulk_and_alias_fallback(void) {
    memset(guest, 0, sizeof guest);
    OwnWatchSpan* newly = NULL;
    size_t newly_cap = 0;
    acq_bulk_calls = 0;
    acq_bulk_spans = 0;
    acq_bulk_last_gva = acq_bulk_last_len = 0;

    /* Publish 16 disjoint spans in pool 1 ([16, 144) -> GVA [0x3010, 0x3090)) and 1 span in pool 2 ([200, 208)). */
    own_watch_begin();
    for (u64 i = 0; i < 16; i++) own_watch_write(16u + i * 8u, 4u, 0x3010u + i * 8u, land, guest);
    own_watch_write(200u, 8u, 0x9000u, land, guest);
    assert(own_watch_publish(1u, &newly, &newly_cap) == 17 && g_own_watch_any);

    /* Bulk acquire of pool 1 must land all 16 spans in ONE bulk callback without touching pool 2. */
    const unsigned calls_before = calls;
    assert(own_watch_acquire_bulk(16u, 128u, acq_bulk_land, guest, 0x3010u, 128u) == 1);
    assert(acq_bulk_calls == 1 && acq_bulk_spans == 16 && calls == calls_before);
    assert(acq_bulk_last_gva == 0x3010u && acq_bulk_last_len == 128u);
    assert(guest[16] == 3 && guest[136] == 3 && guest[200] == 0 && g_own_watch_any);

    /* Pool 2 remains live until explicitly acquired or flushed. */
    own_watch_flush();
    assert(!g_own_watch_any && guest[200] == 9);

    /* Cross-GVA alias forces fallback to exact per-span land() ordering (A->B->A -> A wins). */
    memset(guest, 0, sizeof guest);
    memset(clean, 0, sizeof clean);
    acq_bulk_calls = 0;
    own_watch_set_acquire_bulk(acq_bulk_land);
    own_watch_begin();
    own_watch_write(16u, 8u, 0x4000u, land, guest);
    own_watch_write(20u, 8u, 0x5000u, land, guest);
    assert(own_watch_publish(2u, &newly, &newly_cap) == 2);
    own_watch_begin();
    own_watch_write(16u, 8u, 0x4000u, land, guest);
    assert(own_watch_publish(3u, &newly, &newly_cap) == 1);
    assert(own_watch_acquire_bulk(16u, 12u, acq_bulk_land, guest, 0x4000u, 12u) == 0);
    assert(acq_bulk_calls == 0 && !g_own_watch_any);
    assert(guest[16] == 4 && guest[20] == 4 && guest[24] == 5);
    own_watch_set_acquire_bulk(NULL);
    free(newly);
}

static void page_granular_region_filter_and_bounds(void) {
    /* Publish a live span on page 0x10000; an access on the adjacent 4 KiB page 0x11000
       (same 4 MiB region!) MUST be rejected lock-free with 0 false positives (acq_fp == 0). */
    OwnWatchSpan* newly = NULL;
    size_t newly_cap = 0;
    OwnWatchProfile wp = {0};
    own_watch_profile_take(&wp);
    own_watch_profile_set(1);

    own_watch_begin();
    own_watch_write(0x10000u, 32u, 0x200000u, land, guest);
    assert(own_watch_publish(1u, &newly, &newly_cap) == 1 && g_own_watch_any);

    /* Adjacent 4 KiB page inside same 4 MiB region: must NOT trigger lock/scan (acq_fp == 0). */
    for (int i = 0; i < 16; i++) own_watch_acquire(0x11000u + (u64)i * 4u, 4u);
    own_watch_profile_take(&wp);
    assert(wp.acq_calls == 16 && wp.acq_fp == 0 && wp.acq_hits == 0);

    /* Different 16 B slot on same 4 KiB page (0x10020 & 0x10080): rejected lock-free (acq_fp == 0). */
    own_watch_acquire(0x10080u, 4u);
    own_watch_acquire(0x10020u, 4u);
    own_watch_profile_take(&wp);
    assert(wp.acq_calls == 2 && wp.acq_fp == 0 && wp.acq_hits == 0);
    assert(own_watch_drop_exact(0x10000u, 32u, 0x200000u, 1u) == 1 && !g_own_watch_any);

    /* Same 16 B slot outside [0x10000, 0x10008): triggers contiguous live_bounds check, 0 hits, same_line == 1. */
    own_watch_begin();
    own_watch_write(0x10000u, 8u, 0x200000u, land, guest);
    assert(own_watch_publish(1u, &newly, &newly_cap) == 1 && g_own_watch_any);
    own_watch_acquire(0x10008u, 4u);
    own_watch_profile_take(&wp);
    assert(wp.acq_calls == 1 && wp.acq_fp == 1 && wp.acq_fp_same_line == 1 && wp.acq_hits == 0);
    assert(wp.acq_wait_ns == 0 && wp.acq_land_ns == 0 && wp.acq_lock_ns == wp.acq_ns);
    assert(own_watch_drop_exact(0x10000u, 8u, 0x200000u, 1u) == 1 && !g_own_watch_any);

    /* Actual hit on guest[8..24) records acq_hits == 1 and accounts lock/wait/land timers cleanly. */
    own_watch_begin();
    own_watch_write(8u, 16u, 0x300000u, land, guest);
    assert(own_watch_publish(2u, &newly, &newly_cap) == 1 && g_own_watch_any);
    own_watch_acquire(8u, 16u);
    own_watch_profile_take(&wp);
    assert(wp.acq_calls == 1 && wp.acq_fp == 0 && wp.acq_hits == 1 && !g_own_watch_any);
    assert(wp.acq_lock_ns + wp.acq_wait_ns + wp.acq_land_ns <= wp.acq_ns + 1000000u);
    own_watch_profile_set(0);
    free(newly);
}

static int reinsert_once;

static int acq_bulk_land_reinsert(void* ctx, const OwnWatchSpan* spans, size_t count, u64 range_gva, u64 range_len) {
    u8* base = ctx;
    acq_bulk_calls++;
    acq_bulk_spans += count;
    acq_bulk_last_gva = range_gva;
    acq_bulk_last_len = range_len;
    for (size_t i = 0; i < count; i++) memset(base + spans[i].cpu, (u8)(spans[i].gva >> 12), (size_t)spans[i].size);
    if (reinsert_once) {
        reinsert_once = 0;
        /* Simulate a concurrent producer publishing a fresh overlapping span while landing. */
        own_watch_write(80u, 8u, 0x3050u, land, guest);
    }
    return 2;
}

static void reverse_scan_split_and_reinsert(void) {
    memset(guest, 0, sizeof guest);
    OwnWatchSpan* newly = NULL;
    size_t newly_cap = 0;
    OwnWatchLiveSpan* snap = NULL;
    size_t snap_cap = 0;
    acq_bulk_calls = 0;
    acq_bulk_spans = 0;

    /* 4 adjacent removable spans + 1 partial-trim span + 1 untouched tail span.
       A buggy forward scan with swap-remove skips the swapped-in span and leaves it unlanded. */
    own_watch_begin();
    own_watch_write(16u, 8u, 0x3010u, land, guest);
    own_watch_write(32u, 8u, 0x3020u, land, guest);
    own_watch_write(48u, 8u, 0x3030u, land, guest);
    own_watch_write(64u, 8u, 0x3040u, land, guest);
    own_watch_write(72u, 56u, 0x3048u, land, guest);
    own_watch_write(140u, 8u, 0x308cu, land, guest);
    assert(own_watch_publish(10u, &newly, &newly_cap) == 5 && g_own_watch_any);

    reinsert_once = 1;
    assert(own_watch_acquire_bulk(16u, 96u, acq_bulk_land_reinsert, guest, 0x3010u, 96u) == 1);
    /* Pass 1 drains all 4 overlapping spans; concurrent write bumps live_insert_gen -> Pass 2 drains [80, 88). */
    assert(acq_bulk_calls == 2 && acq_bulk_spans == 5);
    assert(guest[16] == 3 && guest[32] == 3 && guest[48] == 3 && guest[64] == 3 && guest[72] == 3);
    assert(guest[80] == 3 && guest[87] == 3 && guest[111] == 3);
    assert(guest[112] == 0 && guest[140] == 0);
    /* Only trimmed [112, 128) and untouched [140, 148) remain live. */
    assert(own_watch_snapshot_live(&snap, &snap_cap) == 2);
    own_watch_flush();
    assert(!g_own_watch_any && guest[112] == 3 && guest[140] == 3);

    /* Mid-span right-split during reverse scan must keep both left [160, 176) and right [192, 224) intact. */
    memset(guest, 0, sizeof guest);
    acq_bulk_calls = 0;
    acq_bulk_spans = 0;
    own_watch_begin();
    own_watch_write(160u, 64u, 0x6000u, land, guest);
    own_watch_write(176u, 8u, 0x6010u, land, guest);
    assert(own_watch_publish(11u, &newly, &newly_cap) == 1);
    assert(own_watch_acquire_bulk(176u, 16u, acq_bulk_land, guest, 0x6010u, 16u) == 1);
    assert(acq_bulk_calls == 1 && acq_bulk_spans == 1);
    assert(guest[175] == 0 && guest[176] == 6 && guest[191] == 6 && guest[192] == 0);
    assert(own_watch_snapshot_live(&snap, &snap_cap) == 2);
    own_watch_flush();
    assert(!g_own_watch_any && guest[160] == 6 && guest[192] == 6 && guest[223] == 6);

    free(newly);
    free(snap);
}

static void drop_exact_batch_and_freelist(void) {
    memset(guest, 0, sizeof guest);
    OwnWatchSpan* newly = NULL;
    size_t newly_cap = 0;
    OwnWatchLiveSpan* snap = NULL;
    size_t snap_cap = 0;

    /* Mixed batch: 2 matching, 1 stale wseen (kills M3), 1 non-existent -> compacts only the 2 matching. */
    own_watch_begin();
    own_watch_write(16u, 8u, 0x7010u, land, guest);
    own_watch_write(32u, 8u, 0x7020u, land, guest);
    assert(own_watch_publish(50u, &newly, &newly_cap) == 2 && g_own_watch_any);
    own_watch_begin();
    own_watch_write(48u, 8u, 0x7030u, land, guest);
    assert(own_watch_publish(55u, &newly, &newly_cap) == 1);

    OwnWatchLiveSpan batch[4] = {
        {16u, 8u, 0x7010u, 50u},  /* matches */
        {48u, 8u, 0x7030u, 50u},  /* stale wseen (live is 55) -> MUST NOT drop */
        {96u, 8u, 0x7060u, 50u},  /* non-existent */
        {32u, 8u, 0x7020u, 50u},  /* matches */
    };
    assert(own_watch_drop_exact_batch(batch, 4) == 2);
    assert(batch[0].cpu == 16u && batch[1].cpu == 32u);
    assert(g_own_watch_any && own_watch_snapshot_live(&snap, &snap_cap) == 1);
    assert(snap[0].cpu == 48u && snap[0].wseen == 55u);

    /* Dropping the final remaining span clears g_own_watch_any. */
    OwnWatchLiveSpan last = {48u, 8u, 0x7030u, 55u};
    assert(own_watch_drop_exact_batch(&last, 1) == 1 && !g_own_watch_any);

    /* Repeated publish/drop cycles exercise Watch intrusive free list recycling under ASan/TSan. */
    for (u32 cycle = 1; cycle <= 64; cycle++) {
        own_watch_begin();
        for (u64 k = 0; k < 16; k++) own_watch_write(16u + k * 8u, 4u, 0x8010u + k * 8u, land, guest);
        assert(own_watch_publish(100u + cycle, &newly, &newly_cap) == 16);
        const size_t n = own_watch_snapshot_live(&snap, &snap_cap);
        assert(n == 16);
        assert(own_watch_drop_exact_batch(snap, n) == 16 && !g_own_watch_any);
    }
    free(newly);
    free(snap);
}

static unsigned wide_land_calls;
static _Thread_local u64 wide_last_cpu, wide_last_size, wide_last_gva;

static int wide_land(void* ctx, u64 gva, u64 cpu, u64 size) {
    assert(ctx == guest && size > 0);
    __atomic_fetch_add(&wide_land_calls, 1, __ATOMIC_RELAXED);
    wide_last_cpu = cpu;
    wide_last_size = size;
    wide_last_gva = gva;
    return 1;
}

static int wide_bulk_land(void* ctx, const OwnWatchSpan* spans, size_t count, u64 range_gva, u64 range_len) {
    (void)range_gva;
    (void)range_len;
    assert(ctx == guest && spans && count > 0);
    __atomic_fetch_add(&wide_land_calls, (unsigned)count, __ATOMIC_RELAXED);
    wide_last_cpu = spans[count - 1].cpu;
    wide_last_size = spans[count - 1].size;
    wide_last_gva = spans[count - 1].gva;
    return 2;
}

#ifdef _WIN32
static DWORD WINAPI page_index_reader_thread(void* arg)
#else
static void* page_index_reader_thread(void* arg)
#endif
{
    const u64 tid = (u64)(uintptr_t)arg;
    for (u64 round = 0; round < 64; round++) {
        const u64 base = 0x400000u + ((round * 17u + tid * 31u) & 255u) * 4096u;
        own_watch_acquire(base + 16u, 8u);
        own_watch_acquire(base + 24u, 8u);
        own_watch_acquire(base + 512u, 8u);
    }
    return 0;
}

static void single_page_bucket_and_multi_transitions(void) {
    OwnWatchSpan* newly = NULL;
    size_t newly_cap = 0;
    OwnWatchLiveSpan* snap = NULL;
    size_t snap_cap = 0;
    own_watch_set_acquire_bulk(wide_bulk_land);

    /* 2,000 single-page spans + 50 multi-page spans: hit, miss (same bucket and empty), partial split. */
    own_watch_begin();
    for (u64 i = 0; i < 2000u; i++) {
        const u64 cpu = 0x100000u + i * 4096u + 32u;
        own_watch_write(cpu, 16u, cpu + 0x10000000u, wide_land, guest);
    }
    for (u64 i = 0; i < 50u; i++) {
        const u64 cpu = 0x2000000u + i * 16384u + 2048u;
        own_watch_write(cpu, 6144u, cpu + 0x10000000u, wide_land, guest);
    }
    assert(own_watch_publish(1u, &newly, &newly_cap) == 2050u && g_own_watch_any);

    /* Misses on empty page and populated page offset must not land. */
    wide_land_calls = 0;
    own_watch_acquire(0x50000u, 8u);
    own_watch_acquire(0x100000u + 123u * 4096u + 64u, 8u);
    assert(wide_land_calls == 0);

    /* Partial split of single-page span [a, a+16) into [a, a+8) then [a+8, a+16). */
    const u64 s_cpu = 0x100000u + 777u * 4096u + 32u;
    own_watch_acquire(s_cpu, 8u);
    assert(wide_land_calls == 1 && wide_last_cpu == s_cpu && wide_last_size == 8u);
    own_watch_acquire(s_cpu, 8u);
    assert(wide_land_calls == 1);
    own_watch_acquire(s_cpu + 8u, 8u);
    assert(wide_land_calls == 2 && wide_last_cpu == s_cpu + 8u && wide_last_size == 8u);
    assert(wide_last_gva == s_cpu + 0x10000000u + 8u);

    /* Multi-page span hit on second page. */
    const u64 m_cpu = 0x2000000u + 10u * 16384u + 2048u;
    own_watch_acquire(m_cpu + 4096u, 8u);
    assert(wide_land_calls == 3 && wide_last_cpu == m_cpu + 4096u && wide_last_size == 8u);

    /* Drop all remaining 2,050 spans via drop_exact_batch (mixed single-page + multi-page). */
    const size_t rem = own_watch_snapshot_live(&snap, &snap_cap);
    assert(rem == 2050u);
    assert(own_watch_drop_exact_batch(snap, rem) == rem && !g_own_watch_any);

    /* Multi-page span trimmed down to single-page via watch_take_node (kills Mutant M6). */
    wide_land_calls = 0;
    own_watch_write(0x10800u, 0x1800u, 0x10010800u, wide_land, guest); /* [0x10800, 0x12000) spans pages 0x10 & 0x11 */
    own_watch_acquire(0x10800u, 0x800u); /* trims to single-page [0x11000, 0x12000) */
    assert(wide_land_calls == 1 && wide_last_cpu == 0x10800u && wide_last_size == 0x800u);
    own_watch_acquire(0x10900u, 16u); /* trimmed prefix must miss */
    assert(wide_land_calls == 1);
    own_watch_acquire(0x11100u, 16u); /* surviving single-page tail must hit */
    assert(wide_land_calls == 2 && wide_last_cpu == 0x11100u && wide_last_size == 16u);
    own_watch_flush();
    assert(!g_own_watch_any);

    /* Single-page span grown across 4 KiB boundary via watch_append_dedup tail coalesce (kills Mutant M7). */
    wide_land_calls = 0;
    own_watch_write(0x20f00u, 0x100u, 0x10020f00u, wide_land, guest); /* single-page [0x20f00, 0x21000) */
    own_watch_write(0x21000u, 0x200u, 0x10021000u, wide_land, guest); /* coalesces to multi-page [0x20f00, 0x21200) */
    own_watch_acquire(0x21080u, 16u); /* second page MUST hit via multi-page index */
    assert(wide_land_calls == 1 && wide_last_cpu == 0x21080u && wide_last_size == 16u);
    own_watch_flush();
    assert(!g_own_watch_any);

    /* Concurrent TSan stress: publisher publishing single-page + multi-page spans while 2 readers acquire. */
    own_watch_set_acquire_bulk(NULL);
#ifdef _WIN32
    HANDLE r1 = CreateThread(NULL, 0, page_index_reader_thread, (void*)(uintptr_t)1, 0, NULL);
    HANDLE r2 = CreateThread(NULL, 0, page_index_reader_thread, (void*)(uintptr_t)2, 0, NULL);
    assert(r1 && r2);
#else
    pthread_t r1, r2;
    assert(!pthread_create(&r1, NULL, page_index_reader_thread, (void*)(uintptr_t)1));
    assert(!pthread_create(&r2, NULL, page_index_reader_thread, (void*)(uintptr_t)2));
#endif
    for (u64 round = 0; round < 32; round++) {
        own_watch_begin();
        for (u64 k = 0; k < 16; k++) {
            const u64 base = 0x400000u + ((round * 16u + k) & 255u) * 4096u;
            own_watch_write(base + 16u, 16u, base + 0x20000010u, wide_land, guest);
        }
        own_watch_write(0x400000u + (round & 15u) * 8192u + 500u, 4200u, 0x20400000u + (round & 15u) * 8192u + 500u,
                        wide_land, guest);
        (void)own_watch_publish(100u + (u32)round, &newly, &newly_cap);
    }
#ifdef _WIN32
    assert(WaitForSingleObject(r1, INFINITE) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(r2, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(r1);
    CloseHandle(r2);
#else
    assert(!pthread_join(r1, NULL) && !pthread_join(r2, NULL));
#endif
    own_watch_flush();
    assert(!g_own_watch_any);

    free(newly);
    free(snap);
}

/* W12-B3 T8/T9/T10: verify disjoint ranges land concurrently (barrier inside land),
   overlapping ranges block until landing finishes, unrelated pages stay lock-free,
   cross-GVA alias globally serializes, and >16 concurrent slots wait cleanly. */
static int conc_in_land, conc_both_entered, conc_overlap_gate, conc_overlap_done, conc_overlap_saw_val;
static int conc_alias_in_land, conc_alias_overlap_detected;
static u8 conc_ram[65536];

static int conc_disjoint_land(void* ctx, u64 gva, u64 cpu, u64 size) {
    (void)ctx;
    (void)gva;
    (void)size;
    const int n = __atomic_add_fetch(&conc_in_land, 1, __ATOMIC_ACQ_REL);
    if (n >= 2) __atomic_store_n(&conc_both_entered, 1, __ATOMIC_RELEASE);
    /* Spin briefly until the peer thread enters land() concurrently (fails if global readers mutex exists!). */
    for (int i = 0; i < 200000 && !__atomic_load_n(&conc_both_entered, __ATOMIC_ACQUIRE); i++) watch_yield();
    conc_ram[(cpu >> 12) & 0xffu] = 0x77u;
    __atomic_sub_fetch(&conc_in_land, 1, __ATOMIC_ACQ_REL);
    return 1;
}

static int conc_gated_land(void* ctx, u64 gva, u64 cpu, u64 size) {
    (void)ctx;
    (void)gva;
    (void)size;
    __atomic_store_n(&conc_overlap_gate, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&conc_overlap_gate, __ATOMIC_ACQUIRE) == 1) watch_yield();
    conc_ram[(cpu >> 12) & 0xffu] = 0xABu;
    __atomic_store_n(&conc_overlap_done, 1, __ATOMIC_RELEASE);
    return 1;
}

static int conc_alias_land(void* ctx, u64 gva, u64 cpu, u64 size) {
    (void)ctx;
    (void)gva;
    (void)cpu;
    (void)size;
    if (__atomic_add_fetch(&conc_alias_in_land, 1, __ATOMIC_ACQ_REL) > 1)
        __atomic_store_n(&conc_alias_overlap_detected, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < 5000; i++) watch_yield();
    __atomic_sub_fetch(&conc_alias_in_land, 1, __ATOMIC_ACQ_REL);
    return 1;
}

#ifdef _WIN32
static DWORD WINAPI conc_disjoint_worker(void* arg) {
#else
static void* conc_disjoint_worker(void* arg) {
#endif
    const u64 cpu = (u64)(uintptr_t)arg;
    own_watch_acquire(cpu, 8u);
    return 0;
}

#ifdef _WIN32
static DWORD WINAPI conc_overlap_waiter(void* arg) {
#else
static void* conc_overlap_waiter(void* arg) {
#endif
    (void)arg;
    own_watch_acquire(0x10004u, 8u);
    __atomic_store_n(&conc_overlap_saw_val, (int)conc_ram[0x10u], __ATOMIC_RELEASE);
    return 0;
}

#ifdef _WIN32
static DWORD WINAPI conc_slot_worker(void* arg) {
#else
static void* conc_slot_worker(void* arg) {
#endif
    const u64 idx = (u64)(uintptr_t)arg;
    own_watch_acquire(0x800000u + idx * 4096u, 8u);
    return 0;
}

static int conc_slot_land(void* ctx, u64 gva, u64 cpu, u64 size) {
    (void)ctx;
    (void)gva;
    (void)cpu;
    (void)size;
    for (int i = 0; i < 2000; i++) watch_yield();
    return 1;
}

static void concurrent_landing_slots_and_publish_index(void) {
    own_watch_set_acquire_bulk(NULL);

    /* T7: O(1) single-page live_overlaps_diff_gva + watch_take under shared pages + multi-page + alias. */
    own_watch_begin();
    for (u64 i = 0; i < 256; i++)
        own_watch_write(0x500000u + (i & 3u) * 4096u + (i / 4u) * 16u, 8u,
                        0x900000u + (i & 3u) * 4096u + (i / 4u) * 16u, wide_land, guest);
    own_watch_write(0x500000u + 500u, 5000u, 0x900000u + 500u, wide_land, guest);
    OwnWatchSpan* newly = NULL;
    size_t newly_cap = 0;
    const size_t pub_n = own_watch_publish(10u, &newly, &newly_cap);
    assert(pub_n > 0);
    /* Inject cross-GVA alias on single page 0x500000 -> live_overlaps_diff_gva MUST catch it via single-page index. */
    own_watch_write(0x500000u, 8u, 0xD00000u, wide_land, guest);
    own_watch_flush();
    assert(!g_own_watch_any);
    free(newly);

    /* T8: Two threads landing disjoint pages MUST enter conc_disjoint_land() simultaneously. */
    memset(conc_ram, 0, sizeof conc_ram);
    __atomic_store_n(&conc_in_land, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&conc_both_entered, 0, __ATOMIC_RELAXED);
    own_watch_write(0x10000u, 8u, 0x10010000u, conc_disjoint_land, NULL);
    own_watch_write(0x20000u, 8u, 0x10020000u, conc_disjoint_land, NULL);
#ifdef _WIN32
    HANDLE t1 = CreateThread(NULL, 0, conc_disjoint_worker, (void*)(uintptr_t)0x10000u, 0, NULL);
    HANDLE t2 = CreateThread(NULL, 0, conc_disjoint_worker, (void*)(uintptr_t)0x20000u, 0, NULL);
    assert(t1 && t2);
    assert(WaitForSingleObject(t1, INFINITE) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(t2, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(t1);
    CloseHandle(t2);
#else
    pthread_t t1, t2;
    assert(!pthread_create(&t1, NULL, conc_disjoint_worker, (void*)(uintptr_t)0x10000u));
    assert(!pthread_create(&t2, NULL, conc_disjoint_worker, (void*)(uintptr_t)0x20000u));
    assert(!pthread_join(t1, NULL) && !pthread_join(t2, NULL));
#endif
    assert(__atomic_load_n(&conc_both_entered, __ATOMIC_ACQUIRE) == 1);
    assert(conc_ram[0x10u] == 0x77u && conc_ram[0x20u] == 0x77u && !g_own_watch_any);

    /* T9: Overlapping reader blocks until gated landing finishes; unrelated page completes immediately! */
    memset(conc_ram, 0, sizeof conc_ram);
    __atomic_store_n(&conc_overlap_gate, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&conc_overlap_done, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&conc_overlap_saw_val, 0, __ATOMIC_RELAXED);
    own_watch_write(0x10000u, 8u, 0x10010000u, conc_gated_land, NULL);
#ifdef _WIN32
    HANDLE ta = CreateThread(NULL, 0, conc_disjoint_worker, (void*)(uintptr_t)0x10000u, 0, NULL);
    assert(ta);
#else
    pthread_t ta, tb;
    assert(!pthread_create(&ta, NULL, conc_disjoint_worker, (void*)(uintptr_t)0x10000u));
#endif
    while (__atomic_load_n(&conc_overlap_gate, __ATOMIC_ACQUIRE) == 0) watch_yield();
    /* Unrelated page [0x30000, 0x30008) must return immediately without blocking on Thread A! */
    own_watch_acquire(0x30000u, 8u);
#ifdef _WIN32
    HANDLE tb = CreateThread(NULL, 0, conc_overlap_waiter, NULL, 0, NULL);
    assert(tb);
#else
    assert(!pthread_create(&tb, NULL, conc_overlap_waiter, NULL));
#endif
    for (int i = 0; i < 2000; i++) watch_yield();
    assert(__atomic_load_n(&conc_overlap_saw_val, __ATOMIC_ACQUIRE) == 0);
    __atomic_store_n(&conc_overlap_gate, 2, __ATOMIC_RELEASE);
#ifdef _WIN32
    assert(WaitForSingleObject(ta, INFINITE) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(tb, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(ta);
    CloseHandle(tb);
#else
    assert(!pthread_join(ta, NULL) && !pthread_join(tb, NULL));
#endif
    assert(__atomic_load_n(&conc_overlap_done, __ATOMIC_ACQUIRE) == 1);
    assert(__atomic_load_n(&conc_overlap_saw_val, __ATOMIC_ACQUIRE) == 0xAB);
    assert(!g_own_watch_any);

    /* T10a: Cross-GVA alias forces global serialization across landing_slots (kills M6). */
    __atomic_store_n(&conc_alias_in_land, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&conc_alias_overlap_detected, 0, __ATOMIC_RELAXED);
    own_watch_write(0x10000u, 8u, 0x10010000u, conc_alias_land, NULL);
    own_watch_write(0x10000u, 8u, 0x20010000u, conc_alias_land, NULL); /* triggers live_has_alias = 1 */
    own_watch_write(0x20000u, 8u, 0x10020000u, conc_alias_land, NULL);
#ifdef _WIN32
    HANDLE a1 = CreateThread(NULL, 0, conc_disjoint_worker, (void*)(uintptr_t)0x10000u, 0, NULL);
    HANDLE a2 = CreateThread(NULL, 0, conc_disjoint_worker, (void*)(uintptr_t)0x20000u, 0, NULL);
    assert(a1 && a2);
    assert(WaitForSingleObject(a1, INFINITE) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(a2, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(a1);
    CloseHandle(a2);
#else
    pthread_t a1, a2;
    assert(!pthread_create(&a1, NULL, conc_disjoint_worker, (void*)(uintptr_t)0x10000u));
    assert(!pthread_create(&a2, NULL, conc_disjoint_worker, (void*)(uintptr_t)0x20000u));
    assert(!pthread_join(a1, NULL) && !pthread_join(a2, NULL));
#endif
    assert(__atomic_load_n(&conc_alias_overlap_detected, __ATOMIC_ACQUIRE) == 0 && !g_own_watch_any);

    /* T10b: >16 concurrent disjoint threads exercise LANDING_SLOTS_MAX saturation + wake without deadlock. */
    enum { SLOT_WORKERS = 20 };
    for (u64 k = 0; k < SLOT_WORKERS; k++)
        own_watch_write(0x800000u + k * 4096u, 8u, 0x10800000u + k * 4096u, conc_slot_land, NULL);
#ifdef _WIN32
    HANDLE sw[SLOT_WORKERS];
    for (u64 k = 0; k < SLOT_WORKERS; k++) {
        sw[k] = CreateThread(NULL, 0, conc_slot_worker, (void*)(uintptr_t)k, 0, NULL);
        assert(sw[k]);
    }
    for (u64 k = 0; k < SLOT_WORKERS; k++) {
        assert(WaitForSingleObject(sw[k], INFINITE) == WAIT_OBJECT_0);
        CloseHandle(sw[k]);
    }
#else
    pthread_t sw[SLOT_WORKERS];
    for (u64 k = 0; k < SLOT_WORKERS; k++)
        assert(!pthread_create(&sw[k], NULL, conc_slot_worker, (void*)(uintptr_t)k));
    for (u64 k = 0; k < SLOT_WORKERS; k++) assert(!pthread_join(sw[k], NULL));
#endif
    assert(!g_own_watch_any);
}

static int w14_noop_land(void* ctx, u64 gva, u64 cpu, u64 size) {
    (void)ctx;
    (void)gva;
    (void)cpu;
    (void)size;
    return 1;
}

static int w14_alias_seq_order[8];
static int w14_alias_seq_n;
static int w14_alias_seq_land(void* ctx, u64 gva, u64 cpu, u64 size) {
    (void)ctx;
    (void)cpu;
    (void)size;
    if (w14_alias_seq_n < 8) w14_alias_seq_order[w14_alias_seq_n++] = (int)(gva >> 20);
    return 1;
}

static volatile int w14_stress_stop;
#ifdef _WIN32
static DWORD WINAPI w14_stress_reader(void* arg) {
#else
static void* w14_stress_reader(void* arg) {
#endif
    (void)arg;
    while (!__atomic_load_n(&w14_stress_stop, __ATOMIC_ACQUIRE)) {
        own_watch_acquire(0x4000000u, 65536u);
        own_watch_acquire(0x4400000u, 4096u);
        own_watch_acquire(0x5000000u, 4096u);
    }
    return 0;
}

static int w14_bulk_called;
static int w14_forbid_bulk(void* ctx, const OwnWatchSpan* spans, size_t count, u64 range_gva, u64 range_len) {
    (void)ctx;
    (void)spans;
    (void)count;
    (void)range_gva;
    (void)range_len;
    w14_bulk_called++;
    return 1;
}

static void wave14_bridge_own_watch(void) {
    own_watch_set_acquire_bulk(NULL);

    /* T1 (W14-B1): multi-threaded publish + drop_exact_batch + lock-free acquire across 64 KiB and 4 MiB spans. */
    __atomic_store_n(&w14_stress_stop, 0, __ATOMIC_RELEASE);
#ifdef _WIN32
    HANDLE rt = CreateThread(NULL, 0, w14_stress_reader, NULL, 0, NULL);
    assert(rt);
#else
    pthread_t rt;
    assert(!pthread_create(&rt, NULL, w14_stress_reader, NULL));
#endif
    OwnWatchSpan* snap = NULL;
    size_t snap_cap = 0;
    OwnWatchLiveSpan* live_snap = NULL;
    size_t live_cap = 0;
    for (u32 round = 1; round <= 24; round++) {
        own_watch_begin();
        own_watch_write(0x4000000u, 65536u, 0x14000000u, w14_noop_land, NULL);
        own_watch_write(0x4400000u, 4u * 1024u * 1024u, 0x14400000u, w14_noop_land, NULL);
        assert(own_watch_pending_prepare_merged(&snap, &snap_cap) == 2u);
        (void)own_watch_publish(round, NULL, NULL);
        const size_t ln = own_watch_snapshot_live(&live_snap, &live_cap);
        if (ln) (void)own_watch_drop_exact_batch(live_snap, ln);
    }
    __atomic_store_n(&w14_stress_stop, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
    assert(WaitForSingleObject(rt, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(rt);
#else
    assert(!pthread_join(rt, NULL));
#endif
    own_watch_flush();
    assert(!g_own_watch_any);

    /* T2 (W14-B1): own_watch_pending_prepare_merged merges unsorted/overlapping same-GVA spans AND restores
       seq order on cross-GVA A->B->A aliases (kills M1). Also tests pre-merged publish onto aliased live. */
    own_watch_begin();
    own_watch_write(0x602000u, 4096u, 0x20602000u, w14_noop_land, NULL);
    own_watch_write(0x600000u, 4096u, 0x20600000u, w14_noop_land, NULL);
    own_watch_write(0x601000u, 4096u, 0x20601000u, w14_noop_land, NULL); /* bridges into 1 contiguous 12 KiB span */
    own_watch_write(0x600800u, 2048u, 0x20600800u, w14_noop_land, NULL); /* overlaps inside */
    assert(own_watch_pending_prepare_merged(&snap, &snap_cap) == 1u);
    assert(snap[0].cpu == 0x600000u && snap[0].size == 12288u && snap[0].gva == 0x20600000u);
    assert(own_watch_publish(10u, NULL, NULL) == 1u);
    assert(own_watch_snapshot_live(&live_snap, &live_cap) == 1u);
    assert(live_snap[0].cpu == 0x600000u && live_snap[0].size == 12288u);
    own_watch_flush();
    assert(!g_own_watch_any);

    /* Cross-GVA overlapping aliases with distinct cpu starts: cpu sort puts B before A, so prepare_merged MUST
       restore seq order so A lands before B on [0x700020, 0x700040) (kills M1)! */
    w14_alias_seq_n = 0;
    own_watch_begin();
    own_watch_write(0x700020u, 64u, 0x10700020u, w14_alias_seq_land, NULL); /* A (0x107): [0x20, 0x60) */
    own_watch_write(0x700000u, 64u, 0x20700000u, w14_alias_seq_land, NULL); /* B (0x207): [0x00, 0x40), smaller cpu! */
    assert(own_watch_pending_prepare_merged(&snap, &snap_cap) == 2u);
    assert(snap[0].cpu == 0x700020u && snap[1].cpu == 0x700000u);
    assert(own_watch_publish(20u, NULL, NULL) == 2u);
    own_watch_acquire(0x700020u, 32u);
    assert(w14_alias_seq_n == 2 && w14_alias_seq_order[0] == 0x107 && w14_alias_seq_order[1] == 0x207);
    own_watch_flush();
    assert(!g_own_watch_any);

    /* Pre-merged non-aliased pending published onto already-aliased live preserves landing order. */
    w14_alias_seq_n = 0;
    own_watch_write(0x710000u, 64u, 0x10710000u, w14_alias_seq_land, NULL);
    own_watch_write(0x710000u, 64u, 0x20710000u, w14_alias_seq_land, NULL); /* sets live_has_alias = 1 */
    own_watch_begin();
    own_watch_write(0x710020u, 32u, 0x30710020u, w14_alias_seq_land, NULL);
    own_watch_write(0x710000u, 32u, 0x30710000u, w14_alias_seq_land, NULL);
    assert(own_watch_pending_prepare_merged(&snap, &snap_cap) == 1u);
    assert(own_watch_publish(25u, NULL, NULL) == 1u);
    own_watch_acquire(0x710000u, 64u);
    assert(w14_alias_seq_n == 3 && w14_alias_seq_order[0] == 0x107 && w14_alias_seq_order[1] == 0x207 &&
           w14_alias_seq_order[2] == 0x307);
    own_watch_flush();
    assert(!g_own_watch_any);

    /* T3 (W14-B1): bounded <=16-page index scan covers both single-page live_page_head and live_multi_vec (kills M2). */
    w14_alias_seq_n = 0;
    /* Insert a 3-page span into live_multi_vec: [0x800000, 0x803000) under GVA 0x10800000. */
    own_watch_begin();
    own_watch_write(0x800000u, 12288u, 0x10800000u, w14_alias_seq_land, NULL);
    /* And a single-page span on page 0x805: [0x805000, 0x805100) under GVA 0x10805000. */
    own_watch_write(0x805000u, 256u, 0x10805000u, w14_alias_seq_land, NULL);
    assert(own_watch_publish(30u, NULL, NULL) == 2u);
    /* Now insert a 3-page (<=16 pages) cross-GVA span overlapping live_multi_vec ONLY.
       With acquire_bulk registered, live_overlaps_diff_gva MUST set live_has_alias=1 via live_multi_vec
       so acquire falls back to per-span land (w14_bulk_called == 0) in exact alias order (kills M2)! */
    own_watch_begin();
    own_watch_write(0x801000u, 12288u, 0x20801000u, w14_alias_seq_land, NULL);
    assert(own_watch_publish(31u, NULL, NULL) == 1u);
    w14_bulk_called = 0;
    own_watch_set_acquire_bulk(w14_forbid_bulk);
    own_watch_acquire(0x801000u, 8192u);
    own_watch_set_acquire_bulk(NULL);
    assert(w14_bulk_called == 0 && w14_alias_seq_n == 2 && w14_alias_seq_order[0] == 0x108 &&
           w14_alias_seq_order[1] == 0x208);
    /* Acquire 4 pages [0x804000, 0x808000): MUST land single-page span on 0x805 via watch_is_small_multi! */
    w14_alias_seq_n = 0;
    own_watch_acquire(0x804000u, 16384u);
    assert(w14_alias_seq_n == 1 && w14_alias_seq_order[0] == 0x108);
    own_watch_flush();
    assert(!g_own_watch_any);

    /* Same-GVA dedup/split across <=16-page live_multi_vec span via watch_take(). */
    own_watch_begin();
    own_watch_write(0x900000u, 16384u, 0x10900000u, w14_noop_land, NULL); /* 4 pages in live_multi_vec */
    assert(own_watch_publish(40u, NULL, NULL) == 1u);
    own_watch_begin();
    own_watch_write(0x901000u, 8192u, 0x10901000u, w14_noop_land, NULL); /* 2-page middle replace, same GVA */
    assert(own_watch_publish(41u, NULL, NULL) == 1u);
    /* Original 16 KiB span split into left [0x900000, 0x901000), right [0x903000, 0x904000), plus new middle [0x901000, 0x903000). */
    assert(own_watch_snapshot_live(&live_snap, &live_cap) == 3u);
    own_watch_flush();
    assert(!g_own_watch_any);

    free(snap);
    free(live_snap);
}

/* W16-B3 T6: 64-byte line filter kills same-page false positives (acq_fp == 0), preserves
   wide >256 B watches via live_large_region (M5), preserves large size >256 B reads via
   live_region, preserves coalesce/trim transitions across 256 B, and preserves in-flight
   landing slot overlap under TSan (M6). */
static int w16_land_calls;
static u64 w16_last_cpu, w16_last_size;
static int w16_land(void* ctx, u64 gva, u64 cpu, u64 size) {
    (void)ctx;
    (void)gva;
    w16_land_calls++;
    w16_last_cpu = cpu;
    w16_last_size = size;
    return 1;
}

static int w16_gate, w16_reader_entered, w16_reader_saw_landed;
static u8 w16_ram[64];
static int w16_gated_land(void* ctx, u64 gva, u64 cpu, u64 size) {
    (void)ctx;
    (void)gva;
    (void)cpu;
    (void)size;
    __atomic_store_n(&w16_gate, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&w16_gate, __ATOMIC_ACQUIRE) == 1) watch_yield();
    w16_ram[4] = 0xCDu;
    return 1;
}
#ifdef _WIN32
static DWORD WINAPI w16_landing_holder_thread(LPVOID arg) {
#else
static void* w16_landing_holder_thread(void* arg) {
#endif
    (void)arg;
    own_watch_acquire(0xA05000u, 16u);
    return 0;
}
#ifdef _WIN32
static DWORD WINAPI w16_landing_reader_thread(LPVOID arg) {
#else
static void* w16_landing_reader_thread(void* arg) {
#endif
    (void)arg;
    while (__atomic_load_n(&w16_gate, __ATOMIC_ACQUIRE) == 0) watch_yield();
    __atomic_store_n(&w16_reader_entered, 1, __ATOMIC_RELEASE);
    /* Watch at 0xA05000..0xA05010 is removed from live_line and held ONLY by a landing slot.
       If M6 skips live_large_region in landing_slot_claim_locked, this 4 B read returns
       lock-free before w16_gated_land writes 0xCD! */
    own_watch_acquire(0xA05004u, 4u);
    __atomic_store_n(&w16_reader_saw_landed, w16_ram[4] == 0xCDu ? 1 : 0, __ATOMIC_RELEASE);
    return 0;
}

static void wave16_line_filter_and_landing(void) {
    own_watch_flush();
    assert(!g_own_watch_any);
    own_watch_profile_set(1);
    OwnWatchProfile wp = {0};
    own_watch_profile_take(&wp);

    /* 1. 16 B watch at page+0: 32 reads at page+64 (same 4 KiB page, different 64 B line) -> acq_fp == 0! */
    w16_land_calls = 0;
    own_watch_write(0xA00000u, 16u, 0x10A00000u, w16_land, NULL);
    for (int i = 0; i < 32; i++) own_watch_acquire(0xA00040u, 8u);
    own_watch_profile_take(&wp);
    assert(w16_land_calls == 0 && wp.acq_fp == 0);
    /* Reading page+8 MUST hit and land. */
    own_watch_acquire(0xA00008u, 4u);
    assert(w16_land_calls == 1 && w16_last_cpu == 0xA00008u && w16_last_size == 4u);
    own_watch_flush();

    /* 2. 512 B watch (> 256 B) at page+0: reading page+300 MUST hit via live_large_region (kills M5). */
    w16_land_calls = 0;
    own_watch_write(0xA02000u, 512u, 0x10A02000u, w16_land, NULL);
    own_watch_acquire(0xA02000u + 300u, 8u);
    assert(w16_land_calls == 1 && w16_last_cpu == 0xA02000u + 300u && w16_last_size == 8u);
    own_watch_flush();

    /* 3. 16 B watch at page+0: wide 4096 B read covering page MUST hit via live_region. */
    w16_land_calls = 0;
    own_watch_write(0xA03000u, 16u, 0x10A03000u, w16_land, NULL);
    own_watch_acquire(0xA03000u, 4096u);
    assert(w16_land_calls == 1 && w16_last_cpu == 0xA03000u && w16_last_size == 16u);
    own_watch_flush();

    /* 4. Tail-coalesce crossing 256 B boundary (192 B + 192 B = 384 B > 256 B): read at +320 MUST hit. */
    w16_land_calls = 0;
    own_watch_write(0xA04000u, 192u, 0x10A04000u, w16_land, NULL);
    own_watch_write(0xA040C0u, 192u, 0x10A040C0u, w16_land, NULL);
    own_watch_acquire(0xA04140u, 8u);
    assert(w16_land_calls == 1 && w16_last_cpu == 0xA04140u && w16_last_size == 8u);
    own_watch_flush();

    /* 5. Wide 512 B watch trimmed to 128 B tail (<= 256 B): tail+8 hits, unrelated line on same page has acq_fp == 0. */
    w16_land_calls = 0;
    own_watch_write(0xA04800u, 512u, 0x10A04800u, w16_land, NULL);
    own_watch_acquire(0xA04800u, 384u); /* trims to [0xA04980, 0xA04A00) = 128 B */
    assert(w16_land_calls == 1);
    own_watch_profile_take(&wp);
    own_watch_acquire(0xA04800u, 8u); /* unrelated 64 B line on same page */
    own_watch_profile_take(&wp);
    assert(w16_land_calls == 1 && wp.acq_fp == 0);
    own_watch_acquire(0xA04988u, 4u); /* surviving 128 B tail */
    assert(w16_land_calls == 2 && w16_last_cpu == 0xA04988u);
    own_watch_flush();

    /* 6. Concurrent landing-slot overlap under TSan (kills M6). */
    for (int iter = 0; iter < 8; iter++) {
        w16_gate = 0;
        w16_reader_entered = 0;
        w16_reader_saw_landed = 0;
        memset(w16_ram, 0, sizeof w16_ram);
        own_watch_write(0xA05000u, 16u, 0x10A05000u, w16_gated_land, NULL);
#ifdef _WIN32
        HANDLE ht = CreateThread(NULL, 0, w16_landing_holder_thread, NULL, 0, NULL);
        HANDLE rt = CreateThread(NULL, 0, w16_landing_reader_thread, NULL, 0, NULL);
        assert(ht != NULL && rt != NULL);
#else
        pthread_t ht, rt;
        assert(!pthread_create(&ht, NULL, w16_landing_holder_thread, NULL));
        assert(!pthread_create(&rt, NULL, w16_landing_reader_thread, NULL));
#endif
        while (__atomic_load_n(&w16_reader_entered, __ATOMIC_ACQUIRE) == 0) watch_yield();
        for (int spin = 0; spin < 2000; spin++) watch_yield();
        __atomic_store_n(&w16_gate, 2, __ATOMIC_RELEASE);
#ifdef _WIN32
        assert(WaitForSingleObject(ht, INFINITE) == WAIT_OBJECT_0);
        assert(WaitForSingleObject(rt, INFINITE) == WAIT_OBJECT_0);
        CloseHandle(ht);
        CloseHandle(rt);
#else
        assert(!pthread_join(ht, NULL) && !pthread_join(rt, NULL));
#endif
        assert(__atomic_load_n(&w16_reader_saw_landed, __ATOMIC_ACQUIRE) == 1);
    }
    own_watch_profile_set(0);
    own_watch_flush();
    assert(!g_own_watch_any);
}

static void wave17_16b_line_filter_and_fp_split(void) {
    /* T6: 16 B line filter (kills M5), 129..256 B large_region fallback (kills M6), and 3 FP split counters. */
    own_watch_flush();
    assert(!g_own_watch_any);
    own_watch_profile_set(1);
    OwnWatchProfile wp = {0};
    own_watch_profile_take(&wp);

    /* 1. 16 B watch at page+0: read at page+16 (same 64 B line, DIFFERENT 16 B slot!) -> acq_fp == 0 (kills M5!). */
    w16_land_calls = 0;
    own_watch_write(0xB00000u, 16u, 0x10B00000u, w16_land, NULL);
    for (int i = 0; i < 16; i++) own_watch_acquire(0xB00010u, 8u);
    own_watch_profile_take(&wp);
    assert(w16_land_calls == 0 && wp.acq_calls == 16 && wp.acq_fp == 0);
    own_watch_acquire(0xB00008u, 8u);
    assert(w16_land_calls == 1 && w16_last_cpu == 0xB00008u && w16_last_size == 8u);
    own_watch_flush();

    /* 2. 256 B watch (<= 256 B LIVE_LINE_MAX_SPAN, Wave 18-B T6 kills M6!):
       read page+512 (size 8) MUST reject lock-free (acq_fp == 0), while page+200 hits cleanly. */
    w16_land_calls = 0;
    own_watch_write(0xB01000u, 256u, 0x10B01000u, w16_land, NULL);
    own_watch_profile_take(&wp);
    own_watch_acquire(0xB01200u, 8u);
    own_watch_profile_take(&wp);
    assert(w16_land_calls == 0 && wp.acq_fp == 0 && wp.acq_fp_large_reg == 0);
    own_watch_acquire(0xB01000u + 200u, 8u);
    assert(w16_land_calls == 1 && w16_last_cpu == 0xB01000u + 200u && w16_last_size == 8u);
    own_watch_flush();

    /* 2b. 512 B watch (> 256 B LIVE_LINE_MAX_SPAN) at page+0: read page+600 -> acq_fp_large_reg == 1,
       read page+300 -> hits via live_large_region. */
    w16_land_calls = 0;
    own_watch_write(0xB01800u, 512u, 0x10B01800u, w16_land, NULL);
    own_watch_profile_take(&wp);
    own_watch_acquire(0xB01800u + 600u, 8u);
    own_watch_profile_take(&wp);
    assert(w16_land_calls == 0 && wp.acq_fp == 1 && wp.acq_fp_large_reg == 1 &&
           wp.acq_fp_wide_read == 0 && wp.acq_fp_same_line == 0);
    own_watch_acquire(0xB01800u + 300u, 8u);
    assert(w16_land_calls == 1 && w16_last_cpu == 0xB01800u + 300u && w16_last_size == 8u);
    own_watch_flush();

    /* 3. 8 B watch at page+0: read page+12 (same 16 B slot, outside [0, 8)) -> acq_fp_same_line == 1. */
    w16_land_calls = 0;
    own_watch_write(0xB02000u, 8u, 0x10B02000u, w16_land, NULL);
    own_watch_profile_take(&wp);
    own_watch_acquire(0xB0200Cu, 4u);
    own_watch_profile_take(&wp);
    assert(w16_land_calls == 0 && wp.acq_fp == 1 && wp.acq_fp_same_line == 1 &&
           wp.acq_fp_large_reg == 0 && wp.acq_fp_wide_read == 0);
    own_watch_flush();

    /* 4. 16 B watch at page+0: wide 512 B read at page+256 (> 128 B) -> acq_fp_wide_read == 1. */
    w16_land_calls = 0;
    own_watch_write(0xB03000u, 16u, 0x10B03000u, w16_land, NULL);
    own_watch_profile_take(&wp);
    own_watch_acquire(0xB03100u, 512u);
    own_watch_profile_take(&wp);
    assert(w16_land_calls == 0 && wp.acq_fp == 1 && wp.acq_fp_wide_read == 1 &&
           wp.acq_fp_large_reg == 0 && wp.acq_fp_same_line == 0);
    own_watch_profile_set(0);
    own_watch_flush();
    assert(!g_own_watch_any);
}

#include "nx/w23.h"
static WDiag diag;
static uint64_t diag_clock(void) { static uint64_t ns; return ns += 1000000; }
static unsigned diag_current(void) { return W_HOST; }
static void bridge_report(void) {
    B26Job job = {.now = diag_clock, .serial = 42};
    B26Window w = {0};
    char line[2047];
    for (unsigned i = 0; i < 1024; ++i) assert(b26_sample(i) == (i % 32 == i / 32));
    b26_mark(&job, NULL);
    b26_mark(&job, &job.c.root_ns);
    b26_fold(&w, &job, 12, 1);
    b26_fold(&w, NULL, 13, 1);
    job.c.budget = 1;
    b26_fold(&w, &job, 14, 0);
    job.c.dirty = 1;
    b26_fold(&w, &job, 15, 1);
    assert(w.jobs == 4 && w.accepted == 3 && w.sampled == 1 && w.bad == 1 && w.failed_budget == 1);
    assert(w.c.root_ns == 1000000 && w.first == 42 && w.last == 42);
    assert(b26_format(line, sizeof line, &w, 1, 0) && strstr(line, "present=1 jobs=4 accepted=3 rejected=1 "));
    assert(strstr(line, "root_ns=1000000 ") && strstr(line, "last_frame=15 "));
    assert(!b26_format(line, 12, &w, 0, 0));
    memset(&w, 255, sizeof w);
    assert(b26_format(line, sizeof line, &w, 0, 0) && strstr(line, " part=ser "));
    assert(b26_format(line, sizeof line, &w, 0, 1) && strstr(line, " part=sync "));
    assert(b26_format(line, sizeof line, &w, 0, 2) && strstr(line, " part=pub "));
    job.last = UINT64_MAX;
    b26_mark(&job, NULL);
    assert(job.bad);

    B26Job b = {.now = diag_clock};
    OwnWatchSpan* spans = NULL;
    size_t cap = 0;
    b26_mark(&b, NULL);
    for (int k = 0; k < 5; k++) {
        u64 cpu = 0x800000u + (k == 2 ? 512u : k >= 3 ? 32u : 0u);
        own_watch_begin();
        own_watch_write(cpu, k >= 3 ? 32u : 128u, cpu + (k == 4 ? 8192u : 4096u), w16_land, NULL);
        assert(own_watch_pending_prepare_merged_diag(&spans, &cap, &b) == 1);
        assert(own_watch_publish_diag(10u + k, NULL, NULL, &b) == (size_t)(k != 1));
    }
    assert(b.c.pending == 5 && b.c.exact == 1 && b.c.disjoint == 1);
    assert(b.c.same == 1 && b.c.diff == 1 && b.c.splits == 1 && b.c.removes == 0);
    assert(b.c.ranges_wait_ns && b.c.ranges_hold_ns && !b.bad);
    free(spans);
    own_watch_flush();
}

static void radix_compare(OwnWatchRadix* r, const OwnWatchSpan* input, size_t count, int expected) {
    OwnWatchSpan *ref = NULL, *result = NULL, *original = NULL;
    size_t ref_cap = 0, cap = 0, original_cap = 0, ref_n = 0;
    for (int pass = 0; pass < 2; ++pass) {
        own_watch_begin();
        for (size_t i = 0; i < count; ++i)
            own_watch_write(input[i].cpu, input[i].size, input[i].gva, w14_noop_land, NULL);
        if (!pass) {
            ref_n = own_watch_pending_prepare_merged(&ref, &ref_cap);
        } else {
            size_t n = own_watch_pending_snapshot(&original, &original_cap);
            assert(own_watch_pending_try_radix(r) == expected);
            if (!expected) {
                assert(own_watch_pending_snapshot(&result, &cap) == n);
                assert(!n || !memcmp(original, result, n * sizeof *result));
            }
            assert(own_watch_pending_prepare_merged(&result, &cap) == ref_n);
            assert(!ref_n || !memcmp(ref, result, ref_n * sizeof *ref));
            assert(!own_watch_pending_try_radix(r));
        }
        own_watch_cancel();
    }
    free(ref);
    free(result);
    free(original);
}

static void pending_radix(void) {
    OwnWatchRadix* r = own_watch_radix_create();
    assert(r);
    const OwnWatchSpan edges[] = {
        {UINT64_MAX - 16, 16, 64}, {0x2000, 16, 0x3000}, {0x1000, 16, 0x4000},
        {0x1010, 16, 0x4010}, {0x1020, 8, 0x8000}, {0x1000, 8, 0x4000},
        {0x1004, 4, 0x4004}, {1, 1, UINT64_MAX - 1}, {0xff8, 16, 0x3ff8},
    };
    radix_compare(r, edges, 0, 0);
    radix_compare(r, edges, 1, 0);
    radix_compare(NULL, edges, 3, 0);
    radix_compare(r, edges, sizeof edges / sizeof *edges, 1);
    const OwnWatchSpan sorted[] = {{32, 8, 1}, {32, 8, 1}, {41, 4, 33}};
    radix_compare(r, sorted, 3, 0);
    /* The alias is found only after staging several complete output runs. */
    const OwnWatchSpan alias[] = {
        {1000, 128, 4000}, {128, 4, 1}, {64, 8, 2}, {32, 16, 3}, {1000, 1, 4000},
        {1100, 16, 5000}, {1000, 8, 4000},
    };
    radix_compare(r, alias, sizeof alias / sizeof *alias, 0);

    OwnWatchSpan* input = malloc(2049 * sizeof *input);
    assert(input);
    for (size_t i = 0; i < 2049; ++i) {
        u64 x = 0x1000 + (2049 - i) * 64;
        input[i] = (OwnWatchSpan){x, 16, x + 7};
    }
    radix_compare(r, input, 2049, 0);
    radix_compare(r, input, 2048, 1);
    radix_compare(r, input, 2047, 1);
    for (unsigned shift = 0; shift < 64; shift += 8) {
        const OwnWatchSpan pair[] = {{1 + (UINT64_C(1) << shift), 1, 50}, {1, 1, 5}};
        radix_compare(r, pair, 2, 1);
    }
    for (unsigned round = 0; round < 16; ++round) {
        /* 1,477 writes in 438 descending groups, each crossing address bands. */
        size_t n = 0;
        for (unsigned i = 0; i < 438; ++i) {
            for (int band = 3; band >= 0; --band) {
                unsigned rank = band * 438 + (i * 137 + round * 17) % 438;
                if (rank >= 1477) continue;
                u64 x = 0x100000000ull + (u64)(rank * 534 / 1477) * 0x10501;
                input[n++] = (OwnWatchSpan){x, 128 + rank % 7, x - 128};
            }
        }
        assert(n == 1477);
        radix_compare(r, input, n, 1);
    }
    free(input);

    for (int mode = 0; mode < 3; ++mode) {
        own_watch_begin();
        own_watch_write(64, 8, 128, w14_noop_land, NULL);
        if (mode == 2) own_watch_begin();
        own_watch_write(32, 8, 96, mode == 0 ? w14_alias_seq_land : w14_noop_land, mode == 1 ? guest : NULL);
        assert(!own_watch_pending_try_radix(r));
        own_watch_cancel();
    }

    /* Readback must retain A then B order even when B sorts first. */
    w14_alias_seq_n = 0;
    own_watch_begin();
    own_watch_write(0x700020, 64, 0x10700020, w14_alias_seq_land, NULL);
    own_watch_write(0x700000, 64, 0x20700000, w14_alias_seq_land, NULL);
    assert(!own_watch_pending_try_radix(r));
    OwnWatchSpan* snap = NULL;
    size_t cap = 0;
    assert(own_watch_pending_prepare_merged(&snap, &cap) == 2 && snap[0].cpu == 0x700020);
    assert(own_watch_publish(10, NULL, NULL) == 2);
    own_watch_acquire(0x700020, 32);
    assert(w14_alias_seq_n == 2 && w14_alias_seq_order[0] == 0x107 && w14_alias_seq_order[1] == 0x207);
    own_watch_flush();

    own_watch_begin();
    own_watch_write(80, 16, 208, w14_noop_land, NULL);
    own_watch_write(64, 16, 192, w14_noop_land, NULL);
    assert(own_watch_pending_try_radix(r));
    assert(own_watch_pending_prepare_merged(&snap, &cap) == 1 && snap[0].cpu == 64 && snap[0].size == 32);
    assert(own_watch_publish(42, NULL, NULL) == 1);
    assert(own_watch_drop_exact(64, 32, 192, 42) && !g_own_watch_any);
    free(snap);
    free(r);
}

typedef struct {
    int stop;
    u64 hit_count;
} W27WatchStressCtx;

static int w27_stress_land(void* ctx, u64 gva, u64 cpu, u64 size) {
    (void)ctx;
    (void)gva;
    (void)cpu;
    (void)size;
    return 1;
}

#ifdef _WIN32
static DWORD WINAPI w27_watch_mutator_thread(LPVOID arg)
#else
static void* w27_watch_mutator_thread(void* arg)
#endif
{
    W27WatchStressCtx* ctx = (W27WatchStressCtx*)arg;
    for (int i = 0; !__atomic_load_n(&ctx->stop, __ATOMIC_ACQUIRE); i++) {
        /* The tail stays watched as the prefix is restored and trimmed away. */
        own_watch_write(0xB10000u, 8192u, 0x10B10000u, w27_stress_land, NULL);
        own_watch_acquire(0xB10000u, 7168u);
        const u64 base = 0xB20000u + (u64)((i & 3) * 0x1000u);
        own_watch_write(base + 0x000u, 512u, 0x10000000u + base, w27_stress_land, NULL);
        own_watch_write(base + 0x100u, 512u, 0x10000000u + base + 0x100u, w27_stress_land, NULL);
        own_watch_acquire(base + 0x040u, 128u);
        own_watch_drop_exact(base + 0x100u, 512u, 0x10000000u + base + 0x100u, 0);
    }
    return 0;
}

static void wave27_watch_fast_and_overlaps(void) {
    own_watch_flush();
    assert(!g_own_watch_any && !g_w27_watch_fast);
    own_watch_profile_set(1);
    OwnWatchProfile wp = {0};
    own_watch_profile_take(&wp);

    /* 1. Default-OFF: 512 B read on shared 4 KiB page falls through to ranges lock (acq_fp > 0). */
    w16_land_calls = 0;
    own_watch_write(0xB00000u, 16u, 0x10B00000u, w16_land, NULL);
    own_watch_acquire(0xB00400u, 512u);
    own_watch_profile_take(&wp);
    assert(w16_land_calls == 0 && wp.acq_fp == 1 && wp.acq_fp_wide_read == 1);

    /* 2. Enable W27-R3d while a watch is ALREADY live: rebuilds subline/huge tables safely. */
    own_watch_w27_fast_set(1);
    assert(g_w27_watch_fast == 1);
    assert(own_watch_overlaps(0xB00000u, 16u) == 1);
    assert(own_watch_overlaps(0xB00400u, 512u) == 0);
    assert(own_watch_overlaps(0xB08000u, 4096u) == 0);

    /* 3. 257 B .. 4096 B non-overlapping reads on same/adjacent 4 KiB page stay lock-free (acq_fp == 0). */
    const u64 sizes[] = {257u, 512u, 1024u, 2048u, 3072u, 4096u};
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        own_watch_acquire(0xB00400u, sizes[i]);
        assert(own_watch_overlaps(0xB00400u, sizes[i]) == 0);
    }
    own_watch_profile_take(&wp);
    assert(w16_land_calls == 0 && wp.acq_fp == 0);
    /* Overlapping 512 B read MUST still hit and land the 16 B watch. */
    own_watch_acquire(0xB00000u, 512u);
    assert(w16_land_calls == 1 && w16_last_cpu == 0xB00000u && w16_last_size == 16u);
    own_watch_flush();

    /* 4. Medium watch (512 B, > 256 B and <= 4096 B): disjoint read fast-misses; overlapping read lands. */
    w16_land_calls = 0;
    own_watch_write(0xB04000u, 512u, 0x10B04000u, w16_land, NULL);
    own_watch_profile_take(&wp);
    own_watch_acquire(0xB04400u, 8u);
    own_watch_acquire(0xB04400u, 1024u);
    assert(own_watch_overlaps(0xB04400u, 1024u) == 0);
    own_watch_profile_take(&wp);
    assert(w16_land_calls == 0 && wp.acq_fp == 0);
    assert(own_watch_overlaps(0xB041F0u, 64u) == 1);
    own_watch_acquire(0xB041F8u, 32u);
    assert(w16_land_calls == 1 && w16_last_cpu == 0xB041F8u && w16_last_size == 8u);
    own_watch_flush();

    /* 5. Huge watch (8192 B > 4096 B): overlapping read at +6000 MUST hit via live_huge_region. */
    w16_land_calls = 0;
    own_watch_write(0xB10000u, 8192u, 0x10B10000u, w16_land, NULL);
    assert(own_watch_overlaps(0xB11770u, 16u) == 1);
    own_watch_acquire(0xB11770u, 16u);
    assert(w16_land_calls == 1 && w16_last_cpu == 0xB11770u && w16_last_size == 16u);
    own_watch_flush();

    /* 6. Concurrent add/remove/trim/acquire/overlap stress under ASan + TSan. */
    W27WatchStressCtx sctx = {0, 0};
    own_watch_write(0xB10000u, 8192u, 0x10B10000u, w27_stress_land, NULL);
    /* Keep a permanent sentinel watch at 0xB30000..0xB30200 that mutator never touches. */
    own_watch_write(0xB30000u, 512u, 0x10B30000u, w27_stress_land, NULL);
#ifdef _WIN32
    HANDLE mt = CreateThread(NULL, 0, w27_watch_mutator_thread, &sctx, 0, NULL);
    assert(mt != NULL);
#else
    pthread_t mt;
    assert(!pthread_create(&mt, NULL, w27_watch_mutator_thread, &sctx));
#endif
    for (int i = 0; i < 600; i++) {
        /* Sentinel must NEVER be missed while concurrent mutations run. */
        assert(own_watch_overlaps(0xB30100u, 256u) == 1);
        /* Disjoint subline on sentinel page must never spuriously report overlap. */
        assert(own_watch_overlaps(0xB30800u, 512u) == 0);
        own_watch_acquire(0xB30800u, 512u);
        assert(own_watch_overlaps(0xB11C00u, 512u));
        (void)own_watch_overlaps(0xB20000u + (u64)((i & 3) * 0x1000u), 512u);
        own_watch_acquire(0xB20800u + (u64)((i & 3) * 0x1000u), 512u);
    }
    __atomic_store_n(&sctx.stop, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
    assert(WaitForSingleObject(mt, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(mt);
#else
    assert(!pthread_join(mt, NULL));
#endif
    own_watch_flush();
    own_watch_w27_fast_set(0);
    own_watch_profile_set(0);
    assert(!g_own_watch_any && !g_w27_watch_fast);
}

static void wave28_watch_single_tier(void) {
    own_watch_flush();
    assert(!g_own_watch_any && !g_w27_watch_fast && !g_w28_watch_single_tier);
    own_watch_profile_set(1);
    OwnWatchProfile wp = {0};
    own_watch_profile_take(&wp);

    own_watch_w27_fast_set(1);
    own_watch_w28_single_tier_set(1);
    assert(g_w27_watch_fast == 1 && g_w28_watch_single_tier == 1);

    /* 1. Small (16 B), medium (512 B), and huge (8192 B) watches: disjoint fast-miss, overlapping lands. */
    w16_land_calls = 0;
    own_watch_write(0xC00000u, 16u, 0x10C00000u, w16_land, NULL);
    own_watch_write(0xC04000u, 512u, 0x10C04000u, w16_land, NULL);
    own_watch_write(0xC10000u, 8192u, 0x10C10000u, w16_land, NULL);
    own_watch_profile_take(&wp);

    /* Non-overlapping 8 B .. 4096 B reads on small/medium pages stay lock-free (acq_fp == 0). */
    own_watch_acquire(0xC00400u, 8u);
    own_watch_acquire(0xC00400u, 1024u);
    own_watch_acquire(0xC04400u, 2048u);
    assert(own_watch_overlaps(0xC00400u, 1024u) == 0);
    assert(own_watch_overlaps(0xC04400u, 2048u) == 0);
    own_watch_profile_take(&wp);
    assert(w16_land_calls == 0 && wp.acq_fp == 0);

    /* Overlapping reads MUST land across all three sizes. */
    assert(own_watch_overlaps(0xC00000u, 16u) == 1);
    own_watch_acquire(0xC00008u, 8u);
    assert(w16_land_calls == 1 && w16_last_cpu == 0xC00008u && w16_last_size == 8u);

    assert(own_watch_overlaps(0xC041F0u, 64u) == 1);
    own_watch_acquire(0xC041F8u, 32u);
    assert(w16_land_calls == 2 && w16_last_cpu == 0xC041F8u && w16_last_size == 8u);

    assert(own_watch_overlaps(0xC11770u, 16u) == 1);
    own_watch_acquire(0xC11770u, 16u);
    assert(w16_land_calls == 3 && w16_last_cpu == 0xC11770u && w16_last_size == 16u);

    /* 2. Disable single-tier while watches are still live: rebuilds middle filter safely (no underflow or miss). */
    own_watch_w28_single_tier_set(0);
    assert(own_watch_overlaps(0xC00000u, 8u) == 1);
    assert(own_watch_overlaps(0xC10000u, 64u) == 1);
    own_watch_flush();

    /* 3. Concurrent stress with single-tier active under ASan + TSan. */
    own_watch_w28_single_tier_set(1);
    W27WatchStressCtx sctx = {0, 0};
    own_watch_write(0xB10000u, 8192u, 0x10B10000u, w27_stress_land, NULL);
    own_watch_write(0xC30000u, 512u, 0x10C30000u, w27_stress_land, NULL);
#ifdef _WIN32
    HANDLE mt = CreateThread(NULL, 0, w27_watch_mutator_thread, &sctx, 0, NULL);
    assert(mt != NULL);
#else
    pthread_t mt;
    assert(!pthread_create(&mt, NULL, w27_watch_mutator_thread, &sctx));
#endif
    for (int i = 0; i < 600; i++) {
        assert(own_watch_overlaps(0xC30100u, 256u) == 1);
        assert(own_watch_overlaps(0xC30800u, 512u) == 0);
        own_watch_acquire(0xC30800u, 512u);
        assert(own_watch_overlaps(0xB11C00u, 512u));
        (void)own_watch_overlaps(0xB20000u + (u64)((i & 3) * 0x1000u), 512u);
        own_watch_acquire(0xB20800u + (u64)((i & 3) * 0x1000u), 512u);
    }
    __atomic_store_n(&sctx.stop, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
    assert(WaitForSingleObject(mt, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(mt);
#else
    assert(!pthread_join(mt, NULL));
#endif
    own_watch_flush();
    own_watch_w28_single_tier_set(0);
    own_watch_w27_fast_set(0);
    own_watch_profile_set(0);
    assert(!g_own_watch_any && !g_w27_watch_fast && !g_w28_watch_single_tier);
}

static void wave29_watch_precise(void) {
    own_watch_w27_fast_set(1);
    own_watch_w28_single_tier_set(1);
    own_watch_w29_precise_set(0);
    own_watch_profile_set(1);
    OwnWatchProfile p;
    own_watch_profile_take(&p);

    /* 1. Default OFF (64B / 65K unhashed): 4 MiB stride and 32B neighbor alias into locked FP. */
    own_watch_begin();
    own_watch_write(0xD00000u, 16u, 0x10D00000u, w27_stress_land, NULL);
    /* Same page as another watch so live_region_any is 1 at 0xD00000 + 4 MiB. */
    own_watch_write(0x1100800u, 16u, 0x11100800u, w27_stress_land, NULL);
    own_watch_flush();
    own_watch_begin();
    own_watch_write(0xD00000u, 16u, 0x10D00000u, w27_stress_land, NULL);
    own_watch_write(0x1100800u, 16u, 0x11100800u, w27_stress_land, NULL);
    assert(own_watch_publish(1, NULL, NULL) == 2);
    own_watch_profile_take(&p);
    own_watch_acquire(0xD00020u, 16u); /* +32B neighbor in same 64B line */
    own_watch_acquire(0x1100000u, 16u); /* +4 MiB raw 65K subline alias */
    own_watch_profile_take(&p);
    assert(p.acq_fp == 2 && p.acq_hits == 0);

    /* 2. Precise ON (32B / 262K Fibonacci + 262K huge): both alias FPs disappear lock-free. */
    own_watch_w29_precise_set(1);
    own_watch_profile_take(&p);
    own_watch_acquire(0xD00020u, 16u);
    own_watch_acquire(0x1100000u, 16u);
    assert(own_watch_overlaps(0xD00020u, 16u) == 0);
    assert(own_watch_overlaps(0x1100000u, 16u) == 0);
    assert(own_watch_overlaps(0xD00008u, 8u) == 1);
    own_watch_profile_take(&p);
    assert(p.acq_fp == 0 && p.acq_hits == 0);

    /* 3. 256 MiB huge-region stride (65536 * 4 KiB): no false positive with 262K huge slots. */
    own_watch_begin();
    own_watch_write(0xE00000u, 8192u, 0x10E00000u, w27_stress_land, NULL);
    own_watch_write(0x10E00800u, 16u, 0x20E00800u, w27_stress_land, NULL);
    assert(own_watch_publish(2, NULL, NULL) == 2);
    own_watch_profile_take(&p);
    own_watch_acquire(0x10E00000u, 64u); /* +256 MiB from 0xE00000 */
    assert(own_watch_overlaps(0x10E00000u, 64u) == 0);
    assert(own_watch_overlaps(0xE01000u, 64u) == 1);
    own_watch_profile_take(&p);
    assert(p.acq_fp == 0 && p.acq_hits == 0);

    /* 4. Concurrent add/publish/flush/acquire stress under ASan + TSan. */
    W27WatchStressCtx sctx = {0, 0};
    own_watch_write(0xB10000u, 8192u, 0x10B10000u, w27_stress_land, NULL);
#ifdef _WIN32
    HANDLE mt = CreateThread(NULL, 0, w27_watch_mutator_thread, &sctx, 0, NULL);
    assert(mt != NULL);
#else
    pthread_t mt;
    assert(!pthread_create(&mt, NULL, w27_watch_mutator_thread, &sctx));
#endif
    for (int i = 0; i < 600; i++) {
        assert(own_watch_overlaps(0xD00000u, 16u) == 1);
        assert(own_watch_overlaps(0xD00020u, 16u) == 0);
        own_watch_acquire(0xD00020u, 16u);
        assert(own_watch_overlaps(0xB11C00u, 512u));
        (void)own_watch_overlaps(0xB20000u + (u64)((i & 3) * 0x1000u), 512u);
        own_watch_acquire(0xB20800u + (u64)((i & 3) * 0x1000u), 512u);
    }
    __atomic_store_n(&sctx.stop, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
    assert(WaitForSingleObject(mt, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(mt);
#else
    assert(!pthread_join(mt, NULL));
#endif
    own_watch_flush();
    own_watch_w29_precise_set(0);
    own_watch_w28_single_tier_set(0);
    own_watch_w27_fast_set(0);
    own_watch_profile_set(0);
    assert(!g_own_watch_any && !g_w27_watch_fast && !g_w28_watch_single_tier && !g_w29_watch_precise);
}

int main(void) {
    pending_radix();
    w_watch = &diag;
    diag.now = diag_clock;
    diag.current = diag_current;
    diag.on = 1;
    diag.jobs = 2;
    diag.frame = 41;
    partial_access();
    WEvent slow;
    assert(w_pop(&diag.rows[W_HOST], &slow) && slow.op == W_LAND && slow.size &&
           slow.end - slow.start == 1000000 && slow.jobs == 2 && slow.frame == 41);
    w_watch = NULL;
    submission();
    concurrent_access();
    bulk_disjoint_and_coalesce();
    bulk_cross_gva_alias_fallback();
    bulk_live_and_empty_paths();
    bulk_concurrent_access();
    lazy_publish_exact_supersede();
    lazy_publish_cross_gva_alias();
    acquire_bulk_and_alias_fallback();
    page_granular_region_filter_and_bounds();
    reverse_scan_split_and_reinsert();
    drop_exact_batch_and_freelist();
    single_page_bucket_and_multi_transitions();
    concurrent_landing_slots_and_publish_index();
    wave14_bridge_own_watch();
    wave16_line_filter_and_landing();
    wave17_16b_line_filter_and_fp_split();
    wave27_watch_fast_and_overlaps();
    wave28_watch_single_tier();
    wave29_watch_precise();
    bridge_report();
    return 0;
}

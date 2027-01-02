/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The debug stats (src/nx/gpu/vk/debug_stats.c): the percentile lows of a ring and the frame stats the Debug window
   reads. */
#include "nx/gpu/vk/debug_stats.h"
#include "common/utilities/build_info.h"
#include "common/utilities/common.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>

/* debug_stats.c's runtime on the host: no thread starts, no line is logged, and one thread uses the lock */
void logf_(int lvl, const char* fmt, ...) { (void)lvl, (void)fmt; }
#ifdef _WIN32
void plat_thread_role(PlatThreadRole role) { (void)role; }
#endif
int plat_thread(PThreadFn fn, void* arg, size_t stack) { return (void)fn, (void)arg, (void)stack, -1; }
void plat_sleep_ns(i64 ns) { (void)ns; }
void pm_lock(PMutex* m) { (void)m; }
void pm_unlock(PMutex* m) { (void)m; }
/* debug_stats.c's platform, build-info and common stand-ins: the clocks are the test's */
static uint64_t g_fake_ns;
u64 plat_ns(void) { return g_fake_ns; }
static uint64_t g_fake_cpu_ns = 1000000;
SnxU64 snx_process_cpu_ns(void) { return g_fake_cpu_ns; }
SnxU64 snx_footprint(void) { return 0; }
void* snx_library_open(const char* path, char* error, size_t error_size) {
    (void)path, (void)error, (void)error_size;
    return NULL;
}
void* snx_library_symbol(void* library, const char* name) { (void)library, (void)name; return NULL; }
void snx_library_close(void* library) { (void)library; }
const char* snx_build_commit(void) { return "test"; }

static void lows(const float* ms, int n, float want_1pct, float want_01pct, const char* what) {
    float got_1pct = 0, got_01pct = 0;
    debug_stats_lows(ms, n, &got_1pct, &got_01pct);
    if (got_1pct != want_1pct || got_01pct != want_01pct) {
        fprintf(stderr, "debug_stats: FAILED: %s: got %.4f and %.4f, want %.4f and %.4f\n", what, got_1pct,
                got_01pct, want_1pct, want_01pct);
        exit(1);
    }
}

static void percent(const float* cpu, const float* ms, int n, float want, const char* what) {
    float got = debug_stats_cpu_percent(cpu, ms, n);
    if (got != want) {
        fprintf(stderr, "debug_stats: FAILED: %s: got %.4f, want %.4f\n", what, got, want);
        exit(1);
    }
}

static void check(int ok, const char* what) {
    if (ok) return;
    fprintf(stderr, "debug_stats: FAILED: %s\n", what);
    exit(1);
}

static int float_near(float a, float b) {
    float d = a - b;
    return d < 0.001f && d > -0.001f;
}

static void test_lows(void) {
    float frames[DEBUG_STATS_RING], copy[DEBUG_STATS_RING];
    int i;
    lows(NULL, 0, -1, -1, "no frames");
    lows(frames, 0, -1, -1, "zero frames");
    frames[0] = 8.0f;
    lows(frames, 1, -1, -1, "one frame");
    frames[0] = 5.0f;
    frames[1] = 9.0f;
    lows(frames, 2, 9.0f, 9.0f, "two frames: the worst one");
    for (i = 0; i < 10; ++i) frames[i] = (float)(i + 1);
    lows(frames, 10, 10.0f, 10.0f, "ten frames: the worst one");
    for (i = 0; i < 200; ++i) frames[i] = (float)(i + 1);
    lows(frames, 200, 199.5f, 200.0f, "200 frames: the worst 2 and the worst 1");
    for (i = 0; i < DEBUG_STATS_RING; ++i) frames[i] = (float)(i + 1);
    memcpy(copy, frames, sizeof copy);
    lows(frames, DEBUG_STATS_RING, 995.5f, 1000.0f, "1000 frames: the worst 10 and the worst 1");
    check(!memcmp(copy, frames, sizeof copy), "the input array is not changed");
    lows(frames, DEBUG_STATS_RING + 1, -1, -1, "more frames than the ring");
    /* the order of the frames does not change the lows */
    frames[0] = 1000.0f;
    frames[DEBUG_STATS_RING - 1] = 1.0f;
    lows(frames, DEBUG_STATS_RING, 995.5f, 1000.0f, "1000 frames in another order");
}

static void test_cpu_percent(void) {
    float cpu[3] = {-1.0f, -1.0f, 10.0f}, ms[3] = {100.0f, 100.0f, 10.0f};
    float cpu_copy[3], ms_copy[3], all_cpu[2] = {-1.0f, -1.0f}, all_ms[2] = {5.0f, 5.0f};
    float zero_cpu[1] = {10.0f}, zero_ms[1] = {0.0f};
    percent(cpu, ms, 3, 100.0f, "only the last record has a CPU reading");
    percent(all_cpu, all_ms, 2, -1.0f, "all CPU readings missing");
    percent(zero_cpu, zero_ms, 1, -1.0f, "zero frame time");
    percent(NULL, ms, 3, -1.0f, "NULL CPU array");
    percent(cpu, NULL, 3, -1.0f, "NULL frame array");
    percent(cpu, ms, 0, -1.0f, "zero records");
    percent(cpu, ms, -1, -1.0f, "negative records");
    memcpy(cpu_copy, cpu, sizeof cpu_copy);
    memcpy(ms_copy, ms, sizeof ms_copy);
    percent(cpu, ms, 3, 100.0f, "the input arrays are not changed");
    check(!memcmp(cpu_copy, cpu, sizeof cpu_copy) && !memcmp(ms_copy, ms, sizeof ms_copy),
          "cpu_percent does not change the arrays");
}

static void test_commit_mb(void) {
    const uint64_t gib = 1024ull * 1024ull * 1024ull;
    int used = 0, total = 0;
    debug_stats_commit_mb(32ull * gib, 20ull * gib, &used, &total);
    check(used == 12288 && total == 32768, "commit 32 GiB total, 20 GiB avail");
    debug_stats_commit_mb(0, 0, &used, &total);
    check(used == -1 && total == -1, "commit zero total is unknown");
    debug_stats_commit_mb(16ull * gib, 20ull * gib, &used, &total);
    check(used == 0 && total == 16384, "commit avail above total clamps used to zero");
    debug_stats_commit_mb(((uint64_t)INT_MAX + 5) * 1048576ull, 0, &used, &total);
    check(used == INT_MAX && total == INT_MAX, "commit clamps both values to INT_MAX");
    used = 123;
    total = 456;
    debug_stats_commit_mb(32ull * gib, 20ull * gib, NULL, &total);
    check(used == 123 && total == 456, "commit NULL used output writes nothing");
    debug_stats_commit_mb(32ull * gib, 20ull * gib, &used, NULL);
    check(used == 123 && total == 456, "commit NULL total output writes nothing");
}

static void test_vram_converters(void) {
    const uint64_t mb = 1ull << 20;
    check(debug_stats_bytes_to_mb(0) == 0, "VRAM 0 bytes is 0 MB");
    check(debug_stats_bytes_to_mb(mb) == 1, "VRAM 1 MiB is 1 MB");
    check(debug_stats_bytes_to_mb(1536ull * mb) == 1536, "VRAM 1536 MiB is 1536 MB");
    check(debug_stats_bytes_to_mb(((uint64_t)INT_MAX + 5) * mb) == INT_MAX, "VRAM bytes clamp to INT_MAX");
    check(debug_stats_u32_to_int(0) == 0, "VRAM u32 0 is 0");
    check(debug_stats_u32_to_int(42) == 42, "VRAM u32 42 is 42");
    check(debug_stats_u32_to_int(INT_MAX) == INT_MAX, "VRAM u32 INT_MAX is INT_MAX");
    check(debug_stats_u32_to_int(UINT32_MAX) == INT_MAX, "VRAM u32 UINT32_MAX clamps to INT_MAX");
}

static void test_vram_other_mb(void) {
    check(debug_stats_vram_other_mb(1000, 200, 300, 100) == 400, "VRAM other is total less the pools");
    check(debug_stats_vram_other_mb(600, 200, 300, 100) == 0, "VRAM other is 0 when total equals the pools");
    check(debug_stats_vram_other_mb(500, 200, 300, 100) == 0, "VRAM other clamps a negative result to 0");
    check(debug_stats_vram_other_mb(-1, 0, 0, 0) == -1, "VRAM other is -1 with a negative total");
    check(debug_stats_vram_other_mb(0, -1, 0, 0) == -1, "VRAM other is -1 with a negative rt");
    check(debug_stats_vram_other_mb(0, 0, -1, 0) == -1, "VRAM other is -1 with a negative tex");
    check(debug_stats_vram_other_mb(0, 0, 0, -1) == -1, "VRAM other is -1 with a negative buf");
    check(debug_stats_vram_other_mb(INT_MAX, INT_MAX, INT_MAX, INT_MAX) == 0,
          "VRAM other sums INT_MAX pools without overflow");
}

static void test_transfer_converters(void) {
    check(debug_stats_u64_to_int(0) == 0, "transfer u64 0 is 0");
    check(debug_stats_u64_to_int(42) == 42, "transfer u64 42 is 42");
    check(debug_stats_u64_to_int(INT_MAX) == INT_MAX, "transfer u64 INT_MAX is INT_MAX");
    check(debug_stats_u64_to_int((uint64_t)INT_MAX + 5) == INT_MAX, "transfer u64 above INT_MAX clamps to INT_MAX");
    check(debug_stats_u64_to_int(UINT64_MAX) == INT_MAX, "transfer u64 UINT64_MAX clamps to INT_MAX");
    check(debug_stats_pending_count(0, 0) == 0, "pending 0 and 0 is 0");
    check(debug_stats_pending_count(10, 7) == 3, "pending 10 less 7 is 3");
    check(debug_stats_pending_count(7, 7) == 0, "pending 7 and 7 is 0");
    check(debug_stats_pending_count(5, 9) == 0, "pending clamps an underflow to 0");
    check(debug_stats_pending_count((uint64_t)INT_MAX + 5, 0) == INT_MAX, "pending clamps to INT_MAX");
}

static void test_runtime_delta(void) {
    check(debug_stats_counter_delta(10, 7) == 3, "runtime delta 10 from 7 is 3");
    check(debug_stats_counter_delta(5, 5) == 0, "runtime delta 5 from 5 is 0");
    check(debug_stats_counter_delta(5, 9) == 0, "runtime delta clamps an underflow to 0");
    check(debug_stats_counter_delta((uint64_t)INT_MAX + 5, 0) == INT_MAX, "runtime delta clamps to INT_MAX");
}

static void test_upload_rate(void) {
    const uint64_t mb = 1ull << 20;
    check(debug_stats_upload_mb_s(0, 0) == -1.0f, "upload rate is -1 with a zero dt");
    check(debug_stats_upload_mb_s(10ull * mb, 0) == -1.0f, "upload rate ignores bytes with a zero dt");
    check(float_near(debug_stats_upload_mb_s(0, 1000000000ull), 0.0f), "upload rate of 0 bytes is 0");
    check(float_near(debug_stats_upload_mb_s(10ull * mb, 1000000000ull), 10.0f),
          "upload rate of 10 MiB in 1 s is 10");
    check(float_near(debug_stats_upload_mb_s(10ull * mb, 2000000000ull), 5.0f), "upload rate of 10 MiB in 2 s is 5");
}

static int vram_unknown(const DebugStats* s) {
    return s->vram_rt_count == -1 && s->vram_rt_mb == -1 && s->vram_rt_parked == -1 && s->vram_tex_count == -1 &&
           s->vram_tex_mb == -1 && s->vram_buf_count == -1 && s->vram_buf_mb == -1 && s->vram_trimmed_mb == -1 &&
           s->vram_driver_other_mb == -1;
}

static int transfers_unknown(const DebugStats* s) {
    return s->submits_pending_gfx == -1 && s->submits_pending_compute == -1 && s->cpu_landings == -1 &&
           s->rt_readbacks == -1 && s->tex_upload_mb_s == -1.0f;
}

static int runtime_unknown(const DebugStats* s) {
    return s->pipes_gfx == -1 && s->pipes_compute == -1 && s->prewarm_made == -1 && s->prewarm_left == -1 &&
           s->pipeline_wait_hits == -1 && s->draws_per_frame == -1 && s->dispatches_per_frame == -1;
}

static void test_stats(void) {
    DebugStats s;
    uint64_t now = 1000000000ull;
    int i;
    g_fake_cpu_ns = 1000000;
    debug_stats_get(&s);
    check(vram_unknown(&s), "VRAM fields start unknown");
    check(transfers_unknown(&s), "transfer fields start unknown");
    check(runtime_unknown(&s), "runtime fields start unknown");
    check(s.pipeline_wait_ms_avg == -1.0f, "avg wait starts unknown");
    /* the first present latches the clock; plat_ns() is 0 there and moves after */
    g_fake_ns = 0;
    debug_stats_frame(now, 0, 0, 0, NULL, NULL, NULL);
    debug_stats_get(&s);
    check(s.uptime_s == 0.0f, "uptime before the clock moves");
    check(s.gpu_clock_mhz == -1 && s.gpu_load == -1, "machine fields start unknown");
    check(s.commit_used_mb == -1 && s.commit_total_mb == -1, "commit fields start unknown");
    check(vram_unknown(&s), "VRAM fields stay unknown with NULL");
    check(transfers_unknown(&s), "transfer fields stay unknown with NULL");
    check(runtime_unknown(&s), "runtime fields stay unknown with NULL");
    check(s.pipeline_wait_ms_avg == -1.0f, "avg wait stays unknown without a record");
    g_fake_ns = 2500000000ull;
    debug_stats_get(&s);
    check(s.uptime_s == 2.5f, "uptime after a zero first plat_ns");
    check(s.frame_count == 0, "no record from the first frame");
    check(!strcmp(s.commit, "test"), "commit is the test one");
    /* zero frame deltas: the mean is 0, so cpu_percent is -1 */
    for (i = 0; i < 5; ++i) debug_stats_frame(now, 0, 0, 0, NULL, NULL, NULL);
    debug_stats_get(&s);
    check(s.frame_count == 5, "five zero-delta frames");
    check(s.fps == -1.0f, "fps is -1 with a zero span");
    check(s.cpu_percent == -1.0f, "cpu_percent is -1 with a zero mean");
    check(s.low_1pct_ms == 0.0f && s.low_01pct_ms == 0.0f, "lows of the zero-delta frames");
    /* 130 more frames: the first 10 are 20 ms and the other 120 are 10 ms */
    for (i = 0; i < 10; ++i) {
        now += 20000000ull;
        debug_stats_frame(now, 0, 0, 0, NULL, NULL, NULL);
    }
    for (i = 0; i < 120; ++i) {
        now += 10000000ull;
        debug_stats_frame(now, 0, 0, 0, NULL, NULL, NULL);
    }
    g_fake_ns = 10000000000ull;
    debug_stats_get(&s);
    check(s.frame_count == 120, "frame_count caps at 120");
    check(s.fps == 100.0f, "fps over the kept frames");
    check(s.frame_last_ms == 10.0f, "frame_last_ms");
    check(s.frame_max_ms == 10.0f, "frame_max_ms over the kept frames");
    check(s.frame_ms[0] == 10.0f && s.frame_ms[119] == 10.0f, "the graph holds the kept frames");
    check(s.low_1pct_ms == 20.0f && s.low_01pct_ms == 20.0f, "lows over all 135 frames");
    check(s.uptime_s == 10.0f, "uptime follows the fake clock");
    check(s.cpu_percent >= 0.0f, "cpu_percent with nonzero frames");
    check(!strcmp(s.commit, "test"), "commit is the test one");
    check(s.gpu_clock_mhz == -1 && s.gpu_load == -1, "machine fields stay unknown without a poll");
    check(s.commit_used_mb == -1 && s.commit_total_mb == -1, "commit fields stay unknown without a poll");
    check(vram_unknown(&s), "VRAM fields stay unknown with NULL");
    /* prep_ms, pipeline_wait_ms and texture_uploads read the latest record; cpu_ms is the mean over the
       last AVERAGED_FRAMES (60) records because GetProcessTimes is too coarse for a single frame */
    now += 10000000ull;
    g_fake_cpu_ns += 2000000ull;
    debug_stats_frame(now, 3000000ull, 10, 4, NULL, NULL, NULL);
    debug_stats_get(&s);
    check(s.prep_ms == 3.0f, "prep_ms is the frame's prep time");
    /* cpu_ms: 59 zero records + one 2.0 record over 60 = 2.0/60 */
    check(float_near(s.cpu_ms, 2.0f / 60.0f), "cpu_ms is the mean over the averaged frames");
    check(s.pipeline_wait_ms == 10.0f, "pipeline_wait_ms is the frame's wait");
    check(s.texture_uploads == 4.0f, "texture_uploads is the frame's uploads");
    now += 10000000ull;
    g_fake_cpu_ns += 5000000ull;
    debug_stats_frame(now, 7000000ull, 25, 9, NULL, NULL, NULL);
    debug_stats_get(&s);
    check(s.prep_ms == 7.0f, "prep_ms is the latest frame's");
    /* cpu_ms: 58 zero records + 2.0 + 5.0 over 60 = 7.0/60 */
    check(float_near(s.cpu_ms, 7.0f / 60.0f), "cpu_ms mean includes the new frame");
    check(s.pipeline_wait_ms == 15.0f, "pipeline_wait_ms is the latest frame's delta");
    check(s.texture_uploads == 5.0f, "texture_uploads is the latest frame's delta");
    /* a frame with no CPU reading stores -1; the mean skips it and averages the remaining valid records */
    g_fake_cpu_ns = 0;
    debug_stats_frame(now, 0, 25, 9, NULL, NULL, NULL);
    debug_stats_get(&s);
    /* cpu_ms: 57 zero records + 2.0 + 5.0 over 59 valid = 7.0/59 (the -1 record is skipped) */
    check(float_near(s.cpu_ms, 7.0f / 59.0f), "cpu_ms mean skips the negative record");
    /* the engine's VRAM pools: a zero snapshot updates all eight fields immediately */
    DebugStatsVramPools pools = {0};
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, &pools, NULL, NULL);
    debug_stats_get(&s);
    check(s.vram_rt_count == 0 && s.vram_rt_mb == 0 && s.vram_rt_parked == 0 && s.vram_tex_count == 0 &&
              s.vram_tex_mb == 0 && s.vram_buf_count == 0 && s.vram_buf_mb == 0 && s.vram_trimmed_mb == 0,
          "zero VRAM snapshot updates all eight fields");
    check(!strcmp(s.commit, "test"), "commit is the test one");
    /* a non-zero snapshot converts each field: counts clamp to INT_MAX, bytes to whole MiB */
    const uint64_t mb = 1ull << 20;
    pools.rt_count = 12;
    pools.rt_bytes = 256ull * mb;
    pools.rt_parked = 3;
    pools.tex_count = 40;
    pools.tex_bytes = 1536ull * mb;
    pools.buf_count = 8;
    pools.buf_bytes = 7ull * mb + mb - 1;
    pools.trimmed_bytes = 2048ull * mb;
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, &pools, NULL, NULL);
    debug_stats_get(&s);
    check(s.vram_rt_count == 12 && s.vram_rt_mb == 256 && s.vram_rt_parked == 3 && s.vram_tex_count == 40 &&
              s.vram_tex_mb == 1536 && s.vram_buf_count == 8 && s.vram_buf_mb == 7 && s.vram_trimmed_mb == 2048,
          "non-zero VRAM snapshot updates all eight fields");
    check(!strcmp(s.commit, "test"), "commit is the test one");
    /* a NULL snapshot keeps the last VRAM values */
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, NULL, NULL, NULL);
    debug_stats_get(&s);
    check(s.vram_rt_count == 12 && s.vram_rt_mb == 256 && s.vram_rt_parked == 3 && s.vram_tex_count == 40 &&
              s.vram_tex_mb == 1536 && s.vram_buf_count == 8 && s.vram_buf_mb == 7 && s.vram_trimmed_mb == 2048,
          "NULL VRAM snapshot keeps the last values");
    check(s.vram_driver_other_mb == -1, "Driver & other is -1 while NVML is pending");
    /* a heap sample does not move the row before the basis latch */
    pools.has_heap_used = 1;
    pools.heap_used_bytes = 2000ull * mb;
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, &pools, NULL, NULL);
    debug_stats_get(&s);
    check(s.vram_driver_other_mb == -1, "Driver & other stays -1 while NVML is pending with a heap sample");
    /* the plat_thread stub returns -1: the basis latches to the VMA heap usage */
    static const uint8_t fake_uuid[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    debug_stats_hardware_demand(fake_uuid);
    debug_stats_get(&s);
    check(s.vram_driver_other_mb == 201, "Driver & other is the heap usage less the pools");
    check(!strcmp(s.commit, "test"), "commit is the test one");
    pools.has_heap_used = 0;
    pools.heap_used_bytes = 2000ull * mb;
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, &pools, NULL, NULL);
    debug_stats_get(&s);
    check(s.vram_driver_other_mb == -1, "Driver & other is -1 without a heap sample");
    pools.has_heap_used = 1;
    pools.heap_used_bytes = 100ull * mb;
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, &pools, NULL, NULL);
    debug_stats_get(&s);
    check(s.vram_driver_other_mb == 0, "Driver & other clamps a negative heap less pools to 0");
    check(!strcmp(s.commit, "test"), "commit is the test one");
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, NULL, NULL, NULL);
    debug_stats_get(&s);
    check(s.vram_driver_other_mb == 0 && s.vram_rt_mb == 256 && s.vram_tex_mb == 1536 && s.vram_buf_mb == 7,
          "NULL snapshot keeps the last Driver & other and pools");
    check(!strcmp(s.commit, "test"), "commit is the test one");
    /* the engine's transfer counters: a zero snapshot updates all four fields immediately */
    DebugStatsTransfers transfers = {0};
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, NULL, &transfers, NULL);
    debug_stats_get(&s);
    check(s.submits_pending_gfx == 0 && s.submits_pending_compute == 0 && s.cpu_landings == 0 && s.rt_readbacks == 0,
          "zero transfers snapshot updates all four fields");
    check(!strcmp(s.commit, "test"), "commit is the test one");
    /* a non-zero snapshot: pending is submitted less done clamped at 0, totals clamp to INT_MAX */
    transfers.gfx_submitted = 10;
    transfers.gfx_done = 7;
    transfers.compute_submitted = 5;
    transfers.compute_done = 9;
    transfers.cpu_landings = 14;
    transfers.rt_readbacks = (uint64_t)INT_MAX + 5;
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, NULL, &transfers, NULL);
    debug_stats_get(&s);
    check(s.submits_pending_gfx == 3 && s.submits_pending_compute == 0 && s.cpu_landings == 14 &&
              s.rt_readbacks == INT_MAX,
          "non-zero transfers snapshot converts all four fields");
    check(!strcmp(s.commit, "test"), "commit is the test one");
    /* a NULL transfer snapshot keeps the last values */
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, NULL, NULL, NULL);
    debug_stats_get(&s);
    check(s.submits_pending_gfx == 3 && s.submits_pending_compute == 0 && s.cpu_landings == 14 &&
              s.rt_readbacks == INT_MAX,
          "NULL transfers snapshot keeps the last values");
    check(!strcmp(s.commit, "test"), "commit is the test one");
    /* the upload rate is unknown until a sample is 1 s old: the zero samples above are only 10 ms apart */
    check(s.tex_upload_mb_s == -1.0f, "upload rate is -1 before a full 1 s window");
    transfers.tex_upload_bytes = 0;
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, NULL, &transfers, NULL);
    debug_stats_get(&s);
    check(s.tex_upload_mb_s == -1.0f, "upload rate stays -1 with samples inside the window");
    /* samples every 100 ms: at the 1 s sample the newest sample 1 s old is the baseline */
    for (i = 0; i < 9; ++i) {
        now += 100000000ull;
        debug_stats_frame(now, 0, 25, 9, NULL, &transfers, NULL);
    }
    debug_stats_get(&s);
    check(s.tex_upload_mb_s == -1.0f, "upload rate is -1 at 900 ms");
    transfers.tex_upload_bytes = 10ull * mb;
    now += 100000000ull;
    debug_stats_frame(now, 0, 25, 9, NULL, &transfers, NULL);
    debug_stats_get(&s);
    check(float_near(s.tex_upload_mb_s, 10.0f), "upload rate over a full 1 s window is 10 MB/s");
    /* a NULL transfer snapshot keeps the last upload rate */
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, NULL, NULL, NULL);
    debug_stats_get(&s);
    check(float_near(s.tex_upload_mb_s, 10.0f), "NULL transfer snapshot keeps the last upload rate");
    /* a counter underflow (current below the baseline) clamps the bytes delta to 0 */
    transfers.tex_upload_bytes = 5ull * mb;
    now += 990000000ull;
    debug_stats_frame(now, 0, 25, 9, NULL, &transfers, NULL);
    debug_stats_get(&s);
    check(s.tex_upload_mb_s == 0.0f, "upload rate clamps a counter underflow to 0");
    /* the engine's runtime counters: NULL keeps the unknown values before the first snapshot */
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, NULL, NULL, NULL);
    debug_stats_get(&s);
    check(runtime_unknown(&s), "NULL runtime snapshot keeps the fields unknown");
    /* the first snapshot sets the cumulative fields; the per-frame draws wait for the second */
    DebugStatsRuntime runtime = {0};
    runtime.gfx_pipes = 7;
    runtime.compute_pipes = 3;
    runtime.prewarm_made = 20;
    runtime.prewarm_left = 4;
    runtime.wait_hits = 11;
    runtime.draws = 100;
    runtime.dispatches = 5;
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, NULL, NULL, &runtime);
    debug_stats_get(&s);
    check(s.pipes_gfx == 7 && s.pipes_compute == 3 && s.prewarm_made == 20 && s.prewarm_left == 4 &&
              s.pipeline_wait_hits == 11,
          "first runtime snapshot sets the cumulative fields");
    check(s.draws_per_frame == -1 && s.dispatches_per_frame == -1, "draws and dispatches wait for frame 2");
    check(!strcmp(s.commit, "test"), "commit is the test one");
    /* the second snapshot sets the draws and dispatches per frame as deltas */
    runtime.gfx_pipes = 8;
    runtime.compute_pipes = 4;
    runtime.prewarm_made = 21;
    runtime.prewarm_left = 3;
    runtime.wait_hits = 13;
    runtime.draws = 160;
    runtime.dispatches = 9;
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, NULL, NULL, &runtime);
    debug_stats_get(&s);
    check(s.pipes_gfx == 8 && s.pipes_compute == 4 && s.prewarm_made == 21 && s.prewarm_left == 3 &&
              s.pipeline_wait_hits == 13,
          "second runtime snapshot sets the cumulative fields");
    check(s.draws_per_frame == 60 && s.dispatches_per_frame == 4, "draws and dispatches are frame deltas");
    /* a counter below the previous one clamps to 0 */
    runtime.draws = 50;
    runtime.dispatches = 9;
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, NULL, NULL, &runtime);
    debug_stats_get(&s);
    check(s.draws_per_frame == 0 && s.dispatches_per_frame == 0, "draws and dispatches clamp an underflow to 0");
    /* a NULL snapshot keeps the last runtime values */
    now += 10000000ull;
    debug_stats_frame(now, 0, 25, 9, NULL, NULL, NULL);
    debug_stats_get(&s);
    check(s.pipes_gfx == 8 && s.pipes_compute == 4 && s.prewarm_made == 21 && s.prewarm_left == 3 &&
              s.pipeline_wait_hits == 13 && s.draws_per_frame == 0 && s.dispatches_per_frame == 0,
          "NULL runtime snapshot keeps the last values");
    check(!strcmp(s.commit, "test"), "commit is the test one");
    /* 60 frames with a 10 ms wait delta each: the mean is 10 ms/f, the latest is unchanged */
    uint64_t wait_ms = 25;
    for (i = 0; i < 60; ++i) {
        wait_ms += 10;
        now += 10000000ull;
        debug_stats_frame(now, 0, wait_ms, 9, NULL, NULL, NULL);
    }
    debug_stats_get(&s);
    check(float_near(s.pipeline_wait_ms_avg, 10.0f), "pipeline_wait_ms_avg is the 60-frame mean");
    check(s.pipeline_wait_ms == 10.0f, "pipeline_wait_ms is still the latest frame's delta");
}

int main(void) {
    test_lows();
    test_cpu_percent();
    test_commit_mb();
    test_vram_converters();
    test_vram_other_mb();
    test_transfer_converters();
    test_runtime_delta();
    test_upload_rate();
    test_stats();
    puts("debug_stats: ok");
    return 0;
}

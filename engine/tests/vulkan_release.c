/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Deterministic queue scheduling: real release/writeback code, fake completed GPU
   submissions. No Vulkan device or worker timing is needed to expose recursion,
   decreasing gates, physical aliases, and remapping order. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "nx/gpu/gpu.h"
#include "nx/runtime/platform/plat.h"
#define SNX_VK_H
#define VK_NULL_HANDLE 0
void vk_result_begin(void);
void vk_result_end(void);
int vk_result_landing(void);
void vk_lock(void);
void vk_unlock(void);
void vk_release_events(void);
void vk_compute_land_through(u64);
void vk_land_through(u64);
void vk_land_through_release(u64);
void vk_wait_submit(u64);
void vk_compute_wait(u64);
void vk_gfx_image_land(void);
void vk_gfx_image_put_aside(void);
void vk_rt_publish_linear(void);
int vk_gfx_image_in_flight(int unsubmitted);
u64 vk_compute_put_aside(void);
int vk_buf_pending_any(void);
int vk_buf_pending(u64, u64);
int vk_compute_pending(u64, u64);
int vk_gfx_image_pending(u64, u64);
int vk_buf_pending_unsubmitted(void);
void vk_submit(u64, u64, u64);
u64 vk_last_submit(void);
u64 vk_submit_number(void);
void vk_submit_progress(u64*, u64*);
void vk_rt_before_write(u64, u64);
u64 vk_query_value(u32, u64, u64);
#define VK_PRED_EQUAL 0x80000000u
#define VK_QUERY_COUNTERS 8
enum { VK_PRED_PREV_NONE, VK_PRED_PREV_ZERO, VK_PRED_PREV_NONZERO, VK_PRED_PREV_SLOT };
int vk_query_pred_ok(void);
int vk_query_pred_job(u32, u64, u64, u64, int, u32, u32*);
int vk_query_pred_flush(void);
void vk_query_pred_hold(u32);
void vk_query_pred_drop(u32);
int vk_render_predicate(u64 a, int equal, u32* pred);
void vk_render_predicate_drop(u32 pred);
static u64 g_vk_drawn; /* vk.h is stood in: release.c reads the draw count with the probes (PERF-33) */
/* the read probe is off here: writeback.c's runtime bracket still compiles and does nothing */
int g_readwatch_on = 0;
void readwatch_runtime_begin(uint64_t addr, uint64_t size) { (void)addr; (void)size; }
void readwatch_runtime_end(uint64_t addr, uint64_t size) { (void)addr; (void)size; }
#include "nx/gpu/vk/release.c"
#include "nx/gpu/vk/writeback.c"

int g_gpu_releases;
static unsigned lock_depth, landing_calls, payload_writes, submits, query_reads, events_signaled;
static int events_due;
static u64 next_compute, next_graphics = 1, waited_compute, waited_graphics;
static int pending, unsubmitted, landing_probe, other_pending;
static u32 completed[128];
static u8 memory[0x8000];
/* the guest address space is that memory: vk_write_changed refuses to compare bytes inside it */
u8* g_mem = memory;
u64 g_as_size = sizeof memory;
static u64 mapping = 4096;
static int writeback_direct;
void pm_lock(PMutex* m) { (void)m; }
void pm_unlock(PMutex* m) { (void)m; }
u64 plat_ns(void) { return 0; } /* release.c times its holds only with SNX_ARCEUS_PERF_TIMES */
void pc_init(PCond* c) { (void)c; }
void pc_broadcast(PCond* c) { (void)c; }
int pc_wait(PCond* c, PMutex* m, i64 n) {
    (void)c;
    (void)m;
    (void)n;
    abort();
}
int plat_thread(PThreadFn fn, void* arg, size_t stack) {
    (void)fn;
    (void)arg;
    (void)stack;
    return 0;
}
void fatal(const char* fmt, ...) {
    (void)fmt;
    abort();
}
void logf_(int level, const char* fmt, ...) {
    (void)level;
    (void)fmt;
}
void vk_lock(void) { lock_depth++; }
/* as device.c's: the outermost unlock signals the event slots the releases under it reached */
void vk_unlock(void) {
    assert(lock_depth);
    if (!--lock_depth) vk_release_events();
}
/* check_release_walks' GPU pages 0x100000 to 0x140000: each page's guest page, 0 for an unmapped one */
#define WALK_PAGES 64
static u64 walk_map[WALK_PAGES];
static int walk_on;
u64 gmmu_translate(u64 address) {
    if (walk_on) {
        u64 p = (address >> 12) - 0x100;
        return address >= 0x100000 && p < WALK_PAGES && walk_map[p] ? (walk_map[p] << 12) + (address & 4095) : 0;
    }
    if (address >= 0x10000 && address < 0x11000) return mapping + (address & 4095);
    if (address >= 0x20000 && address < 0x21000) return 4096 + (address & 4095);
    if (address >= 0x30004 && address < 0x38000) return address - 0x30000; /* all of memory, for the index's homes */
    return 0;
}
/* the queued payloads' page index (pending_pages.c) translates runs of contiguous pages */
u64 gmmu_run(u64 gva, u64 max, u64* cpu) {
    u64 n, first = gmmu_translate(gva);
    if (!max || !first) return 0;
    *cpu = first;
    n = 0x1000 - (gva & 0xFFF);
    while (n < max && gmmu_translate(gva + n) == first + n) n += 0x1000;
    return n < max ? n : max;
}
/* nvdrv.c's index of mappings by guest address, by brute force over the pages above (the middle of each, as the last
   range starts a few bytes in): each GPU page showing guest bytes of [cpu, cpu + size), clipped to them */
void gmmu_aliases(u64 cpu, u64 size, void (*fn)(void* ctx, u64 gva, u64 n), void* ctx) {
    for (u64 p = 0; p < 0x40; p++) {
        u64 c = gmmu_translate((p << 12) + 0x800) & ~0xFFFull, a = c > cpu ? c : cpu;
        u64 b = c + 0x1000 < cpu + size ? c + 0x1000 : cpu + size;
        if (gmmu_translate((p << 12) + 0x800) && a < b) fn(ctx, (p << 12) + (a - c), b - a);
    }
}
void gmmu_pieces(u64 gva, u64 size, void (*fn)(void* ctx, u64 gva, u64 cpu, u64 n), void* ctx) {
    for (u64 p = gva >> 12; p <= (gva + size - 1) >> 12 && p < 0x40; p++)
        if (gmmu_translate((p << 12) + 0x800)) fn(ctx, p << 12, gmmu_translate((p << 12) + 0x800) & ~0xFFFull, 0x1000);
}
u32 syncpt_read(u32 id) { return id < 128 ? completed[id] : 0; }
/* under vk_lock, so the events it reaches wait for vk_unlock (memory/own.c's traps are answered under vk_lock) */
void syncpt_add_quiet(u32 id, u32 n) {
    assert(lock_depth && vk_result_landing());
    completed[id] += n;
    events_due = 1;
}
/* nvdrv.c's: signals with no vk_lock held, what was due since the last call */
void syncpt_events(void) {
    assert(!lock_depth);
    if (!events_due) return;
    events_due = 0;
    events_signaled++;
}
/* gmem_write's three steps, as gpu.c makes it of them: perform calls them one by one with the probes on (PERF-32) */
static unsigned hook_calls, written_calls;
void gmem_before_write(u64 address, u64 size) {
    assert(lock_depth && vk_result_landing());
    hook_calls++;
    vk_release_need(address, size); /* the real memory layer reenters here */
}
int g_own_any; /* memory/own.c's: a range owned (PERF-36G counts the holds that find one) */
/* PERF-36G: the hold phases release_through's parts ran in, a bit each (only set with the probes) */
static unsigned phase_compute, phase_graphics, phase_write;
void gmem_write_raw(u64 address, const void* data, u64 size) {
    phase_write |= 1u << g_vk_hold_phase; /* every guest write, a payload's included */
    u64 physical = gmmu_translate(address);
    assert(physical && physical + size <= sizeof memory);
    memcpy(memory + physical, data, size);
    payload_writes++;
}
void gpu_mem_written(u64 address, u64 size) {
    (void)address, (void)size;
    written_calls++;
}
int gmem_write(u64 address, const void* data, u64 size) {
    gmem_before_write(address, size);
    gmem_write_raw(address, data, size);
    gpu_mem_written(address, size);
    return 1;
}
u8* gmem_ptr(u64 address, u64 size) {
    (void)size;
    return writeback_direct ? memory + gmmu_translate(address) : NULL;
}
int gmem_read(u64 address, void* data, u64 size) {
    vk_release_need(address, size);
    memcpy(data, memory + gmmu_translate(address), size);
    return 1;
}
void gpu_mem_written_shader(u64 address, u64 size) {
    (void)address;
    (void)size;
}
static u8 landed[200]; /* PERF-23: the bytes from 0x31000 writeback reported to the record as written */
static unsigned landed_calls;
void gpu_mem_landed(u64 address, u64 size) {
    landed_calls++;
    for (u64 i = address; i < address + size; i++)
        if (i >= 0x31000 && i < 0x31000 + sizeof landed) landed[i - 0x31000] = 1;
}
void vk_rt_before_write(u64 address, u64 size) {
    (void)address;
    (void)size;
}
void vk_compute_land_through(u64 gate) {
    phase_compute |= 1u << g_vk_hold_phase;
    assert(lock_depth && vk_result_landing());
    assert(waited_compute >= gate);
    landing_calls++;
    if (landing_probe) {
        landing_probe = 0;
        u8 original = 0, result = 7;
        vk_write_changed(0x10000, &result, &original, 1);
        assert(completed[3] == 0); /* release follows all output reconciliation */
    }
}
void vk_land_through(u64 gate) {
    phase_graphics |= 1u << g_vk_hold_phase;
    assert(waited_graphics >= gate);
}
void vk_land_through_release(u64 gate) {
    phase_graphics |= 1u << g_vk_hold_phase;
    assert(waited_graphics >= gate);
}
void vk_wait_submit(u64 gate) {
    if (gate > waited_graphics) waited_graphics = gate;
}
void vk_compute_wait(u64 gate) {
    if (gate > waited_compute) waited_compute = gate;
}
void vk_gfx_image_land(void) {}
void vk_gfx_image_put_aside(void) {}
void vk_rt_publish_linear(void) {}
int vk_gfx_image_in_flight(int unsubmitted) {
    (void)unsubmitted;
    return 0;
}
u64 vk_compute_put_aside(void) {
    u64 value = next_compute;
    next_compute = 0;
    return value;
}
int vk_buf_pending_any(void) { return pending; }
/* another storage result pending over the range read (vk_release_read waits for it instead) */
int vk_compute_pending(u64 a, u64 n) {
    (void)a;
    (void)n;
    return other_pending;
}
int vk_buf_pending(u64 a, u64 n) {
    (void)a;
    (void)n;
    return 0;
}
int vk_gfx_image_pending(u64 a, u64 n) {
    (void)a;
    (void)n;
    return 0;
}
void gmem_read_raw(u64 address, void* data, u64 size) { memcpy(data, memory + gmmu_translate(address), size); }
int vk_buf_pending_unsubmitted(void) { return unsubmitted; }
/* a submit: what was recorded becomes the last submission */
void vk_submit(u64 a, u64 b, u64 c) {
    (void)a;
    (void)b;
    (void)c;
    submits++;
    next_graphics++;
}
/* a made-up count of query.c's counter 3's segments, read under the lock when a report is performed */
u64 vk_query_value(u32 counter, u64 first, u64 end) {
    assert(lock_depth && !vk_result_landing() && counter == 3);
    query_reads++;
    return (end - first) * 100 + first;
}
/* render enable predicates (query.c): a report of segments [first, end) gets slot first when its count isn't known,
   else the count's zeroness comes from job_known */
static int job_known = 2;
static unsigned pred_flushes;
static u32 pred_refs[64];
int vk_query_pred_ok(void) { return 1; }
int vk_query_pred_job(u32 counter, u64 first, u64 end, u64 prev_end, int prev, u32 prev_slot, u32* slot) {
    (void)prev_end;
    (void)prev_slot;
    assert(lock_depth && counter == 3 && end > first && first < 64 && prev == VK_PRED_PREV_NONE);
    if (job_known != 2) return job_known;
    pred_refs[first] = 1;
    *slot = (u32)first;
    return 2;
}
int vk_query_pred_flush(void) {
    assert(lock_depth);
    pred_flushes++;
    return 1;
}
void vk_query_pred_hold(u32 slot) { pred_refs[slot]++; }
void vk_query_pred_drop(u32 slot) {
    assert(pred_refs[slot]);
    pred_refs[slot]--;
}
u64 vk_last_submit(void) { return next_graphics; }
u64 vk_submit_number(void) { return next_graphics + 1; }
void vk_submit_progress(u64* submitted, u64* done) {
    *submitted = next_graphics;
    *done = 0;
}
int gpu_on_gpu_thread(void) { return 1; }
/* SNX_ARCEUS_PERF_TIMES' tail through the real queue: an increment no work holds starts it when armed, is performed
   at the stream's end, and the game's wake closes it (the clock is 0 here, so only the counts are checked) */
static void check_tail(void) {
    g_perf_times = 1;
    pending = 0;
    perf_tail_arm(&g_perf);
    vk_release_incr(7);
    const PerfTail* t = &g_perf.tail[0];
    assert(t->armed && !t->gate && t->seq == g_rhead - 1 && !t->t_incr);
    vk_release_incr(8); /* not armed: no tail */
    assert(g_perf.tail_next == 1);
    vk_release_submit();
    assert(t->t_incr && t->t_free && t->closes == 1 && g_rhead == g_rtail);
    perf_tail_woke(&g_perf, 5);
    assert(!t->armed && g_perf.site[PT_TAIL_INCR].count == 1 && g_perf.site[PT_TAIL_WAKE].count == 1);
    assert(g_perf.count[PC_TAIL_UNGATED] == 1 && !g_perf.site[PT_TAIL_SUBMIT].count && !g_perf.count[PC_TAIL_PARTIAL]);
    g_perf_times = 0;
}

/* Compare both mapping paths against the byte merge rule, including chunk
 * boundaries, dense writes, unchanged output and intervening CPU writes.
 */
static void check_writeback_merge(void)
{
	u8 original[4099], result[4099], current[4099], expected[4099];
	u32 state = 0x734fd21u;
	const u32 lengths[] = {0, 1, 7, 8, 9, 1023, 1024, 1025, 2049, 4099};

	mapping = 4096;
	for (int direct = 0; direct < 2; direct++) {
		writeback_direct = direct;
		for (u32 pass = 0; pass < 32; pass++) {
			for (u32 i = 0; i < sizeof original; i++) {
				state = state * 1664525u + 1013904223u;
				original[i] = (u8)(state >> 24);
				result[i] = pass == 0 || (state & 3) ? original[i] : (u8)(original[i] ^ 0x5a);
				current[i] = state & 8 ? original[i] : (u8)(original[i] ^ 0xa5);
				if (pass == 1) result[i] = (u8)(original[i] ^ 0xff);
				expected[i] = result[i] != original[i] && current[i] == original[i]
					      ? result[i] : current[i];
			}
			for (u32 k = 0; k < sizeof lengths / sizeof *lengths; k++) {
				u32 n = lengths[k];

				memcpy(memory + mapping, current, sizeof current);
				vk_lock();
				vk_write_changed(0x31000, result, original, n);
				vk_unlock();
				assert(!memcmp(memory + mapping, expected, n));
				assert(!memcmp(memory + mapping + n, current + n, sizeof current - n));
				assert(!vk_result_landing());
			}
		}
	}
	writeback_direct = 0;
}

/* SNX_ARCEUS_PERF_TIMES (PERF-23, reviewer 20:18): a result's changed bytes reach the record as written, byte 7 of
   the first 64-byte step and byte 128 in the tail, by the byte loop, landing_runs and, where the CPU has AVX-512BW,
   landing_masked's step, through both mapping paths. Its unchanged bytes don't, nor anything with the switch unset */
static void check_landed_record(void) {
    u8 original[130] = {0}, result[130] = {0};
    result[7] = 1, result[128] = 2;
    mapping = 4096;
    for (int direct = 0; direct < 2; direct++)
        for (int level = 0; level < 3; level++) {
            writeback_direct = direct;
            g_perf_landing = level ? 3 : 0;
            g_landing_masked = level == 2 && landing_masked_supported();
            for (int on = 0; on < 3; on++) { /* PERF_TIMES unset, 1, 2: the record as written only at 2 */
                g_perf_times = on;
                memset(memory + mapping, 0, sizeof original);
                memset(landed, 0, sizeof landed);
                landed_calls = 0;
                vk_lock();
                vk_write_changed(0x31000, result, original, sizeof original);
                vk_unlock();
                assert(memory[mapping + 7] == 1 && memory[mapping + 128] == 2);
                if (on < 2) {
                    assert(!landed_calls);
                    continue;
                }
                for (unsigned i = 0; i < sizeof landed; i++) assert(landed[i] == (i == 7 || i == 128));
            }
        }
    g_perf_times = 0, g_perf_landing = 0, g_landing_masked = 0, writeback_direct = 0;
}

/* SNX_ARCEUS_PERF_STORAGE's queue walks against the old ones on random mappings: guest pages 1 to 7 behind 64 GPU
   pages, so GPU pages alias often, a quarter unmapped. Each queue is searched by several ranges, some long enough to
   take release_overlaps itself (more runs than QueryRuns holds). Every answer must be the old walk's: each overlap,
   release_match's latest match with its gate and cgate, and vk_release_read's state */
static u32 walk_rand(u32* s) {
    *s = *s * 1103515245u + 12345u;
    return *s >> 8;
}
static void check_release_walks(void) {
    u32 seed = 0x5eed1234u;
    u64 tail0 = g_rtail, head0 = g_rhead;
    unsigned many_one = 0, one_many = 0, latest_not_first = 0, overflowed = 0, matched = 0;
    walk_on = 1;
    for (int trial = 0; trial < 4000; trial++) {
        for (int p = 0; p < WALK_PAGES; p++) walk_map[p] = walk_rand(&seed) % 4 ? 1 + walk_rand(&seed) % 7 : 0;
        u32 n = walk_rand(&seed) % 40;
        g_rtail = g_rhead = walk_rand(&seed) % (3 * RQ_N); /* a queue that wraps */
        u64 gate = 0, cgate = 0;
        for (u32 i = 0; i < n; i++) {
            Release* r = &g_rq[g_rhead % RQ_N];
            memset(r, 0, sizeof *r);
            gate += walk_rand(&seed) % 3;
            cgate += walk_rand(&seed) % 2;
            r->gate = gate;
            r->cgate = cgate;
            r->id = walk_rand(&seed) % 4;
            r->samples = walk_rand(&seed) % 5 == 0;
            if (walk_rand(&seed) % 6) { /* a payload, some across a page end, else a syncpoint increment */
                r->len = 4 * (1 + walk_rand(&seed) % 4);
                r->gva = 0x100000 + (walk_rand(&seed) % (WALK_PAGES * 4096 - 16));
            }
            g_rhead++;
        }
        u32 hits_of[40] = {0};
        for (int k = 0; k < 6; k++) {
            u64 len = walk_rand(&seed) % 3 == 0 ? 1 + walk_rand(&seed) % (40 * 4096) : 1 + walk_rand(&seed) % 9000;
            u64 gva = 0x100000 + walk_rand(&seed) % (WALK_PAGES * 4096);
            QueryRuns q;
            query_runs(gva, len, &q);
            overflowed += q.all;
            u32 hits = 0;
            for (u64 i = g_rtail; i < g_rhead; i++) {
                const Release* r = &g_rq[i % RQ_N];
                int old = release_overlaps(r, gva, len);
                assert(old == release_overlaps_runs(r, &q));
                if (old) hits_of[i - g_rtail]++, hits++;
            }
            if (hits >= 2) many_one++;
            u64 g0 = 0, c0 = 0, g1 = 0, c1 = 0;
            int f0 = release_find(gva, len, 0, 0, &g0, &c0), f1 = release_find_runs(gva, len, 0, 0, &g1, &c1);
            assert(f0 == f1 && g0 == g1 && c0 == c1);
            matched += f0;
            /* the latest match is not the first one the old walk met: the newest-first walk had to find it */
            if (hits >= 2) {
                u64 first = 0;
                for (u64 i = g_rtail; i < g_rhead && !first; i++)
                    if (release_overlaps(&g_rq[i % RQ_N], gva, len)) first = i + 1;
                if (g_rq[(first - 1) % RQ_N].gate != g0) latest_not_first++;
            }
            assert(release_read_state(gva, len) == release_read_runs(gva, len));
        }
        for (u32 i = 0; i < n; i++) one_many += hits_of[i] >= 2;
        /* a syncpoint's latest increment, and the latest release of all */
        for (u32 id = 0; id < 4; id++) {
            u64 g0 = 0, c0 = 0, g1 = 0, c1 = 0;
            int f0 = release_find(0, 0, id, 0, &g0, &c0), f1 = release_find_runs(0, 0, id, 0, &g1, &c1);
            assert(f0 == f1 && g0 == g1 && c0 == c1);
        }
        u64 g0 = 0, c0 = 0, g1 = 0, c1 = 0;
        int f0 = release_find(0, 0, 0, 1, &g0, &c0), f1 = release_find_runs(0, 0, 0, 1, &g1, &c1);
        assert(f0 == f1 && g0 == g1 && c0 == c1 && f0 == (n != 0));
    }
    /* the cases the walk had to get right, each met many times */
    assert(many_one > 1000 && one_many > 1000 && latest_not_first > 300 && overflowed > 100 && matched > 3000);
    walk_on = 0;
    g_rtail = tail0;
    g_rhead = head0;
}

int main(void) {
    g_perf_probes = getenv("SNX_TEST_PROBES") != NULL; /* the same checks again with perform's split (PERF-32) */
    if (g_perf_probes) g_perf.sub[0].carry_v = PERF_SUBS; /* slot 0 as in a long run: a gate 0 would show (PERF-33) */
    pending = 1;
    next_compute = 9;
    vk_release_incr(3);
    next_compute = 0; /* older compute work has landed through another read */
    u8 value = 11;
    vk_release_write(0x10000, &value, 1);
    assert(g_rq[1].cgate == 9 && vk_release_value(3) == 1);
    landing_probe = 1;
    vk_release_need(0x20000, 1); /* another GVA names the same backing */
    assert(landing_calls == 1 && completed[3] == 1 && memory[4096] == 11);
    assert(events_signaled == 1 && !events_due); /* the increment's events, at the outermost unlock */
    assert(g_rhead == g_rtail && !g_gpu_releases && !vk_result_landing());
    assert(vk_release_value(3) == 1);
    value = 13;
    vk_release_write(0x10000, &value, 1);
    vk_release_drain(); /* mapping callback must drain before changing backing */
    mapping = 1;
    assert(memory[4096] == 13 && memory[1] == 0);
    pending = 0;
    value = 17;
    /* with no work before it, the release waits only for the stream to stop (the commands after it read guest memory
       first), then goes at once, holding the mapping lock */
    vk_release_write(0x10000, &value, 1);
    assert(memory[1] == 0 && payload_writes == 3 && g_rhead == g_rtail + 1);
    vk_release_submit();
    assert(memory[1] == 17 && payload_writes == 4 && g_rhead == g_rtail);
    pending = 1;
    vk_release_incr(5);
    vk_release_retire(5);
    assert(completed[5] == 1 && g_rhead == g_rtail && events_signaled == 2 && !events_due);
    /* a samples-passed report waits for the submit being recorded even with nothing pending, without submitting it:
       whoever needs it submits, and its count is read when it is performed (the count, then the ticks) */
    pending = 0;
    unsigned before = submits;
    u64 recording = vk_submit_number();
    vk_release_samples(0x10010, 16, 3, 2, 5, 0x77);
    assert(submits == before && g_rhead == g_rtail + 1 && g_rq[g_rtail % RQ_N].gate == recording && !query_reads);
    vk_release_need(0x10010, 16);
    u64 report[2] = {snx_ld_le64(memory + 1 + 0x10), snx_ld_le64(memory + 1 + 0x18)}; /* guest memory's order */
    assert(submits == before + 1 && vk_last_submit() == recording);
    assert(query_reads == 1 && report[0] == 302 && report[1] == 0x77 && g_rhead == g_rtail);
    /* the end of the GPFIFO submission submits it too, and a second stream end has nothing to submit; the count's low
       word alone */
    vk_release_samples(0x10030, 4, 3, 7, 9, 0x99);
    vk_release_submit();
    vk_release_submit();
    assert(submits == before + 2);
    vk_release_drain();
    u32 word = snx_ld_le32(memory + 1 + 0x30);
    assert(query_reads == 2 && word == 207 && memory[1 + 0x34] == 0);
    /* a release after storage results in the submit being recorded waits for that submit the same way, without
       submitting it: the end of the GPFIFO submission does */
    pending = unsubmitted = 1;
    before = submits;
    recording = vk_submit_number();
    vk_release_incr(6);
    assert(submits == before && g_rq[(g_rhead - 1) % RQ_N].gate == recording && completed[6] == 0);
    vk_release_submit();
    assert(submits == before + 1 && vk_last_submit() == recording);
    unsubmitted = 0;
    vk_release_retire(6);
    assert(completed[6] == 1 && g_rhead == g_rtail && events_signaled == 3 && !events_due);
    pending = 0;
    /* a read over queued releases takes their payloads, in their order, without waiting for the work before them or
       writing memory; the same memory through another address, another pending result there or a samples-passed count
       not known yet make it decline, and the caller waits as before */
    mapping = 4096; /* 0x10000 and 0x20000 name the same page */
    pending = 1;
    u64 waited = waited_graphics;
    value = 21;
    vk_release_write(0x10040, &value, 1);
    value = 23;
    vk_release_write(0x10041, &value, 1);
    value = 25;
    vk_release_write(0x10040, &value, 1);
    memory[4096 + 0x42] = 9;
    u8 got[3] = {0};
    assert(vk_release_read(0x10040, got, 3) == 1 && got[0] == 25 && got[1] == 23 && got[2] == 9);
    assert(waited_graphics == waited && memory[4096 + 0x40] == 0 && g_rhead == g_rtail + 3 &&
           g_vk_release_forwards == 1);
    assert(vk_release_read(0x20040, got, 1) == -1);
    other_pending = 1;
    assert(vk_release_read(0x10040, got, 1) == -1 && vk_release_read(0x10060, got, 1) == 0);
    other_pending = 0;
    vk_release_samples(0x10048, 4, 3, 1, 2, 0);
    assert(vk_release_read(0x10048, got, 4) == -1 && vk_release_read(0x10050, got, 1) == 0);
    vk_release_drain();
    assert(memory[4096 + 0x40] == 25 && memory[4096 + 0x41] == 23 && g_rhead == g_rtail);
    /* the render enable's comparison of a count not known yet with a zero 16 bytes on: a predicate for each queued
       report, made in one batch, held by the report until it is performed and by the channel until it lets go; IF_EQUAL
       inverts it. A nonzero other side, or a report not the last over the count, is compared by reading, as before */
    u32 pred = 0;
    memset(memory + 4096 + 0x100, 0, 0x40);
    vk_release_samples(0x10100, 16, 3, 10, 11, 0);
    vk_release_samples(0x10120, 16, 3, 11, 12, 0);
    assert(vk_render_predicate(0x10100, 0, &pred) == 2 && pred == 11 && pred_flushes == 1);
    assert(pred_refs[10] == 2 && pred_refs[11] == 1 && g_rhead == g_rtail + 2);
    assert(vk_render_predicate(0x10120, 1, &pred) == 2 && pred == (12 | VK_PRED_EQUAL) && pred_flushes == 1);
    vk_render_predicate_drop(pred);
    assert(pred_refs[11] == 1);
    memory[4096 + 0x130] = 1; /* the other side isn't zero */
    assert(vk_render_predicate(0x10120, 0, &pred) == -1);
    memory[4096 + 0x130] = 0;
    value = 3; /* a later write over the count */
    vk_release_write(0x10104, &value, 1);
    assert(vk_render_predicate(0x10100, 0, &pred) == -1);
    vk_release_drain();
    assert(pred_refs[10] == 1 && pred_refs[11] == 0 && g_rhead == g_rtail); /* the channel still holds slot 10 */
    vk_render_predicate_drop(11);
    assert(pred_refs[10] == 0);
    job_known = 0; /* a count known to be zero: IF_EQUAL draws, IF_NOT_EQUAL doesn't, without a predicate */
    vk_release_samples(0x10140, 16, 3, 13, 14, 0);
    assert(vk_render_predicate(0x10140, 1, &pred) == 1 && vk_render_predicate(0x10140, 0, &pred) == 0);
    vk_release_drain();
    /* two words of one home in the payloads' index (guest 0x1100 and 0x7ab4): the second goes in the slot after it,
       and moves back to its home when the older is performed, still found there */
    u32 word4 = 5;
    vk_release_write(0x10100, &word4, 4);
    u64 seq_a = g_rhead - 1;
    vk_submit(0, 0, 0); /* the second waits for a later submit, so the first is performed alone */
    vk_release_write(0x37ab4, &word4, 4);
    u64 seq_b = g_rhead - 1;
    u32 home = rix_home(0x1100);
    assert(home == rix_home(0x7ab4) && !g_rodd);
    assert(g_rix[home].word == 0x1100 && g_rix[home].seq == seq_a && g_rix[(home + 1) & (RIX_N - 1)].word == 0x7ab4);
    assert(count_queued(0x10100) == -2 && count_queued(0x37ab4) == -2); /* queued, though not samples counts */
    vk_release_need(0x10100, 4);
    assert(g_rtail == seq_b && g_rix[home].word == 0x7ab4 && g_rix[home].seq == seq_b && g_rix[home].n == 1);
    assert(!g_rix[(home + 1) & (RIX_N - 1)].word && count_queued(0x10100) == -1 && count_queued(0x37ab4) == -2);
    /* the slot it left holds no count: a word of that home (guest 0x5254) queued there goes when it is performed */
    assert(rix_home(0x5254) == ((home + 1) & (RIX_N - 1)) && !g_rix[(home + 1) & (RIX_N - 1)].n);
    vk_release_write(0x35254, &word4, 4);
    assert(g_rix[(home + 1) & (RIX_N - 1)].word == 0x5254 && g_rix[(home + 1) & (RIX_N - 1)].n == 1);
    vk_release_drain();
    assert(!g_rix[home].word && !g_rix[(home + 1) & (RIX_N - 1)].word && count_queued(0x37ab4) == -1);
    assert(lock_depth == 0 && events_signaled == 3 && !events_due); /* payload writes signal nothing */
	check_writeback_merge();
    check_landed_record();
    check_release_walks();
    check_tail();
    assert(hook_calls == payload_writes && written_calls == payload_writes); /* each copy has both, split or not */
    if (g_perf_probes) { /* each payload write noted its three steps once each, and the samples reports' sums */
        char line[PERF_COPIES_LINE];
        perf_waits_line(&g_perf_waits, 1, line, sizeof line);
        const char *h = strstr(line, " other.hooks="), *c = strstr(line, " other.copy="),
                   *w = strstr(line, " other.written=");
        assert(h && c && w && strstr(line, " other.query="));
        const double nh = atof(h + 13), nc = atof(c + 12), nw = atof(w + 15);
        assert(nh >= 1 && nh == nc && nc == nw && nc < payload_writes); /* the landings write without the split */
        perf_handoff_line(&g_perf_handoff, 1, line, sizeof line); /* PERF-33: every gated release was registered */
        assert(strstr(line, " unregistered=0 "));
    }
    /* PERF-36G: with the probes the hold's parts ran in their phases, and the phase is given back after each hold.
       Without them the phase is never written */
    const unsigned c = 1u << (g_perf_probes ? VKH_COMPUTE : VKH_OTHER), g = 1u << (g_perf_probes ? VKH_GRAPHICS : 0);
    assert(phase_compute == c && (phase_graphics & g) && (phase_write & (1u << (g_perf_probes ? VKH_RELEASES : 0))));
    assert(g_perf_probes || (phase_graphics == 1 && phase_write == 1));
    assert(g_vk_hold_phase == VKH_OTHER);
    /* and the holds counted with the probes only, those that find a range owned apart */
    const u64 holds = g_perf_vkx.holds;
    assert(g_perf_probes ? holds && !g_perf_vkx.holds_owned : !holds);
    g_own_any = 1;
    value = 23;
    vk_release_write(0x10000, &value, 1);
    vk_release_drain();
    g_own_any = 0;
    assert(g_perf_probes ? g_perf_vkx.holds > holds && g_perf_vkx.holds_owned == g_perf_vkx.holds - holds
                         : !g_perf_vkx.holds && !g_perf_vkx.holds_owned);
    return 0;
}

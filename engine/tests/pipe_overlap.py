# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the NXAevora contributors
"""Exercise the present dispatch, parser and platform query caps without a GPU."""
from pathlib import Path
import subprocess
import sys
import tempfile

src = Path(__file__).resolve().parents[1] / "src"
gpu = src / "nx/gpu"
nvn = (gpu / "nvn/nvn_native.c").read_text()
prof = (gpu / "vk/gpuprof.c").read_text()
main = (src / "nx/runtime/main.c").read_text()
frame = nvn[nvn.index("static void frame_end("):nvn.index("static int frame_show(")]
cap = prof[prof.rindex("#ifdef __APPLE__", 0, prof.index("#define GP_QUERIES")):]
cap = cap[:cap.index("#endif") + 6]
start = main.index("static const char* apple_perf_env(")
helper = main[start:main.index("\n}", start) + 2]
parse = main[main.index("        int overlap_bad;"):main.index("        int submit_us_bad;")]


def function(path, signature):
    text = (gpu / path).read_text()
    start = text.index(signature)
    return text[start:text.index("\n}", start) + 2]


writes = "\n".join([function("vk/renderer.c", "static void vkr_before_write("),
                    function("gpu.c", "void gmem_before_write("),
                    function("gpu.c", "int gmem_write_raw_if_changed("),
                    function("gpu.c", "int gmem_write_by("),
                    function("gpu.c", "int gmem_write(")])
reads = "\n".join([function("gpu.c", "static void gmem_asagiri_read("),
                   function("gpu.c", "static void gmem_need_legacy("),
                   function("gpu.c", "void gmem_need("),
                   function("gpu.c", "int gmem_read(")])
code = r'''
#include <assert.h>
#include <string.h>
#include "nx/gpu/vk/pipe_overlap.h"
#include "nx/gpu/vk/vcache.h"
#undef __APPLE__
''' + cap + r'''
_Static_assert(GP_QUERIES == 8192, "desktop");
#undef GP_QUERIES
#define __APPLE__ 1
''' + cap + r'''
_Static_assert(GP_QUERIES == 4096, "Metal");
typedef unsigned u32;
typedef struct { u32 id; } Channel;
typedef struct { Channel *channel; int kind; } FrameJob;
enum { NVN_FRAME_FLUSH, NVN_FRAME_PRESENT };
static int g_perf_overlap, g_perf_pipe_overlap, g_perf_times, warnings, calls, handled, steps;
static const char *env_value;
#define WARN(...) (++warnings)
#define getenv(key) (assert(!strcmp(key, "SNX_ARCEUS_PIPE_OVERLAP")), env_value)
#undef __APPLE__
#if TEST_APPLE
#define __APPLE__ 1
#endif
''' + helper + r'''
static void configure(void) {
''' + parse + r'''
}
#define perf_tail_arm(...) ((void)0)
#define perf_sub_frame_end(...) ((void)0)
static void r3d_const_flush(Channel *ch) { assert(ch->id == 7 && steps++ == 0); }
static void r3d_pending_flush(void) { assert(steps++ == 1); }
static void gpu_stream_incr(u32 id) { assert(id == 7 && steps++ == 2); }
static void end(void) { assert(steps++ == 3); }
static void run(int on) { assert(!on && steps++ == 4); }
static int overlap(u32 id) {
    assert(id == 7 && steps == 2);
    calls++;
    if (handled) steps += 2;
    return handled;
}
typedef uint64_t u64;
typedef uint8_t u8;
static int g_perf_probes, needs, overwrites;
static void (*g_gpu_before_write)(u64, u64, int);
static int g_cs_any, g_gfx_any, g_gfx_held_any, g_gfx_img_any, g_gpu_releases;
static int mock_mem_pending_result = 1, mock_release_read_result;
static int mock_cs_need_calls, mock_gfx_need_calls, mock_release_need_calls, mock_release_read_calls;
static int mem_pending(u64 gva, u64 size) {
    (void)gva;
    (void)size;
    return mock_mem_pending_result;
}
static void mock_cs_mem_need(u64 gva, u64 size) {
    (void)gva;
    (void)size;
    mock_cs_need_calls++;
}
static void mock_gfx_mem_need(u64 gva, u64 size) {
    (void)gva;
    (void)size;
    mock_gfx_need_calls++;
}
static void mock_release_need(u64 gva, u64 size) {
    (void)gva;
    (void)size;
    mock_release_need_calls++;
}
static int mock_release_read(u64 gva, void* dst, u64 size) {
    (void)gva;
    if (dst && size) memset(dst, 0, (size_t)size);
    mock_release_read_calls++;
    return mock_release_read_result;
}
static void gmem_read_raw(u64 gva, void* dst, u64 size) {
    (void)gva;
    if (dst && size) memset(dst, 0, (size_t)size);
}
static int vk_depth;
static void nvn_asagiri_range_flush_deferred(void);
static int vk_lock_depth(void) { return vk_depth; }
static void mock_vk_lock(void) { vk_depth++; }
static void mock_vk_unlock(void) {
    assert(vk_depth > 0);
    if (!--vk_depth) nvn_asagiri_range_flush_deferred();
}
#define vk_lock() mock_vk_lock()
#define vk_unlock() mock_vk_unlock()
static struct { int (*stream_incr_overlap)(u32); void (*stream_end)(void); void (*stream_run)(int);
                int (*mem_pending)(u64, u64); void (*cs_mem_need)(u64, u64); void (*gfx_mem_need)(u64, u64);
                void (*release_need)(u64, u64); int (*release_read)(u64, void*, u64); }
    renderer = {overlap, end, run, NULL, mock_cs_mem_need, mock_gfx_mem_need, mock_release_need, mock_release_read},
    *g_renderer = &renderer;
static int g_perf_vcache, vcache_writes;
static void vk_vcache_before_write(u64 a, u64 n) {
    assert(vk_depth > 0 && a == 8 && (n == 4 || !n));
    assert(vcache_writes == needs + overwrites);
    vcache_writes++;
}
#define before_write_note(...) ((void)0)
#define vk_release_before_write(a,n) (assert((a) == 8 && (n) == 4), overwrites++)
#define vk_release_need(a,n) (assert((a) == 8 && (n) == 4), needs++)
#define vk_buf_before_write(...) ((void)0)
#define vk_gfx_image_mem_need(...) ((void)0)
#define vk_gfx_image_land() ((void)0)
#define vk_compute_before_write(...) ((void)0)
#define vk_rt_before_write(...) ((void)0)
typedef enum { GPU_WRITER_OTHER } GpuWriter;
#define gpu_mem_written_by(a,n,who) assert((who) == GPU_WRITER_OTHER)
enum { ASAGIRI_READ = 1, ASAGIRI_WRITE, ASAGIRI_READ_ALL, ASAGIRI_WRITE_ALL };
typedef struct { int kind; u64 addr; u64 len; } AsagiriEvent;
enum { ASAGIRI_EVENT_MAX = 64 };
static AsagiriEvent asagiri_events[ASAGIRI_EVENT_MAX];
static int asagiri_count;
static AsagiriEvent deferred_events[ASAGIRI_EVENT_MAX];
static int deferred_count;
static void asagiri_reset(void) {
    memset(asagiri_events, 0, sizeof asagiri_events);
    memset(deferred_events, 0, sizeof deferred_events);
    asagiri_count = 0;
    deferred_count = 0;
}
static void asagiri_record(int kind, u64 addr, u64 len) {
    assert(asagiri_count < ASAGIRI_EVENT_MAX);
    asagiri_events[asagiri_count++] = (AsagiriEvent){kind, addr, len};
}
static void defer_record(int kind, u64 addr, u64 len) {
    assert(deferred_count < ASAGIRI_EVENT_MAX);
    deferred_events[deferred_count++] = (AsagiriEvent){kind, addr, len};
}
static void nvn_asagiri_range_need_read(u64 addr, u64 len) {
    asagiri_record(ASAGIRI_READ, addr, len);
}
enum { NVN_ASAGIRI_RB_GMEM_READ = 5 };
static void nvn_asagiri_range_need_read_tagged(u64 addr, u64 len, int caller) {
    (void)caller;
    nvn_asagiri_range_need_read(addr, len);
}
static void nvn_asagiri_range_need_write(u64 addr, u64 len) {
    asagiri_record(ASAGIRI_WRITE, addr, len);
}
static void nvn_asagiri_range_need_read_all(void) {
    asagiri_record(ASAGIRI_READ_ALL, 0, 0);
}
static void nvn_asagiri_range_defer_write(u64 addr, u64 len) {
    defer_record(ASAGIRI_WRITE, addr, len);
}
static void nvn_asagiri_range_defer_write_all(void) {
    defer_record(ASAGIRI_WRITE_ALL, 0, 0);
}
static void nvn_asagiri_range_flush_deferred(void) {
    for (int i = 0; i < deferred_count; i++)
        asagiri_record(deferred_events[i].kind, deferred_events[i].addr, deferred_events[i].len);
    deferred_count = 0;
}
static int mock_copy_runs_calls, mock_copy_before_asagiri;
static int mock_copy_runs(u64 gva, u8* dst, const u8* src, u64 size) {
    (void)gva;
    mock_copy_runs_calls++;
    if (dst && !src && asagiri_count == 0) mock_copy_before_asagiri++;
    if (dst && size) memset(dst, 0, (size_t)size);
    return src != NULL;
}
#define copy_runs(a, d, s, n) mock_copy_runs((a), (d), (s), (n))
#define copy_runs_checked(a, d, s, n, c) ((void)(c), mock_copy_runs((a), (d), (s), (n)))
static int mock_asagiri_active = 1;
static int nvn_asagiri_active(void) { return mock_asagiri_active; }
static int mock_gpu_lock_mine_value;
static int mock_gpu_lock_mine(void) { return mock_gpu_lock_mine_value; }
static int (*gpu_lock_mine)(void) = mock_gpu_lock_mine;
#define LOG_LIMIT(n, ...) ((void)0)
''' + writes + "\n" + reads + frame + r'''
int main(void) {
    const char *inputs[] = {NULL, "0", "1", "2", "3", "4", "5", "6", "7", "", "01", "10", " 1", "1 ", "-1", "8"};
    for (unsigned i = 0; i < sizeof inputs / sizeof *inputs; i++) {
        env_value = inputs[i];
        warnings = 0;
        configure();
        int expected = !i ? (TEST_APPLE ? 6 : 0) : (i <= 8 ? (int)i - 1 : 0);
        assert(g_perf_pipe_overlap == expected && warnings == (i > 8));
    }
    for (int i = 0; i < 64; i++) {
        assert(vk_pipe_overlap_can_fire(i & 1, i & 2, i & 4 ? 7 : 8, 8, i & 8 ? 0 : 1,
                                         i & 16 ? 1ull << 32 : 0, i & 32) == (i == 63));
    }
    for (int mode = 0; mode <= 7; mode++) {
        g_perf_pipe_overlap = mode;
        g_perf_vcache = mode & 3;
        g_gpu_before_write = vkr_before_write;
        vcache_writes = needs = overwrites = 0;
        asagiri_reset();
        gmem_before_write(8, 4); /* span can have holes */
        assert(needs == 1 && !overwrites);
        assert(asagiri_count == 2);
        assert(asagiri_events[0].kind == ASAGIRI_READ && asagiri_events[0].addr == 8 && asagiri_events[0].len == 4);
        assert(asagiri_events[1].kind == ASAGIRI_WRITE && asagiri_events[1].addr == 8 && asagiri_events[1].len == 4);
        assert(!gmem_write(8, &mode, 4));
        assert(asagiri_count == 3);
        assert(asagiri_events[2].kind == ASAGIRI_WRITE && asagiri_events[2].addr == 8 && asagiri_events[2].len == 4);
        assert(!gmem_write_raw_if_changed(8, &mode, 4, NULL));
        assert(vcache_writes == ((mode & 1) ? 3 : 0));
        assert(overwrites == (mode & 2) && needs + overwrites == 3);
        assert(asagiri_count == 4);
        assert(asagiri_events[3].kind == ASAGIRI_WRITE && asagiri_events[3].addr == 8 && asagiri_events[3].len == 4);
        assert(vk_pipe_overlap_can_fire(mode, 1, 0, 8, 0, 1, 1) == (mode & 1));
        assert(vk_pipe_overlap_supersede(mode) == !!(mode & 2));
        assert(!vk_pipe_overlap_slice_now(mode, 0, 99, 100));
        assert(vk_pipe_overlap_slice_now(mode, 0, 100, 100));
        assert(vk_pipe_overlap_slice_now(mode, 1, 100, 100) == !(mode & 4));
        assert(vk_pipe_overlap_slice_now(mode, 1, 799, 100) == !(mode & 4));
        assert(vk_pipe_overlap_slice_now(mode, 1, 800, 100));
    }
    g_perf_vcache = VK_VCACHE_ON;
    for (int overwrite = 0; overwrite <= 1; overwrite++) {
        vcache_writes = needs = overwrites = 0;
        asagiri_reset();
        vkr_before_write(8, 0, overwrite);
        assert(vcache_writes == 1 && !needs && !overwrites);
        assert(asagiri_count == 1 && asagiri_events[0].kind == ASAGIRI_READ_ALL);
    }
    /* vkr_before_write at depth 0 sends at once; at depth >= 1 reads are synchronous and writes defer until the
       outermost vk_unlock. */
    g_perf_vcache = g_perf_pipe_overlap = 0;
    for (int overwrite = 0; overwrite <= 1; overwrite++) {
        for (int locked = 0; locked <= 1; locked++) {
            vk_depth = 0;
            asagiri_reset();
            needs = overwrites = 0;
            if (locked) mock_vk_lock();
            vkr_before_write(8, 4, overwrite);
            const int expected = overwrite ? 1 : 2;
            if (!locked) {
                assert(asagiri_count == expected && deferred_count == 0);
                if (!overwrite) assert(asagiri_events[0].kind == ASAGIRI_READ);
                assert(asagiri_events[expected - 1].kind == ASAGIRI_WRITE);
            } else {
                const int reads = overwrite ? 0 : 1;
                assert(asagiri_count == reads && deferred_count == 1);
                if (!overwrite) assert(asagiri_events[0].kind == ASAGIRI_READ);
                assert(deferred_events[0].kind == ASAGIRI_WRITE);
                assert(vk_lock_depth() == 1);
                mock_vk_unlock();
                assert(vk_lock_depth() == 0 && deferred_count == 0 && asagiri_count == expected);
                if (!overwrite) assert(asagiri_events[0].kind == ASAGIRI_READ);
                assert(asagiri_events[expected - 1].kind == ASAGIRI_WRITE);
            }
        }
    }
    /* Depth 2: reads are synchronous; only the outermost unlock flushes the deferred write. */
    vk_depth = 0;
    asagiri_reset();
    mock_vk_lock();
    mock_vk_lock();
    vkr_before_write(8, 4, 0);
    vkr_before_write(8, 0, 1);
    assert(asagiri_count == 2 && deferred_count == 1);
    mock_vk_unlock();
    assert(vk_lock_depth() == 1 && asagiri_count == 2 && deferred_count == 1);
    mock_vk_unlock();
    assert(vk_lock_depth() == 0 && deferred_count == 0 && asagiri_count == 3);
    assert(asagiri_events[0].kind == ASAGIRI_READ && asagiri_events[0].addr == 8 && asagiri_events[0].len == 4);
    assert(asagiri_events[1].kind == ASAGIRI_READ_ALL);
    assert(asagiri_events[2].kind == ASAGIRI_WRITE && asagiri_events[2].addr == 8 && asagiri_events[2].len == 4);
    /* gmem_read: all three early returns and the fall-through emit one read report, before copy_runs, also when
       the caller holds vk_lock. */
    for (int path = 0; path < 4; path++) {
        for (int locked = 0; locked <= 1; locked++) {
            asagiri_reset();
            mock_copy_runs_calls = mock_copy_before_asagiri = 0;
            g_cs_any = g_gfx_any = g_gfx_held_any = g_gfx_img_any = g_gpu_releases = 0;
            mock_mem_pending_result = 1;
            mock_release_read_result = 0;
            mock_cs_need_calls = mock_gfx_need_calls = mock_release_need_calls = mock_release_read_calls = 0;
            mock_gpu_lock_mine_value = locked;
            mock_asagiri_active = 1;
            if (path == 0) {
                g_cs_any = 1;
                mock_mem_pending_result = 0;
            } else if (path == 1) {
                g_gpu_releases = 1;
                mock_release_read_result = 1;
            } else if (path == 2) {
                g_gpu_releases = 1;
                mock_release_read_result = -1;
            }
            u8 dst[4];
            (void)gmem_read(8, dst, 4);
            if (path == 0 || path == 3)
                assert(mock_copy_runs_calls == 1 && mock_copy_before_asagiri == 0);
            else
                assert(mock_copy_runs_calls == 0 && mock_copy_before_asagiri == 0);
            assert(asagiri_count == 1 && deferred_count == 0);
            assert(asagiri_events[0].kind == ASAGIRI_READ && asagiri_events[0].addr == 8 &&
                   asagiri_events[0].len == 4);
            if (path == 1 || path == 2) assert(mock_release_read_calls == 1);
        }
    }
    Channel ch = {7};
    for (int i = 0; i < 128; i++) {
        g_perf_overlap = !!(i & 64);
        FrameJob job = {&ch, i & 1 ? NVN_FRAME_PRESENT : NVN_FRAME_FLUSH};
        g_perf_pipe_overlap = !!(i & 2) | ((i >> 3) & 6);
        renderer.stream_incr_overlap = i & 4 ? overlap : NULL;
        handled = !!(i & 8);
        steps = calls = 0;
        frame_end(&job);
        assert(steps == 5 && calls == (!g_perf_overlap && (i & 7) == 7));
    }
}
'''
fix2_funcs = "\n".join([function("nvn/nvn_native.c", "static int queue_pool_create(uint64_t size, uint64_t* storage, uint64_t* gpu) {"),
                        function("nvn/nvn_native.c", "static uint64_t memory_pool_va_size("),
                        function("nvn/nvn_native.c", "static void pool_unmap_ranges("),
                        function("nvn/nvn_native.c", "static int pool_record_put("),
                        function("nvn/nvn_native.c", "static void h_memory_pool_finalize("),
                        function("nvn/nvn_native.c", "static int apply_virtual_range("),
                        function("nvn/nvn_native.c", "static int map_virtual_batch("),
                        function("nvn/nvn_native.c", "static void h_memory_pool_map_virtual("),
                        function("nvn/nvn_native.c", "static int dispatch_scratch_get(")])
fix2_code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t u32;
typedef uint64_t u64;
typedef uint8_t u8;
static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)
#define LOG_LIMIT(n, ...) ((void)(n))
#define QUEUE_LOG_LIMIT 1u
#define REPLAY_LOG_LIMIT 1u
#define POOL_MAP_VIRTUAL_LOG_LIMIT 32u
#define BUFFER_INDEX_LOG_LIMIT 8u
#define NVN_POOL_PAGE_SIZE 0x1000u
#define NVN_POOL_VIRTUAL 1u
#define NVN_POOL_VIRTUAL_PAGE_SIZE 0x10000u
#define NVN_DISPATCH_SCRATCH_BYTES NVN_POOL_PAGE_SIZE
#define NVN_POOL_MAP_VIRTUAL_BATCH 4u
#define NVN_POOL_MAP_VIRTUAL_REQUEST_BYTES 0x28u
#define MS_STATIC 0
#define PERM_RW 3
typedef struct PMutex { const char* name; } PMutex;
static PMutex objs_lock = {"objs"}, virtual_map_lock = {"virtual_map"}, dispatch_scratch_lock = {"dispatch"};
static int virtual_depth, objs_depth, dispatch_depth;
enum { LOCK_VIRTUAL = 1, LOCK_OBJS = 2, LOCK_DISPATCH = 3 };
static int lock_events[64], lock_event_count;
static void lock_event(int code) {
    assert(lock_event_count < (int)(sizeof lock_events / sizeof *lock_events));
    lock_events[lock_event_count++] = code;
}
static void pm_lock(PMutex* m) {
    if (m == &virtual_map_lock) { virtual_depth++; lock_event(LOCK_VIRTUAL); }
    else if (m == &objs_lock) { objs_depth++; lock_event(LOCK_OBJS); }
    else if (m == &dispatch_scratch_lock) { dispatch_depth++; lock_event(LOCK_DISPATCH); }
    else assert(0);
}
static void pm_unlock(PMutex* m) {
    if (m == &virtual_map_lock) { assert(virtual_depth > 0); virtual_depth--; }
    else if (m == &objs_lock) { assert(objs_depth > 0); objs_depth--; }
    else if (m == &dispatch_scratch_lock) { assert(dispatch_depth > 0); dispatch_depth--; }
    else assert(0);
}
static void objs_lock_take(void) { pm_lock(&objs_lock); }
typedef enum { NVN_OBJ_NONE = 0, NVN_OBJ_MEMORY_POOL = 1 } NvnObjKind;
typedef struct {
    uint64_t device, storage, size, gpu_address, block_linear_address;
    uint32_t flags, page_count;
    uint64_t* page_cpu;
} MemoryPoolRec;
typedef struct { uint32_t kind, generation; void* data; } NvnObj;
typedef struct NvnObjTab { int dummy; } NvnObjTab;
static NvnObjTab objs;
typedef struct { int used; uint64_t addr; NvnObj obj; } TestObjNode;
static TestObjNode test_nodes[8];
static NvnObj* test_node_obj(uint64_t addr) {
    for (int i = 0; i < 8; i++)
        if (test_nodes[i].used && test_nodes[i].addr == addr) return &test_nodes[i].obj;
    return NULL;
}
static NvnObj* nvn_objtab_find(NvnObjTab* tab, uint64_t addr) { (void)tab; return test_node_obj(addr); }
static NvnObj* nvn_objtab_put(NvnObjTab* tab, uint64_t addr, NvnObjKind kind, size_t size) {
    (void)tab;
    TestObjNode* node = NULL;
    for (int i = 0; i < 8; i++)
        if (test_nodes[i].used && test_nodes[i].addr == addr) node = &test_nodes[i];
    if (!node) {
        for (int i = 0; i < 8; i++)
            if (!test_nodes[i].used) { node = &test_nodes[i]; break; }
        if (!node) return NULL;
        memset(node, 0, sizeof *node);
        node->used = 1;
        node->addr = addr;
        node->obj.generation = 0;
    } else {
        free(node->obj.data);
        node->obj.data = NULL;
    }
    node->obj.kind = (uint32_t)kind;
    node->obj.generation++;
    node->obj.data = calloc(1, size);
    return &node->obj;
}
static int nvn_objtab_remove(NvnObjTab* tab, uint64_t addr) {
    (void)tab;
    for (int i = 0; i < 8; i++) {
        if (test_nodes[i].used && test_nodes[i].addr == addr) {
            free(test_nodes[i].obj.data);
            memset(&test_nodes[i], 0, sizeof test_nodes[i]);
            return 1;
        }
    }
    return 0;
}
static const MemoryPoolRec* known_record(uint64_t addr, NvnObjKind kind) {
    NvnObj* o = test_node_obj(addr);
    return o && o->kind == (uint32_t)kind ? o->data : NULL;
}
static int nvn_pool_range_fits(uint64_t size, uint64_t offset, uint64_t length) {
    return offset <= size && length <= size - offset;
}
typedef struct {
    uint64_t physical_pool, physical_offset, virtual_offset, size;
    uint32_t flags;
} NvnMapVirtualRequest;
typedef struct {
    uint64_t virtual_base, physical_base, physical_pool, physical_offset, size;
    uint32_t pages;
} NvnMapVirtualRange;
enum { NVN_MAP_VIRTUAL_OK = 0, NVN_MAP_VIRTUAL_SKIP = 1 };
typedef int NvnMapVirtualResult;
static uint8_t test_request_mem[0x100];
static uint64_t gr64(uint64_t at) {
    uint64_t v = 0;
    assert(at + 8u <= sizeof test_request_mem);
    memcpy(&v, test_request_mem + at, sizeof v);
    return v;
}
static uint32_t gr32(uint64_t at) {
    uint32_t v = 0;
    assert(at + 4u <= sizeof test_request_mem);
    memcpy(&v, test_request_mem + at, sizeof v);
    return v;
}
static u32 nvn_pool_map_virtual_batch(u32 count, u32 done) { return done < count ? 1u : 0u; }
static int native_guest_readable(u64 addr, u64 size) { (void)addr; (void)size; return 1; }
static NvnMapVirtualResult nvn_memory_pool_map_virtual_range(const NvnMapVirtualRequest* request, u64 pool_gpu,
                                                             u64 pool_size, NvnMapVirtualRange* out) {
    (void)pool_size;
    memset(out, 0, sizeof *out);
    if (!request || !request->physical_pool) {
        out->virtual_base = pool_gpu + (request ? request->virtual_offset : 0);
        out->size = request ? request->size : 0;
        out->pages = (uint32_t)(out->size / NVN_POOL_VIRTUAL_PAGE_SIZE);
        return NVN_MAP_VIRTUAL_OK;
    }
    out->physical_pool = request->physical_pool;
    out->physical_offset = request->physical_offset;
    out->virtual_base = pool_gpu + request->virtual_offset;
    out->size = request->size;
    out->pages = (uint32_t)(request->size / NVN_POOL_VIRTUAL_PAGE_SIZE);
    return NVN_MAP_VIRTUAL_OK;
}
/* ------------------------------------------------------------ GPU, object and Asagiri mocks */
typedef struct NvnBufferIndexMap { int dummy; } NvnBufferIndexMap;
static NvnBufferIndexMap buffer_index_map;
static int nvn_buffer_index_pool_set(NvnBufferIndexMap* map, u64 pool, u32 generation, u64 gpu, u64 size) {
    (void)map; (void)pool; (void)generation; (void)gpu; (void)size;
    return 1;
}
static void objs_epoch_bump(void) {}
static void nvn_objtab_seq_begin(NvnObjTab* tab) { (void)tab; }
static void nvn_objtab_seq_end(NvnObjTab* tab) { (void)tab; }
static void fatal(const char* fmt, ...) { (void)fmt; abort(); }
static int object_changed_calls, object_removed_calls;
static u32 last_object_generation;
static void nvn_asagiri_object_changed(NvnObjKind kind, u64 address, u32 generation) {
    (void)kind; (void)address;
    object_changed_calls++;
    last_object_generation = generation;
}
static void nvn_asagiri_object_removed(NvnObjKind kind, u64 address, u32 generation) {
    (void)kind; (void)address;
    object_removed_calls++;
    last_object_generation = generation;
}
static uint64_t dispatch_scratch_gpu;
static uint8_t dispatch_scratch_ready, dispatch_scratch_failed;
static u64 kmem_alloc_result, va_alloc_result;
static int gpu_map_result, gpu_map_calls, gpu_unmap_calls, gpu_va_free_calls;
static u64 last_map_gva, last_map_cpu, last_unmap_gva, last_unmap_cpu, last_va_freed;
static void (*gpu_map_hook)(void);
static void (*gpu_unmap_hook)(void);
static int expect_virtual_lock;
static u64 kmem_alloc(u64 size, int state, int perm) {
    (void)size; (void)state; (void)perm;
    return kmem_alloc_result;
}
static u64 nvn_gpu_va_alloc(u64 size, u64 page) {
    (void)size; (void)page;
    return va_alloc_result;
}
static void nvn_gpu_va_free(u64 address, u64 size) {
    (void)size;
    gpu_va_free_calls++;
    last_va_freed = address;
}
static int nvn_gpu_map_range(u64 gva, u64 cpu, u64 size) {
    (void)size;
    CHECK(objs_depth == 0);
    if (expect_virtual_lock) CHECK(virtual_depth == 1);
    gpu_map_calls++;
    last_map_gva = gva;
    last_map_cpu = cpu;
    if (gpu_map_hook) gpu_map_hook();
    return gpu_map_result;
}
static void nvn_gpu_unmap_range(u64 gva, u64 cpu, u64 size) {
    (void)size;
    CHECK(objs_depth == 0);
    if (expect_virtual_lock) CHECK(virtual_depth == 1);
    gpu_unmap_calls++;
    last_unmap_gva = gva;
    last_unmap_cpu = cpu;
    if (gpu_unmap_hook) gpu_unmap_hook();
}
static void test_reset(void) {
    for (int i = 0; i < 8; i++) {
        if (!test_nodes[i].used) continue;
        if (test_nodes[i].obj.kind == (uint32_t)NVN_OBJ_MEMORY_POOL && test_nodes[i].obj.data) {
            MemoryPoolRec* rec = test_nodes[i].obj.data;
            if (rec->page_cpu) free(rec->page_cpu);
        }
        free(test_nodes[i].obj.data);
    }
    memset(test_nodes, 0, sizeof test_nodes);
    virtual_depth = objs_depth = dispatch_depth = 0;
    lock_event_count = 0;
    gpu_map_calls = gpu_unmap_calls = gpu_va_free_calls = 0;
    gpu_map_hook = gpu_unmap_hook = NULL;
    gpu_map_result = 1;
    expect_virtual_lock = 0;
    kmem_alloc_result = 0x100000;
    va_alloc_result = 0x200000;
    dispatch_scratch_gpu = 0;
    dispatch_scratch_ready = dispatch_scratch_failed = 0;
    object_changed_calls = object_removed_calls = 0;
    last_object_generation = 0;
    memset(test_request_mem, 0, sizeof test_request_mem);
}
static MemoryPoolRec* add_pool(uint64_t addr, uint32_t flags, uint64_t gpu_address, uint64_t size, uint32_t pages) {
    NvnObj* o = nvn_objtab_put(&objs, addr, NVN_OBJ_MEMORY_POOL, sizeof(MemoryPoolRec));
    assert(o && o->data);
    MemoryPoolRec* rec = o->data;
    rec->flags = flags;
    rec->gpu_address = gpu_address;
    rec->size = size;
    if (flags & NVN_POOL_VIRTUAL) {
        rec->page_count = pages;
        rec->page_cpu = calloc(pages ? pages : 1u, sizeof *rec->page_cpu);
        assert(rec->page_cpu != NULL);
    }
    return rec;
}
static void set_virtual_request(uint64_t physical_pool, uint64_t physical_offset, uint64_t virtual_offset,
                                uint64_t size) {
    memset(test_request_mem, 0, sizeof test_request_mem);
    memcpy(test_request_mem + 0, &physical_pool, 8);
    memcpy(test_request_mem + 8, &physical_offset, 8);
    memcpy(test_request_mem + 16, &virtual_offset, 8);
    memcpy(test_request_mem + 24, &size, 8);
}
static uint64_t replace_generation_addr;
static void replace_pool_hook(void) {
    NvnObj* o = test_node_obj(replace_generation_addr);
    if (!o) return;
    MemoryPoolRec* old = o->data;
    uint64_t* old_pages = old ? old->page_cpu : NULL;
    NvnObj* fresh = nvn_objtab_put(&objs, replace_generation_addr, NVN_OBJ_MEMORY_POOL, sizeof(MemoryPoolRec));
    if (fresh && fresh->data) {
        MemoryPoolRec* rec = fresh->data;
        rec->flags = NVN_POOL_VIRTUAL;
        rec->gpu_address = 0x7150000;
        rec->size = 0x10000;
        rec->page_count = 1;
        rec->page_cpu = calloc(1, sizeof *rec->page_cpu);
        assert(rec->page_cpu != NULL);
    }
    free(old_pages);
}
typedef struct { u64 x[5]; } CPU;
/* ------------------------------------------------------------ Fix 2 lock tests */
static void test_queue_pool_and_dispatch_arena(void) {
    test_reset();
    u64 storage = 0, gpu = 0;
    kmem_alloc_result = 0x100000;
    va_alloc_result = 0x200000;
    CHECK(queue_pool_create(0x100, &storage, &gpu) == 1);
    CHECK(storage == 0x100000 && gpu == 0x200000);
    CHECK(gpu_map_calls == 1 && last_map_gva == 0x200000 && last_map_cpu == 0x100000);
    CHECK(lock_event_count == 0 && objs_depth == 0 && virtual_depth == 0);
    test_reset();
    kmem_alloc_result = 0x300000;
    va_alloc_result = 0x400000;
    u64 arena = 0;
    CHECK(dispatch_scratch_get(&arena) == 1);
    CHECK(arena == 0x400000 && gpu_map_calls == 1);
    CHECK(lock_event_count >= 1 && lock_events[0] == LOCK_DISPATCH);
    for (int i = 0; i < lock_event_count; i++) CHECK(lock_events[i] != LOCK_OBJS);
    CHECK(dispatch_depth == 0 && objs_depth == 0 && virtual_depth == 0);
}
static void test_virtual_map_lock_order(void) {
    test_reset();
    MemoryPoolRec* physical = add_pool(0x500, 0, 0x000000, 0x10000, 0);
    physical->storage = 0x800000;
    MemoryPoolRec* virtual_pool = add_pool(0x400, NVN_POOL_VIRTUAL, 0x7000000, 0x10000, 1);
    set_virtual_request(0x500, 0, 0, 0x10000);
    expect_virtual_lock = 1;
    CPU c = {.x = {0x400, 1, 0}};
    h_memory_pool_map_virtual(&c, 0);
    CHECK(c.x[0] == 1);
    CHECK(virtual_pool->page_cpu[0] == 0x800000);
    CHECK(gpu_map_calls == 1 && last_map_gva == 0x7000000 && last_map_cpu == 0x800000);
    CHECK(lock_event_count >= 2 && lock_events[0] == LOCK_VIRTUAL && lock_events[1] == LOCK_OBJS);
    CHECK(virtual_depth == 0 && objs_depth == 0);
}
static void test_virtual_map_generation_recheck(void) {
    test_reset();
    MemoryPoolRec* physical = add_pool(0x501, 0, 0x000000, 0x10000, 0);
    physical->storage = 0x810000;
    add_pool(0x401, NVN_POOL_VIRTUAL, 0x7100000, 0x10000, 1);
    const uint32_t old_generation = test_node_obj(0x401)->generation;
    replace_generation_addr = 0x401;
    gpu_map_hook = replace_pool_hook;
    set_virtual_request(0x501, 0, 0, 0x10000);
    expect_virtual_lock = 1;
    CPU c = {.x = {0x401, 1, 0}};
    h_memory_pool_map_virtual(&c, 0);
    CHECK(c.x[0] == 0);
    CHECK(gpu_map_calls == 1 && gpu_unmap_calls == 1);
    CHECK(last_map_gva == 0x7100000 && last_unmap_gva == 0x7100000 && last_unmap_cpu == 0x810000);
    NvnObj* after = test_node_obj(0x401);
    CHECK(after != NULL && after->generation == old_generation + 1);
    CHECK(after && ((const MemoryPoolRec*)after->data)->page_cpu[0] == 0);
    CHECK(virtual_depth == 0 && objs_depth == 0);
}
static void test_virtual_finalize_exclusion(void) {
    test_reset();
    MemoryPoolRec* virtual_pool = add_pool(0x402, NVN_POOL_VIRTUAL, 0x7200000, 0x10000, 1);
    virtual_pool->page_cpu[0] = 0x910000;
    expect_virtual_lock = 1;
    CPU c = {.x = {0x402, 0, 0}};
    h_memory_pool_finalize(&c, 0);
    CHECK(gpu_unmap_calls == 1 && last_unmap_gva == 0x7200000 && last_unmap_cpu == 0x910000);
    CHECK(test_node_obj(0x402) == NULL);
    CHECK(object_removed_calls == 1);
    CHECK(lock_event_count >= 2 && lock_events[0] == LOCK_VIRTUAL && lock_events[1] == LOCK_OBJS);
    CHECK(virtual_depth == 0 && objs_depth == 0);
}
static void test_pool_replacement_exclusion(void) {
    test_reset();
    MemoryPoolRec* virtual_pool = add_pool(0x403, NVN_POOL_VIRTUAL, 0x7300000, 0x10000, 1);
    virtual_pool->page_cpu[0] = 0x920000;
    const uint32_t old_generation = test_node_obj(0x403)->generation;
    MemoryPoolRec replacement;
    memset(&replacement, 0, sizeof replacement);
    replacement.gpu_address = 0x7400000;
    replacement.block_linear_address = 0x7401000;
    replacement.storage = 0x930000;
    replacement.size = 0x1000;
    expect_virtual_lock = 1;
    CHECK(pool_record_put(0x403, &replacement) == 1);
    CHECK(gpu_unmap_calls == 1 && last_unmap_gva == 0x7300000 && last_unmap_cpu == 0x920000);
    CHECK(gpu_va_free_calls == 1 && last_va_freed == 0x7300000);
    NvnObj* after = test_node_obj(0x403);
    CHECK(after != NULL && after->generation == old_generation + 1);
    CHECK(after && ((const MemoryPoolRec*)after->data)->gpu_address == 0x7400000);
    CHECK(object_changed_calls == 1 && last_object_generation == (after ? after->generation : 0));
    CHECK(lock_event_count >= 2 && lock_events[0] == LOCK_VIRTUAL && lock_events[1] == LOCK_OBJS);
    CHECK(virtual_depth == 0 && objs_depth == 0);
}
int main(void) {
    test_queue_pool_and_dispatch_arena();
    test_virtual_map_lock_order();
    test_virtual_map_generation_recheck();
    test_virtual_finalize_exclusion();
    test_pool_replacement_exclusion();
    test_reset();
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("fix2 locks: ok\n");
    return 0;
}
'''
fix2_mocks, fix2_tests = fix2_code.split("/* ------------------------------------------------------------ Fix 2 lock tests */")
fix2_program = (fix2_mocks + "\n/* ------------------------------------------------------------ Fix 2 lock tests */\n" +
                fix2_funcs + fix2_tests)

# E3b: the real leaf-lock sites extracted from the production files and run against counter mocks.
# Include the stack limits, extended submit and its readback wrapper.
cmd_submit = (function("vk/cmd.c", "#define VK_EXT_CB_STACK_MAX ") + "\n" +
              function("vk/cmd.c", "VkResult vk_submit_external_cbs("))
e3b_cmd = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t VkResult;
typedef int VkQueue;
typedef void* VkCommandBuffer;
typedef void* VkFence;
#define VK_SUCCESS 0
#define VK_ERROR_UNKNOWN (-1)
#define VK_ERROR_OUT_OF_HOST_MEMORY (-2)
#define VK_STRUCTURE_TYPE_SUBMIT_INFO_2 1
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO 2
#define VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO 3
#define VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT 4
#define WARN(...) ((void)0)
typedef struct { int sType; VkCommandBuffer commandBuffer; } VkCommandBufferSubmitInfo;
typedef struct { int sType, semaphore; u64 value; int stageMask; } VkSemaphoreSubmitInfo;
typedef struct {
    int sType;
    u32 commandBufferInfoCount, waitSemaphoreInfoCount, signalSemaphoreInfoCount;
    const VkCommandBufferSubmitInfo* pCommandBufferInfos;
    const VkSemaphoreSubmitInfo *pWaitSemaphoreInfos, *pSignalSemaphoreInfos;
} VkSubmitInfo2;
typedef struct { VkQueue gfx; } VkState;
static VkState g_vk;
static int g_gsem;
static u64 g_gval;
static int vk_rec_wait_queued(u64 value) { (void)value; abort(); }
static int queue_lock_depth, queue_lock_calls, queue_unlock_calls;
static int vk_lock_calls, vk_rec_queue_calls, submit_calls, submit_depth;
static void vk_queue_lock(void) { queue_lock_calls++; queue_lock_depth++; }
static void vk_queue_unlock(void) { queue_unlock_calls++; assert(queue_lock_depth > 0); queue_lock_depth--; }
static void vk_lock(void) { vk_lock_calls++; }
static void vk_unlock(void) { (void)0; }
static void vk_rec_queue(VkQueue q) { (void)q; vk_rec_queue_calls++; }
static VkResult vkQueueSubmit2(VkQueue q, u32 n, const VkSubmitInfo2* si, VkFence fence) {
    (void)si; (void)fence;
    assert(q == g_vk.gfx && n == 1);
    submit_calls++;
    submit_depth = queue_lock_depth;
    return VK_SUCCESS;
}
''' + cmd_submit + r'''
int main(void) {
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x10;
    g_vk.gfx = (VkQueue)7;
    VkResult r = vk_submit_external_cbs(&cb, 1u, (VkFence)(uintptr_t)0x20);
    assert(r == VK_SUCCESS);
    assert(submit_calls == 1 && submit_depth == 1);
    assert(queue_lock_calls == 1 && queue_unlock_calls == 1 && queue_lock_depth == 0);
    assert(vk_lock_calls == 0 && vk_rec_queue_calls == 0);
    return 0;
}
'''

let_go = function("vk/device.c", "static void vk_let_go(void)")
e3b_let_go = r'''
#include <assert.h>
#include <stdint.h>
typedef uint32_t u32;
#define __ATOMIC_RELAXED 0
#define __atomic_store_n(ptr, val, order) (*(ptr) = (val))
typedef struct { int dummy; } PMutex;
static PMutex g_vklock;
static u32 g_vk_owner;
static int seq_n, flush_step, unlock_step, events_step;
static void pm_unlock(PMutex* m) { assert(m == &g_vklock); unlock_step = ++seq_n; }
static void vk_release_events(void) { events_step = ++seq_n; }
static void nvn_asagiri_range_flush_deferred(void) { flush_step = ++seq_n; }
''' + let_go + r'''
int main(void) {
    vk_let_go();
    assert(flush_step != 0 && unlock_step != 0 && flush_step < unlock_step);
    assert(events_step > unlock_step);
    assert(g_vk_owner == 0);
    return 0;
}
'''

submit_run = function("vk/record.c", "static void submit_run(const void* p)")
e3b_submit_run = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t VkResult;
typedef int VkQueue;
typedef void* VkCommandBuffer;
typedef void* VkFence;
typedef void* VkSemaphore;
typedef void* VkDevice;
typedef struct { void* semaphore; u64 value; } VkSemaphoreSubmitInfo;
typedef struct { int sType; VkCommandBuffer commandBuffer; } VkCommandBufferSubmitInfo;
typedef struct {
    int sType;
    u32 waitSemaphoreInfoCount;
    const VkSemaphoreSubmitInfo* pWaitSemaphoreInfos;
    u32 commandBufferInfoCount;
    const VkCommandBufferSubmitInfo* pCommandBufferInfos;
    u32 signalSemaphoreInfoCount;
    const VkSemaphoreSubmitInfo* pSignalSemaphoreInfos;
} VkSubmitInfo2;
typedef struct { int sType; VkSemaphore semaphore; u64 value; } VkSemaphoreSignalInfo;
typedef struct { VkDevice dev; VkQueue gfx; } VkState;
static VkState g_vk;
typedef struct {
    VkCommandBuffer cb, ucb;
    VkSemaphoreSubmitInfo w[2], s[2];
    u32 nw, ns;
    VkSemaphore timeline;
    u64 value;
} Submit;
#define VK_SUCCESS 0
#define VK_ERROR_DEVICE_LOST (-2)
#define VK_STRUCTURE_TYPE_SUBMIT_INFO_2 1
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO 2
#define VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO 3
#define VK_NULL_HANDLE ((void*)0)
#define VK_OK(call) ((call) >= 0)
#define PW_ENDCB 1
#define PW_SUBMIT 2
#define perf_wait_note(a, b, c) ((void)0)
#define perf_tail_handed(a, b, c) ((void)0)
#define perf_sub_handed(a, b, c) ((void)0)
static int g_perf_probes, g_perf_times, g_perf;
static int queue_lock_depth, queue_lock_calls, queue_unlock_calls, submit_calls, submit_depth;
static int vk_rec_mark_failed_calls, submit_result, signal_result;
static u64 g_gfx_queued;
static int g_gfx_signal_failed;
static void vk_queue_lock(void) { queue_lock_calls++; queue_lock_depth++; }
static void vk_queue_unlock(void) { queue_unlock_calls++; assert(queue_lock_depth > 0); queue_lock_depth--; }
static int vk_rec_unknown(void) { return 0; }
static void vk_rec_mark_failed(void) { vk_rec_mark_failed_calls++; }
static VkResult vkEndCommandBuffer(VkCommandBuffer cb) { (void)cb; return VK_SUCCESS; }
static u64 plat_ns(void) { return 0; }
static void vk_wait_foreground(void) {}
static VkResult vkQueueSubmit2(VkQueue q, u32 n, const VkSubmitInfo2* si, VkFence fence) {
    (void)si; (void)fence;
    assert(q == g_vk.gfx && n == 1);
    assert(g_gfx_queued == submit_calls);
    submit_calls++;
    submit_depth = queue_lock_depth;
    return submit_result;
}
static VkResult vkSignalSemaphore(VkDevice d, const VkSemaphoreSignalInfo* info) {
    (void)d;
    assert(info->value == g_gfx_queued + 1 && queue_lock_depth == 0);
    return signal_result;
}
static void fatal(const char* fmt, ...) { (void)fmt; abort(); }
''' + submit_run + r'''
int main(void) {
    Submit x = {0};
    x.cb = (VkCommandBuffer)(uintptr_t)0x10;
    x.value = 1;
    g_vk.gfx = (VkQueue)7;
    submit_run(&x);
    assert(submit_calls == 1 && submit_depth == 1);
    assert(queue_lock_calls == 1 && queue_unlock_calls == 1 && queue_lock_depth == 0);
    assert(vk_rec_mark_failed_calls == 0);
    assert(g_gfx_queued == 1 && !g_gfx_signal_failed);
    submit_result = -1;
    x.value = 2;
    submit_run(&x);
    assert(g_gfx_queued == 2 && !g_gfx_signal_failed);
    signal_result = -1;
    x.value = 3;
    submit_run(&x);
    assert(g_gfx_queued == 2 && g_gfx_signal_failed);
    return 0;
}
'''

present_run = function("vk/record.c", "static VkResult present_run(const Present* x)")
e3b_present_run = r'''
#include <assert.h>
#include <stdint.h>
typedef uint32_t u32;
typedef int32_t VkResult;
typedef int VkQueue;
typedef void* VkSemaphore;
typedef void* VkSwapchainKHR;
typedef struct {
    int sType;
    u32 waitSemaphoreCount;
    const void* pWaitSemaphores;
    u32 swapchainCount;
    const void* pSwapchains;
    const void* pImageIndices;
} VkPresentInfoKHR;
typedef struct { VkSwapchainKHR sc; VkSemaphore wait; u32 idx; } Present;
typedef struct { int dummy; } PMutex;
static PMutex g_wsi_mutex;
static int g_vk_wsi_lock, wsi_lock_depth;
static int queue_lock_depth, queue_lock_calls, queue_unlock_calls;
static int present_calls, present_depth, present_wsi_depth;
typedef struct { VkQueue gfx; } VkState;
static VkState g_vk;
#define VK_SUCCESS 0
#define VK_STRUCTURE_TYPE_PRESENT_INFO_KHR 1
#define SNX_ZONE(a, b) ((void)0)
static void pm_lock(PMutex* m) { assert(m == &g_wsi_mutex); wsi_lock_depth++; }
static void pm_unlock(PMutex* m) { assert(m == &g_wsi_mutex && wsi_lock_depth > 0); wsi_lock_depth--; }
static void vk_queue_lock(void) { queue_lock_calls++; queue_lock_depth++; }
static void vk_queue_unlock(void) { queue_unlock_calls++; assert(queue_lock_depth > 0); queue_lock_depth--; }
static VkResult vkQueuePresentKHR(VkQueue q, const VkPresentInfoKHR* info) {
    (void)info;
    assert(q == g_vk.gfx);
    present_calls++;
    present_depth = queue_lock_depth;
    present_wsi_depth = wsi_lock_depth;
    return VK_SUCCESS;
}
''' + present_run + r'''
int main(void) {
    Present x = {0};
    g_vk.gfx = (VkQueue)7;
    VkResult r = present_run(&x);
    assert(r == VK_SUCCESS && present_calls == 1 && present_depth == 1);
    assert(queue_lock_calls == 1 && queue_unlock_calls == 1 && queue_lock_depth == 0);
    queue_lock_calls = queue_unlock_calls = present_calls = 0;
    g_vk_wsi_lock = 1;
    r = present_run(&x);
    assert(r == VK_SUCCESS && present_calls == 1 && present_depth == 1);
    assert(present_wsi_depth == 1 && wsi_lock_depth == 0);
    assert(queue_lock_calls == 1 && queue_unlock_calls == 1 && queue_lock_depth == 0);
    return 0;
}
'''

own_land = function("vk/owned.c", "static void own_land(")
e3b_own_land = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t u32;
typedef uint64_t u64;
typedef uint8_t u8;
typedef int32_t VkResult;
typedef void* VkDevice;
typedef void* VkQueue;
typedef void* VkCommandBuffer;
typedef void* VkFence;
typedef void* VkBuffer;
typedef void* VkCommandPool;
typedef void* VmaAllocation;
typedef void* VmaAllocator;
typedef struct { u64 src, dst, size; } VkBufferCopy;
typedef struct { int sType; u32 flags; } VkCommandBufferBeginInfo;
typedef struct { int sType; VkCommandBuffer commandBuffer; } VkCommandBufferSubmitInfo;
typedef struct { int sType; u32 commandBufferInfoCount; const VkCommandBufferSubmitInfo* pCommandBufferInfos; } VkSubmitInfo2;
typedef struct { VkBuffer buf; } VkOwnRes;
typedef struct { u64 addr, size, res_off; const void* res; } OwnRange;
typedef struct { const VkOwnRes* res; u64 src, at, size; u8* dst; } Piece;
typedef struct { VkDevice dev; VkQueue gfx; VmaAllocator vma; u64 alloc_cap; } VkState;
static VkState g_vk;
typedef struct {
    VkCommandPool pool;
    VkCommandBuffer cb;
    VkFence fence;
    VkBuffer back;
    VmaAllocation mem;
    u8* ptr;
    u64 cap;
} Owned;
static Owned g_owned;
#define VK_SUCCESS 0
#define VK_TRUE 1
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO 1
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO 2
#define VK_STRUCTURE_TYPE_SUBMIT_INFO_2 3
#define VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT 1u
#define SW_READBACK 0
#define VK_OK(call) ((call) >= 0)
#define SNX_ZONE_V(a, b, n) ((void)0)
static int lock_depth, lock_calls, unlock_calls;
static int queue_lock_depth, queue_lock_calls, queue_unlock_calls;
static int submit_calls, submit_depth, submit_lock_depth;
static void vk_lock(void) { lock_calls++; lock_depth++; }
static void vk_unlock(void) { unlock_calls++; assert(lock_depth > 0); lock_depth--; }
static void vk_queue_lock(void) { queue_lock_calls++; queue_lock_depth++; }
static void vk_queue_unlock(void) { queue_unlock_calls++; assert(queue_lock_depth > 0); queue_lock_depth--; }
static void cpu_read_note(u64 addr, u64 size) { (void)addr; (void)size; }
static void perf_submit_why(int why) { (void)why; }
static void vk_submit_for_readback(void) {}
static void land_prepare(u64 size) { (void)size; }
static void land_barrier(VkCommandBuffer cb, int before) { (void)cb; (void)before; }
static VkResult vkResetCommandPool(VkDevice d, VkCommandPool p, u32 flags) {
    (void)d; (void)p; (void)flags;
    return VK_SUCCESS;
}
static VkResult vkBeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo* bi) {
    (void)cb; (void)bi;
    return VK_SUCCESS;
}
static void fatal(const char* fmt, ...) { (void)fmt; abort(); }
static void vkCmdCopyBuffer(VkCommandBuffer cb, VkBuffer src, VkBuffer dst, u32 count, const VkBufferCopy* copies) {
    (void)cb; (void)src; (void)dst; (void)count; (void)copies;
}
static VkResult vkEndCommandBuffer(VkCommandBuffer cb) { (void)cb; return VK_SUCCESS; }
static VkResult vkResetFences(VkDevice d, u32 count, const VkFence* fences) {
    (void)d; (void)count; (void)fences;
    return VK_SUCCESS;
}
static VkResult vkQueueSubmit2(VkQueue q, u32 n, const VkSubmitInfo2* si, VkFence fence) {
    (void)si; (void)fence;
    assert(q == g_vk.gfx && n == 1);
    submit_calls++;
    submit_depth = queue_lock_depth;
    submit_lock_depth = lock_depth;
    return VK_SUCCESS;
}
static void gpu_wait_note(const char* why, int a) { (void)why; (void)a; }
static VkResult vkWaitForFences(VkDevice d, u32 count, const VkFence* fences, u32 wait, u64 timeout) {
    (void)d; (void)count; (void)fences; (void)wait; (void)timeout;
    return VK_SUCCESS;
}
static VkResult vmaInvalidateAllocation(VmaAllocator a, VmaAllocation m, u64 off, u64 size) {
    (void)a; (void)m; (void)off; (void)size;
    return VK_SUCCESS;
}
''' + own_land + r'''
int main(void) {
    VkOwnRes res = {0};
    res.buf = (VkBuffer)(uintptr_t)0x55;
    u8 dst_buffer[0x20];
    u8 host_buffer[0x20];
    memset(dst_buffer, 0, sizeof dst_buffer);
    memset(host_buffer, 0, sizeof host_buffer);
    u8* dst[1] = {dst_buffer};
    OwnRange r[1];
    r[0].addr = 0x1000;
    r[0].size = 0x10;
    r[0].res_off = 0;
    r[0].res = &res;
    g_vk.dev = (VkDevice)(uintptr_t)0x1;
    g_vk.gfx = (VkQueue)7;
    g_vk.vma = (VmaAllocator)(uintptr_t)0x2;
    g_vk.alloc_cap = 0x1000;
    g_owned.pool = (VkCommandPool)(uintptr_t)0x3;
    g_owned.cb = (VkCommandBuffer)(uintptr_t)0x4;
    g_owned.fence = (VkFence)(uintptr_t)0x5;
    g_owned.back = (VkBuffer)(uintptr_t)0x6;
    g_owned.mem = (VmaAllocation)(uintptr_t)0x7;
    g_owned.cap = 0x400;
    g_owned.ptr = host_buffer;
    own_land(r, dst, 1u);
    assert(submit_calls == 1 && submit_depth == 1 && submit_lock_depth == 1);
    assert(queue_lock_calls == 1 && queue_unlock_calls == 1 && queue_lock_depth == 0);
    assert(lock_calls == 1 && unlock_calls == 1 && lock_depth == 0);
    return 0;
}
'''

pieces_bind = function("vk/memory.c", "static int pieces_bind(")
e3b_pieces_bind = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t VkResult;
typedef int VkQueue;
typedef void* VkDevice;
typedef void* VkImage;
typedef void* VkFence;
typedef void* VmaAllocator;
typedef void* VmaAllocation;
typedef struct { u64 size, alignment; u32 memoryTypeBits; } VkMemoryRequirements;
typedef struct { void* deviceMemory; u64 offset; } VmaAllocationInfo;
typedef struct { u32 flags, preferredFlags; } VmaAllocationCreateInfo;
typedef struct { u64 resourceOffset, size; void* memory; u64 memoryOffset; } VkSparseMemoryBind;
typedef struct { VkImage image; u32 bindCount; const VkSparseMemoryBind* pBinds; } VkSparseImageOpaqueMemoryBindInfo;
typedef struct {
    int sType;
    u32 imageOpaqueBindCount;
    const VkSparseImageOpaqueMemoryBindInfo* pImageOpaqueBinds;
} VkBindSparseInfo;
typedef struct { int sType; } VkFenceCreateInfo;
typedef struct { VkDevice dev; VkQueue gfx; VmaAllocator vma; u64 alloc_cap; } VkState;
static VkState g_vk;
typedef struct { VkImage img; u32 n; VmaAllocation pages[]; } Pieces;
#define VK_SUCCESS 0
#define VK_ERROR_OUT_OF_HOST_MEMORY (-2)
#define VK_STRUCTURE_TYPE_BIND_SPARSE_INFO 1
#define VK_STRUCTURE_TYPE_FENCE_CREATE_INFO 2
#define VK_TRUE 1
#define VK_OK(call) ((call) >= 0)
#define VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT 1u
#define VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT 1u
static int queue_lock_depth, queue_lock_calls, queue_unlock_calls;
static int bind_calls, bind_depth, wait_calls, wait_depth;
static int destroy_fence_calls, alloc_calls;
static VkResult bind_result, wait_result;
static void vk_queue_lock(void) { queue_lock_calls++; queue_lock_depth++; }
static void vk_queue_unlock(void) { queue_unlock_calls++; assert(queue_lock_depth > 0); queue_lock_depth--; }
static void vk_mem_track(VmaAllocation a) { (void)a; }
static VkResult vmaAllocateMemory(VmaAllocator vma, const VkMemoryRequirements* req,
                                  const VmaAllocationCreateInfo* aci, VmaAllocation* out, VmaAllocationInfo* info) {
    (void)vma; (void)req; (void)aci;
    alloc_calls++;
    *out = (VmaAllocation)(uintptr_t)alloc_calls;
    info->deviceMemory = (void*)(uintptr_t)0x100;
    info->offset = 0;
    return VK_SUCCESS;
}
static VkResult vkCreateFence(VkDevice dev, const VkFenceCreateInfo* info, void* alloc, VkFence* out) {
    (void)dev; (void)info; (void)alloc;
    *out = (VkFence)(uintptr_t)0x20;
    return VK_SUCCESS;
}
static void vkDestroyFence(VkDevice dev, VkFence fence, void* alloc) {
    (void)dev; (void)fence; (void)alloc;
    destroy_fence_calls++;
}
static VkResult vkQueueBindSparse(VkQueue q, u32 n, const VkBindSparseInfo* bi, VkFence fence) {
    assert(q == g_vk.gfx && n == 1 && bi && bi->imageOpaqueBindCount == 1 && fence);
    bind_calls++;
    bind_depth = queue_lock_depth;
    return bind_result;
}
static VkResult vkWaitForFences(VkDevice dev, u32 n, const VkFence* fence, u32 wait, u64 timeout) {
    (void)dev; (void)fence; (void)timeout;
    assert(n == 1 && wait == VK_TRUE);
    wait_calls++;
    wait_depth = queue_lock_depth;
    return wait_result;
}
''' + pieces_bind + r'''
int main(void) {
    g_vk.dev = (VkDevice)(uintptr_t)0x1;
    g_vk.gfx = (VkQueue)7;
    g_vk.vma = (VmaAllocator)(uintptr_t)0x2;
    g_vk.alloc_cap = 0x1000;
    VkMemoryRequirements req = {.size = 0x1800, .alignment = 0x100, .memoryTypeBits = 1};
    Pieces* p = calloc(1, sizeof *p + 2 * sizeof p->pages[0]);
    assert(p != NULL);
    VkResult res = VK_SUCCESS;
    assert(pieces_bind((VkImage)(uintptr_t)0x10, &req, p, &res) == 1);
    assert(p->n == 2 && alloc_calls == 2);
    assert(bind_calls == 1 && bind_depth == 1);
    assert(wait_calls == 1 && wait_depth == 0);
    assert(queue_lock_calls == 1 && queue_unlock_calls == 1 && queue_lock_depth == 0);
    assert(destroy_fence_calls == 1);
    free(p);

    bind_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    bind_calls = wait_calls = destroy_fence_calls = 0;
    bind_depth = wait_depth = -1;
    queue_lock_calls = queue_unlock_calls = 0;
    p = calloc(1, sizeof *p + 2 * sizeof p->pages[0]);
    assert(p != NULL);
    assert(pieces_bind((VkImage)(uintptr_t)0x10, &req, p, &res) == 0);
    assert(bind_calls == 1 && bind_depth == 1 && wait_calls == 0);
    assert(queue_lock_calls == 1 && queue_unlock_calls == 1 && queue_lock_depth == 0);
    assert(destroy_fence_calls == 1);
    free(p);
    return 0;
}
'''

cs_submit = function("vk/compute.c", "static void cs_submit(void)")
e3b_cs_submit = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t VkResult;
typedef int VkQueue;
typedef void* VkDevice;
typedef void* VkCommandBuffer;
typedef void* VkSemaphore;
typedef void* VkFence;
typedef void* VmaAllocator;
typedef void* VmaAllocation;
typedef struct { int sType; VkCommandBuffer commandBuffer; } VkCommandBufferSubmitInfo;
typedef struct { int sType; VkSemaphore semaphore; u64 value; int stageMask; } VkSemaphoreSubmitInfo;
typedef struct {
    int sType;
    u32 commandBufferInfoCount;
    const VkCommandBufferSubmitInfo* pCommandBufferInfos;
    u32 signalSemaphoreInfoCount;
    const VkSemaphoreSubmitInfo* pSignalSemaphoreInfos;
} VkSubmitInfo2;
typedef struct { int sType; VkSemaphore semaphore; u64 value; } VkSemaphoreSignalInfo;
typedef struct { VkDevice dev; VkQueue gfx; VkQueue compute; VmaAllocator vma; } VkState;
static VkState g_vk;
#define VK_SUCCESS 0
#define VK_ERROR_DEVICE_LOST (-2)
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO 1
#define VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO 2
#define VK_STRUCTURE_TYPE_SUBMIT_INFO_2 3
#define VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO 4
#define VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT 5
#define VK_NULL_HANDLE ((void*)0)
#define VK_WHOLE_SIZE (~0ull)
#define VK_OK(call) ((call) >= 0)
static int g_recording, g_inflight;
static VkCommandBuffer g_ccb;
static VkSemaphore g_vk_csem;
static u64 g_cval;
static VmaAllocation g_ar_mem;
static int queue_lock_depth, queue_lock_calls, queue_unlock_calls;
static int rec_queue_calls, rec_queue_depth, wait_calls, wait_depth;
static int submit_calls, submit_depth;
static void vk_queue_lock(void) { queue_lock_calls++; queue_lock_depth++; }
static void vk_queue_unlock(void) { queue_unlock_calls++; assert(queue_lock_depth > 0); queue_lock_depth--; }
static void vmaFlushAllocation(VmaAllocator vma, VmaAllocation mem, u64 offset, u64 size) {
    (void)vma; (void)mem; (void)offset; (void)size;
}
static VkResult vkEndCommandBuffer(VkCommandBuffer cb) { (void)cb; return VK_SUCCESS; }
static void vk_rec_queue(VkQueue q) { (void)q; rec_queue_calls++; rec_queue_depth = queue_lock_depth; }
static void vk_wait_foreground(void) { wait_calls++; wait_depth = queue_lock_depth; }
static VkResult vkQueueSubmit2(VkQueue q, u32 n, const VkSubmitInfo2* si, VkFence fence) {
    (void)fence;
    assert(q == g_vk.compute && n == 1 && si && si->commandBufferInfoCount == 1 &&
           si->signalSemaphoreInfoCount == 1);
    submit_calls++;
    submit_depth = queue_lock_depth;
    return VK_SUCCESS;
}
static VkResult vkSignalSemaphore(VkDevice dev, const VkSemaphoreSignalInfo* info) {
    (void)dev; (void)info;
    return VK_SUCCESS;
}
static void fatal(const char* fmt, ...) { (void)fmt; abort(); }
''' + cs_submit + r'''
int main(void) {
    g_vk.dev = (VkDevice)(uintptr_t)0x1;
    g_vk.vma = (VmaAllocator)(uintptr_t)0x2;
    g_ccb = (VkCommandBuffer)(uintptr_t)0x10;
    g_vk_csem = (VkSemaphore)(uintptr_t)0x20;
    g_ar_mem = (VmaAllocation)(uintptr_t)0x30;

    g_vk.gfx = (VkQueue)7;
    g_vk.compute = (VkQueue)7;
    g_recording = 1;
    g_inflight = 0;
    rec_queue_depth = wait_depth = submit_depth = -1;
    cs_submit();
    assert(g_recording == 0 && g_inflight == 1);
    assert(rec_queue_calls == 1 && rec_queue_depth == 0);
    assert(wait_calls == 1 && wait_depth == 0);
    assert(submit_calls == 1 && submit_depth == 1);
    assert(queue_lock_calls == 1 && queue_unlock_calls == 1 && queue_lock_depth == 0);

    g_vk.gfx = (VkQueue)7;
    g_vk.compute = (VkQueue)8;
    g_recording = 1;
    g_inflight = 0;
    rec_queue_calls = wait_calls = submit_calls = 0;
    rec_queue_depth = wait_depth = submit_depth = -1;
    queue_lock_calls = queue_unlock_calls = 0;
    cs_submit();
    assert(g_recording == 0 && g_inflight == 1);
    assert(rec_queue_calls == 1 && rec_queue_depth == 0);
    assert(wait_calls == 1 && wait_depth == 0);
    assert(submit_calls == 1 && submit_depth == 0);
    assert(queue_lock_calls == 0 && queue_unlock_calls == 0 && queue_lock_depth == 0);
    return 0;
}
'''

e3b_programs = {
    "e3b_cmd": e3b_cmd,
    "e3b_let_go": e3b_let_go,
    "e3b_submit_run": e3b_submit_run,
    "e3b_present_run": e3b_present_run,
    "e3b_own_land": e3b_own_land,
    "e3b_pieces_bind": e3b_pieces_bind,
    "e3b_cs_submit": e3b_cs_submit,
}

with tempfile.TemporaryDirectory() as temp:
    source = Path(temp) / "overlap.c"
    source.write_text(code)
    exe = source.with_suffix(".exe")
    for apple in (0, 1):
        subprocess.run((sys.argv[1:] or ["cc"]) + [f"-DTEST_APPLE={apple}", "-I", str(src),
                                                   str(source), "-o", str(exe)], check=True)
        subprocess.run([exe], check=True)
    source2 = Path(temp) / "fix2.c"
    source2.write_text(fix2_program)
    exe2 = source2.with_suffix(".exe")
    subprocess.run((sys.argv[1:] or ["cc"]) + [str(source2), "-o", str(exe2)], check=True)
    subprocess.run([exe2], check=True)
    for name, program in e3b_programs.items():
        source3 = Path(temp) / f"{name}.c"
        source3.write_text(program)
        exe3 = source3.with_suffix(".exe")
        subprocess.run((sys.argv[1:] or ["cc"]) + [str(source3), "-o", str(exe3)], check=True)
        subprocess.run([exe3], check=True)
print("pipe_overlap PASS")

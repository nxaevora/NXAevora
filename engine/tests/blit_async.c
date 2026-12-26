/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* Run the renderer's memory blit against a command recorder without a Vulkan device. */
#include <assert.h>
#include <stdio.h>
#define SNX_LOG_H
#define LOG_LIMIT(...) ((void)0)
#include "nx/gpu/vk/blit.c"

#define BUF(i) ((VkBuffer)(uintptr_t)(i))
enum { SRC = 1024, DST = 2048, OFFSET = 4096, LO = 128 };
VkState g_vk;
int g_perf_times, g_perf_pass_why, g_perf_copyable_fast;
static int cached, rt_hit, full_rect;
_Atomic int g_gfx_img_any;
static int packed_depth, dst_rt, src_image, dst_image, src_release, dst_release;
static int scratch_id, grow;
void vk_release_need(u64 a, u64 n) {
    assert(n && (a == SRC || a == DST));
    if (a == SRC) src_release = 0;
    else dst_release = 0;
}
int vk_gfx_image_pending(u64 a, u64 n) {
    assert(n && a == DST);
    return dst_image;
}
void vk_gfx_image_mem_need(u64 a, u64 n) {
    assert(n && (a == SRC || a == DST));
    if (a == SRC) src_image = 0;
    else dst_image = 0;
    scratch_id++;
}
static VkOwnRes stock;
static int traps, refuse, fail, pending, tiled, stages;
static u32 table[8];
static char trace[64];
static unsigned pos;
static void mark(char c) {
    assert(pos + 1 < sizeof trace);
    trace[pos++] = c;
    trace[pos] = 0;
}
void vk_lock(void) { mark('L'); }
void vk_unlock(void) { assert(!pending); mark('U'); }
int own_traps(void) { return traps; }
void vk_render_end(void) { mark('E'); }
void vk_rt_before_write(u64 a, u64 n) {
    assert(!pending && a == DST && n == (tiled ? 512 : full_rect ? 16 : 64));
    mark('F');
}
VkBuffer vk_bl_scratch(u64 size, u64* cap) { *cap = size; return BUF(scratch_id); }
u64 vk_stage_align(void) { return 16; }
u8* vk_stage(u64 size, u64 align, VkBuffer* buf, u64* at) {
    assert(!pending && size && align == 16);
    *buf = BUF(++stages);
    *at = 16;
    mark('S');
    return fail == stages ? NULL : (u8*)table;
}
void vk_guest_read(u64 a, u64 n, u8* p, VkBuffer b, u64 at) {
    assert(n && p && b && at == 16);
    if (grow && a == DST) scratch_id++;
    mark(a == SRC ? 'R' : 'D');
}
int vk_rt_overlay(u64 a, u64 n, VkBuffer b, u64 at) {
    assert(!pending && n && b && at == 16 && (a == SRC || a == DST));
    mark('O');
    return 1;
}
int vk_rt_pages_hit(u64 a, u64 n) {
    assert(a == DST && n == (tiled ? 512 : full_rect ? 16 : 64));
    return dst_rt || packed_depth;
}
int vk_rt_writeback_pages_hit(u64 a, u64 n) { return vk_rt_pages_hit(a, n) && !packed_depth; }
int vk_rt_blit_src(const GpuDmaSide* src, u64 span, VkBuffer scr, u64 at, u32 pitch) {
    assert(!src_release && !src_image && !dst_image && !dst_rt);
    assert(src->addr == SRC && span == 64 && scr == BUF(scratch_id) && !at && pitch == 16);
    return rt_hit ? -1 : 0;
}
int vk_buf_get_strict(u64 a, u64 n, VkBuffer* buf, u64* at) {
    assert(!rt_hit && a == SRC && n == 64 && !src_release && !src_image);
    if (grow) scratch_id++;
    mark('Q');
    *buf = BUF(6);
    *at = 0;
    return cached;
}
int vk_buf_copy_writable_overwrite(u64 a, u32 n, VkBuffer* buf, u64* at) {
    mark('H');
    return vk_buf_copy_writable(a, n, buf, at);
}
int vk_buf_copy_writable_skip(u64 a, u32 n, u32 skip_bytes, VkBuffer* buf, u64* at) {
    assert(tiled && full_rect && !skip_bytes); /* The fixture has no complete GOB rows. */
    return vk_buf_copy_writable(a, n, buf, at);
}
void vk_buf_writable_abort(void) { pending = 0; mark('A'); }
int vk_buf_copy_writable(u64 a, u32 n, VkBuffer* b, u64* at) {
    assert(!pending && a == DST && n == (tiled ? 512 : full_rect ? 16 : 64));
    assert(!dst_release && !dst_image && !dst_rt);
    if (grow && !cached) scratch_id++;
    mark('W');
    *b = BUF(8);
    *at = OFFSET;
    pending = !refuse;
    return pending;
}
void vk_buf_writable_commit(void) { assert(pending); pending = 0; mark('C'); }
VkOwnRes* vk_own_res_new(u64 size) {
    assert(!pending && size);
    mark('N');
    stock.buf = BUF(7);
    return fail == 4 ? NULL : &stock;
}
void vk_own_res_unref(VkOwnRes* o) { assert(o == &stock); mark('X'); }
void vk_own_publish_gva(u64 a, u64 n, VkOwnRes* o) {
    assert(!pending && a == DST && n && o == &stock);
    mark('P');
}
void gpu_mem_written_by(u64 a, u64 n, GpuWriter who) {
    assert(who == GPU_WRITER_COPY && !pending && a == DST && n == (tiled ? 512 : full_rect ? 16 : 64));
    mark('G');
}
VkCommandBuffer vk_cmd(void) { return (VkCommandBuffer)(uintptr_t)1; }
void rec_CmdCopyBuffer(VkCommandBuffer cb, VkBuffer src, VkBuffer dst, u32 n, const VkBufferCopy* r) {
    assert(cb && src && n == 1 && r->size);
    if (dst != BUF(scratch_id)) {
        assert(!pending && dst == stock.buf && !r->dstOffset);
        mark('I');
    }
}
void vk_all_barrier(VkCommandBuffer cb) { assert(cb); }
void vk_bl_range(const VkBlMove* m, u64* lo, u64* hi) { assert(m); *lo = full_rect ? 0 : LO; *hi = 512; }
int vk_bl_move(VkCommandBuffer cb, const VkBlMove* m, int to, VkBuffer b, u64 at, VkBuffer lin, u64 start) {
    assert(cb && m && lin == BUF(scratch_id) && start && b == (pending ? BUF(8) : stock.buf));
    assert(at == (pending ? OFFSET : 0) + (full_rect ? 0 : LO));
    mark(to ? 'B' : 'T');
    return fail != (to ? 6 : 5);
}
int vk_tc_blit(VkCommandBuffer cb, u32 bpp, u32 fmt, u32 nb, u32 rows, VkBuffer in, u64 size, u64 src_at,
               u32 pitch, u64 col, u64 row, VkBuffer out, u64 out_at, u32 out_pitch) {
    assert(cb && bpp == 4 && !fmt && nb == 8 && rows == 2 && in == out && size > out_at);
    assert(!src_at && pitch && col && row && out_pitch);
    mark('K');
    return fail != 7;
}
void vk_copy_rows(VkCommandBuffer cb, VkBuffer src, u64 at, u32 pitch, VkBuffer dst, u64 off,
                  u32 stride, u32 bytes, u32 rows) {
    assert(cb && src == BUF(scratch_id) && at && pitch && stride == (full_rect && !tiled ? 8 : 16) && bytes == 8 && rows == 2);
    if (tiled) assert(dst == src);
    else {
        assert(dst == (pending ? BUF(8) : stock.buf));
        assert(off == (pending ? OFFSET : 0) + (full_rect ? 0 : 20));
    }
    mark('M');
}
static void run(const char* value, int trap, int fallback, int bl, int failure, const char* expected) {
    u32 indices[] = {0, 1};
    GpuBlit b = {.bpp = 4, .x0 = 1, .x1 = 3, .y0 = 1, .y1 = 3, .scol = indices, .srow = indices};
    b.src.addr = SRC;
    b.dst.addr = DST;
    b.src.pitch = b.src.wb = b.dst.pitch = b.dst.wb = 16;
    b.src.h = b.dst.h = 4;
    if (full_rect) {
        b.x0 = b.y0 = 0;
        b.x1 = b.y1 = b.dst.h = 2;
        b.dst.pitch = b.dst.wb = 8;
    }
    b.dst.bl = bl;
    tiled = bl;
    scratch_id = 9;
    src_release = dst_release = 1;
    pos = stages = 0;
    g_vk.alloc_cap = 4096;
    traps = trap;
    refuse = fallback;
    fail = failure;
    g_perf_blit_async = vk_blit_async_parse(value, NULL);
    assert(vk_blit_mem(&b) == !failure);
    assert(!strcmp(trace, expected));
}
int main(void) {
    const char* values[] = {NULL, "0", "1", "", "01", "-1", "2", " 1", "1 "};
    for (unsigned i = 0; i < sizeof values / sizeof values[0]; i++) {
        int bad = -1;
        assert(vk_blit_async_parse(values[i], &bad) == (i == 2));
        assert(bad == (i > 2));
    }
    assert(!vk_blit_async_ok(0, 0, 1, 1) && !vk_blit_async_ok(1, 1, 1, 1));
    assert(!vk_blit_async_ok(1, 0, 0, 1) && !vk_blit_async_ok(1, 0, 2, 1));
    assert(!vk_blit_async_ok(1, 0, UINT32_MAX + 1ull, UINT64_MAX));
    assert(vk_blit_async_ok(1, 0, 1, 1) && vk_blit_async_ok(1, 0, UINT32_MAX, UINT32_MAX));
    run(NULL, 0, 0, 0, 0, "LESSRONSDOIKMPGXU");
    run("0", 0, 0, 0, 0, "LESSRONSDOIKMPGXU");
    run("1", 1, 0, 0, 0, "LESSRONSDOIKMPGXU");
    run("1", 0, 0, 0, 0, "LEFSSROAWKMCGU");
    run("1", 0, 0, 1, 0, "LEFSSROAWTKMBCGU");
    run("1", 0, 1, 0, 0, "LEFSSROAWNSDOIKMPGXU");
    run("1", 0, 0, 0, 1, "LEFSU");
    run("1", 0, 0, 0, 2, "LEFSSU");
    run("1", 0, 1, 0, 3, "LEFSSROAWNSXU");
    run("1", 0, 1, 0, 4, "LEFSSROAWNU");
    run("1", 0, 0, 1, 5, "LEFSSROAWTAU");
    run("1", 0, 0, 1, 6, "LEFSSROAWTKMBAU");
    run("1", 0, 0, 0, 7, "LEFSSROAWKAU");
    run("0", 0, 0, 0, 7, "LESSRONSDOIKXU");
    g_perf_copyable_fast = 2;
    run("1", 0, 0, 0, 0, "LEFSQSROAWKMCGU");
    cached = 1;
    run("1", 0, 0, 0, 0, "LEFSQAWKMCGU");
    grow = 1;
    g_gfx_img_any = src_image = dst_image = 1;
    run("1", 0, 0, 0, 0, "LEFSQAWKMCGU"); /* image flush and strict lookup replace scratch */
    dst_image = 1;
    run("0", 0, 0, 0, 0, "LESSRONSDOIKMPGXU"); /* destination overlay forbids an early snapshot */
    dst_image = g_gfx_img_any = 0;
    packed_depth = 1;
    run("1", 0, 0, 0, 0, "LEFSQAWKMCGU"); /* packed depth cannot overlay guest bytes */
    packed_depth = 0;
    dst_rt = 1;
    run("1", 0, 0, 0, 0, "LEFSSRONSDOIKMPGXU"); /* target flush failed */
    dst_rt = cached = 0;
    run("1", 0, 0, 0, 0, "LEFSQSROAWKMCGU"); /* writable preparation replaces scratch */
    grow = 0;
    cached = 1;
    rt_hit = 1;
    run("1", 0, 0, 1, 0, "LEFSSROAWTKMBCGU");
    full_rect = 1;
    run("1", 0, 0, 0, 0, "LEFSSROAHWKMCGU"); /* tight pitch skips initialization */
    run("1", 0, 0, 1, 0, "LEFSSROAWKMBCGU"); /* padded GOB keeps the baseline but skips deswizzle */
    run("1", 0, 1, 1, 0, "LEFSSROAWNSDOITKMBPGXU"); /* rejected async output restores both steps */
    puts("blit_async passed");
    return 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The 2D engine's blits that the GPU's own image blit can't take (a source that isn't a render target), done on the
   GPU from memory, the destination kept there (docs/GPU_OWNERSHIP.md). maxwell/fermi2d.c works out which source pixel
   each destination column and row takes (nearest sampled, scaled); here the source's surface is staged as the GPU
   sees it (guest bytes, what the GPU holds, render targets drawn over it) and taken apart into rows, the destination
   rectangle's rows are gathered through the tables (texconv.comp), a row of the rectangle a word an invocation, the
   components converted between float formats when the blit says so (TC_BLIT_FLOAT), and copied into the
   destination's rows, exactly the rectangle's bytes, which go back into its layout and are published over its span.
   Under vk_lock, in the frame's command buffer */
#include <string.h>
#include "nx/gpu/vk/vk.h"
#include "nx/gpu/renderer.h"
#include "nx/gpu/vk/blit_async.h"
#include "nx/gpu/vk/copyable_fast.h"
#include "nx/memory/own.h"
#include "nx/gpu/perf_times.h"
#include "nx/hle/services/nvdrv.h"
#include "nx/memory/mem.h"
#include "nx/runtime/platform/log.h"

int g_perf_blit_async;

static u64 up(u64 v, u64 a) { return (v + a - 1) / a * a; }

/* a plane's bytes: pitch linear rows, or a block linear surface up to its slice */
static u64 plane_span(const GpuDmaSide* s) {
    if (!s->bl) return (u64)s->pitch * (s->h ? s->h - 1 : 0) + s->wb;
    u64 gobs_x = ((u64)s->wb + 63) >> 6, rows = ((((u64)s->h + 7) >> 3) + (1u << s->bh) - 1) >> s->bh;
    return gobs_x * rows * ((u64)512 << (s->bh + s->bd)) * ((u64)(s->z >> s->bd) + 1);
}
static u8* stage_range(u64 gva, u64 span, VkBuffer* buf, u64* at) {
    u8* p = vk_stage(span, vk_stage_align(), buf, at);
    if (!p) return NULL;
    vk_guest_read(gva, span, p, *buf, *at);
    vk_rt_overlay(gva, span, *buf, *at);
    return p;
}

static int blit(const GpuBlit* b) {
    u32 n = b->x1 - b->x0, rows = b->y1 - b->y0, bd = GPU_BLIT_DST_BPP(b), nb = n * bd;
    u64 sspan = plane_span(&b->src), dspan = plane_span(&b->dst), cap, sat, dat, tat;
    u32 pa = b->src.bl ? (u32)up(b->src.wb, 16) : b->src.pitch, pb = (u32)up(nb, 4), pc = (u32)up(b->dst.wb, 16);
    /* the scratch: the source's rows, the tables, the gathered rows, the destination's rows (block linear) */
    u64 at_a = 0, at_t = up(b->src.bl ? (u64)pa * b->src.h : sspan, 16);
    u64 at_b = up(at_t + 4ull * (n + rows), 16), at_c = up(at_b + (u64)pb * rows, 16);
    u64 used = at_c + (b->dst.bl ? (u64)pc * rows : 0) + 16;
    VkBuffer sb, db, tb, scr, dst;
    u64 dst_off;
    VkCommandBuffer cb;
    VkOwnRes* d = NULL;
    int ok = 1;
    if (!n || !rows) return 1;
    perf_pass_why(PE_IMAGE);
    vk_render_end();
    if (sspan > g_vk.alloc_cap || dspan > g_vk.alloc_cap) return 0;
    /* A zero address is a dummy binding to vk_buf_copy_writable. A target flush can submit
       work and change the destination bytes, so finish it before allocating or taking snapshots. */
    int async_want = g_perf_blit_async && b->dst.addr &&
                     vk_blit_async_ok(g_perf_blit_async, own_traps(), dspan, g_vk.alloc_cap);
    if (async_want) {
        vk_release_need(b->dst.addr, dspan);
        if (g_gfx_img_any) vk_gfx_image_mem_need(b->dst.addr, dspan);
        vk_rt_before_write(b->dst.addr, dspan);
        if (vk_rt_writeback_pages_hit(b->dst.addr, dspan) ||
            (g_gfx_img_any && vk_gfx_image_pending(b->dst.addr, dspan)))
            async_want = 0;
    }
    /* Reserve capacity before preparing writable outputs. A flush can replace this buffer. */
    if (!vk_bl_scratch(used, &cap)) return 0;
    u32* t = (u32*)vk_stage(4ull * (n + rows), vk_stage_align(), &tb, &tat);
    if (!t) return 0;
    memcpy(t, b->scol, 4ull * n);
    memcpy(t + n, b->srow, 4ull * rows);
    snx_le32_array(t, (size_t)n + rows); /* the device reads the tables' words little-endian */
    VkBlMove ms = {b->src.wb, b->src.h, b->src.bh, b->src.bd, 0, b->src.h, b->src.z, 1, pa};
    VkBlMove md = {b->dst.wb, b->dst.h, b->dst.bh, b->dst.bd, b->y0, rows, b->dst.z, 1, pc};
    u64 slo = 0, shi, dlo = 0, dhi;
    const int fast = vk_copyable_fast_blit(g_perf_copyable_fast);
    /* A staged destination overlay can reuse scratch at offset zero. Only snapshot early
       if the destination was flushed above or cannot have a pending target. */
    const int try_src = fast && b->src.addr && sspan &&
                        (async_want || (!vk_rt_pages_hit(b->dst.addr, dspan) &&
                                        !(g_gfx_img_any && vk_gfx_image_pending(b->dst.addr, dspan))));
    int cached = 0;
    if (try_src) {
        vk_release_need(b->src.addr, sspan);
        if (g_gfx_img_any) vk_gfx_image_mem_need(b->src.addr, sspan);
        if (!(scr = vk_bl_scratch(used, &cap))) return 0;
        const int rt_src = vk_rt_blit_src(&b->src, sspan, scr, at_a, pa);
        cached = rt_src > 0 || (!rt_src && vk_buf_get_strict(b->src.addr, sspan, &sb, &sat));
        if (cached && !rt_src) {
            if (!(scr = vk_bl_scratch(used, &cap))) return 0;
            /* Input bindings last until the next submit. Snapshot into scratch before
               destination preparation can submit or reuse an overlapping result. */
            cb = vk_cmd();
            vk_all_barrier(cb);
            if (b->src.bl) {
                vk_bl_range(&ms, &slo, &shi);
                if (!vk_bl_move(cb, &ms, 0, sb, sat + slo, scr, at_a)) return 0;
            } else {
                VkBufferCopy src = {sat, at_a, sspan};
                rec_CmdCopyBuffer(cb, sb, scr, 1, &src);
            }
            vk_all_barrier(cb);
        }
    }
    if (!cached && !stage_range(b->src.addr, sspan, &sb, &sat)) return 0;
    dhi = dspan;
    if (b->dst.bl) vk_bl_range(&md, &dlo, &dhi);
    const int full = vk_blit_full_overwrite(fast && async_want, b->dst.bl, b->x0, b->y0, nb, rows, b->dst.wb,
                                             b->dst.pitch, b->dst.h, dlo, dhi, dspan);
    int async_dst = 0;
    if (async_want) {
        vk_buf_writable_abort();
        if (full && !b->dst.bl)
            async_dst = vk_buf_copy_writable_overwrite(b->dst.addr, (u32)dspan, &dst, &dst_off);
        else if (full) {
            u64 skip = vk_blit_full_gob_bytes(b->dst.wb, b->dst.h, b->dst.bh, b->dst.bd, b->dst.z, dspan);
            async_dst = vk_buf_copy_writable_skip(b->dst.addr, (u32)dspan, (u32)skip, &dst, &dst_off);
        } else
            async_dst = vk_buf_copy_writable(b->dst.addr, (u32)dspan, &dst, &dst_off);
    }
    if (!async_dst) {
        d = vk_own_res_new(dspan);
        if (!d || !stage_range(b->dst.addr, dspan, &db, &dat)) {
            if (d) vk_own_res_unref(d);
            return 0;
        }
        dst = d->buf;
        dst_off = 0;
    }
    if (!cached && !(scr = vk_bl_scratch(used, &cap))) {
        if (async_dst) vk_buf_writable_abort();
        if (d) vk_own_res_unref(d);
        return 0;
    }
    cb = vk_cmd();
    if (!async_dst) {
        VkBufferCopy init = {dat, 0, dspan};
        rec_CmdCopyBuffer(cb, db, dst, 1, &init);
    }
    VkBufferCopy table = {tat, at_t, 4ull * (n + rows)};
    rec_CmdCopyBuffer(cb, tb, scr, 1, &table);
    if (!cached && !b->src.bl) {
        VkBufferCopy src = {sat, at_a, sspan};
        rec_CmdCopyBuffer(cb, sb, scr, 1, &src);
    }
    vk_all_barrier(cb);
    if (!cached && b->src.bl) {
        vk_bl_range(&ms, &slo, &shi);
        ok = vk_bl_move(cb, &ms, 0, sb, sat + slo, scr, at_a);
    }
    if (ok && b->dst.bl && !(async_dst && full))
        ok = vk_bl_move(cb, &md, 0, dst, dst_off + dlo, scr, at_c);
    vk_all_barrier(cb);
    ok = ok && vk_tc_blit(cb, b->bpp, b->fmt, nb, rows, scr, used, at_a, pa, at_t, at_t + 4ull * n, scr, at_b, pb);
    vk_all_barrier(cb);
    if (ok) { /* the rectangle's bytes into the destination's rows, which go back into its layout */
        if (b->dst.bl)
            vk_copy_rows(cb, scr, at_b, pb, scr, at_c + (u64)b->x0 * bd, pc, nb, rows);
        else
            vk_copy_rows(cb, scr, at_b, pb, dst, dst_off + (u64)b->y0 * b->dst.pitch + (u64)b->x0 * bd,
                         b->dst.pitch, nb, rows);
        vk_all_barrier(cb);
        if (b->dst.bl) ok = vk_bl_move(cb, &md, 1, dst, dst_off + dlo, scr, at_c);
        vk_all_barrier(cb);
    }
    if (ok) {
        if (async_dst)
            vk_buf_writable_commit();
        else
            vk_own_publish_gva(b->dst.addr, dspan, d);
        gpu_mem_written_by(b->dst.addr, dspan, GPU_WRITER_COPY);
    } else {
        if (async_dst) vk_buf_writable_abort();
        LOG_LIMIT(4, "gpu: a 2D blit of %ux%u pixels exceeds the device's limits: skipped\n", n, rows);
    }
    if (d) vk_own_res_unref(d);
    return ok;
}
int vk_blit_mem(const GpuBlit* b) {
    int r;
    vk_lock();
    r = blit(b);
    vk_unlock();
    return r;
}

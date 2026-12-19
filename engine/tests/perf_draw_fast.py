# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the NXAevora contributors
"""Exercise the draw command filters and both lookup paths with host counters."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

vk = Path(__file__).resolve().parents[1] / "src/nx/gpu/vk"
main = (vk.parents[1] / "runtime/main.c").read_text()
render = (vk / "render.c").read_text()
buffer = (vk / "buffer.c").read_text()


def section(first, after, source=render):
    start = source.index(first)
    return source[start:source.index(after, start)]


startup = section('        const char* draw_fast = getenv("SNX_ARCEUS_PERF_DRAW_FAST");',
                  '        if (!g_perf_draw_fast &&', main)
head = r"""
#include <stdlib.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t i32;
typedef int64_t i64;
typedef u64 VkDeviceSize, VkBuffer, VkPipeline, VkPipelineLayout, VkDescriptorSet;
typedef unsigned VkIndexType;
typedef struct { float x; } VkViewport;
typedef struct { int x; } VkRect2D;
typedef struct { u32 width, height; } VkExtent2D;
typedef struct { u32 r3d[0x600], r3d_dirty, inline_indices[8]; } GpuChannel;
typedef struct { u64 gw, gva; } Surf;
static struct { u32 pend; int check; } g_draw;
enum { R3D_TARGETS = 128 };
static u32 g_vk_present, g_vk_surf_epoch, map_gen, epoch, g_wclock = 1;
static u64 gen = 1, compute, adds;
static int g_ww = 1, g_wscan_failed, g_wchg_n, g_wres_n, pending, cs_pending;
static int lookups, incomplete, probes, reads, writes, dirty, missing;
static Surf color, depth;
static u8 data[32];
static u32 vk_buf_map_gen(void) { return map_gen; }
static u64 gpu_mem_generation(void) { return gen; }
static int read_targets(GpuChannel* ch, Surf** rt, Surf** zt, u32* n) {
    (void)ch;
    ++lookups;
    ++g_vk_surf_epoch;
    memset(rt, 0, 8 * sizeof *rt);
    color.gw = depth.gw = gen;
    rt[7] = &color;
    *zt = &depth;
    *n = 8;
    return !incomplete;
}
static u64 vk_buf_adds(void) { return adds; }
static u64 vk_compute_adds(void) { return compute; }
static u32 vk_ww_epoch(void) { return epoch; }
static u32 vk_ww_now(void) { return g_wclock; }
static int vk_buf_pending(u64 a, u64 n) { assert(a && n); ++probes; return pending; }
static int vk_compute_gpu_src(u64 a, u64 n, VkBuffer* b, u64* o) {
    assert(a && n && b && o); ++probes; return cs_pending;
}
static void vk_compute_mem_need(u64 a, u64 n) { assert(a && n); ++probes; }
static const u8* gmem_ptr(u64 a, u64 n) { assert(a && n <= sizeof data); ++reads; return missing ? NULL : data; }
static int gpu_mem_dirty_since(u64 g, u64 a, u64 n) { assert(a && n); return gen != g || dirty; }
static int vk_written_since(const u8* p, u64 n, u32 ws) {
    assert(p && n); ++writes;
    return g_ww <= 0 ? -1 : ws != g_wclock;
}
static u32 snx_ld_le16(const u8* p) { return p[0] | (u32)p[1] << 8; }
static u32 snx_ld_le32(const u8* p) { return snx_ld_le16(p) | snx_ld_le16(p + 2) << 16; }
"""
body = section("int vk_ww_current(void) {", "/* fn(user,", buffer)
body += section("static struct {\n    const GpuChannel* ch;\n    Surf* rt[8];", "/* NVB197_SET_VIEWPORT")
body += section("static void draw_targets(", "static void draw_differs(")
body += section("/* A range's highest index", "/* A draw's entry above")
body += section("static int g_last_pending;", "/* SNX_ARCEUS_UPSCALER=spatial")
body += section("void vk_render_end(void) {", "    const int why =") + "}\n"
body += r"""
static int vbs, pcs, ibs;
#define rec_CmdBindVertexBuffers2(...) (++vbs)
#define rec_CmdPushConstants(...) (++pcs)
#define rec_CmdBindIndexBuffer(...) (++ibs)
static struct { int has_dynamic_stride; } g_vk;
static struct Plan { VkDeviceSize stride[33]; } plan;
static struct Key { u32 nbind; } key;
static VkBuffer vbuf[33], ibuf;
static VkDeviceSize voff[33], vsize[33], ioff;
static VkIndexType itype;
static float pc[12];
static void record(int fresh) {
    const struct Key* k = &key;
    const struct Plan* pl = &plan;
    if (fresh) memset(&g_dyn, 0, sizeof g_dyn);
"""
body += section("    if (k->nbind) {\n        const VkDeviceSize* stride", "    VkViewport vp = vk_render_viewport(r);")
body += section("    if (!(g_perf_draw_fast & 1) || draw_push", "    vk_query_draw(")
body += section("        if (!(g_perf_draw_fast & 1) || draw_indices", "        /* quads made")
cases = r"""
}
static void commands(void) {
    key.nbind = 33;
    pc[11] = 0.0f;
    g_vk.has_dynamic_stride = 1;
    record(1);
    record(0);
    int n = (g_perf_draw_fast & 1) ? 1 : 2;
    assert(vbs == n && pcs == n && ibs == n);
    if (n == 1) {
        vk_render_end();
        record(0);
        assert(pcs == 2 && vbs == 1 && ibs == 1);
        pc[11] = -0.0f;
        record(0);
        assert(pcs == 3);
        vbuf[32]++; record(0); assert(vbs == 2);
        voff[32]++; record(0); assert(vbs == 3);
        vsize[32]++; record(0); assert(vbs == 4);
        plan.stride[32]++; record(0); assert(vbs == 5);
        key.nbind--; record(0); assert(vbs == 6);
        g_vk.has_dynamic_stride = 0; record(0); assert(vbs == 7);
        plan.stride[0]++; record(0); assert(vbs == 7);
        ibuf++; record(0); assert(ibs == 2);
        ioff++; record(0); assert(ibs == 3);
        itype++; record(0); assert(ibs == 4);
        record(1); assert(ibs == 5 && pcs == 4 && vbs == 8);
        key.nbind = 0; record(0); assert(vbs == 8);
    }
    vbs = pcs = ibs = 0;
}
static GpuChannel ch, other;
static void targets(void) {
    Surf* rt[8], *zt;
    u32 n;
    g_draw.pend = R3D_TARGETS | 7;
    lookups = 0;
    vk_render_forget_state();
    draw_targets(&ch, rt, &zt, &n);
    rt[7] = zt = NULL; n = 0;
    draw_targets(&ch, rt, &zt, &n);
    assert(n == 8 && rt[7] == &color && zt == &depth);
    if (!(g_perf_draw_fast & 2)) { assert(lookups == 2); return; }
    assert(lookups == 1 && g_draw.pend == 7);
#define MISS(action) do { int old = lookups; action; draw_targets(&ch, rt, &zt, &n); assert(lookups == old + 1); } while (0)
    MISS(g_draw.pend |= R3D_TARGETS);
    MISS(ch.r3d_dirty = R3D_TARGETS);
    ch.r3d_dirty = 0;
    MISS(++gen); MISS(++map_gen); MISS(++g_vk_surf_epoch); MISS(++g_vk_present);
    MISS(vk_render_forget_state());
    MISS(g_draw.check = 1); g_draw.check = 0;
    incomplete = 1; MISS(++gen); MISS(incomplete = 0);
    color.gva = 1ull << 63; MISS(++gen); MISS(color.gva = 0);
    int old = lookups;
    draw_targets(&other, rt, &zt, &n);
    assert(lookups == old + 1);
    for (int i = 0; i < 5500; ++i) draw_targets(&other, rt, &zt, &n);
    assert(lookups == old + 1);
#undef MISS
}
static void indices(void) {
    memset(g_top_memo, 0, sizeof g_top_memo);
    memset(&ch, 0, sizeof ch);
    ch.r3d[0x5F3] = 4096;
    ch.r3d[0x5F5] = 4127;
    data[0] = 4; data[1] = 7;
    probes = reads = writes = 0;
#define TOP() draw_last_vertex(&ch, 1, 0, 2, 0)
    assert(TOP() == 7);
    int prior = writes;
    assert(draw_last_vertex(&ch, 1, 0, 2, 3) == 10);
    if (!(g_perf_draw_fast & 4)) { assert(reads == 2 && probes == 6); return; }
    assert(reads == 1 && probes == 3 && writes == prior);
    assert(draw_last_vertex(&ch, 1, 0, 2, (u32)-10) == 0);
#define RECHECK(action) do { int before = reads; action; assert(TOP() == 7 && reads == before + 1); } while (0)
    RECHECK(epoch++); RECHECK(g_wclock++); RECHECK(++g_vk_surf_epoch); RECHECK(++compute);
    RECHECK(++gen); RECHECK(++adds); RECHECK(g_wchg_n = 1); g_wchg_n = 0;
    RECHECK(g_wres_n = 1); g_wres_n = 0;
    RECHECK(g_wscan_failed = 1); g_wscan_failed = 0;
    RECHECK(g_ww = 0); RECHECK(g_ww = 1);
    prior = reads;
    ++epoch; assert(TOP() == 7 && reads == prior + 1);
    assert(TOP() == 7 && reads == prior + 1);
    // A direct-mapped collision with identical clocks must still check the guest address.
    u64 alias = 4097;
    while (top_memo_slot(alias) != top_memo_slot(4096)) ++alias;
    ch.r3d[0x5F5] = (u32)alias + 32;
    ch.r3d[0x5F3] = (u32)alias;
    data[1] = 8; assert(TOP() == 8);
    ch.r3d[0x5F3] = 4096;
    data[1] = 7; assert(TOP() == 7);
    ch.r3d[0x591] = 1; ch.r3d[0x592] = 255;
    prior = reads; assert(TOP() == 7 && reads == prior + 1);
    ch.r3d[0x591] = 0;
    assert(TOP() == 7);
    data[1] = 9; map_gen++; assert(TOP() == 9);
    ch.r3d[0x591] = 1; ch.r3d[0x592] = 9; assert(TOP() == 4);
    ch.r3d[0x592] = 4; assert(TOP() == 9);
    ch.r3d[0x591] = 0;
    assert(TOP() == 9);
    assert(draw_last_vertex(&ch, 1, 0, 1, 0) == 4);
    assert(TOP() == 9);
    // Restart masks also vary with width. Isolate the width check from those fields.
    g_top_memo[top_memo_slot(4096)].isz = 4;
    prior = reads; assert(TOP() == 9 && reads == prior + 1);
    ch.r3d[0x5F6] = 1; assert(TOP() == 2308);
    data[4] = 100; data[5] = 10;
    ch.r3d[0x5F6] = 2; assert(TOP() == 2660);
    ch.r3d[0x5F6] = 0;
    pending = 1; ++adds; assert(TOP() == ~0ull && g_last_pending);
    pending = 0; cs_pending = 1; assert(TOP() == ~0ull && !g_last_pending);
    cs_pending = 0; missing = 1; assert(TOP() == ~0ull); missing = 0;
    assert(draw_last_vertex(&ch, 0, 2, 3, 0) == 4);
    ch.inline_indices[0] = 12; assert(draw_last_vertex(&ch, 3, 0, 1, 3) == 15);
#undef RECHECK
#undef TOP
}
int main(int argc, char** argv) {
    if (argc == 2) {
""" + startup + r"""
        assert(g_perf_draw_fast == atoi(argv[1]));
        return 0;
    }
    for (g_perf_draw_fast = 0; g_perf_draw_fast <= 7; ++g_perf_draw_fast) {
        commands();
        targets();
        indices();
    }
    puts("perf_draw_fast: all eight modes passed");
}
"""
with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "draw.c"
    exe = Path(tmp) / "draw.exe"
    source.write_text(head + body + cases)
    subprocess.run((sys.argv[1:] or ["cc"]) + [str(source), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

    key = "SNX_ARCEUS_PERF_DRAW_FAST"
    env = os.environ.copy()
    env.pop(key, None)
    for value, expected in [(None, 7)] + [(str(i), i) for i in range(8)] + [
        ("", 0), ("8", 0), ("-1", 0), ("/", 0), ("1x", 0), ("07", 0),
    ]:
        if value is not None:
            env[key] = value
        subprocess.run([str(exe), str(expected)], env=env, check=True)

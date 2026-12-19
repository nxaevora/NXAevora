# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the NXAevora contributors
"""Exercise pool sizing, the graphics bind cache and record.c packets without a Vulkan device."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

SRC = Path(__file__).resolve().parents[1] / "src"
VK = SRC / "nx/gpu/vk"
main = (SRC / "nx/runtime/main.c").read_text()
start = main.index('        const char* arena = getenv("SNX_ARCEUS_PERF_OWN_ARENA")')
startup = main[start:main.index("\n", main.index("if (dyn_bad)", start))]
render = (VK / "render.c").read_text()
record = (VK / "record.c").read_text()
compute = (VK / "compute.c").read_text()
start = render.index("    const u32 nd_vs =")
counts = render[start:render.index("    u32 all_dyn[", start)]
start = compute.index("    u32 cs_dyn[")
compute_counts = compute[start:compute.index("    for (int i = 0; i < 8;", start)]
start = render.index("static u32 cb_range(")
cb_range = render[start:render.index("\n}", start) + 2]
shader_c = (VK.parent / "shader/shader.c").read_text()
start = shader_c.index("int shader_vk_set(")
set_index = shader_c[start:shader_c.index("\n}", start) + 2]
start = render.index("    VkDescriptorSet sets[2] = {vset, fset};")
bind = render[start:render.index("    if (k->nbind)", start)]
start = record.rindex("typedef struct {", 0, record.index("} SetsArgs;"))
queue = record[start:record.index("\ntypedef struct {", start)]
align = next(line for line in record.splitlines() if line.startswith("#define REC_AL("))

pipeline = (VK / "pipeline.c").read_text()
pool = pipeline[pipeline.index("static VkDescriptorType binding_type("):pipeline.index("VkPipelineLayout vk_playout(")]
start = pipeline.index("    g_vk_stage_sets = ")
guard = pipeline[start:pipeline.index("    for (int s = 0; s < 5;", start)]
shader = (VK.parent / "shader/shader.h").read_text()
bindings = "\n".join(line for line in shader.splitlines() if line.startswith(
    ("#define SNX_VKB_", "#define SH_MAXTEX ", "#define SNX_TEX_ARRAY ")))

stubs = r"""
#include <assert.h>
#include <stdlib.h>
#include "nx/gpu/vk/dyn_ubo.h"
typedef uint32_t u32, VkPipelineBindPoint, VkCommandBuffer;
typedef uint64_t u64, VkDescriptorSet, VkPipelineLayout;
typedef uint8_t u8;
enum { VK_PIPELINE_BIND_POINT_GRAPHICS = 0, VK_NULL_HANDLE = 0 };
typedef enum {
    VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
} VkDescriptorType;
typedef struct { VkDescriptorType type; u32 descriptorCount; } VkDescriptorPoolSize;
static struct { struct { struct { u32 maxBoundDescriptorSets, maxDescriptorSetUniformBuffersDynamic, maxUniformBufferRange; } limits; } props; } g_vk;
enum { ST_VS, ST_TCS, ST_TES, ST_GS, ST_FS, ST_CS };
typedef struct { u32 cbind_size[5][18]; } GpuChannel;
typedef struct { struct { u32 cbuf_max[18]; } si; } VkSh;
int g_perf_dyn_ubo, g_perf_own_arena;
static u32 g_vk_stage_sets;
#define LOG(...) ((void)0)
#define WARN(...) ((void)0)
static struct { VkPipelineLayout layout; VkDescriptorSet sets[5]; u32 dyn_offs[8], b_dyn_offs[3][4]; } g_dyn;
static unsigned hits[5], nd, queued, nqueue, seen[5][4];
static void* packets[4];
static void (*run)(const void*);
static int rec_on(VkCommandBuffer cb) { assert(cb == 1); return queued; }
static void* rec_push(void (*fn)(const void*), u64 size) {
    assert(nqueue < 4);
    run = fn;
    return packets[nqueue++] = malloc(size);
}
static void rec_commit(void) {}
static VkDescriptorSet rec_set_real(VkDescriptorSet s) { return s; }
static void vkCmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout, u32 first,
                                    u32 n, const VkDescriptorSet* sets, u32 count, const u32* dyn) {
    assert(cb == 1 && !bp && layout == g_dyn.layout && first + n <= 5);
    unsigned expected = g_perf_own_arena ? (first ? 0u : n == 1 ? 4u : 7u) : nd * n;
    assert(count == expected && !!dyn == !!count);
    hits[first]++;
    for (u32 i = 0; i < n; i++) {
        assert(sets[i] == 10 + first + i);
        unsigned width = g_perf_own_arena ? (first ? 0u : i ? 3u : 4u) : nd;
        if (width) memcpy(seen[first+i], dyn + (i ? count - width : 0), width * sizeof *dyn);
    }
}
#define vk_playout(x) requested
"""

cases = r"""
static void configure(unsigned max_sets, unsigned max_dyn) {
    g_vk.props.limits.maxBoundDescriptorSets = max_sets;
    g_vk.props.limits.maxDescriptorSetUniformBuffersDynamic = max_dyn;
""" + guard + r"""
}
static void pools(void) {
    for (int mode = 0; mode <= 3; mode++) {
        g_perf_dyn_ubo = mode;
        configure(5, 15);
        assert(g_perf_dyn_ubo == mode);
        VkDescriptorPoolSize sizes[VK_POOL_TYPES_MAX];
        u32 n = vk_pool_sizes(sizes, 1024);
        assert(n == (mode ? 6u : 5u));
        for (u32 i = 0; i < n; i++) assert(sizes[i].descriptorCount);
        assert(SNX_VKB_BLS_AO == 47 && binding_type(SNX_VKB_BLS_AO, 0) == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        assert(sizes[2].descriptorCount >= 1024u * SH_MAXTEX);
        assert(sizes[0].descriptorCount == 1024u * (22u - mode));
        if (mode) assert(sizes[5].type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC &&
                         sizes[5].descriptorCount == 1024u * mode);
        configure(4, 8);
        assert(g_vk_stage_sets == 2 && g_perf_dyn_ubo == mode);
        configure(5, 8);
        assert(g_vk_stage_sets == 5 && g_perf_dyn_ubo == (mode <= 1 ? mode : 0));
        if (mode > 1) assert(vk_pool_sizes(sizes, 1) == 5 && sizes[0].descriptorCount == 22);
    }
}
static void draw(int fs, u32 requested, u32 frag, u32 middle) {
    const VkDescriptorSet vset = 10, fset = 11, bset[3] = {12,13,14};
    int b, fresh = 0;
    VkCommandBuffer cb = 1;
    g_perf_dyn_ubo = (int)nd;
""" + counts + r"""
    u32 all_dyn[8] = {0}, b_dyn[3][4] = {0};
    if (g_perf_own_arena) {
        all_dyn[3] = middle;
        all_dyn[4] = 256;
        all_dyn[6] = frag;
    } else if (nd) {
        all_dyn[0] = 256;
        all_dyn[2*nd-1] = frag;
        b_dyn[1][nd-1] = middle;
    }
""" + bind + r"""
    /* After enqueue the caller can overwrite both the set handles and offsets. */
    memset(sets, 0, sizeof sets);
    memset(all_dyn, 0, sizeof all_dyn);
    memset(b_dyn, 0, sizeof b_dyn);
    for (unsigned i = 0; i < nqueue; i++) {
        run(packets[i]);
        free(packets[i]);
    }
    nqueue = 0;
}
static void shared_set(void) {
    GpuChannel ch = {0};
    VkSh shader = {0};
    ch.cbind_size[ST_VS][9] = 144 * 1024;
    g_vk.props.limits.maxUniformBufferRange = 256 * 1024;
    assert(cb_range(&ch, ST_VS, &shader, 9) == 65536);
    g_vk.props.limits.maxUniformBufferRange = 16384;
    assert(cb_range(&ch, ST_VS, &shader, 9) == 16384);
""" + compute_counts + r"""
    assert(set_index == 0 && nd == 4 && sizeof cs_dyn == 4 * sizeof(u32));
    for (u32 i = 0; i < 8; ++i) {
        u64 off = 256 * (i + 1);
        vk_dyn_ubo_offset_stage(g_perf_dyn_ubo, set_index, g_perf_own_arena, i, &off, cs_dyn);
    }
    assert(cs_dyn[0] == 256 && cs_dyn[1] == 1536 && cs_dyn[2] == 1792 && !cs_dyn[3]);
}
int main(int argc, char** argv) {
    if (argc == 3) {
""" + startup + r"""
        assert(g_perf_dyn_ubo == atoi(argv[1]) && g_perf_own_arena == atoi(argv[2]));
        return 0;
    }
    pools();
    for (queued = 0; queued < 2; queued++) for (nd = 0; nd <= 3; nd++) {
        memset(&g_dyn, 0, sizeof g_dyn);
        memset(hits, 0, sizeof hits);
        draw(1, 1, 512, 768);
        draw(1, 1, 512, 768);
        assert(hits[0] == 1 && hits[2] == 1 && hits[3] == 1 && hits[4] == 1);
        if (nd) assert(seen[0][0] == 256 && seen[1][nd-1] == 512 && seen[3][nd-1] == 768);
        draw(1, 1, 1024, 768);
        assert(hits[0] == 1 + !!nd && hits[3] == 1);
        draw(1, 1, 1024, 1280);
        assert(hits[0] == 1 + !!nd && hits[3] == 1 + !!nd);
        if (nd) assert(seen[1][nd-1] == 1024 && seen[3][nd-1] == 1280);
        draw(0, 2, 0, 0);
        assert(hits[0] == 2 + !!nd && hits[2] == 2 && hits[3] == 2 + !!nd && hits[4] == 2);
        draw(1, 2, 0, 0);
        assert(hits[0] == 3 + !!nd);
    }
    g_perf_own_arena = 1;
    nd = g_perf_dyn_ubo = 3;
    configure(5, 7);
    shared_set();
    assert(g_perf_dyn_ubo == 3);
    VkDescriptorPoolSize sizes[6];
    assert(vk_pool_sizes(sizes, 23) == 6);
    assert(sizes[0].descriptorCount == 22 * 23 && sizes[5].descriptorCount == 4 * 23);
    for (int s = 0; s < 5; ++s) {
        for (unsigned i = 0; i < 18; ++i) {
            int dynamic = (s < 2 && (i == 0 || i == 5 || i == 6)) || (!s && i == 9);
            assert(binding_type(SNX_VKB_CB + i, s) == (dynamic ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                                                               : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER));
        }
    }
    for (queued = 0; queued < 2; ++queued) {
        memset(&g_dyn, 0, sizeof g_dyn);
        memset(hits, 0, sizeof hits);
        draw(1, 1, 512, 768);
        draw(1, 1, 512, 768);
        assert(hits[0] == 1 && seen[0][3] == 768 && seen[1][0] == 256 && seen[1][2] == 512);
        draw(1, 1, 512, 1024);
        assert(hits[0] == 2 && seen[0][3] == 1024);
        draw(1, 1, 1280, 1024);
        assert(hits[0] == 3 && seen[1][2] == 1280);
        draw(0, 2, 0, 1536);
        assert(hits[0] == 4 && seen[0][3] == 1536 && hits[3] == 2);
    }
    configure(4, 6);
    assert(!g_perf_dyn_ubo && vk_pool_sizes(sizes, 1) == 5);
    return 0;
}
"""

with tempfile.TemporaryDirectory() as directory:
    source = Path(directory) / "bind.c"
    exe = Path(directory) / "bind.exe"
    source.write_text("\n".join([stubs, bindings, set_index, cb_range, pool, align, queue, cases]))
    subprocess.run((sys.argv[1:] or ["cc"]) + ["-I", str(SRC), str(source), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
    dyn, arena = "SNX_ARCEUS_PERF_DYN_UBO", "SNX_ARCEUS_PERF_OWN_ARENA"
    base = {k: v for k, v in os.environ.items() if k not in (dyn, arena)}
    for settings, level, enabled in [
        ({}, 3, 1), ({dyn: "0"}, 0, 1), ({arena: "0"}, 3, 0), ({dyn: "0", arena: "0"}, 0, 0),
        ({dyn: "2", arena: "1"}, 2, 1), ({dyn: "4", arena: "2"}, 0, 0), ({dyn: "", arena: ""}, 0, 0),
    ]:
        subprocess.run([str(exe), str(level), str(enabled)], env={**base, **settings}, check=True)
    print("dyn_ubo_bind: startup settings, direct and queued binds passed")

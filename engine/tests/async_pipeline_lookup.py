# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the NXAevora contributors
"""Run the production pipeline lookup with deterministic workers and link results."""
from pathlib import Path
import subprocess
import sys
import tempfile

src = Path(__file__).resolve().parents[1] / "src"
vk = src / "nx/gpu/vk"
pipeline = (vk / "pipeline.c").read_text()
render = (vk / "render.c").read_text()
main = (src / "nx/runtime/main.c").read_text()


def section(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


lookup = section(pipeline, "VkPipeline vk_pipeline_get_async(", "/* 1 with the pipeline a stand-in")
storage = section(render, "static int shader_has_storage(", "static void render_draw(")
draw = section(render, "    else if (g_perf_async_pipelines)", "    PERF_DRAW_END();")
helper = section(main, "static const char* apple_perf_env(", "\n}") + "\n}\n"
startup = section(main, "        int async_bad;", "\n        if (async_bad)")
key = section(pipeline, "static void pf_key(", "\n}") + "\n}\n"

stubs = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common/utilities/bits.h"
#include "nx/gpu/vk/async_pipelines.h"
typedef uint64_t u64;
typedef uint32_t u32;
typedef int VkPipeline, PipeKey, PfSource, PfPipe, ShXfb, ShaderInfo, PfShader;
typedef struct {
    unsigned vendorID, deviceID, driverVersion, apiVersion, pipelineCacheUUID[16];
    struct { unsigned maxPerStageDescriptorStorageImages, maxDescriptorSetStorageImages, maxFragmentDualSrcAttachments; } limits;
} VkPhysicalDeviceProperties;
static struct {
    VkPhysicalDeviceProperties props;
    int feat, has_dynamic_vi, has_divisor, has_dynamic_stride, has_shader_draw_parameters, has_feedback, has_feedback_dynamic;
    int has_provoking_last, has_vertex_robustness2, has_pipe_parts;
} g_vk;
static int g_shader_texture_arrays, g_shader_stage_point_size, g_shader_output_layer, g_shader_geometry;
static int g_shader_float16, g_shader_tessellation, g_shader_clock_scopes, g_vk_flush_denorm, g_vk_ftz;
static int g_vk_preserve_infnan, g_vk_preserve_infnan64;
static int g_vk_subgroup_stages, g_vk_stage_sets, g_vk_buffer_image_slots, g_shader_quad;
typedef struct { void* data; size_t size; } PFileMap;
#define PF_GUEST_VERSION 2
#define snx_build_commit() "test"
#define snx_build_info() "host"
#define snx_executable(x) NULL
#define plat_file_map(x,m) 1
#define plat_file_unmap(m) ((void)0)
#define vk_hash(p,n) snx_fnv1a(SNX_FNV_BASIS,p,n)

enum { VK_NULL_HANDLE, PIPE_FAST_NOT_TRIED = 0, SYNC = 10, STANDIN, FAST, MADE, WAIT };
typedef struct { int ready, p, prewarm, fast_state, fast, k; } Pipe;
static Pipe entry;
static int exists, workers, threaded, queued, saved, promoted, locked, g_pj_lock, fail, link_fast;
static u64 g_pipe_wait_ns;
static u64 g_pipe_wait_hits;
static int vk_rec_threaded(void) { return threaded; }
static int vk_pipeline_get(const PipeKey* k) { assert(k); return SYNC; }
static Pipe* pipe_entry(const PipeKey* k, int* found) {
    assert(k && !locked);
    *found = exists;
    exists = 1;
    return fail ? NULL : &entry;
}
static void pipe_promote(Pipe* p) { assert(p->prewarm); promoted++; }
static void pipe_link_try(Pipe* p) { assert(!p->fast_state); p->fast_state = 1; p->fast = link_fast; }
static void pf_pipe_record(const PipeKey* k) { assert(k == &entry.k && !locked); saved++; }
static void pm_lock(int* lock) { assert(lock == &g_pj_lock && !locked); locked = 1; }
static void pm_unlock(int* lock) { assert(lock == &g_pj_lock && locked); locked = 0; }
static int pipe_workers(void) { assert(locked); return workers; }
static void pipe_queue(Pipe* p, int q) { assert(locked && saved && q == 1 && p == &entry); queued++; }
static u64 plat_ns(void) { return 1; }
static int pipe_make(Pipe* p, int record) { assert(!locked && !record && p == &entry); return MADE; }
static int pipe_standin(Pipe* p) { assert(threaded && p == &entry && !locked); return STANDIN; }
static int pipe_wait_here(Pipe* p) { assert(!locked && p == &entry); return WAIT; }
static void reset(void) {
    assert(!locked);
    entry = (Pipe){0};
    exists = queued = saved = promoted = fail = link_fast = g_vk.has_pipe_parts = 0;
    threaded = workers = 1;
}
typedef struct { struct { int ngbuf, nimg; } si; int xs_refused; } VkSh;
static int g_perf_async_pipelines, g_vk_skipped, discarded;
static struct { int async_pipelines; } g_settings;
static VkPipeline vk_pipeline_resolve(VkPipeline h) { return h == STANDIN ? WAIT : h; }
#define draw_images_discard(x) (++discarded)
#define PERF_DRAW_RETURN() return 0
#define WARN(...) ((void)0)
"""
tests = r"""
static VkPipeline cached;
static int draw_mesh(VkSh* vs, VkSh* fs, VkSh* gs, VkSh* tcs, VkSh* tes, int xs_on, int xfb_on) {
    int bls_diff = 0, count = 36, instances = 1, async_skipped = 0;
    VkPipeline pipe;
    PipeKey key = 0;
    const PipeKey* k = &key;
    if (cached) pipe = cached;
""" + draw + r"""
    return pipe;
}
static const char* env_value;
#define getenv(key) (assert(!strcmp(key, "SNX_ARCEUS_ASYNC_PIPELINES")), env_value)
#undef __APPLE__
#if TEST_APPLE
#define __APPLE__ 1
#endif
""" + helper + r"""
#undef getenv
int main(void) {
    char a[512], b[512];
    size_t na, nb;
    pf_key(a, sizeof a, &na);
    assert(!strstr(a, " dynvi="));
    g_vk.has_dynamic_vi = 1;
    pf_key(b, sizeof b, &nb);
    assert(nb > na && strstr(b, " dynvi=1;"));
    g_vk.has_dynamic_vi = 0;
    g_vk_ftz = 2;
    pf_key(b, sizeof b, &nb);
    assert(na && na == nb && !memcmp(a, b, na));
    assert(strstr(a + na, " ftz=0 ") && strstr(b + nb, " ftz=2 "));
    g_vk.props.limits.maxFragmentDualSrcAttachments = 1;
    pf_key(b, sizeof b, &nb);
    assert(memcmp(a, b, na));
    g_vk.props.limits.maxFragmentDualSrcAttachments = 0;
    g_vk_flush_denorm = 1;
    pf_key(b, sizeof b, &nb);
    assert(memcmp(a, b, na));

    PipeKey k = 0;
    int skipped = 1;
    reset();
    threaded = 0;
    assert(vk_pipeline_get_async(&k, 0, &skipped) == SYNC && !skipped && !exists);
    threaded = 1;
    assert(vk_pipeline_get_deferred(&k) == STANDIN && saved == 1 && queued == 1);
    reset();
    assert(!vk_pipeline_get_async(&k, 1, &skipped) && skipped);
    assert(!vk_pipeline_get_async(&k, 1, NULL) && queued == 1 && saved == 1);
    entry.prewarm = 1;
    assert(!vk_pipeline_get_async(&k, 1, &skipped) && skipped && promoted == 1);
    entry.ready = 1;
    entry.p = MADE;
    assert(vk_pipeline_get_async(&k, 1, &skipped) == MADE && !skipped);
    entry.p = 0;
    assert(!vk_pipeline_get_async(&k, 1, &skipped) && !skipped);
    reset();
    workers = 0;
    assert(vk_pipeline_get_async(&k, 1, &skipped) == MADE && entry.ready && !skipped);
    assert(saved == 1 && !queued);
    entry.ready = 0;
    assert(vk_pipeline_get_async(&k, 1, &skipped) == WAIT && !skipped);
    for (int t = 0; t <= 1; t++) {
        reset();
        threaded = t;
        g_vk.has_pipe_parts = 1;
        link_fast = FAST;
        int want = t ? STANDIN : FAST;
        assert(vk_pipeline_get_async(&k, 1, &skipped) == want && !skipped);
        assert(vk_pipeline_get_async(&k, 1, &skipped) == want && !skipped);
        assert(saved == 1 && queued == 1);
    }
    reset();
    VkSh stages[5] = {0};
    VkSh* v = stages;
    const char* inputs[] = {NULL, "0", "", "2", "01", "1"};
    for (unsigned i = 0; i < sizeof inputs / sizeof *inputs; ++i) {
        env_value = inputs[i];
""" + startup + r"""
        assert(g_perf_async_pipelines == (i ? i == 5 : TEST_APPLE));
        assert(async_bad == (i >= 2 && i <= 4));
    }
    assert(!draw_mesh(v, NULL, NULL, NULL, NULL, 0, 0));
    assert(discarded == 1 && g_vk_skipped == 1 && !v->xs_refused);
    assert(draw_mesh(v, NULL, NULL, NULL, NULL, 0, 1) == STANDIN);
    assert(draw_mesh(v, NULL, NULL, NULL, NULL, 1, 0) == STANDIN);
    g_settings.async_pipelines = 1;
    for (g_perf_async_pipelines = 0; g_perf_async_pipelines <= 1; ++g_perf_async_pipelines) {
        for (cached = 0; cached <= STANDIN; cached += STANDIN) {
            assert(draw_mesh(v, NULL, NULL, NULL, NULL, 0, 1) == WAIT);
            assert(draw_mesh(v, NULL, NULL, NULL, NULL, 1, 0) == WAIT);
            if (cached) assert(draw_mesh(v, NULL, NULL, NULL, NULL, 0, 0) == STANDIN);
        }
    }
    cached = 0;
    g_perf_async_pipelines = 1;
    for (int i = 0; i < 5; ++i) {
        v[i].si.ngbuf = 1;
        assert(draw_mesh(v, v+1, v+2, v+3, v+4, 0, 0) == STANDIN);
        v[i].si.ngbuf = 0;
        v[i].si.nimg = 1;
        assert(draw_mesh(v, v+1, v+2, v+3, v+4, 0, 0) == STANDIN);
        v[i].si.nimg = 0;
    }
    fail = 1;
    assert(!draw_mesh(v, NULL, NULL, NULL, NULL, 1, 0) && v->xs_refused);
    assert(discarded == 2 && g_vk_skipped == 2 && !locked);
    return 0;
}
"""
with tempfile.TemporaryDirectory() as temp:
    source = Path(temp) / "lookup.c"
    source.write_text(stubs + key + lookup + storage + tests)
    exe = source.with_suffix(".exe")
    for apple in (0, 1):
        subprocess.run((sys.argv[1:] or ["cc"]) + [f"-DTEST_APPLE={apple}", "-I", str(src),
                                                   str(source), "-o", str(exe)], check=True)
        subprocess.run([exe], check=True)
print("async_pipeline_lookup PASS")

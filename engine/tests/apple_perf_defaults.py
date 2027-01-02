# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the NXAevora contributors
"""Check both platform branches of the startup settings with the real parsers."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

src = Path(__file__).resolve().parents[1] / "src"
main = (src / "nx/runtime/main.c").read_text()
start = main.index("static const char* apple_perf_env(")
end = main.index("static const char* default_perf_env(")
helper = main[start:main.index("\n}", end) + 2]
settings = main[main.index("        int fence_bad;"):main.index("        int batch_bad;")]
settings += main[main.index("        int ftz_unfused_bad;"):main.index("        const char* draw_fast =")]
settings += main[main.index("        int uma_own_bad;"):main.index("        const char* compute_submit =")]
start = main.rindex("        {\n", 0, main.index("            g_nvn_defer_free ="))
settings += main[start:main.index("        const char* patch_hash =", start)]
settings += main[main.index("    int aff_bad;"):main.index("    kernel_init();")]
w27_settings = main[main.index("    kernel_init();") + len("    kernel_init();"):main.index("    kernel_profile_name =")]
w28_marker = "    nvn_gt_profile_register_svc(kernel_sync_profile_set, kernel_sync_profile_take);"
w27_settings += main[main.index(w28_marker) + len(w28_marker):main.index("    dispatch_init();")]
w27_keys = (
    "W27_SVC_FAST", "W27_SYNC_FLAG", "W27_MULTI_PIN", "W27_OBJS_CACHE",
    "W27_WATCH_FAST", "W27_DISPATCH_FAST", "W27_DEFER_UNREF",
    "W28_OBJS_STRIPED", "W28_CALL_BATCH", "W28_WATCH_SINGLE_TIER",
    "W29_WATCH_PRECISE", "W29_CALL_ONE_FAST", "W29_BUF_TLS_COMPACT",
)
# (Apple default, highest valid mode). These settings also use the Apple value on other platforms.
shared = {
    "KERNEL_SPIN", "ASAGIRI_NATIVE", "ASAGIRI_ASYNC_PRESENT", "ASAGIRI_LAZY_WATCH",
    "LISTS_DEFER_FREE", "CALL_ONE", "OP_INLINE", "PERF_OVERLAP",
    "PERF_OWN_PUBLISH_BATCH", "PERF_GUEST_READ_GPU", "PERF_RELEASE_MASK",
    "PERF_COPYABLE_FAST", "PERF_PEND_BITMAP", "PERF_ALIAS_SKIP", "PERF_WRITE_SUBPAGE",
    "PERF_STAGE_HASH_SKIP", "PERF_TEX_BIND_FAST", "PERF_BIND_DEDUPE",
    *w27_keys,
}
modes = {
    "PERF_DESC_RECYCLE": (0, 1),
    "PERF_DYNAMIC_VI": (0, 1),
    "PERF_CAPTURE_COUNTS": (0, 2),
    "PERF_WW_FAST": (0, 15),
    "WIN_AFFINITY": (0, 2),
    "PERF_OVERLAP": (1, 1),
    "KERNEL_SPIN": (1, 1),  # Additional odd masks are covered in kernel_mutex.
    "ASAGIRI_NATIVE": (1, 1),
    "ASAGIRI_ASYNC_PRESENT": (2, 2),
    "ASAGIRI_LAZY_WATCH": (2, 2),
    "LISTS_DEFER_FREE": (1, 1),
    "CALL_ONE": (1, 1),
    "OP_INLINE": (1, 1),
    "PERF_REPLAY_FAST": (0, 7),
    "PERF_SMALL": (0, 15),
    "PERF_TEX_MEMO_FAST": (0, 1),
    "PERF_STAGE_MEMO": (0, 3),
    "PERF_BUF_FAST": (0, 7),
    "PERF_VCACHE": (0, 3),
    "PERF_FTZ_UNFUSED_FMA": (1, 1),
    "ASYNC_PIPELINES": (1, 1),
    "PERF_TEX_BIND_FAST": (7, 7),
    "PERF_BIND_DEDUPE": (7, 7),
    "PERF_REC_SYNC": (3, 3),
    "PERF_OWN_PUBLISH_BATCH": (1, 1),
    "PERF_STAGE_HASH_SKIP": (1, 1),
    "PERF_BARRIER_COALESCE": (15, 15),
    "PERF_RT_SAMPLE_HASH": (0, 1),
    "PERF_COPYABLE_FAST": (7, 7),
    "PERF_DEFER_CLEAR": (3, 3),
    "PERF_DEPTH_FEEDBACK": (1, 2),
    "PERF_PRESENT_FAST": (2, 2),
    "PERF_XS_BATCH": (1, 1),
    "ATLAS_FRESH": (1, 1),
    "PIPE_OVERLAP": (6, 7),
    "PERF_GUEST_READ_GPU": (3, 3),
    "PERF_BLIT_ASYNC": (1, 1),
    "PERF_BLIT2D_COPY": (2, 2),
    "PERF_RELEASE_MASK": (1, 1),
    "PERF_WRITE_SUBPAGE": (2, 2),
    "PERF_SLICE_BEGIN": (0, 1),
    "PERF_SAMPLE_PEEK": (1, 1),
    "PERF_ALIAS_SKIP": (1, 1),
    "PERF_PEND_BITMAP": (1, 1),
    "PERF_UMA_OWN": (2, 2),
    "W27_SVC_FAST": (1, 1),
    "W27_SYNC_FLAG": (1, 1),
    "W27_MULTI_PIN": (1, 1),
    "W27_OBJS_CACHE": (1, 1),
    "W27_WATCH_FAST": (1, 1),
    "W27_DISPATCH_FAST": (1, 1),
    "W27_DEFER_UNREF": (1, 1),
    "W28_OBJS_STRIPED": (1, 1),
    "W28_CALL_BATCH": (1, 1),
    "W28_WATCH_SINGLE_TIER": (1, 1),
    "W29_WATCH_PRECISE": (1, 1),
    "W29_CALL_ONE_FAST": (1, 1),
    "W29_BUF_TLS_COMPACT": (1, 1),
}
keys = [*modes, "PERF_SUBMIT_US", "PERF_FRAMES"]
prefix = "SNX_ARCEUS_"
env = os.environ.copy()
for key in [*keys, "ASAGIRI_WW_BUFFERS", "PERF_MACRO_INSTANCES_CHECK"]:
    env.pop(prefix + key, None)

# Only the format checks in this header need Vulkan SDK types.
atlas = (src / "nx/gpu/vk/atlas_fresh.h").read_text()
start = atlas.index("static inline int vk_atlas_fresh_parse(")
atlas_parse = atlas[start:atlas.index("\n}", start) + 2]
headers = """
#include "nx/runtime/platform/win_topo.h"
#include "nx/hle/kernel/kernel.h"
#define plat_affinity_init test_affinity_init
#define LOG(...) ((void)0)
#define SNX_HAVE_ASAGIRI 1
#define SNX_ASAGIRI_WATCH 1
#include "nx/gpu/nvn/nvn_cmdlist.h"
#include "nx/gpu/nvn/nvn_replay_fast.h"
#include "nx/gpu/vk/perf_small.h"
#include <stdio.h>
#include <stdlib.h>
#include "nx/gpu/vk/ftz_probe_check.h"
#include "nx/gpu/vk/async_pipelines.h"
#include "nx/gpu/vk/tex_bind_fast.h"
#include "nx/gpu/nvn/bind_dedupe.h"
#include "nx/gpu/vk/rec_sync.h"
#include "nx/gpu/vk/own_publish_batch.h"
#include "nx/gpu/vk/stage_memo.h"
#include "nx/gpu/vk/tex_memo_fast.h"
#include "nx/gpu/vk/buf_fast.h"
#include "nx/gpu/vk/vcache.h"
#include "nx/gpu/vk/stage_hash_skip.h"
#include "nx/gpu/maxwell/capture_counts.h"
#include "nx/gpu/vk/ww_fast.h"
#include "nx/gpu/vk/barrier_coalesce.h"
#include "nx/gpu/vk/pipe_overlap.h"
#include "nx/gpu/vk/rt_sample_hash.h"
#include "nx/gpu/vk/copyable_fast.h"
#include "nx/gpu/maxwell/alias_skip.h"
#include "nx/gpu/vk/slice_begin.h"
#include "nx/gpu/vk/sample_peek.h"
#include "nx/gpu/vk/pend_bitmap.h"
#include "nx/gpu/vk/defer_clear.h"
#include "nx/gpu/vk/depth_feedback.h"
#include "nx/gpu/vk/present_fast.h"
#include "nx/gpu/vk/frame_ring.h"
#include "nx/gpu/vk/blit_async.h"
#include "nx/gpu/vk/victor_perf.h"
#include "nx/gpu/vk/blit2d_copy.h"
#include "nx/gpu/vk/release_page_mask.h"
#include "nx/gpu/vk/guest_read_gpu.h"
#include "nx/gpu/vk/uma_own.h"
#include "nx/gpu/maxwell/write_subpage.h"
#include "nx/gpu/vk/xs_batch.h"
#include "nx/gpu/vk/submit_us.h"
#define WARN(...) ((void)0)
#undef __APPLE__
""" + atlas_parse + "\n"
program = """
int g_kernel_spin;
int g_w27_svc_fast;
int g_nvn_w27_sync_flag, g_nvn_w27_multi_pin, g_nvn_w27_objs_cache;
int g_nvn_w27_dispatch_fast, g_nvn_w27_defer_unref;
int g_nvn_w28_objs_striped, g_nvn_w28_call_batch;
int g_nvn_w29_call_one_fast, g_nvn_w29_buf_tls_compact;
static int g_w27_watch_fast = -1;
static void own_watch_w27_fast_set(int on) { g_w27_watch_fast = on; }
static int g_w28_watch_single_tier = -1;
static void own_watch_w28_single_tier_set(int on) { g_w28_watch_single_tier = on; }
static int g_w29_watch_precise = -1;
static void own_watch_w29_precise_set(int on) { g_w29_watch_precise = on; }
static int g_w27_logs = 0;
int g_nvn_oplist_marks, g_nvn_asagiri_ww_buffers;
int g_nvn_defer_free, g_nvn_call_one, g_nvn_op_inline;
int g_nvn_asagiri_native, g_nvn_asagiri_async_present, g_nvn_asagiri_lazy_watch;
static struct { int nvn_legacy; } g_settings;
static int g_perf_win_affinity = -1;
static void plat_affinity_init(int mode) { g_perf_win_affinity = mode; }
static int g_perf_write_subpage = -1;
static void gpu_set_write_subpage(int mode) { g_perf_write_subpage = mode; }
int main(void) {
    int g_perf_desc_recycle;
    int g_perf_dynamic_vi;
    int g_perf_overlap;
    int g_perf_replay_fast, g_macro_instances;
    int g_perf_small, g_perf_times = 0;
    int g_perf_ftz_unfused_fma, g_perf_async_pipelines, g_perf_tex_bind_fast, g_perf_bind_dedupe;
    int g_perf_tex_memo_fast, g_perf_stage_memo;
    int g_perf_buf_fast, g_perf_vcache;
    int g_perf_rec_sync, g_perf_own_publish_batch, g_perf_stage_hash_skip;
    int g_gpu_capture_counts;
    int g_perf_ww_fast;
    int g_perf_xs_batch;
    int g_perf_atlas_fresh;
    int g_perf_pipe_overlap, g_perf_rt_sample_hash;
    int g_perf_blit_async, g_perf_guest_read_gpu, g_perf_uma_own;
    int g_perf_blit2d_copy, g_perf_release_mask;
    int g_perf_slice_begin, g_perf_sample_peek, g_perf_alias_skip, g_perf_pend_bitmap;
    int g_perf_copyable_fast, g_perf_barrier_coalesce, g_perf_defer_clear, g_perf_depth_feedback, g_perf_present_fast;
    uint32_t g_vk_frames;
    int g_vk_recycle_prewait;
    uint64_t g_perf_submit_ns;
""" + settings + """
#undef LOG
#define LOG(...) (g_w27_logs++)
""" + w27_settings + """
#undef LOG
#define LOG(...) ((void)0)
"""
# Keep each output paired with its setting instead of maintaining parallel positional lists.
for key in modes:
    field = "g_" + key.lower() if key.startswith("PERF_") else "g_perf_" + key.lower()
    if key.startswith("ASAGIRI_") or key in ("CALL_ONE", "OP_INLINE"):
        field = "g_nvn_" + key.lower()
    if key in ("W27_SYNC_FLAG", "W27_MULTI_PIN", "W27_OBJS_CACHE", "W27_DISPATCH_FAST", "W27_DEFER_UNREF",
               "W28_OBJS_STRIPED", "W28_CALL_BATCH", "W29_CALL_ONE_FAST", "W29_BUF_TLS_COMPACT"):
        field = "g_nvn_" + key.lower()
    if key in ("W27_SVC_FAST", "W27_WATCH_FAST", "W28_WATCH_SINGLE_TIER", "W29_WATCH_PRECISE"):
        field = "g_" + key.lower()
    if key == "LISTS_DEFER_FREE":
        field = "g_nvn_defer_free"
    if key == "KERNEL_SPIN":
        field = "g_kernel_spin"
    if key == "PERF_CAPTURE_COUNTS":
        field = "g_gpu_capture_counts"
    program += f'    printf("%d ", {field});\n'
program += """
    printf("%llu %u %d %d", (unsigned long long)g_perf_submit_ns, g_vk_frames, g_vk_recycle_prewait, g_w27_logs);
    return g_nvn_asagiri_ww_buffers || g_macro_instances != !!(g_perf_replay_fast & NVN_REPLAY_FAST_MACRO_INST);
}
"""


def check(overrides, expected):
    run_env = env.copy()
    run_env.update({prefix + name: value for name, value in overrides.items()})
    actual = list(map(int, subprocess.check_output([exe], env=run_env, text=True).split()))
    names = keys + ["prewait", "w27_logs"]
    expected_full = dict(expected, w27_logs=sum(1 for k in w27_keys if overrides.get(k) in ("0", "1")))
    if len(actual) != len(names):
        raise AssertionError(actual)
    for name, value in zip(names, actual):
        if value != expected_full[name]:
            raise AssertionError((apple, overrides, name, expected_full[name], value))


with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "defaults.c"
    exe = source.with_suffix(".exe")
    for apple in (False, True):
        source.write_text(headers + ("#define __APPLE__ 1\n" if apple else "") + helper + "\n" + program)
        subprocess.run((sys.argv[1:] or ["cc"]) + ["-I", str(src), str(source), "-o", str(exe)], check=True)
        off = dict.fromkeys(modes, 0)
        off.update(PERF_SUBMIT_US=1000000, PERF_FRAMES=2, prewait=0)
        defaults = dict(off, PERF_BARRIER_COALESCE=7)
        defaults.update({name: modes[name][0] for name in shared})
        if apple:
            defaults.update({name: default for name, (default, _) in modes.items()})
            defaults.update(PERF_SUBMIT_US=6000000, PERF_FRAMES=3, prewait=1)
        check({}, defaults)
        check(dict.fromkeys(keys, "0"), off)
        for name, (_, maximum) in modes.items():
            for mode in range(maximum + 1):
                check({name: str(mode)}, dict(defaults, **{name: mode}))
            for value in ("", "-1", "1x" if name == "KERNEL_SPIN" else "01", str(maximum + 1)):
                check({name: value}, dict(defaults, **{name: 0}))
        for value in ("0", "1", "2", "3", "4", "", "01", "03", "3x", "-1"):
            check({"PERF_FRAMES": value}, dict(defaults, PERF_FRAMES=3 if value == "3" else 2,
                                                prewait=int(value in ("2", "3"))))
        for us in (100, 101, 1000, 6000, 12000, 99999, 100000):
            check({"PERF_SUBMIT_US": str(us)}, dict(defaults, PERF_SUBMIT_US=us * 1000))
        for value in ("0", "", "-1", "01", "99", "100001", "1e3"):
            check({"PERF_SUBMIT_US": value}, dict(defaults, PERF_SUBMIT_US=1000000))
        check({"PERF_UMA_OWN": "1", "PERF_SUBMIT_US": "12000"}, dict(defaults, PERF_UMA_OWN=1, PERF_SUBMIT_US=12000000))
print("apple_perf_defaults PASS")

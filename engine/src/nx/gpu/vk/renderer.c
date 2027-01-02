/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Vulkan renderer: the renderer interface (vk_renderer, the vkr_ functions it points to) and presenting.

   Render targets, clears, draws (gpu/vk/render.c), compute (gpu/vk/compute.c), write-backs to and reloads from
   guest memory, and presenting the game's framebuffer from its render target (or from memory, converted on the CPU,
   when no render target holds it). Everything that records runs under vk_lock(), which is reentrant: submissions and
   presents on the GPU thread (gpu/gpu.c), the menu's refresh on the main thread (vkr_refresh), screenshots on the
   thread asking, and shader results landing on whichever thread reads their memory first. Acquiring a swapchain image
   never waits for the display: with every image still on it or queued for it, that frame isn't shown (counted). */
#include "common/utilities/bits.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nx/gpu/maxwell/macro_instances.h"
#include "nx/runtime/main.h"
#include "nx/runtime/options.h"
#include "nx/gpu/gpu.h"
#include "nx/hle/services/nvdrv.h"
#include "nx/runtime/platform/backend.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include "nx/runtime/platform/stats.h"
#include "nx/gpu/vk/barrier_coalesce.h"
#include "nx/gpu/vk/present_fast.h"
#include "nx/gpu/vk/present_crop.h"
#include "nx/gpu/vk/vk.h"
#include "nx/gpu/vk/pipe_overlap.h"
#include "nx/gpu/perf_times.h"
#include "nx/gpu/frame_log.h"
#include "nx/gpu/vk/ao.h"
#include "nx/gpu/vk/foliage.h"
#include "nx/gpu/vk/vfog.h"
#include "nx/gpu/vk/scale.h"
#include "nx/gpu/vk/shot.h"
#include "nx/gpu/vk/imgui_glue.h"
#include "nx/gpu/vk/upscaler_state.h"
#include "nx/gpu/vk/debug_stats.h"
#include "nx/gpu/vk/pass_guest.h"
#include "nx/gpu/nvn/nvn_native.h"
#include "nx/gpu/nvn/nvn_asagiri.h"
#include "nx/gpu/nvn/diag/nvn_measure.h"
#include "nx/memory/mem.h"
#include "nx/memory/own.h"
#include "nx/gpu/maxwell/capture_counts.h"
#include "nx/gpu/vk/pending_pages.h"
#include "nx/gpu/vk/readwatch.h"
#include "nx/gpu/vk/xfb_order.h"
#include "nx/gpu/renderer.h"

_Static_assert(MAP_SITE_N == PERF_MAP_SITE_N, "MapSite and PerfMapSite site counts differ");

static VkSemaphore g_acquired[VK_FRAMES_MAX];
/* the CPU fallback's image, and the last presented frame for screenshots */
static Surf* g_cpu_img;
static Surf* g_last;
static u32 g_last_x, g_last_y, g_last_w, g_last_h;
static u32 g_last_transform;
/* vk_lock once around the hooks: each takes it again only as a depth count. Each took and dropped it on its own, and
   every drop let the lock go (vk_let_go) on the GPU thread's writes, the constant buffer uploads before most draws */
/* PERF-37 (research 2026-11-22 14:39, PERF_PROBES): what the hook finds pending over the bytes by kind, before it
   acts, so a run can tell whether it could answer "nothing pending" without vk_lock */
static void before_write_note(u64 gva, u64 size) {
    unsigned k = 0;
    if (size) {
        if (vk_release_pages_hit(gva, size)) k |= 1u << PBW_RELEASE;
        if (vk_buf_pages_hit(gva, size)) k |= 1u << PBW_RESULT;
        if (vk_compute_pages_hit(gva, size)) k |= 1u << PBW_COMPUTE;
        if (vk_gfx_image_pending(gva, size)) k |= 1u << PBW_IMAGE;
        if (vk_rt_pages_hit(gva, size)) k |= 1u << PBW_TARGET;
    }
    perf_bw_note(&g_perf_bw, !size, k, g_gfx_img_any != 0);
}
static void vkr_before_write(u64 gva, u64 size, int overwrite) {
    vk_lock();
    if (g_perf_vcache & VK_VCACHE_ON) vk_vcache_before_write(gva, size);
    if (g_perf_probes) before_write_note(gva, size);
    if (size && overwrite && vk_pipe_overlap_supersede(g_perf_pipe_overlap))
        vk_release_before_write(gva, size);
    else if (size)
        vk_release_need(gva, size);
    vk_buf_before_write(gva, size);
    if (size)
        vk_gfx_image_mem_need(gva, size);
    else
        vk_gfx_image_land();
    vk_compute_before_write(gva, size);
    vk_rt_before_write(gva, size);
    vk_unlock();
    if (!size) {
        nvn_asagiri_range_need_read_all();
        return;
    }
    if (!overwrite) nvn_asagiri_range_need_read(gva, size);
    const int asagiri_locked = vk_lock_depth() > 0;
    if (asagiri_locked) nvn_asagiri_range_defer_write(gva, size);
    else nvn_asagiri_range_need_write(gva, size);
}
/* All mapped results share the page index. Only images with holes need the range walk on a miss. */
static int vkr_mem_pending(u64 gva, u64 size) {
    int hit;
    vk_lock();
    hit = pend_hit(&g_pend_any, gva, size) ||
          (g_gfx_img_any && vk_gfx_image_has_unmapped() && vk_gfx_image_pending(gva, size));
    vk_unlock();
    return hit;
}
static void vkr_gfx_mem_need(u64 gva, u64 size) {
    vk_buf_mem_need(gva, size);
    vk_gfx_image_mem_need(gva, size);
}
/* the GPU range a mapping change is changing, from its begin to its end (size 0 for a change of guest memory) */
static u64 g_mapping_gva, g_mapping_size;
static void vkr_mapping_begin(const GpuMapChange* ch) {
    if (nvn_asagiri_active()) nvn_asagiri_drain_submitted();
    const int asagiri_locked = vk_lock_depth() > 0;
    if (ch->full) {
        if (ch->ncpu > 0 && ch->cpu) {
            for (int i = 0; i < ch->ncpu; i++) {
                nvn_asagiri_range_need_read_cpu(ch->cpu[i].addr, ch->cpu[i].size);
                if (asagiri_locked) nvn_asagiri_range_defer_write_cpu(ch->cpu[i].addr, ch->cpu[i].size);
                else nvn_asagiri_range_need_write_cpu(ch->cpu[i].addr, ch->cpu[i].size);
            }
        } else if (ch->ncpu == 0) {
            nvn_asagiri_range_need_read_all();
            if (asagiri_locked) nvn_asagiri_range_defer_write_all();
            else nvn_asagiri_range_need_write_all();
        }
    } else if (ch->size > 0) {
        nvn_asagiri_range_need_read(ch->gva, ch->size);
        if (asagiri_locked) nvn_asagiri_range_defer_write(ch->gva, ch->size);
        else nvn_asagiri_range_need_write(ch->gva, ch->size);
    }
    vk_lock();
    const u64 t0 = g_perf_times ? plat_ns() : 0;
    const u64 landed0 = g_perf_times ? vk_buf_held_landed() : 0;
    g_mapping_gva = ch->gva;
    g_mapping_size = ch->full ? 0 : ch->size;
    /* Both pending staging copies and live host imports need the old mapping.
       Complete them here, before mem.c takes its block lock and unmaps. */
    const int cache_unmap = ch->full && (g_perf_vcache & VK_VCACHE_ON);
    if (cache_unmap) vk_vcache_on_cpu_unmap(ch->cpu, ch->ncpu);
    const u64 checked_submit = cache_unmap && g_vk.has_host_import ? vk_submit_number() : 0;
    vk_release_drain();
    if (ch->full) {
        if (ch->ncpu > 0 && ch->ncpu <= (int)READWATCH_SPANS) {
            ReadWatchSpan spans[READWATCH_SPANS];
            for (int i = 0; i < ch->ncpu; i++) {
                spans[i].addr = ch->cpu[i].addr;
                spans[i].size = ch->cpu[i].size;
            }
            readwatch_unmap(spans, (unsigned)ch->ncpu);
        } else
            readwatch_unmap(NULL, 0);
        if (ch->ncpu > 0)
            vk_buf_land_map_cpu(ch->cpu, ch->ncpu);
        else
            vk_buf_land_map();
        vk_gfx_image_land();
        vk_compute_land();
        /* A drain can submit a disjoint upload whose new host import also
           spans the retiring pages. Retire that import before unmapping. */
        if (checked_submit && checked_submit != vk_submit_number()) vk_vcache_on_cpu_unmap(ch->cpu, ch->ncpu);
    } else {
        vk_buf_mem_need_map(ch->gva, ch->size);
        vk_gfx_image_mem_need(ch->gva, ch->size);
        vk_compute_mem_need_map(ch->gva, ch->size);
        /* Images still describe the old backing until the page table changes. */
        vk_rt_before_write(ch->gva, ch->size);
    }
    if (g_perf_times)
        perf_map_site_add(&g_perf_map_site, ch->site, 1, vk_buf_held_landed() - landed0, plat_ns() - t0);
}
/* the pages changed count what is pending at the guest pages they show now. A change of guest memory (full) leaves
   the GMMU as it was: pending pages are compared by address, and freed memory is landed first */
static u64 g_mapping_changes;
static u64 vkr_report_gen(void) {
    return __atomic_load_n(&g_pend_any.adds, __ATOMIC_RELAXED) + vk_gfx_image_adds() +
           __atomic_load_n(&g_mapping_changes, __ATOMIC_RELAXED) + vk_release_head();
}

static void vkr_mapping_end(void) {
    __atomic_fetch_add(&g_mapping_changes, 1, __ATOMIC_RELAXED);
    vk_buf_mapping_changed();
    pend_remap(g_mapping_gva, g_mapping_size);
    g_mapping_size = 0;
    vk_unlock();
}

/* 0 when Vulkan can't run here */
static int vkr_start(void) {
    if (!vk_init()) return 0;
    g_vk_scale = vk_render_scale(g_settings.render_resolution); /* render_resolution is a choice of sizes (settings.txt) */
    g_vk_anisotropy = g_settings.anisotropic_filtering; /* the sampler table keeps what it makes: anisotropy applies at start */
    if (g_vk_anisotropy > 1 && !g_vk.feat.samplerAnisotropy)
        LOG("vulkan: this GPU has no anisotropic filtering, so anisotropy=%d does nothing\n", g_vk_anisotropy);
    LOG("vulkan: render resolution %s (%.2fx)\n", vk_render_word(g_settings.render_resolution), g_vk_scale);
    if (!vk_scale_fits(g_vk_scale)) {
        u64 usage, budget;
        vk_mem_use(&usage, &budget);
        LOG("vulkan: WARNING: render targets at %.2fx need about %llu MB and the GPU memory budget is %llu MB: the game "
            "may run out of memory (set render_resolution lower)\n",
            g_vk_scale, (unsigned long long)vk_scale_memory_mb(g_vk_scale), (unsigned long long)(budget >> 20));
    }
    vk_cmd_init();
    vk_pipeline_init();
    vk_own_init(); /* GPU engines' results stay on the GPU where guest memory can be trapped (memory/own.c) */
    g_gpu_before_write = vkr_before_write;
    g_gpu_mapping_begin = vkr_mapping_begin;
    g_gpu_mapping_end = vkr_mapping_end;
    g_gpu_mem_changed = vk_mem_changed;
    VkSemaphoreCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (!g_opt_headless)
        for (u32 i = 0; i < g_vk_frames; i++)
            if (!VK_OK(vkCreateSemaphore(g_vk.dev, &sci, NULL, &g_acquired[i]))) return 0;
    if (!nvn_asagiri_start()) return 0;
    g_renderer_up = 1; /* a renderer is active */
    return 1;
}

/* ------------------------------------------------------------ the front end's calls */
/* a new epoch: the caches that trust what they checked in this one (buffers, constant buffers, shaders) check again */
static void vkr_mem_may_have_changed(void) {
    __atomic_add_fetch(&g_vk_epoch, 1, __ATOMIC_RELAXED);
    vk_ww_new_epoch();
}
static void vkr_draw_texture(GpuChannel* ch) {
    vk_lock();
    vk_render_draw_texture(ch);
    vk_unlock();
}
static void vkr_clear(GpuChannel* ch, u32 v) {
    vk_lock();
    vk_render_clear(ch, v);
    vk_unlock();
}
static void vkr_draw(GpuChannel* ch, int indexed, u32 topology, u32 first, u32 count, u32 bv, u32 bi, u32 instances) {
    /* a draw predicated on the GPU (gpu.h render_pred) counts too: whether it runs isn't known here without the wait
       the predicate is there to avoid, and the counters made up from this (maxwell/engines.c counter_report) only
       stand in for what the console counts, growing with the work given */
    g_draws++;
    vk_lock();
    vk_render_draw(ch, indexed, topology, first, count, bv, bi, instances);
    vk_unlock();
}
static void vkr_samples_reset(GpuChannel* ch) {
    vk_lock();
    vk_query_reset(ch->id);
    vk_unlock();
}
static void vkr_samples_enable(GpuChannel* ch, int on) {
    vk_lock();
    vk_query_enable(ch->id, on);
    vk_unlock();
}
static int vkr_samples_report(GpuChannel* ch, u64 gva, u32 len, u64 ticks) {
    vk_lock();
    int r = vk_query_report(ch->id, gva, len, ticks);
    vk_unlock();
    return r;
}

int g_perf_barrier_coalesce;
enum { PRESENT_REPORT_FRAMES = 600 };
static struct {
    u64 kinds[3], emitted, elided;
} g_method_barriers;

static void barrier_line(void) {
    const double frames = PRESENT_REPORT_FRAMES;
    LOG("perf-barrier-coalesce: k0=%.2f k2=%.2f k4=%.2f emitted=%.2f elided=%.2f per frame\n",
        g_method_barriers.kinds[0] / frames, g_method_barriers.kinds[1] / frames, g_method_barriers.kinds[2] / frames,
        g_method_barriers.emitted / frames, g_method_barriers.elided / frames);
    memset(&g_method_barriers, 0, sizeof g_method_barriers);
}

static void vkr_method_barrier(int kind)
{
	VkMemoryBarrier2 mb = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
		.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
		.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
		.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
		.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT |
				 VK_ACCESS_2_MEMORY_WRITE_BIT,
	};
	VkDependencyInfo di = {
		.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
		.memoryBarrierCount = 1,
		.pMemoryBarriers = &mb,
	};

	/* Texture descriptors are read at every bind. Surface transitions and
	 * memory write tracking supply their ordering without expiring caches.
	 */
	if (kind == 1 || kind == 3)
		return;

	vk_lock();
	if (kind == 5) {
		/* Content caches keep their modules. Only address shortcuts expire. */
		g_vk.shader_generation++;
		vk_unlock();
		return;
	}
	const int mode = g_perf_barrier_coalesce;
	if (mode && (kind == 0 || kind == 2 || kind == 4)) {
		g_method_barriers.kinds[kind / 2]++;
		if (!vk_barrier_should_emit(mode, kind, vk_render_is_open(), vk_render_has_feedback(),
					    g_full_barrier_clean)) {
			/* Skipping a fragment barrier preserves the pass and does not establish a full barrier. */
			g_method_barriers.elided++;
			vk_unlock();
			return;
		}
		g_method_barriers.emitted++;
	}
	vk_render_end();
	/* CPU-visible releases wait for completion in the release path. */
	rec_CmdPipelineBarrier2(vk_cmd(), &di);
	if (mode & VK_BARRIER_REPEAT) g_full_barrier_clean = 1;
	vk_unlock();
}
static int vkr_blit(const Surf2D* s, const Surf2D* d, int dx, int dy, int dw, int dh, double sx, double sy, double sdx,
                    double sdy) {
    vk_lock();
    int r = vk_blit2d(s, d, dx, dy, dw, dh, sx, sy, sdx, sdy);
    vk_unlock();
    return r; /* 0: the front end copies through memory, with the renderer's rt_flush and rt_reload around it */
}
static int vkr_vic_compose(const VicJob* j) { return vk_vic_compose(j); } /* it takes vk_lock */
static int vkr_nvdec_write(const NvdecPic* p) { return vk_nvdec_write(p); }   /* it takes vk_lock */
static void* vkr_nvdec_hw_device(void) { return vk_nvdec_hw_device(); }
static int vkr_dma_copy(const GpuDmaOp* o) { return vk_dma_copy(o); }         /* it takes vk_lock */
static int vkr_blit_mem(const GpuBlit* b) { return vk_blit_mem(b); }          /* it takes vk_lock */
static void vkr_rt_flush(u64 gva) {
    vk_lock();
    vk_gfx_image_mem_need(gva, 1);
    vk_rt_flush(gva);
    vk_unlock();
}
static void vkr_rt_reload(u64 gva) {
    vk_lock();
    vk_rt_reload(gva);
    vk_unlock();
}
static void vkr_dispatch(GpuChannel* ch, const u32* q, u64 code) {
    if (!g_settings.compute_dispatches) return;
    r3d_pending_flush(); /* a merged draw the front end is holding comes first */
    vk_lock();
    vk_dispatch(ch, q, code);
    vk_unlock();
}
/* Pending shader results land before the stream signals or waits. */
static void vkr_before_syncwait(void) {
    SNX_ZONE(z, "vk before syncwait");
    vk_buf_land_syncwait();
    vk_gfx_image_land();
    vk_compute_land();
}
static void vkr_stream_incr(u32 id) { vk_release_incr(id); }
static int vkr_stream_incr_overlap(u32 id) { return vk_release_incr_overlap(id); }

/* ------------------------------------------------------------ presenting */
/* the frame from memory when no render target holds it (the game drew it on the CPU, or a video frame): staged as it
   is, deswizzled and converted on the GPU (vk/blocklinear.c, vk/texconv.c) */
static Surf* cpu_frame(u64 cpu_addr, u32 w, u32 h, u32 pitch, u32 layout, u32 bhl, u32 fmt) {
    if (g_cpu_img && (g_cpu_img->w != w || g_cpu_img->h != h)) {
        vk_defer_image(g_cpu_img->img, g_cpu_img->mem, VK_NULL_HANDLE, g_cpu_img->att);
        if (g_last == g_cpu_img) g_last = NULL;
        free(g_cpu_img);
        g_cpu_img = NULL;
    }
    if (!g_cpu_img) {
        g_cpu_img = calloc(1, sizeof *g_cpu_img);
        if (!g_cpu_img) return NULL;
        g_cpu_img->w = g_cpu_img->sw = w;
        g_cpu_img->h = g_cpu_img->sh = h;
        g_cpu_img->f = vk_rt_format(0xD5); /* RGBA8 */
        g_cpu_img->layout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                .imageType = VK_IMAGE_TYPE_2D,
                                .format = VK_FORMAT_R8G8B8A8_UNORM,
                                .extent = {w, h, 1},
                                .mipLevels = 1,
                                .arrayLayers = 1,
                                .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
        VmaAllocationCreateInfo aci = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (!VK_OK(vmaCreateImage(g_vk.vma, &ii, &aci, &g_cpu_img->img, &g_cpu_img->mem, NULL))) {
            free(g_cpu_img);
            g_cpu_img = NULL;
            return NULL;
        }
        vk_mem_track(g_cpu_img->mem);
    }
    /* its bytes, staged as they are: a block linear one's whole rows of blocks, a pitch linear one's rows (and
       16 bytes, as a conversion reads whole words and a row of 2 byte pixels may end inside one) */
    u32 bpp = fmt == 4 || fmt == 6 || fmt == 7 ? 2 : 4, row_bytes = w * bpp;
    u32 stride = pitch > row_bytes ? pitch : row_bytes, bl = layout == 3; /* libnx's NvLayout: 3 block linear */
    VkBlMove m = {stride, h, bhl, 0, 0, h, 0, 1, (stride + 15) & ~15u};
    u64 lo = 0, hi = (u64)stride * h, at, cap;
    if (bl) vk_bl_range(&m, &lo, &hi);
    if (cpu_addr >= AS_SIZE || hi > AS_SIZE - cpu_addr) {
        WARN_LIMIT(5, "vi: buffer at %llx runs outside guest memory, not shown\n", (unsigned long long)cpu_addr);
        return NULL;
    }
    /* a pitch linear one whose rows don't start on words is staged a row at a time into rows that do */
    u32 in_pitch = bl ? m.lin_pitch : stride % 4 ? (row_bytes + 3) & ~3u : stride;
    u64 staged_size = bl || in_pitch == stride ? hi : (u64)in_pitch * h;
    VkBuffer staged;
    u8* p = vk_stage(staged_size + 16, vk_stage_align(), &staged, &at);
    if (!p) return NULL;
    /* a CPU address (nvmap's), in the guest's address space: what the GPU holds of it (VIC's picture) is copied on
       the GPU */
    if (bl || in_pitch == stride)
        vk_cpu_read(cpu_addr, hi, p, staged, at);
    else
        for (u32 y = 0; y < h; y++)
            vk_cpu_read(cpu_addr + (u64)y * stride, row_bytes, p + (u64)y * in_pitch, staged, at + (u64)y * in_pitch);
    memset(p + staged_size, 0, 16);
    /* deswizzled and converted to RGBA8 on the GPU, in the scratch buffer: the linear rows, then the converted ones */
    int conv = vk_tc_vi_converts(fmt);
    VkTcShape tc = conv ? vk_tc_vi_shape(fmt, w) : (VkTcShape){.out_texels = in_pitch / 4};
    u64 lin = bl ? (u64)m.lin_pitch * h : 0, out = (lin + 15) & ~15ull;
    u64 need = out + (conv ? (u64)tc.out_texels * 4 * h : 0);
    VkBuffer scratch = need ? vk_bl_scratch(need, &cap) : VK_NULL_HANDLE;
    if (need && !scratch) return NULL;
    VkCommandBuffer cb = vk_cmd();
    VkBuffer from = staged;
    u64 from_at = at;
    if (bl || conv) vk_bl_barrier(cb, 1);
    if (bl) {
        if (!vk_bl_move(cb, &m, 0, staged, at, scratch, 0)) return NULL;
        vk_bl_barrier(cb, 0);
        from = scratch;
        from_at = 0;
    }
    if (conv) {
        if (!vk_tc_convert_vi(cb, fmt, w, h, from, from_at, in_pitch, scratch, out)) return NULL;
        vk_bl_barrier(cb, 0);
        from = scratch;
        from_at = out;
    }
    vk_surf_use(cb, g_cpu_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkBufferImageCopy c = {.bufferOffset = from_at,
                           .bufferRowLength = tc.out_texels,
                           .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                           .imageExtent = {w, h, 1}};
    rec_CmdCopyBufferToImage(cb, from, g_cpu_img->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    return g_cpu_img;
}

static int is_srgb(VkFormat f) {
    return f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
}

static int g_sc_srgb; /* what the swapchain was asked for (the surface may not have it) */
/* the window's surface: lost while the app is in the background (Android), made anew when it comes back */
static u32 g_generation;
static int g_lost;
static u64 g_shown_ns; /* when the game last gave the window a frame (atomic: vkr_refresh reads it unlocked) */
/* a blit's source flipped as the frame's Android transform says (FlipH 1, FlipV 2): the endpoints swapped */
static void flip_src(VkImageBlit* b, u32 transform) {
    if (transform & 1) {
        i32 x = b->srcOffsets[0].x;
        b->srcOffsets[0].x = b->srcOffsets[1].x;
        b->srcOffsets[1].x = x;
    }
    if (transform & 2) {
        i32 y = b->srcOffsets[0].y;
        b->srcOffsets[0].y = b->srcOffsets[1].y;
        b->srcOffsets[1].y = y;
    }
}

/* SNX_ARCEUS_LATENCY_PROBE (gpu/frame_log.h): each game frame's picture blitted to LAT_W x LAT_H and copied for the
   host, read once its submission is done, in present order and never waited for. A ring entry is busy until read */
#define LAT_RING 4u
typedef struct {
    VkImage img;
    VmaAllocation img_mem, buf_mem;
    VkBuffer buf;
    const u8* px;
    u64 submit;
    LatPresent p;
} LatPicture;
static LatPicture g_lat[LAT_RING];
static u32 g_lat_head, g_lat_tail;
static int g_lat_failed, g_lat_has_prev;
static u8 g_lat_prev[LAT_W * LAT_H * 4];
static void lat_put(const char* line) { LOG("%s\n", line); }
static int lat_make(LatPicture* e) {
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM,
                            .extent = {LAT_W, LAT_H, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (!VK_OK(vmaCreateImage(g_vk.vma, &ii, &ai, &e->img, &e->img_mem, NULL))) return 0;
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                             .size = LAT_W * LAT_H * 4,
                             .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                             .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VmaAllocationCreateInfo bai = {
        .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    VmaAllocationInfo info;
    if (!VK_OK(vmaCreateBuffer(g_vk.vma, &bi, &bai, &e->buf, &e->buf_mem, &info))) {
        vmaDestroyImage(g_vk.vma, e->img, e->img_mem);
        e->img = VK_NULL_HANDLE;
        return 0;
    }
    vk_mem_track(e->img_mem);
    vk_mem_track(e->buf_mem);
    e->px = info.pMappedData;
    return 1;
}
/* the entries whose submission is done, oldest first: each one's difference to the picture before */
static void lat_collect(void) {
    const u64 done = vk_submit_done();
    while (g_lat_tail != g_lat_head && g_lat[g_lat_tail % LAT_RING].submit <= done) {
        LatPicture* e = &g_lat[g_lat_tail++ % LAT_RING];
        vmaInvalidateAllocation(g_vk.vma, e->buf_mem, 0, VK_WHOLE_SIZE);
        e->p.diff = g_lat_has_prev ? latency_picture_diff(e->px, g_lat_prev, LAT_W * LAT_H) : -1;
        memcpy(g_lat_prev, e->px, sizeof g_lat_prev);
        g_lat_has_prev = 1;
        latency_result(&g_latency, &e->p, lat_put);
    }
}
/* the game frame's shown rectangle of src, blitted and copied into the next entry: the entry, or NULL when none is
   free or the probe could not make one. Outside a pass */
static LatPicture* lat_picture(Surf* src, u32 transform) {
    lat_collect();
    if (g_lat_failed || !g_lat_next.no || !g_last_w || !g_last_h || g_lat_head - g_lat_tail >= LAT_RING) return NULL;
    LatPicture* e = &g_lat[g_lat_head % LAT_RING];
    if (!e->img && !lat_make(e)) {
        g_lat_failed = 1;
        WARN("arceus-latency: the probe's picture could not be made, no picture differences from here on\n");
        return NULL;
    }
    VkCommandBuffer cb = vk_cmd();
    vk_surf_use(cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT,
                VK_ACCESS_2_TRANSFER_READ_BIT);
    vk_barrier(cb, e->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_BLIT_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
               VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, src->base_layer, 1},
                        .srcOffsets = {{(i32)g_last_x, (i32)g_last_y, 0},
                                       {(i32)(g_last_x + g_last_w), (i32)(g_last_y + g_last_h), 1}},
                        .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                        .dstOffsets = {{0, 0, 0}, {(i32)LAT_W, (i32)LAT_H, 1}}};
    flip_src(&blit, transform);
    rec_CmdBlitImage(cb, src->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     1, &blit, VK_FILTER_LINEAR);
    vk_barrier(cb, e->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {LAT_W, LAT_H, 1}};
    rec_CmdCopyImageToBuffer(cb, e->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->buf, 1, &c);
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                           .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
                           .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                           .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    rec_CmdPipelineBarrier2(cb, &di);
    e->submit = vk_submit_number(); /* the copy goes with the next submission */
    e->p = g_lat_next;
    g_lat_head++;
    return e;
}

#if defined(SNX_TRACY)
/* The heap the caches manage, as vk_mem_use reads it for their own trimming, in bytes (the plot is a Memory one). */
static void gpu_memory_plots(void) {
    u64 used, budget;
    vk_mem_use(&used, &budget);
    SNX_PLOT("gpu memory", used);
    SNX_PLOT("gpu memory budget", budget);
}
#endif

/* The upscaler and quality values of ImguiFrame are those of the getter's state (upscaler_state.h). */
_Static_assert(IMGUI_UPSCALER_NONE == VK_UPSCALER_STATE_NONE && IMGUI_UPSCALER_DLSS == VK_UPSCALER_STATE_DLSS &&
                   IMGUI_UPSCALER_FSR == VK_UPSCALER_STATE_FSR && IMGUI_UPSCALER_XESS == VK_UPSCALER_STATE_XESS &&
                   IMGUI_UPSCALER_SPATIAL == VK_UPSCALER_STATE_SPATIAL,
               "the upscaler values of ImguiFrame");
_Static_assert(IMGUI_UPSCALING_NATIVE == VK_UPSCALER_STATE_QUALITY_NATIVE &&
                   IMGUI_UPSCALING_QUALITY == VK_UPSCALER_STATE_QUALITY_QUALITY &&
                   IMGUI_UPSCALING_BALANCED == VK_UPSCALER_STATE_QUALITY_BALANCED &&
                   IMGUI_UPSCALING_PERFORMANCE == VK_UPSCALER_STATE_QUALITY_PERFORMANCE &&
                   IMGUI_UPSCALING_ULTRA_PERFORMANCE == VK_UPSCALER_STATE_QUALITY_ULTRA_PERFORMANCE,
               "the upscaling quality values of ImguiFrame");

/* the clear part of the swapchain, x, y, w and h in its pixels: the window's part clear of the system's bars, scaled to
   the extent the surface may have clamped, or the whole image where the bars are not known */
void vk_ui_clear_part(int safe[4]) {
    u32 sw = g_vk.sc_extent.width, sh = g_vk.sc_extent.height, cx = 0, cy = 0, cw = sw, ch = sh;
    int sx, sy, sww, swh;
    backend_window_safe(&sx, &sy, &sww, &swh);
    if (g_vk.sc_win_w > 0 && g_vk.sc_win_h > 0 && sww > 0 && swh > 0 && sx + sww <= g_vk.sc_win_w &&
        sy + swh <= g_vk.sc_win_h) {
        cx = (u32)((u64)sw * (u32)sx / (u32)g_vk.sc_win_w);
        cy = (u32)((u64)sh * (u32)sy / (u32)g_vk.sc_win_h);
        cw = (u32)((u64)sw * (u32)sww / (u32)g_vk.sc_win_w);
        ch = (u32)((u64)sh * (u32)swh / (u32)g_vk.sc_win_h);
    }
    safe[0] = (int)cx;
    safe[1] = (int)cy;
    safe[2] = (int)cw;
    safe[3] = (int)ch;
}

int g_perf_present_fast = 0;

/* Use one recording stream for the entire pass. ImGui issues direct commands, so drain first only in that case. */
static void present_merged(VkCommandBuffer cb, VkImage sc, VkImageView view, VkDescriptorSet set, Surf* src,
                           const float uv[4], const int rect[4], int full_cover, int direct) {
    const VkPipelineStageFlags2 color = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkAccessFlags2 write = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    VkRenderingAttachmentInfo at = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                    .imageView = view,
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = full_cover ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_CLEAR,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                    .clearValue.color = {{0, 0, 0, 1}}};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                          .renderArea = {{0, 0}, g_vk.sc_extent},
                          .layerCount = 1,
                          .colorAttachmentCount = 1,
                          .pColorAttachments = &at};
    vk_render_end();
    if (direct) {
        vk_rec_sync();
        vk_barrier_mark_dirty();
        vk_ui_barrier_direct(cb, sc, color, 0, VK_IMAGE_LAYOUT_UNDEFINED, color, write, at.imageLayout);
        vkCmdBeginRendering(cb, &ri);
        vk_postfx_present_record(cb, set, src->sw, src->sh, uv, rect, 1);
        vk_imgui_record_inpass(cb);
        vkCmdEndRendering(cb);
        vk_render_forget_state();
        vk_ui_barrier_direct(cb, sc, color, write, at.imageLayout, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0,
                             VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    } else {
        vk_barrier(cb, sc, VK_IMAGE_ASPECT_COLOR_BIT, color, 0, VK_IMAGE_LAYOUT_UNDEFINED, color, write, at.imageLayout);
        rec_CmdBeginRendering(cb, &ri);
        vk_postfx_present_record(cb, set, src->sw, src->sh, uv, rect, 0);
        rec_CmdEndRendering(cb);
        vk_render_forget_state();
        vk_barrier(cb, sc, VK_IMAGE_ASPECT_COLOR_BIT, color, write, at.imageLayout, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
                   0, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    }
}

/* Return the stage of the first swapchain barrier for the acquire semaphore wait. */
static VkPipelineStageFlags2 present_frame(VkCommandBuffer cb, VkImage sc, Surf* src, u32 fw, u32 fh,
                                           u32 transform, int game, int srgb) {
    int scaling = __atomic_load_n(&g_settings.scaling_filter, __ATOMIC_RELAXED);
    int scaled = src && game && vk_postfx_scale_ready(g_vk.sc_format, scaling);
    int aa = src && game ? __atomic_load_n(&g_settings.anti_aliasing, __ATOMIC_RELAXED) : 0;
    if (src && game)
        LOG_LIMIT(3, "vulkan: the frame shown is %ux%u (guest %ux%u), AA %d, scaling %d\n", src->sw, src->sh,
                  src->w, src->h, aa, scaling);

    /* Center the largest rectangle of the frame's aspect inside the part clear of system bars. */
    int safe[4];
    vk_ui_clear_part(safe);
    u32 cw = (u32)safe[2], ch = (u32)safe[3], dw = 0, dh = 0;
    if (src && fw && fh) {
        dw = cw;
        dh = (u32)((u64)cw * fh / fw);
        if (dh > ch) {
            dh = ch;
            dw = (u32)((u64)ch * fw / fh);
        }
    }
    i32 dx = safe[0] + (i32)((cw - dw) / 2), dy = safe[1] + (i32)((ch - dh) / 2);
    int full = vk_present_full_cover(src != NULL, fw, fh, dx, dy, dw, dh, g_vk.sc_extent.width, g_vk.sc_extent.height);
    u32 game_w = src && game ? g_last_w : fw, game_h = src && game ? g_last_h : fh;
    u32 frame = game ? g_vk_present + 1 : g_vk_present;
    VkUpscalerState upscaler = {0};
    if (src) vk_temporal_upscaler_state(&upscaler);
    imgui_frame_upscaler(upscaler.kind, upscaler.quality, upscaler.in_w, upscaler.in_h, upscaler.out_w, upscaler.out_h);

    VkImageView sc_view = VK_NULL_HANDLE, from_view = VK_NULL_HANDLE;
    int prepared = 0, drawn = 0, menu = 0;
    int color_ok = src && !src->f.depth && !src->f.is_int && !src->member && src->layers == 1;
    int match = srgb == g_vk.sc_srgb;
    if (g_perf_present_fast >= 2 && dw && dh && !scaled && match && color_ok) {
        sc_view = vk_ui_swapchain_view(sc);
        if (sc_view && vk_postfx_present_ready(g_vk.sc_format)) {
            vk_render_end(); /* uploads from prepare must also be outside the game's pass */
            drawn = vk_imgui_prepare(cb, game_w, game_h, frame, &menu);
            prepared = 1;
        }
    }
    int candidate = vk_present_fast_use_merge(g_perf_present_fast, src != NULL, fw, fh, scaled, match, color_ok,
                                               menu, sc_view != VK_NULL_HANDLE, prepared);
    int sampling = scaled || candidate;
    VkImage blit_from = src && game ? vk_postfx_apply(cb, src, aa, sampling, &from_view) : VK_NULL_HANDLE;
    if (src && !blit_from) {
        if (sampling) {
            vk_surf_use(cb, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            from_view = src->att;
        } else
            vk_surf_use(cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT,
                        VK_ACCESS_2_TRANSFER_READ_BIT);
        blit_from = src->img;
    }
    VkDescriptorSet set = candidate && from_view ? vk_postfx_present_set(from_view) : VK_NULL_HANDLE;
    int use_merge = set != VK_NULL_HANDLE;
    if (candidate && !use_merge) {
        /* The AA output has its own layout. Restore the actual blit source before touching the swapchain. */
        if (blit_from == src->img)
            vk_surf_use(cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT,
                        VK_ACCESS_2_TRANSFER_READ_BIT);
        else
            vk_barrier(cb, blit_from, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT,
                       VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    }

    int skip = vk_present_fast_skip_clear(g_perf_present_fast, full, scaled);
    int kind = vk_present_wait_stage_kind(use_merge, skip);
    VkPipelineStageFlags2 stage = kind == VK_PRESENT_WAIT_COLOR ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT
                                  : kind == VK_PRESENT_WAIT_BLIT ? VK_PIPELINE_STAGE_2_BLIT_BIT
                                                                 : VK_PIPELINE_STAGE_2_CLEAR_BIT;
    if (!use_merge) {
        vk_barrier(cb, sc, VK_IMAGE_ASPECT_COLOR_BIT, stage, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                   stage, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        if (!skip) {
            VkClearColorValue black = {{0, 0, 0, 1}};
            VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            rec_CmdClearColorImage(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
            vk_barrier(cb, sc, VK_IMAGE_ASPECT_COLOR_BIT, stage, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT,
                       VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        }
    }
    if (src && fw && fh && (g_perf_present_fast == 0 || (dw && dh))) {
        VkImageBlit blit = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                            .srcOffsets = {{(i32)g_last_x, (i32)g_last_y, 0},
                                           {(i32)(g_last_x + g_last_w), (i32)(g_last_y + g_last_h), 1}},
                            .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                            .dstOffsets = {{dx, dy, 0}, {dx + (i32)dw, dy + (i32)dh, 1}}};
        flip_src(&blit, transform);
        if (blit_from == src->img) blit.srcSubresource.baseArrayLayer = src->base_layer;
        if (scaled || use_merge) {
            float uv[4] = {(float)blit.srcOffsets[0].x / (float)src->sw, (float)blit.srcOffsets[0].y / (float)src->sh,
                           (float)blit.srcOffsets[1].x / (float)src->sw, (float)blit.srcOffsets[1].y / (float)src->sh};
            int rect[4] = {dx, dy, (int)dw, (int)dh};
            if (use_merge) {
                present_merged(cb, sc, sc_view, set, src, uv, rect, full, drawn);
                return stage;
            }
            vk_postfx_scale(cb, sc, vk_ui_swapchain_view(sc), from_view, src->sw, src->sh, srgb, uv, rect, scaling, 0.0f);
        } else
            rec_CmdBlitImage(cb, blit_from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sc,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    }
    vk_ui_draw(cb, sc);
    if (!prepared)
        vk_imgui_draw(cb, sc, game_w, game_h, frame);
    else if (drawn)
        vk_imgui_finish_legacy(cb, sc, menu);
    vk_barrier(cb, sc, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0,
               VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    return stage;
}

/* The window's image: src's g_last_ rectangle (a frame of fw x fh, flipped by transform) letterboxed on black, or
   black alone, with the engine's ImGui windows (the on-screen controls, the menu) over it; then the frame's commands
   are submitted and the image presented. A game's frame (game) also moves the per-present bookkeeping, and without src
   shows nothing. Under vk_lock */
static void show(Surf* src, u32 fw, u32 fh, u32 transform, int game) {
    SNX_ZONE(z_show, "vk show");
    u64 show_start_ns = plat_ns(); /* the Debug window's cost of showing a frame (debug_stats.h) */
    /* the size the swapchain was made for, not the extent the surface clamped it to: that can stay different */
    int ww, wh, srgb = src ? is_srgb(src->f.vk) : g_sc_srgb, shown = backend_window_shown();
    backend_window_size(&ww, &wh);
    if (shown && (g_lost || backend_window_generation() != g_generation)) {
        vk_finish();
        g_lost = !vk_surface_recreate();
        g_generation = backend_window_generation();
    }
    shown = shown && !g_lost;
    int tried = 0; /* a create already ran this frame: one that failed waits for the next frame */
    /* a new vsync in the .ini takes a new swapchain, as a new size does */
    if (shown && ww > 0 && wh > 0 &&
        (ww != g_vk.sc_win_w || wh != g_vk.sc_win_h || srgb != g_sc_srgb ||
         __atomic_load_n(&g_settings.vsync, __ATOMIC_RELAXED) != g_vk.sc_vsync)) {
        vk_finish();
        g_sc_srgb = srgb;
        vk_swapchain_create(srgb);
        tried = 1;
    }
    /* the picture the game made, whether or not the swapchain has an image for it */
    LatPicture* lat = g_latency_probe && src && game ? lat_picture(src, transform) : NULL;
    VkSemaphore wait = VK_NULL_HANDLE, signal = VK_NULL_HANDLE;
    VkPipelineStageFlags2 wait_stage = VK_PIPELINE_STAGE_2_CLEAR_BIT;
    u32 idx = 0;
    int recreate = 0;
    if (shown && (src || !game) && (g_vk.swapchain || (!tried && vk_swapchain_create(srgb)))) {
        VkCommandBuffer cb = vk_cmd(); /* waits for this frame slot, so its acquire semaphore is free */
        VkSemaphore acq = g_acquired[vk_frame_slot()];
        /* no wait: vk_lock is held (guest threads mapping memory take it too), and the game's pace is present_pace's.
           Every image still on the display or queued for it (FIFO behind) leaves this frame unshown */
        VkResult r;
        if (g_vk_wsi_lock) {
            if (!vk_wsi_acquire_locked(game, acq, &idx, &r)) return;
        } else
            r = vkAcquireNextImageKHR(g_vk.dev, g_vk.swapchain, 0, acq, VK_NULL_HANDLE, &idx);
        if (r == VK_NOT_READY || r == VK_TIMEOUT) {
            /* the game faster than the display (vsync=1 with fps_limit over its refresh, or a 59.94 Hz one) */
            static u64 dropped;
            if (game && ++dropped % 600 == 1)
                LOG("vulkan: %llu frames not shown, the display had every swapchain image\n",
                    (unsigned long long)dropped);
        } else if (r == VK_ERROR_OUT_OF_DATE_KHR)
            recreate = 1;
        else if (r == VK_ERROR_SURFACE_LOST_KHR)
            g_lost = 1;
        else if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) {
            if (lat) lat->p.shown = 1;
            wait = acq;
            signal = g_vk.sc_done[idx];
            wait_stage = present_frame(cb, g_vk.sc_images[idx], src, fw, fh, transform, game, srgb);
        } else
            VK_OK(r);
    }
    if (game) {
        /* the time from the last present, for the stats line: frames slower than 50 ms (a hitch at any pace a game
           runs at) and the slowest, since the last line */
        static u64 last_present_ns, slow_frames, slowest_ns;
        static u64 cs_pipes_was, cs_ms_was;
        static u64 was_drawn __attribute__((unused)); /* the draws plot's base; only the profiler reads it */
        /* the counters as of the last present: a slow frame says what it did, which names what a hitch waited for */
        static u64 was[12];
        u64 now_ns = plat_ns(), is[10], cs_pipes, cs_ms;
        vk_pipeline_stats(&is[0], &is[1], &is[2], &is[3], &is[4], &is[5]);
        vk_tex_stats(&is[6], &is[7]);
        vk_compute_stats(&cs_pipes, &cs_ms);
        is[8] = vk_rt_made();
        is[9] = g_vk_finish_ns / 1000000;
        if (last_present_ns) {
            u64 d = now_ns - last_present_ns;
            SNX_PLOT("frame ms", (double)d / 1e6);
#if defined(SNX_TRACY)
            gpu_memory_plots();
            /* what the CPU has put in the queues and the GPU hasn't got through: the CPU running ahead of the GPU
               (a submit backlog), and the compute batches waiting to land */
            {
                u64 sub, done, csub, cdone;
                vk_submit_progress(&sub, &done);
                SNX_PLOT("submits pending", (double)(sub - done));
                vk_compute_progress(&csub, &cdone);
                SNX_PLOT("compute pending", (double)(csub - cdone));
                SNX_PLOT("dispatches", (double)(g_vk_dispatches - was[10]));
                was[10] = g_vk_dispatches;
                SNX_PLOT("compute cpu reads", (double)(g_vk_cs_cpu_reads - was[11]));
                was[11] = g_vk_cs_cpu_reads;
            }
#endif
            SNX_PLOT("draws", (double)(g_vk_drawn - was_drawn));
            SNX_PLOT("shaders", (double)(is[4] - was[4]));
            SNX_PLOT("pipelines", (double)(is[0] - was[0]));
            SNX_PLOT("pipeline cache hits", (double)(is[1] - was[1]));
            SNX_PLOT("pipeline make ms", (double)(is[2] - was[2]));
            SNX_PLOT("pipeline wait ms", (double)(is[3] - was[3]));
            SNX_PLOT("texture uploads", is[7] - was[7]);
            was_drawn = g_vk_drawn;
            if (d > 50000000) {
                slow_frames++;
                LOG_LIMIT(200,
                          "vulkan: a %llu ms frame: %llu shaders translated (%llu ms), %llu pipelines made (%llu ms waited "
                          "for), %llu render targets made, %llu texture uploads (%llu KB), %llu ms in finishes, %llu "
                          "compute pipelines made (%llu ms)\n",
                          (unsigned long long)(d / 1000000), (unsigned long long)(is[4] - was[4]),
                          (unsigned long long)(is[5] - was[5]), (unsigned long long)(is[0] - was[0]),
                          (unsigned long long)(is[3] - was[3]), (unsigned long long)(is[8] - was[8]),
                          (unsigned long long)(is[6] - was[6]), (unsigned long long)((is[7] - was[7]) >> 10),
                          (unsigned long long)(is[9] - was[9]), (unsigned long long)(cs_pipes - cs_pipes_was),
                          (unsigned long long)(cs_ms - cs_ms_was));
            }
            if (d > slowest_ns) slowest_ns = d;
        }
        memcpy(was, is, sizeof is); /* was[10] and was[11] are Tracy's independent compute counters */
        cs_pipes_was = cs_pipes;
        cs_ms_was = cs_ms;
        last_present_ns = now_ns;
        g_vk_present++;
        vk_temporal_gputime_present(); /* SNX_ARCEUS_TEMPORAL_GPUTIME: its window is counted in presents, here */
        nvn_measure_present(now_ns);
        vk_mem_present();
        if (g_last) vk_surf_touch(g_last); /* what screenshots read stays */
        vk_tex_frame();
        vk_buf_frame();
        vk_mem_trim(0, 0);
        {
            u32 nrt, ntex, nbuf, parked, none;
            u64 brt, btex, bbuf, heap_used = 0, heap_budget = 0;
            u64 gfx_sub = 0, gfx_done = 0, cs_sub = 0, cs_done = 0;
            u64 prewarm_made, prewarm_hits, prewarm_left;
            DebugStatsVramPools vram;
            DebugStatsTransfers transfers;
            DebugStatsRuntime runtime;
            vk_surf_stats(VK_LRU_RT, &nrt, &brt, &parked);
            vk_surf_stats(VK_LRU_TEX, &ntex, &btex, &none);
            vk_buf_stats(&nbuf, &bbuf);
            vk_mem_use(&heap_used, &heap_budget);
            vk_submit_progress(&gfx_sub, &gfx_done);
            vk_compute_progress(&cs_sub, &cs_done);
            vk_pipeline_prewarm_stats(&prewarm_made, &prewarm_hits, &prewarm_left);
            (void)prewarm_hits;
            vram = (DebugStatsVramPools){.rt_count = nrt,
                                         .rt_parked = parked,
                                         .tex_count = ntex,
                                         .buf_count = nbuf,
                                         .rt_bytes = brt,
                                         .tex_bytes = btex,
                                         .buf_bytes = bbuf,
                                         .trimmed_bytes = vk_mem_trimmed(),
                                         .heap_used_bytes = heap_used,
                                         .has_heap_used = heap_budget > 0 || heap_used > 0};
            transfers = (DebugStatsTransfers){.gfx_submitted = gfx_sub,
                                              .gfx_done = gfx_done,
                                              .compute_submitted = cs_sub,
                                              .compute_done = cs_done,
                                              .cpu_landings = own_landings(),
                                              .rt_readbacks = g_vk_rt_readbacks,
                                              .tex_upload_bytes = is[7]};
            runtime = (DebugStatsRuntime){.gfx_pipes = is[0],
                                          .compute_pipes = cs_pipes,
                                          .prewarm_made = prewarm_made,
                                          .prewarm_left = prewarm_left,
                                          .wait_hits = vk_pipeline_wait_hits(),
                                          .draws = g_vk_drawn,
                                          .dispatches = g_vk_dispatches};
            debug_stats_frame(now_ns, now_ns - show_start_ns, is[3], is[6], &vram, &transfers, &runtime);
        }
        if (g_vk_present % PRESENT_REPORT_FRAMES == 0) {
            if (g_perf_barrier_coalesce) barrier_line();
            if (g_macro_instances && (g_perf_times || g_macro_instances == 2)) {
                char line[512];
                mi_line(&g_mi, PRESENT_REPORT_FRAMES, line, sizeof line);
                LOG("%s\n", line);
            }
            if (g_perf_times) vk_depth_fb_line(PRESENT_REPORT_FRAMES);
            if (g_perf_times && (g_perf_vcache & VK_VCACHE_ON)) vk_vcache_stats();
            if (g_perf_times && g_perf_defer_clear) vk_defer_clear_line(PRESENT_REPORT_FRAMES);
            if (g_perf_stage_memo) vk_stage_memo_line(PRESENT_REPORT_FRAMES);
            if (g_perf_capture_batch) vk_xfb_batch_line();
            vk_release_mask_line(PRESENT_REPORT_FRAMES);
            if (g_perf_times && g_gpu_capture_counts) {
                char cc[256];
                cc_line(&g_capture_counts, PRESENT_REPORT_FRAMES, cc, sizeof cc);
                LOG("%s\n", cc);
            }
            vk_xfb_store_line(); /* XS-1, with the stores on */
            char cs_why[256];
            u64 cs_skipped = vk_cs_skipped(cs_why, sizeof cs_why);
            LOG("vulkan: %llu draws, %llu skipped; %llu dispatches in %llu batches (%llu ms waiting), %llu skipped%s; "
                "%llu finishes (%llu ms); %llu reads past queued releases; %llu descriptor sets written, %llu reused; "
                "%llu draws kept the last one's shaders and pipeline (%llu checked)\n",
                (unsigned long long)g_vk_drawn, (unsigned long long)g_vk_skipped, (unsigned long long)g_vk_dispatches,
                (unsigned long long)g_vk_cs_batches,
                (unsigned long long)(__atomic_load_n(&g_vk_cs_wait_ns, __ATOMIC_RELAXED) / 1000000),
                (unsigned long long)cs_skipped, cs_why, (unsigned long long)g_vk_finishes,
                (unsigned long long)(g_vk_finish_ns / 1000000),
                (unsigned long long)__atomic_load_n(&g_vk_release_forwards, __ATOMIC_RELAXED),
                (unsigned long long)g_vk_dset_new, (unsigned long long)g_vk_dset_reused,
                (unsigned long long)g_vk_draw_kept, (unsigned long long)g_vk_draw_checked);
            {
                u64 pipes, hits, make_ms, pipe_ms, shaders, shader_ms, uploads, upload_bytes, cs_pipes, cs_ms;
                vk_pipeline_stats(&pipes, &hits, &make_ms, &pipe_ms, &shaders, &shader_ms);
                vk_tex_stats(&uploads, &upload_bytes);
                vk_compute_stats(&cs_pipes, &cs_ms);
                LOG("vulkan: %llu shaders translated (%llu ms), %llu pipelines made (%llu from the cache, %llu ms "
                    "making, %llu ms waited for), %llu render targets made, %llu texture uploads (%llu MB); %llu "
                    "frames over 50 ms in the last 600, the slowest %llu ms, %llu compute pipelines made (%llu ms)\n",
                    (unsigned long long)shaders, (unsigned long long)shader_ms, (unsigned long long)pipes,
                    (unsigned long long)hits, (unsigned long long)make_ms, (unsigned long long)pipe_ms,
                    (unsigned long long)vk_rt_made(), (unsigned long long)uploads,
                    (unsigned long long)(upload_bytes >> 20), (unsigned long long)slow_frames,
                    (unsigned long long)(slowest_ns / 1000000), (unsigned long long)cs_pipes,
                    (unsigned long long)cs_ms);
                if (g_vk.has_pipe_parts) vk_pipeline_parts_stats_log();
                slow_frames = slowest_ns = 0;
                u64 early_made, early_hits, early_left;
                vk_pipeline_prewarm_stats(&early_made, &early_hits, &early_left);
                if (early_made || early_left)
                    LOG("vulkan: %llu pipelines of earlier runs made in the background (%llu from the cache), %llu "
                        "still to make\n",
                        (unsigned long long)early_made, (unsigned long long)early_hits,
                        (unsigned long long)early_left);
            }
            {
                /* each memory heap's use and the driver's budget for it (VK_EXT_memory_budget), and our own memory in
                   it (VMA's blocks): past the budget the driver moves memory, and the heap the CPU maps (the BAR window)
                   is the one to watch. NVIDIA counts the whole system's use of the window as ours, and budgets what
                   is left of it (cmd.c bar_room) */
                VmaBudget b[VK_MAX_MEMORY_HEAPS];
                const VkPhysicalDeviceMemoryProperties* mp;
                char line[256];
                size_t at = 0;
                vmaGetHeapBudgets(g_vk.vma, b);
                vmaGetMemoryProperties(g_vk.vma, &mp);
                for (u32 q = 0; q < mp->memoryHeapCount && at < sizeof line; q++)
                    at += (size_t)snprintf(line + at, sizeof line - at, "%s heap %u %llu of %llu MB (%llu ours)",
                                           q ? "," : "", q, (unsigned long long)(b[q].usage >> 20),
                                           (unsigned long long)(b[q].budget >> 20),
                                           (unsigned long long)(b[q].statistics.blockBytes >> 20));
                LOG("vulkan: memory used and budgeted:%s\n", line);
            }
            {
                /* what the caches hold, which vk_mem_trim keeps within the budget */
                u32 nrt, ntex, nbuf, parked, none;
                u64 brt, btex, bbuf, usage, budget, trimmed;
                vk_surf_stats(VK_LRU_RT, &nrt, &brt, &parked);
                vk_surf_stats(VK_LRU_TEX, &ntex, &btex, &none);
                vk_buf_stats(&nbuf, &bbuf);
                vk_mem_use(&usage, &budget);
                trimmed = vk_mem_trimmed();
                LOG("vulkan: caches: %u render targets (%llu MB, %u parked), %u textures (%llu MB), %u buffers (%llu "
                    "MB); %llu of %llu MB in use as they count it, %llu MB freed for the budget so far\n",
                    nrt, (unsigned long long)(brt >> 20), parked, ntex, (unsigned long long)(btex >> 20), nbuf,
                    (unsigned long long)(bbuf >> 20), (unsigned long long)(usage >> 20),
                    (unsigned long long)(budget >> 20), (unsigned long long)(trimmed >> 20));
            }
            LOG("vulkan: %llu draws sampled a target they render to in place (%llu barriers in passes, %llu passes "
                "begun again), %llu through a copy\n",
                (unsigned long long)g_vk_fb_draws, (unsigned long long)g_vk_fb_barriers,
                (unsigned long long)g_vk_fb_restarts, (unsigned long long)g_vk_rt_copies);
            /* what the GPU engines keep on the GPU (docs/GPU_OWNERSHIP.md), and what the CPU had to wait for */
            LOG("vulkan: GPU-owned guest memory landed for the CPU %llu times, render targets written back for an "
                "engine %llu times\n",
                (unsigned long long)own_landings(), (unsigned long long)g_vk_rt_readbacks);
        }
    }
    /* Offscreen frames still submit and advance the frame ring. g_last remains available for readback. */
    perf_submit_why(SW_PRESENT);
    vk_submit(wait, wait_stage, signal);
    if (game) vk_renderdoc_present(g_vk_present);
    vk_frame_next(); /* every show used this frame's slot and acquire semaphore, the menu's own too */
    if (signal) {
        /* after the frame's submission, whose semaphore it waits on, without waiting for its recording */
        VkResult r = vk_rec_present(g_vk.swapchain, idx, signal);
        if (r == VK_ERROR_OUT_OF_DATE_KHR || (r == VK_SUBOPTIMAL_KHR && !g_vk.sc_turned))
            recreate = 1;
        else if (r == VK_ERROR_SURFACE_LOST_KHR)
            g_lost = 1;
        else
            VK_OK(r);
    }
    if (recreate && !g_lost && !g_vk.sc_lost) { /* not when this frame's create found the surface lost */
        vk_finish();
        vk_swapchain_create(srgb);
    }
    if (g_vk.sc_lost) { /* a create found the surface lost: the next frame makes it anew */
        g_vk.sc_lost = 0;
        g_lost = 1;
    }
}

/* A borrowed Asagiri image is valid only through target_release. Keep the displayed pixels, including
   when the window is hidden, so refresh and screenshot always use an image owned by this renderer. */
enum { ASAGIRI_PRESENT_SLOTS = 2 };
typedef struct {
    VkCommandPool pool;
    VkCommandBuffer cb;
    VkFence fence;
    Surf frame;
    int in_flight;
    u64 last_read_submit;
} AsagiriPresentSlot;
static AsagiriPresentSlot g_asagiri_present[ASAGIRI_PRESENT_SLOTS];

static void asagiri_present_note_read(const Surf* src) {
    for (u32 i = 0; i < ASAGIRI_PRESENT_SLOTS; i++) {
        if (src == &g_asagiri_present[i].frame) {
            g_asagiri_present[i].last_read_submit = vk_last_submit();
            break;
        }
    }
}

static void asagiri_present_free(void) {
    for (u32 i = 0; i < ASAGIRI_PRESENT_SLOTS; i++) {
        AsagiriPresentSlot* slot = &g_asagiri_present[i];
        if (!slot->pool) continue;
        Surf* frame = &slot->frame;
        if (g_last == frame) g_last = NULL;
        if (frame->img) vk_defer_image(frame->img, frame->mem, VK_NULL_HANDLE, frame->att);
        vkDestroyFence(g_vk.dev, slot->fence, NULL);
        vkDestroyCommandPool(g_vk.dev, slot->pool, NULL);
    }
    memset(g_asagiri_present, 0, sizeof g_asagiri_present);
}

static int asagiri_present_prepare_slot(AsagiriPresentSlot* slot, u32 guest_w, u32 guest_h, u32 scaled_w,
                                        u32 scaled_h) {
    if (!slot->pool) {
        VkCommandPool pool;
        VkCommandBuffer cb;
        VkFence fence;
        VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                      .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
                                      .queueFamilyIndex = g_vk.gfx_family};
        if (!VK_OK(vkCreateCommandPool(g_vk.dev, &pi, NULL, &pool))) return 0;
        VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                          .commandPool = pool,
                                          .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                          .commandBufferCount = 1};
        VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (!VK_OK(vkAllocateCommandBuffers(g_vk.dev, &ai, &cb)) ||
            !VK_OK(vkCreateFence(g_vk.dev, &fi, NULL, &fence))) {
            vkDestroyCommandPool(g_vk.dev, pool, NULL);
            return 0;
        }
        slot->pool = pool;
        slot->cb = cb;
        slot->fence = fence;
    }
    Surf* dst = &slot->frame;
    if (dst->img && dst->w == guest_w && dst->h == guest_h && dst->sw == scaled_w && dst->sh == scaled_h) return 1;
    Surf frame = {.w = guest_w, .h = guest_h, .sw = scaled_w, .sh = scaled_h, .layers = 1, .levels = 1,
                  .type = VK_IMAGE_VIEW_TYPE_2D, .f = vk_rt_format(0xD5)};
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = frame.f.vk,
                            .extent = {scaled_w, scaled_h, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                     VK_IMAGE_USAGE_SAMPLED_BIT,
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VmaAllocationCreateInfo aci = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (!VK_OK(vmaCreateImage(g_vk.vma, &ii, &aci, &frame.img, &frame.mem, NULL))) return 0;
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                .image = frame.img, .viewType = frame.type, .format = frame.f.vk,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!VK_OK(vkCreateImageView(g_vk.dev, &vi, NULL, &frame.att))) {
        vmaDestroyImage(g_vk.vma, frame.img, frame.mem);
        return 0;
    }
    vk_mem_track(frame.mem);
    if (g_last == dst) g_last = NULL;
    if (dst->img) vk_defer_image(dst->img, dst->mem, VK_NULL_HANDLE, dst->att);
    *dst = frame;
    return 1;
}

/* One direct copy on the graphics queue. The external submit also waits on the preceding graphics
   timeline value. The destination barrier orders this overwrite after reads by show and surf_read. */
static int asagiri_present_copy_slot(AsagiriPresentSlot* slot, VkImage image, VkSemaphore ready, int wait_fence) {
    Surf* dst = &slot->frame;
    VkCommandBuffer cb = slot->cb;
    VkFence fence = slot->fence;
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (!VK_OK(vkResetCommandPool(g_vk.dev, slot->pool, 0)) ||
        !VK_OK(vkBeginCommandBuffer(cb, &bi))) return 0;
    vk_ui_barrier_direct(cb, dst->img, dst->stage, dst->access, dst->layout,
                         VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy region = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                          .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                          .extent = {dst->sw, dst->sh, 1}};
    vkCmdCopyImage(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->img,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    VkSemaphoreSubmitInfo wait = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                                  .semaphore = ready, .stageMask = VK_PIPELINE_STAGE_2_COPY_BIT};
    if (!VK_OK(vkEndCommandBuffer(cb)) || !VK_OK(vkResetFences(g_vk.dev, 1, &fence)) ||
        !VK_OK(vk_submit_external_cbs_ex(&cb, 1, &wait, 1, NULL, 0, fence))) return 0;
    if (wait_fence) {
        /* Returning lets the producer reuse the image and the caller destroy the semaphore. */
        if (vkWaitForFences(g_vk.dev, 1, &fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
            fatal("vulkan: cannot confirm completion of Asagiri display copy");
    } else {
        slot->in_flight = 1;
    }
    dst->layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    dst->stage = VK_PIPELINE_STAGE_2_COPY_BIT;
    dst->access = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    return 1;
}

static void present_surface(Surf* src, u32 w, u32 h, const i32 crop[4], u32 transform) {
    /* Save the scaled crop with the copied surface before show can drop a frame. Refresh reuses g_last. */
    const PresentCropRect rect = present_crop_clamp(crop, w, h);
    u32 x0 = rect.x0, y0 = rect.y0, x1 = rect.x1, y1 = rect.y1;
    if (src) { /* the render target found for the buffer can be smaller than it: a crop outside it shows all of it */
        if (x1 > src->w) x1 = src->w;
        if (y1 > src->h) y1 = src->h;
        if (x1 <= x0 || y1 <= y0) {
            x0 = y0 = 0;
            x1 = w < src->w ? w : src->w;
            y1 = h < src->h ? h : src->h;
        }
    }
    if (src) { /* in its pixels: targets are scaled */
        if (g_pass_guest > 0) { /* SNX_ARCEUS_PASS_GUEST's reduced passes are at most half this guest size */
            g_pass_shown_w = x1 - x0;
            g_pass_shown_h = y1 - y0;
        }
        g_last = src;
        g_last_transform = transform;
        g_last_x = (u32)((u64)src->sw * x0 / src->w);
        g_last_y = (u32)((u64)src->sh * y0 / src->h);
        g_last_w = (u32)((u64)src->sw * x1 / src->w) - g_last_x;
        g_last_h = (u32)((u64)src->sh * y1 / src->h) - g_last_y;
    }
    show(src, x1 - x0, y1 - y0, transform, 1);
    vk_pass_census_present(src);
    xfb_order_present(g_vk_present);
    __atomic_store_n(&g_shown_ns, plat_ns(), __ATOMIC_RELAXED);
}
/* Snapshot under the lock. The first command still rechecks the slot before recycling it. */
static void present_unlock(void) {
    const u64 prewait = g_vk_recycle_prewait ? vk_frame_recycle_done() : 0;
    vk_unlock();
    if (prewait) vk_wait_submit_recycle(prewait);
}

int vk_present_asagiri(VkImage image, VkSemaphore ready, u32 width, u32 height, u32 guest_w, u32 guest_h,
                       VkImageLayout* layout, const i32 crop[4]) {
    if (!image || !ready || !layout || *layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
        !width || !height || width > g_vk.props.limits.maxImageDimension2D ||
        height > g_vk.props.limits.maxImageDimension2D || !guest_w || !guest_h ||
        guest_w > g_vk.props.limits.maxImageDimension2D || guest_h > g_vk.props.limits.maxImageDimension2D) return 0;
    AsagiriPresentSlot* slot = &g_asagiri_present[0];
    vk_lock();
    vk_buf_writable_abort();
    vk_render_end();
    if (!asagiri_present_prepare_slot(slot, guest_w, guest_h, width, height) ||
        !asagiri_present_copy_slot(slot, image, ready, 1)) {
        vk_unlock();
        return 0;
    }
    *layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    present_surface(&slot->frame, guest_w, guest_h, crop, 0);
    present_unlock();
    return 1;
}

void vk_present_asagiri_wait_slot(u32 slot_idx) {
    if (slot_idx >= ASAGIRI_PRESENT_SLOTS) return;
    AsagiriPresentSlot* slot = &g_asagiri_present[slot_idx];
    vk_lock();
    if (g_last == &slot->frame) g_last = NULL;
    const VkFence copy_f = slot->in_flight ? slot->fence : VK_NULL_HANDLE;
    const u64 wait_sub = slot->last_read_submit;
    vk_unlock();
    if (copy_f && vkWaitForFences(g_vk.dev, 1, &copy_f, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
        fatal("vulkan: cannot confirm completion of Asagiri display copy");
    if (wait_sub) vk_wait_submit_recycle(wait_sub);
    vk_lock();
    slot->in_flight = 0;
    slot->last_read_submit = 0;
    vk_unlock();
}

int vk_present_asagiri_async(u32 slot_idx, VkImage image, VkSemaphore ready, u32 width, u32 height, u32 guest_w,
                             u32 guest_h, VkImageLayout* layout, const i32 crop[4]) {
    if (slot_idx >= ASAGIRI_PRESENT_SLOTS || !image || !ready || !layout ||
        *layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL || !width || !height ||
        width > g_vk.props.limits.maxImageDimension2D || height > g_vk.props.limits.maxImageDimension2D || !guest_w ||
        !guest_h || guest_w > g_vk.props.limits.maxImageDimension2D || guest_h > g_vk.props.limits.maxImageDimension2D)
        return 0;
    AsagiriPresentSlot* slot = &g_asagiri_present[slot_idx];
    vk_lock();
    vk_buf_writable_abort();
    vk_render_end();
    if (!asagiri_present_prepare_slot(slot, guest_w, guest_h, width, height) ||
        !asagiri_present_copy_slot(slot, image, ready, 0)) {
        vk_unlock();
        return 0;
    }
    *layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    present_surface(&slot->frame, guest_w, guest_h, crop, 0);
    slot->last_read_submit = vk_last_submit();
    present_unlock();
    return 1;
}

/* the game queued a buffer for display: show it, letterboxed to the window. A frame that can't be shown (minimized,
   no image to draw to) is still submitted, with the per-present bookkeeping, so frames don't pile up */
static void vkr_present_buffer(u64 cpu_addr, u32 w, u32 h, u32 pitch, u32 layout, u32 bhl, u32 fmt, const i32 crop[4],
                               u32 transform) {
    SNX_ZONE(z_present, "present");
    vk_lock();
    if (g_perf_probes) perf_handoff_frame_draws(&g_perf_handoff, g_vk_drawn); /* PERF-33: the frame's draws */
    vk_buf_writable_abort(); /* a draw abandoned during setup has no shader writes to land */
    vk_render_end();
    Surf* src = NULL;
    if (w && h && w <= g_vk.props.limits.maxImageDimension2D && h <= g_vk.props.limits.maxImageDimension2D) {
        src = vk_rt_for_cpu(cpu_addr, w, h);
        if (!src || src->f.is_int) src = cpu_frame(cpu_addr, w, h, pitch, layout, bhl, fmt);
    }
    present_surface(src, w, h, crop, transform);
    present_unlock();
}

/* The last frame again, under the controls and the menu, while the game shows none: a game loading, stuck, or drawing
   nothing still has them. Not before a quarter second without a frame (a slow game's own come between), at 30 a second
   at most, and only when the GPU thread holds no Vulkan work: then the next call tries again */
static void vkr_refresh(void) {
    static u64 last;
    u64 now = plat_ns();
    if (!backend_window_shown() || now - __atomic_load_n(&g_shown_ns, __ATOMIC_RELAXED) < 250000000ull ||
        now - last < 33000000ull)
        return;
    if (!vk_trylock()) return;
    /* Ending the pass or recycling a slot can wait on queued work. A published present may need the window pump. */
    if (g_vk_wsi_lock && vk_wsi_present_pending()) {
        vk_unlock();
        return;
    }
    last = now;
    vk_render_end();
    show(g_last, g_last_w, g_last_h, g_last_transform, 0);
    asagiri_present_note_read(g_last);
    vk_unlock();
}

/* a part of a surface (x, y, w x h), blitted to RGBA8 at dw x dh, scaled on the GPU, and read back: the pixels, good
   until the next readback, or NULL */
static const u8* surf_read(Surf* s, u32 x, u32 y, u32 w, u32 h, u32 transform, u32 dw, u32 dh) {
    /* blit to an RGBA8 image, whatever the target's format, then read that back. sRGB to sRGB, so the bytes stay
       encoded as the display shows them */
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = is_srgb(s->f.vk) ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM,
                            .extent = {dw, dh, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VmaAllocationCreateInfo aci = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VkImage tmp;
    VmaAllocation tmem;
    if (!VK_OK(vmaCreateImage(g_vk.vma, &ii, &aci, &tmp, &tmem, NULL))) return NULL;
    vk_mem_track(tmem);
    VkBuffer buf;
    u8* p = vk_readback_buffer((u64)dw * dh * 4, &buf);
    if (!p) {
        vk_mem_untrack(tmem);
        vmaDestroyImage(g_vk.vma, tmp, tmem);
        return NULL;
    }
    vk_render_end(); /* the blit, the copy and their barriers can't be recorded inside a rendering pass */
    VkCommandBuffer cb = vk_cmd();
    vk_surf_use(cb, s, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT,
                VK_ACCESS_2_TRANSFER_READ_BIT);
    vk_barrier(cb, tmp, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_BLIT_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
               VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, s->base_layer, 1},
                        .srcOffsets = {{(i32)x, (i32)y, 0}, {(i32)(x + w), (i32)(y + h), 1}},
                        .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                        .dstOffsets = {{0, 0, 0}, {(i32)dw, (i32)dh, 1}}};
    flip_src(&blit, transform); /* screenshots show the window's transform, offscreen and headless presents too */
    rec_CmdBlitImage(cb, s->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tmp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                   &blit, dw == w && dh == h ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    vk_barrier(cb, tmp, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {dw, dh, 1}};
    rec_CmdCopyImageToBuffer(cb, tmp, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &c);
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                           .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
                           .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                           .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    rec_CmdPipelineBarrier2(cb, &di);
    vk_finish();
    vk_readback_ready();
    vk_mem_untrack(tmem);
    vmaDestroyImage(g_vk.vma, tmp, tmem);
    return p;
}
/* a screenshot's pixels, read back: their hash, and a .ppm at path if given (shot.h) */
static u64 shot_finish(const u8* px, u32 w, u32 h, const char* path) {
    const u64 hash = shot_hash(px, w, h);
    if (path) {
        char fn[1100];
        snprintf(fn, sizeof fn, "%s.ppm", path);
        FILE* f = fopen(fn, "wb");
        int ok = f != NULL && shot_write_ppm(f, px, w, h);
        if (f) ok = fclose(f) == 0 && ok;
        if (!ok) WARN_LIMIT(1, "vulkan: the screenshot %s couldn't be written\n", fn);
    }
    return hash;
}
/* the last presented frame as PPM (path.ppm), and a hash of its pixels. Only the readback holds vk_lock: the pixels
   are copied out of the reused readback memory, and the hash and the file are made after the lock is let go, so the
   GPU thread is not held for them (STEP-120: about 165 ms every screenshot) */
static u64 vkr_screenshot(const char* path) {
    u64 hash = SHOT_HASH_BASIS;
    u8* copy = NULL;
    u32 w = 0, h = 0;
    size_t bytes = 0;
    vk_lock();
    if (g_last) {
        w = g_last_w;
        h = g_last_h;
        const u8* px = surf_read(g_last, g_last_x, g_last_y, w, h, g_last_transform, w, h);
        asagiri_present_note_read(g_last);
        if (px && shot_bytes(w, h, &bytes) && (copy = malloc(bytes)) != NULL)
            memcpy(copy, px, bytes);
        else if (px) { /* no memory for the copy: made under the lock, as before */
            WARN_LIMIT(1, "vulkan: no memory to copy a screenshot out: it is made under the renderer's lock\n");
            hash = shot_finish(px, w, h, path);
        }
    }
    vk_unlock();
    if (copy) {
        hash = shot_finish(copy, w, h, path);
        free(copy);
    }
    return hash;
}

/* the last presented frame scaled to w x h, RGBA8 as the display shows it, into rgba: 0, or -1 with none shown */
static int vkr_thumbnail(u8* rgba, u32 w, u32 h) {
    const u8* px = NULL;
    vk_lock();
    /* a quarter turn shows the frame on its side: the thumbnail is of the picture as the player sees it */
    if (g_last) {
        px = surf_read(g_last, g_last_x, g_last_y, g_last_w, g_last_h, g_last_transform, w, h);
        asagiri_present_note_read(g_last);
    }
    if (px) memcpy(rgba, px, (size_t)w * h * 4);
    vk_unlock();
    return px ? 0 : -1;
}

/* the stall watchdog: the releases queued and how far the submissions they wait for have got */
static void vk_report_stall(void) {
    u64 n, gate, cgate, gsub, gdone, csub, cdone;
    vk_release_queued(&n, &gate, &cgate);
    vk_submit_progress(&gsub, &gdone);
    vk_compute_progress(&csub, &cdone);
    WARN("vulkan: %llu releases queued (the oldest waits for graphics submission %llu and compute batch %llu), "
         "graphics submissions done %llu of %llu, compute batches %llu of %llu, %llu bytes of commands not recorded\n",
         (unsigned long long)n, (unsigned long long)gate, (unsigned long long)cgate, (unsigned long long)gdone,
         (unsigned long long)gsub, (unsigned long long)cdone, (unsigned long long)csub,
         (unsigned long long)vk_rec_behind());
}
static void vkr_idle(void) {
    if (nvn_asagiri_active()) nvn_asagiri_drain_submitted();
    vk_lock();
    vk_buf_land_syncwait(); /* results recorded since the last release, which a finish alone leaves pending */
    vk_gfx_image_land();
    vk_compute_land();
    vk_finish();
    vk_release_drain();
    vk_unlock();
}
static void vkr_flush_targets(void) {
    u32 n;
    vk_lock();
    n = vk_rt_flush_all();
    vk_finish();
    vk_unlock();
    LOG("vulkan: %u render targets written back for a save state\n", n);
}
static int vkr_save_targets(struct StateIo* io) {
    int r;
    vk_lock();
    r = vk_zt_save(io);
    vk_unlock();
    return r;
}
static int vkr_load_targets(struct StateIo* io) {
    int r;
    vk_lock();
    r = vk_zt_load(io);
    vk_unlock();
    return r;
}
static void vkr_reset(void) {
    if (nvn_asagiri_active()) {
        nvn_asagiri_drain_submitted();
        nvn_asagiri_drain_async_present();
    }
    nvn_native_clear_deferred_init();
    vk_lock();
    __atomic_fetch_add(&g_mapping_changes, 1, __ATOMIC_RELAXED);
    vk_barrier_mark_dirty();
    vk_render_end();
    vk_render_forget_state();
    if (g_perf_stage_memo) vk_stage_memo_reset();
    if (g_perf_capture_batch) vk_xfb_reset();
    vk_zt_forget();
    vk_surf_forget_all();
    vk_buf_forget_all();
    vk_query_forget_all();
    vk_ao_free(); /* the AO's images are of the scene the state replaces */
    vk_foliage_free(); /* the foliage light's objects are released; the next enable makes them again */
    vk_vfog_free(); /* the volumetric fog's objects are of the scene the state replaces */
    asagiri_present_free();
    if (g_cpu_img) {
        vk_defer_image(g_cpu_img->img, g_cpu_img->mem, VK_NULL_HANDLE, g_cpu_img->att);
        free(g_cpu_img);
        g_cpu_img = NULL;
    }
    g_last = NULL;
    g_vk.shader_generation++; /* the shaders found at guest addresses: the code there is the state's */
    vk_unlock();
}
static void vkr_replay_lock(int hold) {
    if (hold) vk_lock();
    else vk_unlock();
}
static void vkr_replay_yield(void) {
    if (vk_lock_depth() == 1 && vk_lock_waiters()) vk_lock_handoff();
}
static void vkr_shutdown(void) {
    nvn_asagiri_shutdown();
    nvn_native_clear_deferred_init();
    vk_lock();
    asagiri_present_free();
    if (g_perf_vcache & VK_VCACHE_ON) {
        vk_finish();
        vk_vcache_shutdown();
    }
    vk_depth_blit_free();
    if (g_perf_vcache & VK_VCACHE_ON) vk_cmd_free_buffers();
    vk_unlock();
}

const Renderer vk_renderer = {
    .name = "Vulkan",
    .start = vkr_start,
    .shutdown = vkr_shutdown,
    .mem_may_have_changed = vkr_mem_may_have_changed,
    .stream_run = vk_ww_stream,
    .replay_lock = vkr_replay_lock,
    .replay_yield = vkr_replay_yield,
    .clear = vkr_clear,
    .draw_texture = vkr_draw_texture,
    .draw = vkr_draw,
    .method_barrier = vkr_method_barrier,
    .blit = vkr_blit,
    .vic_compose = vkr_vic_compose,
    .nvdec_write = vkr_nvdec_write,
    .nvdec_hw_device = vkr_nvdec_hw_device,
    .dma_copy = vkr_dma_copy,
    .blit_mem = vkr_blit_mem,
    .rt_flush = vkr_rt_flush,
    .rt_reload = vkr_rt_reload,
    .dispatch = vkr_dispatch,
    .cs_mem_need = vk_compute_mem_need,
    .mem_pending = vkr_mem_pending,
    .gfx_mem_need = vkr_gfx_mem_need,
    .before_syncwait = vkr_before_syncwait,
    .stream_incr = vkr_stream_incr,
    .stream_incr_overlap = vkr_stream_incr_overlap,
    .release_write = vk_release_write,
    .release_need = vk_release_need,
    .release_read = vk_release_read,
    .report_word = vk_report_word,
    .report_read = vk_report_read,
    .report_gen = vkr_report_gen,
    .release_value = vk_release_value,
    .render_predicate = vk_render_predicate,
    .render_predicate_drop = vk_render_predicate_drop,
    .release_retire = vk_release_retire,
    .report_stall = vk_report_stall,
    .idle = vkr_idle,
    .xfb_drop = vk_xfb_drop,
    .reset = vkr_reset,
    .flush_targets = vkr_flush_targets,
    .save_targets = vkr_save_targets,
    .load_targets = vkr_load_targets,
    .samples_reset = vkr_samples_reset,
    .samples_enable = vkr_samples_enable,
    .samples_report = vkr_samples_report,
    .stream_end = vk_release_submit,
    .present_buffer = vkr_present_buffer,
    .screenshot = vkr_screenshot,
    .thumbnail = vkr_thumbnail,
    .refresh = vkr_refresh,
    .save = vk_pipeline_save,
    .release_window = vk_window_release,
    .prepare = vk_pipeline_prepare,
};
const Renderer* g_renderer = &vk_renderer;

/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Asagiri renderer instance (gpu/nvn/nvn_asagiri.c): created at the end of the Vulkan renderer start, destroyed by
   the renderer's shutdown callback, and the engine side of the frame submission path. */
#ifndef SNX_NVN_ASAGIRI_H
#define SNX_NVN_ASAGIRI_H
#include "common/filesystem/host.h"
#include "nx/gpu/nvn/nvn_cmdlist.h"
#include "nx/gpu/nvn/nvn_objtab.h"

/* Creates the Asagiri instance when Asagiri is built and g_nvn_asagiri_native is not 0. Returns 1 on success, when
   Asagiri is not active, during shutdown, or when asagiri_create fails (the legacy Vulkan path continues); returns 0
   when the Vulkan device or graphics queue is missing and the renderer cannot start. */
int nvn_asagiri_start(void);
/* Closes submission admission, waits for active submissions, destroys the instance when there is one, then clears it
   and the active flag. On wait timeout it logs a warning, leaks the instance and keeps admission closed. */
void nvn_asagiri_shutdown(void);
/* 1 when the Asagiri instance was created successfully, else 0. */
int nvn_asagiri_active(void);
/* Wait for queued GPU work before changing mappings. Recording can still need the object lock. */
void nvn_asagiri_drain_submitted(void);
/* GPU thread only, outside renderer and object locks. Include work still being recorded. */
void nvn_asagiri_drain_queue(void);
/* Retire all deferred async present slots (GPU thread only, outside renderer lock). */
void nvn_asagiri_drain_async_present(void);

typedef struct {
    const uint64_t* handles;
    uint32_t count;
    int is_frame_last;
    int has_syncpoint;
    uint32_t syncpoint_id;
    uint64_t wait_semaphore;      /* VkSemaphore cast to uint64_t, or 0 */
    uint64_t wait_stage_mask;     /* VkPipelineStageFlags2 when wait_semaphore != 0; 0 -> ALL_COMMANDS */
    uint64_t wait_value;          /* timeline value, or 0 for binary semaphore */
    uint64_t signal_semaphore;    /* VkSemaphore cast to uint64_t, or 0 */
    uint64_t signal_stage_mask;   /* VkPipelineStageFlags2 when signal_semaphore != 0; 0 -> ALL_COMMANDS */
    uint64_t signal_value;        /* timeline value, or 0 for binary semaphore */
    /* A present names the NVN window texture, even after a flush left no lists. The GPU thread waits for
       frame_done and copies the acquired image before returning. A flush leaves these fields zero. */
    uint64_t present_texture;
    uint32_t present_generation;
    uint32_t present_width;
    uint32_t present_height;
    int32_t present_crop[4];
    int* presented;               /* optional output, 1 after the display copy, 0 for display fallback */
} NvnAsagiriSubmitReq;

int nvn_asagiri_submit_frame_ex(const NvnAsagiriSubmitReq* req);

/* Submits the frame's listed handles to Asagiri when the instance is active and not fallen back. Returns 1 when
   Asagiri accepted the submission (the caller skips the legacy replay), 0 when the caller runs the legacy replay. */
int nvn_asagiri_submit_frame(const uint64_t* handles, uint32_t count, int is_frame_last);
/* 1 when an Asagiri submission was refused or its serialization failed and the legacy path stays on, else 0. */
int nvn_asagiri_fallen_back(void);
/* The canonical target and effect point names of the Asagiri v4 interface. */
#define NVN_ASAGIRI_PRESENT_TARGET_NAME "present"
#define NVN_ASAGIRI_TARGET_SCENE_COLOR "scene_color"
#define NVN_ASAGIRI_TARGET_SCENE_DEPTH "scene_depth"
#define NVN_ASAGIRI_TARGET_GBUFFER_NORMAL "gbuffer_normal"
#define NVN_ASAGIRI_EFFECT_POINT_PRE_LIT_AO "pre_lit_ao"
#define NVN_ASAGIRI_EFFECT_POINT_POST_LIT_AO "post_lit_ao"
/* One Asagiri target borrowed by the engine from nvn_asagiri_target_acquire until nvn_asagiri_target_release. */
typedef struct {
    const char* name;
    uint64_t image;
    uint64_t semaphore;
    uint32_t layout;
    uint32_t width;
    uint32_t height;
} NvnAsagiriTarget;
/* Acquires the named target from Asagiri when active and not fallen back. Returns 1 when target is filled, else 0
   (the bridge is inactive, the target is unsupported, or the call failed; then no release is needed). Holds no
   engine lock at the Asagiri call. */
int nvn_asagiri_target_acquire(const char* name, NvnAsagiriTarget* target);
/* Returns target to Asagiri with target->layout as its final layout. Does nothing when the bridge is inactive or
   fallen back. Logs a warning when Asagiri refuses. Holds no engine lock at the Asagiri call. */
void nvn_asagiri_target_release(NvnAsagiriTarget* target);
/* The live list store of nvn_native.c and its lock: the Asagiri submission path reads them on the GPU thread. */
NvnListStore* nvn_asagiri_lists_store(void);
PMutex* nvn_asagiri_lists_lock(void);
/* The live object table of nvn_native.c and its lock: object_find reads the object records under the lock. */
NvnObjTab* nvn_asagiri_objtab(void);
PMutex* nvn_asagiri_objs_lock(void);
/* Drops the cached SPIR-V and binding layout of one program; the object removal path calls this. */
void nvn_asagiri_shader_cache_remove(uint64_t program_address);
/* Reports a new generation of one NVN object to Asagiri when it is active. Internal NVN kinds are ignored; a refusal
   logs one warning and changes nothing. */
void nvn_asagiri_object_changed(NvnObjKind nvn_kind, uint64_t address, uint32_t generation);
/* Reports the removal of one NVN object to Asagiri when it is active. Retire cached shaders after reporting a
   program removal. Internal NVN kinds are ignored and a refusal logs one warning. */
void nvn_asagiri_object_removed(NvnObjKind nvn_kind, uint64_t address, uint32_t generation);
/* Tracks CPU-accessible textures (such as dynamic glyph atlases) for direct CPU write detection under Asagiri.
   Must be called without objs_lock or vk_lock held. */
void nvn_asagiri_tex_watch_set(uint64_t tex_handle, uint64_t pool_handle, uint64_t gva, uint64_t alias_gva,
                               uint64_t size, uint32_t generation, int is_atlas_candidate);
void nvn_asagiri_tex_watch_remove(uint64_t tex_handle);
void nvn_asagiri_tex_watch_remove_pool(uint64_t pool_handle);
/* Caller tags for SNX_ARCEUS_ASAGIRI_PROFILE=1 range_need_read attribution. */
typedef enum {
    NVN_ASAGIRI_RB_OTHER = 0,
    NVN_ASAGIRI_RB_FLUSH_BULK = 1,
    NVN_ASAGIRI_RB_MEMPOOL_INV = 2,
    NVN_ASAGIRI_RB_BUF_INV = 3,
    NVN_ASAGIRI_RB_OWN_WATCH_ACQ = 4,
    NVN_ASAGIRI_RB_GMEM_READ = 5,
    NVN_ASAGIRI_RB_COUNT = 6
} NvnAsagiriReadCaller;
/* Reports that the guest CPU is about to read or write [address, address + length) to Asagiri when the bridge is
   active and not fallen back. A zero address or length is ignored; a refusal logs and changes nothing. */
void nvn_asagiri_range_need_read(uint64_t address, uint64_t length);
void nvn_asagiri_range_need_read_tagged(uint64_t address, uint64_t length, NvnAsagiriReadCaller caller);
void nvn_asagiri_profile_note_inv_skip(int is_buf);
extern int g_nvn_texel_defer;
int nvn_asagiri_texel_owned(uint64_t cpu, uint64_t size, const uint64_t addresses[3]);
int nvn_asagiri_texel_flush(uint64_t handle, uint32_t generation, uint64_t size, const uint64_t addresses[3]);
void nvn_asagiri_texel_push(uint64_t address, uint64_t size);
void nvn_asagiri_range_need_write(uint64_t address, uint64_t length);
/* Reports a guest CPU span to Asagiri once for each GPU alias of the span, after gmmu_aliases returns. */
void nvn_asagiri_range_need_read_cpu(uint64_t cpu_address, uint64_t length);
void nvn_asagiri_range_need_write_cpu(uint64_t cpu_address, uint64_t length);
/* Reports the all-range sentinel (0, UINT64_MAX) to Asagiri: read flushes all GPU writes, write clears all ranges. */
void nvn_asagiri_range_need_read_all(void);
void nvn_asagiri_range_need_write_all(void);
/* Defers range write reports made while vk_lock() is held on this thread until the outermost vk_unlock() flushes
   them. Zero address or length is ignored. The fixed-capacity thread-local queue allocates no heap; overflow
   collapses to the all-range write report. */
void nvn_asagiri_range_defer_write(uint64_t address, uint64_t length);
void nvn_asagiri_range_defer_write_cpu(uint64_t cpu_address, uint64_t length);
void nvn_asagiri_range_defer_write_all(void);
/* Sends this thread's deferred write ranges in order after clearing the queue; skips inactive, fallen-back and
   shutting-down states. */
void nvn_asagiri_range_flush_deferred(void);

#endif

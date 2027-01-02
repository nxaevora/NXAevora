/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Asagiri Unit 6 b1 effect context: scans one submission after serialization, splices the scene target binds
   and the AO effect-point markers, captures the lit draw's guest state, and dispatches an effect point to the AO
   direct-CB adapter. The context owns its descriptor pools, uniform ring and image views only. */
#include "nx/gpu/vk/asagiri_effects.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "nx/gpu/gpu.h"
#include "nx/gpu/nvn/nvn_asagiri.h"
#include "nx/gpu/nvn/nvn_native.h"
#include "nx/gpu/nvn/nvn_objtab.h"
#include "nx/gpu/nvn/nvn_params.h"
#include "nx/gpu/vk/ao.h"
#include "nx/gpu/vk/ao_math.h"
#include "nx/gpu/vk/bls.h"
#include "nx/gpu/vk/foliage.h"
#include "nx/gpu/vk/foliage_math.h"
#include "nx/gpu/vk/temporal_math.h"
#include "nx/gpu/vk/vfog.h"
#include "nx/gpu/vk/vfog_math.h"
#include "nx/gpu/vk/vfog_shaft_math.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"

#define ASAGIRI_EFFECT_BUFFER_MIN_CAPACITY 256u
#define ASAGIRI_EFFECT_UBO_ALIGN_DEFAULT 256u
#define ASAGIRI_EFFECT_DESC_POOL_SETS 64u
#define ASAGIRI_EFFECT_DESC_POOL_SAMPLERS 64u
#define ASAGIRI_EFFECT_DESC_POOL_STORAGE 64u
#define ASAGIRI_EFFECT_DESC_POOL_UBOS 32u
#define ASAGIRI_EFFECT_NORMAL_SLOT 18u
#define ASAGIRI_EFFECT_ALBEDO_SLOT 17u
#define ASAGIRI_EFFECT_SHADOW_SLOT 2u
#define ASAGIRI_EFFECT_BIND_STAGE_VERTEX 0u
#define ASAGIRI_EFFECT_BANK1_BYTES 36u
#define ASAGIRI_EFFECT_BANK3_BYTES 1040u
#define ASAGIRI_EFFECT_BANK4_PROJECTION_BYTES 0xC0u
#define ASAGIRI_EFFECT_BANK4_BYTES 0x140u
/* SH_CODE of vk/pipeline.c: the code window that one program hash reads. */
#define ASAGIRI_EFFECT_SHADER_CODE_BYTES 0x20000u
/* The lit draw's foliage words, as vk/foliage.c reads them. */
#define ASAGIRI_EFFECT_FOLIAGE_SCALE_OFF 0x000u
#define ASAGIRI_EFFECT_FOLIAGE_SUN_OFF 0x490u
#define ASAGIRI_EFFECT_FOLIAGE_COLOUR_OFF 0x950u
#define ASAGIRI_EFFECT_FOLIAGE_INTENSITY_OFF 0x95Cu
#define ASAGIRI_EFFECT_FOLIAGE_WORLD_OFF 0xC0u
#define ASAGIRI_EFFECT_FOLIAGE_CAMERA_OFF 0x130u

_Static_assert(ASAGIRI_EFFECT_CASCADE_MAX == (uint32_t)VFOG_CASCADE_MAX,
               "the effect state holds every vfog cascade");

enum {
    ASAGIRI_EFFECT_LOG_NO_COMPOSITE = 1u << 0,
    ASAGIRI_EFFECT_LOG_ZERO_SCENE_COLOR = 1u << 1,
    ASAGIRI_EFFECT_LOG_ZERO_SCENE_DEPTH = 1u << 2,
    ASAGIRI_EFFECT_LOG_ZERO_GBUFFER_NORMAL = 1u << 3,
    ASAGIRI_EFFECT_LOG_DISPATCH_NO_STATE = 1u << 4,
    ASAGIRI_EFFECT_LOG_ZERO_GBUFFER_ALBEDO = 1u << 5,
    ASAGIRI_EFFECT_LOG_ZERO_SHADOW_MASK = 1u << 6,
    ASAGIRI_EFFECT_LOG_ZERO_SHADOW_CASCADE_0 = 1u << 7,
    ASAGIRI_EFFECT_LOG_ZERO_SHADOW_CASCADE_1 = 1u << 8,
    ASAGIRI_EFFECT_LOG_NO_VFOG_DIRECT = 1u << 9,
    ASAGIRI_EFFECT_LOG_VFOG_ALIAS = 1u << 10,
    ASAGIRI_EFFECT_LOG_MULTI_COMPOSITE = 1u << 11
};

PMutex g_asagiri_effect_lock = PMUTEX_INIT;
static AsagiriEffectCtx g_asagiri_effect_ctx;
static uint32_t g_asagiri_effects_active_slots;

#ifdef SNX_ASAGIRI_EFFECTS_TEST
int g_asagiri_effects_prelit_override = -1;
#endif

AsagiriEffectCtx* asagiri_effects_ctx(void) { return &g_asagiri_effect_ctx; }

static int asagiri_effects_prelit_gate(void) {
#ifdef SNX_ASAGIRI_EFFECTS_TEST
    if (g_asagiri_effects_prelit_override >= 0) return g_asagiri_effects_prelit_override;
#endif
    const int ao_debug = __atomic_load_n(&g_settings.ao_debug_view, __ATOMIC_RELAXED);
    return ao_prelit_ok(vk_ao_on(), ao_debug, vk_bls_on(), vk_bls_session_off(), vk_bls_debug_view(),
                        vk_bls_ao_target(), 1);
}

/* 1 when bit was not logged before; caller does not hold g_asagiri_effect_lock. */
static int asagiri_effect_log_once(uint32_t bit) {
    int log = 0;
    pm_lock(&g_asagiri_effect_lock);
    if (!(g_asagiri_effect_ctx.log_flags & bit)) {
        g_asagiri_effect_ctx.log_flags |= bit;
        log = 1;
    }
    pm_unlock(&g_asagiri_effect_lock);
    return log;
}

/* 1 when bit was not logged before; caller holds g_asagiri_effect_lock. */
static int asagiri_effect_log_once_locked(uint32_t bit) {
    if (g_asagiri_effect_ctx.log_flags & bit) return 0;
    g_asagiri_effect_ctx.log_flags |= bit;
    return 1;
}

/* A constant-buffer read that gives no value: the program hash only needs the program's own code words. */
static int asagiri_effect_no_read(uint32_t index, uint32_t offset, uint32_t* out) {
    (void)index;
    (void)offset;
    (void)out;
    return 0;
}

/* The GPU thread is the only scanner; one static code window keeps a scan free of heap allocation. */
static uint8_t g_asagiri_effect_shader_code[ASAGIRI_EFFECT_SHADER_CODE_BYTES];

/* The hash of one stage's code of a live program record, from the cache when the record is the same; 0 when the
   program or its stage is not live. cb_addr receives the stage's constant buffer address when live, else 0. Caller
   does not hold g_asagiri_effect_lock. */
static uint64_t asagiri_effect_program_hash(uint64_t program, uint32_t stage, uint64_t* cb_addr) {
    if (cb_addr) *cb_addr = 0;
    if (!program) return 0;
    NvnObjTab* objs = nvn_asagiri_objtab();
    PMutex* lock = nvn_asagiri_objs_lock();
    if (!objs || !lock) return 0;
    uint32_t generation = 0, revision = 0, code_offset = 0, cb_offset = 0;
    int live = 0;
    pm_lock_shared(lock);
    const NvnObj* obj = nvn_objtab_find(objs, program);
    if (obj && obj->kind == (uint32_t)NVN_OBJ_PROGRAM && obj->data) {
        const ProgramRec* rec = obj->data;
        if (rec->stage_mask & (1u << stage)) {
            generation = obj->generation;
            revision = rec->shader_revision;
            code_offset = rec->stage[stage].code_offset;
            cb_offset = rec->stage[stage].cb_offset;
            live = 1;
        }
    }
    pm_unlock_shared(lock);
    if (!live) return 0;
    if (cb_addr) *cb_addr = NVN_SHADER_REGION_BASE + (uint64_t)cb_offset;
    pm_lock(&g_asagiri_effect_lock);
    for (uint32_t i = 0; i < ASAGIRI_EFFECT_HASH_CACHE; i++) {
        const AsagiriEffectHashEntry* e = &g_asagiri_effect_ctx.hash_cache[i];
        if (e->valid && e->program == program && e->generation == generation && e->revision == revision &&
            e->stage == stage) {
            const uint64_t cached = e->hash;
            pm_unlock(&g_asagiri_effect_lock);
            return cached;
        }
    }
    pm_unlock(&g_asagiri_effect_lock);
    gmem_read_code_raw(NVN_SHADER_REGION_BASE + (uint64_t)code_offset, g_asagiri_effect_shader_code,
                       ASAGIRI_EFFECT_SHADER_CODE_BYTES);
    uint32_t mlen = 0;
    const uint64_t hash =
        vk_shader_hash(g_asagiri_effect_shader_code, ASAGIRI_EFFECT_SHADER_CODE_BYTES, &mlen, asagiri_effect_no_read);
    if (!hash) return 0;
    pm_lock(&g_asagiri_effect_lock);
    AsagiriEffectHashEntry* slot =
        &g_asagiri_effect_ctx.hash_cache[g_asagiri_effect_ctx.hash_cache_next % ASAGIRI_EFFECT_HASH_CACHE];
    g_asagiri_effect_ctx.hash_cache_next = (g_asagiri_effect_ctx.hash_cache_next + 1u) % ASAGIRI_EFFECT_HASH_CACHE;
    *slot = (AsagiriEffectHashEntry){.valid = 1, .stage = stage, .program = program, .generation = generation,
                                     .revision = revision, .hash = hash};
    pm_unlock(&g_asagiri_effect_lock);
    return hash;
}

AsagiriEffectSlot* asagiri_effects_active_slot(AsagiriEffectCtx* ctx) {
    if (!ctx || !ctx->active_slot_valid || ctx->active_slot >= ASAGIRI_EFFECT_RING_SLOTS) return NULL;
    AsagiriEffectSlot* slot = &ctx->slots[ctx->active_slot];
    return slot->used ? slot : NULL;
}

static int asagiri_effect_slot_active(const AsagiriEffectCtx* ctx) {
    return asagiri_effects_active_slot((AsagiriEffectCtx*)ctx) != NULL;
}

/* 1 when the active slot's descriptor pool exists or was made; logs one warning on failure. */
static int asagiri_effect_pool_ensure(AsagiriEffectSlot* slot) {
    if (slot->pool) return 1;
    const VkDescriptorPoolSize sizes[3] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, ASAGIRI_EFFECT_DESC_POOL_SAMPLERS},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, ASAGIRI_EFFECT_DESC_POOL_STORAGE},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, ASAGIRI_EFFECT_DESC_POOL_UBOS}};
    const VkDescriptorPoolCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                           .maxSets = ASAGIRI_EFFECT_DESC_POOL_SETS,
                                           .poolSizeCount = 3u,
                                           .pPoolSizes = sizes};
    if (!VK_OK(vkCreateDescriptorPool(g_vk.dev, &ci, NULL, &slot->pool))) {
        slot->pool = VK_NULL_HANDLE;
        WARN_LIMIT(1, "asagiri: effect descriptor pool could not be made\n");
        return 0;
    }
    return 1;
}

VkDescriptorSet asagiri_effects_desc_alloc(AsagiriEffectCtx* ctx, VkDescriptorSetLayout layout) {
    if (!ctx || !layout) return VK_NULL_HANDLE;
    if (!asagiri_effect_slot_active(ctx)) {
        WARN_LIMIT(1, "asagiri: effect descriptor allocation has no active submission slot\n");
        return VK_NULL_HANDLE;
    }
    AsagiriEffectSlot* slot = &ctx->slots[ctx->active_slot];
    if (!asagiri_effect_pool_ensure(slot)) return VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                            .descriptorPool = slot->pool,
                                            .descriptorSetCount = 1u,
                                            .pSetLayouts = &layout};
    if (!VK_OK(vkAllocateDescriptorSets(g_vk.dev, &ai, &set))) return VK_NULL_HANDLE;
    return set;
}

static int asagiri_effect_ubo_ensure(AsagiriEffectSlot* slot) {
    if (slot->ubo && slot->ubo_map) return 1;
    const VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                    .size = ASAGIRI_EFFECT_UBO_BYTES,
                                    .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                    .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    const VmaAllocationCreateInfo aci = {
        .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    VmaAllocationInfo info = {0};
    if (!VK_OK(vmaCreateBuffer(g_vk.vma, &bci, &aci, &slot->ubo, &slot->ubo_mem, &info)) || !info.pMappedData) {
        if (slot->ubo) vmaDestroyBuffer(g_vk.vma, slot->ubo, slot->ubo_mem);
        slot->ubo = VK_NULL_HANDLE;
        slot->ubo_mem = VK_NULL_HANDLE;
        slot->ubo_map = NULL;
        slot->ubo_cap = 0;
        slot->ubo_used = 0;
        WARN_LIMIT(1, "asagiri: effect uniform ring could not be made\n");
        return 0;
    }
    slot->ubo_map = (uint8_t*)info.pMappedData;
    slot->ubo_cap = ASAGIRI_EFFECT_UBO_BYTES;
    slot->ubo_used = 0;
    return 1;
}

int asagiri_effects_ubo_write(AsagiriEffectCtx* ctx, const void* data, VkDeviceSize size, VkBuffer* out_buf,
                              VkDeviceSize* out_offset) {
    if (!ctx || !data || !size || !out_buf || !out_offset) return 0;
    if (!asagiri_effect_slot_active(ctx)) {
        WARN_LIMIT(1, "asagiri: effect uniform write has no active submission slot\n");
        return 0;
    }
    AsagiriEffectSlot* slot = &ctx->slots[ctx->active_slot];
    if (!asagiri_effect_ubo_ensure(slot)) return 0;
    VkDeviceSize align = g_vk.props.limits.minUniformBufferOffsetAlignment;
    if (!align) align = ASAGIRI_EFFECT_UBO_ALIGN_DEFAULT;
    if (slot->ubo_used > UINT64_MAX - (align - 1u)) return 0;
    VkDeviceSize off = (slot->ubo_used + align - 1u) / align * align;
    if (off > slot->ubo_cap || size > slot->ubo_cap - off) {
        WARN_LIMIT(1, "asagiri: effect uniform ring is full\n");
        return 0;
    }
    memcpy(slot->ubo_map + off, data, (size_t)size);
    const VkResult result = vmaFlushAllocation(g_vk.vma, slot->ubo_mem, off, size);
    if (result != VK_SUCCESS) {
        WARN_LIMIT(1, "asagiri: effect uniform ring flush failed (result %d)\n", (int)result);
        return 0;
    }
    slot->ubo_used = off + size;
    *out_buf = slot->ubo;
    *out_offset = off;
    return 1;
}

VkImageView asagiri_effects_view(AsagiriEffectCtx* ctx, VkImage image, VkFormat format, VkImageAspectFlags aspect) {
    if (!ctx || !image || format == VK_FORMAT_UNDEFINED) return VK_NULL_HANDLE;
    AsagiriEffectSlot* slot = asagiri_effects_active_slot(ctx);
    if (!slot) {
        WARN_LIMIT(1, "asagiri: effect image view has no active submission slot\n");
        return VK_NULL_HANDLE;
    }
    for (uint32_t i = 0; i < slot->view_count; i++) {
        const AsagiriEffectViewEntry* e = &slot->views[i];
        if (e->image == image && e->format == format && e->aspect == aspect) return e->view;
    }
    if (slot->view_count >= ASAGIRI_EFFECT_SLOT_VIEW_MAX) {
        WARN_LIMIT(1, "asagiri: effect submission slot image-view table is full\n");
        return VK_NULL_HANDLE;
    }
    const VkImageViewCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                      .image = image,
                                      .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                      .format = format,
                                      .subresourceRange = {aspect, 0, 1, 0, 1}};
    VkImageView view = VK_NULL_HANDLE;
    if (!VK_OK(vkCreateImageView(g_vk.dev, &ci, NULL, &view))) {
        WARN_LIMIT(1, "asagiri: effect image view could not be made\n");
        return VK_NULL_HANDLE;
    }
    slot->views[slot->view_count] = (AsagiriEffectViewEntry){image, format, aspect, view};
    slot->view_count++;
    return view;
}

static void asagiri_effect_slot_views_destroy(AsagiriEffectSlot* slot) {
    if (!slot) return;
    for (uint32_t i = 0; i < slot->view_count && i < ASAGIRI_EFFECT_SLOT_VIEW_MAX; i++) {
        if (slot->views[i].view && g_vk.dev) vkDestroyImageView(g_vk.dev, slot->views[i].view, NULL);
        slot->views[i] = (AsagiriEffectViewEntry){0};
    }
    slot->view_count = 0;
}

int asagiri_effects_store_frame(uint64_t sync_token, uint64_t frame_number, const AsagiriEffectFrameState* state) {
    if (!state || !state->valid) return 0;
    pm_lock(&g_asagiri_effect_lock);
    AsagiriEffectSlot* slot = NULL;
    for (uint32_t i = 0; i < ASAGIRI_EFFECT_RING_SLOTS; i++) {
        if (!g_asagiri_effect_ctx.slots[i].used) {
            slot = &g_asagiri_effect_ctx.slots[i];
            break;
        }
    }
    if (!slot) {
        pm_unlock(&g_asagiri_effect_lock);
        WARN_LIMIT(1, "asagiri: effect frame state ring is full, the frame has no effect state\n");
        return 0;
    }
    slot->used = 1;
    slot->recorded = 0;
    slot->sync_token = sync_token;
    slot->frame_number = frame_number;
    slot->state = *state;
    slot->ubo_used = 0;
    __atomic_fetch_add(&g_asagiri_effects_active_slots, 1u, __ATOMIC_RELEASE);
    pm_unlock(&g_asagiri_effect_lock);
    return 1;
}

/* Clears vfog_on of the stored slot of sync_token. Takes g_asagiri_effect_lock only; takes no vk_lock. */
void asagiri_effects_clear_vfog_on(uint64_t sync_token) {
    if (!sync_token) return;
    pm_lock(&g_asagiri_effect_lock);
    for (uint32_t i = 0; i < ASAGIRI_EFFECT_RING_SLOTS; i++) {
        AsagiriEffectSlot* slot = &g_asagiri_effect_ctx.slots[i];
        if (!slot->used || slot->sync_token != sync_token) continue;
        slot->state.vfog_on = 0;
        break;
    }
    pm_unlock(&g_asagiri_effect_lock);
}

void asagiri_effects_mark_recorded(uint64_t sync_token) {
    if (!sync_token || !__atomic_load_n(&g_asagiri_effects_active_slots, __ATOMIC_ACQUIRE)) return;
    pm_lock(&g_asagiri_effect_lock);
    for (uint32_t i = 0; i < ASAGIRI_EFFECT_RING_SLOTS; i++) {
        AsagiriEffectSlot* slot = &g_asagiri_effect_ctx.slots[i];
        if (!slot->used || slot->sync_token != sync_token) continue;
        slot->recorded = 1;
        break;
    }
    pm_unlock(&g_asagiri_effect_lock);
}

void asagiri_effects_retire_submission(uint64_t sync_token) {
    if (!sync_token || !__atomic_load_n(&g_asagiri_effects_active_slots, __ATOMIC_ACQUIRE)) return;
    pm_lock(&g_asagiri_effect_lock);
    for (uint32_t i = 0; i < ASAGIRI_EFFECT_RING_SLOTS; i++) {
        AsagiriEffectSlot* slot = &g_asagiri_effect_ctx.slots[i];
        if (!slot->used || slot->sync_token != sync_token) continue;
        slot->used = 0;
        slot->recorded = 0;
        slot->sync_token = 0;
        slot->frame_number = 0;
        asagiri_effect_slot_views_destroy(slot);
        if (slot->pool && g_vk.dev) vkResetDescriptorPool(g_vk.dev, slot->pool, 0);
        slot->ubo_used = 0;
        vk_ao_direct_slot_destroy(slot->ao_direct);
        slot->ao_direct = NULL;
        vk_foliage_direct_slot_destroy(slot->foliage_direct);
        slot->foliage_direct = NULL;
        vk_vfog_direct_slot_destroy(slot->vfog_direct);
        slot->vfog_direct = NULL;
        if (g_asagiri_effect_ctx.active_slot_valid && g_asagiri_effect_ctx.active_slot == i)
            g_asagiri_effect_ctx.active_slot_valid = 0;
        const uint32_t cur = __atomic_load_n(&g_asagiri_effects_active_slots, __ATOMIC_RELAXED);
        if (cur) __atomic_store_n(&g_asagiri_effects_active_slots, cur - 1u, __ATOMIC_RELEASE);
        break;
    }
    pm_unlock(&g_asagiri_effect_lock);
}

void asagiri_effects_shutdown(void) {
    pm_lock(&g_asagiri_effect_lock);
    for (uint32_t i = 0; i < ASAGIRI_EFFECT_RING_SLOTS; i++) {
        AsagiriEffectSlot* slot = &g_asagiri_effect_ctx.slots[i];
        asagiri_effect_slot_views_destroy(slot);
        if (slot->pool && g_vk.dev) vkDestroyDescriptorPool(g_vk.dev, slot->pool, NULL);
        slot->pool = VK_NULL_HANDLE;
        vk_ao_direct_slot_destroy(slot->ao_direct);
        slot->ao_direct = NULL;
        vk_foliage_direct_slot_destroy(slot->foliage_direct);
        slot->foliage_direct = NULL;
        vk_vfog_direct_slot_destroy(slot->vfog_direct);
        slot->vfog_direct = NULL;
        if (slot->ubo) vmaDestroyBuffer(g_vk.vma, slot->ubo, slot->ubo_mem);
        slot->ubo = VK_NULL_HANDLE;
        slot->ubo_mem = VK_NULL_HANDLE;
        slot->ubo_map = NULL;
        slot->ubo_cap = 0;
        slot->ubo_used = 0;
        slot->used = 0;
        slot->recorded = 0;
    }
    vk_vfog_direct_shutdown();
    memset(&g_asagiri_effect_ctx, 0, sizeof g_asagiri_effect_ctx);
    __atomic_store_n(&g_asagiri_effects_active_slots, 0u, __ATOMIC_RELEASE);
    pm_unlock(&g_asagiri_effect_lock);
}

/* Effective channel count of a Vulkan format, as ao.c's ao_channels reads the lit colour test. */
static int asagiri_effect_channels(VkFormat fmt) {
    switch (fmt) {
    case VK_FORMAT_R8_UNORM:
    case VK_FORMAT_R8_SNORM:
    case VK_FORMAT_R8_UINT:
    case VK_FORMAT_R8_SINT:
    case VK_FORMAT_R16_UNORM:
    case VK_FORMAT_R16_SFLOAT:
    case VK_FORMAT_R32_SFLOAT:
        return 1;
    case VK_FORMAT_R8G8_UNORM:
    case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_R16G16_UNORM:
    case VK_FORMAT_R32G32_SFLOAT:
        return 2;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_R16G16B16A16_SFLOAT:
    case VK_FORMAT_R16G16B16A16_UNORM:
    case VK_FORMAT_R32G32B32A32_SFLOAT:
        return 4;
    default:
        return 0;
    }
}

typedef struct {
    uint8_t valid;
    uint64_t object;
    uint32_t generation;
    uint64_t address;
    VkFormat format;
    uint32_t width, height;
} AsagiriEffectScannedTarget;

typedef struct {
    uint8_t has_native;
    uint8_t valid;
    uint8_t is_depth;
    uint64_t object;
    uint32_t generation;
    uint64_t address;
    VkFormat format;
    uint32_t width, height;
} AsagiriEffectScannedTexture;

typedef struct {
    uint8_t has_native;
    NvnNativeBindTexture native;
} AsagiriEffectScannedBind;

typedef struct {
    uint64_t address;
    uint32_t size;
    uint8_t valid;
} AsagiriEffectScannedUniform;

typedef struct {
    NvnOpRenderTargets targets;
    int have_targets;
    AsagiriEffectScannedBind tex[NVN_BIND_SLOT_MAX];
    AsagiriEffectScannedUniform uniform[NVN_UNIFORM_SLOT_MAX];
    AsagiriEffectScannedUniform vuniform[NVN_UNIFORM_SLOT_MAX];
    uint64_t fs_hash;
    uint64_t fs_cb;
    uint8_t fs_cb_valid;
    NvnOpViewport viewport[NVN_VIEWPORTS_MAX];
    uint8_t viewport_valid[NVN_VIEWPORTS_MAX];
    NvnOpDepthRange depth_range[NVN_VIEWPORTS_MAX];
    uint8_t depth_range_valid[NVN_VIEWPORTS_MAX];
    AoHook hook;
    AoPassKey last_pass;
    int pass_count;
    int gbuffer_taken;
    int saw_draw;
    uint64_t learned_color;
    uint64_t learned_depth;
    int learned_changed;
} AsagiriEffectScan;

typedef struct {
    int have_lit;
    int have_post;
    uint32_t lit_buffer;
    size_t lit_offset;
    uint32_t post_buffer;
    size_t post_offset;
    int emit_scene_color, emit_scene_depth, emit_gbuffer_normal;
    int emit_gbuffer_albedo, emit_shadow_mask;
    uint64_t scene_color_addr, scene_depth_addr, gbuffer_normal_addr;
    uint64_t gbuffer_albedo_addr, shadow_mask_addr;
    uint32_t scene_color_gen, scene_depth_gen, gbuffer_normal_gen;
    uint32_t gbuffer_albedo_gen, shadow_mask_gen;
    int pre_lit;
    int post_ao, post_foliage, post_vfog;
} AsagiriEffectEmit;

/* 1 and the target's captured record when the object is a live texture of this generation. */
static int asagiri_effect_lookup_target(const NvnObjTab* objs, uint64_t object, uint32_t generation, int depth,
                                        AsagiriEffectScannedTarget* out) {
    *out = (AsagiriEffectScannedTarget){0};
    if (!objs || !object || !generation || !nvn_objtab_valid(objs, object, generation)) return 0;
    const NvnObj* obj = nvn_objtab_find(objs, object);
    if (!obj || obj->kind != (uint32_t)NVN_OBJ_TEXTURE || !obj->data) return 0;
    const NvnTexture* t = obj->data;
    const uint32_t word = nvn_rt_format_word(t->builder.format);
    out->object = object;
    out->generation = generation;
    out->address = t->address;
    out->width = t->builder.width;
    out->height = t->builder.height;
    out->format = word ? (depth ? vk_zt_format(word).vk : vk_rt_format(word).vk) : VK_FORMAT_UNDEFINED;
    out->valid = out->width != 0 && out->height != 0;
    return out->valid;
}

/* 1 and the bound texture record when a native bind texture is live and its pool is live. */
static int asagiri_effect_lookup_bound(const NvnObjTab* objs, const NvnNativeBindTexture* native,
                                       AsagiriEffectScannedTexture* out) {
    *out = (AsagiriEffectScannedTexture){0};
    if (!objs || !native || !native->texture || !native->resolved) return 0;
    const NvnObj* obj = nvn_objtab_find(objs, native->texture);
    if (!obj || obj->kind != (uint32_t)NVN_OBJ_TEXTURE || !obj->data) return 0;
    const NvnTexture* t = obj->data;
    if (!nvn_objtab_native_bind_texture_valid(objs, native->texture, native->generation, native->resolved,
                                              t->builder.pool, t->pool_generation))
        return 0;
    const uint32_t word = nvn_rt_format_word(t->builder.format);
    const int depth = t->builder.format >= 0x31u && t->builder.format <= 0x36u;
    const VkFmt fmt = word ? (depth ? vk_zt_format(word) : vk_rt_format(word)) : (VkFmt){0};
    out->object = native->texture;
    out->generation = obj->generation;
    out->address = t->address;
    out->format = fmt.vk;
    out->is_depth = fmt.depth != 0 ? 1u : 0u;
    out->width = t->builder.width;
    out->height = t->builder.height;
    out->valid = out->width != 0 && out->height != 0;
    return out->valid;
}

static void asagiri_effect_capture_fog(AsagiriEffectFrameState* st, const AsagiriEffectScan* sc) {
    st->fog = (AsagiriEffectFog){0};
    /* Bank 1 is the bound fragment program's constant buffer; banks 3 and 4 are NVN uniform slots 0 and 1. */
    const AsagiriEffectScannedUniform b1 = {.address = sc->fs_cb, .valid = sc->fs_cb_valid};
    const AsagiriEffectScannedUniform b3 = sc->uniform[0];
    const AsagiriEffectScannedUniform b4 = sc->uniform[1];
    if (!b3.valid || !b3.address || b3.size < ASAGIRI_EFFECT_BANK3_BYTES || !b1.valid || !b1.address || !b4.valid ||
        !b4.address || b4.size < ASAGIRI_EFFECT_BANK4_BYTES) {
        WARN_LIMIT(1, "asagiri: lit draw fog banks are missing or short; the AO keeps its value\n");
        return;
    }
    for (int i = 0; i < 4; ++i) {
        st->fog.c[i] = vk_gmem_f32(b3.address + 1008u + 4u * (u64)i);
        st->fog.e64[i] = vk_gmem_f32(b3.address + 1024u + 4u * (u64)i);
        st->fog.e19[i] = vk_gmem_f32(b4.address + 304u + 4u * (u64)i);
    }
    st->fog.b1 = vk_gmem_f32(b1.address + 32u);
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row)
            st->fog.m[col][row] = vk_gmem_f32(b4.address + 192u + 16u * (u64)col + 4u * (u64)row);
    st->fog.valid = 1;
}

static void asagiri_effect_capture_normal(AsagiriEffectFrameState* st, const AsagiriEffectScan* sc,
                                          int normal_bound) {
    st->normal = (AsagiriEffectNormal){0};
    const AsagiriEffectScannedUniform b1 = {.address = sc->fs_cb, .valid = sc->fs_cb_valid};
    const AsagiriEffectScannedUniform b4 = sc->uniform[1];
    if (!normal_bound || !b1.valid || !b1.address || !b4.valid || !b4.address ||
        b4.size < ASAGIRI_EFFECT_BANK4_PROJECTION_BYTES) {
        return;
    }
    float vp[16], p[16];
    for (int i = 0; i < 16; i++) {
        vp[i] = vk_gmem_f32(b4.address + 4u * (u64)i);
        p[i] = vk_gmem_f32(b4.address + 0x80u + 4u * (u64)i);
    }
    float view[9];
    if (!ao_normal_view_matrix(vp, p, view)) return;
    const float scale = vk_gmem_f32(b1.address);
    if (!isfinite(scale) || scale == 0.0f) return;
    memcpy(st->normal.view, view, sizeof st->normal.view);
    st->normal.scale = scale;
    st->normal.valid = 1;
}

static void asagiri_effect_capture_state(AsagiriEffectFrameState* st, const AsagiriEffectScan* sc,
                                         const AsagiriEffectScannedTarget* color,
                                         const AsagiriEffectScannedTarget* depth,
                                         const AsagiriEffectScannedTexture* normal_bind) {
    st->scene_color_format = color->format;
    st->scene_width = color->width;
    st->scene_height = color->height;
    st->scene_depth_format = depth->format;
    st->depth_width = depth->width;
    st->depth_height = depth->height;
    if (normal_bind->valid) {
        st->gbuffer_normal_format = normal_bind->format;
        st->normal_width = normal_bind->width;
        st->normal_height = normal_bind->height;
        st->has_gbuffer_normal = 1;
        asagiri_effect_capture_normal(st, sc, 1);
    }
    asagiri_effect_capture_fog(st, sc);
    const AsagiriEffectScannedUniform b4 = sc->uniform[1];
    if (b4.valid && b4.address && b4.size >= ASAGIRI_EFFECT_BANK4_PROJECTION_BYTES) {
        for (int i = 0; i < 16; i++) st->projection[i] = vk_gmem_f32(b4.address + 0x80u + 4u * (u64)i);
        st->has_projection = 1;
    }
    if (sc->viewport_valid[0]) {
        st->viewport[0] = sc->viewport[0].x;
        st->viewport[1] = sc->viewport[0].y;
        st->viewport[2] = sc->viewport[0].width;
        st->viewport[3] = sc->viewport[0].height;
        st->has_viewport = 1;
    }
    if (sc->depth_range_valid[0]) {
        const NvnOpDepthRange range = sc->depth_range[0];
        float near_value, far_value;
        memcpy(&near_value, &range.near_bits, sizeof near_value);
        memcpy(&far_value, &range.far_bits, sizeof far_value);
        if (isfinite(near_value) && isfinite(far_value)) {
            if (range.depth_mode == 1u) {
                st->depth_translate = near_value;
                st->depth_scale = far_value - near_value;
            } else {
                st->depth_translate = (near_value + far_value) * 0.5f;
                st->depth_scale = (far_value - near_value) * 0.5f;
            }
            st->has_depth_range = 1;
        }
    }
}

/* Captures the lit draw's foliage inputs from its slots and banks 1, 3 and 4, as vk/foliage.c does. */
static void asagiri_effect_capture_foliage(AsagiriEffectFrameState* st, const AsagiriEffectScan* sc,
                                           const AsagiriEffectScannedTexture* albedo,
                                           const AsagiriEffectScannedTexture* normal,
                                           const AsagiriEffectScannedTexture* shadow,
                                           const AsagiriEffectScannedTarget* depth) {
    AsagiriEffectFoliageLit* lit = &st->foliage_lit;
    *lit = (AsagiriEffectFoliageLit){0};
    if (sc->fs_hash != FOLIAGE_LIT_HASH) return;
    if (!st->has_viewport || !foliage_viewport_ok(st->viewport)) return;
    if (!albedo->valid || !normal->valid || !shadow->valid) return;
    if (albedo->width != depth->width || albedo->height != depth->height) return;
    const AsagiriEffectScannedUniform b1 = {.address = sc->fs_cb, .valid = sc->fs_cb_valid};
    const AsagiriEffectScannedUniform b3 = sc->uniform[0];
    const AsagiriEffectScannedUniform b4 = sc->uniform[1];
    if (!b1.valid || !b1.address || !b3.valid || !b3.address || !foliage_bank3_ok(b3.size) || !b4.valid ||
        !b4.address || !foliage_bank4_ok(b4.size))
        return;
    const float stored[3] = {vk_gmem_f32(b3.address + ASAGIRI_EFFECT_FOLIAGE_SUN_OFF),
                             vk_gmem_f32(b3.address + ASAGIRI_EFFECT_FOLIAGE_SUN_OFF + 4u),
                             vk_gmem_f32(b3.address + ASAGIRI_EFFECT_FOLIAGE_SUN_OFF + 8u)};
    if (!foliage_sun(stored, lit->sun)) return;
    for (uint32_t i = 0; i < 3u; i++)
        lit->colour[i] = vk_gmem_f32(b3.address + ASAGIRI_EFFECT_FOLIAGE_COLOUR_OFF + 4u * (u64)i);
    lit->intensity = vk_gmem_f32(b3.address + ASAGIRI_EFFECT_FOLIAGE_INTENSITY_OFF);
    if (!foliage_light_ok(lit->colour, lit->intensity)) return;
    lit->normal_scale = vk_gmem_f32(b1.address + ASAGIRI_EFFECT_FOLIAGE_SCALE_OFF);
    if (!isfinite(lit->normal_scale) || lit->normal_scale == 0.0f) return;
    for (uint32_t i = 0; i < 16u; i++)
        lit->world[i] = vk_gmem_f32(b4.address + ASAGIRI_EFFECT_FOLIAGE_WORLD_OFF + 4u * (u64)i);
    for (uint32_t i = 0; i < 3u; i++)
        lit->camera[i] = vk_gmem_f32(b4.address + ASAGIRI_EFFECT_FOLIAGE_CAMERA_OFF + 4u * (u64)i);
    memcpy(lit->viewport, st->viewport, sizeof lit->viewport);
    lit->albedo_format = albedo->format;
    lit->normal_format = normal->format;
    lit->shadow_format = shadow->format;
    lit->albedo_width = albedo->width;
    lit->albedo_height = albedo->height;
    lit->normal_width = normal->width;
    lit->normal_height = normal->height;
    lit->shadow_width = shadow->width;
    lit->shadow_height = shadow->height;
    lit->valid = 1;
}

/* Captures the lit draw's volumetric fog inputs from its banks 1, 3, 4 and 5. */
static void asagiri_effect_capture_vfog_lit(AsagiriEffectFrameState* st, const AsagiriEffectScan* sc) {
    AsagiriEffectVfogLit* lit = &st->vfog_lit;
    *lit = (AsagiriEffectVfogLit){0};
    if (!vfog_lit_program(sc->fs_hash)) return;
    const AsagiriEffectScannedUniform b1 = {.address = sc->fs_cb, .valid = sc->fs_cb_valid};
    const AsagiriEffectScannedUniform b3 = sc->uniform[0];
    const AsagiriEffectScannedUniform b4 = sc->uniform[1];
    const AsagiriEffectScannedUniform b5 = sc->uniform[2];
    if (st->vfog_on && b3.valid && b3.address && vfog_bank3_mute_ok(b3.size)) {
        lit->bank3_addr = b3.address;
        lit->bank3_size = b3.size;
        lit->bank3_valid = 1u;
    }
    if (!b3.valid || !b3.address || !vfog_bank3_capture_ok(b3.size) || !b4.valid || !b4.address ||
        !vfog_bank4_capture_ok(b4.size) || !b1.valid || !b1.address)
        return;
    for (uint32_t i = 0; i < 4u; i++) {
        lit->c[i] = vk_gmem_f32(b3.address + VFOG_C_OFFSET + 4u * (u64)i);
        lit->e64[i] = vk_gmem_f32(b3.address + VFOG_E64_OFFSET + 4u * (u64)i);
        lit->e121[i] = vk_gmem_f32(b3.address + VFOG_E121_OFFSET + 4u * (u64)i);
        lit->e19[i] = vk_gmem_f32(b4.address + VFOG_E19_OFFSET + 4u * (u64)i);
    }
    for (uint32_t i = 0; i < 3u; i++) {
        lit->sun_dir[i] = vk_gmem_f32(b3.address + VFOG_SUN_DIR_OFFSET + 4u * (u64)i);
        lit->sun_colour[i] = vk_gmem_f32(b3.address + VFOG_SUN_COLOUR_OFFSET + 4u * (u64)i);
    }
    lit->sun_intensity = vk_gmem_f32(b3.address + VFOG_SUN_INTENSITY_OFFSET);
    for (uint32_t col = 0; col < 4u; col++)
        for (uint32_t row = 0; row < 4u; row++)
            lit->m[4u * col + row] = vk_gmem_f32(b4.address + VFOG_M_OFFSET + 16u * (u64)col + 4u * (u64)row);
    lit->cascade_reach = vk_gmem_f32(b3.address + VFOG_CASCADE_REACH_OFFSET);
    const float count_f = vk_gmem_f32(b3.address + VFOG_CASCADE_COUNT_OFFSET);
    lit->cascade_count = isfinite(count_f) && count_f >= 0.0f && count_f < 1e6f ? (int)count_f : 0;
    lit->cascade_split[0] = vk_gmem_f32(b3.address + VFOG_CASCADE_SPLIT0_OFFSET);
    lit->cascade_split[1] = vk_gmem_f32(b3.address + VFOG_CASCADE_SPLIT1_OFFSET);
    lit->cascade_split[2] = vk_gmem_f32(b3.address + VFOG_CASCADE_SPLIT2_OFFSET);
    if (b5.valid && b5.address && vfog_bank5_capture_ok(b5.size)) {
        for (uint32_t i = 0; i < (uint32_t)VFOG_CASCADE_MAX; i++)
            for (uint32_t col = 0; col < 4u; col++)
                for (uint32_t row = 0; row < 4u; row++)
                    lit->cascade_m[i][4u * col + row] = vk_gmem_f32(
                        b5.address + (u64)VFOG_CASCADE_M_STRIDE * (u64)i + 16u * (u64)col + 4u * (u64)row);
        lit->cascade_ok = 1;
    }
    lit->floor_value = vk_gmem_f32(b1.address + VFOG_FLOOR_OFFSET);
    if (st->has_viewport) memcpy(lit->viewport, st->viewport, sizeof lit->viewport);
    lit->hash = sc->fs_hash;
    lit->valid = 1;
}

/* Captures the sky draw's disc direction from its vertex bank 3, as vk/vfog.c does. */
static void asagiri_effect_capture_vfog_sky(AsagiriEffectFrameState* st, const AsagiriEffectScan* sc) {
    if (!vfog_sky_program(sc->fs_hash)) return;
    AsagiriEffectVfogSky* sky = &st->vfog_sky;
    *sky = (AsagiriEffectVfogSky){0};
    const AsagiriEffectScannedUniform b3 = sc->vuniform[0];
    if (!b3.valid || !b3.address || b3.size < VFOG_SKY_BANK3_MIN) return;
    for (uint32_t i = 0; i < 3u; i++)
        sky->sun_dir[i] = vk_gmem_f32(b3.address + VFOG_SKY_DISC_DIR_OFFSET + 4u * (u64)i);
    sky->valid = vfog_shaft_dir_valid(sky->sun_dir) ? 1u : 0u;
}

/* Captures one sun shadow pass's depth map, in the order of first sight, from its depth target and pass state. */
static void asagiri_effect_capture_vfog_map(AsagiriEffectFrameState* st, const AsagiriEffectScan* sc,
                                            const AsagiriEffectScannedTarget* depth) {
    if (!depth->valid || !depth->width || !depth->height) return;
    for (uint32_t i = 0; i < ASAGIRI_EFFECT_CASCADE_MAX; i++)
        if (st->vfog_map[i].valid && st->vfog_map[i].object == depth->object) return;
    AsagiriEffectVfogMap* map = NULL;
    for (uint32_t i = 0; i < ASAGIRI_EFFECT_CASCADE_MAX; i++)
        if (!st->vfog_map[i].valid) {
            map = &st->vfog_map[i];
            break;
        }
    if (!map) return;
    *map = (AsagiriEffectVfogMap){0};
    map->valid = 1;
    map->object = depth->object;
    map->generation = depth->generation;
    map->format = depth->format;
    map->width = depth->width;
    map->height = depth->height;
    map->hash = sc->fs_hash;
    map->depth_scale = 1.0f;
    if (sc->viewport_valid[0]) {
        map->viewport[0] = sc->viewport[0].x;
        map->viewport[1] = sc->viewport[0].y;
        map->viewport[2] = sc->viewport[0].width;
        map->viewport[3] = sc->viewport[0].height;
    }
    if (sc->depth_range_valid[0]) {
        const NvnOpDepthRange range = sc->depth_range[0];
        float near_value, far_value;
        memcpy(&near_value, &range.near_bits, sizeof near_value);
        memcpy(&far_value, &range.far_bits, sizeof far_value);
        if (isfinite(near_value) && isfinite(far_value)) {
            if (range.depth_mode == 1u) {
                map->depth_translate = near_value;
                map->depth_scale = far_value - near_value;
            } else {
                map->depth_translate = (near_value + far_value) * 0.5f;
                map->depth_scale = (far_value - near_value) * 0.5f;
            }
        }
    }
}

/* 1 when the target's attachment view selects a nonzero base layer. */
static int asagiri_effect_target_layered(const NvnOpTarget* target) {
    return target && target->has_view && (target->view.flags & NVN_VIEW_LAYERS) && target->view.base_layer != 0;
}

/* Evaluates one NVN_OP_DRAW: updates the pass and hook state, and plans the lit/post-lit splices and the frame
   state capture. Caller does not hold g_asagiri_effect_lock. */
static void asagiri_effect_eval_draw(AsagiriEffectScan* sc, uint32_t buffer_index, size_t draw_offset,
                                     AsagiriEffectEmit* emit, AsagiriEffectFrameState* st) {
    const NvnOpRenderTargets* targets = &sc->targets;
    AsagiriEffectScannedTarget colors[NVN_RENDER_TARGETS_MAX];
    memset(colors, 0, sizeof colors);
    AsagiriEffectScannedTarget depth = {0};
    AsagiriEffectScannedTexture normal_bind = {0};
    AsagiriEffectScannedTexture albedo_bind = {0};
    AsagiriEffectScannedTexture shadow_bind = {0};
    int color_count = 0;
    int valid_color_count = 0;
    NvnObjTab* objs = nvn_asagiri_objtab();
    PMutex* lock = nvn_asagiri_objs_lock();
    if (objs && lock) {
        pm_lock_shared(lock);
        const uint32_t count = targets->count < NVN_RENDER_TARGETS_MAX ? targets->count : NVN_RENDER_TARGETS_MAX;
        for (uint32_t i = 0; i < count; i++) {
            if (!targets->color[i].texture) continue;
            color_count++;
            if (asagiri_effect_lookup_target(objs, targets->color[i].texture, targets->color[i].generation, 0,
                                             &colors[i]))
                valid_color_count++;
        }
        if (targets->depth.texture)
            (void)asagiri_effect_lookup_target(objs, targets->depth.texture, targets->depth.generation, 1, &depth);
        if (sc->tex[ASAGIRI_EFFECT_NORMAL_SLOT].has_native)
            (void)asagiri_effect_lookup_bound(objs, &sc->tex[ASAGIRI_EFFECT_NORMAL_SLOT].native, &normal_bind);
        if (sc->tex[ASAGIRI_EFFECT_ALBEDO_SLOT].has_native)
            (void)asagiri_effect_lookup_bound(objs, &sc->tex[ASAGIRI_EFFECT_ALBEDO_SLOT].native, &albedo_bind);
        if (sc->tex[ASAGIRI_EFFECT_SHADOW_SLOT].has_native)
            (void)asagiri_effect_lookup_bound(objs, &sc->tex[ASAGIRI_EFFECT_SHADOW_SLOT].native, &shadow_bind);
        /* The composite draw: one non-B10G11R11 colour target, no depth target, sampling a B10G11R11 colour and a
           depth texture of equal size. */
        if (targets->count == 1u && color_count == 1 && colors[0].valid &&
            colors[0].format != VK_FORMAT_B10G11R11_UFLOAT_PACK32 && !targets->depth.texture) {
            AsagiriEffectScannedTexture sampled_color = {0}, sampled_depth = {0};
            for (uint32_t slot = 0; slot < NVN_BIND_SLOT_MAX && (!sampled_color.valid || !sampled_depth.valid); slot++) {
                if (!sc->tex[slot].has_native) continue;
                AsagiriEffectScannedTexture bt;
                if (!asagiri_effect_lookup_bound(objs, &sc->tex[slot].native, &bt)) continue;
                if (bt.width != colors[0].width || bt.height != colors[0].height) continue;
                if (bt.is_depth) {
                    if (!sampled_depth.valid) sampled_depth = bt;
                } else if (bt.format == VK_FORMAT_B10G11R11_UFLOAT_PACK32) {
                    if (!sampled_color.valid) sampled_color = bt;
                }
            }
            if (sampled_color.valid && sampled_depth.valid &&
                (sc->learned_color != sampled_color.address || sc->learned_depth != sampled_depth.address)) {
                sc->learned_color = sampled_color.address;
                sc->learned_depth = sampled_depth.address;
                sc->learned_changed = 1;
            }
        }
        pm_unlock_shared(lock);
    }
    if (depth.valid && sc->fs_hash && vfog_shadow_program(sc->fs_hash))
        asagiri_effect_capture_vfog_map(st, sc, &depth);
    if (sc->fs_hash && vfog_sky_program(sc->fs_hash)) asagiri_effect_capture_vfog_sky(st, sc);
    const int gbuffer = !sc->gbuffer_taken && sc->learned_depth != 0 && depth.valid &&
                        depth.address == sc->learned_depth && valid_color_count >= 3;
    if (gbuffer) sc->gbuffer_taken = 1;
    AoPassKey key = {0};
    key.valid = 1;
    key.kind = 0;
    key.n = (int)(targets->count < AO_PASS_TARGETS ? targets->count : AO_PASS_TARGETS);
    key.has_depth = targets->depth.texture != 0;
    key.depth = depth.valid ? depth.address : 0;
    for (int i = 0; i < key.n; i++) key.color[i] = colors[i].valid ? colors[i].address : 0;
    if (ao_pass_changed(&sc->last_pass, &key)) {
        sc->last_pass = key;
        sc->pass_count++;
    }
    AoDraw draw = {0};
    draw.color0 = colors[0].valid ? colors[0].address : 0;
    draw.w = (int)colors[0].width;
    draw.h = (int)colors[0].height;
    draw.components = colors[0].valid ? asagiri_effect_channels(colors[0].format) : 0;
    draw.depth = depth.valid ? depth.address : 0;
    draw.depth_w = (int)depth.width;
    draw.depth_h = (int)depth.height;
    draw.pass = sc->pass_count;
    draw.gbuffer = gbuffer;
    const uint64_t lit_before = sc->hook.lit;
    const int fired = ao_hook_step(&sc->hook, &draw);
    const int became_lit = lit_before == 0 && sc->hook.lit != 0;
    if (became_lit) {
        if (sc->learned_depth != 0 && sc->learned_color != 0 && colors[0].valid && depth.valid) {
            if (asagiri_effect_target_layered(&targets->color[0]) ||
                asagiri_effect_target_layered(&targets->depth)) {
                WARN_LIMIT(1, "asagiri: effect splice skipped: the lit draw uses a layered attachment view\n");
            } else {
                emit->have_lit = 1;
                emit->lit_buffer = buffer_index;
                emit->lit_offset = draw_offset;
                emit->emit_scene_color = 1;
                emit->scene_color_addr = colors[0].object;
                emit->scene_color_gen = colors[0].generation;
                emit->emit_scene_depth = 1;
                emit->scene_depth_addr = depth.object;
                emit->scene_depth_gen = depth.generation;
                if (normal_bind.valid) {
                    emit->emit_gbuffer_normal = 1;
                    emit->gbuffer_normal_addr = normal_bind.object;
                    emit->gbuffer_normal_gen = normal_bind.generation;
                } else {
                    WARN_LIMIT(1,
                               "asagiri: gbuffer_normal bind omitted: the 0x2C texture bind is unresolved or stale\n");
                }
                if (albedo_bind.valid) {
                    emit->emit_gbuffer_albedo = 1;
                    emit->gbuffer_albedo_addr = albedo_bind.object;
                    emit->gbuffer_albedo_gen = albedo_bind.generation;
                } else if (sc->tex[ASAGIRI_EFFECT_ALBEDO_SLOT].has_native) {
                    WARN_LIMIT(1,
                               "asagiri: gbuffer_albedo bind omitted: the 0x2A texture bind is unresolved or stale\n");
                }
                if (shadow_bind.valid) {
                    emit->emit_shadow_mask = 1;
                    emit->shadow_mask_addr = shadow_bind.object;
                    emit->shadow_mask_gen = shadow_bind.generation;
                } else if (sc->tex[ASAGIRI_EFFECT_SHADOW_SLOT].has_native) {
                    WARN_LIMIT(1,
                               "asagiri: shadow_mask bind omitted: the 0x0C texture bind is unresolved or stale\n");
                }
                asagiri_effect_capture_state(st, sc, &colors[0], &depth, &normal_bind);
                asagiri_effect_capture_foliage(st, sc, &albedo_bind, &normal_bind, &shadow_bind, &depth);
                asagiri_effect_capture_vfog_lit(st, sc);
                st->pre_lit = asagiri_effects_prelit_gate() ? 1u : 0u;
                emit->pre_lit = st->pre_lit;
            }
        }
    }
    if (fired && emit->have_lit) {
        const int post_ao = vk_ao_on();
        const int post_foliage = foliage_asagiri_post_ok(vk_foliage_on(), st->bls_foliage_folded);
        const int post_vfog = st->vfog_on != 0;
        if (post_ao || post_foliage || post_vfog) {
            emit->have_post = 1;
            emit->post_buffer = buffer_index;
            emit->post_offset = draw_offset;
            emit->post_ao = post_ao;
            emit->post_foliage = post_foliage;
            emit->post_vfog = post_vfog;
            st->post_lit = 1;
        }
    }
}

/* Grows dst to hold extra more bytes. 1 on success, 0 on out of memory (contents unchanged). */
static int asagiri_effect_reserve(NvnAsagiriBuffer* dst, size_t extra) {
    if (!dst || extra > (size_t)-1 - dst->used) return 0;
    const size_t need = dst->used + extra;
    if (need <= dst->cap) return 1;
    size_t cap = dst->cap ? dst->cap : ASAGIRI_EFFECT_BUFFER_MIN_CAPACITY;
    while (cap < need) {
        if (cap > (size_t)-1 / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    uint8_t* fresh = realloc(dst->data, cap);
    if (!fresh) return 0;
    dst->data = fresh;
    dst->cap = cap;
    return 1;
}

int asagiri_effects_enabled(void) {
    /* The legacy renderer latches vk_vfog_on until its own frame ends. Native submissions need the live setting. */
    return vk_ao_on() || vk_foliage_on() || __atomic_load_n(&g_settings.volumetric_fog, __ATOMIC_RELAXED) != 0;
}

int asagiri_effects_prepare_submission(NvnAsagiriBuffer* buffers, uint32_t count, AsagiriEffectFrameState* out_state) {
    if (!buffers || !count || !out_state) return 0;
    *out_state = (AsagiriEffectFrameState){0};
    const uint32_t vfog_on = __atomic_load_n(&g_settings.volumetric_fog, __ATOMIC_RELAXED) != 0;
    if (!vfog_on && !vk_ao_on() && !vk_foliage_on()) return 1;
    AsagiriEffectScan sc;
    memset(&sc, 0, sizeof sc);
    pm_lock(&g_asagiri_effect_lock);
    sc.learned_color = g_asagiri_effect_ctx.scene_color_gva;
    sc.learned_depth = g_asagiri_effect_ctx.scene_depth_gva;
    pm_unlock(&g_asagiri_effect_lock);
    ao_hook_reset(&sc.hook);
    AsagiriEffectEmit emit;
    memset(&emit, 0, sizeof emit);
    AsagiriEffectFrameState state = {0};
    state.vfog_on = vfog_on;
    out_state->vfog_on = state.vfog_on; /* keep the setting visible on every exit path, so the mute skip reason is truthful */
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* base = buffers[i].data;
        const size_t used = buffers[i].used;
        if (!base) continue;
        size_t offset = 0;
        while (offset + sizeof(NvnAsagiriEntryHeader) <= used) {
            NvnAsagiriEntryHeader h;
            memcpy(&h, base + offset, sizeof h);
            if (h.bytes > used - offset - sizeof h) break;
            const uint8_t* raw = base + offset + sizeof h;
            if (h.raw_bytes > h.bytes || h.native_bytes > h.bytes - h.raw_bytes) break;
            const uint8_t* native = raw + h.raw_bytes;
            if (h.code == NVN_OP_SET_RENDER_TARGETS && h.raw_bytes >= sizeof(NvnOpRenderTargets)) {
                memcpy(&sc.targets, raw, sizeof(NvnOpRenderTargets));
                sc.have_targets = 1;
            } else if (h.code == NVN_OP_SET_VIEWPORT && h.raw_bytes >= sizeof(NvnOpViewport)) {
                NvnOpViewport op;
                memcpy(&op, raw, sizeof op);
                if (op.index < NVN_VIEWPORTS_MAX) {
                    sc.viewport[op.index] = op;
                    sc.viewport_valid[op.index] = 1;
                }
            } else if (h.code == NVN_OP_SET_DEPTH_RANGE && h.raw_bytes >= sizeof(NvnOpDepthRange)) {
                NvnOpDepthRange op;
                memcpy(&op, raw, sizeof op);
                if (op.index < NVN_VIEWPORTS_MAX) {
                    sc.depth_range[op.index] = op;
                    sc.depth_range_valid[op.index] = 1;
                }
            } else if (h.code == NVN_OP_BIND_TEXTURE && h.raw_bytes >= sizeof(NvnOpBindTexture)) {
                NvnOpBindTexture op;
                memcpy(&op, raw, sizeof op);
                if (op.stage == ASAGIRI_EFFECT_BIND_STAGE_FRAGMENT && op.slot < NVN_BIND_SLOT_MAX) {
                    sc.tex[op.slot] = (AsagiriEffectScannedBind){0};
                    if (h.native_bytes >= sizeof(NvnNativeBindTexture)) {
                        memcpy(&sc.tex[op.slot].native, native, sizeof(NvnNativeBindTexture));
                        sc.tex[op.slot].has_native = 1;
                    }
                }
            } else if (h.code == NVN_OP_BIND_BUFFER && h.raw_bytes >= sizeof(NvnOpBindBuffer)) {
                NvnOpBindBuffer op;
                memcpy(&op, raw, sizeof op);
                if (op.kind == NVN_BIND_UNIFORM && op.slot < NVN_UNIFORM_SLOT_MAX) {
                    const AsagiriEffectScannedUniform u = {.address = op.addr, .size = op.size, .valid = 1};
                    if (op.stage == ASAGIRI_EFFECT_BIND_STAGE_FRAGMENT) sc.uniform[op.slot] = u;
                    else if (op.stage == ASAGIRI_EFFECT_BIND_STAGE_VERTEX) sc.vuniform[op.slot] = u;
                }
            } else if (h.code == NVN_OP_BIND_PROGRAM && h.raw_bytes >= sizeof(NvnOpBindProgram)) {
                NvnOpBindProgram op;
                memcpy(&op, raw, sizeof op);
                if (op.stage_mask & (1u << NVN_PROGRAM_STAGE_FRAGMENT)) {
                    uint64_t cb_addr = 0;
                    sc.fs_hash =
                        op.program ? asagiri_effect_program_hash(op.program, NVN_PROGRAM_STAGE_FRAGMENT, &cb_addr) : 0;
                    if (cb_addr) {
                        sc.fs_cb = cb_addr;
                        sc.fs_cb_valid = 1;
                    }
                }
            } else if (h.code == NVN_OP_DRAW && h.raw_bytes >= sizeof(NvnOpDraw) && sc.have_targets) {
                sc.saw_draw = 1;
                asagiri_effect_eval_draw(&sc, i, offset, &emit, &state);
            }
            offset += sizeof h + h.bytes;
        }
    }
    if (sc.learned_changed) {
        pm_lock(&g_asagiri_effect_lock);
        g_asagiri_effect_ctx.scene_color_gva = sc.learned_color;
        g_asagiri_effect_ctx.scene_depth_gva = sc.learned_depth;
        pm_unlock(&g_asagiri_effect_lock);
    }
    if (sc.saw_draw && (sc.learned_depth == 0 || sc.learned_color == 0)) {
        if (asagiri_effect_log_once(ASAGIRI_EFFECT_LOG_NO_COMPOSITE))
            WARN("asagiri: no composite draw has been seen; no effect targets or markers are emitted\n");
    }
    if (!emit.have_lit || !emit.have_post) return 1;
    NvnAsagiriBuffer lit_block = {0};
    NvnAsagiriBuffer post_block = {0};
    int ok = 1;
    if (emit.emit_scene_color)
        ok = ok && nvn_asagiri_emit_bind_target_name(&lit_block, emit.scene_color_addr, emit.scene_color_gen,
                                                     NVN_ASAGIRI_TARGET_SCENE_COLOR);
    if (ok && emit.emit_scene_depth)
        ok = nvn_asagiri_emit_bind_target_name(&lit_block, emit.scene_depth_addr, emit.scene_depth_gen,
                                               NVN_ASAGIRI_TARGET_SCENE_DEPTH);
    if (ok && emit.emit_gbuffer_normal)
        ok = nvn_asagiri_emit_bind_target_name(&lit_block, emit.gbuffer_normal_addr, emit.gbuffer_normal_gen,
                                               NVN_ASAGIRI_TARGET_GBUFFER_NORMAL);
    if (ok && emit.emit_gbuffer_albedo)
        ok = nvn_asagiri_emit_bind_target_name(&lit_block, emit.gbuffer_albedo_addr, emit.gbuffer_albedo_gen,
                                               ASAGIRI_EFFECT_TARGET_GBUFFER_ALBEDO);
    if (ok && emit.emit_shadow_mask)
        ok = nvn_asagiri_emit_bind_target_name(&lit_block, emit.shadow_mask_addr, emit.shadow_mask_gen,
                                               ASAGIRI_EFFECT_TARGET_SHADOW_MASK);
    if (ok && emit.pre_lit)
        ok = nvn_asagiri_emit_effect_point(&lit_block, NVN_ASAGIRI_EFFECT_POINT_PRE_LIT_AO);
    if (ok && emit.post_ao) ok = nvn_asagiri_emit_effect_point(&post_block, NVN_ASAGIRI_EFFECT_POINT_POST_LIT_AO);
    if (ok && emit.post_foliage)
        ok = nvn_asagiri_emit_effect_point(&post_block, ASAGIRI_EFFECT_POINT_POST_LIT_FOLIAGE);
    if (ok && emit.post_vfog) {
        if (state.vfog_map[0].valid)
            ok = nvn_asagiri_emit_bind_target_name(&post_block, state.vfog_map[0].object,
                                                   state.vfog_map[0].generation, ASAGIRI_EFFECT_TARGET_SHADOW_CASCADE_0);
        if (ok && state.vfog_map[1].valid)
            ok = nvn_asagiri_emit_bind_target_name(&post_block, state.vfog_map[1].object,
                                                   state.vfog_map[1].generation, ASAGIRI_EFFECT_TARGET_SHADOW_CASCADE_1);
        if (ok) ok = nvn_asagiri_emit_effect_point(&post_block, ASAGIRI_EFFECT_POINT_POST_LIT_VFOG);
    }
    if (!ok) {
        nvn_asagiri_buffer_free(&lit_block);
        nvn_asagiri_buffer_free(&post_block);
        WARN_LIMIT(1, "asagiri: effect splice skipped: a synthetic op could not be emitted\n");
        return 0;
    }
    if (emit.lit_buffer >= count || (emit.have_post && emit.post_buffer >= count)) {
        nvn_asagiri_buffer_free(&lit_block);
        nvn_asagiri_buffer_free(&post_block);
        return 0;
    }
    const size_t lit_bytes = lit_block.used;
    const size_t post_bytes = emit.have_post ? post_block.used : 0u;
    int reserved = 1;
    if (emit.have_post && emit.post_buffer == emit.lit_buffer) {
        reserved = asagiri_effect_reserve(&buffers[emit.lit_buffer], lit_bytes + post_bytes);
    } else {
        reserved = asagiri_effect_reserve(&buffers[emit.lit_buffer], lit_bytes);
        if (reserved && emit.have_post) reserved = asagiri_effect_reserve(&buffers[emit.post_buffer], post_bytes);
    }
    if (!reserved) {
        nvn_asagiri_buffer_free(&lit_block);
        nvn_asagiri_buffer_free(&post_block);
        WARN_LIMIT(1, "asagiri: effect splice skipped: out of memory for the command list\n");
        return 0;
    }
    if (emit.have_post && emit.post_buffer == emit.lit_buffer) {
        int inserted = 1;
        if (emit.post_offset > emit.lit_offset) {
            inserted = asagiri_insert_at(&buffers[emit.post_buffer], emit.post_offset, &post_block) &&
                       asagiri_insert_at(&buffers[emit.lit_buffer], emit.lit_offset, &lit_block);
        } else {
            inserted = asagiri_insert_at(&buffers[emit.lit_buffer], emit.lit_offset, &lit_block) &&
                       asagiri_insert_at(&buffers[emit.post_buffer], emit.post_offset, &post_block);
        }
        if (!inserted) {
            nvn_asagiri_buffer_free(&lit_block);
            nvn_asagiri_buffer_free(&post_block);
            return 0;
        }
    } else {
        if (!asagiri_insert_at(&buffers[emit.lit_buffer], emit.lit_offset, &lit_block) ||
            (emit.have_post && !asagiri_insert_at(&buffers[emit.post_buffer], emit.post_offset, &post_block))) {
            nvn_asagiri_buffer_free(&lit_block);
            nvn_asagiri_buffer_free(&post_block);
            WARN_LIMIT(1, "asagiri: effect splice skipped: the command list insert failed\n");
            return 0;
        }
    }
    nvn_asagiri_buffer_free(&lit_block);
    nvn_asagiri_buffer_free(&post_block);
    state.valid = 1;
    *out_state = state;
    return 1;
}

int asagiri_effects_build_vfog_mute(const AsagiriEffectFrameState* state, uint8_t** out_bytes, uint32_t* out_size) {
    if (!out_bytes || !out_size) return 0;
    *out_bytes = NULL;
    *out_size = 0;
    const char* why = NULL;
    uint32_t size = 0;
    if (!state)
        why = "no effect state";
    else if (!state->vfog_on)
        why = "volumetric fog is off";
    else if (!state->vfog_lit.valid)
        why = "no captured lit draw state";
    else if (!state->vfog_lit.bank3_valid)
        why = "no captured bank 3";
    else if (!state->vfog_lit.bank3_addr)
        why = "bank 3 address is 0";
    else if (!vfog_bank3_mute_ok(state->vfog_lit.bank3_size))
        why = "bank 3 is shorter than the mute needs";
    else if (state->vfog_lit.bank3_size > ASAGIRI_EFFECT_VFOG_MUTE_MAX)
        why = "bank 3 is larger than the mute cap";
    else
        size = state->vfog_lit.bank3_size;
    uint8_t* bytes = NULL;
    if (!why) {
        bytes = calloc(1u, size);
        if (!bytes) why = "out of memory for the bank 3 copy";
    }
    if (!why) {
        gmem_read(state->vfog_lit.bank3_addr, bytes, size);
        if (!vfog_mute_alpha(bytes, size)) why = "the mute of bank 3 failed";
    }
    if (why) {
        free(bytes);
        WARN_LIMIT(1, "asagiri: vfog mute skipped: %s\n", why);
        return 0;
    }
    *out_bytes = bytes;
    *out_size = size;
    return 1;
}

int asagiri_effects_grade_wanted(void) { return !vk_grade_is_neutral(); }

/* One wire slice of the read-only grade scan: the last fragment bind and its uniform slot 0, then the composite check
   at a draw. A malformed entry stops the slice without a change to any captured grade entry. */
void asagiri_effects_scan_grade_slice(AsagiriEffectGradeScan* scan, const uint8_t* data, size_t length,
                                      AsagiriEffectFrameState* out_state) {
    if (!scan || !out_state || !data || scan->stopped) return;
    size_t offset = 0;
    while (offset + sizeof(NvnAsagiriEntryHeader) <= length && !scan->stopped) {
        NvnAsagiriEntryHeader h;
        memcpy(&h, data + offset, sizeof h);
        if (h.bytes > length - offset - sizeof h) break;
        const uint8_t* raw = data + offset + sizeof h;
        if (h.raw_bytes > h.bytes || h.native_bytes > h.bytes - h.raw_bytes) break;
        if (h.code == NVN_OP_BIND_PROGRAM && h.raw_bytes >= sizeof(NvnOpBindProgram)) {
            NvnOpBindProgram op;
            memcpy(&op, raw, sizeof op);
            if (op.stage_mask & (1u << NVN_PROGRAM_STAGE_FRAGMENT)) scan->fs_program = op.program;
        } else if (h.code == NVN_OP_BIND_BUFFER && h.raw_bytes >= sizeof(NvnOpBindBuffer)) {
            NvnOpBindBuffer op;
            memcpy(&op, raw, sizeof op);
            if (op.kind == NVN_BIND_UNIFORM && op.stage == ASAGIRI_EFFECT_BIND_STAGE_FRAGMENT && op.slot == 0u) {
                scan->bank3_addr = op.addr;
                scan->bank3_size = op.size;
                scan->bank3_valid = 1;
            }
        } else if (h.code == NVN_OP_DRAW && h.raw_bytes >= sizeof(NvnOpDraw)) {
            if (scan->fs_program && scan->bank3_valid && scan->bank3_addr) {
                if (scan->fs_program != scan->checked_program) {
                    const uint64_t hash =
                        asagiri_effect_program_hash(scan->fs_program, NVN_PROGRAM_STAGE_FRAGMENT, NULL);
                    scan->checked_program = scan->fs_program;
                    scan->is_composite = temporal_readers_program(hash) == 2;
                }
                if (scan->is_composite) {
                    if (!out_state->grade_valid) {
                        out_state->grade_program = scan->fs_program;
                        out_state->grade_bank3_addr = scan->bank3_addr;
                        out_state->grade_bank3_size = scan->bank3_size;
                        out_state->grade_valid = 1u;
                    } else if (out_state->grade_program != scan->fs_program) {
                        if (asagiri_effect_log_once(ASAGIRI_EFFECT_LOG_MULTI_COMPOSITE))
                            WARN("asagiri: colour grade keeps the first of two composite programs in one submission\n");
                        scan->stopped = 1;
                    }
                }
            }
        }
        offset += sizeof h + h.bytes;
    }
}

int asagiri_effects_build_grade_copy(const AsagiriEffectFrameState* state, uint8_t** out_bytes, uint32_t* out_size) {
    if (!out_bytes || !out_size) return 0;
    *out_bytes = NULL;
    *out_size = 0;
    if (!state || !state->grade_valid || !state->grade_program) return 0;
    return vk_grade_build_host_copy(state->grade_bank3_addr, state->grade_bank3_size, out_bytes, out_size);
}

static const AsagiriEffectTargetDesc* asagiri_effect_find_target(const AsagiriEffectTargetDesc* targets,
                                                                 uint32_t target_count, const char* name) {
    if (!targets || !name) return NULL;
    for (uint32_t i = 0; i < target_count; i++) {
        if (targets[i].name && strcmp(targets[i].name, name) == 0) return &targets[i];
    }
    return NULL;
}

/* 1 when a present target has a nonzero image and extent; logs once for a zero image or zero extent. */
static int asagiri_effect_target_ready(const AsagiriEffectTargetDesc* target, uint32_t log_bit, const char* name) {
    if (!target) {
        if (asagiri_effect_log_once_locked(log_bit)) WARN("asagiri: effect target %s is missing\n", name);
        return 0;
    }
    if (!target->image) {
        if (asagiri_effect_log_once_locked(log_bit))
            WARN("asagiri: effect target %s has no image yet; no commands are recorded\n", name);
        return 0;
    }
    if (!target->width || !target->height) {
        if (asagiri_effect_log_once_locked(log_bit))
            WARN("asagiri: effect target %s has no extent; no commands are recorded\n", name);
        return 0;
    }
    return 1;
}

static AsagiriEffectTarget asagiri_effect_make_target(const AsagiriEffectTargetDesc* desc, VkFormat format) {
    return (AsagiriEffectTarget){.valid = desc ? 1u : 0u,
                                 .image = desc ? (VkImage)(uintptr_t)desc->image : VK_NULL_HANDLE,
                                 .layout = desc ? (VkImageLayout)desc->layout : VK_IMAGE_LAYOUT_UNDEFINED,
                                 .format = format,
                                 .width = desc ? desc->width : 0u,
                                 .height = desc ? desc->height : 0u};
}

/* The oldest unrecorded submission slot, or -1 when none waits. Caller holds g_asagiri_effect_lock. */
static int asagiri_effect_pick_slot_locked(const AsagiriEffectCtx* ctx) {
    int best = -1;
    for (uint32_t i = 0; i < ASAGIRI_EFFECT_RING_SLOTS; i++) {
        const AsagiriEffectSlot* slot = &ctx->slots[i];
        if (!slot->used || slot->recorded) continue;
        if (best < 0 || slot->sync_token < ctx->slots[best].sync_token) best = (int)i;
    }
    return best;
}

/* Records one foliage effect point with the captured state of the oldest unrecorded slot. */
static void asagiri_effect_foliage_point(VkCommandBuffer cb, const AsagiriEffectTargetDesc* targets,
                                         uint32_t target_count) {
    if (!vk_foliage_on()) return;
    const AsagiriEffectTargetDesc* d_color =
        asagiri_effect_find_target(targets, target_count, NVN_ASAGIRI_TARGET_SCENE_COLOR);
    const AsagiriEffectTargetDesc* d_depth =
        asagiri_effect_find_target(targets, target_count, NVN_ASAGIRI_TARGET_SCENE_DEPTH);
    const AsagiriEffectTargetDesc* d_normal =
        asagiri_effect_find_target(targets, target_count, NVN_ASAGIRI_TARGET_GBUFFER_NORMAL);
    const AsagiriEffectTargetDesc* d_albedo =
        asagiri_effect_find_target(targets, target_count, ASAGIRI_EFFECT_TARGET_GBUFFER_ALBEDO);
    const AsagiriEffectTargetDesc* d_shadow =
        asagiri_effect_find_target(targets, target_count, ASAGIRI_EFFECT_TARGET_SHADOW_MASK);
    pm_lock(&g_asagiri_effect_lock);
    AsagiriEffectCtx* ctx = &g_asagiri_effect_ctx;
    if (!asagiri_effect_target_ready(d_color, ASAGIRI_EFFECT_LOG_ZERO_SCENE_COLOR,
                                     NVN_ASAGIRI_TARGET_SCENE_COLOR) ||
        !asagiri_effect_target_ready(d_depth, ASAGIRI_EFFECT_LOG_ZERO_SCENE_DEPTH,
                                     NVN_ASAGIRI_TARGET_SCENE_DEPTH) ||
        !asagiri_effect_target_ready(d_normal, ASAGIRI_EFFECT_LOG_ZERO_GBUFFER_NORMAL,
                                     NVN_ASAGIRI_TARGET_GBUFFER_NORMAL) ||
        !asagiri_effect_target_ready(d_albedo, ASAGIRI_EFFECT_LOG_ZERO_GBUFFER_ALBEDO,
                                     ASAGIRI_EFFECT_TARGET_GBUFFER_ALBEDO) ||
        !asagiri_effect_target_ready(d_shadow, ASAGIRI_EFFECT_LOG_ZERO_SHADOW_MASK,
                                     ASAGIRI_EFFECT_TARGET_SHADOW_MASK)) {
        pm_unlock(&g_asagiri_effect_lock);
        return;
    }
    const int best = asagiri_effect_pick_slot_locked(ctx);
    if (best < 0) {
        const int log = asagiri_effect_log_once_locked(ASAGIRI_EFFECT_LOG_DISPATCH_NO_STATE);
        pm_unlock(&g_asagiri_effect_lock);
        if (log)
            WARN("asagiri: effect point %s has no captured frame state; no commands are recorded\n",
                 ASAGIRI_EFFECT_POINT_POST_LIT_FOLIAGE);
        return;
    }
    ctx->active_slot = (uint32_t)best;
    ctx->active_slot_valid = 1;
    const AsagiriEffectFrameState* st = &ctx->slots[best].state;
    AsagiriEffectTargets eff = {0};
    eff.scene_color = asagiri_effect_make_target(d_color, st->scene_color_format);
    eff.scene_depth = asagiri_effect_make_target(d_depth, st->scene_depth_format);
    eff.gbuffer_normal = asagiri_effect_make_target(d_normal, st->has_gbuffer_normal ? st->gbuffer_normal_format
                                                                                       : VK_FORMAT_UNDEFINED);
    eff.gbuffer_albedo = asagiri_effect_make_target(
        d_albedo, st->foliage_lit.valid ? st->foliage_lit.albedo_format : VK_FORMAT_UNDEFINED);
    eff.shadow_mask =
        asagiri_effect_make_target(d_shadow, st->foliage_lit.valid ? st->foliage_lit.shadow_format : VK_FORMAT_UNDEFINED);
    (void)vk_foliage_record_direct(cb, &eff, st);
    ctx->active_slot_valid = 0;
    pm_unlock(&g_asagiri_effect_lock);
}

/* Records one vfog effect point with the captured state of the oldest unrecorded slot. */
static void asagiri_effect_vfog_point(VkCommandBuffer cb, const AsagiriEffectTargetDesc* targets,
                                      uint32_t target_count) {
    const AsagiriEffectTargetDesc* d_color =
        asagiri_effect_find_target(targets, target_count, NVN_ASAGIRI_TARGET_SCENE_COLOR);
    const AsagiriEffectTargetDesc* d_depth =
        asagiri_effect_find_target(targets, target_count, NVN_ASAGIRI_TARGET_SCENE_DEPTH);
    const AsagiriEffectTargetDesc* d_cascade0 =
        asagiri_effect_find_target(targets, target_count, ASAGIRI_EFFECT_TARGET_SHADOW_CASCADE_0);
    const AsagiriEffectTargetDesc* d_cascade1 =
        asagiri_effect_find_target(targets, target_count, ASAGIRI_EFFECT_TARGET_SHADOW_CASCADE_1);
    pm_lock(&g_asagiri_effect_lock);
    AsagiriEffectCtx* ctx = &g_asagiri_effect_ctx;
    const int best = asagiri_effect_pick_slot_locked(ctx);
    if (best >= 0 && !ctx->slots[best].state.vfog_on) {
        pm_unlock(&g_asagiri_effect_lock);
        return;
    }
    if (!asagiri_effect_target_ready(d_color, ASAGIRI_EFFECT_LOG_ZERO_SCENE_COLOR,
                                     NVN_ASAGIRI_TARGET_SCENE_COLOR) ||
        !asagiri_effect_target_ready(d_depth, ASAGIRI_EFFECT_LOG_ZERO_SCENE_DEPTH,
                                     NVN_ASAGIRI_TARGET_SCENE_DEPTH)) {
        pm_unlock(&g_asagiri_effect_lock);
        return;
    }
    const int c0_ok = d_cascade0 && asagiri_effect_target_ready(d_cascade0, ASAGIRI_EFFECT_LOG_ZERO_SHADOW_CASCADE_0,
                                                                 ASAGIRI_EFFECT_TARGET_SHADOW_CASCADE_0);
    const int c1_ok = d_cascade1 && asagiri_effect_target_ready(d_cascade1, ASAGIRI_EFFECT_LOG_ZERO_SHADOW_CASCADE_1,
                                                                 ASAGIRI_EFFECT_TARGET_SHADOW_CASCADE_1);
    if (d_color->image == d_depth->image ||
        (c0_ok && (d_color->image == d_cascade0->image || d_depth->image == d_cascade0->image)) ||
        (c1_ok && (d_color->image == d_cascade1->image || d_depth->image == d_cascade1->image)) ||
        (c0_ok && c1_ok && d_cascade0->image == d_cascade1->image)) {
        const int log = asagiri_effect_log_once_locked(ASAGIRI_EFFECT_LOG_VFOG_ALIAS);
        pm_unlock(&g_asagiri_effect_lock);
        if (log)
            WARN("asagiri: effect point %s: two targets share one image; no commands are recorded\n",
                 ASAGIRI_EFFECT_POINT_POST_LIT_VFOG);
        return;
    }
    if (best < 0) {
        const int log = asagiri_effect_log_once_locked(ASAGIRI_EFFECT_LOG_DISPATCH_NO_STATE);
        pm_unlock(&g_asagiri_effect_lock);
        if (log)
            WARN("asagiri: effect point %s has no captured frame state; no commands are recorded\n",
                 ASAGIRI_EFFECT_POINT_POST_LIT_VFOG);
        return;
    }
    ctx->active_slot = (uint32_t)best;
    ctx->active_slot_valid = 1;
    const AsagiriEffectFrameState* st = &ctx->slots[best].state;
    AsagiriEffectTargets eff = {0};
    eff.scene_color = asagiri_effect_make_target(d_color, st->scene_color_format);
    eff.scene_depth = asagiri_effect_make_target(d_depth, st->scene_depth_format);
    eff.shadow_cascade[0] = asagiri_effect_make_target(
        c0_ok ? d_cascade0 : NULL, c0_ok && st->vfog_map[0].valid ? st->vfog_map[0].format : VK_FORMAT_UNDEFINED);
    eff.shadow_cascade[1] = asagiri_effect_make_target(
        c1_ok ? d_cascade1 : NULL, c1_ok && st->vfog_map[1].valid ? st->vfog_map[1].format : VK_FORMAT_UNDEFINED);
    (void)vk_vfog_record_direct(cb, &eff, st);
    ctx->active_slot_valid = 0;
    pm_unlock(&g_asagiri_effect_lock);
}

void asagiri_effects_on_effect_point(const char* point_name, VkCommandBuffer cb,
                                     const AsagiriEffectTargetDesc* targets, uint32_t target_count) {
    if (!point_name || !cb) return;
    if (strcmp(point_name, ASAGIRI_EFFECT_POINT_POST_LIT_FOLIAGE) == 0) {
        asagiri_effect_foliage_point(cb, targets, target_count);
        return;
    }
    if (strcmp(point_name, ASAGIRI_EFFECT_POINT_POST_LIT_VFOG) == 0) {
        asagiri_effect_vfog_point(cb, targets, target_count);
        return;
    }
    int mode = AO_RUN_APPLY;
    if (strcmp(point_name, NVN_ASAGIRI_EFFECT_POINT_PRE_LIT_AO) == 0) {
        mode = AO_RUN_PRELIT;
    } else if (strcmp(point_name, NVN_ASAGIRI_EFFECT_POINT_POST_LIT_AO) == 0) {
        mode = AO_RUN_APPLY;
    } else {
        return;
    }
    if (!vk_ao_on()) return;
    if (mode == AO_RUN_PRELIT && !asagiri_effects_prelit_gate()) return;
    const AsagiriEffectTargetDesc* d_color =
        asagiri_effect_find_target(targets, target_count, NVN_ASAGIRI_TARGET_SCENE_COLOR);
    const AsagiriEffectTargetDesc* d_depth =
        asagiri_effect_find_target(targets, target_count, NVN_ASAGIRI_TARGET_SCENE_DEPTH);
    const AsagiriEffectTargetDesc* d_normal =
        asagiri_effect_find_target(targets, target_count, NVN_ASAGIRI_TARGET_GBUFFER_NORMAL);
    pm_lock(&g_asagiri_effect_lock);
    AsagiriEffectCtx* ctx = &g_asagiri_effect_ctx;
    if (!asagiri_effect_target_ready(d_color, ASAGIRI_EFFECT_LOG_ZERO_SCENE_COLOR,
                                     NVN_ASAGIRI_TARGET_SCENE_COLOR) ||
        !asagiri_effect_target_ready(d_depth, ASAGIRI_EFFECT_LOG_ZERO_SCENE_DEPTH,
                                     NVN_ASAGIRI_TARGET_SCENE_DEPTH)) {
        pm_unlock(&g_asagiri_effect_lock);
        return;
    }
    if (d_normal && !asagiri_effect_target_ready(d_normal, ASAGIRI_EFFECT_LOG_ZERO_GBUFFER_NORMAL,
                                                 NVN_ASAGIRI_TARGET_GBUFFER_NORMAL)) {
        pm_unlock(&g_asagiri_effect_lock);
        return;
    }
    int best = -1;
    for (uint32_t i = 0; i < ASAGIRI_EFFECT_RING_SLOTS; i++) {
        const AsagiriEffectSlot* slot = &ctx->slots[i];
        if (!slot->used || slot->recorded) continue;
        if (best < 0 || slot->sync_token < ctx->slots[best].sync_token) best = (int)i;
    }
    if (best < 0) {
        const int log = asagiri_effect_log_once_locked(ASAGIRI_EFFECT_LOG_DISPATCH_NO_STATE);
        pm_unlock(&g_asagiri_effect_lock);
        if (log) WARN("asagiri: effect point %s has no captured frame state; no commands are recorded\n", point_name);
        return;
    }
    ctx->active_slot = (uint32_t)best;
    ctx->active_slot_valid = 1;
    const AsagiriEffectFrameState* st = &ctx->slots[best].state;
    AsagiriEffectTargets eff = {0};
    eff.scene_color = asagiri_effect_make_target(d_color, st->scene_color_format);
    eff.scene_depth = asagiri_effect_make_target(d_depth, st->scene_depth_format);
    eff.gbuffer_normal = asagiri_effect_make_target(d_normal, st->has_gbuffer_normal ? st->gbuffer_normal_format
                                                                                       : VK_FORMAT_UNDEFINED);
    (void)vk_ao_record_direct(cb, &eff, st, mode);
    ctx->active_slot_valid = 0;
    pm_unlock(&g_asagiri_effect_lock);
}

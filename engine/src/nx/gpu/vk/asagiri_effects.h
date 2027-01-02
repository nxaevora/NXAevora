/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Asagiri effect-point context of Asagiri Unit 6 b1 and b2: the submission scanner that splices the scene target
   binds and the effect-point markers, the submission-time guest state ring, and the direct-CB dispatch into ao.c and
   foliage.c. The context owns only its pools, uniform buffers and views, guarded by the leaf lock
   g_asagiri_effect_lock. */
#ifndef SNX_VK_ASAGIRI_EFFECTS_H
#define SNX_VK_ASAGIRI_EFFECTS_H
#include "common/filesystem/host.h"
#include "nx/gpu/nvn/nvn_cmdlist.h"
#include "nx/gpu/vk/vk.h"

#define ASAGIRI_EFFECT_RING_SLOTS 8u
#define ASAGIRI_EFFECT_SLOT_VIEW_MAX 16u
#define ASAGIRI_EFFECT_UBO_BYTES 65536u
#define ASAGIRI_EFFECT_VFOG_MUTE_MAX 65536u
#define ASAGIRI_EFFECT_BIND_STAGE_FRAGMENT 1u
#define ASAGIRI_EFFECT_CALLBACK_TARGET_MAX 32u
#define ASAGIRI_EFFECT_CASCADE_MAX 2u
#define ASAGIRI_EFFECT_HASH_CACHE 64u

/* The Asagiri target and effect point names of Unit 6 b2: local constants until the lib header has them. */
#define ASAGIRI_EFFECT_TARGET_GBUFFER_ALBEDO "gbuffer_albedo"
#define ASAGIRI_EFFECT_TARGET_SHADOW_MASK "shadow_mask"
#define ASAGIRI_EFFECT_TARGET_SHADOW_CASCADE_0 "shadow_cascade_0"
#define ASAGIRI_EFFECT_TARGET_SHADOW_CASCADE_1 "shadow_cascade_1"
#define ASAGIRI_EFFECT_POINT_POST_LIT_FOLIAGE "post_lit_foliage"
#define ASAGIRI_EFFECT_POINT_POST_LIT_VFOG "post_lit_vfog"

/* The lit draw's fog constants and G-buffer normal as captured at submission time, and the camera numbers the AO
   direct pass needs. */
typedef struct {
    float c[4];
    float e64[4];
    float e19[4];
    float m[4][4];
    float b1;
    int valid;
} AsagiriEffectFog;

typedef struct {
    float view[9];
    float scale;
    int valid;
} AsagiriEffectNormal;

/* The lit draw's foliage inputs and the formats of its albedo and shadow-mask binds. */
typedef struct {
    float sun[3];
    float colour[3];
    float intensity;
    float normal_scale;
    float world[16];
    float camera[3];
    float viewport[4];
    VkFormat albedo_format;
    VkFormat normal_format;
    VkFormat shadow_format;
    uint32_t albedo_width, albedo_height;
    uint32_t normal_width, normal_height;
    uint32_t shadow_width, shadow_height;
    uint8_t valid;
} AsagiriEffectFoliageLit;

/* The lit draw's volumetric fog inputs and the sun shadow map of one cascade draw. */
typedef struct {
    float c[4];
    float e64[4];
    float e121[4];
    float sun_dir[3];
    float sun_colour[3];
    float sun_intensity;
    float e19[4];
    float m[16];
    float floor_value;
    float viewport[4];
    float cascade_m[ASAGIRI_EFFECT_CASCADE_MAX][16];
    float cascade_reach;
    int cascade_count;
    float cascade_split[3];
    uint64_t hash;
    uint8_t cascade_ok;
    uint8_t valid;
    uint64_t bank3_addr;
    uint32_t bank3_size;
    uint8_t bank3_valid;
} AsagiriEffectVfogLit;

/* The sky draw's disc direction from its vertex bank 3. */
typedef struct {
    float sun_dir[3];
    uint8_t valid;
} AsagiriEffectVfogSky;

typedef struct {
    uint64_t object;
    uint32_t generation;
    VkFormat format;
    uint32_t width, height;
    float viewport[4];
    float depth_translate;
    float depth_scale;
    uint64_t hash;
    uint8_t valid;
} AsagiriEffectVfogMap;

typedef struct {
    AsagiriEffectFog fog;
    AsagiriEffectNormal normal;
    AsagiriEffectFoliageLit foliage_lit;
    AsagiriEffectVfogLit vfog_lit;
    AsagiriEffectVfogSky vfog_sky;
    AsagiriEffectVfogMap vfog_map[ASAGIRI_EFFECT_CASCADE_MAX];
    float projection[16];
    float viewport[4];
    float depth_translate;
    float depth_scale;
    VkFormat scene_color_format;
    VkFormat scene_depth_format;
    VkFormat gbuffer_normal_format;
    uint32_t scene_width, scene_height;
    uint32_t depth_width, depth_height;
    uint32_t normal_width, normal_height;
    uint8_t has_projection;
    uint8_t has_viewport;
    uint8_t has_depth_range;
    uint8_t has_gbuffer_normal;
    uint8_t pre_lit;
    uint8_t post_lit;
    uint8_t vfog_on; /* g_settings.volumetric_fog loaded once per submission */
    uint8_t bls_foliage_folded; /* 1 when the lit draw has the folded BLS foliage light; 0 today */
    uint8_t valid;
    uint64_t grade_program;
    uint64_t grade_bank3_addr;
    uint32_t grade_bank3_size;
    uint8_t grade_valid;
} AsagiriEffectFrameState;

/* The read-only colour grade scan state of one submission: the bound fragment program and its fragment uniform slot
   0, the composite check cached for that program, and the stop flag of a second distinct composite program. */
typedef struct {
    uint64_t fs_program;
    uint64_t checked_program;
    uint8_t is_composite;
    uint64_t bank3_addr;
    uint32_t bank3_size;
    uint8_t bank3_valid;
    uint8_t stopped;
} AsagiriEffectGradeScan;

/* One target of the Asagiri effect_point callback, copied from the v4 asagiri_target. */
typedef struct {
    const char* name;
    uint64_t image;
    uint64_t semaphore;
    uint32_t layout;
    uint32_t width;
    uint32_t height;
} AsagiriEffectTargetDesc;

/* One resolved named target with the format derived from the captured NVN target. */
typedef struct {
    uint8_t valid;
    VkImage image;
    VkImageLayout layout;
    VkFormat format;
    uint32_t width;
    uint32_t height;
} AsagiriEffectTarget;

typedef struct {
    AsagiriEffectTarget scene_color;
    AsagiriEffectTarget scene_depth;
    AsagiriEffectTarget gbuffer_normal;
    AsagiriEffectTarget gbuffer_albedo;
    AsagiriEffectTarget shadow_mask;
    AsagiriEffectTarget shadow_cascade[ASAGIRI_EFFECT_CASCADE_MAX];
} AsagiriEffectTargets;

typedef struct {
    VkImage image;
    VkFormat format;
    VkImageAspectFlags aspect;
    VkImageView view;
} AsagiriEffectViewEntry;

struct AoDirectSlot;
struct FoliageDirectSlot;
struct VfogDirectSlot;

/* One cached fragment program hash, keyed by the program record that gave its code. */
typedef struct {
    uint8_t valid;
    uint32_t stage;
    uint64_t program;
    uint32_t generation;
    uint32_t revision;
    uint64_t hash;
} AsagiriEffectHashEntry;

typedef struct {
    uint8_t used;
    uint8_t recorded;
    uint64_t sync_token;
    uint64_t frame_number;
    AsagiriEffectFrameState state;
    VkDescriptorPool pool;
    VkBuffer ubo;
    VmaAllocation ubo_mem;
    uint8_t* ubo_map;
    VkDeviceSize ubo_cap;
    VkDeviceSize ubo_used;
    AsagiriEffectViewEntry views[ASAGIRI_EFFECT_SLOT_VIEW_MAX];
    uint32_t view_count;
    struct AoDirectSlot* ao_direct;
    struct FoliageDirectSlot* foliage_direct;
    struct VfogDirectSlot* vfog_direct;
} AsagiriEffectSlot;

typedef struct {
    AsagiriEffectSlot slots[ASAGIRI_EFFECT_RING_SLOTS];
    uint32_t active_slot;
    uint8_t active_slot_valid;
    uint64_t scene_color_gva;
    uint64_t scene_depth_gva;
    uint32_t log_flags;
    AsagiriEffectHashEntry hash_cache[ASAGIRI_EFFECT_HASH_CACHE];
    uint32_t hash_cache_next;
} AsagiriEffectCtx;

/* The leaf lock of AsagiriEffectCtx. Never held across an Asagiri call or another engine lock. */
extern PMutex g_asagiri_effect_lock;
/* The engine's single context; callers hold g_asagiri_effect_lock at the helper calls below. */
AsagiriEffectCtx* asagiri_effects_ctx(void);
/* Avoid copying pinned lists when none of the effects needs a marker. */
int asagiri_effects_enabled(void);
/* Scans buffers[0..count-1] and splices the scene binds and the effect-point markers before the draws that own them.
   Fills out_state for the later asagiri_effects_store_frame call. 1 when the scan finished (also when it emitted
   nothing), 0 when an allocation failed (buffers stay unchanged and one warning is logged). */
int asagiri_effects_prepare_submission(NvnAsagiriBuffer* buffers, uint32_t count, AsagiriEffectFrameState* out_state);
/* Stores the frame state of one accepted submission in the ring, keyed by sync_token and frame_number. 1 when
   stored; 0 for a NULL or invalid state or a full ring. */
int asagiri_effects_store_frame(uint64_t sync_token, uint64_t frame_number, const AsagiriEffectFrameState* state);
/* Clears vfog_on of the stored slot of sync_token. Takes only g_asagiri_effect_lock. */
void asagiri_effects_clear_vfog_on(uint64_t sync_token);
/* Builds a host copy of the lit draw's bank 3 with its alpha zeroed for the v5 submission override. 1 with a
   calloc'd *out_bytes of *out_size bytes; 0 with both set to NULL/0 and one warning on a refusal or allocation
   failure. Reads guest memory only; takes no lock and calls no library function. */
int asagiri_effects_build_vfog_mute(const AsagiriEffectFrameState* state, uint8_t** out_bytes, uint32_t* out_size);
/* 1 when the colour grade settings are not neutral; takes no lock. */
int asagiri_effects_grade_wanted(void);
/* Scans one wire slice read-only for the composite draw's grade bank 3 and sets the grade entry of out_state. No
   lock is held across the call; scan stops at a malformed entry or after a second distinct composite program. */
void asagiri_effects_scan_grade_slice(AsagiriEffectGradeScan* scan, const uint8_t* data, size_t length,
                                      AsagiriEffectFrameState* out_state);
/* Builds the grade host copy of a captured composite bank 3. 1 with a calloc'd *out_bytes of *out_size bytes; 0
   with both NULL/0 when the state has no grade capture or the copy is refused. Takes no lock. */
int asagiri_effects_build_grade_copy(const AsagiriEffectFrameState* state, uint8_t** out_bytes, uint32_t* out_size);
/* Marks the submission slot of sync_token recorded, when its command buffers are ready for submission. */
void asagiri_effects_mark_recorded(uint64_t sync_token);
/* Retires the submission slot of sync_token: destroys its direct AO, foliage and vfog state and views, resets its
   descriptor pool and uniform ring. */
void asagiri_effects_retire_submission(uint64_t sync_token);
/* Dispatches one Asagiri effect point to the direct-CB adapters. Unknown point names are ignored. */
void asagiri_effects_on_effect_point(const char* point_name, VkCommandBuffer cb,
                                     const AsagiriEffectTargetDesc* targets, uint32_t target_count);
/* Destroys every object the context owns. Called after asagiri_destroy joins the renderer threads. */
void asagiri_effects_shutdown(void);
/* The active submission slot of ctx, or NULL. Caller holds g_asagiri_effect_lock. */
AsagiriEffectSlot* asagiri_effects_active_slot(AsagiriEffectCtx* ctx);
/* View of a borrowed image, owned by the active submission slot. Caller holds g_asagiri_effect_lock. NULL on failure
   (logs). */
VkImageView asagiri_effects_view(AsagiriEffectCtx* ctx, VkImage image, VkFormat format, VkImageAspectFlags aspect);
/* Descriptor set from the active submission slot's pool. Caller holds g_asagiri_effect_lock. */
VkDescriptorSet asagiri_effects_desc_alloc(AsagiriEffectCtx* ctx, VkDescriptorSetLayout layout);
/* Copies size bytes into the active submission slot's mapped uniform ring. Caller holds g_asagiri_effect_lock. */
int asagiri_effects_ubo_write(AsagiriEffectCtx* ctx, const void* data, VkDeviceSize size, VkBuffer* out_buf,
                              VkDeviceSize* out_offset);

#ifdef SNX_ASAGIRI_EFFECTS_TEST
/* Test hook: -1 uses the real ao_prelit_ok gate, 0 and 1 override it. */
extern int g_asagiri_effects_prelit_override;
#endif

#endif

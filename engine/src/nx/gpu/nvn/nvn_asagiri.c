/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Asagiri renderer instance: created at the end of vkr_start and destroyed at exit, and the engine side of the
   frame submission path. The remaining callbacks are stubs until later units. */
#include "nx/gpu/nvn/nvn_asagiri.h"

#if defined(SNX_HAVE_ASAGIRI) && SNX_HAVE_ASAGIRI
#include <asagiri/asagiri.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "nx/gpu/nvn/nvn_native.h"
#include "nx/gpu/vk/vk.h"
#include "nx/runtime/platform/log.h"

extern int g_nvn_asagiri_native; /* defined in nvn_cmdlist.c, set from SNX_ARCEUS_ASAGIRI_NATIVE */

/* Overridable so the timeout test does not wait the full bound. */
#ifndef NVN_ASAGIRI_SHUTDOWN_WAIT_LIMIT
#define NVN_ASAGIRI_SHUTDOWN_WAIT_LIMIT 10000
#endif
#ifndef NVN_ASAGIRI_SHUTDOWN_WAIT_MS
#define NVN_ASAGIRI_SHUTDOWN_WAIT_MS 1
#endif
#ifndef NVN_ASAGIRI_SHUTDOWN_WAIT_NS
#define NVN_ASAGIRI_SHUTDOWN_WAIT_NS 100000
#endif

#define ASAGIRI_SWIZZLE_COUNT 4u
#define ASAGIRI_PROGRAM_STAGE_SLOTS 6u
#define ASAGIRI_COMPUTE_BLOCK_AXES 3u
#define ASAGIRI_RESERVED_BYTES 3u
/* NVN_SHADER_REGION_BASE of nvn_native.c: the program shader offsets are relative to this GPU base. */
#define ASAGIRI_SHADER_REGION_BASE 0x400000000ull
/* SH_CODE of vk/pipeline.c: the code window that one shader translation reads. */
#define ASAGIRI_SHADER_CODE_BYTES 0x20000u
#define ASAGIRI_SHADER_CBUF_SLOTS 18u
#define ASAGIRI_SHADER_GBUF_SLOTS 16u
#define ASAGIRI_SHADER_IMAGE_SLOTS 8u
/* Above the sum of all entry sources: 18 CB, 16 SSBO, 64 TEX, 8 IMG and 4 AUX. */
#define ASAGIRI_BINDING_ENTRY_MAX 128u
#define ASAGIRI_STAGE_INVALID (-1)
#define ASAGIRI_BINDING_CB 0u
#define ASAGIRI_BINDING_SSBO 1u
#define ASAGIRI_BINDING_TEX 2u
#define ASAGIRI_BINDING_IMG 3u
#define ASAGIRI_BINDING_AUX 4u

typedef enum {
    ASAGIRI_POOL_MEMORY = 0,
    ASAGIRI_POOL_TEXTURE = 1,
    ASAGIRI_POOL_SAMPLER = 2
} asagiri_pool_kind;

/* The object descriptor payloads of the Asagiri interface (Unit 4). Each starts with size and version. */
typedef struct {
    uint32_t size;
    uint32_t version;
    uint64_t address;
    uint64_t pool;
    uint64_t pool_offset;
    uint64_t storage_size;
    uint64_t layer_stride;
    uint32_t pool_generation;
    uint32_t flags;
    uint32_t target;
    uint32_t format;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t levels;
    uint32_t samples;
    uint32_t linear_stride;
    uint32_t swizzle[ASAGIRI_SWIZZLE_COUNT];
    uint32_t depth_stencil_mode;
    uint8_t bytes_per_block;
    uint8_t block_width;
    uint8_t block_height;
    uint8_t dim;
    uint8_t tile_x;
    uint8_t tile_y;
    uint8_t tile_z;
    uint8_t kind;
    uint8_t depth_stencil;
    uint8_t reserved[ASAGIRI_RESERVED_BYTES];
} asagiri_texture_desc;

typedef struct {
    uint32_t size;
    uint32_t version;
    uint32_t pool_kind;
    uint32_t flags;
    uint64_t gpu_address;
    uint64_t block_linear_address;
    uint64_t storage_address;
    uint64_t byte_size;
    uint64_t memory_pool;
    uint32_t memory_pool_generation;
    uint32_t entry_count;
} asagiri_pool_desc;

typedef struct {
    uint32_t size;
    uint32_t version;
    uint64_t device;
    uint64_t set_ns;
    uint32_t device_generation;
    uint32_t stage_mask;
    uint64_t shader_base;
    uint32_t stage_code_offset[ASAGIRI_PROGRAM_STAGE_SLOTS];
    uint32_t stage_cb_offset[ASAGIRI_PROGRAM_STAGE_SLOTS];
    uint32_t compute_block[ASAGIRI_COMPUTE_BLOCK_AXES];
    uint32_t compute_shared_bytes;
} asagiri_program_desc;

typedef struct {
    uint32_t size;
    uint32_t version;
    uint64_t pool;
    uint64_t offset;
    uint64_t gpu_address;
    uint64_t cpu_address;
} asagiri_event_desc;

typedef struct {
    uint32_t size;
    uint32_t version;
    uint64_t device;
    uint32_t state;
    uint32_t syncpoint;
    uint32_t value;
    uint32_t serial;
} asagiri_sync_desc;

/* The binding layout payload of shader_get (Unit 4b): header, then sorted entries. */
typedef struct {
    uint32_t size;
    uint32_t version;
    uint32_t stage;
    uint32_t descriptor_set;
    uint32_t entry_count;
    uint32_t entry_size;
    uint32_t in_mask;
    uint32_t out_mask;
} asagiri_binding_layout;

typedef struct {
    uint32_t binding;
    uint32_t descriptor_type;
    uint32_t descriptor_count;
    uint32_t kind;
    uint32_t source_bank;
    uint32_t source_offset;
    uint32_t aux_bank;
    uint32_t aux_flags;
} asagiri_binding_entry;

_Static_assert(sizeof(asagiri_texture_desc) == 120u && _Alignof(asagiri_texture_desc) == 8u,
               "asagiri_texture_desc is 120 bytes, aligned 8");
_Static_assert(sizeof(asagiri_pool_desc) == 64u && _Alignof(asagiri_pool_desc) == 8u,
               "asagiri_pool_desc is 64 bytes, aligned 8");
_Static_assert(sizeof(asagiri_program_desc) == 104u && _Alignof(asagiri_program_desc) == 8u,
               "asagiri_program_desc is 104 bytes, aligned 8");
_Static_assert(sizeof(asagiri_event_desc) == 40u && _Alignof(asagiri_event_desc) == 8u,
               "asagiri_event_desc is 40 bytes, aligned 8");
_Static_assert(sizeof(asagiri_sync_desc) == 32u && _Alignof(asagiri_sync_desc) == 8u,
               "asagiri_sync_desc is 32 bytes, aligned 8");
_Static_assert(sizeof(asagiri_binding_layout) == 32u && _Alignof(asagiri_binding_layout) == 4u,
               "asagiri_binding_layout is 32 bytes, aligned 4");
_Static_assert(sizeof(asagiri_binding_entry) == 32u && _Alignof(asagiri_binding_entry) == 4u,
               "asagiri_binding_entry is 32 bytes, aligned 4");
_Static_assert(ASAGIRI_PROGRAM_STAGE_SLOTS == NVN_PROGRAM_STAGES, "the program descriptor has every NVN stage");

/* One descriptor of one object_find call: data lives until submission_done of the owning submission. */
typedef struct AsagiriObjectBlock {
    struct AsagiriObjectBlock* next;
    void* data;
} AsagiriObjectBlock;

static void asagiri_object_blocks_free(AsagiriObjectBlock* block) {
    while (block) {
        AsagiriObjectBlock* next = block->next;
        free(block->data);
        free(block);
        block = next;
    }
}

typedef struct AsagiriInFlight {
    uint64_t sync_token;
    VkFence fence;
    AsagiriObjectBlock* objects;
    struct AsagiriInFlight* next;
} AsagiriInFlight;

static asagiri* g_asagiri_instance;
static int g_asagiri_active;
static int g_asagiri_fallen_back; /* atomic: 1 after an unsupported submission or serialization failure */
static int g_asagiri_shutting_down; /* atomic: 1 from shutdown until the instance is destroyed */
static int g_asagiri_active_submissions; /* atomic: submissions between admission and return */
static AsagiriInFlight* g_asagiri_in_flight;
static AsagiriInFlight* g_asagiri_current_submission; /* the submission that runs submission_submit on this thread */
static PMutex g_asagiri_in_flight_lock = PMUTEX_INIT;
static uint64_t g_asagiri_sync_token, g_asagiri_frame_number; /* GPU thread only */

/* The shader cache: SPIR-V words and binding layout per (program, generation, stage), valid until removal. */
typedef struct AsagiriShaderEntry {
    struct AsagiriShaderEntry* next;
    uint64_t program_address;
    uint64_t generation;
    uint32_t stage;
    uint32_t* spirv_words;
    size_t spirv_word_count;
    void* binding_layout;
    size_t binding_layout_size;
} AsagiriShaderEntry;

static AsagiriShaderEntry* g_asagiri_shaders;
static PMutex g_asagiri_shader_lock = PMUTEX_INIT;

/* Gives an active submission a short time to finish. */
static void asagiri_shutdown_wait_step(void) {
#if defined(_WIN32)
    Sleep(NVN_ASAGIRI_SHUTDOWN_WAIT_MS);
#else
    const struct timespec pause = {.tv_sec = 0, .tv_nsec = NVN_ASAGIRI_SHUTDOWN_WAIT_NS};
    const int result = nanosleep(&pause, NULL);
    (void)result;
#endif
}

static void asagiri_in_flight_add(AsagiriInFlight* entry) {
    pm_lock(&g_asagiri_in_flight_lock);
    entry->next = g_asagiri_in_flight;
    g_asagiri_in_flight = entry;
    pm_unlock(&g_asagiri_in_flight_lock);
}

/* Caller holds g_asagiri_in_flight_lock. */
static VkFence asagiri_in_flight_fence(uint64_t sync_token) {
    for (const AsagiriInFlight* entry = g_asagiri_in_flight; entry; entry = entry->next)
        if (entry->sync_token == sync_token) return entry->fence;
    return VK_NULL_HANDLE;
}

/* Caller holds g_asagiri_in_flight_lock. Removes the entry and frees it, returning its fence. */
static VkFence asagiri_in_flight_take(uint64_t sync_token) {
    AsagiriInFlight** link = &g_asagiri_in_flight;
    while (*link) {
        AsagiriInFlight* entry = *link;
        if (entry->sync_token == sync_token) {
            *link = entry->next;
            const VkFence fence = entry->fence;
            asagiri_object_blocks_free(entry->objects);
            free(entry);
            return fence;
        }
        link = &entry->next;
    }
    return VK_NULL_HANDLE;
}

static void* asagiri_cb_memory_find(void* user_data, uint64_t address, uint64_t length) {
    (void)user_data;
    (void)address;
    (void)length;
    return NULL;
}

/* Caller holds the object lock. */
static const char* asagiri_copy_texture(const NvnTexture* texture, asagiri_texture_desc* out) {
    if (!texture || !out) return "the texture record is missing";
    *out = (asagiri_texture_desc){0};
    out->size = (uint32_t)sizeof *out;
    out->version = ASAGIRI_INTERFACE_VERSION;
    out->address = texture->address;
    out->pool = texture->builder.pool;
    out->pool_offset = texture->builder.offset;
    out->storage_size = texture->layout.size;
    out->layer_stride = texture->layout.layer_stride;
    out->pool_generation = texture->pool_generation;
    out->flags = texture->builder.flags;
    out->target = texture->builder.target;
    out->format = texture->builder.format;
    out->width = texture->layout.width;
    out->height = texture->layout.height;
    out->depth = texture->layout.depth;
    out->levels = texture->layout.levels;
    out->samples = texture->layout.samples;
    out->linear_stride = texture->layout.linear_stride;
    for (uint32_t i = 0; i < ASAGIRI_SWIZZLE_COUNT; i++) out->swizzle[i] = texture->builder.swizzle[i];
    out->depth_stencil_mode = texture->builder.depth_stencil_mode;
    out->bytes_per_block = texture->layout.bytes_per_block;
    out->block_width = texture->layout.block_width;
    out->block_height = texture->layout.block_height;
    out->dim = texture->layout.dim;
    out->tile_x = texture->layout.tile_x;
    out->tile_y = texture->layout.tile_y;
    out->tile_z = texture->layout.tile_z;
    out->kind = texture->layout.kind;
    out->depth_stencil = texture->layout.depth_stencil;
    return NULL;
}

/* Caller holds the object lock. */
static const char* asagiri_copy_memory_pool(const MemoryPoolRec* pool, asagiri_pool_desc* out) {
    if (!pool || !out) return "the memory pool record is missing";
    *out = (asagiri_pool_desc){0};
    out->size = (uint32_t)sizeof *out;
    out->version = ASAGIRI_INTERFACE_VERSION;
    out->pool_kind = (uint32_t)ASAGIRI_POOL_MEMORY;
    out->flags = pool->flags;
    out->gpu_address = pool->gpu_address;
    out->block_linear_address = pool->block_linear_address;
    out->storage_address = pool->storage;
    out->byte_size = pool->size;
    out->entry_count = pool->page_count;
    return NULL;
}

/* Caller holds the object lock. */
static const char* asagiri_copy_descriptor_pool(const NvnObjTab* objs, const DescriptorPoolRec* pool,
                                                uint32_t pool_kind, asagiri_pool_desc* out) {
    if (!objs || !pool || !out) return "the descriptor pool record is missing";
    const NvnObj* memory_obj = nvn_objtab_find(objs, pool->memory_pool);
    const MemoryPoolRec* memory =
        memory_obj && memory_obj->kind == (uint32_t)NVN_OBJ_MEMORY_POOL ? memory_obj->data : NULL;
    if (!memory) return "the backing memory pool of the descriptor pool is missing";
    if (memory_obj->generation != pool->memory_pool_generation)
        return "the backing memory pool generation does not match";
    if (!memory->gpu_address || pool->offset > UINT64_MAX - memory->gpu_address)
        return "the backing memory pool has no valid GPU address";
    *out = (asagiri_pool_desc){0};
    out->size = (uint32_t)sizeof *out;
    out->version = ASAGIRI_INTERFACE_VERSION;
    out->pool_kind = pool_kind;
    out->gpu_address = memory->gpu_address + pool->offset;
    const uint32_t entry_bytes =
        pool_kind == (uint32_t)ASAGIRI_POOL_TEXTURE ? NVN_TEXTURE_DESCRIPTOR_BYTES : NVN_SAMPLER_DESCRIPTOR_BYTES;
    out->byte_size = (uint64_t)pool->count * entry_bytes;
    out->memory_pool = pool->memory_pool;
    out->memory_pool_generation = pool->memory_pool_generation;
    out->entry_count = pool->count;
    return NULL;
}

/* Caller holds the object lock. */
static const char* asagiri_copy_program(const ProgramRec* program, asagiri_program_desc* out) {
    if (!program || !out) return "the program record is missing";
    *out = (asagiri_program_desc){0};
    out->size = (uint32_t)sizeof *out;
    out->version = ASAGIRI_INTERFACE_VERSION;
    out->device = program->device;
    out->set_ns = program->set_ns;
    out->device_generation = program->device_generation;
    out->stage_mask = program->stage_mask;
    out->shader_base = ASAGIRI_SHADER_REGION_BASE;
    for (uint32_t stage = 0; stage < ASAGIRI_PROGRAM_STAGE_SLOTS; stage++) {
        if (!(program->stage_mask & (1u << stage))) continue;
        out->stage_code_offset[stage] = program->stage[stage].code_offset;
        out->stage_cb_offset[stage] = program->stage[stage].cb_offset;
    }
    for (uint32_t i = 0; i < ASAGIRI_COMPUTE_BLOCK_AXES; i++) out->compute_block[i] = program->compute_block[i];
    out->compute_shared_bytes = program->compute_shared_bytes;
    return NULL;
}

/* Caller holds the object lock. An invalid backing pool leaves the two addresses 0. */
static const char* asagiri_copy_event(const NvnObjTab* objs, const EventRec* event, asagiri_event_desc* out) {
    if (!objs || !event || !out) return "the event record is missing";
    *out = (asagiri_event_desc){0};
    out->size = (uint32_t)sizeof *out;
    out->version = ASAGIRI_INTERFACE_VERSION;
    out->pool = event->pool;
    out->offset = event->offset;
    const NvnObj* pool_obj = nvn_objtab_find(objs, event->pool);
    const MemoryPoolRec* pool =
        pool_obj && pool_obj->kind == (uint32_t)NVN_OBJ_MEMORY_POOL ? pool_obj->data : NULL;
    if (!pool || !nvn_pool_range_fits(pool->size, event->offset, sizeof(uint32_t))) return NULL;
    if (pool->gpu_address && event->offset <= UINT64_MAX - pool->gpu_address)
        out->gpu_address = pool->gpu_address + event->offset;
    const uint64_t cpu_base = nvn_memory_pool_map(pool->flags, pool->storage);
    if (cpu_base && event->offset <= UINT64_MAX - cpu_base) out->cpu_address = cpu_base + event->offset;
    return NULL;
}

/* Caller holds the object lock. */
static const char* asagiri_copy_sync(const SyncRec* sync, asagiri_sync_desc* out) {
    if (!sync || !out) return "the sync record is missing";
    *out = (asagiri_sync_desc){0};
    out->size = (uint32_t)sizeof *out;
    out->version = ASAGIRI_INTERFACE_VERSION;
    out->device = sync->device;
    out->state = (uint32_t)sync->state;
    out->syncpoint = sync->syncpoint;
    out->value = sync->value;
    out->serial = sync->serial;
    return NULL;
}

static int asagiri_object_type(uint32_t nvn_kind, asagiri_object_kind* out_kind, size_t* out_size) {
    if (!out_kind || !out_size) return 0;
    switch (nvn_kind) {
    case NVN_OBJ_TEXTURE:
        *out_kind = ASAGIRI_OBJECT_TEXTURE;
        *out_size = sizeof(asagiri_texture_desc);
        return 1;
    case NVN_OBJ_MEMORY_POOL:
    case NVN_OBJ_TEXTURE_POOL:
    case NVN_OBJ_SAMPLER_POOL:
        *out_kind = ASAGIRI_OBJECT_POOL;
        *out_size = sizeof(asagiri_pool_desc);
        return 1;
    case NVN_OBJ_PROGRAM:
        *out_kind = ASAGIRI_OBJECT_PROGRAM;
        *out_size = sizeof(asagiri_program_desc);
        return 1;
    case NVN_OBJ_EVENT:
        *out_kind = ASAGIRI_OBJECT_EVENT;
        *out_size = sizeof(asagiri_event_desc);
        return 1;
    case NVN_OBJ_SYNC:
        *out_kind = ASAGIRI_OBJECT_SYNC;
        *out_size = sizeof(asagiri_sync_desc);
        return 1;
    default:
        return 0;
    }
}

/* Caller holds the object lock. Returns NULL on success, else the refusal reason. */
static const char* asagiri_copy_object(const NvnObjTab* objs, const NvnObj* object, void* payload) {
    if (!objs || !object || !object->data || !payload) return "the object record has no data";
    switch (object->kind) {
    case NVN_OBJ_TEXTURE:
        return asagiri_copy_texture(object->data, payload);
    case NVN_OBJ_MEMORY_POOL:
        return asagiri_copy_memory_pool(object->data, payload);
    case NVN_OBJ_TEXTURE_POOL:
        return asagiri_copy_descriptor_pool(objs, object->data, (uint32_t)ASAGIRI_POOL_TEXTURE, payload);
    case NVN_OBJ_SAMPLER_POOL:
        return asagiri_copy_descriptor_pool(objs, object->data, (uint32_t)ASAGIRI_POOL_SAMPLER, payload);
    case NVN_OBJ_PROGRAM:
        return asagiri_copy_program(object->data, payload);
    case NVN_OBJ_EVENT:
        return asagiri_copy_event(objs, object->data, payload);
    case NVN_OBJ_SYNC:
        return asagiri_copy_sync(object->data, payload);
    default:
        return "the object kind is not an Asagiri object";
    }
}

static bool asagiri_cb_object_find(void* user_data, uint64_t address, uint64_t generation,
                                   asagiri_object_desc* out_desc) {
    (void)user_data;
    if (!out_desc) {
        WARN("asagiri: object_find refused: output descriptor is NULL\n");
        return false;
    }
    if (generation == 0 || generation > UINT32_MAX) {
        WARN("asagiri: object_find refused object=%llx: generation %llu is not valid\n", (unsigned long long)address,
             (unsigned long long)generation);
        return false;
    }
    if (!address) {
        WARN("asagiri: object_find refused: address is 0\n");
        return false;
    }
    pm_lock(&g_asagiri_in_flight_lock);
    AsagiriInFlight* submission = g_asagiri_current_submission;
    pm_unlock(&g_asagiri_in_flight_lock);
    if (!submission) {
        WARN("asagiri: object_find refused object=%llx: no active submission\n", (unsigned long long)address);
        return false;
    }
    NvnObjTab* objs = nvn_asagiri_objtab();
    PMutex* lock = nvn_asagiri_objs_lock();
    if (!objs || !lock) {
        WARN("asagiri: object_find refused object=%llx: object table is not available\n", (unsigned long long)address);
        return false;
    }
    asagiri_object_kind kind = ASAGIRI_OBJECT_TEXTURE;
    size_t payload_size = 0;
    AsagiriObjectBlock* block = NULL;
    const char* reason = NULL;
    pm_lock(lock);
    if (!nvn_objtab_valid(objs, address, (uint32_t)generation)) {
        reason = "the address and generation do not name a live object";
    } else {
        const NvnObj* object = nvn_objtab_find(objs, address);
        if (!object || !object->data) {
            reason = "the object record has no data";
        } else if (!asagiri_object_type(object->kind, &kind, &payload_size)) {
            reason = "the object kind is not an Asagiri object";
        } else {
            block = calloc(1, sizeof *block);
            void* payload = block ? calloc(1, payload_size) : NULL;
            if (!block || !payload) {
                free(payload);
                free(block);
                block = NULL;
                reason = "out of memory for the descriptor";
            } else {
                block->data = payload;
                reason = asagiri_copy_object(objs, object, payload);
                if (reason) {
                    free(block->data);
                    free(block);
                    block = NULL;
                }
            }
        }
    }
    pm_unlock(lock);
    if (reason) {
        WARN("asagiri: object_find refused object=%llx generation=%llu: %s\n", (unsigned long long)address,
             (unsigned long long)generation, reason);
        return false;
    }
    pm_lock(&g_asagiri_in_flight_lock);
    block->next = submission->objects;
    submission->objects = block;
    pm_unlock(&g_asagiri_in_flight_lock);
    out_desc->size = (uint32_t)sizeof *out_desc;
    out_desc->version = ASAGIRI_INTERFACE_VERSION;
    out_desc->kind = kind;
    out_desc->data = block->data;
    out_desc->data_size = payload_size;
    return true;
}

/* The shape of one descriptor binding, as pipeline.c's binding_type assigns it. */
static uint32_t asagiri_binding_descriptor_type(uint32_t binding, int set_index) {
    if (vk_dyn_ubo_index_stage(g_perf_dyn_ubo, set_index, g_perf_own_arena, binding - SNX_VKB_CB) >= 0)
        return (uint32_t)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    if (binding == SNX_VKB_SMAP) return (uint32_t)VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    if (binding == SNX_VKB_TEXARRAY || binding == SNX_VKB_TEXDEPTH)
        return (uint32_t)VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    if (binding == SNX_VKB_TEXFUNCS || binding == SNX_VKB_TEXMAP)
        return (uint32_t)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    if (binding >= SNX_VKB_IMGBUF) return (uint32_t)VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
    if (binding < SNX_VKB_SSBO) return (uint32_t)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    if (binding < SNX_VKB_TEX) return (uint32_t)VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    if (binding < SNX_VKB_IMG) return (uint32_t)VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    if (binding < SNX_VKB_RS) return (uint32_t)VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    return (uint32_t)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
}

static void asagiri_binding_push(asagiri_binding_entry* entries, uint32_t* count,
                                 const asagiri_binding_entry* entry) {
    if (*count < ASAGIRI_BINDING_ENTRY_MAX) entries[(*count)++] = *entry;
}

static void asagiri_binding_add_cbuf(const ShaderInfo* si, int set_index, asagiri_binding_entry* entries,
                                     uint32_t* count) {
    for (uint32_t i = 0; i < ASAGIRI_SHADER_CBUF_SLOTS; i++) {
        if (!(si->cbuf_mask & (1u << i))) continue;
        const uint32_t binding = SNX_VKB_CB + i;
        const asagiri_binding_entry entry = {
            .binding = binding,
            .descriptor_type = asagiri_binding_descriptor_type(binding, set_index),
            .descriptor_count = 1u,
            .kind = ASAGIRI_BINDING_CB,
            .source_bank = i,
            .source_offset = si->cbuf_max[i],
        };
        asagiri_binding_push(entries, count, &entry);
    }
}

static void asagiri_binding_add_ssbo(const ShaderInfo* si, int tr_stage, asagiri_binding_entry* entries,
                                     uint32_t* count) {
    if (si->ngbuf <= 0) return;
    uint32_t n = (uint32_t)si->ngbuf;
    if (n > ASAGIRI_SHADER_GBUF_SLOTS) n = ASAGIRI_SHADER_GBUF_SLOTS;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t desc = si->gbuf_cbuf_off[i];
        const uint32_t binding = SNX_VKB_SSBO + i;
        const asagiri_binding_entry entry = {
            .binding = binding,
            .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptor_count = 1u,
            .kind = ASAGIRI_BINDING_SSBO,
            .source_bank = SH_GBUF_BANK(desc),
            .source_offset = SH_GBUF_OFFSET(desc),
            .aux_bank = (uint32_t)shader_gbuf_sized(tr_stage, desc),
            .aux_flags = (si->gbuf_wmask >> i) & 1u,
        };
        asagiri_binding_push(entries, count, &entry);
    }
}

static void asagiri_binding_add_tex(const ShaderInfo* si, asagiri_binding_entry* entries, uint32_t* count) {
    if (si->ntex <= 0) return;
    uint32_t n = (uint32_t)si->ntex;
    if (n > SH_MAXTEX) n = SH_MAXTEX;
    for (uint32_t i = 0; i < n; i++) {
        const ShTex* t = &si->tex[i];
        const int indexed = (t->flags & SNX_TEX_INDEXED) != 0;
        const uint32_t binding = indexed ? SNX_VKB_TEXARRAY : SNX_VKB_TEX + i;
        const asagiri_binding_entry entry = {
            .binding = binding,
            .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptor_count = indexed ? SNX_TEX_ARRAY : 1u,
            .kind = ASAGIRI_BINDING_TEX,
            .source_bank = t->bl_cbuf,
            .source_offset = t->cbuf_off,
            .aux_bank = t->bl2_cbuf,
            .aux_flags = (t->bl2_off & 0xFFFFu) | ((uint32_t)t->type << 16) | ((uint32_t)t->array << 18) |
                         ((uint32_t)t->shadow << 19) | ((uint32_t)t->bindless << 20) | ((uint32_t)t->bl2 << 21) |
                         ((uint32_t)t->flags << 24),
        };
        asagiri_binding_push(entries, count, &entry);
    }
}

static void asagiri_binding_add_img(const ShaderInfo* si, asagiri_binding_entry* entries, uint32_t* count) {
    if (si->nimg <= 0) return;
    uint32_t n = (uint32_t)si->nimg;
    if (n > ASAGIRI_SHADER_IMAGE_SLOTS) n = ASAGIRI_SHADER_IMAGE_SLOTS;
    for (uint32_t i = 0; i < n; i++) {
        const u8 type = si->img[i].type;
        const uint32_t binding = (type == 1u ? SNX_VKB_IMGBUF : SNX_VKB_IMG) + i;
        const asagiri_binding_entry entry = {
            .binding = binding,
            .descriptor_type = (uint32_t)(type == 1u ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER
                                                      : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
            .descriptor_count = 1u,
            .kind = ASAGIRI_BINDING_IMG,
            .source_bank = si->img[i].bl_cbuf,
            .source_offset = si->img[i].cbuf_off,
            .aux_flags = ((uint32_t)type & 3u) | (((uint32_t)si->img[i].bindless & 1u) << 2) |
                         (((uint32_t)si->img[i].kind & 3u) << 4),
        };
        asagiri_binding_push(entries, count, &entry);
    }
}

static void asagiri_binding_add_aux(const ShaderInfo* si, int tr_stage, asagiri_binding_entry* entries,
                                    uint32_t* count) {
    int has_indexed = 0, indexed_shadow = 0;
    if (si->ntex > 0) {
        const uint32_t n = si->ntex > SH_MAXTEX ? SH_MAXTEX : (uint32_t)si->ntex;
        for (uint32_t i = 0; i < n; i++)
            if ((si->tex[i].flags & SNX_TEX_INDEXED) != 0) {
                has_indexed = 1;
                indexed_shadow = si->tex[i].shadow != 0;
                break;
            }
    }
    if (has_indexed) {
        const asagiri_binding_entry map = {
            .binding = SNX_VKB_TEXMAP,
            .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            .descriptor_count = 1u,
            .kind = ASAGIRI_BINDING_AUX,
        };
        asagiri_binding_push(entries, count, &map);
        if (indexed_shadow) {
            const asagiri_binding_entry funcs = {
                .binding = SNX_VKB_TEXFUNCS,
                .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                .descriptor_count = 1u,
                .kind = ASAGIRI_BINDING_AUX,
            };
            const asagiri_binding_entry depth = {
                .binding = SNX_VKB_TEXDEPTH,
                .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .descriptor_count = SNX_TEX_ARRAY,
                .kind = ASAGIRI_BINDING_AUX,
            };
            asagiri_binding_push(entries, count, &funcs);
            asagiri_binding_push(entries, count, &depth);
        }
    }
    if (si->ngbuf > 0 && tr_stage != ST_CS) {
        const asagiri_binding_entry smap = {
            .binding = SNX_VKB_SMAP,
            .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptor_count = 1u,
            .kind = ASAGIRI_BINDING_AUX,
        };
        asagiri_binding_push(entries, count, &smap);
    }
    /* The existing renderer binds the resolution-scale buffer for every fragment shader (render.c:2600). */
    if (tr_stage == ST_FS) {
        const asagiri_binding_entry rs = {
            .binding = SNX_VKB_RS,
            .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            .descriptor_count = 1u,
            .kind = ASAGIRI_BINDING_AUX,
        };
        asagiri_binding_push(entries, count, &rs);
    }
}

static void asagiri_binding_sort(asagiri_binding_entry* entries, uint32_t count) {
    for (uint32_t i = 1; i < count; i++) {
        const asagiri_binding_entry key = entries[i];
        uint32_t j = i;
        while (j > 0 && entries[j - 1].binding > key.binding) {
            entries[j] = entries[j - 1];
            j--;
        }
        entries[j] = key;
    }
}

static int asagiri_binding_layout_build(const ShaderInfo* si, uint32_t nvn_stage, int tr_stage, void** out_layout,
                                        size_t* out_size) {
    asagiri_binding_entry entries[ASAGIRI_BINDING_ENTRY_MAX];
    uint32_t count = 0;
    const int set_index = shader_vk_set(tr_stage);
    asagiri_binding_add_cbuf(si, set_index, entries, &count);
    asagiri_binding_add_ssbo(si, tr_stage, entries, &count);
    asagiri_binding_add_tex(si, entries, &count);
    asagiri_binding_add_img(si, entries, &count);
    asagiri_binding_add_aux(si, tr_stage, entries, &count);
    asagiri_binding_sort(entries, count);
    const size_t layout_size = sizeof(asagiri_binding_layout) + (size_t)count * sizeof(asagiri_binding_entry);
    asagiri_binding_layout* layout = calloc(1, layout_size);
    if (!layout) return 0;
    layout->size = (uint32_t)sizeof *layout;
    layout->version = ASAGIRI_INTERFACE_VERSION;
    layout->stage = nvn_stage;
    layout->descriptor_set = (uint32_t)set_index;
    layout->entry_count = count;
    layout->entry_size = (uint32_t)sizeof(asagiri_binding_entry);
    layout->in_mask = si->in_mask;
    layout->out_mask = si->out_mask;
    if (count) memcpy((uint8_t*)layout + sizeof *layout, entries, (size_t)count * sizeof(asagiri_binding_entry));
    *out_layout = layout;
    *out_size = layout_size;
    return 1;
}

/* No draw keys are available in shader_get: a jump table cannot read the game's constant buffers. */
static int asagiri_shader_no_read(u32 index, u32 offset, u32* out) {
    (void)index;
    (void)offset;
    (void)out;
    return 0;
}

static asagiri_result asagiri_shader_translate(uint32_t code_offset, int tr_stage, const uint32_t compute_block[3],
                                               uint32_t compute_shared, ShaderInfo* si, u32** out_words,
                                               size_t* out_word_count, const char** out_reason) {
    u8* code = malloc(ASAGIRI_SHADER_CODE_BYTES);
    if (!code) {
        *out_reason = "out of memory for the shader code";
        return ASAGIRI_RESULT_OUT_OF_MEMORY;
    }
    const uint64_t code_address = ASAGIRI_SHADER_REGION_BASE + (uint64_t)code_offset;
    gmem_read_code(code_address, code, ASAGIRI_SHADER_CODE_BYTES);
    memset(si, 0, sizeof *si);
    if (tr_stage == ST_CS) {
        for (uint32_t i = 0; i < ASAGIRI_COMPUTE_BLOCK_AXES; i++) si->cs_local[i] = compute_block[i];
        si->shared_size = (int)compute_shared;
    }
    VkCbReads reads = {0};
    size_t word_count = 0;
    u32* spv = vk_translate_spirv(code, ASAGIRI_SHADER_CODE_BYTES, tr_stage, si, &word_count, asagiri_shader_no_read,
                                  &reads);
    free(reads.r);
    free(code);
    if (!spv || si->unsupported) {
        *out_reason = si->first_unsupported[0] ? si->first_unsupported : "shader translation failed";
        free(spv);
        return ASAGIRI_RESULT_UNSUPPORTED;
    }
    if (word_count == 0) {
        *out_reason = "shader translation returned no words";
        free(spv);
        return ASAGIRI_RESULT_UNSUPPORTED;
    }
    *out_words = spv;
    *out_word_count = word_count;
    return ASAGIRI_RESULT_OK;
}

static AsagiriShaderEntry* asagiri_shader_cache_find_locked(uint64_t program_address, uint64_t generation,
                                                            uint32_t stage) {
    for (AsagiriShaderEntry* entry = g_asagiri_shaders; entry; entry = entry->next)
        if (entry->program_address == program_address && entry->generation == generation && entry->stage == stage)
            return entry;
    return NULL;
}

static void asagiri_shader_fill(const AsagiriShaderEntry* entry, asagiri_shader* out_shader) {
    out_shader->size = (uint32_t)sizeof *out_shader;
    out_shader->version = ASAGIRI_INTERFACE_VERSION;
    out_shader->spirv_words = entry->spirv_words;
    out_shader->spirv_word_count = entry->spirv_word_count;
    out_shader->binding_layout = entry->binding_layout;
    out_shader->binding_layout_size = entry->binding_layout_size;
}

static int asagiri_shader_cache_get(uint64_t program_address, uint64_t generation, uint32_t stage,
                                    asagiri_shader* out_shader) {
    pm_lock(&g_asagiri_shader_lock);
    const AsagiriShaderEntry* entry = asagiri_shader_cache_find_locked(program_address, generation, stage);
    const int found = entry != NULL;
    if (found) asagiri_shader_fill(entry, out_shader);
    pm_unlock(&g_asagiri_shader_lock);
    return found;
}

static void asagiri_shader_entry_free(AsagiriShaderEntry* entry) {
    free(entry->spirv_words);
    free(entry->binding_layout);
    free(entry);
}

/* Drops the cached SPIR-V and binding layout of every stage of one removed program. */
void nvn_asagiri_shader_cache_remove(uint64_t program_address) {
    pm_lock(&g_asagiri_shader_lock);
    AsagiriShaderEntry** link = &g_asagiri_shaders;
    while (*link) {
        AsagiriShaderEntry* entry = *link;
        if (entry->program_address == program_address) {
            *link = entry->next;
            asagiri_shader_entry_free(entry);
        } else {
            link = &entry->next;
        }
    }
    pm_unlock(&g_asagiri_shader_lock);
}

static void asagiri_shader_cache_clear(void) {
    pm_lock(&g_asagiri_shader_lock);
    AsagiriShaderEntry* entry = g_asagiri_shaders;
    g_asagiri_shaders = NULL;
    pm_unlock(&g_asagiri_shader_lock);
    while (entry) {
        AsagiriShaderEntry* next = entry->next;
        asagiri_shader_entry_free(entry);
        entry = next;
    }
}

static int asagiri_stage_translate(uint32_t stage) {
    switch (stage) {
    case NVN_PROGRAM_STAGE_VERTEX: return ST_VS;
    case NVN_PROGRAM_STAGE_FRAGMENT: return ST_FS;
    case NVN_PROGRAM_STAGE_COMPUTE: return ST_CS;
    default: return ASAGIRI_STAGE_INVALID;
    }
}

static asagiri_result asagiri_cb_shader_get(void* user_data, uint64_t program_address, uint64_t program_generation,
                                            uint32_t stage, asagiri_shader* out_shader) {
    (void)user_data;
    if (!out_shader) {
        WARN("asagiri: shader_get refused: out_shader is NULL\n");
        return ASAGIRI_RESULT_INVALID_ARGUMENT;
    }
    if (stage >= NVN_PROGRAM_STAGES) {
        WARN("asagiri: shader_get refused program=%llx: stage %u is not valid\n",
             (unsigned long long)program_address, stage);
        return ASAGIRI_RESULT_INVALID_ARGUMENT;
    }
    if (program_generation == 0 || program_generation > UINT32_MAX) {
        WARN("asagiri: shader_get refused program=%llx: generation %llu is not valid\n",
             (unsigned long long)program_address, (unsigned long long)program_generation);
        return ASAGIRI_RESULT_INVALID_ARGUMENT;
    }
    const int tr_stage = asagiri_stage_translate(stage);
    if (tr_stage == ASAGIRI_STAGE_INVALID) {
        WARN("asagiri: shader_get refused program=%llx stage=%u: the stage is not supported\n",
             (unsigned long long)program_address, stage);
        return ASAGIRI_RESULT_UNSUPPORTED;
    }
    NvnObjTab* objs = nvn_asagiri_objtab();
    PMutex* lock = nvn_asagiri_objs_lock();
    if (!objs || !lock) {
        WARN("asagiri: shader_get refused program=%llx stage=%u: the object table is not available\n",
             (unsigned long long)program_address, stage);
        return ASAGIRI_RESULT_UNSUPPORTED;
    }
    asagiri_result refused = ASAGIRI_RESULT_UNSUPPORTED;
    const char* reason = NULL;
    uint32_t code_offset = 0;
    uint32_t compute_block[ASAGIRI_COMPUTE_BLOCK_AXES] = {0};
    uint32_t compute_shared = 0;
    uint32_t shader_revision = 0;
    pm_lock(lock);
    const NvnObj* object = nvn_objtab_find(objs, program_address);
    if (!object || object->kind != (uint32_t)NVN_OBJ_PROGRAM || !object->data) {
        reason = "the address does not name a live program";
    } else if (!nvn_objtab_valid(objs, program_address, (uint32_t)program_generation)) {
        reason = "the generation does not match the program";
        refused = ASAGIRI_RESULT_INVALID_ARGUMENT;
    } else {
        const ProgramRec* program = object->data;
        if (!(program->stage_mask & (1u << stage))) {
            reason = "the program has no such stage";
        } else {
            code_offset = program->stage[stage].code_offset;
            for (uint32_t i = 0; i < ASAGIRI_COMPUTE_BLOCK_AXES; i++) compute_block[i] = program->compute_block[i];
            compute_shared = program->compute_shared_bytes;
            shader_revision = program->shader_revision;
        }
    }
    pm_unlock(lock);
    if (reason) {
        WARN("asagiri: shader_get refused program=%llx generation=%llu stage=%u: %s\n",
             (unsigned long long)program_address, (unsigned long long)program_generation, stage, reason);
        return refused;
    }
    if (asagiri_shader_cache_get(program_address, program_generation, stage, out_shader)) return ASAGIRI_RESULT_OK;
    ShaderInfo si;
    u32* words = NULL;
    size_t word_count = 0;
    const char* xlate_reason = NULL;
    asagiri_result result = asagiri_shader_translate(code_offset, tr_stage, compute_block, compute_shared, &si, &words,
                                                     &word_count, &xlate_reason);
    if (result != ASAGIRI_RESULT_OK) {
        WARN("asagiri: shader_get refused program=%llx stage=%u: %s\n", (unsigned long long)program_address, stage,
             xlate_reason);
        return result;
    }
    void* layout = NULL;
    size_t layout_size = 0;
    if (!asagiri_binding_layout_build(&si, stage, tr_stage, &layout, &layout_size)) {
        free(words);
        WARN("asagiri: shader_get refused program=%llx stage=%u: out of memory for the binding layout\n",
             (unsigned long long)program_address, stage);
        return ASAGIRI_RESULT_OUT_OF_MEMORY;
    }
    AsagiriShaderEntry* entry = calloc(1, sizeof *entry);
    if (!entry) {
        free(words);
        free(layout);
        WARN("asagiri: shader_get refused program=%llx stage=%u: out of memory for the shader cache\n",
             (unsigned long long)program_address, stage);
        return ASAGIRI_RESULT_OUT_OF_MEMORY;
    }
    entry->program_address = program_address;
    entry->generation = program_generation;
    entry->stage = stage;
    entry->spirv_words = words;
    entry->spirv_word_count = word_count;
    entry->binding_layout = layout;
    entry->binding_layout_size = layout_size;
    /* Recheck liveness and shader revision atomically with cache insertion: hold objs_lock from the check
       through insertion under g_asagiri_shader_lock (object-lock-before-cache-lock order). */
    pm_lock(lock);
    const NvnObj* check_obj = nvn_objtab_find(objs, program_address);
    const int still_live = check_obj && check_obj->kind == (uint32_t)NVN_OBJ_PROGRAM && check_obj->data &&
                           nvn_objtab_valid(objs, program_address, (uint32_t)program_generation);
    const uint32_t current_revision =
        still_live ? ((const ProgramRec*)check_obj->data)->shader_revision : 0;
    if (!still_live || current_revision != shader_revision) {
        pm_unlock(lock);
        free(words);
        free(layout);
        free(entry);
        WARN("asagiri: shader_get refused program=%llx generation=%llu stage=%u: %s during translation\n",
             (unsigned long long)program_address, (unsigned long long)program_generation, stage,
             !still_live ? "the program was removed" : "the shader was updated");
        return ASAGIRI_RESULT_UNSUPPORTED;
    }
    pm_lock(&g_asagiri_shader_lock);
    AsagiriShaderEntry* existing = asagiri_shader_cache_find_locked(program_address, program_generation, stage);
    if (existing) {
        asagiri_shader_fill(existing, out_shader);
        pm_unlock(&g_asagiri_shader_lock);
        pm_unlock(lock);
        free(words);
        free(layout);
        free(entry);
        return ASAGIRI_RESULT_OK;
    }
    entry->next = g_asagiri_shaders;
    g_asagiri_shaders = entry;
    asagiri_shader_fill(entry, out_shader);
    pm_unlock(&g_asagiri_shader_lock);
    pm_unlock(lock);
    return ASAGIRI_RESULT_OK;
}

static void asagiri_cb_submission_done(void* user_data, uint64_t sync_token) {
    (void)user_data;
    pm_lock(&g_asagiri_in_flight_lock);
    const VkFence fence = asagiri_in_flight_take(sync_token);
    pm_unlock(&g_asagiri_in_flight_lock);
    if (fence == VK_NULL_HANDLE) {
        WARN("asagiri: submission_done for unknown sync token %llu\n", (unsigned long long)sync_token);
        return;
    }
    vkDestroyFence(g_vk.dev, fence, NULL);
}

static void asagiri_cb_frame_done(void* user_data, uint64_t frame_number) {
    (void)user_data;
    (void)frame_number;
}

static void asagiri_cb_effect_point(void* user_data, const char* point_name, asagiri_vulkan_handle command_buffer,
                                    const asagiri_target* targets, uint32_t target_count) {
    (void)user_data;
    (void)point_name;
    (void)command_buffer;
    (void)targets;
    (void)target_count;
}

static void asagiri_cb_log(void* user_data, asagiri_log_level level, const char* message) {
    (void)user_data;
    const char* name = "log";
    if (level == ASAGIRI_LOG_INFO) name = "info";
    else if (level == ASAGIRI_LOG_WARNING) name = "warning";
    else if (level == ASAGIRI_LOG_ERROR) name = "error";
    LOG("asagiri: %s: %s\n", name, message ? message : "(null)");
}

static void asagiri_cb_command_buffers_ready(void* user_data, uint64_t sync_token,
                                             const asagiri_vulkan_handle* command_buffers,
                                             uint32_t command_buffer_count) {
    (void)user_data;
    if (command_buffer_count && !command_buffers)
        fatal("vulkan: Asagiri's command_buffers_ready has a NULL array (count %u)", command_buffer_count);
    pm_lock(&g_asagiri_in_flight_lock);
    const VkFence fence = asagiri_in_flight_fence(sync_token);
    pm_unlock(&g_asagiri_in_flight_lock);
    if (fence == VK_NULL_HANDLE)
        fatal("vulkan: Asagiri's command_buffers_ready has no fence for sync token %llu",
              (unsigned long long)sync_token);
    VkCommandBuffer* cbs = NULL;
    if (command_buffer_count) {
        cbs = calloc(command_buffer_count, sizeof *cbs);
        if (!cbs) fatal("vulkan: out of memory for Asagiri's %u command buffers", command_buffer_count);
        for (uint32_t i = 0; i < command_buffer_count; i++)
            cbs[i] = (VkCommandBuffer)(uintptr_t)command_buffers[i];
    }
    const VkResult result = vk_submit_external_cbs(cbs, command_buffer_count, fence);
    free(cbs);
    if (result == VK_ERROR_DEVICE_LOST) fatal("vulkan: the GPU device was lost (driver reset or crash)");
    if (result != VK_SUCCESS) fatal("vulkan: Asagiri's command buffer submission failed (result %d)", (int)result);
}

int nvn_asagiri_start(void) {
    if (!g_nvn_asagiri_native) return 1;
    if (__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST)) {
        WARN("asagiri: start refused: shutdown has begun\n");
        return 1;
    }
    if (g_asagiri_instance) return 1;
    if (!g_vk.dev || !g_vk.gfx) {
        WARN("asagiri: Vulkan device or graphics queue is missing, the renderer cannot start\n");
        return 0;
    }
    const asagiri_create_info info = {
        .size = sizeof(asagiri_create_info),
        .version = ASAGIRI_INTERFACE_VERSION,
        .device = (asagiri_vulkan_handle)(uintptr_t)g_vk.dev,
        .queue = (asagiri_vulkan_handle)(uintptr_t)g_vk.gfx,
        .queue_family_index = g_vk.gfx_family,
        .settings = {.size = sizeof(asagiri_settings), .version = ASAGIRI_INTERFACE_VERSION, .flags = 0},
        .callbacks =
            {
                .size = sizeof(asagiri_callbacks),
                .version = ASAGIRI_INTERFACE_VERSION,
                .memory_find = asagiri_cb_memory_find,
                .object_find = asagiri_cb_object_find,
                .shader_get = asagiri_cb_shader_get,
                .submission_done = asagiri_cb_submission_done,
                .frame_done = asagiri_cb_frame_done,
                .effect_point = asagiri_cb_effect_point,
                .log = asagiri_cb_log,
                .command_buffers_ready = asagiri_cb_command_buffers_ready,
            },
        .user_data = NULL,
    };
    asagiri* instance = NULL;
    const asagiri_result result = asagiri_create(&info, &instance);
    if (result != ASAGIRI_RESULT_OK) {
        g_asagiri_active = 0;
        WARN("asagiri: asagiri_create failed (result %d), the legacy Vulkan path stays\n", (int)result);
        return 1;
    }
    if (!instance) {
        g_asagiri_active = 0;
        WARN("asagiri: asagiri_create returned OK with a NULL instance, the legacy Vulkan path stays\n");
        return 1;
    }
    LOG("asagiri: instance created\n");
    g_asagiri_active = 1;
    g_asagiri_instance = instance;
    return 1;
}

void nvn_asagiri_shutdown(void) {
    __atomic_store_n(&g_asagiri_shutting_down, 1, __ATOMIC_SEQ_CST);
    int wait = 0;
    while (__atomic_load_n(&g_asagiri_active_submissions, __ATOMIC_SEQ_CST) != 0 &&
           wait < NVN_ASAGIRI_SHUTDOWN_WAIT_LIMIT) {
        asagiri_shutdown_wait_step();
        wait++;
    }
    const int active = __atomic_load_n(&g_asagiri_active_submissions, __ATOMIC_SEQ_CST);
    if (active != 0) {
        WARN("asagiri: shutdown timed out with %d active submissions, instance leaked\n", active);
        return;
    }
    asagiri* instance = g_asagiri_instance;
    if (!instance) {
        g_asagiri_active = 0;
        __atomic_store_n(&g_asagiri_shutting_down, 0, __ATOMIC_SEQ_CST);
        asagiri_shader_cache_clear();
        return;
    }
    const asagiri_result result = asagiri_destroy(instance);
    if (result != ASAGIRI_RESULT_OK)
        WARN("asagiri: asagiri_destroy failed (result %d)\n", (int)result);
    else
        LOG("asagiri: instance destroyed\n");
    asagiri_shader_cache_clear();
    g_asagiri_instance = NULL;
    g_asagiri_active = 0;
    __atomic_store_n(&g_asagiri_shutting_down, 0, __ATOMIC_SEQ_CST);
}

int nvn_asagiri_active(void) { return g_asagiri_active; }

/* Fills the event of one NVN object kind. Returns 0 for an internal NVN kind. */
static int asagiri_object_event_init(NvnObjKind nvn_kind, uint64_t address, uint32_t generation,
                                     asagiri_object_event* out_event) {
    if (!out_event) return 0;
    asagiri_object_kind kind;
    size_t payload_size = 0;
    if (!asagiri_object_type((uint32_t)nvn_kind, &kind, &payload_size)) return 0;
    *out_event = (asagiri_object_event){.size = (uint32_t)sizeof *out_event,
                                        .version = ASAGIRI_INTERFACE_VERSION,
                                        .kind = kind,
                                        .address = address,
                                        .generation = generation};
    return 1;
}

void nvn_asagiri_object_changed(NvnObjKind nvn_kind, uint64_t address, uint32_t generation) {
    asagiri_object_event event;
    if (!nvn_asagiri_active() || !asagiri_object_event_init(nvn_kind, address, generation, &event)) return;
    const asagiri_result result = asagiri_object_changed(g_asagiri_instance, &event);
    if (result != ASAGIRI_RESULT_OK)
        WARN("asagiri: object_changed failed kind=%u address=%llx generation=%u (result %d)\n", (unsigned)nvn_kind,
             (unsigned long long)address, (unsigned)generation, (int)result);
}

void nvn_asagiri_object_removed(NvnObjKind nvn_kind, uint64_t address, uint32_t generation) {
    asagiri_object_event event;
    if (!nvn_asagiri_active() || !asagiri_object_event_init(nvn_kind, address, generation, &event)) return;
    if (nvn_kind == NVN_OBJ_PROGRAM) nvn_asagiri_shader_cache_remove(address);
    const asagiri_result result = asagiri_object_removed(g_asagiri_instance, &event);
    if (result != ASAGIRI_RESULT_OK)
        WARN("asagiri: object_removed failed kind=%u address=%llx generation=%u (result %d)\n", (unsigned)nvn_kind,
             (unsigned long long)address, (unsigned)generation, (int)result);
}

int nvn_asagiri_fallen_back(void) {
    return __atomic_load_n(&g_asagiri_fallen_back, __ATOMIC_ACQUIRE) != 0;
}

static int asagiri_submit_frame(const uint64_t* handles, uint32_t count, int is_frame_last) {
    if (!g_asagiri_instance || !g_asagiri_active || nvn_asagiri_fallen_back()) return 0;
    if (count == 0) return 0;
    if (!handles) {
        WARN("asagiri: submit frame refused: no handles\n");
        return 0;
    }
    NvnAsagiriBuffer* buffers = calloc(count, sizeof *buffers);
    asagiri_command_list* cmd_lists = calloc(count, sizeof *cmd_lists);
    AsagiriInFlight* entry = calloc(1, sizeof *entry);
    if (!buffers || !cmd_lists || !entry) {
        WARN("asagiri: out of memory for %u frame handles\n", count);
        free(entry);
        free(cmd_lists);
        free(buffers);
        return 0;
    }
    VkFence fence = VK_NULL_HANDLE;
    const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    const VkResult fence_result = vkCreateFence(g_vk.dev, &fence_info, NULL, &fence);
    if (fence_result != VK_SUCCESS || fence == VK_NULL_HANDLE) {
        WARN("asagiri: vkCreateFence failed (result %d)\n", (int)fence_result);
        free(entry);
        free(cmd_lists);
        free(buffers);
        return 0;
    }
    NvnListStore* store = nvn_asagiri_lists_store();
    PMutex* lists_lock = nvn_asagiri_lists_lock();
    NvnAsagiriStats stats = {0};
    const NvnAsagiriSerializer serializer = {.store = store, .stats = &stats};
    int serialized = 1;
    for (uint32_t i = 0; i < count; i++) {
        pm_lock(lists_lock);
        const NvnOpList* list = nvn_list_find(store, handles[i]);
        const int ok = list && nvn_asagiri_serialize_list(&buffers[i], list, list->side, &serializer);
        pm_unlock(lists_lock);
        if (!list) {
            WARN("asagiri: serialize failed: frame handle %llx is not a live list\n", (unsigned long long)handles[i]);
            serialized = 0;
            break;
        }
        if (!ok || stats.budget_exhausted) {
            if (stats.budget_exhausted)
                WARN("asagiri: serialize failed for frame handle %llx: op budget exhausted\n",
                     (unsigned long long)handles[i]);
            else
                WARN("asagiri: serialize failed for frame handle %llx\n", (unsigned long long)handles[i]);
            serialized = 0;
            break;
        }
    }
    if (!serialized) {
        for (uint32_t i = 0; i < count; i++) nvn_asagiri_buffer_free(&buffers[i]);
        vkDestroyFence(g_vk.dev, fence, NULL);
        free(entry);
        free(cmd_lists);
        free(buffers);
        __atomic_store_n(&g_asagiri_fallen_back, 1, __ATOMIC_RELEASE);
        return 0;
    }
    for (uint32_t i = 0; i < count; i++) {
        cmd_lists[i].size = sizeof(asagiri_command_list);
        cmd_lists[i].version = ASAGIRI_INTERFACE_VERSION;
        cmd_lists[i].data = buffers[i].data;
        cmd_lists[i].length = buffers[i].used;
    }
    const uint64_t sync_token = ++g_asagiri_sync_token;
    const uint64_t frame_number = ++g_asagiri_frame_number;
    entry->sync_token = sync_token;
    entry->fence = fence;
    asagiri_in_flight_add(entry);
    const asagiri_submission submission = {
        .size = sizeof(asagiri_submission),
        .version = ASAGIRI_INTERFACE_VERSION,
        .command_lists = cmd_lists,
        .command_list_count = count,
        .sync_token = sync_token,
        .wait_semaphores = NULL,
        .wait_semaphore_count = 0,
        .signal_semaphores = NULL,
        .signal_semaphore_count = 0,
        .targets = NULL,
        .target_count = 0,
        .frame_number = frame_number,
        .completion_fence = (asagiri_vulkan_handle)(uintptr_t)fence,
        .is_frame_last = is_frame_last ? 1u : 0u,
    };
    const char* reason = NULL;
    pm_lock(&g_asagiri_in_flight_lock);
    g_asagiri_current_submission = entry;
    pm_unlock(&g_asagiri_in_flight_lock);
    const asagiri_result result = asagiri_submission_submit(g_asagiri_instance, &submission, &reason);
    pm_lock(&g_asagiri_in_flight_lock);
    g_asagiri_current_submission = NULL;
    pm_unlock(&g_asagiri_in_flight_lock);
    for (uint32_t i = 0; i < count; i++) nvn_asagiri_buffer_free(&buffers[i]);
    free(cmd_lists);
    free(buffers);
    if (result == ASAGIRI_RESULT_OK) return 1;
    if (result == ASAGIRI_RESULT_UNSUPPORTED) {
        WARN("asagiri: submission unsupported: %s\n", reason ? reason : "(no reason)");
        __atomic_store_n(&g_asagiri_fallen_back, 1, __ATOMIC_RELEASE);
    } else {
        WARN("asagiri: submission failed (result %d): %s\n", (int)result, reason ? reason : "(no reason)");
    }
    pm_lock(&g_asagiri_in_flight_lock);
    const VkFence failed_fence = asagiri_in_flight_take(sync_token);
    pm_unlock(&g_asagiri_in_flight_lock);
    if (failed_fence != VK_NULL_HANDLE) vkDestroyFence(g_vk.dev, failed_fence, NULL);
    return 0;
}

int nvn_asagiri_submit_frame(const uint64_t* handles, uint32_t count, int is_frame_last) {
    if (__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST)) return 0;
    __atomic_add_fetch(&g_asagiri_active_submissions, 1, __ATOMIC_SEQ_CST);
    /* The second load closes the race with shutdown's store: seq_cst orders the flag and the counter. */
    if (__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST)) {
        __atomic_sub_fetch(&g_asagiri_active_submissions, 1, __ATOMIC_SEQ_CST);
        return 0;
    }
    const int submitted = asagiri_submit_frame(handles, count, is_frame_last);
    __atomic_sub_fetch(&g_asagiri_active_submissions, 1, __ATOMIC_SEQ_CST);
    return submitted;
}
#else
int nvn_asagiri_start(void) { return 1; }
void nvn_asagiri_shutdown(void) {}
int nvn_asagiri_active(void) { return 0; }
int nvn_asagiri_submit_frame(const uint64_t* handles, uint32_t count, int is_frame_last) {
    (void)handles;
    (void)count;
    (void)is_frame_last;
    return 0;
}
int nvn_asagiri_fallen_back(void) { return 0; }
void nvn_asagiri_shader_cache_remove(uint64_t program_address) { (void)program_address; }
void nvn_asagiri_object_changed(NvnObjKind nvn_kind, uint64_t address, uint32_t generation) {
    (void)nvn_kind;
    (void)address;
    (void)generation;
}
void nvn_asagiri_object_removed(NvnObjKind nvn_kind, uint64_t address, uint32_t generation) {
    (void)nvn_kind;
    (void)address;
    (void)generation;
}
#endif

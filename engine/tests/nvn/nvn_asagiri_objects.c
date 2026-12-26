/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Asagiri object_find callback (gpu/nvn/nvn_asagiri.c): object kinds, exact descriptor layouts and per-submission
   descriptor storage, with mocks for the Asagiri and Vulkan calls and a real object table. */
#include "nx/gpu/nvn/nvn_asagiri.h"
#include <stddef.h>
#include <stdio.h>

#if defined(SNX_HAVE_ASAGIRI) && SNX_HAVE_ASAGIRI
#include <asagiri/asagiri.h>
#include <stdlib.h>
#include <string.h>

enum { TEST_FREED_MAX = 512, TEST_FIND_MAX = 16 };
static void* test_freed[TEST_FREED_MAX];
static int test_freed_count;

static void test_free(void* p);
#define free test_free
#include "nx/gpu/nvn/nvn_asagiri.c"
#undef free

static void test_free(void* p) {
    if (p && test_freed_count < TEST_FREED_MAX) test_freed[test_freed_count++] = p;
    free(p);
}

static void freed_reset(void) { test_freed_count = 0; }

static int was_freed(const void* p) {
    for (int i = 0; i < test_freed_count; i++)
        if (test_freed[i] == p) return 1;
    return 0;
}

static int failures;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                     \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

/* ------------------------------------------------------------ Asagiri, Vulkan and list mocks */
static int mock_create_calls, mock_submit_calls;
static asagiri_result mock_create_result = ASAGIRI_RESULT_OK;
static asagiri_result mock_submit_result = ASAGIRI_RESULT_OK;
static asagiri_create_info mock_info;
static int mock_instance_marker;
static asagiri_submission mock_submission;
static void (*mock_submit_hook)(void);

asagiri_result asagiri_create(const asagiri_create_info* info, asagiri** out_instance) {
    mock_create_calls++;
    if (info) mock_info = *info;
    if (mock_create_result != ASAGIRI_RESULT_OK) return mock_create_result;
    if (!out_instance) return ASAGIRI_RESULT_INVALID_ARGUMENT;
    *out_instance = (asagiri*)&mock_instance_marker;
    return ASAGIRI_RESULT_OK;
}

asagiri_result asagiri_destroy(asagiri* instance) {
    (void)instance;
    return ASAGIRI_RESULT_OK;
}

asagiri_result asagiri_submission_submit(asagiri* instance, const asagiri_submission* submission,
                                         const char** out_reason) {
    (void)instance;
    mock_submit_calls++;
    if (submission) mock_submission = *submission;
    if (mock_submit_hook) mock_submit_hook();
    if (mock_submit_result != ASAGIRI_RESULT_OK && out_reason) *out_reason = "mock refusal";
    return mock_submit_result;
}

static asagiri_result mock_changed_result = ASAGIRI_RESULT_OK, mock_removed_result = ASAGIRI_RESULT_OK;
static asagiri* mock_event_instance;
static int mock_changed_calls, mock_removed_calls;
static asagiri_object_event mock_changed_event, mock_removed_event;
static int mock_removed_shader_cache_has_address;

asagiri_result asagiri_object_changed(asagiri* instance, const asagiri_object_event* object) {
    mock_changed_calls++;
    mock_event_instance = instance;
    if (object) mock_changed_event = *object;
    return mock_changed_result;
}

asagiri_result asagiri_object_removed(asagiri* instance, const asagiri_object_event* object) {
    mock_removed_calls++;
    mock_event_instance = instance;
    if (object) mock_removed_event = *object;
    mock_removed_shader_cache_has_address = 0;
    if (object) {
        for (const AsagiriShaderEntry* entry = g_asagiri_shaders; entry; entry = entry->next)
            if (entry->program_address == object->address) mock_removed_shader_cache_has_address = 1;
    }
    return mock_removed_result;
}

static void reset_object_events(void) {
    mock_changed_result = ASAGIRI_RESULT_OK;
    mock_removed_result = ASAGIRI_RESULT_OK;
    mock_event_instance = NULL;
    mock_changed_calls = 0;
    mock_removed_calls = 0;
    memset(&mock_changed_event, 0, sizeof mock_changed_event);
    memset(&mock_removed_event, 0, sizeof mock_removed_event);
    mock_removed_shader_cache_has_address = 0;
}

static NvnObjTab g_objtab;
static PMutex g_objs_lock = PMUTEX_INIT;
static PMutex mock_lists_lock = PMUTEX_INIT;
static int mock_objs_lock_depth, mock_lists_lock_depth, mock_inflight_lock_depth;

NvnObjTab* nvn_asagiri_objtab(void) { return &g_objtab; }
PMutex* nvn_asagiri_objs_lock(void) { return &g_objs_lock; }

void pm_lock(PMutex* m) {
    if (m == &g_objs_lock) mock_objs_lock_depth++;
    else if (m == &mock_lists_lock) mock_lists_lock_depth++;
    else if (m == &g_asagiri_in_flight_lock) mock_inflight_lock_depth++;
}

void pm_unlock(PMutex* m) {
    if (m == &g_objs_lock) mock_objs_lock_depth--;
    else if (m == &mock_lists_lock) mock_lists_lock_depth--;
    else if (m == &g_asagiri_in_flight_lock) mock_inflight_lock_depth--;
    CHECK(mock_objs_lock_depth >= 0 && mock_lists_lock_depth >= 0 && mock_inflight_lock_depth >= 0);
}

static NvnListStore mock_store;
static NvnOpList mock_oplist;
static int mock_serialize_calls;

NvnListStore* nvn_asagiri_lists_store(void) { return &mock_store; }
PMutex* nvn_asagiri_lists_lock(void) { return &mock_lists_lock; }

const NvnOpList* nvn_list_find(const NvnListStore* store, uint64_t handle) {
    (void)store;
    (void)handle;
    return &mock_oplist;
}

int nvn_asagiri_serialize_list(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                               const NvnAsagiriSerializer* ser) {
    (void)list;
    (void)side;
    (void)ser;
    if (!out || mock_serialize_calls >= 32) return 0;
    mock_serialize_calls++;
    out->data = malloc(8);
    if (!out->data) return 0;
    memset(out->data, 0x5a, 8);
    out->used = 8;
    out->cap = 8;
    out->ops = 1;
    return 1;
}

void nvn_asagiri_buffer_free(NvnAsagiriBuffer* buffer) {
    if (!buffer) return;
    free(buffer->data);
    *buffer = (NvnAsagiriBuffer){0};
}

VkState g_vk;
int g_nvn_asagiri_native;
int g_perf_dyn_ubo;
int g_perf_own_arena;

static uint64_t mock_shader_code_gva;
static u64 mock_shader_code_size;
static int mock_shader_code_calls;

void gmem_read_code(u64 gva, void* dst, u64 size) {
    mock_shader_code_gva = gva;
    mock_shader_code_size = size;
    mock_shader_code_calls++;
    if (dst && size) memset(dst, 0, (size_t)size);
}

int shader_vk_set(int stage) {
    switch (stage) {
    case ST_TCS: return 2;
    case ST_TES: return 3;
    case ST_GS: return 4;
    case ST_FS: return 1;
    default: return 0;
    }
}

static int mock_shader_translate_calls;
static int mock_shader_translate_stage;
static ShaderInfo mock_shader_translate_in;
static ShaderInfo mock_shader_translate_out;
static uint32_t* mock_shader_translate_last_spv;
static size_t mock_shader_translate_words;
static int mock_shader_translate_mode; /* 0 ok, 1 NULL, 2 unsupported with words */

u32* vk_translate_spirv(const u8* code, u32 max_bytes, int stage, ShaderInfo* si, size_t* words, VkCbReader read,
                        VkCbReads* reads) {
    (void)code;
    (void)max_bytes;
    (void)read;
    (void)reads;
    mock_shader_translate_calls++;
    mock_shader_translate_stage = stage;
    mock_shader_translate_in = *si;
    *si = mock_shader_translate_out;
    *words = 0;
    if (mock_shader_translate_mode == 1) return NULL;
    const size_t n = mock_shader_translate_words;
    u32* spv = malloc(n * sizeof *spv);
    if (!spv) return NULL;
    for (size_t i = 0; i < n; i++)
        spv[i] = 0x20000000u + (u32)mock_shader_translate_calls * 0x100u + (u32)i;
    *words = n;
    if (mock_shader_translate_mode == 2) {
        si->unsupported = 1;
        snprintf(si->first_unsupported, sizeof si->first_unsupported, "mock unsupported");
    }
    mock_shader_translate_last_spv = spv;
    return spv;
}

static void reset_shader_mock(void) {
    mock_shader_code_gva = 0;
    mock_shader_code_size = 0;
    mock_shader_code_calls = 0;
    mock_shader_translate_calls = 0;
    mock_shader_translate_stage = -1;
    memset(&mock_shader_translate_in, 0, sizeof mock_shader_translate_in);
    memset(&mock_shader_translate_out, 0, sizeof mock_shader_translate_out);
    mock_shader_translate_last_spv = NULL;
    mock_shader_translate_words = 7u;
    mock_shader_translate_mode = 0;
}

static int mock_log_calls;

void logf_(int lvl, const char* fmt, ...) {
    (void)lvl;
    (void)fmt;
    mock_log_calls++;
}

void fatal(const char* fmt, ...) {
    (void)fmt;
    exit(1);
}

static VkResult mock_vkCreateFence(VkDevice device, const VkFenceCreateInfo* info, const VkAllocationCallbacks* alloc,
                                   VkFence* out) {
    (void)device;
    (void)info;
    (void)alloc;
    if (out) *out = (VkFence)(uintptr_t)0x1111;
    return VK_SUCCESS;
}

static void mock_vkDestroyFence(VkDevice device, VkFence fence, const VkAllocationCallbacks* alloc) {
    (void)device;
    (void)fence;
    (void)alloc;
}

PFN_vkCreateFence vkCreateFence = mock_vkCreateFence;
PFN_vkDestroyFence vkDestroyFence = mock_vkDestroyFence;

VkResult vk_submit_external_cbs(const VkCommandBuffer* cbs, u32 count, VkFence fence) {
    (void)cbs;
    (void)count;
    (void)fence;
    return VK_SUCCESS;
}

/* ------------------------------------------------------------ object_find test helpers */
static uint64_t hook_addrs[TEST_FIND_MAX], hook_gens[TEST_FIND_MAX];
static asagiri_object_desc hook_descs[TEST_FIND_MAX], hook_before[TEST_FIND_MAX];
static bool hook_results[TEST_FIND_MAX];
static int hook_log_before[TEST_FIND_MAX], hook_log_after[TEST_FIND_MAX];
static int hook_count;

static void hook_find_batch(void) {
    for (int i = 0; i < hook_count; i++) {
        hook_before[i] = hook_descs[i];
        hook_log_before[i] = mock_log_calls;
        hook_results[i] = mock_info.callbacks.object_find(NULL, hook_addrs[i], hook_gens[i], &hook_descs[i]);
        hook_log_after[i] = mock_log_calls;
        CHECK(mock_objs_lock_depth == 0);
        CHECK(mock_inflight_lock_depth == 0);
    }
}

static uint64_t start_submission(void (*hook)(void)) {
    const uint64_t handles[1] = {0x1000};
    const int before = mock_submit_calls;
    mock_submit_hook = hook;
    mock_submit_result = ASAGIRI_RESULT_OK;
    CHECK(nvn_asagiri_submit_frame(handles, 1, 1) == 1);
    CHECK(mock_submit_calls == before + 1);
    mock_submit_hook = NULL;
    CHECK(g_asagiri_current_submission == NULL);
    CHECK(mock_objs_lock_depth == 0);
    CHECK(mock_inflight_lock_depth == 0);
    return mock_submission.sync_token;
}

static void end_submission(uint64_t token) {
    mock_info.callbacks.submission_done(NULL, token);
    CHECK(g_asagiri_in_flight == NULL);
    CHECK(mock_objs_lock_depth == 0);
    CHECK(mock_inflight_lock_depth == 0);
}

static uint64_t find_batch(const uint64_t* addrs, const uint64_t* gens, int count) {
    CHECK(count > 0 && count <= TEST_FIND_MAX);
    hook_count = count;
    for (int i = 0; i < count; i++) {
        hook_addrs[i] = addrs[i];
        hook_gens[i] = gens[i];
        memset(&hook_descs[i], 0xAB, sizeof hook_descs[i]);
    }
    return start_submission(hook_find_batch);
}

static void check_found(int i) {
    CHECK(hook_results[i]);
    CHECK(hook_log_after[i] == hook_log_before[i]);
    CHECK(hook_descs[i].size == (uint32_t)sizeof(asagiri_object_desc));
    CHECK(hook_descs[i].version == ASAGIRI_INTERFACE_VERSION);
    CHECK(hook_descs[i].data != NULL);
    CHECK(((uintptr_t)hook_descs[i].data % 8u) == 0);
}

static void check_refused(int i) {
    CHECK(!hook_results[i]);
    CHECK(hook_log_after[i] == hook_log_before[i] + 1);
    CHECK(memcmp(&hook_descs[i], &hook_before[i], sizeof hook_descs[i]) == 0);
}

static void reset_objtab(void) {
    nvn_objtab_free(&g_objtab);
    g_objtab = (NvnObjTab){0};
}

static uint64_t put_record(uint64_t addr, NvnObjKind kind, const void* data, size_t size) {
    NvnObj* object = nvn_objtab_put(&g_objtab, addr, kind, size);
    CHECK(object != NULL);
    if (!object) return 0;
    if (data) memcpy(object->data, data, size);
    return object->generation;
}

static void set_vulkan_handles(void) {
    memset(&g_vk, 0, sizeof g_vk);
    g_vk.dev = (VkDevice)(uintptr_t)0x5a;
    g_vk.gfx = (VkQueue)(uintptr_t)0x6b;
    g_vk.gfx_family = 7u;
}

static void start_asagiri(void) {
    set_vulkan_handles();
    g_nvn_asagiri_native = 1;
    mock_create_result = ASAGIRI_RESULT_OK;
    const int before = mock_create_calls;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == before + 1);
    CHECK(nvn_asagiri_active() == 1);
    CHECK(mock_info.callbacks.object_find != NULL);
    CHECK(mock_info.callbacks.submission_done != NULL);
}

/* ------------------------------------------------------------ descriptor layouts */
static void check_layouts(void) {
    CHECK(sizeof(asagiri_texture_desc) == 120u);
    CHECK(offsetof(asagiri_texture_desc, size) == 0u);
    CHECK(offsetof(asagiri_texture_desc, version) == 4u);
    CHECK(offsetof(asagiri_texture_desc, address) == 8u);
    CHECK(offsetof(asagiri_texture_desc, pool) == 16u);
    CHECK(offsetof(asagiri_texture_desc, pool_offset) == 24u);
    CHECK(offsetof(asagiri_texture_desc, storage_size) == 32u);
    CHECK(offsetof(asagiri_texture_desc, layer_stride) == 40u);
    CHECK(offsetof(asagiri_texture_desc, pool_generation) == 48u);
    CHECK(offsetof(asagiri_texture_desc, flags) == 52u);
    CHECK(offsetof(asagiri_texture_desc, target) == 56u);
    CHECK(offsetof(asagiri_texture_desc, format) == 60u);
    CHECK(offsetof(asagiri_texture_desc, width) == 64u);
    CHECK(offsetof(asagiri_texture_desc, height) == 68u);
    CHECK(offsetof(asagiri_texture_desc, depth) == 72u);
    CHECK(offsetof(asagiri_texture_desc, levels) == 76u);
    CHECK(offsetof(asagiri_texture_desc, samples) == 80u);
    CHECK(offsetof(asagiri_texture_desc, linear_stride) == 84u);
    CHECK(offsetof(asagiri_texture_desc, swizzle) == 88u);
    CHECK(offsetof(asagiri_texture_desc, depth_stencil_mode) == 104u);
    CHECK(offsetof(asagiri_texture_desc, bytes_per_block) == 108u);
    CHECK(offsetof(asagiri_texture_desc, block_width) == 109u);
    CHECK(offsetof(asagiri_texture_desc, block_height) == 110u);
    CHECK(offsetof(asagiri_texture_desc, dim) == 111u);
    CHECK(offsetof(asagiri_texture_desc, tile_x) == 112u);
    CHECK(offsetof(asagiri_texture_desc, tile_y) == 113u);
    CHECK(offsetof(asagiri_texture_desc, tile_z) == 114u);
    CHECK(offsetof(asagiri_texture_desc, kind) == 115u);
    CHECK(offsetof(asagiri_texture_desc, depth_stencil) == 116u);
    CHECK(offsetof(asagiri_texture_desc, reserved) == 117u);

    CHECK(sizeof(asagiri_pool_desc) == 64u);
    CHECK(offsetof(asagiri_pool_desc, size) == 0u);
    CHECK(offsetof(asagiri_pool_desc, version) == 4u);
    CHECK(offsetof(asagiri_pool_desc, pool_kind) == 8u);
    CHECK(offsetof(asagiri_pool_desc, flags) == 12u);
    CHECK(offsetof(asagiri_pool_desc, gpu_address) == 16u);
    CHECK(offsetof(asagiri_pool_desc, block_linear_address) == 24u);
    CHECK(offsetof(asagiri_pool_desc, storage_address) == 32u);
    CHECK(offsetof(asagiri_pool_desc, byte_size) == 40u);
    CHECK(offsetof(asagiri_pool_desc, memory_pool) == 48u);
    CHECK(offsetof(asagiri_pool_desc, memory_pool_generation) == 56u);
    CHECK(offsetof(asagiri_pool_desc, entry_count) == 60u);

    CHECK(sizeof(asagiri_program_desc) == 104u);
    CHECK(offsetof(asagiri_program_desc, size) == 0u);
    CHECK(offsetof(asagiri_program_desc, version) == 4u);
    CHECK(offsetof(asagiri_program_desc, device) == 8u);
    CHECK(offsetof(asagiri_program_desc, set_ns) == 16u);
    CHECK(offsetof(asagiri_program_desc, device_generation) == 24u);
    CHECK(offsetof(asagiri_program_desc, stage_mask) == 28u);
    CHECK(offsetof(asagiri_program_desc, shader_base) == 32u);
    CHECK(offsetof(asagiri_program_desc, stage_code_offset) == 40u);
    CHECK(offsetof(asagiri_program_desc, stage_cb_offset) == 64u);
    CHECK(offsetof(asagiri_program_desc, compute_block) == 88u);
    CHECK(offsetof(asagiri_program_desc, compute_shared_bytes) == 100u);

    CHECK(sizeof(asagiri_event_desc) == 40u);
    CHECK(offsetof(asagiri_event_desc, size) == 0u);
    CHECK(offsetof(asagiri_event_desc, version) == 4u);
    CHECK(offsetof(asagiri_event_desc, pool) == 8u);
    CHECK(offsetof(asagiri_event_desc, offset) == 16u);
    CHECK(offsetof(asagiri_event_desc, gpu_address) == 24u);
    CHECK(offsetof(asagiri_event_desc, cpu_address) == 32u);

    CHECK(sizeof(asagiri_sync_desc) == 32u);
    CHECK(offsetof(asagiri_sync_desc, size) == 0u);
    CHECK(offsetof(asagiri_sync_desc, version) == 4u);
    CHECK(offsetof(asagiri_sync_desc, device) == 8u);
    CHECK(offsetof(asagiri_sync_desc, state) == 16u);
    CHECK(offsetof(asagiri_sync_desc, syncpoint) == 20u);
    CHECK(offsetof(asagiri_sync_desc, value) == 24u);
    CHECK(offsetof(asagiri_sync_desc, serial) == 28u);
}

/* ------------------------------------------------------------ object_find refusals */
static void test_refusals(void) {
    reset_objtab();
    const uint64_t dummy = 0x1122334455667788ull;
    const uint64_t tex_gen = put_record(0xD000, NVN_OBJ_TEXTURE, &(NvnTexture){0}, sizeof(NvnTexture));
    const uint64_t dev_gen = put_record(0xD100, NVN_OBJ_DEVICE, &dummy, sizeof dummy);
    const uint64_t buf_gen = put_record(0xD200, NVN_OBJ_BUFFER, &dummy, sizeof dummy);
    const uint64_t rem_gen = put_record(0xD300, NVN_OBJ_SYNC, &(SyncRec){0}, sizeof(SyncRec));
    CHECK(nvn_objtab_remove(&g_objtab, 0xD300));

    const uint64_t addrs[8] = {0xDEADBEEFull, 0xD000, 0xD000, 0xD000, 0xD300, 0xD100, 0xD200, 0};
    const uint64_t gens[8] = {1u, tex_gen + 1u, (uint64_t)UINT32_MAX + 1ull, 0u, rem_gen, dev_gen, buf_gen, 1u};
    const uint64_t token = find_batch(addrs, gens, 8);
    for (int i = 0; i < 8; i++) check_refused(i);
    end_submission(token);

    const int log_before = mock_log_calls;
    CHECK(!mock_info.callbacks.object_find(NULL, 0xD000, tex_gen, NULL));
    CHECK(mock_log_calls == log_before + 1);
    CHECK(mock_objs_lock_depth == 0);
}

/* ------------------------------------------------------------ texture descriptor */
static void test_texture(void) {
    reset_objtab();
    NvnTexture texture;
    memset(&texture, 0, sizeof texture);
    texture.builder.pool = 0x0000000123400000ull;
    texture.builder.offset = 0x24000u;
    texture.builder.flags = 0x1234u;
    texture.builder.target = 2u;
    texture.builder.format = 0x31u;
    texture.builder.width = 0x111u;  /* ignored: the descriptor copies the layout dimensions */
    texture.builder.height = 0x222u;
    texture.builder.depth = 0x333u;
    texture.builder.levels = 0x444u;
    texture.builder.samples = 0x555u;
    texture.builder.swizzle[0] = 1u;
    texture.builder.swizzle[1] = 2u;
    texture.builder.swizzle[2] = 3u;
    texture.builder.swizzle[3] = 4u;
    texture.builder.depth_stencil_mode = 5u;
    texture.layout.size = 0x100000u;
    texture.layout.layer_stride = 0x40000u;
    texture.layout.width = 1024u;
    texture.layout.height = 512u;
    texture.layout.depth = 8u;
    texture.layout.levels = 11u;
    texture.layout.samples = 4u;
    texture.layout.linear_stride = 4096u;
    texture.layout.bytes_per_block = 16u;
    texture.layout.block_width = 1u;
    texture.layout.block_height = 2u;
    texture.layout.dim = 3u;
    texture.layout.tile_x = 4u;
    texture.layout.tile_y = 5u;
    texture.layout.tile_z = 6u;
    texture.layout.kind = 7u;
    texture.layout.depth_stencil = 8u;
    texture.address = 0x420000040ull;
    texture.pool_generation = 0x99u;
    const uint64_t gen = put_record(0xE000, NVN_OBJ_TEXTURE, &texture, sizeof texture);

    const uint64_t addrs[1] = {0xE000};
    const uint64_t gens[1] = {gen};
    const uint64_t token = find_batch(addrs, gens, 1);
    check_found(0);
    CHECK(hook_descs[0].kind == ASAGIRI_OBJECT_TEXTURE);
    CHECK(hook_descs[0].data_size == sizeof(asagiri_texture_desc));
    const asagiri_texture_desc* out = hook_descs[0].data;

    asagiri_texture_desc exp;
    memset(&exp, 0, sizeof exp);
    exp.size = 120u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.address = 0x420000040ull;
    exp.pool = 0x0000000123400000ull;
    exp.pool_offset = 0x24000u;
    exp.storage_size = 0x100000u;
    exp.layer_stride = 0x40000u;
    exp.pool_generation = 0x99u;
    exp.flags = 0x1234u;
    exp.target = 2u;
    exp.format = 0x31u;
    exp.width = 1024u;
    exp.height = 512u;
    exp.depth = 8u;
    exp.levels = 11u;
    exp.samples = 4u;
    exp.linear_stride = 4096u;
    exp.swizzle[0] = 1u;
    exp.swizzle[1] = 2u;
    exp.swizzle[2] = 3u;
    exp.swizzle[3] = 4u;
    exp.depth_stencil_mode = 5u;
    exp.bytes_per_block = 16u;
    exp.block_width = 1u;
    exp.block_height = 2u;
    exp.dim = 3u;
    exp.tile_x = 4u;
    exp.tile_y = 5u;
    exp.tile_z = 6u;
    exp.kind = 7u;
    exp.depth_stencil = 8u;
    exp.reserved[0] = 0u;
    exp.reserved[1] = 0u;
    exp.reserved[2] = 0u;
    CHECK(out->size == exp.size);
    CHECK(out->version == exp.version);
    CHECK(out->address == exp.address);
    CHECK(out->pool == exp.pool);
    CHECK(out->pool_offset == exp.pool_offset);
    CHECK(out->storage_size == exp.storage_size);
    CHECK(out->layer_stride == exp.layer_stride);
    CHECK(out->pool_generation == exp.pool_generation);
    CHECK(out->flags == exp.flags);
    CHECK(out->target == exp.target);
    CHECK(out->format == exp.format);
    CHECK(out->width == exp.width);
    CHECK(out->height == exp.height);
    CHECK(out->depth == exp.depth);
    CHECK(out->levels == exp.levels);
    CHECK(out->samples == exp.samples);
    CHECK(out->linear_stride == exp.linear_stride);
    for (int i = 0; i < 4; i++) CHECK(out->swizzle[i] == exp.swizzle[i]);
    CHECK(out->depth_stencil_mode == exp.depth_stencil_mode);
    CHECK(out->bytes_per_block == exp.bytes_per_block);
    CHECK(out->block_width == exp.block_width);
    CHECK(out->block_height == exp.block_height);
    CHECK(out->dim == exp.dim);
    CHECK(out->tile_x == exp.tile_x);
    CHECK(out->tile_y == exp.tile_y);
    CHECK(out->tile_z == exp.tile_z);
    CHECK(out->kind == exp.kind);
    CHECK(out->depth_stencil == exp.depth_stencil);
    CHECK(out->reserved[0] == 0u && out->reserved[1] == 0u && out->reserved[2] == 0u);
    CHECK(memcmp(out, &exp, sizeof exp) == 0);
    end_submission(token);
}

/* ------------------------------------------------------------ pool descriptors */
static void test_memory_pool(void) {
    reset_objtab();
    MemoryPoolRec pool;
    memset(&pool, 0, sizeof pool);
    pool.device = 0x111ull;
    pool.storage = 0x700000u;
    pool.size = 0x200000u;
    pool.gpu_address = 0x420000000ull;
    pool.block_linear_address = 0x420200000ull;
    /* flags 0x21 = NVN_POOL_CPU_NO_ACCESS (bit 0) | NVN_POOL_GPU_CACHED (bit 5) */
    pool.flags = 0x21u;
    pool.page_cpu = (uint64_t*)(uintptr_t)0x12345678u;
    pool.page_count = 0x12u;
    const uint64_t gen = put_record(0xF000, NVN_OBJ_MEMORY_POOL, &pool, sizeof pool);

    const uint64_t addrs[1] = {0xF000};
    const uint64_t gens[1] = {gen};
    const uint64_t token = find_batch(addrs, gens, 1);
    check_found(0);
    CHECK(hook_descs[0].kind == ASAGIRI_OBJECT_POOL);
    CHECK(hook_descs[0].data_size == sizeof(asagiri_pool_desc));
    const asagiri_pool_desc* out = hook_descs[0].data;

    asagiri_pool_desc exp;
    memset(&exp, 0, sizeof exp);
    exp.size = 64u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.pool_kind = 0u;
    exp.flags = 0x21u;
    exp.gpu_address = 0x420000000ull;
    exp.block_linear_address = 0x420200000ull;
    exp.storage_address = 0x700000u;
    exp.byte_size = 0x200000u;
    exp.memory_pool = 0u;
    exp.memory_pool_generation = 0u;
    exp.entry_count = 0x12u;
    CHECK(out->size == exp.size);
    CHECK(out->version == exp.version);
    CHECK(out->pool_kind == exp.pool_kind);
    CHECK(out->flags == exp.flags);
    CHECK(out->gpu_address == exp.gpu_address);
    CHECK(out->block_linear_address == exp.block_linear_address);
    CHECK(out->storage_address == exp.storage_address);
    CHECK(out->byte_size == exp.byte_size);
    CHECK(out->memory_pool == exp.memory_pool);
    CHECK(out->memory_pool_generation == exp.memory_pool_generation);
    CHECK(out->entry_count == exp.entry_count);
    CHECK(memcmp(out, &exp, sizeof exp) == 0);
    end_submission(token);
}

static void test_descriptor_pools(void) {
    reset_objtab();
    MemoryPoolRec memory;
    memset(&memory, 0, sizeof memory);
    memory.storage = 0x700000u;
    memory.size = 0x10000u;
    memory.gpu_address = 0x420000000ull;
    memory.block_linear_address = 0x42010000ull;
    memory.flags = 0x21u;
    const uint64_t mem_gen = put_record(0x10000, NVN_OBJ_MEMORY_POOL, &memory, sizeof memory);

    DescriptorPoolRec tex_pool = {.memory_pool = 0x10000u, .offset = 0x400u, .count = 0x20u,
                                  .memory_pool_generation = (uint32_t)mem_gen};
    const uint64_t tex_gen = put_record(0x10100, NVN_OBJ_TEXTURE_POOL, &tex_pool, sizeof tex_pool);
    DescriptorPoolRec samp_pool = {.memory_pool = 0x10000u, .offset = 0x800u, .count = 0x10u,
                                   .memory_pool_generation = (uint32_t)mem_gen};
    const uint64_t samp_gen = put_record(0x10200, NVN_OBJ_SAMPLER_POOL, &samp_pool, sizeof samp_pool);
    DescriptorPoolRec orphan_pool = {.memory_pool = 0x1F000u, .offset = 0u, .count = 1u,
                                     .memory_pool_generation = 1u};
    const uint64_t orphan_gen = put_record(0x10300, NVN_OBJ_TEXTURE_POOL, &orphan_pool, sizeof orphan_pool);

    const uint64_t addrs[3] = {0x10100, 0x10200, 0x10300};
    const uint64_t gens[3] = {tex_gen, samp_gen, orphan_gen};
    const uint64_t token = find_batch(addrs, gens, 3);
    check_found(0);
    check_found(1);
    check_refused(2);
    CHECK(hook_descs[0].kind == ASAGIRI_OBJECT_POOL);
    CHECK(hook_descs[1].kind == ASAGIRI_OBJECT_POOL);
    CHECK(hook_descs[0].data_size == sizeof(asagiri_pool_desc));
    CHECK(hook_descs[1].data_size == sizeof(asagiri_pool_desc));

    asagiri_pool_desc exp;
    memset(&exp, 0, sizeof exp);
    exp.size = 64u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.pool_kind = 1u;
    exp.flags = 0u;
    exp.gpu_address = 0x420000400ull;
    exp.block_linear_address = 0u;
    exp.storage_address = 0u;
    exp.byte_size = 0x20u * 32u;
    exp.memory_pool = 0x10000u;
    exp.memory_pool_generation = (uint32_t)mem_gen;
    exp.entry_count = 0x20u;
    const asagiri_pool_desc* tex = hook_descs[0].data;
    CHECK(tex->size == exp.size);
    CHECK(tex->version == exp.version);
    CHECK(tex->pool_kind == exp.pool_kind);
    CHECK(tex->flags == exp.flags);
    CHECK(tex->gpu_address == exp.gpu_address);
    CHECK(tex->block_linear_address == exp.block_linear_address);
    CHECK(tex->storage_address == exp.storage_address);
    CHECK(tex->byte_size == exp.byte_size);
    CHECK(tex->memory_pool == exp.memory_pool);
    CHECK(tex->memory_pool_generation == exp.memory_pool_generation);
    CHECK(tex->entry_count == exp.entry_count);
    CHECK(memcmp(tex, &exp, sizeof exp) == 0);

    memset(&exp, 0, sizeof exp);
    exp.size = 64u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.pool_kind = 2u;
    exp.gpu_address = 0x420000800ull;
    exp.byte_size = 0x10u * 32u;
    exp.memory_pool = 0x10000u;
    exp.memory_pool_generation = (uint32_t)mem_gen;
    exp.entry_count = 0x10u;
    const asagiri_pool_desc* samp = hook_descs[1].data;
    CHECK(samp->pool_kind == exp.pool_kind);
    CHECK(samp->flags == exp.flags);
    CHECK(samp->gpu_address == exp.gpu_address);
    CHECK(samp->block_linear_address == exp.block_linear_address);
    CHECK(samp->storage_address == exp.storage_address);
    CHECK(samp->byte_size == exp.byte_size);
    CHECK(samp->memory_pool == exp.memory_pool);
    CHECK(samp->memory_pool_generation == exp.memory_pool_generation);
    CHECK(samp->entry_count == exp.entry_count);
    CHECK(memcmp(samp, &exp, sizeof exp) == 0);
    end_submission(token);
}

/* ------------------------------------------------------------ program descriptors */
static void test_program(void) {
    reset_objtab();
    ProgramRec graphics;
    memset(&graphics, 0, sizeof graphics);
    graphics.device = 0xABCD0000ull;
    graphics.set_ns = 0x1122334455667788ull;
    graphics.device_generation = 0x7u;
    /* vertex is NVN stage 0 (bit 0) and fragment is NVN stage 1 (bit 1): mask = 1 | 2 = 3 */
    graphics.stage_mask = (1u << 0) | (1u << 1);
    graphics.stage[0].code_offset = 0x123456u;
    graphics.stage[0].cb_offset = 0x12345u;
    graphics.stage[1].code_offset = 0x654321u;
    graphics.stage[1].cb_offset = 0x54321u;
    graphics.stage[2].code_offset = 0xDEADu; /* stage 2 is absent from the mask */
    graphics.stage[2].cb_offset = 0xBEEFu;
    const uint64_t graphics_gen = put_record(0x11000, NVN_OBJ_PROGRAM, &graphics, sizeof graphics);

    ProgramRec compute;
    memset(&compute, 0, sizeof compute);
    compute.device = 0x8000u;
    compute.set_ns = 0x99u;
    compute.device_generation = 0x5u;
    compute.stage_mask = (1u << 5); /* compute is NVN stage 5 (bit 5) */
    compute.stage[5].code_offset = 0x8000u;
    compute.stage[5].cb_offset = 0x9000u;
    compute.compute_block[0] = 8u;
    compute.compute_block[1] = 4u;
    compute.compute_block[2] = 2u;
    compute.compute_shared_bytes = 0x100u;
    const uint64_t compute_gen = put_record(0x11100, NVN_OBJ_PROGRAM, &compute, sizeof compute);

    const uint64_t addrs[2] = {0x11000, 0x11100};
    const uint64_t gens[2] = {graphics_gen, compute_gen};
    const uint64_t token = find_batch(addrs, gens, 2);
    check_found(0);
    check_found(1);
    CHECK(hook_descs[0].kind == ASAGIRI_OBJECT_PROGRAM);
    CHECK(hook_descs[1].kind == ASAGIRI_OBJECT_PROGRAM);
    CHECK(hook_descs[0].data_size == sizeof(asagiri_program_desc));
    CHECK(hook_descs[1].data_size == sizeof(asagiri_program_desc));

    asagiri_program_desc exp;
    memset(&exp, 0, sizeof exp);
    exp.size = 104u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.device = 0xABCD0000ull;
    exp.set_ns = 0x1122334455667788ull;
    exp.device_generation = 0x7u;
    exp.stage_mask = 3u;
    exp.shader_base = 0x400000000ull;
    exp.stage_code_offset[0] = 0x123456u;
    exp.stage_code_offset[1] = 0x654321u;
    exp.stage_cb_offset[0] = 0x12345u;
    exp.stage_cb_offset[1] = 0x54321u;
    const asagiri_program_desc* gfx = hook_descs[0].data;
    CHECK(gfx->size == exp.size);
    CHECK(gfx->version == exp.version);
    CHECK(gfx->device == exp.device);
    CHECK(gfx->set_ns == exp.set_ns);
    CHECK(gfx->device_generation == exp.device_generation);
    CHECK(gfx->stage_mask == exp.stage_mask);
    CHECK(gfx->shader_base == exp.shader_base);
    for (int i = 0; i < 6; i++) CHECK(gfx->stage_code_offset[i] == exp.stage_code_offset[i]);
    for (int i = 0; i < 6; i++) CHECK(gfx->stage_cb_offset[i] == exp.stage_cb_offset[i]);
    for (int i = 0; i < 3; i++) CHECK(gfx->compute_block[i] == 0u);
    CHECK(gfx->compute_shared_bytes == 0u);
    CHECK(memcmp(gfx, &exp, sizeof exp) == 0);

    memset(&exp, 0, sizeof exp);
    exp.size = 104u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.device = 0x8000u;
    exp.set_ns = 0x99u;
    exp.device_generation = 0x5u;
    exp.stage_mask = 32u;
    exp.shader_base = 0x400000000ull;
    exp.stage_code_offset[5] = 0x8000u;
    exp.stage_cb_offset[5] = 0x9000u;
    exp.compute_block[0] = 8u;
    exp.compute_block[1] = 4u;
    exp.compute_block[2] = 2u;
    exp.compute_shared_bytes = 0x100u;
    const asagiri_program_desc* cs = hook_descs[1].data;
    CHECK(cs->size == exp.size);
    CHECK(cs->version == exp.version);
    CHECK(cs->device == exp.device);
    CHECK(cs->set_ns == exp.set_ns);
    CHECK(cs->device_generation == exp.device_generation);
    CHECK(cs->stage_mask == exp.stage_mask);
    CHECK(cs->shader_base == exp.shader_base);
    for (int i = 0; i < 6; i++) CHECK(cs->stage_code_offset[i] == exp.stage_code_offset[i]);
    for (int i = 0; i < 6; i++) CHECK(cs->stage_cb_offset[i] == exp.stage_cb_offset[i]);
    for (int i = 0; i < 3; i++) CHECK(cs->compute_block[i] == exp.compute_block[i]);
    CHECK(cs->compute_shared_bytes == exp.compute_shared_bytes);
    CHECK(memcmp(cs, &exp, sizeof exp) == 0);
    end_submission(token);
}

/* ------------------------------------------------------------ event descriptor */
static void test_event(void) {
    reset_objtab();
    MemoryPoolRec memory;
    memset(&memory, 0, sizeof memory);
    memory.storage = 0x700000u;
    memory.size = 0x1000u;
    memory.gpu_address = 0x420000000ull;
    memory.flags = 0u;
    const uint64_t mem_gen = put_record(0x12000, NVN_OBJ_MEMORY_POOL, &memory, sizeof memory);
    (void)mem_gen;
    /* flags bit 0 is NVN_POOL_CPU_NO_ACCESS: no CPU address for this pool. */
    MemoryPoolRec no_cpu;
    memset(&no_cpu, 0, sizeof no_cpu);
    no_cpu.storage = 0x710000u;
    no_cpu.size = 0x1000u;
    no_cpu.gpu_address = 0x421000000ull;
    no_cpu.flags = NVN_POOL_CPU_NO_ACCESS;
    const uint64_t no_cpu_gen = put_record(0x12100, NVN_OBJ_MEMORY_POOL, &no_cpu, sizeof no_cpu);
    (void)no_cpu_gen;

    EventRec event = {.pool = 0x12000u, .offset = 0x80u};
    const uint64_t event_gen = put_record(0x12200, NVN_OBJ_EVENT, &event, sizeof event);
    EventRec event_nocpu = {.pool = 0x12100u, .offset = 0x40u};
    const uint64_t event_nocpu_gen = put_record(0x12300, NVN_OBJ_EVENT, &event_nocpu, sizeof event_nocpu);
    EventRec event_bad = {.pool = 0x12000u, .offset = 0x2000u};
    const uint64_t event_bad_gen = put_record(0x12400, NVN_OBJ_EVENT, &event_bad, sizeof event_bad);

    const uint64_t addrs[3] = {0x12200, 0x12300, 0x12400};
    const uint64_t gens[3] = {event_gen, event_nocpu_gen, event_bad_gen};
    const uint64_t token = find_batch(addrs, gens, 3);
    for (int i = 0; i < 3; i++) {
        check_found(i);
        CHECK(hook_descs[i].kind == ASAGIRI_OBJECT_EVENT);
        CHECK(hook_descs[i].data_size == sizeof(asagiri_event_desc));
    }

    asagiri_event_desc exp;
    memset(&exp, 0, sizeof exp);
    exp.size = 40u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.pool = 0x12000u;
    exp.offset = 0x80u;
    exp.gpu_address = 0x420000080ull;
    exp.cpu_address = 0x700080u;
    const asagiri_event_desc* out = hook_descs[0].data;
    CHECK(out->size == exp.size);
    CHECK(out->version == exp.version);
    CHECK(out->pool == exp.pool);
    CHECK(out->offset == exp.offset);
    CHECK(out->gpu_address == exp.gpu_address);
    CHECK(out->cpu_address == exp.cpu_address);
    CHECK(memcmp(out, &exp, sizeof exp) == 0);

    memset(&exp, 0, sizeof exp);
    exp.size = 40u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.pool = 0x12100u;
    exp.offset = 0x40u;
    exp.gpu_address = 0x421000040ull;
    exp.cpu_address = 0u;
    const asagiri_event_desc* nocpu = hook_descs[1].data;
    CHECK(nocpu->gpu_address == exp.gpu_address);
    CHECK(nocpu->cpu_address == exp.cpu_address);
    CHECK(memcmp(nocpu, &exp, sizeof exp) == 0);

    memset(&exp, 0, sizeof exp);
    exp.size = 40u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.pool = 0x12000u;
    exp.offset = 0x2000u;
    const asagiri_event_desc* bad = hook_descs[2].data;
    CHECK(bad->gpu_address == 0u);
    CHECK(bad->cpu_address == 0u);
    CHECK(memcmp(bad, &exp, sizeof exp) == 0);
    end_submission(token);
}

/* ------------------------------------------------------------ sync descriptor */
static void test_sync(void) {
    reset_objtab();
    SyncRec sync;
    memset(&sync, 0, sizeof sync);
    sync.device = 0x123456789ull;
    sync.state = NVN_SYNC_PENDING;
    sync.syncpoint = 0x2Au;
    sync.value = 0x11223344u;
    sync.serial = 0x55u;
    const uint64_t gen = put_record(0x13000, NVN_OBJ_SYNC, &sync, sizeof sync);

    const uint64_t addrs[1] = {0x13000};
    const uint64_t gens[1] = {gen};
    const uint64_t token = find_batch(addrs, gens, 1);
    check_found(0);
    CHECK(hook_descs[0].kind == ASAGIRI_OBJECT_SYNC);
    CHECK(hook_descs[0].data_size == sizeof(asagiri_sync_desc));
    const asagiri_sync_desc* out = hook_descs[0].data;

    asagiri_sync_desc exp;
    memset(&exp, 0, sizeof exp);
    exp.size = 32u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.device = 0x123456789ull;
    exp.state = 3u; /* NVN_SYNC_PENDING */
    exp.syncpoint = 0x2Au;
    exp.value = 0x11223344u;
    exp.serial = 0x55u;
    CHECK(out->size == exp.size);
    CHECK(out->version == exp.version);
    CHECK(out->device == exp.device);
    CHECK(out->state == exp.state);
    CHECK(out->syncpoint == exp.syncpoint);
    CHECK(out->value == exp.value);
    CHECK(out->serial == exp.serial);
    CHECK(memcmp(out, &exp, sizeof exp) == 0);
    end_submission(token);
}

/* ------------------------------------------------------------ per-submission descriptor storage */
static void test_storage(void) {
    reset_objtab();
    NvnTexture texture;
    memset(&texture, 0, sizeof texture);
    texture.address = 0x420000040ull;
    const uint64_t tex_gen = put_record(0x14000, NVN_OBJ_TEXTURE, &texture, sizeof texture);
    SyncRec sync;
    memset(&sync, 0, sizeof sync);
    sync.device = 0x777ull;
    const uint64_t sync_gen = put_record(0x14100, NVN_OBJ_SYNC, &sync, sizeof sync);

    const uint64_t addrs[3] = {0x14000, 0x14100, 0x14000};
    const uint64_t gens[3] = {tex_gen, sync_gen, tex_gen};
    const uint64_t token = find_batch(addrs, gens, 3);
    for (int i = 0; i < 3; i++) check_found(i);
    CHECK(hook_descs[0].data != hook_descs[1].data);
    CHECK(hook_descs[0].data != hook_descs[2].data);
    CHECK(hook_descs[1].data != hook_descs[2].data);
    const asagiri_sync_desc* sync_out = hook_descs[1].data;
    CHECK(sync_out->device == 0x777ull && sync_out->size == 32u && sync_out->version == ASAGIRI_INTERFACE_VERSION);

    AsagiriInFlight* entry = g_asagiri_in_flight;
    CHECK(entry != NULL);
    AsagiriObjectBlock* blocks[3] = {NULL, NULL, NULL};
    int block_count = 0;
    if (entry) {
        for (AsagiriObjectBlock* block = entry->objects; block; block = block->next) {
            if (block_count < 3) blocks[block_count] = block;
            block_count++;
        }
    }
    CHECK(block_count == 3);
    const void* data_ptrs[3] = {hook_descs[0].data, hook_descs[1].data, hook_descs[2].data};
    freed_reset();
    end_submission(token);
    for (int i = 0; i < 3; i++) {
        CHECK(blocks[i] != NULL);
        CHECK(was_freed(blocks[i]));
        CHECK(was_freed(data_ptrs[i]));
    }

    const int log_before = mock_log_calls;
    asagiri_object_desc desc;
    memset(&desc, 0xAB, sizeof desc);
    const asagiri_object_desc before = desc;
    CHECK(!mock_info.callbacks.object_find(NULL, 0x14000, tex_gen, &desc));
    CHECK(memcmp(&desc, &before, sizeof desc) == 0);
    CHECK(mock_log_calls == log_before + 1);
    CHECK(mock_objs_lock_depth == 0);
}

static uint32_t test_rd32(const void* base, size_t offset) {
    uint32_t v;
    memcpy(&v, (const uint8_t*)base + offset, sizeof v);
    return v;
}

static int test_valid_descriptor_type(uint32_t type) {
    switch (type) {
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
        return 1;
    default:
        return 0;
    }
}

static void check_shader_refused(uint64_t addr, uint64_t gen, uint32_t stage, asagiri_result expected) {
    asagiri_shader out;
    memset(&out, 0xAB, sizeof out);
    const asagiri_shader before = out;
    const int log_before = mock_log_calls;
    const asagiri_result got = mock_info.callbacks.shader_get(NULL, addr, gen, stage, &out);
    CHECK(got == expected);
    CHECK(mock_log_calls == log_before + 1);
    CHECK(memcmp(&out, &before, sizeof out) == 0);
    CHECK(mock_objs_lock_depth == 0);
    CHECK(mock_inflight_lock_depth == 0);
}

/* ------------------------------------------------------------ shader_get refusals */
static void test_shader_get_refusals(void) {
    reset_objtab();
    reset_shader_mock();
    ProgramRec program;
    memset(&program, 0, sizeof program);
    program.stage_mask = 1u << NVN_PROGRAM_STAGE_VERTEX;
    program.stage[NVN_PROGRAM_STAGE_VERTEX].code_offset = 0x1234u;
    const uint64_t gen = put_record(0x15000, NVN_OBJ_PROGRAM, &program, sizeof program);

    const int log_before = mock_log_calls;
    CHECK(mock_info.callbacks.shader_get(NULL, 0x15000, gen, 0, NULL) == ASAGIRI_RESULT_INVALID_ARGUMENT);
    CHECK(mock_log_calls == log_before + 1);
    check_shader_refused(0x15000, gen, NVN_PROGRAM_STAGES, ASAGIRI_RESULT_INVALID_ARGUMENT);
    check_shader_refused(0x15000, 0u, 0, ASAGIRI_RESULT_INVALID_ARGUMENT);
    check_shader_refused(0x15000, (uint64_t)UINT32_MAX + 1ull, 0, ASAGIRI_RESULT_INVALID_ARGUMENT);
    check_shader_refused(0x15000, gen + 1u, 0, ASAGIRI_RESULT_INVALID_ARGUMENT);
    check_shader_refused(0xDEADBEEFull, gen, 0, ASAGIRI_RESULT_UNSUPPORTED);
    check_shader_refused(0x15000, gen, NVN_PROGRAM_STAGE_FRAGMENT, ASAGIRI_RESULT_UNSUPPORTED);

    SyncRec sync;
    memset(&sync, 0, sizeof sync);
    const uint64_t sync_gen = put_record(0x15100, NVN_OBJ_SYNC, &sync, sizeof sync);
    check_shader_refused(0x15100, sync_gen, 0, ASAGIRI_RESULT_UNSUPPORTED);

    ProgramRec stage2;
    memset(&stage2, 0, sizeof stage2);
    stage2.stage_mask = 1u << 2;
    const uint64_t stage2_gen = put_record(0x15200, NVN_OBJ_PROGRAM, &stage2, sizeof stage2);
    check_shader_refused(0x15200, stage2_gen, 2, ASAGIRI_RESULT_UNSUPPORTED);
    CHECK(mock_shader_translate_calls == 0);
    CHECK(mock_shader_code_calls == 0);

    mock_shader_translate_mode = 1;
    check_shader_refused(0x15000, gen, NVN_PROGRAM_STAGE_VERTEX, ASAGIRI_RESULT_UNSUPPORTED);
    CHECK(mock_shader_translate_calls == 1);
    CHECK(mock_shader_code_calls == 1);
    CHECK(mock_shader_code_gva == 0x400000000ull + 0x1234u);
    CHECK(mock_shader_code_size == 0x20000u);

    mock_shader_translate_mode = 2;
    freed_reset();
    check_shader_refused(0x15000, gen, NVN_PROGRAM_STAGE_VERTEX, ASAGIRI_RESULT_UNSUPPORTED);
    CHECK(mock_shader_translate_calls == 2);
    CHECK(mock_shader_translate_last_spv != NULL);
    CHECK(was_freed(mock_shader_translate_last_spv));
    CHECK(g_asagiri_shaders == NULL);
}

/* ------------------------------------------------------------ shader_get layout and cache */
static void test_shader_get_layout(void) {
    reset_objtab();
    reset_shader_mock();
    ProgramRec program;
    memset(&program, 0, sizeof program);
    program.stage_mask = 1u << NVN_PROGRAM_STAGE_VERTEX;
    program.stage[NVN_PROGRAM_STAGE_VERTEX].code_offset = 0x2A000u;
    const uint64_t gen = put_record(0x16000, NVN_OBJ_PROGRAM, &program, sizeof program);

    mock_shader_translate_out.cbuf_mask = (1u << 0) | (1u << 3);
    mock_shader_translate_out.cbuf_max[0] = 0x40u;
    mock_shader_translate_out.cbuf_max[3] = 0x1234u;
    mock_shader_translate_out.ngbuf = 2;
    mock_shader_translate_out.gbuf_cbuf_off[0] = 0x110u;
    mock_shader_translate_out.gbuf_cbuf_off[1] = (5u << 16) | 0x40u;
    mock_shader_translate_out.gbuf_wmask = 2u;
    mock_shader_translate_out.ntex = 2;
    mock_shader_translate_out.tex[0] = (ShTex){.cbuf_off = 0x30u,
                                               .type = 1u,
                                               .array = 0u,
                                               .shadow = 0u,
                                               .bindless = 1u,
                                               .bl_cbuf = 2u,
                                               .bl2 = 1u,
                                               .bl2_cbuf = 7u,
                                               .flags = 0u,
                                               .bl2_off = 0x12u};
    mock_shader_translate_out.tex[1] = (ShTex){.cbuf_off = 0x55u,
                                               .type = 2u,
                                               .array = 1u,
                                               .shadow = 1u,
                                               .bindless = 0u,
                                               .bl_cbuf = 0u,
                                               .bl2 = 0u,
                                               .bl2_cbuf = 0u,
                                               .flags = SNX_TEX_INDEXED,
                                               .bl2_off = 0u};
    mock_shader_translate_out.nimg = 2;
    mock_shader_translate_out.img[0].cbuf_off = 0x22u;
    mock_shader_translate_out.img[0].type = 0u;
    mock_shader_translate_out.img[0].bindless = 1u;
    mock_shader_translate_out.img[0].bl_cbuf = 4u;
    mock_shader_translate_out.img[0].kind = 1u;
    mock_shader_translate_out.img[1].cbuf_off = 0x33u;
    mock_shader_translate_out.img[1].type = 1u;
    mock_shader_translate_out.img[1].bindless = 0u;
    mock_shader_translate_out.img[1].bl_cbuf = 0u;
    mock_shader_translate_out.img[1].kind = 2u;
    mock_shader_translate_out.in_mask = 0x5u;
    mock_shader_translate_out.out_mask = 0x3u;

    asagiri_shader shader;
    memset(&shader, 0xAB, sizeof shader);
    const int log_before = mock_log_calls;
    CHECK(mock_info.callbacks.shader_get(NULL, 0x16000, gen, NVN_PROGRAM_STAGE_VERTEX, &shader) ==
          ASAGIRI_RESULT_OK);
    CHECK(mock_log_calls == log_before);
    CHECK(mock_shader_translate_calls == 1);
    CHECK(mock_shader_code_calls == 1);
    CHECK(mock_shader_code_gva == 0x400000000ull + 0x2A000u);
    CHECK(mock_shader_code_size == 0x20000u);
    CHECK(mock_shader_translate_stage == ST_VS);
    CHECK(mock_shader_translate_in.attr_int_mask == 0u);
    CHECK(mock_shader_translate_in.attr_sint_mask == 0u);
    CHECK(mock_shader_translate_in.stage_key.clip_enable == 0u);
    CHECK(mock_shader_translate_in.tex_int_mask == 0u);
    CHECK(mock_shader_translate_in.rt_int_mask == 0u);
    CHECK(mock_shader_translate_in.xfb.count[0] == 0u);
    CHECK(shader.size == (uint32_t)sizeof shader);
    CHECK(shader.version == ASAGIRI_INTERFACE_VERSION);
    CHECK(shader.spirv_words != NULL);
    CHECK(shader.spirv_word_count == 7u);
    CHECK(shader.binding_layout != NULL);
    CHECK(shader.binding_layout_size == 416u);
    const uint8_t* bytes = shader.binding_layout;
    CHECK(test_rd32(bytes, 0) == 32u);
    CHECK(test_rd32(bytes, 4) == ASAGIRI_INTERFACE_VERSION);
    CHECK(test_rd32(bytes, 8) == NVN_PROGRAM_STAGE_VERTEX);
    CHECK(test_rd32(bytes, 12) == 0u);
    CHECK(test_rd32(bytes, 16) == 12u);
    CHECK(test_rd32(bytes, 20) == 32u);
    CHECK(test_rd32(bytes, 24) == 0x5u);
    CHECK(test_rd32(bytes, 28) == 0x3u);
    static const uint32_t expected[12][8] = {
        {0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, 0u, 0u, 0x40u, 0u, 0u},
        {3u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, 0u, 3u, 0x1234u, 0u, 0u},
        {18u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, 1u, 0u, 0x110u, 1u, 0u},
        {19u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, 1u, 5u, 0x40u, 0u, 1u},
        {34u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, 2u, 2u, 0x30u, 7u, 0x301012u},
        {98u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, 3u, 4u, 0x22u, 0u, 0x14u},
        {108u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, 4u, 0u, 0u, 0u, 0u},
        {110u, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1u, 3u, 0u, 0x33u, 0u, 0x21u},
        {117u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 256u, 2u, 0u, 0x55u, 0u, 0x040E0000u},
        {118u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, 4u, 0u, 0u, 0u, 0u},
        {119u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 256u, 4u, 0u, 0u, 0u, 0u},
        {120u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, 4u, 0u, 0u, 0u, 0u},
    };
    for (uint32_t i = 0; i < 12u; i++) {
        const size_t at = 32u + (size_t)i * 32u;
        for (uint32_t f = 0; f < 8u; f++) CHECK(test_rd32(bytes, at + (size_t)f * 4u) == expected[i][f]);
        CHECK(test_valid_descriptor_type(test_rd32(bytes, at + 4u)));
    }

    const uint32_t* words = shader.spirv_words;
    const void* layout = shader.binding_layout;
    const uint32_t first_word = words[0];
    asagiri_shader again;
    memset(&again, 0, sizeof again);
    CHECK(mock_info.callbacks.shader_get(NULL, 0x16000, gen, NVN_PROGRAM_STAGE_VERTEX, &again) ==
          ASAGIRI_RESULT_OK);
    CHECK(again.spirv_words == words);
    CHECK(again.binding_layout == layout);
    CHECK(again.spirv_word_count == 7u);
    CHECK(mock_shader_translate_calls == 1);

    const void* spv0 = mock_shader_translate_last_spv;
    freed_reset();
    nvn_asagiri_shader_cache_remove(0x16000);
    CHECK(was_freed(spv0));
    CHECK(was_freed(layout));
    asagiri_shader fresh;
    memset(&fresh, 0, sizeof fresh);
    CHECK(mock_info.callbacks.shader_get(NULL, 0x16000, gen, NVN_PROGRAM_STAGE_VERTEX, &fresh) ==
          ASAGIRI_RESULT_OK);
    CHECK(mock_shader_translate_calls == 2);
    CHECK(fresh.spirv_words != NULL);
    CHECK(fresh.binding_layout != NULL);
    CHECK(fresh.spirv_words[0] != first_word);
    CHECK(fresh.binding_layout_size == 416u);
    CHECK(fresh.spirv_word_count == 7u);
    nvn_asagiri_shader_cache_remove(0x16000);
}

/* ------------------------------------------------------------ shader_get compute and fragment stages */
static void test_shader_get_stage_mapping(void) {
    reset_objtab();
    reset_shader_mock();
    ProgramRec compute;
    memset(&compute, 0, sizeof compute);
    compute.stage_mask = 1u << NVN_PROGRAM_STAGE_COMPUTE;
    compute.stage[NVN_PROGRAM_STAGE_COMPUTE].code_offset = 0x8800u;
    compute.compute_block[0] = 4u;
    compute.compute_block[1] = 2u;
    compute.compute_block[2] = 1u;
    compute.compute_shared_bytes = 0x80u;
    const uint64_t compute_gen = put_record(0x16100, NVN_OBJ_PROGRAM, &compute, sizeof compute);

    mock_shader_translate_words = 3u;
    asagiri_shader cs;
    memset(&cs, 0, sizeof cs);
    CHECK(mock_info.callbacks.shader_get(NULL, 0x16100, compute_gen, NVN_PROGRAM_STAGE_COMPUTE, &cs) ==
          ASAGIRI_RESULT_OK);
    CHECK(mock_shader_translate_stage == ST_CS);
    CHECK(mock_shader_translate_in.cs_local[0] == 4u);
    CHECK(mock_shader_translate_in.cs_local[1] == 2u);
    CHECK(mock_shader_translate_in.cs_local[2] == 1u);
    CHECK(mock_shader_translate_in.shared_size == 0x80);
    CHECK(mock_shader_translate_in.attr_int_mask == 0u);
    CHECK(mock_shader_translate_in.tex_int_mask == 0u);
    CHECK(mock_shader_translate_in.rt_int_mask == 0u);
    CHECK(mock_shader_code_gva == 0x400000000ull + 0x8800u);
    CHECK(cs.spirv_word_count == 3u);
    CHECK(cs.binding_layout_size == 32u);
    CHECK(test_rd32(cs.binding_layout, 8) == NVN_PROGRAM_STAGE_COMPUTE);
    CHECK(test_rd32(cs.binding_layout, 12) == 0u);
    CHECK(test_rd32(cs.binding_layout, 16) == 0u);
    CHECK(test_rd32(cs.binding_layout, 20) == 32u);
    nvn_asagiri_shader_cache_remove(0x16100);

    reset_shader_mock();
    ProgramRec fragment;
    memset(&fragment, 0, sizeof fragment);
    fragment.stage_mask = 1u << NVN_PROGRAM_STAGE_FRAGMENT;
    fragment.stage[NVN_PROGRAM_STAGE_FRAGMENT].code_offset = 0x9900u;
    const uint64_t fragment_gen = put_record(0x16200, NVN_OBJ_PROGRAM, &fragment, sizeof fragment);
    mock_shader_translate_words = 3u;
    asagiri_shader fs;
    memset(&fs, 0, sizeof fs);
    CHECK(mock_info.callbacks.shader_get(NULL, 0x16200, fragment_gen, NVN_PROGRAM_STAGE_FRAGMENT, &fs) ==
          ASAGIRI_RESULT_OK);
    CHECK(mock_shader_translate_stage == ST_FS);
    CHECK(mock_shader_translate_in.attr_int_mask == 0u);
    CHECK(mock_shader_translate_in.tex_int_mask == 0u);
    CHECK(mock_shader_translate_in.rt_int_mask == 0u);
    CHECK(mock_shader_code_gva == 0x400000000ull + 0x9900u);
    CHECK(fs.binding_layout_size == 64u);
    CHECK(test_rd32(fs.binding_layout, 8) == NVN_PROGRAM_STAGE_FRAGMENT);
    CHECK(test_rd32(fs.binding_layout, 12) == 1u);
    CHECK(test_rd32(fs.binding_layout, 16) == 1u);
    CHECK(test_rd32(fs.binding_layout, 20) == 32u);
    /* The single entry is the RS binding added for every fragment shader. */
    const uint8_t* rs_entry = (const uint8_t*)fs.binding_layout + 32u;
    CHECK(test_rd32(rs_entry, 0) == SNX_VKB_RS);
    CHECK(test_rd32(rs_entry, 4) == (uint32_t)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    CHECK(test_rd32(rs_entry, 8) == 1u);
    CHECK(test_rd32(rs_entry, 12) == 4u /* ASAGIRI_BINDING_AUX */);
    nvn_asagiri_shader_cache_remove(0x16200);
}

/* ------------------------------------------------------------ shader cache lifetime at shutdown */
static void test_shader_shutdown_frees_cache(void) {
    reset_objtab();
    reset_shader_mock();
    ProgramRec program;
    memset(&program, 0, sizeof program);
    program.stage_mask = 1u << NVN_PROGRAM_STAGE_VERTEX;
    program.stage[NVN_PROGRAM_STAGE_VERTEX].code_offset = 0xAA00u;
    const uint64_t gen = put_record(0x16300, NVN_OBJ_PROGRAM, &program, sizeof program);
    mock_shader_translate_words = 5u;
    asagiri_shader out;
    memset(&out, 0, sizeof out);
    CHECK(mock_info.callbacks.shader_get(NULL, 0x16300, gen, NVN_PROGRAM_STAGE_VERTEX, &out) ==
          ASAGIRI_RESULT_OK);
    const void* words = out.spirv_words;
    const void* layout = out.binding_layout;
    freed_reset();
    nvn_asagiri_shutdown();
    CHECK(nvn_asagiri_active() == 0);
    CHECK(g_asagiri_shaders == NULL);
    CHECK(was_freed(words));
    CHECK(was_freed(layout));
}

/* ------------------------------------------------------------ object lifecycle notifications */

/* The expected kind of each NVN object that Asagiri tracks; 0 for every internal NVN kind. */
static int expected_object_kind(NvnObjKind kind, asagiri_object_kind* out) {
    switch (kind) {
    case NVN_OBJ_TEXTURE:
        *out = ASAGIRI_OBJECT_TEXTURE;
        return 1;
    case NVN_OBJ_MEMORY_POOL:
    case NVN_OBJ_TEXTURE_POOL:
    case NVN_OBJ_SAMPLER_POOL:
        *out = ASAGIRI_OBJECT_POOL;
        return 1;
    case NVN_OBJ_PROGRAM:
        *out = ASAGIRI_OBJECT_PROGRAM;
        return 1;
    case NVN_OBJ_EVENT:
        *out = ASAGIRI_OBJECT_EVENT;
        return 1;
    case NVN_OBJ_SYNC:
        *out = ASAGIRI_OBJECT_SYNC;
        return 1;
    default:
        return 0;
    }
}

static void check_event(const asagiri_object_event* event, asagiri_object_kind kind, uint64_t address,
                        uint32_t generation) {
    CHECK(event->size == (uint32_t)sizeof(asagiri_object_event));
    CHECK(event->version == ASAGIRI_INTERFACE_VERSION);
    CHECK(event->kind == kind);
    CHECK(event->address == address);
    CHECK(event->generation == (uint64_t)generation);
}

static void test_object_events_inactive(void) {
    reset_object_events();
    for (int i = 0; i < NVN_OBJ_KIND_COUNT; i++) {
        const NvnObjKind kind = (NvnObjKind)i;
        nvn_asagiri_object_changed(kind, 0x17000u + (uint64_t)i * 0x10u, (uint32_t)i + 1u);
        nvn_asagiri_object_removed(kind, 0x17000u + (uint64_t)i * 0x10u, (uint32_t)i + 1u);
    }
    CHECK(mock_changed_calls == 0);
    CHECK(mock_removed_calls == 0);
}

static void test_object_events_active(void) {
    reset_object_events();
    for (int i = 0; i < NVN_OBJ_KIND_COUNT; i++) {
        const NvnObjKind kind = (NvnObjKind)i;
        asagiri_object_kind expected = ASAGIRI_OBJECT_TEXTURE;
        const int mapped = expected_object_kind(kind, &expected);
        const uint64_t address = 0x17100000ull + (uint64_t)i * 0x10u;
        const uint32_t generation = 0x80000000u + (uint32_t)i;
        const int changed_before = mock_changed_calls;
        const int removed_before = mock_removed_calls;
        nvn_asagiri_object_changed(kind, address, generation);
        if (mapped) {
            CHECK(mock_changed_calls == changed_before + 1);
            CHECK(mock_event_instance == (asagiri*)&mock_instance_marker);
            check_event(&mock_changed_event, expected, address, generation);
        } else {
            CHECK(mock_changed_calls == changed_before);
        }
        nvn_asagiri_object_removed(kind, address, generation);
        if (mapped) {
            CHECK(mock_removed_calls == removed_before + 1);
            CHECK(mock_event_instance == (asagiri*)&mock_instance_marker);
            check_event(&mock_removed_event, expected, address, generation);
        } else {
            CHECK(mock_removed_calls == removed_before);
        }
    }
}

static void test_object_event_errors(void) {
    reset_object_events();
    mock_changed_result = ASAGIRI_RESULT_INVALID_ARGUMENT;
    const int changed_log = mock_log_calls;
    nvn_asagiri_object_changed(NVN_OBJ_TEXTURE, 0x1710, 3u);
    CHECK(mock_changed_calls == 1);
    CHECK(mock_log_calls == changed_log + 1);
    mock_changed_result = ASAGIRI_RESULT_OK;
    const int ok_changed_log = mock_log_calls;
    nvn_asagiri_object_changed(NVN_OBJ_TEXTURE, 0x1710, 3u);
    CHECK(mock_changed_calls == 2);
    CHECK(mock_log_calls == ok_changed_log);
    mock_removed_result = ASAGIRI_RESULT_OUT_OF_MEMORY;
    const int removed_log = mock_log_calls;
    nvn_asagiri_object_removed(NVN_OBJ_TEXTURE, 0x1710, 3u);
    CHECK(mock_removed_calls == 1);
    CHECK(mock_log_calls == removed_log + 1);
    mock_removed_result = ASAGIRI_RESULT_OK;
    const int ok_removed_log = mock_log_calls;
    nvn_asagiri_object_removed(NVN_OBJ_TEXTURE, 0x1710, 3u);
    CHECK(mock_removed_calls == 2);
    CHECK(mock_log_calls == ok_removed_log);
    /* A refused Asagiri call and an internal NVN kind change no further log line or lifecycle state. */
    mock_changed_result = ASAGIRI_RESULT_INVALID_ARGUMENT;
    const int internal_calls = mock_changed_calls, internal_log = mock_log_calls;
    nvn_asagiri_object_changed(NVN_OBJ_BUFFER, 0x1720, 4u);
    CHECK(mock_changed_calls == internal_calls);
    CHECK(mock_log_calls == internal_log);
    reset_object_events();
}

static void test_object_event_program_cache(void) {
    reset_objtab();
    reset_shader_mock();
    ProgramRec program;
    memset(&program, 0, sizeof program);
    program.stage_mask = 1u << NVN_PROGRAM_STAGE_VERTEX;
    program.stage[NVN_PROGRAM_STAGE_VERTEX].code_offset = 0xAA00u;
    const uint64_t address = 0x17200u;
    const uint64_t generation = put_record(address, NVN_OBJ_PROGRAM, &program, sizeof program);
    mock_shader_translate_words = 5u;
    asagiri_shader out;
    memset(&out, 0, sizeof out);
    CHECK(mock_info.callbacks.shader_get(NULL, address, generation, NVN_PROGRAM_STAGE_VERTEX, &out) ==
          ASAGIRI_RESULT_OK);
    const void* words = out.spirv_words;
    const void* layout = out.binding_layout;
    CHECK(g_asagiri_shaders != NULL);
    freed_reset();
    reset_object_events();
    nvn_asagiri_object_removed(NVN_OBJ_TEXTURE, address, (uint32_t)generation);
    CHECK(mock_removed_calls == 1);
    CHECK(mock_removed_shader_cache_has_address == 1);
    CHECK(!was_freed(words));
    nvn_asagiri_object_removed(NVN_OBJ_PROGRAM, address, (uint32_t)generation);
    CHECK(mock_removed_calls == 2);
    CHECK(mock_removed_event.kind == ASAGIRI_OBJECT_PROGRAM);
    CHECK(mock_removed_event.address == address);
    CHECK(mock_removed_event.generation == generation);
    CHECK(mock_removed_shader_cache_has_address == 0);
    CHECK(was_freed(words));
    CHECK(was_freed(layout));
    CHECK(g_asagiri_shaders == NULL);
    reset_objtab();
    reset_object_events();
}

int main(void) {
    test_object_events_inactive();
    start_asagiri();
    check_layouts();
    test_refusals();
    test_texture();
    test_memory_pool();
    test_descriptor_pools();
    test_program();
    test_event();
    test_sync();
    test_storage();
    test_shader_get_refusals();
    test_shader_get_layout();
    test_shader_get_stage_mapping();
    test_object_events_active();
    test_object_event_errors();
    test_object_event_program_cache();
    test_shader_shutdown_frees_cache();
    reset_objtab();
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("nvn_asagiri_objects: ok\n");
    return 0;
}
#else
int main(void) {
    printf("nvn_asagiri_objects: SNX_HAVE_ASAGIRI is not set\n");
    return 0;
}
#endif

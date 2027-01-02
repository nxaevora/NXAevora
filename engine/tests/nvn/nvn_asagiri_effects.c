/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Asagiri Unit 6 b1 effect path (nvn_asagiri.c, vk/asagiri_effects.c, vk/ao.c): the submission splice and frame
   state capture, the direct AO adapter, and the effect-point guards, with mocks for the Asagiri, Vulkan and engine
   calls. */
#include "nx/gpu/nvn/nvn_asagiri.h"
#include <stddef.h>
#include <stdio.h>

#if defined(SNX_HAVE_ASAGIRI) && SNX_HAVE_ASAGIRI
#include <asagiri/asagiri.h>
#include <string.h>

#define ASAGIRI_EFFECTS_TEST
#define SNX_ASAGIRI_EFFECTS_TEST
#define ASAGIRI_TARGETS_TEST
#define vk_vfog_on test_mock_vk_vfog_on
#include "nvn_asagiri_test_mocks.h"
#undef vk_vfog_on
int vk_vfog_on(void);

static int failures;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                     \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

/* Allocation fault injection for the emitter and the splice reserve. */
static int mock_alloc_calls, mock_fail_alloc_at;
static void* test_calloc(size_t n, size_t size) {
    mock_alloc_calls++;
    if (mock_fail_alloc_at && mock_alloc_calls == mock_fail_alloc_at) return NULL;
    return calloc(n, size);
}
static void* test_realloc(void* p, size_t size) {
    mock_alloc_calls++;
    if (mock_fail_alloc_at && mock_alloc_calls == mock_fail_alloc_at) return NULL;
    return realloc(p, size);
}

#include "nx/gpu/nvn/nvn_asagiri.c"
#define calloc test_calloc
#define realloc test_realloc
#include "nx/gpu/vk/asagiri_effects.c"
#include "nx/gpu/vk/ao.c"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include "nx/gpu/vk/format.c"
#pragma GCC diagnostic pop
#undef calloc
#undef realloc
#include "nx/gpu/vk/grade.c"
#include "nx/gpu/vk/foliage.c"
/* The direct vfog adapter's platform and engine dependencies, mocked for vfog.c. */
static u64 mock_plat_ns_now = 1000000ull;
u64 plat_ns(void) { return mock_plat_ns_now; }
VkImageView vk_null_view(VkImageViewType type, int num) {
    (void)type;
    return (VkImageView)(uintptr_t)(0x9f00u + (uint32_t)num);
}
static int mock_cmd_clear_depth_calls;
static VkImage mock_cmd_clear_depth_image;
static VkImageLayout mock_cmd_clear_depth_layout;
static float mock_cmd_clear_depth_value;
static VkImageAspectFlags mock_cmd_clear_depth_aspect;
static void mock_cmd_clear_depth_stencil(VkCommandBuffer cb, VkImage img, VkImageLayout layout,
                                         const VkClearDepthStencilValue* value, uint32_t count,
                                         const VkImageSubresourceRange* ranges) {
    (void)count;
    mock_cmd_note(cb);
    mock_cmd_clear_depth_calls++;
    mock_cmd_clear_depth_image = img;
    mock_cmd_clear_depth_layout = layout;
    mock_cmd_clear_depth_value = value ? value->depth : 0.0f;
    mock_cmd_clear_depth_aspect = ranges ? ranges[0].aspectMask : 0;
}
PFN_vkCmdClearDepthStencilImage vkCmdClearDepthStencilImage = mock_cmd_clear_depth_stencil;

static VkPipelineStageFlags2 test_barrier_src_stages[MOCK_EFFECT_BARRIERS_MAX];
static VkAccessFlags2 test_barrier_src_access[MOCK_EFFECT_BARRIERS_MAX];
static void test_pipeline_barrier2(VkCommandBuffer cb, const VkDependencyInfo* d) {
    if (d) {
        for (uint32_t i = 0; i < d->imageMemoryBarrierCount; i++) {
            const uint32_t idx = (uint32_t)mock_barrier_count + i;
            if (idx < (uint32_t)MOCK_EFFECT_BARRIERS_MAX) {
                test_barrier_src_stages[idx] = d->pImageMemoryBarriers[i].srcStageMask;
                test_barrier_src_access[idx] = d->pImageMemoryBarriers[i].srcAccessMask;
            }
        }
    }
    mock_cmd_pipeline_barrier2(cb, d);
}

static int mock_begin_render_barrier_counts[8];
static int mock_begin_render_seq;
static void test_begin_rendering(VkCommandBuffer cb, const VkRenderingInfo* ri) {
    if (mock_begin_render_seq < (int)(sizeof mock_begin_render_barrier_counts /
                                      sizeof mock_begin_render_barrier_counts[0]))
        mock_begin_render_barrier_counts[mock_begin_render_seq] = mock_barrier_count;
    mock_begin_render_seq++;
    mock_cmd_begin_rendering(cb, ri);
}
Surf* vk_rt_find(u64 gva) {
    (void)gva;
    return NULL;
}
const u32 vfog_apply_spv[4] = {0};
const u64 vfog_apply_spv_size = sizeof vfog_apply_spv;
const u32 vfog_inject_spv[4] = {0};
const u64 vfog_inject_spv_size = sizeof vfog_inject_spv;
const u32 vfog_integrate_spv[4] = {0};
const u64 vfog_integrate_spv_size = sizeof vfog_integrate_spv;
const u32 vfog_shaft_spv[4] = {0};
const u64 vfog_shaft_spv_size = sizeof vfog_shaft_spv;
const u32 vfog_shaft_apply_spv[4] = {0};
const u64 vfog_shaft_apply_spv_size = sizeof vfog_shaft_apply_spv;
#include "nx/gpu/vk/vfog.c"

/* The real synthetic-op emitters of nvn_cmdlist.c; the list store stays mocked above. */
#define nvn_asagiri_serialize_list test_cmdlist_serialize_list_unused
#define nvn_asagiri_serialize_list_segs test_cmdlist_serialize_list_segs_unused
#define nvn_asagiri_serialize_list_segs_diag test_cmdlist_serialize_list_segs_diag_unused
#define nvn_asagiri_buffer_free test_cmdlist_buffer_free
#define nvn_list_find test_cmdlist_list_find_unused
#define g_nvn_asagiri_native test_cmdlist_asagiri_native_unused
extern int g_nvn_asagiri_native;
const NvnOpList* nvn_list_find(const NvnListStore* store, uint64_t handle);
int nvn_asagiri_serialize_list(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                               const NvnAsagiriSerializer* ser);
int nvn_asagiri_serialize_list_segs_diag(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                         const NvnAsagiriSerializer* ser, NvnAsagiriSegSink* sink, struct B26Job* b);
int nvn_asagiri_serialize_list_segs(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                    const NvnAsagiriSerializer* ser, NvnAsagiriSegSink* sink);
void nvn_asagiri_buffer_free(NvnAsagiriBuffer* buffer);
#include "nx/gpu/nvn/nvn_side.c"
#define calloc test_calloc
#define realloc test_realloc
#include "nx/gpu/nvn/nvn_cmdlist.c"
#undef calloc
#undef realloc
#undef g_nvn_asagiri_native
#undef nvn_list_find
#undef nvn_asagiri_buffer_free
#undef nvn_asagiri_serialize_list_segs
#undef nvn_asagiri_serialize_list_segs_diag
#undef nvn_asagiri_serialize_list

static int buffer_append(NvnAsagiriBuffer* out, uint32_t code, const void* raw, uint32_t raw_bytes,
                         const void* native, uint32_t native_bytes) {
    uint8_t payload[NVN_OP_MAX_PAYLOAD] = {0};
    if (raw_bytes > sizeof payload) return 0;
    memcpy(payload, raw, raw_bytes);
    return asagiri_append(out, code, payload, padded(raw_bytes), native, native_bytes);
}

static void buffer_free(NvnAsagiriBuffer* b) {
    test_cmdlist_buffer_free(b);
}

static void guest_store_u32(uint64_t addr, uint32_t value) {
    const uint64_t off = addr - MOCK_EFFECT_GUEST_BASE;
    if (off + 4u <= (uint64_t)MOCK_EFFECT_GUEST_WORDS * 4u) mock_effect_guest[off / 4u] = value;
}
static void guest_store_f32(uint64_t addr, float value) {
    uint32_t bits;
    memcpy(&bits, &value, 4);
    guest_store_u32(addr, bits);
}

#define TEST_POOL 0x1000ull
#define TEST_SCENE 0x2000ull
#define TEST_DEPTH 0x2100ull
#define TEST_NORMAL 0x2200ull
#define TEST_COMPOSITE 0x2300ull
#define TEST_SAMPLE_COLOR 0x2400ull
#define TEST_SAMPLE_DEPTH 0x2500ull
#define TEST_EXTRA 0x2600ull
#define TEST_OTHER_DEPTH 0x2700ull
#define TEST_ALBEDO 0x2800ull
#define TEST_SHADOW_MASK 0x2900ull
#define TEST_SHADOW_MAP 0x2A00ull
#define TEST_SHADOW_MAP_B 0x2B00ull
#define TEST_PROG_LIT 0x3100ull
#define TEST_PROG_SHADOW_A 0x3200ull
#define TEST_PROG_SHADOW_B 0x3300ull
#define TEST_PROG_SKY 0x3400ull
#define TEST_PROG_COMPOSITE_A 0x3500ull
#define TEST_PROG_COMPOSITE_B 0x3600ull
#define TEST_PROG_NONCOMPOSITE 0x3700ull
/* The two composite fragment program hashes of temporal_readers_program (temporal_math.h). */
#define TEST_COMPOSITE_HASH_A 0x8a160a27d90af72dull
#define TEST_COMPOSITE_HASH_B 0x63b3848c1a6e23e0ull
/* A reader program hash that temporal_readers_program classifies as 0, not 2. */
#define TEST_NONCOMPOSITE_HASH 0x21fbfbecbf90f4a3ull

#define TEST_BANK1 0x400100ull
#define TEST_BANK3 0x400140ull
#define TEST_BANK4 0x400600ull
#define TEST_BANK5 0x400800ull
#define TEST_BANK1_SIZE 0x40u
#define TEST_BANK3_SIZE 0x410u
#define TEST_BANK4_SIZE 0x140u
#define TEST_BANK5_SIZE 0x40u
/* The foliage and vfog banks fit in the 4 KiB mock guest window without overlap. */
#define TEST_FOLIAGE_BANK1 0x400100ull
#define TEST_FOLIAGE_BANK3 0x400140ull
#define TEST_FOLIAGE_BANK4 0x400B00ull
#define TEST_FOLIAGE_BANK5 0x400C80ull
#define TEST_FOLIAGE_BANK1_SIZE 0x40u
#define TEST_FOLIAGE_BANK3_SIZE 0x960u
#define TEST_FOLIAGE_BANK4_SIZE 0x140u
#define TEST_FOLIAGE_BANK5_SIZE 0x80u
/* The program constant buffer offset whose address (NVN_SHADER_REGION_BASE + offset) maps to TEST_BANK1. */
#define TEST_CB_OFFSET 0x100u

static void add_object(uint64_t addr, NvnObjKind kind, size_t size) {
    NvnObj* obj = nvn_objtab_put(&g_objtab, addr, kind, size);
    CHECK(obj != NULL);
}

static void add_texture_obj(uint64_t addr, uint32_t format, uint32_t w, uint32_t h, uint64_t data_addr) {
    NvnObj* obj = nvn_objtab_put(&g_objtab, addr, NVN_OBJ_TEXTURE, sizeof(NvnTexture));
    CHECK(obj != NULL);
    if (!obj) return;
    NvnTexture* t = obj->data;
    t->builder.pool = TEST_POOL;
    t->builder.format = format;
    t->builder.width = w;
    t->builder.height = h;
    t->address = data_addr;
    const NvnObj* pool = nvn_objtab_find(&g_objtab, TEST_POOL);
    t->pool_generation = pool ? pool->generation : 0;
}

static void setup_objects(void) {
    nvn_objtab_free(&g_objtab);
    memset(&g_objtab, 0, sizeof g_objtab);
    add_object(TEST_POOL, NVN_OBJ_MEMORY_POOL, 1u);
    NvnObj* lit_prog = nvn_objtab_put(&g_objtab, TEST_PROG_LIT, NVN_OBJ_PROGRAM, sizeof(ProgramRec));
    CHECK(lit_prog != NULL);
    if (lit_prog) {
        ProgramRec* rec = lit_prog->data;
        rec->stage_mask = 1u << NVN_PROGRAM_STAGE_FRAGMENT;
        rec->stage[NVN_PROGRAM_STAGE_FRAGMENT].cb_offset = TEST_CB_OFFSET;
        rec->shader_revision = 1u;
    }
    add_texture_obj(TEST_SCENE, 0x25u, 64u, 64u, 0x500500ull);
    add_texture_obj(TEST_DEPTH, 0x35u, 64u, 64u, 0x500200ull);
    add_texture_obj(TEST_NORMAL, 0x25u, 64u, 64u, 0x500300ull);
    add_texture_obj(TEST_COMPOSITE, 0x25u, 64u, 64u, 0x500400ull);
    add_texture_obj(TEST_SAMPLE_COLOR, 0x3Fu, 64u, 64u, 0x500500ull);
    add_texture_obj(TEST_SAMPLE_DEPTH, 0x34u, 64u, 64u, 0x500200ull);
    add_texture_obj(TEST_EXTRA, 0x25u, 64u, 64u, 0x500600ull);
    add_texture_obj(TEST_OTHER_DEPTH, 0x35u, 64u, 64u, 0x500700ull);
    add_texture_obj(TEST_ALBEDO, 0x25u, 64u, 64u, 0x500800ull);
    add_texture_obj(TEST_SHADOW_MASK, 0x25u, 64u, 64u, 0x500900ull);
    add_texture_obj(TEST_SHADOW_MAP, 0x35u, 128u, 128u, 0x500A00ull);
    add_texture_obj(TEST_SHADOW_MAP_B, 0x35u, 128u, 128u, 0x500B00ull);
    /* The normal, albedo and shadow-mask textures' native epochs differ from their NvnObj generations. */
    CHECK(nvn_objtab_native_reinit(&g_objtab, TEST_NORMAL, NVN_OBJ_TEXTURE));
    CHECK(nvn_objtab_native_reinit(&g_objtab, TEST_ALBEDO, NVN_OBJ_TEXTURE));
    CHECK(nvn_objtab_native_reinit(&g_objtab, TEST_SHADOW_MASK, NVN_OBJ_TEXTURE));
    const NvnObj* n = nvn_objtab_find(&g_objtab, TEST_NORMAL);
    CHECK(n && n->native_epoch != n->generation);
    const NvnObj* a = nvn_objtab_find(&g_objtab, TEST_ALBEDO);
    CHECK(a && a->native_epoch != a->generation);
    const NvnObj* s = nvn_objtab_find(&g_objtab, TEST_SHADOW_MASK);
    CHECK(s && s->native_epoch != s->generation);
}

typedef struct {
    uint64_t gva;
    uint64_t hash;
} TestProgramHash;

#define TEST_PROGRAM_HASH_MAX 8
static TestProgramHash test_program_hashes[TEST_PROGRAM_HASH_MAX];
static int test_program_hash_count;

static void test_code_hook(uint64_t gva, void* dst, uint64_t size) {
    if (!dst || size < 8u) return;
    for (int i = 0; i < test_program_hash_count; i++) {
        if (test_program_hashes[i].gva == gva) {
            memcpy(dst, &test_program_hashes[i].hash, 8);
            return;
        }
    }
}

static void add_program_obj(uint64_t addr, uint32_t code_offset, uint64_t hash) {
    NvnObj* obj = nvn_objtab_put(&g_objtab, addr, NVN_OBJ_PROGRAM, sizeof(ProgramRec));
    CHECK(obj != NULL);
    if (!obj) return;
    ProgramRec* rec = obj->data;
    rec->stage_mask = 1u << NVN_PROGRAM_STAGE_FRAGMENT;
    rec->stage[NVN_PROGRAM_STAGE_FRAGMENT].code_offset = code_offset;
    rec->stage[NVN_PROGRAM_STAGE_FRAGMENT].cb_offset = TEST_CB_OFFSET;
    rec->shader_revision = 1u;
    if (test_program_hash_count < TEST_PROGRAM_HASH_MAX) {
        test_program_hashes[test_program_hash_count++] =
            (TestProgramHash){NVN_SHADER_REGION_BASE + (uint64_t)code_offset, hash};
    }
    mock_effect_code_hook = test_code_hook;
}

static void setup_guest_banks(void) {
    memset(mock_effect_guest, 0, sizeof mock_effect_guest);
    guest_store_f32(TEST_BANK1 + 0u, 1.0f);
    guest_store_f32(TEST_BANK1 + 32u, 0.5f);
    guest_store_f32(TEST_BANK4 + 0u, 1.0f);
    guest_store_f32(TEST_BANK4 + 20u, 1.0f);
    guest_store_f32(TEST_BANK4 + 40u, 1.0f);
    guest_store_f32(TEST_BANK4 + 0x80u + 0u, 1.0f);
    guest_store_f32(TEST_BANK4 + 0x80u + 20u, 1.0f);
    guest_store_f32(TEST_BANK4 + 0x80u + 40u, 1.0f);
    guest_store_f32(TEST_BANK4 + 0x80u + 44u, -1.0f);
    guest_store_f32(TEST_BANK4 + 0x80u + 56u, 1.0f);
}

static void setup_guest_foliage_banks(void) {
    memset(mock_effect_guest, 0, sizeof mock_effect_guest);
    guest_store_f32(TEST_FOLIAGE_BANK1 + 0u, 1.0f);
    guest_store_f32(TEST_FOLIAGE_BANK1 + 32u, 0.5f);
    guest_store_f32(TEST_FOLIAGE_BANK3 + 0x490u, 0.3f);
    guest_store_f32(TEST_FOLIAGE_BANK3 + 0x494u, 0.4f);
    guest_store_f32(TEST_FOLIAGE_BANK3 + 0x498u, 0.5f);
    guest_store_f32(TEST_FOLIAGE_BANK3 + 0x950u, 1.0f);
    guest_store_f32(TEST_FOLIAGE_BANK3 + 0x954u, 0.8f);
    guest_store_f32(TEST_FOLIAGE_BANK3 + 0x958u, 0.6f);
    guest_store_f32(TEST_FOLIAGE_BANK3 + 0x95Cu, 2.0f);
    guest_store_f32(TEST_FOLIAGE_BANK3 + 0x4E0u, 0.0f);
    guest_store_f32(TEST_FOLIAGE_BANK3 + 0x4E4u, 0.0f);
    guest_store_f32(TEST_FOLIAGE_BANK3 + 0x4E8u, 1.0f);
    guest_store_f32(TEST_FOLIAGE_BANK4 + 0xC0u + 0u, 1.0f);
    guest_store_f32(TEST_FOLIAGE_BANK4 + 0xC0u + 20u, 1.0f);
    guest_store_f32(TEST_FOLIAGE_BANK4 + 0xC0u + 40u, 1.0f);
    guest_store_f32(TEST_FOLIAGE_BANK4 + 0xC0u + 60u, 1.0f);
    guest_store_f32(TEST_FOLIAGE_BANK4 + 0x130u, 0.0f);
    guest_store_f32(TEST_FOLIAGE_BANK4 + 0x134u, 0.0f);
    guest_store_f32(TEST_FOLIAGE_BANK4 + 0x138u, 5.0f);
}

static NvnObj* obj_at(uint64_t addr) { return nvn_objtab_find(&g_objtab, addr); }

static void append_targets_views(NvnAsagiriBuffer* b, const uint64_t* colors, uint32_t n, uint64_t depth,
                                 const NvnTextureView* color_view, const NvnTextureView* depth_view) {
    NvnOpRenderTargets op;
    memset(&op, 0, sizeof op);
    op.count = n;
    for (uint32_t i = 0; i < n; i++) {
        const NvnObj* o = obj_at(colors[i]);
        op.color[i].texture = colors[i];
        op.color[i].generation = o ? o->generation : 0;
        if (color_view && i == 0) {
            op.color[i].has_view = 1;
            op.color[i].view = *color_view;
        }
    }
    if (depth) {
        const NvnObj* o = obj_at(depth);
        op.depth.texture = depth;
        op.depth.generation = o ? o->generation : 0;
        if (depth_view) {
            op.depth.has_view = 1;
            op.depth.view = *depth_view;
        }
    }
    CHECK(buffer_append(b, NVN_OP_SET_RENDER_TARGETS, &op, sizeof op, NULL, 0));
}

static void append_targets(NvnAsagiriBuffer* b, const uint64_t* colors, uint32_t n, uint64_t depth) {
    append_targets_views(b, colors, n, depth, NULL, NULL);
}

static void append_draw(NvnAsagiriBuffer* b) {
    NvnOpDraw draw;
    memset(&draw, 0, sizeof draw);
    draw.instances = 1;
    CHECK(buffer_append(b, NVN_OP_DRAW, &draw, sizeof draw, NULL, 0));
}

static void append_bind_texture(NvnAsagiriBuffer* b, uint32_t slot, uint64_t object, uint32_t native_generation,
                                uint32_t resolved) {
    const NvnOpBindTexture op = {1u, slot, 0x70000000ull + slot, 0u};
    NvnNativeBindTexture native;
    memset(&native, 0, sizeof native);
    native.header.native_version = NVN_NATIVE_VERSION;
    native.header.native_bytes = (uint32_t)sizeof native;
    native.texture = object;
    native.generation = native_generation;
    native.resolved = resolved;
    CHECK(buffer_append(b, NVN_OP_BIND_TEXTURE, &op, sizeof op, &native, sizeof native));
}

static void append_bind_uniform_stage(NvnAsagiriBuffer* b, uint32_t stage, uint32_t slot, uint64_t address,
                                      uint32_t size) {
    const NvnOpBindBuffer op = {NVN_BIND_UNIFORM, stage, slot, 0u, address, size};
    const NvnNativeBindBuffer native = {.header = {NVN_NATIVE_VERSION, sizeof native}};
    CHECK(buffer_append(b, NVN_OP_BIND_BUFFER, &op, sizeof op, &native, sizeof native));
}

static void append_bind_uniform(NvnAsagiriBuffer* b, uint32_t slot, uint64_t address, uint32_t size) {
    append_bind_uniform_stage(b, 1u, slot, address, size);
}

static void append_bind_program(NvnAsagiriBuffer* b, uint64_t program) {
    NvnOpBindProgram op;
    memset(&op, 0, sizeof op);
    op.program = program;
    op.stage_mask = 1u << NVN_PROGRAM_STAGE_FRAGMENT;
    op.program_mask = op.stage_mask;
    const uint32_t bytes = NVN_NATIVE_PROGRAM_HEADER_BYTES + NVN_NATIVE_PROGRAM_STAGE_BYTES;
    const NvnNativeBindProgram native = {.header = {NVN_NATIVE_VERSION, bytes}, .program = program,
                                         .stage_mask = op.stage_mask, .program_mask = op.program_mask,
                                         .stage_count = 1, .stages = {{.stage = NVN_PROGRAM_STAGE_FRAGMENT}}};
    CHECK(buffer_append(b, NVN_OP_BIND_PROGRAM, &op, sizeof op, &native, bytes));
}

static void append_depth_range_default(NvnAsagiriBuffer* b) {
    NvnOpDepthRange op;
    memset(&op, 0, sizeof op);
    op.depth_mode = 1u;
    float near_value = 0.0f, far_value = 1.0f;
    memcpy(&op.near_bits, &near_value, 4);
    memcpy(&op.far_bits, &far_value, 4);
    CHECK(buffer_append(b, NVN_OP_SET_DEPTH_RANGE, &op, sizeof op, NULL, 0));
}

static void append_viewport(NvnAsagiriBuffer* b) {
    const NvnOpViewport op = {0u, 0.0f, 0.0f, 64.0f, 64.0f};
    CHECK(buffer_append(b, NVN_OP_SET_VIEWPORT, &op, sizeof op, NULL, 0));
}

static void append_shadow(NvnAsagiriBuffer* b, uint64_t depth, uint64_t program) {
    append_targets(b, NULL, 0u, depth);
    append_viewport(b);
    append_depth_range_default(b);
    append_bind_program(b, program);
    append_draw(b);
}

static void append_lit_foliage_ex(NvnAsagiriBuffer* b, uint64_t program, uint32_t albedo_epoch, uint32_t shadow_epoch) {
    const uint64_t colors[1] = {TEST_SCENE};
    append_targets(b, colors, 1u, TEST_DEPTH);
    append_viewport(b);
    append_depth_range_default(b);
    append_bind_uniform_stage(b, 1u, 0u, TEST_FOLIAGE_BANK3, TEST_FOLIAGE_BANK3_SIZE);
    append_bind_uniform_stage(b, 1u, 1u, TEST_FOLIAGE_BANK4, TEST_FOLIAGE_BANK4_SIZE);
    append_bind_uniform_stage(b, 1u, 2u, TEST_FOLIAGE_BANK5, TEST_FOLIAGE_BANK5_SIZE);
    const NvnObj* normal = obj_at(TEST_NORMAL);
    append_bind_texture(b, 18u, TEST_NORMAL, normal ? normal->native_epoch : 0u, 1u);
    append_bind_texture(b, 17u, TEST_ALBEDO, albedo_epoch, 1u);
    append_bind_texture(b, 2u, TEST_SHADOW_MASK, shadow_epoch, 1u);
    append_bind_program(b, program);
    append_draw(b);
}

static void append_lit_foliage(NvnAsagiriBuffer* b, uint64_t program) {
    const NvnObj* albedo = obj_at(TEST_ALBEDO);
    const NvnObj* shadow = obj_at(TEST_SHADOW_MASK);
    append_lit_foliage_ex(b, program, albedo ? albedo->native_epoch : 0u, shadow ? shadow->native_epoch : 0u);
}

static void append_sky(NvnAsagiriBuffer* b, uint64_t program, uint64_t bank, uint32_t size) {
    append_bind_uniform_stage(b, 0u, 0u, bank, size);
    append_bind_program(b, program);
    append_draw(b);
}

static void append_composite(NvnAsagiriBuffer* b) {
    const uint64_t colors[1] = {TEST_COMPOSITE};
    append_targets(b, colors, 1u, 0u);
    const NvnObj* col = obj_at(TEST_SAMPLE_COLOR);
    const NvnObj* dep = obj_at(TEST_SAMPLE_DEPTH);
    append_bind_texture(b, 0u, TEST_SAMPLE_COLOR, col ? col->native_epoch : 0u, 1u);
    append_bind_texture(b, 1u, TEST_SAMPLE_DEPTH, dep ? dep->native_epoch : 0u, 1u);
    append_draw(b);
}

static void append_gbuffer(NvnAsagiriBuffer* b, uint64_t depth) {
    const uint64_t colors[3] = {TEST_SCENE, TEST_COMPOSITE, TEST_EXTRA};
    append_targets(b, colors, 3u, depth);
    append_draw(b);
}

static void append_lit_views(NvnAsagiriBuffer* b, uint64_t normal_generation, uint32_t normal_resolved,
                             const NvnTextureView* color_view, const NvnTextureView* depth_view) {
    const uint64_t colors[1] = {TEST_SCENE};
    append_targets_views(b, colors, 1u, TEST_DEPTH, color_view, depth_view);
    append_viewport(b);
    const NvnOpDepthRange range = {0u, 1u, 0u, 0u};
    float near_value = 0.0f, far_value = 1.0f;
    NvnOpDepthRange op = range;
    memcpy(&op.near_bits, &near_value, 4);
    memcpy(&op.far_bits, &far_value, 4);
    CHECK(buffer_append(b, NVN_OP_SET_DEPTH_RANGE, &op, sizeof op, NULL, 0));
    append_bind_uniform(b, 0u, TEST_BANK3, TEST_BANK3_SIZE);
    append_bind_uniform(b, 1u, TEST_BANK4, TEST_BANK4_SIZE);
    append_bind_uniform(b, 2u, TEST_BANK5, TEST_BANK5_SIZE);
    append_bind_texture(b, 18u, TEST_NORMAL, normal_generation, normal_resolved);
    append_bind_program(b, TEST_PROG_LIT);
    append_draw(b);
}

static void append_lit(NvnAsagiriBuffer* b, uint64_t normal_generation, uint32_t normal_resolved) {
    append_lit_views(b, normal_generation, normal_resolved, NULL, NULL);
}

static void append_post_lit(NvnAsagiriBuffer* b) {
    const uint64_t colors[2] = {TEST_SCENE, TEST_EXTRA};
    append_targets(b, colors, 2u, TEST_DEPTH);
    append_draw(b);
}

typedef struct {
    char name[64];
    uint64_t address;
    uint32_t generation;
} SyntheticOp;

static int read_synthetic_at(const NvnAsagiriBuffer* b, size_t offset, SyntheticOp* out) {
    if (!b || !out || offset + sizeof(NvnAsagiriEntryHeader) > b->used) return 0;
    NvnAsagiriEntryHeader h;
    memcpy(&h, b->data + offset, sizeof h);
    if (offset + sizeof h + h.bytes > b->used) return 0;
    const uint8_t* raw = b->data + offset + sizeof h;
    out->address = 0;
    out->generation = 0;
    out->name[0] = '\0';
    if (h.code == NVN_ASAGIRI_OP_BIND_TARGET_NAME && h.raw_bytes >= 16u) {
        uint32_t name_bytes = 0;
        memcpy(&out->address, raw, 8);
        memcpy(&out->generation, raw + 8, 4);
        memcpy(&name_bytes, raw + 12, 4);
        if (name_bytes >= sizeof out->name) name_bytes = (uint32_t)sizeof out->name - 1u;
        if (16u + name_bytes <= h.raw_bytes) {
            memcpy(out->name, raw + 16u, name_bytes);
            out->name[name_bytes] = '\0';
        }
        return h.code;
    }
    if (h.code == NVN_ASAGIRI_OP_EFFECT_POINT && h.raw_bytes >= 8u) {
        uint32_t name_bytes = 0;
        memcpy(&name_bytes, raw, 4);
        if (name_bytes >= sizeof out->name) name_bytes = (uint32_t)sizeof out->name - 1u;
        if (8u + name_bytes <= h.raw_bytes) {
            memcpy(out->name, raw + 8u, name_bytes);
            out->name[name_bytes] = '\0';
        }
        return h.code;
    }
    return (int)h.code;
}

static int count_name(const NvnAsagiriBuffer* b, const char* name, uint64_t* addr, uint32_t* gen) {
    int found = 0;
    size_t off = 0;
    while (off + sizeof(NvnAsagiriEntryHeader) <= b->used) {
        NvnAsagiriEntryHeader h;
        memcpy(&h, b->data + off, sizeof h);
        if (off + sizeof h + h.bytes > b->used) break;
        SyntheticOp op;
        const int code = read_synthetic_at(b, off, &op);
        if ((code == (int)NVN_ASAGIRI_OP_BIND_TARGET_NAME || code == (int)NVN_ASAGIRI_OP_EFFECT_POINT) &&
            strcmp(op.name, name) == 0) {
            found++;
            if (addr) *addr = op.address;
            if (gen) *gen = op.generation;
        }
        off += sizeof h + h.bytes;
    }
    return found;
}

static int count_code(const NvnAsagiriBuffer* b, uint32_t code) {
    int found = 0;
    size_t off = 0;
    while (off + sizeof(NvnAsagiriEntryHeader) <= b->used) {
        NvnAsagiriEntryHeader h;
        memcpy(&h, b->data + off, sizeof h);
        if (off + sizeof h + h.bytes > b->used) break;
        if (h.code == code) found++;
        off += sizeof h + h.bytes;
    }
    return found;
}

static void set_vulkan_handles(void) {
    memset(&g_vk, 0, sizeof g_vk);
    g_vk.dev = (VkDevice)(uintptr_t)0x5a;
    g_vk.gfx = (VkQueue)(uintptr_t)0x6b;
    g_vk.gfx_family = 7u;
    g_vk.vma = (VmaAllocator)(uintptr_t)0x77;
}

static void reset_effect_counters(void) {
    mock_effect_log_calls = 0;
    mock_effect_warn_calls = 0;
    mock_effect_last_log[0] = '\0';
    mock_effect_view_create_calls = 0;
    mock_effect_view_destroy_calls = 0;
    mock_effect_fail_view = 0;
    mock_effect_pool_create_calls = 0;
    mock_effect_pool_destroy_calls = 0;
    mock_effect_pool_reset_calls = 0;
    mock_effect_alloc_set_calls = 0;
    mock_effect_fail_set = 0;
    mock_effect_update_set_calls = 0;
    mock_effect_ubo_create_calls = 0;
    mock_effect_ubo_destroy_calls = 0;
    mock_effect_ubo_flush_calls = 0;
    mock_effect_last_alloc_pool = VK_NULL_HANDLE;
    mock_effect_image_create_calls = 0;
    mock_effect_image_destroy_calls = 0;
    mock_effect_pipeline_destroy_calls = 0;
    mock_effect_pipeline_layout_destroy_calls = 0;
    mock_effect_dsl_destroy_calls = 0;
    mock_effect_sampler_destroy_calls = 0;
    mock_effect_defer_image_calls = 0;
    mock_effect_defer_call_calls = 0;
    mock_effect_vk_cmd_calls = 0;
    mock_effect_vk_create_calls = 0;
    mock_cmd_calls = 0;
    mock_cmd_bad_cb = 0;
    mock_cmd_dispatch_calls = 0;
    mock_cmd_draw_calls = 0;
    mock_cmd_begin_rendering_calls = 0;
    mock_cmd_end_rendering_calls = 0;
    mock_cmd_barrier_calls = 0;
    mock_barrier_count = 0;
    mock_cmd_clear_depth_calls = 0;
    mock_cmd_clear_depth_image = VK_NULL_HANDLE;
    mock_cmd_clear_depth_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    mock_cmd_clear_depth_value = 0.0f;
    mock_cmd_clear_depth_aspect = 0;
    memset(test_barrier_src_stages, 0, sizeof test_barrier_src_stages);
    memset(test_barrier_src_access, 0, sizeof test_barrier_src_access);
    memset(mock_begin_render_barrier_counts, 0, sizeof mock_begin_render_barrier_counts);
    mock_begin_render_seq = 0;
    mock_cmd_last_push_size = 0;
    memset(mock_cmd_last_push, 0, sizeof mock_cmd_last_push);
    mock_legacy_rec_calls = 0;
    mock_vk_lock_calls = 0;
    mock_vk_unlock_calls = 0;
    mock_pm_exclusive_calls = 0;
    mock_pm_shared_calls = 0;
    mock_pm_lock_pointer_count = 0;
    mock_pm_lock_depth = 0;
    mock_pm_shared_depth = 0;
    mock_alloc_calls = 0;
    mock_fail_alloc_at = 0;
    mock_effect_submit_result = ASAGIRI_RESULT_OK;
    mock_effect_submit_hook = NULL;
    mock_effect_code_hook = NULL;
    test_program_hash_count = 0;
    memset(test_program_hashes, 0, sizeof test_program_hashes);
}

static void reset_all_effects(void) {
    asagiri_effects_shutdown();
    reset_effect_counters();
    memset(&g_settings, 0, sizeof g_settings);
    g_settings.ambient_occlusion = AO_MODE_XEGTAO;
    g_settings.ao_strength = 1.0f;
    g_settings.ao_radius = 1.0f;
    g_settings.ao_quality = 0;
    g_settings.ao_resolution = 0;
    g_settings.ao_debug_view = 0;
    g_asagiri_effects_prelit_override = 1;
}

static void build_full_frame(NvnAsagiriBuffer* buffers, int include_composite, int include_gbuffer,
                             uint64_t gbuffer_depth) {
    memset(buffers, 0, 4u * sizeof *buffers);
    if (include_composite) append_composite(&buffers[0]);
    if (include_gbuffer) append_gbuffer(&buffers[1], gbuffer_depth);
    const NvnObj* normal = obj_at(TEST_NORMAL);
    append_lit(&buffers[2], normal ? normal->native_epoch : 0u, 1u);
    append_post_lit(&buffers[3]);
}

static void free_buffers(NvnAsagiriBuffer* buffers, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) buffer_free(&buffers[i]);
}

static void test_splice_positions_and_capture(void) {
    setup_objects();
    setup_guest_banks();
    reset_all_effects();
    NvnAsagiriBuffer buffers[4];
    build_full_frame(buffers, 1, 1, TEST_DEPTH);
    AsagiriEffectFrameState state;
    CHECK(asagiri_effects_prepare_submission(buffers, 4u, &state) == 1);
    const NvnObj* scene = obj_at(TEST_SCENE);
    const NvnObj* depth = obj_at(TEST_DEPTH);
    const NvnObj* normal = obj_at(TEST_NORMAL);
    uint64_t addr = 0;
    uint32_t gen = 0;
    CHECK(count_name(&buffers[2], "scene_color", &addr, &gen) == 1);
    CHECK(addr == TEST_SCENE && gen == scene->generation);
    CHECK(count_name(&buffers[2], "scene_depth", &addr, &gen) == 1);
    CHECK(addr == TEST_DEPTH && gen == depth->generation);
    CHECK(count_name(&buffers[2], "gbuffer_normal", &addr, &gen) == 1);
    CHECK(addr == TEST_NORMAL && gen == normal->generation);
    CHECK(gen != normal->native_epoch);
    CHECK(count_name(&buffers[2], "pre_lit_ao", NULL, NULL) == 1);
    CHECK(count_name(&buffers[3], "post_lit_ao", NULL, NULL) == 1);
    /* All four synthetic ops are in order, directly before the lit draw: the scene binds then the pre-lit marker. */
    int seen = 0;
    size_t off = 0;
    const char* order[4] = {"scene_color", "scene_depth", "gbuffer_normal", "pre_lit_ao"};
    while (off + sizeof(NvnAsagiriEntryHeader) <= buffers[2].used) {
        NvnAsagiriEntryHeader h;
        memcpy(&h, buffers[2].data + off, sizeof h);
        SyntheticOp op;
        const int code = read_synthetic_at(&buffers[2], off, &op);
        if (code == (int)NVN_ASAGIRI_OP_BIND_TARGET_NAME || code == (int)NVN_ASAGIRI_OP_EFFECT_POINT) {
            CHECK(seen < 4 && strcmp(op.name, order[seen]) == 0);
            seen++;
        } else if (code == (int)NVN_OP_DRAW) {
            break;
        }
        off += sizeof h + h.bytes;
    }
    CHECK(seen == 4);
    /* The post-lit marker is immediately before the post-lit draw. */
    off = 0;
    int post_before_draw = 0;
    int previous_post = 0;
    while (off + sizeof(NvnAsagiriEntryHeader) <= buffers[3].used) {
        NvnAsagiriEntryHeader h;
        memcpy(&h, buffers[3].data + off, sizeof h);
        SyntheticOp op;
        const int code = read_synthetic_at(&buffers[3], off, &op);
        if (code == (int)NVN_ASAGIRI_OP_EFFECT_POINT && strcmp(op.name, "post_lit_ao") == 0) {
            previous_post = 1;
        } else if (code == (int)NVN_OP_DRAW) {
            post_before_draw = previous_post;
            break;
        } else {
            previous_post = 0;
        }
        off += sizeof h + h.bytes;
    }
    CHECK(post_before_draw == 1);
    CHECK(state.valid == 1 && state.pre_lit == 1 && state.post_lit == 1);
    CHECK(state.scene_color_format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(state.scene_depth_format == VK_FORMAT_D24_UNORM_S8_UINT);
    CHECK(state.gbuffer_normal_format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(state.has_gbuffer_normal == 1);
    CHECK(state.fog.valid == 1);
    free_buffers(buffers, 4u);
}

static void test_layered_attachment_skips_splice(void) {
    for (int attachment = 0; attachment < 2; attachment++) {
        setup_objects();
        setup_guest_banks();
        reset_all_effects();
        NvnTextureView layered = {0};
        layered.flags = NVN_VIEW_LAYERS;
        layered.base_layer = 1u;
        layered.layer_count = 1u;
        NvnAsagiriBuffer buffers[4];
        memset(buffers, 0, sizeof buffers);
        append_composite(&buffers[0]);
        append_gbuffer(&buffers[1], TEST_DEPTH);
        const NvnObj* normal = obj_at(TEST_NORMAL);
        append_lit_views(&buffers[2], normal ? normal->native_epoch : 0u, 1u,
                         attachment == 0 ? &layered : NULL, attachment == 1 ? &layered : NULL);
        append_post_lit(&buffers[3]);
        AsagiriEffectFrameState state;
        CHECK(asagiri_effects_prepare_submission(buffers, 4u, &state) == 1);
        CHECK(state.valid == 0);
        for (int i = 0; i < 4; i++) {
            CHECK(count_code(&buffers[i], NVN_ASAGIRI_OP_BIND_TARGET_NAME) == 0);
            CHECK(count_code(&buffers[i], NVN_ASAGIRI_OP_EFFECT_POINT) == 0);
        }
        free_buffers(buffers, 4u);
    }
}

static void test_same_list_and_errors(void) {
    setup_objects();
    setup_guest_banks();
    reset_all_effects();
    NvnAsagiriBuffer buffers[2];
    memset(buffers, 0, sizeof buffers);
    append_composite(&buffers[0]);
    const uint64_t gcolors[3] = {TEST_SCENE, TEST_COMPOSITE, TEST_EXTRA};
    append_targets(&buffers[0], gcolors, 3u, TEST_DEPTH);
    append_draw(&buffers[0]);
    const NvnObj* normal = obj_at(TEST_NORMAL);
    append_lit(&buffers[1], normal ? normal->native_epoch : 0u, 1u);
    append_post_lit(&buffers[1]);
    AsagiriEffectFrameState state;
    CHECK(asagiri_effects_prepare_submission(buffers, 2u, &state) == 1);
    CHECK(count_name(&buffers[1], "pre_lit_ao", NULL, NULL) == 1);
    CHECK(count_name(&buffers[1], "post_lit_ao", NULL, NULL) == 1);
    CHECK(count_code(&buffers[1], NVN_OP_DRAW) == 2);
    /* The two markers are in one buffer: the lit block is before the first draw and the post-lit block before the
       second draw. */
    size_t scan = 0;
    int pre_before_draw = 0, post_before_draw = 0, draws = 0, last_was_pre = 0, last_was_post = 0;
    while (scan + sizeof(NvnAsagiriEntryHeader) <= buffers[1].used) {
        NvnAsagiriEntryHeader h;
        memcpy(&h, buffers[1].data + scan, sizeof h);
        SyntheticOp op;
        const int code = read_synthetic_at(&buffers[1], scan, &op);
        if (code == (int)NVN_ASAGIRI_OP_EFFECT_POINT && strcmp(op.name, "pre_lit_ao") == 0) last_was_pre = 1;
        else if (code == (int)NVN_ASAGIRI_OP_EFFECT_POINT && strcmp(op.name, "post_lit_ao") == 0) last_was_post = 1;
        else if (code == (int)NVN_OP_DRAW) {
            if (draws == 0) pre_before_draw = last_was_pre;
            if (draws == 1) post_before_draw = last_was_post;
            draws++;
            last_was_pre = last_was_post = 0;
        }
        scan += sizeof h + h.bytes;
    }
    CHECK(draws == 2 && pre_before_draw == 1 && post_before_draw == 1);
    free_buffers(buffers, 2u);

    /* Missing G-buffer: composite and lit/post draws, no G-buffer draw, no markers, no fallback. */
    reset_all_effects();
    setup_objects();
    setup_guest_banks();
    NvnAsagiriBuffer missing[4];
    build_full_frame(missing, 1, 0, TEST_DEPTH);
    const size_t lengths_before[4] = {missing[0].used, missing[1].used, missing[2].used, missing[3].used};
    uint8_t* copies[4] = {NULL, NULL, NULL, NULL};
    for (int i = 0; i < 4; i++) {
        copies[i] = malloc(missing[i].used ? missing[i].used : 1u);
        if (missing[i].used) memcpy(copies[i], missing[i].data, missing[i].used);
    }
    CHECK(asagiri_effects_prepare_submission(missing, 4u, &state) == 1);
    for (int i = 0; i < 4; i++) {
        CHECK(missing[i].used == lengths_before[i]);
        if (missing[i].used) CHECK(memcmp(missing[i].data, copies[i], missing[i].used) == 0);
        free(copies[i]);
    }
    for (int i = 0; i < 4; i++) {
        CHECK(count_code(&missing[i], NVN_ASAGIRI_OP_BIND_TARGET_NAME) == 0);
        CHECK(count_code(&missing[i], NVN_ASAGIRI_OP_EFFECT_POINT) == 0);
    }
    CHECK(nvn_asagiri_fallen_back() == 0);
    free_buffers(missing, 4u);

    /* Stale native bind texture: no gbuffer_normal bind, the scene binds and pre-lit still go out, one warning. */
    reset_all_effects();
    setup_objects();
    setup_guest_banks();
    NvnAsagiriBuffer rebuilt[4];
    memset(rebuilt, 0, sizeof rebuilt);
    append_composite(&rebuilt[0]);
    append_gbuffer(&rebuilt[1], TEST_DEPTH);
    const NvnObj* normal_now = obj_at(TEST_NORMAL);
    append_lit(&rebuilt[2], normal_now ? normal_now->native_epoch + 100u : 0u, 1u);
    append_post_lit(&rebuilt[3]);
    mock_effect_warn_calls = 0;
    mock_effect_log_calls = 0;
    CHECK(asagiri_effects_prepare_submission(rebuilt, 4u, &state) == 1);
    CHECK(count_name(&rebuilt[2], "gbuffer_normal", NULL, NULL) == 0);
    CHECK(count_name(&rebuilt[2], "scene_color", NULL, NULL) == 1);
    CHECK(count_name(&rebuilt[2], "scene_depth", NULL, NULL) == 1);
    CHECK(count_name(&rebuilt[2], "pre_lit_ao", NULL, NULL) == 1);
    CHECK(mock_effect_warn_calls == 1);
    CHECK(strstr(mock_effect_last_log, "gbuffer_normal") != NULL);
    CHECK(nvn_asagiri_fallen_back() == 0);
    free_buffers(rebuilt, 4u);

    /* OOM in the emit helpers: buffers stay unmodified, one warning, no fallback. */
    reset_all_effects();
    setup_objects();
    setup_guest_banks();
    NvnAsagiriBuffer oom[4];
    build_full_frame(oom, 1, 1, TEST_DEPTH);
    uint8_t* oom_copy[4];
    size_t oom_len[4];
    for (int i = 0; i < 4; i++) {
        oom_len[i] = oom[i].used;
        oom_copy[i] = malloc(oom_len[i] ? oom_len[i] : 1u);
        if (oom_len[i]) memcpy(oom_copy[i], oom[i].data, oom_len[i]);
    }
    mock_alloc_calls = 0;
    mock_fail_alloc_at = 1;
    mock_effect_warn_calls = 0;
    CHECK(asagiri_effects_prepare_submission(oom, 4u, &state) == 0);
    CHECK(mock_effect_warn_calls == 1);
    for (int i = 0; i < 4; i++) {
        CHECK(oom[i].used == oom_len[i]);
        if (oom_len[i]) CHECK(memcmp(oom[i].data, oom_copy[i], oom_len[i]) == 0);
        free(oom_copy[i]);
    }
    CHECK(nvn_asagiri_fallen_back() == 0);
    free_buffers(oom, 4u);
}

static void test_composite_learning(void) {
    reset_all_effects();
    setup_objects();
    setup_guest_banks();
    /* No composite ever seen: no binds, no markers, one log line. */
    NvnAsagiriBuffer none[3];
    memset(none, 0, sizeof none);
    const uint64_t colors[3] = {TEST_SCENE, TEST_COMPOSITE, TEST_EXTRA};
    append_targets(&none[0], colors, 3u, TEST_DEPTH);
    append_draw(&none[0]);
    const NvnObj* normal = obj_at(TEST_NORMAL);
    append_lit(&none[1], normal ? normal->native_epoch : 0u, 1u);
    append_post_lit(&none[2]);
    AsagiriEffectFrameState state;
    mock_effect_log_calls = 0;
    mock_effect_warn_calls = 0;
    CHECK(asagiri_effects_prepare_submission(none, 3u, &state) == 1);
    CHECK(mock_effect_warn_calls == 1);
    CHECK(strstr(mock_effect_last_log, "composite") != NULL);
    for (int i = 0; i < 3; i++) {
        CHECK(count_code(&none[i], NVN_ASAGIRI_OP_BIND_TARGET_NAME) == 0);
        CHECK(count_code(&none[i], NVN_ASAGIRI_OP_EFFECT_POINT) == 0);
    }
    free_buffers(none, 3u);

    /* Composite-only submission learns the scene depth. */
    NvnAsagiriBuffer learn[1];
    memset(learn, 0, sizeof learn);
    append_composite(&learn[0]);
    CHECK(asagiri_effects_prepare_submission(learn, 1u, &state) == 1);
    CHECK(state.valid == 0);
    free_buffers(learn, 1u);

    /* Wrong depth does not match the learned G-buffer depth. */
    NvnAsagiriBuffer wrong[3];
    memset(wrong, 0, sizeof wrong);
    append_gbuffer(&wrong[0], TEST_OTHER_DEPTH);
    append_lit(&wrong[1], normal ? normal->native_epoch : 0u, 1u);
    append_post_lit(&wrong[2]);
    CHECK(asagiri_effects_prepare_submission(wrong, 3u, &state) == 1);
    CHECK(state.valid == 0);
    CHECK(count_name(&wrong[1], "pre_lit_ao", NULL, NULL) == 0);
    free_buffers(wrong, 3u);

    /* The learned depth matches the G-buffer and enables the splice in a later frame without its composite. */
    NvnAsagiriBuffer good[3];
    memset(good, 0, sizeof good);
    append_gbuffer(&good[0], TEST_DEPTH);
    append_lit(&good[1], normal ? normal->native_epoch : 0u, 1u);
    append_post_lit(&good[2]);
    CHECK(asagiri_effects_prepare_submission(good, 3u, &state) == 1);
    CHECK(state.valid == 1);
    CHECK(count_name(&good[1], "pre_lit_ao", NULL, NULL) == 1);
    CHECK(count_name(&good[2], "post_lit_ao", NULL, NULL) == 1);
    free_buffers(good, 3u);
}

static VkImageLayout last_layout_for(VkImage image) {
    VkImageLayout last = VK_IMAGE_LAYOUT_UNDEFINED;
    int seen = 0;
    for (int i = 0; i < mock_barrier_count; i++) {
        if (mock_barrier_images[i] == image) {
            last = mock_barrier_new_layouts[i];
            seen = 1;
        }
    }
    return seen ? last : (VkImageLayout)-1;
}

static void reset_global_ao(void) {
    memset(&g_ao, 0, sizeof g_ao);
    g_ao.support = 1;
    g_ao.pipes.apply_format = VK_FORMAT_UNDEFINED;
}

static void fill_targets(asagiri_target targets[3], uint32_t w, uint32_t h) {
    static const char* const names[3] = {"scene_color", "scene_depth", "gbuffer_normal"};
    for (int i = 0; i < 3; i++) {
        targets[i] = (asagiri_target){.size = (uint32_t)sizeof(asagiri_target),
                                      .version = ASAGIRI_INTERFACE_VERSION,
                                      .name = names[i],
                                      .image = 0xa001u + (uint64_t)i,
                                      .layout = (uint32_t)VK_IMAGE_LAYOUT_GENERAL,
                                      .width = w,
                                      .height = h};
    }
}

static int barrier_levels_for(VkImage img, uint32_t want, int* seen) {
    int ok = 1, n = 0;
    for (int i = 0; i < mock_barrier_count; i++) {
        if (mock_barrier_images[i] != img) continue;
        n++;
        if (mock_barrier_level_counts[i] != want) ok = 0;
    }
    if (seen) *seen = n;
    return ok;
}
static AsagiriEffectFrameState make_ao_state(void) {
    AsagiriEffectFrameState st;
    memset(&st, 0, sizeof st);
    st.valid = 1;
    st.scene_color_format = VK_FORMAT_R8G8B8A8_UNORM;
    st.scene_depth_format = VK_FORMAT_D32_SFLOAT;
    st.gbuffer_normal_format = VK_FORMAT_R8G8B8A8_UNORM;
    st.scene_width = st.scene_height = 64u;
    st.depth_width = st.depth_height = 64u;
    st.normal_width = st.normal_height = 64u;
    st.has_gbuffer_normal = 1;
    st.has_projection = 1;
    st.has_viewport = 1;
    st.has_depth_range = 1;
    st.projection[0] = 1.0f;
    st.projection[5] = 1.0f;
    st.projection[10] = 1.0f;
    st.projection[11] = -1.0f;
    st.projection[14] = 1.0f;
    st.viewport[2] = 64.0f;
    st.viewport[3] = 64.0f;
    st.depth_translate = 0.0f;
    st.depth_scale = 1.0f;
    st.fog.valid = 1;
    st.fog.b1 = 0.5f;
    st.normal.valid = 1;
    st.normal.scale = 1.0f;
    st.normal.view[0] = 1.0f;
    st.normal.view[4] = 1.0f;
    st.normal.view[8] = 1.0f;
    return st;
}

static int find_barrier(VkImage image, VkImageLayout from, VkImageLayout to, int* out_index) {
    for (int i = 0; i < mock_barrier_count; i++) {
        if (mock_barrier_images[i] == image && mock_barrier_old_layouts[i] == from &&
            mock_barrier_new_layouts[i] == to) {
            if (out_index) *out_index = i;
            return 1;
        }
    }
    return 0;
}

static int no_forbidden_lock(void) {
    for (int i = 0; i < mock_pm_lock_pointer_count; i++) {
        const PMutex* p = mock_pm_lock_pointers[i];
        if (p == &mock_lists_lock || p == &g_objs_lock || p == &g_asagiri_in_flight_lock) return 0;
    }
    return mock_pm_shared_calls == 0;
}

static void test_ao_direct_barriers(void) {
    static const VkFormat depth_formats[3] = {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT,
                                              VK_FORMAT_D32_SFLOAT_S8_UINT};
    for (int f = 0; f < 3; f++) {
        reset_all_effects();
        reset_global_ao();
        g_settings.ambient_occlusion = AO_MODE_XEGTAO;
        g_settings.ao_strength = 1.0f;
        g_settings.ao_radius = 1.0f;
        g_asagiri_effects_prelit_override = 1;
        AsagiriEffectFrameState st = make_ao_state();
        st.scene_depth_format = depth_formats[f];
        const uint64_t token = 7001u + (uint64_t)f;
        asagiri_effects_store_frame(token, 1u, &st);
        const asagiri_vulkan_handle cb = (asagiri_vulkan_handle)(uintptr_t)(0xcb71u + (uint64_t)f);
        mock_cmd_expected_cb = (VkCommandBuffer)(uintptr_t)cb;
        asagiri_target targets[3];
        fill_targets(targets, 64u, 64u);
        reset_effect_counters();
        asagiri_cb_effect_point(NULL, "post_lit_ao", cb, targets, 3u);
        CHECK(mock_cmd_draw_calls == 1);
        int bi = -1;
        CHECK(find_barrier((VkImage)(uintptr_t)0xa002u, VK_IMAGE_LAYOUT_GENERAL,
                           VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, &bi));
        if (bi >= 0) {
            const VkImageAspectFlags want =
                f == 0 ? VK_IMAGE_ASPECT_DEPTH_BIT
                       : (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
            CHECK(mock_barrier_aspects[bi] == want);
            CHECK(mock_barrier_dst_stages[bi] ==
                  (VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT));
            CHECK(mock_barrier_dst_access[bi] == VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        }
        int depth_views = 0;
        for (int i = 0; i < mock_effect_view_create_calls && i < (int)MOCK_EFFECT_VIEW_HISTORY_MAX; i++) {
            if (mock_effect_view_images[i] != (VkImage)(uintptr_t)0xa002u) continue;
            depth_views++;
            CHECK(mock_effect_view_aspects[i] == VK_IMAGE_ASPECT_DEPTH_BIT);
        }
        CHECK(depth_views == 1);
        int ci = -1;
        CHECK(find_barrier((VkImage)(uintptr_t)0xa001u, VK_IMAGE_LAYOUT_GENERAL,
                           VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, &ci));
        if (ci >= 0) {
            CHECK(mock_barrier_dst_stages[ci] == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
            CHECK(mock_barrier_dst_access[ci] ==
                  (VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT));
        }
        asagiri_effects_retire_submission(token);
    }
}

static VkResult mock_failed_wait_result = VK_SUCCESS;
static int mock_failed_wait_calls, mock_failed_wait_before_destroy;

static VkResult mock_failed_submit_wait(VkDevice dev, uint32_t count, const VkFence* fences, VkBool32 all,
                                        uint64_t timeout) {
    mock_failed_wait_calls++;
    if (mock_effect_view_destroy_calls == 0 && mock_effect_image_destroy_calls == 0 &&
        mock_effect_pipeline_destroy_calls == 0 && mock_effect_sampler_destroy_calls == 0 &&
        mock_effect_pool_reset_calls == 0)
        mock_failed_wait_before_destroy = 1;
    if (mock_failed_wait_result != VK_SUCCESS) return mock_failed_wait_result;
    return mock_vkWaitForFences(dev, count, fences, all, timeout);
}

static int mock_failed_submit_queue;
static void failed_submit_effects(const asagiri_submission* submission) {
    if (!submission) return;
    const AsagiriEffectFrameState st = make_ao_state();
    asagiri_effects_store_frame(submission->sync_token, submission->frame_number, &st);
    const asagiri_vulkan_handle cb = (asagiri_vulkan_handle)(uintptr_t)0xcb91u;
    mock_cmd_expected_cb = (VkCommandBuffer)(uintptr_t)cb;
    asagiri_target targets[3];
    fill_targets(targets, 64u, 64u);
    asagiri_cb_effect_point(NULL, "post_lit_ao", cb, targets, 3u);
    if (mock_failed_submit_queue)
        asagiri_cb_command_buffers_ready(NULL, submission->sync_token, NULL, 0u);
}

static void test_failed_submit_retire_after_wait(void) {
    reset_all_effects();
    reset_global_ao();
    g_nvn_asagiri_native = 1;
    __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_asagiri_shutting_down, 0, __ATOMIC_SEQ_CST);
    CHECK(nvn_asagiri_start() == 1);
    CHECK(nvn_asagiri_active() == 1);
    g_settings.ambient_occlusion = AO_MODE_XEGTAO;
    g_settings.ao_strength = 1.0f;
    g_settings.ao_radius = 1.0f;
    g_asagiri_effects_prelit_override = 1;
    const uint64_t handles[1] = {0x8801u};
    const PFN_vkWaitForFences saved_wait = vkWaitForFences;
    vkWaitForFences = mock_failed_submit_wait;
    AsagiriEffectCtx* ctx = asagiri_effects_ctx();

    /* Queued failed submit: the completion wait runs before the slot resources are destroyed. */
    reset_effect_counters();
    mock_fences_waited = 0;
    mock_fences_destroyed = 0;
    mock_effect_submit_result = ASAGIRI_RESULT_OUT_OF_MEMORY;
    mock_effect_submit_hook = failed_submit_effects;
    mock_failed_submit_queue = 1;
    mock_failed_wait_result = VK_SUCCESS;
    mock_failed_wait_calls = 0;
    mock_failed_wait_before_destroy = 0;
    CHECK(nvn_asagiri_submit_frame(handles, 1u, 0) == 0);
    CHECK(mock_failed_wait_calls == 1 && mock_failed_wait_before_destroy == 1);
    CHECK(mock_effect_view_destroy_calls > 0);
    CHECK(mock_effect_pool_reset_calls == 1);
    CHECK(mock_effect_image_destroy_calls == 4);
    CHECK(mock_effect_pipeline_destroy_calls == 7);
    CHECK(mock_fences_destroyed == 1);
    CHECK(ctx->slots[0].used == 0 && ctx->slots[0].ao_direct == NULL);

    /* The wait cannot confirm completion: the slot resources stay and the fence stays. */
    reset_effect_counters();
    mock_fences_waited = 0;
    mock_fences_destroyed = 0;
    mock_effect_submit_result = ASAGIRI_RESULT_OUT_OF_MEMORY;
    mock_effect_submit_hook = failed_submit_effects;
    mock_failed_submit_queue = 1;
    mock_failed_wait_result = VK_TIMEOUT;
    mock_failed_wait_calls = 0;
    mock_failed_wait_before_destroy = 0;
    CHECK(nvn_asagiri_submit_frame(handles, 1u, 0) == 0);
    CHECK(mock_failed_wait_calls == 1 && mock_failed_wait_before_destroy == 1);
    CHECK(mock_effect_view_destroy_calls == 0 && mock_effect_image_destroy_calls == 0);
    CHECK(mock_effect_pipeline_destroy_calls == 0 && mock_effect_pool_reset_calls == 0);
    CHECK(mock_fences_destroyed == 0);
    CHECK(ctx->slots[0].used == 1 && ctx->slots[0].view_count == 3);
    CHECK(ctx->slots[0].ao_direct != NULL);

    /* Unqueued failed submit: no wait, the slot retires and the fence returns to the pool. */
    reset_all_effects();
    reset_global_ao();
    g_settings.ambient_occlusion = AO_MODE_XEGTAO;
    g_settings.ao_strength = 1.0f;
    g_settings.ao_radius = 1.0f;
    g_asagiri_effects_prelit_override = 1;
    reset_effect_counters();
    mock_fences_waited = 0;
    mock_fences_destroyed = 0;
    g_asagiri_fence_pool_count = 0;
    mock_effect_submit_result = ASAGIRI_RESULT_OUT_OF_MEMORY;
    mock_effect_submit_hook = failed_submit_effects;
    mock_failed_submit_queue = 0;
    mock_failed_wait_result = VK_SUCCESS;
    mock_failed_wait_calls = 0;
    CHECK(nvn_asagiri_submit_frame(handles, 1u, 0) == 0);
    CHECK(mock_failed_wait_calls == 0 && mock_fences_destroyed == 0);
    CHECK(g_asagiri_fence_pool_count == 1);
    CHECK(mock_effect_view_destroy_calls > 0 && ctx->slots[0].used == 0);

    mock_effect_submit_hook = NULL;
    mock_effect_submit_result = ASAGIRI_RESULT_OK;
    vkWaitForFences = saved_wait;
    nvn_asagiri_shutdown();
    g_nvn_asagiri_native = 0;
}

static void test_ao_direct_and_guards(void) {
    reset_all_effects();
    reset_global_ao();
    g_settings.ambient_occlusion = AO_MODE_XEGTAO;
    g_settings.ao_strength = 1.0f;
    g_settings.ao_radius = 1.0f;
    g_settings.ao_quality = 0;
    g_settings.ao_resolution = 0;
    g_settings.ao_debug_view = 0;
    g_asagiri_effects_prelit_override = 1;
    const AsagiriEffectFrameState st = make_ao_state();
    asagiri_effects_store_frame(1001u, 1u, &st);
    const asagiri_vulkan_handle cb = (asagiri_vulkan_handle)(uintptr_t)0xcb01u;
    mock_cmd_expected_cb = (VkCommandBuffer)(uintptr_t)cb;
    asagiri_target targets[3];
    fill_targets(targets, 64u, 64u);
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_ao", cb, targets, 3u);
    CHECK(mock_cmd_calls > 0);
    CHECK(mock_cmd_bad_cb == 0);
    CHECK(mock_cmd_dispatch_calls == 7);
    CHECK(mock_cmd_draw_calls == 1);
    CHECK(mock_cmd_begin_rendering_calls == 1);
    CHECK(mock_cmd_end_rendering_calls == 1);
    CHECK(mock_legacy_rec_calls == 0);
    CHECK(mock_vk_lock_calls == 0 && mock_vk_unlock_calls == 0);
    CHECK(no_forbidden_lock());
    CHECK(mock_effect_pool_create_calls == 1);
    CHECK(mock_effect_image_create_calls == 4);
    CHECK(mock_effect_view_create_calls == 15);
    CHECK(mock_effect_ubo_create_calls == 1);
    CHECK(mock_effect_ubo_flush_calls == 2);
    CHECK(mock_effect_update_set_calls == 10);
    CHECK(mock_effect_last_view_format != VK_FORMAT_UNDEFINED);
    CHECK(mock_effect_last_view_aspect != 0);
    CHECK(last_layout_for((VkImage)(uintptr_t)0xa001u) == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(last_layout_for((VkImage)(uintptr_t)0xa002u) == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(last_layout_for((VkImage)(uintptr_t)0xa003u) == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(mock_effect_defer_image_calls == 0);
    CHECK(mock_effect_defer_call_calls == 0);
    CHECK(mock_effect_vk_cmd_calls == 0);
    /* The direct path used neither the shared AO images nor the shared AO pipelines. */
    CHECK(g_ao.pipes.prefilter == VK_NULL_HANDLE);
    CHECK(g_ao.pipes.point == VK_NULL_HANDLE);
    CHECK(g_ao.depth_mips.img == VK_NULL_HANDLE);
    CHECK(g_ao.resolved.img == VK_NULL_HANDLE);
    AsagiriEffectCtx* ctx = asagiri_effects_ctx();
    CHECK(ctx->slots[0].view_count == 3);
    CHECK(ctx->slots[0].ao_direct != NULL);
    CHECK(ctx->slots[0].recorded == 0);
    CHECK(ctx->slots[0].ao_direct->depth_mips.img != VK_NULL_HANDLE);
    CHECK(ctx->slots[0].ao_direct->depth_mips.levels == AO_DEPTH_MIPS);
    int depth_barriers = 0;
    CHECK(barrier_levels_for(ctx->slots[0].ao_direct->depth_mips.img, VK_REMAINING_MIP_LEVELS, &depth_barriers));
    CHECK(depth_barriers > 0);

    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "pre_lit_ao", cb, targets, 3u);
    CHECK(mock_cmd_calls > 0 && mock_cmd_bad_cb == 0);
    CHECK(mock_cmd_dispatch_calls == 7);
    CHECK(mock_cmd_draw_calls == 1);
    CHECK(mock_legacy_rec_calls == 0);
    CHECK(no_forbidden_lock());
    CHECK(mock_effect_image_create_calls == 1);
    CHECK(mock_effect_image_destroy_calls == 0);
    CHECK(mock_effect_view_create_calls == 2);
    CHECK(mock_effect_defer_image_calls == 0);
    CHECK(mock_effect_defer_call_calls == 0);
    CHECK(mock_effect_vk_cmd_calls == 0);
    CHECK(ctx->slots[0].view_count == 3);
    CHECK(last_layout_for((VkImage)(uintptr_t)0xa002u) == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(last_layout_for((VkImage)(uintptr_t)0xa003u) == VK_IMAGE_LAYOUT_GENERAL);
    /* The pre-lit resolve push sets the full scene area so ao_resolve.frag writes the computed AO everywhere. */
    CHECK(mock_cmd_last_push_size == sizeof(AoApplyPush));
    float area[4];
    memcpy(area, mock_cmd_last_push + 12u * sizeof(float), sizeof area);
    CHECK(area[0] == 0.0f && area[1] == 0.0f && area[2] == 64.0f && area[3] == 64.0f);
    depth_barriers = 0;
    CHECK(barrier_levels_for(ctx->slots[0].ao_direct->depth_mips.img, VK_REMAINING_MIP_LEVELS, &depth_barriers));
    CHECK(depth_barriers > 0);

    /* image == 0: no commands and one log. */
    asagiri_target zero[3];
    memcpy(zero, targets, sizeof targets);
    zero[0].image = 0;
    zero[1].image = 0;
    zero[2].image = 0;
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_ao", cb, zero, 3u);
    CHECK(mock_cmd_calls == 0);
    CHECK(mock_effect_log_calls == 1);
    /* The same zero target again is not logged again. */
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_ao", cb, zero, 3u);
    CHECK(mock_cmd_calls == 0);
    CHECK(mock_effect_log_calls == 0);

    /* Unknown point name is ignored without commands or logs. */
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_unknown", cb, targets, 3u);
    CHECK(mock_cmd_calls == 0);
    CHECK(mock_effect_log_calls == 0);
    CHECK(mock_pm_exclusive_calls == 0);

    asagiri_effects_retire_submission(1001u);
    CHECK(mock_effect_pool_reset_calls == 1);
    CHECK(ctx->slots[0].used == 0 && ctx->slots[0].recorded == 0);
    CHECK(ctx->slots[0].view_count == 0 && ctx->slots[0].ao_direct == NULL);
    CHECK(mock_effect_image_destroy_calls == 5);
    CHECK(mock_effect_view_destroy_calls == 17);
    CHECK(mock_effect_pipeline_destroy_calls == 7);
    CHECK(mock_effect_dsl_destroy_calls == 5);
    CHECK(mock_effect_pipeline_layout_destroy_calls == 5);
    CHECK(mock_effect_sampler_destroy_calls == 1);
    CHECK(mock_effect_defer_image_calls == 0);
    CHECK(mock_effect_defer_call_calls == 0);
    CHECK(mock_effect_vk_cmd_calls == 0);
}

static void test_pipelined_slots_and_slot_views(void) {
    reset_all_effects();
    reset_global_ao();
    const AsagiriEffectFrameState st_n = make_ao_state();
    asagiri_effects_store_frame(4001u, 1u, &st_n);
    const asagiri_vulkan_handle cb = (asagiri_vulkan_handle)(uintptr_t)0xcb41u;
    mock_cmd_expected_cb = (VkCommandBuffer)(uintptr_t)cb;
    asagiri_target targets[3];
    fill_targets(targets, 64u, 64u);
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_ao", cb, targets, 3u);
    AsagiriEffectCtx* ctx = asagiri_effects_ctx();
    CHECK(ctx->slots[0].used == 1 && ctx->slots[0].recorded == 0);
    CHECK(ctx->slots[0].view_count == 3);
    CHECK(ctx->slots[0].ao_direct != NULL);
    const VkDescriptorPool pool0 = mock_effect_last_alloc_pool;
    const int views0 = mock_effect_view_create_calls;
    const int images0 = mock_effect_image_create_calls;
    const int vk_create0 = mock_effect_vk_create_calls;
    const int pools0 = mock_effect_pool_create_calls;
    CHECK(pool0 != VK_NULL_HANDLE);
    CHECK(views0 == 15);
    CHECK(images0 == 4);
    CHECK(pools0 == 1);
    float push0[16];
    memcpy(push0, mock_cmd_last_push, sizeof push0);

    /* command_buffers_ready marks slot N recorded. */
    AsagiriInFlight ready;
    memset(&ready, 0, sizeof ready);
    ready.fence = (VkFence)(uintptr_t)0x1111;
    ready.sync_token = 4001u;
    pm_lock(&g_asagiri_in_flight_lock);
    ready.next = g_asagiri_in_flight;
    g_asagiri_in_flight = &ready;
    pm_unlock(&g_asagiri_in_flight_lock);
    asagiri_cb_command_buffers_ready(NULL, 4001u, NULL, 0u);
    pm_lock(&g_asagiri_in_flight_lock);
    if (g_asagiri_in_flight == &ready) {
        g_asagiri_in_flight = ready.next;
    } else {
        AsagiriInFlight* p = g_asagiri_in_flight;
        while (p && p->next != &ready) p = p->next;
        if (p) p->next = ready.next;
    }
    pm_unlock(&g_asagiri_in_flight_lock);
    CHECK(ctx->slots[0].recorded == 1);

    /* Slot N+1 is used and unrecorded; the effect point must pick it and its state and pool. */
    AsagiriEffectFrameState st_next = make_ao_state();
    st_next.has_gbuffer_normal = 0;
    st_next.normal.valid = 0;
    st_next.depth_translate = 0.5f;
    st_next.depth_scale = 0.25f;
    asagiri_effects_store_frame(4002u, 2u, &st_next);
    CHECK(ctx->slots[1].used == 1 && ctx->slots[1].recorded == 0);
    asagiri_cb_effect_point(NULL, "post_lit_ao", cb, targets, 3u);
    CHECK(ctx->slots[1].ao_direct != NULL);
    CHECK(ctx->slots[1].view_count == 2);
    CHECK(ctx->slots[0].view_count == 3);
    CHECK(mock_effect_pool_create_calls == pools0 + 1);
    CHECK(mock_effect_last_alloc_pool != pool0);
    CHECK(mock_effect_ubo_create_calls == 2);
    CHECK(mock_effect_image_create_calls == images0 + 4);
    CHECK(mock_effect_view_create_calls == views0 + 14);
    CHECK(mock_effect_vk_create_calls == vk_create0 + 18);
    float push1[16];
    memcpy(push1, mock_cmd_last_push, sizeof push1);
    CHECK(memcmp(push0, push1, sizeof push0) != 0);
    CHECK(mock_effect_defer_image_calls == 0);
    CHECK(mock_effect_defer_call_calls == 0);
    CHECK(mock_effect_vk_cmd_calls == 0);

    /* Retiring slot N destroys only slot N's views, images and pipelines and clears its recorded flag. */
    asagiri_effects_retire_submission(4001u);
    CHECK(ctx->slots[0].used == 0 && ctx->slots[0].recorded == 0);
    CHECK(ctx->slots[0].view_count == 0 && ctx->slots[0].ao_direct == NULL);
    CHECK(ctx->slots[1].used == 1 && ctx->slots[1].ao_direct != NULL);
    CHECK(ctx->slots[1].view_count == 2);
    CHECK(mock_effect_image_destroy_calls == 4);
    CHECK(mock_effect_view_destroy_calls == 15);
    CHECK(mock_effect_pipeline_destroy_calls == 7);
    CHECK(mock_effect_pool_reset_calls == 1);

    asagiri_effects_retire_submission(4002u);
    CHECK(ctx->slots[1].used == 0 && ctx->slots[1].ao_direct == NULL);
    CHECK(mock_effect_image_destroy_calls == 8);
    CHECK(mock_effect_view_destroy_calls == 29);
    CHECK(mock_effect_pipeline_destroy_calls == 14);
    CHECK(mock_effect_pool_reset_calls == 2);
    CHECK(mock_effect_defer_image_calls == 0);
    CHECK(mock_effect_defer_call_calls == 0);
    CHECK(mock_effect_vk_cmd_calls == 0);
}

static void test_direct_recreation_no_defer(void) {
    reset_all_effects();
    reset_global_ao();
    const AsagiriEffectFrameState st = make_ao_state();
    asagiri_effects_store_frame(6001u, 1u, &st);
    const asagiri_vulkan_handle cb = (asagiri_vulkan_handle)(uintptr_t)0xcb61u;
    mock_cmd_expected_cb = (VkCommandBuffer)(uintptr_t)cb;
    asagiri_target targets[3];
    fill_targets(targets, 64u, 64u);
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_ao", cb, targets, 3u);
    CHECK(mock_effect_image_create_calls == 4);
    CHECK(mock_effect_view_create_calls == 15);
    CHECK(mock_effect_vk_create_calls == 18);
    CHECK(mock_effect_defer_image_calls == 0 && mock_effect_defer_call_calls == 0 && mock_effect_vk_cmd_calls == 0);

    /* An ao_resolution change replaces the slot's AO images and retires the old ones: no destroy during the callback. */
    g_settings.ao_resolution = 1;
    asagiri_cb_effect_point(NULL, "post_lit_ao", cb, targets, 3u);
    CHECK(mock_effect_image_create_calls == 8);
    CHECK(mock_effect_image_destroy_calls == 0);
    CHECK(mock_effect_view_create_calls == 27);
    CHECK(mock_effect_view_destroy_calls == 0);
    CHECK(mock_effect_vk_create_calls == 18);
    CHECK(mock_effect_pipeline_destroy_calls == 0);
    CHECK(mock_effect_defer_image_calls == 0 && mock_effect_defer_call_calls == 0 && mock_effect_vk_cmd_calls == 0);

    /* A scene colour format change replaces the apply pipelines and retires the old ones: no destroy in the callback. */
    AsagiriEffectCtx* ctx = asagiri_effects_ctx();
    ctx->slots[0].state.scene_color_format = VK_FORMAT_B8G8R8A8_UNORM;
    asagiri_cb_effect_point(NULL, "post_lit_ao", cb, targets, 3u);
    CHECK(mock_effect_vk_create_calls == 20);
    CHECK(mock_effect_pipeline_destroy_calls == 0);
    CHECK(mock_effect_image_create_calls == 8);
    CHECK(mock_effect_image_destroy_calls == 0);
    CHECK(mock_effect_view_create_calls == 28);
    CHECK(mock_effect_view_destroy_calls == 0);
    CHECK(ctx->slots[0].view_count == 4);
    CHECK(mock_effect_defer_image_calls == 0 && mock_effect_defer_call_calls == 0 && mock_effect_vk_cmd_calls == 0);

    /* Retire destroys the active objects and the retired images, views and pipelines of the slot. */
    asagiri_effects_retire_submission(6001u);
    CHECK(mock_effect_image_destroy_calls == 8);
    CHECK(mock_effect_view_destroy_calls == 28);
    CHECK(mock_effect_pipeline_destroy_calls == 9);
    CHECK(mock_effect_pool_reset_calls == 1);
    CHECK(mock_effect_defer_image_calls == 0 && mock_effect_defer_call_calls == 0 && mock_effect_vk_cmd_calls == 0);

    /* Shutdown destroys a live slot's direct resources too. */
    reset_effect_counters();
    asagiri_effects_store_frame(6002u, 2u, &st);
    asagiri_cb_effect_point(NULL, "post_lit_ao", cb, targets, 3u);
    CHECK(mock_effect_image_create_calls == 4);
    CHECK(mock_effect_view_create_calls == 15);
    asagiri_effects_shutdown();
    CHECK(mock_effect_image_destroy_calls == 4);
    CHECK(mock_effect_view_destroy_calls == 15);
    CHECK(mock_effect_pipeline_destroy_calls == 7);
    CHECK(mock_effect_pool_destroy_calls == 1);
    CHECK(mock_effect_defer_image_calls == 0 && mock_effect_defer_call_calls == 0 && mock_effect_vk_cmd_calls == 0);
    CHECK(asagiri_effects_ctx()->slots[0].ao_direct == NULL);
    CHECK(asagiri_effects_ctx()->slots[0].used == 0);
}
static void reset_global_foliage(void) {
    memset(&g_foliage, 0, sizeof g_foliage);
    g_foliage.format = VK_FORMAT_UNDEFINED;
}

static AsagiriEffectFrameState make_foliage_state(void) {
    AsagiriEffectFrameState st;
    memset(&st, 0, sizeof st);
    st.valid = 1;
    st.scene_color_format = VK_FORMAT_R8G8B8A8_UNORM;
    st.scene_depth_format = VK_FORMAT_D32_SFLOAT;
    st.gbuffer_normal_format = VK_FORMAT_R8G8B8A8_UNORM;
    st.scene_width = st.scene_height = 64u;
    st.depth_width = st.depth_height = 64u;
    st.normal_width = st.normal_height = 64u;
    st.has_gbuffer_normal = 1;
    st.has_viewport = 1;
    st.viewport[2] = 64.0f;
    st.viewport[3] = 64.0f;
    st.foliage_lit.valid = 1;
    st.foliage_lit.albedo_format = VK_FORMAT_R8G8B8A8_UNORM;
    st.foliage_lit.normal_format = VK_FORMAT_R8G8B8A8_UNORM;
    st.foliage_lit.shadow_format = VK_FORMAT_R8G8B8A8_UNORM;
    st.foliage_lit.albedo_width = st.foliage_lit.albedo_height = 64u;
    st.foliage_lit.normal_width = st.foliage_lit.normal_height = 64u;
    st.foliage_lit.shadow_width = st.foliage_lit.shadow_height = 64u;
    st.foliage_lit.sun[2] = 1.0f;
    st.foliage_lit.colour[0] = st.foliage_lit.colour[1] = st.foliage_lit.colour[2] = 1.0f;
    st.foliage_lit.intensity = 1.0f;
    st.foliage_lit.normal_scale = 1.0f;
    st.foliage_lit.world[0] = st.foliage_lit.world[5] = 1.0f;
    st.foliage_lit.world[10] = st.foliage_lit.world[15] = 1.0f;
    st.foliage_lit.camera[2] = 5.0f;
    memcpy(st.foliage_lit.viewport, st.viewport, sizeof st.foliage_lit.viewport);
    return st;
}

static void fill_foliage_targets(asagiri_target targets[5], uint32_t w, uint32_t h) {
    static const char* const names[5] = {"scene_color", "scene_depth", "gbuffer_normal", "gbuffer_albedo",
                                         "shadow_mask"};
    for (int i = 0; i < 5; i++) {
        targets[i] = (asagiri_target){.size = (uint32_t)sizeof(asagiri_target),
                                      .version = ASAGIRI_INTERFACE_VERSION,
                                      .name = names[i],
                                      .image = 0xb001u + (uint64_t)i,
                                      .layout = (uint32_t)VK_IMAGE_LAYOUT_GENERAL,
                                      .width = w,
                                      .height = h};
    }
}

static void build_foliage_frame(NvnAsagiriBuffer* buffers, int cascades) {
    memset(buffers, 0, 5u * sizeof *buffers);
    append_composite(&buffers[0]);
    append_shadow(&buffers[1], TEST_SHADOW_MAP, TEST_PROG_SHADOW_A);
    if (cascades > 1) append_shadow(&buffers[1], TEST_SHADOW_MAP_B, TEST_PROG_SHADOW_B);
    append_bind_program(&buffers[1], 0);
    append_gbuffer(&buffers[1], TEST_DEPTH);
    append_lit_foliage(&buffers[2], TEST_PROG_LIT);
    append_post_lit(&buffers[3]);
    append_sky(&buffers[4], TEST_PROG_SKY, TEST_FOLIAGE_BANK3, TEST_FOLIAGE_BANK3_SIZE);
}

static void setup_foliage_programs(void) {
    add_program_obj(TEST_PROG_LIT, 0x100u, FOLIAGE_LIT_HASH);
    add_program_obj(TEST_PROG_SHADOW_A, 0x200u, VFOG_SHADOW_HASH_A);
    add_program_obj(TEST_PROG_SHADOW_B, 0x300u, VFOG_SHADOW_HASH_B);
    add_program_obj(TEST_PROG_SKY, 0x400u, VFOG_SKY_HASH);
}

static void check_post_marker_order(const NvnAsagiriBuffer* b, int expect_two_cascades) {
    char markers[4][64];
    int marker_count = 0;
    int pos = 0, cascade0 = -1, cascade1 = -1, vfog = -1;
    size_t off = 0;
    while (off + sizeof(NvnAsagiriEntryHeader) <= b->used) {
        NvnAsagiriEntryHeader h;
        memcpy(&h, b->data + off, sizeof h);
        SyntheticOp op;
        const int code = read_synthetic_at(b, off, &op);
        if (code == (int)NVN_OP_DRAW) break;
        if (code == (int)NVN_ASAGIRI_OP_EFFECT_POINT) {
            if (marker_count < 4) {
                snprintf(markers[marker_count], sizeof markers[marker_count], "%s", op.name);
            }
            if (strcmp(op.name, "post_lit_vfog") == 0) vfog = pos;
            marker_count++;
        } else if (code == (int)NVN_ASAGIRI_OP_BIND_TARGET_NAME) {
            if (strcmp(op.name, "shadow_cascade_0") == 0) cascade0 = pos;
            if (strcmp(op.name, "shadow_cascade_1") == 0) cascade1 = pos;
        }
        pos++;
        off += sizeof h + h.bytes;
    }
    CHECK(marker_count == 3);
    if (marker_count == 3) {
        CHECK(strcmp(markers[0], "post_lit_ao") == 0);
        CHECK(strcmp(markers[1], "post_lit_foliage") == 0);
        CHECK(strcmp(markers[2], "post_lit_vfog") == 0);
    }
    CHECK(cascade0 >= 0 && vfog >= 0 && cascade0 < vfog);
    if (expect_two_cascades) CHECK(cascade1 >= 0 && cascade1 < vfog);
    else CHECK(cascade1 < 0);
}

static void test_foliage_vfog_splice_and_direct(void) {
    for (int cascades = 1; cascades <= 2; cascades++) {
        reset_all_effects();
        g_settings.foliage_light = 1;
        g_settings.volumetric_fog = 1;
        g_settings.foliage_light_strength = 1.0f;
        g_settings.foliage_debug_view = 0;
        setup_objects();
        setup_foliage_programs();
        setup_guest_foliage_banks();
        NvnAsagiriBuffer buffers[5];
        build_foliage_frame(buffers, cascades);
        AsagiriEffectFrameState state;
        CHECK(asagiri_effects_prepare_submission(buffers, 5u, &state) == 1);
        CHECK(mock_effect_log_calls == 0);
        const NvnObj* albedo = obj_at(TEST_ALBEDO);
        const NvnObj* shadow = obj_at(TEST_SHADOW_MASK);
        const NvnObj* map_a = obj_at(TEST_SHADOW_MAP);
        const NvnObj* map_b = obj_at(TEST_SHADOW_MAP_B);
        uint64_t addr = 0;
        uint32_t gen = 0;
        CHECK(count_name(&buffers[2], "gbuffer_albedo", &addr, &gen) == 1);
        CHECK(addr == TEST_ALBEDO && gen == albedo->generation && gen != albedo->native_epoch);
        CHECK(count_name(&buffers[2], "shadow_mask", &addr, &gen) == 1);
        CHECK(addr == TEST_SHADOW_MASK && gen == shadow->generation && gen != shadow->native_epoch);
        CHECK(count_name(&buffers[2], "gbuffer_normal", &addr, &gen) == 1);
        CHECK(addr == TEST_NORMAL && gen == obj_at(TEST_NORMAL)->generation);
        CHECK(count_name(&buffers[3], "shadow_cascade_0", &addr, &gen) == 1);
        CHECK(addr == TEST_SHADOW_MAP && gen == map_a->generation);
        if (cascades > 1) {
            CHECK(count_name(&buffers[3], "shadow_cascade_1", &addr, &gen) == 1);
            CHECK(addr == TEST_SHADOW_MAP_B && gen == map_b->generation);
        } else {
            CHECK(count_name(&buffers[3], "shadow_cascade_1", NULL, NULL) == 0);
        }
        check_post_marker_order(&buffers[3], cascades > 1);
        CHECK(state.valid == 1 && state.post_lit == 1);
        CHECK(state.foliage_lit.valid == 1);
        CHECK(state.foliage_lit.albedo_format == VK_FORMAT_R8G8B8A8_UNORM);
        CHECK(state.foliage_lit.shadow_format == VK_FORMAT_R8G8B8A8_UNORM);
        CHECK(state.foliage_lit.albedo_width == 64u && state.foliage_lit.albedo_height == 64u);
        CHECK(state.foliage_lit.intensity == 2.0f);
        CHECK(state.foliage_lit.normal_scale == 1.0f);
        CHECK(state.foliage_lit.colour[1] == 0.8f);
        CHECK(state.foliage_lit.camera[2] == 5.0f);
        CHECK(state.foliage_lit.world[0] == 1.0f);
        CHECK(state.foliage_lit.sun[0] > 0.42f && state.foliage_lit.sun[0] < 0.43f);
        CHECK(state.foliage_lit.sun[2] > 0.70f && state.foliage_lit.sun[2] < 0.71f);
        CHECK(state.vfog_map[0].valid == 1 && state.vfog_map[0].object == TEST_SHADOW_MAP);
        CHECK(state.vfog_map[0].generation == map_a->generation);
        if (cascades > 1) {
            CHECK(state.vfog_map[1].valid == 1 && state.vfog_map[1].object == TEST_SHADOW_MAP_B);
            CHECK(state.vfog_map[1].generation == map_b->generation);
        } else {
            CHECK(state.vfog_map[1].valid == 0);
        }
        CHECK(state.vfog_lit.valid == 1);
        CHECK(state.vfog_lit.hash == FOLIAGE_LIT_HASH);
        CHECK(state.vfog_lit.floor_value == 0.5f);
        CHECK(state.vfog_lit.sun_intensity == 2.0f);
        CHECK(state.vfog_lit.cascade_ok == 1);
        CHECK(state.vfog_sky.valid == 1 && state.vfog_sky.sun_dir[2] == 1.0f);
        free_buffers(buffers, 5u);

        const uint64_t token = 8100u + (uint64_t)cascades;
        asagiri_effects_store_frame(token, (uint64_t)cascades, &state);
        reset_global_foliage();
        asagiri_target targets[5];
        fill_foliage_targets(targets, 64u, 64u);
        const asagiri_vulkan_handle cb = (asagiri_vulkan_handle)(uintptr_t)(0xcb21u + (uint64_t)cascades);
        mock_cmd_expected_cb = (VkCommandBuffer)(uintptr_t)cb;
        reset_effect_counters();
        asagiri_cb_effect_point(NULL, "post_lit_foliage", cb, targets, 5u);
        CHECK(mock_effect_log_calls == 0);
        CHECK(mock_cmd_draw_calls == 1);
        CHECK(mock_cmd_begin_rendering_calls == 1 && mock_cmd_end_rendering_calls == 1);
        CHECK(mock_cmd_calls > 0 && mock_cmd_bad_cb == 0);
        CHECK(mock_legacy_rec_calls == 0);
        CHECK(mock_vk_lock_calls == 0 && mock_vk_unlock_calls == 0);
        CHECK(no_forbidden_lock());
        CHECK(mock_effect_vk_cmd_calls == 0);
        CHECK(mock_effect_defer_image_calls == 0 && mock_effect_defer_call_calls == 0);
        CHECK(mock_effect_image_create_calls == 0);
        CHECK(mock_effect_view_create_calls == 5);
        CHECK(mock_effect_alloc_set_calls == 1);
        CHECK(mock_cmd_last_push_size == sizeof(FoliagePush));
        float push_sun[4];
        memcpy(push_sun, mock_cmd_last_push, sizeof push_sun);
        CHECK(push_sun[3] == 2.0f);
        CHECK(g_foliage.pipe == VK_NULL_HANDLE && g_foliage.sampler == VK_NULL_HANDLE);
        CHECK(g_foliage.dsl == VK_NULL_HANDLE && g_foliage.pl == VK_NULL_HANDLE);
        const VkImage images[5] = {(VkImage)(uintptr_t)0xb001u, (VkImage)(uintptr_t)0xb002u,
                                   (VkImage)(uintptr_t)0xb003u, (VkImage)(uintptr_t)0xb004u,
                                   (VkImage)(uintptr_t)0xb005u};
        for (int i = 0; i < 5; i++) CHECK(last_layout_for(images[i]) == VK_IMAGE_LAYOUT_GENERAL);
        int color_barrier = -1;
        CHECK(find_barrier(images[0], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                           &color_barrier));
        if (color_barrier >= 0) {
            CHECK(mock_barrier_dst_stages[color_barrier] == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
            CHECK(mock_barrier_dst_access[color_barrier] ==
                  (VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT));
        }
        CHECK(find_barrier(images[3], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, NULL));
        CHECK(find_barrier(images[0], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, NULL));
        CHECK(find_barrier(images[3], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, NULL));
        AsagiriEffectCtx* ctx = asagiri_effects_ctx();
        CHECK(ctx->slots[0].used == 1 && ctx->slots[0].foliage_direct != NULL && ctx->slots[0].ao_direct == NULL);
        reset_effect_counters();
        asagiri_effects_retire_submission(token);
        CHECK(mock_effect_pool_reset_calls == 1);
        CHECK(ctx->slots[0].used == 0 && ctx->slots[0].foliage_direct == NULL);
        CHECK(mock_effect_sampler_destroy_calls == 1);
        CHECK(mock_effect_dsl_destroy_calls == 1);
        CHECK(mock_effect_pipeline_layout_destroy_calls == 1);
        CHECK(mock_effect_pipeline_destroy_calls == 2);
        CHECK(mock_effect_image_destroy_calls == 0);
        CHECK(mock_effect_view_destroy_calls == 5);
    }
}

static void test_foliage_errors(void) {
    /* Missing scene_depth: one log, no command on cb, no fallback. */
    reset_all_effects();
    g_settings.foliage_light = 1;
    const AsagiriEffectFrameState st = make_foliage_state();
    asagiri_target all[5];
    fill_foliage_targets(all, 64u, 64u);
    const asagiri_vulkan_handle cb = (asagiri_vulkan_handle)(uintptr_t)0xcb41u;
    mock_cmd_expected_cb = (VkCommandBuffer)(uintptr_t)cb;
    asagiri_effects_store_frame(8201u, 1u, &st);
    const asagiri_target no_depth[4] = {all[0], all[2], all[3], all[4]};
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_foliage", cb, no_depth, 4u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1 && mock_effect_warn_calls == 1);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Missing gbuffer_albedo. */
    reset_all_effects();
    g_settings.foliage_light = 1;
    asagiri_effects_store_frame(8202u, 2u, &st);
    const asagiri_target no_albedo[4] = {all[0], all[1], all[2], all[4]};
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_foliage", cb, no_albedo, 4u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1 && mock_effect_warn_calls == 1);
    CHECK(strstr(mock_effect_last_log, "gbuffer_albedo") != NULL);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Missing shadow_mask. */
    reset_all_effects();
    g_settings.foliage_light = 1;
    asagiri_effects_store_frame(8203u, 3u, &st);
    const asagiri_target no_shadow[4] = {all[0], all[1], all[2], all[3]};
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_foliage", cb, no_shadow, 4u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1 && mock_effect_warn_calls == 1);
    CHECK(strstr(mock_effect_last_log, "shadow_mask") != NULL);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* image == 0: one log and no command. */
    reset_all_effects();
    g_settings.foliage_light = 1;
    asagiri_effects_store_frame(8204u, 4u, &st);
    asagiri_target zero[5];
    fill_foliage_targets(zero, 64u, 64u);
    zero[0].image = 0;
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_foliage", cb, zero, 5u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Mismatched extents: the adapter refuses before any object or command. */
    reset_all_effects();
    g_settings.foliage_light = 1;
    asagiri_effects_store_frame(8205u, 5u, &st);
    asagiri_target mismatched[5];
    fill_foliage_targets(mismatched, 64u, 64u);
    mismatched[1].width = 32u;
    mismatched[1].height = 32u;
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_foliage", cb, mismatched, 5u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1);
    CHECK(mock_effect_view_create_calls == 0 && mock_effect_alloc_set_calls == 0);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Normal target smaller than the scene: refused before any object or command. */
    reset_all_effects();
    g_settings.foliage_light = 1;
    asagiri_effects_store_frame(8206u, 6u, &st);
    asagiri_target bad_normal[5];
    fill_foliage_targets(bad_normal, 64u, 64u);
    bad_normal[2].width = 32u;
    bad_normal[2].height = 32u;
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_foliage", cb, bad_normal, 5u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1);
    CHECK(strstr(mock_effect_last_log, "normal") != NULL);
    CHECK(mock_effect_view_create_calls == 0 && mock_effect_alloc_set_calls == 0);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Two named targets share one image: refused before any barrier or command. */
    reset_all_effects();
    g_settings.foliage_light = 1;
    asagiri_effects_store_frame(8207u, 7u, &st);
    asagiri_target shared[5];
    fill_foliage_targets(shared, 64u, 64u);
    shared[4].image = shared[2].image;
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_foliage", cb, shared, 5u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1);
    CHECK(mock_cmd_barrier_calls == 0);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Absent frame state: one log, no command. */
    reset_all_effects();
    g_settings.foliage_light = 1;
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_foliage", cb, all, 5u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1 && mock_effect_warn_calls == 1);
    CHECK(strstr(mock_effect_last_log, "no captured frame state") != NULL);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Stale slot 17 bind: gbuffer_albedo omitted, one warning, other binds still go out. */
    reset_all_effects();
    g_settings.foliage_light = 1;
    g_settings.volumetric_fog = 1;
    setup_objects();
    setup_foliage_programs();
    setup_guest_foliage_banks();
    NvnAsagiriBuffer stale[5];
    memset(stale, 0, sizeof stale);
    append_composite(&stale[0]);
    append_shadow(&stale[1], TEST_SHADOW_MAP, TEST_PROG_SHADOW_A);
    append_bind_program(&stale[1], 0);
    append_gbuffer(&stale[1], TEST_DEPTH);
    const NvnObj* albedo_obj = obj_at(TEST_ALBEDO);
    const NvnObj* shadow_obj = obj_at(TEST_SHADOW_MASK);
    append_lit_foliage_ex(&stale[2], TEST_PROG_LIT, albedo_obj->native_epoch + 100u, shadow_obj->native_epoch);
    append_post_lit(&stale[3]);
    AsagiriEffectFrameState bad_state;
    mock_effect_log_calls = 0;
    mock_effect_warn_calls = 0;
    mock_effect_last_log[0] = '\0';
    CHECK(asagiri_effects_prepare_submission(stale, 4u, &bad_state) == 1);
    CHECK(count_name(&stale[2], "gbuffer_albedo", NULL, NULL) == 0);
    CHECK(count_name(&stale[2], "shadow_mask", NULL, NULL) == 1);
    CHECK(count_name(&stale[2], "gbuffer_normal", NULL, NULL) == 1);
    CHECK(count_name(&stale[2], "scene_color", NULL, NULL) == 1);
    CHECK(mock_effect_warn_calls == 1);
    CHECK(strstr(mock_effect_last_log, "gbuffer_albedo") != NULL);
    CHECK(bad_state.foliage_lit.valid == 0);
    CHECK(nvn_asagiri_fallen_back() == 0);
    free_buffers(stale, 4u);

    /* Stale slot 2 bind: shadow_mask omitted, one warning. */
    reset_all_effects();
    g_settings.foliage_light = 1;
    g_settings.volumetric_fog = 1;
    setup_objects();
    setup_foliage_programs();
    setup_guest_foliage_banks();
    NvnAsagiriBuffer stale_shadow[5];
    memset(stale_shadow, 0, sizeof stale_shadow);
    append_composite(&stale_shadow[0]);
    append_shadow(&stale_shadow[1], TEST_SHADOW_MAP, TEST_PROG_SHADOW_A);
    append_bind_program(&stale_shadow[1], 0);
    append_gbuffer(&stale_shadow[1], TEST_DEPTH);
    albedo_obj = obj_at(TEST_ALBEDO);
    shadow_obj = obj_at(TEST_SHADOW_MASK);
    append_lit_foliage_ex(&stale_shadow[2], TEST_PROG_LIT, albedo_obj->native_epoch, shadow_obj->native_epoch + 100u);
    append_post_lit(&stale_shadow[3]);
    mock_effect_log_calls = 0;
    mock_effect_warn_calls = 0;
    mock_effect_last_log[0] = '\0';
    CHECK(asagiri_effects_prepare_submission(stale_shadow, 4u, &bad_state) == 1);
    CHECK(count_name(&stale_shadow[2], "shadow_mask", NULL, NULL) == 0);
    CHECK(count_name(&stale_shadow[2], "gbuffer_albedo", NULL, NULL) == 1);
    CHECK(mock_effect_warn_calls == 1);
    CHECK(strstr(mock_effect_last_log, "shadow_mask") != NULL);
    CHECK(nvn_asagiri_fallen_back() == 0);
    free_buffers(stale_shadow, 4u);
}

static void setup_vfog_program(uint64_t hash) { add_program_obj(TEST_PROG_LIT, 0x100u, hash); }

static void guest_fill_words(uint64_t addr, uint32_t size, uint32_t word) {
    for (uint32_t i = 0; i < size; i += 4u) guest_store_u32(addr + i, word);
}

static uint8_t guest_byte_at(uint64_t addr) {
    const uint64_t off = addr - MOCK_EFFECT_GUEST_BASE;
    const uint32_t word = off / 4u < (uint64_t)MOCK_EFFECT_GUEST_WORDS ? mock_effect_guest[off / 4u] : 0u;
    return (uint8_t)(word >> (8u * (uint32_t)(off & 3u)));
}

static void append_vfog_lit(NvnAsagiriBuffer* b, uint64_t program, uint64_t bank3, uint32_t bank3_size) {
    const uint64_t colors[1] = {TEST_SCENE};
    append_targets(b, colors, 1u, TEST_DEPTH);
    append_viewport(b);
    append_depth_range_default(b);
    append_bind_uniform_stage(b, 1u, 0u, bank3, bank3_size);
    append_bind_uniform_stage(b, 1u, 1u, TEST_FOLIAGE_BANK4, TEST_FOLIAGE_BANK4_SIZE);
    append_bind_uniform_stage(b, 1u, 2u, TEST_FOLIAGE_BANK5, TEST_FOLIAGE_BANK5_SIZE);
    append_bind_program(b, program);
    append_draw(b);
}

static void build_vfog_frame(NvnAsagiriBuffer* buffers, uint64_t program, uint64_t bank3, uint32_t bank3_size) {
    memset(buffers, 0, 4u * sizeof *buffers);
    append_composite(&buffers[0]);
    append_gbuffer(&buffers[1], TEST_DEPTH);
    append_vfog_lit(&buffers[2], program, bank3, bank3_size);
    append_post_lit(&buffers[3]);
}

static void test_vfog_mute_capture_and_build(void) {
    const uint32_t bank3_size = 2400u;
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    setup_objects();
    setup_vfog_program(VFOG_LIT_HASH_A);
    memset(mock_effect_guest, 0, sizeof mock_effect_guest);
    guest_fill_words(TEST_FOLIAGE_BANK3, bank3_size, 0x5A5A5A5Au);
    guest_store_u32(TEST_FOLIAGE_BANK3 + 1020u, 0xFFFFFFFFu);
    uint8_t guest_before[2400];
    for (uint32_t i = 0; i < bank3_size; i++) guest_before[i] = guest_byte_at(TEST_FOLIAGE_BANK3 + i);
    NvnAsagiriBuffer buffers[4];
    build_vfog_frame(buffers, TEST_PROG_LIT, TEST_FOLIAGE_BANK3, bank3_size);
    AsagiriEffectFrameState state;
    CHECK(asagiri_effects_prepare_submission(buffers, 4u, &state) == 1);
    CHECK(state.vfog_lit.valid == 1);
    CHECK(state.vfog_lit.bank3_valid == 1);
    CHECK(state.vfog_lit.bank3_addr == TEST_FOLIAGE_BANK3);
    CHECK(state.vfog_lit.bank3_size == bank3_size);
    uint8_t* bytes = NULL;
    uint32_t size = 0;
    CHECK(asagiri_effects_build_vfog_mute(&state, &bytes, &size) == 1);
    CHECK(bytes != NULL && size == bank3_size);
    if (bytes && size == bank3_size) {
        for (uint32_t i = 0; i < size; i++) {
            if (i >= 1020u && i < 1024u)
                CHECK(bytes[i] == 0u);
            else
                CHECK(bytes[i] == guest_before[i]);
        }
    }
    for (uint32_t i = 0; i < bank3_size; i++)
        CHECK(guest_byte_at(TEST_FOLIAGE_BANK3 + i) == guest_before[i]);
    CHECK(mock_effect_warn_calls == 0);
    free(bytes);
    free_buffers(buffers, 4u);
}

static void test_vfog_mute_refusals(void) {
    const uint32_t bank3_size = 2400u;
    AsagiriEffectFrameState state;
    NvnAsagiriBuffer buffers[4];
    uint8_t* bytes = NULL;
    uint32_t size = 0;

    /* vfog off: the lit program is captured but the bank 3 mute metadata is not. */
    reset_all_effects();
    g_settings.volumetric_fog = 0;
    setup_objects();
    setup_vfog_program(VFOG_LIT_HASH_A);
    guest_fill_words(TEST_FOLIAGE_BANK3, bank3_size, 0x5A5A5A5Au);
    build_vfog_frame(buffers, TEST_PROG_LIT, TEST_FOLIAGE_BANK3, bank3_size);
    CHECK(asagiri_effects_prepare_submission(buffers, 4u, &state) == 1);
    CHECK(state.vfog_lit.valid == 1);
    CHECK(state.vfog_lit.bank3_valid == 0);
    CHECK(asagiri_effects_build_vfog_mute(&state, &bytes, &size) == 0);
    CHECK(bytes == NULL && size == 0);
    free_buffers(buffers, 4u);

    /* Not a lit program: the vfog inputs and the bank 3 mute metadata stay clear. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    setup_objects();
    setup_vfog_program(0x123456789ABCDEF0ull);
    guest_fill_words(TEST_FOLIAGE_BANK3, bank3_size, 0x5A5A5A5Au);
    build_vfog_frame(buffers, TEST_PROG_LIT, TEST_FOLIAGE_BANK3, bank3_size);
    CHECK(asagiri_effects_prepare_submission(buffers, 4u, &state) == 1);
    CHECK(state.vfog_lit.valid == 0);
    CHECK(state.vfog_lit.bank3_valid == 0);
    free_buffers(buffers, 4u);

    /* Bank 3 shorter than 1040 bytes: no mute metadata. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    setup_objects();
    setup_vfog_program(VFOG_LIT_HASH_A);
    guest_fill_words(TEST_FOLIAGE_BANK3, 1040u, 0x5A5A5A5Au);
    build_vfog_frame(buffers, TEST_PROG_LIT, TEST_FOLIAGE_BANK3, 1039u);
    CHECK(asagiri_effects_prepare_submission(buffers, 4u, &state) == 1);
    CHECK(state.vfog_lit.bank3_valid == 0);
    free_buffers(buffers, 4u);

    /* Host allocation failure: clean return, no warning latch change of the fallback. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    setup_objects();
    setup_vfog_program(VFOG_LIT_HASH_A);
    guest_fill_words(TEST_FOLIAGE_BANK3, bank3_size, 0x5A5A5A5Au);
    build_vfog_frame(buffers, TEST_PROG_LIT, TEST_FOLIAGE_BANK3, bank3_size);
    CHECK(asagiri_effects_prepare_submission(buffers, 4u, &state) == 1);
    CHECK(state.vfog_lit.bank3_valid == 1);
    bytes = (uint8_t*)(uintptr_t)1;
    size = 1u;
    mock_alloc_calls = 0;
    mock_fail_alloc_at = 1;
    CHECK(asagiri_effects_build_vfog_mute(&state, &bytes, &size) == 0);
    mock_fail_alloc_at = 0;
    CHECK(bytes == NULL && size == 0);
    CHECK(nvn_asagiri_fallen_back() == 0);
    free_buffers(buffers, 4u);
}

static AsagiriEffectFrameState make_vfog_state(void) {
    AsagiriEffectFrameState st;
    memset(&st, 0, sizeof st);
    st.valid = 1;
    st.vfog_on = 1;
    st.scene_color_format = VK_FORMAT_R8G8B8A8_UNORM;
    st.scene_depth_format = VK_FORMAT_D32_SFLOAT;
    st.scene_width = st.scene_height = 64u;
    st.depth_width = st.depth_height = 64u;
    st.has_viewport = 1;
    st.viewport[2] = 64.0f;
    st.viewport[3] = 64.0f;
    AsagiriEffectVfogLit* lit = &st.vfog_lit;
    lit->valid = 1;
    lit->c[0] = 0.25f;
    lit->c[1] = 0.5f;
    lit->c[2] = 0.75f;
    lit->c[3] = 0.8f;
    lit->e64[0] = 10.0f;
    lit->e64[1] = 500.0f;
    lit->e64[2] = 0.1f;
    lit->e64[3] = 0.2f;
    lit->e19[0] = 0.0f;
    lit->e19[1] = 0.0f;
    lit->e19[2] = 0.0f;
    lit->e19[3] = 1.0f;
    lit->m[0] = 1.0f;
    lit->m[5] = 1.0f;
    lit->m[10] = 1.0f;
    lit->m[15] = 1.0f;
    lit->floor_value = 0.5f;
    lit->sun_dir[2] = -1.0f;
    lit->sun_colour[0] = lit->sun_colour[1] = lit->sun_colour[2] = 1.0f;
    lit->sun_intensity = 1.0f;
    memcpy(lit->viewport, st.viewport, sizeof lit->viewport);
    return st;
}

static void fill_vfog_targets(asagiri_target targets[4], uint32_t w, uint32_t h) {
    static const char* const names[4] = {"scene_color", "scene_depth", "shadow_cascade_0", "shadow_cascade_1"};
    for (int i = 0; i < 4; i++) {
        targets[i] = (asagiri_target){.size = (uint32_t)sizeof(asagiri_target),
                                      .version = ASAGIRI_INTERFACE_VERSION,
                                      .name = names[i],
                                      .image = 0xc001u + (uint64_t)i,
                                      .layout = (uint32_t)VK_IMAGE_LAYOUT_GENERAL,
                                      .width = w,
                                      .height = h};
    }
}

static void test_vfog_mute_readiness_gates(void) {
    const uint32_t bank3_size = 2400u;
    AsagiriEffectFrameState state;
    NvnAsagiriBuffer buffers[4];
    uint8_t* bytes = NULL;
    uint32_t size = 0;

    /* Bank 3 mute metadata is set but the lit state is not valid: the mute is refused. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    setup_objects();
    setup_vfog_program(VFOG_LIT_HASH_A);
    guest_fill_words(TEST_FOLIAGE_BANK3, bank3_size, 0x5A5A5A5Au);
    build_vfog_frame(buffers, TEST_PROG_LIT, TEST_FOLIAGE_BANK3, bank3_size);
    CHECK(asagiri_effects_prepare_submission(buffers, 4u, &state) == 1);
    CHECK(state.vfog_on == 1 && state.vfog_lit.valid == 1 && state.vfog_lit.bank3_valid == 1);
    state.vfog_lit.valid = 0;
    bytes = (uint8_t*)(uintptr_t)1;
    size = 1u;
    CHECK(asagiri_effects_build_vfog_mute(&state, &bytes, &size) == 0);
    CHECK(bytes == NULL && size == 0);
    free_buffers(buffers, 4u);

    /* Store return values: invalid state and full ring are refused. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    AsagiriEffectFrameState st = make_vfog_state();
    AsagiriEffectFrameState bad = st;
    bad.valid = 0;
    CHECK(asagiri_effects_store_frame(9501u, 1u, &bad) == 0);
    CHECK(asagiri_effects_store_frame(9501u, 1u, NULL) == 0);
    CHECK(asagiri_effects_store_frame(9501u, 1u, &st) == 1);
    for (uint32_t i = 1u; i < ASAGIRI_EFFECT_RING_SLOTS; i++)
        CHECK(asagiri_effects_store_frame(9501u + i, 1u + i, &st) == 1);
    CHECK(asagiri_effects_store_frame(9600u, 99u, &st) == 0);

    /* Clearing by sync token zeroes the stored vfog_on; the direct point then skips the frame. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    CHECK(asagiri_effects_store_frame(9701u, 1u, &st) == 1);
    AsagiriEffectCtx* ctx = asagiri_effects_ctx();
    CHECK(ctx->slots[0].used == 1 && ctx->slots[0].state.vfog_on == 1);
    asagiri_effects_clear_vfog_on(9701u);
    CHECK(ctx->slots[0].state.vfog_on == 0);
    const asagiri_vulkan_handle cb = (asagiri_vulkan_handle)(uintptr_t)0xcb82u;
    mock_cmd_expected_cb = (VkCommandBuffer)(uintptr_t)cb;
    asagiri_target targets[4];
    fill_vfog_targets(targets, 64u, 64u);
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_vfog", cb, targets, 2u);
    CHECK(mock_cmd_calls == 0);
    CHECK(asagiri_effects_store_frame(9702u, 2u, &st) == 1);
    asagiri_effects_clear_vfog_on(9703u);
    CHECK(ctx->slots[1].state.vfog_on == 1);

    /* The direct-path disabled accessor reports the stored flag without a lock. */
    __atomic_store_n(&g_vfog_direct.disabled, 0, __ATOMIC_RELAXED);
    CHECK(vk_vfog_direct_disabled() == 0);
    __atomic_store_n(&g_vfog_direct.disabled, 1, __ATOMIC_RELAXED);
    CHECK(vk_vfog_direct_disabled() == 1);
    __atomic_store_n(&g_vfog_direct.disabled, 0, __ATOMIC_RELAXED);
}

static void test_vfog_direct_record_and_barriers(void) {
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    const AsagiriEffectFrameState st = make_vfog_state();
    asagiri_effects_store_frame(9001u, 1u, &st);
    const asagiri_vulkan_handle cb = (asagiri_vulkan_handle)(uintptr_t)0xcb81u;
    mock_cmd_expected_cb = (VkCommandBuffer)(uintptr_t)cb;
    asagiri_target targets[4];
    fill_vfog_targets(targets, 64u, 64u);
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_vfog", cb, targets, 2u);
    CHECK(mock_cmd_calls > 0 && mock_cmd_bad_cb == 0);
    CHECK(mock_cmd_dispatch_calls == 2);
    CHECK(mock_cmd_draw_calls == 1);
    CHECK(mock_cmd_begin_rendering_calls == 1 && mock_cmd_end_rendering_calls == 1);
    CHECK(mock_legacy_rec_calls == 0);
    CHECK(mock_vk_lock_calls == 0 && mock_vk_unlock_calls == 0);
    CHECK(no_forbidden_lock());
    CHECK(mock_effect_vk_cmd_calls == 0);
    CHECK(mock_effect_defer_image_calls == 0 && mock_effect_defer_call_calls == 0);
    CHECK(mock_effect_log_calls == 0 && mock_effect_warn_calls == 0);
    AsagiriEffectCtx* ctx = asagiri_effects_ctx();
    CHECK(ctx->slots[0].used == 1 && ctx->slots[0].recorded == 0);
    CHECK(ctx->slots[0].vfog_direct != NULL);
    CHECK(ctx->slots[0].view_count == 2);
    CHECK(ctx->slots[0].ubo_map != NULL && ctx->slots[0].ubo_used > 0);
    CHECK(mock_effect_pool_create_calls == 1 && mock_effect_alloc_set_calls == 3);
    CHECK(mock_effect_ubo_create_calls == 1 && mock_effect_ubo_flush_calls == 2);
    CHECK(mock_effect_image_create_calls == 4);
    CHECK(mock_effect_view_create_calls == 6);
    VfogInject inject;
    memcpy(&inject, ctx->slots[0].ubo_map, sizeof inject);
    CHECK(inject.c[3] == st.vfog_lit.c[3]);
    CHECK(inject.e64[0] == st.vfog_lit.e64[0] && inject.e64[1] == st.vfog_lit.e64[1]);
    CHECK(inject.settings[3] == 1.0f);
    CHECK(inject.history[0] == 0.5f);
    CHECK(inject.history[1] == 0.0f);
    const VkDeviceSize scene_off = (sizeof(VfogInject) + 255u) / 256u * 256u;
    VfogScene scene_u;
    memcpy(&scene_u, ctx->slots[0].ubo_map + scene_off, sizeof scene_u);
    CHECK(scene_u.viewport[2] == 64.0f && scene_u.viewport[3] == 64.0f);
    CHECK(scene_u.floorv[1] == 1.0f);
    CHECK(mock_cmd_last_push_size == sizeof(VfogPush));
    uint32_t mode = 0;
    memcpy(&mode, mock_cmd_last_push, sizeof mode);
    CHECK(mode == 0u);
    const VkImage color = (VkImage)(uintptr_t)0xc001u;
    const VkImage depth = (VkImage)(uintptr_t)0xc002u;
    CHECK(last_layout_for(color) == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(last_layout_for(depth) == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(find_barrier(color, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, NULL));
    CHECK(find_barrier(color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, NULL));
    int depth_use = -1;
    CHECK(find_barrier(depth, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, &depth_use));
    if (depth_use >= 0) {
        CHECK(mock_barrier_aspects[depth_use] == VK_IMAGE_ASPECT_DEPTH_BIT);
        CHECK(mock_barrier_dst_stages[depth_use] ==
              (VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT));
        CHECK(mock_barrier_dst_access[depth_use] == VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    CHECK(find_barrier(depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, NULL));
    CHECK(g_vfog_direct.density[0].img != VK_NULL_HANDLE && g_vfog_direct.density[1].img != VK_NULL_HANDLE);
    CHECK(g_vfog_direct.integrated.img != VK_NULL_HANDLE);
    CHECK(g_vfog_direct.fallback.img != VK_NULL_HANDLE && g_vfog_direct.fallback.view != VK_NULL_HANDLE);
    CHECK(g_vfog_direct.fallback.init == 1);
    CHECK(mock_cmd_clear_depth_calls == 1);
    CHECK(mock_cmd_clear_depth_image == g_vfog_direct.fallback.img);
    CHECK(mock_cmd_clear_depth_layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    CHECK(mock_cmd_clear_depth_value == 1.0f);
    CHECK(mock_cmd_clear_depth_aspect == VK_IMAGE_ASPECT_DEPTH_BIT);
    CHECK(find_barrier(g_vfog_direct.fallback.img, VK_IMAGE_LAYOUT_UNDEFINED,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, NULL));
    int fallback_use = -1;
    CHECK(find_barrier(g_vfog_direct.fallback.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, &fallback_use));
    if (fallback_use >= 0) {
        CHECK(mock_barrier_aspects[fallback_use] == VK_IMAGE_ASPECT_DEPTH_BIT);
        CHECK(mock_barrier_dst_stages[fallback_use] ==
              (VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT));
        CHECK(mock_barrier_dst_access[fallback_use] == VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    int fallback_views = 0;
    for (int i = 0; i < mock_effect_view_create_calls && i < (int)MOCK_EFFECT_VIEW_HISTORY_MAX; i++) {
        if (mock_effect_view_images[i] != g_vfog_direct.fallback.img) continue;
        fallback_views++;
        CHECK(mock_effect_view_aspects[i] == VK_IMAGE_ASPECT_DEPTH_BIT);
    }
    CHECK(fallback_views == 1);
    CHECK(g_vfog_direct.inject_frames == 1 && g_vfog_direct.cur == 0);
    CHECK(g_vfog_direct.have_history == 1);
}

static void test_vfog_direct_guards(void) {
    asagiri_target all[4];
    fill_vfog_targets(all, 64u, 64u);
    const asagiri_vulkan_handle cb = (asagiri_vulkan_handle)(uintptr_t)0xcb91u;
    mock_cmd_expected_cb = (VkCommandBuffer)(uintptr_t)cb;
    const AsagiriEffectFrameState st = make_vfog_state();

    /* Missing scene_color. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    asagiri_effects_store_frame(9201u, 1u, &st);
    const asagiri_target no_color[3] = {all[1], all[2], all[3]};
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_vfog", cb, no_color, 3u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1 && mock_effect_warn_calls == 1);
    CHECK(strstr(mock_effect_last_log, "scene_color") != NULL);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Missing scene_depth. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    asagiri_effects_store_frame(9202u, 2u, &st);
    const asagiri_target no_depth[3] = {all[0], all[2], all[3]};
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_vfog", cb, no_depth, 3u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1 && mock_effect_warn_calls == 1);
    CHECK(strstr(mock_effect_last_log, "scene_depth") != NULL);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Zero image. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    asagiri_effects_store_frame(9203u, 3u, &st);
    asagiri_target zero_image[4];
    memcpy(zero_image, all, sizeof zero_image);
    zero_image[0].image = 0;
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_vfog", cb, zero_image, 2u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1 && mock_effect_warn_calls == 1);
    CHECK(strstr(mock_effect_last_log, "no image") != NULL);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Zero extent. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    asagiri_effects_store_frame(9204u, 4u, &st);
    asagiri_target zero_extent[4];
    memcpy(zero_extent, all, sizeof zero_extent);
    zero_extent[1].width = 0;
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_vfog", cb, zero_extent, 2u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1 && mock_effect_warn_calls == 1);
    CHECK(strstr(mock_effect_last_log, "no extent") != NULL);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Mismatched extents: the record refuses before any command or object. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    asagiri_effects_store_frame(9205u, 5u, &st);
    asagiri_target mismatch[4];
    memcpy(mismatch, all, sizeof mismatch);
    mismatch[1].width = 32u;
    mismatch[1].height = 32u;
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_vfog", cb, mismatch, 2u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1 && mock_effect_warn_calls == 1);
    CHECK(mock_effect_view_create_calls == 0 && mock_effect_alloc_set_calls == 0);
    CHECK(strstr(mock_effect_last_log, "different sizes") != NULL);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Aliased images: refused before any barrier or command. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    asagiri_effects_store_frame(9206u, 6u, &st);
    asagiri_target aliased[4];
    memcpy(aliased, all, sizeof aliased);
    aliased[1].image = aliased[0].image;
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_vfog", cb, aliased, 2u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1 && mock_effect_warn_calls == 1);
    CHECK(mock_cmd_barrier_calls == 0);
    CHECK(strstr(mock_effect_last_log, "share one image") != NULL);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Frame state captured with vfog off: no command, even if the setting is now on. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    AsagiriEffectFrameState off_st = st;
    off_st.vfog_on = 0;
    asagiri_effects_store_frame(9207u, 7u, &off_st);
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_vfog", cb, all, 2u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 0 && mock_effect_warn_calls == 0);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Absent frame state: one warning and no command. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_vfog", cb, all, 2u);
    CHECK(mock_cmd_calls == 0 && mock_effect_log_calls == 1 && mock_effect_warn_calls == 1);
    CHECK(strstr(mock_effect_last_log, "no captured frame state") != NULL);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Missing shadow cascades: the fog is still recorded without the cascade flags. */
    AsagiriEffectFrameState cascade_st = st;
    cascade_st.vfog_lit.cascade_ok = 1;
    for (int i = 0; i < 2; i++) {
        cascade_st.vfog_lit.cascade_m[i][0] = 1.0f;
        cascade_st.vfog_lit.cascade_m[i][5] = 1.0f;
        cascade_st.vfog_lit.cascade_m[i][10] = 1.0f;
        cascade_st.vfog_lit.cascade_m[i][15] = 1.0f;
        cascade_st.vfog_map[i].valid = 1;
        cascade_st.vfog_map[i].format = VK_FORMAT_D32_SFLOAT;
        cascade_st.vfog_map[i].width = 64u;
        cascade_st.vfog_map[i].height = 64u;
        cascade_st.vfog_map[i].viewport[2] = 64.0f;
        cascade_st.vfog_map[i].viewport[3] = 64.0f;
        cascade_st.vfog_map[i].depth_scale = 1.0f;
    }
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    g_settings.volumetric_light = 1;
    g_settings.volumetric_light_strength = 1.0f;
    g_settings.volumetric_light_shadow = 1;
    g_settings.shadows = 1;
    asagiri_effects_store_frame(9210u, 10u, &cascade_st);
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_vfog", cb, all, 2u);
    CHECK(mock_effect_log_calls == 0 && mock_effect_warn_calls == 0);
    CHECK(mock_cmd_dispatch_calls == 2 && mock_cmd_draw_calls == 1);
    AsagiriEffectCtx* ctx = asagiri_effects_ctx();
    VfogInject inject;
    memcpy(&inject, ctx->slots[0].ubo_map, sizeof inject);
    CHECK(inject.cascade_b[3] == 0.0f);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Present cascade targets set both cascade flags and restore their layouts. */
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    g_settings.volumetric_light = 1;
    g_settings.volumetric_light_strength = 1.0f;
    g_settings.volumetric_light_shadow = 1;
    g_settings.shadows = 1;
    asagiri_effects_store_frame(9211u, 11u, &cascade_st);
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_vfog", cb, all, 4u);
    CHECK(mock_effect_log_calls == 0 && mock_effect_warn_calls == 0);
    CHECK(mock_cmd_dispatch_calls == 2 && mock_cmd_draw_calls == 1);
    ctx = asagiri_effects_ctx();
    memcpy(&inject, ctx->slots[0].ubo_map, sizeof inject);
    CHECK(inject.cascade_b[3] == (float)(VFOG_CASCADE_FLAG_MAP0 | VFOG_CASCADE_FLAG_MAP1));
    CHECK(last_layout_for((VkImage)(uintptr_t)0xc003u) == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(last_layout_for((VkImage)(uintptr_t)0xc004u) == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(nvn_asagiri_fallen_back() == 0);
}

static void test_vfog_direct_slot_retire(void) {
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    g_settings.volumetric_light = 1;
    g_settings.volumetric_light_strength = 1.0f;
    g_settings.volumetric_light_shafts = 1;
    g_settings.volumetric_light_shaft_strength = 1.0f;
    g_settings.volumetric_light_shaft_saturation = 0.5f;
    AsagiriEffectFrameState st = make_vfog_state();
    st.vfog_lit.m[11] = -1.0f;
    st.vfog_sky.valid = 1;
    st.vfog_sky.sun_dir[2] = -1.0f;
    asagiri_effects_store_frame(9301u, 1u, &st);
    asagiri_target targets[4];
    fill_vfog_targets(targets, 64u, 64u);
    const asagiri_vulkan_handle cb = (asagiri_vulkan_handle)(uintptr_t)0xcba1u;
    mock_cmd_expected_cb = (VkCommandBuffer)(uintptr_t)cb;
    reset_effect_counters();
    vkCmdPipelineBarrier2 = test_pipeline_barrier2;
    vkCmdBeginRendering = test_begin_rendering;
    asagiri_cb_effect_point(NULL, "post_lit_vfog", cb, targets, 2u);
    vkCmdPipelineBarrier2 = mock_cmd_pipeline_barrier2;
    vkCmdBeginRendering = mock_cmd_begin_rendering;
    CHECK(mock_effect_log_calls == 0 && mock_effect_warn_calls == 0);
    CHECK(mock_cmd_dispatch_calls == 3);
    CHECK(mock_cmd_draw_calls == 2);
    CHECK(mock_cmd_begin_rendering_calls == 2 && mock_cmd_end_rendering_calls == 2);
    CHECK(mock_begin_render_seq == 2);
    CHECK(mock_effect_image_create_calls == 5);
    CHECK(mock_effect_view_create_calls == 7);
    CHECK(mock_effect_alloc_set_calls == 5);
    CHECK(mock_effect_ubo_flush_calls == 2);
    AsagiriEffectCtx* ctx = asagiri_effects_ctx();
    CHECK(ctx->slots[0].vfog_direct != NULL);
    CHECK(ctx->slots[0].view_count == 2);
    CHECK(g_vfog_direct.shaft.img != VK_NULL_HANDLE);
    CHECK(g_vfog_direct.shaft_scene_w == 64u && g_vfog_direct.shaft_w == 32u);
    const VkImage color_img = (VkImage)(uintptr_t)0xc001u;
    int shaft_barrier = -1;
    for (int i = 0; i < mock_barrier_count; i++) {
        if (mock_barrier_images[i] == color_img &&
            mock_barrier_old_layouts[i] == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
            mock_barrier_new_layouts[i] == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
            shaft_barrier = i;
            CHECK(mock_barrier_aspects[i] == VK_IMAGE_ASPECT_COLOR_BIT);
            CHECK(test_barrier_src_stages[i] == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
            CHECK(test_barrier_src_access[i] == VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            CHECK(mock_barrier_dst_stages[i] == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
            CHECK(mock_barrier_dst_access[i] ==
                  (VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT));
        }
    }
    CHECK(shaft_barrier >= 0);
    if (mock_begin_render_seq == 2) {
        CHECK(shaft_barrier >= mock_begin_render_barrier_counts[0]);
        CHECK(shaft_barrier < mock_begin_render_barrier_counts[1]);
    }

    /* submission_done destroys the slot's direct objects and borrowed target views only. */
    reset_effect_counters();
    asagiri_cb_submission_done(NULL, 9301u);
    CHECK(ctx->slots[0].used == 0 && ctx->slots[0].vfog_direct == NULL);
    CHECK(ctx->slots[0].view_count == 0);
    CHECK(mock_effect_view_destroy_calls == 2);
    CHECK(mock_effect_sampler_destroy_calls == 3);
    CHECK(mock_effect_dsl_destroy_calls == 5);
    CHECK(mock_effect_pipeline_layout_destroy_calls == 5);
    CHECK(mock_effect_pipeline_destroy_calls == 5);
    CHECK(mock_effect_image_destroy_calls == 0);
    CHECK(mock_effect_defer_image_calls == 0 && mock_effect_defer_call_calls == 0);

    /* Shutdown destroys the persistent volume, shaft and fallback images and their views. */
    reset_effect_counters();
    asagiri_effects_shutdown();
    CHECK(mock_effect_image_destroy_calls == 5);
    CHECK(mock_effect_view_destroy_calls == 5);
    CHECK(g_vfog_direct.density[0].img == VK_NULL_HANDLE && g_vfog_direct.density[1].img == VK_NULL_HANDLE);
    CHECK(g_vfog_direct.integrated.img == VK_NULL_HANDLE && g_vfog_direct.shaft.img == VK_NULL_HANDLE);
    CHECK(g_vfog_direct.fallback.img == VK_NULL_HANDLE && g_vfog_direct.fallback.view == VK_NULL_HANDLE);
    CHECK(mock_effect_defer_image_calls == 0 && mock_effect_defer_call_calls == 0);
}

static void test_vfog_depth_format_views(void) {
    reset_all_effects();
    g_settings.volumetric_fog = 1;
    g_settings.volumetric_light = 1;
    g_settings.volumetric_light_strength = 1.0f;
    g_settings.volumetric_light_shadow = 1;
    g_settings.shadows = 1;
    AsagiriEffectFrameState st = make_vfog_state();
    st.scene_depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
    st.vfog_lit.cascade_ok = 1;
    for (int i = 0; i < 2; i++) {
        st.vfog_lit.cascade_m[i][0] = 1.0f;
        st.vfog_lit.cascade_m[i][5] = 1.0f;
        st.vfog_lit.cascade_m[i][10] = 1.0f;
        st.vfog_lit.cascade_m[i][15] = 1.0f;
        st.vfog_map[i].valid = 1;
        st.vfog_map[i].format = VK_FORMAT_D32_SFLOAT_S8_UINT;
        st.vfog_map[i].width = 64u;
        st.vfog_map[i].height = 64u;
        st.vfog_map[i].viewport[2] = 64.0f;
        st.vfog_map[i].viewport[3] = 64.0f;
        st.vfog_map[i].depth_scale = 1.0f;
    }
    asagiri_effects_store_frame(9401u, 1u, &st);
    const asagiri_vulkan_handle cb = (asagiri_vulkan_handle)(uintptr_t)0xcbb1u;
    mock_cmd_expected_cb = (VkCommandBuffer)(uintptr_t)cb;
    asagiri_target targets[4];
    fill_vfog_targets(targets, 64u, 64u);
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_vfog", cb, targets, 4u);
    CHECK(mock_effect_log_calls == 0 && mock_effect_warn_calls == 0);
    CHECK(mock_cmd_draw_calls == 1);
    const VkImage depths[3] = {(VkImage)(uintptr_t)0xc002u, (VkImage)(uintptr_t)0xc003u,
                               (VkImage)(uintptr_t)0xc004u};
    for (int d = 0; d < 3; d++) {
        int views = 0;
        for (int i = 0; i < mock_effect_view_create_calls && i < (int)MOCK_EFFECT_VIEW_HISTORY_MAX; i++) {
            if (mock_effect_view_images[i] != depths[d]) continue;
            views++;
            CHECK(mock_effect_view_aspects[i] == VK_IMAGE_ASPECT_DEPTH_BIT);
        }
        CHECK(views == 1);
        int bi = -1;
        CHECK(find_barrier(depths[d], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, &bi));
        if (bi >= 0)
            CHECK(mock_barrier_aspects[bi] == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT));
    }
}

static void test_vfog_setting_follows_submission(void) {
    const uint32_t bank3_size = 2400u;
    reset_all_effects();
    setup_objects();
    setup_vfog_program(VFOG_LIT_HASH_A);
    guest_fill_words(TEST_FOLIAGE_BANK3, bank3_size, 0x5A5A5A5Au);
    NvnAsagiriBuffer buffers[4];
    AsagiriEffectFrameState state;
    uint8_t* bytes = NULL;
    uint32_t size = 0;

    g_settings.volumetric_fog = 0;
    build_vfog_frame(buffers, TEST_PROG_LIT, TEST_FOLIAGE_BANK3, bank3_size);
    CHECK(asagiri_effects_prepare_submission(buffers, 4u, &state) == 1);
    CHECK(state.vfog_on == 0 && state.vfog_lit.bank3_valid == 0);
    CHECK(asagiri_effects_build_vfog_mute(&state, &bytes, &size) == 0);
    free_buffers(buffers, 4u);

    /* The next submission sees the new setting without a legacy present call. */
    g_settings.volumetric_fog = 1;
    build_vfog_frame(buffers, TEST_PROG_LIT, TEST_FOLIAGE_BANK3, bank3_size);
    CHECK(asagiri_effects_prepare_submission(buffers, 4u, &state) == 1);
    CHECK(state.vfog_on == 1 && state.vfog_lit.bank3_valid == 1 && state.post_lit == 1);
    bytes = (uint8_t*)(uintptr_t)1;
    size = 1u;
    CHECK(asagiri_effects_build_vfog_mute(&state, &bytes, &size) == 1);
    CHECK(bytes != NULL && size == bank3_size);
    free(bytes);
    free_buffers(buffers, 4u);

    g_settings.volumetric_fog = 0;
    build_vfog_frame(buffers, TEST_PROG_LIT, TEST_FOLIAGE_BANK3, bank3_size);
    CHECK(asagiri_effects_prepare_submission(buffers, 4u, &state) == 1);
    CHECK(state.vfog_on == 0 && state.vfog_lit.bank3_valid == 0);
    free_buffers(buffers, 4u);
}

static void test_prelit_dispatch_gate(void) {
    reset_all_effects();
    reset_global_ao();
    const AsagiriEffectFrameState st = make_ao_state();
    asagiri_effects_store_frame(1002u, 2u, &st);
    const asagiri_vulkan_handle cb = (asagiri_vulkan_handle)(uintptr_t)0xcb02u;
    mock_cmd_expected_cb = (VkCommandBuffer)(uintptr_t)cb;
    const asagiri_target targets[3] = {
        {.size = sizeof(asagiri_target), .version = ASAGIRI_INTERFACE_VERSION, .name = "scene_color",
         .image = 0xa001u, .layout = (uint32_t)VK_IMAGE_LAYOUT_GENERAL, .width = 64u, .height = 64u},
        {.size = sizeof(asagiri_target), .version = ASAGIRI_INTERFACE_VERSION, .name = "scene_depth",
         .image = 0xa002u, .layout = (uint32_t)VK_IMAGE_LAYOUT_GENERAL, .width = 64u, .height = 64u},
        {.size = sizeof(asagiri_target), .version = ASAGIRI_INTERFACE_VERSION, .name = "gbuffer_normal",
         .image = 0xa003u, .layout = (uint32_t)VK_IMAGE_LAYOUT_GENERAL, .width = 64u, .height = 64u}};
    const int prev_override = g_asagiri_effects_prelit_override;
    g_asagiri_effects_prelit_override = 0;
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "pre_lit_ao", cb, targets, 3u);
    CHECK(mock_cmd_calls == 0);
    g_asagiri_effects_prelit_override = prev_override;
}

static void test_submission_done_retires_slot(void) {
    reset_all_effects();
    reset_global_ao();
    const AsagiriEffectFrameState st = make_ao_state();
    asagiri_effects_store_frame(1003u, 3u, &st);
    asagiri_cb_submission_done(NULL, 1003u);
    const asagiri_vulkan_handle cb = (asagiri_vulkan_handle)(uintptr_t)0xcb03u;
    mock_cmd_expected_cb = (VkCommandBuffer)(uintptr_t)cb;
    const asagiri_target targets[3] = {
        {.size = sizeof(asagiri_target), .version = ASAGIRI_INTERFACE_VERSION, .name = "scene_color",
         .image = 0xa001u, .layout = (uint32_t)VK_IMAGE_LAYOUT_GENERAL, .width = 64u, .height = 64u},
        {.size = sizeof(asagiri_target), .version = ASAGIRI_INTERFACE_VERSION, .name = "scene_depth",
         .image = 0xa002u, .layout = (uint32_t)VK_IMAGE_LAYOUT_GENERAL, .width = 64u, .height = 64u},
        {.size = sizeof(asagiri_target), .version = ASAGIRI_INTERFACE_VERSION, .name = "gbuffer_normal",
         .image = 0xa003u, .layout = (uint32_t)VK_IMAGE_LAYOUT_GENERAL, .width = 64u, .height = 64u}};
    reset_effect_counters();
    asagiri_cb_effect_point(NULL, "post_lit_ao", cb, targets, 3u);
    CHECK(mock_cmd_calls == 0);
    CHECK(mock_effect_log_calls == 1);
    CHECK(mock_effect_warn_calls == 1);
}

/* Run the same pinned frame through both wire formats. The last bind moves when markers are
   inserted, and its native epoch deliberately differs from its object generation. */
static void test_prepare_effect_lists(void) {
    for (int mode = 0; mode < 4; mode++) {
        reset_all_effects();
        g_settings.ambient_occlusion = mode == 3 ? AO_MODE_XEGTAO : 0;
        g_settings.foliage_light = mode == 1;
        /* A stale legacy fog latch must not suppress a native fog-only submission. */
        g_vfog.setting_valid = 1;
        g_vfog.setting_on = 0;
        g_settings.volumetric_fog = mode == 2;
        g_asagiri_effects_prelit_override = 0;
        setup_objects();
        setup_foliage_programs();
        setup_guest_foliage_banks();
        NvnAsagiriBuffer source[5], scratch[5] = {0};
        build_foliage_frame(source, 2);
        const NvnObj* normal = obj_at(TEST_NORMAL);
        append_bind_texture(&source[2], 18u, TEST_NORMAL, normal->native_epoch, 1u);
        const NvnAsagiriBuffer* metas[5];
        asagiri_command_list lists[5];
        for (int typed = 0; typed <= 1; typed++) {
            for (int i = 0; i < 5; i++) {
                metas[i] = &source[i];
                lists[i] = (asagiri_command_list){.data = source[i].data, .length = source[i].used};
            }
            AsagiriEffectFrameState state = {0};
            CHECK(asagiri_prepare_lists(metas, scratch, lists, 5, &state, typed) == 5);
            CHECK(state.valid == (mode != 0));
            if (mode) {
                uint32_t gen = 0;
                CHECK(count_name(&scratch[2], "gbuffer_normal", NULL, &gen) == 1);
                CHECK(gen == normal->generation);
                CHECK(count_name(&scratch[3], "post_lit_foliage", NULL, NULL) == (mode == 1));
                CHECK(count_name(&scratch[3], "post_lit_vfog", NULL, NULL) == (mode == 2));
                CHECK(count_name(&scratch[3], "post_lit_ao", NULL, NULL) == (mode == 3));
            }
            CHECK(lists[2].data != source[2].data);
            NvnNativeBindTexture last;
            memcpy(&last, source[2].data + source[2].used - sizeof last, sizeof last);
            CHECK(last.generation == normal->native_epoch);
            if (!typed) {
                memcpy(&last, scratch[2].data + scratch[2].used - sizeof last, sizeof last);
                CHECK(last.generation == normal->generation);
            }
            for (int i = 0; i < 5; i++) {
                size_t pos = 0;
                const uint8_t* data = lists[i].data;
                while (lists[i].length - pos >= sizeof(NvnAsagiriEntryHeader)) {
                    NvnAsagiriEntryHeader h;
                    memcpy(&h, data + pos, sizeof h);
                    pos += sizeof h;
                    CHECK(h.bytes == h.raw_bytes + h.native_bytes);
                    if (h.bytes > lists[i].length - pos) { CHECK(0); break; }
                    if (h.code == NVN_OP_BIND_TEXTURE || h.code == NVN_OP_BIND_BUFFER)
                        CHECK(h.native_bytes == (typed ? 0u : sizeof(NvnNativeBindTexture)));
                    if (h.code == NVN_OP_BIND_PROGRAM)
                        CHECK(h.native_bytes == NVN_NATIVE_PROGRAM_HEADER_BYTES + NVN_NATIVE_PROGRAM_STAGE_BYTES);
                    pos += h.bytes;
                }
                CHECK(pos == lists[i].length);
            }
        }
        free_buffers(scratch, 5);
        free_buffers(source, 5);
    }
    g_vfog.setting_valid = 0;
}

static void test_typed_bind_validation(void) {
    NvnAsagiriBuffer buffer = {0};
    append_bind_uniform(&buffer, 0, TEST_BANK3, TEST_BANK3_SIZE);
    CHECK(buffer.has_bind_side && !buffer.has_texture_binds);
    const size_t length = buffer.used;
    buffer.used--;
    CHECK(!asagiri_typed_binds(&buffer));
    buffer.used = length;
    const size_t offset = length - sizeof(NvnNativeBindBuffer);
    buffer.data[offset] ^= 1u;
    CHECK(!asagiri_typed_binds(&buffer));
    buffer.data[offset] ^= 1u;
    CHECK(asagiri_typed_binds(&buffer));
    CHECK(buffer.used == offset && !buffer.has_bind_side);
    NvnOpBindBuffer op;
    memcpy(&op, buffer.data + sizeof(NvnAsagiriEntryHeader), sizeof op);
    CHECK(op.addr == TEST_BANK3 && op.size == TEST_BANK3_SIZE);
    buffer_free(&buffer);
}

static void test_ao_off_zero_overhead(void) {
    setup_objects();
    setup_guest_banks();
    reset_all_effects();
    g_settings.ambient_occlusion = 0;
    NvnAsagiriBuffer buffers[4];
    build_full_frame(buffers, 1, 1, TEST_DEPTH);
    size_t len_before[4];
    uint8_t* snap[4];
    for (int i = 0; i < 4; i++) {
        len_before[i] = buffers[i].used;
        snap[i] = malloc(len_before[i] ? len_before[i] : 1u);
        if (len_before[i]) memcpy(snap[i], buffers[i].data, len_before[i]);
    }
    reset_effect_counters();
    AsagiriEffectFrameState state;
    memset(&state, 0xA5, sizeof state);
    CHECK(asagiri_effects_prepare_submission(buffers, 4u, &state) == 1);
    CHECK(state.valid == 0);
    CHECK(mock_pm_exclusive_calls == 0 && mock_pm_shared_calls == 0);
    for (int i = 0; i < 4; i++) {
        CHECK(buffers[i].used == len_before[i]);
        if (len_before[i]) CHECK(memcmp(buffers[i].data, snap[i], len_before[i]) == 0);
        CHECK(count_code(&buffers[i], NVN_ASAGIRI_OP_BIND_TARGET_NAME) == 0);
        CHECK(count_code(&buffers[i], NVN_ASAGIRI_OP_EFFECT_POINT) == 0);
        free(snap[i]);
    }
    /* Atomic active-slot fast-skip: mark_recorded and retire_submission take zero locks when no slot is active. */
    asagiri_effects_mark_recorded(9999u);
    asagiri_effects_retire_submission(9999u);
    CHECK(mock_pm_exclusive_calls == 0 && mock_pm_shared_calls == 0);
    free_buffers(buffers, 4u);
}

/* With AO, foliage and volumetric fog off, non-neutral grading does not enable effects scanning, and wanted is 1. */
static void test_grade_wanted_with_effects_off(void) {
    reset_all_effects();
    g_settings.ambient_occlusion = AO_MODE_OFF;
    g_settings.ao_strength = 1.0f;
    g_settings.foliage_light = 0;
    g_settings.volumetric_fog = 0;
    g_settings.saturation = 1.2f;
    g_settings.contrast = 1.0f;
    g_settings.brightness = 1.0f;
    g_settings.color_temperature = 0.0f;
    CHECK(asagiri_effects_enabled() == 0);
    CHECK(asagiri_effects_grade_wanted() == 1);
    g_settings.saturation = GRADE_SATURATION_NEUTRAL;
    CHECK(asagiri_effects_grade_wanted() == 0);
}

/* Two wire slices: program and fragment uniform slot 0 in slice 0, the draw in slice 1. */
static void test_grade_scan_two_slices(void) {
    reset_all_effects();
    g_settings.saturation = 1.2f;
    g_settings.contrast = 1.0f;
    g_settings.brightness = 1.0f;
    g_settings.color_temperature = 0.0f;
    setup_objects();
    add_program_obj(TEST_PROG_COMPOSITE_A, 0x500u, TEST_COMPOSITE_HASH_A);
    NvnAsagiriBuffer first = {0}, second = {0};
    append_bind_program(&first, TEST_PROG_COMPOSITE_A);
    append_bind_uniform(&first, 0u, TEST_BANK3, TEST_BANK3_SIZE);
    append_draw(&second);
    AsagiriEffectGradeScan scan = {0};
    AsagiriEffectFrameState state = {0};
    asagiri_effects_scan_grade_slice(&scan, first.data, first.used, &state);
    asagiri_effects_scan_grade_slice(&scan, second.data, second.used, &state);
    CHECK(state.grade_valid == 1);
    CHECK(state.grade_program == TEST_PROG_COMPOSITE_A);
    CHECK(state.grade_bank3_addr == TEST_BANK3);
    CHECK(state.grade_bank3_size == TEST_BANK3_SIZE);
    CHECK(state.valid == 0);
    CHECK(scan.stopped == 0);
    buffer_free(&first);
    buffer_free(&second);
}

/* Two distinct composite programs in one submission: stop, log once and keep the first captured program. */
static void test_grade_scan_second_composite_stops(void) {
    reset_all_effects();
    g_settings.saturation = 1.2f;
    setup_objects();
    add_program_obj(TEST_PROG_COMPOSITE_A, 0x500u, TEST_COMPOSITE_HASH_A);
    add_program_obj(TEST_PROG_COMPOSITE_B, 0x600u, TEST_COMPOSITE_HASH_B);
    NvnAsagiriBuffer wire = {0};
    append_bind_program(&wire, TEST_PROG_COMPOSITE_A);
    append_bind_uniform(&wire, 0u, TEST_BANK3, TEST_BANK3_SIZE);
    append_draw(&wire);
    append_bind_program(&wire, TEST_PROG_COMPOSITE_B);
    append_bind_uniform(&wire, 0u, TEST_BANK3 + 0x10u, TEST_BANK3_SIZE);
    append_draw(&wire);
    AsagiriEffectGradeScan scan = {0};
    AsagiriEffectFrameState state = {0};
    mock_effect_log_calls = 0;
    mock_effect_warn_calls = 0;
    mock_effect_last_log[0] = '\0';
    asagiri_effects_scan_grade_slice(&scan, wire.data, wire.used, &state);
    CHECK(scan.stopped == 1);
    CHECK(state.grade_valid == 1);
    CHECK(state.grade_program == TEST_PROG_COMPOSITE_A);
    CHECK(state.grade_bank3_addr == TEST_BANK3);
    CHECK(state.grade_bank3_size == TEST_BANK3_SIZE);
    CHECK(mock_effect_warn_calls == 1);
    AsagiriEffectGradeScan scan2 = {0};
    AsagiriEffectFrameState state2 = {0};
    asagiri_effects_scan_grade_slice(&scan2, wire.data, wire.used, &state2);
    CHECK(scan2.stopped == 1 && state2.grade_program == TEST_PROG_COMPOSITE_A);
    CHECK(mock_effect_warn_calls == 1);
    buffer_free(&wire);
}

/* A non-composite program with a nonzero hash is not captured as the grade program and does not stop the scan. */
static void test_grade_scan_noncomposite_keeps_scanning(void) {
    reset_all_effects();
    g_settings.saturation = 1.2f;
    g_settings.contrast = 1.0f;
    g_settings.brightness = 1.0f;
    g_settings.color_temperature = 0.0f;
    setup_objects();
    add_program_obj(TEST_PROG_NONCOMPOSITE, 0x700u, TEST_NONCOMPOSITE_HASH);
    NvnAsagiriBuffer noncomposite = {0};
    append_bind_program(&noncomposite, TEST_PROG_NONCOMPOSITE);
    append_bind_uniform(&noncomposite, 0u, TEST_BANK3, TEST_BANK3_SIZE);
    append_draw(&noncomposite);
    AsagiriEffectGradeScan scan = {0};
    AsagiriEffectFrameState state = {0};
    mock_effect_log_calls = 0;
    mock_effect_warn_calls = 0;
    mock_effect_last_log[0] = '\0';
    asagiri_effects_scan_grade_slice(&scan, noncomposite.data, noncomposite.used, &state);
    CHECK(state.grade_valid == 0);
    CHECK(scan.stopped == 0);
    CHECK(mock_effect_warn_calls == 0);
    add_program_obj(TEST_PROG_COMPOSITE_A, 0x500u, TEST_COMPOSITE_HASH_A);
    NvnAsagiriBuffer composite = {0};
    append_bind_program(&composite, TEST_PROG_COMPOSITE_A);
    append_bind_uniform(&composite, 0u, TEST_BANK3, TEST_BANK3_SIZE);
    append_draw(&composite);
    asagiri_effects_scan_grade_slice(&scan, composite.data, composite.used, &state);
    CHECK(state.grade_valid == 1);
    CHECK(state.grade_program == TEST_PROG_COMPOSITE_A);
    CHECK(scan.stopped == 0);
    CHECK(mock_effect_warn_calls == 0);
    buffer_free(&noncomposite);
    buffer_free(&composite);
}

int main(void) {
    set_vulkan_handles();
    test_typed_bind_validation();
    test_grade_wanted_with_effects_off();
    test_grade_scan_two_slices();
    test_grade_scan_second_composite_stops();
    test_grade_scan_noncomposite_keeps_scanning();
    test_prepare_effect_lists();
    test_ao_off_zero_overhead();
    test_ao_direct_and_guards();
    test_ao_direct_barriers();
    test_splice_positions_and_capture();
    test_layered_attachment_skips_splice();
    test_same_list_and_errors();
    test_composite_learning();
    test_foliage_vfog_splice_and_direct();
    test_foliage_errors();
    test_vfog_mute_capture_and_build();
    test_vfog_mute_refusals();
    test_vfog_mute_readiness_gates();
    test_vfog_direct_record_and_barriers();
    test_vfog_direct_guards();
    test_vfog_direct_slot_retire();
    test_vfog_depth_format_views();
    test_vfog_setting_follows_submission();
    test_prelit_dispatch_gate();
    test_submission_done_retires_slot();
    test_pipelined_slots_and_slot_views();
    test_direct_recreation_no_defer();
    test_failed_submit_retire_after_wait();
    asagiri_effects_shutdown();
    nvn_objtab_free(&g_objtab);
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("nvn_asagiri_effects: ok\n");
    return 0;
}
#else
int main(void) {
    printf("nvn_asagiri_effects: SNX_HAVE_ASAGIRI is not set\n");
    return 0;
}
#endif

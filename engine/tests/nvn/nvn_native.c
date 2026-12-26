/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* Exercise the actual guest handlers and replay host without starting a device or a guest thread. */
#include "nx/gpu/gpu.h"
#include "nx/memory/mem.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

enum {
    MEMORY = 0x100, POOL_A = 0x200, POOL_B = 0x300, TEXTURE = 0x400, BUFFER = 0x500,
    CB = 0x600, STATE = 0x700, HANDLES = 0x800, STORAGE = 0x1000, TABLE = 0x3000,
    GPU_BASE = 0x400000, INDEX = 3, POOL_OFFSET = 512, BUFFER_OFFSET = 1024
};
static u8 guest[0x4000];
static GpuChannel channel;
static u32 compute_pool[3];
static const u64 table_pointer = 0xe03fd40ull;

static void query_guest(u64 addr, MemBlock* block) {
    if (addr < sizeof guest)
        *block = (MemBlock){.addr = 0, .size = sizeof guest, .perm = PERM_R | PERM_W};
    else if (addr == table_pointer)
        *block = (MemBlock){.addr = addr, .size = 8, .perm = PERM_R};
    else
        *block = (MemBlock){0};
}

static u64 guest_read64(u64 addr) {
    return addr == table_pointer ? TABLE : gr64(addr);
}

static void compute_sink(GpuChannel* ch, u32 sub, u32 method, u32 value, int last) {
    assert(ch == &channel && sub == 1 && last);
    assert(method >= 0x55d && method <= 0x55f);
    compute_pool[method - 0x55d] = value;
}

static void method_sink(GpuChannel* ch, u32 method, u32 value, int last) {
    assert(last);
    assert(ch == &channel && method < GPU_ENGINE_METHODS);
    ch->r3d[method] = value;
}

/* Fail just the resolver's first bucket allocation. All eight descriptor words must already be visible. */
static int fail_index;
static void check_descriptor(void) {
    static const u32 expected[] = {0xc6880025, 0x12345600, 0x00600004, 0x00070c88,
                                   0xe880000f, 0x80000007, 0x03000000, 0};
    for (unsigned i = 0; i < 8; i++)
        assert(gr32(STORAGE + POOL_OFFSET + INDEX * 32 + i * 4) == expected[i]);
}
static void* index_calloc(size_t count, size_t size) {
    if (!fail_index) return calloc(count, size);
    check_descriptor();
    fail_index = 0;
    return NULL;
}
#define calloc index_calloc
#include "nx/gpu/nvn/nvn_resolve.c"
#undef calloc

/* Redirect the fixed high address of the format table pointer into the small guest fixture. */
#define gr64 guest_read64
#define mem_query query_guest
#define maxwell3d_method method_sink
#define gpu_channel_method compute_sink
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include "nx/gpu/nvn/nvn_native.c"
#pragma GCC diagnostic pop
#undef gpu_channel_method
#undef maxwell3d_method
#undef mem_query
#undef gr64

static NvnNativeReplayHost host;

static u64 invoke(const char* name, u64 a, u64 b, u64 c, u64 d, u64 e) {
    CPU cpu = {.x = {a, b, c, d, e}};
    GuestFn handler = nvn_native_handler(name);
    assert(handler);
    handler(&cpu, 0);
    return cpu.x[0];
}

static void check_stencil(const NvnNativeBindStateDepthStencil* s) {
    assert(s->front_func == 1 && s->back_func == 5);
    assert(s->front_fail == 2 && s->front_zfail == 4 && s->front_zpass == 3);
    assert(s->back_fail == 6 && s->back_zfail == 8 && s->back_zpass == 7);
}

static void builders(void) {
    NvnOpBindState op = {.kind = NVN_STATE_DEPTH_STENCIL, .words = 2, .w = {0xa5, 0x87654321}};
    BindStateNativeCtx state = {&op};
    NvnNativeBindStateBlock block;
    assert(!bind_state_native_produce(&state, &block, 1));
    assert(bind_state_native_produce(&state, &block, sizeof block) == sizeof block.depth_stencil);
    check_stencil(&block.depth_stencil);
    for (u32 i = 0; i < 2; i++) {
        NvnOpRaster raster = {NVN_RASTER_DISCARD, {0x100 | i}};
        RasterNativeCtx ctx = {&raster};
        NvnNativeRasterBlock out;
        assert(!raster_native_produce(&ctx, &out, 1));
        assert(raster_native_produce(&ctx, &out, sizeof out) == sizeof out.discard);
        assert(out.discard.discard == i);
    }
}

static void resources(void) {
    MemoryPoolRec* memory = rec_get(MEMORY, NVN_OBJ_MEMORY_POOL, sizeof *memory);
    *memory = (MemoryPoolRec){.storage = STORAGE, .size = 4096, .gpu_address = GPU_BASE};
    u32 generation = nvn_objtab_find(&objs, MEMORY)->generation;
    DescriptorPoolRec* a = rec_get(POOL_A, NVN_OBJ_TEXTURE_POOL, sizeof *a);
    *a = (DescriptorPoolRec){.memory_pool = MEMORY, .count = 16, .memory_pool_generation = generation};
    DescriptorPoolRec* b = rec_get(POOL_B, NVN_OBJ_TEXTURE_POOL, sizeof *b);
    *b = *a;
    b->offset = POOL_OFFSET;

    TextureRec* t = rec_get(TEXTURE, NVN_OBJ_TEXTURE, sizeof *t);
    nvn_texture_builder_defaults(&t->builder);
    t->builder.pool = MEMORY;
    t->pool_generation = generation;
    t->builder.format = 0x25;
    t->layout = (NvnTextureLayout){.width = 16, .height = 8, .depth = 1, .levels = 1,
                                  .tile_x = 3, .tile_y = 1, .tile_z = 2, .layer_stride = 0x1000};
    t->address = 0x0412345600ull;
    gw32(TABLE + 0x25 * TEXTURE_FORMAT_RECORD_BYTES + TEXTURE_FORMAT_SEED_OFFSET, 0xc6880025);
    memset(GP(STORAGE), 0xa5, POOL_OFFSET * 2);
    /* With native recording off only the guest descriptor is written. */
    invoke("nvnTexturePoolRegisterTexture", POOL_B, INDEX, TEXTURE, 0, 0);
    check_descriptor();
    assert(!texture_index_map.used);
    memset(GP(STORAGE), 0xa5, POOL_OFFSET * 2);
    g_nvn_asagiri_native = 1;
    fail_index = 1;
    invoke("nvnTexturePoolRegisterTexture", POOL_B, INDEX, TEXTURE, 0, 0);
    assert(!fail_index);
    check_descriptor();
    u64 found;
    u32 epoch, pool_epoch = nvn_objtab_find(&objs, POOL_B)->native_epoch;
    assert(!texture_index_find(POOL_B, pool_epoch, NVN_TEXTURE_DESCRIPTOR_MODE_TEXTURE, INDEX, &found, &epoch));
    invoke("nvnTexturePoolRegisterTexture", POOL_B, INDEX, TEXTURE, 0, 0);
    assert(texture_index_find(POOL_B, pool_epoch, NVN_TEXTURE_DESCRIPTOR_MODE_TEXTURE, INDEX, &found, &epoch));
    assert(found == TEXTURE && epoch == nvn_objtab_find(&objs, TEXTURE)->native_epoch);

    assert(nvn_buffer_index_pool_set(&buffer_index_map, MEMORY, generation, GPU_BASE, memory->size));
    BufferRec* buffer = rec_get(BUFFER, NVN_OBJ_BUFFER, sizeof *buffer);
    BufferBuilderRec builder = {.pool = MEMORY, .offset = BUFFER_OFFSET, .size = 256};
    assert(buffer_initialize(BUFFER, nvn_objtab_find(&objs, BUFFER)->native_epoch, buffer, &builder));
}

static void empty_list(CommandBufferRec* cb) {
    assert(!invoke("nvnCommandBufferEndRecording", CB, 0, 0, 0, 0));
    invoke("nvnCommandBufferBeginRecording", CB, 0, 0, 0, 0);
    invoke("nvnCommandBufferCallCommands", CB, 0, 0, 0, 0);
    invoke("nvnCommandBufferCopyCommands", CB, 0, 0, 0, 0);
    assert(!cb->dropped_ops);
    gw64(HANDLES, UINT64_MAX);
    invoke("nvnCommandBufferCallCommands", CB, 1, HANDLES, 0, 0);
    invoke("nvnCommandBufferCopyCommands", CB, 1, HANDLES, 0, 0);
    assert(cb->dropped_ops == 2 && !cb->open.ops);
    u64 handle = invoke("nvnCommandBufferEndRecording", CB, 0, 0, 0, 0);
    NvnReplayEnv env;
    nvn_native_replay_env(&host, 0, &env);
    assert(!env.find_list(env.ctx, UINT64_MAX));
    const NvnOpList* list = env.find_list(env.ctx, handle);
    assert(list && !list->ops && !list->side);
    NvnReplayStats stats = {0};
    nvn_replay_list(&env, list, &stats);
    assert(!stats.faults && !stats.methods);
}

static void check_pool(const CommandBufferRec* cb) {
    const NvnObj* pool = nvn_objtab_find(&objs, POOL_B);
    assert(cb->texture_pool == POOL_B && cb->texture_pool_generation == pool->generation);
    assert(cb->texture_pool_native_epoch == (g_nvn_asagiri_native ? pool->native_epoch : 0));
}

static u64 record_commands(CommandBufferRec* cb) {
    invoke("nvnCommandBufferBeginRecording", CB, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetTexturePool", CB, POOL_B, 0, 0, 0);
    gw64(HANDLES, invoke("nvnCommandBufferEndRecording", CB, 0, 0, 0, 0));
    invoke("nvnCommandBufferBeginRecording", CB, 0, 0, 0, 0);
    assert(!cb->texture_pool && !cb->texture_pool_generation && !cb->texture_pool_native_epoch);
    invoke("nvnCommandBufferSetTexturePool", CB, POOL_A, 0, 0, 0);
    invoke("nvnCommandBufferCallCommands", CB, 1, HANDLES, 0, 0);
    check_pool(cb);
    invoke("nvnCommandBufferBindTexture", CB, 1, 2, INDEX, 0);
    invoke("nvnCommandBufferSetTexturePool", CB, POOL_A, 0, 0, 0);
    invoke("nvnCommandBufferCopyCommands", CB, 1, HANDLES, 0, 0);
    check_pool(cb);
    invoke("nvnCommandBufferBindTexture", CB, 1, 3, INDEX, 0);
    invoke("nvnCommandBufferBindUniformBuffer", CB, 1, 4, GPU_BASE + BUFFER_OFFSET, 64);
    invoke("nvnDepthStencilStateSetDefaults", STATE, 0, 0, 0, 0);
    invoke("nvnDepthStencilStateSetStencilFunc", STATE, 1, 1, 0, 0);
    invoke("nvnDepthStencilStateSetStencilFunc", STATE, 2, 5, 0, 0);
    invoke("nvnDepthStencilStateSetStencilOp", STATE, 1, 2, 4, 3);
    invoke("nvnDepthStencilStateSetStencilOp", STATE, 2, 6, 8, 7);
    invoke("nvnCommandBufferBindDepthStencilState", CB, STATE, 0, 0, 0);
    invoke("nvnCommandBufferSetRasterizerDiscard", CB, 1, 0, 0, 0);
    return invoke("nvnCommandBufferEndRecording", CB, 0, 0, 0, 0);
}

static const void* side_block(const NvnOpList* list, u32 ordinal, u32 size) {
    const void* block;
    u32 bytes;
    assert(nvn_side_find(list->side, ordinal, &block, &bytes) && bytes == size);
    return block;
}

static void check_stream(const NvnOpList* list) {
    static const NvnOpCode codes[] = {
        NVN_OP_SET_TEXTURE_POOL, NVN_OP_CALL, NVN_OP_BIND_TEXTURE, NVN_OP_SET_TEXTURE_POOL,
        NVN_OP_SET_TEXTURE_POOL, NVN_OP_BIND_TEXTURE, NVN_OP_BIND_BUFFER, NVN_OP_BIND_STATE, NVN_OP_SET_RASTER
    };
    assert(list && list->ops == sizeof codes / sizeof *codes);
    size_t pos = 0;
    for (u32 i = 0; i < list->ops; i++) {
        NvnOpHeader header;
        const void* payload;
        assert(nvn_oplist_next(list, &pos, &header, &payload) && header.code == codes[i]);
        if (i == 1) assert(((const NvnOpCall*)payload)->handle == gr64(HANDLES));
        if (i == 4) assert(((const NvnOpPool*)payload)->pool == POOL_B);
        if (i == 7) assert(((const NvnOpBindState*)payload)->w[1] == 0x87654321);
    }
    assert(pos == list->used);
    if (!g_nvn_asagiri_native) {
        assert(!list->side);
        return;
    }
    for (u32 i = 2; i <= 5; i += 3) {
        const NvnNativeBindTexture* t = side_block(list, i, sizeof *t);
        assert(t->resolved && t->texture == TEXTURE && t->generation == nvn_objtab_find(&objs, TEXTURE)->native_epoch);
    }
    const NvnNativeBindBuffer* b = side_block(list, 6, sizeof *b);
    assert(b->resolved && b->buffer == BUFFER && b->generation == nvn_objtab_find(&objs, BUFFER)->native_epoch);
    check_stencil(side_block(list, 7, sizeof(NvnNativeBindStateDepthStencil)));
    const NvnNativeRasterDiscard* discard = side_block(list, 8, sizeof *discard);
    assert(discard->discard == 1);
}

static void replay(const NvnOpList* list, u32 used, u32 fallback) {
    memset(&host, 0, sizeof host);
    host.channel = &channel;
    memset(channel.r3d, 0xff, sizeof channel.r3d);
    memset(compute_pool, 0xff, sizeof compute_pool);
    NvnReplayEnv env;
    nvn_native_replay_env(&host, 1, &env);
    assert(env.ctx == &host && env.window_origin_flip && env.asagiri_native == g_nvn_asagiri_native);
    assert(env.side_fallback && env.bind_texture_native && env.bind_buffer_native && env.read_register);
    NvnReplayStats stats = {0};
    nvn_replay_list(&env, list, &stats);
    assert(!stats.faults && !stats.side_malformed);
    assert(stats.side_used == used && stats.side_fallback == fallback);
    assert(stats.replayed[NVN_OP_SET_TEXTURE_POOL] == 4 && stats.replayed[NVN_OP_BIND_TEXTURE] == 2);
    for (u32 slot = 2; slot <= 3; slot++)
        assert(host.texture_bound[1][slot] && host.texture_handle[1][slot] == INDEX && host.texture_dirty[1][slot]);
    const NvnBindEntry* u = &host.uniform[1][4];
    assert(u->bound && u->addr == GPU_BASE + BUFFER_OFFSET && u->size == 64 && host.uniform_dirty[1][4]);
    assert(host.state[NVN_STATE_DEPTH_STENCIL].bound && host.state[NVN_STATE_DEPTH_STENCIL].w[1] == 0x87654321);
    assert(compute_pool[0] == 0 && compute_pool[1] == GPU_BASE + POOL_OFFSET && compute_pool[2] == 15);
    for (u32 i = 0; i < 3; i++) assert(env.read_register(env.ctx, 0x55d + i) == compute_pool[i]);
    /* The hardware method enables rasterization, the opposite of the native discard flag. */
    assert(env.read_register(env.ctx, NVN_RASTER_METHOD_DISCARD) == 0);
}

int main(void) {
    g_mem = guest;
    g_as_size = 1ull << 32;
    builders();
    resources();
    assert(invoke("nvnCommandBufferInitialize", CB, 0, 0, 0, 0));
    CommandBufferRec* cb = known_record(CB, NVN_OBJ_COMMAND_BUFFER);
    empty_list(cb);
    for (int enabled = 0; enabled <= 1; enabled++) {
        g_nvn_asagiri_native = enabled;
        u64 handle = record_commands(cb);
        const NvnOpList* list = nvn_list_find(&lists, handle);
        check_stream(list);
        replay(list, enabled ? 3 : 0, 0);
        if (enabled) {
            assert(nvn_objtab_native_reinit(&objs, TEXTURE, NVN_OBJ_TEXTURE));
            replay(list, 1, 2);
            assert(nvn_objtab_native_finalize(&objs, BUFFER, NVN_OBJ_BUFFER));
            replay(list, 0, 3);
        }
    }
    invoke("nvnCommandBufferFinalize", CB, 0, 0, 0, 0);
    nvn_list_store_free(&lists);
    nvn_objtab_free(&objs);
    return 0;
}

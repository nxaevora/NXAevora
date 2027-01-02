/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* Exercise the actual guest handlers and replay host without starting a device or a guest thread. */
#include "nx/gpu/gpu.h"
#include "nx/memory/mem.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif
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

#include "nx/gpu/nvn/nvn_asagiri.h"

enum { WATCH = 0x900, BUILDER = 0xa00, DEVICE = 0xb00 };
static struct {
    NvnObjKind kind;
    u32 generation;
    int removed;
} events[4];
static unsigned event_count;
static int active = 1;
static u64 watching;
static unsigned changes;
static void check_change(NvnObjKind kind, u64 addr, u32 generation);
static void note_event(NvnObjKind kind, u64 addr, u32 generation, int removed) {
    if (watching && addr == watching && !removed) check_change(kind, addr, generation);
    if (addr != WATCH) return;
    assert(event_count < 4 && generation);
    events[event_count].kind = kind;
    events[event_count].generation = generation;
    events[event_count++].removed = removed;
}

#include "nx/hle/services/nvdrv.h"
static unsigned unmapped, released;
static int map_page(void);
static void check_unmap(u64 gva, u64 cpu, u64 size) {
    if (size == NVN_POOL_VIRTUAL_PAGE_SIZE) return;
    (void)gva; (void)cpu; (void)size;
    assert(event_count == 1 && events[0].removed && events[0].kind == NVN_OBJ_MEMORY_POOL);
    unmapped++;
}
static void check_free(u64 gva, u64 size) {
    (void)gva; (void)size;
    assert(unmapped == 2);
    released++;
}
#include "nx/gpu/renderer.h"
#include "nx/gpu/nvn/nvn_replay.h"
#include "nx/runtime/cheats.h"

static unsigned submits, drains, increments, legacy, replays, presents, buffer_shows;
static int accept_cmd, final, target_shown, expected_target, replace_pool_on_submit;
static int expect_empty_replay;
static u64 expected_handle;
static int submit_job(const NvnAsagiriSubmitReq* req);
static void present_buffer(u64 cpu_addr, u32 w, u32 h, u32 pitch, u32 layout, u32 bhl, u32 fmt,
                           const i32 crop[4], u32 transform);
static void stream_run(int on) {
    if (on) {
        /* Accepted non-empty Asagiri jobs stay native; only the approved empty-frame path replays. */
        assert(!accept_cmd || expect_empty_replay);
        if (active) assert(drains == 1 + legacy);
        legacy++;
    }
}
static const Renderer renderer = {.stream_run = stream_run, .present_buffer = present_buffer};
static void replay_saved(void) {
    assert(legacy && channel.r3d[0x512] == 42);
    replays++;
}
#define g_renderer (&renderer)
#define nvn_asagiri_active() active
static void retire_post(void* job);
#define gpu_call(fn, job, chans, count) retire_post(job)
#define syncpt_read(id) ((void)(id), 0u)
#define syncpt_promise(id, n) ((void)(id), (n))
#define nvn_gpu_map_range(gva, cpu, size) map_page()
#define nvn_asagiri_fallen_back() 0
#define nvn_asagiri_submit_frame_ex submit_job
#define nvn_asagiri_drain_queue() (++drains)
#define syncpt_incr(id) (assert((id) == 7 && drains), ++increments)
#define gpu_stream_incr(id) (assert((id) == 7), ++increments)
#define cheats_frame() (++presents)
#define nvn_replay_list(env, list, stats) ((void)(env), (void)(list), (void)(stats), replay_saved())
#define nvn_gpu_unmap_range check_unmap
#define nvn_gpu_va_free check_free
static void note_write_range(u64 addr, u64 len);
static void note_tex_watch_set(u64 tex, u64 pool, u64 gva, u64 alias, u64 size, u32 gen, int atlas);
static void note_tex_watch_remove(u64 tex);
#define nvn_asagiri_object_changed(k, a, g) note_event(k, a, g, 0)
#define nvn_asagiri_object_removed(k, a, g) note_event(k, a, g, 1)
static int mock_owned;
static unsigned tick_reads;
static u64 test_ticks(void) {
    __atomic_fetch_add(&tick_reads, 1u, __ATOMIC_RELAXED);
    return nvn_gt_ticks_now();
}
#define nvn_gt_ticks_now() test_ticks()
#define nvn_asagiri_texel_push(a, l) note_write_range(a, l)
#define nvn_asagiri_texel_owned(c, s, a) ((void)(c), mock_owned)
#define nvn_asagiri_range_need_write(a, l) note_write_range(a, l)
#define nvn_asagiri_tex_watch_set(t, p, g, al, s, gn, at) note_tex_watch_set(t, p, g, al, s, gn, at)
#define nvn_asagiri_tex_watch_remove(t) note_tex_watch_remove(t)
static u32 handle_allocs;
static void* count_malloc(size_t size) {
    handle_allocs++;
    return malloc(size);
}
#define malloc count_malloc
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
#undef malloc
#undef nvn_asagiri_object_changed
#undef nvn_asagiri_object_removed
#undef nvn_gt_ticks_now
#undef nvn_asagiri_texel_push
#undef nvn_asagiri_texel_owned
#undef nvn_asagiri_range_need_write
#undef nvn_asagiri_tex_watch_set
#undef nvn_asagiri_tex_watch_remove
#undef nvn_replay_list

static struct {
    u64 addr, len;
} write_ranges[16];
static unsigned write_range_count;
static struct {
    u64 tex, pool, gva, alias, size;
    u32 gen;
    int atlas, removed;
} tex_watches[16];
static unsigned tex_watch_count;
static int w27_objs_concurrent;
static void note_write_range(u64 addr, u64 len) {
    if (w27_objs_concurrent) return;
    assert(pm_trylock(&objs_lock));
    pm_unlock(&objs_lock);
    if (write_range_count < 16) {
        write_ranges[write_range_count].addr = addr;
        write_ranges[write_range_count].len = len;
    }
    write_range_count++;
}
static void note_tex_watch_set(u64 tex, u64 pool, u64 gva, u64 alias, u64 size, u32 gen, int atlas) {
    assert(pm_trylock(&objs_lock));
    pm_unlock(&objs_lock);
    if (tex_watch_count < 16) {
        tex_watches[tex_watch_count].tex = tex;
        tex_watches[tex_watch_count].pool = pool;
        tex_watches[tex_watch_count].gva = gva;
        tex_watches[tex_watch_count].alias = alias;
        tex_watches[tex_watch_count].size = size;
        tex_watches[tex_watch_count].gen = gen;
        tex_watches[tex_watch_count].atlas = atlas;
        tex_watches[tex_watch_count].removed = 0;
    }
    tex_watch_count++;
}
static void note_tex_watch_remove(u64 tex) {
    assert(pm_trylock(&objs_lock));
    pm_unlock(&objs_lock);
    if (tex_watch_count < 16) {
        tex_watches[tex_watch_count].tex = tex;
        tex_watches[tex_watch_count].removed = 1;
    }
    tex_watch_count++;
}

static int fail_map, replace_on_map;
static int map_page(void) {
    assert(pm_trylock(&objs_lock));
    if (replace_on_map) nvn_objtab_find(&objs, WATCH)->generation++;
    pm_unlock(&objs_lock);
    return !fail_map;
}

static void check_change(NvnObjKind kind, u64 addr, u32 generation) {
    if (kind == NVN_OBJ_MEMORY_POOL) {
        assert(pm_trylock(&virtual_map_lock));
        pm_unlock(&virtual_map_lock);
    }
    assert(pm_trylock(&objs_lock));
    const NvnObj* obj = nvn_objtab_find(&objs, addr);
    assert(obj && obj->generation == generation && obj->kind == (u32)kind);
    pm_unlock(&objs_lock);
    changes++;
}

/* Run presents after the posting thread drops the object lock. Flush tokens can disappear before that unlock. */
static FrameJob* posted_present;
static void retire_post(void* arg) {
    FrameJob* job = arg;
    if (job->kind == NVN_FRAME_PRESENT) {
        assert(!posted_present);
        posted_present = job;
        return;
    }
    nvn_frame_release(&job->frame, &lists);
    frames_in_flight--;
    free(job->init_words);
    free(job);
}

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

static void lifecycle(void) {
    rec_get(DEVICE, NVN_OBJ_DEVICE, sizeof(DeviceRec));
    EventBuilderRec* event = rec_get(BUILDER, NVN_OBJ_EVENT_BUILDER, sizeof *event);
    event->pool = MEMORY;
    const struct {
        const char* init;
        const char* finalize;
        NvnObjKind kind;
        u64 arg;
    } cases[] = {
        {"nvnSyncInitialize", NULL, NVN_OBJ_SYNC, DEVICE},
        {"nvnEventInitialize", NULL, NVN_OBJ_EVENT, BUILDER},
        {"nvnProgramInitialize", NULL, NVN_OBJ_PROGRAM, DEVICE},
        {"nvnTexturePoolInitialize", "nvnTexturePoolFinalize", NVN_OBJ_TEXTURE_POOL, MEMORY},
        {"nvnSamplerPoolInitialize", "nvnSamplerPoolFinalize", NVN_OBJ_SAMPLER_POOL, MEMORY},
        {"nvnTextureInitialize", "nvnTextureFinalize", NVN_OBJ_TEXTURE, BUILDER},
    };
    u32 previous = 0;
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        const NvnObjKind kind = cases[i].kind;
        if (kind == NVN_OBJ_TEXTURE) {
            NvnTextureBuilder* b = texture_builder(BUILDER);
            nvn_texture_builder_defaults(b);
            b->pool = MEMORY;
            b->format = 0x25;
            b->width = b->height = b->depth = 1;
        }
        event_count = 0;
        for (int j = 0; j < 2; j++) assert(invoke(cases[i].init, WATCH, cases[i].arg, 0, 1, 0));
        assert(event_count == (i ? 3u : 2u));
        if (i) assert(events[0].removed && events[0].kind == cases[i - 1].kind && events[0].generation == previous);
        previous = nvn_objtab_find(&objs, WATCH)->generation;
        for (unsigned j = !!i; j < event_count; j++)
            assert(!events[j].removed && events[j].kind == kind && events[j].generation == previous);
        event_count = 0;
        if (kind == NVN_OBJ_EVENT) {
            const EventRec* e = known_record(WATCH, kind);
            assert(e->pool_generation == nvn_objtab_find(&objs, MEMORY)->generation);
        }
        if (kind == NVN_OBJ_PROGRAM) {
            assert(invoke("nvnProgramSetShaders", WATCH, 0, 0, 0, 0));
            assert(invoke("nvnProgramSetShadersExt", WATCH, 0, 0, 0, 0));
            assert(event_count == 2 && !events[0].removed && !events[1].removed);
            assert(events[0].generation == previous && events[1].generation == previous);
        }
        if (cases[i].finalize) {
            for (int j = 0; j < 2; j++) invoke(cases[i].finalize, WATCH, 0, 0, 0, 0);
            assert(event_count == 1 && events[0].removed && events[0].kind == kind && events[0].generation == previous);
        }
    }
}

static void present_wait(void) {
    const u64 addr = 0x900;
    g_perf_overlap = 1;
    assert(invoke("nvnSyncInitialize", addr, 0, 0, 0, 0));
    SyncRec* s = known_record(addr, NVN_OBJ_SYNC);
    const u32 now = syncpt_read(0);
    s->state = NVN_SYNC_FENCED;
    s->value = now + 1;
    s->serial = 7;
    nvn_overlap_sync_set(&overlap_table, addr, 7, 1, now);
    assert(invoke("nvnSyncWait", addr, 0, 0, 0, 0) == NVN_SYNC_WAIT_SIGNALED);
    g_perf_overlap = 0;
    assert(invoke("nvnSyncWait", addr, 0, 0, 0, 0) == NVN_SYNC_WAIT_TIMEOUT);
    g_perf_overlap = 1;
    nvn_native_overlap_reset();
    assert(invoke("nvnSyncWait", addr, 0, 0, 0, 0) == NVN_SYNC_WAIT_TIMEOUT);
    invoke("nvnSyncFinalize", addr, 0, 0, 0, 0);
    g_perf_overlap = 0;
}

static void test_call_commands_pool_summary(CommandBufferRec* cb) {
    g_nvn_asagiri_native = 1;
    uint64_t handle = 0;
    for (unsigned depth = 0; depth <= NVN_CALL_DEPTH_MAX; depth++) {
        NvnOpList list = {0};
        NvnOpPool pool = {.pool = POOL_A, .generation = 17, .native_epoch = 23};
        if (!depth) assert(nvn_oplist_append(&list, NVN_OP_SET_TEXTURE_POOL, &pool, sizeof pool));
        else assert(nvn_oplist_append(&list, NVN_OP_CALL, &handle, sizeof handle));
        handle = nvn_list_publish(&lists, &list);
        const NvnOpList* target = nvn_list_find(&lists, handle);
        assert(target && target->call_depth == depth && target->has_texture_pool);
        assert(target->last_texture_pool.pool == POOL_A);
        invoke("nvnCommandBufferBeginRecording", CB, 0, 0, 0, 0);
        cb->texture_pool = POOL_B;
        gw64(HANDLES, handle);
        invoke("nvnCommandBufferCallCommands", CB, 1, HANDLES, 0, 0);
        if (depth < NVN_CALL_DEPTH_MAX) {
            assert(cb->texture_pool == POOL_A && cb->texture_pool_generation == 17 && cb->texture_pool_native_epoch == 23);
        } else assert(cb->texture_pool == POOL_B);
        assert(invoke("nvnCommandBufferEndRecording", CB, 0, 0, 0, 0));
    }
    nvn_list_unref(&lists, handle);
}

/* Only the quiescent saturation fixture may synthesize a reference count. */
static void fixture_refs(NvnListSlot* slot, uint32_t refs) {
    const uint64_t state = nvn_list_slot_state(&lists, slot);
    assert((uint32_t)state && refs);
    if (lists.pins)
        __atomic_store_n(&slot->pin_state, (state & ~UINT64_C(0xffffffff)) | refs, __ATOMIC_RELEASE);
    else
        __atomic_store_n(&slot->refs, refs, __ATOMIC_RELEASE);
}

static void test_single_call(CommandBufferRec* cb) {
    NvnOpList leaf = {0};
    const NvnOpPool pool = {.pool = POOL_A, .generation = 73, .native_epoch = 81};
    assert(nvn_oplist_append(&leaf, NVN_OP_SET_TEXTURE_POOL, &pool, sizeof pool));
    const uint64_t h = nvn_list_publish(&lists, &leaf);
    NvnListSlot* slot = lists.slot[((uint32_t)h >> 1) - 1];
    assert(h && (uint32_t)nvn_list_slot_state(&lists, slot) == 1 && !cb->recording);
    /* Force the recoverable append refusal via the helper. Even a deep walk cannot
       update the destination or lose the acquired ref when no op was recorded. */
    cb->texture_pool = POOL_B;
    cb->texture_pool_generation = 71;
    cb->texture_pool_native_epoch = 67;
    for (int deep = 0; deep <= 1; ++deep) {
        slot->list.call_depth = deep ? NVN_CALL_DEPTH_MAX : 0;
        command_call_one(cb, CB, "test-refusal", h);
        assert((uint32_t)nvn_list_slot_state(&lists, slot) == 1 && cb->texture_pool == POOL_B && cb->texture_pool_generation == 71 &&
               cb->texture_pool_native_epoch == 67);
    }
    slot->list.call_depth = 0;
    const NvnAsagiriSerializer ser = {.store = &lists};
    NvnAsagiriBuffer baseline = {0};
    const NvnOpList* first = NULL;
    gw64(HANDLES, h);
    gw64(HANDLES + 8, h);
    for (int mode = 0; mode < 8; ++mode) {
        g_nvn_call_one = mode & 1;
        g_nvn_op_inline = (mode >> 1) & 1;
        g_nvn_defer_free = (mode >> 2) & 1;
        invoke("nvnCommandBufferBeginRecording", CB, 0, 0, 0, 0);
        const uint32_t refs = (uint32_t)nvn_list_slot_state(&lists, slot);
        const uint32_t drops = cb->dropped_ops;
        fixture_refs(slot, UINT32_MAX);
        invoke("nvnCommandBufferCallCommands", CB, 1, HANDLES, 0, 0);
        assert((uint32_t)nvn_list_slot_state(&lists, slot) == UINT32_MAX && cb->dropped_ops == drops + 1 && !cb->open.ops);
        fixture_refs(slot, refs);
        gw64(HANDLES, h ^ (1ull << 32));
        invoke("nvnCommandBufferCallCommands", CB, 1, HANDLES, 0, 0);
        assert((uint32_t)nvn_list_slot_state(&lists, slot) == refs && cb->dropped_ops == drops + 2 && !cb->open.ops);
        gw64(HANDLES, h);
        invoke("nvnCommandBufferCallCommands", CB, 1, HANDLES, 0, 0);
        assert(cb->texture_pool == POOL_A && cb->texture_pool_generation == 73 && cb->texture_pool_native_epoch == 81);
        invoke("nvnCommandBufferCallCommands", CB, 2, HANDLES, 0, 0);
        assert((uint32_t)nvn_list_slot_state(&lists, slot) == refs + 3 && cb->open.ops == 3);
        const uint64_t recorded = invoke("nvnCommandBufferEndRecording", CB, 0, 0, 0, 0);
        const NvnOpList* result = nvn_list_find(&lists, recorded);
        assert(result && result->has_call);
        if (!mode) {
            first = result;
            assert(nvn_asagiri_serialize_list(&baseline, first, NULL, &ser));
        } else {
            NvnAsagiriBuffer current = {0};
            assert(result->used == first->used && !memcmp(result->data, first->data, first->used));
            assert(nvn_asagiri_serialize_list(&current, result, NULL, &ser));
            assert(current.used == baseline.used && !memcmp(current.data, baseline.data, current.used));
            nvn_asagiri_buffer_free(&current);
        }
    }
    nvn_asagiri_buffer_free(&baseline);
    nvn_list_unref(&lists, h);
    g_nvn_defer_free = g_nvn_op_inline = g_nvn_call_one = 0;
}

static void test_pool_changes(void) {
    enum { SAMPLERS = 0x1100, SAMPLER = 0x1200, SOURCE = 0x1300, REQUEST = 0x1400 };
    watching = POOL_B;
    invoke("nvnTexturePoolRegisterTexture", POOL_B, INDEX, TEXTURE, 0, 0);
    invoke("nvnTexturePoolRegisterImage", POOL_B, INDEX, TEXTURE, 0, 0);
    invoke("nvnTexturePoolRegisterImage", POOL_B, 100, TEXTURE, 0, 0);
    assert(changes == 2);
    DescriptorPoolRec* desc = rec_get(SAMPLERS, NVN_OBJ_SAMPLER_POOL, sizeof *desc);
    *desc = (DescriptorPoolRec){.memory_pool = MEMORY, .count = 3};
    nvn_sampler_defaults(rec_get(SAMPLER, NVN_OBJ_SAMPLER, sizeof(NvnSampler)));
    nvn_sampler_defaults(rec_get(SOURCE, NVN_OBJ_SAMPLER_BUILDER, sizeof(NvnSampler)));
    watching = SAMPLERS;
    invoke("nvnSamplerPoolRegisterSampler", SAMPLERS, 0, SAMPLER, 0, 0);
    invoke("nvnSamplerPoolRegisterSamplerBuilder", SAMPLERS, 1, SOURCE, 0, 0);
    invoke("nvnSamplerPoolRegisterSampler", SAMPLERS, 3, SAMPLER, 0, 0);
    assert(changes == 4);
    watching = WATCH;
    MemoryPoolRec* pool = rec_get(WATCH, NVN_OBJ_MEMORY_POOL, sizeof *pool);
    *pool = (MemoryPoolRec){.gpu_address = GPU_BASE, .size = 4096};
    event_count = unmapped = released = 0;
    const MemoryPoolRec replacement = {0};
    assert(pool_record_put(WATCH, &replacement));
    assert(released == 1 && changes == 5);
    pool = known_record(WATCH, NVN_OBJ_MEMORY_POOL);
    uint64_t page = STORAGE;
    *pool = (MemoryPoolRec){.flags = NVN_POOL_VIRTUAL, .gpu_address = GPU_BASE,
                            .size = NVN_POOL_VIRTUAL_PAGE_SIZE, .page_cpu = &page};
    memset(GP(REQUEST), 0, NVN_POOL_MAP_VIRTUAL_REQUEST_BYTES);
    gw64(REQUEST + 0x18, NVN_POOL_VIRTUAL_PAGE_SIZE);
    assert(invoke("nvnMemoryPoolMapVirtual", WATCH, 0, REQUEST, 0, 0));
    assert(changes == 5);
    assert(invoke("nvnMemoryPoolMapVirtual", WATCH, 1, REQUEST, 0, 0));
    assert(changes == 6 && !page);
    /* Failed remaps must publish a completed unmap unless the unlocked map
       callback invalidated the generation. */
    const u64 physical = 0x1500;
    MemoryPoolRec* src = rec_get(physical, NVN_OBJ_MEMORY_POOL, sizeof *src);
    *src = (MemoryPoolRec){.storage = STORAGE, .size = NVN_POOL_VIRTUAL_PAGE_SIZE};
    gw64(REQUEST, physical);
    page = STORAGE;
    fail_map = 1;
    assert(!invoke("nvnMemoryPoolMapVirtual", WATCH, 1, REQUEST, 0, 0));
    assert(changes == 7 && !page);
    fail_map = 0;
    page = STORAGE;
    replace_on_map = 1;
    assert(!invoke("nvnMemoryPoolMapVirtual", WATCH, 1, REQUEST, 0, 0));
    assert(changes == 7 && !page);
    replace_on_map = 0;
    *pool = (MemoryPoolRec){0};
    watching = 0;
    changes = event_count = unmapped = released = 0;
}

static void test_sync_changes(void) {
    enum { QUEUE = 0x1600, SYNC = 0x1700 };
    QueueRec* q = rec_get(QUEUE, NVN_OBJ_QUEUE, sizeof *q);
    q->channel_id = 7;
    q->channel = &channel;
    SyncRec* sync = rec_get(SYNC, NVN_OBJ_SYNC, sizeof *sync);
    watching = SYNC;
    const NvnOpFenceSync fence = {.sync = SYNC, .generation = nvn_objtab_find(&objs, SYNC)->generation};
    NvnOpList list = {0};
    for (unsigned i = 0; i < 19; i++) assert(nvn_oplist_append(&list, NVN_OP_FENCE_SYNC, &fence, sizeof fence));
    const u64 handle = nvn_list_publish(&lists, &list);
    gw64(HANDLES, handle);
    invoke("nvnQueueSubmitCommands", QUEUE, 1, HANDLES, 0, 0);
    assert(changes == 19 && sync->state == NVN_SYNC_PENDING);
    invoke("nvnQueueFenceSync", QUEUE, SYNC, 0, 0, 0);
    assert(changes == 20 && sync->state == NVN_SYNC_PENDING);
    invoke("nvnQueueFlush", QUEUE, 0, 0, 0, 0);
    assert(changes == 21 && sync->state == NVN_SYNC_FENCED && !frames_in_flight);
    active = 0;
    invoke("nvnQueueFenceSync", QUEUE, SYNC, 0, 0, 0);
    assert(changes == 21);
    active = 1;
    invoke("nvnQueueFenceSync", QUEUE, SYNC, 0, 0, 0);
    assert(changes == 22);
    nvn_list_unref(&lists, handle);
    watching = changes = 0;
}

static void test_program_headers(void) {
    enum { PROGRAM = 0xd00, ENTRY = 0xe00, HEADER = 0x2000 };
    assert(invoke("nvnProgramInitialize", PROGRAM, DEVICE, 0, 0, 0));
    gw64(ENTRY + 8, HEADER);
    gw32(HEADER + 4, NVN_PROGRAM_HEADER_VERSION);
    gw32(HEADER + 8, NVN_PROGRAM_LAYOUT_FIRST);
    gw32(HEADER + 12, NVN_PROGRAM_HEADER_SIZE);
    gw32(HEADER + 16, NVN_PROGRAM_HEADER_KIND);
    gw32(HEADER + NVN_PROGRAM_STAGE_OFFSET, NVN_PROGRAM_STAGE_FRAGMENT);
    gw32(HEADER + PROGRAM_FRAGMENT_G148_OFFSET, 1);
    assert(invoke("nvnProgramSetShaders", PROGRAM, 1, ENTRY, 0, 0));
    const ProgramRec* program = known_record(PROGRAM, NVN_OBJ_PROGRAM);
    assert(program->early_fragment_tests);
    assert(invoke("nvnProgramSetShaders", PROGRAM, 0, 0, 0, 0));
    assert(!program->early_fragment_tests);

    gw32(HEADER + NVN_PROGRAM_STAGE_OFFSET, NVN_PROGRAM_STAGE_VERTEX);
    u8* blob = guest + HEADER + NVN_PROGRAM_XFB_HEADER_OFFSET;
    memset(blob, 0, NVN_PROGRAM_XFB_BLOB_BYTES);
    blob[0x610] = 1;
    blob[0x60c] = 1;
    blob[0x600] = 12;
    blob[0x400] = 3;
    blob[0] = 32;
    assert(invoke("nvnProgramSetShaders", PROGRAM, 1, ENTRY, 0, 0));
    assert(program->xfb_word_count == 18);
    const u32 revision = program->shader_revision;
    blob[0x60c] = 0xff;
    assert(!invoke("nvnProgramSetShaders", PROGRAM, 1, ENTRY, 0, 0));
    assert(program->shader_revision == revision && program->xfb_word_count == 18);
    blob[0x610] = 0;
    assert(invoke("nvnProgramSetShaders", PROGRAM, 1, ENTRY, 0, 0));
    assert(program->shader_revision == revision + 1 && !program->xfb_word_count);
}

static void test_pool_finalize_event_order(void) {
    MemoryPoolRec* pool = rec_get(WATCH, NVN_OBJ_MEMORY_POOL, sizeof *pool);
    *pool = (MemoryPoolRec){.gpu_address = GPU_BASE, .block_linear_address = GPU_BASE + 4096,
                            .storage = STORAGE, .size = 4096};
    event_count = 0;
    invoke("nvnMemoryPoolFinalize", WATCH, 0, 0, 0, 0);
    assert(event_count == 1 && released == 1);
}

static const i32 expected_crop[4] = {2, 3, 12, 7};

static void check_frame_unlocked(void) {
    assert(pm_trylock(&objs_lock));
    pm_unlock(&objs_lock);
    assert(pm_trylock(&lists_lock));
    pm_unlock(&lists_lock);
}

static int submit_job(const NvnAsagiriSubmitReq* req) {
    check_frame_unlocked();
    assert(req->count == (expected_handle != 0));
    if (expected_handle) assert(req->handles[0] == expected_handle);
    assert(req->has_syncpoint && req->syncpoint_id == 7 && req->is_frame_last == final);
    if (final && expected_target) {
        assert(req->present_texture == TEXTURE);
        assert(req->present_generation == nvn_objtab_find(&objs, TEXTURE)->generation);
        assert(req->present_width == 16u && req->present_height == 8u);
        assert(!memcmp(req->present_crop, expected_crop, sizeof expected_crop));
        assert(req->presented && !*req->presented);
        if (replace_pool_on_submit) nvn_objtab_find(&objs, MEMORY)->generation++;
        if (accept_cmd) *req->presented = target_shown;
    } else {
        assert(!req->present_texture && !req->present_generation && !req->presented);
        assert(!req->present_width && !req->present_height);
    }
    submits++;
    return accept_cmd;
}

static void present_buffer(u64 cpu_addr, u32 w, u32 h, u32 pitch, u32 layout, u32 bhl, u32 fmt,
                           const i32 crop[4], u32 transform) {
    check_frame_unlocked();
    assert(final && !target_shown && cpu_addr == STORAGE && !transform);
    assert(w == 16 && h == 8 && pitch == 64 && layout == NVN_PRESENT_LAYOUT_BLOCK);
    assert(bhl == 1 && fmt == NVN_PRESENT_FORMAT_RGBA8888);
    assert(!memcmp(crop, expected_crop, sizeof expected_crop));
    buffer_shows++;
}

static FrameJob* new_job(u64 handle) {
    FrameJob* job = calloc(1, sizeof *job);
    assert(job);
    expected_handle = handle;
    job->channel = &channel;
    job->kind = NVN_FRAME_FLUSH;
    if (handle) {
        assert(nvn_list_ref(&lists, handle));
        job->frame.handles = malloc(sizeof handle);
        job->frame.handles[0] = handle;
        job->frame.handle_count = 1;
    }
    frames_in_flight++;
    return job;
}

enum { CURRENT, STALE_WINDOW, STALE_TEXTURE, STALE_EPOCH, STALE_POOL };

static void run_present(u64 handle, int stale) {
    enum { QUEUE = 0x1800, WINDOW = 0xc00 };
    QueueRec* queue = rec_get(QUEUE, NVN_OBJ_QUEUE, sizeof *queue);
    queue->channel_id = channel.id;
    queue->channel = &channel;
    WindowRec* window = rec_get(WINDOW, NVN_OBJ_WINDOW, sizeof *window);
    window->texture_count = 1;
    window->textures[0] = TEXTURE;
    window->states[0] = NVN_IMAGE_ACQUIRED;
    window->crop = (NvnWindowCrop){2, 3, 10, 4};
    if (handle) {
        gw64(HANDLES, handle);
        invoke("nvnQueueSubmitCommands", QUEUE, 1, HANDLES, 0, 0);
    }
    invoke("nvnQueuePresentTexture", QUEUE, WINDOW, 0, 0, 0);
    FrameJob* job = posted_present;
    posted_present = NULL;
    assert(job && window->states[0] == NVN_IMAGE_PRESENTED && frames_in_flight == 1);
    const u32 pool_generation = nvn_objtab_find(&objs, MEMORY)->generation;
    if (stale == STALE_WINDOW) job->window_generation++;
    if (stale == STALE_TEXTURE) job->texture_generation++;
    if (stale == STALE_EPOCH) job->texture_native_epoch++;
    if (stale == STALE_POOL) nvn_objtab_find(&objs, MEMORY)->generation++;
    const int frames = g_frames;
    const unsigned ticks = presents;
    expected_handle = handle;
    expected_target = stale == CURRENT;
    final = 1;
    frame_run(job);
    final = 0;
    nvn_objtab_find(&objs, MEMORY)->generation = pool_generation;
    assert(window->states[0] == (stale == STALE_WINDOW ? NVN_IMAGE_PRESENTED : NVN_IMAGE_FREE));
    assert(!frames_in_flight);
    const int step = !(expect_empty_replay && stale == STALE_TEXTURE);
    assert(presents == ticks + (unsigned)step && g_frames == frames + step);
}

static void test_asagiri_jobs(u64 handle) {
    channel.id = 7;
    channel.r3d[0x512] = 0;
    accept_cmd = 1;
    FrameJob* job = new_job(handle);
    job->init_words = malloc(sizeof(u32));
    job->init_words[0] = 0x80000000u | (42u << 16) | 0x512;
    job->init_word_count = 1;
    frame_run(job);
    assert(submits == 1 && !legacy && !increments && !channel.r3d[0x512]);
    /* An empty Asagiri frame drains and returns to legacy replay without its own syncpoint increment
       or deferred-init save; frame_run replays the saved init and frame_end increments once. */
    expect_empty_replay = 1;
    frame_run(new_job(0));
    expect_empty_replay = 0;
    assert(submits == 1 && drains == 1 && increments == 1 && legacy == 1 && !replays &&
           channel.r3d[0x512] == 42 && !asagiri_deferred_init[7].words);

    assert(!presents && !buffer_shows);
    TextureRec* texture = known_record(TEXTURE, NVN_OBJ_TEXTURE);
    texture->builder.width = 16;
    texture->builder.height = 8;
    texture->layout.block_width = texture->layout.block_height = 1;
    texture->layout.bytes_per_block = 4;
    target_shown = 1;
    run_present(handle, CURRENT);
    run_present(0, CURRENT); /* The window image is still required after a flush consumed all lists. */
    assert(submits == 3 && legacy == 1 && !replays && increments == 1 && !buffer_shows);

    target_shown = 0;
    run_present(handle, CURRENT); /* Target unavailable after acceptance. Only the display path falls back. */
    assert(submits == 4 && legacy == 1 && !replays && increments == 1 && buffer_shows == 1);
    texture->builder.format = 0x01; /* The legacy display path cannot show this format. */
    run_present(0, CURRENT);
    texture->builder.format = 0x25;
    assert(submits == 5 && legacy == 1 && !replays && increments == 1 && buffer_shows == 1);

    accept_cmd = 0;
    frame_run(new_job(handle));
    assert(submits == 6 && drains == 2 && legacy == 2 && replays == 1 && increments == 2);
    assert(!asagiri_deferred_init[7].words && !frames_in_flight);
    run_present(handle, CURRENT); /* Rejected commands must also replay and signal once. */
    assert(submits == 7 && drains == 3 && legacy == 3 && replays == 2 && increments == 3 && buffer_shows == 2);

    accept_cmd = 1;
    run_present(handle, STALE_WINDOW);
    run_present(handle, STALE_TEXTURE);
    run_present(handle, STALE_EPOCH);
    run_present(handle, STALE_POOL);
    replace_pool_on_submit = 1;
    run_present(0, CURRENT); /* A pool replaced during frame_done cannot supply the fallback image. */
    replace_pool_on_submit = 0;
    assert(submits == 12 && drains == 3 && legacy == 3 && replays == 2 && increments == 3 && buffer_shows == 2);
    /* Nothing to submit: drain, then legacy replay ends with the frame_end increment. */
    expect_empty_replay = 1;
    run_present(0, STALE_TEXTURE);
    expect_empty_replay = 0;
    assert(submits == 12 && drains == 4 && legacy == 4 && replays == 2 && increments == 4 && buffer_shows == 2);
    active = accept_cmd = 0;
    run_present(handle, STALE_EPOCH); /* Legacy display does not depend on a native epoch. */
    assert(submits == 12 && drains == 4 && legacy == 5 && replays == 3 && increments == 5 && buffer_shows == 3);
    active = 1;
    channel.id = GPU_CHANNELS;
    job = new_job(handle);
    assert(!frame_asagiri(job, &(FrameParts){0}, &(int){0}));
    frame_finish(job);
    free(job);
    channel.id = 0;
}

static void submit_sizes(u64 handle) {
    const u64 queue = 0xc00, array = 0xd00;
    NvnObj* obj = nvn_objtab_put(&objs, queue, NVN_OBJ_QUEUE, sizeof(QueueRec));
    assert(obj);
    QueueRec* q = obj->data;
    for (u32 i = 0; i < 65; i++) gw64(array + 8 * i, handle);
    const u32 sizes[] = {1, 64, 65};
    g_perf_probes = 1;
    u64 per_list = 0;
    for (u32 i = 0; i < 3; i++) {
        const u32 n = sizes[i];
        for (int on = 0; on <= 1; on++) {
            g_perf_desc_recycle = on;
            handle_allocs = 0;
            const u64 before = scan_ops + scan_marked;
            invoke("nvnQueueSubmitCommands", queue, n, array, 0, 0);
            assert(handle_allocs == (!on || n > 64));
            if (!i && !on) per_list = scan_ops + scan_marked - before;
            assert(per_list && scan_ops + scan_marked - before == per_list * n);
            assert(q->pending.handle_count == n);
            for (u32 j = 0; j < n; j++) assert(q->pending.handles[j] == handle);
            nvn_frame_release(&q->pending, &lists);
        }
    }
    g_perf_desc_recycle = 0;
    g_perf_probes = 0;
    assert(nvn_objtab_remove(&objs, queue));
}

static int w16_mock_handler_a_calls, w16_mock_handler_b_calls;
static void w16_mock_handler_a(CPU* c, u64 entry) { (void)entry; c->x[0] = 0xAAu; w16_mock_handler_a_calls++; }
static void w16_mock_handler_b(CPU* c, u64 entry) { (void)entry; c->x[0] = 0xBBu; w16_mock_handler_b_calls++; }

typedef struct {
    u32 id;
    u64 cb_addr;
} W16StateThreadCtx;

#ifdef _WIN32
static DWORD WINAPI w16_state_worker(LPVOID arg) {
#else
static void* w16_state_worker(void* arg) {
#endif
    const W16StateThreadCtx* ctx = arg;
    const u64 base = 0x2000u + (u64)ctx->id * 0x100u;
    const u64 s_color = base + 0x00u, s_ds = base + 0x10u, s_blend = base + 0x20u, s_poly = base + 0x30u;
    const u64 s_ms = base + 0x40u, s_cmask = base + 0x50u, s_va = base + 0x60u, s_vs = base + 0x70u;
    for (u32 iter = 0; iter < 64u; iter++) {
        invoke("nvnColorStateSetDefaults", s_color, 0, 0, 0, 0);
        invoke("nvnColorStateSetBlendEnable", s_color, 0, iter & 1u, 0, 0);
        assert(invoke("nvnColorStateGetBlendEnable", s_color, 0, 0, 0, 0) == (iter & 1u));
        invoke("nvnDepthStencilStateSetDefaults", s_ds, 0, 0, 0, 0);
        invoke("nvnDepthStencilStateSetDepthTestEnable", s_ds, iter & 1u, 0, 0, 0);
        assert(invoke("nvnDepthStencilStateGetDepthTestEnable", s_ds, 0, 0, 0, 0) == (iter & 1u));
        invoke("nvnBlendStateSetDefaults", s_blend, 0, 0, 0, 0);
        invoke("nvnBlendStateSetBlendTarget", s_blend, iter & 7u, 0, 0, 0);
        assert(invoke("nvnBlendStateGetBlendTarget", s_blend, 0, 0, 0, 0) == (iter & 7u));
        invoke("nvnPolygonStateSetDefaults", s_poly, 0, 0, 0, 0);
        invoke("nvnPolygonStateSetCullFace", s_poly, iter & 3u, 0, 0, 0);
        assert(invoke("nvnPolygonStateGetCullFace", s_poly, 0, 0, 0, 0) == (iter & 3u));
        invoke("nvnMultisampleStateSetDefaults", s_ms, 0, 0, 0, 0);
        invoke("nvnMultisampleStateSetSamples", s_ms, 4u, 0, 0, 0);
        assert(invoke("nvnMultisampleStateGetSamples", s_ms, 0, 0, 0, 0) == 4u);
        invoke("nvnChannelMaskStateSetDefaults", s_cmask, 0, 0, 0, 0);
        CPU cm = {.x = {s_cmask, 0, 1, 0, 1, 0}};
        nvn_native_handler("nvnChannelMaskStateSetChannelMask")(&cm, 0);
        invoke("nvnVertexAttribStateSetDefaults", s_va, 0, 0, 0, 0);
        invoke("nvnVertexAttribStateSetStreamIndex", s_va, iter & 15u, 0, 0, 0);
        assert(invoke("nvnVertexAttribStateGetStreamIndex", s_va, 0, 0, 0, 0) == (iter & 15u));
        invoke("nvnVertexStreamStateSetDefaults", s_vs, 0, 0, 0, 0);
        invoke("nvnVertexStreamStateSetStride", s_vs, 16u + iter, 0, 0, 0);
        invoke("nvnVertexStreamStateSetDivisor", s_vs, iter & 3u, 0, 0, 0);
        assert(invoke("nvnVertexStreamStateGetStride", s_vs, 0, 0, 0, 0) == 16u + iter);
        assert(invoke("nvnVertexStreamStateGetDivisor", s_vs, 0, 0, 0, 0) == (iter & 3u));
        /* Simultaneously bind all 8 state kinds onto this worker's command buffer (tests objs_lock -> state_stripe order). */
        invoke("nvnCommandBufferBeginRecording", ctx->cb_addr, 0, 0, 0, 0);
        invoke("nvnCommandBufferBindColorState", ctx->cb_addr, s_color, 0, 0, 0);
        invoke("nvnCommandBufferBindDepthStencilState", ctx->cb_addr, s_ds, 0, 0, 0);
        invoke("nvnCommandBufferBindBlendState", ctx->cb_addr, s_blend, 0, 0, 0);
        invoke("nvnCommandBufferBindPolygonState", ctx->cb_addr, s_poly, 0, 0, 0);
        invoke("nvnCommandBufferBindMultisampleState", ctx->cb_addr, s_ms, 0, 0, 0);
        invoke("nvnCommandBufferBindChannelMaskState", ctx->cb_addr, s_cmask, 0, 0, 0);
        invoke("nvnCommandBufferBindVertexAttribState", ctx->cb_addr, 1u, s_va, 0, 0);
        invoke("nvnCommandBufferBindVertexStreamState", ctx->cb_addr, 1u, s_vs, 0, 0);
        const u64 h = invoke("nvnCommandBufferEndRecording", ctx->cb_addr, 0, 0, 0, 0);
        assert(h != 0);
        pm_lock(&lists_lock);
        nvn_list_unref(&lists, h);
        pm_unlock(&lists_lock);
    }
    return 0;
}

static void test_wave16_state_stripes(void) {
    /* T2: verify unset defaults, guest-memory getters/setters outside stripe lock, and 4-thread TSan stress. */
    const u64 unset_state = 0x2600u;
    uint32_t words[6] = {0};
    state_stripe_read_words(unset_state, NVN_OBJ_DEPTH_STENCIL_STATE, words, 2);
    uint32_t expected_ds[2] = {0};
    nvn_depth_stencil_state_defaults(expected_ds);
    assert(words[0] == expected_ds[0] && words[1] == expected_ds[1]);

    /* Guest-memory getter/setter check for BlendFunc, ChannelMask, BlendEquation, StencilOp, VertexAttribFormat. */
    const u64 st = 0x2700u, out_guest = 0x2800u;
    invoke("nvnBlendStateSetDefaults", st, 0, 0, 0, 0);
    invoke("nvnBlendStateSetBlendFunc", st, 1, 2, 3, 4);
    invoke("nvnBlendStateGetBlendFunc", st, out_guest, out_guest + 4, out_guest + 8, out_guest + 12);
    assert(gr32(out_guest) == 1 && gr32(out_guest + 4) == 2 && gr32(out_guest + 8) == 3 && gr32(out_guest + 12) == 4);
    invoke("nvnBlendStateSetBlendEquation", st, 2, 3, 0, 0);
    invoke("nvnBlendStateGetBlendEquation", st, out_guest, out_guest + 4, 0, 0);
    assert(gr32(out_guest) == 2 && gr32(out_guest + 4) == 3);

    const u64 va = 0x2740u;
    invoke("nvnVertexAttribStateSetDefaults", va, 0, 0, 0, 0);
    invoke("nvnVertexAttribStateSetFormat", va, 0x15u, 12u, 0, 0);
    invoke("nvnVertexAttribStateGetFormat", va, out_guest, out_guest + 8, 0, 0);
    assert(gr32(out_guest) == 0x15u && gr64(out_guest + 8) == 12u);

    /* 4-thread concurrent stress over all 8 state kinds + command_hold bindings. */
    W16StateThreadCtx ctx[4];
    for (u32 i = 0; i < 4u; i++) {
        ctx[i] = (W16StateThreadCtx){i, 0x2900u + (u64)i * 0x40u};
        assert(invoke("nvnCommandBufferInitialize", ctx[i].cb_addr, 0, 0, 0, 0));
    }
#ifdef _WIN32
    HANDLE threads[4];
    for (u32 i = 0; i < 4u; i++) {
        threads[i] = CreateThread(NULL, 0, w16_state_worker, &ctx[i], 0, NULL);
        assert(threads[i] != NULL);
    }
    for (u32 i = 0; i < 4u; i++) {
        assert(WaitForSingleObject(threads[i], INFINITE) == WAIT_OBJECT_0);
        CloseHandle(threads[i]);
    }
#else
    pthread_t threads[4];
    for (u32 i = 0; i < 4u; i++) assert(!pthread_create(&threads[i], NULL, w16_state_worker, &ctx[i]));
    for (u32 i = 0; i < 4u; i++) assert(!pthread_join(threads[i], NULL));
#endif
    for (u32 i = 0; i < 4u; i++) invoke("nvnCommandBufferFinalize", ctx[i].cb_addr, 0, 0, 0, 0);
}

static CommandBufferRec* test_find_cb(u64 addr) {
    CbStripe* st = &cb_stripes[cb_stripe_idx(addr)];
    pm_lock(&st->lock);
    CommandBufferRec* cb = cb_stripe_find_locked(st, addr, NULL);
    pm_unlock(&st->lock);
    return cb;
}

static int injected_slot, resolved;
static int mock_resolve(void) { ++resolved; return injected_slot; }
static int cached_calls, diag_calls;
static WDiag diag;
static uint64_t diag_clock(void) { ++diag_calls; return plat_ns(); }
static unsigned diag_current(void) { ++diag_calls; return 1; }
static int mock_cached(void) { ++cached_calls; return injected_slot; }

static void test_worker_ticks(void) {
    NvnGtProfile stats;
    nvn_gt_profile_set(0, 0);
    w_gpu = &diag;
    diag.now = diag_clock;
    diag.current = diag_current;
    nvn_gt_profile_register_threads(mock_resolve, NULL);
    nvn_gt_register_cached(mock_cached);
    invoke("nvnCommandBufferBeginRecording", 0x2B00u, 0, 0, 0, 0);
    assert(!resolved && !cached_calls && !diag_calls);
    for (int i = PROF_RW0; i <= PROF_RW2; ++i) {
        injected_slot = i;
        nvn_gt_handler_ticks(300u * (unsigned)i);
        nvn_gt_profile_add_cmd_cat_ticks(NVN_GT_CAT_CALL, 300);
        nvn_gt_profile_add_cmd_cat_ticks(NVN_GT_CAT_STATE, 600);
        nvn_gt_profile_add_cmd_cat_ticks(NVN_GT_CAT_CTRL, 900);
        nvn_gt_profile_add_end_ticks(1200);
    }
    assert(resolved == 3);
    injected_slot = -1;
    nvn_gt_handler_ticks(300);
    nvn_gt_count_handles(1);
    nvn_gt_count_handles(3);
    nvn_gt_count_handles(0);
    nvn_gt_profile_take(&stats, 0);
#if defined(__x86_64__) || defined(_M_X64)
    const unsigned unit = 100;
#else
    const unsigned unit = 300;
#endif
    assert(stats.one == 1 && stats.multi == 1 && stats.nvn_n[PROF_UNKNOWN] == 1);
    for (int i = PROF_RW0; i <= PROF_RW2; ++i) {
        assert(stats.nvn_n[i] == 1 && stats.nvn_ns[i] == unit * (unsigned)i);
        for (unsigned j = 0; j < 4; ++j) assert(stats.slot_ns[i][j] == unit * (j + 1));
    }
    nvn_gt_handler_ticks(300);
    nvn_gt_reset_threads();
    nvn_gt_profile_take(&stats, 0);
    assert(!stats.nvn_n[PROF_UNKNOWN]);
    nvn_gt_profile_set(1, plat_ns());
    nvn_gt_reset_threads();
    nvn_gt_profile_add_call();
    nvn_gt_profile_take(&stats, plat_ns());
    assert(!stats.calls && !diag_calls);
    nvn_gt_profile_add_call();
    nvn_gt_profile_take(&stats, plat_ns());
    assert(stats.calls == 1);
    diag.on = 2;
    assert(!w_start(&diag) && !diag_calls && !w_full(&diag));
    list_lock_shared(&lists_lock, W_CALL);
    pm_unlock_shared(&lists_lock);
    assert(diag.rows[1].fast[W_CALL] == 1 && diag_calls);
    nvn_gt_profile_set(0, 0);
    assert(!diag.on);
    w_gpu = NULL;
    nvn_gt_register_cached(NULL);
    nvn_gt_profile_register_threads(NULL, NULL);
}

static int test_job_slot(void) { return PROF_JOB2; }
static void test_wave16_tls_caches(void) {
    nvn_gt_profile_register_threads(test_job_slot, NULL);
    /* T3: command_hold TLS cache hit + stripe.tab.epoch invalidation (kills M3) + GB1 g_cb_reset_gen + native_call TLS. */
    const u64 cb_addr = 0x2B00u;
    nvn_gt_profile_set(1, plat_ns());
    NvnGtProfile gt = {0};
    nvn_gt_profile_take(&gt, plat_ns());
    assert(invoke("nvnCommandBufferInitialize", cb_addr, 0, 0, 0, 0));
    CommandBufferRec* cb1 = test_find_cb(cb_addr);
    assert(cb1 != NULL);
    invoke("nvnCommandBufferSetCopyRowStride", cb_addr, 128u, 0, 0, 0);
    assert(t_cmd_hold_tls[0].addr == cb_addr && t_cmd_hold_tls[0].cb == cb1);
    assert(invoke("nvnCommandBufferGetCopyRowStride", cb_addr, 0, 0, 0, 0) == 128u);

    /* Finalize + re-initialize bumps stripe->tab.epoch and allocates a fresh CommandBufferRec (kills M3!). */
    invoke("nvnCommandBufferFinalize", cb_addr, 0, 0, 0, 0);
    assert(invoke("nvnCommandBufferGetCopyRowStride", cb_addr, 0, 0, 0, 0) == 0);
    assert(invoke("nvnCommandBufferInitialize", cb_addr, 0, 0, 0, 0));
    assert(invoke("nvnCommandBufferGetCopyRowStride", cb_addr, 0, 0, 0, 0) == 0);
    invoke("nvnCommandBufferSetCopyRowStride", cb_addr, 256u, 0, 0, 0);
    assert(invoke("nvnCommandBufferGetCopyRowStride", cb_addr, 0, 0, 0, 0) == 256u);

    /* GB1: even if an external reset bumps g_cb_reset_gen, stale TLS entry is never trusted. */
    const uint64_t rgen_before = __atomic_load_n(&g_cb_reset_gen, __ATOMIC_ACQUIRE);
    nvn_native_reset_caches();
    assert(__atomic_load_n(&g_cb_reset_gen, __ATOMIC_ACQUIRE) == rgen_before + 1u);
    assert(invoke("nvnCommandBufferGetCopyRowStride", cb_addr, 0, 0, 0, 0) == 256u);
    assert(t_cmd_hold_tls[0].reset_gen == rgen_before + 1u);
    invoke("nvnCommandBufferFinalize", cb_addr, 0, 0, 0, 0);

    /* native_call 16-entry TLS cache hit + invalidation via g_native_slots_gen. */
    const u64 mock_entry = 0x10040u;
    const u32 slot_i = slot_hash(mock_entry);
    const NativeSlot saved_slot = slots[slot_i];
    slots[slot_i] = (NativeSlot){.addr = mock_entry, .handler = w16_mock_handler_a};
    w16_mock_handler_a_calls = w16_mock_handler_b_calls = 0;
    CPU cpu = {.x = {[30] = 0x5555u}};
    native_call(&cpu, mock_entry);
    native_call(&cpu, mock_entry);
    assert(cpu.x[0] == 0xAAu && cpu.pc == 0x5555u && w16_mock_handler_a_calls == 2);
    static P2 p2;
    p2.mode = P2_COUNT;
    p2_boundary(&p2, &p2_local, plat_ns, 1, 90, 10, 0, 128, P2_RETURN, 1, 0, 0, 0);
    native_call(&cpu, mock_entry);
    P2Block* block = p2_local.block;
    assert(block && block->v.calls == 1 && block->v.hit == 1 && !block->v.probes && !block->v.first);
    assert((block->sequence[0] >> 25) == (((mock_entry >> 2) ^ (mock_entry >> 11) ^ (mock_entry >> 19)) & 15));
    assert(cpu.pc == 0x5555u && cpu.x[30] == 0x5555u && w16_mock_handler_a_calls == 3);
    p2_boundary(&p2, &p2_local, plat_ns, 1, 90, 10, 0, 128, P2_SIGNAL, 2, 3, 4, 1);
    assert(block->state == 2 && block->v.group == 4 && block->v.selected == 1 && !block->v.bad);
    block = p2_local.block;
    nvn_native_reset_caches();
    native_call(&cpu, mock_entry);
    assert(block->v.calls == 1 && !block->v.hit && block->v.probes == 1);
    assert((block->sequence[0]&1023) == slot_i && block->v.epoch != p2.blocks[0].v.epoch);
    p2_boundary(&p2, &p2_local, plat_ns, 1, 90, 10, 0, 128, P2_WAIT, 3, 0, 0, 0);
    assert(!p2_local.block && p2.closed == 2 && !p2.lost);
    p2.mode = P2_SPARSE;
    p2_boundary(&p2, &p2_local, plat_ns, 1, 91, 11, 1, 129, P2_RETURN, plat_ns(), 0, 0, 0);
    block = p2_local.block;
    for (unsigned i=0; i<64; ++i) native_call(&cpu, mock_entry);
    P2Cost* cost = &block->v.family[P2_OTHER];
    assert(cost->count == 64 && cost->samples == 2 && cost->elapsed == cost->ns[P2_NATIVE]+cost->ns[P2_REST]);
    p2_begin(&p2_local);
    p2_begin(&p2_local);
    assert(!p2_current());
    p2_end(&p2_local, 0, 0, 0, 0, 0, 0, 0);
    assert(p2_current() && block->v.nested == 1);
    NvnOpList list = {0};
    assert(!nvn_oplist_append(&list, NVN_OP_NONE, NULL, 0));
    assert(block->v.failed == 1 && block->v.operations[P2_APPEND] == 1);
    p2_end(&p2_local, 0, 0, 0, 0, 0, 0, 0);
    assert(block->v.bad == 1);
    p2_boundary(&p2, &p2_local, plat_ns, 1, 91, 12, 2, 130, P2_WAIT, plat_ns(), 0, 0, 0);
    assert(!p2_local.block && block->v.bad == 2 && block->v.last_core == 2);
    p2.blocks[p2.started].state = 2;
    p2_boundary(&p2, &p2_local, plat_ns, 1, 91, 12, 2, 641, P2_RETURN, plat_ns(), 0, 0, 0);
    assert(!p2_local.block && p2.lost == 1);
    p2.mode = P2_COUNT;
    p2_boundary(&p2, &p2_local, plat_ns, -1, 91, 12, 2, 641, P2_RETURN, 10, 0, 0, 0);
    assert(!p2_local.block && p2.unknown == 1);
    p2_boundary(&p2, &p2_local, plat_ns, 1, 91, 12, 2, 641, P2_RETURN, 10, 0, 0, 0);
    block = p2_local.block;
    p2_begin(&p2_local);
    p2_family(P2_STATE);
    NvnOpCall call = {0};
    assert(nvn_oplist_append(&list, NVN_OP_CALL, &call, sizeof call));
    assert(block->v.bytes == sizeof call && block->v.operations[P2_APPEND] == 1);
    nvn_oplist_free(&list);
    p2_end(&p2_local, 5, 10, 9, 0, 1, 2, 7);
    assert(block->v.conflict == 1 && block->v.probes == 2 && block->v.family[P2_STATE].count == 1);
    assert(block->sequence[0] == (10u | 9u<<10 | 1u<<21 | P2_STATE<<22 | 7u<<25));
    block->v.calls = P2_LIMIT;
    p2_begin(&p2_local);
    p2_end(&p2_local, 5, 10, 9, 0, 1, 2, 7);
    assert(block->v.bad == 1 && block->v.calls == P2_LIMIT);
    p2_boundary(&p2, &p2_local, plat_ns, 1, 91, 12, 2, 641, P2_WAIT, 55, 0, 0, 0);
    /* Replacing slot + bumping g_native_slots_gen must invalidate TLS entry and dispatch handler B. */
    slots[slot_i].handler = w16_mock_handler_b;
    nvn_native_reset_caches();
    native_call(&cpu, mock_entry);
    assert(cpu.x[0] == 0xBBu && w16_mock_handler_b_calls == 1);
    slots[slot_i] = saved_slot;
    nvn_native_reset_caches();

    nvn_gt_profile_take(&gt, plat_ns());
    assert(gt.calls >= 3u);
    assert(gt.nvn_n[PROF_JOB2] == gt.calls && gt.nvn_ns[PROF_JOB2] > 0);
    nvn_gt_profile_register_threads(NULL, NULL);
    nvn_gt_profile_set(0, plat_ns());
}

typedef struct {
    u32 id;
    u64 cb_addr;
    u64 state_addr;
    int* stop;
} W17CbCtx;

#ifdef _WIN32
static DWORD WINAPI w17_pure_cb_thread(LPVOID arg) {
#else
static void* w17_pure_cb_thread(void* arg) {
#endif
    const W17CbCtx* c = arg;
    /* Runs pure CB recording while main thread holds exclusive objs_lock (would deadlock if any call took objs_lock). */
    assert(invoke("nvnCommandBufferInitialize", c->cb_addr, 0, 0, 0, 0));
    invoke("nvnCommandBufferBeginRecording", c->cb_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferBindUniformBuffer", c->cb_addr, 0u, 0u, 0x100000u, 256u);
    invoke("nvnCommandBufferBindColorState", c->cb_addr, c->state_addr, 0, 0, 0);
    invoke("nvnCommandBufferDrawElements", c->cb_addr, 4u, 2u, 3u, 0x100100u);
    const u64 h = invoke("nvnCommandBufferEndRecording", c->cb_addr, 0, 0, 0, 0);
    assert(h != 0);
    pm_lock(&lists_lock);
    nvn_list_unref(&lists, h);
    pm_unlock(&lists_lock);
    invoke("nvnCommandBufferFinalize", c->cb_addr, 0, 0, 0, 0);
    return 0;
}

#ifdef _WIN32
static DWORD WINAPI w17_cb_stress_worker(LPVOID arg) {
#else
static void* w17_cb_stress_worker(void* arg) {
#endif
    const W17CbCtx* c = arg;
    for (u32 iter = 0; iter < 64u; iter++) {
        assert(invoke("nvnCommandBufferInitialize", c->cb_addr, 0, 0, 0, 0));
        invoke("nvnCommandBufferBeginRecording", c->cb_addr, 0, 0, 0, 0);
        invoke("nvnCommandBufferBindUniformBuffer", c->cb_addr, 0u, 0u, 0x100000u, 256u);
        invoke("nvnCommandBufferBindColorState", c->cb_addr, c->state_addr, 0, 0, 0);
        invoke("nvnCommandBufferBindProgram", c->cb_addr, 0x3480u, 0x1Fu, 0, 0);
        invoke("nvnCommandBufferBindTexture", c->cb_addr, 0u, 0u, 0u, 0);
        invoke("nvnCommandBufferDrawElements", c->cb_addr, 4u, 2u, 3u, 0x100100u);
        const u64 h = invoke("nvnCommandBufferEndRecording", c->cb_addr, 0, 0, 0, 0);
        assert(h != 0);
        pm_lock(&lists_lock);
        nvn_list_unref(&lists, h);
        pm_unlock(&lists_lock);
        invoke("nvnCommandBufferFinalize", c->cb_addr, 0, 0, 0, 0);
    }
    return 0;
}

#ifdef _WIN32
static DWORD WINAPI w17_objs_mutator_thread(LPVOID arg) {
#else
static void* w17_objs_mutator_thread(void* arg) {
#endif
    const W17CbCtx* c = arg;
    u32 iter = 0;
    while (!__atomic_load_n(c->stop, __ATOMIC_ACQUIRE)) {
        const u64 baddr = 0x3800u + (u64)(iter & 15u) * 0x40u;
        const u64 bldr = 0x3700u;
        invoke("nvnBufferBuilderSetDefaults", bldr, 0, 0, 0, 0);
        invoke("nvnBufferBuilderSetStorage", bldr, MEMORY, 0x200u + (u64)(iter & 15u) * 0x40u, 0x40u, 0);
        invoke("nvnBufferInitialize", baddr, bldr, 0, 0, 0);
        invoke("nvnBufferFinalize", baddr, 0, 0, 0, 0);
        iter++;
    }
    return 0;
}

#ifdef _WIN32
static DWORD WINAPI w17_legacy_bind_buf_thread(LPVOID arg) {
#else
static void* w17_legacy_bind_buf_thread(void* arg) {
#endif
    const W17CbCtx* c = arg;
    assert(invoke("nvnCommandBufferInitialize", c->cb_addr, 0, 0, 0, 0));
    for (u32 iter = 0; iter < 200u; iter++) {
        invoke("nvnCommandBufferBeginRecording", c->cb_addr, 0, 0, 0, 0);
        /* Exercises bind_buffer_native_produce -> command_resolve_buffer under concurrent objs mutations (kills M4!). */
        invoke("nvnCommandBufferBindUniformBuffer", c->cb_addr, 0u, 0u, GPU_BASE + BUFFER_OFFSET, 128u);
        const u64 h = invoke("nvnCommandBufferEndRecording", c->cb_addr, 0, 0, 0, 0);
        assert(h != 0);
        pm_lock(&lists_lock);
        nvn_list_unref(&lists, h);
        pm_unlock(&lists_lock);
    }
    invoke("nvnCommandBufferFinalize", c->cb_addr, 0, 0, 0, 0);
    return 0;
}

typedef struct {
    u64 cb_addr;
    u64 arr_addr;
    u64 out_handle;
} W18DepthCtx;

#ifdef _WIN32
static DWORD WINAPI w18_depth_range_thread(LPVOID arg) {
#else
static void* w18_depth_range_thread(void* arg) {
#endif
    W18DepthCtx* c = arg;
    /* Runs SetDepthRange + SetDepthRanges WHILE main thread holds exclusive objs_lock (zero objs_lock!). */
    invoke("nvnCommandBufferBeginRecording", c->cb_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetDepthRange", c->cb_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetDepthRanges", c->cb_addr, 1u, 1u, c->arr_addr, 0);
    c->out_handle = invoke("nvnCommandBufferEndRecording", c->cb_addr, 0, 0, 0, 0);
    return 0;
}

static void test_wave18_depth_mode_and_program_cache(void) {
    /* T2: Single-device zero-objs_lock SetDepthRange/SetDepthRanges + SetDepthMode update (kills M2) + multi-device. */
    const u64 dev1 = 0x3900u, dev2 = 0x3940u, dev_bldr = 0x3980u, cb1 = 0x39C0u, cb2 = 0x3A00u, arr = 0x3A40u;
    gw32(arr, 0x3F000000u);
    gw32(arr + 4, 0x3F800000u);
    /* Reset device depth_mode cache cleanly to test single-device fast path from a fresh state. */
    nvn_native_reset_caches();
    invoke("nvnDeviceBuilderSetDefaults", dev_bldr, 0, 0, 0, 0);
    assert(invoke("nvnDeviceInitialize", dev1, dev_bldr, 0, 0, 0));
    assert(__atomic_load_n(&g_depth_mode_device, __ATOMIC_ACQUIRE) == dev1);
    assert(invoke("nvnCommandBufferInitialize", cb1, dev1, 0, 0, 0));
    invoke("nvnDeviceSetDepthMode", dev1, 1u, 0, 0, 0);

    W18DepthCtx dctx = {cb1, arr, 0};
    objs_lock_take();
#ifdef _WIN32
    HANDLE dth = CreateThread(NULL, 0, w18_depth_range_thread, &dctx, 0, NULL);
    assert(dth != NULL);
    assert(WaitForSingleObject(dth, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(dth);
#else
    pthread_t dth;
    assert(!pthread_create(&dth, NULL, w18_depth_range_thread, &dctx));
    assert(!pthread_join(dth, NULL));
#endif
    pm_unlock(&objs_lock);
    assert(dctx.out_handle != 0);
    {
        const NvnOpList* list = nvn_list_find(&lists, dctx.out_handle);
        assert(list && list->ops == 2u);
        size_t pos = 0;
        NvnOpHeader hdr;
        const void* payload;
        for (int i = 0; i < 2; i++) {
            assert(nvn_oplist_next(list, &pos, &hdr, &payload) && hdr.code == NVN_OP_SET_DEPTH_RANGE);
            NvnOpDepthRange dr;
            memcpy(&dr, payload, sizeof dr);
            assert(dr.depth_mode == 1u); /* kills M2 if SetDepthMode fails to update g_depth_mode_val */
        }
    }
    pm_lock(&lists_lock);
    nvn_list_unref(&lists, dctx.out_handle);
    pm_unlock(&lists_lock);

    /* Multi-device fallback: initializing a second device sets UINT64_MAX sentinel and reads each device safely. */
    assert(invoke("nvnDeviceInitialize", dev2, dev_bldr, 0, 0, 0));
    assert(__atomic_load_n(&g_depth_mode_device, __ATOMIC_ACQUIRE) == UINT64_MAX);
    invoke("nvnDeviceSetDepthMode", dev2, 0u, 0, 0, 0);
    assert(invoke("nvnCommandBufferInitialize", cb2, dev2, 0, 0, 0));
    invoke("nvnCommandBufferBeginRecording", cb2, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetDepthRange", cb2, 0, 0, 0, 0);
    const u64 h2 = invoke("nvnCommandBufferEndRecording", cb2, 0, 0, 0, 0);
    assert(h2 != 0);
    {
        const NvnOpList* list = nvn_list_find(&lists, h2);
        size_t pos = 0;
        NvnOpHeader hdr;
        const void* payload = NULL;
        assert(list && nvn_oplist_next(list, &pos, &hdr, &payload) && hdr.code == NVN_OP_SET_DEPTH_RANGE);
        NvnOpDepthRange dr;
        memcpy(&dr, payload, sizeof dr);
        assert(dr.depth_mode == 0u);
    }
    pm_lock(&lists_lock);
    nvn_list_unref(&lists, h2);
    pm_unlock(&lists_lock);
    invoke("nvnCommandBufferFinalize", cb1, 0, 0, 0, 0);
    invoke("nvnCommandBufferFinalize", cb2, 0, 0, 0, 0);

    /* T3: Cached ProgramRec bind words & NvnNativeBindProgram parity across full mask, partial mask, and re-SetShaders (kills M3). */
    const int saved_native = g_nvn_asagiri_native;
    g_nvn_asagiri_native = 1;
    const u64 prog = 0x3A80u, entry_a = 0x3B00u, hdr_a = 0x2000u, pcb = 0x3AC0u;
    assert(invoke("nvnProgramInitialize", prog, DEVICE, 0, 0, 0));
    assert(invoke("nvnCommandBufferInitialize", pcb, DEVICE, 0, 0, 0));
    /* Build a valid fragment shader header at hdr_a (code_offset 0x1000). */
    memset(guest + hdr_a, 0, 0x800u);
    gw32(hdr_a + 4, NVN_PROGRAM_HEADER_VERSION);
    gw32(hdr_a + 8, NVN_PROGRAM_LAYOUT_FIRST);
    gw32(hdr_a + 12, NVN_PROGRAM_HEADER_SIZE);
    gw32(hdr_a + 16, NVN_PROGRAM_HEADER_KIND);
    gw32(hdr_a + NVN_PROGRAM_STAGE_OFFSET, NVN_PROGRAM_STAGE_FRAGMENT);
    gw32(hdr_a + PROGRAM_HEADER_CODE_OFFSET, 0x1000u);
    gw64(entry_a, 0u);
    gw64(entry_a + 8, hdr_a);
    assert(invoke("nvnProgramSetShaders", prog, 1u, entry_a, 0, 0));

    invoke("nvnCommandBufferBeginRecording", pcb, 0, 0, 0, 0);
    invoke("nvnCommandBufferBindProgram", pcb, prog, (1u << NVN_PROGRAM_STAGE_FRAGMENT), 0, 0);
    const u64 hp1 = invoke("nvnCommandBufferEndRecording", pcb, 0, 0, 0, 0);
    assert(hp1 != 0);
    const NvnOpList* lp1 = nvn_list_find(&lists, hp1);
    const void* blk1 = NULL;
    u32 nb1_bytes = 0;
    assert(lp1 && nvn_side_find(lp1->side, 0u, &blk1, &nb1_bytes) && nb1_bytes >= sizeof(NvnNativeHeader) &&
           nb1_bytes <= sizeof(NvnNativeBindProgram));
    /* Verify cached native block matches fresh program_native_build() byte-for-byte. */
    {
        size_t pos = 0;
        NvnOpHeader hdr;
        const void* payload;
        assert(nvn_oplist_next(lp1, &pos, &hdr, &payload) && hdr.code == NVN_OP_BIND_PROGRAM);
        NvnOpBindProgram op;
        memcpy(&op, payload, sizeof op);
        NvnNativeBindProgram ref;
        program_native_build(&op, nvn_objtab_find(&objs, prog)->generation, &ref);
        assert(nb1_bytes == ref.header.native_bytes && memcmp(blk1, &ref, nb1_bytes) == 0);
    }

    /* Update shader code_offset via second nvnProgramSetShaders (kills M3 if stale cached_native reused!). */
    gw32(hdr_a + PROGRAM_HEADER_CODE_OFFSET, 0x2400u);
    assert(invoke("nvnProgramSetShaders", prog, 1u, entry_a, 0, 0));
    invoke("nvnCommandBufferBeginRecording", pcb, 0, 0, 0, 0);
    invoke("nvnCommandBufferBindProgram", pcb, prog, (1u << NVN_PROGRAM_STAGE_FRAGMENT), 0, 0);
    /* Also test partial/superset stage mask fallback path (stage_mask != program->stage_mask). */
    invoke("nvnCommandBufferBindProgram", pcb, prog, NVN_PROGRAM_STAGE_MASK_ALL, 0, 0);
    const u64 hp2 = invoke("nvnCommandBufferEndRecording", pcb, 0, 0, 0, 0);
    assert(hp2 != 0);
    const NvnOpList* lp2 = nvn_list_find(&lists, hp2);
    const void* blk2 = NULL;
    u32 nb2_bytes = 0;
    assert(lp2 && nvn_side_find(lp2->side, 0u, &blk2, &nb2_bytes) && nb2_bytes == nb1_bytes);
    assert(memcmp(blk2, blk1, nb2_bytes) != 0);
    {
        size_t pos = 0;
        NvnOpHeader hdr;
        const void* payload;
        assert(nvn_oplist_next(lp2, &pos, &hdr, &payload) && hdr.code == NVN_OP_BIND_PROGRAM);
        NvnOpBindProgram op;
        memcpy(&op, payload, sizeof op);
        NvnNativeBindProgram ref;
        program_native_build(&op, nvn_objtab_find(&objs, prog)->generation, &ref);
        assert(nb2_bytes == ref.header.native_bytes && memcmp(blk2, &ref, nb2_bytes) == 0);
        /* Check ordinal 1 (fallback path with superset stage_mask). */
        const void* blk3 = NULL;
        u32 nb3_bytes = 0;
        assert(nvn_side_find(lp2->side, 1u, &blk3, &nb3_bytes));
        assert(nvn_oplist_next(lp2, &pos, &hdr, &payload) && hdr.code == NVN_OP_BIND_PROGRAM);
        memcpy(&op, payload, sizeof op);
        program_native_build(&op, nvn_objtab_find(&objs, prog)->generation, &ref);
        assert(nb3_bytes == ref.header.native_bytes && memcmp(blk3, &ref, nb3_bytes) == 0);
    }

    pm_lock(&lists_lock);
    nvn_list_unref(&lists, hp1);
    nvn_list_unref(&lists, hp2);
    pm_unlock(&lists_lock);
    invoke("nvnCommandBufferFinalize", pcb, 0, 0, 0, 0);
    invoke("nvnProgramFinalize", prog, 0, 0, 0, 0);
    g_nvn_asagiri_native = saved_native;
}

static void test_wave17_cb_stripes_and_profile(void) {
    const int saved_native = g_nvn_asagiri_native;
    const int saved_live = __atomic_load_n(&g_nvn_asagiri_live, __ATOMIC_ACQUIRE);

    /* T2 + T4 (part 1): with g_nvn_asagiri_live == 1, pure CB recording + BindUniformBuffer completes
       WHILE main thread holds exclusive objs_lock (zero objs_lock acquisition on pure CB handlers!). */
    const u64 state_addr = 0x3500u;
    const u64 prog_addr = 0x3480u;
    invoke("nvnColorStateSetDefaults", state_addr, 0, 0, 0, 0);
    assert(invoke("nvnProgramInitialize", prog_addr, DEVICE, 0, 0, 0));
    g_nvn_asagiri_native = 1;
    __atomic_store_n(&g_nvn_asagiri_live, 1, __ATOMIC_RELEASE);
    W17CbCtx pure_ctx = {0u, 0x3600u, state_addr, NULL};
    objs_lock_take();
#ifdef _WIN32
    HANDLE pth = CreateThread(NULL, 0, w17_pure_cb_thread, &pure_ctx, 0, NULL);
    assert(pth != NULL);
    assert(WaitForSingleObject(pth, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(pth);
#else
    pthread_t pth;
    assert(!pthread_create(&pth, NULL, w17_pure_cb_thread, &pure_ctx));
    assert(!pthread_join(pth, NULL));
#endif
    pm_unlock(&objs_lock);

    /* T2 (part 2): 4 CB threads (mixing pure CB ops + objs-reading BindTexture/BindProgram) + 1 objs mutator thread. */
    int stop = 0;
    W17CbCtx workers[4];
    for (u32 i = 0; i < 4u; i++) workers[i] = (W17CbCtx){i, 0x3100u + (u64)i * 0x80u, state_addr, &stop};
    W17CbCtx mut_ctx = {99u, 0u, 0u, &stop};
#ifdef _WIN32
    HANDLE mth = CreateThread(NULL, 0, w17_objs_mutator_thread, &mut_ctx, 0, NULL);
    HANDLE wth[4];
    assert(mth != NULL);
    for (u32 i = 0; i < 4u; i++) {
        wth[i] = CreateThread(NULL, 0, w17_cb_stress_worker, &workers[i], 0, NULL);
        assert(wth[i] != NULL);
    }
    for (u32 i = 0; i < 4u; i++) {
        assert(WaitForSingleObject(wth[i], INFINITE) == WAIT_OBJECT_0);
        CloseHandle(wth[i]);
    }
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    assert(WaitForSingleObject(mth, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(mth);
#else
    pthread_t mth, wth[4];
    assert(!pthread_create(&mth, NULL, w17_objs_mutator_thread, &mut_ctx));
    for (u32 i = 0; i < 4u; i++) assert(!pthread_create(&wth[i], NULL, w17_cb_stress_worker, &workers[i]));
    for (u32 i = 0; i < 4u; i++) assert(!pthread_join(wth[i], NULL));
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    assert(!pthread_join(mth, NULL));
#endif

    /* T4 (part 2, kills M4 under TSan): g_nvn_asagiri_live == 0 MUST hold shared objs_lock around
       command_resolve_buffer() in bind_buffer_native_produce() under concurrent objs table mutations. */
    __atomic_store_n(&g_nvn_asagiri_live, 0, __ATOMIC_RELEASE);
    stop = 0;
    W17CbCtx leg_ctx = {0u, 0x3680u, state_addr, &stop};
#ifdef _WIN32
    mth = CreateThread(NULL, 0, w17_objs_mutator_thread, &mut_ctx, 0, NULL);
    HANDLE lth = CreateThread(NULL, 0, w17_legacy_bind_buf_thread, &leg_ctx, 0, NULL);
    assert(mth != NULL && lth != NULL);
    assert(WaitForSingleObject(lth, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(lth);
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    assert(WaitForSingleObject(mth, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(mth);
#else
    pthread_t lth;
    assert(!pthread_create(&mth, NULL, w17_objs_mutator_thread, &mut_ctx));
    assert(!pthread_create(&lth, NULL, w17_legacy_bind_buf_thread, &leg_ctx));
    assert(!pthread_join(lth, NULL));
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    assert(!pthread_join(mth, NULL));
#endif

    /* T5: non-overlapping TSC nvn_gt_us (EndRecording adds ONLY to end_ns, NEVER cmd_ns). */
    const u64 prof_cb = 0x36C0u;
    assert(invoke("nvnCommandBufferInitialize", prof_cb, 0, 0, 0, 0));
    invoke("nvnCommandBufferBeginRecording", prof_cb, 0, 0, 0, 0);
    nvn_gt_profile_set(1, plat_ns());
    NvnGtProfile gt = {0};
    nvn_gt_profile_take(&gt, plat_ns());
    const u64 h_end_only = invoke("nvnCommandBufferEndRecording", prof_cb, 0, 0, 0, 0);
    assert(h_end_only != 0);
    nvn_gt_profile_take(&gt, plat_ns());
    assert(gt.end_ns > 0u && gt.cmd_ns == 0u && gt.state_ns == 0u);
    pm_lock(&lists_lock);
    nvn_list_unref(&lists, h_end_only);
    pm_unlock(&lists_lock);

    invoke("nvnColorStateSetDefaults", state_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferBeginRecording", prof_cb, 0, 0, 0, 0);
    invoke("nvnCommandBufferBindColorState", prof_cb, state_addr, 0, 0, 0);
    const u64 h_full = invoke("nvnCommandBufferEndRecording", prof_cb, 0, 0, 0, 0);
    assert(h_full != 0);
    nvn_gt_profile_take(&gt, plat_ns());
    assert(gt.cmd_ns > 0u && gt.end_ns > 0u && gt.state_ns > 0u);
    pm_lock(&lists_lock);
    nvn_list_unref(&lists, h_full);
    pm_unlock(&lists_lock);
    nvn_gt_profile_set(0, plat_ns());
    invoke("nvnCommandBufferFinalize", prof_cb, 0, 0, 0, 0);
    invoke("nvnProgramFinalize", prog_addr, 0, 0, 0, 0);

    __atomic_store_n(&g_nvn_asagiri_live, saved_live, __ATOMIC_RELEASE);
    g_nvn_asagiri_native = saved_native;
}

static void test_wave16_skip_bind_buffer_side(CommandBufferRec* cb) {
    /* T4: g_nvn_asagiri_live == 1 skips NvnNativeBindBuffer side block, preserves BindTexture (kills M4),
       and legacy nvn_replay still replays BindBuffer cleanly without a side block. */
    const int saved_native = g_nvn_asagiri_native;
    const int saved_live = __atomic_load_n(&g_nvn_asagiri_live, __ATOMIC_ACQUIRE);
    g_nvn_asagiri_native = 1;
    __atomic_store_n(&g_nvn_asagiri_live, 1, __ATOMIC_RELEASE);
    const u64 h = record_commands(cb);
    const NvnOpList* list = nvn_list_find(&lists, h);
    assert(list && list->ops == 9u && list->side != NULL);
    /* Ordinals 2 & 5 (NVN_OP_BIND_TEXTURE) MUST still have NvnNativeBindTexture side blocks (kills M4!). */
    for (u32 i = 2; i <= 5; i += 3) {
        const NvnNativeBindTexture* t = side_block(list, i, sizeof *t);
        assert(t->resolved && t->texture == TEXTURE && t->generation == nvn_objtab_find(&objs, TEXTURE)->native_epoch);
    }
    /* Ordinal 6 (NVN_OP_BIND_BUFFER) MUST have NO side block when g_nvn_asagiri_live == 1. */
    const void* b_block = NULL;
    u32 b_bytes = 0;
    assert(!nvn_side_find(list->side, 6u, &b_block, &b_bytes));
    /* Legacy replay still executes NVN_OP_BIND_BUFFER via raw path (2 native textures used, 0 fallbacks). */
    replay(list, 2u, 0u);
    __atomic_store_n(&g_nvn_asagiri_live, saved_live, __ATOMIC_RELEASE);
    g_nvn_asagiri_native = saved_native;
}

static void test_wave19_tex_cache_and_gt_cat(void) {
    /* T2 (kills M4 & M5): 64-entry TLS texture resolve cache hit, re-register gen bump, and finalize epoch bump. */
    const int saved_native = g_nvn_asagiri_native;
    g_nvn_asagiri_native = 1;
    const u64 mem_gen = nvn_objtab_find(&objs, MEMORY)->generation;
    const u64 tex_b = 0x3940u, cb_addr = 0x3980u, state_addr = 0x39C0u, prog_addr = 0x3A00u;
    TextureRec* tb = rec_get(tex_b, NVN_OBJ_TEXTURE, sizeof *tb);
    nvn_texture_builder_defaults(&tb->builder);
    tb->builder.pool = MEMORY;
    tb->pool_generation = (u32)mem_gen;
    tb->builder.format = 0x25;
    tb->layout = (NvnTextureLayout){.width = 16, .height = 8, .depth = 1, .levels = 1,
                                    .tile_x = 3, .tile_y = 1, .tile_z = 2, .layer_stride = 0x1000};
    tb->address = 0x0412349000ull;

    assert(invoke("nvnCommandBufferInitialize", cb_addr, 0, 0, 0, 0));
    /* First bind populates t_tex_resolve_cache for (POOL_B, INDEX) -> TEXTURE. */
    invoke("nvnTexturePoolRegisterTexture", POOL_B, INDEX, TEXTURE, 0, 0);
    invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetTexturePool", cb_addr, POOL_B, 0, 0, 0);
    invoke("nvnCommandBufferBindTexture", cb_addr, 0, 0, INDEX, 0);
    invoke("nvnCommandBufferBindTexture", cb_addr, 0, 1, INDEX, 0);
    u64 h1 = invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0);
    const NvnOpList* l1 = nvn_list_find(&lists, h1);
    assert(l1 && l1->ops == 3u);
    const NvnNativeBindTexture* bt1 = side_block(l1, 1u, sizeof *bt1);
    const NvnNativeBindTexture* bt2 = side_block(l1, 2u, sizeof *bt2);
    assert(bt1->resolved && bt1->texture == TEXTURE);
    assert(bt2->resolved && bt2->texture == TEXTURE);

    /* Re-register tex_b at the SAME INDEX in POOL_B: MUST bump g_tex_resolve_gen and resolve tex_b (kills M4). */
    invoke("nvnTexturePoolRegisterTexture", POOL_B, INDEX, tex_b, 0, 0);
    invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetTexturePool", cb_addr, POOL_B, 0, 0, 0);
    invoke("nvnCommandBufferBindTexture", cb_addr, 0, 0, INDEX, 0);
    u64 h2 = invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0);
    const NvnOpList* l2 = nvn_list_find(&lists, h2);
    assert(l2 && l2->ops == 2u);
    const NvnNativeBindTexture* bt3 = side_block(l2, 1u, sizeof *bt3);
    assert(bt3->resolved && bt3->texture == tex_b);

    /* Finalize tex_b: MUST bump objs.epoch and invalidate TLS cache so BindTexture is unresolved (kills M5). */
    invoke("nvnTextureFinalize", tex_b, 0, 0, 0, 0);
    invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetTexturePool", cb_addr, POOL_B, 0, 0, 0);
    invoke("nvnCommandBufferBindTexture", cb_addr, 0, 0, INDEX, 0);
    u64 h3 = invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0);
    const NvnOpList* l3 = nvn_list_find(&lists, h3);
    assert(l3 && l3->ops == 2u);
    const NvnNativeBindTexture* bt4 = side_block(l3, 1u, sizeof *bt4);
    assert(!bt4->resolved && bt4->texture == 0u);

    /* Restore TEXTURE at INDEX for T3. */
    invoke("nvnTexturePoolRegisterTexture", POOL_B, INDEX, TEXTURE, 0, 0);

    /* T3: opt-in nvn_gt_us category split (buf, tex, prog, state, draw all > 0 and sum <= cmd_ns + 5). */
    invoke("nvnColorStateSetDefaults", state_addr, 0, 0, 0, 0);
    assert(invoke("nvnProgramInitialize", prog_addr, DEVICE, 0, 0, 0));
    nvn_gt_profile_set(1, plat_ns());
    NvnGtProfile gt = {0};
    nvn_gt_profile_take(&gt, plat_ns());
    invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferBindUniformBuffer", cb_addr, 0, 0, GPU_BASE + BUFFER_OFFSET, 64);
    invoke("nvnCommandBufferSetTexturePool", cb_addr, POOL_B, 0, 0, 0);
    invoke("nvnCommandBufferBindTexture", cb_addr, 0, 0, INDEX, 0);
    invoke("nvnCommandBufferBindProgram", cb_addr, prog_addr, 0x11u, 0, 0);
    invoke("nvnCommandBufferBindColorState", cb_addr, state_addr, 0, 0, 0);
    invoke("nvnCommandBufferDrawElements", cb_addr, 4u, 1u, 3u, GPU_BASE + BUFFER_OFFSET);
    u64 h4 = invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0);
    assert(h4 != 0);
    nvn_gt_profile_take(&gt, plat_ns());
    assert(gt.cmd_buf_ns > 0u && gt.cmd_tex_ns > 0u && gt.cmd_prog_ns > 0u &&
           gt.cmd_state_ns > 0u && gt.cmd_draw_ns > 0u);
    assert(gt.cmd_buf_ns + gt.cmd_tex_ns + gt.cmd_prog_ns + gt.cmd_state_ns + gt.cmd_draw_ns <= gt.cmd_ns + 5u);
    nvn_gt_profile_set(0, plat_ns());

    pm_lock(&lists_lock);
    nvn_list_unref(&lists, h1);
    nvn_list_unref(&lists, h2);
    nvn_list_unref(&lists, h3);
    nvn_list_unref(&lists, h4);
    pm_unlock(&lists_lock);
    invoke("nvnProgramFinalize", prog_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferFinalize", cb_addr, 0, 0, 0, 0);
    g_nvn_asagiri_native = saved_native;
}

typedef struct {
    u32 tid;
    u64 cb_addr;
    u64 leaf_handle;
    u64 state_color;
    u64 state_va;
    int* stop;
} W20WorkerCtx;

#ifdef _WIN32
static DWORD WINAPI w20_lists_worker(LPVOID p) {
#else
static void* w20_lists_worker(void* p) {
#endif
    W20WorkerCtx* ctx = (W20WorkerCtx*)p;
    const u64 h_slot = 0x3E00u + (u64)ctx->tid * 32u;
    const u64 ctrl_mem = 0x100000u + (u64)ctx->tid * 0x1000u;
    for (int r = 0; r < 120; r++) {
        gw64(h_slot, ctx->leaf_handle);
        invoke("nvnCommandBufferAddControlMemory", ctx->cb_addr, ctrl_mem, 0x1000u, 0, 0);
        invoke("nvnCommandBufferBeginRecording", ctx->cb_addr, 0, 0, 0, 0);
        invoke("nvnCommandBufferCallCommands", ctx->cb_addr, 1u, h_slot, 0, 0);
        invoke("nvnCommandBufferCopyCommands", ctx->cb_addr, 1u, h_slot, 0, 0);
        invoke("nvnCommandBufferBindColorState", ctx->cb_addr, ctx->state_color, 0, 0, 0);
        invoke("nvnCommandBufferBindVertexAttribState", ctx->cb_addr, 1u, ctx->state_va, 0, 0);
        u64 h = invoke("nvnCommandBufferEndRecording", ctx->cb_addr, 0, 0, 0, 0);
        assert(h != 0u);
    }
    return 0;
}

#ifdef _WIN32
static DWORD WINAPI w20_state_mutator(LPVOID p) {
#else
static void* w20_state_mutator(void* p) {
#endif
    W20WorkerCtx* ctx = (W20WorkerCtx*)p;
    u32 iter = 0;
    while (!__atomic_load_n(ctx->stop, __ATOMIC_ACQUIRE)) {
        invoke("nvnColorStateSetBlendEnable", ctx->state_color, 0u, iter & 1u, 0, 0);
        invoke("nvnVertexAttribStateSetFormat", ctx->state_va, (iter & 7u) + 1u, (iter & 15u) * 4u, 0, 0);
        iter++;
    }
    return 0;
}

static void test_wave20_lists_state_and_gt_cat(void) {
    const int saved_native = g_nvn_asagiri_native;
    g_nvn_asagiri_native = 1;
    const u64 cb_src = 0x3A40u, cb_dst = 0x3A80u, cb_call = 0x3AC0u;
    const u64 st_color = 0x3B00u, st_va = 0x3B40u, prog_addr = 0x3B80u;
    assert(invoke("nvnCommandBufferInitialize", cb_src, 0, 0, 0, 0));
    assert(invoke("nvnCommandBufferInitialize", cb_dst, 0, 0, 0, 0));
    assert(invoke("nvnCommandBufferInitialize", cb_call, 0, 0, 0, 0));
    invoke("nvnColorStateSetDefaults", st_color, 0, 0, 0, 0);
    invoke("nvnColorStateSetBlendEnable", st_color, 0u, 1u, 0, 0);
    invoke("nvnVertexAttribStateSetDefaults", st_va, 0, 0, 0, 0);
    invoke("nvnVertexAttribStateSetFormat", st_va, 5u, 12u, 0, 0);

    /* T1(a) (kills M1): fast block nvn_oplist_copy preserves ops, rebased side ordinals, pool summary, and CALLs. */
    invoke("nvnCommandBufferBeginRecording", cb_src, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetViewport", cb_src, 0, 0, 128, 64);
    invoke("nvnCommandBufferDrawArrays", cb_src, 4u, 0u, 3u, 0);
    const u64 h_plain = invoke("nvnCommandBufferEndRecording", cb_src, 0, 0, 0, 0);

    invoke("nvnCommandBufferBeginRecording", cb_src, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetTexturePool", cb_src, POOL_B, 0, 0, 0);
    invoke("nvnCommandBufferBindTexture", cb_src, 0, 0, INDEX, 0);
    invoke("nvnCommandBufferBindColorState", cb_src, st_color, 0, 0, 0);
    invoke("nvnCommandBufferBindVertexAttribState", cb_src, 1u, st_va, 0, 0);
    const u64 h_side = invoke("nvnCommandBufferEndRecording", cb_src, 0, 0, 0, 0);

    gw64(0x3D80u, h_side);
    invoke("nvnCommandBufferBeginRecording", cb_call, 0, 0, 0, 0);
    invoke("nvnCommandBufferCallCommands", cb_call, 1u, 0x3D80u, 0, 0);
    const u64 h_with_call = invoke("nvnCommandBufferEndRecording", cb_call, 0, 0, 0, 0);

    /* Record 2 prefix ops in cb_dst (base=2), then CopyCommands(h_plain, h_side, h_with_call). */
    gw64(0x3D90u, h_plain);
    gw64(0x3D98u, h_side);
    gw64(0x3DA0u, h_with_call);
    invoke("nvnCommandBufferBeginRecording", cb_dst, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetViewport", cb_dst, 0, 0, 64, 64);
    invoke("nvnCommandBufferBarrier", cb_dst, 1u, 0, 0, 0);
    invoke("nvnCommandBufferCopyCommands", cb_dst, 3u, 0x3D90u, 0, 0);
    CommandBufferRec* dst_rec = test_find_cb(cb_dst);
    assert(dst_rec && dst_rec->texture_pool == POOL_B);
    const u64 h_copied = invoke("nvnCommandBufferEndRecording", cb_dst, 0, 0, 0, 0);
    const NvnOpList* l_copied = nvn_list_find(&lists, h_copied);
    /* 2 prefix + 2 plain + 4 side + 1 CALL = 9 ops; side records from h_side (ordinals 1,2,3) MUST be at 5,6,7! */
    assert(l_copied && l_copied->ops == 9u && l_copied->side != NULL && nvn_side_valid(l_copied->side));
    const NvnNativeBindTexture* bt_rebased = side_block(l_copied, 5u, sizeof *bt_rebased);
    assert(bt_rebased->resolved && bt_rebased->texture == TEXTURE);
    const void* b_blk = NULL;
    u32 b_len = 0;
    assert(nvn_side_find(l_copied->side, 6u, &b_blk, &b_len) && b_len == sizeof(NvnNativeBindStateColor));
    assert(nvn_side_find(l_copied->side, 7u, &b_blk, &b_len) && b_len > sizeof(NvnNativeHeader));
    /* No stale unrebased side record at ordinal 1! (kills M1) */
    assert(!nvn_side_find(l_copied->side, 1u, &b_blk, &b_len));

    /* T2(a) (kills M2 & M3): lock-free TLS state cache invalidates on setter mutation and on state_stripes_free(). */
    invoke("nvnCommandBufferBeginRecording", cb_dst, 0, 0, 0, 0);
    invoke("nvnCommandBufferBindColorState", cb_dst, st_color, 0, 0, 0);
    invoke("nvnCommandBufferBindVertexAttribState", cb_dst, 1u, st_va, 0, 0);
    const u64 h_st1 = invoke("nvnCommandBufferEndRecording", cb_dst, 0, 0, 0, 0);
    const NvnOpList* l_st1 = nvn_list_find(&lists, h_st1);
    const NvnNativeBindStateColor* cs1 = side_block(l_st1, 0u, sizeof *cs1);
    assert(cs1->blend_enable[0] == 1u);

    /* Mutate state objects via setters (MUST bump st->val_gen, kills M2). */
    invoke("nvnColorStateSetBlendEnable", st_color, 0u, 0u, 0, 0);
    invoke("nvnVertexAttribStateSetFormat", st_va, 9u, 24u, 0, 0);
    invoke("nvnCommandBufferBeginRecording", cb_dst, 0, 0, 0, 0);
    invoke("nvnCommandBufferBindColorState", cb_dst, st_color, 0, 0, 0);
    invoke("nvnCommandBufferBindVertexAttribState", cb_dst, 1u, st_va, 0, 0);
    const u64 h_st2 = invoke("nvnCommandBufferEndRecording", cb_dst, 0, 0, 0, 0);
    const NvnOpList* l_st2 = nvn_list_find(&lists, h_st2);
    const NvnNativeBindStateColor* cs2 = side_block(l_st2, 0u, sizeof *cs2);
    assert(cs2->blend_enable[0] == 0u);
    /* Verify updated vertex attrib format=9, offset=24 (GB2 exact 4-byte copy!). */
    const void* va2_blk = NULL;
    u32 va2_len = 0;
    assert(nvn_side_find(l_st2->side, 1u, &va2_blk, &va2_len) &&
           va2_len == sizeof(NvnNativeHeader) + sizeof(NvnNativeVertexAttrib));
    const NvnNativeBindVertexAttrib* va2 = va2_blk;
    assert(va2->attribs[0].format_index == 9u && va2->attribs[0].relative_offset == 24u);

    /* Mutate blend back to 1, bind to warm TLS cache, then reset state_stripes_free() (kills M3). */
    invoke("nvnColorStateSetBlendEnable", st_color, 0u, 1u, 0, 0);
    invoke("nvnCommandBufferBeginRecording", cb_dst, 0, 0, 0, 0);
    invoke("nvnCommandBufferBindColorState", cb_dst, st_color, 0, 0, 0);
    const u64 h_st3 = invoke("nvnCommandBufferEndRecording", cb_dst, 0, 0, 0, 0);
    const NvnNativeBindStateColor* cs3 = side_block(nvn_list_find(&lists, h_st3), 0u, sizeof *cs3);
    assert(cs3->blend_enable[0] == 1u);
    state_stripes_free();
    invoke("nvnCommandBufferBeginRecording", cb_dst, 0, 0, 0, 0);
    invoke("nvnCommandBufferBindColorState", cb_dst, st_color, 0, 0, 0);
    const u64 h_st4 = invoke("nvnCommandBufferEndRecording", cb_dst, 0, 0, 0, 0);
    /* Default color state has blend_enable[0] == 0 (kills M3 if TLS served stale 1!). */
    const NvnNativeBindStateColor* cs4 = side_block(nvn_list_find(&lists, h_st4), 0u, sizeof *cs4);
    assert(cs4->blend_enable[0] == 0u);

    /* Multisample state has record_words=6 (> NVN_STATE_WORDS_MAX=5): verify cold, TLS hit, mutation, and default. */
    const u64 st_ms = 0x3B50u, st_ms_uninit = 0x3B68u;
    invoke("nvnMultisampleStateSetDefaults", st_ms, 0, 0, 0, 0);
    invoke("nvnMultisampleStateSetMultisampleEnable", st_ms, 1u, 0, 0, 0);
    invoke("nvnMultisampleStateSetSamples", st_ms, 4u, 0, 0, 0);
    invoke("nvnMultisampleStateSetAlphaToCoverageEnable", st_ms, 1u, 0, 0, 0);
    invoke("nvnCommandBufferBeginRecording", cb_dst, 0, 0, 0, 0);
    invoke("nvnCommandBufferBindMultisampleState", cb_dst, st_ms, 0, 0, 0);
    invoke("nvnCommandBufferBindMultisampleState", cb_dst, st_ms, 0, 0, 0);
    invoke("nvnCommandBufferBindMultisampleState", cb_dst, st_ms_uninit, 0, 0, 0);
    const u64 h_ms1 = invoke("nvnCommandBufferEndRecording", cb_dst, 0, 0, 0, 0);
    const NvnOpList* l_ms1 = nvn_list_find(&lists, h_ms1);
    const NvnNativeBindStateMultisample* ms_cold = side_block(l_ms1, 0u, sizeof *ms_cold);
    const NvnNativeBindStateMultisample* ms_tls = side_block(l_ms1, 1u, sizeof *ms_tls);
    const NvnNativeBindStateMultisample* ms_def = side_block(l_ms1, 2u, sizeof *ms_def);
    assert(ms_cold->enable == 1u && ms_cold->samples == 4u && ms_cold->alpha_to_coverage_enable == 1u);
    assert(ms_tls->enable == 1u && ms_tls->samples == 4u && ms_tls->alpha_to_coverage_enable == 1u);
    assert(ms_def->enable == 1u && ms_def->dither == 1u && ms_def->samples == 0u &&
           ms_def->alpha_to_coverage_enable == 0u && ms_def->sample_locations[0] == 0x88888888u);
    invoke("nvnMultisampleStateSetMultisampleEnable", st_ms, 0u, 0, 0, 0);
    invoke("nvnMultisampleStateSetSamples", st_ms, 1u, 0, 0, 0);
    invoke("nvnMultisampleStateSetAlphaToCoverageEnable", st_ms, 0u, 0, 0, 0);
    invoke("nvnCommandBufferBeginRecording", cb_dst, 0, 0, 0, 0);
    invoke("nvnCommandBufferBindMultisampleState", cb_dst, st_ms, 0, 0, 0);
    const u64 h_ms2 = invoke("nvnCommandBufferEndRecording", cb_dst, 0, 0, 0, 0);
    const NvnNativeBindStateMultisample* ms_mut = side_block(nvn_list_find(&lists, h_ms2), 0u, sizeof *ms_mut);
    assert(ms_mut->enable == 0u && ms_mut->samples == 1u && ms_mut->alpha_to_coverage_enable == 0u);
    nvn_list_unref(&lists, h_ms1);
    nvn_list_unref(&lists, h_ms2);

    /* T1(b) + T2(b): 3 workers (shared lists_lock + TLS state cache) + 1 state mutator + 1 shared serializer (TSan). */
    const u64 w_cb[3] = {0x3BC0u, 0x3C00u, 0x3C40u};
    for (int i = 0; i < 3; i++) assert(invoke("nvnCommandBufferInitialize", w_cb[i], 0, 0, 0, 0));
    int stop = 0;
    W20WorkerCtx mctx = {0u, 0u, h_side, st_color, st_va, &stop};
    W20WorkerCtx wctx[3];
    for (u32 i = 0; i < 3u; i++) wctx[i] = (W20WorkerCtx){i, w_cb[i], h_side, st_color, st_va, &stop};
#ifdef _WIN32
    HANDLE mth = CreateThread(NULL, 0, w20_state_mutator, &mctx, 0, NULL);
    HANDLE wth[3];
    for (int i = 0; i < 3; i++) wth[i] = CreateThread(NULL, 0, w20_lists_worker, &wctx[i], 0, NULL);
#else
    pthread_t mth, wth[3];
    assert(!pthread_create(&mth, NULL, w20_state_mutator, &mctx));
    for (int i = 0; i < 3; i++) assert(!pthread_create(&wth[i], NULL, w20_lists_worker, &wctx[i]));
#endif
    /* Concurrent serializer reading h_with_call under per-root shared lists_lock. */
    NvnAsagiriBuffer ser_buf = {0};
    const NvnAsagiriSerializer ser = {.store = &lists};
    for (int r = 0; r < 120; r++) {
        NvnAsagiriWireSeg segs[16];
        NvnAsagiriSegSink sink = {.items = segs, .stack_items = segs, .cap = 16u, .pin_store = &lists, .allow_split = 1};
        pm_lock_shared(&lists_lock);
        const NvnOpList* lst = nvn_list_find(&lists, h_with_call);
        assert(lst != NULL);
        assert(nvn_asagiri_serialize_list_segs(&ser_buf, lst, lst->side, &ser, &sink));
        pm_unlock_shared(&lists_lock);
        pm_lock(&lists_lock);
        for (u32 k = 0; k < sink.count; k++)
            if (sink.items[k].pinned && sink.items[k].handle) nvn_list_unref(&lists, sink.items[k].handle);
        pm_unlock(&lists_lock);
        if (sink.items != sink.stack_items) free(sink.items);
    }
    nvn_asagiri_buffer_free(&ser_buf);
#ifdef _WIN32
    for (int i = 0; i < 3; i++) { WaitForSingleObject(wth[i], INFINITE); CloseHandle(wth[i]); }
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    WaitForSingleObject(mth, INFINITE); CloseHandle(mth);
#else
    for (int i = 0; i < 3; i++) assert(!pthread_join(wth[i], NULL));
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    assert(!pthread_join(mth, NULL));
#endif
    for (int i = 0; i < 3; i++) invoke("nvnCommandBufferFinalize", w_cb[i], 0, 0, 0, 0);

    /* T2(c): full gt_cat X-ray split (buf, tex, prog, st, draw, call, copy, ctrl, sync all > 0). */
    assert(invoke("nvnProgramInitialize", prog_addr, DEVICE, 0, 0, 0));
    gw64(0x3DB0u, h_plain);
    nvn_gt_profile_set(1, plat_ns());
    NvnGtProfile gt = {0};
    nvn_gt_profile_take(&gt, plat_ns());
    invoke("nvnCommandBufferAddControlMemory", cb_dst, 0x200000u, 0x1000u, 0, 0);
    invoke("nvnCommandBufferBeginRecording", cb_dst, 0, 0, 0, 0);
    invoke("nvnCommandBufferBindUniformBuffer", cb_dst, 0, 0, GPU_BASE + BUFFER_OFFSET, 64);
    invoke("nvnCommandBufferSetTexturePool", cb_dst, POOL_B, 0, 0, 0);
    invoke("nvnCommandBufferBindTexture", cb_dst, 0, 0, INDEX, 0);
    invoke("nvnCommandBufferBindProgram", cb_dst, prog_addr, 0x11u, 0, 0);
    invoke("nvnCommandBufferBindColorState", cb_dst, st_color, 0, 0, 0);
    invoke("nvnCommandBufferDrawElements", cb_dst, 4u, 1u, 3u, GPU_BASE + BUFFER_OFFSET);
    invoke("nvnCommandBufferCallCommands", cb_dst, 1u, 0x3DB0u, 0, 0);
    invoke("nvnCommandBufferCopyCommands", cb_dst, 1u, 0x3DB0u, 0, 0);
    invoke("nvnCommandBufferBarrier", cb_dst, 1u, 0, 0, 0);
    const u64 h_cat = invoke("nvnCommandBufferEndRecording", cb_dst, 0, 0, 0, 0);
    assert(h_cat != 0u);
    nvn_gt_profile_take(&gt, plat_ns());
    assert(gt.cmd_buf_ns > 0u && gt.cmd_tex_ns > 0u && gt.cmd_prog_ns > 0u && gt.cmd_state_ns > 0u &&
           gt.cmd_draw_ns > 0u && gt.cmd_call_ns > 0u && gt.cmd_copy_ns > 0u && gt.cmd_ctrl_ns > 0u &&
           gt.cmd_sync_ns > 0u);
    assert(gt.cat_n[NVN_GT_CAT_CALL] && gt.cat_n[NVN_GT_CAT_COPY] && gt.cat_n[NVN_GT_CAT_CTRL] &&
           gt.cat_n[NVN_GT_CAT_STATE] && gt.end_n && gt.ex_n && gt.ex_ns);
    assert(gt.cmd_buf_ns + gt.cmd_tex_ns + gt.cmd_prog_ns + gt.cmd_state_ns + gt.cmd_draw_ns +
           gt.cmd_call_ns + gt.cmd_copy_ns + gt.cmd_ctrl_ns + gt.cmd_sync_ns + gt.cmd_other_ns <= gt.cmd_ns + 10u);
    nvn_gt_profile_set(0, plat_ns());

    pm_lock(&lists_lock);
    nvn_list_unref(&lists, h_plain);
    nvn_list_unref(&lists, h_side);
    nvn_list_unref(&lists, h_with_call);
    nvn_list_unref(&lists, h_copied);
    nvn_list_unref(&lists, h_st1);
    nvn_list_unref(&lists, h_st2);
    nvn_list_unref(&lists, h_st3);
    nvn_list_unref(&lists, h_st4);
    nvn_list_unref(&lists, h_cat);
    pm_unlock(&lists_lock);
    invoke("nvnProgramFinalize", prog_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferFinalize", cb_src, 0, 0, 0, 0);
    invoke("nvnCommandBufferFinalize", cb_dst, 0, 0, 0, 0);
    invoke("nvnCommandBufferFinalize", cb_call, 0, 0, 0, 0);
    g_nvn_asagiri_native = saved_native;
}

static void test_5090_text_write_and_watch(void) {
    const u64 pool_uc = 0x520u, pool_ca = 0x540u, pool_no = 0x560u;
    const u64 tex_uc = 0x580u, tex_ca_r8 = 0x5A0u, tex_ca_bc1 = 0x5C0u, tex_no = 0x5E0u;
    const u64 src_buf = 0x2800u, region_va = 0x2900u;

    /* Create three memory pools with distinct gpu_address and block_linear_address. */
    objs_lock_take();
    NvnObj* o_uc = nvn_objtab_put(&objs, pool_uc, NVN_OBJ_MEMORY_POOL, sizeof(MemoryPoolRec));
    NvnObj* o_ca = nvn_objtab_put(&objs, pool_ca, NVN_OBJ_MEMORY_POOL, sizeof(MemoryPoolRec));
    NvnObj* o_no = nvn_objtab_put(&objs, pool_no, NVN_OBJ_MEMORY_POOL, sizeof(MemoryPoolRec));
    assert(o_uc && o_ca && o_no);
    *(MemoryPoolRec*)o_uc->data = (MemoryPoolRec){.storage = 0x1000u,
                                                  .size = 0x1000u,
                                                  .gpu_address = 0x800000u,
                                                  .block_linear_address = 0x900000u,
                                                  .flags = NVN_POOL_CPU_UNCACHED | NVN_POOL_GPU_CACHED};
    *(MemoryPoolRec*)o_ca->data = (MemoryPoolRec){.storage = 0x1000u,
                                                  .size = 0x1000u,
                                                  .gpu_address = 0xA00000u,
                                                  .block_linear_address = 0xB00000u,
                                                  .flags = NVN_POOL_CPU_CACHED | NVN_POOL_GPU_CACHED};
    *(MemoryPoolRec*)o_no->data = (MemoryPoolRec){.storage = 0x1000u,
                                                  .size = 0x1000u,
                                                  .gpu_address = 0xC00000u,
                                                  .block_linear_address = 0xD00000u,
                                                  .flags = NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED};
    pm_unlock(&objs_lock);

    /* CPU_UNCACHED R8_UNORM 2D 1-level -> watched with is_atlas_candidate=1 and alias GVA. */
    tex_watch_count = 0;
    invoke("nvnTextureBuilderSetDefaults", BUILDER, 0, 0, 0, 0);
    invoke("nvnTextureBuilderSetStorage", BUILDER, pool_uc, 0, 0, 0);
    invoke("nvnTextureBuilderSetTarget", BUILDER, 1u, 0, 0, 0);
    invoke("nvnTextureBuilderSetFormat", BUILDER, 0x01u, 0, 0, 0); /* R8_UNORM */
    invoke("nvnTextureBuilderSetSize2D", BUILDER, 16u, 8u, 0, 0);
    invoke("nvnTextureBuilderSetLevels", BUILDER, 1u, 0, 0, 0);
    assert(invoke("nvnTextureInitialize", tex_uc, BUILDER, 0, 0, 0) == 1u);
    assert(tex_watch_count == 1u && !tex_watches[0].removed && tex_watches[0].tex == tex_uc &&
           tex_watches[0].pool == pool_uc && tex_watches[0].gva == 0x900000u &&
           tex_watches[0].alias == 0x800000u && tex_watches[0].atlas == 1 && tex_watches[0].size > 0u);
    const u64 r8_size = tex_watches[0].size;

    /* T1: nvnTextureWriteTexels & Strided MUST notify Asagiri on both block-linear and linear aliases. */
    memset(guest + src_buf, 0x5Au, 128u);
    gw32(region_va + 0u, 0u);
    gw32(region_va + 4u, 0u);
    gw32(region_va + 8u, 0u);
    gw32(region_va + 12u, 16u);
    gw32(region_va + 16u, 8u);
    gw32(region_va + 20u, 1u);
    write_range_count = 0;
    invoke("nvnTextureWriteTexels", tex_uc, 0, region_va, src_buf, 0);
    assert(write_range_count == 2u);
    assert(write_ranges[0].addr == 0x900000u && write_ranges[0].len == r8_size);
    assert(write_ranges[1].addr == 0x800000u && write_ranges[1].len == r8_size);

    write_range_count = 0;
    invoke("nvnTextureWriteTexelsStrided", tex_uc, 0, region_va, src_buf, 16u);
    assert(write_range_count == 2u);
    assert(write_ranges[0].addr == 0x900000u && write_ranges[0].len == r8_size);
    assert(write_ranges[1].addr == 0x800000u && write_ranges[1].len == r8_size);

    /* T2: nvnTextureFlushTexels MUST notify Asagiri on both block-linear and linear aliases. */
    write_range_count = 0;
    invoke("nvnTextureFlushTexels", tex_uc, 0, 0, 0, 0);
    assert(write_range_count == 2u);
    assert(write_ranges[0].addr == 0x900000u && write_ranges[0].len == r8_size);
    assert(write_ranges[1].addr == 0x800000u && write_ranges[1].len == r8_size);

    g_nvn_texel_defer = 1;
    tick_reads = write_range_count = 0;
    invoke("nvnTextureWriteTexels", tex_uc, 0, region_va, src_buf, 0);
    assert(write_range_count == 0 && tick_reads == 0);
    /* Linear rows all match. The final block-linear row lies beyond those 128 bytes. */
    memset(guest + 0x1000u, 0x5a, 128);
    guest[0x1000u + 0xd0u] ^= 1;
    invoke("nvnTextureWriteTexelsStrided", tex_uc, 0, region_va, src_buf, 16u);
    assert(write_range_count == 2 && guest[0x1000u + 0xd0u] == 0x5a);
    write_range_count = 0;
    mock_owned = 1;
    nvn_gt_profile_set(1, plat_ns());
    invoke("nvnTextureWriteTexels", tex_uc, 0, region_va, src_buf, 0);
    assert(write_range_count == 2);
    mock_owned = 0;
    NvnGtProfile sample = {0};
    nvn_gt_profile_take(&sample, plat_ns());
    assert(sample.tx_n == 2 && sample.tx_bytes == 2 * r8_size && sample.tx_ns && tick_reads);
    nvn_gt_profile_set(0, plat_ns());
    g_nvn_texel_defer = 0;

    /* CPU_CACHED R8_UNORM 2D 1-level -> watched (uncompressed glyph atlas). */
    tex_watch_count = 0;
    invoke("nvnTextureBuilderSetStorage", BUILDER, pool_ca, 0, 0, 0);
    assert(invoke("nvnTextureInitialize", tex_ca_r8, BUILDER, 0, 0, 0) == 1u);
    assert(tex_watch_count == 1u && !tex_watches[0].removed && tex_watches[0].atlas == 1 &&
           tex_watches[0].gva == 0xB00000u && tex_watches[0].alias == 0xA00000u);

    /* CPU_CACHED BC1 compressed (0x42) -> NOT watched (calls tex_watch_remove, not set). */
    tex_watch_count = 0;
    invoke("nvnTextureBuilderSetFormat", BUILDER, 0x42u, 0, 0, 0);
    assert(invoke("nvnTextureInitialize", tex_ca_bc1, BUILDER, 0, 0, 0) == 1u);
    assert(tex_watch_count == 1u && tex_watches[0].removed && tex_watches[0].tex == tex_ca_bc1);

    /* CPU_NO_ACCESS R8_UNORM -> NOT watched. */
    tex_watch_count = 0;
    invoke("nvnTextureBuilderSetStorage", BUILDER, pool_no, 0, 0, 0);
    invoke("nvnTextureBuilderSetFormat", BUILDER, 0x01u, 0, 0, 0);
    assert(invoke("nvnTextureInitialize", tex_no, BUILDER, 0, 0, 0) == 1u);
    assert(tex_watch_count == 1u && tex_watches[0].removed && tex_watches[0].tex == tex_no);

    invoke("nvnTextureFinalize", tex_uc, 0, 0, 0, 0);
    invoke("nvnTextureFinalize", tex_ca_r8, 0, 0, 0, 0);
    invoke("nvnTextureFinalize", tex_ca_bc1, 0, 0, 0, 0);
    invoke("nvnTextureFinalize", tex_no, 0, 0, 0, 0);
}

/* Each publication has a unique immutable pool value. Readers race the
   owner's last release and check the value before relinquishing their pin.
   W20's three actual recorders/serializer above also run in --pin mode. */
static uint64_t race_handle;
static unsigned race_ready, race_done;
#ifdef _WIN32
static DWORD WINAPI pin_reader(LPVOID arg) {
#else
static void* pin_reader(void* arg) {
#endif
    (void)arg;
    int ready = 0;
    do {
        const uint64_t handle = __atomic_load_n(&race_handle, __ATOMIC_ACQUIRE);
        const NvnOpList* list = nvn_list_try_pin(&lists, handle);
        if (!list) continue;
        if (!ready) {
            __atomic_add_fetch(&race_ready, 1, __ATOMIC_RELEASE);
            ready = 1;
        }
        assert(list->has_texture_pool && list->last_texture_pool.pool == (handle >> 32));
        pm_lock(&lists_lock);
        assert(nvn_list_find(&lists, handle) == list);
        nvn_list_unref(&lists, handle);
        pm_unlock(&lists_lock);
    } while (!__atomic_load_n(&race_done, __ATOMIC_ACQUIRE));
    return 0;
}

static void test_pin_race(void) {
    g_nvn_asagiri_native = 1;
    assert(nvn_list_enable_pin(&lists));
#ifdef _WIN32
    HANDLE readers[3];
    for (int i = 0; i < 3; ++i) {
        readers[i] = CreateThread(NULL, 0, pin_reader, NULL, 0, NULL);
        assert(readers[i]);
    }
#else
    pthread_t readers[3];
    for (int i = 0; i < 3; ++i) assert(!pthread_create(&readers[i], NULL, pin_reader, NULL));
#endif
    NvnAsagiriBuffer out = {0};
    const NvnAsagiriSerializer ser = {.store=&lists};
    for (unsigned i = 1; i <= 4096; ++i) {
        NvnOpList leaf = {0};
        const NvnOpPool pool = {.pool=i};
        assert(nvn_oplist_append(&leaf, NVN_OP_SET_TEXTURE_POOL, &pool, sizeof pool));
        pm_lock(&lists_lock);
        if (i > 1) nvn_list_unref(&lists, race_handle);
        const uint64_t h = nvn_list_publish(&lists, &leaf);
        assert(h && (h >> 32) == i);
        __atomic_store_n(&race_handle, h, __ATOMIC_RELEASE);
        pm_unlock(&lists_lock);
        if (i == 1) while (__atomic_load_n(&race_ready, __ATOMIC_ACQUIRE) != 3) {}
        pm_lock_shared(&lists_lock);
        assert(nvn_asagiri_serialize_list(&out, nvn_list_find(&lists, h), NULL, &ser));
        pm_unlock_shared(&lists_lock);
    }
    __atomic_store_n(&race_done, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < 3; ++i) {
#ifdef _WIN32
        assert(WaitForSingleObject(readers[i], INFINITE) == WAIT_OBJECT_0);
        CloseHandle(readers[i]);
#else
        assert(!pthread_join(readers[i], NULL));
#endif
    }
    nvn_list_unref(&lists, race_handle);
    assert(!nvn_list_live(&lists) && !lists.leaked);
    nvn_asagiri_buffer_free(&out);
    nvn_list_store_free(&lists);
}

static void test_w27_sync_flag_scan(void) {
    const int saved_flag = g_nvn_w27_sync_flag, saved_probes = g_perf_probes, saved_marks = g_nvn_oplist_marks;
    g_nvn_oplist_marks = 1;
    g_perf_probes = 1;

    NvnObj* so = nvn_objtab_put(&objs, 0x99000, NVN_OBJ_SYNC, sizeof(SyncRec));
    assert(so && so->data);
    SyncRec* sync = so->data;
    sync->state = NVN_SYNC_UNSIGNALED;

    NvnOpList l = {0};
    const NvnOpViewport vp = {0};
    assert(nvn_oplist_append(&l, NVN_OP_SET_VIEWPORT, &vp, sizeof vp));
    const uint64_t h_leaf = nvn_list_publish(&lists, &l);
    const NvnOpCall c_leaf = {h_leaf};
    assert(nvn_oplist_append(&l, NVN_OP_CALL, &c_leaf, sizeof c_leaf));
    const uint64_t h_clean_tree = nvn_list_publish(&lists, &l);

    const NvnOpFenceSync fs = {.sync = 0x99000, .generation = so->generation, .condition = 0,
                               .flags = NVN_QUEUE_FENCE_FLUSH_FOR_CPU};
    assert(nvn_oplist_append(&l, NVN_OP_FENCE_SYNC, &fs, sizeof fs));
    const uint64_t h_sync_leaf = nvn_list_publish(&lists, &l);
    const NvnOpCall c_sync = {h_sync_leaf};
    assert(nvn_oplist_append(&l, NVN_OP_CALL, &c_leaf, sizeof c_leaf));
    assert(nvn_oplist_append(&l, NVN_OP_CALL, &c_sync, sizeof c_sync));
    const uint64_t h_sync_tree = nvn_list_publish(&lists, &l);

    QueueRec q = {0};
    q.channel_id = 7;
    SyncNotifyBatch notify;

    /* With W27_SYNC_FLAG=0, clean subtree is walked (scan_marked increments). */
    g_nvn_w27_sync_flag = 0;
    scan_ops = scan_marked = 0;
    int flush = 0;
    sync_notify_init(&notify);
    queue_scan_list(0x88000, &q, "w27-off", nvn_list_find(&lists, h_clean_tree), h_clean_tree, 0, &flush, &notify);
    assert(scan_marked > 0 && !flush);

    /* With W27_SYNC_FLAG=1, clean subtree skips in O(1) with zero ops/marks touched. */
    g_nvn_w27_sync_flag = 1;
    scan_ops = scan_marked = 0;
    flush = 0;
    sync_notify_init(&notify);
    queue_scan_list(0x88000, &q, "w27-clean", nvn_list_find(&lists, h_clean_tree), h_clean_tree, 0, &flush, &notify);
    assert(scan_ops == 0 && scan_marked == 0 && !flush);

    /* With W27_SYNC_FLAG=1, subtree containing a nested FENCE_SYNC still triggers flush and marks sync pending. */
    scan_ops = scan_marked = 0;
    flush = 0;
    sync_notify_init(&notify);
    queue_scan_list(0x88000, &q, "w27-sync", nvn_list_find(&lists, h_sync_tree), h_sync_tree, 0, &flush, &notify);
    assert(flush == 1 && sync->state == NVN_SYNC_PENDING && q.pending.token_count == 1);

    nvn_frame_release(&q.pending, &lists);
    nvn_list_unref(&lists, h_sync_tree);
    nvn_list_unref(&lists, h_sync_leaf);
    nvn_list_unref(&lists, h_clean_tree);
    nvn_list_unref(&lists, h_leaf);
    nvn_objtab_remove(&objs, 0x99000);
    g_nvn_w27_sync_flag = saved_flag;
    g_perf_probes = saved_probes;
    g_nvn_oplist_marks = saved_marks;
}

typedef struct {
    u64 cb_addr;
    u64 handles_addr;
    u32 count;
    int rounds;
} W27MultiPinCtx;

#ifdef _WIN32
static DWORD WINAPI w27_multi_pin_worker(LPVOID arg)
#else
static void* w27_multi_pin_worker(void* arg)
#endif
{
    W27MultiPinCtx* ctx = (W27MultiPinCtx*)arg;
    for (int r = 0; r < ctx->rounds; r++) {
        invoke("nvnCommandBufferBeginRecording", ctx->cb_addr, 0, 0, 0, 0);
        invoke("nvnCommandBufferCallCommands", ctx->cb_addr, ctx->count, ctx->handles_addr, 0, 0);
        u64 out = invoke("nvnCommandBufferEndRecording", ctx->cb_addr, 0, 0, 0, 0);
        assert(out != 0);
        list_lock_ex(&lists_lock);
        nvn_list_unref(&lists, out);
        list_unlock_ex(&lists_lock);
    }
    return 0;
}

static void test_w27_multi_pin(void) {
    const int saved_native = g_nvn_asagiri_native, saved_pin = g_nvn_w27_multi_pin;
    g_nvn_asagiri_native = 1;
    g_nvn_w27_multi_pin = 1;
    assert(nvn_list_enable_pin(&lists));

    const u64 cb_a = 0x7100, cb_b = 0x7200;
    const u64 h_arr_a = HANDLES, h_arr_b = HANDLES + 0x100;
    assert(invoke("nvnCommandBufferInitialize", cb_a, 0, 0, 0, 0));
    assert(invoke("nvnCommandBufferInitialize", cb_b, 0, 0, 0, 0));
    CommandBufferRec* r_a = test_find_cb(cb_a);

    /* Publish 3 leaf lists, where list 2 sets POOL_A and list 3 sets POOL_B. */
    NvnOpList l = {0};
    const NvnOpViewport vp = {0};
    assert(nvn_oplist_append(&l, NVN_OP_SET_VIEWPORT, &vp, sizeof vp));
    const uint64_t h0 = nvn_list_publish(&lists, &l);
    const NvnOpPool p_a = {.pool = POOL_A, .generation = 11, .native_epoch = 21};
    assert(nvn_oplist_append(&l, NVN_OP_SET_TEXTURE_POOL, &p_a, sizeof p_a));
    const uint64_t h1 = nvn_list_publish(&lists, &l);
    const NvnOpPool p_b = {.pool = POOL_B, .generation = 12, .native_epoch = 22};
    assert(nvn_oplist_append(&l, NVN_OP_SET_TEXTURE_POOL, &p_b, sizeof p_b));
    const uint64_t h2 = nvn_list_publish(&lists, &l);

    NvnListSlot* s0 = lists.slot[((uint32_t)h0 >> 1) - 1];
    NvnListSlot* s1 = lists.slot[((uint32_t)h1 >> 1) - 1];
    NvnListSlot* s2 = lists.slot[((uint32_t)h2 >> 1) - 1];
    assert((uint32_t)nvn_list_slot_state(&lists, s0) == 1);
    assert((uint32_t)nvn_list_slot_state(&lists, s1) == 1);
    assert((uint32_t)nvn_list_slot_state(&lists, s2) == 1);

    /* 1. Multi-handle lock-free hit: all 3 handles recorded, refs incremented once each, last pool applied. */
    gw64(h_arr_a + 0, h0);
    gw64(h_arr_a + 8, h1);
    gw64(h_arr_a + 16, h2);
    invoke("nvnCommandBufferBeginRecording", cb_a, 0, 0, 0, 0);
    invoke("nvnCommandBufferCallCommands", cb_a, 3, h_arr_a, 0, 0);
    assert(r_a->open.ops == 3 && r_a->texture_pool == POOL_B && r_a->texture_pool_generation == 12);
    assert((uint32_t)nvn_list_slot_state(&lists, s0) == 2);
    assert((uint32_t)nvn_list_slot_state(&lists, s1) == 2);
    assert((uint32_t)nvn_list_slot_state(&lists, s2) == 2);
    u64 rec1 = invoke("nvnCommandBufferEndRecording", cb_a, 0, 0, 0, 0);
    assert(rec1 != 0);
    nvn_list_unref(&lists, rec1);
    assert((uint32_t)nvn_list_slot_state(&lists, s0) == 1);
    assert((uint32_t)nvn_list_slot_state(&lists, s1) == 1);
    assert((uint32_t)nvn_list_slot_state(&lists, s2) == 1);

    /* 2. Partial miss rollback: dead handle at index 2 rolls back pins 0 and 1, then fallback records 0, 1, 3. */
    gw64(h_arr_a + 0, h0);
    gw64(h_arr_a + 8, h1);
    gw64(h_arr_a + 16, h2 ^ (1ull << 32)); /* bad generation */
    gw64(h_arr_a + 24, h2);
    const uint32_t drops_before = r_a->dropped_ops;
    invoke("nvnCommandBufferBeginRecording", cb_a, 0, 0, 0, 0);
    invoke("nvnCommandBufferCallCommands", cb_a, 4, h_arr_a, 0, 0);
    assert(r_a->open.ops == 3 && r_a->dropped_ops == drops_before + 1 && r_a->texture_pool == POOL_B);
    /* Exact refcounts prove no double-ref from the rolled-back lock-free prefix. */
    assert((uint32_t)nvn_list_slot_state(&lists, s0) == 2);
    assert((uint32_t)nvn_list_slot_state(&lists, s1) == 2);
    assert((uint32_t)nvn_list_slot_state(&lists, s2) == 2);
    u64 rec2 = invoke("nvnCommandBufferEndRecording", cb_a, 0, 0, 0, 0);
    nvn_list_unref(&lists, rec2);
    assert((uint32_t)nvn_list_slot_state(&lists, s0) == 1);
    assert((uint32_t)nvn_list_slot_state(&lists, s1) == 1);
    assert((uint32_t)nvn_list_slot_state(&lists, s2) == 1);

    /* 3. Deep-chain fallback: list with call_depth >= NVN_CALL_DEPTH_MAX rolls back prefix and falls back cleanly. */
    const uint8_t saved_depth = s1->list.call_depth;
    s1->list.call_depth = NVN_CALL_DEPTH_MAX;
    gw64(h_arr_a + 0, h0);
    gw64(h_arr_a + 8, h1);
    gw64(h_arr_a + 16, h2);
    invoke("nvnCommandBufferBeginRecording", cb_a, 0, 0, 0, 0);
    invoke("nvnCommandBufferCallCommands", cb_a, 3, h_arr_a, 0, 0);
    assert(r_a->open.ops == 3 && r_a->texture_pool == POOL_B);
    assert((uint32_t)nvn_list_slot_state(&lists, s0) == 2);
    assert((uint32_t)nvn_list_slot_state(&lists, s1) == 2);
    assert((uint32_t)nvn_list_slot_state(&lists, s2) == 2);
    u64 rec3 = invoke("nvnCommandBufferEndRecording", cb_a, 0, 0, 0, 0);
    nvn_list_unref(&lists, rec3);
    s1->list.call_depth = saved_depth;
    assert((uint32_t)nvn_list_slot_state(&lists, s0) == 1);
    assert((uint32_t)nvn_list_slot_state(&lists, s1) == 1);
    assert((uint32_t)nvn_list_slot_state(&lists, s2) == 1);

    /* 4. Concurrent multi-handle lock-free pinning across two threads (ASan/TSan). */
    gw64(h_arr_a + 0, h0);
    gw64(h_arr_a + 8, h1);
    gw64(h_arr_a + 16, h2);
    gw64(h_arr_b + 0, h2);
    gw64(h_arr_b + 8, h1);
    gw64(h_arr_b + 16, h0);
    W27MultiPinCtx ctx_a = {cb_a, h_arr_a, 3, 200};
    W27MultiPinCtx ctx_b = {cb_b, h_arr_b, 3, 200};
#ifdef _WIN32
    HANDLE th[2] = {CreateThread(NULL, 0, w27_multi_pin_worker, &ctx_a, 0, NULL),
                    CreateThread(NULL, 0, w27_multi_pin_worker, &ctx_b, 0, NULL)};
    assert(th[0] && th[1]);
    WaitForMultipleObjects(2, th, TRUE, INFINITE);
    CloseHandle(th[0]);
    CloseHandle(th[1]);
#else
    pthread_t th_a, th_b;
    assert(!pthread_create(&th_a, NULL, w27_multi_pin_worker, &ctx_a));
    assert(!pthread_create(&th_b, NULL, w27_multi_pin_worker, &ctx_b));
    assert(!pthread_join(th_a, NULL));
    assert(!pthread_join(th_b, NULL));
#endif
    /* 5. W28-R3 batched CallCommands: duplicate coalescing, partial-miss rollback, concurrent ASan/TSan stress. */
    const int saved_batch = g_nvn_w28_call_batch;
    g_nvn_w28_call_batch = 1;
    gw64(h_arr_a + 0, h0);
    gw64(h_arr_a + 8, h0);
    gw64(h_arr_a + 16, h1);
    gw64(h_arr_a + 24, h2);
    gw64(h_arr_a + 32, h2);
    invoke("nvnCommandBufferBeginRecording", cb_a, 0, 0, 0, 0);
    invoke("nvnCommandBufferCallCommands", cb_a, 5, h_arr_a, 0, 0);
    assert(r_a->open.ops == 5 && r_a->texture_pool == POOL_B && r_a->texture_pool_generation == 12);
    assert((uint32_t)nvn_list_slot_state(&lists, s0) == 3);
    assert((uint32_t)nvn_list_slot_state(&lists, s1) == 2);
    assert((uint32_t)nvn_list_slot_state(&lists, s2) == 3);
    u64 rec_w28 = invoke("nvnCommandBufferEndRecording", cb_a, 0, 0, 0, 0);
    assert(rec_w28 != 0);
    nvn_list_unref(&lists, rec_w28);
    assert((uint32_t)nvn_list_slot_state(&lists, s0) == 1);
    assert((uint32_t)nvn_list_slot_state(&lists, s1) == 1);
    assert((uint32_t)nvn_list_slot_state(&lists, s2) == 1);

    /* Partial miss in batched path rolls back coalesced prefix cleanly and falls back to locked path. */
    gw64(h_arr_a + 0, h0);
    gw64(h_arr_a + 8, h0);
    gw64(h_arr_a + 16, 0xdeadbeef00000002ull);
    gw64(h_arr_a + 24, h1);
    invoke("nvnCommandBufferBeginRecording", cb_a, 0, 0, 0, 0);
    invoke("nvnCommandBufferCallCommands", cb_a, 4, h_arr_a, 0, 0);
    assert(r_a->open.ops == 3 && r_a->texture_pool == POOL_A && r_a->texture_pool_generation == 11);
    assert((uint32_t)nvn_list_slot_state(&lists, s0) == 3);
    assert((uint32_t)nvn_list_slot_state(&lists, s1) == 2);
    u64 rec_w28_miss = invoke("nvnCommandBufferEndRecording", cb_a, 0, 0, 0, 0);
    assert(rec_w28_miss != 0);
    nvn_list_unref(&lists, rec_w28_miss);
    assert((uint32_t)nvn_list_slot_state(&lists, s0) == 1);
    assert((uint32_t)nvn_list_slot_state(&lists, s1) == 1);

    /* Concurrent batched multi-pin workers under ASan/TSan. */
    gw64(h_arr_a + 0, h0);
    gw64(h_arr_a + 8, h1);
    gw64(h_arr_a + 16, h2);
#ifdef _WIN32
    HANDLE th_a2 = CreateThread(NULL, 0, w27_multi_pin_worker, &ctx_a, 0, NULL);
    HANDLE th_b2 = CreateThread(NULL, 0, w27_multi_pin_worker, &ctx_b, 0, NULL);
    assert(th_a2 && th_b2);
    assert(WaitForSingleObject(th_a2, INFINITE) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(th_b2, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(th_a2);
    CloseHandle(th_b2);
#else
    pthread_t th_a2, th_b2;
    assert(!pthread_create(&th_a2, NULL, w27_multi_pin_worker, &ctx_a));
    assert(!pthread_create(&th_b2, NULL, w27_multi_pin_worker, &ctx_b));
    assert(!pthread_join(th_a2, NULL));
    assert(!pthread_join(th_b2, NULL));
#endif
    g_nvn_w28_call_batch = saved_batch;

    /* 6. Explicit rollback to 0 preserves multi-handle CallCommands behavior. */
    g_nvn_w27_multi_pin = 0;
    invoke("nvnCommandBufferBeginRecording", cb_a, 0, 0, 0, 0);
    invoke("nvnCommandBufferCallCommands", cb_a, 3, h_arr_a, 0, 0);
    assert(r_a->open.ops == 3 && r_a->texture_pool == POOL_B && r_a->texture_pool_generation == 12);
    u64 rec_off = invoke("nvnCommandBufferEndRecording", cb_a, 0, 0, 0, 0);
    assert(rec_off != 0);
    nvn_list_unref(&lists, rec_off);

    invoke("nvnCommandBufferFinalize", cb_a, 0, 0, 0, 0);
    invoke("nvnCommandBufferFinalize", cb_b, 0, 0, 0, 0);
    assert((uint32_t)nvn_list_slot_state(&lists, s0) == 1);
    assert((uint32_t)nvn_list_slot_state(&lists, s1) == 1);
    assert((uint32_t)nvn_list_slot_state(&lists, s2) == 1);

    nvn_list_unref(&lists, h0);
    nvn_list_unref(&lists, h1);
    nvn_list_unref(&lists, h2);
    nvn_list_store_free(&lists);
    g_nvn_asagiri_native = saved_native;
    g_nvn_w27_multi_pin = saved_pin;
}

typedef struct {
    u64 buf_addr;
    u64 pool_addr;
    int stop;
} W27ObjsStressCtx;

#ifdef _WIN32
static DWORD WINAPI w27_objs_mutator(LPVOID arg)
#else
static void* w27_objs_mutator(void* arg)
#endif
{
    W27ObjsStressCtx* ctx = (W27ObjsStressCtx*)arg;
    const u64 builder = 0x7700;
    for (int i = 0; !__atomic_load_n(&ctx->stop, __ATOMIC_ACQUIRE); i++) {
        invoke("nvnBufferBuilderSetDefaults", builder, 0, 0, 0, 0);
        invoke("nvnBufferBuilderSetStorage", builder, ctx->pool_addr, (u64)((i & 1) ? 0x100 : 0x200), 0x100, 0);
        assert(invoke("nvnBufferInitialize", ctx->buf_addr, builder, 0, 0, 0) == 1);
    }
    return 0;
}

static void test_w27_objs_cache(void) {
    const int saved_objs = g_nvn_w27_objs_cache, saved_native = g_nvn_asagiri_native;
    g_nvn_w27_objs_cache = 1;
    g_nvn_asagiri_native = 1;
    const u64 buf = 0x7800, builder = 0x7700, cb_addr = 0x7900;

    invoke("nvnBufferBuilderSetDefaults", builder, 0, 0, 0, 0);
    invoke("nvnBufferBuilderSetStorage", builder, MEMORY, 0x100, 0x100, 0);
    assert(invoke("nvnBufferInitialize", buf, builder, 0, 0, 0) == 1);

    /* 1. First BufferMap misses and populates TLS; second BufferMap/GetAddress/Flush hits lock-free. */
    t_w27_buf_hits = t_w27_buf_misses = 0;
    const u64 map1 = invoke("nvnBufferMap", buf, 0, 0, 0, 0);
    assert(map1 == STORAGE + 0x100 && t_w27_buf_misses == 1 && t_w27_buf_hits == 0);
    const u64 map2 = invoke("nvnBufferMap", buf, 0, 0, 0, 0);
    const u64 addr2 = invoke("nvnBufferGetAddress", buf, 0, 0, 0, 0);
    invoke("nvnBufferFlushMappedRange", buf, 0, 0x40, 0, 0);
    assert(map2 == map1 && addr2 != 0 && t_w27_buf_hits == 3 && t_w27_buf_misses == 1);

    /* 2. Buffer re-init bumps seqlock and invalidates TLS immediately. */
    invoke("nvnBufferBuilderSetStorage", builder, MEMORY, 0x200, 0x100, 0);
    assert(invoke("nvnBufferInitialize", buf, builder, 0, 0, 0) == 1);
    const u64 map3 = invoke("nvnBufferMap", buf, 0, 0, 0, 0);
    assert(map3 == STORAGE + 0x200 && t_w27_buf_misses == 2 && t_w27_buf_hits == 3);
    assert(invoke("nvnBufferMap", buf, 0, 0, 0, 0) == map3 && t_w27_buf_hits == 4);

    /* 3. Texture bake under Option 1C: the TLS lookup always misses (no pinned record without objs_lock), so every EndRecording takes the locked bake; reinit still invalidates. */
    assert(nvn_objtab_native_reinit(&objs, TEXTURE, NVN_OBJ_TEXTURE));
    invoke("nvnTexturePoolRegisterTexture", POOL_B, INDEX, TEXTURE, 0, 0);
    assert(invoke("nvnCommandBufferInitialize", cb_addr, 0, 0, 0, 0));
    t_w27_tex_hits = t_w27_tex_misses = 0;
    const uint64_t tseq0 = nvn_objtab_tex_seq_read(&objs);
    assert(!(tseq0 & 1u));
    for (int pass = 0; pass < 2; pass++) {
        invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
        invoke("nvnCommandBufferSetTexturePool", cb_addr, POOL_B, 0, 0, 0);
        invoke("nvnCommandBufferBindTexture", cb_addr, 0, 0, (u64)INDEX, 0);
        u64 h = invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0);
        assert(h != 0);
        const NvnOpList* pl = nvn_list_find(&lists, h);
        assert(pl && pl->asagiri_flat.tex_gens_baked == 1);
        nvn_list_unref(&lists, h);
    }
    assert(t_w27_tex_misses >= 2 && t_w27_tex_hits == 0);
    const uint64_t hits_before = t_w27_tex_hits, misses_before = t_w27_tex_misses;
    assert(nvn_objtab_native_reinit(&objs, TEXTURE, NVN_OBJ_TEXTURE));
    invoke("nvnTexturePoolRegisterTexture", POOL_B, INDEX, TEXTURE, 0, 0);
    assert(nvn_objtab_tex_seq_read(&objs) > tseq0);
    invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetTexturePool", cb_addr, POOL_B, 0, 0, 0);
    invoke("nvnCommandBufferBindTexture", cb_addr, 0, 0, (u64)INDEX, 0);
    u64 h_reinit = invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0);
    assert(h_reinit != 0 && t_w27_tex_misses > misses_before && t_w27_tex_hits == hits_before);
    nvn_list_unref(&lists, h_reinit);
    invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetTexturePool", cb_addr, POOL_B, 0, 0, 0);
    invoke("nvnCommandBufferBindTexture", cb_addr, 0, 0, (u64)INDEX, 0);
    u64 h_rehit = invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0);
    assert(h_rehit != 0 && t_w27_tex_hits == hits_before && t_w27_tex_misses > misses_before);
    nvn_list_unref(&lists, h_rehit);
    invoke("nvnCommandBufferFinalize", cb_addr, 0, 0, 0, 0);

    /* 4. Concurrent mutation invalidation + lock-free reader stress (ASan/TSan). */
    W27ObjsStressCtx sctx = {buf, MEMORY, 0};
    w27_objs_concurrent = 1;
#ifdef _WIN32
    HANDLE mut_th = CreateThread(NULL, 0, w27_objs_mutator, &sctx, 0, NULL);
    assert(mut_th != NULL);
#else
    pthread_t mut_th;
    assert(!pthread_create(&mut_th, NULL, w27_objs_mutator, &sctx));
#endif
    for (int i = 0; i < 400; i++) {
        const u64 m = invoke("nvnBufferMap", buf, 0, 0, 0, 0);
        assert(m == STORAGE + 0x100 || m == STORAGE + 0x200);
        const u64 a = invoke("nvnBufferGetAddress", buf, 0, 0, 0, 0);
        assert(a != 0);
        invoke("nvnBufferFlushMappedRange", buf, 0, 0x40, 0, 0);
    }
    __atomic_store_n(&sctx.stop, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
    WaitForSingleObject(mut_th, INFINITE);
    CloseHandle(mut_th);
#else
    assert(!pthread_join(mut_th, NULL));
#endif
    w27_objs_concurrent = 0;

    /* 5. Explicit rollback to 0 bypasses TLS cache cleanly. */
    g_nvn_w27_objs_cache = 0;
    const uint64_t bh_before = t_w27_buf_hits, bm_before = t_w27_buf_misses;
    const u64 m_off = invoke("nvnBufferMap", buf, 0, 0, 0, 0);
    assert(m_off == STORAGE + 0x100 || m_off == STORAGE + 0x200);
    invoke("nvnBufferFlushMappedRange", buf, 0, 0x40, 0, 0);
    assert(t_w27_buf_hits == bh_before && t_w27_buf_misses == bm_before);

    invoke("nvnBufferFinalize", buf, 0, 0, 0, 0);
    g_nvn_w27_objs_cache = saved_objs;
    g_nvn_asagiri_native = saved_native;
}

static u64 w27_disp_handler_hits;
static void w27_disp_dummy_handler(CPU* c, u64 entry) {
    w27_disp_handler_hits++;
    c->x[0] = entry ^ UINT64_C(0x5A5A);
}

static void test_w27_dispatch_fast(void) {
    const int saved_disp = g_nvn_w27_dispatch_fast;
    const int saved_measure = g_settings.nvn_measure;
    const uint32_t saved_diag = __atomic_load_n(&g_nvn_diag_any, __ATOMIC_ACQUIRE);
    const u32 saved_nslots = nslots;
    NativeSlot* saved_slots = malloc(sizeof slots);
    assert(saved_slots != NULL);
    memcpy(saved_slots, slots, sizeof slots);

    memset(slots, 0, sizeof slots);
    nslots = 0;
    nvn_native_reset_caches();
    nvn_diag_set_bit(NVN_DIAG_GT | NVN_DIAG_W23 | NVN_DIAG_MEASURE | NVN_DIAG_P2, 0);
    g_settings.nvn_measure = 0;
    g_nvn_w27_dispatch_fast = 1;

    /* 1. Register 64 distinct NVN entries (> 16, <= 128) and call via native_call fast path. */
    u64 addrs[64];
    for (u32 i = 0; i < 64; i++) {
        addrs[i] = 0x71000000ull + (u64)i * 16u;
        u32 idx = slot_hash(addrs[i]);
        while (slots[idx].addr) idx = (idx + 1u) & (NATIVE_SLOTS - 1u);
        slots[idx].addr = addrs[i];
        slots[idx].handler = w27_disp_dummy_handler;
        nslots++;
    }
    w27_disp_handler_hits = 0;
    for (u32 pass = 0; pass < 2; pass++) {
        for (u32 i = 0; i < 64; i++) {
            CPU cpu = {0};
            cpu.x[30] = 0x80000000ull + i * 4u;
            native_call(&cpu, addrs[i]);
            assert(cpu.x[0] == (addrs[i] ^ UINT64_C(0x5A5A)));
            assert(cpu.pc == cpu.x[30]);
        }
    }
    assert(w27_disp_handler_hits == 128);
    const uint64_t gen0 = __atomic_load_n(&g_native_slots_gen, __ATOMIC_ACQUIRE);
    u32 live_tls = 0;
    for (u32 i = 0; i < NATIVE_SLOT_TLS_SLOTS_W27; i++)
        if (t_native_slot_tls_w27[i].gen == gen0 && t_native_slot_tls_w27[i].slot) live_tls++;
    assert(live_tls == 64);

    /* 2. Reset invalidates 128-slot TLS via g_native_slots_gen. */
    nvn_native_reset_caches();
    const uint64_t gen1 = __atomic_load_n(&g_native_slots_gen, __ATOMIC_ACQUIRE);
    assert(gen1 > gen0);
    CPU cpu = {0};
    cpu.x[30] = 0x81234560ull;
    native_call(&cpu, addrs[0]);
    assert(cpu.x[0] == (addrs[0] ^ UINT64_C(0x5A5A)) && cpu.pc == 0x81234560ull);
    assert(t_native_slot_tls_w27[w27_native_slot_tls_idx(addrs[0])].gen == gen1);

    /* 3. GT profile toggle sets NVN_DIAG_GT and routes native_call through slow path. */
    nvn_gt_profile_set(1, plat_ns());
    assert((__atomic_load_n(&g_nvn_diag_any, __ATOMIC_ACQUIRE) & NVN_DIAG_GT) != 0);
    NvnGtProfile gt = {0};
    nvn_gt_profile_take(&gt, plat_ns());
    native_call(&cpu, addrs[1]);
    nvn_gt_profile_take(&gt, plat_ns());
    assert(gt.calls >= 1);
    nvn_gt_profile_set(0, 0);
    assert((__atomic_load_n(&g_nvn_diag_any, __ATOMIC_ACQUIRE) & NVN_DIAG_GT) == 0);

    /* 4. nvn_measure toggle sets NVN_DIAG_MEASURE and counts measure_calls on the slot. */
    g_settings.nvn_measure = 1;
    nvn_diag_set_bit(NVN_DIAG_MEASURE, 1);
    NativeSlot* s2 = slot_find(addrs[2]);
    assert(s2 && s2->measure_calls == 0);
    native_call(&cpu, addrs[2]);
    assert(s2->measure_calls == 1);
    nvn_diag_set_bit(NVN_DIAG_MEASURE, 0);
    g_settings.nvn_measure = 0;

    /* 5. W23 and P2 bits set g_nvn_diag_any and clear cleanly back to 0. */
    nvn_diag_set_bit(NVN_DIAG_W23, 1);
    assert(__atomic_load_n(&g_nvn_diag_any, __ATOMIC_ACQUIRE) == NVN_DIAG_W23);
    nvn_diag_set_bit(NVN_DIAG_P2, 1);
    assert(__atomic_load_n(&g_nvn_diag_any, __ATOMIC_ACQUIRE) == (NVN_DIAG_W23 | NVN_DIAG_P2));
    nvn_diag_set_bit(NVN_DIAG_W23 | NVN_DIAG_P2, 0);
    assert(__atomic_load_n(&g_nvn_diag_any, __ATOMIC_ACQUIRE) == 0);

    /* Fast path resumes cleanly with g_nvn_diag_any == 0. */
    s2->measure_calls = 0;
    native_call(&cpu, addrs[2]);
    assert(s2->measure_calls == 0 && cpu.x[0] == (addrs[2] ^ UINT64_C(0x5A5A)));

    /* 6. Explicit rollback to 0 keeps native_call dispatching cleanly through the 16-slot path. */
    g_nvn_w27_dispatch_fast = 0;
    cpu.x[0] = 0;
    cpu.x[30] = 0x82222220ull;
    native_call(&cpu, addrs[2]);
    assert(cpu.x[0] == (addrs[2] ^ UINT64_C(0x5A5A)) && cpu.pc == 0x82222220ull);

    memcpy(slots, saved_slots, sizeof slots);
    free(saved_slots);
    nslots = saved_nslots;
    nvn_native_reset_caches();
    __atomic_store_n(&g_nvn_diag_any, saved_diag, __ATOMIC_RELEASE);
    g_settings.nvn_measure = saved_measure;
    g_nvn_w27_dispatch_fast = saved_disp;
}

typedef struct {
    int stop;
} W27DeferDrainCtx;

#ifdef _WIN32
static DWORD WINAPI w27_defer_drainer_thread(LPVOID arg)
#else
static void* w27_defer_drainer_thread(void* arg)
#endif
{
    W27DeferDrainCtx* ctx = (W27DeferDrainCtx*)arg;
    while (!__atomic_load_n(&ctx->stop, __ATOMIC_ACQUIRE)) {
        NvnPendingFrame empty = {0};
        release_frame_lists(&empty);
    }
    w27_defer_unref_drain();
    return 0;
}

static void test_w27_defer_unref(void) {
    const int saved_defer = g_nvn_w27_defer_unref;
    w27_defer_unref_drain();
    g_nvn_w27_defer_unref = 1;
    const u64 cb_addr = 0x7A00;
    assert(invoke("nvnCommandBufferInitialize", cb_addr, 0, 0, 0, 0));
    const uint32_t live0 = nvn_list_live(&lists);

    /* 1. AddControlMemory defers list unrefs off the RW thread onto the bounded queue. */
    invoke("nvnCommandBufferAddControlMemory", cb_addr, 0x2000, 0x1000, 0, 0);
    for (int i = 0; i < 4; i++) {
        invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
        assert(invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0) != 0);
    }
    assert(nvn_list_live(&lists) == live0 + 4u);
    const uint64_t pushed0 = __atomic_load_n(&w27_defer_unref_pushed, __ATOMIC_RELAXED);
    const uint64_t drained0 = __atomic_load_n(&w27_defer_unref_drained, __ATOMIC_RELAXED);
    invoke("nvnCommandBufferAddControlMemory", cb_addr, 0x2000, 0x1000, 0, 0);
    assert(__atomic_load_n(&w27_defer_unref_queued, __ATOMIC_ACQUIRE) == 4u);
    assert(__atomic_load_n(&w27_defer_unref_pushed, __ATOMIC_RELAXED) == pushed0 + 4u);
    assert(nvn_list_live(&lists) == live0 + 4u);

    /* 2. GPU release_frame_lists drains deferred handles and frees all 4 lists. */
    NvnPendingFrame empty = {0};
    release_frame_lists(&empty);
    assert(__atomic_load_n(&w27_defer_unref_queued, __ATOMIC_ACQUIRE) == 0u);
    assert(__atomic_load_n(&w27_defer_unref_drained, __ATOMIC_RELAXED) >= drained0 + 4u);
    assert(nvn_list_live(&lists) == live0);

    /* 3. Cap overflow falls back immediately so memory stays strictly bounded. */
    uint64_t pad[W27_DEFER_UNREF_CHUNK];
    for (uint32_t i = 0; i < W27_DEFER_UNREF_CHUNK; i++) pad[i] = UINT64_MAX;
    uint32_t filled = 0;
    while (filled < W27_DEFER_UNREF_CAP - 2u) {
        const uint32_t want = (W27_DEFER_UNREF_CAP - 2u) - filled;
        const uint32_t step = want < W27_DEFER_UNREF_CHUNK ? want : W27_DEFER_UNREF_CHUNK;
        assert(w27_defer_unref_push(pad, step) == step);
        filled += step;
    }
    for (int i = 0; i < 5; i++) {
        invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
        assert(invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0) != 0);
    }
    assert(nvn_list_live(&lists) == live0 + 5u);
    const uint64_t fb0 = __atomic_load_n(&w27_defer_unref_fallbacks, __ATOMIC_RELAXED);
    invoke("nvnCommandBufferAddControlMemory", cb_addr, 0x2000, 0x1000, 0, 0);
    assert(__atomic_load_n(&w27_defer_unref_queued, __ATOMIC_ACQUIRE) == W27_DEFER_UNREF_CAP);
    assert(__atomic_load_n(&w27_defer_unref_fallbacks, __ATOMIC_RELAXED) == fb0 + 3u);
    assert(nvn_list_live(&lists) == live0 + 2u);
    w27_defer_unref_drain();
    assert(__atomic_load_n(&w27_defer_unref_queued, __ATOMIC_ACQUIRE) == 0u);
    assert(nvn_list_live(&lists) == live0);

    /* 4. Concurrent producer (AddControlMemory) + GPU drainer stress under ASan + TSan. */
    W27DeferDrainCtx dctx = {0};
#ifdef _WIN32
    HANDLE dt = CreateThread(NULL, 0, w27_defer_drainer_thread, &dctx, 0, NULL);
    assert(dt != NULL);
#else
    pthread_t dt;
    assert(!pthread_create(&dt, NULL, w27_defer_drainer_thread, &dctx));
#endif
    for (int round = 0; round < 120; round++) {
        for (int k = 0; k < 3; k++) {
            invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
            assert(invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0) != 0);
        }
        invoke("nvnCommandBufferAddControlMemory", cb_addr, 0x2000, 0x1000, 0, 0);
    }
    __atomic_store_n(&dctx.stop, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
    assert(WaitForSingleObject(dt, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(dt);
#else
    assert(!pthread_join(dt, NULL));
#endif
    assert(__atomic_load_n(&w27_defer_unref_queued, __ATOMIC_ACQUIRE) == 0u);
    assert(nvn_list_live(&lists) == live0);

    /* 5. Shutdown/reset drain cleans pending deferred lists cleanly. */
    for (int i = 0; i < 2; i++) {
        invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
        assert(invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0) != 0);
    }
    invoke("nvnCommandBufferAddControlMemory", cb_addr, 0x2000, 0x1000, 0, 0);
    assert(__atomic_load_n(&w27_defer_unref_queued, __ATOMIC_ACQUIRE) == 2u);
    nvn_native_reset_caches();
    assert(__atomic_load_n(&w27_defer_unref_queued, __ATOMIC_ACQUIRE) == 0u);
    assert(nvn_list_live(&lists) == live0);

    /* 6. Explicit rollback to 0 drops owned lists immediately without queuing. */
    g_nvn_w27_defer_unref = 0;
    for (int i = 0; i < 2; i++) {
        invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
        assert(invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0) != 0);
    }
    assert(nvn_list_live(&lists) == live0 + 2u);
    invoke("nvnCommandBufferAddControlMemory", cb_addr, 0x2000, 0x1000, 0, 0);
    assert(__atomic_load_n(&w27_defer_unref_queued, __ATOMIC_ACQUIRE) == 0u);
    assert(nvn_list_live(&lists) == live0);

    invoke("nvnCommandBufferFinalize", cb_addr, 0, 0, 0, 0);
    g_nvn_w27_defer_unref = saved_defer;
}

typedef struct {
    u64 buf_addr;
    u64 pool_addr;
    u64 tex_addr;
    int stop;
} W28ObjsStressCtx;

#ifdef _WIN32
static DWORD WINAPI w28_objs_mutator(LPVOID arg)
#else
static void* w28_objs_mutator(void* arg)
#endif
{
    W28ObjsStressCtx* ctx = (W28ObjsStressCtx*)arg;
    const u64 builder = 0x7E00;
    for (int i = 0; !__atomic_load_n(&ctx->stop, __ATOMIC_ACQUIRE) && i < 200; i++) {
        invoke("nvnBufferBuilderSetDefaults", builder, 0, 0, 0, 0);
        invoke("nvnBufferBuilderSetStorage", builder, ctx->pool_addr, (u64)((i & 1) ? 0x100 : 0x200), 0x100, 0);
        assert(invoke("nvnBufferInitialize", ctx->buf_addr, builder, 0, 0, 0) == 1);
        if ((i & 7) == 0) {
            objs_lock_take();
            nvn_objtab_native_reinit(&objs, ctx->tex_addr, NVN_OBJ_TEXTURE);
            pm_unlock(&objs_lock);
            invoke("nvnTexturePoolRegisterTexture", POOL_B, INDEX, ctx->tex_addr, 0, 0);
        }
    }
    return 0;
}

static void test_w28_objs_striped(void) {
    int bad = 0;
    assert(nvn_w28_flag_parse(NULL, &bad) == 1 && !bad);
    assert(nvn_w28_flag_parse("0", &bad) == 0 && !bad);
    assert(nvn_w28_flag_parse("1", &bad) == 1 && !bad);
    assert(nvn_w28_flag_parse("", &bad) == 0 && bad == 1);
    assert(nvn_w28_flag_parse("2", &bad) == 0 && bad == 1);
    assert(nvn_w28_flag_parse("01", &bad) == 0 && bad == 1);

    const int saved_objs = g_nvn_w27_objs_cache, saved_w28 = g_nvn_w28_objs_striped;
    const int saved_native = g_nvn_asagiri_native;
    g_nvn_w27_objs_cache = 1;
    g_nvn_w28_objs_striped = 1;
    g_nvn_asagiri_native = 1;

    const u64 builder = 0x7D00;
    const u64 buf_a = 0x8000;
    u64 buf_other = 0x8040;
    while (nvn_objtab_buf_stripe(buf_other) == nvn_objtab_buf_stripe(buf_a)) buf_other += 0x40;

    invoke("nvnBufferBuilderSetDefaults", builder, 0, 0, 0, 0);
    invoke("nvnBufferBuilderSetStorage", builder, MEMORY, 0x100, 0x80, 0);
    assert(invoke("nvnBufferInitialize", buf_a, builder, 0, 0, 0) == 1);

    /* 1. Warm buf_a TLS and verify GetSize/GetMemoryPool/GetMemoryOffset hit lock-free. */
    t_w27_buf_hits = t_w27_buf_misses = 0;
    assert(invoke("nvnBufferMap", buf_a, 0, 0, 0, 0) == STORAGE + 0x100);
    assert(t_w27_buf_misses == 1 && t_w27_buf_hits == 0);
    assert(invoke("nvnBufferGetSize", buf_a, 0, 0, 0, 0) == 0x80);
    assert(invoke("nvnBufferGetMemoryPool", buf_a, 0, 0, 0, 0) == MEMORY);
    assert(invoke("nvnBufferGetMemoryOffset", buf_a, 0, 0, 0, 0) == 0x100);
    assert(t_w27_buf_hits == 3 && t_w27_buf_misses == 1);

    /* 2. Transient builder + brand-new buffer + reinit in another stripe do NOT flush buf_a TLS. */
    invoke("nvnBufferBuilderSetDefaults", builder, 0, 0, 0, 0);
    invoke("nvnBufferBuilderSetStorage", builder, MEMORY, 0x200, 0x40, 0);
    assert(invoke("nvnBufferInitialize", buf_other, builder, 0, 0, 0) == 1);
    invoke("nvnBufferBuilderSetStorage", builder, MEMORY, 0x240, 0x40, 0);
    assert(invoke("nvnBufferInitialize", buf_other, builder, 0, 0, 0) == 1);
    assert(invoke("nvnBufferMap", buf_a, 0, 0, 0, 0) == STORAGE + 0x100);
    assert(invoke("nvnBufferGetAddress", buf_a, 0, 0, 0, 0) != 0);
    assert(t_w27_buf_hits == 5 && t_w27_buf_misses == 1);

    /* 3. Overwriting buf_a itself bumps its stripe and invalidates buf_a TLS immediately. */
    invoke("nvnBufferBuilderSetStorage", builder, MEMORY, 0x180, 0x60, 0);
    assert(invoke("nvnBufferInitialize", buf_a, builder, 0, 0, 0) == 1);
    assert(invoke("nvnBufferMap", buf_a, 0, 0, 0, 0) == STORAGE + 0x180);
    assert(t_w27_buf_misses == 2 && t_w27_buf_hits == 5);
    assert(invoke("nvnBufferGetSize", buf_a, 0, 0, 0, 0) == 0x60 && t_w27_buf_hits == 6);

    /* 4. Lock-free BindTexture + bulk BindTextures survive unrelated buffer mutations, invalidate on tex reinit. */
    assert(nvn_objtab_native_reinit(&objs, TEXTURE, NVN_OBJ_TEXTURE));
    invoke("nvnTexturePoolRegisterTexture", POOL_B, INDEX, TEXTURE, 0, 0);
    const u64 cb_addr = 0x8200;
    assert(invoke("nvnCommandBufferInitialize", cb_addr, 0, 0, 0, 0));
    t_w28_tex_resolve_hits = t_w28_tex_resolve_misses = 0;
    invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetTexturePool", cb_addr, POOL_B, 0, 0, 0);
    invoke("nvnCommandBufferBindTexture", cb_addr, 0, 0, (u64)INDEX, 0);
    assert(t_w28_tex_resolve_misses == 1 && t_w28_tex_resolve_hits == 0);
    /* Unrelated buffer init bumps objs.epoch but must NOT flush t_tex_resolve_cache. */
    invoke("nvnBufferBuilderSetStorage", builder, MEMORY, 0x280, 0x40, 0);
    assert(invoke("nvnBufferInitialize", buf_other, builder, 0, 0, 0) == 1);
    invoke("nvnCommandBufferBindTexture", cb_addr, 0, 1, (u64)INDEX, 0);
    assert(t_w28_tex_resolve_hits == 1 && t_w28_tex_resolve_misses == 1);
    const u64 h_arr = HANDLES + 0x200;
    for (u32 i = 0; i < 4; i++) gw64(h_arr + (u64)i * 8u, (u64)INDEX);
    invoke("nvnCommandBufferBindTextures", cb_addr, 0, 2, 4, h_arr);
    assert(t_w28_tex_resolve_hits == 5 && t_w28_tex_resolve_misses == 1);
    /* Texture reinit invalidates immediately. */
    assert(nvn_objtab_native_reinit(&objs, TEXTURE, NVN_OBJ_TEXTURE));
    invoke("nvnTexturePoolRegisterTexture", POOL_B, INDEX, TEXTURE, 0, 0);
    invoke("nvnCommandBufferBindTexture", cb_addr, 0, 6, (u64)INDEX, 0);
    assert(t_w28_tex_resolve_misses == 2 && t_w28_tex_resolve_hits == 5);
    u64 h_rec = invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0);
    assert(h_rec != 0);
    nvn_list_unref(&lists, h_rec);

    /* 5. 16-slot CMD_HOLD_W28_TLS_SLOTS handles 8 distinct CBs cleanly. */
    u64 cbs[8];
    for (u32 i = 0; i < 8; i++) {
        cbs[i] = 0x8400 + (u64)i * 0x100;
        assert(invoke("nvnCommandBufferInitialize", cbs[i], 0, 0, 0, 0));
        invoke("nvnCommandBufferBeginRecording", cbs[i], 0, 0, 0, 0);
    }
    for (u32 i = 0; i < 8; i++) {
        u64 h = invoke("nvnCommandBufferEndRecording", cbs[i], 0, 0, 0, 0);
        assert(h != 0);
        nvn_list_unref(&lists, h);
        invoke("nvnCommandBufferFinalize", cbs[i], 0, 0, 0, 0);
    }

    /* 6. Concurrent buffer + texture mutator vs lock-free reader stress (ASan + TSan). */
    W28ObjsStressCtx sctx = {buf_a, MEMORY, TEXTURE, 0};
    w27_objs_concurrent = 1;
#ifdef _WIN32
    HANDLE mut_th = CreateThread(NULL, 0, w28_objs_mutator, &sctx, 0, NULL);
    assert(mut_th != NULL);
#else
    pthread_t mut_th;
    assert(!pthread_create(&mut_th, NULL, w28_objs_mutator, &sctx));
#endif
    invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetTexturePool", cb_addr, POOL_B, 0, 0, 0);
    for (int i = 0; i < 300; i++) {
        const u64 m = invoke("nvnBufferMap", buf_a, 0, 0, 0, 0);
        assert(m == STORAGE + 0x100 || m == STORAGE + 0x200 || m == STORAGE + 0x180);
        const u64 sz = invoke("nvnBufferGetSize", buf_a, 0, 0, 0, 0);
        assert(sz == 0x100 || sz == 0x60);
        const u64 mp = invoke("nvnBufferGetMemoryPool", buf_a, 0, 0, 0, 0);
        assert(mp == MEMORY);
        invoke("nvnBufferFlushMappedRange", buf_a, 0, 0x40, 0, 0);
        invoke("nvnCommandBufferBindTexture", cb_addr, 0, (u64)(i & 7), (u64)INDEX, 0);
    }
    __atomic_store_n(&sctx.stop, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
    assert(WaitForSingleObject(mut_th, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(mut_th);
#else
    assert(!pthread_join(mut_th, NULL));
#endif
    w27_objs_concurrent = 0;
    u64 h_stress = invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0);
    assert(h_stress != 0);
    nvn_list_unref(&lists, h_stress);
    /* 7. Explicit rollback g_nvn_w28_objs_striped=0 falls back to W27 global seq + locked BindTexture. */
    g_nvn_w28_objs_striped = 0;
    const uint64_t th_off = t_w28_tex_resolve_hits, tm_off = t_w28_tex_resolve_misses;
    invoke("nvnCommandBufferBeginRecording", cb_addr, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetTexturePool", cb_addr, POOL_B, 0, 0, 0);
    invoke("nvnCommandBufferBindTexture", cb_addr, 0, 0, (u64)INDEX, 0);
    u64 h_off = invoke("nvnCommandBufferEndRecording", cb_addr, 0, 0, 0, 0);
    assert(h_off != 0 && t_w28_tex_resolve_hits == th_off && t_w28_tex_resolve_misses == tm_off);
    nvn_list_unref(&lists, h_off);
    assert(invoke("nvnBufferGetMemoryPool", buf_a, 0, 0, 0, 0) == MEMORY);

    invoke("nvnCommandBufferFinalize", cb_addr, 0, 0, 0, 0);
    invoke("nvnBufferFinalize", buf_a, 0, 0, 0, 0);
    invoke("nvnBufferFinalize", buf_other, 0, 0, 0, 0);

    g_nvn_w28_objs_striped = saved_w28;
    g_nvn_w27_objs_cache = saved_objs;
    g_nvn_asagiri_native = saved_native;
}

typedef struct {
    u64 cb_addr;
    u64 handle_va;
    u64 child_handle;
    int iters;
} W29CallWorkerCtx;

#ifdef _WIN32
static DWORD WINAPI w29_call_worker(void* arg) {
#else
static void* w29_call_worker(void* arg) {
#endif
    W29CallWorkerCtx* ctx = arg;
    assert(invoke("nvnCommandBufferInitialize", ctx->cb_addr, 0, 0, 0, 0) == 1);
    for (int i = 0; i < ctx->iters; i++) {
        invoke("nvnCommandBufferBeginRecording", ctx->cb_addr, 0, 0, 0, 0);
        for (int k = 0; k < 20; k++) {
            invoke("nvnCommandBufferCallCommands", ctx->cb_addr, 1, ctx->handle_va, 0, 0);
        }
        const u64 h = invoke("nvnCommandBufferEndRecording", ctx->cb_addr, 0, 0, 0, 0);
        assert(h != 0);
        if ((i & 7) == 7) invoke("nvnCommandBufferAddControlMemory", ctx->cb_addr, 0x30000, 0x1000, 0, 0);
    }
    invoke("nvnCommandBufferFinalize", ctx->cb_addr, 0, 0, 0, 0);
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static void test_w29_call_one_fast(void) {
    /* 1. Strict fail-closed default-ON parser check. */
    int bad = -1;
    assert(nvn_w29_flag_parse(NULL, &bad) == 1 && bad == 0);
    assert(nvn_w29_flag_parse("0", &bad) == 0 && bad == 0);
    assert(nvn_w29_flag_parse("1", &bad) == 1 && bad == 0);
    assert(nvn_w29_flag_parse("", &bad) == 0 && bad == 1);
    assert(nvn_w29_flag_parse("2", &bad) == 0 && bad == 1);
    assert(nvn_w29_flag_parse("01", &bad) == 0 && bad == 1);
    assert(nvn_w29_flag_parse("-1", &bad) == 0 && bad == 1);

    const int saved_fast = g_nvn_w29_call_one_fast;
    const int saved_call_one = g_nvn_call_one;
    const int saved_native = g_nvn_asagiri_native;
    const int saved_marks = g_nvn_oplist_marks;
    g_nvn_call_one = 1;
    g_nvn_asagiri_native = 1;

    const u64 child_cb = 0x9000;
    const u64 parent_cb = 0x9100;
    const u64 h_va = HANDLES + 0x300;
    assert(invoke("nvnCommandBufferInitialize", child_cb, 0, 0, 0, 0) == 1);
    assert(invoke("nvnCommandBufferInitialize", parent_cb, 0, 0, 0, 0) == 1);
    invoke("nvnCommandBufferBeginRecording", child_cb, 0, 0, 0, 0);
    invoke("nvnCommandBufferSetTexturePool", child_cb, POOL_B, 0, 0, 0);
    const u64 child_h = invoke("nvnCommandBufferEndRecording", child_cb, 0, 0, 0, 0);
    assert(child_h != 0);
    gw64(h_va, child_h);

    /* 2. Default OFF: zero credit hits, zero bulk pins, zero inline fast appends. */
    g_nvn_w29_call_one_fast = 0;
    t_w29_call_one_credit_hits = t_w29_call_one_bulk_pins = t_w29_call_one_inline_ops = 0;
    invoke("nvnCommandBufferBeginRecording", parent_cb, 0, 0, 0, 0);
    for (int i = 0; i < 6; i++) invoke("nvnCommandBufferCallCommands", parent_cb, 1, h_va, 0, 0);
    assert(t_w29_call_one_credit_hits == 0 && t_w29_call_one_bulk_pins == 0 && t_w29_call_one_inline_ops == 0);
    const u64 p_off = invoke("nvnCommandBufferEndRecording", parent_cb, 0, 0, 0, 0);
    assert(p_off != 0);

    /* 3. Enabled ON (with marks off then on): 2-hit promotion, lock-free credit hits, inline append, pool propagation. */
    g_nvn_w29_call_one_fast = 1;
    for (int marks = 0; marks <= 1; marks++) {
        g_nvn_oplist_marks = marks;
        t_w29_call_one_credit_hits = t_w29_call_one_bulk_pins = t_w29_call_one_inline_ops = 0;
        w29_pin_drain_trigger();
        w27_defer_unref_drain();
        invoke("nvnCommandBufferBeginRecording", parent_cb, 0, 0, 0, 0);
        for (int i = 0; i < 12; i++) invoke("nvnCommandBufferCallCommands", parent_cb, 1, h_va, 0, 0);
        const CommandBufferRec* prec = test_find_cb(parent_cb);
        assert(prec && prec->texture_pool == POOL_B);
        if (lists.pins) {
            assert(t_w29_call_one_bulk_pins == 1);
            assert(t_w29_call_one_credit_hits == 10);
            assert(t_w29_call_one_inline_ops >= 8);
            assert(t_w29_pin_bank && t_w29_pin_bank->active_credits == 5);
        }
        const u64 p_on = invoke("nvnCommandBufferEndRecording", parent_cb, 0, 0, 0, 0);
        assert(p_on != 0);
        const NvnOpList* pl = nvn_list_find(&lists, p_on);
        assert(pl && pl->ops == 12 && pl->has_call && pl->has_texture_pool && pl->last_texture_pool.pool == POOL_B);
        w29_pin_drain_trigger();
        w27_defer_unref_drain();
        if (lists.pins) assert(!t_w29_pin_bank || t_w29_pin_bank->active_credits == 0);
    }

    /* 4. Multi-thread concurrent pin credit stress + quiescent drain exact refcount check (ASan + TSan). */
    const u64 h_va1 = HANDLES + 0x310;
    const u64 h_va2 = HANDLES + 0x320;
    gw64(h_va1, child_h);
    gw64(h_va2, child_h);
    W29CallWorkerCtx w1 = {0x9200, h_va1, child_h, 40};
    W29CallWorkerCtx w2 = {0x9300, h_va2, child_h, 40};
#ifdef _WIN32
    HANDLE t1 = CreateThread(NULL, 0, w29_call_worker, &w1, 0, NULL);
    HANDLE t2 = CreateThread(NULL, 0, w29_call_worker, &w2, 0, NULL);
    assert(t1 != NULL && t2 != NULL);
#else
    pthread_t t1, t2;
    assert(!pthread_create(&t1, NULL, w29_call_worker, &w1));
    assert(!pthread_create(&t2, NULL, w29_call_worker, &w2));
#endif
    for (int i = 0; i < 20; i++) {
        w29_pin_drain_trigger();
        w27_defer_unref_drain();
    }
#ifdef _WIN32
    assert(WaitForSingleObject(t1, INFINITE) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(t2, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(t1);
    CloseHandle(t2);
#else
    assert(!pthread_join(t1, NULL));
    assert(!pthread_join(t2, NULL));
#endif
    invoke("nvnCommandBufferFinalize", parent_cb, 0, 0, 0, 0);
    invoke("nvnCommandBufferFinalize", child_cb, 0, 0, 0, 0);
    w29_pin_drain_all_quiescent();
    w27_defer_unref_drain();
    /* Exact refcount 0 verification: child_h must be completely reclaimed with zero leaked credits! */
    assert(nvn_list_find(&lists, child_h) == NULL);

    g_nvn_oplist_marks = saved_marks;
    g_nvn_w29_call_one_fast = saved_fast;
    g_nvn_call_one = saved_call_one;
    g_nvn_asagiri_native = saved_native;
}

static void test_w29_buf_tls_compact(void) {
    const int saved_compact = g_nvn_w29_buf_tls_compact;
    const int saved_objs = g_nvn_w27_objs_cache;
    const int saved_w28 = g_nvn_w28_objs_striped;
    const u64 builder = 0x9800;
    const u64 buf_a = 0x9A00;
    u64 buf_other = 0x9A40;
    while (nvn_objtab_buf_stripe(buf_other) == nvn_objtab_buf_stripe(buf_a)) buf_other += 0x40;

    /* 1. Default OFF: compact TLS counters stay 0. */
    g_nvn_w29_buf_tls_compact = 0;
    t_w29_buf_hits = t_w29_buf_misses = 0;
    invoke("nvnBufferBuilderSetDefaults", builder, 0, 0, 0, 0);
    invoke("nvnBufferBuilderSetStorage", builder, MEMORY, 0x100, 0x80, 0);
    assert(invoke("nvnBufferInitialize", buf_a, builder, 0, 0, 0) == 1);
    assert(invoke("nvnBufferMap", buf_a, 0, 0, 0, 0) == STORAGE + 0x100);
    assert(t_w29_buf_hits == 0 && t_w29_buf_misses == 0);

    /* 2. Enabled ON: h_buffer_initialize seeds 64B TLS so first-use calls hit with 0 misses; addr=0 never hits. */
    g_nvn_w29_buf_tls_compact = 1;
    t_w29_buf_hits = t_w29_buf_misses = 0;
    W29BufTls zero_probe;
    assert(w29_buf_tls_try_hit(0, &zero_probe) == 0 && t_w29_buf_hits == 0);
    invoke("nvnBufferBuilderSetStorage", builder, MEMORY, 0x140, 0x90, 0);
    assert(invoke("nvnBufferInitialize", buf_a, builder, 0, 0, 0) == 1);
    assert(invoke("nvnBufferMap", buf_a, 0, 0, 0, 0) == STORAGE + 0x140);
    assert(invoke("nvnBufferGetAddress", buf_a, 0, 0, 0, 0) != 0);
    assert(invoke("nvnBufferGetSize", buf_a, 0, 0, 0, 0) == 0x90);
    assert(invoke("nvnBufferGetMemoryPool", buf_a, 0, 0, 0, 0) == MEMORY);
    assert(invoke("nvnBufferGetMemoryOffset", buf_a, 0, 0, 0, 0) == 0x140);
    invoke("nvnBufferFlushMappedRange", buf_a, 0, 0x40, 0, 0);
    assert(t_w29_buf_hits == 6 && t_w29_buf_misses == 0);

    /* 3. Other stripe init/reinit does not flush buf_a; overwriting buf_a re-seeds immediately. */
    invoke("nvnBufferBuilderSetStorage", builder, MEMORY, 0x200, 0x40, 0);
    assert(invoke("nvnBufferInitialize", buf_other, builder, 0, 0, 0) == 1);
    assert(invoke("nvnBufferMap", buf_a, 0, 0, 0, 0) == STORAGE + 0x140);
    assert(t_w29_buf_hits == 7 && t_w29_buf_misses == 0);
    invoke("nvnBufferBuilderSetStorage", builder, MEMORY, 0x180, 0x60, 0);
    assert(invoke("nvnBufferInitialize", buf_a, builder, 0, 0, 0) == 1);
    assert(invoke("nvnBufferMap", buf_a, 0, 0, 0, 0) == STORAGE + 0x180);
    assert(invoke("nvnBufferGetSize", buf_a, 0, 0, 0, 0) == 0x60);
    assert(t_w29_buf_hits == 9 && t_w29_buf_misses == 0);

    /* 4. nvn_native_reset_caches() folds invalidation into pool_seq (forces clean re-lookup). */
    nvn_native_reset_caches();
    assert(invoke("nvnBufferMap", buf_a, 0, 0, 0, 0) == STORAGE + 0x180);
    assert(t_w29_buf_misses == 1 && t_w29_buf_hits == 9);
    assert(invoke("nvnBufferMap", buf_a, 0, 0, 0, 0) == STORAGE + 0x180);
    assert(t_w29_buf_hits == 10 && t_w29_buf_misses == 1);

    /* 5. 512 buffers (> old 256-slot table) stay resident in 2048-slot compact TLS. */
    const u64 base = 0xA000;
    for (u32 i = 0; i < 512; i++) {
        invoke("nvnBufferBuilderSetStorage", builder, MEMORY, 0x100 + (u64)(i & 15u) * 0x10u, 0x40, 0);
        assert(invoke("nvnBufferInitialize", base + (u64)i * 0x10u, builder, 0, 0, 0) == 1);
    }
    const uint64_t hits_before = t_w29_buf_hits, misses_before = t_w29_buf_misses;
    for (u32 i = 0; i < 512; i++) {
        assert(invoke("nvnBufferGetSize", base + (u64)i * 0x10u, 0, 0, 0, 0) == 0x40);
    }
    assert(t_w29_buf_hits - hits_before > 400 && t_w29_buf_misses == misses_before);
    for (u32 i = 0; i < 512; i++) invoke("nvnBufferFinalize", base + (u64)i * 0x10u, 0, 0, 0, 0);

    /* 6. Concurrent buffer mutator vs compact lock-free reader stress (ASan + TSan). */
    W28ObjsStressCtx sctx = {buf_a, MEMORY, TEXTURE, 0};
    w27_objs_concurrent = 1;
#ifdef _WIN32
    HANDLE mut_th = CreateThread(NULL, 0, w28_objs_mutator, &sctx, 0, NULL);
    assert(mut_th != NULL);
#else
    pthread_t mut_th;
    assert(!pthread_create(&mut_th, NULL, w28_objs_mutator, &sctx));
#endif
    for (int i = 0; i < 400; i++) {
        const u64 m = invoke("nvnBufferMap", buf_a, 0, 0, 0, 0);
        assert(m == STORAGE + 0x100 || m == STORAGE + 0x200 || m == STORAGE + 0x180);
        const u64 sz = invoke("nvnBufferGetSize", buf_a, 0, 0, 0, 0);
        assert(sz == 0x100 || sz == 0x60);
        const u64 mp = invoke("nvnBufferGetMemoryPool", buf_a, 0, 0, 0, 0);
        assert(mp == MEMORY);
        invoke("nvnBufferFlushMappedRange", buf_a, 0, 0x40, 0, 0);
    }
    __atomic_store_n(&sctx.stop, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
    assert(WaitForSingleObject(mut_th, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(mut_th);
#else
    assert(!pthread_join(mut_th, NULL));
#endif
    w27_objs_concurrent = 0;

    invoke("nvnBufferFinalize", buf_a, 0, 0, 0, 0);
    invoke("nvnBufferFinalize", buf_other, 0, 0, 0, 0);
    g_nvn_w29_buf_tls_compact = saved_compact;
    g_nvn_w27_objs_cache = saved_objs;
    g_nvn_w28_objs_striped = saved_w28;
}

int main(int argc, char** argv) {
    if (argc == 2 && !strcmp(argv[1], "--pin")) assert(nvn_list_enable_pin(&lists));
    g_mem = guest;
    g_as_size = 1ull << 32;
    present_wait();
    builders();
    resources();
    lifecycle();
    test_pool_finalize_event_order();
    test_pool_changes();
    test_sync_changes();
    test_program_headers();
    assert(invoke("nvnCommandBufferInitialize", CB, 0, 0, 0, 0));
    CommandBufferRec* cb = test_find_cb(CB);
    empty_list(cb);
    test_call_commands_pool_summary(cb);
    g_nvn_call_one = 1;
    test_call_commands_pool_summary(cb);
    test_single_call(cb);
    for (int enabled = 0; enabled <= 1; enabled++) {
        g_nvn_asagiri_native = enabled;
        u64 handle = record_commands(cb);
        const NvnOpList* list = nvn_list_find(&lists, handle);
        check_stream(list);
        if (!enabled) submit_sizes(handle);
        replay(list, enabled ? 3 : 0, 0);
        if (enabled) {
            test_asagiri_jobs(handle);
            assert(nvn_objtab_native_reinit(&objs, TEXTURE, NVN_OBJ_TEXTURE));
            replay(list, 1, 2);
            assert(nvn_objtab_native_finalize(&objs, BUFFER, NVN_OBJ_BUFFER));
            replay(list, 0, 3);
        }
    }
    assert(nvn_objtab_native_reinit(&objs, BUFFER, NVN_OBJ_BUFFER));
    invoke("nvnTexturePoolRegisterTexture", POOL_B, INDEX, TEXTURE, 0, 0);
    test_wave16_skip_bind_buffer_side(cb);
    test_wave16_state_stripes();
    test_worker_ticks();
    test_wave16_tls_caches();
    test_wave17_cb_stripes_and_profile();
    test_wave18_depth_mode_and_program_cache();
    test_wave19_tex_cache_and_gt_cat();
    g_nvn_defer_free = g_nvn_op_inline = g_nvn_call_one = 1;
    test_wave20_lists_state_and_gt_cat();
    g_nvn_defer_free = g_nvn_op_inline = g_nvn_call_one = 0;
    test_5090_text_write_and_watch();
    test_w27_sync_flag_scan();
    test_w27_objs_cache();
    test_w28_objs_striped();
    test_w29_call_one_fast();
    test_w29_buf_tls_compact();
    test_w27_dispatch_fast();
    test_w27_defer_unref();
    invoke("nvnCommandBufferFinalize", CB, 0, 0, 0, 0);
    const int pin = lists.pins != NULL;
    nvn_list_store_free(&lists);
    if (pin) test_pin_race();
    test_w27_multi_pin();
    nvn_objtab_free(&objs);
    state_stripes_free();
    cb_stripes_free();
    nvn_native_reset_caches();
    return 0;
}

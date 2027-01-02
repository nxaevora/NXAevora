/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The table of the host's NVN object records (gpu/nvn/nvn_objtab.c): records by guest address, replacement, removal with a
   new generation, growth past the first capacity, and the count of one kind. */
#include "nx/gpu/nvn/nvn_objtab.h"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            failures++;                                                      \
        }                                                                    \
    } while (0)

static void test_put_find(void) {
    NvnObjTab t = {0};
    CHECK(!nvn_objtab_find(&t, 0x1000));
    NvnObj* o = nvn_objtab_put(&t, 0x1000, NVN_OBJ_QUEUE, 24);
    CHECK(o && o->kind == NVN_OBJ_QUEUE && o->data);
    for (int i = 0; o && i < 24; i++) CHECK(((unsigned char*)o->data)[i] == 0);
    CHECK(nvn_objtab_find(&t, 0x1000) == o);
    CHECK(!nvn_objtab_find(&t, 0x1004));
    CHECK(!nvn_objtab_put(&t, 0, NVN_OBJ_QUEUE, 8)); /* 0 marks an empty slot */
    CHECK(!nvn_objtab_put(&t, 0x2000, NVN_OBJ_NONE, 8));
    nvn_objtab_free(&t);
}

static void test_replace(void) {
    NvnObjTab t = {0};
    NvnObj* a = nvn_objtab_put(&t, 0x3000, NVN_OBJ_TEXTURE_BUILDER, 16);
    CHECK(a);
    uint32_t g1 = a->generation;
    memset(a->data, 0xAB, 16);
    NvnObj* b = nvn_objtab_put(&t, 0x3000, NVN_OBJ_TEXTURE, 32); /* the address is reused by another object */
    CHECK(b && b->kind == NVN_OBJ_TEXTURE);
    CHECK(b->generation != g1);
    CHECK(((unsigned char*)b->data)[0] == 0); /* the new data is zero, not the old bytes */
    CHECK(!nvn_objtab_valid(&t, 0x3000, g1));
    CHECK(nvn_objtab_valid(&t, 0x3000, b->generation));
    CHECK(nvn_objtab_count(&t, NVN_OBJ_TEXTURE_BUILDER) == 0);
    CHECK(nvn_objtab_count(&t, NVN_OBJ_TEXTURE) == 1);
    nvn_objtab_free(&t);
}

static void test_remove(void) {
    NvnObjTab t = {0};
    NvnObj* a = nvn_objtab_put(&t, 0x4000, NVN_OBJ_SYNC, 8);
    CHECK(a);
    uint32_t g = a->generation;
    CHECK(nvn_objtab_remove(&t, 0x4000));
    CHECK(!nvn_objtab_remove(&t, 0x4000)); /* already gone */
    CHECK(!nvn_objtab_find(&t, 0x4000));
    CHECK(!nvn_objtab_valid(&t, 0x4000, g));
    NvnObj* c = nvn_objtab_put(&t, 0x4000, NVN_OBJ_SYNC, 8); /* the same address again: a new record */
    CHECK(c && c->generation != g);
    CHECK(!nvn_objtab_valid(&t, 0x4000, g));
    nvn_objtab_free(&t);
}

static void test_growth(void) {
    NvnObjTab t = {0};
    enum { N = 5000 };
    for (uint64_t i = 1; i <= N; i++) {
        NvnObj* o = nvn_objtab_put(&t, i * 0x40, NVN_OBJ_MEMORY_POOL, 8);
        CHECK(o);
        if (!o) return;
        *(uint64_t*)o->data = i;
    }
    for (uint64_t i = 1; i <= N; i++) {
        NvnObj* o = nvn_objtab_find(&t, i * 0x40);
        CHECK(o && *(uint64_t*)o->data == i);
    }
    for (uint64_t i = 1; i <= N; i += 2) CHECK(nvn_objtab_remove(&t, i * 0x40));
    for (uint64_t i = 1; i <= N; i++) CHECK((nvn_objtab_find(&t, i * 0x40) != NULL) == (i % 2 == 0));
    /* removed slots stay in the probe chains, and a rebuild drops them while the live records stay */
    for (uint64_t i = N + 1; i <= N + 3000; i++) CHECK(nvn_objtab_put(&t, i * 0x40, NVN_OBJ_SAMPLER_POOL, 8));
    for (uint64_t i = 2; i <= N; i += 2) {
        NvnObj* o = nvn_objtab_find(&t, i * 0x40);
        CHECK(o && *(uint64_t*)o->data == i);
    }
    CHECK(nvn_objtab_count(&t, NVN_OBJ_SAMPLER_POOL) == 3000);
    nvn_objtab_free(&t);
}

static void test_epoch(void) {
    NvnObjTab t = {0};
    uint32_t epoch = __atomic_load_n(&t.epoch, __ATOMIC_RELAXED);
    CHECK(epoch == 0);
    NvnObj* o = nvn_objtab_put(&t, 0x5000, NVN_OBJ_BUFFER, 8);
    CHECK(o);
    uint32_t after_put = __atomic_load_n(&t.epoch, __ATOMIC_RELAXED);
    CHECK(after_put == epoch + 1u);
    CHECK(nvn_objtab_find(&t, 0x5000) == o);
    CHECK(!nvn_objtab_find(&t, 0x6000));
    CHECK(nvn_objtab_valid(&t, 0x5000, o->generation));
    CHECK(__atomic_load_n(&t.epoch, __ATOMIC_RELAXED) == after_put); /* find and valid do not bump */
    CHECK(nvn_objtab_remove(&t, 0x5000));
    uint32_t after_remove = __atomic_load_n(&t.epoch, __ATOMIC_RELAXED);
    CHECK(after_remove == after_put + 1u);
    CHECK(!nvn_objtab_remove(&t, 0x5000)); /* a refused call changes nothing */
    CHECK(__atomic_load_n(&t.epoch, __ATOMIC_RELAXED) == after_remove);
    nvn_objtab_free(&t);
    CHECK(__atomic_load_n(&t.epoch, __ATOMIC_RELAXED) == after_remove + 1u);
}

typedef struct {
    uint32_t forgets;
    uint32_t releases;
    uint64_t addr;
    uint32_t kind;
    void* data;
} HookLog;

static void hook_forget(void* ctx, uint64_t addr, uint32_t kind, void* data) {
    HookLog* log = ctx;
    log->forgets++;
    log->addr = addr;
    log->kind = kind;
    log->data = data;
}

static void hook_release(void* ctx) {
    HookLog* log = ctx;
    log->releases++;
}

static void test_hooks(void) {
    NvnObjTab t = {0};
    HookLog log = {0};
    t.hooks = (NvnObjTabHooks){.ctx = &log, .forget = hook_forget, .release = hook_release};
    NvnObj* a = nvn_objtab_put(&t, 0x7000, NVN_OBJ_QUEUE, 8);
    CHECK(a);
    CHECK(log.forgets == 0 && log.releases == 0); /* a new record has no old index entry */
    void* old_data = a ? a->data : NULL;
    NvnObj* b = nvn_objtab_put(&t, 0x7000, NVN_OBJ_TEXTURE, 16);
    CHECK(b);
    CHECK(log.forgets == 1 && log.addr == 0x7000 && log.kind == NVN_OBJ_QUEUE && log.data == old_data);
    CHECK(!nvn_objtab_put(&t, 0, NVN_OBJ_QUEUE, 8));
    CHECK(log.forgets == 1); /* a refused put changes nothing */
    void* b_data = b ? b->data : NULL;
    CHECK(nvn_objtab_remove(&t, 0x7000));
    CHECK(log.forgets == 2 && log.addr == 0x7000 && log.kind == NVN_OBJ_TEXTURE && log.data == b_data);
    CHECK(!nvn_objtab_remove(&t, 0x7000));
    CHECK(log.forgets == 2);
    nvn_objtab_free(&t);
    CHECK(log.releases == 1);
}

static void test_native_epoch_lifecycle(void) {
    NvnObjTab t = {0};
    NvnObj* o = nvn_objtab_put(&t, 0x8000, NVN_OBJ_BUFFER, 8);
    CHECK(o);
    if (!o) return;
    uint32_t first = o->native_epoch;
    uint32_t generation = o->generation;
    CHECK(first != 0 && o->native_finalized == 0);
    CHECK(nvn_objtab_native_valid(&t, 0x8000, NVN_OBJ_BUFFER, first));
    uint32_t epoch = __atomic_load_n(&t.epoch, __ATOMIC_RELAXED);
    CHECK(!nvn_objtab_native_reinit(&t, 0x8000, NVN_OBJ_TEXTURE)); /* wrong kind changes nothing */
    CHECK(o->native_epoch == first && __atomic_load_n(&t.epoch, __ATOMIC_RELAXED) == epoch);
    CHECK(!nvn_objtab_native_reinit(&t, 0x8100, NVN_OBJ_BUFFER)); /* no record changes nothing */
    CHECK(__atomic_load_n(&t.epoch, __ATOMIC_RELAXED) == epoch);
    CHECK(nvn_objtab_native_reinit(&t, 0x8000, NVN_OBJ_BUFFER));
    CHECK(o->native_epoch != 0 && o->native_epoch != first);
    CHECK(o->native_finalized == 0);
    CHECK(o->generation == generation); /* the legacy generation stays */
    CHECK(__atomic_load_n(&t.epoch, __ATOMIC_RELAXED) == epoch + 1u);
    CHECK(!nvn_objtab_native_valid(&t, 0x8000, NVN_OBJ_BUFFER, first));
    CHECK(nvn_objtab_native_valid(&t, 0x8000, NVN_OBJ_BUFFER, o->native_epoch));
    CHECK(nvn_objtab_valid(&t, 0x8000, generation));
    nvn_objtab_free(&t);
}

static void test_native_finalize_keeps_legacy(void) {
    NvnObjTab t = {0};
    NvnObj* o = nvn_objtab_put(&t, 0x9000, NVN_OBJ_TEXTURE, 16);
    CHECK(o);
    if (!o) return;
    uint32_t generation = o->generation;
    uint32_t first = o->native_epoch;
    void* data = o->data;
    uint32_t epoch = __atomic_load_n(&t.epoch, __ATOMIC_RELAXED);
    CHECK(!nvn_objtab_native_finalize(&t, 0x9000, NVN_OBJ_BUFFER)); /* wrong kind changes nothing */
    CHECK(o->native_finalized == 0 && __atomic_load_n(&t.epoch, __ATOMIC_RELAXED) == epoch);
    CHECK(nvn_objtab_native_finalize(&t, 0x9000, NVN_OBJ_TEXTURE));
    CHECK(o->native_finalized == 1 && __atomic_load_n(&t.epoch, __ATOMIC_RELAXED) == epoch + 1u);
    CHECK(!nvn_objtab_native_valid(&t, 0x9000, NVN_OBJ_TEXTURE, first));
    CHECK(nvn_objtab_find(&t, 0x9000) == o);
    CHECK(nvn_objtab_valid(&t, 0x9000, generation));
    CHECK(o->generation == generation && o->kind == NVN_OBJ_TEXTURE && o->data == data);
    CHECK(!nvn_objtab_native_finalize(&t, 0x9000, NVN_OBJ_TEXTURE)); /* already finalized */
    CHECK(__atomic_load_n(&t.epoch, __ATOMIC_RELAXED) == epoch + 1u);
    CHECK(!nvn_objtab_native_reinit(&t, 0x9000, NVN_OBJ_BUFFER)); /* wrong kind leaves it finalized */
    CHECK(o->native_finalized == 1);
    CHECK(nvn_objtab_native_reinit(&t, 0x9000, NVN_OBJ_TEXTURE));
    CHECK(o->native_finalized == 0);
    CHECK(o->native_epoch != 0 && o->native_epoch != first);
    CHECK(o->generation == generation);
    CHECK(nvn_objtab_native_valid(&t, 0x9000, NVN_OBJ_TEXTURE, o->native_epoch));
    CHECK(!nvn_objtab_native_valid(&t, 0x9000, NVN_OBJ_TEXTURE, first));
    nvn_objtab_free(&t);
}

static void test_native_epoch_invalid_and_wrap(void) {
    NvnObjTab t = {0};
    NvnObj* o = nvn_objtab_put(&t, 0xA000, NVN_OBJ_BUFFER, 8);
    CHECK(o);
    if (!o) return;
    uint32_t first = o->native_epoch;
    CHECK(!nvn_objtab_native_valid(&t, 0, NVN_OBJ_BUFFER, first)); /* addr 0 */
    CHECK(!nvn_objtab_native_valid(&t, 0xA000, NVN_OBJ_BUFFER, 0)); /* epoch 0 */
    CHECK(!nvn_objtab_native_valid(&t, 0xA000, NVN_OBJ_NONE, first));
    CHECK(!nvn_objtab_native_valid(&t, 0xA000, NVN_OBJ_TEXTURE, first)); /* wrong kind */
    CHECK(nvn_objtab_native_valid(&t, 0xA000, NVN_OBJ_BUFFER, first));
    CHECK(nvn_objtab_remove(&t, 0xA000));
    CHECK(o->native_finalized == 1);
    CHECK(!nvn_objtab_native_valid(&t, 0xA000, NVN_OBJ_BUFFER, first)); /* removed */
    CHECK(!nvn_objtab_native_valid(&t, 0xA000, NVN_OBJ_NONE, first));
    t.next_native_epoch = UINT32_MAX;
    NvnObj* w = nvn_objtab_put(&t, 0xB000, NVN_OBJ_SYNC, 8);
    CHECK(w && w->native_epoch == 1); /* the wrap skips 0 */
    CHECK(t.next_native_epoch == 1);
    CHECK(nvn_objtab_native_valid(&t, 0xB000, NVN_OBJ_SYNC, 1));
    NvnObj* n = nvn_objtab_put(&t, 0xB040, NVN_OBJ_SYNC, 8);
    CHECK(n && n->native_epoch == 2);
    nvn_objtab_free(&t);
}

static void test_native_epoch_slot_reuse(void) {
    NvnObjTab t = {0};
    NvnObj* o = nvn_objtab_put(&t, 0xC000, NVN_OBJ_BUFFER, 8);
    CHECK(o);
    if (!o) return;
    uint32_t first_epoch = o->native_epoch;
    CHECK(nvn_objtab_remove(&t, 0xC000));
    CHECK(o->native_finalized == 1);
    NvnObj* o2 = nvn_objtab_put(&t, 0xC000, NVN_OBJ_BUFFER, 8); /* the same address again: the removed slot is reused */
    CHECK(o2);
    CHECK(o2 == o);
    CHECK(o2->native_finalized == 0); /* put resets the flag; calloc does not touch a reused slot */
    CHECK(o2->native_epoch != first_epoch);
    CHECK(nvn_objtab_native_valid(&t, 0xC000, NVN_OBJ_BUFFER, o2->native_epoch));
    CHECK(!nvn_objtab_native_valid(&t, 0xC000, NVN_OBJ_BUFFER, first_epoch));
    nvn_objtab_free(&t);
}

static void test_native_bind_buffer_valid(void) {
    enum { BUF = 0x10000, POOL = 0x20000, OTHER = 0x30000 };
    NvnObjTab t = {0};
    NvnObj* buffer = nvn_objtab_put(&t, BUF, NVN_OBJ_BUFFER, 8);
    NvnObj* pool = nvn_objtab_put(&t, POOL, NVN_OBJ_MEMORY_POOL, 8);
    NvnObj* other = nvn_objtab_put(&t, OTHER, NVN_OBJ_TEXTURE, 8);
    CHECK(buffer && pool && other);
    if (!buffer || !pool || !other) {
        nvn_objtab_free(&t);
        return;
    }
    uint32_t epoch = buffer->native_epoch;
    uint32_t pool_gen = pool->generation;
    CHECK(epoch != 0 && pool_gen != 0);
    /* live buffer, matching epoch, resolved, and a live memory pool of the matching generation */
    CHECK(nvn_objtab_native_bind_buffer_valid(&t, BUF, epoch, 1u, POOL, pool_gen));
    CHECK(!nvn_objtab_native_bind_buffer_valid(NULL, BUF, epoch, 1u, POOL, pool_gen));
    CHECK(!nvn_objtab_native_bind_buffer_valid(&t, BUF, epoch, 0u, POOL, pool_gen));
    CHECK(!nvn_objtab_native_bind_buffer_valid(&t, BUF, 0u, 1u, POOL, pool_gen));
    CHECK(!nvn_objtab_native_bind_buffer_valid(&t, BUF, epoch + 1u, 1u, POOL, pool_gen));
    /* wrong object kind */
    CHECK(!nvn_objtab_native_bind_buffer_valid(&t, OTHER, other->native_epoch, 1u, POOL, pool_gen));
    CHECK(!nvn_objtab_native_bind_buffer_valid(&t, POOL, pool->native_epoch, 1u, POOL, pool_gen));
    /* wrong legacy pool generation */
    CHECK(!nvn_objtab_native_bind_buffer_valid(&t, BUF, epoch, 1u, POOL, pool_gen + 1u));
    /* removed pool */
    CHECK(nvn_objtab_remove(&t, POOL));
    CHECK(!nvn_objtab_native_bind_buffer_valid(&t, BUF, epoch, 1u, POOL, pool_gen));
    NvnObj* pool2 = nvn_objtab_put(&t, POOL, NVN_OBJ_MEMORY_POOL, 8);
    CHECK(pool2 && pool2->generation != pool_gen);
    if (!pool2) {
        nvn_objtab_free(&t);
        return;
    }
    CHECK(!nvn_objtab_native_bind_buffer_valid(&t, BUF, epoch, 1u, POOL, pool_gen));
    CHECK(nvn_objtab_native_bind_buffer_valid(&t, BUF, epoch, 1u, POOL, pool2->generation));
    /* finalized buffer */
    CHECK(nvn_objtab_native_finalize(&t, BUF, NVN_OBJ_BUFFER));
    CHECK(!nvn_objtab_native_bind_buffer_valid(&t, BUF, epoch, 1u, POOL, pool2->generation));
    /* re-initialized buffer: the old epoch fails, the new epoch passes */
    CHECK(nvn_objtab_native_reinit(&t, BUF, NVN_OBJ_BUFFER));
    CHECK(buffer->native_epoch != epoch);
    CHECK(!nvn_objtab_native_bind_buffer_valid(&t, BUF, epoch, 1u, POOL, pool2->generation));
    CHECK(nvn_objtab_native_bind_buffer_valid(&t, BUF, buffer->native_epoch, 1u, POOL, pool2->generation));
    /* replaced record: a new native epoch */
    uint32_t reinit_epoch = buffer->native_epoch;
    NvnObj* replaced = nvn_objtab_put(&t, BUF, NVN_OBJ_BUFFER, 8);
    CHECK(replaced && replaced->native_epoch != reinit_epoch);
    if (replaced) {
        CHECK(!nvn_objtab_native_bind_buffer_valid(&t, BUF, reinit_epoch, 1u, POOL, pool2->generation));
        CHECK(nvn_objtab_native_bind_buffer_valid(&t, BUF, replaced->native_epoch, 1u, POOL, pool2->generation));
    }
    nvn_objtab_free(&t);
}

static void test_native_bind_texture_valid(void) {
    enum { TEX = 0x40000, POOL = 0x50000, WRONG_POOL = 0x60000 };
    NvnObjTab t = {0};
    NvnObj* tex = nvn_objtab_put(&t, TEX, NVN_OBJ_TEXTURE, 8);
    NvnObj* pool = nvn_objtab_put(&t, POOL, NVN_OBJ_MEMORY_POOL, 8);
    NvnObj* wrong_pool = nvn_objtab_put(&t, WRONG_POOL, NVN_OBJ_TEXTURE_POOL, 8);
    CHECK(tex && pool && wrong_pool);
    if (!tex || !pool || !wrong_pool) {
        nvn_objtab_free(&t);
        return;
    }
    uint32_t epoch = tex->native_epoch;
    uint32_t pool_gen = pool->generation;
    CHECK(epoch != 0 && pool_gen != 0);
    /* live texture, matching epoch, resolved, and a live memory pool of the matching generation */
    CHECK(nvn_objtab_native_bind_texture_valid(&t, TEX, epoch, 1u, POOL, pool_gen));
    CHECK(!nvn_objtab_native_bind_texture_valid(NULL, TEX, epoch, 1u, POOL, pool_gen));
    CHECK(!nvn_objtab_native_bind_texture_valid(&t, TEX, epoch, 0u, POOL, pool_gen));
    CHECK(!nvn_objtab_native_bind_texture_valid(&t, TEX, 0u, 1u, POOL, pool_gen));
    CHECK(!nvn_objtab_native_bind_texture_valid(&t, TEX, epoch + 1u, 1u, POOL, pool_gen));
    /* zero or other memory pool generation */
    CHECK(!nvn_objtab_native_bind_texture_valid(&t, TEX, epoch, 1u, POOL, 0u));
    CHECK(!nvn_objtab_native_bind_texture_valid(&t, TEX, epoch, 1u, POOL, pool_gen + 1u));
    /* wrong texture kind */
    CHECK(!nvn_objtab_native_bind_texture_valid(&t, POOL, pool->native_epoch, 1u, POOL, pool_gen));
    /* non-memory-pool record at memory_pool and memory_pool 0 */
    CHECK(!nvn_objtab_native_bind_texture_valid(&t, TEX, epoch, 1u, WRONG_POOL, pool_gen));
    CHECK(!nvn_objtab_native_bind_texture_valid(&t, TEX, epoch, 1u, 0, pool_gen));
    /* finalized texture */
    CHECK(nvn_objtab_native_finalize(&t, TEX, NVN_OBJ_TEXTURE));
    CHECK(!nvn_objtab_native_bind_texture_valid(&t, TEX, epoch, 1u, POOL, pool_gen));
    /* re-initialized texture */
    CHECK(nvn_objtab_native_reinit(&t, TEX, NVN_OBJ_TEXTURE));
    CHECK(tex->native_epoch != epoch);
    CHECK(!nvn_objtab_native_bind_texture_valid(&t, TEX, epoch, 1u, POOL, pool_gen));
    CHECK(nvn_objtab_native_bind_texture_valid(&t, TEX, tex->native_epoch, 1u, POOL, pool_gen));
    /* replaced record */
    uint32_t reinit_epoch = tex->native_epoch;
    NvnObj* replaced = nvn_objtab_put(&t, TEX, NVN_OBJ_TEXTURE, 8);
    CHECK(replaced && replaced->native_epoch != reinit_epoch);
    if (!replaced) {
        nvn_objtab_free(&t);
        return;
    }
    CHECK(!nvn_objtab_native_bind_texture_valid(&t, TEX, reinit_epoch, 1u, POOL, pool_gen));
    CHECK(nvn_objtab_native_bind_texture_valid(&t, TEX, replaced->native_epoch, 1u, POOL, pool_gen));
    /* a memory pool record without data is refused */
    void* saved_data = pool->data;
    pool->data = NULL;
    CHECK(!nvn_objtab_native_bind_texture_valid(&t, TEX, replaced->native_epoch, 1u, POOL, pool_gen));
    pool->data = saved_data;
    /* removed memory pool, then a new one at the same address: only its generation passes */
    CHECK(nvn_objtab_remove(&t, POOL));
    CHECK(!nvn_objtab_native_bind_texture_valid(&t, TEX, replaced->native_epoch, 1u, POOL, pool_gen));
    NvnObj* pool2 = nvn_objtab_put(&t, POOL, NVN_OBJ_MEMORY_POOL, 8);
    CHECK(pool2 && pool2->generation != pool_gen);
    if (!pool2) {
        nvn_objtab_free(&t);
        return;
    }
    CHECK(!nvn_objtab_native_bind_texture_valid(&t, TEX, replaced->native_epoch, 1u, POOL, pool_gen));
    CHECK(nvn_objtab_native_bind_texture_valid(&t, TEX, replaced->native_epoch, 1u, POOL, pool2->generation));
    nvn_objtab_free(&t);
}

static void test_descriptor_pool_lifecycle(NvnObjKind kind, NvnObjKind other_kind, uint64_t pool_addr,
                                           uint64_t other_addr, uint64_t mem_addr) {
    NvnObjTab t = {0};
    NvnObj* pool = nvn_objtab_put(&t, pool_addr, kind, 8);
    NvnObj* mempool = nvn_objtab_put(&t, mem_addr, NVN_OBJ_MEMORY_POOL, 8);
    NvnObj* other = nvn_objtab_put(&t, other_addr, other_kind, 8);
    CHECK(pool && mempool && other);
    if (!pool || !mempool || !other) {
        nvn_objtab_free(&t);
        return;
    }
    uint32_t epoch = pool->native_epoch;
    uint32_t pool_gen = mempool->generation;
    CHECK(epoch != 0 && pool_gen != 0);
    CHECK(nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, epoch, mem_addr, pool_gen));
    CHECK(!nvn_objtab_native_descriptor_pool_valid(NULL, pool_addr, kind, epoch, mem_addr, pool_gen));
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, 0u, mem_addr, pool_gen));
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, epoch + 1u, mem_addr, pool_gen));
    /* zero or other memory pool generation */
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, epoch, mem_addr, 0u));
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, epoch, mem_addr, pool_gen + 1u));
    /* wrong pool kind */
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, other_kind, epoch, mem_addr, pool_gen));
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, other_addr, kind, other->native_epoch, mem_addr, pool_gen));
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, mem_addr, kind, mempool->native_epoch, mem_addr, pool_gen));
    /* non-memory-pool record at memory_pool and memory_pool 0 */
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, epoch, other_addr, pool_gen));
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, epoch, 0, pool_gen));
    /* finalized pool */
    CHECK(nvn_objtab_native_finalize(&t, pool_addr, kind));
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, epoch, mem_addr, pool_gen));
    /* re-initialized pool */
    CHECK(nvn_objtab_native_reinit(&t, pool_addr, kind));
    CHECK(pool->native_epoch != epoch);
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, epoch, mem_addr, pool_gen));
    CHECK(nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, pool->native_epoch, mem_addr, pool_gen));
    /* replaced record */
    uint32_t reinit_epoch = pool->native_epoch;
    NvnObj* replaced = nvn_objtab_put(&t, pool_addr, kind, 8);
    CHECK(replaced && replaced->native_epoch != reinit_epoch);
    if (!replaced) {
        nvn_objtab_free(&t);
        return;
    }
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, reinit_epoch, mem_addr, pool_gen));
    CHECK(nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, replaced->native_epoch, mem_addr, pool_gen));
    /* a memory pool record without data is refused */
    void* saved_data = mempool->data;
    mempool->data = NULL;
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, replaced->native_epoch, mem_addr, pool_gen));
    mempool->data = saved_data;
    /* removed memory pool, then a new one at the same address: only its generation passes */
    CHECK(nvn_objtab_remove(&t, mem_addr));
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, replaced->native_epoch, mem_addr, pool_gen));
    NvnObj* mempool2 = nvn_objtab_put(&t, mem_addr, NVN_OBJ_MEMORY_POOL, 8);
    CHECK(mempool2 && mempool2->generation != pool_gen);
    if (!mempool2) {
        nvn_objtab_free(&t);
        return;
    }
    CHECK(!nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, replaced->native_epoch, mem_addr, pool_gen));
    CHECK(nvn_objtab_native_descriptor_pool_valid(&t, pool_addr, kind, replaced->native_epoch, mem_addr,
                                                   mempool2->generation));
    nvn_objtab_free(&t);
}

static void test_native_descriptor_pool_valid(void) {
    test_descriptor_pool_lifecycle(NVN_OBJ_TEXTURE_POOL, NVN_OBJ_SAMPLER_POOL, 0x80000, 0xA0000, 0x90000);
    test_descriptor_pool_lifecycle(NVN_OBJ_SAMPLER_POOL, NVN_OBJ_TEXTURE_POOL, 0xB0000, 0xC0000, 0xD0000);
}

static void test_tex_epoch(void) {
    NvnObjTab t = {0};
    CHECK(nvn_objtab_tex_epoch(&t) == 1u);
    /* Buffer mutations must NOT bump tex_epoch. */
    NvnObj* buf = nvn_objtab_put(&t, 0x1000, NVN_OBJ_BUFFER, 8);
    CHECK(buf && nvn_objtab_tex_epoch(&t) == 1u);
    CHECK(nvn_objtab_native_reinit(&t, 0x1000, NVN_OBJ_BUFFER) && nvn_objtab_tex_epoch(&t) == 1u);
    CHECK(nvn_objtab_native_finalize(&t, 0x1000, NVN_OBJ_BUFFER) && nvn_objtab_tex_epoch(&t) == 1u);
    CHECK(nvn_objtab_remove(&t, 0x1000) && nvn_objtab_tex_epoch(&t) == 1u);
    /* Texture put, finalize, reinit, remove, and kind-replacement MUST bump tex_epoch (kills M4). */
    NvnObj* tex = nvn_objtab_put(&t, 0x2000, NVN_OBJ_TEXTURE, 8);
    CHECK(tex && nvn_objtab_tex_epoch(&t) == 2u);
    CHECK(nvn_objtab_native_finalize(&t, 0x2000, NVN_OBJ_TEXTURE) && nvn_objtab_tex_epoch(&t) == 3u);
    CHECK(!nvn_objtab_native_finalize(&t, 0x2000, NVN_OBJ_TEXTURE) && nvn_objtab_tex_epoch(&t) == 3u);
    CHECK(nvn_objtab_native_reinit(&t, 0x2000, NVN_OBJ_TEXTURE) && nvn_objtab_tex_epoch(&t) == 4u);
    CHECK(nvn_objtab_put(&t, 0x2000, NVN_OBJ_BUFFER, 8) && nvn_objtab_tex_epoch(&t) == 5u);
    CHECK(nvn_objtab_put(&t, 0x3000, NVN_OBJ_TEXTURE, 8) && nvn_objtab_tex_epoch(&t) == 6u);
    CHECK(nvn_objtab_remove(&t, 0x3000) && nvn_objtab_tex_epoch(&t) == 7u);
    nvn_objtab_free(&t);
}

static void test_pinned_texture_records(void) {
    NvnObjTab t = {0};
    NvnObj* o = nvn_objtab_put(&t, 0x7000, NVN_OBJ_TEXTURE, sizeof(NvnTexture));
    CHECK(o && o->data);
    if (!o || !o->data) {
        nvn_objtab_free(&t);
        return;
    }
    NvnTexture* tex = (NvnTexture*)o->data;
    tex->address = 0x123456789ull;
    tex->builder.flags = 0xABCu;
    tex->layout.width = 640u;
    const uint32_t gen = o->generation, epoch = o->native_epoch;
    const NvnTexture snapshot = *tex;
    uint32_t out_gen = 0;
    NvnPinnedTexture* pin = nvn_objtab_pin_texture(&t, 0x7000, epoch, &out_gen);
    CHECK(pin && out_gen == gen && pin->addr == 0x7000 && pin->generation == gen && pin->native_epoch == epoch);
    CHECK(pin && pin->refs == 1u && pin->texture.address == snapshot.address &&
          pin->texture.builder.flags == snapshot.builder.flags && pin->texture.layout.width == snapshot.layout.width);
    CHECK(!nvn_objtab_pin_texture(&t, 0x7000, epoch + 1u, &out_gen)); /* wrong epoch */
    CHECK(!nvn_objtab_pin_texture(&t, 0x7100, epoch, &out_gen));      /* no record */
    CHECK(!nvn_objtab_pin_texture(&t, 0x7000, 0u, &out_gen));         /* epoch 0 never matches */

    /* In-place reinit changes epoch and live bytes; the pinned snapshot stays immutable. */
    memset(o->data, 0x55, sizeof(NvnTexture));
    CHECK(nvn_objtab_native_reinit(&t, 0x7000, NVN_OBJ_TEXTURE));
    CHECK(pin && pin->texture.address == snapshot.address && pin->texture.builder.flags == snapshot.builder.flags &&
          pin->refs == 1u);
    uint32_t gen2 = 0;
    NvnPinnedTexture* pin2 = nvn_objtab_pin_texture(&t, 0x7000, o->native_epoch, &gen2);
    CHECK(pin2 && pin2 != pin && gen2 == gen && pin2->native_epoch == o->native_epoch);
    CHECK(pin2 && pin2->texture.address == 0x5555555555555555ull && pin2->refs == 1u);

    /* Finalize refuses new pins but old pins stay readable. A put that replaces the record changes the generation. */
    CHECK(nvn_objtab_native_finalize(&t, 0x7000, NVN_OBJ_TEXTURE));
    CHECK(!nvn_objtab_pin_texture(&t, 0x7000, o->native_epoch, &gen2));
    CHECK(pin && pin2 && pin->refs == 1u && pin2->refs == 1u);
    NvnObj* replaced = nvn_objtab_put(&t, 0x7000, NVN_OBJ_TEXTURE, sizeof(NvnTexture));
    CHECK(replaced && replaced->generation != gen);
    CHECK(pin && pin->generation == gen && pin->refs == 1u);

    /* Atomic retain/release balance and free at 0. */
    CHECK(nvn_pinned_texture_retain(pin) == pin && __atomic_load_n(&pin->refs, __ATOMIC_RELAXED) == 2u);
    nvn_pinned_texture_release(pin);
    CHECK(__atomic_load_n(&pin->refs, __ATOMIC_RELAXED) == 1u);
    nvn_pinned_texture_release(pin);
    CHECK(__atomic_load_n(&pin2->refs, __ATOMIC_RELAXED) == 1u);
    nvn_pinned_texture_release(pin2);
    nvn_objtab_free(&t);
}

static void test_pin_gen_bit_wrap(void) {
    NvnObjTab t = {0};
    t.next_generation = 0x7FFFFFFFu;
    t.next_native_epoch = 0x7FFFFFFFu;
    NvnObj* o = nvn_objtab_put(&t, 0xE000, NVN_OBJ_TEXTURE, 8);
    CHECK(o);
    if (!o) {
        nvn_objtab_free(&t);
        return;
    }
    CHECK(o->generation == 1u && o->native_epoch == 1u);
    CHECK((o->generation & NVN_PIN_GEN_BIT) == 0 && (o->native_epoch & NVN_PIN_GEN_BIT) == 0);
    t.next_generation = 0x7FFFFFFFu;
    t.next_native_epoch = 0x7FFFFFFFu;
    CHECK(nvn_objtab_native_reinit(&t, 0xE000, NVN_OBJ_TEXTURE));
    CHECK(o->generation == 1u && o->native_epoch == 1u);
    CHECK((o->generation & NVN_PIN_GEN_BIT) == 0 && (o->native_epoch & NVN_PIN_GEN_BIT) == 0);
    CHECK(t.next_generation == 0x7FFFFFFFu && t.next_native_epoch == 1u);
    nvn_objtab_free(&t);
}

int main(void) {
    test_put_find();
    test_replace();
    test_remove();
    test_growth();
    test_epoch();
    test_hooks();
    test_native_epoch_lifecycle();
    test_native_finalize_keeps_legacy();
    test_native_epoch_invalid_and_wrap();
    test_native_epoch_slot_reuse();
    test_native_bind_buffer_valid();
    test_native_bind_texture_valid();
    test_native_descriptor_pool_valid();
    test_tex_epoch();
    test_pinned_texture_records();
    test_pin_gen_bit_wrap();
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("nvn_objtab: ok\n");
    return 0;
}

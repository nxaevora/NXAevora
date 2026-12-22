/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The pure lookup structures of the NVN command producers (gpu/nvn/nvn_resolve.c): the texture index map, the
   memory-pool buffer range index and the epoch-tagged buffer resolve cache. */
#include "nx/gpu/nvn/nvn_resolve.h"
#include <stdio.h>

static int failures;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            failures++;                                                      \
        }                                                                    \
    } while (0)

typedef struct {
    uint64_t pools[4];
    uint32_t generations[4];
    uint32_t count;
} LiveSet;

static void live_add(LiveSet* set, uint64_t pool, uint32_t generation) {
    if (set->count < sizeof set->pools / sizeof set->pools[0]) {
        set->pools[set->count] = pool;
        set->generations[set->count] = generation;
        set->count++;
    }
}

static int live_set_fn(void* ctx, uint64_t pool, uint32_t generation) {
    const LiveSet* set = ctx;
    for (uint32_t i = 0; i < set->count; i++)
        if (set->pools[i] == pool && set->generations[i] == generation) return 1;
    return 0;
}

static void test_map_basic(void) {
    NvnTextureIndexMap map = {0};
    uint64_t texture = 0;
    LiveSet live = {0};
    CHECK(nvn_texture_index_remember(&map, 0x1000, 1, 2, 7, 0x5000));
    CHECK(!nvn_texture_index_remember(&map, 0, 1, 2, 7, 0x5000)); /* pool 0 is refused */
    CHECK(!nvn_texture_index_remember(&map, 0x1000, 1, 2, 7, 0)); /* texture 0 is refused */
    CHECK(nvn_texture_index_find(&map, 0x1000, 1, 2, 7, live_set_fn, &live, &texture));
    CHECK(texture == 0x5000);
    texture = 0;
    CHECK(!nvn_texture_index_find(&map, 0x1000, 2, 2, 7, live_set_fn, &live, &texture)); /* other generation */
    CHECK(!nvn_texture_index_find(&map, 0x2000, 1, 2, 7, live_set_fn, &live, &texture)); /* other pool */
    CHECK(!nvn_texture_index_find(&map, 0x1000, 1, 2, 8, live_set_fn, &live, &texture)); /* other index */
    CHECK(!nvn_texture_index_find(&map, 0x1000, 1, 3, 7, live_set_fn, &live, &texture)); /* other mode */
    /* the same index with a different mode is a different key */
    CHECK(nvn_texture_index_remember(&map, 0x1000, 1, 3, 7, 0x6000));
    CHECK(nvn_texture_index_find(&map, 0x1000, 1, 3, 7, live_set_fn, &live, &texture));
    CHECK(texture == 0x6000);
    CHECK(nvn_texture_index_find(&map, 0x1000, 1, 2, 7, live_set_fn, &live, &texture));
    CHECK(texture == 0x5000); /* the first key kept its texture */
    /* remember replaces an entry with an equal (pool, pool_generation) */
    CHECK(nvn_texture_index_remember(&map, 0x1000, 1, 2, 7, 0x7000));
    CHECK(nvn_texture_index_find(&map, 0x1000, 1, 2, 7, live_set_fn, &live, &texture));
    CHECK(texture == 0x7000);
    CHECK(!nvn_texture_index_find(&map, 0x1000, 1, 2, 7, live_set_fn, &live, NULL));
    nvn_texture_index_free(&map);
    CHECK(!map.bucket && map.capacity == 0 && map.used == 0);
}

static void test_map_pool_zero(void) {
    NvnTextureIndexMap map = {0};
    uint64_t texture = 0;
    LiveSet live = {0};
    CHECK(nvn_texture_index_remember(&map, 0x100, 1, 0, 5, 0x900));
    live_add(&live, 0x100, 1);
    /* one live entry gives 1 */
    CHECK(nvn_texture_index_find(&map, 0, 0, 0, 5, live_set_fn, &live, &texture));
    CHECK(texture == 0x900);
    /* all entries dead gives 0 */
    live.count = 0;
    texture = 0;
    CHECK(!nvn_texture_index_find(&map, 0, 0, 0, 5, live_set_fn, &live, &texture));
    CHECK(texture == 0);
    /* pool 0 needs a live predicate */
    CHECK(!nvn_texture_index_find(&map, 0, 0, 0, 5, NULL, NULL, &texture));
    nvn_texture_index_free(&map);

    /* two live entries with the same texture give 1 */
    NvnTextureIndexMap same = {0};
    LiveSet both = {0};
    CHECK(nvn_texture_index_remember(&same, 0x100, 1, 0, 5, 0x900));
    CHECK(nvn_texture_index_remember(&same, 0x200, 1, 0, 5, 0x900));
    live_add(&both, 0x100, 1);
    live_add(&both, 0x200, 1);
    texture = 0;
    CHECK(nvn_texture_index_find(&same, 0, 0, 0, 5, live_set_fn, &both, &texture));
    CHECK(texture == 0x900);
    nvn_texture_index_free(&same);

    /* two live entries with different textures give 0 */
    NvnTextureIndexMap diff = {0};
    CHECK(nvn_texture_index_remember(&diff, 0x100, 1, 0, 5, 0x900));
    CHECK(nvn_texture_index_remember(&diff, 0x200, 1, 0, 5, 0xA00));
    texture = 0;
    CHECK(!nvn_texture_index_find(&diff, 0, 0, 0, 5, live_set_fn, &both, &texture));
    /* entries that fail the liveness predicate are skipped */
    LiveSet only_200 = {0};
    live_add(&only_200, 0x200, 1);
    CHECK(nvn_texture_index_find(&diff, 0, 0, 0, 5, live_set_fn, &only_200, &texture));
    CHECK(texture == 0xA00);
    LiveSet only_100 = {0};
    live_add(&only_100, 0x100, 1);
    CHECK(nvn_texture_index_find(&diff, 0, 0, 0, 5, live_set_fn, &only_100, &texture));
    CHECK(texture == 0x900);
    /* a stale pool generation is not live */
    LiveSet stale = {0};
    live_add(&stale, 0x100, 2);
    CHECK(!nvn_texture_index_find(&diff, 0, 0, 0, 5, live_set_fn, &stale, &texture));
    nvn_texture_index_free(&diff);
}

static void test_map_bucket_growth(void) {
    NvnTextureIndexMap map = {0};
    const uint32_t count = 40; /* more than the initial capacity of one bucket */
    uint64_t texture = 0;
    LiveSet live = {0};
    for (uint32_t i = 0; i < count; i++)
        CHECK(nvn_texture_index_remember(&map, 0x1000 + i, i + 1u, 4, 9, 0x8000 + i));
    for (uint32_t i = 0; i < count; i++) {
        CHECK(nvn_texture_index_find(&map, 0x1000 + i, i + 1u, 4, 9, live_set_fn, &live, &texture));
        CHECK(texture == 0x8000 + i);
    }
    nvn_texture_index_free(&map);
}

static void test_map_key_growth(void) {
    NvnTextureIndexMap map = {0};
    const uint32_t count = 200; /* more keys than the first table capacity */
    uint64_t texture = 0;
    LiveSet live = {0};
    for (uint32_t i = 0; i < count; i++) CHECK(nvn_texture_index_remember(&map, 0x1000, 1, i % 4u, i, 0x8000 + i));
    for (uint32_t i = 0; i < count; i++) {
        CHECK(nvn_texture_index_find(&map, 0x1000, 1, i % 4u, i, live_set_fn, &live, &texture));
        CHECK(texture == 0x8000 + i);
    }
    nvn_texture_index_free(&map);
}

static void test_cache_basic(void) {
    NvnResolveCache cache = {0};
    uint64_t buffer = 0;
    uint32_t generation = 0;
    /* a lookup on an empty cache misses */
    CHECK(!nvn_resolve_cache_lookup(&cache, 0x10000, 64, 1, &buffer, &generation));
    /* a stored positive hits and returns the same (buffer, generation) */
    nvn_resolve_cache_store(&cache, 0x10000, 64, 0xB000, 7, 1);
    CHECK(nvn_resolve_cache_lookup(&cache, 0x10000, 64, 1, &buffer, &generation));
    CHECK(buffer == 0xB000 && generation == 7);
    /* the same addr with a different size misses */
    buffer = 0;
    generation = 0;
    CHECK(!nvn_resolve_cache_lookup(&cache, 0x10000, 128, 1, &buffer, &generation));
    CHECK(buffer == 0 && generation == 0);
    /* an epoch bump makes the next lookup miss */
    CHECK(!nvn_resolve_cache_lookup(&cache, 0x10000, 64, 2, &buffer, &generation));
    /* a store at the new epoch replaces the old entry */
    nvn_resolve_cache_store(&cache, 0x10000, 64, 0xB200, 9, 2);
    CHECK(nvn_resolve_cache_lookup(&cache, 0x10000, 64, 2, &buffer, &generation));
    CHECK(buffer == 0xB200 && generation == 9);
    CHECK(!nvn_resolve_cache_lookup(&cache, 0x10000, 64, 1, &buffer, &generation));
    /* only positive results are kept */
    nvn_resolve_cache_store(&cache, 0x20000, 32, 0, 3, 2);
    CHECK(!nvn_resolve_cache_lookup(&cache, 0x20000, 32, 2, &buffer, &generation));
    CHECK(!nvn_resolve_cache_lookup(&cache, 0x10000, 64, 2, NULL, &generation));
}

static void test_cache_collision(void) {
    NvnResolveCache cache = {0};
    uint64_t buffer = 0;
    uint32_t generation = 0;
    nvn_resolve_cache_store(&cache, 0x1000, 16, 0xA000, 1, 3);
    uint64_t other = 0;
    int collided = 0;
    for (uint64_t addr = 0x2000; addr < 0x20000 && !collided; addr += 0x10) {
        nvn_resolve_cache_store(&cache, addr, 16, 0xB000, 2, 3);
        if (!nvn_resolve_cache_lookup(&cache, 0x1000, 16, 3, &buffer, &generation)) {
            collided = 1;
            other = addr;
        }
    }
    CHECK(collided);
    /* the colliding store evicted the older entry; the newer entry hits */
    CHECK(!nvn_resolve_cache_lookup(&cache, 0x1000, 16, 3, &buffer, &generation));
    CHECK(nvn_resolve_cache_lookup(&cache, other, 16, 3, &buffer, &generation));
    CHECK(buffer == 0xB000 && generation == 2);
}

static void test_buffer_index_basic(void) {
    NvnBufferIndexMap map = {0};
    uint64_t buffer = 0;
    uint32_t generation = 0;
    CHECK(nvn_buffer_index_pool_set(&map, 0x1000, 3, 0x100000, 0x10000));
    CHECK(!nvn_buffer_index_pool_set(&map, 0, 3, 0x100000, 0x10000)); /* pool 0 is refused */
    CHECK(!nvn_buffer_index_remember(&map, 0x2000, 3, 0xB000, 7, 0x200000, 0x100)); /* absent pool */
    CHECK(!nvn_buffer_index_remember(&map, 0x1000, 3, 0, 7, 0x100200, 0x100)); /* buffer 0 is refused */
    CHECK(!nvn_buffer_index_remember(&map, 0x1000, 4, 0xB000, 7, 0x100200, 0x100)); /* other pool generation */
    CHECK(nvn_buffer_index_remember(&map, 0x1000, 3, 0xB000, 7, 0x100200, 0x100));
    CHECK(nvn_buffer_index_find(&map, 0x1000, 3, 0x100280, 0x40, &buffer, &generation));
    CHECK(buffer == 0xB000 && generation == 7);
    buffer = 0;
    generation = 0;
    CHECK(nvn_buffer_index_find_addr(&map, 0x100280, 0x40, &buffer, &generation));
    CHECK(buffer == 0xB000 && generation == 7);
    CHECK(nvn_buffer_index_find(&map, 0x1000, 3, 0x100200, 0x100, &buffer, &generation));
    CHECK(nvn_buffer_index_find(&map, 0x1000, 3, 0x1002FF, 1, &buffer, &generation));
    CHECK(nvn_buffer_index_find(&map, 0x1000, 3, 0x100300, 0, &buffer, &generation));
    buffer = 0xDEAD;
    generation = 99;
    CHECK(!nvn_buffer_index_find(&map, 0x1000, 3, 0x100300, 1, &buffer, &generation)); /* past the end */
    CHECK(buffer == 0xDEAD && generation == 99); /* a miss writes no output */
    CHECK(!nvn_buffer_index_find(&map, 0x1000, 4, 0x100280, 0x40, &buffer, &generation)); /* other generation */
    CHECK(!nvn_buffer_index_find(&map, 0x1000, 3, 0x100200, 0x101, &buffer, &generation)); /* too long */
    CHECK(!nvn_buffer_index_remove(&map, 0x1000, 4, 0xB000)); /* other generation */
    CHECK(!nvn_buffer_index_remove(&map, 0x1000, 3, 0xC000)); /* unknown buffer */
    CHECK(nvn_buffer_index_remove(&map, 0x1000, 3, 0xB000));
    CHECK(!nvn_buffer_index_remove(&map, 0x1000, 3, 0xB000));
    CHECK(!nvn_buffer_index_find(&map, 0x1000, 3, 0x100280, 0x40, &buffer, &generation));
    CHECK(!nvn_buffer_index_find_addr(&map, 0x100280, 0x40, &buffer, &generation));
    nvn_buffer_index_free(&map);
    CHECK(!map.bucket && !map.order && !map.order_max_end && map.capacity == 0 && map.used == 0 &&
          map.order_capacity == 0);
}

static void test_buffer_index_ranges(void) {
    NvnBufferIndexMap map = {0};
    uint64_t buffer = 0;
    uint32_t generation = 0;
    CHECK(nvn_buffer_index_pool_set(&map, 0x1000, 1, 0x200000, 0x10000));
    CHECK(nvn_buffer_index_remember(&map, 0x1000, 1, 0xA000, 11, 0x200000, 0x100));
    CHECK(nvn_buffer_index_remember(&map, 0x1000, 1, 0xB000, 12, 0x200100, 0x80));
    CHECK(nvn_buffer_index_find(&map, 0x1000, 1, 0x200040, 0x20, &buffer, &generation));
    CHECK(buffer == 0xA000 && generation == 11);
    CHECK(nvn_buffer_index_find(&map, 0x1000, 1, 0x200120, 0x40, &buffer, &generation));
    CHECK(buffer == 0xB000 && generation == 12);
    /* a query spanning two adjacent buffers belongs to neither */
    buffer = 0xDEAD;
    generation = 99;
    CHECK(!nvn_buffer_index_find(&map, 0x1000, 1, 0x2000F0, 0x20, &buffer, &generation));
    CHECK(buffer == 0xDEAD && generation == 99);
    /* a zero-size query at the shared boundary matches both, as the scan rejects it */
    CHECK(!nvn_buffer_index_find(&map, 0x1000, 1, 0x200100, 0, &buffer, &generation));
    CHECK(!nvn_buffer_index_find_addr(&map, 0x200100, 0, &buffer, &generation));
    /* overlapping buffers give no match while both are live */
    CHECK(nvn_buffer_index_remember(&map, 0x1000, 1, 0xC000, 13, 0x200080, 0x80));
    CHECK(!nvn_buffer_index_find(&map, 0x1000, 1, 0x200090, 0x10, &buffer, &generation));
    CHECK(!nvn_buffer_index_find_addr(&map, 0x200090, 0x10, &buffer, &generation));
    /* remove the overlap and the first buffer matches again */
    CHECK(nvn_buffer_index_remove(&map, 0x1000, 1, 0xC000));
    CHECK(nvn_buffer_index_find(&map, 0x1000, 1, 0x200090, 0x10, &buffer, &generation));
    CHECK(buffer == 0xA000 && generation == 11);
    nvn_buffer_index_free(&map);
}

static void test_buffer_index_pools(void) {
    NvnBufferIndexMap map = {0};
    uint64_t buffer = 0;
    uint32_t generation = 0;
    CHECK(nvn_buffer_index_pool_set(&map, 0x1000, 1, 0x300000, 0x1000));
    CHECK(nvn_buffer_index_pool_set(&map, 0x2000, 2, 0x400000, 0x1000));
    CHECK(nvn_buffer_index_remember(&map, 0x1000, 1, 0xA000, 11, 0x300000, 0x100));
    CHECK(nvn_buffer_index_remember(&map, 0x2000, 2, 0xB000, 12, 0x400000, 0x100));
    CHECK(!nvn_buffer_index_find(&map, 0x2000, 2, 0x300010, 0x10, &buffer, &generation));
    CHECK(!nvn_buffer_index_find(&map, 0x1000, 1, 0x400010, 0x10, &buffer, &generation));
    CHECK(nvn_buffer_index_find_addr(&map, 0x300010, 0x10, &buffer, &generation));
    CHECK(buffer == 0xA000 && generation == 11);
    CHECK(nvn_buffer_index_find_addr(&map, 0x400010, 0x10, &buffer, &generation));
    CHECK(buffer == 0xB000 && generation == 12);
    CHECK(nvn_buffer_index_pool_remove(&map, 0x1000));
    CHECK(!nvn_buffer_index_pool_remove(&map, 0x1000));
    CHECK(!nvn_buffer_index_find(&map, 0x1000, 1, 0x300010, 0x10, &buffer, &generation));
    CHECK(!nvn_buffer_index_find_addr(&map, 0x300010, 0x10, &buffer, &generation));
    CHECK(nvn_buffer_index_find_addr(&map, 0x400010, 0x10, &buffer, &generation));
    CHECK(buffer == 0xB000 && generation == 12);
    nvn_buffer_index_free(&map);

    /* the same GPU range under two pool keys stays isolated; both live matches conflict */
    NvnBufferIndexMap same = {0};
    CHECK(nvn_buffer_index_pool_set(&same, 0x100, 1, 0x500000, 0x1000));
    CHECK(nvn_buffer_index_pool_set(&same, 0x200, 2, 0x500000, 0x1000));
    CHECK(nvn_buffer_index_remember(&same, 0x100, 1, 0xA000, 11, 0x500000, 0x100));
    CHECK(nvn_buffer_index_remember(&same, 0x200, 2, 0xB000, 12, 0x500000, 0x100));
    CHECK(nvn_buffer_index_find(&same, 0x100, 1, 0x500010, 0x10, &buffer, &generation));
    CHECK(buffer == 0xA000 && generation == 11);
    CHECK(nvn_buffer_index_find(&same, 0x200, 2, 0x500010, 0x10, &buffer, &generation));
    CHECK(buffer == 0xB000 && generation == 12);
    CHECK(!nvn_buffer_index_find(&same, 0x100, 2, 0x500010, 0x10, &buffer, &generation));
    CHECK(!nvn_buffer_index_find_addr(&same, 0x500010, 0x10, &buffer, &generation));
    CHECK(nvn_buffer_index_pool_remove(&same, 0x100));
    CHECK(nvn_buffer_index_find_addr(&same, 0x500010, 0x10, &buffer, &generation));
    CHECK(buffer == 0xB000 && generation == 12);
    nvn_buffer_index_free(&same);
}

static void test_buffer_index_generation(void) {
    NvnBufferIndexMap map = {0};
    uint64_t buffer = 0;
    uint32_t generation = 0;
    CHECK(nvn_buffer_index_pool_set(&map, 0x1000, 1, 0x600000, 0x1000));
    CHECK(nvn_buffer_index_remember(&map, 0x1000, 1, 0xA000, 7, 0x600100, 0x100));
    CHECK(nvn_buffer_index_find(&map, 0x1000, 1, 0x600140, 0x20, &buffer, &generation));
    CHECK(buffer == 0xA000 && generation == 7);
    CHECK(nvn_buffer_index_remember(&map, 0x1000, 1, 0xA000, 8, 0x600200, 0x100)); /* replaces the buffer */
    CHECK(nvn_buffer_index_find(&map, 0x1000, 1, 0x600240, 0x20, &buffer, &generation));
    CHECK(buffer == 0xA000 && generation == 8);
    CHECK(!nvn_buffer_index_find(&map, 0x1000, 1, 0x600140, 0x20, &buffer, &generation));
    CHECK(nvn_buffer_index_pool_set(&map, 0x1000, 2, 0x600000, 0x1000)); /* new pool generation drops ranges */
    CHECK(!nvn_buffer_index_find(&map, 0x1000, 1, 0x600240, 0x20, &buffer, &generation));
    CHECK(!nvn_buffer_index_find(&map, 0x1000, 2, 0x600240, 0x20, &buffer, &generation));
    CHECK(!nvn_buffer_index_find_addr(&map, 0x600240, 0x20, &buffer, &generation));
    CHECK(nvn_buffer_index_remember(&map, 0x1000, 2, 0xC000, 9, 0x600300, 0x80));
    CHECK(!nvn_buffer_index_remember(&map, 0x1000, 1, 0xD000, 10, 0x600400, 0x80)); /* stale generation */
    CHECK(nvn_buffer_index_find_addr(&map, 0x600340, 0x20, &buffer, &generation));
    CHECK(buffer == 0xC000 && generation == 9);
    nvn_buffer_index_free(&map);
}

static void test_buffer_index_growth(void) {
    NvnBufferIndexMap map = {0};
    const uint32_t buffers = 5000; /* more entries than the first buffer array capacity */
    CHECK(nvn_buffer_index_pool_set(&map, 0x1000, 1, 0x700000, 0x20000));
    for (uint32_t i = 0; i < buffers; i++)
        CHECK(nvn_buffer_index_remember(&map, 0x1000, 1, 0x800000 + i, i + 1u, 0x700000 + (uint64_t)i * 0x10,
                                        0x10));
    for (uint32_t i = 0; i < buffers; i++) {
        uint64_t buffer = 0;
        uint32_t generation = 0;
        CHECK(nvn_buffer_index_find_addr(&map, 0x700004 + (uint64_t)i * 0x10, 8, &buffer, &generation));
        CHECK(buffer == 0x800000 + i && generation == i + 1u);
    }
    nvn_buffer_index_free(&map);

    NvnBufferIndexMap pools = {0};
    const uint32_t count = 200; /* more pools than the first hash table capacity */
    for (uint32_t i = 0; i < count; i++) {
        const uint64_t pool = 0x1000 + i;
        const uint64_t base = 0x10000000 + (uint64_t)i * 0x10000;
        CHECK(nvn_buffer_index_pool_set(&pools, pool, i + 1u, base, 0x10000));
        CHECK(nvn_buffer_index_remember(&pools, pool, i + 1u, 0x900000 + i, i + 10u, base + 0x100, 0x100));
    }
    CHECK(pools.used == count);
    for (uint32_t i = 0; i < count; i++) {
        uint64_t buffer = 0;
        uint32_t generation = 0;
        const uint64_t base = 0x10000000 + (uint64_t)i * 0x10000;
        CHECK(nvn_buffer_index_find_addr(&pools, base + 0x140, 0x20, &buffer, &generation));
        CHECK(buffer == 0x900000 + i && generation == i + 10u);
        CHECK(nvn_buffer_index_find(&pools, 0x1000 + i, i + 1u, base + 0x140, 0x20, &buffer, &generation));
    }
    nvn_buffer_index_free(&pools);
}

static void test_buffer_index_insertion_failure(void) {
    NvnBufferIndexMap map = {0};
    uint64_t buffer = 0;
    uint32_t generation = 0;
    CHECK(!nvn_buffer_index_pool_set(NULL, 0x1000, 1, 0x100000, 0x1000));
    CHECK(!nvn_buffer_index_pool_set(&map, 0, 1, 0x100000, 0x1000)); /* pool 0 is refused */
    CHECK(map.used == 0u && map.capacity == 0u);
    CHECK(nvn_buffer_index_pool_set(&map, 0x1000, 1, 0x100000, 0x1000));
    CHECK(nvn_buffer_index_remember(&map, 0x1000, 1, 0xA000, 7, 0x100100, 0x100));
    const uint32_t used = map.used;
    /* Every refused insertion returns 0 and keeps the existing index entry intact. */
    CHECK(!nvn_buffer_index_pool_set(&map, 0, 2, 0x200000, 0x1000));
    CHECK(!nvn_buffer_index_remember(&map, 0x2000, 1, 0xB000, 8, 0x200000, 0x100));
    CHECK(!nvn_buffer_index_remember(&map, 0x1000, 1, 0, 8, 0x100200, 0x100));
    CHECK(map.used == used);
    CHECK(!nvn_buffer_index_find_addr(&map, 0x200000, 0x10, &buffer, &generation));
    CHECK(nvn_buffer_index_find_addr(&map, 0x100140, 0x20, &buffer, &generation));
    CHECK(buffer == 0xA000 && generation == 7);
    CHECK(nvn_buffer_index_remember(&map, 0x1000, 1, 0xB000, 8, 0x100200, 0x100));
    CHECK(nvn_buffer_index_find_addr(&map, 0x100240, 0x20, &buffer, &generation));
    CHECK(buffer == 0xB000 && generation == 8);
    nvn_buffer_index_free(&map);
}

static void test_buffer_index_resolve_path(void) {
    NvnResolveCache cache = {0};
    NvnBufferIndexMap map = {0};
    uint64_t buffer = 0;
    uint32_t generation = 0;
    uint32_t epoch = 1;
    CHECK(nvn_buffer_index_pool_set(&map, 0x1000, 1, 0x800000, 0x1000));
    CHECK(nvn_buffer_index_remember(&map, 0x1000, 1, 0xA000, 5, 0x800020, 0x100));
    /* the cache misses, the index answers, and the cache stores the positive result */
    CHECK(!nvn_resolve_cache_lookup(&cache, 0x800040, 0x20, epoch, &buffer, &generation));
    CHECK(nvn_buffer_index_find_addr(&map, 0x800040, 0x20, &buffer, &generation));
    CHECK(buffer == 0xA000 && generation == 5);
    nvn_resolve_cache_store(&cache, 0x800040, 0x20, buffer, generation, epoch);
    buffer = 0;
    generation = 0;
    CHECK(nvn_resolve_cache_lookup(&cache, 0x800040, 0x20, epoch, &buffer, &generation));
    CHECK(buffer == 0xA000 && generation == 5);
    /* an index removal with an epoch bump drops the old cache entry and misses */
    CHECK(nvn_buffer_index_remove(&map, 0x1000, 1, 0xA000));
    epoch++;
    CHECK(!nvn_resolve_cache_lookup(&cache, 0x800040, 0x20, epoch, &buffer, &generation));
    CHECK(!nvn_buffer_index_find_addr(&map, 0x800040, 0x20, &buffer, &generation));
    nvn_buffer_index_free(&map);
}

int main(void) {
    test_map_basic();
    test_map_pool_zero();
    test_map_bucket_growth();
    test_map_key_growth();
    test_cache_basic();
    test_cache_collision();
    test_buffer_index_basic();
    test_buffer_index_ranges();
    test_buffer_index_pools();
    test_buffer_index_generation();
    test_buffer_index_growth();
    test_buffer_index_insertion_failure();
    test_buffer_index_resolve_path();
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("nvn_resolve: ok\n");
    return 0;
}

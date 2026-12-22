/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The pure lookup structures of the NVN command producers (gpu/nvn/nvn_resolve.c): the texture index map and the
   epoch-tagged buffer resolve cache. */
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

int main(void) {
    test_map_basic();
    test_map_pool_zero();
    test_map_bucket_growth();
    test_map_key_growth();
    test_cache_basic();
    test_cache_collision();
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("nvn_resolve: ok\n");
    return 0;
}

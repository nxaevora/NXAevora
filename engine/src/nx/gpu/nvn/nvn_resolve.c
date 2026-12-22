/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#include "nx/gpu/nvn/nvn_resolve.h"
#include <stdlib.h>

#define TEXTURE_INDEX_MIN_CAPACITY 64u
#define TEXTURE_INDEX_BUCKET_MIN_CAPACITY 4u
#define TEXTURE_INDEX_MAX_LOAD_NUM 3u /* grow when used keys pass 3/4 of the capacity */
#define TEXTURE_INDEX_MAX_LOAD_DEN 4u

_Static_assert((NVN_RESOLVE_CACHE_ENTRIES & (NVN_RESOLVE_CACHE_ENTRIES - 1u)) == 0u,
               "the resolve cache entry count is a power of two");

static uint32_t texture_key_hash(uint32_t mode, uint32_t index, uint32_t mask) {
    uint64_t key = ((uint64_t)mode << 32) | index;
    key *= 0x9E3779B97F4A7C15ull;
    key ^= key >> 29;
    return (uint32_t)key & mask;
}

/* The bucket of (mode, index), or NULL. On an absent key, *empty is the first empty slot on the probe path. */
static NvnTextureIndexBucket* bucket_find(const NvnTextureIndexMap* map, uint32_t mode, uint32_t index,
                                          uint32_t* empty) {
    if (!map->capacity) return NULL;
    const uint32_t mask = map->capacity - 1u;
    for (uint32_t n = 0, i = texture_key_hash(mode, index, mask); n < map->capacity; n++, i = (i + 1u) & mask) {
        NvnTextureIndexBucket* b = &map->bucket[i];
        if (!b->entry) {
            if (empty) *empty = i;
            return NULL;
        }
        if (b->mode == mode && b->index == index) return b;
    }
    return NULL;
}

/* Rebuilds the key table with room for more keys. 0 when out of memory. */
static int map_grow(NvnTextureIndexMap* map) {
    uint32_t cap = map->capacity ? map->capacity : TEXTURE_INDEX_MIN_CAPACITY;
    while ((uint64_t)(map->used + 1u) * TEXTURE_INDEX_MAX_LOAD_DEN >
           (uint64_t)cap * TEXTURE_INDEX_MAX_LOAD_NUM) {
        if (cap > UINT32_MAX / 2u) return 0;
        cap *= 2u;
    }
    NvnTextureIndexBucket* fresh = calloc(cap, sizeof *fresh);
    if (!fresh) return 0;
    const uint32_t mask = cap - 1u;
    for (uint32_t i = 0; i < map->capacity; i++) {
        const NvnTextureIndexBucket* b = &map->bucket[i];
        if (!b->entry) continue;
        uint32_t j = texture_key_hash(b->mode, b->index, mask);
        while (fresh[j].entry) j = (j + 1u) & mask;
        fresh[j] = *b;
    }
    free(map->bucket);
    map->bucket = fresh;
    map->capacity = cap;
    return 1;
}

/* Stores one entry in an existing bucket: replaces an equal (pool, pool_generation) or appends. */
static int bucket_remember(NvnTextureIndexBucket* b, uint64_t pool, uint32_t pool_generation, uint64_t texture) {
    for (uint32_t i = 0; i < b->count; i++) {
        if (b->entry[i].pool == pool && b->entry[i].pool_generation == pool_generation) {
            b->entry[i].texture = texture;
            return 1;
        }
    }
    if (b->count == b->capacity) {
        if (b->capacity > UINT32_MAX / 2u) return 0;
        const uint32_t cap = b->capacity * 2u;
        if ((size_t)cap > SIZE_MAX / sizeof *b->entry) return 0;
        NvnTextureIndexEntry* fresh = realloc(b->entry, (size_t)cap * sizeof *fresh);
        if (!fresh) return 0;
        b->entry = fresh;
        b->capacity = cap;
    }
    b->entry[b->count++] = (NvnTextureIndexEntry){.pool = pool, .texture = texture, .pool_generation = pool_generation};
    return 1;
}

int nvn_texture_index_remember(NvnTextureIndexMap* map, uint64_t pool, uint32_t pool_generation, uint32_t mode,
                               uint32_t index, uint64_t texture) {
    if (!map || !pool || !texture) return 0;
    uint32_t empty = 0;
    NvnTextureIndexBucket* b = bucket_find(map, mode, index, &empty);
    if (b) return bucket_remember(b, pool, pool_generation, texture);
    if (!map->capacity ||
        (uint64_t)(map->used + 1u) * TEXTURE_INDEX_MAX_LOAD_DEN >
            (uint64_t)map->capacity * TEXTURE_INDEX_MAX_LOAD_NUM) {
        if (!map_grow(map)) return 0;
        b = bucket_find(map, mode, index, &empty);
        if (b) return bucket_remember(b, pool, pool_generation, texture);
    }
    NvnTextureIndexEntry* entry = malloc(TEXTURE_INDEX_BUCKET_MIN_CAPACITY * sizeof *entry);
    if (!entry) return 0;
    entry[0] = (NvnTextureIndexEntry){.pool = pool, .texture = texture, .pool_generation = pool_generation};
    map->bucket[empty] =
        (NvnTextureIndexBucket){.mode = mode, .index = index, .entry = entry, .count = 1u,
                                .capacity = TEXTURE_INDEX_BUCKET_MIN_CAPACITY};
    map->used++;
    return 1;
}

int nvn_texture_index_find(const NvnTextureIndexMap* map, uint64_t pool, uint32_t pool_generation, uint32_t mode,
                           uint32_t index, NvnTextureIndexLiveFn live, void* live_ctx, uint64_t* texture) {
    if (!map || !texture) return 0;
    if (!pool && !live) return 0;
    const NvnTextureIndexBucket* b = bucket_find(map, mode, index, NULL);
    if (!b) return 0;
    uint64_t found = 0;
    int matches = 0;
    for (uint32_t i = 0; i < b->count; i++) {
        const NvnTextureIndexEntry* e = &b->entry[i];
        if (pool) {
            if (e->pool != pool || e->pool_generation != pool_generation) continue;
        } else if (!live(live_ctx, e->pool, e->pool_generation)) {
            continue;
        }
        if (!matches) {
            found = e->texture;
            matches = 1;
        } else if (found != e->texture) {
            return 0;
        }
    }
    if (!matches) return 0;
    *texture = found;
    return 1;
}

void nvn_texture_index_free(NvnTextureIndexMap* map) {
    if (!map) return;
    for (uint32_t i = 0; i < map->capacity; i++) free(map->bucket[i].entry);
    free(map->bucket);
    map->bucket = NULL;
    map->capacity = map->used = 0;
}

static uint32_t resolve_cache_slot(uint64_t addr, uint64_t size) {
    uint64_t key = addr ^ (size * 0x9E3779B97F4A7C15ull);
    key ^= key >> 32;
    key *= 0xD6E8FEB86659FD93ull;
    key ^= key >> 32;
    return (uint32_t)key & (NVN_RESOLVE_CACHE_ENTRIES - 1u);
}

int nvn_resolve_cache_lookup(const NvnResolveCache* cache, uint64_t addr, uint64_t size, uint32_t epoch,
                             uint64_t* buffer, uint32_t* generation) {
    if (!cache || !buffer || !generation) return 0;
    const NvnResolveCacheEntry* e = &cache->entry[resolve_cache_slot(addr, size)];
    if (!e->valid || e->epoch != epoch || e->addr != addr || e->size != size) return 0;
    *buffer = e->buffer;
    *generation = e->generation;
    return 1;
}

void nvn_resolve_cache_store(NvnResolveCache* cache, uint64_t addr, uint64_t size, uint64_t buffer,
                             uint32_t generation, uint32_t epoch) {
    if (!cache || !buffer) return;
    NvnResolveCacheEntry* e = &cache->entry[resolve_cache_slot(addr, size)];
    *e = (NvnResolveCacheEntry){.addr = addr, .size = size, .buffer = buffer, .generation = generation,
                                .epoch = epoch, .valid = 1};
}

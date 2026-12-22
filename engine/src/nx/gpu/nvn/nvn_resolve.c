/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#include "nx/gpu/nvn/nvn_resolve.h"
#include <stdlib.h>
#include <string.h>

#define TEXTURE_INDEX_MIN_CAPACITY 64u
#define TEXTURE_INDEX_BUCKET_MIN_CAPACITY 4u
#define TEXTURE_INDEX_MAX_LOAD_NUM 3u /* grow when used keys pass 3/4 of the capacity */
#define TEXTURE_INDEX_MAX_LOAD_DEN 4u
#define BUFFER_INDEX_HASH_MIN_CAPACITY 64u
#define BUFFER_INDEX_HASH_MAX_LOAD_NUM 3u /* grow when used pools pass 3/4 of the capacity */
#define BUFFER_INDEX_HASH_MAX_LOAD_DEN 4u
#define BUFFER_INDEX_ORDER_MIN_CAPACITY 16u
#define BUFFER_INDEX_ARRAY_MIN_CAPACITY 8u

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

static uint64_t buffer_range_end(uint64_t base, uint64_t size) {
    return base > UINT64_MAX - size ? UINT64_MAX : base + size;
}

static uint32_t buffer_pool_hash(uint64_t pool, uint32_t mask) {
    uint64_t key = pool * 0x9E3779B97F4A7C15ull;
    key ^= key >> 32;
    key *= 0xD6E8FEB86659FD93ull;
    key ^= key >> 32;
    return (uint32_t)key & mask;
}

static NvnBufferIndexPool* buffer_pool_find(const NvnBufferIndexMap* map, uint64_t pool) {
    if (!map || !map->capacity) return NULL;
    const uint32_t mask = map->capacity - 1u;
    for (NvnBufferIndexPool* p = map->bucket[buffer_pool_hash(pool, mask)]; p; p = p->next)
        if (p->pool == pool) return p;
    return NULL;
}

/* Rebuilds the pool hash table with room for one more pool. 0 when out of memory. */
static int buffer_hash_ensure(NvnBufferIndexMap* map) {
    if (map->capacity && (uint64_t)(map->used + 1u) * BUFFER_INDEX_HASH_MAX_LOAD_DEN <=
                             (uint64_t)map->capacity * BUFFER_INDEX_HASH_MAX_LOAD_NUM)
        return 1;
    uint32_t cap = map->capacity ? map->capacity : BUFFER_INDEX_HASH_MIN_CAPACITY;
    while ((uint64_t)(map->used + 1u) * BUFFER_INDEX_HASH_MAX_LOAD_DEN >
           (uint64_t)cap * BUFFER_INDEX_HASH_MAX_LOAD_NUM) {
        if (cap > UINT32_MAX / 2u) return 0;
        cap *= 2u;
    }
    NvnBufferIndexPool** fresh = calloc(cap, sizeof *fresh);
    if (!fresh) return 0;
    if (map->capacity) {
        for (uint32_t i = 0; i < map->capacity; i++) {
            NvnBufferIndexPool* p = map->bucket[i];
            while (p) {
                NvnBufferIndexPool* next = p->next;
                const uint32_t j = buffer_pool_hash(p->pool, cap - 1u);
                p->next = fresh[j];
                fresh[j] = p;
                p = next;
            }
        }
        free(map->bucket);
    }
    map->bucket = fresh;
    map->capacity = cap;
    return 1;
}

/* Grows the sorted pool order array for one more pool. 0 when out of memory. */
static int buffer_order_ensure(NvnBufferIndexMap* map) {
    if (map->order_capacity > map->used) return 1;
    uint32_t cap = map->order_capacity ? map->order_capacity : BUFFER_INDEX_ORDER_MIN_CAPACITY;
    while (cap <= map->used) {
        if (cap > UINT32_MAX / 2u) return 0;
        cap *= 2u;
    }
    NvnBufferIndexPool** fresh_order = malloc((size_t)cap * sizeof *fresh_order);
    uint64_t* fresh_max = malloc((size_t)cap * sizeof *fresh_max);
    if (!fresh_order || !fresh_max) {
        free(fresh_order);
        free(fresh_max);
        return 0;
    }
    if (map->used) {
        memcpy(fresh_order, map->order, (size_t)map->used * sizeof *fresh_order);
        memcpy(fresh_max, map->order_max_end, (size_t)map->used * sizeof *fresh_max);
    }
    free(map->order);
    free(map->order_max_end);
    map->order = fresh_order;
    map->order_max_end = fresh_max;
    map->order_capacity = cap;
    return 1;
}

static void buffer_order_recompute(NvnBufferIndexMap* map, uint32_t from) {
    for (uint32_t i = from; i < map->used; i++) {
        const uint64_t end = map->order[i]->gpu_end;
        map->order_max_end[i] = i && map->order_max_end[i - 1u] > end ? map->order_max_end[i - 1u] : end;
    }
}

/* Inserts pool into the sorted order array and updates its prefix max ends. */
static void buffer_order_insert(NvnBufferIndexMap* map, NvnBufferIndexPool* pool) {
    uint32_t lo = 0, hi = map->used;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        const NvnBufferIndexPool* p = map->order[mid];
        if (p->gpu_base < pool->gpu_base || (p->gpu_base == pool->gpu_base && p->pool < pool->pool)) lo = mid + 1u;
        else hi = mid;
    }
    memmove(&map->order[lo + 1u], &map->order[lo], (size_t)(map->used - lo) * sizeof *map->order);
    map->order[lo] = pool;
    map->used++;
    buffer_order_recompute(map, lo);
}

/* Re-sorts a pool whose GPU base changed and updates its prefix max ends. */
static void buffer_order_move(NvnBufferIndexMap* map, NvnBufferIndexPool* pool) {
    uint32_t pos = 0;
    while (pos < map->used && map->order[pos] != pool) pos++;
    if (pos == map->used) return;
    memmove(&map->order[pos], &map->order[pos + 1u], (size_t)(map->used - pos - 1u) * sizeof *map->order);
    const uint32_t count = map->used - 1u;
    uint32_t lo = 0, hi = count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        const NvnBufferIndexPool* p = map->order[mid];
        if (p->gpu_base < pool->gpu_base || (p->gpu_base == pool->gpu_base && p->pool < pool->pool)) lo = mid + 1u;
        else hi = mid;
    }
    memmove(&map->order[lo + 1u], &map->order[lo], (size_t)(count - lo) * sizeof *map->order);
    map->order[lo] = pool;
    buffer_order_recompute(map, 0);
}

static void buffer_pool_recompute_max(NvnBufferIndexPool* p, uint32_t from) {
    for (uint32_t i = from; i < p->count; i++) {
        const uint64_t end = buffer_range_end(p->entry[i].base, p->entry[i].size);
        p->entry[i].max_end = i && p->entry[i - 1u].max_end > end ? p->entry[i - 1u].max_end : end;
    }
}

int nvn_buffer_index_pool_set(NvnBufferIndexMap* map, uint64_t pool, uint32_t pool_generation, uint64_t gpu_base,
                              uint64_t gpu_size) {
    if (!map || !pool) return 0;
    const uint64_t gpu_end = buffer_range_end(gpu_base, gpu_size);
    NvnBufferIndexPool* p = buffer_pool_find(map, pool);
    if (p) {
        const int moved = p->gpu_base != gpu_base;
        if (p->pool_generation != pool_generation || p->gpu_base != gpu_base || p->gpu_end != gpu_end) p->count = 0;
        p->pool_generation = pool_generation;
        p->gpu_base = gpu_base;
        p->gpu_end = gpu_end;
        if (moved) buffer_order_move(map, p);
        else buffer_order_recompute(map, 0);
        return 1;
    }
    p = calloc(1, sizeof *p);
    if (!p) return 0;
    if (!buffer_hash_ensure(map) || !buffer_order_ensure(map)) {
        free(p);
        return 0;
    }
    p->pool = pool;
    p->pool_generation = pool_generation;
    p->gpu_base = gpu_base;
    p->gpu_end = gpu_end;
    const uint32_t slot = buffer_pool_hash(pool, map->capacity - 1u);
    p->next = map->bucket[slot];
    map->bucket[slot] = p;
    buffer_order_insert(map, p);
    return 1;
}

int nvn_buffer_index_remember(NvnBufferIndexMap* map, uint64_t pool, uint32_t pool_generation, uint64_t buffer,
                              uint32_t generation, uint64_t base, uint64_t size) {
    if (!map || !pool || !buffer) return 0;
    NvnBufferIndexPool* p = buffer_pool_find(map, pool);
    if (!p || p->pool_generation != pool_generation) return 0;
    uint32_t existing = p->count;
    for (uint32_t i = 0; i < p->count; i++)
        if (p->entry[i].buffer == buffer) {
            existing = i;
            break;
        }
    if (existing == p->count && p->count == p->capacity) {
        if (p->capacity > UINT32_MAX / 2u) return 0;
        const uint32_t cap = p->capacity ? p->capacity * 2u : BUFFER_INDEX_ARRAY_MIN_CAPACITY;
        if ((size_t)cap > SIZE_MAX / sizeof *p->entry) return 0;
        NvnBufferIndexEntry* fresh = realloc(p->entry, (size_t)cap * sizeof *fresh);
        if (!fresh) return 0;
        p->entry = fresh;
        p->capacity = cap;
    }
    uint32_t removed = UINT32_MAX;
    if (existing < p->count) {
        removed = existing;
        memmove(&p->entry[existing], &p->entry[existing + 1u],
                (size_t)(p->count - existing - 1u) * sizeof *p->entry);
        p->count--;
    }
    uint32_t lo = 0, hi = p->count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        const NvnBufferIndexEntry* e = &p->entry[mid];
        if (e->base < base || (e->base == base && e->buffer < buffer)) lo = mid + 1u;
        else hi = mid;
    }
    memmove(&p->entry[lo + 1u], &p->entry[lo], (size_t)(p->count - lo) * sizeof *p->entry);
    p->entry[lo] = (NvnBufferIndexEntry){.base = base, .size = size, .buffer = buffer, .generation = generation};
    p->count++;
    buffer_pool_recompute_max(p, removed < lo ? removed : lo);
    return 1;
}

int nvn_buffer_index_remove(NvnBufferIndexMap* map, uint64_t pool, uint32_t pool_generation, uint64_t buffer) {
    if (!map || !pool || !buffer) return 0;
    NvnBufferIndexPool* p = buffer_pool_find(map, pool);
    if (!p || p->pool_generation != pool_generation) return 0;
    for (uint32_t i = 0; i < p->count; i++) {
        if (p->entry[i].buffer != buffer) continue;
        memmove(&p->entry[i], &p->entry[i + 1u], (size_t)(p->count - i - 1u) * sizeof *p->entry);
        p->count--;
        buffer_pool_recompute_max(p, i);
        return 1;
    }
    return 0;
}

int nvn_buffer_index_pool_remove(NvnBufferIndexMap* map, uint64_t pool) {
    if (!map || !pool || !map->capacity) return 0;
    const uint32_t slot = buffer_pool_hash(pool, map->capacity - 1u);
    NvnBufferIndexPool** link = &map->bucket[slot];
    while (*link) {
        NvnBufferIndexPool* p = *link;
        if (p->pool != pool) {
            link = &p->next;
            continue;
        }
        *link = p->next;
        uint32_t pos = 0;
        while (pos < map->used && map->order[pos] != p) pos++;
        if (pos < map->used)
            memmove(&map->order[pos], &map->order[pos + 1u], (size_t)(map->used - pos - 1u) * sizeof *map->order);
        map->used--;
        if (pos < map->used) buffer_order_recompute(map, pos);
        free(p->entry);
        free(p);
        return 1;
    }
    return 0;
}

/* Adds the matches of one pool to the running answer; sets *conflict on a second different match. */
static void buffer_pool_lookup(const NvnBufferIndexPool* p, uint64_t addr, uint64_t size, int* matched,
                               int* conflict, uint64_t* buffer, uint32_t* generation) {
    uint32_t lo = 0, hi = p->count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        if (p->entry[mid].base <= addr) lo = mid + 1u;
        else hi = mid;
    }
    for (uint32_t i = lo; i-- > 0;) {
        const NvnBufferIndexEntry* e = &p->entry[i];
        if (e->max_end < addr) break;
        const uint64_t at = addr - e->base;
        if (at > e->size || size > e->size - at) continue;
        if (*matched && (*buffer != e->buffer || *generation != e->generation)) {
            *conflict = 1;
            return;
        }
        *buffer = e->buffer;
        *generation = e->generation;
        *matched = 1;
    }
}

int nvn_buffer_index_find(const NvnBufferIndexMap* map, uint64_t pool, uint32_t pool_generation, uint64_t addr,
                          uint64_t size, uint64_t* buffer, uint32_t* generation) {
    if (!map || !pool || !buffer || !generation) return 0;
    const NvnBufferIndexPool* p = buffer_pool_find(map, pool);
    if (!p || p->pool_generation != pool_generation) return 0;
    int matched = 0, conflict = 0;
    uint64_t found = 0;
    uint32_t found_generation = 0;
    buffer_pool_lookup(p, addr, size, &matched, &conflict, &found, &found_generation);
    if (!matched || conflict) return 0;
    *buffer = found;
    *generation = found_generation;
    return 1;
}

int nvn_buffer_index_find_addr(const NvnBufferIndexMap* map, uint64_t addr, uint64_t size, uint64_t* buffer,
                               uint32_t* generation) {
    if (!map || !buffer || !generation || !map->used) return 0;
    uint32_t lo = 0, hi = map->used;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        if (map->order[mid]->gpu_base <= addr) lo = mid + 1u;
        else hi = mid;
    }
    int matched = 0, conflict = 0;
    uint64_t found = 0;
    uint32_t found_generation = 0;
    for (uint32_t i = lo; i-- > 0;) {
        if (map->order_max_end[i] < addr) break;
        const NvnBufferIndexPool* p = map->order[i];
        if (p->gpu_end < addr) continue;
        buffer_pool_lookup(p, addr, size, &matched, &conflict, &found, &found_generation);
        if (conflict) return 0;
    }
    if (!matched) return 0;
    *buffer = found;
    *generation = found_generation;
    return 1;
}

void nvn_buffer_index_free(NvnBufferIndexMap* map) {
    if (!map) return;
    for (uint32_t i = 0; i < map->capacity; i++) {
        NvnBufferIndexPool* p = map->bucket[i];
        while (p) {
            NvnBufferIndexPool* next = p->next;
            free(p->entry);
            free(p);
            p = next;
        }
    }
    free(map->bucket);
    free(map->order);
    free(map->order_max_end);
    map->bucket = NULL;
    map->order = NULL;
    map->order_max_end = NULL;
    map->capacity = map->used = map->order_capacity = 0;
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

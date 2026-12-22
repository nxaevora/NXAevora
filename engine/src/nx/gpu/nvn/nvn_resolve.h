/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The pure lookup structures of the NVN command producers: the map of the texture registrations and the thread-local
   cache of buffer resolves. The module has no runtime dependency, so the host tests link it alone. */
#ifndef SNX_GPU_NVN_RESOLVE_H
#define SNX_GPU_NVN_RESOLVE_H
#include <stdint.h>

#define NVN_RESOLVE_CACHE_ENTRIES 256u /* a power of two: the direct-mapped cache has this many slots */

/* One entry of a texture index bucket: the pool record generation and the texture object address. */
typedef struct {
    uint64_t pool;
    uint64_t texture;
    uint32_t pool_generation;
} NvnTextureIndexEntry;

/* The entries of one (mode, index) key. Remember adds or replaces the entry of one (pool, pool_generation). */
typedef struct {
    uint32_t mode;
    uint32_t index;
    NvnTextureIndexEntry* entry;
    uint32_t count;
    uint32_t capacity;
} NvnTextureIndexBucket;

typedef struct {
    NvnTextureIndexBucket* bucket;
    uint32_t capacity; /* a power of two, or 0 before the first key */
    uint32_t used;     /* buckets with a key */
} NvnTextureIndexMap;

/* 1 when the pool record with this generation is live. ctx is the caller's state. */
typedef int (*NvnTextureIndexLiveFn)(void* ctx, uint64_t pool, uint32_t pool_generation);

/* Caller serializes the calls. Stores or replaces the entry of one pool, mode and index. 0 when out of memory or when
   pool or texture is 0. */
int nvn_texture_index_remember(NvnTextureIndexMap* map, uint64_t pool, uint32_t pool_generation, uint32_t mode,
                               uint32_t index, uint64_t texture);
/* The texture object registered for index in one pool, or the only live registration when pool is 0. 1 with *texture.
   pool 0 uses live and live_ctx; a NULL live predicate refuses the lookup. */
int nvn_texture_index_find(const NvnTextureIndexMap* map, uint64_t pool, uint32_t pool_generation, uint32_t mode,
                           uint32_t index, NvnTextureIndexLiveFn live, void* live_ctx, uint64_t* texture);
/* Frees every bucket and leaves the map empty. */
void nvn_texture_index_free(NvnTextureIndexMap* map);

typedef struct {
    uint64_t addr;
    uint64_t size;
    uint64_t buffer;
    uint32_t generation;
    uint32_t epoch;
    uint8_t valid;
} NvnResolveCacheEntry;

typedef struct {
    NvnResolveCacheEntry entry[NVN_RESOLVE_CACHE_ENTRIES];
} NvnResolveCache;

/* 1 with *buffer and *generation when the cache holds a valid entry for (addr, size) at epoch. */
int nvn_resolve_cache_lookup(const NvnResolveCache* cache, uint64_t addr, uint64_t size, uint32_t epoch,
                             uint64_t* buffer, uint32_t* generation);
/* Keeps one positive resolve result for (addr, size) at epoch; an older key in the slot is replaced. */
void nvn_resolve_cache_store(NvnResolveCache* cache, uint64_t addr, uint64_t size, uint64_t buffer,
                             uint32_t generation, uint32_t epoch);

#endif

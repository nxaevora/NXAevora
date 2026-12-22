/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The pure lookup structures of the NVN command producers: the map of texture registrations, the memory-pool buffer
   range index and the thread-local cache of buffer resolves. The module has no runtime dependency, so the host tests
   link it alone. */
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

/* One range of a buffer in a memory pool: the GPU range, the buffer record generation and the prefix max end. */
typedef struct {
    uint64_t base;
    uint64_t size;
    uint64_t buffer;
    uint64_t max_end; /* the largest saturated end of this entry and the entries before it */
    uint32_t generation;
} NvnBufferIndexEntry;

/* One memory pool of the buffer index: the pool hash key, its GPU range and its buffer ranges sorted by base. */
typedef struct NvnBufferIndexPool {
    uint64_t pool;
    uint64_t gpu_base;
    uint64_t gpu_end; /* the saturated end of the pool GPU range */
    NvnBufferIndexEntry* entry;
    uint32_t pool_generation;
    uint32_t count;
    uint32_t capacity;
    struct NvnBufferIndexPool* next;
} NvnBufferIndexPool;

/* The buffer index: a hash map keyed by memory pool address, and its pools sorted by GPU base for address lookup. */
typedef struct {
    NvnBufferIndexPool** bucket;
    NvnBufferIndexPool** order;
    uint64_t* order_max_end;
    uint32_t capacity; /* hash buckets, a power of two, or 0 before the first pool */
    uint32_t used;     /* memory pools in the map */
    uint32_t order_capacity;
} NvnBufferIndexMap;

/* Caller serializes the calls. Stores or replaces the GPU range of one memory pool. 0 on out of memory or pool 0. */
int nvn_buffer_index_pool_set(NvnBufferIndexMap* map, uint64_t pool, uint32_t pool_generation, uint64_t gpu_base,
                              uint64_t gpu_size);
/* Stores or replaces one buffer range of a pool with this generation. 0 on out of memory, or when map, pool, buffer
   or the pool generation in the map is not valid. */
int nvn_buffer_index_remember(NvnBufferIndexMap* map, uint64_t pool, uint32_t pool_generation, uint64_t buffer,
                              uint32_t generation, uint64_t base, uint64_t size);
/* Removes one buffer of a pool with this generation. 1 when an entry was removed. */
int nvn_buffer_index_remove(NvnBufferIndexMap* map, uint64_t pool, uint32_t pool_generation, uint64_t buffer);
/* Removes one memory pool and its buffer ranges. 1 when the pool was in the map. */
int nvn_buffer_index_pool_remove(NvnBufferIndexMap* map, uint64_t pool);
/* The unique buffer of one pool whose range contains addr..addr+size. 1 with *buffer and *generation. An overlapping
   or missing match gives 0. */
int nvn_buffer_index_find(const NvnBufferIndexMap* map, uint64_t pool, uint32_t pool_generation, uint64_t addr,
                          uint64_t size, uint64_t* buffer, uint32_t* generation);
/* The unique buffer in any pool whose range contains addr..addr+size. 1 with *buffer and *generation. An overlapping
   or missing match gives 0. */
int nvn_buffer_index_find_addr(const NvnBufferIndexMap* map, uint64_t addr, uint64_t size, uint64_t* buffer,
                               uint32_t* generation);
/* Frees every pool and range and leaves the map empty. */
void nvn_buffer_index_free(NvnBufferIndexMap* map);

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

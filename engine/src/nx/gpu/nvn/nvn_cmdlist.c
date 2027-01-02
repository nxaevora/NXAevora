/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#include "nx/w23.h"
#include "nx/w26_bridge.h"
#include "nx/w25.h"
WDiag* w_store;
_Thread_local P2Local p2_local;
#include "nx/gpu/nvn/nvn_cmdlist.h"
#include <stdlib.h>
#include <string.h>

#define OPLIST_MIN_CAPACITY 256u
#define STORE_MIN_CAPACITY  64u
#define HANDLE_INDEX_LIMIT  0x40000000u /* index + 1 fits in the 31 bits above bit 0 */

static uint32_t padded(uint32_t bytes) { return (bytes + NVN_OP_ALIGN - 1) & ~(NVN_OP_ALIGN - 1); }

int g_nvn_defer_free, g_nvn_op_inline;
int g_nvn_oplist_marks, g_perf_nvn_unref, g_nvn_asagiri_native;
int g_nvn_w27_sync_flag, g_nvn_w27_multi_pin, g_nvn_w27_objs_cache;
int g_nvn_w27_dispatch_fast, g_nvn_w27_defer_unref;
int g_nvn_w28_objs_striped, g_nvn_w28_call_batch;
int g_nvn_w29_call_one_fast, g_nvn_w29_buf_tls_compact;
/* the op stored at pos is marked. One that cannot be (no memory, or past 32 bits) loses the list's marks, never
   the op */
static void mark(NvnOpList* list, size_t pos) {
    if (list->marks_lost) return;
    if (pos > UINT32_MAX) {
        list->marks_lost = 1;
        return;
    }
    if (list->nmarks == list->marks_cap) {
        const uint32_t cap = list->marks_cap ? list->marks_cap * 2 : 16;
        uint32_t* fresh = cap > list->marks_cap ? realloc(list->marks, (size_t)cap * sizeof *fresh) : NULL;
        if (!fresh) {
            list->marks_lost = 1;
            return;
        }
        list->marks = fresh;
        list->marks_cap = cap;
    }
    list->marks[list->nmarks++] = (uint32_t)pos;
}
int nvn_opcode_has_native_side(NvnOpCode code) {
    switch (code) {
    case NVN_OP_BIND_STATE:
    case NVN_OP_BIND_PROGRAM:
    case NVN_OP_BIND_VERTEX_ATTRIB:
    case NVN_OP_SET_RASTER:
    case NVN_OP_REPORT_COUNTER:
    case NVN_OP_RESET_COUNTER:
    case NVN_OP_BIND_TEXTURE:
    case NVN_OP_BIND_BUFFER:
        return 1;
    default:
        return 0;
    }
}

int nvn_oplist_side_append(NvnOpList* list, NvnOpCode code, uint32_t op_ordinal, const void* block,
                           uint32_t block_bytes) {
    if (!list || !g_nvn_asagiri_native || !nvn_opcode_has_native_side(code)) return 0;
    if (op_ordinal >= list->ops) return 0;
    list->side_state = NVN_SIDE_UNCHECKED;
    list->asagiri_flat_state = NVN_FLAT_NONE;
    return nvn_side_append_valid(&list->side, op_ordinal, block, block_bytes);
}

static int oplist_reserve(NvnOpList* list, size_t need) {
    if (need <= list->cap) return 1;
    size_t cap = list->cap ? list->cap : OPLIST_MIN_CAPACITY;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) { cap = need; break; }
        cap *= 2;
    }
    uint8_t* fresh = realloc(list->data, cap);
    if (!fresh) return 0;
    list->data = fresh;
    list->cap = cap;
    return 1;
}

static inline void oplist_metadata(NvnOpList* list, NvnOpCode code, const void* payload, uint32_t bytes) {
    if (code == NVN_OP_FENCE_SYNC || code == NVN_OP_WAIT_SYNC || code == NVN_OP_CALL) {
        if (g_nvn_oplist_marks)
            mark(list, list->used); /* the offset of the op entry: its header beginning */
        else
            list->marks_lost = 1;
    }
    if (code == NVN_OP_FENCE_SYNC || code == NVN_OP_WAIT_SYNC) list->has_sync = 1;
    if (code == NVN_OP_CALL) list->has_call = 1;
    if (g_nvn_asagiri_native) {
        list->asagiri_flat_state = NVN_FLAT_NONE;
        if (code == NVN_OP_SET_TEXTURE_POOL && bytes == sizeof(NvnOpPool)) {
            list->has_texture_pool = 1;
            memcpy(&list->last_texture_pool, payload, sizeof list->last_texture_pool);
        }
    }
}

static inline void oplist_write(NvnOpList* list, NvnOpCode code, const void* payload, uint32_t bytes) {
    const uint32_t body = padded(bytes);
    const NvnOpHeader header = {(uint32_t)code, body};
    uint8_t* dst = list->data + list->used;
    memcpy(dst, &header, sizeof header);
    if (bytes) memcpy(dst + sizeof header, payload, bytes);
    if (body > bytes) memset(dst + sizeof header + bytes, 0, body - bytes);
    oplist_metadata(list, code, payload, bytes);
    list->used += sizeof header + body;
    list->ops++;
}

static int oplist_append_impl(NvnOpList* list, NvnOpCode code, const void* payload, uint32_t bytes) {
    if (!list || code <= NVN_OP_NONE || code >= NVN_OP_COUNT) return 0;
    if (bytes > NVN_OP_MAX_PAYLOAD || (bytes && !payload)) return 0;
    const size_t extent = sizeof(NvnOpHeader) + padded(bytes);
    if (extent > SIZE_MAX - list->used) return 0;
    const size_t need = list->used + extent;
    /* Keep the exact payload sizes visible to the compiler. A copied BIND_STATE already
       includes its padding and must take the generic path, preserving those bytes. */
    if (g_nvn_op_inline && need <= list->cap) {
        if (code == NVN_OP_CALL && bytes == sizeof(NvnOpCall)) {
            oplist_write(list, NVN_OP_CALL, payload, sizeof(NvnOpCall));
            return 1;
        }
        if (code == NVN_OP_BIND_STATE && bytes == sizeof(NvnOpBindState)) {
            oplist_write(list, NVN_OP_BIND_STATE, payload, sizeof(NvnOpBindState));
            return 1;
        }
    }
    if (!oplist_reserve(list, need)) return 0;
    oplist_write(list, code, payload, bytes);
    return 1;
}

int nvn_oplist_append(NvnOpList* list, NvnOpCode code, const void* payload, uint32_t bytes) {
    if (!p2_current()) return oplist_append_impl(list, code, payload, bytes);
    unsigned prev = p2_enter(P2_APPEND);
    int ok = oplist_append_impl(list, code, payload, bytes);
    p2_phase(prev);
    if (!ok) p2_current()->failed++;
    else if (UINT32_MAX - p2_current()->bytes < bytes) p2_current()->bad++;
    else p2_current()->bytes += bytes;
    return ok;
}

int nvn_oplist_append_calls_batch(NvnOpList* list, const uint64_t* handles, uint32_t count) {
    if (!list || !handles || !count) return 0;
    const uint32_t body = padded(sizeof(NvnOpCall));
    const size_t entry = sizeof(NvnOpHeader) + body;
    if ((size_t)count > (SIZE_MAX - list->used) / entry) return 0;
    const size_t need = list->used + (size_t)count * entry;
    if (!oplist_reserve(list, need)) return 0;
    /* Keep per-CALL byte counts and sampled append phases when profiling. */
    if (p2_current()) {
        for (uint32_t i = 0; i < count; i++) {
            const NvnOpCall op = {handles[i]};
            if (!nvn_oplist_append(list, NVN_OP_CALL, &op, sizeof op)) return 0;
        }
        return 1;
    }
    if (g_nvn_oplist_marks) {
        if (!list->marks_lost) {
            const size_t last_pos = list->used + (size_t)(count - 1u) * entry;
            if (last_pos > UINT32_MAX || count > UINT32_MAX - list->nmarks) {
                list->marks_lost = 1;
            } else {
                const uint32_t need_marks = list->nmarks + count;
                if (need_marks > list->marks_cap) {
                    uint32_t cap = list->marks_cap ? list->marks_cap : 16u;
                    while (cap < need_marks) {
                        if (cap > UINT32_MAX / 2u) { cap = need_marks; break; }
                        cap *= 2u;
                    }
                    uint32_t* fresh = realloc(list->marks, (size_t)cap * sizeof *fresh);
                    if (!fresh) {
                        list->marks_lost = 1;
                    } else {
                        list->marks = fresh;
                        list->marks_cap = cap;
                    }
                }
            }
        }
    } else {
        list->marks_lost = 1;
    }
    const NvnOpHeader header = {(uint32_t)NVN_OP_CALL, body};
    const int write_marks = g_nvn_oplist_marks && !list->marks_lost;
    size_t pos = list->used;
    uint8_t* dst = list->data + pos;
    uint32_t* m = write_marks ? list->marks + list->nmarks : NULL;
    for (uint32_t i = 0; i < count; i++) {
        const NvnOpCall op = {handles[i]};
        memcpy(dst, &header, sizeof header);
        memcpy(dst + sizeof header, &op, sizeof op);
        if (body > sizeof op) memset(dst + sizeof header + sizeof op, 0, body - sizeof op);
        if (m) m[i] = (uint32_t)pos;
        dst += entry;
        pos += entry;
    }
    if (write_marks) list->nmarks += count;
    list->used = pos;
    list->ops += count;
    list->has_call = 1;
    if (g_nvn_asagiri_native) list->asagiri_flat_state = NVN_FLAT_NONE;
    return 1;
}

int nvn_oplist_next(const NvnOpList* list, size_t* pos, NvnOpHeader* header, const void** payload) {
    if (!list || !pos || !header || !payload) return 0;
    const size_t at = *pos;
    if (at > list->used || list->used - at < sizeof *header) return 0;
    memcpy(header, list->data + at, sizeof *header);
    if (header->bytes > list->used - at - sizeof *header) return 0;
    *payload = list->data + at + sizeof *header;
    *pos = at + sizeof *header + header->bytes;
    return 1;
}

static void oplist_report_pool_call(const NvnOpHeader* header, const void* payload, NvnOpPoolWalkFn pool_fn,
                                    NvnOpCallWalkFn call_fn, void* ctx) {
    if (header->code == NVN_OP_SET_TEXTURE_POOL && header->bytes == sizeof(NvnOpPool) && pool_fn) {
        NvnOpPool op;
        memcpy(&op, payload, sizeof op);
        pool_fn(ctx, &op);
    } else if (header->code == NVN_OP_CALL && header->bytes == sizeof(NvnOpCall) && call_fn) {
        NvnOpCall op;
        memcpy(&op, payload, sizeof op);
        call_fn(ctx, op.handle);
    }
}

int nvn_oplist_walk_pool_calls(const NvnOpList* list, uint32_t from, NvnOpPoolWalkFn pool_fn, NvnOpCallWalkFn call_fn,
                               void* ctx) {
    if (!list || from > list->ops) return 0;
    if (from == list->ops || (!pool_fn && !call_fn)) return 1;
    size_t pos = 0;
    NvnOpHeader header;
    const void* payload;
    uint32_t index = 0;
    while (index < list->ops && nvn_oplist_next(list, &pos, &header, &payload)) {
        if (index >= from) oplist_report_pool_call(&header, payload, pool_fn, call_fn, ctx);
        index++;
    }
    return 1;
}

int nvn_oplist_walk_pool_calls_bytes(const NvnOpList* list, size_t from_byte, NvnOpPoolWalkFn pool_fn,
                                     NvnOpCallWalkFn call_fn, void* ctx) {
    if (!list || from_byte > list->used) return 0;
    if (from_byte == list->used) return 1;
    size_t pos = from_byte;
    NvnOpHeader header;
    const void* payload;
    while (nvn_oplist_next(list, &pos, &header, &payload))
        oplist_report_pool_call(&header, payload, pool_fn, call_fn, ctx);
    return pos == list->used;
}

static uint32_t pool_track_hash(const NvnOpList* list, uint32_t depth, uint32_t mask) {
    const uint64_t v = (uint64_t)(uintptr_t)list;
    const uint64_t mixed = (v >> 4) ^ (v >> 12) ^ (uint64_t)depth * 0x9E3779B1u;
    return (uint32_t)(mixed ^ (mixed >> 6)) & mask;
}

/* Grows the open-addressing cache to double capacity. 0 when out of memory. */
static int pool_track_cache_grow(NvnPoolTracker* track) {
    const uint32_t old_cap = track->capacity;
    uint32_t cap = old_cap ? old_cap * 2u : NVN_POOL_TRACK_CACHE_MIN_CAPACITY;
    if (cap < old_cap) return 0;
    NvnPoolTrackEntry* fresh = calloc(cap, sizeof *fresh);
    if (!fresh) return 0;
    if (old_cap) {
        for (uint32_t i = 0; i < old_cap; i++) {
            const NvnPoolTrackEntry* e = &track->cache[i];
            if (!e->valid) continue;
            uint32_t slot = pool_track_hash(e->list, e->depth, cap - 1u);
            while (fresh[slot].valid) slot = (slot + 1u) & (cap - 1u);
            fresh[slot] = *e;
        }
        free(track->cache);
    }
    track->cache = fresh;
    track->capacity = cap;
    return 1;
}

/* Finds the cache entry for (list, depth), or the slot to insert at. Returns the slot index. */
static uint32_t pool_track_cache_slot(NvnPoolTracker* track, const NvnOpList* list, uint32_t depth) {
    const uint32_t mask = track->capacity - 1u;
    uint32_t slot = pool_track_hash(list, depth, mask);
    while (track->cache[slot].valid) {
        if (track->cache[slot].list == list && track->cache[slot].depth == depth) return slot;
        slot = (slot + 1u) & mask;
    }
    return slot;
}

static void pool_track_pool(void* ctx, const NvnOpPool* op) {
    NvnPoolTracker* track = ctx;
    track->seen = 1;
    track->last = *op;
    track->pool_visits++;
}

static void pool_track_list_cached(NvnPoolTracker* track, const NvnOpList* list);

static void pool_track_call(void* ctx, uint64_t handle) {
    NvnPoolTracker* track = ctx;
    if (track->depth >= NVN_CALL_DEPTH_MAX) return;
    const NvnOpList* target = nvn_list_find(track->store, handle);
    if (!target) return;
    track->depth++;
    pool_track_list_cached(track, target);
    track->depth--;
}

static void pool_track_list_cached(NvnPoolTracker* track, const NvnOpList* list) {
    const uint32_t depth = track->depth;
    /* Check the cache first. Grow only when needed; on growth failure, walk without caching. */
    if (track->capacity) {
        const uint32_t slot = pool_track_cache_slot(track, list, depth);
        const NvnPoolTrackEntry* hit = &track->cache[slot];
        if (hit->valid) {
            if (hit->seen) {
                track->seen = 1;
                track->last = hit->last;
            }
            return;
        }
    }
    const int previous_seen = track->seen;
    const NvnOpPool previous_last = track->last;
    track->seen = 0;
    track->last = (NvnOpPool){0, 0, 0};
    (void)nvn_oplist_walk_pool_calls_bytes(list, 0, pool_track_pool, pool_track_call, track);
    /* Select the insertion slot AFTER the walk: children may have used or grown the cache. */
    if (!track->capacity ||
        (uint64_t)(track->used + 1u) * NVN_POOL_TRACK_CACHE_MAX_LOAD_DEN >
            (uint64_t)track->capacity * NVN_POOL_TRACK_CACHE_MAX_LOAD_NUM) {
        if (!pool_track_cache_grow(track)) {
            /* Cache full and cannot grow: keep the walk result, skip caching. */
            if (!track->seen) {
                track->seen = previous_seen;
                track->last = previous_last;
            }
            return;
        }
    }
    const uint32_t slot = pool_track_cache_slot(track, list, depth);
    if (!track->cache[slot].valid) {
        track->cache[slot] = (NvnPoolTrackEntry){
            .list = list, .last = track->last, .depth = depth, .valid = 1,
            .seen = (uint8_t)(track->seen ? 1u : 0u)};
        track->used++;
    }
    if (!track->seen) {
        track->seen = previous_seen;
        track->last = previous_last;
    }
}

int nvn_oplist_pool_track_init(NvnPoolTracker* track, const NvnListStore* store, uint32_t depth) {
    if (!track || !store) return 0;
    memset(track, 0, sizeof *track);
    track->store = store;
    track->depth = depth;
    return 1;
}

void nvn_oplist_pool_track_free(NvnPoolTracker* track) {
    if (!track) return;
    free(track->cache);
    track->cache = NULL;
    track->capacity = track->used = 0;
}

int nvn_oplist_pool_track_list(NvnPoolTracker* track, const NvnOpList* list, size_t from_byte) {
    if (!track || !track->store || !list) return 0;
    return nvn_oplist_walk_pool_calls_bytes(list, from_byte, pool_track_pool, pool_track_call, track);
}

int nvn_oplist_copy(NvnOpList* dst, const NvnOpList* src, NvnListStore* store, uint64_t* failed) {
    return nvn_oplist_copy_batch(dst, src, store, failed, NULL);
}

int nvn_oplist_copy_batch(NvnOpList* dst, const NvnOpList* src, NvnListStore* store, uint64_t* failed,
                          NvnFreeBatch* batch) {
    if (!dst || !src || !store || !failed) return 0;
    *failed = 0;
    const size_t old_used = dst->used;
    const uint32_t old_marks = dst->nmarks;
    const int lost = dst->marks_lost;
    const uint8_t state = dst->side_state;
    const uint8_t flat_state = dst->asagiri_flat_state;
    const uint8_t had_call = dst->has_call, had_pool = dst->has_texture_pool, had_sync = dst->has_sync;
    const NvnOpPool pool = dst->last_texture_pool;
    const int had_side = dst->side != NULL;
    const uint32_t side_bytes_before = had_side ? dst->side->bytes : 0;
    const uint32_t records = had_side ? dst->side->records : 0;
    const uint32_t last = had_side ? dst->side->last_ordinal : 0;
    const uint32_t base = dst->ops;
    const NvnNativeSide* src_side = g_nvn_asagiri_native ? src->side : NULL;
    const int src_side_ok = src_side && (src->side_state == NVN_SIDE_VALID ||
                                          (src->side_state == NVN_SIDE_UNCHECKED && nvn_side_valid(src_side)));
    /* Fast whole-buffer block copy for CALL/mark-free lists: zero op-by-op decode, zero nvn_list_unref (GB1). */
    if (!src->has_call && !src->nmarks && !src->marks_lost) {
        if (src->used) {
            if (src->used > SIZE_MAX - dst->used) goto fail;
            const size_t need = dst->used + src->used;
            if (need > dst->cap) {
                size_t cap = dst->cap ? dst->cap : OPLIST_MIN_CAPACITY;
                while (cap < need) {
                    if (cap > SIZE_MAX / 2u) { cap = need; break; }
                    cap *= 2u;
                }
                uint8_t* fresh = realloc(dst->data, cap);
                if (!fresh) goto fail;
                dst->data = fresh;
                dst->cap = cap;
            }
            memcpy(dst->data + dst->used, src->data, src->used);
        }
        dst->used = old_used + src->used;
        dst->ops = base + src->ops;
        dst->marks_lost |= src->marks_lost;
        dst->has_sync |= src->has_sync;
        if (g_nvn_asagiri_native) {
            dst->asagiri_flat_state = NVN_FLAT_NONE;
            if (src->has_texture_pool) {
                dst->has_texture_pool = 1;
                dst->last_texture_pool = src->last_texture_pool;
            }
        }
        if (src_side_ok && src_side->records) {
            dst->side_state = NVN_SIDE_UNCHECKED;
            size_t spos = NVN_SIDE_HEADER_BYTES;
            uint32_t sord = 0, sbytes = 0;
            const void* sblk = NULL;
            while (nvn_side_next(src_side, &spos, &sord, &sblk, &sbytes)) {
                if (!nvn_side_append_valid(&dst->side, base + sord, sblk, sbytes)) goto fail;
            }
        }
        return 1;
    }
    size_t side_pos = NVN_SIDE_HEADER_BYTES;
    uint32_t side_ordinal = 0, side_bytes = 0;
    const void* side_block = NULL;
    int have_side = src_side_ok && nvn_side_next(src_side, &side_pos, &side_ordinal, &side_block, &side_bytes);
    size_t pos = 0;
    uint32_t src_k = 0;
    NvnOpHeader header;
    const void* payload;
    while (nvn_oplist_next(src, &pos, &header, &payload)) {
        uint64_t call = 0;
        if (header.code == NVN_OP_CALL) {
            if (header.bytes < sizeof(NvnOpCall)) goto fail;
            memcpy(&call, payload, sizeof call);
            if (!nvn_list_ref(store, call)) {
                *failed = call;
                goto fail;
            }
        }
        if (!nvn_oplist_append(dst, (NvnOpCode)header.code, payload, header.bytes)) {
            if (header.code == NVN_OP_CALL) nvn_list_unref_batch(store, call, batch);
            goto fail;
        }
        if (src_side_ok) {
            while (have_side && side_ordinal < src_k)
                have_side = nvn_side_next(src_side, &side_pos, &side_ordinal, &side_block, &side_bytes);
            if (have_side && side_ordinal == src_k) {
                if (!nvn_oplist_side_append(dst, (NvnOpCode)header.code, base + src_k, side_block, side_bytes))
                    goto fail;
                have_side = nvn_side_next(src_side, &side_pos, &side_ordinal, &side_block, &side_bytes);
            }
        }
        src_k++;
    }
    return 1;

fail:
    if (!g_nvn_asagiri_native) return 0;
    pos = old_used;
    while (nvn_oplist_next(dst, &pos, &header, &payload)) {
        if (header.code != NVN_OP_CALL || header.bytes < sizeof(NvnOpCall)) continue;
        NvnOpCall call;
        memcpy(&call, payload, sizeof call);
        nvn_list_unref_batch(store, call.handle, batch);
    }
    dst->used = old_used;
    dst->ops = base;
    dst->nmarks = old_marks;
    dst->marks_lost = lost;
    dst->side_state = state;
    dst->asagiri_flat_state = flat_state;
    dst->has_call = had_call;
    dst->has_texture_pool = had_pool;
    dst->has_sync = had_sync;
    dst->last_texture_pool = pool;
    if (!had_side) {
        nvn_side_free(dst->side);
        dst->side = NULL;
    } else {
        dst->side->bytes = side_bytes_before;
        dst->side->records = records;
        dst->side->last_ordinal = last;
        NvnNativeSideHeader* hdr = (NvnNativeSideHeader*)dst->side->data;
        hdr->native_bytes = side_bytes_before;
        hdr->record_count = records;
    }
    return 0;
}

static int asagiri_reserve(NvnAsagiriBuffer* out, size_t add) {
    if (add > (size_t)-1 - out->used) return 0;
    const size_t need = out->used + add;
    if (need <= out->cap) return 1;
    size_t cap = out->cap ? out->cap : OPLIST_MIN_CAPACITY;
    while (cap < need) {
        if (cap > (size_t)-1 / 2) { cap = need; break; }
        cap *= 2;
    }
    uint8_t* fresh = realloc(out->data, cap);
    if (!fresh) return 0;
    out->data = fresh;
    out->cap = cap;
    return 1;
}
static void asagiri_tex_bind_note(NvnAsagiriBuffer* out, size_t side_off) {
    out->has_texture_binds = 1;
    if (out->tex_bind_overflow || side_off > UINT32_MAX) {
        out->tex_bind_overflow = 1;
        return;
    }
    if (out->tex_bind_count == out->tex_bind_cap) {
        const size_t cur_cap = out->tex_bind_cap;
        if (cur_cap > UINT32_MAX / 2u || cur_cap > SIZE_MAX / 2u / sizeof *out->tex_bind_offsets) {
            out->tex_bind_overflow = 1;
            return;
        }
        const uint32_t next_cap = out->tex_bind_cap ? out->tex_bind_cap * 2u : 16u;
        uint32_t* fresh = realloc(out->tex_bind_offsets, (size_t)next_cap * sizeof *fresh);
        if (!fresh) {
            out->tex_bind_overflow = 1;
            return;
        }
        out->tex_bind_offsets = fresh;
        out->tex_bind_cap = next_cap;
    }
    out->tex_bind_offsets[out->tex_bind_count++] = (uint32_t)side_off;
}
static int asagiri_append(NvnAsagiriBuffer* out, uint32_t code, const void* raw, uint32_t raw_bytes,
                          const void* native, uint32_t native_bytes) {
    if ((raw_bytes && !raw) || (native_bytes && !native) || raw_bytes > UINT32_MAX - native_bytes) return 0;
    const uint32_t bytes = raw_bytes + native_bytes;
    const NvnAsagiriEntryHeader header = {code, bytes, raw_bytes, native_bytes};
    if (!asagiri_reserve(out, sizeof header + (size_t)bytes)) return 0;
    const size_t start = out->used;
    memcpy(out->data + start, &header, sizeof header);
    if (raw_bytes) memcpy(out->data + start + sizeof header, raw, raw_bytes);
    if (native_bytes) memcpy(out->data + start + sizeof header + raw_bytes, native, native_bytes);
    out->used = start + sizeof header + bytes;
    if (native_bytes && (code == NVN_OP_BIND_TEXTURE || code == NVN_OP_BIND_BUFFER)) out->has_bind_side = 1;
    if (code == NVN_OP_BIND_TEXTURE && native_bytes) {
        if (native_bytes != sizeof(NvnNativeBindTexture)) {
            out->has_texture_binds = 1;
            out->tex_bind_overflow = 1;
        } else {
            NvnNativeBindTexture bind;
            memcpy(&bind, native, sizeof bind);
            if (bind.resolved) asagiri_tex_bind_note(out, start + sizeof header + raw_bytes);
        }
    }
    out->ops++;
    return 1;
}

/* Synthetic Asagiri op payload headers (designer-asagiri-unit6-3, section 4). Both are followed by the NUL-padded
   UTF-8 name, so the raw payload stays 8-byte aligned. */
#define NVN_ASAGIRI_EFFECT_POINT_HEADER_BYTES 8u
#define NVN_ASAGIRI_BIND_TARGET_HEADER_BYTES  16u
typedef struct {
    uint32_t name_bytes, flags;
} NvnAsagiriEffectPointHeader;
typedef struct {
    uint64_t texture_address;
    uint32_t texture_generation, name_bytes;
} NvnAsagiriBindTargetHeader;
_Static_assert(sizeof(NvnAsagiriEffectPointHeader) == NVN_ASAGIRI_EFFECT_POINT_HEADER_BYTES,
               "the effect point payload header is 8 bytes");
_Static_assert(sizeof(NvnAsagiriBindTargetHeader) == NVN_ASAGIRI_BIND_TARGET_HEADER_BYTES,
               "the bind target payload header is 16 bytes");

/* 1 and the padded raw payload bytes for a name, else 0 (empty, or too long for the 32-bit length). */
static int asagiri_name_raw_bytes(uint32_t header_bytes, const char* name, uint32_t* out_raw_bytes) {
    if (!name || !out_raw_bytes) return 0;
    const size_t name_bytes = strlen(name);
    if (name_bytes == 0 || name_bytes > UINT32_MAX - header_bytes - (NVN_OP_ALIGN - 1u)) return 0;
    *out_raw_bytes = padded(header_bytes + (uint32_t)name_bytes);
    return 1;
}
/* Appends code with header then the name padded with NUL bytes, and native_bytes 0. 0 when out or name is NULL, the
   name is empty or too long, or memory is out (out is unchanged). */
static int asagiri_emit_named(NvnAsagiriBuffer* out, uint32_t code, const void* header, uint32_t header_bytes,
                              const char* name) {
    if (!out || !header) return 0;
    uint32_t raw_bytes = 0;
    if (!asagiri_name_raw_bytes(header_bytes, name, &raw_bytes)) return 0;
    uint8_t stack_payload[128];
    uint8_t* payload = raw_bytes <= sizeof stack_payload ? stack_payload : calloc(1, raw_bytes);
    if (!payload) return 0;
    if (payload == stack_payload) memset(stack_payload, 0, raw_bytes);
    memcpy(payload, header, header_bytes);
    memcpy(payload + header_bytes, name, strlen(name));
    const int ok = asagiri_append(out, code, payload, raw_bytes, NULL, 0u);
    if (payload != stack_payload) free(payload);
    return ok;
}
int nvn_asagiri_emit_effect_point(NvnAsagiriBuffer* out, const char* point_name) {
    if (!out || !point_name) return 0;
    const size_t name_bytes = strlen(point_name);
    if (name_bytes == 0 || name_bytes > UINT32_MAX - NVN_ASAGIRI_EFFECT_POINT_HEADER_BYTES - (NVN_OP_ALIGN - 1u))
        return 0;
    const NvnAsagiriEffectPointHeader header = {(uint32_t)name_bytes, 0u};
    return asagiri_emit_named(out, NVN_ASAGIRI_OP_EFFECT_POINT, &header, sizeof header, point_name);
}
int nvn_asagiri_emit_bind_target_name(NvnAsagiriBuffer* out, uint64_t texture_address, uint32_t texture_generation,
                                      const char* target_name) {
    if (!out || !target_name) return 0;
    const size_t name_bytes = strlen(target_name);
    if (name_bytes == 0 || name_bytes > UINT32_MAX - NVN_ASAGIRI_BIND_TARGET_HEADER_BYTES - (NVN_OP_ALIGN - 1u))
        return 0;
    const NvnAsagiriBindTargetHeader header = {texture_address, texture_generation, (uint32_t)name_bytes};
    return asagiri_emit_named(out, NVN_ASAGIRI_OP_BIND_TARGET_NAME, &header, sizeof header, target_name);
}

static void asagiri_report(const NvnAsagiriSerializer* ser, const char* what, uint64_t value) {
    if (ser->log) ser->log(ser->ctx, what, value);
}
static int asagiri_seg_push(NvnAsagiriSegSink* sink, const NvnAsagiriBuffer* pinned, uint64_t handle,
                            uint32_t scratch_idx, size_t offset, size_t length) {
    if (!nvn_asagiri_seg_reserve(sink, 1u)) return 0;
    sink->items[sink->count++] = (NvnAsagiriWireSeg){pinned, handle, scratch_idx, offset, length};
    return 1;
}
/* Copy slice [slice_off, slice_off + copy_len) from flat into out. Filters/rebases
   tex_bind_offsets to [slice_off, slice_off + copy_len) and restores native_epoch when !allow_split. */
B26_INLINE int asagiri_copy_flat_slice(B26Job* b, NvnAsagiriBuffer* out, const NvnAsagiriBuffer* flat, size_t slice_off,
                                   size_t copy_len, uint32_t slice_ops, NvnAsagiriSegSink* sink, uint64_t list_handle) {
    if (!copy_len) {
        out->ops += slice_ops;
        return 1;
    }
    const size_t base = out->used;
    if (!asagiri_reserve(out, copy_len)) return 0;
    memcpy(out->data + base, flat->data + slice_off, copy_len);
    out->used = base + copy_len;
    out->ops += slice_ops;
    out->has_bind_side |= flat->has_bind_side;
    if (flat->has_texture_binds) {
        if (sink && !(sink->allow_split && flat->tex_gens_baked) &&
            !nvn_asagiri_sink_pin_flat(sink, flat))
            return 0;
        if (sink && sink->allow_split && flat->tex_gens_baked) {
            if (!nvn_asagiri_sink_note_baked(b, sink, flat, list_handle, 0)) return 0;
        } else if (flat->tex_bind_overflow || !flat->tex_bind_offsets || base > UINT32_MAX) {
            out->has_texture_binds = 1;
            out->tex_bind_overflow = 1;
        } else {
            const size_t slice_end = slice_off + copy_len;
            for (uint32_t k = 0; k < flat->tex_bind_count; k++) {
                const size_t off = flat->tex_bind_offsets[k];
                if (off < slice_off) continue;
                if (off >= slice_end) break;
                const size_t rel = off - slice_off;
                if (flat->tex_gens_baked && flat->tex_bind_epochs &&
                    rel + sizeof(NvnNativeBindTexture) <= copy_len) {
                    memcpy(out->data + base + rel + offsetof(NvnNativeBindTexture, generation),
                           &flat->tex_bind_epochs[k], sizeof(uint32_t));
                }
                if (rel > UINT32_MAX - (uint32_t)base) {
                    out->has_texture_binds = 1;
                    out->tex_bind_overflow = 1;
                    break;
                }
                if (b) ++b->c.tex_fix;
                asagiri_tex_bind_note(out, base + rel);
            }
        }
    }
    return 1;
}

B26_INLINE int asagiri_slice(B26Job* b, NvnAsagiriBuffer* out, const NvnAsagiriBuffer* flat, size_t off,
                             size_t len, uint32_t ops, NvnAsagiriSegSink* sink, uint64_t handle) {
    if (b && len) {
        if (len < 256) { ++b->c.small; b->c.small_bytes += len; }
        else if (len < 4096) { ++b->c.mid; b->c.mid_bytes += len; }
        else { ++b->c.big; b->c.big_bytes += len; }
        b->c.growth += len > out->cap - out->used;
        b->c.side += !!flat->has_bind_side;
        b->c.tex_slices += !!flat->has_texture_binds;
        if (!flat->has_bind_side && !flat->has_texture_binds && len < NVN_ASAGIRI_ZERO_COPY_MIN_BYTES &&
            len <= out->cap - out->used) {
            ++b->c.eligible;
            b->c.eligible_bytes += len;
        }
    }
    return asagiri_copy_flat_slice(b, out, flat, off, len, ops, sink, handle);
}

static int asagiri_list_at_segs(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                const NvnAsagiriSerializer* ser, uint32_t depth, uint32_t* ops_left,
                                NvnAsagiriSegSink* sink, size_t* seg_start, uint64_t list_handle);
static int asagiri_list_diag(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                const NvnAsagiriSerializer* ser, uint32_t depth, uint32_t* ops_left,
                                NvnAsagiriSegSink* sink, size_t* seg_start, uint64_t list_handle, B26Job* b);

B26_INLINE int asagiri_walk(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                const NvnAsagiriSerializer* ser, uint32_t depth, uint32_t* ops_left,
                                NvnAsagiriSegSink* sink, size_t* seg_start, uint64_t list_handle, B26Job* b) {
    if (b && b->max_depth < depth) b->max_depth = depth;
    if (list->asagiri_flat_state == NVN_FLAT_CHUNKS && side == list->side) {
        const NvnAsagiriBuffer* flat = &list->asagiri_flat;
        for (uint32_t c = 0; c < list->asagiri_chunk_count; c++) {
            const NvnAsagiriFlatChunk* ch = &list->asagiri_chunks[c];
            if (!ch->call_handle) {
                if (ch->ops > *ops_left) {
                    const uint32_t take = *ops_left;
                    size_t pos = ch->off;
                    const size_t ch_end = ch->off + ch->len;
                    uint32_t taken = 0;
                    while (taken < take && pos < ch_end) {
                        NvnAsagiriEntryHeader h;
                        if (ch_end - pos < sizeof h) break;
                        memcpy(&h, flat->data + pos, sizeof h);
                        if (h.bytes > ch_end - pos - sizeof h) break;
                        pos += sizeof h + h.bytes;
                        taken++;
                    }
                    const size_t copy_len = pos - ch->off;
                    if (!asagiri_slice(b, out, flat, ch->off, copy_len, taken, sink, list_handle)) return 0;
                    *ops_left = 0;
                    if (ser->stats) ser->stats->budget_exhausted = 1;
                    asagiri_report(ser, "op budget", NVN_ASAGIRI_OPS_BUDGET);
                    return 1;
                }
                if (!ch->len) {
                    out->ops += ch->ops;
                    *ops_left -= ch->ops;
                } else if (sink && sink->allow_split && sink->pin_store && list_handle &&
                           (!flat->has_texture_binds || flat->tex_gens_baked) &&
                           ch->len >= NVN_ASAGIRI_ZERO_COPY_MIN_BYTES) {
                    if (!nvn_asagiri_seg_reserve(sink, 2u)) return 0;
                    if (nvn_list_ref(sink->pin_store, list_handle)) {
                        if (out->used > *seg_start)
                            (void)asagiri_seg_push(sink, NULL, 0, sink->scratch_idx, *seg_start, out->used - *seg_start);
                        (void)asagiri_seg_push(sink, flat, list_handle, UINT32_MAX, ch->off, ch->len);
                        if (flat->tex_gens_baked && !nvn_asagiri_sink_note_baked(b, sink, flat, list_handle, 1)) return 0;
                        *seg_start = out->used;
                        out->ops += ch->ops;
                        *ops_left -= ch->ops;
                    } else {
                        if (b) ++b->c.ref_fail;
                        if (!asagiri_slice(b, out, flat, ch->off, ch->len, ch->ops, sink, list_handle)) return 0;
                        *ops_left -= ch->ops;
                    }
                } else {
                    if (!asagiri_slice(b, out, flat, ch->off, ch->len, ch->ops, sink, list_handle)) return 0;
                    *ops_left -= ch->ops;
                }
                continue;
            }
            if (*ops_left == 0) {
                if (ser->stats) ser->stats->budget_exhausted = 1;
                asagiri_report(ser, "op budget", NVN_ASAGIRI_OPS_BUDGET);
                return 1;
            }
            (*ops_left)--;
            if (!ser->store) return 0;
            if (b) ++b->c.calls;
            const NvnOpList* target = nvn_list_find(ser->store, ch->call_handle);
            if (!target) {
                if (ser->stats) ser->stats->dead_calls++;
                asagiri_report(ser, "call dead", ch->call_handle);
            } else if (depth >= NVN_CALL_DEPTH_MAX) {
                if (ser->stats) ser->stats->depth_skips++;
                asagiri_report(ser, "call depth", ch->call_handle);
            } else if (target->asagiri_flat_state == NVN_FLAT_READY && target->asagiri_flat.ops <= *ops_left) {
                const NvnAsagiriBuffer* tflat = &target->asagiri_flat;
                if (!tflat->used) {
                    out->ops += tflat->ops;
                    *ops_left -= tflat->ops;
                } else if (sink && sink->allow_split && sink->pin_store &&
                           (!tflat->has_texture_binds || tflat->tex_gens_baked) &&
                           tflat->used >= NVN_ASAGIRI_ZERO_COPY_MIN_BYTES) {
                    if (!nvn_asagiri_seg_reserve(sink, 2u)) return 0;
                    if (nvn_list_ref(sink->pin_store, ch->call_handle)) {
                        if (out->used > *seg_start)
                            (void)asagiri_seg_push(sink, NULL, 0, sink->scratch_idx, *seg_start, out->used - *seg_start);
                        (void)asagiri_seg_push(sink, tflat, ch->call_handle, UINT32_MAX, 0, tflat->used);
                        if (tflat->tex_gens_baked && !nvn_asagiri_sink_note_baked(b, sink, tflat, ch->call_handle, 1))
                            return 0;
                        *seg_start = out->used;
                        out->ops += tflat->ops;
                        *ops_left -= tflat->ops;
                    } else {
                        if (b) ++b->c.ref_fail;
                        if (!asagiri_slice(b, out, tflat, 0, tflat->used, tflat->ops, sink, ch->call_handle))
                            return 0;
                        *ops_left -= tflat->ops;
                    }
                } else {
                    if (!asagiri_slice(b, out, tflat, 0, tflat->used, tflat->ops, sink, ch->call_handle))
                        return 0;
                    *ops_left -= tflat->ops;
                }
            } else if (!(b ? asagiri_list_diag(out, target, target->side, ser, depth + 1u, ops_left, sink, seg_start,
                                              ch->call_handle, b)
                           : asagiri_list_at_segs(out, target, target->side, ser, depth + 1u, ops_left, sink, seg_start,
                                                  ch->call_handle))) {
                return 0;
            }
        }
        return 1;
    }
    const NvnNativeSide* valid_side = side;
    const NvnSideState state = side == list->side ? list->side_state : NVN_SIDE_UNCHECKED;
    if (valid_side && (state == NVN_SIDE_INVALID || (state == NVN_SIDE_UNCHECKED && !nvn_side_valid(side)))) {
        if (ser->stats) ser->stats->malformed_sides++;
        asagiri_report(ser, "side malformed", valid_side->bytes);
        valid_side = NULL;
    }
    size_t side_pos = NVN_SIDE_HEADER_BYTES;
    uint32_t side_ordinal = 0, side_bytes = 0;
    const void* side_block = NULL;
    int have_side = valid_side && nvn_side_next(valid_side, &side_pos, &side_ordinal, &side_block, &side_bytes);
    size_t pos = 0;
    uint32_t ordinal = 0;
    NvnOpHeader header;
    const void* payload;
    while (nvn_oplist_next(list, &pos, &header, &payload)) {
        if (*ops_left == 0) {
            if (ser->stats) ser->stats->budget_exhausted = 1;
            asagiri_report(ser, "op budget", NVN_ASAGIRI_OPS_BUDGET);
            return 1;
        }
        (*ops_left)--;
        while (have_side && side_ordinal < ordinal)
            have_side = nvn_side_next(valid_side, &side_pos, &side_ordinal, &side_block, &side_bytes);
        const int matched = have_side && side_ordinal == ordinal;
        if (b) { ++b->c.raw_ops; b->c.calls += header.code == NVN_OP_CALL; }
        if (header.code == NVN_OP_CALL) {
            if (!ser->store) return 0; /* a leaf prepared outside the list lock cannot follow a CALL */
            if (header.bytes != sizeof(NvnOpCall)) {
                if (ser->stats) ser->stats->bad_calls++;
                asagiri_report(ser, "call size", header.bytes);
            } else {
                NvnOpCall call;
                memcpy(&call, payload, sizeof call);
                const NvnOpList* target = nvn_list_find(ser->store, call.handle);
                if (!target) {
                    if (ser->stats) ser->stats->dead_calls++;
                    asagiri_report(ser, "call dead", call.handle);
                } else if (depth >= NVN_CALL_DEPTH_MAX) {
                    if (ser->stats) ser->stats->depth_skips++;
                    asagiri_report(ser, "call depth", call.handle);
                } else if (target->asagiri_flat_state == NVN_FLAT_READY && target->asagiri_flat.ops <= *ops_left) {
                    const NvnAsagiriBuffer* flat = &target->asagiri_flat;
                    if (!flat->used) {
                        out->ops += flat->ops;
                        *ops_left -= flat->ops;
                    } else if (sink && sink->allow_split && sink->pin_store &&
                               (!flat->has_texture_binds || flat->tex_gens_baked) &&
                               flat->used >= NVN_ASAGIRI_ZERO_COPY_MIN_BYTES) {
                        if (!nvn_asagiri_seg_reserve(sink, 2u)) return 0;
                        if (nvn_list_ref(sink->pin_store, call.handle)) {
                            if (out->used > *seg_start)
                                (void)asagiri_seg_push(sink, NULL, 0, sink->scratch_idx, *seg_start,
                                                       out->used - *seg_start);
                            (void)asagiri_seg_push(sink, flat, call.handle, UINT32_MAX, 0, flat->used);
                            if (flat->tex_gens_baked && !nvn_asagiri_sink_note_baked(b, sink, flat, call.handle, 1))
                                return 0;
                            *seg_start = out->used;
                            out->ops += flat->ops;
                            *ops_left -= flat->ops;
                        } else {
                            if (b) ++b->c.ref_fail;
                            if (!asagiri_slice(b, out, flat, 0, flat->used, flat->ops, sink, call.handle))
                                return 0;
                            *ops_left -= flat->ops;
                        }
                    } else {
                        if (!asagiri_slice(b, out, flat, 0, flat->used, flat->ops, sink, call.handle)) return 0;
                        *ops_left -= flat->ops;
                    }
                } else if (!(b ? asagiri_list_diag(out, target, target->side, ser, depth + 1u, ops_left, sink, seg_start,
                                              call.handle, b)
                           : asagiri_list_at_segs(out, target, target->side, ser, depth + 1u, ops_left, sink, seg_start,
                                                  call.handle))) {
                    return 0;
                }
            }
        } else if (!asagiri_append(out, header.code, payload, header.bytes, matched ? side_block : NULL,
                                   matched ? side_bytes : 0u)) {
            return 0;
        }
        if (matched)
            have_side = nvn_side_next(valid_side, &side_pos, &side_ordinal, &side_block, &side_bytes);
        ordinal++;
    }
    return 1;
}

static int asagiri_list_at_segs(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                const NvnAsagiriSerializer* ser, uint32_t depth, uint32_t* ops_left,
                                NvnAsagiriSegSink* sink, size_t* seg_start, uint64_t list_handle) {
    return asagiri_walk(out, list, side, ser, depth, ops_left, sink, seg_start, list_handle, NULL);
}

static int asagiri_list_diag(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                const NvnAsagiriSerializer* ser, uint32_t depth, uint32_t* ops_left,
                                NvnAsagiriSegSink* sink, size_t* seg_start, uint64_t list_handle, B26Job* b) {
    return asagiri_walk(out, list, side, ser, depth, ops_left, sink, seg_start, list_handle, b);
}
int nvn_asagiri_serialize_list(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                               const NvnAsagiriSerializer* ser) {
    if (!out || !list || !ser || !ser->store) return 0;
    out->used = 0;
    out->ops = 0;
    out->tex_bind_count = 0;
    out->has_bind_side = 0;
    out->has_texture_binds = 0;
    out->tex_bind_overflow = 0;
    out->tex_gens_baked = 0;
    uint32_t ops_left = NVN_ASAGIRI_OPS_BUDGET;
    return asagiri_list_at_segs(out, list, side, ser, 0u, &ops_left, NULL, NULL, 0u);
}
B26_INLINE int serialize_segs(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                    const NvnAsagiriSerializer* ser, NvnAsagiriSegSink* sink, struct B26Job* b) {
    if (!out || !list || !ser || !ser->store || !sink) return 0;
    out->used = 0;
    out->ops = 0;
    out->tex_bind_count = 0;
    out->has_bind_side = 0;
    out->has_texture_binds = 0;
    out->tex_bind_overflow = 0;
    out->tex_gens_baked = 0;
    uint32_t ops_left = NVN_ASAGIRI_OPS_BUDGET;
    const uint32_t before = sink->count;
    size_t seg_start = 0;
    if (b) {
        if (!asagiri_list_diag(out, list, side, ser, 0u, &ops_left, sink, &seg_start, sink->root_handle, b)) return 0;
    } else if (!asagiri_list_at_segs(out, list, side, ser, 0u, &ops_left, sink, &seg_start, sink->root_handle)) return 0;
    if (out->used > seg_start) {
        if (!asagiri_seg_push(sink, NULL, 0, sink->scratch_idx, seg_start, out->used - seg_start)) return 0;
    } else if (sink->count == before) {
        if (!asagiri_seg_push(sink, NULL, 0, sink->scratch_idx, 0, 0)) return 0;
    }
    return 1;
}
int nvn_asagiri_serialize_list_segs(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                    const NvnAsagiriSerializer* ser, NvnAsagiriSegSink* sink) {
    return serialize_segs(out, list, side, ser, sink, NULL);
}
int nvn_asagiri_serialize_list_segs_diag(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                    const NvnAsagiriSerializer* ser, NvnAsagiriSegSink* sink, struct B26Job* b) {
    return serialize_segs(out, list, side, ser, sink, b);
}
void nvn_asagiri_buffer_free(NvnAsagiriBuffer* buffer) {
    if (!buffer) return;
    /* Lock-free atomic release (decision 4): nvn_oplist_free runs from W29 drains without objs_lock. */
    for (uint32_t i = 0; i < buffer->tex_pin_count; i++) nvn_pinned_texture_release(buffer->tex_pins[i]);
    free(buffer->tex_pins);
    free(buffer->data);
    free(buffer->tex_bind_offsets);
    free(buffer->tex_bind_epochs);
    free(buffer->tex_checks);
    *buffer = (NvnAsagiriBuffer){0};
}

static void validate_side(NvnOpList* list) {
    if (list->side_state == NVN_SIDE_UNCHECKED)
        list->side_state = !list->side || nvn_side_valid(list->side) ? NVN_SIDE_VALID : NVN_SIDE_INVALID;
}

static void asagiri_buffer_reset_keep_data(NvnAsagiriBuffer* flat) {
    uint8_t* data = flat->data;
    const size_t cap = flat->cap;
    flat->data = NULL;
    flat->cap = 0;
    nvn_asagiri_buffer_free(flat);
    flat->data = data;
    flat->cap = cap;
}

static inline int side_is_empty_recycled(const NvnNativeSide* side) {
    return side && side->records == 0 && side->bytes == NVN_SIDE_HEADER_BYTES;
}

void nvn_oplist_preserialize(NvnOpList* list) {
    if (!list || !g_nvn_asagiri_native || list->has_call || list->asagiri_flat_state != NVN_FLAT_NONE) return;
    /* GB2: temporarily hide empty recycled side buffer so validate_side sees NULL; nvn_list_publish returns it. */
    NvnNativeSide* empty_side = side_is_empty_recycled(list->side) ? list->side : NULL;
    if (empty_side) list->side = NULL;
    validate_side(list);
    NvnAsagiriBuffer* flat = &list->asagiri_flat;
    asagiri_buffer_reset_keep_data(flat);
    free(list->asagiri_chunks);
    list->asagiri_chunks = NULL;
    list->asagiri_chunk_count = 0;
    list->asagiri_flat_state = NVN_FLAT_FAILED;
    if (list->side_state == NVN_SIDE_INVALID) goto out;
    if (list->ops > NVN_ASAGIRI_OPS_BUDGET) {
        list->asagiri_flat_state = NVN_FLAT_BUDGET;
        goto out;
    }
    if (list->ops) {
        /* The budget bounds the header expansion. The side buffer includes its own headers. */
        const size_t extra = sizeof(NvnAsagiriEntryHeader) - sizeof(NvnOpHeader);
        const size_t side = list->side ? list->side->bytes : 0;
        if (list->used > SIZE_MAX - side || list->ops > (SIZE_MAX - side - list->used) / extra) goto out;
        const size_t cap = list->used + list->ops * extra + side;
        if (!asagiri_reserve(flat, cap)) goto out;
        const NvnAsagiriSerializer ser = {0};
        uint32_t left = NVN_ASAGIRI_OPS_BUDGET;
        if (!asagiri_list_at_segs(flat, list, list->side, &ser, 0, &left, NULL, NULL, 0u) || flat->ops != list->ops) {
            nvn_asagiri_buffer_free(flat);
            goto out;
        }
    }
    list->asagiri_flat_state = NVN_FLAT_READY;
out:
    if (empty_side) list->side = empty_side;
}

static int asagiri_chunk_push(NvnAsagiriFlatChunk** chunks, uint32_t* count, uint32_t* cap,
                              NvnAsagiriFlatChunk item) {
    if (*count == *cap) {
        const size_t cur = *cap;
        if (cur > UINT32_MAX / 2u || cur > SIZE_MAX / 2u / sizeof **chunks) return 0;
        const uint32_t next_cap = *cap ? *cap * 2u : 16u;
        NvnAsagiriFlatChunk* next = realloc(*chunks, (size_t)next_cap * sizeof *next);
        if (!next) return 0;
        *chunks = next;
        *cap = next_cap;
    }
    (*chunks)[(*count)++] = item;
    return 1;
}

/* Pre-serialize a CALL-bearing list into inline wire slices + CALL markers off the submit thread. */
void nvn_oplist_preserialize_calls(NvnOpList* list) {
    if (!list || !g_nvn_asagiri_native || !list->has_call || list->asagiri_flat_state != NVN_FLAT_NONE) return;
    NvnNativeSide* empty_side = side_is_empty_recycled(list->side) ? list->side : NULL;
    if (empty_side) list->side = NULL;
    validate_side(list);
    NvnAsagiriBuffer* flat = &list->asagiri_flat;
    asagiri_buffer_reset_keep_data(flat);
    free(list->asagiri_chunks);
    list->asagiri_chunks = NULL;
    list->asagiri_chunk_count = 0;
    if (list->side_state == NVN_SIDE_INVALID) goto out;
    if (list->ops > NVN_ASAGIRI_OPS_BUDGET) {
        list->asagiri_flat_state = NVN_FLAT_BUDGET;
        goto out;
    }
    const size_t extra = sizeof(NvnAsagiriEntryHeader) - sizeof(NvnOpHeader);
    const size_t side = list->side ? list->side->bytes : 0;
    if (list->used > SIZE_MAX - side || list->ops > (SIZE_MAX - side - list->used) / extra) goto out;
    const size_t cap = list->used + list->ops * extra + side;
    if (cap && !asagiri_reserve(flat, cap)) goto out;
    NvnAsagiriFlatChunk* chunks = NULL;
    uint32_t chunk_count = 0, chunk_cap = 0;
    size_t side_pos = NVN_SIDE_HEADER_BYTES;
    uint32_t side_ordinal = 0, side_bytes = 0;
    const void* side_block = NULL;
    int have_side = list->side && nvn_side_next(list->side, &side_pos, &side_ordinal, &side_block, &side_bytes);
    size_t pos = 0, slice_start = 0;
    uint32_t ordinal = 0, slice_ops = 0;
    NvnOpHeader header;
    const void* payload;
    while (nvn_oplist_next(list, &pos, &header, &payload)) {
        while (have_side && side_ordinal < ordinal)
            have_side = nvn_side_next(list->side, &side_pos, &side_ordinal, &side_block, &side_bytes);
        const int matched = have_side && side_ordinal == ordinal;
        if (header.code == NVN_OP_CALL) {
            if (header.bytes != sizeof(NvnOpCall)) goto fail;
            NvnOpCall call;
            memcpy(&call, payload, sizeof call);
            if (!call.handle) goto fail;
            if (flat->used > slice_start || slice_ops) {
                if (!asagiri_chunk_push(&chunks, &chunk_count, &chunk_cap,
                                        (NvnAsagiriFlatChunk){0u, slice_start, flat->used - slice_start, slice_ops}))
                    goto fail;
                slice_start = flat->used;
                slice_ops = 0;
            }
            if (!asagiri_chunk_push(&chunks, &chunk_count, &chunk_cap, (NvnAsagiriFlatChunk){call.handle, 0u, 0u, 0u}))
                goto fail;
        } else {
            if (!asagiri_append(flat, header.code, payload, header.bytes, matched ? side_block : NULL,
                                matched ? side_bytes : 0u))
                goto fail;
            slice_ops++;
        }
        if (matched)
            have_side = nvn_side_next(list->side, &side_pos, &side_ordinal, &side_block, &side_bytes);
        ordinal++;
    }
    if (flat->used > slice_start || slice_ops) {
        if (!asagiri_chunk_push(&chunks, &chunk_count, &chunk_cap,
                                (NvnAsagiriFlatChunk){0u, slice_start, flat->used - slice_start, slice_ops}))
            goto fail;
    }
    list->asagiri_chunks = chunks;
    list->asagiri_chunk_count = chunk_count;
    list->asagiri_flat_state = NVN_FLAT_CHUNKS;
    goto out;
fail:
    free(chunks);
    nvn_asagiri_buffer_free(flat);
    list->asagiri_chunks = NULL;
    list->asagiri_chunk_count = 0;
    list->asagiri_flat_state = NVN_FLAT_NONE;
out:
    if (empty_side) list->side = empty_side;
}

/* Bake object generations into an immutable preserialized list before publish, recording
   unique (texture, native_epoch) pairs for O(1) tex_epoch submit validation and original
   epochs for dynamic effects restore. Each unique pair also pins an immutable texture descriptor record
   (one ref owned by the flat; see nvn_asagiri_buffer_free for the lock-free release).
   Fails closed with rollback on any invalid texture or a lookup that cannot pin. */
void nvn_oplist_bake_tex_gens(NvnOpList* list, NvnTexGenLookupFn lookup, const void* ctx, uint64_t tex_epoch) {
    if (!list || !lookup || !tex_epoch) return;
    if (list->asagiri_flat_state != NVN_FLAT_READY && list->asagiri_flat_state != NVN_FLAT_CHUNKS) return;
    NvnAsagiriBuffer* flat = &list->asagiri_flat;
    if (!flat->has_texture_binds || flat->tex_bind_overflow || !flat->tex_bind_offsets || !flat->tex_bind_count ||
        flat->tex_gens_baked || flat->tex_pins)
        return;
    const uint32_t n = flat->tex_bind_count;
    uint32_t* epochs = malloc((size_t)n * sizeof *epochs);
    if (!epochs) return;
    typedef struct {
        uint64_t texture;
        uint32_t epoch, gen;
    } BakeSlot;
    BakeSlot cache[64] = {0};
    NvnAsagiriTexCheck* checks = NULL;
    NvnPinnedTexture** pins = NULL;
    uint32_t check_count = 0, check_cap = 0;
    uint32_t patched = 0;
    for (uint32_t k = 0; k < n; k++) {
        const size_t off = flat->tex_bind_offsets[k];
        if (off > flat->used || flat->used - off < sizeof(NvnNativeBindTexture)) goto rollback;
        uint8_t* side = flat->data + off;
        NvnNativeBindTexture bind;
        memcpy(&bind, side, sizeof bind);
        epochs[k] = bind.generation;
        if (!bind.resolved) {
            patched++;
            continue;
        }
        uint32_t gen = 0;
        BakeSlot* slot = &cache[((uint32_t)(bind.texture >> 4) * 2654435761u) & 63u];
        int in_cache = slot->gen && slot->texture == bind.texture && slot->epoch == bind.generation;
        if (in_cache) {
            gen = slot->gen;
        } else {
            NvnPinnedTexture* pin = NULL;
            if (!lookup(ctx, bind.texture, bind.generation, &gen, &pin) || !gen || !pin) {
                nvn_pinned_texture_release(pin);
                goto rollback;
            }
            slot->texture = bind.texture;
            slot->epoch = bind.generation;
            slot->gen = gen;
            int dup = 0;
            for (uint32_t j = 0; j < check_count; j++) {
                if (checks[j].texture == bind.texture && checks[j].epoch == bind.generation) {
                    dup = 1;
                    break;
                }
            }
            if (!dup) {
                if (check_count == check_cap) {
                    const size_t cur = check_cap;
                    if (cur > UINT32_MAX / 2u || cur > SIZE_MAX / 2u / sizeof *checks ||
                        cur > SIZE_MAX / 2u / sizeof *pins) {
                        nvn_pinned_texture_release(pin);
                        goto rollback;
                    }
                    const uint32_t next_cap = check_cap ? check_cap * 2u : 16u;
                    NvnAsagiriTexCheck* next = realloc(checks, (size_t)next_cap * sizeof *next);
                    if (!next) {
                        nvn_pinned_texture_release(pin);
                        goto rollback;
                    }
                    checks = next;
                    NvnPinnedTexture** next_pins = realloc(pins, (size_t)next_cap * sizeof *next_pins);
                    if (!next_pins) {
                        nvn_pinned_texture_release(pin);
                        goto rollback;
                    }
                    pins = next_pins;
                    check_cap = next_cap;
                }
                checks[check_count] = (NvnAsagiriTexCheck){bind.texture, bind.generation};
                pins[check_count] = pin;
                check_count++;
            } else {
                nvn_pinned_texture_release(pin);
            }
        }
        memcpy(side + offsetof(NvnNativeBindTexture, generation), &gen, sizeof gen);
        patched++;
    }
    flat->tex_bind_epochs = epochs;
    flat->tex_checks = checks;
    flat->tex_check_count = check_count;
    flat->tex_check_cap = check_cap;
    flat->tex_pins = pins;
    flat->tex_pin_count = check_count;
    flat->tex_pin_cap = check_cap;
    flat->tex_gens_baked = 1;
    __atomic_store_n(&flat->tex_valid_obj_epoch, tex_epoch, __ATOMIC_RELEASE);
    return;
rollback:
    for (uint32_t j = 0; j < patched; j++) {
        uint8_t* side = flat->data + flat->tex_bind_offsets[j];
        memcpy(side + offsetof(NvnNativeBindTexture, generation), &epochs[j], sizeof(uint32_t));
    }
    if (pins)
        for (uint32_t j = 0; j < check_count; j++) nvn_pinned_texture_release(pins[j]);
    free(epochs);
    free(checks);
    free(pins);
}

#define ASAGIRI_INSERT_MIN_CAPACITY 256u
/* Inserts insert at offset of dst's data. 1 on success; 0 on bad arguments or out of memory (dst is unchanged). */
int asagiri_insert_at(NvnAsagiriBuffer* dst, size_t offset, const NvnAsagiriBuffer* insert) {
    if (!dst || !insert || !insert->data || insert->used == 0 || offset > dst->used) return 0;
    if (insert->used > (size_t)-1 - dst->used) return 0;
    const size_t total = dst->used + insert->used;
    if (total > dst->cap) {
        size_t cap = dst->cap ? dst->cap : ASAGIRI_INSERT_MIN_CAPACITY;
        while (cap < total) {
            if (cap > (size_t)-1 / 2) { cap = total; break; }
            cap *= 2;
        }
        uint8_t* fresh = realloc(dst->data, cap);
        if (!fresh) return 0;
        dst->data = fresh;
        dst->cap = cap;
    }
    if (offset < dst->used)
        memmove(dst->data + offset + insert->used, dst->data + offset, dst->used - offset);
    memcpy(dst->data + offset, insert->data, insert->used);
    dst->used = total;
    dst->ops += insert->ops;
    return 1;
}

void nvn_oplist_free(NvnOpList* list) {
    nvn_asagiri_buffer_free(&list->asagiri_flat);
    free(list->asagiri_chunks);
    free(list->data);
    free(list->marks); /* the only place marks go (publish moves them with the list) */
    nvn_side_free(list->side);
    *list = (NvnOpList){0};
}

static int store_reserve(NvnListStore* s) {
    if (s->free_count) return 1;
    if (s->count == s->cap) {
        uint32_t cap = s->cap ? s->cap * 2 : STORE_MIN_CAPACITY;
        if (cap > HANDLE_INDEX_LIMIT) return 0;
        NvnListSlot** fresh = realloc(s->slot, (size_t)cap * sizeof *fresh);
        if (!fresh) return 0;
        s->slot = fresh;
        s->cap = cap;
    }
    return 1;
}

static uint64_t make_handle(uint32_t index, uint32_t generation) {
    return (uint64_t)generation << 32 | (uint64_t)(index + 1) << 1;
}

int nvn_list_enable_pin(NvnListStore* s) {
    if (s->pins) return 1;
    if (s->count || !__atomic_always_lock_free(sizeof(uint64_t), 0) ||
        !__atomic_always_lock_free(sizeof(NvnListSlot*), 0) ||
        _Alignof(NvnListSlot) < 8 || offsetof(NvnListSlot, pin_state) % 8) return 0;
    s->pins = calloc(NVN_PIN_CAP, sizeof *s->pins);
    return s->pins != NULL;
}

/* Locked or quiescent. The mode never changes while slots exist. */
uint64_t nvn_list_slot_state(const NvnListStore* s, const NvnListSlot* slot) {
    if (s->pins) return __atomic_load_n(&slot->pin_state, __ATOMIC_ACQUIRE);
    return ((uint64_t)slot->generation << 32) | __atomic_load_n(&slot->refs, __ATOMIC_ACQUIRE);
}

static void slot_publish(NvnListStore* s, NvnListSlot* slot, uint32_t generation) {
    if (s->pins) {
        __atomic_store_n(&slot->pin_state, ((uint64_t)generation << 32) | 1u, __ATOMIC_RELEASE);
    } else {
        slot->generation = generation;
        __atomic_store_n(&slot->refs, 1u, __ATOMIC_RELEASE);
    }
}

/* CAS is the lookup linearization point. Even across a full generation
   wrap no list bytes or metadata are read before success. A delayed CAS
   matching a republished handle acquires that current list, exactly like
   a delayed locked lookup of the same 64-bit handle. An acquired reference
   prevents reuse. The directory and individual slots never move or retire
   until all callers have stopped. */
static int packed_ref_add(NvnListSlot* slot, uint32_t generation, uint32_t delta, int bounded) {
    uint64_t state = __atomic_load_n(&slot->pin_state, __ATOMIC_ACQUIRE);
    unsigned remaining = 2;
    for (;;) {
        const uint32_t refs = (uint32_t)state;
        if (!refs || delta > UINT32_MAX - refs || (uint32_t)(state >> 32) != generation) return 0;
        if (__atomic_compare_exchange_n(&slot->pin_state, &state, state + delta, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 1;
        if (p2_current()) p2_current()->retries++;
        w_note(w_store, W_RETRY);
        if (bounded && !--remaining) return 0;
    }
}

static int packed_ref(NvnListSlot* slot, uint32_t generation, int bounded) {
    return packed_ref_add(slot, generation, 1u, bounded);
}

const NvnOpList* nvn_list_try_pin(const NvnListStore* s, uint64_t handle) {
    const uint32_t low = (uint32_t)handle, generation = (uint32_t)(handle >> 32);
    const uint32_t index = (low >> 1) - 1u;
    if (!s->pins || !generation || (low & 1) || index >= NVN_PIN_CAP) return NULL;
    NvnListSlot* slot = __atomic_load_n(&s->pins[index], __ATOMIC_ACQUIRE);
    if (!slot || !packed_ref(slot, generation, 1)) return NULL;
    return &slot->list;
}

const NvnOpList* nvn_list_try_pin_one(const NvnListStore* s, uint64_t handle, uint32_t delta,
                                      NvnPinOneSummary* out) {
    const uint32_t low = (uint32_t)handle, generation = (uint32_t)(handle >> 32);
    const uint32_t index = (low >> 1) - 1u;
    if (!s || !s->pins || !generation || !delta || (low & 1) || index >= NVN_PIN_CAP) return NULL;
    NvnListSlot* slot = __atomic_load_n(&s->pins[index], __ATOMIC_ACQUIRE);
    if (!slot || !packed_ref_add(slot, generation, delta, 1)) return NULL;
    if (out) {
        out->call_depth = slot->summary_call_depth;
        out->has_pool = slot->summary_has_texture_pool;
        if (out->has_pool) out->last_pool = slot->summary_last_texture_pool;
    }
    return &slot->list;
}

int nvn_list_try_pin_batch(const NvnListStore* s, const uint64_t* handles, uint32_t count,
                           uint32_t* out_pinned, NvnPinBatchSummary* out_summary) {
    if (out_pinned) *out_pinned = 0;
    if (out_summary) *out_summary = (NvnPinBatchSummary){0};
    if (!s || !s->pins || !handles || !count) return 0;
    NvnPinBatchSummary summary = {0};
    uint32_t i = 0;
    while (i < count) {
        const uint64_t h = handles[i];
        uint32_t run = 1u;
        while (i + run < count && handles[i + run] == h) run++;
#if defined(__GNUC__) || defined(__clang__)
        if (i + run + 1u < count) {
            const uint32_t pl = (uint32_t)handles[i + run + 1u];
            const uint32_t pidx = (pl >> 1) - 1u;
            if (!(pl & 1u) && pidx < NVN_PIN_CAP) __builtin_prefetch(&s->pins[pidx], 0, 1);
        }
        if (i + run < count) {
            const uint32_t nl = (uint32_t)handles[i + run];
            const uint32_t nidx = (nl >> 1) - 1u;
            if (!(nl & 1u) && nidx < NVN_PIN_CAP) {
                NvnListSlot* next_slot = __atomic_load_n(&s->pins[nidx], __ATOMIC_RELAXED);
                if (next_slot) __builtin_prefetch(next_slot, 1, 1);
            }
        }
#endif
        const uint32_t low = (uint32_t)h, generation = (uint32_t)(h >> 32);
        const uint32_t index = (low >> 1) - 1u;
        if (!generation || (low & 1u) || index >= NVN_PIN_CAP) {
            if (out_pinned) *out_pinned = i;
            return 0;
        }
        NvnListSlot* slot = __atomic_load_n(&s->pins[index], __ATOMIC_ACQUIRE);
        if (!slot || !packed_ref_add(slot, generation, run, 1)) {
            if (out_pinned) *out_pinned = i;
            return 0;
        }
        if (slot->summary_call_depth >= NVN_CALL_DEPTH_MAX) {
            if (out_pinned) *out_pinned = i + run;
            return 0;
        }
        if (slot->summary_has_texture_pool) {
            summary.has_pool = 1;
            summary.last_pool = slot->summary_last_texture_pool;
        }
        i += run;
    }
    if (out_pinned) *out_pinned = count;
    if (out_summary) *out_summary = summary;
    return 1;
}

/* The exclusive owner is the only decrementer. New pins can race the
   last release until the CAS to zero, never during the subsequent cascade. */
static int slot_last(NvnListStore* s, NvnListSlot* slot, uint32_t generation) {
    if (!s->pins) return __atomic_sub_fetch(&slot->refs, 1u, __ATOMIC_ACQ_REL) == 0u;
    uint64_t state = __atomic_load_n(&slot->pin_state, __ATOMIC_ACQUIRE);
    for (;;) {
        const uint32_t refs = (uint32_t)state;
        if (!refs || (uint32_t)(state >> 32) != generation) return 0;
        if (__atomic_compare_exchange_n(&slot->pin_state, &state, state - 1, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return refs == 1;
        if (p2_current()) p2_current()->retries++;
        w_note(w_store, W_RETRY);
    }
}

static NvnListSlot* slot_of(const NvnListStore* s, uint64_t handle) {
    uint32_t low = (uint32_t)handle, generation = (uint32_t)(handle >> 32);
    if (!generation || (low & 1) || !low) return NULL;
    uint32_t index = (low >> 1) - 1;
    if (index >= s->count) return NULL;
    NvnListSlot* slot = s->slot[index];
    const uint64_t state = nvn_list_slot_state(s, slot);
    return (uint32_t)state && (uint32_t)(state >> 32) == generation ? slot : NULL;
}

/* Fold the already published children in replay order. A caller whose
   remaining depth is too small must use the bounded walk instead. */
static void summarize_calls(NvnListStore* store, NvnOpList* list) {
    size_t pos = 0;
    NvnOpHeader header;
    const void* payload;
    if (g_nvn_asagiri_native) list->has_texture_pool = 0;
    while (nvn_oplist_next(list, &pos, &header, &payload)) {
        if (header.code == NVN_OP_FENCE_SYNC || header.code == NVN_OP_WAIT_SYNC) {
            list->has_sync = 1;
        } else if (g_nvn_asagiri_native && header.code == NVN_OP_SET_TEXTURE_POOL &&
                   header.bytes == sizeof(NvnOpPool)) {
            memcpy(&list->last_texture_pool, payload, sizeof list->last_texture_pool);
            list->has_texture_pool = 1;
        } else if (header.code == NVN_OP_CALL && header.bytes == sizeof(NvnOpCall)) {
            NvnOpCall call;
            memcpy(&call, payload, sizeof call);
            const NvnOpList* child = nvn_list_find(store, call.handle);
            if (!child) continue;
            if (child->call_depth >= NVN_CALL_DEPTH_MAX) {
                list->call_depth = NVN_CALL_DEPTH_MAX;
                list->has_sync = 1;
                continue;
            }
            if (child->call_depth >= list->call_depth) list->call_depth = child->call_depth + 1;
            if (child->has_sync || list->call_depth >= NVN_CALL_DEPTH_MAX) list->has_sync = 1;
            if (g_nvn_asagiri_native && child->has_texture_pool) {
                list->has_texture_pool = 1;
                list->last_texture_pool = child->last_texture_pool;
            }
        }
    }
}

#define NVN_SIDE_POOL_MIN_BYTES 512u
static int side_pool_try_return(NvnListStore* s, NvnNativeSide* side) {
    if (!side) return 0;
    if (s && side->data && side->cap >= NVN_SIDE_POOL_MIN_BYTES && side->cap <= NVN_LIST_POOL_MAX_BYTES &&
        s->side_pool_count < NVN_LIST_POOL_MAX) {
        nvn_side_reset(side);
        s->side_pool[s->side_pool_count++] = side;
        w_note(w_store, W_POOL);
        return 1;
    }
    return 0;
}

static void side_pool_return(NvnListStore* s, NvnNativeSide* side) {
    if (!side_pool_try_return(s, side)) nvn_side_free(side);
}

uint64_t nvn_list_publish(NvnListStore* s, NvnOpList* list) {
    if (!store_reserve(s)) return 0;
    uint32_t index;
    if (s->free_count) {
        index = s->free_index[--s->free_count];
    } else {
        NvnListSlot* fresh = calloc(1, sizeof *fresh);
        if (!fresh) return 0;
        index = s->count++;
        s->slot[index] = fresh;
        /* A new directory entry exposes only an empty, unpinnable word. */
        if (s->pins && index < NVN_PIN_CAP)
            __atomic_store_n(&s->pins[index], fresh, __ATOMIC_RELEASE);
    }
    NvnListSlot* slot = s->slot[index];
    if (++s->next_generation == 0) s->next_generation = 1; /* generation 0 never names a list */
    /* Legacy construction stays unchanged. Summaries fold only children
       already owned by CALL ops, never the unpublished parent. */
    if (!s->pins) slot_publish(s, slot, s->next_generation);
#ifdef SNX_LIST_TEST
    extern void before_list_init(NvnListStore*, uint64_t);
    if (s->pins) before_list_init(s, make_handle(index, s->next_generation));
#endif
    slot->list = *list;
    /* GB2: return empty recycled side buffer to side_pool before validate_side so records==0 never marks malformed. */
    if (side_is_empty_recycled(slot->list.side)) {
        side_pool_return(s, slot->list.side);
        slot->list.side = NULL;
    }
    validate_side(&slot->list);
    if (slot->list.has_call) summarize_calls(s, &slot->list);
    else if (g_nvn_asagiri_native) nvn_oplist_preserialize(&slot->list);
    slot->summary_call_depth = slot->list.call_depth;
    slot->summary_has_texture_pool = slot->list.has_texture_pool;
    slot->summary_has_sync = slot->list.has_sync;
    slot->summary_last_texture_pool = slot->list.last_texture_pool;
    *list = (NvnOpList){0};
    if (s->pins) slot_publish(s, slot, s->next_generation);
    return make_handle(index, s->next_generation);
}

void nvn_list_borrow_open(NvnListStore* s, NvnOpList* list) {
    if (!list) return;
    nvn_oplist_free(list);
    if (s && s->op_pool_count) {
        const NvnRecycledBuf b = s->op_pool[--s->op_pool_count];
        list->data = b.data;
        list->cap = b.cap;
    }
    if (s && s->side_pool_count) {
        NvnNativeSide* side = s->side_pool[--s->side_pool_count];
        nvn_side_reset(side);
        list->side = side;
    }
}

void nvn_list_borrow_flat(NvnListStore* s, NvnAsagiriBuffer* flat) {
    if (!flat) return;
    nvn_asagiri_buffer_free(flat);
    if (s && s->flat_pool_count) {
        const NvnRecycledBuf b = s->flat_pool[--s->flat_pool_count];
        flat->data = b.data;
        flat->cap = b.cap;
    }
}

const NvnOpList* nvn_list_find(const NvnListStore* s, uint64_t handle) {
    const NvnListSlot* slot = slot_of(s, handle);
    return slot ? &slot->list : NULL;
}

static int slot_ref(NvnListStore* s, NvnListSlot* slot, uint64_t handle) {
    if (!slot) return 0;
    if (s->pins) return packed_ref(slot, (uint32_t)(handle >> 32), 0);
    uint32_t cur = __atomic_load_n(&slot->refs, __ATOMIC_ACQUIRE);
    for (;;) {
        if (!cur || cur == UINT32_MAX) return 0;
        if (__atomic_compare_exchange_n(&slot->refs, &cur, cur + 1u, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 1;
        if (p2_current()) p2_current()->retries++;
        w_note(w_store, W_RETRY);
    }
}

int nvn_list_ref(NvnListStore* s, uint64_t handle) { return slot_ref(s, slot_of(s, handle), handle); }

const NvnOpList* nvn_list_find_and_ref(NvnListStore* s, uint64_t handle) {
    NvnListSlot* slot = slot_of(s, handle);
    return slot_ref(s, slot, handle) ? &slot->list : NULL;
}

static int free_slot_remember(NvnListStore* s, uint32_t index) {
    if (s->free_count == s->free_cap) {
        uint32_t cap = s->free_cap ? s->free_cap * 2 : STORE_MIN_CAPACITY;
        uint32_t* fresh = realloc(s->free_index, (size_t)cap * sizeof *fresh);
        if (!fresh) return 0;
        s->free_index = fresh;
        s->free_cap = cap;
    }
    s->free_index[s->free_count++] = index;
    return 1;
}

/* one reference of the handle goes; the CALL targets of a freed list go on the stack, so a deep chain does not recurse */
void nvn_list_unref(NvnListStore* s, uint64_t handle) {
    nvn_list_unref_batch(s, handle, NULL);
}

/* No store access here. The slot may already be occupied by a new generation. */
void nvn_free_drain(NvnFreeBatch* batch) {
    const uint64_t start = batch->count ? w_start(w_store) : 0;
    for (unsigned i = 0; i < batch->count; ++i) nvn_oplist_free(&batch->detached[i]);
    batch->count = 0;
    w_end(w_store, W_DRAIN, start, 0);
}

void nvn_list_unref_batch(NvnListStore* s, uint64_t handle, NvnFreeBatch* batch) {
    unsigned prev = p2_enter(P2_RELEASE);
    const int fast = g_perf_nvn_unref != 0;
    uint64_t inline_stack[32];
    uint64_t* stack = fast ? inline_stack : NULL;
    size_t depth = 0, cap = fast ? 32u : 0u;
    for (;;) {
        NvnListSlot* slot = slot_of(s, handle);
        if (slot && slot_last(s, slot, (uint32_t)(handle >> 32))) {
            size_t pos = 0;
            NvnOpHeader header;
            const void* payload;
            const int marked = fast && nvn_oplist_marked(&slot->list);
            /* every op, or with its marks only the marked ones (each CALL among them, in list order) */
            for (uint32_t m = 0;;) {
                if (marked) {
                    if (m == slot->list.nmarks) break;
                    pos = slot->list.marks[m++];
                }
                if (!nvn_oplist_next(&slot->list, &pos, &header, &payload)) break;
                if (header.code != NVN_OP_CALL || header.bytes < sizeof(uint64_t)) continue;
                if (depth == cap) {
                    size_t grown = cap ? cap * 2 : 16;
                    uint64_t* fresh;
                    if (stack == inline_stack) {
                        fresh = malloc(grown * sizeof *fresh);
                        if (fresh) memcpy(fresh, inline_stack, depth * sizeof *fresh);
                    } else {
                        fresh = realloc(stack, grown * sizeof *fresh);
                    }
                    if (!fresh) {
                        s->leaked++;
                        continue;
                    }
                    stack = fresh;
                    cap = grown;
                }
                memcpy(&stack[depth++], payload, sizeof(uint64_t));
            }
            if (slot->list.data && slot->list.cap >= NVN_LIST_POOL_MIN_BYTES &&
                slot->list.cap <= NVN_LIST_POOL_MAX_BYTES && s->op_pool_count < NVN_LIST_POOL_MAX) {
                s->op_pool[s->op_pool_count++] = (NvnRecycledBuf){slot->list.data, slot->list.cap};
                slot->list.data = NULL;
                if (p2_current()) p2_current()->pooled++;
                w_note(w_store, W_POOL);
                slot->list.cap = 0;
            }
            if (slot->list.asagiri_flat.data && slot->list.asagiri_flat.cap >= NVN_LIST_POOL_MIN_BYTES &&
                slot->list.asagiri_flat.cap <= NVN_LIST_POOL_MAX_BYTES && s->flat_pool_count < NVN_LIST_POOL_MAX) {
                s->flat_pool[s->flat_pool_count++] =
                    (NvnRecycledBuf){slot->list.asagiri_flat.data, slot->list.asagiri_flat.cap};
                slot->list.asagiri_flat.data = NULL;
                if (p2_current()) p2_current()->pooled++;
                w_note(w_store, W_POOL);
                slot->list.asagiri_flat.cap = 0;
            }
            NvnOpList* list = &slot->list;
            if (side_pool_try_return(s, list->side)) list->side = NULL;
            if (g_nvn_defer_free && batch && batch->count < NVN_FREE_BATCH_MAX &&
                (list->data || list->side || list->marks || list->asagiri_chunks || list->asagiri_flat.data ||
                 list->asagiri_flat.tex_bind_offsets || list->asagiri_flat.tex_bind_epochs || list->asagiri_flat.tex_checks ||
                 list->asagiri_flat.tex_pins)) {
                batch->detached[batch->count++] = *list;
                if (p2_current()) p2_current()->detached++;
                w_note(w_store, W_DETACH);
                *list = (NvnOpList){0};
            } else {
                if (g_nvn_defer_free && batch && batch->count == NVN_FREE_BATCH_MAX) w_note(w_store, W_FALLBACK);
                if (p2_current()) p2_current()->freed++;
                nvn_oplist_free(list);
            }
            if (!free_slot_remember(s, ((uint32_t)handle >> 1) - 1)) {
                slot_publish(s, slot, (uint32_t)(handle >> 32));
                s->leaked++;
            }
        }
        if (!depth) break;
        handle = stack[--depth];
    }
    if (stack != inline_stack) free(stack);
    p2_phase(prev);
}

uint32_t nvn_list_live(const NvnListStore* s) {
    uint32_t live = 0;
    for (uint32_t i = 0; i < s->count; i++) live += (uint32_t)nvn_list_slot_state(s, s->slot[i]) != 0u;
    return live;
}

void nvn_list_store_free(NvnListStore* s) {
    for (uint32_t i = 0; i < s->count; i++) {
        nvn_oplist_free(&s->slot[i]->list);
        free(s->slot[i]);
    }
    for (uint32_t i = 0; i < s->op_pool_count; i++) free(s->op_pool[i].data);
    for (uint32_t i = 0; i < s->flat_pool_count; i++) free(s->flat_pool[i].data);
    for (uint32_t i = 0; i < s->side_pool_count; i++) nvn_side_free(s->side_pool[i]);
    free(s->pins);
    free(s->slot);
    free(s->free_index);
    *s = (NvnListStore){0};
}

int nvn_owner_claim(uint32_t* owner, uint32_t self) {
    if (!self) return 0;
    uint32_t expected = 0;
    return __atomic_compare_exchange_n(owner, &expected, self, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) ? 1 : 0;
}

void nvn_owner_release(uint32_t* owner) { __atomic_store_n(owner, 0, __ATOMIC_RELEASE); }

const char* const nvn_op_code_names[NVN_OP_COUNT] = {
    "NONE",          "SET_TEXTURE_POOL", "SET_SAMPLER_POOL",  "SET_RENDER_TARGETS", "SET_VIEWPORT",
    "SET_SCISSOR",   "CLEAR_COLOR",      "BARRIER",           "CALL",               "SET_STENCIL",
    "SET_BLEND_COLOR", "SET_ALPHA_REF",  "BIND_TEXTURE",      "BIND_BUFFER",        "BIND_STATE",
    "DRAW",          "DISPATCH",         "BIND_PROGRAM",      "SET_RASTER",         "BIND_VERTEX_ATTRIB",
    "BIND_VERTEX_STREAM", "SET_DEPTH_RANGE", "CLEAR_DEPTH_STENCIL", "CLEAR_TEXTURE", "COPY_TEXTURE",
    "REPORT_COUNTER", "BIND_IMAGE",      "RESET_COUNTER",     "TRANSFORM_FEEDBACK", "SIGNAL_EVENT",
    "WAIT_EVENT",    "REPORT_VALUE",     "FENCE_SYNC",        "WAIT_SYNC",          "COPY_BUFFER",
    "CLEAR_BUFFER",  "UPDATE_UNIFORM",   "COPY_BUFFER_TEXTURE", "DOWNSAMPLE"
};

const char* nvn_op_code_name(NvnOpCode code) {
    if ((unsigned)code >= NVN_OP_COUNT) return "?";
    return nvn_op_code_names[code];
}

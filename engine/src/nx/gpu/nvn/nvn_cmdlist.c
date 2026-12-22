/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#include "nx/gpu/nvn/nvn_cmdlist.h"
#include <stdlib.h>
#include <string.h>

#define OPLIST_MIN_CAPACITY 256u
#define STORE_MIN_CAPACITY  64u
#define HANDLE_INDEX_LIMIT  0x40000000u /* index + 1 fits in the 31 bits above bit 0 */

static uint32_t padded(uint32_t bytes) { return (bytes + NVN_OP_ALIGN - 1) & ~(NVN_OP_ALIGN - 1); }

int g_nvn_oplist_marks, g_perf_nvn_unref, g_nvn_asagiri_native;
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
    return nvn_side_append_valid(&list->side, op_ordinal, block, block_bytes);
}

int nvn_oplist_append(NvnOpList* list, NvnOpCode code, const void* payload, uint32_t bytes) {
    if (!list || code <= NVN_OP_NONE || code >= NVN_OP_COUNT) return 0;
    if (bytes > NVN_OP_MAX_PAYLOAD || (bytes && !payload)) return 0;
    uint32_t body = padded(bytes);
    size_t need = list->used + sizeof(NvnOpHeader) + body;
    if (need > list->cap) {
        size_t cap = list->cap ? list->cap : OPLIST_MIN_CAPACITY;
        while (cap < need) cap *= 2;
        uint8_t* fresh = realloc(list->data, cap);
        if (!fresh) return 0;
        list->data = fresh;
        list->cap = cap;
    }
    NvnOpHeader header = {(uint32_t)code, body};
    memcpy(list->data + list->used, &header, sizeof header);
    if (bytes) memcpy(list->data + list->used + sizeof header, payload, bytes); /* NULL with 0 bytes */
    memset(list->data + list->used + sizeof header + bytes, 0, body - bytes);
    if (code == NVN_OP_FENCE_SYNC || code == NVN_OP_WAIT_SYNC || code == NVN_OP_CALL) {
        if (g_nvn_oplist_marks)
            mark(list, list->used); /* the offset of the op entry: its header beginning */
        else
            list->marks_lost = 1;
    }
    list->used = need;
    list->ops++;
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
    if (from_byte == list->used || (!pool_fn && !call_fn)) return 1;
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
    if (!dst || !src || !store || !failed) return 0;
    *failed = 0;
    const uint32_t base = dst->ops;
    const NvnNativeSide* src_side = g_nvn_asagiri_native ? src->side : NULL;
    const int src_side_ok = src_side && nvn_side_valid(src_side);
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
            if (header.bytes < sizeof(NvnOpCall)) return 0;
            memcpy(&call, payload, sizeof call);
            if (!nvn_list_ref(store, call)) {
                *failed = call;
                return 0;
            }
        }
        if (!nvn_oplist_append(dst, (NvnOpCode)header.code, payload, header.bytes)) {
            if (header.code == NVN_OP_CALL) nvn_list_unref(store, call);
            return 0;
        }
        if (src_side_ok) {
            while (have_side && side_ordinal < src_k)
                have_side = nvn_side_next(src_side, &side_pos, &side_ordinal, &side_block, &side_bytes);
            if (have_side && side_ordinal == src_k) {
                if (nvn_opcode_has_native_side((NvnOpCode)header.code))
                    (void)nvn_side_append_valid(&dst->side, base + src_k, side_block, side_bytes);
                have_side = nvn_side_next(src_side, &side_pos, &side_ordinal, &side_block, &side_bytes);
            }
        }
        src_k++;
    }
    return 1;
}

void nvn_oplist_free(NvnOpList* list) {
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

static NvnListSlot* slot_of(const NvnListStore* s, uint64_t handle) {
    uint32_t low = (uint32_t)handle, generation = (uint32_t)(handle >> 32);
    if (!generation || (low & 1) || !low) return NULL;
    uint32_t index = (low >> 1) - 1;
    if (index >= s->count) return NULL;
    NvnListSlot* slot = s->slot[index];
    return slot->refs && slot->generation == generation ? slot : NULL;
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
    }
    NvnListSlot* slot = s->slot[index];
    if (++s->next_generation == 0) s->next_generation = 1; /* generation 0 never names a list */
    slot->generation = s->next_generation;
    slot->refs = 1;
    slot->list = *list;
    *list = (NvnOpList){0};
    return make_handle(index, slot->generation);
}

const NvnOpList* nvn_list_find(const NvnListStore* s, uint64_t handle) {
    const NvnListSlot* slot = slot_of(s, handle);
    return slot ? &slot->list : NULL;
}

int nvn_list_ref(NvnListStore* s, uint64_t handle) {
    NvnListSlot* slot = slot_of(s, handle);
    if (!slot || slot->refs == UINT32_MAX) return 0;
    slot->refs++;
    return 1;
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
    const int fast = g_perf_nvn_unref != 0;
    uint64_t inline_stack[32];
    uint64_t* stack = fast ? inline_stack : NULL;
    size_t depth = 0, cap = fast ? 32u : 0u;
    for (;;) {
        NvnListSlot* slot = slot_of(s, handle);
        if (slot && --slot->refs == 0) {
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
            nvn_oplist_free(&slot->list);
            if (!free_slot_remember(s, ((uint32_t)handle >> 1) - 1)) {
                slot->refs = 1; /* the slot cannot be reused: it stays out of use and counts as leaked */
                s->leaked++;
            }
        }
        if (!depth) break;
        handle = stack[--depth];
    }
    if (stack != inline_stack) free(stack);
}

uint32_t nvn_list_live(const NvnListStore* s) {
    uint32_t live = 0;
    for (uint32_t i = 0; i < s->count; i++) live += s->slot[i]->refs != 0;
    return live;
}

void nvn_list_store_free(NvnListStore* s) {
    for (uint32_t i = 0; i < s->count; i++) {
        nvn_oplist_free(&s->slot[i]->list);
        free(s->slot[i]);
    }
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

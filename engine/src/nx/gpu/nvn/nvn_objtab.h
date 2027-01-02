/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#ifndef SNX_NVN_OBJTAB_H
#define SNX_NVN_OBJTAB_H
#include "nx/gpu/nvn/nvn_params.h"
#include "nx/thread_profile.h"
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

/* The host's records of the NVN objects, keyed by the guest address of the object (nvn-design.md, 2-1). The guest
   memory of an object is never written: the game allocates it, and the host keeps its own state here. The table does
   no locking; the owner serializes the calls. */

typedef enum {
    NVN_OBJ_NONE = 0, /* a removed record (kept so that a probe goes on past it) */
    NVN_OBJ_DEVICE,
    NVN_OBJ_DEVICE_BUILDER,
    NVN_OBJ_QUEUE,
    NVN_OBJ_QUEUE_BUILDER,
    NVN_OBJ_WINDOW,
    NVN_OBJ_WINDOW_BUILDER,
    NVN_OBJ_SYNC,
    NVN_OBJ_MEMORY_POOL,
    NVN_OBJ_MEMORY_POOL_BUILDER,
    NVN_OBJ_TEXTURE,
    NVN_OBJ_TEXTURE_BUILDER,
    NVN_OBJ_TEXTURE_VIEW,
    NVN_OBJ_TEXTURE_POOL,
    NVN_OBJ_SAMPLER_POOL,
    NVN_OBJ_SAMPLER_BUILDER,
    NVN_OBJ_SAMPLER,
    NVN_OBJ_BUFFER_BUILDER,
    NVN_OBJ_BUFFER,
    NVN_OBJ_COMMAND_BUFFER,
    NVN_OBJ_PROGRAM,
    NVN_OBJ_COLOR_STATE,
    NVN_OBJ_DEPTH_STENCIL_STATE,
    NVN_OBJ_BLEND_STATE,
    NVN_OBJ_POLYGON_STATE,
    NVN_OBJ_MULTISAMPLE_STATE,
    NVN_OBJ_CHANNEL_MASK_STATE,
    NVN_OBJ_VERTEX_ATTRIB_STATE,
    NVN_OBJ_VERTEX_STREAM_STATE,
    NVN_OBJ_EVENT_BUILDER,
    NVN_OBJ_EVENT,
    NVN_OBJ_KIND_COUNT
} NvnObjKind;

typedef struct {
    uint64_t addr;             /* the guest address; 0 marks an empty slot */
    uint32_t kind;             /* NvnObjKind */
    uint32_t generation;       /* changes each time a record is made for the address */
    uint32_t native_epoch;     /* a fresh non-zero value for each native init of the record */
    uint8_t native_finalized;  /* 1 when native_finalize ran or the record was removed */
    void* data;                /* the host state, zero filled at creation */
} NvnObj;

/* Tag bit of a wire texture generation that names a pinned record by native epoch. Real object generations and
   native epochs stay below this bit. */
#define NVN_PIN_GEN_BIT 0x80000000u

/* An immutable texture descriptor record keyed by (addr, generation, native_epoch). EndRecording pins the record
   for every unique texture bind of a baked list; QueueSubmit keeps one more ref through asagiri_submission_submit.
   The refcount is atomic and release needs no lock, so nvn_oplist_free and W29 drains may decrement it without
   objs_lock. A record is freed only when its last reference goes. */
typedef struct NvnPinnedTexture {
    uint64_t addr;
    uint32_t generation;
    uint32_t native_epoch;
    uint32_t refs;
    NvnTexture texture;
} NvnPinnedTexture;

static inline NvnPinnedTexture* nvn_pinned_texture_new(const NvnTexture* source, uint64_t addr, uint32_t generation,
                                                       uint32_t native_epoch) {
    NvnPinnedTexture* record = (NvnPinnedTexture*)calloc(1, sizeof *record);
    if (!record) return NULL;
    record->addr = addr;
    record->generation = generation;
    record->native_epoch = native_epoch;
    record->refs = 1u;
    if (source) record->texture = *source;
    return record;
}

static inline NvnPinnedTexture* nvn_pinned_texture_retain(NvnPinnedTexture* record) {
    if (record) __atomic_fetch_add(&record->refs, 1u, __ATOMIC_RELAXED);
    return record;
}

static inline void nvn_pinned_texture_release(NvnPinnedTexture* record) {
    if (record && __atomic_fetch_sub(&record->refs, 1u, __ATOMIC_ACQ_REL) == 1u) free(record);
}

/* Callbacks for indexes derived from the table. forget runs before a live record is replaced or removed. */
typedef void (*NvnObjTabForgetFn)(void* ctx, uint64_t addr, uint32_t kind, void* data);
typedef void (*NvnObjTabReleaseFn)(void* ctx);
typedef struct {
    void* ctx;
    NvnObjTabForgetFn forget;
    NvnObjTabReleaseFn release;
} NvnObjTabHooks;

#define NVN_OBJTAB_BUF_STRIPES 64u

typedef struct {
    NvnObj* slot;
    uint32_t capacity; /* a power of two, or 0 before the first record */
    uint32_t used;     /* slots with an address, removed ones included */
    uint32_t next_generation;
    uint32_t next_native_epoch; /* native epochs start at 1; 0 never names one */
    uint32_t epoch; /* bumped when record liveness, a generation or indexed data changes */
    uint64_t tex_epoch; /* atomic counter bumped on every NVN_OBJ_TEXTURE put/remove/reinit/finalize */
    uint64_t seq; /* even/odd seqlock bumped around any table or record mutation */
    uint64_t tex_seq; /* even/odd seqlock bumped around NVN_OBJ_TEXTURE mutations */
    uint64_t pool_seq; /* even/odd seqlock bumped around MEMORY_POOL / TEXTURE_POOL mutations */
    uint64_t buf_seq[NVN_OBJTAB_BUF_STRIPES]; /* striped even/odd seqlocks for BUFFER overwrite/finalize */
    uint32_t seq_depth;
    uint32_t tex_seq_depth;
    uint32_t pool_seq_depth;
    uint32_t buf_seq_depth[NVN_OBJTAB_BUF_STRIPES];
    NvnObjTabHooks hooks;
} NvnObjTab;

static inline uint32_t nvn_objtab_buf_stripe(uint64_t addr) {
    return (uint32_t)(((addr >> 4) * 2654435761u) & (NVN_OBJTAB_BUF_STRIPES - 1u));
}
static inline uint64_t nvn_objtab_tex_epoch(const NvnObjTab* t) {
    return t ? __atomic_load_n(&t->tex_epoch, __ATOMIC_ACQUIRE) + 1u : 1u;
}
/* Caller holds exclusive table lock. seq stays odd while any mutation is active. */
static inline void nvn_objtab_seq_begin(NvnObjTab* t) {
    if (t && !t->seq_depth++) __atomic_fetch_add(&t->seq, 1u, __ATOMIC_RELEASE);
}
static inline void nvn_objtab_seq_end(NvnObjTab* t) {
    if (t && !--t->seq_depth) __atomic_fetch_add(&t->seq, 1u, __ATOMIC_RELEASE);
}
static inline void nvn_objtab_tex_seq_begin(NvnObjTab* t) {
    if (t && !t->tex_seq_depth++) __atomic_fetch_add(&t->tex_seq, 1u, __ATOMIC_RELEASE);
}
static inline void nvn_objtab_tex_seq_end(NvnObjTab* t) {
    if (t && !--t->tex_seq_depth) __atomic_fetch_add(&t->tex_seq, 1u, __ATOMIC_RELEASE);
}
static inline void nvn_objtab_pool_seq_begin(NvnObjTab* t) {
    if (t && !t->pool_seq_depth++) __atomic_fetch_add(&t->pool_seq, 1u, __ATOMIC_RELEASE);
}
static inline void nvn_objtab_pool_seq_end(NvnObjTab* t) {
    if (t && !--t->pool_seq_depth) __atomic_fetch_add(&t->pool_seq, 1u, __ATOMIC_RELEASE);
}
static inline void nvn_objtab_buf_seq_begin(NvnObjTab* t, uint64_t addr) {
    if (!t) return;
    const uint32_t s = nvn_objtab_buf_stripe(addr);
    if (!t->buf_seq_depth[s]++) __atomic_fetch_add(&t->buf_seq[s], 1u, __ATOMIC_RELEASE);
}
static inline void nvn_objtab_buf_seq_end(NvnObjTab* t, uint64_t addr) {
    if (!t) return;
    const uint32_t s = nvn_objtab_buf_stripe(addr);
    if (!--t->buf_seq_depth[s]) __atomic_fetch_add(&t->buf_seq[s], 1u, __ATOMIC_RELEASE);
}
/* Non-zero even snapshot when quiescent; odd when an exclusive mutation is in progress. */
static inline uint64_t nvn_objtab_seq_read(const NvnObjTab* t) {
    return t ? __atomic_load_n(&t->seq, __ATOMIC_ACQUIRE) + 2u : 2u;
}
static inline uint64_t nvn_objtab_tex_seq_read(const NvnObjTab* t) {
    return t ? __atomic_load_n(&t->tex_seq, __ATOMIC_ACQUIRE) + 2u : 2u;
}
static inline uint64_t nvn_objtab_pool_seq_read(const NvnObjTab* t) {
    return t ? __atomic_load_n(&t->pool_seq, __ATOMIC_ACQUIRE) + 2u : 2u;
}
static inline uint64_t nvn_objtab_buf_seq_read(const NvnObjTab* t, uint64_t addr) {
    return t ? __atomic_load_n(&t->buf_seq[nvn_objtab_buf_stripe(addr)], __ATOMIC_ACQUIRE) + 2u : 2u;
}

void nvn_objtab_free(NvnObjTab* t); /* frees every record's data */
/* the live record at addr, or NULL (never for a removed one) */
NvnObj* nvn_objtab_find(const NvnObjTab* t, uint64_t addr);
/* a record for addr with size bytes of zeroed data, replacing a live or removed one. NULL when out of memory or when
   addr is 0. */
NvnObj* nvn_objtab_put(NvnObjTab* t, uint64_t addr, NvnObjKind kind, size_t size);
/* 1 if a live record was removed */
int nvn_objtab_remove(NvnObjTab* t, uint64_t addr);
/* 1 when addr still has the record that carried this generation (a recorded command names objects so) */
int nvn_objtab_valid(const NvnObjTab* t, uint64_t addr, uint32_t generation);
/* 1 when addr has a live record of this kind, not finalized, with this native epoch; epoch 0 never matches */
int nvn_objtab_native_valid(const NvnObjTab* t, uint64_t addr, NvnObjKind kind, uint32_t epoch);
/* 1 when a native bind buffer record is usable: table, resolved, live buffer at epoch, and live pool of pool_generation */
int nvn_objtab_native_bind_buffer_valid(const NvnObjTab* t, uint64_t buffer, uint32_t epoch, uint32_t resolved,
                                        uint64_t pool, uint32_t pool_generation);
/* 1 when a native bind texture record is usable: table, resolved, live texture at epoch, and a live memory pool of
   memory_pool_generation */
int nvn_objtab_native_bind_texture_valid(const NvnObjTab* t, uint64_t texture, uint32_t epoch, uint32_t resolved,
                                         uint64_t memory_pool, uint32_t memory_pool_generation);
/* 1 when a native descriptor pool is usable: table, nonzero epoch, live pool of kind at epoch, and a live memory
   pool of memory_pool_generation */
int nvn_objtab_native_descriptor_pool_valid(const NvnObjTab* t, uint64_t pool, NvnObjKind kind, uint32_t epoch,
                                            uint64_t memory_pool, uint32_t memory_pool_generation);
/* 1 when the live record at addr has this kind: gives it a fresh native epoch and clears native_finalized */
int nvn_objtab_native_reinit(NvnObjTab* t, uint64_t addr, NvnObjKind kind);
/* 1 when the live record at addr has this kind and was not finalized yet: marks it native_finalized */
int nvn_objtab_native_finalize(NvnObjTab* t, uint64_t addr, NvnObjKind kind);
uint32_t nvn_objtab_count(const NvnObjTab* t, NvnObjKind kind);
/* Caller holds objs_lock shared. Makes a new record with one ref from the live texture at addr that matches epoch
   and is not finalized, or NULL. On success *out_gen is its object generation. */
NvnPinnedTexture* nvn_objtab_pin_texture(const NvnObjTab* t, uint64_t addr, uint32_t epoch, uint32_t* out_gen);

/* Atomic 1 while an Asagiri instance is live and has not fallen back; 0 otherwise (including standalone tests). */
extern int g_nvn_asagiri_live;
/* Opt-in game-thread NVN timing counters, gated on SNX_ARCEUS_ASAGIRI_PROFILE=1 (zero-QPC TSC on x86_64). */
extern int g_nvn_gt_profile_on;
/* Unified diagnostic bitmask (W27-R3e) so native_call() collapses all profiling checks to one load. */
enum {
    NVN_DIAG_GT = 1u << 0,
    NVN_DIAG_W23 = 1u << 1,
    NVN_DIAG_MEASURE = 1u << 2,
    NVN_DIAG_P2 = 1u << 3,
};
extern uint32_t g_nvn_diag_any;
void nvn_diag_set_bit(uint32_t bit, int on);
enum {
    NVN_GT_CAT_OTHER = 0,
    NVN_GT_CAT_BUF = 1,
    NVN_GT_CAT_TEX = 2,
    NVN_GT_CAT_PROG = 3,
    NVN_GT_CAT_STATE = 4,
    NVN_GT_CAT_DRAW = 5,
    NVN_GT_CAT_CALL = 6,
    NVN_GT_CAT_COPY = 7,
    NVN_GT_CAT_CTRL = 8,
    NVN_GT_CAT_SYNC = 9,
    NVN_GT_CAT_COUNT = 10,
};
typedef struct {
    ThreadProfile kernel;
    uint64_t slot_ns[PROF_THREADS][4], one, multi, drop_ns, publish_ns;
    uint64_t pre_ns, bake_ns, store_ns, borrow_ns;
    uint64_t nvn_n[PROF_THREADS], nvn_ns[PROF_THREADS], cat_n[NVN_GT_CAT_COUNT], end_n;
    uint64_t ex_n, ex_ns, sh_ns, tx_n, tx_bytes, tx_ns;
    uint64_t cmd_ns, end_ns, state_ns, calls;
    uint64_t cmd_buf_ns, cmd_tex_ns, cmd_prog_ns, cmd_state_ns, cmd_draw_ns;
    uint64_t cmd_call_ns, cmd_copy_ns, cmd_ctrl_ns, cmd_sync_ns, cmd_other_ns;
    uint64_t svc_calls, svc_spin_hits, svc_sleeps, svc_unlocks, svc_lock_ns;
    uint64_t svc_cv_waits, svc_cv_signals, svc_cv_wait_ns;
    uint64_t svc_sleep_spin_hits, svc_main_cv_waits, svc_main_cv_wait_ns, svc_main_lk_ns;
    uint64_t svc_addr_waits, svc_addr_signals, svc_addr_ns;
    uint64_t core_waits, core_spin_hits, core_wait_ns;
} NvnGtProfile;
static inline uint64_t nvn_gt_ticks_now(void) {
#if defined(__x86_64__) || defined(_M_X64)
    return __builtin_ia32_rdtsc();
#else
    return 0;
#endif
}
void nvn_gt_profile_register_threads(int (*slot)(void), void (*take)(ThreadProfile*));
void nvn_gt_handler_ticks(uint64_t ticks);
enum { GT_EX, GT_SHARED, GT_DROP, GT_PUBLISH };
enum { GT_CALL, GT_STATE, GT_CTRL, GT_END };
void nvn_gt_list_ticks(int kind, uint64_t ticks);
void nvn_gt_register_cached(int (*cached)(void));
void nvn_gt_reset_threads(void);
void nvn_gt_count_handles(uint32_t count);
void nvn_gt_end_parts(uint64_t pre, uint64_t bake, uint64_t store, uint64_t borrow);
void nvn_gt_texel_ticks(uint64_t count, uint64_t bytes, uint64_t ticks);
void nvn_gt_profile_register_svc(void (*set_fn)(int), void (*take_fn)(uint64_t out[18]));
void nvn_gt_profile_set(int on, uint64_t now_ns);
void nvn_gt_profile_take(NvnGtProfile* out, uint64_t now_ns);
void nvn_gt_profile_add_cmd_ticks(uint64_t ticks);
void nvn_gt_profile_add_cmd_cat_ticks(uint8_t cat, uint64_t ticks);
void nvn_gt_profile_add_end_ticks(uint64_t ticks);
void nvn_gt_profile_add_state_ticks(uint64_t ticks);
void nvn_gt_profile_add_call(void);

#endif

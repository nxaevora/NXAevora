/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#include "nx/w23.h"
WDiag* w_gpu;
#include "nx/gpu/nvn/nvn_objtab.h"
#include <stdlib.h>

#define OBJTAB_MIN_CAPACITY 256u
#define OBJTAB_MAX_LOAD_NUM 3u /* grow when used slots pass 3/4 of the capacity */
#define OBJTAB_MAX_LOAD_DEN 4u
#define OBJTAB_GEN_MAX (NVN_PIN_GEN_BIT - 1u) /* the pin tag bit stays clear of real generations and epochs */

static uint32_t hash_addr(uint64_t addr, uint32_t mask) {
    return (uint32_t)(((addr >> 2) * 0x9E3779B97F4A7C15ull) >> 32) & mask;
}

/* the slot that holds addr (live or removed), or NULL */
static NvnObj* probe(const NvnObjTab* t, uint64_t addr) {
    if (!t->capacity) return NULL;
    uint32_t mask = t->capacity - 1;
    for (uint32_t n = 0, i = hash_addr(addr, mask); n < t->capacity; n++, i = (i + 1) & mask) {
        if (t->slot[i].addr == addr) return &t->slot[i];
        if (!t->slot[i].addr) return NULL;
    }
    return NULL;
}

/* rebuilds the table with room for more records; removed ones are dropped. 0 when out of memory */
static int grow(NvnObjTab* t) {
    uint32_t live = 0, cap = t->capacity ? t->capacity : OBJTAB_MIN_CAPACITY;
    for (uint32_t i = 0; i < t->capacity; i++) live += t->slot[i].addr && t->slot[i].kind != NVN_OBJ_NONE;
    while (live + 1 > cap / 2) cap *= 2; /* at most half full after the rebuild */
    NvnObj* fresh = calloc(cap, sizeof *fresh);
    if (!fresh) return 0;
    for (uint32_t i = 0; i < t->capacity; i++) {
        NvnObj* o = &t->slot[i];
        if (!o->addr) continue;
        if (o->kind == NVN_OBJ_NONE) continue; /* its data was freed at the removal */
        uint32_t mask = cap - 1, j = hash_addr(o->addr, mask);
        while (fresh[j].addr) j = (j + 1) & mask;
        fresh[j] = *o;
    }
    free(t->slot);
    t->slot = fresh;
    t->capacity = cap;
    t->used = live;
    return 1;
}

static int kind_touches_pool(uint32_t kind) {
    return kind == (uint32_t)NVN_OBJ_MEMORY_POOL || kind == (uint32_t)NVN_OBJ_TEXTURE_POOL;
}

void nvn_objtab_free(NvnObjTab* t) {
    nvn_objtab_seq_begin(t);
    nvn_objtab_tex_seq_begin(t);
    nvn_objtab_pool_seq_begin(t);
    for (uint32_t s = 0; s < NVN_OBJTAB_BUF_STRIPES; s++)
        if (!t->buf_seq_depth[s]++) __atomic_fetch_add(&t->buf_seq[s], 1u, __ATOMIC_RELEASE);
    if (t->hooks.release) t->hooks.release(t->hooks.ctx);
    for (uint32_t i = 0; i < t->capacity; i++) free(t->slot[i].data);
    free(t->slot);
    t->slot = NULL;
    t->capacity = t->used = 0;
    __atomic_fetch_add(&t->epoch, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&t->tex_epoch, 1u, __ATOMIC_RELEASE);
    for (uint32_t s = 0; s < NVN_OBJTAB_BUF_STRIPES; s++)
        if (!--t->buf_seq_depth[s]) __atomic_fetch_add(&t->buf_seq[s], 1u, __ATOMIC_RELEASE);
    nvn_objtab_pool_seq_end(t);
    nvn_objtab_tex_seq_end(t);
    nvn_objtab_seq_end(t);
}

NvnObj* nvn_objtab_find(const NvnObjTab* t, uint64_t addr) {
    NvnObj* o = addr ? probe(t, addr) : NULL;
    return o && o->kind != NVN_OBJ_NONE ? o : NULL;
}

/* a fresh non-zero object generation in [1, 0x7FFFFFFF]; the pin tag bit is never set */
static uint32_t take_generation(NvnObjTab* t) {
    if (t->next_generation >= OBJTAB_GEN_MAX) t->next_generation = 1;
    else t->next_generation++;
    return t->next_generation;
}

/* a fresh non-zero native epoch in [1, 0x7FFFFFFF]; the pin tag bit is never set */
static uint32_t take_native_epoch(NvnObjTab* t) {
    if (t->next_native_epoch >= OBJTAB_GEN_MAX) t->next_native_epoch = 1;
    else t->next_native_epoch++;
    return t->next_native_epoch;
}

NvnObj* nvn_objtab_put(NvnObjTab* t, uint64_t addr, NvnObjKind kind, size_t size) {
    if (!addr || kind == NVN_OBJ_NONE) return NULL;
    void* data = calloc(1, size ? size : 1);
    if (!data) return NULL;
    nvn_objtab_seq_begin(t);
    NvnObj* o = probe(t, addr);
    if (!o) {
        if (!t->capacity || (t->used + 1) * OBJTAB_MAX_LOAD_DEN > t->capacity * OBJTAB_MAX_LOAD_NUM) {
            if (!grow(t)) {
                nvn_objtab_seq_end(t);
                free(data);
                return NULL;
            }
        }
        uint32_t mask = t->capacity - 1, i = hash_addr(addr, mask);
        while (t->slot[i].addr) i = (i + 1) & mask;
        o = &t->slot[i];
        o->addr = addr;
        t->used++;
    }
    const uint32_t prev_kind = o->kind;
    const int touch_tex = prev_kind == NVN_OBJ_TEXTURE || kind == NVN_OBJ_TEXTURE;
    const int touch_pool = kind_touches_pool(prev_kind) || kind_touches_pool((uint32_t)kind);
    const int touch_buf = prev_kind == NVN_OBJ_BUFFER;
    if (touch_tex) nvn_objtab_tex_seq_begin(t);
    if (touch_pool) nvn_objtab_pool_seq_begin(t);
    if (touch_buf) nvn_objtab_buf_seq_begin(t, addr);
    if (prev_kind != NVN_OBJ_NONE && t->hooks.forget) t->hooks.forget(t->hooks.ctx, addr, prev_kind, o->data);
    free(o->data);
    o->data = data;
    o->kind = kind;
    o->generation = take_generation(t);
    o->native_epoch = take_native_epoch(t);
    o->native_finalized = 0;
    __atomic_fetch_add(&t->epoch, 1u, __ATOMIC_RELAXED);
    if (touch_buf) nvn_objtab_buf_seq_end(t, addr);
    if (touch_pool) nvn_objtab_pool_seq_end(t);
    if (touch_tex) {
        __atomic_fetch_add(&t->tex_epoch, 1u, __ATOMIC_RELEASE);
        nvn_objtab_tex_seq_end(t);
    }
    nvn_objtab_seq_end(t);
    return o;
}

int nvn_objtab_remove(NvnObjTab* t, uint64_t addr) {
    NvnObj* o = nvn_objtab_find(t, addr);
    if (!o) return 0;
    const uint32_t prev_kind = o->kind;
    const int touch_tex = prev_kind == NVN_OBJ_TEXTURE;
    const int touch_pool = kind_touches_pool(prev_kind);
    const int touch_buf = prev_kind == NVN_OBJ_BUFFER;
    nvn_objtab_seq_begin(t);
    if (touch_tex) nvn_objtab_tex_seq_begin(t);
    if (touch_pool) nvn_objtab_pool_seq_begin(t);
    if (touch_buf) nvn_objtab_buf_seq_begin(t, addr);
    if (t->hooks.forget) t->hooks.forget(t->hooks.ctx, addr, prev_kind, o->data);
    free(o->data);
    o->data = NULL;
    o->kind = NVN_OBJ_NONE;
    o->native_finalized = 1;
    o->generation = take_generation(t); /* a recorded handle to the removed record no longer matches */
    __atomic_fetch_add(&t->epoch, 1u, __ATOMIC_RELAXED);
    if (touch_buf) nvn_objtab_buf_seq_end(t, addr);
    if (touch_pool) nvn_objtab_pool_seq_end(t);
    if (touch_tex) {
        __atomic_fetch_add(&t->tex_epoch, 1u, __ATOMIC_RELEASE);
        nvn_objtab_tex_seq_end(t);
    }
    nvn_objtab_seq_end(t);
    return 1;
}

int nvn_objtab_valid(const NvnObjTab* t, uint64_t addr, uint32_t generation) {
    NvnObj* o = nvn_objtab_find(t, addr);
    return o && o->generation == generation;
}

int nvn_objtab_native_valid(const NvnObjTab* t, uint64_t addr, NvnObjKind kind, uint32_t epoch) {
    if (!epoch) return 0;
    NvnObj* o = nvn_objtab_find(t, addr);
    return o && o->kind == (uint32_t)kind && !o->native_finalized && o->native_epoch == epoch;
}

/* 1 when memory_pool names a live memory pool record of this generation with data */
static int objtab_memory_pool_live(const NvnObjTab* t, uint64_t memory_pool, uint32_t memory_pool_generation) {
    if (!memory_pool_generation) return 0;
    const NvnObj* mp = nvn_objtab_find(t, memory_pool);
    return mp && mp->kind == (uint32_t)NVN_OBJ_MEMORY_POOL && mp->generation == memory_pool_generation &&
           mp->data != NULL;
}

int nvn_objtab_native_bind_buffer_valid(const NvnObjTab* t, uint64_t buffer, uint32_t epoch, uint32_t resolved,
                                        uint64_t pool, uint32_t pool_generation) {
    if (!t || !resolved || !nvn_objtab_native_valid(t, buffer, NVN_OBJ_BUFFER, epoch)) return 0;
    const NvnObj* p = nvn_objtab_find(t, pool);
    return p && p->kind == (uint32_t)NVN_OBJ_MEMORY_POOL && p->generation == pool_generation && p->data != NULL;
}

int nvn_objtab_native_bind_texture_valid(const NvnObjTab* t, uint64_t texture, uint32_t epoch, uint32_t resolved,
                                         uint64_t memory_pool, uint32_t memory_pool_generation) {
    if (!t || !resolved || !nvn_objtab_native_valid(t, texture, NVN_OBJ_TEXTURE, epoch)) return 0;
    return objtab_memory_pool_live(t, memory_pool, memory_pool_generation);
}

int nvn_objtab_native_descriptor_pool_valid(const NvnObjTab* t, uint64_t pool, NvnObjKind kind, uint32_t epoch,
                                            uint64_t memory_pool, uint32_t memory_pool_generation) {
    if (!t || !epoch || !nvn_objtab_native_valid(t, pool, kind, epoch)) return 0;
    return objtab_memory_pool_live(t, memory_pool, memory_pool_generation);
}

int nvn_objtab_native_reinit(NvnObjTab* t, uint64_t addr, NvnObjKind kind) {
    NvnObj* o = nvn_objtab_find(t, addr);
    if (!o || o->kind != (uint32_t)kind) return 0;
    const int touch_tex = kind == NVN_OBJ_TEXTURE;
    const int touch_pool = kind_touches_pool((uint32_t)kind);
    const int touch_buf = kind == NVN_OBJ_BUFFER;
    nvn_objtab_seq_begin(t);
    if (touch_tex) nvn_objtab_tex_seq_begin(t);
    if (touch_pool) nvn_objtab_pool_seq_begin(t);
    if (touch_buf) nvn_objtab_buf_seq_begin(t, addr);
    o->native_epoch = take_native_epoch(t);
    o->native_finalized = 0;
    __atomic_fetch_add(&t->epoch, 1u, __ATOMIC_RELAXED);
    if (touch_buf) nvn_objtab_buf_seq_end(t, addr);
    if (touch_pool) nvn_objtab_pool_seq_end(t);
    if (touch_tex) {
        __atomic_fetch_add(&t->tex_epoch, 1u, __ATOMIC_RELEASE);
        nvn_objtab_tex_seq_end(t);
    }
    nvn_objtab_seq_end(t);
    return 1;
}

int nvn_objtab_native_finalize(NvnObjTab* t, uint64_t addr, NvnObjKind kind) {
    NvnObj* o = nvn_objtab_find(t, addr);
    if (!o || o->kind != (uint32_t)kind || o->native_finalized) return 0;
    const int touch_tex = kind == NVN_OBJ_TEXTURE;
    const int touch_pool = kind_touches_pool((uint32_t)kind);
    const int touch_buf = kind == NVN_OBJ_BUFFER;
    nvn_objtab_seq_begin(t);
    if (touch_tex) nvn_objtab_tex_seq_begin(t);
    if (touch_pool) nvn_objtab_pool_seq_begin(t);
    if (touch_buf) nvn_objtab_buf_seq_begin(t, addr);
    o->native_finalized = 1;
    __atomic_fetch_add(&t->epoch, 1u, __ATOMIC_RELAXED);
    if (touch_buf) nvn_objtab_buf_seq_end(t, addr);
    if (touch_pool) nvn_objtab_pool_seq_end(t);
    if (touch_tex) {
        __atomic_fetch_add(&t->tex_epoch, 1u, __ATOMIC_RELEASE);
        nvn_objtab_tex_seq_end(t);
    }
    nvn_objtab_seq_end(t);
    return 1;
}

uint32_t nvn_objtab_count(const NvnObjTab* t, NvnObjKind kind) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < t->capacity; i++) n += t->slot[i].addr && t->slot[i].kind == (uint32_t)kind;
    return n;
}

NvnPinnedTexture* nvn_objtab_pin_texture(const NvnObjTab* t, uint64_t addr, uint32_t epoch, uint32_t* out_gen) {
    if (!t || !epoch || !addr) return NULL;
    const NvnObj* o = nvn_objtab_find(t, addr);
    if (!o || o->kind != (uint32_t)NVN_OBJ_TEXTURE || !o->data || o->native_finalized || o->native_epoch != epoch ||
        !o->generation)
        return NULL;
    NvnPinnedTexture* record = nvn_pinned_texture_new((const NvnTexture*)o->data, addr, o->generation, epoch);
    if (!record) return NULL;
    if (out_gen) *out_gen = o->generation;
    return record;
}

int g_nvn_asagiri_live, g_nvn_gt_profile_on;
uint32_t g_nvn_diag_any;
void nvn_diag_set_bit(uint32_t bit, int on) {
    if (on) __atomic_fetch_or(&g_nvn_diag_any, bit, __ATOMIC_RELEASE);
    else __atomic_fetch_and(&g_nvn_diag_any, ~bit, __ATOMIC_RELEASE);
}
static uint64_t g_nvn_gt_cmd_ticks, g_nvn_gt_end_ticks, g_nvn_gt_state_ticks, g_nvn_gt_calls;
static uint64_t g_nvn_gt_cmd_cat_ticks[NVN_GT_CAT_COUNT];
typedef struct {
    uint64_t n, ticks, category[4], pad[2];
} HandlerTimes;
static _Alignas(64) HandlerTimes handler[PROF_THREADS];
static uint64_t cat_n[NVN_GT_CAT_COUNT], end_n, one, multi, drop_ticks, publish_ticks;
static uint64_t pre_ticks, bake_ticks, store_ticks, borrow_ticks;
static int (*cached_slot)(void);
void nvn_gt_register_cached(int (*cached)(void)) { cached_slot = cached; }

static HandlerTimes* handler_for(int (*slot)(void)) {
    const int i = slot ? slot() : -1;
    return &handler[i >= 0 && i < PROF_THREADS ? i : PROF_UNKNOWN];
}

static void command_ticks(int cat, uint64_t ticks) {
    __atomic_fetch_add(&handler_for(cached_slot)->category[cat], ticks, __ATOMIC_RELAXED);
}

void nvn_gt_count_handles(uint32_t count) {
    if ((int32_t)count > 0) __atomic_fetch_add(count == 1 ? &one : &multi, 1, __ATOMIC_RELAXED);
}

void nvn_gt_end_parts(uint64_t pre, uint64_t bake, uint64_t store, uint64_t borrow) {
    __atomic_fetch_add(&pre_ticks, pre, __ATOMIC_RELAXED);
    __atomic_fetch_add(&bake_ticks, bake, __ATOMIC_RELAXED);
    __atomic_fetch_add(&store_ticks, store, __ATOMIC_RELAXED);
    __atomic_fetch_add(&borrow_ticks, borrow, __ATOMIC_RELAXED);
}
static uint64_t ex_n, ex_ticks, sh_ticks, tx_n, tx_bytes, tx_ticks;
static int (*thread_slot)(void);
static void (*take_threads)(ThreadProfile*);

void nvn_gt_profile_register_threads(int (*slot)(void), void (*take)(ThreadProfile*)) {
    thread_slot = slot;
    take_threads = take;
}

void nvn_gt_handler_ticks(uint64_t ticks) {
    HandlerTimes* p = handler_for(thread_slot);
    __atomic_fetch_add(&p->n, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&p->ticks, ticks, __ATOMIC_RELAXED);
}

void nvn_gt_list_ticks(int kind, uint64_t ticks) {
    if (kind != GT_SHARED) __atomic_fetch_add(&ex_n, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(kind == GT_SHARED ? &sh_ticks : &ex_ticks, ticks, __ATOMIC_RELAXED);
    if (kind == GT_DROP) __atomic_fetch_add(&drop_ticks, ticks, __ATOMIC_RELAXED);
    if (kind == GT_PUBLISH) __atomic_fetch_add(&publish_ticks, ticks, __ATOMIC_RELAXED);
}

void nvn_gt_texel_ticks(uint64_t count, uint64_t bytes, uint64_t ticks) {
    __atomic_fetch_add(&tx_n, count, __ATOMIC_RELAXED);
    __atomic_fetch_add(&tx_bytes, bytes, __ATOMIC_RELAXED);
    __atomic_fetch_add(&tx_ticks, ticks, __ATOMIC_RELAXED);
}

static int discard_uncalibrated;
static uint64_t g_nvn_gt_cal_ns, g_nvn_gt_cal_tsc;
static void (*g_nvn_svc_profile_set)(int);
static void (*g_nvn_svc_profile_take)(uint64_t out[18]);

void nvn_gt_profile_register_svc(void (*set_fn)(int), void (*take_fn)(uint64_t out[18])) {
    g_nvn_svc_profile_set = set_fn;
    g_nvn_svc_profile_take = take_fn;
}

static uint64_t gt_ticks_to_ns(uint64_t ticks, uint64_t dt_ns, uint64_t dt_tsc) {
#if defined(__x86_64__) || defined(_M_X64)
    if (!ticks) return 0;
    if (dt_ns > 0 && dt_tsc > 0) {
        const uint64_t ns = (uint64_t)((double)ticks * ((double)dt_ns / (double)dt_tsc));
        return ns ? ns : 1u;
    }
    return (ticks + 2u) / 3u;
#else
    (void)dt_ns;
    (void)dt_tsc;
    return ticks;
#endif
}

static void gt_take_extra(NvnGtProfile* out, uint64_t dt_ns, uint64_t dt_tsc) {
#define TAKE(x) __atomic_exchange_n(&(x), 0, __ATOMIC_RELAXED)
#define TIME(x) gt_ticks_to_ns(TAKE(x), dt_ns, dt_tsc)
    for (int i = 0; i < PROF_THREADS; i++) {
        out->nvn_n[i] = TAKE(handler[i].n);
        out->nvn_ns[i] = TIME(handler[i].ticks);
        for (int j = 0; j < 4; ++j) out->slot_ns[i][j] = TIME(handler[i].category[j]);
    }
    out->one = TAKE(one);
    out->multi = TAKE(multi);
    out->drop_ns = TIME(drop_ticks);
    out->publish_ns = TIME(publish_ticks);
    out->pre_ns = TIME(pre_ticks);
    out->bake_ns = TIME(bake_ticks);
    out->store_ns = TIME(store_ticks);
    out->borrow_ns = TIME(borrow_ticks);
    for (int i = 0; i < NVN_GT_CAT_COUNT; i++) out->cat_n[i] = TAKE(cat_n[i]);
    out->end_n = TAKE(end_n);
    out->ex_n = TAKE(ex_n);
    out->ex_ns = TIME(ex_ticks);
    out->sh_ns = TIME(sh_ticks);
    out->tx_n = TAKE(tx_n);
    out->tx_bytes = TAKE(tx_bytes);
    out->tx_ns = TIME(tx_ticks);
#undef TIME
#undef TAKE
}

/* Quiescent restore only. Discard all counters while the old labels are still installed. */
void nvn_gt_reset_threads(void) {
    NvnGtProfile discard;
    nvn_gt_profile_take(&discard, g_nvn_gt_cal_ns);
    g_nvn_gt_cal_ns = g_nvn_gt_cal_tsc = 0;
    discard_uncalibrated = W_LOAD(g_nvn_gt_profile_on);
}

void nvn_gt_profile_set(int on, uint64_t now_ns) {
    __atomic_store_n(&g_nvn_gt_profile_on, on ? 1 : 0, __ATOMIC_RELEASE);
    nvn_diag_set_bit(NVN_DIAG_GT, on);
    discard_uncalibrated = 0;
    if (!on && w_gpu) {
        __atomic_store_n(&w_gpu->on, 0, __ATOMIC_RELAXED);
        nvn_diag_set_bit(NVN_DIAG_W23, 0);
    }
    if (g_nvn_svc_profile_set) g_nvn_svc_profile_set(on ? 1 : 0);
    g_nvn_gt_cal_ns = now_ns;
    g_nvn_gt_cal_tsc = on ? nvn_gt_ticks_now() : 0;
    if (!on) {
        NvnGtProfile discard;
        gt_take_extra(&discard, 0, 0);
        __atomic_store_n(&g_nvn_gt_cmd_ticks, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&g_nvn_gt_end_ticks, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&g_nvn_gt_state_ticks, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&g_nvn_gt_calls, 0, __ATOMIC_RELAXED);
        for (int i = 0; i < NVN_GT_CAT_COUNT; i++)
            __atomic_store_n(&g_nvn_gt_cmd_cat_ticks[i], 0, __ATOMIC_RELAXED);
    }
}
void nvn_gt_profile_take(NvnGtProfile* out, uint64_t now_ns) {
    if (!out) return;
    const uint64_t now_tsc = __atomic_load_n(&g_nvn_gt_profile_on, __ATOMIC_RELAXED) ? nvn_gt_ticks_now() : 0;
    const uint64_t dt_ns = now_ns > g_nvn_gt_cal_ns ? now_ns - g_nvn_gt_cal_ns : 0;
    const uint64_t dt_tsc = now_tsc > g_nvn_gt_cal_tsc ? now_tsc - g_nvn_gt_cal_tsc : 0;
    g_nvn_gt_cal_ns = now_ns;
    g_nvn_gt_cal_tsc = now_tsc;
    gt_take_extra(out, dt_ns, dt_tsc);
    if (take_threads) take_threads(&out->kernel);
    else out->kernel = (ThreadProfile){0};
    out->cmd_ns = gt_ticks_to_ns(__atomic_exchange_n(&g_nvn_gt_cmd_ticks, 0, __ATOMIC_RELAXED), dt_ns, dt_tsc);
    out->end_ns = gt_ticks_to_ns(__atomic_exchange_n(&g_nvn_gt_end_ticks, 0, __ATOMIC_RELAXED), dt_ns, dt_tsc);
    out->state_ns = gt_ticks_to_ns(__atomic_exchange_n(&g_nvn_gt_state_ticks, 0, __ATOMIC_RELAXED), dt_ns, dt_tsc);
    out->calls = __atomic_exchange_n(&g_nvn_gt_calls, 0, __ATOMIC_RELAXED);
    out->cmd_other_ns = gt_ticks_to_ns(
        __atomic_exchange_n(&g_nvn_gt_cmd_cat_ticks[NVN_GT_CAT_OTHER], 0, __ATOMIC_RELAXED), dt_ns, dt_tsc);
    out->cmd_buf_ns =
        gt_ticks_to_ns(__atomic_exchange_n(&g_nvn_gt_cmd_cat_ticks[NVN_GT_CAT_BUF], 0, __ATOMIC_RELAXED), dt_ns, dt_tsc);
    out->cmd_tex_ns =
        gt_ticks_to_ns(__atomic_exchange_n(&g_nvn_gt_cmd_cat_ticks[NVN_GT_CAT_TEX], 0, __ATOMIC_RELAXED), dt_ns, dt_tsc);
    out->cmd_prog_ns =
        gt_ticks_to_ns(__atomic_exchange_n(&g_nvn_gt_cmd_cat_ticks[NVN_GT_CAT_PROG], 0, __ATOMIC_RELAXED), dt_ns, dt_tsc);
    out->cmd_state_ns = gt_ticks_to_ns(
        __atomic_exchange_n(&g_nvn_gt_cmd_cat_ticks[NVN_GT_CAT_STATE], 0, __ATOMIC_RELAXED), dt_ns, dt_tsc);
    out->cmd_draw_ns =
        gt_ticks_to_ns(__atomic_exchange_n(&g_nvn_gt_cmd_cat_ticks[NVN_GT_CAT_DRAW], 0, __ATOMIC_RELAXED), dt_ns, dt_tsc);
    out->cmd_call_ns = gt_ticks_to_ns(
        __atomic_exchange_n(&g_nvn_gt_cmd_cat_ticks[NVN_GT_CAT_CALL], 0, __ATOMIC_RELAXED), dt_ns, dt_tsc);
    out->cmd_copy_ns = gt_ticks_to_ns(
        __atomic_exchange_n(&g_nvn_gt_cmd_cat_ticks[NVN_GT_CAT_COPY], 0, __ATOMIC_RELAXED), dt_ns, dt_tsc);
    out->cmd_ctrl_ns = gt_ticks_to_ns(
        __atomic_exchange_n(&g_nvn_gt_cmd_cat_ticks[NVN_GT_CAT_CTRL], 0, __ATOMIC_RELAXED), dt_ns, dt_tsc);
    out->cmd_sync_ns = gt_ticks_to_ns(
        __atomic_exchange_n(&g_nvn_gt_cmd_cat_ticks[NVN_GT_CAT_SYNC], 0, __ATOMIC_RELAXED), dt_ns, dt_tsc);
    uint64_t svc[18] = {0};
    if (g_nvn_svc_profile_take) g_nvn_svc_profile_take(svc);
    out->svc_calls = svc[0];
    out->svc_spin_hits = svc[1];
    out->svc_sleeps = svc[2];
    out->svc_unlocks = svc[3];
    out->svc_lock_ns = svc[4];
    out->svc_cv_waits = svc[5];
    out->svc_cv_signals = svc[6];
    out->svc_cv_wait_ns = svc[7];
    out->svc_sleep_spin_hits = svc[8];
    out->svc_main_cv_waits = svc[9];
    out->svc_main_cv_wait_ns = svc[10];
    out->svc_main_lk_ns = svc[11];
    out->svc_addr_waits = svc[12];
    out->svc_addr_signals = svc[13];
    out->svc_addr_ns = svc[14];
    out->core_waits = svc[15];
    out->core_spin_hits = svc[16];
    out->core_wait_ns = svc[17];
    if (discard_uncalibrated) {
        *out = (NvnGtProfile){0};
        discard_uncalibrated = 0;
    }
}
void nvn_gt_profile_add_cmd_ticks(uint64_t ticks) {
    __atomic_fetch_add(&g_nvn_gt_cmd_ticks, ticks, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_nvn_gt_cmd_cat_ticks[NVN_GT_CAT_OTHER], ticks, __ATOMIC_RELAXED);
}
void nvn_gt_profile_add_cmd_cat_ticks(uint8_t cat, uint64_t ticks) {
    if (cat == NVN_GT_CAT_CALL) command_ticks(GT_CALL, ticks);
    if (cat == NVN_GT_CAT_STATE) command_ticks(GT_STATE, ticks);
    if (cat == NVN_GT_CAT_CTRL) command_ticks(GT_CTRL, ticks);
    __atomic_fetch_add(&g_nvn_gt_cmd_ticks, ticks, __ATOMIC_RELAXED);
    __atomic_fetch_add(&cat_n[cat < NVN_GT_CAT_COUNT ? cat : 0u], 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_nvn_gt_cmd_cat_ticks[cat < NVN_GT_CAT_COUNT ? cat : 0u], ticks, __ATOMIC_RELAXED);
}
void nvn_gt_profile_add_end_ticks(uint64_t ticks) {
    command_ticks(GT_END, ticks);
    __atomic_fetch_add(&end_n, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_nvn_gt_end_ticks, ticks, __ATOMIC_RELAXED);
}
void nvn_gt_profile_add_state_ticks(uint64_t ticks) {
    __atomic_fetch_add(&g_nvn_gt_state_ticks, ticks, __ATOMIC_RELAXED);
}
void nvn_gt_profile_add_call(void) { __atomic_fetch_add(&g_nvn_gt_calls, 1u, __ATOMIC_RELAXED); }

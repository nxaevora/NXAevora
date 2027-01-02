/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Asagiri renderer instance: created at the end of vkr_start and destroyed at exit, and the engine side of the
   frame submission path. The remaining callbacks are stubs until later units. */
#include "nx/gpu/nvn/nvn_asagiri.h"

int g_nvn_texel_defer;

#if defined(SNX_HAVE_ASAGIRI) && SNX_HAVE_ASAGIRI
#include <asagiri/asagiri.h>
#if ASAGIRI_INTERFACE_VERSION != 4u && ASAGIRI_INTERFACE_VERSION != 5u && ASAGIRI_INTERFACE_VERSION != 6u
#error "The Asagiri bridge requires interface V4, V5 or V6"
#endif
#include "nx/gpu/nvn/nvn_list_profile.h"
#include "nx/w25.h"
#include "nx/w26_mode.h"
#include "nx/w26_bridge.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "nx/gpu/gpu.h"
#include "nx/gpu/nvn/nvn_native.h"
#include "nx/gpu/vk/asagiri_effects.h"
#include "nx/gpu/vk/vfog.h"
#include "nx/gpu/vk/vfog_math.h"
#include "nx/gpu/vk/vk.h"
#include "nx/gpu/nvn/asagiri_memory.h"
#include "nx/hle/services/nvdrv.h"
#include "nx/memory/own.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"

#ifndef SNX_ASAGIRI_TYPED_BINDS
#define SNX_ASAGIRI_TYPED_BINDS 0
#endif

extern int g_nvn_asagiri_native; /* defined in nvn_cmdlist.c, set from SNX_ARCEUS_ASAGIRI_NATIVE */

/* Overridable so the timeout test does not wait the full bound. */
#ifndef NVN_ASAGIRI_SHUTDOWN_WAIT_LIMIT
#define NVN_ASAGIRI_SHUTDOWN_WAIT_LIMIT 10000
#endif
#ifndef NVN_ASAGIRI_SHUTDOWN_WAIT_MS
#define NVN_ASAGIRI_SHUTDOWN_WAIT_MS 1
#endif
#ifndef NVN_ASAGIRI_SHUTDOWN_WAIT_NS
#define NVN_ASAGIRI_SHUTDOWN_WAIT_NS 100000
#endif

#define ASAGIRI_SWIZZLE_COUNT 4u
#define ASAGIRI_PROGRAM_STAGE_SLOTS 6u
#define ASAGIRI_COMPUTE_BLOCK_AXES 3u
#define ASAGIRI_RESERVED_BYTES 3u
#define NVN_ASAGIRI_MAX_ANISOTROPY 16u
/* SH_CODE of vk/pipeline.c: the code window that one shader translation reads. */
#define ASAGIRI_SHADER_CODE_BYTES 0x20000u
#define ASAGIRI_SHADER_CS_CODE_BYTES    0x10000u
#define ASAGIRI_SHADER_CS_PREFIX_BYTES  80u
#define ASAGIRI_SHADER_CS_HEADER_OFFSET 0x100u
#define ASAGIRI_SHADER_CS_HEADER_MAGIC  0x12345679u
#define ASAGIRI_SHADER_CS_DECLARED_MIN  0x80u
#define ASAGIRI_SHADER_CS_DECLARED_MASK 7u
#define ASAGIRI_SHADER_CODE_BUF_BYTES   (ASAGIRI_SHADER_CODE_BYTES + ASAGIRI_SHADER_CS_PREFIX_BYTES)
#define ASAGIRI_SHADER_CODE_POOL_MAX    2u
#define ASAGIRI_SHADER_CBUF_SLOTS 18u
#define ASAGIRI_SHADER_GBUF_SLOTS 16u
#define ASAGIRI_SHADER_IMAGE_SLOTS 8u
/* Above the sum of all entry sources: 18 CB, 16 SSBO, 64 TEX, 8 IMG and 4 AUX. */
#define ASAGIRI_BINDING_ENTRY_MAX 128u
#define ASAGIRI_STAGE_INVALID (-1)

/* Object descriptor and binding layout types are defined in <asagiri/asagiri.h> (interfaces v4 and v5). */

_Static_assert(sizeof(asagiri_texture_desc) == 120u && _Alignof(asagiri_texture_desc) == 8u,
               "asagiri_texture_desc is 120 bytes, aligned 8");
_Static_assert(sizeof(asagiri_pool_desc) == 64u && _Alignof(asagiri_pool_desc) == 8u,
               "asagiri_pool_desc is 64 bytes, aligned 8");
_Static_assert(sizeof(asagiri_program_desc) == 104u && _Alignof(asagiri_program_desc) == 8u,
               "asagiri_program_desc is 104 bytes, aligned 8");
_Static_assert(sizeof(asagiri_event_desc) == 40u && _Alignof(asagiri_event_desc) == 8u,
               "asagiri_event_desc is 40 bytes, aligned 8");
_Static_assert(sizeof(asagiri_sync_desc) == 32u && _Alignof(asagiri_sync_desc) == 8u,
               "asagiri_sync_desc is 32 bytes, aligned 8");
_Static_assert(sizeof(asagiri_binding_layout) == 32u && _Alignof(asagiri_binding_layout) == 4u,
               "asagiri_binding_layout is 32 bytes, aligned 4");
_Static_assert(sizeof(asagiri_binding_entry) == 32u && _Alignof(asagiri_binding_entry) == 4u,
               "asagiri_binding_entry is 32 bytes, aligned 4");
_Static_assert(ASAGIRI_PROGRAM_STAGE_SLOTS == NVN_PROGRAM_STAGES, "the program descriptor has every NVN stage");

/* Descriptor addresses stay stable until the submission completes. */
#define ASAGIRI_OBJECT_ARENA_CHUNK_BYTES 4096u
typedef struct AsagiriArenaChunk {
    struct AsagiriArenaChunk* next;
    size_t used, cap;
    _Alignas(8) uint8_t data[];
} AsagiriArenaChunk;

static AsagiriArenaChunk* asagiri_arena_chunk_new(size_t bytes) {
    const size_t cap = bytes > ASAGIRI_OBJECT_ARENA_CHUNK_BYTES ? bytes : ASAGIRI_OBJECT_ARENA_CHUNK_BYTES;
    if (cap > SIZE_MAX - sizeof(AsagiriArenaChunk)) return NULL;
    AsagiriArenaChunk* chunk = malloc(sizeof *chunk + cap);
    if (chunk) *chunk = (AsagiriArenaChunk){.cap = cap};
    return chunk;
}

static void asagiri_arena_free(AsagiriArenaChunk* chunk) {
    while (chunk) {
        AsagiriArenaChunk* next = chunk->next;
        free(chunk);
        chunk = next;
    }
}

enum { ASAGIRI_RECORDING, ASAGIRI_SUBMITTED, ASAGIRI_SUBMITTING };

typedef struct AsagiriInFlight {
    uint64_t sync_token;
    uint64_t frame_number;
    VkFence fence;
    AsagiriArenaChunk* arena;
    uint8_t submitted_to_queue;
    uint8_t has_syncpoint;
    uint8_t is_present_frame;
    uint32_t syncpoint_id;
    VkSemaphoreSubmitInfo wait_sem, signal_sem;
    struct AsagiriInFlight* next;
} AsagiriInFlight;

enum { ASAGIRI_ASYNC_PRESENT_SLOTS = 2 };
#define ASAGIRI_DEFER_WARMUP_FRAMES 16u
typedef struct {
    int active;
    asagiri_target target;
    const char* name;
    VkSemaphore ready;
} AsagiriAsyncSlot;
static AsagiriAsyncSlot g_asagiri_async_slots[ASAGIRI_ASYNC_PRESENT_SLOTS];
static uint32_t g_asagiri_async_next;
typedef struct {
    int active;
    uint64_t frame_number;
    const char* name;
    VkSemaphore ready;
    uint32_t present_width;
    uint32_t present_height;
    i32 crop[4];
} AsagiriDeferredPresent;
static AsagiriDeferredPresent g_asagiri_deferred_present;
typedef struct {
    u64 start, end;
} AsagiriGvaInterval;
static OwnWatchLiveSpan* g_asagiri_live_snap;
static size_t g_asagiri_live_snap_cap;
static OwnWatchSpan* g_asagiri_new_spans;
static size_t g_asagiri_new_spans_cap;
static const u8** g_asagiri_sweep_hosts;
static u64* g_asagiri_sweep_lens;
static size_t g_asagiri_sweep_cap;
static u64* g_asagiri_cpu_dirty_off;
static u64* g_asagiri_cpu_dirty_len;
static size_t g_asagiri_cpu_dirty_cap;
static AsagiriGvaInterval* g_asagiri_ww_dirty;
static size_t g_asagiri_ww_dirty_cap;
static AsagiriGvaInterval* g_asagiri_clean_lazy;
static size_t g_asagiri_clean_lazy_cap;
static u32 g_asagiri_ww_buf_clock;
static int g_asagiri_ww_buf_has_clock;

static asagiri* g_asagiri_instance;
static int g_asagiri_active;
static asagiri* asagiri_instance_load(void) { return __atomic_load_n(&g_asagiri_instance, __ATOMIC_ACQUIRE); }
static void asagiri_instance_store(asagiri* instance) {
    __atomic_store_n(&g_asagiri_instance, instance, __ATOMIC_RELEASE);
}
static int asagiri_active_load(void) { return __atomic_load_n(&g_asagiri_active, __ATOMIC_ACQUIRE); }
static void asagiri_active_store(int active) {
    __atomic_store_n(&g_asagiri_active, active, __ATOMIC_RELEASE);
    __atomic_store_n(&g_nvn_asagiri_live, active, __ATOMIC_RELEASE);
}
static int g_asagiri_fallen_back; /* atomic: 1 after an unsupported submission or serialization failure */
static int g_asagiri_shutting_down; /* atomic: 1 from shutdown until the instance is destroyed */
static int g_asagiri_active_calls; /* atomic: calls between admission and return */
static AsagiriInFlight* g_asagiri_in_flight;
static int* g_asagiri_current_sync_done;
static AsagiriInFlight* g_asagiri_current_submission; /* the submission that runs submission_submit on this thread */
/* Pinned texture records of the submission in flight (sink->tex_pins while asagiri_submission_submit runs). The
   callback object_find resolves by (addr, generation) from this set; asagiri_unpin_all releases the refs after the
   submit returns. flight lock for set/clear, immutable while set. */
static NvnPinnedTexture** g_asagiri_current_tex_pins;
static uint32_t g_asagiri_current_tex_pin_count;
static PMutex g_asagiri_in_flight_lock = PMUTEX_INIT;
static uint64_t g_asagiri_sync_token; /* in-flight lock */
static uint64_t g_asagiri_frame_number; /* GPU thread only */
/* Only the GPU thread presents. Register the exact frame before submit, since callbacks can run inline. */
static uint64_t g_asagiri_present_ready_frame; /* in-flight lock */
static PCond g_asagiri_present_done;

/* The shader cache: SPIR-V words and binding layout per (program, generation, stage), valid until removal. */
typedef struct AsagiriShaderEntry {
    struct AsagiriShaderEntry* next;
    uint64_t retire_after_token;
    uint64_t program_address;
    uint64_t generation;
    uint32_t stage;
    uint32_t* spirv_words;
    size_t spirv_word_count;
    void* binding_layout;
    size_t binding_layout_size;
} AsagiriShaderEntry;

#define ASAGIRI_SHADER_CACHE_MIN_CAP 64u
enum { ASAGIRI_SHADER_SLOT_EMPTY, ASAGIRI_SHADER_SLOT_OCCUPIED, ASAGIRI_SHADER_SLOT_TOMBSTONE };
typedef struct {
    uint8_t state;
    AsagiriShaderEntry* entry;
} AsagiriShaderSlot;

typedef struct {
    AsagiriShaderSlot* slots;
    size_t cap, count, tombstones;
} AsagiriShaderTable;
static AsagiriShaderTable g_asagiri_shader_tab;
static AsagiriShaderEntry* g_asagiri_retired_shaders; /* in-flight lock */
static PMutex g_asagiri_shader_lock = PMUTEX_INIT;
static u8* g_asagiri_code_pool[ASAGIRI_SHADER_CODE_POOL_MAX];
static uint32_t g_asagiri_code_pool_count;

/* Gives an active submission a short time to finish. */
static void asagiri_wait_step(void) {
#if defined(_WIN32)
    Sleep(NVN_ASAGIRI_SHUTDOWN_WAIT_MS);
#else
    const struct timespec pause = {.tv_sec = 0, .tv_nsec = NVN_ASAGIRI_SHUTDOWN_WAIT_NS};
    const int result = nanosleep(&pause, NULL);
    (void)result;
#endif
}

static uint64_t asagiri_in_flight_add(AsagiriInFlight* entry) {
    pm_lock(&g_asagiri_in_flight_lock);
    const uint64_t token = ++g_asagiri_sync_token;
    entry->sync_token = token;
    entry->next = g_asagiri_in_flight;
    g_asagiri_in_flight = entry;
    if (w_full(w_gpu)) W_INC(w_gpu->jobs);
    pm_unlock(&g_asagiri_in_flight_lock);
    return token;
}

/* Caller holds g_asagiri_in_flight_lock. */
static AsagiriInFlight* asagiri_in_flight_find_locked(uint64_t token) {
    for (AsagiriInFlight* e = g_asagiri_in_flight; e; e = e->next)
        if (e->sync_token == token) return e;
    return NULL;
}

#define ASAGIRI_SCRATCH_BUFFER_KEEP_MAX (4u * 1024u * 1024u)
#define ASAGIRI_SCRATCH_SLOTS_KEEP_MAX 64u
#define ASAGIRI_SCRATCH_LISTS_KEEP_MAX 512u
#define ASAGIRI_FENCE_POOL_MAX 16u
#define ASAGIRI_SEM_POOL_MAX 8u

typedef struct {
    NvnAsagiriBuffer* buffers;
    asagiri_command_list* cmd_lists;
    uint32_t cap;
    uint32_t cmd_lists_cap;
} AsagiriSubmitScratch;

/* The in-flight lock protects the idle scratch, fences, and display semaphores. */
static AsagiriSubmitScratch g_asagiri_scratch;
static VkFence g_asagiri_fence_pool[ASAGIRI_FENCE_POOL_MAX];
static uint32_t g_asagiri_fence_pool_count;
static VkSemaphore g_asagiri_sem_pool[ASAGIRI_SEM_POOL_MAX];
static uint32_t g_asagiri_sem_pool_head, g_asagiri_sem_pool_count;
static int g_asagiri_gmem_skipped; /* atomic: 1 when gpu_mem_written_cpu was skipped while Asagiri is active */

static void asagiri_scratch_free(AsagiriSubmitScratch* s) {
    for (uint32_t i = 0; i < s->cap; i++) nvn_asagiri_buffer_free(&s->buffers[i]);
    free(s->buffers);
    free(s->cmd_lists);
    *s = (AsagiriSubmitScratch){0};
}

#define ASAGIRI_SCRATCH_EXTENDED_MAX 128u
#define ASAGIRI_SCRATCH_EXTENDED_BYTES (8u * 1024u * 1024u)
static int g_asagiri_scratch_keep;

/* Only the larger idle pool is budgeted here. Keep raw byte storage, never
   validation state or side arrays (epochs have no independent capacity). */
static int asagiri_scratch_extend(AsagiriSubmitScratch* s) {
    if (!g_asagiri_scratch_keep || s->cap > ASAGIRI_SCRATCH_EXTENDED_MAX) return 0;
    size_t left = ASAGIRI_SCRATCH_EXTENDED_BYTES;
    if (s->cap > left / sizeof *s->buffers) return 0;
    left -= s->cap * sizeof *s->buffers;
    if (s->cmd_lists_cap > ASAGIRI_SCRATCH_LISTS_KEEP_MAX) {
        free(s->cmd_lists);
        s->cmd_lists = NULL;
        s->cmd_lists_cap = 0;
    }
    if (s->cmd_lists_cap > left / sizeof *s->cmd_lists) return 0;
    left -= s->cmd_lists_cap * sizeof *s->cmd_lists;
    for (uint32_t i = 0; i < s->cap; ++i) {
        NvnAsagiriBuffer* buf = &s->buffers[i];
        if (buf->cap > ASAGIRI_SCRATCH_BUFFER_KEEP_MAX) {
            nvn_asagiri_buffer_free(buf);
            continue;
        }
        if (buf->cap > left) return 0;
        left -= buf->cap;
        const NvnAsagiriBuffer storage = {.data = buf->data, .cap = buf->cap};
        buf->data = NULL;
        if (buf->tex_bind_offsets || buf->tex_bind_epochs || buf->tex_checks)
            nvn_asagiri_buffer_free(buf);
        *buf = storage;
    }
    if (s->cmd_lists_cap) memset(s->cmd_lists, 0, s->cmd_lists_cap * sizeof *s->cmd_lists);
    return 1;
}

static void asagiri_scratch_put(AsagiriSubmitScratch* s) {
    int keep = s->cap <= ASAGIRI_SCRATCH_SLOTS_KEEP_MAX;
    if (keep) {
        for (uint32_t i = 0; i < s->cap; i++)
            if (s->buffers[i].cap > ASAGIRI_SCRATCH_BUFFER_KEEP_MAX) nvn_asagiri_buffer_free(&s->buffers[i]);
        if (s->cmd_lists_cap > ASAGIRI_SCRATCH_LISTS_KEEP_MAX) {
            free(s->cmd_lists);
            s->cmd_lists = NULL;
            s->cmd_lists_cap = 0;
        }
    } else {
        keep = asagiri_scratch_extend(s);
    }
    if (keep) {
        pm_lock(&g_asagiri_in_flight_lock);
        if (!g_asagiri_scratch.cap && !__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST)) {
            g_asagiri_scratch = *s;
            *s = (AsagiriSubmitScratch){0};
        }
        pm_unlock(&g_asagiri_in_flight_lock);
    }
    if (s->cap || s->cmd_lists) asagiri_scratch_free(s);
}

static int asagiri_scratch_reserve_lists(AsagiriSubmitScratch* s, uint32_t need) {
    if (need <= s->cmd_lists_cap) return 1;
    const size_t n = need;
    if (n > SIZE_MAX / sizeof *s->cmd_lists) return 0;
    asagiri_command_list* lists = realloc(s->cmd_lists, n * sizeof *lists);
    if (!lists) return 0;
    s->cmd_lists = lists;
    s->cmd_lists_cap = need;
    return 1;
}

static int asagiri_scratch_take(uint32_t count, AsagiriSubmitScratch* out) {
    pm_lock(&g_asagiri_in_flight_lock);
    *out = g_asagiri_scratch;
    g_asagiri_scratch = (AsagiriSubmitScratch){0};
    pm_unlock(&g_asagiri_in_flight_lock);
    if (count <= out->cap) {
        if (count <= out->cmd_lists_cap || asagiri_scratch_reserve_lists(out, count)) return 1;
        asagiri_scratch_put(out);
        return 0;
    }

    /* Keep the old arrays intact until both allocations succeed. Only the buffer storage carries over. */
    const uint32_t lists_need = count > out->cmd_lists_cap ? count : out->cmd_lists_cap;
    NvnAsagiriBuffer* buffers = calloc(count, sizeof *buffers);
    asagiri_command_list* lists = calloc(lists_need, sizeof *lists);
    if (!buffers || !lists) {
        free(buffers);
        free(lists);
        asagiri_scratch_put(out);
        return 0;
    }
    if (out->cap) memcpy(buffers, out->buffers, out->cap * sizeof *buffers);
    free(out->buffers);
    free(out->cmd_lists);
    *out = (AsagiriSubmitScratch){buffers, lists, count, lists_need};
    return 1;
}

static VkResult asagiri_sem_acquire(VkSemaphore* out) {
    pm_lock(&g_asagiri_in_flight_lock);
    if (g_asagiri_sem_pool_count) {
        *out = g_asagiri_sem_pool[g_asagiri_sem_pool_head];
        g_asagiri_sem_pool_head = (g_asagiri_sem_pool_head + 1u) % ASAGIRI_SEM_POOL_MAX;
        g_asagiri_sem_pool_count--;
        pm_unlock(&g_asagiri_in_flight_lock);
        return VK_SUCCESS;
    }
    pm_unlock(&g_asagiri_in_flight_lock);
    const VkSemaphoreCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    return vkCreateSemaphore(g_vk.dev, &info, NULL, out);
}

/* Only return a binary VkSemaphore to the pool when it is provably unsignaled and idle. */
static void asagiri_sem_release(VkSemaphore sem, int reusable) {
    if (!sem || !g_vk.dev) return;
    if (reusable) {
        pm_lock(&g_asagiri_in_flight_lock);
        if (g_asagiri_sem_pool_count < ASAGIRI_SEM_POOL_MAX &&
            !__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST)) {
            const uint32_t tail = (g_asagiri_sem_pool_head + g_asagiri_sem_pool_count) % ASAGIRI_SEM_POOL_MAX;
            g_asagiri_sem_pool[tail] = sem;
            g_asagiri_sem_pool_count++;
            pm_unlock(&g_asagiri_in_flight_lock);
            return;
        }
        pm_unlock(&g_asagiri_in_flight_lock);
    }
    vkDestroySemaphore(g_vk.dev, sem, NULL);
}

static void asagiri_sem_pool_drain(void) {
    VkSemaphore local[ASAGIRI_SEM_POOL_MAX];
    uint32_t n = 0;
    pm_lock(&g_asagiri_in_flight_lock);
    while (g_asagiri_sem_pool_count) {
        local[n++] = g_asagiri_sem_pool[g_asagiri_sem_pool_head];
        g_asagiri_sem_pool_head = (g_asagiri_sem_pool_head + 1u) % ASAGIRI_SEM_POOL_MAX;
        g_asagiri_sem_pool_count--;
    }
    g_asagiri_sem_pool_head = 0;
    pm_unlock(&g_asagiri_in_flight_lock);
    for (uint32_t i = 0; i < n; i++)
        if (local[i] && g_vk.dev) vkDestroySemaphore(g_vk.dev, local[i], NULL);
}

static VkResult asagiri_fence_acquire(VkFence* out) {
    pm_lock(&g_asagiri_in_flight_lock);
    VkFence fence = g_asagiri_fence_pool_count ? g_asagiri_fence_pool[--g_asagiri_fence_pool_count] : VK_NULL_HANDLE;
    pm_unlock(&g_asagiri_in_flight_lock);
    if (!fence) {
        const VkFenceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        return vkCreateFence(g_vk.dev, &info, NULL, out);
    }
    const VkResult result = vkResetFences(g_vk.dev, 1, &fence);
    if (result == VK_SUCCESS) *out = fence;
    else vkDestroyFence(g_vk.dev, fence, NULL);
    return result;
}

/* A completion callback may run while another thread waits on a snapshot
   of the queue. Keep those handles out of both reset and destruction. */
typedef struct AsagiriDeferredFence {
    VkFence fence;
    int reusable;
    struct AsagiriDeferredFence* next;
} AsagiriDeferredFence;
static AsagiriDeferredFence* g_asagiri_deferred_fences;
static uint32_t g_asagiri_drain_active;

static void asagiri_fence_release(VkFence fence, int reusable) {
    if (!fence || !g_vk.dev) return;
    pm_lock(&g_asagiri_in_flight_lock);
    if (g_asagiri_drain_active) {
        AsagiriDeferredFence* node = malloc(sizeof *node);
        if (node) {
            *node = (AsagiriDeferredFence){fence, reusable, g_asagiri_deferred_fences};
            g_asagiri_deferred_fences = node;
        }
        pm_unlock(&g_asagiri_in_flight_lock);
        if (!node) WARN("asagiri: out of memory deferring fence release, retaining fence\n");
        return;
    }
    if (reusable && g_asagiri_fence_pool_count < ASAGIRI_FENCE_POOL_MAX &&
        !__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST)) {
        g_asagiri_fence_pool[g_asagiri_fence_pool_count++] = fence;
        pm_unlock(&g_asagiri_in_flight_lock);
        return;
    }
    pm_unlock(&g_asagiri_in_flight_lock);
    if (!reusable) {
        /* A failed renderer call can still have queued commands. Wait before destroying their fence. */
        const VkResult result = vkWaitForFences(g_vk.dev, 1, &fence, VK_TRUE, UINT64_MAX);
        if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) {
            WARN("asagiri: cannot confirm completion of failed submit, retaining fence (result %d)\n", (int)result);
            return;
        }
    }
    vkDestroyFence(g_vk.dev, fence, NULL);
}

static void asagiri_release_deferred(AsagiriDeferredFence* node) {
    while (node) {
        AsagiriDeferredFence* next = node->next;
        asagiri_fence_release(node->fence, node->reusable);
        free(node);
        node = next;
    }
}

typedef struct {
    VkFence fence;
    uint32_t syncpoint_id;
    uint8_t has_syncpoint, submitted_to_queue, was_current;
} AsagiriInFlightDone;

/* Queue submission owns the fence until the driver returns. Drop the lock
   so the callback can publish its result even while shutdown waits for us. */
static void asagiri_wait_submit_locked(void) {
    pm_unlock(&g_asagiri_in_flight_lock);
    asagiri_wait_step();
    pm_lock(&g_asagiri_in_flight_lock);
}

/* Remove under the flight lock. Only the caller knows whether submit succeeded. */
static AsagiriInFlightDone asagiri_in_flight_take(uint64_t sync_token) {
    AsagiriInFlight** link = &g_asagiri_in_flight;
    while (*link) {
        AsagiriInFlight* entry = *link;
        if (entry->sync_token == sync_token) {
            if (entry->submitted_to_queue == ASAGIRI_SUBMITTING) {
                asagiri_wait_submit_locked();
                link = &g_asagiri_in_flight;
                continue;
            }
            *link = entry->next;
            if (w_full(w_gpu)) {
                __atomic_sub_fetch(&w_gpu->jobs, 1, __ATOMIC_RELAXED);
                w_end(w_gpu, W_COMPLETE, w_gpu->now(), 0);
            }
            AsagiriInFlightDone done = {entry->fence, entry->syncpoint_id, entry->has_syncpoint,
                                        entry->submitted_to_queue, g_asagiri_current_submission == entry};
            if (done.was_current) g_asagiri_current_submission = NULL;
            asagiri_arena_free(entry->arena);
            free(entry);
            return done;
        }
        link = &entry->next;
    }
    return (AsagiriInFlightDone){0};
}

/* Range readback can reenter here during a virtual mapping change. Look up
   the contiguous mapping without acquiring the object lock or ownership. */
static void* asagiri_cb_memory_find(void* user_data, uint64_t address, uint64_t length) {
    (void)user_data;
    if (address == 0 || length == 0 || address > UINT64_MAX - length) return NULL;
    u8* host = gmem_host(address, length);
    if (host && g_nvn_asagiri_ww_buffers) vk_ww_track_host(host, length);
    return host;
}

static void* asagiri_cb_memory_find_run(void* user_data, uint64_t address, uint64_t max_length,
                                        uint64_t* out_length) {
    (void)user_data;
    if (!out_length) {
        WARN("asagiri: memory_find_run refused: out_length is NULL\n");
        return NULL;
    }
    *out_length = 0;
    if (address == 0 || max_length == 0 || address > UINT64_MAX - max_length) return NULL;
    u64 cpu = 0;
    const u64 run = gmmu_run(address, max_length, &cpu);
    if (!run || run > max_length) return NULL;
    u8* host = gmem_host(address, run);
    if (!host) return NULL;
    *out_length = run;
    return host;
}

/* Caller holds the object lock. */
static const char* asagiri_copy_texture(const NvnTexture* texture, asagiri_texture_desc* out) {
    if (!texture || !out) return "the texture record is missing";
    *out = (asagiri_texture_desc){0};
    out->size = (uint32_t)sizeof *out;
    out->version = ASAGIRI_INTERFACE_VERSION;
    out->address = texture->address;
    out->pool = texture->builder.pool;
    out->pool_offset = texture->builder.offset;
    out->storage_size = texture->layout.size;
    out->layer_stride = texture->layout.layer_stride;
    out->pool_generation = texture->pool_generation;
    out->flags = texture->builder.flags;
    out->target = texture->builder.target;
    out->format = texture->builder.format;
    out->width = texture->layout.width;
    out->height = texture->layout.height;
    out->depth = texture->layout.depth;
    out->levels = texture->layout.levels;
    out->samples = texture->layout.samples;
    out->linear_stride = texture->layout.linear_stride;
    for (uint32_t i = 0; i < ASAGIRI_SWIZZLE_COUNT; i++) out->swizzle[i] = texture->builder.swizzle[i];
    out->depth_stencil_mode = texture->builder.depth_stencil_mode;
    out->bytes_per_block = texture->layout.bytes_per_block;
    out->block_width = texture->layout.block_width;
    out->block_height = texture->layout.block_height;
    out->dim = texture->layout.dim;
    out->tile_x = texture->layout.tile_x;
    out->tile_y = texture->layout.tile_y;
    out->tile_z = texture->layout.tile_z;
    out->kind = texture->layout.kind;
    out->depth_stencil = texture->layout.depth_stencil;
    return NULL;
}

/* Caller holds the object lock. */
static const char* asagiri_copy_memory_pool(const MemoryPoolRec* pool, asagiri_pool_desc* out) {
    if (!pool || !out) return "the memory pool record is missing";
    *out = (asagiri_pool_desc){0};
    out->size = (uint32_t)sizeof *out;
    out->version = ASAGIRI_INTERFACE_VERSION;
    out->pool_kind = (uint32_t)ASAGIRI_POOL_MEMORY;
    out->flags = pool->flags;
    out->gpu_address = pool->gpu_address;
    out->block_linear_address = pool->block_linear_address;
    out->storage_address = pool->storage;
    out->byte_size = pool->size;
    out->entry_count = pool->page_count;
    return NULL;
}

/* Caller holds the object lock. */
static const char* asagiri_copy_descriptor_pool(const NvnObjTab* objs, const DescriptorPoolRec* pool,
                                                uint32_t pool_kind, asagiri_pool_desc* out) {
    if (!objs || !pool || !out) return "the descriptor pool record is missing";
    const NvnObj* memory_obj = nvn_objtab_find(objs, pool->memory_pool);
    const MemoryPoolRec* memory =
        memory_obj && memory_obj->kind == (uint32_t)NVN_OBJ_MEMORY_POOL ? memory_obj->data : NULL;
    if (!memory) return "the backing memory pool of the descriptor pool is missing";
    if (memory_obj->generation != pool->memory_pool_generation)
        return "the backing memory pool generation does not match";
    if (!memory->gpu_address || pool->offset > UINT64_MAX - memory->gpu_address)
        return "the backing memory pool has no valid GPU address";
    *out = (asagiri_pool_desc){0};
    out->size = (uint32_t)sizeof *out;
    out->version = ASAGIRI_INTERFACE_VERSION;
    out->pool_kind = pool_kind;
    out->gpu_address = memory->gpu_address + pool->offset;
    const uint32_t entry_bytes =
        pool_kind == (uint32_t)ASAGIRI_POOL_TEXTURE ? NVN_TEXTURE_DESCRIPTOR_BYTES : NVN_SAMPLER_DESCRIPTOR_BYTES;
    out->byte_size = (uint64_t)pool->count * entry_bytes;
    out->memory_pool = pool->memory_pool;
    out->memory_pool_generation = pool->memory_pool_generation;
    out->entry_count = pool->count;
    return NULL;
}

/* Caller holds the object lock. */
static const char* asagiri_copy_program(const ProgramRec* program, asagiri_program_desc* out) {
    if (!program || !out) return "the program record is missing";
    *out = (asagiri_program_desc){0};
    out->size = (uint32_t)sizeof *out;
    out->version = ASAGIRI_INTERFACE_VERSION;
    out->device = program->device;
    out->set_ns = program->set_ns;
    out->device_generation = program->device_generation;
    out->stage_mask = program->stage_mask;
    out->shader_base = NVN_SHADER_REGION_BASE;
    for (uint32_t stage = 0; stage < ASAGIRI_PROGRAM_STAGE_SLOTS; stage++) {
        if (!(program->stage_mask & (1u << stage))) continue;
        out->stage_code_offset[stage] = program->stage[stage].code_offset;
        out->stage_cb_offset[stage] = program->stage[stage].cb_offset;
    }
    for (uint32_t i = 0; i < ASAGIRI_COMPUTE_BLOCK_AXES; i++) out->compute_block[i] = program->compute_block[i];
    out->compute_shared_bytes = program->compute_shared_bytes;
    return NULL;
}

/* Caller holds the object lock. An invalid backing pool leaves the two addresses 0. */
static const char* asagiri_copy_event(const NvnObjTab* objs, const EventRec* event, asagiri_event_desc* out) {
    if (!objs || !event || !out) return "the event record is missing";
    *out = (asagiri_event_desc){0};
    out->size = (uint32_t)sizeof *out;
    out->version = ASAGIRI_INTERFACE_VERSION;
    out->pool = event->pool;
    out->offset = event->offset;
    const NvnObj* pool_obj = nvn_objtab_find(objs, event->pool);
    const MemoryPoolRec* pool =
        pool_obj && pool_obj->kind == (uint32_t)NVN_OBJ_MEMORY_POOL ? pool_obj->data : NULL;
    if (!pool || !nvn_pool_range_fits(pool->size, event->offset, sizeof(uint32_t))) return NULL;
    if (event->pool_generation && pool_obj->generation != event->pool_generation) return NULL;
    if (pool->gpu_address && event->offset <= UINT64_MAX - pool->gpu_address)
        out->gpu_address = pool->gpu_address + event->offset;
    const uint64_t cpu_base = nvn_memory_pool_map(pool->flags, pool->storage);
    if (cpu_base && event->offset <= UINT64_MAX - cpu_base) out->cpu_address = cpu_base + event->offset;
    return NULL;
}

/* Caller holds the object lock. */
static const char* asagiri_copy_sync(const SyncRec* sync, asagiri_sync_desc* out) {
    if (!sync || !out) return "the sync record is missing";
    *out = (asagiri_sync_desc){0};
    out->size = (uint32_t)sizeof *out;
    out->version = ASAGIRI_INTERFACE_VERSION;
    out->device = sync->device;
    out->state = (uint32_t)sync->state;
    out->syncpoint = sync->syncpoint;
    out->value = sync->value;
    out->serial = sync->serial;
    return NULL;
}

static int asagiri_object_type(uint32_t nvn_kind, asagiri_object_kind* out_kind, size_t* out_size) {
    if (!out_kind || !out_size) return 0;
    switch (nvn_kind) {
    case NVN_OBJ_TEXTURE:
        *out_kind = ASAGIRI_OBJECT_TEXTURE;
        *out_size = sizeof(asagiri_texture_desc);
        return 1;
    case NVN_OBJ_MEMORY_POOL:
    case NVN_OBJ_TEXTURE_POOL:
    case NVN_OBJ_SAMPLER_POOL:
        *out_kind = ASAGIRI_OBJECT_POOL;
        *out_size = sizeof(asagiri_pool_desc);
        return 1;
    case NVN_OBJ_PROGRAM:
        *out_kind = ASAGIRI_OBJECT_PROGRAM;
        *out_size = sizeof(asagiri_program_desc);
        return 1;
    case NVN_OBJ_EVENT:
        *out_kind = ASAGIRI_OBJECT_EVENT;
        *out_size = sizeof(asagiri_event_desc);
        return 1;
    case NVN_OBJ_SYNC:
        *out_kind = ASAGIRI_OBJECT_SYNC;
        *out_size = sizeof(asagiri_sync_desc);
        return 1;
    default:
        return 0;
    }
}

/* Caller holds the object lock. Returns NULL on success, else the refusal reason. */
static const char* asagiri_copy_object(const NvnObjTab* objs, const NvnObj* object, void* payload) {
    if (!objs || !object || !object->data || !payload) return "the object record has no data";
    switch (object->kind) {
    case NVN_OBJ_TEXTURE:
        return asagiri_copy_texture(object->data, payload);
    case NVN_OBJ_MEMORY_POOL:
        return asagiri_copy_memory_pool(object->data, payload);
    case NVN_OBJ_TEXTURE_POOL:
        return asagiri_copy_descriptor_pool(objs, object->data, (uint32_t)ASAGIRI_POOL_TEXTURE, payload);
    case NVN_OBJ_SAMPLER_POOL:
        return asagiri_copy_descriptor_pool(objs, object->data, (uint32_t)ASAGIRI_POOL_SAMPLER, payload);
    case NVN_OBJ_PROGRAM:
        return asagiri_copy_program(object->data, payload);
    case NVN_OBJ_EVENT:
        return asagiri_copy_event(objs, object->data, payload);
    case NVN_OBJ_SYNC:
        return asagiri_copy_sync(object->data, payload);
    default:
        return "the object kind is not an Asagiri object";
    }
}

static bool asagiri_cb_object_find(void* user_data, uint64_t address, uint64_t generation,
                                   asagiri_object_desc* out_desc) {
    (void)user_data;
    if (!out_desc) {
        WARN("asagiri: object_find refused: output descriptor is NULL\n");
        return false;
    }
    if (generation == 0 || generation > UINT32_MAX) {
        WARN("asagiri: object_find refused object=%llx: generation %llu is not valid\n", (unsigned long long)address,
             (unsigned long long)generation);
        return false;
    }
    if (!address) {
        WARN("asagiri: object_find refused: address is 0\n");
        return false;
    }
    pm_lock(&g_asagiri_in_flight_lock);
    AsagiriInFlight* submission = g_asagiri_current_submission;
    const uint64_t submission_token = submission ? submission->sync_token : 0;
    NvnPinnedTexture** pinned_set = g_asagiri_current_tex_pins;
    const uint32_t pinned_count = g_asagiri_current_tex_pin_count;
    pm_unlock(&g_asagiri_in_flight_lock);
    if (!submission) {
        WARN("asagiri: object_find refused object=%llx: no active submission\n", (unsigned long long)address);
        return false;
    }
    asagiri_object_kind kind = ASAGIRI_OBJECT_TEXTURE;
    size_t payload_size = 0;
    union {
        asagiri_texture_desc texture;
        asagiri_pool_desc pool;
        asagiri_program_desc program;
        asagiri_event_desc event;
        asagiri_sync_desc sync;
    } snapshot = {0};
    const char* reason = NULL;
    /* Tagged generations name an immutable pinned texture record by native epoch. The tagged path takes no
       objs_lock and never falls through to the live object table. Untagged generations use the live table only. */
    const NvnPinnedTexture* pinned = NULL;
    if (generation & NVN_PIN_GEN_BIT) {
        const uint32_t pin_epoch = (uint32_t)(generation & ~NVN_PIN_GEN_BIT);
        if (!pin_epoch) {
            WARN("asagiri: object_find refused object=%llx: tagged generation has epoch 0\n",
                 (unsigned long long)address);
            return false;
        }
        if (pinned_set) {
            for (uint32_t i = 0; i < pinned_count; i++) {
                const NvnPinnedTexture* p = pinned_set[i];
                if (p && p->addr == address && p->native_epoch == pin_epoch) {
                    pinned = p;
                    break;
                }
            }
        }
        if (!pinned) {
            WARN("asagiri: object_find refused object=%llx generation=%llu: no pinned record for this epoch\n",
                 (unsigned long long)address, (unsigned long long)generation);
            return false;
        }
    }
    if (pinned) {
        if (!asagiri_object_type(NVN_OBJ_TEXTURE, &kind, &payload_size)) {
            reason = "the object kind is not an Asagiri object";
        } else {
            reason = asagiri_copy_texture(&pinned->texture, &snapshot.texture);
        }
    } else {
        NvnObjTab* objs = nvn_asagiri_objtab();
        PMutex* lock = nvn_asagiri_objs_lock();
        if (!objs || !lock) {
            WARN("asagiri: object_find refused object=%llx: object table is not available\n",
                 (unsigned long long)address);
            return false;
        }
        pm_lock_shared(lock);
        if (!nvn_objtab_valid(objs, address, (uint32_t)generation)) {
            reason = "the address and generation do not name a live object";
        } else {
            const NvnObj* object = nvn_objtab_find(objs, address);
            if (!object || !object->data) {
                reason = "the object record has no data";
            } else if (object->native_finalized) {
                reason = "the native object was finalized";
            } else if (!asagiri_object_type(object->kind, &kind, &payload_size)) {
                reason = "the object kind is not an Asagiri object";
            } else {
                reason = asagiri_copy_object(objs, object, &snapshot);
            }
        }
        pm_unlock_shared(lock);
    }
    if (reason) {
        WARN("asagiri: object_find refused object=%llx generation=%llu: %s\n", (unsigned long long)address,
             (unsigned long long)generation, reason);
        return false;
    }
    const size_t aligned = (payload_size + 7u) & ~(size_t)7u;
    pm_lock(&g_asagiri_in_flight_lock);
    if (asagiri_in_flight_find_locked(submission_token) != submission) {
        pm_unlock(&g_asagiri_in_flight_lock);
        WARN("asagiri: submission retired during object_find\n");
        return false;
    }
    AsagiriArenaChunk* chunk = submission->arena;
    if (!chunk || chunk->cap - chunk->used < aligned) {
        pm_unlock(&g_asagiri_in_flight_lock);
        chunk = asagiri_arena_chunk_new(aligned);
        if (!chunk) {
            WARN("asagiri: out of memory for an object descriptor\n");
            return false;
        }
        pm_lock(&g_asagiri_in_flight_lock);
        if (asagiri_in_flight_find_locked(submission_token) != submission) {
            pm_unlock(&g_asagiri_in_flight_lock);
            free(chunk);
            WARN("asagiri: submission retired during descriptor allocation\n");
            return false;
        }
        chunk->next = submission->arena;
        submission->arena = chunk;
    }
    void* dst = chunk->data + chunk->used;
    chunk->used += aligned;
    memcpy(dst, &snapshot, payload_size);
    out_desc->size = (uint32_t)sizeof *out_desc;
    out_desc->version = ASAGIRI_INTERFACE_VERSION;
    out_desc->kind = kind;
    out_desc->data = dst;
    out_desc->data_size = payload_size;
    pm_unlock(&g_asagiri_in_flight_lock);
    return true;
}

static void asagiri_binding_push(asagiri_binding_entry* entries, uint32_t* count,
                                 const asagiri_binding_entry* entry) {
    if (*count < ASAGIRI_BINDING_ENTRY_MAX) entries[(*count)++] = *entry;
}

static void asagiri_binding_add_cbuf(const ShaderInfo* si, asagiri_binding_entry* entries,
                                     uint32_t* count) {
    for (uint32_t i = 0; i < ASAGIRI_SHADER_CBUF_SLOTS; i++) {
        if (!(si->cbuf_mask & (1u << i))) continue;
        const uint32_t binding = SNX_VKB_CB + i;
        const asagiri_binding_entry entry = {
            .binding = binding,
            /* The bridge has no dynamic offsets, regardless of the legacy renderer's UBO mode. */
            .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            .descriptor_count = 1u,
            .kind = ASAGIRI_BINDING_CB,
            .source_bank = i,
            .source_offset = si->cbuf_max[i],
        };
        asagiri_binding_push(entries, count, &entry);
    }
}

static void asagiri_binding_add_ssbo(const ShaderInfo* si, int tr_stage, asagiri_binding_entry* entries,
                                     uint32_t* count) {
    if (si->ngbuf <= 0) return;
    uint32_t n = (uint32_t)si->ngbuf;
    if (n > ASAGIRI_SHADER_GBUF_SLOTS) n = ASAGIRI_SHADER_GBUF_SLOTS;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t desc = si->gbuf_cbuf_off[i];
        const uint32_t binding = SNX_VKB_SSBO + i;
        const asagiri_binding_entry entry = {
            .binding = binding,
            .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptor_count = 1u,
            .kind = ASAGIRI_BINDING_SSBO,
            .source_bank = SH_GBUF_BANK(desc),
            .source_offset = SH_GBUF_OFFSET(desc),
            .aux_bank = (uint32_t)shader_gbuf_sized(tr_stage, desc),
            .aux_flags = (si->gbuf_wmask >> i) & 1u,
        };
        asagiri_binding_push(entries, count, &entry);
    }
}

/* Shared texture entries still supply handles but need only one layout binding.
   Keep the low image bits for readers of the original layout. */
#define ASAGIRI_TEX_FLAG_SHARED_BINDING (1u << 22)
#define ASAGIRI_IMG_DIM_SHIFT 8u
#define ASAGIRI_IMG_DIM_MASK (7u << ASAGIRI_IMG_DIM_SHIFT)

static void asagiri_binding_add_tex(const ShaderInfo* si, asagiri_binding_entry* entries, uint32_t* count) {
    if (si->ntex <= 0) return;
    uint32_t n = (uint32_t)si->ntex;
    if (n > SH_MAXTEX) n = SH_MAXTEX;
    int texarray_emitted = 0;
    for (uint32_t i = 0; i < n; i++) {
        const ShTex* t = &si->tex[i];
        const int indexed = (t->flags & SNX_TEX_INDEXED) != 0;
        const uint32_t binding = indexed ? SNX_VKB_TEXARRAY : SNX_VKB_TEX + i;
        uint32_t flags = (t->bl2_off & 0xFFFFu) | (((uint32_t)t->type & 3u) << 16) |
                         (((uint32_t)t->array & 1u) << 18) | (((uint32_t)t->shadow & 1u) << 19) |
                         (((uint32_t)t->bindless & 1u) << 20) | (((uint32_t)t->bl2 & 1u) << 21) |
                         ((uint32_t)t->flags << 24);
        if (indexed) {
            if (texarray_emitted) flags |= ASAGIRI_TEX_FLAG_SHARED_BINDING;
            texarray_emitted = 1;
        }
        const asagiri_binding_entry entry = {
            .binding = binding,
            .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptor_count = indexed ? SNX_TEX_ARRAY : 1u,
            .kind = ASAGIRI_BINDING_TEX,
            .source_bank = t->bl_cbuf,
            .source_offset = t->cbuf_off,
            .aux_bank = t->bl2_cbuf,
            .aux_flags = flags,
        };
        asagiri_binding_push(entries, count, &entry);
    }
}

static void asagiri_binding_add_img(const ShaderInfo* si, asagiri_binding_entry* entries, uint32_t* count) {
    if (si->nimg <= 0) return;
    uint32_t n = (uint32_t)si->nimg;
    if (n > ASAGIRI_SHADER_IMAGE_SLOTS) n = ASAGIRI_SHADER_IMAGE_SLOTS;
    for (uint32_t i = 0; i < n; i++) {
        const u8 type = si->img[i].type;
        const uint32_t binding = (type == 1u ? SNX_VKB_IMGBUF : SNX_VKB_IMG) + i;
        const asagiri_binding_entry entry = {
            .binding = binding,
            .descriptor_type = (uint32_t)(type == 1u ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER
                                                      : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
            .descriptor_count = 1u,
            .kind = ASAGIRI_BINDING_IMG,
            .source_bank = si->img[i].bl_cbuf,
            .source_offset = si->img[i].cbuf_off,
            .aux_flags = ((uint32_t)type & 3u) | (((uint32_t)si->img[i].bindless & 1u) << 2) |
                         (((uint32_t)si->img[i].kind & 3u) << 4) | (((uint32_t)type & 7u) << ASAGIRI_IMG_DIM_SHIFT),
        };
        asagiri_binding_push(entries, count, &entry);
    }
}

/* Only the annotation section can declare a binding. Stop at the first function. */
#define ASAGIRI_SPV_MAGIC           0x07230203u
#define ASAGIRI_SPV_OP_FUNCTION     54u
#define ASAGIRI_SPV_OP_DECORATE     71u
#define ASAGIRI_SPV_DEC_BINDING     33u

static int asagiri_spirv_has_binding(const uint32_t* words, size_t word_count, uint32_t binding) {
    if (!words || word_count < 5u || words[0] != ASAGIRI_SPV_MAGIC) return 0;
    for (size_t at = 5u; at < word_count;) {
        const uint32_t op = words[at] & 0xFFFFu;
        const uint32_t width = words[at] >> 16;
        if (!width || width > word_count - at || op == ASAGIRI_SPV_OP_FUNCTION) break;
        if (op == ASAGIRI_SPV_OP_DECORATE && width == 4u && words[at + 2] == ASAGIRI_SPV_DEC_BINDING &&
            words[at + 3] == binding)
            return 1;
        at += width;
    }
    return 0;
}

static void asagiri_binding_add_aux(const ShaderInfo* si, int tr_stage, int has_rs,
                                    asagiri_binding_entry* entries, uint32_t* count) {
    int has_indexed = 0, indexed_shadow = 0;
    if (si->ntex > 0) {
        const uint32_t n = si->ntex > SH_MAXTEX ? SH_MAXTEX : (uint32_t)si->ntex;
        for (uint32_t i = 0; i < n; i++)
            if ((si->tex[i].flags & SNX_TEX_INDEXED) != 0) {
                has_indexed = 1;
                indexed_shadow = si->tex[i].shadow != 0;
                break;
            }
    }
    if (has_indexed) {
        const asagiri_binding_entry map = {
            .binding = SNX_VKB_TEXMAP,
            .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            .descriptor_count = 1u,
            .kind = ASAGIRI_BINDING_AUX,
        };
        asagiri_binding_push(entries, count, &map);
        if (indexed_shadow) {
            const asagiri_binding_entry funcs = {
                .binding = SNX_VKB_TEXFUNCS,
                .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                .descriptor_count = 1u,
                .kind = ASAGIRI_BINDING_AUX,
            };
            const asagiri_binding_entry depth = {
                .binding = SNX_VKB_TEXDEPTH,
                .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .descriptor_count = SNX_TEX_ARRAY,
                .kind = ASAGIRI_BINDING_AUX,
            };
            asagiri_binding_push(entries, count, &funcs);
            asagiri_binding_push(entries, count, &depth);
        }
    }
    if (si->ngbuf > 0 && tr_stage != ST_CS) {
        const asagiri_binding_entry smap = {
            .binding = SNX_VKB_SMAP,
            .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptor_count = 1u,
            .kind = ASAGIRI_BINDING_AUX,
        };
        asagiri_binding_push(entries, count, &smap);
    }
    if (has_rs) {
        const asagiri_binding_entry rs = {
            .binding = SNX_VKB_RS,
            .descriptor_type = (uint32_t)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            .descriptor_count = 1u,
            .kind = ASAGIRI_BINDING_AUX,
        };
        asagiri_binding_push(entries, count, &rs);
    }
}

static void asagiri_binding_sort(asagiri_binding_entry* entries, uint32_t count) {
    for (uint32_t i = 1; i < count; i++) {
        const asagiri_binding_entry key = entries[i];
        uint32_t j = i;
        while (j > 0 && entries[j - 1].binding > key.binding) {
            entries[j] = entries[j - 1];
            j--;
        }
        entries[j] = key;
    }
}

static int asagiri_binding_layout_build(const ShaderInfo* si, uint32_t nvn_stage, int tr_stage, int has_rs,
                                        void** out_layout, size_t* out_size) {
    asagiri_binding_entry entries[ASAGIRI_BINDING_ENTRY_MAX];
    uint32_t count = 0;
    const int set_index = shader_vk_set(tr_stage);
    asagiri_binding_add_cbuf(si, entries, &count);
    asagiri_binding_add_ssbo(si, tr_stage, entries, &count);
    asagiri_binding_add_tex(si, entries, &count);
    asagiri_binding_add_img(si, entries, &count);
    asagiri_binding_add_aux(si, tr_stage, has_rs, entries, &count);
    asagiri_binding_sort(entries, count);
    const size_t layout_size = sizeof(asagiri_binding_layout) + (size_t)count * sizeof(asagiri_binding_entry);
    asagiri_binding_layout* layout = calloc(1, layout_size);
    if (!layout) return 0;
    layout->size = (uint32_t)sizeof *layout;
    layout->version = ASAGIRI_INTERFACE_VERSION;
    layout->stage = nvn_stage;
    layout->descriptor_set = (uint32_t)set_index;
    layout->entry_count = count;
    layout->entry_size = (uint32_t)sizeof(asagiri_binding_entry);
    layout->in_mask = si->in_mask;
    layout->out_mask = si->out_mask;
    if (count) memcpy((uint8_t*)layout + sizeof *layout, entries, (size_t)count * sizeof(asagiri_binding_entry));
    *out_layout = layout;
    *out_size = layout_size;
    return 1;
}

/* LDC names the actual NVN bank. Only the stage compiler buffer (CB1)
   belongs to the program. CB0 holds driver data that varies per draw. */
typedef struct {
    uint64_t address;
    uint32_t bytes;
} AsagiriShaderCb1;
static _Thread_local AsagiriShaderCb1 t_asagiri_brx_cb1;

static AsagiriShaderCb1 asagiri_shader_cb1(const ProgramRec* program, uint32_t stage) {
    uint32_t bytes = 65536u;
    if (stage == NVN_PROGRAM_STAGE_COMPUTE) {
        /* Match nvn_compute_qmd_build and the 64 KiB cap in vk_dispatch.
           Word 2 of the compute launch block is the header's h6fc. */
        if (program->word_count != NVN_PROGRAM_COMPUTE_WORDS || !program->words[2]) return (AsagiriShaderCb1){0};
        const uint64_t padded = (uint64_t)program->words[2] + 0xffu;
        if (padded > (UINT32_MAX >> NVN_COMPUTE_CBUF_ADDRESS_HIGH_SHIFT)) return (AsagiriShaderCb1){0};
        if (padded < bytes) bytes = (uint32_t)padded;
    }
    return (AsagiriShaderCb1){NVN_SHADER_REGION_BASE + program->stage[stage].cb_offset, bytes};
}

static u32 asagiri_read_le32(const u8* p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static u32 asagiri_cs_code_size(uint64_t address) {
    if (address < ASAGIRI_SHADER_CS_HEADER_OFFSET) return ASAGIRI_SHADER_CS_CODE_BYTES;
    const u8* hdr = gmem_host(address - ASAGIRI_SHADER_CS_HEADER_OFFSET, 8);
    if (!hdr || asagiri_read_le32(hdr) != ASAGIRI_SHADER_CS_HEADER_MAGIC) return ASAGIRI_SHADER_CS_CODE_BYTES;
    const u32 declared = asagiri_read_le32(hdr + 4);
    if (declared < ASAGIRI_SHADER_CS_DECLARED_MIN || declared > ASAGIRI_SHADER_CS_CODE_BYTES ||
        (declared & ASAGIRI_SHADER_CS_DECLARED_MASK) || !gmem_host(address, declared))
        return ASAGIRI_SHADER_CS_CODE_BYTES;
    return declared;
}

static u8* asagiri_code_buf_acquire(void) {
    pm_lock(&g_asagiri_shader_lock);
    u8* buf = g_asagiri_code_pool_count ? g_asagiri_code_pool[--g_asagiri_code_pool_count] : NULL;
    pm_unlock(&g_asagiri_shader_lock);
    return buf ? buf : malloc(ASAGIRI_SHADER_CODE_BUF_BYTES);
}

static void asagiri_code_buf_release(u8* buf) {
    if (!buf) return;
    pm_lock(&g_asagiri_shader_lock);
    if (g_asagiri_code_pool_count < ASAGIRI_SHADER_CODE_POOL_MAX &&
        !__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST)) {
        g_asagiri_code_pool[g_asagiri_code_pool_count++] = buf;
        buf = NULL;
    }
    pm_unlock(&g_asagiri_shader_lock);
    free(buf);
}

static int asagiri_shader_cb_read(u32 index, u32 offset, u32* out) {
    const AsagiriShaderCb1 cb = t_asagiri_brx_cb1;
    if (index != 1 || !out || cb.bytes < 4u || offset > cb.bytes - 4u) return 0;
    const u8* p = gmem_host(cb.address + offset, 4u);
    if (!p) return 0;
    *out = asagiri_read_le32(p);
    return 1;
}

static asagiri_result asagiri_shader_translate(uint32_t code_offset, AsagiriShaderCb1 cb1, int tr_stage,
                                               uint8_t early_fragment_tests, const uint32_t compute_block[3],
                                               uint32_t compute_shared, ShaderInfo* si, u32** out_words,
                                               size_t* out_word_count, const char** out_reason) {
    u8* code = asagiri_code_buf_acquire();
    if (!code) {
        *out_reason = "out of memory for the shader code";
        return ASAGIRI_RESULT_OUT_OF_MEMORY;
    }
    const uint64_t code_address = NVN_SHADER_REGION_BASE + (uint64_t)code_offset;
    u32 max_bytes = ASAGIRI_SHADER_CODE_BYTES;
    if (tr_stage == ST_CS) {
        /* Compute instructions have no graphics header. Supply the space the translator skips. */
        const u32 bytes = asagiri_cs_code_size(code_address);
        memset(code, 0, ASAGIRI_SHADER_CS_PREFIX_BYTES);
        gmem_read_code_raw(code_address, code + ASAGIRI_SHADER_CS_PREFIX_BYTES, bytes);
        max_bytes = ASAGIRI_SHADER_CS_PREFIX_BYTES + bytes;
    } else {
        gmem_read_code_raw(code_address, code, max_bytes);
    }
    /* shader_get initialized the stage inputs from the live program under the object lock. */
    if (tr_stage == ST_FS) si->early_fragment_tests = early_fragment_tests;
    if (tr_stage == ST_CS) {
        for (uint32_t i = 0; i < ASAGIRI_COMPUTE_BLOCK_AXES; i++) si->cs_local[i] = compute_block[i];
        si->shared_size = (int)compute_shared;
    }
    VkCbReads reads = {0};
    size_t word_count = 0;
    t_asagiri_brx_cb1 = cb1;
    u32* spv = vk_translate_spirv(code, max_bytes, tr_stage, si, &word_count, asagiri_shader_cb_read,
                                  &reads);
    t_asagiri_brx_cb1 = (AsagiriShaderCb1){0};
    free(reads.r);
    asagiri_code_buf_release(code);
    if (!spv || si->unsupported) {
        *out_reason = si->first_unsupported[0] ? si->first_unsupported : "shader translation failed";
        free(spv);
        return ASAGIRI_RESULT_UNSUPPORTED;
    }
    if (word_count == 0) {
        *out_reason = "shader translation returned no words";
        free(spv);
        return ASAGIRI_RESULT_UNSUPPORTED;
    }
    *out_words = spv;
    *out_word_count = word_count;
    return ASAGIRI_RESULT_OK;
}

static size_t asagiri_shader_hash(uint64_t address, uint64_t generation, uint32_t stage) {
    uint64_t h = address ^ (generation * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)stage * 0xBF58476D1CE4E5B9ull);
    h ^= h >> 30;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 27;
    h *= 0x94D049BB133111EBull;
    return (size_t)(h ^ (h >> 31));
}

static AsagiriShaderEntry* asagiri_shader_cache_find_locked(uint64_t address, uint64_t generation, uint32_t stage) {
    const AsagiriShaderTable* t = &g_asagiri_shader_tab;
    if (!t->cap) return NULL;
    size_t i = asagiri_shader_hash(address, generation, stage) & (t->cap - 1);
    while (t->slots[i].state != ASAGIRI_SHADER_SLOT_EMPTY) {
        AsagiriShaderEntry* e = t->slots[i].entry;
        if (e && e->program_address == address && e->generation == generation && e->stage == stage) return e;
        i = (i + 1) & (t->cap - 1);
    }
    return NULL;
}

static int asagiri_shader_cache_full(const AsagiriShaderTable* t) {
    return (t->count + t->tombstones + 1) * 10 >= t->cap * 7;
}

/* The caller has checked for a duplicate and reserved space. Entries never move during a rehash. */
static void asagiri_shader_cache_insert_locked(AsagiriShaderTable* t, AsagiriShaderEntry* e) {
    size_t i = asagiri_shader_hash(e->program_address, e->generation, e->stage) & (t->cap - 1);
    while (t->slots[i].state == ASAGIRI_SHADER_SLOT_OCCUPIED) i = (i + 1) & (t->cap - 1);
    if (t->slots[i].state == ASAGIRI_SHADER_SLOT_TOMBSTONE) t->tombstones--;
    t->slots[i] = (AsagiriShaderSlot){ASAGIRI_SHADER_SLOT_OCCUPIED, e};
    t->count++;
}

/* Rebuild at the same capacity when deleted entries account for the load. */
static int asagiri_shader_cache_reserve_locked(void) {
    AsagiriShaderTable* t = &g_asagiri_shader_tab;
    if (!asagiri_shader_cache_full(t)) return 1;
    size_t cap = t->cap ? t->cap : ASAGIRI_SHADER_CACHE_MIN_CAP;
    if (t->count >= cap / 2) cap *= 2;
    AsagiriShaderTable next = {.cap = cap, .slots = calloc(cap, sizeof *next.slots)};
    if (!next.slots) return 0;
    for (size_t i = 0; i < t->cap; i++)
        if (t->slots[i].state == ASAGIRI_SHADER_SLOT_OCCUPIED) asagiri_shader_cache_insert_locked(&next, t->slots[i].entry);
    free(t->slots);
    *t = next;
    return 1;
}

static void asagiri_shader_fill(const AsagiriShaderEntry* entry, asagiri_shader* out_shader) {
    out_shader->size = (uint32_t)sizeof *out_shader;
    out_shader->version = ASAGIRI_INTERFACE_VERSION;
    out_shader->spirv_words = entry->spirv_words;
    out_shader->spirv_word_count = entry->spirv_word_count;
    out_shader->binding_layout = entry->binding_layout;
    out_shader->binding_layout_size = entry->binding_layout_size;
}

static int asagiri_shader_cache_get(uint64_t program_address, uint64_t generation, uint32_t stage,
                                    asagiri_shader* out_shader) {
    pm_lock(&g_asagiri_shader_lock);
    const AsagiriShaderEntry* entry = asagiri_shader_cache_find_locked(program_address, generation, stage);
    const int found = entry != NULL;
    if (found) asagiri_shader_fill(entry, out_shader);
    pm_unlock(&g_asagiri_shader_lock);
    return found;
}

static void asagiri_shader_entry_free(AsagiriShaderEntry* entry) {
    free(entry->spirv_words);
    free(entry->binding_layout);
    free(entry);
}

static void asagiri_shaders_free(AsagiriShaderEntry* list) {
    while (list) {
        AsagiriShaderEntry* next = list->next;
        asagiri_shader_entry_free(list);
        list = next;
    }
}

/* Entries are no longer discoverable. Only submissions already on the list can hold their pointers.
   The newest token is at the head because insertion assigns it under the same lock. */
static void asagiri_shaders_retire(AsagiriShaderEntry* removed) {
    if (!removed) return;
    pm_lock(&g_asagiri_in_flight_lock);
    if (g_asagiri_in_flight) {
        while (removed) {
            AsagiriShaderEntry* entry = removed;
            removed = entry->next;
            entry->retire_after_token = g_asagiri_in_flight->sync_token;
            entry->next = g_asagiri_retired_shaders;
            g_asagiri_retired_shaders = entry;
        }
    }
    pm_unlock(&g_asagiri_in_flight_lock);
    asagiri_shaders_free(removed);
}

/* Completions may arrive out of order. Newer submissions need not delay retirement. */
static AsagiriShaderEntry* asagiri_retired_shaders_take_ready_locked(void) {
    if (!g_asagiri_retired_shaders) return NULL;
    uint64_t oldest = UINT64_MAX;
    for (const AsagiriInFlight* e = g_asagiri_in_flight; e; e = e->next)
        if (e->sync_token < oldest) oldest = e->sync_token;
    AsagiriShaderEntry* ready = NULL;
    AsagiriShaderEntry** link = &g_asagiri_retired_shaders;
    while (*link) {
        AsagiriShaderEntry* e = *link;
        if (!g_asagiri_in_flight || e->retire_after_token < oldest) {
            *link = e->next;
            e->next = ready;
            ready = e;
        } else {
            link = &e->next;
        }
    }
    return ready;
}

void nvn_asagiri_shader_cache_remove(uint64_t program_address) {
    AsagiriShaderEntry* removed = NULL;
    pm_lock(&g_asagiri_shader_lock);
    AsagiriShaderTable* t = &g_asagiri_shader_tab;
    for (size_t i = 0; i < t->cap; i++) {
        AsagiriShaderEntry* entry = t->slots[i].entry;
        if (!entry || entry->program_address != program_address) continue;
        t->slots[i] = (AsagiriShaderSlot){ASAGIRI_SHADER_SLOT_TOMBSTONE, NULL};
        t->count--;
        t->tombstones++;
        entry->next = removed;
        removed = entry;
    }
    pm_unlock(&g_asagiri_shader_lock);
    asagiri_shaders_retire(removed);
}

static void asagiri_shader_cache_clear(void) {
    pm_lock(&g_asagiri_shader_lock);
    while (g_asagiri_code_pool_count) free(g_asagiri_code_pool[--g_asagiri_code_pool_count]);
    const AsagiriShaderTable old = g_asagiri_shader_tab;
    g_asagiri_shader_tab = (AsagiriShaderTable){0};
    pm_unlock(&g_asagiri_shader_lock);
    for (size_t i = 0; i < old.cap; i++)
        if (old.slots[i].state == ASAGIRI_SHADER_SLOT_OCCUPIED) asagiri_shader_entry_free(old.slots[i].entry);
    free(old.slots);
}

static int asagiri_stage_translate(uint32_t stage) {
    switch (stage) {
    case NVN_PROGRAM_STAGE_VERTEX: return ST_VS;
    case NVN_PROGRAM_STAGE_FRAGMENT: return ST_FS;
    case NVN_PROGRAM_STAGE_GEOMETRY: return ST_GS;
    case NVN_PROGRAM_STAGE_TESS_CONTROL: return ST_TCS;
    case NVN_PROGRAM_STAGE_TESS_EVALUATION: return ST_TES;
    case NVN_PROGRAM_STAGE_COMPUTE: return ST_CS;
    default: return ASAGIRI_STAGE_INVALID;
    }
}

/* SetShaders reads header + NVN_PROGRAM_XFB_HEADER_OFFSET in program_append_xfb_words. Use that
   revision's validated copy under objs_lock. The guest can reuse the header before shader_get.
   Decode the four control and optional layout packets as vk/render.c's xfb_key sees them. */
static const char* asagiri_vertex_xfb(const ProgramRec* program, ShXfb* xfb) {
    const uint32_t n = program->xfb_word_count;
    if (!n) return NULL;
    const char* invalid = "invalid vertex transform feedback layout";
    if (program->word_count > NVN_PROGRAM_WORDS_MAX || n > program->word_count || n > NVN_PROGRAM_XFB_WORDS_MAX)
        return invalid;
    const uint32_t* words = program->words + (program->word_count - n);
    uint32_t at = 0;
    for (uint32_t i = 0; i < NVN_PROGRAM_XFB_STREAMS; i++) {
        const uint32_t ctrl = NVN_PROGRAM_XFB_METHOD_FIRST + NVN_PROGRAM_XFB_METHOD_STREAM_STEP * i;
        if (n - at < 4 || words[at] != (NVN_PROGRAM_XFB_WORD_HEADER | ctrl)) return invalid;
        const uint32_t stride = words[at + 3];
        if (stride > UINT16_MAX || (stride & 3) || words[at + 2] != stride / 4) return invalid;
        at += 4;
        const uint32_t layout = NVN_PROGRAM_XFB_METHOD_LAYOUT_FIRST + NVN_PROGRAM_XFB_METHOD_LAYOUT_STEP * i;
        if (at == n || (words[at] & 0xffffu) != layout) continue;
        const uint32_t header = words[at++];
        const uint32_t packed = (header ^ NVN_PROGRAM_XFB_WORD_LAYOUT_HEADER) >> 16;
        if (!packed || packed > NVN_PROGRAM_XFB_LAYOUT_WORDS_MAX || packed > n - at || packed > (stride + 12) / 16)
            return invalid;
        if (!g_vk.has_xfb) return "vertex capture requires VK_EXT_transform_feedback";
        xfb->stride[i] = (uint16_t)stride;
        xfb->count[i] = (uint8_t)(stride / 4 > SH_XFB_SLOTS ? SH_XFB_SLOTS : stride / 4);
        for (uint32_t j = 0; j < packed * 4; j++)
            xfb->layout[i][j] = (uint8_t)(words[at + j / 4] >> ((j % 4) * 8));
        at += packed;
    }
    return at == n ? NULL : invalid;
}

static asagiri_result asagiri_cb_shader_get(void* user_data, uint64_t program_address, uint64_t program_generation,
                                            uint32_t stage, asagiri_shader* out_shader) {
    (void)user_data;
    if (!out_shader) {
        WARN("asagiri: shader_get refused: out_shader is NULL\n");
        return ASAGIRI_RESULT_INVALID_ARGUMENT;
    }
    if (stage >= NVN_PROGRAM_STAGES) {
        WARN("asagiri: shader_get refused program=%llx: stage %u is not valid\n",
             (unsigned long long)program_address, stage);
        return ASAGIRI_RESULT_INVALID_ARGUMENT;
    }
    if (program_generation == 0 || program_generation > UINT32_MAX) {
        WARN("asagiri: shader_get refused program=%llx: generation %llu is not valid\n",
             (unsigned long long)program_address, (unsigned long long)program_generation);
        return ASAGIRI_RESULT_INVALID_ARGUMENT;
    }
    const int tr_stage = asagiri_stage_translate(stage);
    if (tr_stage == ASAGIRI_STAGE_INVALID) {
        WARN("asagiri: shader_get refused program=%llx stage=%u: the stage is not supported\n",
             (unsigned long long)program_address, stage);
        return ASAGIRI_RESULT_UNSUPPORTED;
    }
    NvnObjTab* objs = nvn_asagiri_objtab();
    PMutex* lock = nvn_asagiri_objs_lock();
    if (!objs || !lock) {
        WARN("asagiri: shader_get refused program=%llx stage=%u: the object table is not available\n",
             (unsigned long long)program_address, stage);
        return ASAGIRI_RESULT_UNSUPPORTED;
    }
    asagiri_result refused = ASAGIRI_RESULT_UNSUPPORTED;
    const char* reason = NULL;
    uint32_t code_offset = 0;
    AsagiriShaderCb1 cb1 = {0};
    uint8_t early_fragment_tests = 0;
    uint32_t compute_block[ASAGIRI_COMPUTE_BLOCK_AXES] = {0};
    uint32_t compute_shared = 0;
    uint32_t shader_revision = 0;
    ShaderInfo si;
    pm_lock_shared(lock);
    const NvnObj* object = nvn_objtab_find(objs, program_address);
    if (!object || object->kind != (uint32_t)NVN_OBJ_PROGRAM || !object->data) {
        reason = "the address does not name a live program";
    } else if (!nvn_objtab_valid(objs, program_address, (uint32_t)program_generation)) {
        reason = "the generation does not match the program";
        refused = ASAGIRI_RESULT_INVALID_ARGUMENT;
    } else {
        const ProgramRec* program = object->data;
        if (!(program->stage_mask & (1u << stage))) {
            reason = "the program has no such stage";
        } else if (asagiri_shader_cache_get(program_address, program_generation, stage, out_shader)) {
            pm_unlock_shared(lock);
            return ASAGIRI_RESULT_OK;
        } else {
            memset(&si, 0, sizeof si);
            if (stage == NVN_PROGRAM_STAGE_VERTEX) reason = asagiri_vertex_xfb(program, &si.xfb);
            code_offset = program->stage[stage].code_offset;
            cb1 = asagiri_shader_cb1(program, stage);
            early_fragment_tests = program->early_fragment_tests;
            for (uint32_t i = 0; i < ASAGIRI_COMPUTE_BLOCK_AXES; i++) compute_block[i] = program->compute_block[i];
            compute_shared = program->compute_shared_bytes;
            shader_revision = program->shader_revision;
        }
    }
    pm_unlock_shared(lock);
    if (reason) {
        WARN("asagiri: shader_get refused program=%llx generation=%llu stage=%u: %s\n",
             (unsigned long long)program_address, (unsigned long long)program_generation, stage, reason);
        return refused;
    }
    u32* words = NULL;
    size_t word_count = 0;
    const char* xlate_reason = NULL;
    asagiri_result result = asagiri_shader_translate(code_offset, cb1, tr_stage, early_fragment_tests,
                                                     compute_block, compute_shared, &si, &words, &word_count,
                                                     &xlate_reason);
    if (result != ASAGIRI_RESULT_OK) {
        WARN("asagiri: shader_get refused program=%llx stage=%u: %s\n", (unsigned long long)program_address, stage,
             xlate_reason);
        return result;
    }
    void* layout = NULL;
    size_t layout_size = 0;
    const int has_rs = tr_stage == ST_FS && asagiri_spirv_has_binding(words, word_count, SNX_VKB_RS);
    if (!asagiri_binding_layout_build(&si, stage, tr_stage, has_rs, &layout, &layout_size)) {
        free(words);
        WARN("asagiri: shader_get refused program=%llx stage=%u: out of memory for the binding layout\n",
             (unsigned long long)program_address, stage);
        return ASAGIRI_RESULT_OUT_OF_MEMORY;
    }
    AsagiriShaderEntry* entry = calloc(1, sizeof *entry);
    if (!entry) {
        free(words);
        free(layout);
        WARN("asagiri: shader_get refused program=%llx stage=%u: out of memory for the shader cache\n",
             (unsigned long long)program_address, stage);
        return ASAGIRI_RESULT_OUT_OF_MEMORY;
    }
    entry->program_address = program_address;
    entry->generation = program_generation;
    entry->stage = stage;
    entry->spirv_words = words;
    entry->spirv_word_count = word_count;
    entry->binding_layout = layout;
    entry->binding_layout_size = layout_size;
retry_insert:
    /* Recheck liveness and shader revision atomically with cache insertion: hold objs_lock from the check
       through insertion under g_asagiri_shader_lock (object-lock-before-cache-lock order). */
    pm_lock_shared(lock);
    const NvnObj* check_obj = nvn_objtab_find(objs, program_address);
    const int still_live = check_obj && check_obj->kind == (uint32_t)NVN_OBJ_PROGRAM && check_obj->data &&
                           nvn_objtab_valid(objs, program_address, (uint32_t)program_generation);
    const uint32_t current_revision =
        still_live ? ((const ProgramRec*)check_obj->data)->shader_revision : 0;
    if (!still_live || current_revision != shader_revision) {
        pm_unlock_shared(lock);
        free(words);
        free(layout);
        free(entry);
        WARN("asagiri: shader_get refused program=%llx generation=%llu stage=%u: %s during translation\n",
             (unsigned long long)program_address, (unsigned long long)program_generation, stage,
             !still_live ? "the program was removed" : "the shader was updated");
        return ASAGIRI_RESULT_UNSUPPORTED;
    }
    pm_lock(&g_asagiri_shader_lock);
    AsagiriShaderEntry* existing = asagiri_shader_cache_find_locked(program_address, program_generation, stage);
    if (existing) {
        asagiri_shader_fill(existing, out_shader);
        pm_unlock(&g_asagiri_shader_lock);
        pm_unlock_shared(lock);
        free(words);
        free(layout);
        free(entry);
        return ASAGIRI_RESULT_OK;
    }
    if (asagiri_shader_cache_full(&g_asagiri_shader_tab)) {
        /* Allocate without the object lock. A writer may change the program while we grow. */
        pm_unlock(&g_asagiri_shader_lock);
        pm_unlock_shared(lock);
        pm_lock(&g_asagiri_shader_lock);
        const int reserved = asagiri_shader_cache_reserve_locked();
        pm_unlock(&g_asagiri_shader_lock);
        if (reserved) goto retry_insert;
        asagiri_shader_entry_free(entry);
        return ASAGIRI_RESULT_OUT_OF_MEMORY;
    }
    asagiri_shader_cache_insert_locked(&g_asagiri_shader_tab, entry);
    asagiri_shader_fill(entry, out_shader);
    pm_unlock(&g_asagiri_shader_lock);
    pm_unlock_shared(lock);
    return ASAGIRI_RESULT_OK;
}

static void asagiri_cb_submission_done(void* user_data, uint64_t sync_token) {
    (void)user_data;
    asagiri_effects_retire_submission(sync_token);
    pm_lock(&g_asagiri_in_flight_lock);
    AsagiriInFlightDone done = asagiri_in_flight_take(sync_token);
    if (done.was_current && g_asagiri_current_sync_done) *g_asagiri_current_sync_done = 1;
    AsagiriShaderEntry* ready = asagiri_retired_shaders_take_ready_locked();
    pm_unlock(&g_asagiri_in_flight_lock);
    asagiri_shaders_free(ready);
    if (!done.fence) {
        WARN("asagiri: submission_done for unknown sync token %llu\n", (unsigned long long)sync_token);
        return;
    }
    asagiri_fence_release(done.fence, 1);
    if (done.has_syncpoint && !done.was_current) syncpt_incr(done.syncpoint_id);
}

static void asagiri_cb_frame_done(void* user_data, uint64_t frame_number) {
    (void)user_data;
    pm_lock(&g_asagiri_in_flight_lock);
    if (frame_number > g_asagiri_present_ready_frame) {
        g_asagiri_present_ready_frame = frame_number;
        pc_signal(&g_asagiri_present_done);
    }
    pm_unlock(&g_asagiri_in_flight_lock);
}

static void asagiri_cb_effect_point(void* user_data, const char* point_name, asagiri_vulkan_handle command_buffer,
                                    const asagiri_target* targets, uint32_t target_count) {
    (void)user_data;
    if (!point_name || command_buffer == 0) return;
    if (target_count && !targets) {
        WARN("asagiri: effect_point %s refused: target array is NULL (count %u)\n", point_name, target_count);
        return;
    }
    AsagiriEffectTargetDesc stack[ASAGIRI_EFFECT_CALLBACK_TARGET_MAX];
    if (target_count > ASAGIRI_EFFECT_CALLBACK_TARGET_MAX) {
        LOG_LIMIT(1, "asagiri: effect_point %s has %u targets, only the first %u are visible\n", point_name,
                  target_count, ASAGIRI_EFFECT_CALLBACK_TARGET_MAX);
        target_count = ASAGIRI_EFFECT_CALLBACK_TARGET_MAX;
    }
    for (uint32_t i = 0; i < target_count; i++) {
        stack[i] = (AsagiriEffectTargetDesc){.name = targets[i].name,
                                             .image = targets[i].image,
                                             .semaphore = targets[i].semaphore,
                                             .layout = targets[i].layout,
                                             .width = targets[i].width,
                                             .height = targets[i].height};
    }
    asagiri_effects_on_effect_point(point_name, (VkCommandBuffer)(uintptr_t)command_buffer, stack, target_count);
}

static void asagiri_cb_log(void* user_data, asagiri_log_level level, const char* message) {
    (void)user_data;
    const char* name = "log";
    if (level == ASAGIRI_LOG_INFO) name = "info";
    else if (level == ASAGIRI_LOG_WARNING) name = "warning";
    else if (level == ASAGIRI_LOG_ERROR) name = "error";
    LOG("asagiri: %s: %s\n", name, message ? message : "(null)");
}

#define ASAGIRI_CB_STACK_MAX 16u
static void asagiri_cb_command_buffers_ready(void* user_data, uint64_t sync_token,
                                             const asagiri_vulkan_handle* command_buffers,
                                             uint32_t command_buffer_count) {
    (void)user_data;
    if (command_buffer_count && !command_buffers)
        fatal("vulkan: Asagiri's command_buffers_ready has a NULL array (count %u)", command_buffer_count);
    pm_lock(&g_asagiri_in_flight_lock);
    AsagiriInFlight* entry = asagiri_in_flight_find_locked(sync_token);
    const VkFence fence = entry ? entry->fence : VK_NULL_HANDLE;
    const VkSemaphoreSubmitInfo wait = entry ? entry->wait_sem : (VkSemaphoreSubmitInfo){0};
    const VkSemaphoreSubmitInfo signal = entry ? entry->signal_sem : (VkSemaphoreSubmitInfo){0};
    const int is_present_frame = entry ? entry->is_present_frame : 0;
    const uint64_t frame_number = entry ? entry->frame_number : 0;
    if (entry) entry->submitted_to_queue = ASAGIRI_SUBMITTING;
    pm_unlock(&g_asagiri_in_flight_lock);
    if (fence == VK_NULL_HANDLE)
        fatal("vulkan: Asagiri's command_buffers_ready has no fence for sync token %llu",
              (unsigned long long)sync_token);
    asagiri_effects_mark_recorded(sync_token);
    VkCommandBuffer stack_cbs[ASAGIRI_CB_STACK_MAX];
    VkCommandBuffer* cbs = NULL;
    if (command_buffer_count) {
        cbs = command_buffer_count <= ASAGIRI_CB_STACK_MAX ? stack_cbs : calloc(command_buffer_count, sizeof *cbs);
        if (!cbs) fatal("vulkan: out of memory for Asagiri's %u command buffers", command_buffer_count);
        for (uint32_t i = 0; i < command_buffer_count; i++)
            cbs[i] = (VkCommandBuffer)(uintptr_t)command_buffers[i];
    }
    const VkResult result = vk_submit_external_cbs_ex(cbs, command_buffer_count, wait.semaphore ? &wait : NULL,
                                                       !!wait.semaphore, signal.semaphore ? &signal : NULL,
                                                       !!signal.semaphore, fence);
    pm_lock(&g_asagiri_in_flight_lock);
    entry->submitted_to_queue = result == VK_SUCCESS ? ASAGIRI_SUBMITTED : ASAGIRI_RECORDING;
    if (result == VK_SUCCESS && g_nvn_asagiri_async_present && is_present_frame &&
        frame_number > g_asagiri_present_ready_frame) {
        g_asagiri_present_ready_frame = frame_number;
        pc_signal(&g_asagiri_present_done);
    }
    pm_unlock(&g_asagiri_in_flight_lock);
    if (cbs != stack_cbs) free(cbs);
    if (result == VK_ERROR_DEVICE_LOST) fatal("vulkan: the GPU device was lost (driver reset or crash)");
    if (result != VK_SUCCESS) fatal("vulkan: Asagiri's command buffer submission failed (result %d)", (int)result);
}

static void texel_drain(asagiri* instance);
static asagiri_result asagiri_cb_submit_readback(void* user_data, asagiri_vulkan_handle command_buffer,
                                                 asagiri_vulkan_handle fence) {
    (void)user_data;
    if (command_buffer == 0 || fence == 0) {
        WARN("asagiri: submit_readback refused: command buffer or fence is 0\n");
        return ASAGIRI_RESULT_INVALID_ARGUMENT;
    }
    if (!g_vk.dev || !g_vk.gfx) {
        WARN("asagiri: submit_readback refused: Vulkan device or graphics queue is missing\n");
        return ASAGIRI_RESULT_UNSUPPORTED;
    }
    asagiri* instance = asagiri_instance_load();
    if (instance) texel_drain(instance);
    const VkCommandBuffer cbs[1] = {(VkCommandBuffer)(uintptr_t)command_buffer};
    const VkResult result = vk_submit_external_cbs(cbs, 1u, (VkFence)(uintptr_t)fence);
    if (result == VK_SUCCESS) return ASAGIRI_RESULT_OK;
    if (result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY) {
        WARN("asagiri: submit_readback failed: out of memory (result %d)\n", (int)result);
        return ASAGIRI_RESULT_OUT_OF_MEMORY;
    }
    if (result == VK_ERROR_DEVICE_LOST) fatal("vulkan: the GPU device was lost (driver reset or crash)");
    WARN("asagiri: submit_readback failed (result %d)\n", (int)result);
    return ASAGIRI_RESULT_UNSUPPORTED;
}

static int g_asagiri_profile_on;
static uint64_t g_asagiri_rb_last_ms;
static uint64_t g_asagiri_rb_frames;
static uint64_t g_asagiri_rb_calls[NVN_ASAGIRI_RB_COUNT];
static uint64_t g_asagiri_rb_total_calls;
static uint64_t g_asagiri_rb_all_calls;
static uint64_t g_asagiri_rb_total_entries;
static uint64_t g_asagiri_rb_inv_skip_mp;
static uint64_t g_asagiri_rb_inv_skip_buf;
static uint64_t g_asagiri_rb_lazy_sync_ns;
static uint64_t g_asagiri_rb_lazy_ww_ns;
static uint64_t g_asagiri_rb_lazy_inv_ns;
static uint64_t g_asagiri_rb_lazy_pub_ns;
static uint64_t g_asagiri_rb_lazy_pub_ow_ns;
static uint64_t g_asagiri_rb_lazy_pub_ww_ns;
static uint64_t g_asagiri_rb_lazy_new_n;
static uint64_t g_asagiri_rb_lazy_live_n;
static uint64_t g_asagiri_rb_lazy_dirty_n;
static uint64_t g_asagiri_rb_lazy_inv_calls;
static uint64_t g_asagiri_rb_lazy_submits;
static uint64_t g_asagiri_rb_land_gmem_ns;
static uint64_t g_asagiri_rb_ser_ns;
static uint64_t g_asagiri_rb_ser_gen_ns;
static uint64_t g_asagiri_rb_sub_ns;
static uint64_t g_asagiri_rb_pw_ns;
static uint64_t g_asagiri_rb_pr_ns;
static uint64_t g_asagiri_rb_pc_ns;
static uint64_t g_asagiri_rb_ww_buf_ns;
static uint64_t g_asagiri_rb_ww_buf_inv_calls;
static uint64_t g_asagiri_rb_tex_w_ns;
static uint64_t g_asagiri_rb_tex_w_inv;
static uint64_t g_asagiri_rb_tex_w_fp;
static uint64_t g_asagiri_rb_tex_w_n;

typedef struct {
    uint64_t tex_handle;
    uint64_t pool_handle;
    uint64_t gva;
    uint64_t alias_gva;
    uint64_t size;
    uint64_t hash_lo;
    uint64_t hash_hi;
    uint32_t generation;
    uint32_t wseen;
    uint8_t has_hash;
    uint8_t is_atlas_candidate, flush_dirty;
} AsagiriTexWatchEntry;

/* Leaf-only lock: never acquired while holding objs_lock or vk_lock, and never held across
   vk_lock, gmem_host, guest hashing, or asagiri_range_need_write. */
static PMutex g_tex_watch_lock = PMUTEX_INIT;
static AsagiriTexWatchEntry* g_tex_watch;
static size_t g_tex_watch_len, g_tex_watch_cap;
static size_t g_tex_watch_count; /* atomic snapshot of g_tex_watch_len for lock-free empty check */
/* Submit-thread-only scratch buffers for asagiri_tex_watch_prepare; freed on shutdown. */
static AsagiriTexWatchEntry* g_tex_watch_snap;
static const u8** g_tex_watch_hosts;
static u64* g_tex_watch_lens;
static uint8_t* g_tex_watch_dirty;
static size_t g_tex_watch_snap_cap;

static asagiri* asagiri_range_admit(void);
static void asagiri_range_leave(void);
static void asagiri_range_send_admitted(asagiri*, uint64_t, uint64_t, int);

enum { TEXEL_CAP = 256 };
typedef struct { u64 address, size; } TexelRange;
typedef struct { u64 sequence; TexelRange range; } TexelSlot;
static TexelSlot g_texel_ring[TEXEL_CAP];
static PMutex g_texel_drain_lock = PMUTEX_INIT;
static u64 g_texel_head, g_texel_tail, g_texel_ticket, g_texel_done;

/* A sticky bit per 64 KiB region, folded for large address spaces. Collisions and stale GPU reports
   only force extra notices. Track CPU aliases as well as the reported GPU address until teardown. */
static u64 g_texel_gpu[1u << 16];
static int texel_gpu_pages(u64 address, u64 size, int mark) {
    if (!size || address > UINT64_MAX - size) return 1;
    const u64 last = (address + size - 1) >> 16;
    for (u64 page = address >> 16; page <= last; page++) {
        u64* word = &g_texel_gpu[(page >> 6) & 65535u];
        const u64 bit = UINT64_C(1) << (page & 63u);
        if (mark) __atomic_fetch_or(word, bit, __ATOMIC_RELEASE);
        else if (__atomic_load_n(word, __ATOMIC_ACQUIRE) & bit) return 1;
    }
    return 0;
}

int nvn_asagiri_texel_owned(u64 cpu, u64 size, const u64 addresses[3]) {
    if (!cpu || own_watch_overlaps(cpu, size) || texel_gpu_pages(cpu, size, 0)) return 1;
    for (int i = 0; i < 3; i++)
        if (addresses[i] && texel_gpu_pages(addresses[i], size, 0)) return 1;
    return 0;
}

static void texel_init(int enabled) {
    if (enabled) {
        for (u64 i = 0; i < TEXEL_CAP; i++) g_texel_ring[i].sequence = i;
        g_texel_head = g_texel_tail = g_texel_ticket = g_texel_done = 0;
        for (size_t i = 0; i < sizeof g_texel_gpu / sizeof *g_texel_gpu; i++)
            __atomic_store_n(&g_texel_gpu[i], 0, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&g_nvn_texel_defer, enabled, __ATOMIC_RELEASE);
}

/* Snapshot a finite prefix. Never skip a publication hole. Tickets order delivery after unlocking
   and make even an empty reader wait for ranges another consumer has already copied out. */
static void texel_drain_to(asagiri* instance, const TexelRange* overflow) {
    const u64 target = __atomic_load_n(&g_texel_tail, __ATOMIC_ACQUIRE);
    for (;;) {
        TexelRange batch[64];
        unsigned n = 0;
        pm_lock(&g_texel_drain_lock);
        while (g_texel_head < target && n < 64) {
            TexelSlot* slot = &g_texel_ring[g_texel_head % TEXEL_CAP];
            if (__atomic_load_n(&slot->sequence, __ATOMIC_ACQUIRE) != g_texel_head + 1) break;
            batch[n++] = slot->range;
            __atomic_store_n(&slot->sequence, g_texel_head + TEXEL_CAP, __ATOMIC_RELEASE);
            g_texel_head++;
        }
        const int complete = g_texel_head >= target;
        const u64 ticket = g_texel_ticket++;
        pm_unlock(&g_texel_drain_lock);
        while (__atomic_load_n(&g_texel_done, __ATOMIC_ACQUIRE) != ticket) asagiri_wait_step();
        for (unsigned i = 0; i < n; i++)
            asagiri_range_send_admitted(instance, batch[i].address, batch[i].size, 1);
        if (complete && overflow)
            asagiri_range_send_admitted(instance, overflow->address, overflow->size, 1);
        __atomic_store_n(&g_texel_done, ticket + 1, __ATOMIC_RELEASE);
        if (complete) return;
        if (!n) asagiri_wait_step();
    }
}

static void texel_drain(asagiri* instance) {
    if (__atomic_load_n(&g_nvn_texel_defer, __ATOMIC_RELAXED)) texel_drain_to(instance, NULL);
}

void nvn_asagiri_texel_push(u64 address, u64 size) {
    asagiri* instance = asagiri_range_admit();
    if (!instance) return;
    const TexelRange range = {address, size};
    u64 pos = __atomic_load_n(&g_texel_tail, __ATOMIC_RELAXED);
    for (;;) {
        TexelSlot* slot = &g_texel_ring[pos % TEXEL_CAP];
        const u64 seq = __atomic_load_n(&slot->sequence, __ATOMIC_ACQUIRE);
        if (seq < pos) {
            texel_drain_to(instance, &range);
            break;
        }
        if (seq > pos) {
            pos = __atomic_load_n(&g_texel_tail, __ATOMIC_RELAXED);
            continue;
        }
        if (!__atomic_compare_exchange_n(&g_texel_tail, &pos, pos + 1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) continue;
        slot->range = range;
        __atomic_store_n(&slot->sequence, pos + 1, __ATOMIC_RELEASE);
        break;
    }
    asagiri_range_leave();
}

int nvn_asagiri_texel_flush(u64 handle, u32 generation, u64 size, const u64 addresses[3]) {
    int found = 0;
    pm_lock(&g_tex_watch_lock);
    for (size_t i = 0; i < g_tex_watch_len; i++) {
        AsagiriTexWatchEntry* w = &g_tex_watch[i];
        if (w->tex_handle != handle || w->generation != generation || w->size != size) continue;
        found = 1;
        for (int j = 0; j < 3; j++)
            if (addresses[j] && addresses[j] != w->gva && addresses[j] != w->alias_gva) found = 0;
        if (found) __atomic_store_n(&w->flush_dirty, 1, __ATOMIC_RELEASE);
        break;
    }
    pm_unlock(&g_tex_watch_lock);
    return found;
}

/* Teardown and snapshot allocation failure cannot rely on another prepare. Copy each explicit
   flush out of the leaf lock before issuing its bounded notices. */
static void texel_flush_remaining(asagiri* instance) {
    if (!__atomic_load_n(&g_nvn_texel_defer, __ATOMIC_RELAXED)) return;
    const size_t limit = __atomic_load_n(&g_tex_watch_count, __ATOMIC_ACQUIRE);
    for (size_t i = 0; i < limit; i++) {
        AsagiriTexWatchEntry item = {0};
        pm_lock(&g_tex_watch_lock);
        if (i < g_tex_watch_len && __atomic_exchange_n(&g_tex_watch[i].flush_dirty, 0, __ATOMIC_ACQ_REL)) {
            item = g_tex_watch[i];
            g_tex_watch[i].has_hash = 0;
        }
        pm_unlock(&g_tex_watch_lock);
        if (item.gva) asagiri_range_send_admitted(instance, item.gva, item.size, 1);
        if (item.alias_gva) asagiri_range_send_admitted(instance, item.alias_gva, item.size, 1);
    }
}

static void asagiri_tex_watch_free_all(void) {
    pm_lock(&g_tex_watch_lock);
    free(g_tex_watch);
    g_tex_watch = NULL;
    g_tex_watch_len = g_tex_watch_cap = 0;
    __atomic_store_n(&g_tex_watch_count, 0u, __ATOMIC_RELEASE);
    pm_unlock(&g_tex_watch_lock);
    free(g_tex_watch_snap);
    g_tex_watch_snap = NULL;
    free(g_tex_watch_hosts);
    g_tex_watch_hosts = NULL;
    free(g_tex_watch_lens);
    g_tex_watch_lens = NULL;
    free(g_tex_watch_dirty);
    g_tex_watch_dirty = NULL;
    g_tex_watch_snap_cap = 0;
}

void nvn_asagiri_tex_watch_set(uint64_t tex_handle, uint64_t pool_handle, uint64_t gva, uint64_t alias_gva,
                               uint64_t size, uint32_t generation, int is_atlas_candidate) {
    if (!tex_handle || !gva || !size) return;
    const AsagiriTexWatchEntry next = {
        .tex_handle = tex_handle,
        .pool_handle = pool_handle,
        .gva = gva,
        .alias_gva = alias_gva == gva ? 0 : alias_gva,
        .size = size,
        .hash_lo = 0,
        .hash_hi = 0,
        .generation = generation,
        .wseen = 0,
        .has_hash = 0,
        .is_atlas_candidate = is_atlas_candidate ? 1u : 0u,
    };
    pm_lock(&g_tex_watch_lock);
    for (size_t i = 0; i < g_tex_watch_len; i++) {
        if (g_tex_watch[i].tex_handle == tex_handle) {
            g_tex_watch[i] = next;
            pm_unlock(&g_tex_watch_lock);
            return;
        }
    }
    if (g_tex_watch_len == g_tex_watch_cap) {
        const size_t new_cap = g_tex_watch_cap ? g_tex_watch_cap * 2u : 64u;
        if (new_cap <= SIZE_MAX / sizeof *g_tex_watch) {
            AsagiriTexWatchEntry* grown = realloc(g_tex_watch, new_cap * sizeof *g_tex_watch);
            if (grown) {
                g_tex_watch = grown;
                g_tex_watch_cap = new_cap;
            }
        }
    }
    if (g_tex_watch_len < g_tex_watch_cap) {
        g_tex_watch[g_tex_watch_len++] = next;
        __atomic_store_n(&g_tex_watch_count, g_tex_watch_len, __ATOMIC_RELEASE);
    }
    pm_unlock(&g_tex_watch_lock);
}

void nvn_asagiri_tex_watch_remove(uint64_t tex_handle) {
    if (!tex_handle || !__atomic_load_n(&g_tex_watch_count, __ATOMIC_ACQUIRE)) return;
    pm_lock(&g_tex_watch_lock);
    for (size_t i = 0; i < g_tex_watch_len; i++) {
        if (g_tex_watch[i].tex_handle == tex_handle) {
            g_tex_watch[i] = g_tex_watch[--g_tex_watch_len];
            __atomic_store_n(&g_tex_watch_count, g_tex_watch_len, __ATOMIC_RELEASE);
            break;
        }
    }
    pm_unlock(&g_tex_watch_lock);
}

void nvn_asagiri_tex_watch_remove_pool(uint64_t pool_handle) {
    if (!pool_handle || !__atomic_load_n(&g_tex_watch_count, __ATOMIC_ACQUIRE)) return;
    pm_lock(&g_tex_watch_lock);
    size_t dst = 0;
    for (size_t i = 0; i < g_tex_watch_len; i++) {
        if (g_tex_watch[i].pool_handle != pool_handle) g_tex_watch[dst++] = g_tex_watch[i];
    }
    if (dst != g_tex_watch_len) {
        g_tex_watch_len = dst;
        __atomic_store_n(&g_tex_watch_count, g_tex_watch_len, __ATOMIC_RELEASE);
    }
    pm_unlock(&g_tex_watch_lock);
}

static void asagiri_tex_watch_hash128(const u8* data, u64 size, uint64_t* out_lo, uint64_t* out_hi) {
    uint64_t h0 = 0x9e3779b97f4a7c15ull ^ size;
    uint64_t h1 = 0xbf58476d1ce4e5b9ull ^ (size * 0x94d049bb133111ebull);
    u64 off = 0;
    while (off + 16u <= size) {
        uint64_t w0, w1;
        memcpy(&w0, data + off, 8);
        memcpy(&w1, data + off + 8, 8);
        h0 = (h0 ^ w0) * 0x9e3779b185ebca87ull;
        h0 ^= h0 >> 29;
        h1 = (h1 ^ w1) * 0xbf58476d1ce4e5b9ull;
        h1 ^= h1 >> 31;
        off += 16u;
    }
    if (off + 8u <= size) {
        uint64_t w0;
        memcpy(&w0, data + off, 8);
        h0 = (h0 ^ w0) * 0x9e3779b185ebca87ull;
        h0 ^= h0 >> 29;
        off += 8u;
    }
    if (off < size) {
        uint64_t tail = 0;
        memcpy(&tail, data + off, (size_t)(size - off));
        h1 = (h1 ^ tail) * 0xbf58476d1ce4e5b9ull;
        h1 ^= h1 >> 31;
    }
    h0 ^= h1 >> 27;
    h0 *= 0x94d049bb133111ebull;
    h0 ^= h0 >> 31;
    h1 ^= h0 >> 29;
    h1 *= 0x9e3779b185ebca87ull;
    h1 ^= h1 >> 30;
    *out_lo = h0;
    *out_hi = h1;
}

static uint64_t asagiri_mono_ns(void) {
#if defined(_WIN32)
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    const uint64_t f = (uint64_t)freq.QuadPart, q = (uint64_t)now.QuadPart;
    return f ? (q / f) * 1000000000u + ((q % f) * 1000000000u) / f : 0;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
#endif
}

static uint64_t asagiri_mono_ms(void) { return asagiri_mono_ns() / 1000000u; }

static int asagiri_profile_env_on(void) {
    const char* a = getenv("SNX_ARCEUS_ASAGIRI_PROFILE");
    if (a && a[0] == '1' && a[1] == '\0') return 1;
    const char* b = getenv("ASAGIRI_PROFILE");
    return b && b[0] == '1' && b[1] == '\0';
}

/* The GPU job owner also owns the report windows. Never use this state
   from completion, CPU acquire or watch invalidation callbacks. */
static struct {
    int on;
    uint64_t ordinal[2];
    B26Window windows[2];
} bridge_diag;

static OwnWatchRadix* g_pending_radix;
enum BridgeMode { BRIDGE_DIAG, BRIDGE_KEEP, BRIDGE_RADIX };

/* An isolated diagnostic overrides implicit defaults. Explicit requests
   still conflict, and a literal zero in either spelling rolls back that feature. */
enum { BRIDGE_AUTO = 2 };
static int bridge_feature(const char* plain, const char* prefixed) {
    if (!plain && !prefixed) return BRIDGE_AUTO;
    const int a = plain ? w26_flag(plain) : 1;
    const int b = prefixed ? w26_flag(prefixed) : 1;
    if (a < 0 || b < 0) return -1;
    return a && b;
}

static int bridge_requested(enum BridgeMode mode, const int flags[3]) {
    const int flag = flags[mode];
    if (flag <= 0) return flag;
    const int disabled = flag == BRIDGE_AUTO ? 0 : -1;
    if (mode == BRIDGE_DIAG) {
        if ((flags[BRIDGE_KEEP] && flags[BRIDGE_KEEP] != BRIDGE_AUTO) ||
            (flags[BRIDGE_RADIX] && flags[BRIDGE_RADIX] != BRIDGE_AUTO)) return -1;
        if (w26_flag(getenv("ASAGIRI_W26_PIN_VIEW")) || w26_flag(getenv("SNX_ARCEUS_ASAGIRI_W26_PIN_VIEW")) ||
            w26_flag(getenv("ASAGIRI_W26_STAGE_FAST")) || w26_flag(getenv("SNX_ARCEUS_ASAGIRI_W26_STAGE_FAST"))) return -1;
    } else if (flags[BRIDGE_DIAG] || flags[BRIDGE_KEEP] < 0 || flags[BRIDGE_RADIX] < 0) return disabled;
    const char* lazy = getenv("SNX_ARCEUS_ASAGIRI_LAZY_WATCH");
    const char* alias = getenv("ASAGIRI_PROFILE");
    if (ASAGIRI_INTERFACE_VERSION < 5u || SNX_ASAGIRI_TYPED_BINDS ||
        g_nvn_asagiri_lazy_watch != 2 || g_nvn_asagiri_ww_buffers || asagiri_effects_enabled() ||
        (lazy && strcmp(lazy, "2"))) return disabled;
    if (mode == BRIDGE_DIAG && (!g_asagiri_profile_on || (alias && w26_flag(alias) != 1) ||
        w26_flag(getenv("SNX_ARCEUS_ASAGIRI_PROFILE")) != 1 ||
        w26_flag(getenv("SNX_ARCEUS_PERF_TIMES")) != 1)) return -1;
    static const char* const conflicts[] = {
        "SNX_ARCEUS_PROFILE", "SNX_ARCEUS_W23_DIAG", "SNX_ARCEUS_W23_GATES_ONLY",
        "SNX_ARCEUS_W24_CV", "SNX_ARCEUS_W25_CV", "SNX_ARCEUS_W25_JOIN",
        "SNX_ARCEUS_W25_COUNT", "SNX_ARCEUS_W25_SPARSE", "SNX_ARCEUS_W26_JOIN",
        "ASAGIRI_WW_BUFFERS", "SNX_ARCEUS_ASAGIRI_WW_BUFFERS",
        "ASAGIRI_W24_DIAG", "SNX_ARCEUS_ASAGIRI_W24_DIAG",
        "ASAGIRI_W26_STAGE_DIAG", "SNX_ARCEUS_ASAGIRI_W26_STAGE_DIAG",
        "ASAGIRI_W26_PIN_DIAG", "SNX_ARCEUS_ASAGIRI_W26_PIN_DIAG",
        "ASAGIRI_W26_PIN_EPOCH_DIAG", "SNX_ARCEUS_ASAGIRI_W26_PIN_EPOCH_DIAG",
        "ASAGIRI_W26_DECODE_DIAG", "SNX_ARCEUS_ASAGIRI_W26_DECODE_DIAG",
        "ASAGIRI_W26_BUFFER_SHADOW", "SNX_ARCEUS_ASAGIRI_W26_BUFFER_SHADOW",
        "SNX_ARCEUS_ASAGIRI_W26_PUBLISH_PROBE", "SNX_ARCEUS_ASAGIRI_W26_WATCH_SORT",
        "SNX_ARCEUS_ASAGIRI_W26_SERIAL_LEAF",
        "ASAGIRI_W26_PIN_CACHE", "SNX_ARCEUS_ASAGIRI_W26_PIN_CACHE",
        "ASAGIRI_W26_DECODE_SMALL", "SNX_ARCEUS_ASAGIRI_W26_DECODE_SMALL",
        "ASAGIRI_W26_INTERVALS", "SNX_ARCEUS_ASAGIRI_W26_INTERVALS",
        "ASAGIRI_W26_PAGE_INDEX", "SNX_ARCEUS_ASAGIRI_W26_PAGE_INDEX",
        "ASAGIRI_W26_WRITE_MASK", "SNX_ARCEUS_ASAGIRI_W26_WRITE_MASK",
        "ASAGIRI_W26_FINISH_RUN", "SNX_ARCEUS_ASAGIRI_W26_FINISH_RUN"
    };
    for (size_t k = 0; k < sizeof conflicts / sizeof *conflicts; k++)
        if (w26_flag(getenv(conflicts[k]))) return disabled;
    return 1;
}

static void bridge_flush(void) {
    char line[2047];
    for (int kind = 0; kind < 2; kind++) {
        B26Window* w = &bridge_diag.windows[kind];
        if (!w->jobs) continue;
        for (unsigned part = 0; part < 3; ++part) {
            if (b26_format(line, sizeof line, w, kind, part)) LOG("%s\n", line);
            else WARN("w26-bridge: truncated=1\n");
        }
        *w = (B26Window){0};
    }
}

static void asagiri_rb_profile_note(NvnAsagiriReadCaller caller, int is_all, uint64_t entries) {
    if (!g_asagiri_profile_on) return;
    if ((unsigned)caller >= (unsigned)NVN_ASAGIRI_RB_COUNT) caller = NVN_ASAGIRI_RB_OTHER;
    __atomic_fetch_add(&g_asagiri_rb_calls[caller], 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_asagiri_rb_total_calls, 1, __ATOMIC_RELAXED);
    if (is_all) __atomic_fetch_add(&g_asagiri_rb_all_calls, 1, __ATOMIC_RELAXED);
    if (entries) __atomic_fetch_add(&g_asagiri_rb_total_entries, entries, __ATOMIC_RELAXED);
}

void nvn_asagiri_profile_note_inv_skip(int is_buf) {
    if (!g_asagiri_profile_on) return;
    __atomic_fetch_add(is_buf ? &g_asagiri_rb_inv_skip_buf : &g_asagiri_rb_inv_skip_mp, 1, __ATOMIC_RELAXED);
}

static void asagiri_rb_profile_frame_tick(void) {
    if (!g_asagiri_profile_on) return;
    g_asagiri_rb_frames++;
    const uint64_t now = asagiri_mono_ms();
    if (!g_asagiri_rb_last_ms) {
        g_asagiri_rb_last_ms = now;
        return;
    }
    if (now < g_asagiri_rb_last_ms || now - g_asagiri_rb_last_ms < 5000u) return;
    const uint64_t frames = g_asagiri_rb_frames;
    g_asagiri_rb_frames = 0;
    g_asagiri_rb_last_ms = now;
    const uint64_t total = __atomic_exchange_n(&g_asagiri_rb_total_calls, 0, __ATOMIC_RELAXED);
    const uint64_t all = __atomic_exchange_n(&g_asagiri_rb_all_calls, 0, __ATOMIC_RELAXED);
    const uint64_t c_other = __atomic_exchange_n(&g_asagiri_rb_calls[NVN_ASAGIRI_RB_OTHER], 0, __ATOMIC_RELAXED);
    const uint64_t c_flush = __atomic_exchange_n(&g_asagiri_rb_calls[NVN_ASAGIRI_RB_FLUSH_BULK], 0, __ATOMIC_RELAXED);
    const uint64_t c_mp = __atomic_exchange_n(&g_asagiri_rb_calls[NVN_ASAGIRI_RB_MEMPOOL_INV], 0, __ATOMIC_RELAXED);
    const uint64_t c_buf = __atomic_exchange_n(&g_asagiri_rb_calls[NVN_ASAGIRI_RB_BUF_INV], 0, __ATOMIC_RELAXED);
    const uint64_t c_acq = __atomic_exchange_n(&g_asagiri_rb_calls[NVN_ASAGIRI_RB_OWN_WATCH_ACQ], 0, __ATOMIC_RELAXED);
    const uint64_t c_gmem = __atomic_exchange_n(&g_asagiri_rb_calls[NVN_ASAGIRI_RB_GMEM_READ], 0, __ATOMIC_RELAXED);
    const uint64_t entries = __atomic_exchange_n(&g_asagiri_rb_total_entries, 0, __ATOMIC_RELAXED);
    const uint64_t skip_mp = __atomic_exchange_n(&g_asagiri_rb_inv_skip_mp, 0, __ATOMIC_RELAXED);
    const uint64_t skip_buf = __atomic_exchange_n(&g_asagiri_rb_inv_skip_buf, 0, __ATOMIC_RELAXED);
    const uint64_t lazy_sync_ns = __atomic_exchange_n(&g_asagiri_rb_lazy_sync_ns, 0, __ATOMIC_RELAXED);
    const uint64_t lazy_ww_ns = __atomic_exchange_n(&g_asagiri_rb_lazy_ww_ns, 0, __ATOMIC_RELAXED);
    const uint64_t lazy_inv_ns = __atomic_exchange_n(&g_asagiri_rb_lazy_inv_ns, 0, __ATOMIC_RELAXED);
    const uint64_t lazy_pub_ns = __atomic_exchange_n(&g_asagiri_rb_lazy_pub_ns, 0, __ATOMIC_RELAXED);
    const uint64_t lazy_pub_ow_ns = __atomic_exchange_n(&g_asagiri_rb_lazy_pub_ow_ns, 0, __ATOMIC_RELAXED);
    const uint64_t lazy_pub_ww_ns = __atomic_exchange_n(&g_asagiri_rb_lazy_pub_ww_ns, 0, __ATOMIC_RELAXED);
    const uint64_t lazy_new_n = __atomic_exchange_n(&g_asagiri_rb_lazy_new_n, 0, __ATOMIC_RELAXED);
    const uint64_t lazy_live_n = __atomic_load_n(&g_asagiri_rb_lazy_live_n, __ATOMIC_RELAXED);
    const uint64_t lazy_dirty_n = __atomic_exchange_n(&g_asagiri_rb_lazy_dirty_n, 0, __ATOMIC_RELAXED);
    const uint64_t lazy_inv_calls = __atomic_exchange_n(&g_asagiri_rb_lazy_inv_calls, 0, __ATOMIC_RELAXED);
    const uint64_t lazy_submits = __atomic_exchange_n(&g_asagiri_rb_lazy_submits, 0, __ATOMIC_RELAXED);
    const uint64_t land_gmem_ns = __atomic_exchange_n(&g_asagiri_rb_land_gmem_ns, 0, __ATOMIC_RELAXED);
    const uint64_t ser_ns = __atomic_exchange_n(&g_asagiri_rb_ser_ns, 0, __ATOMIC_RELAXED);
    const uint64_t ser_gen_ns = __atomic_exchange_n(&g_asagiri_rb_ser_gen_ns, 0, __ATOMIC_RELAXED);
    const uint64_t sub_ns = __atomic_exchange_n(&g_asagiri_rb_sub_ns, 0, __ATOMIC_RELAXED);
    const uint64_t pw_ns = __atomic_exchange_n(&g_asagiri_rb_pw_ns, 0, __ATOMIC_RELAXED);
    const uint64_t pr_ns = __atomic_exchange_n(&g_asagiri_rb_pr_ns, 0, __ATOMIC_RELAXED);
    const uint64_t pc_ns = __atomic_exchange_n(&g_asagiri_rb_pc_ns, 0, __ATOMIC_RELAXED);
    const uint64_t ww_buf_ns = __atomic_exchange_n(&g_asagiri_rb_ww_buf_ns, 0, __ATOMIC_RELAXED);
    const uint64_t ww_buf_inv_calls = __atomic_exchange_n(&g_asagiri_rb_ww_buf_inv_calls, 0, __ATOMIC_RELAXED);
    const uint64_t tex_w_ns = __atomic_exchange_n(&g_asagiri_rb_tex_w_ns, 0, __ATOMIC_RELAXED);
    const uint64_t tex_w_inv = __atomic_exchange_n(&g_asagiri_rb_tex_w_inv, 0, __ATOMIC_RELAXED);
    const uint64_t tex_w_fp = __atomic_exchange_n(&g_asagiri_rb_tex_w_fp, 0, __ATOMIC_RELAXED);
    const uint64_t tex_w_n = __atomic_load_n(&g_asagiri_rb_tex_w_n, __ATOMIC_RELAXED);
    OwnWatchProfile wp = {0};
    own_watch_profile_take(&wp);
    NvnGtProfile gt = {0};
    nvn_gt_profile_take(&gt, asagiri_mono_ns());
    const double inv_f = frames ? 1.0 / (double)frames : 1.0;
    const ThreadProfile* kp = &gt.kernel;
#define THR_FMT "nvn_n=%.1f nvn_us=%.1f svc_n=%.1f svc_us=%.1f core_n=%.1f core_us=%.1f cv_n=%.1f cv_us=%.1f"
#define THR(i) gt.nvn_n[i] * inv_f, gt.nvn_ns[i] * inv_f / 1000., kp->threads[i].svc_n * inv_f, \
    kp->threads[i].svc_ns * inv_f / 1000., kp->threads[i].core_n * inv_f, kp->threads[i].core_ns * inv_f / 1000., \
    kp->threads[i].cv_n * inv_f, kp->threads[i].cv_ns * inv_f / 1000.
    LOG("asagiri-rb-profile: frames=%llu rb_calls=%llu all=%llu flush_bulk=%llu mempool_inv=%llu "
        "buf_inv=%llu own_watch_acq=%llu gmem_read=%llu other=%llu total_entries=%llu inv_skip=%llu/%llu "
        "lazy_sync_us=%.1f(ww=%.1f inv=%.1f sub=%.1f dirty=%.1f inv_c=%.1f) lazy_pub_us=%.1f(ow=%.1f ww=%.1f) "
        "lazy_new_n=%.1f lazy_live_n=%llu ww_buf_us=%.1f ww_buf_inv_c=%.1f acq_us=%.1f(lock=%.1f wait=%.1f "
        "land=%.1f gmem=%.1f hits=%.1f) acq_calls=%.1f acq_fp=%.1f(w=%.1f lg=%.1f ln=%.1f) "
        "frame_us(ser=%.1f(gen=%.1f) sub=%.1f pw=%.1f pr=%.1f pc=%.1f) "
        "nvn_gt_us(cmd=%.1f end=%.1f state=%.1f calls=%.1f) "
        "gt_cat(buf=%.1f tex=%.1f prog=%.1f st=%.1f draw=%.1f call=%.1f copy=%.1f ctrl=%.1f sync=%.1f oth=%.1f) "
        "svc_lk(calls=%.1f spin=%.1f sleep=%.1f unlk=%.1f us=%.1f main_us=%.1f) "
        "svc_cv(w=%.1f s=%.1f us=%.1f main_w=%.1f main_us=%.1f sspin=%.1f) "
        "svc_addr(w=%.1f s=%.1f us=%.1f) core_w(n=%.1f spin=%.1f us=%.1f "
        "main_n=%.1f main_us=%.1f pre_n=%.1f pre_us=%.1f) "
        "tex_w(n=%llu inv=%.1f fp=%.1f us=%.1f tx_n=%.1f tx_kb=%.1f tx_us=%.1f) "
        "gt_n(call=%.1f copy=%.1f ctrl=%.1f st=%.1f end=%.1f) ll(ex_n=%.1f ex_hold_us=%.1f sh_wait_us=%.1f) "
        "cv_lat(main_n=%.1f main_sig_us=%.1f main_core_us=%.1f) "
        "thr(MainThread " THR_FMT ") thr(JobThread1 " THR_FMT ") thr(JobThread2 " THR_FMT ")\n",
        (unsigned long long)frames, (unsigned long long)total, (unsigned long long)all, (unsigned long long)c_flush,
        (unsigned long long)c_mp, (unsigned long long)c_buf, (unsigned long long)c_acq, (unsigned long long)c_gmem,
        (unsigned long long)c_other, (unsigned long long)entries, (unsigned long long)skip_mp,
        (unsigned long long)skip_buf, (double)lazy_sync_ns * inv_f / 1000.0, (double)lazy_ww_ns * inv_f / 1000.0,
        (double)lazy_inv_ns * inv_f / 1000.0, (double)lazy_submits * inv_f, (double)lazy_dirty_n * inv_f,
        (double)lazy_inv_calls * inv_f, (double)lazy_pub_ns * inv_f / 1000.0, (double)lazy_pub_ow_ns * inv_f / 1000.0,
        (double)lazy_pub_ww_ns * inv_f / 1000.0, (double)lazy_new_n * inv_f,
        (unsigned long long)lazy_live_n, (double)ww_buf_ns * inv_f / 1000.0, (double)ww_buf_inv_calls * inv_f,
        (double)wp.acq_ns * inv_f / 1000.0, (double)wp.acq_lock_ns * inv_f / 1000.0,
        (double)wp.acq_wait_ns * inv_f / 1000.0, (double)wp.acq_land_ns * inv_f / 1000.0,
        (double)land_gmem_ns * inv_f / 1000.0, (double)wp.acq_hits * inv_f, (double)wp.acq_calls * inv_f,
        (double)wp.acq_fp * inv_f, (double)wp.acq_fp_wide_read * inv_f, (double)wp.acq_fp_large_reg * inv_f,
        (double)wp.acq_fp_same_line * inv_f, (double)ser_ns * inv_f / 1000.0, (double)ser_gen_ns * inv_f / 1000.0,
        (double)sub_ns * inv_f / 1000.0, (double)pw_ns * inv_f / 1000.0, (double)pr_ns * inv_f / 1000.0,
        (double)pc_ns * inv_f / 1000.0, (double)gt.cmd_ns * inv_f / 1000.0, (double)gt.end_ns * inv_f / 1000.0,
        (double)gt.state_ns * inv_f / 1000.0, (double)gt.calls * inv_f, (double)gt.cmd_buf_ns * inv_f / 1000.0,
        (double)gt.cmd_tex_ns * inv_f / 1000.0, (double)gt.cmd_prog_ns * inv_f / 1000.0,
        (double)gt.cmd_state_ns * inv_f / 1000.0, (double)gt.cmd_draw_ns * inv_f / 1000.0,
        (double)gt.cmd_call_ns * inv_f / 1000.0, (double)gt.cmd_copy_ns * inv_f / 1000.0,
        (double)gt.cmd_ctrl_ns * inv_f / 1000.0, (double)gt.cmd_sync_ns * inv_f / 1000.0,
        (double)gt.cmd_other_ns * inv_f / 1000.0, (double)gt.svc_calls * inv_f,
        (double)gt.svc_spin_hits * inv_f, (double)gt.svc_sleeps * inv_f, (double)gt.svc_unlocks * inv_f,
        (double)gt.svc_lock_ns * inv_f / 1000.0, (double)gt.svc_main_lk_ns * inv_f / 1000.0,
        (double)gt.svc_cv_waits * inv_f, (double)gt.svc_cv_signals * inv_f, (double)gt.svc_cv_wait_ns * inv_f / 1000.0,
        (double)gt.svc_main_cv_waits * inv_f, (double)gt.svc_main_cv_wait_ns * inv_f / 1000.0,
        (double)gt.svc_sleep_spin_hits * inv_f, (double)gt.svc_addr_waits * inv_f, (double)gt.svc_addr_signals * inv_f,
        (double)gt.svc_addr_ns * inv_f / 1000.0, (double)gt.core_waits * inv_f, (double)gt.core_spin_hits * inv_f,
        (double)gt.core_wait_ns * inv_f / 1000.0, kp->threads[PROF_MAIN].core_n * inv_f,
        kp->threads[PROF_MAIN].core_ns * inv_f / 1000., kp->pre_n * inv_f, kp->pre_ns * inv_f / 1000.,
        (unsigned long long)tex_w_n, (double)tex_w_inv * inv_f,
        (double)tex_w_fp * inv_f, (double)tex_w_ns * inv_f / 1000.0,
        gt.tx_n * inv_f, gt.tx_bytes * inv_f / 1024., gt.tx_ns * inv_f / 1000.,
        gt.cat_n[NVN_GT_CAT_CALL] * inv_f, gt.cat_n[NVN_GT_CAT_COPY] * inv_f, gt.cat_n[NVN_GT_CAT_CTRL] * inv_f,
        gt.cat_n[NVN_GT_CAT_STATE] * inv_f, gt.end_n * inv_f, gt.ex_n * inv_f, gt.ex_ns * inv_f / 1000.,
        gt.sh_ns * inv_f / 1000., kp->wake_n * inv_f, kp->signal_ns * inv_f / 1000., kp->resume_ns * inv_f / 1000.,
        THR(PROF_MAIN), THR(PROF_JOB1), THR(PROF_JOB2));
    /* Separate bounded lines keep Windows log buffers and existing rb-profile consumers intact. */
    const double us = inv_f / 1000.;
    const uint64_t split = gt.drop_ns + gt.publish_ns;
    LOG("asagiri-gt-profile: frames=%llu sdk_n=%.2f negative=%.2f one=%.1f multi=%.1f "
        "ll_us(drop=%.2f publish=%.2f rest=%.2f) end_us(pre=%.2f bake=%.2f store=%.2f borrow=%.2f)\n",
        (unsigned long long)frames, kp->lookups * inv_f, kp->negative * inv_f, gt.one * inv_f, gt.multi * inv_f,
        gt.drop_ns * us, gt.publish_ns * us, (gt.ex_ns > split ? gt.ex_ns - split : 0) * us,
        gt.pre_ns * us, gt.bake_ns * us, gt.store_ns * us, gt.borrow_ns * us);
    static const char* const names[PROF_THREADS] = {
        "MainThread", "JobThread1", "JobThread2", NULL, NULL, NULL, "RenderWorkerOverflow", "Other", "Unresolved"};
    for (int i = 0; i < PROF_THREADS; ++i) {
        const char* label = names[i];
        char worker[48];
        if (i >= PROF_RW0 && i <= PROF_RW2) {
            const uint64_t id = kp->worker_id[i - PROF_RW0];
            if (!id) continue;
            snprintf(worker, sizeof worker, "RenderWorker%llu", (unsigned long long)id);
            label = worker;
        }
        LOG("asagiri-thread-profile: frames=%llu thr(%s " THR_FMT ") "
            "cmd_us(call=%.2f st=%.2f ctrl=%.2f end=%.2f)\n",
            (unsigned long long)frames, label, THR(i), gt.slot_ns[i][GT_CALL] * us,
            gt.slot_ns[i][GT_STATE] * us, gt.slot_ns[i][GT_CTRL] * us, gt.slot_ns[i][GT_END] * us);
    }
#undef THR
#undef THR_FMT
}

/* Legacy Vulkan dirty-page tables are unused while Asagiri owns GPU replay; defer to one
   gpu_mem_written_all() on fallback, single-frame refusal, queue drain, or shutdown. */
static inline void asagiri_note_cpu_landed(u64 cpu, u64 size) {
    if (nvn_asagiri_active() && !nvn_asagiri_fallen_back()) {
        if (!__atomic_load_n(&g_asagiri_gmem_skipped, __ATOMIC_RELAXED))
            __atomic_store_n(&g_asagiri_gmem_skipped, 1, __ATOMIC_RELEASE);
        return;
    }
    gpu_mem_written_cpu(cpu, size);
}

static void asagiri_flush_skipped_gmem(void) {
    if (__atomic_exchange_n(&g_asagiri_gmem_skipped, 0, __ATOMIC_ACQ_REL)) gpu_mem_written_all();
}

/* The submitter retains the instance until every watch has landed. Direct host memory access here must
   bypass own_acquire, including when the guest read that called us already holds a renderer lock. */
static void land_texel(asagiri* instance, u64 size) {
    const uint64_t start = w_start(w_gpu);
    texel_drain(instance);
    w_end(w_gpu, W_TEXEL, start, size);
}
static u64 land_map(u64 gva, u64 size, u64* cpu) {
    const uint64_t start = w_start(w_gpu);
    const u64 n = gmmu_run(gva, size, cpu);
    w_end(w_gpu, W_MAP, start, size);
    return n;
}
static asagiri_result land_read(asagiri* instance, const asagiri_range* range) {
    const uint64_t start = w_start(w_gpu);
    const asagiri_result result = asagiri_range_need_read(instance, range);
    w_end(w_gpu, W_READ, start, range->length);
    return result;
}
static int asagiri_land(void* ctx, u64 gva, u64 cpu, u64 size) {
    land_texel(ctx, size);
    const asagiri_range range = {.size = sizeof range, .version = ASAGIRI_INTERFACE_VERSION,
                                 .address = gva, .length = size};
    u64 current = 0;
    asagiri_rb_profile_note(NVN_ASAGIRI_RB_OWN_WATCH_ACQ, 0, 1);
    if (land_map(gva, size, &current) != size || current != cpu ||
        land_read(ctx, &range) != ASAGIRI_RESULT_OK) return 0;
    const uint64_t gt0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
    asagiri_note_cpu_landed(cpu, size);
    if (gt0) __atomic_fetch_add(&g_asagiri_rb_land_gmem_ns, asagiri_mono_ns() - gt0, __ATOMIC_RELAXED);
    return 1;
}

static int asagiri_land_all(void* ctx, const OwnWatchSpan* spans, size_t count) {
    land_texel(ctx, ASAGIRI_RANGE_ALL_LENGTH);
    const asagiri_range range = {.size = (uint32_t)sizeof range,
                                 .version = ASAGIRI_INTERFACE_VERSION,
                                 .address = ASAGIRI_RANGE_ALL_ADDRESS,
                                 .length = ASAGIRI_RANGE_ALL_LENGTH};
    asagiri_rb_profile_note(NVN_ASAGIRI_RB_FLUSH_BULK, 1, (uint64_t)count);
    if (land_read(ctx, &range) != ASAGIRI_RESULT_OK) return 0;
    for (size_t i = 0; i < count; i++) asagiri_note_cpu_landed(spans[i].cpu, spans[i].size);
    return 1;
}

typedef struct {
    asagiri* instance;
    NvnAsagiriReadCaller caller;
} AsagiriRangeBulkCtx;

static int asagiri_land_bulk_common(asagiri* instance, NvnAsagiriReadCaller caller, const OwnWatchSpan* spans,
                                    size_t count, u64 range_gva, u64 range_len) {
    land_texel(instance, range_len);
    if (!instance || !spans || !count) return 0;
    const int is_all = range_gva == ASAGIRI_RANGE_ALL_ADDRESS && range_len == ASAGIRI_RANGE_ALL_LENGTH;
    int contiguous = is_all;
    if (!is_all && range_gva && range_len) {
        const u64 delta = spans[0].gva - spans[0].cpu;
        u64 cur_cpu = 0;
        if (land_map(range_gva, range_len, &cur_cpu) == range_len && cur_cpu == (u64)(range_gva - delta))
            contiguous = 1;
    }
    if (contiguous) {
        const asagiri_range range = {.size = (uint32_t)sizeof range,
                                     .version = ASAGIRI_INTERFACE_VERSION,
                                     .address = range_gva,
                                     .length = range_len};
        asagiri_rb_profile_note(caller, is_all, (uint64_t)count);
        if (land_read(instance, &range) != ASAGIRI_RESULT_OK) return 0;
        const uint64_t gt0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
        for (size_t i = 0; i < count; i++) asagiri_note_cpu_landed(spans[i].cpu, spans[i].size);
        if (gt0) __atomic_fetch_add(&g_asagiri_rb_land_gmem_ns, asagiri_mono_ns() - gt0, __ATOMIC_RELAXED);
        return 2;
    }
    for (size_t i = 0; i < count; i++) {
        if (!asagiri_land(instance, spans[i].gva, spans[i].cpu, spans[i].size)) return 0;
    }
    return 1;
}

static int asagiri_land_bulk_generic(void* ctx, const OwnWatchSpan* spans, size_t count, u64 range_gva,
                                     u64 range_len) {
    return asagiri_land_bulk_common((asagiri*)ctx, NVN_ASAGIRI_RB_OWN_WATCH_ACQ, spans, count, range_gva, range_len);
}

static int asagiri_land_range_bulk(void* ctx, const OwnWatchSpan* spans, size_t count, u64 range_gva, u64 range_len) {
    const AsagiriRangeBulkCtx* b = (const AsagiriRangeBulkCtx*)ctx;
    return asagiri_land_bulk_common(b->instance, b->caller, spans, count, range_gva, range_len);
}

static void asagiri_cb_range_gpu_written(void* user_data, uint64_t address, uint64_t length) {
    (void)user_data;
    asagiri* instance = asagiri_instance_load();
    if (!instance || !address || !length || address > UINT64_MAX - length ||
        length > (UINT64_C(1) << GMMU_ADDRESS_SPACE_BITS)) return;
    const int defer = __atomic_load_n(&g_nvn_texel_defer, __ATOMIC_RELAXED);
    if (defer) texel_gpu_pages(address, length, 1);
    while (length) {
        u64 cpu = 0;
        u64 n = gmmu_run(address, length, &cpu);
        if (n) {
            if (defer) texel_gpu_pages(cpu, n, 1);
            own_watch_write(cpu, n, address, asagiri_land, instance);
        } else {
            n = GMMU_PAGE_SIZE - (address & GMMU_PAGE_MASK);
            if (n > length) break;
        }
        address += n;
        length -= n;
    }
}

/* Chooses a host memory type in preference order: cached, coherent, any visible. Returns 0 when none is visible. */
static int asagiri_select_host_memory(const VkPhysicalDeviceMemoryProperties* mp, uint32_t* out_index,
                                      uint32_t* out_coherent) {
    if (!mp || !out_index || !out_coherent) return 0;
    enum { HOST_RANK_VISIBLE = 1, HOST_RANK_COHERENT = 2, HOST_RANK_CACHED = 3 };
    const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    const VkMemoryPropertyFlags coherent = visible | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const VkMemoryPropertyFlags cached = visible | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    int selected = -1;
    int selected_rank = 0;
    for (uint32_t t = 0; t < mp->memoryTypeCount; t++) {
        const VkMemoryPropertyFlags flags = mp->memoryTypes[t].propertyFlags;
        if ((flags & visible) == 0) continue;
        int rank = HOST_RANK_VISIBLE;
        if ((flags & coherent) == coherent) rank = HOST_RANK_COHERENT;
        if ((flags & cached) == cached) rank = HOST_RANK_CACHED;
        if (rank > selected_rank) {
            selected = (int)t;
            selected_rank = rank;
        }
    }
    if (selected < 0) return 0;
    const VkMemoryPropertyFlags flags = mp->memoryTypes[selected].propertyFlags;
    *out_index = (uint32_t)selected;
    *out_coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0 ? 1u : 0u;
    return 1;
}

int nvn_asagiri_start(void) {
    if (!g_nvn_asagiri_native) return 1;
    if (__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST)) {
        WARN("asagiri: start refused: shutdown has begun\n");
        return 1;
    }
    if (asagiri_instance_load()) return 1;
    if (!g_vk.dev || !g_vk.gfx) {
        WARN("asagiri: Vulkan device or graphics queue is missing, the renderer cannot start\n");
        return 0;
    }
    const VkPhysicalDeviceMemoryProperties* memory_properties = NULL;
    vmaGetMemoryProperties(g_vk.vma, &memory_properties);
    uint32_t host_memory_type_index = 0u;
    uint32_t host_memory_coherent = 0u;
    if (!memory_properties ||
        !asagiri_select_host_memory(memory_properties, &host_memory_type_index, &host_memory_coherent)) {
        WARN("asagiri: no HOST_VISIBLE Vulkan memory type, the legacy Vulkan path stays\n");
        return 1;
    }
#if ASAGIRI_INTERFACE_VERSION >= 5u
    uint32_t device_memory_type_index = 0u;
    if (!asagiri_select_device_memory(memory_properties, &device_memory_type_index)) {
        WARN("asagiri: no DEVICE_LOCAL Vulkan memory type, the legacy Vulkan path stays\n");
        return 1;
    }
#endif
#if ASAGIRI_INTERFACE_VERSION >= 6u
    uint32_t max_anisotropy = 0u;
    if (g_vk_anisotropy > 1) {
        if (!g_vk.feat.samplerAnisotropy) {
            LOG("asagiri: this GPU has no anisotropic filtering, so max_anisotropy=0\n");
        } else {
            const float hardware_limit = g_vk.props.limits.maxSamplerAnisotropy;
            const uint32_t limit = hardware_limit < (float)NVN_ASAGIRI_MAX_ANISOTROPY
                                       ? (uint32_t)hardware_limit
                                       : NVN_ASAGIRI_MAX_ANISOTROPY;
            const uint32_t requested = (uint32_t)g_vk_anisotropy;
            max_anisotropy = requested < limit ? requested : limit;
        }
    }
#endif
    const asagiri_create_info info = {
        .size = sizeof(asagiri_create_info),
        .version = ASAGIRI_INTERFACE_VERSION,
        .device = (asagiri_vulkan_handle)(uintptr_t)g_vk.dev,
        .queue = (asagiri_vulkan_handle)(uintptr_t)g_vk.gfx,
        .queue_family_index = g_vk.gfx_family,
        .host_memory_type_index = host_memory_type_index,
        .host_memory_coherent = host_memory_coherent,
        .settings = {.size = sizeof(asagiri_settings), .version = ASAGIRI_INTERFACE_VERSION, .flags = 0},
        .callbacks =
            {
                .size = sizeof(asagiri_callbacks),
                .version = ASAGIRI_INTERFACE_VERSION,
                .memory_find = asagiri_cb_memory_find,
                .memory_find_run = asagiri_cb_memory_find_run,
                .object_find = asagiri_cb_object_find,
                .shader_get = asagiri_cb_shader_get,
                .submission_done = asagiri_cb_submission_done,
                .frame_done = asagiri_cb_frame_done,
                .effect_point = asagiri_cb_effect_point,
                .log = asagiri_cb_log,
                .command_buffers_ready = asagiri_cb_command_buffers_ready,
                .submit_readback = asagiri_cb_submit_readback,
                .range_gpu_written = asagiri_cb_range_gpu_written,
            },
        .user_data = NULL,
#if ASAGIRI_INTERFACE_VERSION >= 5u
        .device_memory_type_index = device_memory_type_index,
#endif
#if ASAGIRI_INTERFACE_VERSION >= 6u
        .max_anisotropy = max_anisotropy,
        .render_scale = g_vk_scale,
#endif
    };
    asagiri* instance = NULL;
    const asagiri_result result = asagiri_create(&info, &instance);
    if (result != ASAGIRI_RESULT_OK) {
        asagiri_active_store(0);
        WARN("asagiri: asagiri_create failed (result %d), the legacy Vulkan path stays\n", (int)result);
        return 1;
    }
    if (!instance) {
        asagiri_active_store(0);
        WARN("asagiri: asagiri_create returned OK with a NULL instance, the legacy Vulkan path stays\n");
        return 1;
    }
    LOG("asagiri: instance created\n");
    /* Publish the instance before the active flag: a reader that sees active holds the instance. */
    static int cond_initialized;
    if (!cond_initialized) {
        pc_init(&g_asagiri_present_done);
        cond_initialized = 1;
    }
    const char* defer = getenv("SNX_ARCEUS_ASAGIRI_TEXEL_DEFER");
    texel_init(nvn_default_on_parse(defer, NULL));
    g_asagiri_profile_on = asagiri_profile_env_on();
    memset(&bridge_diag, 0, sizeof bridge_diag);
    const int flags[] = {
        [BRIDGE_DIAG] = w26_flag(getenv("SNX_ARCEUS_ASAGIRI_W26_BRIDGE_DIAG")),
        [BRIDGE_KEEP] = bridge_feature(getenv("ASAGIRI_W26_SCRATCH_KEEP"),
                                        getenv("SNX_ARCEUS_ASAGIRI_W26_SCRATCH_KEEP")),
        [BRIDGE_RADIX] = bridge_feature(getenv("ASAGIRI_W26_PENDING_RADIX"),
                                         getenv("SNX_ARCEUS_ASAGIRI_W26_PENDING_RADIX")),
    };
    const int bridge = bridge_requested(BRIDGE_DIAG, flags);
    const int scratch_keep = bridge_requested(BRIDGE_KEEP, flags);
    const int radix = bridge_requested(BRIDGE_RADIX, flags);
    g_pending_radix = radix == 1 ? own_watch_radix_create() : NULL;
    if (radix < 0) WARN("w26-pending-radix disabled, requires unset or literal 1, V5 split lists, lazy=2, WW buffers off and no conflicting probes\n");
    if (radix == 1 && !g_pending_radix) WARN("w26-pending-radix allocation failed, using ordinary sort\n");
    if (g_pending_radix) LOG("w26-pending-radix enabled limit=2048\n");
    g_asagiri_scratch_keep = scratch_keep == 1;
    if (scratch_keep < 0) WARN("w26-scratch disabled, requires unset or literal 1, V5 split lists, lazy=2, WW buffers off and no conflicting probes\n");
    if (g_asagiri_scratch_keep) LOG("w26-scratch enabled slots=128 budget=8388608\n");
    bridge_diag.on = bridge == 1;
    if (bridge < 0) WARN("w26-bridge disabled, requires V5 split lists, lazy=2, WW buffers off and isolated profiling\n");
    if (bridge_diag.on) LOG("w26-bridge enabled version=1 sample=1/32 clock=ns window=600\n");
    own_watch_profile_set(g_asagiri_profile_on);
    nvn_gt_profile_set(g_asagiri_profile_on, g_asagiri_profile_on ? asagiri_mono_ns() : 0);
    const char* diag = getenv("SNX_ARCEUS_W23_DIAG");
    const char* gates = getenv("SNX_ARCEUS_W23_GATES_ONLY");
    const int full = diag && !strcmp(diag, "1");
    const int gate_only = gates && !strcmp(gates, "1");
    const int cv = w_cv_mode(getenv("SNX_ARCEUS_W24_CV"), g_asagiri_profile_on, full, gate_only);
    const int host_join = w26_requested();
    const int p2 = host_join ? P2_HOST : p2_mode(g_asagiri_profile_on);
    if (host_join && (host_join < 0 || !g_asagiri_profile_on || !w_gpu || !w_gpu->edge || !w_gpu->now)) {
        LOG("w26: invalid flags, conflicting diagnostics or missing host callbacks, disabled\n");
    } else if (p2 < 0) {
        LOG("w25: invalid flags or conflicting diagnostics, disabled\n");
    } else if (p2 && w_gpu && w_gpu->edge) {
        /* Like WDiag, the buffer lives for the process. A restart must
           never free or replace a block owned by a worker or VI. */
        P2* p = p2_active(w_gpu);
        if (!p) {
            p = calloc(1, sizeof *p);
            if (p) {
                p->mode = p2;
                if (host_join) p->host.resolution = w26_bracket(w_gpu->now);
                if (host_join && !p->host.resolution) {
                    free(p);
                    p = NULL;
                } else {
                    nvn_diag_set_bit(NVN_DIAG_P2, 1);
                    __atomic_store_n(&w_gpu->p2, p, __ATOMIC_RELEASE);
                }
            }
        }
        if (p && p->mode == p2) {
            nvn_diag_set_bit(NVN_DIAG_W23, 1);
            __atomic_store_n(&w_gpu->on, W_CV_ONLY, __ATOMIC_RELEASE);
            if (host_join) {
                LOG("w26: version=1 scope=host clock=plat_ns bracket_ns=%llu burst=2/512 joins=unknown\n",
                    (unsigned long long)p->host.resolution);
            } else LOG("w25: version=1 mode=%d rate=%d limit=%d clock=plat_ns\n", p2, P2_RATE, P2_LIMIT);
        } else if (host_join) LOG("w26: allocation, calibration or restart mismatch, disabled\n");
        else LOG("w25: allocation or restart mismatch, disabled\n");
    } else if (cv < 0) {
        LOG("w24: W24_CV expects 0 or 1 and requires ASAGIRI_PROFILE=1 with W23 diagnostics off, disabled\n");
    } else if (cv && w_gpu) {
        nvn_diag_set_bit(NVN_DIAG_W23, 1);
        __atomic_store_n(&w_gpu->on, cv, __ATOMIC_RELAXED);
    } else if (full) {
        if (!g_asagiri_profile_on) LOG("w23: W23_DIAG requires ASAGIRI_PROFILE=1, disabled\n");
        else if (w_gpu) {
            const int mode = gate_only ? 2 : 1;
            nvn_diag_set_bit(NVN_DIAG_W23, 1);
            __atomic_store_n(&w_gpu->on, mode, __ATOMIC_RELAXED);
        }
    }
    g_asagiri_rb_last_ms = 0;
    g_asagiri_rb_frames = 0;
    g_asagiri_ww_buf_clock = 0;
    g_asagiri_ww_buf_has_clock = 0;
    __atomic_store_n(&g_asagiri_gmem_skipped, 0, __ATOMIC_RELEASE);
    own_watch_set_acquire_bulk(asagiri_land_bulk_generic);
    asagiri_instance_store(instance);
    asagiri_active_store(1);
    return 1;
}

static void asagiri_async_slot_retire(asagiri* instance, uint32_t slot_idx) {
    if (slot_idx >= ASAGIRI_ASYNC_PRESENT_SLOTS) return;
    AsagiriAsyncSlot* slot = &g_asagiri_async_slots[slot_idx];
    if (!slot->active) return;
    vk_present_asagiri_wait_slot(slot_idx);
    if (instance) {
        const asagiri_result released = asagiri_target_release(instance, &slot->target);
        if (released != ASAGIRI_RESULT_OK)
            WARN("asagiri: release of %s failed (result %d)\n", slot->name, (int)released);
    }
    asagiri_sem_release(slot->ready, 1);
    *slot = (AsagiriAsyncSlot){0};
}

static void asagiri_deferred_present_flush(asagiri* instance, int show_on_screen, int sync_rec);

static void asagiri_async_present_drain(asagiri* instance) {
    asagiri_deferred_present_flush(instance, 0, 1);
    for (uint32_t i = 0; i < ASAGIRI_ASYNC_PRESENT_SLOTS; i++) asagiri_async_slot_retire(instance, i);
    g_asagiri_async_next = 0;
    asagiri_sem_pool_drain();
}

/* Drains pending GPU writes to host memory before the bridge stops admitting range reads. A failure is logged once
   and does not stop the caller. */
static void asagiri_drain_pending_writes(asagiri* instance) {
    texel_drain(instance);
    texel_flush_remaining(instance);
    asagiri_async_present_drain(instance);
    own_watch_flush();
    const asagiri_range range = {.size = (uint32_t)sizeof range,
                                 .version = ASAGIRI_INTERFACE_VERSION,
                                 .address = ASAGIRI_RANGE_ALL_ADDRESS,
                                 .length = ASAGIRI_RANGE_ALL_LENGTH};
    const asagiri_result result = asagiri_range_need_read(instance, &range);
    if (result != ASAGIRI_RESULT_OK)
        WARN("asagiri: pending write drain failed (result %d)\n", (int)result);
    asagiri_flush_skipped_gmem();
}

void nvn_asagiri_shutdown(void) {
    __atomic_store_n(&g_asagiri_shutting_down, 1, __ATOMIC_SEQ_CST);
    asagiri_active_store(0);
    int wait = 0;
    while (__atomic_load_n(&g_asagiri_active_calls, __ATOMIC_SEQ_CST) != 0 &&
           wait < NVN_ASAGIRI_SHUTDOWN_WAIT_LIMIT) {
        asagiri_wait_step();
        wait++;
    }
    const int active = __atomic_load_n(&g_asagiri_active_calls, __ATOMIC_SEQ_CST);
    if (active != 0) {
        WARN("asagiri: shutdown timed out with %d active calls, instance leaked\n", active);
        return;
    }
    asagiri* instance = __atomic_exchange_n(&g_asagiri_instance, NULL, __ATOMIC_ACQ_REL);
    if (instance) {
        asagiri_drain_pending_writes(instance);
        own_watch_profile_set(0);
        nvn_gt_profile_set(0, 0);
        const asagiri_result result = asagiri_destroy(instance);
        if (result != ASAGIRI_RESULT_OK)
            WARN("asagiri: asagiri_destroy failed (result %d)\n", (int)result);
        else
            LOG("asagiri: instance destroyed\n");
    }
    if (bridge_diag.on) bridge_flush();
    bridge_diag.on = 0;
    g_asagiri_scratch_keep = 0;
    free(g_pending_radix);
    g_pending_radix = NULL;
    /* Destroy has joined the renderer. Release any submissions it did not complete. */
    pm_lock(&g_asagiri_in_flight_lock);
    g_asagiri_current_submission = NULL;
    g_asagiri_frame_number = 0;
    g_asagiri_present_ready_frame = 0;
    AsagiriDeferredFence* deferred = g_asagiri_deferred_fences;
    g_asagiri_deferred_fences = NULL;
    AsagiriInFlight* leftover = g_asagiri_in_flight;
    AsagiriSubmitScratch scratch = g_asagiri_scratch;
    g_asagiri_scratch = (AsagiriSubmitScratch){0};
    const uint32_t pooled = g_asagiri_fence_pool_count;
    g_asagiri_fence_pool_count = 0;
    g_asagiri_in_flight = NULL;
    AsagiriShaderEntry* retired = g_asagiri_retired_shaders;
    g_asagiri_retired_shaders = NULL;
    pm_unlock(&g_asagiri_in_flight_lock);
    asagiri_release_deferred(deferred);
    asagiri_scratch_free(&scratch);
    asagiri_sem_pool_drain();
    for (uint32_t i = 0; i < pooled; i++) {
        VkFence f = g_asagiri_fence_pool[i];
        if (f && g_vk.dev) vkDestroyFence(g_vk.dev, f, NULL);
    }
    while (leftover) {
        AsagiriInFlight* next = leftover->next;
        asagiri_fence_release(leftover->fence, !leftover->submitted_to_queue);
        if (leftover->has_syncpoint) syncpt_incr(leftover->syncpoint_id);
        asagiri_arena_free(leftover->arena);
        free(leftover);
        leftover = next;
    }
    asagiri_shaders_free(retired);
    asagiri_shader_cache_clear();
    asagiri_effects_shutdown();
    free(g_asagiri_live_snap);
    g_asagiri_live_snap = NULL;
    g_asagiri_live_snap_cap = 0;
    free(g_asagiri_new_spans);
    g_asagiri_new_spans = NULL;
    g_asagiri_new_spans_cap = 0;
    free(g_asagiri_sweep_hosts);
    g_asagiri_sweep_hosts = NULL;
    free(g_asagiri_sweep_lens);
    g_asagiri_sweep_lens = NULL;
    g_asagiri_sweep_cap = 0;
    free(g_asagiri_cpu_dirty_off);
    g_asagiri_cpu_dirty_off = NULL;
    free(g_asagiri_cpu_dirty_len);
    g_asagiri_cpu_dirty_len = NULL;
    g_asagiri_cpu_dirty_cap = 0;
    free(g_asagiri_ww_dirty);
    g_asagiri_ww_dirty = NULL;
    g_asagiri_ww_dirty_cap = 0;
    free(g_asagiri_clean_lazy);
    g_asagiri_clean_lazy = NULL;
    g_asagiri_clean_lazy_cap = 0;
    texel_init(0);
    asagiri_tex_watch_free_all();
    g_asagiri_ww_buf_clock = 0;
    g_asagiri_ww_buf_has_clock = 0;
    vk_lock();
    vk_ww_track_reset();
    vk_unlock();
    __atomic_store_n(&g_asagiri_shutting_down, 0, __ATOMIC_SEQ_CST);
}

int nvn_asagiri_active(void) { return asagiri_active_load(); }

static void asagiri_call_leave(void) {
    __atomic_sub_fetch(&g_asagiri_active_calls, 1, __ATOMIC_SEQ_CST);
}

static int asagiri_call_enter(void) {
    if (__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST)) return 0;
    __atomic_add_fetch(&g_asagiri_active_calls, 1, __ATOMIC_SEQ_CST);
    /* Shutdown can close admission between the first load and the increment. */
    if (!__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST)) return 1;
    asagiri_call_leave();
    return 0;
}

/* The caller already holds an active call. Shutdown can close admission
   and clear the active flag while that caller still owns Vulkan objects. */
static int asagiri_drain_admitted(int wait_recording) {
    VkFence local[ASAGIRI_CB_STACK_MAX], *fences = local;
    uint32_t count = 0, cap = ASAGIRI_CB_STACK_MAX;
    int complete = 1;
    pm_lock(&g_asagiri_in_flight_lock);
    for (;;) {
        count = 0;
        AsagiriInFlight* e = g_asagiri_in_flight;
        for (; e; e = e->next) {
            if (e->submitted_to_queue == ASAGIRI_SUBMITTING ||
                (wait_recording && e->submitted_to_queue == ASAGIRI_RECORDING)) break;
            if (e->submitted_to_queue == ASAGIRI_SUBMITTED && e->fence) count++;
        }
        if (!e) break;
        asagiri_wait_submit_locked();
    }
    if (!count) {
        pm_unlock(&g_asagiri_in_flight_lock);
        return 1;
    }
    if (count > cap) {
        VkFence* all = malloc(count * sizeof *all);
        if (all) fences = all, cap = count;
    }
    g_asagiri_drain_active++;
    uint64_t max_token = 0;
    for (;;) {
        uint32_t n = 0;
        /* Newest first. After a partial snapshot resume below its oldest token,
           even if the completion callbacks have since removed that entry. */
        for (AsagiriInFlight* e = g_asagiri_in_flight; e && n < cap; e = e->next) {
            if (e->submitted_to_queue != ASAGIRI_SUBMITTED || !e->fence ||
                (max_token && e->sync_token >= max_token)) continue;
            fences[n++] = e->fence;
            max_token = e->sync_token;
        }
        if (!n) break;
        pm_unlock(&g_asagiri_in_flight_lock);
        VkResult result = vkWaitForFences(g_vk.dev, n, fences, VK_TRUE, UINT64_MAX);
        if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) {
            complete = 0;
            WARN("asagiri: waiting for submitted work failed (result %d)\n", (int)result);
        }
        pm_lock(&g_asagiri_in_flight_lock);
        if (n < cap || cap >= count) break;
    }
    AsagiriDeferredFence* deferred = NULL;
    if (!--g_asagiri_drain_active) {
        deferred = g_asagiri_deferred_fences;
        g_asagiri_deferred_fences = NULL;
    }
    pm_unlock(&g_asagiri_in_flight_lock);
    if (fences != local) free(fences);
    asagiri_release_deferred(deferred);
    return complete;
}

/* A mapping change may hold locks needed by recording, so it can only wait
   on work handed to Vulkan. On the GPU thread an empty flush or a switch
   to legacy replay must also follow accepted work still being recorded. */
static void asagiri_drain(int wait_recording) {
    if (!asagiri_call_enter()) return;
    if (nvn_asagiri_active() && g_vk.dev) {
        asagiri_drain_admitted(wait_recording);
        if (wait_recording && g_asagiri_deferred_present.active) {
            asagiri* instance = asagiri_instance_load();
            if (instance) asagiri_deferred_present_flush(instance, 1, 1);
        }
        if (wait_recording) asagiri_flush_skipped_gmem();
    }
    asagiri_call_leave();
}

void nvn_asagiri_drain_submitted(void) { asagiri_drain(0); }
void nvn_asagiri_drain_queue(void) { asagiri_drain(1); }

/* Fills the event of one NVN object kind. Returns 0 for an internal NVN kind. */
static int asagiri_object_event_init(NvnObjKind nvn_kind, uint64_t address, uint32_t generation,
                                     asagiri_object_event* out_event) {
    if (!out_event) return 0;
    asagiri_object_kind kind;
    size_t payload_size = 0;
    if (!asagiri_object_type((uint32_t)nvn_kind, &kind, &payload_size)) return 0;
    *out_event = (asagiri_object_event){.size = (uint32_t)sizeof *out_event,
                                        .version = ASAGIRI_INTERFACE_VERSION,
                                        .kind = kind,
                                        .address = address,
                                        .generation = generation};
    return 1;
}

void nvn_asagiri_drain_async_present(void) {
    asagiri* instance = asagiri_range_admit();
    if (!instance) return;
    asagiri_async_present_drain(instance);
    asagiri_range_leave();
}

void nvn_asagiri_object_changed(NvnObjKind nvn_kind, uint64_t address, uint32_t generation) {
    asagiri_object_event event;
    if (!asagiri_object_event_init(nvn_kind, address, generation, &event)) return;
    asagiri* instance = asagiri_range_admit();
    if (!instance) return;
    const asagiri_result result = asagiri_object_changed(instance, &event);
    asagiri_range_leave();
    if (result != ASAGIRI_RESULT_OK)
        WARN("asagiri: object_changed failed kind=%u address=%llx generation=%u (result %d)\n", (unsigned)nvn_kind,
             (unsigned long long)address, (unsigned)generation, (int)result);
}

void nvn_asagiri_object_removed(NvnObjKind nvn_kind, uint64_t address, uint32_t generation) {
    if (nvn_kind == NVN_OBJ_TEXTURE) nvn_asagiri_tex_watch_remove(address);
    else if (nvn_kind == NVN_OBJ_MEMORY_POOL) nvn_asagiri_tex_watch_remove_pool(address);
    asagiri_object_event event;
    if (!asagiri_object_event_init(nvn_kind, address, generation, &event)) return;
    asagiri* instance = asagiri_range_admit();
    if (!instance) return;
    const asagiri_result result = asagiri_object_removed(instance, &event);
    if (nvn_kind == NVN_OBJ_PROGRAM) nvn_asagiri_shader_cache_remove(address);
    asagiri_range_leave();
    if (result != ASAGIRI_RESULT_OK)
        WARN("asagiri: object_removed failed kind=%u address=%llx generation=%u (result %d)\n", (unsigned)nvn_kind,
             (unsigned long long)address, (unsigned)generation, (int)result);
}

int nvn_asagiri_fallen_back(void) {
    return __atomic_load_n(&g_asagiri_fallen_back, __ATOMIC_ACQUIRE) != 0;
}

static VkSemaphoreSubmitInfo asagiri_sem(uint64_t handle, uint64_t value, uint64_t stage) {
    return (VkSemaphoreSubmitInfo){.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                                    .semaphore = (VkSemaphore)(uintptr_t)handle, .value = value,
                                    .stageMask = stage ? stage : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
}
#define ASAGIRI_PIN_STACK_MAX 64u
static void asagiri_unpin_all(NvnListStore* store, PMutex* lock, NvnAsagiriSegSink* sink) {
    int any = 0;
    for (uint32_t i = 0; i < sink->count && !any; i++)
        if (sink->items[i].handle) any = 1;
    for (uint32_t i = 0; i < sink->validate_count && !any; i++)
        if (sink->validate_items[i].owned_ref && sink->validate_items[i].handle) any = 1;
    if (any) {
        NvnFreeBatch batch;
        batch.count = 0;
        list_lock_ex(lock);
        for (uint32_t i = 0; i < sink->count; i++)
            if (sink->items[i].handle) nvn_list_unref_batch(store, sink->items[i].handle, &batch);
        for (uint32_t i = 0; i < sink->validate_count; i++)
            if (sink->validate_items[i].owned_ref && sink->validate_items[i].handle)
                nvn_list_unref_batch(store, sink->validate_items[i].handle, &batch);
        list_unlock_ex(lock);
        nvn_free_drain(&batch);
    }
    /* The submission's extra refs on the pinned texture records go after asagiri_submission_submit returns. The
       lists keep their own base refs (released lock-free in nvn_asagiri_buffer_free from nvn_oplist_free). */
    for (uint32_t i = 0; i < sink->tex_pin_count; i++) nvn_pinned_texture_release(sink->tex_pins[i]);
    free(sink->tex_pins);
    sink->tex_pins = NULL;
    sink->tex_pin_count = sink->tex_pin_cap = 0;
    if (sink->items && sink->items != sink->stack_items) free(sink->items);
    if (sink->validate_items && sink->validate_items != sink->stack_validate_items) free(sink->validate_items);
    sink->items = sink->stack_items;
    sink->validate_items = sink->stack_validate_items;
    sink->count = sink->validate_count = 0;
}

static int asagiri_submit_seg_push(NvnAsagiriSegSink* sink, const NvnAsagiriBuffer* pinned, uint64_t handle,
                                   uint32_t scratch_idx, size_t offset, size_t length) {
    if (sink->count == sink->cap) {
        const size_t cur_cap = sink->cap;
        if (cur_cap > UINT32_MAX / 2u || cur_cap > SIZE_MAX / 2u / sizeof *sink->items) {
            sink->oom = 1;
            return 0;
        }
        const uint32_t next_cap = sink->cap ? sink->cap * 2u : ASAGIRI_PIN_STACK_MAX;
        NvnAsagiriWireSeg* next;
        if (sink->items == sink->stack_items) {
            next = malloc((size_t)next_cap * sizeof *next);
            if (next && sink->count) memcpy(next, sink->stack_items, (size_t)sink->count * sizeof *next);
        } else {
            next = realloc(sink->items, (size_t)next_cap * sizeof *next);
        }
        if (!next) {
            sink->oom = 1;
            return 0;
        }
        sink->items = next;
        sink->cap = next_cap;
    }
    sink->items[sink->count++] = (NvnAsagiriWireSeg){pinned, handle, scratch_idx, offset, length};
    return 1;
}

#ifdef SNX_ASAGIRI_TEST_NO_EFFECTS
int asagiri_effects_enabled(void) { return 0; }
int asagiri_effects_prepare_submission(NvnAsagiriBuffer* buffers, uint32_t count, AsagiriEffectFrameState* out_state) {
    (void)buffers;
    (void)count;
    if (out_state) memset(out_state, 0, sizeof *out_state);
    return 1;
}
int asagiri_effects_store_frame(uint64_t sync_token, uint64_t frame_number, const AsagiriEffectFrameState* state) {
    (void)sync_token;
    (void)frame_number;
    (void)state;
    return 0;
}
void asagiri_effects_clear_vfog_on(uint64_t sync_token) { (void)sync_token; }
int vk_vfog_direct_disabled(void) { return 0; }
int asagiri_effects_build_vfog_mute(const AsagiriEffectFrameState* state, uint8_t** out_bytes, uint32_t* out_size) {
    (void)state;
    if (out_bytes) *out_bytes = NULL;
    if (out_size) *out_size = 0;
    return 0;
}
int asagiri_effects_grade_wanted(void) { return 0; }
void asagiri_effects_scan_grade_slice(AsagiriEffectGradeScan* scan, const uint8_t* data, size_t length,
                                      AsagiriEffectFrameState* out_state) {
    (void)scan;
    (void)data;
    (void)length;
    (void)out_state;
}
int asagiri_effects_build_grade_copy(const AsagiriEffectFrameState* state, uint8_t** out_bytes, uint32_t* out_size) {
    (void)state;
    if (out_bytes) *out_bytes = NULL;
    if (out_size) *out_size = 0;
    return 0;
}
void asagiri_effects_mark_recorded(uint64_t sync_token) { (void)sync_token; }
void asagiri_effects_retire_submission(uint64_t sync_token) { (void)sync_token; }
void asagiri_effects_on_effect_point(const char* point_name, VkCommandBuffer cb,
                                     const AsagiriEffectTargetDesc* targets, uint32_t target_count) {
    (void)point_name;
    (void)cb;
    (void)targets;
    (void)target_count;
}
void asagiri_effects_shutdown(void) {}
#endif

static const asagiri_submission_target g_asagiri_present_target = {
    .size = (uint32_t)sizeof(asagiri_submission_target),
    .version = ASAGIRI_INTERFACE_VERSION,
    .name = ASAGIRI_TARGET_PRESENT,
    .entry_layout = (uint32_t)VK_IMAGE_LAYOUT_UNDEFINED,
    .exit_layout = (uint32_t)VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
};

#define ASAGIRI_PRESENT_BIND_BYTES 40u
_Static_assert(sizeof(ASAGIRI_TARGET_PRESENT) - 1u == 7u, "canonical present target name is 7 bytes");

/* Encodes NVN_ASAGIRI_OP_BIND_TARGET_NAME("present") into a 40-byte stack buffer (zero heap, zero memmove). */
static void asagiri_encode_present_bind(uint8_t out[ASAGIRI_PRESENT_BIND_BYTES], uint64_t texture,
                                        uint32_t generation) {
    const NvnAsagiriEntryHeader h = {NVN_ASAGIRI_OP_BIND_TARGET_NAME, 24u, 24u, 0u};
    const uint32_t name_bytes = 7u;
    memset(out, 0, ASAGIRI_PRESENT_BIND_BYTES);
    memcpy(out + 0, &h, sizeof h);
    memcpy(out + 16, &texture, sizeof texture);
    memcpy(out + 24, &generation, sizeof generation);
    memcpy(out + 28, &name_bytes, sizeof name_bytes);
    memcpy(out + 32, ASAGIRI_TARGET_PRESENT, name_bytes);
}

int nvn_asagiri_target_acquire(const char* name, NvnAsagiriTarget* out) {
    if (!out) {
        WARN("asagiri: target_acquire refused: output target is NULL\n");
        return 0;
    }
    *out = (NvnAsagiriTarget){0};
    if (!name || !*name) {
        WARN("asagiri: target_acquire refused: target name is empty\n");
        return 0;
    }
    asagiri* instance = asagiri_range_admit();
    if (!instance) return 0;
    texel_drain(instance);
    asagiri_target target = {
        .size = (uint32_t)sizeof target,
        .version = ASAGIRI_INTERFACE_VERSION,
        .name = name,
    };
    const asagiri_result result = asagiri_target_acquire(instance, &target);
    asagiri_range_leave();
    if (result == ASAGIRI_RESULT_OK) {
        out->name = name;
        out->image = target.image;
        out->semaphore = target.semaphore;
        out->layout = target.layout;
        out->width = target.width;
        out->height = target.height;
        return 1;
    }
    if (result == ASAGIRI_RESULT_UNSUPPORTED)
        LOG_LIMIT(1, "asagiri: target_acquire is unsupported, the legacy path stays\n");
    else
        WARN("asagiri: target_acquire failed for target %s (result %d)\n", name, (int)result);
    return 0;
}

void nvn_asagiri_target_release(NvnAsagiriTarget* target) {
    if (!target) {
        WARN("asagiri: target_release refused: target is NULL\n");
        return;
    }
    if (!target->name || !*target->name) {
        WARN("asagiri: target_release refused: target name is empty\n");
        return;
    }
    asagiri* instance = asagiri_range_admit();
    if (!instance) return;
    const asagiri_target wire = {
        .size = (uint32_t)sizeof wire,
        .version = ASAGIRI_INTERFACE_VERSION,
        .name = target->name,
        .image = target->image,
        .semaphore = target->semaphore,
        .layout = target->layout,
        .width = target->width,
        .height = target->height,
    };
    const asagiri_result result = asagiri_target_release(instance, &wire);
    asagiri_range_leave();
    if (result != ASAGIRI_RESULT_OK)
        WARN("asagiri: target_release failed for target %s (result %d)\n", target->name, (int)result);
}

/* The GPU thread owns the semaphore and the window. frame_done or command_buffers_ready publishes the
   display target. Never present from a renderer callback or keep a borrowed image for screenshots. */
static int asagiri_present(asagiri* instance, uint64_t wait_frame, const char* name, VkSemaphore ready,
                           uint32_t guest_w, uint32_t guest_h, const i32 crop[4], int sync_rec) {
    texel_drain(instance);
    const uint64_t pw_t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
    pm_lock(&g_asagiri_in_flight_lock);
    while (g_asagiri_present_ready_frame < wait_frame)
        pc_wait(&g_asagiri_present_done, &g_asagiri_in_flight_lock, -1);
    pm_unlock(&g_asagiri_in_flight_lock);
    if (pw_t0) __atomic_fetch_add(&g_asagiri_rb_pw_ns, asagiri_mono_ns() - pw_t0, __ATOMIC_RELAXED);

    asagiri_target target = {.size = sizeof target, .version = ASAGIRI_INTERFACE_VERSION, .name = name};
    const asagiri_result result = asagiri_target_acquire(instance, &target);
    int shown = 0;
    if (result != ASAGIRI_RESULT_OK) {
        LOG_LIMIT(1, "asagiri: no display target (result %d), using the window buffer\n", (int)result);
    } else if (target.image && target.width && target.height && target.semaphore == (uint64_t)(uintptr_t)ready) {
        VkImageLayout layout = (VkImageLayout)target.layout;
        if (g_nvn_asagiri_async_present) {
            const uint32_t slot_idx = g_asagiri_async_next & (ASAGIRI_ASYNC_PRESENT_SLOTS - 1u);
            const uint64_t pr_t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
            asagiri_async_slot_retire(instance, slot_idx);
            const uint64_t pc_t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
            if (pr_t0) __atomic_fetch_add(&g_asagiri_rb_pr_ns, pc_t0 - pr_t0, __ATOMIC_RELAXED);
            shown = vk_present_asagiri_async(slot_idx, (VkImage)(uintptr_t)target.image, ready, target.width,
                                             target.height, guest_w, guest_h, &layout, crop);
            if (pc_t0) __atomic_fetch_add(&g_asagiri_rb_pc_ns, asagiri_mono_ns() - pc_t0, __ATOMIC_RELAXED);
            target.layout = (uint32_t)layout;
            if (shown) {
                /* Drain show + vkQueuePresentKHR on boot warm-up, ASYNC_PRESENT=1, and fallback/teardown.
                   Steady-state ASYNC_PRESENT>=2 overlaps vk_rec with guest/ser; Frame N+1 drains before submit. */
                if (sync_rec) vk_rec_sync();
                AsagiriAsyncSlot* slot = &g_asagiri_async_slots[slot_idx];
                slot->active = 1;
                slot->name = name;
                slot->target = target;
                slot->target.name = slot->name;
                slot->ready = ready;
                g_asagiri_async_next++;
                return 1;
            }
        } else {
            const uint64_t pc_t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
            shown = vk_present_asagiri((VkImage)(uintptr_t)target.image, ready, target.width, target.height, guest_w,
                                       guest_h, &layout, crop);
            if (pc_t0) __atomic_fetch_add(&g_asagiri_rb_pc_ns, asagiri_mono_ns() - pc_t0, __ATOMIC_RELAXED);
            target.layout = (uint32_t)layout;
        }
    }
    /* Only a successful copy has waited for the signal. On fallback the
       producer may still be writing the image and signaling ready. */
    const int complete = shown || asagiri_drain_admitted(0);
    if (result == ASAGIRI_RESULT_OK) {
        if (!shown) WARN_LIMIT(1, "asagiri: cannot display %s, using the window buffer\n", name);
        const asagiri_result released = asagiri_target_release(instance, &target);
        if (released != ASAGIRI_RESULT_OK)
            WARN("asagiri: release of %s failed (result %d)\n", name, (int)released);
    }
    if (complete) asagiri_sem_release(ready, shown);
    else WARN("asagiri: cannot confirm display signal completion, retaining semaphore\n");
    return shown;
}

static void asagiri_deferred_present_flush(asagiri* instance, int show_on_screen, int sync_rec) {
    if (!g_asagiri_deferred_present.active) return;
    AsagiriDeferredPresent dp = g_asagiri_deferred_present;
    g_asagiri_deferred_present = (AsagiriDeferredPresent){0};
    if (show_on_screen) {
        (void)asagiri_present(instance, dp.frame_number, dp.name, dp.ready, dp.present_width, dp.present_height,
                              dp.crop, sync_rec);
        return;
    }
    pm_lock(&g_asagiri_in_flight_lock);
    while (g_asagiri_present_ready_frame < dp.frame_number)
        pc_wait(&g_asagiri_present_done, &g_asagiri_in_flight_lock, -1);
    pm_unlock(&g_asagiri_in_flight_lock);
    const int complete = asagiri_drain_admitted(0);
    if (instance) {
        asagiri_target target = {.size = sizeof target, .version = ASAGIRI_INTERFACE_VERSION, .name = dp.name};
        if (asagiri_target_acquire(instance, &target) == ASAGIRI_RESULT_OK) {
            const asagiri_result released = asagiri_target_release(instance, &target);
            if (released != ASAGIRI_RESULT_OK)
                WARN("asagiri: release of %s failed (result %d)\n", dp.name, (int)released);
        }
    }
    if (dp.ready && g_vk.dev) {
        if (complete) asagiri_sem_release(dp.ready, 0);
        else WARN("asagiri: cannot confirm display signal completion, retaining semaphore\n");
    }
}

static int asagiri_sweep_buf_reserve(size_t need) {
    if (need <= g_asagiri_sweep_cap) return 1;
    size_t next_cap = g_asagiri_sweep_cap ? g_asagiri_sweep_cap : 256u;
    while (next_cap < need) {
        if (next_cap > SIZE_MAX / 2u / sizeof *g_asagiri_sweep_lens) {
            next_cap = need;
            break;
        }
        next_cap *= 2u;
    }
    if (next_cap > SIZE_MAX / sizeof *g_asagiri_sweep_hosts || next_cap > SIZE_MAX / sizeof *g_asagiri_sweep_lens)
        return 0;
    const u8** nh = realloc(g_asagiri_sweep_hosts, next_cap * sizeof *nh);
    if (!nh) return 0;
    g_asagiri_sweep_hosts = nh;
    u64* nl = realloc(g_asagiri_sweep_lens, next_cap * sizeof *nl);
    if (!nl) return 0;
    g_asagiri_sweep_lens = nl;
    g_asagiri_sweep_cap = next_cap;
    return 1;
}

static inline u32 asagiri_clean_page_bit(u64 page) {
    return (u32)(((page * UINT64_C(0x9e3779b97f4a7c15)) >> 54) & 1023u);
}

static inline void asagiri_clean_page_mark(u64 bits[16], u64 page) {
    const u32 b = asagiri_clean_page_bit(page);
    bits[b >> 6] |= UINT64_C(1) << (b & 63u);
}

static inline int asagiri_clean_page_has(const u64 bits[16], u64 page) {
    const u32 b = asagiri_clean_page_bit(page);
    return (bits[b >> 6] & (UINT64_C(1) << (b & 63u))) != 0;
}

typedef struct {
    u64 p0, p1;
} AsagiriPageSpan;

static inline int asagiri_clean_page_blocked(const u64 bits[16], const AsagiriPageSpan* wide, size_t wide_n,
                                             u64 page) {
    if (asagiri_clean_page_has(bits, page)) return 1;
    for (size_t i = 0; i < wide_n; i++)
        if (page >= wide[i].p0 && page <= wide[i].p1) return 1;
    return 0;
}

static inline int asagiri_span_single_page(u64 gva, u64 end) {
    return end > gva && (gva >> 12) == ((end - 1u) >> 12);
}

static int asagiri_dirty_cmp_gva(const void* a, const void* b) {
    const OwnWatchLiveSpan* x = (const OwnWatchLiveSpan*)a;
    const OwnWatchLiveSpan* y = (const OwnWatchLiveSpan*)b;
    if (x->gva != y->gva) return x->gva < y->gva ? -1 : 1;
    if (x->size != y->size) return x->size < y->size ? -1 : 1;
    return 0;
}

static int asagiri_interval_cmp(const void* a, const void* b) {
    const AsagiriGvaInterval* x = (const AsagiriGvaInterval*)a;
    const AsagiriGvaInterval* y = (const AsagiriGvaInterval*)b;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    if (x->end != y->end) return x->end < y->end ? -1 : 1;
    return 0;
}

static size_t asagiri_interval_sort_merge(AsagiriGvaInterval* arr, size_t n) {
    if (n <= 1u) return n;
    qsort(arr, n, sizeof *arr, asagiri_interval_cmp);
    size_t out = 0;
    for (size_t i = 0; i < n; i++) {
        if (arr[i].end <= arr[i].start) continue;
        if (out && arr[i].start <= arr[out - 1u].end) {
            if (arr[i].end > arr[out - 1u].end) arr[out - 1u].end = arr[i].end;
        } else {
            arr[out++] = arr[i];
        }
    }
    return out;
}

static int asagiri_interval_push(AsagiriGvaInterval** buf, size_t* count, size_t* cap, u64 start, u64 end) {
    if (end <= start) return 1;
    if (*count && start <= (*buf)[*count - 1u].end && end >= (*buf)[*count - 1u].start) {
        if (start < (*buf)[*count - 1u].start) (*buf)[*count - 1u].start = start;
        if (end > (*buf)[*count - 1u].end) (*buf)[*count - 1u].end = end;
        return 1;
    }
    if (*count == *cap) {
        size_t next_cap = *cap ? *cap * 2u : 128u;
        if (next_cap > SIZE_MAX / sizeof **buf) return 0;
        AsagiriGvaInterval* next = realloc(*buf, next_cap * sizeof *next);
        if (!next) return 0;
        *buf = next;
        *cap = next_cap;
    }
    (*buf)[(*count)++] = (AsagiriGvaInterval){start, end};
    return 1;
}

typedef struct {
    u64** off;
    u64** len;
    size_t* count;
    size_t* cap;
    int oom;
} AsagiriCpuDirtyCtx;

static void asagiri_cpu_dirty_cb(void* user, u64 cpu_off, u64 len) {
    AsagiriCpuDirtyCtx* ctx = (AsagiriCpuDirtyCtx*)user;
    if (ctx->oom || !len) return;
    if (*ctx->count && (*ctx->off)[*ctx->count - 1u] + (*ctx->len)[*ctx->count - 1u] == cpu_off) {
        (*ctx->len)[*ctx->count - 1u] += len;
        return;
    }
    if (*ctx->count == *ctx->cap) {
        size_t next_cap = *ctx->cap ? *ctx->cap * 2u : 256u;
        if (next_cap < *ctx->cap || next_cap > SIZE_MAX / sizeof **ctx->off) {
            ctx->oom = 1;
            return;
        }
        u64* noff = realloc(*ctx->off, next_cap * sizeof *noff);
        if (!noff) {
            ctx->oom = 1;
            return;
        }
        *ctx->off = noff;
        u64* nlen = realloc(*ctx->len, next_cap * sizeof *nlen);
        if (!nlen) {
            ctx->oom = 1;
            return;
        }
        *ctx->len = nlen;
        *ctx->cap = next_cap;
    }
    (*ctx->off)[*ctx->count] = cpu_off;
    (*ctx->len)[*ctx->count] = len;
    (*ctx->count)++;
}

typedef struct {
    AsagiriGvaInterval** out;
    size_t* count;
    size_t* cap;
    int oom;
} AsagiriWwAliasCtx;

static void asagiri_ww_alias_cb(void* user, u64 gva, u64 n) {
    AsagiriWwAliasCtx* ctx = (AsagiriWwAliasCtx*)user;
    if (ctx->oom || !n) return;
    const u64 end = n > UINT64_MAX - gva ? UINT64_MAX : gva + n;
    if (!asagiri_interval_push(ctx->out, ctx->count, ctx->cap, gva, end)) ctx->oom = 1;
}

/* Unified write-watch preparation for SNX_ARCEUS_ASAGIRI_WW_BUFFERS=1: sweeps tracked 64 KiB
   sub-leaves plus live lazy spans via vk_ww_sweep_tracked(), translates dirty tracked 4 KiB
   CPU runs via gmmu_aliases_batch, and subtracts clean GPU-written spans before emitting writes. */
typedef struct {
    u64 gva_pg;
    u8* host_pg;
    u8 valid;
} AsagiriHostPageSlot;

/* Direct-mapped per-call cache for single-page gmem_host() lookups on 4 KiB GMMU pages. */
static inline u8* asagiri_cached_gmem_host(AsagiriHostPageSlot cache[256], u64 gva, u64 size, int* out_dup_page) {
    if (out_dup_page) *out_dup_page = 0;
    if (size && size <= 4096u && (gva >> 12) == ((gva + size - 1u) >> 12)) {
        const u64 pg = gva >> 12;
        const size_t idx = (size_t)((pg * UINT64_C(0x9e3779b97f4a7c15)) >> 56);
        if (cache[idx].valid && cache[idx].gva_pg == pg) {
            if (out_dup_page) *out_dup_page = 1;
            return cache[idx].host_pg ? cache[idx].host_pg + (gva & 4095u) : NULL;
        }
        u8* host = gmem_host(gva, size);
        cache[idx].gva_pg = pg;
        cache[idx].host_pg = host ? host - (gva & 4095u) : NULL;
        cache[idx].valid = 1;
        return host;
    }
    return gmem_host(gva, size);
}

static int asagiri_ww_buf_prepare(asagiri* instance, u32* out_wseen, int* out_ran_epoch, int* out_ww_buf_failed) {
    const uint64_t t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
    const int lazy_on = g_nvn_asagiri_lazy_watch != 0;
    if (g_asagiri_profile_on && lazy_on) __atomic_fetch_add(&g_asagiri_rb_lazy_submits, 1, __ATOMIC_RELAXED);

    size_t live_n = 0;
    if (lazy_on && __atomic_load_n(&g_own_watch_any, __ATOMIC_ACQUIRE))
        live_n = own_watch_snapshot_live(&g_asagiri_live_snap, &g_asagiri_live_snap_cap);
    if (g_asagiri_profile_on && lazy_on) __atomic_store_n(&g_asagiri_rb_lazy_live_n, (uint64_t)live_n, __ATOMIC_RELAXED);

    if (live_n && !asagiri_sweep_buf_reserve(live_n)) {
        *out_ww_buf_failed = 1;
        return 0;
    }
    AsagiriHostPageSlot pg_cache[256] = {0};
    for (size_t i = 0; i < live_n; i++) {
        g_asagiri_sweep_hosts[i] =
            asagiri_cached_gmem_host(pg_cache, g_asagiri_live_snap[i].gva, g_asagiri_live_snap[i].size, NULL);
        g_asagiri_sweep_lens[i] = g_asagiri_live_snap[i].size;
    }

    OwnWatchLiveSpan stack_dirty[64];
    OwnWatchLiveSpan* dirty_lazy = stack_dirty;
    size_t dirty_lazy_n = 0, dirty_lazy_cap = 64u;
    size_t clean_lazy_n = 0, ww_dirty_n = 0, cpu_dirty_n = 0;
    int alloc_oom = 0;

    AsagiriCpuDirtyCtx cpu_ctx = {
        .off = &g_asagiri_cpu_dirty_off,
        .len = &g_asagiri_cpu_dirty_len,
        .count = &cpu_dirty_n,
        .cap = &g_asagiri_cpu_dirty_cap,
        .oom = 0,
    };

    const uint64_t ww_t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
    vk_lock();
    if (!vk_ww_ensure_active() ||
        !vk_ww_sweep_tracked(g_asagiri_ww_buf_clock, g_asagiri_ww_buf_has_clock, 1, g_asagiri_sweep_hosts,
                             g_asagiri_sweep_lens, live_n, asagiri_cpu_dirty_cb, &cpu_ctx)) {
        vk_unlock();
        *out_ww_buf_failed = 1;
        return 0;
    }
    if (cpu_ctx.oom) alloc_oom = 1;
    *out_ran_epoch = 1;
    for (size_t i = 0; !alloc_oom && i < live_n; i++) {
        const OwnWatchLiveSpan* s = &g_asagiri_live_snap[i];
        const u8* host = g_asagiri_sweep_hosts[i];
        if (!host || vk_ww_page_written_since(host, s->size, s->wseen) != 0) {
            if (dirty_lazy_n == dirty_lazy_cap) {
                const size_t next_cap = dirty_lazy_cap * 2u;
                OwnWatchLiveSpan* next = dirty_lazy == stack_dirty ? malloc(next_cap * sizeof *next)
                                                                   : realloc(dirty_lazy, next_cap * sizeof *next);
                if (!next) {
                    alloc_oom = 1;
                    break;
                }
                if (dirty_lazy == stack_dirty) memcpy(next, stack_dirty, dirty_lazy_n * sizeof *next);
                dirty_lazy = next;
                dirty_lazy_cap = next_cap;
            }
            dirty_lazy[dirty_lazy_n++] = *s;
        } else if (s->size) {
            const u64 s_end = s->size > UINT64_MAX - s->gva ? UINT64_MAX : s->gva + s->size;
            if (!asagiri_interval_push(&g_asagiri_clean_lazy, &clean_lazy_n, &g_asagiri_clean_lazy_cap, s->gva,
                                       s_end)) {
                alloc_oom = 1;
                break;
            }
        }
    }
    const u32 now = vk_ww_now();
    *out_wseen = now;
    if (!alloc_oom) {
        g_asagiri_ww_buf_clock = now;
        g_asagiri_ww_buf_has_clock = 1;
    }
    vk_unlock();
    if (ww_t0) __atomic_fetch_add(&g_asagiri_rb_lazy_ww_ns, asagiri_mono_ns() - ww_t0, __ATOMIC_RELAXED);

    if (alloc_oom) {
        if (dirty_lazy != stack_dirty) free(dirty_lazy);
        *out_ww_buf_failed = 1;
        return 0;
    }

    const uint64_t inv_t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
    if (cpu_dirty_n) {
        AsagiriWwAliasCtx alias_ctx = {
            .out = &g_asagiri_ww_dirty,
            .count = &ww_dirty_n,
            .cap = &g_asagiri_ww_dirty_cap,
            .oom = 0,
        };
        for (size_t off = 0; off < cpu_dirty_n && !alias_ctx.oom;) {
            const u32 chunk = cpu_dirty_n - off > UINT32_MAX ? UINT32_MAX : (u32)(cpu_dirty_n - off);
            gmmu_aliases_batch(g_asagiri_cpu_dirty_off + off, g_asagiri_cpu_dirty_len + off, chunk,
                               asagiri_ww_alias_cb, &alias_ctx);
            off += chunk;
        }
        if (alias_ctx.oom) {
            if (dirty_lazy != stack_dirty) free(dirty_lazy);
            *out_ww_buf_failed = 1;
            return 0;
        }
    }
    size_t dropped_n = 0;
    if (dirty_lazy_n) {
        dropped_n = own_watch_drop_exact_batch(dirty_lazy, dirty_lazy_n);
        for (size_t i = 0; i < dropped_n; i++) {
            const u64 s = dirty_lazy[i].gva;
            const u64 e = dirty_lazy[i].size > UINT64_MAX - s ? UINT64_MAX : s + dirty_lazy[i].size;
            if (!asagiri_interval_push(&g_asagiri_ww_dirty, &ww_dirty_n, &g_asagiri_ww_dirty_cap, s, e)) {
                if (dirty_lazy != stack_dirty) free(dirty_lazy);
                *out_ww_buf_failed = 1;
                return 0;
            }
        }
    }
    if (dirty_lazy != stack_dirty) free(dirty_lazy);

    clean_lazy_n = asagiri_interval_sort_merge(g_asagiri_clean_lazy, clean_lazy_n);
    ww_dirty_n = asagiri_interval_sort_merge(g_asagiri_ww_dirty, ww_dirty_n);

    uint64_t inv_calls = 0;
    size_t c = 0;
    for (size_t i = 0; i < ww_dirty_n; i++) {
        u64 cur = g_asagiri_ww_dirty[i].start;
        const u64 end = g_asagiri_ww_dirty[i].end;
        while (c < clean_lazy_n && g_asagiri_clean_lazy[c].end <= cur) c++;
        size_t k = c;
        while (cur < end) {
            u64 piece_end = end;
            if (k < clean_lazy_n && g_asagiri_clean_lazy[k].start < end) {
                if (g_asagiri_clean_lazy[k].start > cur) {
                    piece_end = g_asagiri_clean_lazy[k].start;
                } else {
                    cur = g_asagiri_clean_lazy[k].end;
                    k++;
                    continue;
                }
            }
            const asagiri_range range = {.size = (uint32_t)sizeof range,
                                         .version = ASAGIRI_INTERFACE_VERSION,
                                         .address = cur,
                                         .length = piece_end - cur};
            const asagiri_result r = asagiri_range_need_write(instance, &range);
            inv_calls++;
            if (r != ASAGIRI_RESULT_OK)
                WARN("asagiri: ww-buf write invalidate failed gva=%llx len=%llu (result %d)\n",
                     (unsigned long long)cur, (unsigned long long)(piece_end - cur), (int)r);
            cur = piece_end;
        }
    }
    if (g_asagiri_profile_on) {
        const uint64_t end_ns = asagiri_mono_ns();
        __atomic_fetch_add(&g_asagiri_rb_ww_buf_ns, end_ns - t0, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_asagiri_rb_ww_buf_inv_calls, inv_calls, __ATOMIC_RELAXED);
        if (lazy_on) {
            __atomic_fetch_add(&g_asagiri_rb_lazy_inv_ns, end_ns - inv_t0, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_asagiri_rb_lazy_dirty_n, (uint64_t)dropped_n, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_asagiri_rb_lazy_inv_calls, inv_calls, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_asagiri_rb_lazy_sync_ns, end_ns - t0, __ATOMIC_RELAXED);
        }
    }
    return lazy_on;
}

/* Check held GPU-written spans against Windows write-watch before submitting a new frame.
   Sweeps active leaves quietly in large runs, then drops and coalesces dirty spans. */
B26_INLINE int asagiri_lazy_watch_prepare(B26Job* b, asagiri* instance, u32* out_wseen, int* out_ran_epoch, int* out_ww_buf_failed) {
    *out_ran_epoch = 0;
    *out_ww_buf_failed = 0;
    if (g_nvn_asagiri_ww_buffers) return asagiri_ww_buf_prepare(instance, out_wseen, out_ran_epoch, out_ww_buf_failed);
    if (!g_nvn_asagiri_lazy_watch) return 0;
    const uint64_t t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
    if (g_asagiri_profile_on) __atomic_fetch_add(&g_asagiri_rb_lazy_submits, 1, __ATOMIC_RELAXED);
    vk_lock();
    const int ww_ok = vk_ww_ensure_active();
    if (!ww_ok) {
        vk_unlock();
        return 0;
    }
    if (!__atomic_load_n(&g_own_watch_any, __ATOMIC_ACQUIRE)) {
        *out_wseen = vk_ww_now();
        vk_unlock();
        if (g_asagiri_profile_on) {
            __atomic_store_n(&g_asagiri_rb_lazy_live_n, 0, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_asagiri_rb_lazy_sync_ns, asagiri_mono_ns() - t0, __ATOMIC_RELAXED);
        }
        return 1;
    }
    vk_unlock();

    B26_END(b, setup_ns);
    const size_t live_n = b ? own_watch_snapshot_live_diag(&g_asagiri_live_snap, &g_asagiri_live_snap_cap, b)
                            : own_watch_snapshot_live(&g_asagiri_live_snap, &g_asagiri_live_snap_cap);
    if (b) b->c.live = live_n;
    if (g_asagiri_profile_on) __atomic_store_n(&g_asagiri_rb_lazy_live_n, (uint64_t)live_n, __ATOMIC_RELAXED);
    if (!live_n) {
        vk_lock();
        *out_wseen = vk_ww_now();
        vk_unlock();
        if (g_asagiri_profile_on)
            __atomic_fetch_add(&g_asagiri_rb_lazy_sync_ns, asagiri_mono_ns() - t0, __ATOMIC_RELAXED);
        return 1;
    }
    if (!asagiri_sweep_buf_reserve(live_n)) return 0;
    AsagiriHostPageSlot pg_cache[256] = {0};
    for (size_t i = 0; i < live_n; i++) {
        int dup;
        g_asagiri_sweep_hosts[i] =
            asagiri_cached_gmem_host(pg_cache, g_asagiri_live_snap[i].gva, g_asagiri_live_snap[i].size, b ? &dup : NULL);
        if (b) {
            b->c.host_reuse += dup;
            b->c.host_miss += !g_asagiri_sweep_hosts[i];
        }
        g_asagiri_sweep_lens[i] = g_asagiri_live_snap[i].size;
    }
    OwnWatchLiveSpan stack_dirty[64];
    OwnWatchLiveSpan* dirty = stack_dirty;
    size_t dirty_n = 0, dirty_cap = 64u;
    u64 clean_page_bits[16] = {0};
    AsagiriPageSpan wide_clean[64];
    size_t wide_clean_n = 0;
    int has_wide_clean = 0;
    const uint64_t ww_t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
    B26_END(b, host_ns);
    vk_lock();
    B26_END(b, vk_wait_ns);
    if (!vk_ww_sweep_hosts_sub(g_asagiri_sweep_hosts, g_asagiri_sweep_lens, live_n)) {
        vk_unlock();
        return 0;
    }
    B26_END(b, sweep_ns);
    *out_ran_epoch = 1;
    for (size_t i = 0; i < live_n; i++) {
        const OwnWatchLiveSpan* s = &g_asagiri_live_snap[i];
        const u8* host = g_asagiri_sweep_hosts[i];
        if (b) {
            if (s->size && s->size - 1 <= 4095 - (s->gva & 4095)) ++b->c.single;
            else ++b->c.wide;
        }
        if (!host || vk_ww_page_written_since(host, s->size, s->wseen) != 0) {
            if (dirty_n == dirty_cap) {
                const size_t next_cap = dirty_cap * 2u;
                OwnWatchLiveSpan* next =
                    dirty == stack_dirty ? malloc(next_cap * sizeof *next) : realloc(dirty, next_cap * sizeof *next);
                if (!next) {
                    if (dirty != stack_dirty) free(dirty);
                    vk_unlock();
                    return 0;
                }
                if (dirty == stack_dirty) memcpy(next, stack_dirty, dirty_n * sizeof *next);
                dirty = next;
                dirty_cap = next_cap;
            }
            dirty[dirty_n++] = *s;
        } else if (!has_wide_clean && s->size) {
            const u64 s_end = s->size > UINT64_MAX - s->gva ? UINT64_MAX : s->gva + s->size;
            const u64 p0 = s->gva >> 12, p1 = (s_end - 1u) >> 12;
            if (p1 - p0 < 16u) {
                for (u64 p = p0; p <= p1; p++) asagiri_clean_page_mark(clean_page_bits, p);
            } else if (wide_clean_n && p0 <= wide_clean[wide_clean_n - 1].p1 + (wide_clean[wide_clean_n - 1].p1 < UINT64_MAX) &&
                       p1 >= wide_clean[wide_clean_n - 1].p0) {
                if (p0 < wide_clean[wide_clean_n - 1].p0) wide_clean[wide_clean_n - 1].p0 = p0;
                if (p1 > wide_clean[wide_clean_n - 1].p1) wide_clean[wide_clean_n - 1].p1 = p1;
            } else if (wide_clean_n < 64u) {
                wide_clean[wide_clean_n++] = (AsagiriPageSpan){p0, p1};
            } else {
                has_wide_clean = 1;
            }
        }
    }
    *out_wseen = vk_ww_now();
    vk_unlock();
    B26_END(b, class_ns);
    if (ww_t0) __atomic_fetch_add(&g_asagiri_rb_lazy_ww_ns, asagiri_mono_ns() - ww_t0, __ATOMIC_RELAXED);

    if (dirty_n) {
        const uint64_t inv_t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
        if (b) {
            b->c.dirty = dirty_n;
            b->c.wide_full = has_wide_clean;
        }
        B26_END(b, sync_tail_ns);
        const size_t dropped_n = b ? own_watch_drop_exact_batch_diag(dirty, dirty_n, b)
                                   : own_watch_drop_exact_batch(dirty, dirty_n);
        if (b) b->c.drop = dropped_n;
        if (dropped_n > 1) qsort(dirty, dropped_n, sizeof *dirty, asagiri_dirty_cmp_gva);
        B26_END(b, sort_ns);
        uint64_t inv_calls = 0;
        for (size_t i = 0; i < dropped_n;) {
            const u64 run_start = dirty[i].gva;
            u64 run_end = dirty[i].size > UINT64_MAX - run_start ? UINT64_MAX : run_start + dirty[i].size;
            int run_tail_single = asagiri_span_single_page(run_start, run_end);
            u64 run_tail_page = run_end ? (run_end - 1u) >> 12 : 0;
            i++;
            while (i < dropped_n) {
                const u64 d_start = dirty[i].gva;
                const u64 d_end = dirty[i].size > UINT64_MAX - d_start ? UINT64_MAX : d_start + dirty[i].size;
                const int d_single = asagiri_span_single_page(d_start, d_end);
                const u64 d_page = d_start >> 12;
                if (d_start <= run_end) {
                    if (d_end > run_end) {
                        run_end = d_end;
                        run_tail_single = d_single;
                        run_tail_page = (run_end - 1u) >> 12;
                    }
                    i++;
                    continue;
                }
                /* Single-page dirty spans on pages with no clean live spans can coalesce safely. */
                if (!has_wide_clean && run_tail_single && d_single &&
                    (d_page == run_tail_page ||
                     (run_tail_page < (UINT64_MAX >> 12) && d_page == run_tail_page + 1u)) &&
                    !asagiri_clean_page_blocked(clean_page_bits, wide_clean, wide_clean_n, run_tail_page) &&
                    !asagiri_clean_page_blocked(clean_page_bits, wide_clean, wide_clean_n, d_page)) {
                    run_end = d_end;
                    run_tail_single = 1;
                    run_tail_page = d_page;
                    i++;
                    continue;
                }
                if (b && run_tail_single && d_single && d_page >= run_tail_page &&
                    d_page - run_tail_page <= 1) ++b->c.blocked;
                break;
            }
            if (b) {
                ++b->c.invalidations;
                b->c.inv_bytes += run_end - run_start;
            }
            const asagiri_range range = {.size = (uint32_t)sizeof range,
                                         .version = ASAGIRI_INTERFACE_VERSION,
                                         .address = run_start,
                                         .length = run_end - run_start};
            const asagiri_result r = asagiri_range_need_write(instance, &range);
            inv_calls++;
            if (r != ASAGIRI_RESULT_OK)
                WARN("asagiri: lazy-watch write invalidate failed gva=%llx len=%llu (result %d)\n",
                     (unsigned long long)run_start, (unsigned long long)(run_end - run_start), (int)r);
        }
        B26_END(b, inv_ns);
        if (inv_t0) {
            __atomic_fetch_add(&g_asagiri_rb_lazy_inv_ns, asagiri_mono_ns() - inv_t0, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_asagiri_rb_lazy_dirty_n, (uint64_t)dropped_n, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_asagiri_rb_lazy_inv_calls, inv_calls, __ATOMIC_RELAXED);
        }
    }
    if (dirty != stack_dirty) free(dirty);
    if (g_asagiri_profile_on) __atomic_fetch_add(&g_asagiri_rb_lazy_sync_ns, asagiri_mono_ns() - t0, __ATOMIC_RELAXED);
    return 1;
}

static int asagiri_tex_watch_snap_reserve(size_t need) {
    if (need <= g_tex_watch_snap_cap) return 1;
    size_t cap = g_tex_watch_snap_cap ? g_tex_watch_snap_cap : 64u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) return 0;
        cap *= 2u;
    }
    if (cap > SIZE_MAX / sizeof *g_tex_watch_snap) return 0;
    AsagiriTexWatchEntry* snap = realloc(g_tex_watch_snap, cap * sizeof *g_tex_watch_snap);
    if (!snap) return 0;
    g_tex_watch_snap = snap;
    const u8** hosts = realloc(g_tex_watch_hosts, cap * sizeof *g_tex_watch_hosts);
    if (!hosts) return 0;
    g_tex_watch_hosts = hosts;
    u64* lens = realloc(g_tex_watch_lens, cap * sizeof *g_tex_watch_lens);
    if (!lens) return 0;
    g_tex_watch_lens = lens;
    uint8_t* dirty = realloc(g_tex_watch_dirty, cap * sizeof *g_tex_watch_dirty);
    if (!dirty) return 0;
    g_tex_watch_dirty = dirty;
    g_tex_watch_snap_cap = cap;
    return 1;
}

static void asagiri_tex_watch_emit(asagiri* instance, uint64_t gva, uint64_t alias_gva, uint64_t size) {
    const asagiri_range r0 = {
        .size = (uint32_t)sizeof r0, .version = ASAGIRI_INTERFACE_VERSION, .address = gva, .length = size};
    const asagiri_result res0 = asagiri_range_need_write(instance, &r0);
    if (res0 != ASAGIRI_RESULT_OK)
        WARN("asagiri: tex-watch invalidate failed gva=%llx len=%llu (result %d)\n", (unsigned long long)gva,
             (unsigned long long)size, (int)res0);
    if (alias_gva && alias_gva != gva) {
        const asagiri_range r1 = {
            .size = (uint32_t)sizeof r1, .version = ASAGIRI_INTERFACE_VERSION, .address = alias_gva, .length = size};
        const asagiri_result res1 = asagiri_range_need_write(instance, &r1);
        if (res1 != ASAGIRI_RESULT_OK)
            WARN("asagiri: tex-watch alias invalidate failed gva=%llx len=%llu (result %d)\n",
                 (unsigned long long)alias_gva, (unsigned long long)size, (int)res1);
    }
}

/* Sweep CPU-accessible watched textures (e.g. glyph atlases) for direct CPU writes without FlushTexels.
   WW_BUFFERS covers ordinary dirty leaves. Explicit flushes still require a hash even in that mode. */
static void asagiri_tex_watch_prepare(asagiri* instance, int present) {
    const int defer = __atomic_load_n(&g_nvn_texel_defer, __ATOMIC_RELAXED);
    if (g_nvn_asagiri_ww_buffers && !defer) return;
    if (!__atomic_load_n(&g_tex_watch_count, __ATOMIC_ACQUIRE)) {
        if (g_asagiri_profile_on) __atomic_store_n(&g_asagiri_rb_tex_w_n, 0u, __ATOMIC_RELAXED);
        return;
    }
    const uint64_t t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
    pm_lock(&g_tex_watch_lock);
    const size_t n = g_tex_watch_len;
    if (!n || !asagiri_tex_watch_snap_reserve(n)) {
        pm_unlock(&g_tex_watch_lock);
        if (n) texel_flush_remaining(instance);
        return;
    }
    memcpy(g_tex_watch_snap, g_tex_watch, n * sizeof *g_tex_watch_snap);
    if (defer) {
        for (size_t i = 0; i < n; i++)
            g_tex_watch_snap[i].flush_dirty = __atomic_exchange_n(&g_tex_watch[i].flush_dirty, 0, __ATOMIC_ACQ_REL);
    }
    pm_unlock(&g_tex_watch_lock);
    if (g_asagiri_profile_on) __atomic_store_n(&g_asagiri_rb_tex_w_n, (uint64_t)n, __ATOMIC_RELAXED);

    size_t valid_n = 0;
    for (size_t i = 0; i < n; i++) {
        g_tex_watch_dirty[i] = g_tex_watch_snap[i].flush_dirty;
        if (g_nvn_asagiri_ww_buffers && !g_tex_watch_dirty[i]) continue;
        g_tex_watch_hosts[i] = gmem_host(g_tex_watch_snap[i].gva, g_tex_watch_snap[i].size);
        g_tex_watch_lens[i] = g_tex_watch_snap[i].size;
        if (!g_tex_watch_hosts[i] && g_tex_watch_dirty[i]) {
            const AsagiriTexWatchEntry* s = &g_tex_watch_snap[i];
            asagiri_tex_watch_emit(instance, s->gva, s->alias_gva, s->size);
            g_tex_watch_dirty[i] = 0;
        }
        if (g_tex_watch_hosts[i]) valid_n++;
    }
    if (!valid_n) {
        if (t0) __atomic_fetch_add(&g_asagiri_rb_tex_w_ns, asagiri_mono_ns() - t0, __ATOMIC_RELAXED);
        return;
    }

    u32 wnow = 0;
    int advance_wseen = 0;
    if (!g_nvn_asagiri_ww_buffers) vk_lock();
    const int ww_ok = !g_nvn_asagiri_ww_buffers && vk_ww_ensure_active();
    if (ww_ok) {
        const int sweep_ok = vk_ww_sweep_hosts_sub(g_tex_watch_hosts, g_tex_watch_lens, n);
        if (sweep_ok) {
            wnow = vk_ww_now();
            advance_wseen = 1;
            for (size_t i = 0; i < n; i++) {
                if (!g_tex_watch_hosts[i]) continue;
                if (!g_tex_watch_snap[i].has_hash ||
                    vk_ww_page_written_since(g_tex_watch_hosts[i], g_tex_watch_snap[i].size,
                                             g_tex_watch_snap[i].wseen) != 0)
                    g_tex_watch_dirty[i] = 1;
            }
        } else {
            /* Conservative fallback on WW sweep failure: content-hash every live watched texture. */
            for (size_t i = 0; i < n; i++)
                if (g_tex_watch_hosts[i]) g_tex_watch_dirty[i] = 1;
        }
    }
    if (!g_nvn_asagiri_ww_buffers) vk_unlock();
    if (!ww_ok && !g_nvn_asagiri_ww_buffers) {
        for (size_t i = 0; i < n; i++) {
            if (g_tex_watch_hosts[i] && g_tex_watch_snap[i].is_atlas_candidate &&
                (present || !g_tex_watch_snap[i].has_hash))
                g_tex_watch_dirty[i] = 1;
        }
    }

    uint64_t inv_n = 0, fp_n = 0;
    int any_updated = 0;
    for (size_t i = 0; i < n; i++) {
        if (!g_tex_watch_dirty[i]) continue;
        AsagiriTexWatchEntry* s = &g_tex_watch_snap[i];
        uint64_t h_lo = 0, h_hi = 0;
        asagiri_tex_watch_hash128(g_tex_watch_hosts[i], s->size, &h_lo, &h_hi);
        const int changed = !s->has_hash || h_lo != s->hash_lo || h_hi != s->hash_hi;
        s->hash_lo = h_lo;
        s->hash_hi = h_hi;
        s->has_hash = 1;
        if (advance_wseen) s->wseen = wnow;
        any_updated = 1;
        if (changed) {
            asagiri_tex_watch_emit(instance, s->gva, s->alias_gva, s->size);
            inv_n++;
        } else {
            fp_n++;
        }
    }

    if (any_updated) {
        pm_lock(&g_tex_watch_lock);
        for (size_t i = 0; i < n; i++) {
            if (!g_tex_watch_dirty[i]) continue;
            const AsagiriTexWatchEntry* s = &g_tex_watch_snap[i];
            if (i < g_tex_watch_len && g_tex_watch[i].tex_handle == s->tex_handle &&
                g_tex_watch[i].generation == s->generation) {
                g_tex_watch[i].hash_lo = s->hash_lo;
                g_tex_watch[i].hash_hi = s->hash_hi;
                g_tex_watch[i].has_hash = s->has_hash;
                if (advance_wseen) g_tex_watch[i].wseen = s->wseen;
                continue;
            }
            for (size_t j = 0; j < g_tex_watch_len; j++) {
                if (g_tex_watch[j].tex_handle == s->tex_handle && g_tex_watch[j].generation == s->generation) {
                    g_tex_watch[j].hash_lo = s->hash_lo;
                    g_tex_watch[j].hash_hi = s->hash_hi;
                    g_tex_watch[j].has_hash = s->has_hash;
                    if (advance_wseen) g_tex_watch[j].wseen = s->wseen;
                    break;
                }
            }
        }
        pm_unlock(&g_tex_watch_lock);
    }

    if (t0) {
        __atomic_fetch_add(&g_asagiri_rb_tex_w_ns, asagiri_mono_ns() - t0, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_asagiri_rb_tex_w_inv, inv_n, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_asagiri_rb_tex_w_fp, fp_n, __ATOMIC_RELAXED);
    }
}

typedef struct {
    uint64_t texture;
    uint32_t epoch, gen;
} AsagiriTexGenSlot;

/* The pinned record matching (texture, native_epoch) in one record list, or NULL. */
static const NvnPinnedTexture* asagiri_find_pin_in(NvnPinnedTexture* const* pins, uint32_t count, uint64_t texture,
                                                   uint32_t epoch) {
    if (!pins) return NULL;
    for (uint32_t i = 0; i < count; i++) {
        const NvnPinnedTexture* pin = pins[i];
        if (pin && pin->addr == texture && pin->native_epoch == epoch && pin->generation) return pin;
    }
    return NULL;
}

static const NvnPinnedTexture* asagiri_find_tex_pin(const NvnAsagiriBuffer* meta, const NvnAsagiriSegSink* sink,
                                                    uint64_t texture, uint32_t epoch) {
    const NvnPinnedTexture* pin =
        meta ? asagiri_find_pin_in(meta->tex_pins, meta->tex_pin_count, texture, epoch) : NULL;
    if (!pin && sink) pin = asagiri_find_pin_in(sink->tex_pins, sink->tex_pin_count, texture, epoch);
    return pin;
}

static inline int asagiri_lookup_tex_gen(NvnObjTab* objs, AsagiriTexGenSlot cache[64], const NvnAsagiriBuffer* meta,
                                         const NvnAsagiriSegSink* sink, uint64_t texture, uint32_t epoch,
                                         uint32_t* out_gen, int* used_pin) {
    if (!objs || !cache || !out_gen || !epoch) return 0;
    if (used_pin) *used_pin = 0;
    AsagiriTexGenSlot* slot = &cache[((uint32_t)(texture >> 4) * 2654435761u) & 63u];
    if (slot->gen && slot->texture == texture && slot->epoch == epoch) {
        *out_gen = slot->gen;
        if (used_pin) *used_pin = (slot->gen & NVN_PIN_GEN_BIT) != 0;
        return 1;
    }
    const NvnObj* o = nvn_objtab_find(objs, texture);
    uint32_t gen = 0;
    if (o && o->kind == NVN_OBJ_TEXTURE && o->data && !o->native_finalized && o->native_epoch == epoch && o->generation)
        gen = o->generation;
    else {
        /* A texture finalized or reinitialized after EndRecording resolves from the pinned record instead. */
        const NvnPinnedTexture* pin = asagiri_find_tex_pin(meta, sink, texture, epoch);
        if (!pin) return 0;
        gen = NVN_PIN_GEN_BIT | pin->native_epoch;
        if (used_pin) *used_pin = 1;
    }
    slot->texture = texture;
    slot->epoch = epoch;
    slot->gen = gen;
    *out_gen = gen;
    return 1;
}

/* A pinned list belongs to the store. Only edit submission-owned storage.
   When restoring baked lists for effects or typed-binds, restore native epochs in the private copy. */
static int asagiri_private_list(const NvnAsagiriBuffer* meta, NvnAsagiriBuffer* scratch, asagiri_command_list* wire) {
    if (wire->data == scratch->data) return 1;
    if (scratch->cap < wire->length) {
        uint8_t* copy = realloc(scratch->data, wire->length);
        if (!copy) return 0;
        scratch->data = copy;
        scratch->cap = wire->length;
    }
    if (wire->length) memcpy(scratch->data, wire->data, wire->length);
    if (meta && meta->tex_gens_baked && meta->tex_bind_offsets && meta->tex_bind_epochs) {
        for (uint32_t k = 0; k < meta->tex_bind_count; k++) {
            const size_t off = meta->tex_bind_offsets[k];
            if (off <= wire->length && wire->length - off >= sizeof(NvnNativeBindTexture))
                memcpy(scratch->data + off + offsetof(NvnNativeBindTexture, generation), &meta->tex_bind_epochs[k],
                       sizeof(uint32_t));
        }
    }
    scratch->used = wire->length;
    scratch->ops = meta->ops;
    wire->data = scratch->data;
    return 1;
}

/* Native replay stores the initialization epoch in BIND_TEXTURE. The renderer keys all texture references
   by object generation. Validate the epoch after dropping lists_lock, and translate only the private copy.
   The list may be pinned and shared across submits, including after a texture is reinitialized in place. */
static int asagiri_texture_generations_ex(const NvnAsagiriBuffer* meta, NvnAsagiriBuffer* scratch,
                                          asagiri_command_list* wire, const NvnAsagiriSegSink* sink) {
    if (!meta->has_texture_binds) return 1;
    if (!asagiri_private_list(meta, scratch, wire)) return 0;
    NvnObjTab* objs = nvn_asagiri_objtab();
    PMutex* lock = nvn_asagiri_objs_lock();
    AsagiriTexGenSlot cache[64] = {0};
    int ok = 1;
    pm_lock_shared(lock);
    if (meta->tex_bind_offsets && !meta->tex_bind_overflow) {
        for (uint32_t k = 0; k < meta->tex_bind_count; k++) {
            const size_t off = meta->tex_bind_offsets[k];
            if (off > wire->length || wire->length - off < sizeof(NvnNativeBindTexture)) {
                ok = 0;
                break;
            }
            uint8_t* side = scratch->data + off;
            NvnNativeBindTexture bind;
            memcpy(&bind, side, sizeof bind);
            if (bind.resolved) {
                uint32_t gen = 0;
                if (!asagiri_lookup_tex_gen(objs, cache, meta, sink, bind.texture, bind.generation, &gen, NULL)) {
                    ok = 0;
                    break;
                }
                memcpy(side + offsetof(NvnNativeBindTexture, generation), &gen, sizeof gen);
            }
        }
    } else {
        size_t pos = 0;
        while (pos < wire->length) {
            NvnAsagiriEntryHeader header;
            if (wire->length - pos < sizeof header) break;
            memcpy(&header, scratch->data + pos, sizeof header);
            const size_t payload = pos + sizeof header;
            if (header.bytes > wire->length - payload || header.raw_bytes > header.bytes ||
                header.native_bytes != header.bytes - header.raw_bytes)
                break;
            if (header.code == NVN_OP_BIND_TEXTURE && header.native_bytes) {
                NvnNativeBindTexture bind;
                if (header.native_bytes != sizeof bind) break;
                uint8_t* side = scratch->data + payload + header.raw_bytes;
                memcpy(&bind, side, sizeof bind);
                if (bind.resolved) {
                    uint32_t gen = 0;
                    if (!asagiri_lookup_tex_gen(objs, cache, meta, sink, bind.texture, bind.generation, &gen, NULL))
                        break;
                    memcpy(side + offsetof(NvnNativeBindTexture, generation), &gen, sizeof gen);
                }
            }
            pos = payload + header.bytes;
        }
        ok = pos == wire->length;
    }
    pm_unlock_shared(lock);
    return ok;
}

/* The public V4 decoder requires typed binds to contain only their raw payload. Other ops, including
   raw-word shader state and synthetic effect markers, keep their complete records. */
static int asagiri_typed_binds(NvnAsagiriBuffer* buffer) {
    size_t src = 0, dst = 0;
    while (src < buffer->used) {
        NvnAsagiriEntryHeader h;
        if (buffer->used - src < sizeof h) return 0;
        memcpy(&h, buffer->data + src, sizeof h);
        const size_t payload = src + sizeof h;
        if (h.bytes > buffer->used - payload || h.raw_bytes > h.bytes || h.native_bytes != h.bytes - h.raw_bytes)
            return 0;
        const size_t next = payload + h.bytes;
        if (h.native_bytes && (h.code == NVN_OP_BIND_TEXTURE || h.code == NVN_OP_BIND_BUFFER)) {
            const int texture = h.code == NVN_OP_BIND_TEXTURE;
            const size_t expected = texture ? sizeof(NvnNativeBindTexture) : sizeof(NvnNativeBindBuffer);
            if (h.raw_bytes < (texture ? sizeof(NvnOpBindTexture) : sizeof(NvnOpBindBuffer))) return 0;
            NvnNativeHeader native;
            if (h.native_bytes != expected) return 0;
            memcpy(&native, buffer->data + payload + h.raw_bytes, sizeof native);
            if (native.native_version != NVN_NATIVE_VERSION || native.native_bytes != expected) return 0;
            h.bytes = h.raw_bytes;
            h.native_bytes = 0;
            memcpy(buffer->data + src, &h, sizeof h);
        }
        if (dst != src) memmove(buffer->data + dst, buffer->data + src, sizeof h + h.bytes);
        dst += sizeof h + h.bytes;
        src = next;
    }
    buffer->used = dst;
    buffer->has_bind_side = buffer->has_texture_binds = 0;
    buffer->tex_bind_count = buffer->tex_bind_overflow = 0;
    return 1;
}

/* Return the number of lists prepared, or the index of the first rejected list. The effect scanner
   needs the original epochs. The renderer needs object generations or typed payloads after the scan. */
static uint32_t asagiri_prepare_lists_sink(const NvnAsagiriBuffer* const* metas, NvnAsagiriBuffer* buffers,
                                           asagiri_command_list* lists, uint32_t count, AsagiriEffectFrameState* state,
                                           int typed_binds, NvnAsagiriSegSink* sink) {
    const int scan = asagiri_effects_enabled();
    if (scan) {
        for (uint32_t i = 0; i < count; i++)
            if (!asagiri_private_list(metas[i], &buffers[i], &lists[i])) return i;
        (void)asagiri_effects_prepare_submission(buffers, count, state);
    }
    const uint64_t gen_t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
    uint32_t i = 0;
    for (; i < count; i++) {
        asagiri_command_list* wire = &lists[i];
        const NvnAsagiriBuffer* meta = metas[i];
        NvnAsagiriBuffer shifted;
        if (scan) {
            /* Even a failed splice can grow a buffer. Only an insertion invalidates the cached offsets. */
            if (wire->length != buffers[i].used) {
                shifted = *meta;
                shifted.tex_bind_overflow = 1;
                meta = &shifted;
            }
            wire->data = buffers[i].data;
            wire->length = buffers[i].used;
        }
        if (!asagiri_texture_generations_ex(meta, &buffers[i], wire, sink)) break;
        if (typed_binds && meta->has_bind_side) {
            if (!asagiri_private_list(meta, &buffers[i], wire) || !asagiri_typed_binds(&buffers[i])) break;
            wire->length = buffers[i].used;
        }
    }
    if (gen_t0) __atomic_fetch_add(&g_asagiri_rb_ser_gen_ns, asagiri_mono_ns() - gen_t0, __ATOMIC_RELAXED);
    return i;
}

static inline uint32_t asagiri_prepare_lists(const NvnAsagiriBuffer* const* metas, NvnAsagiriBuffer* buffers,
                                             asagiri_command_list* lists, uint32_t count, AsagiriEffectFrameState* state,
                                             int typed_binds) {
    return asagiri_prepare_lists_sink(metas, buffers, lists, count, state, typed_binds, NULL);
}

B26_INLINE int asagiri_submit_frame(B26Job* b, const NvnAsagiriSubmitReq* req) {
    const uint64_t* handles = req->handles;
    const uint32_t count = req->count;
    asagiri* instance = asagiri_instance_load();
    if (!instance || !nvn_asagiri_active() || nvn_asagiri_fallen_back()) return 0;
    texel_drain(instance);
    const int present = req->present_texture != 0;
    if (present && (!req->is_frame_last || !req->present_generation || !req->present_width || !req->present_height ||
                    req->signal_semaphore)) {
        asagiri_deferred_present_flush(instance, 1, 1);
        return 0;
    }
    if (!count && !present) return 0;
    if (count && !handles) {
        WARN("asagiri: submit frame refused: no handles\n");
        if (present) asagiri_deferred_present_flush(instance, 1, 1);
        return 0;
    }
    const uint32_t list_offset = present ? 1u : 0u;
    if (count > UINT32_MAX - list_offset) {
        if (present) asagiri_deferred_present_flush(instance, 1, 1);
        return 0;
    }
    const uint32_t wire_count = count + list_offset;
    AsagiriSubmitScratch scratch;
    AsagiriInFlight* entry = calloc(1, sizeof *entry);
    if (!entry || !asagiri_scratch_take(wire_count, &scratch)) {
        WARN("asagiri: out of memory for %u frame handles\n", count);
        free(entry);
        if (present) asagiri_deferred_present_flush(instance, 1, 1);
        return 0;
    }
    NvnAsagiriBuffer* buffers = scratch.buffers;
    asagiri_command_list* cmd_lists = scratch.cmd_lists;
    VkFence fence = VK_NULL_HANDLE;
    const VkResult fence_result = asagiri_fence_acquire(&fence);
    if (fence_result != VK_SUCCESS || fence == VK_NULL_HANDLE) {
        WARN("asagiri: cannot acquire submission fence (result %d)\n", (int)fence_result);
        free(entry);
        asagiri_scratch_put(&scratch);
        if (present) asagiri_deferred_present_flush(instance, 1, 1);
        return 0;
    }
    NvnListStore* store = nvn_asagiri_lists_store();
    PMutex* lists_lock = nvn_asagiri_lists_lock();
    NvnObjTab* objs = nvn_asagiri_objtab();
    NvnAsagiriStats stats = {0};
    const NvnAsagiriSerializer serializer = {.store = store, .stats = &stats};
    const int allow_split = !asagiri_effects_enabled() && !SNX_ASAGIRI_TYPED_BINDS;
    NvnAsagiriWireSeg stack_segs[ASAGIRI_PIN_STACK_MAX];
    NvnAsagiriValidateItem stack_validate[ASAGIRI_PIN_STACK_MAX];
    NvnAsagiriSegSink sink = {.items = stack_segs,
                              .stack_items = stack_segs,
                              .count = 0,
                              .cap = ASAGIRI_PIN_STACK_MAX,
                              .pin_store = allow_split ? store : NULL,
                              .scratch_idx = 0,
                              .allow_split = allow_split,
                              .oom = 0,
                              .root_handle = 0,
                              .snap_tex_epoch = allow_split ? nvn_objtab_tex_epoch(objs) : 0u,
                              .validate_items = stack_validate,
                              .stack_validate_items = stack_validate,
                              .validate_count = 0,
                              .validate_cap = ASAGIRI_PIN_STACK_MAX};
    const NvnAsagiriBuffer* stack_metas[ASAGIRI_PIN_STACK_MAX];
    const NvnAsagiriBuffer** metas = NULL;
    if (!allow_split && count)
        metas = count <= ASAGIRI_PIN_STACK_MAX ? stack_metas : calloc(count, sizeof *metas);
    uint8_t stack_root_pinned[ASAGIRI_PIN_STACK_MAX];
    uint8_t* root_pinned = NULL;
    if (allow_split && count)
        root_pinned = count <= ASAGIRI_PIN_STACK_MAX ? stack_root_pinned : calloc(count, sizeof *root_pinned);
    if (allow_split && root_pinned == stack_root_pinned && count) memset(root_pinned, 0, count);
    uint32_t i = 0;
    const uint64_t ser_t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
    B26_START(b);
    if (count && (allow_split ? (root_pinned != NULL) : (metas != NULL))) {
        /* Per-root shared lists_lock: lets RenderWorker shared readers run concurrently and yields between roots. */
        for (; i < count; i++) {
            list_lock_shared(lists_lock, W_SERIAL);
            const NvnOpList* list = nvn_list_find(store, handles[i]);
            if (b && list) {
                ++b->c.roots;
                if (list->asagiri_flat_state == NVN_FLAT_READY) ++b->c.ready;
                else if (list->asagiri_flat_state == NVN_FLAT_CHUNKS) ++b->c.chunks;
                else ++b->c.raw;
            }
            int step_ok = 0;
            if (!list) {
            } else if (list->asagiri_flat_state == NVN_FLAT_BUDGET) {
                stats.budget_exhausted = 1;
            } else if (list->asagiri_flat_state == NVN_FLAT_READY && nvn_asagiri_seg_reserve(&sink, 1u) &&
                       nvn_list_ref(store, handles[i])) {
                (void)asagiri_submit_seg_push(&sink, &list->asagiri_flat, handles[i], i, 0, list->asagiri_flat.used);
                if (allow_split) {
                    if (!list->asagiri_flat.tex_gens_baked ||
                        nvn_asagiri_sink_note_baked(b, &sink, &list->asagiri_flat, handles[i], 1)) {
                        root_pinned[i] = 1;
                        step_ok = 1;
                    }
                } else if (nvn_asagiri_sink_pin_flat(&sink, &list->asagiri_flat)) {
                    metas[i] = &list->asagiri_flat;
                    cmd_lists[list_offset + i] = (asagiri_command_list){.size = sizeof(asagiri_command_list),
                                                                        .version = ASAGIRI_INTERFACE_VERSION,
                                                                        .data = list->asagiri_flat.data,
                                                                        .length = list->asagiri_flat.used};
                    step_ok = 1;
                }
            } else if (!sink.oom && allow_split) {
                if (b && list->asagiri_flat_state == NVN_FLAT_READY) {
                    ++b->c.ready_ref_fail;
                    ++b->c.ref_fail;
                }
                sink.scratch_idx = i;
                sink.root_handle = handles[i];
                step_ok = (b ? nvn_asagiri_serialize_list_segs_diag(&buffers[i], list, list->side, &serializer, &sink, b)
                             : nvn_asagiri_serialize_list_segs(&buffers[i], list, list->side, &serializer, &sink)) &&
                          !stats.budget_exhausted;
            } else if (!sink.oom &&
                       (sink.scratch_idx = i, sink.root_handle = handles[i],
                        nvn_asagiri_serialize_list_segs(&buffers[i], list, list->side, &serializer, &sink)) &&
                       !stats.budget_exhausted) {
                metas[i] = &buffers[i];
                cmd_lists[list_offset + i] = (asagiri_command_list){.size = sizeof(asagiri_command_list),
                                                                    .version = ASAGIRI_INTERFACE_VERSION,
                                                                    .data = buffers[i].data,
                                                                    .length = buffers[i].used};
                step_ok = 1;
            }
            pm_unlock_shared(lists_lock);
            if (!step_ok) break;
        }
    }
    B26_END(b, root_ns);
    if (b) {
        b->c.dead = stats.dead_calls;
        b->c.depth_stop = stats.depth_skips;
        b->c.budget = stats.budget_exhausted;
    }
    AsagiriEffectFrameState effect_state = {0};
    uint32_t final_wire_count = wire_count;
    int lists_oom = 0;
    if (i == count && count) {
        if (!allow_split) {
            i = asagiri_prepare_lists_sink(metas, buffers, cmd_lists + list_offset, count, &effect_state,
                                           SNX_ASAGIRI_TYPED_BINDS, &sink);
        } else {
            const uint64_t gen_t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
            uint32_t fail_root = count;
            if (sink.validate_count) {
                PMutex* objs_lock = nvn_asagiri_objs_lock();
                AsagiriTexGenSlot cache[64] = {0};
                pm_lock_shared(objs_lock);
                const uint64_t check_epoch = nvn_objtab_tex_epoch(objs);
                for (uint32_t v = 0; v < sink.validate_count; v++) {
                    const NvnAsagiriBuffer* flat = sink.validate_items[v].flat;
                    int ok = 1, flat_used_pin = 0;
                    for (uint32_t k = 0; k < flat->tex_check_count; k++) {
                        if (b) ++b->c.checks;
                        uint32_t gen = 0;
                        int used_pin = 0;
                        if (!asagiri_lookup_tex_gen(objs, cache, flat, &sink, flat->tex_checks[k].texture,
                                                    flat->tex_checks[k].epoch, &gen, &used_pin)) {
                            ok = 0;
                            break;
                        }
                        if (used_pin) flat_used_pin = 1;
                    }
                    if (!ok) {
                        fail_root = 0;
                        break;
                    }
                    /* A flat that resolved through a pin keeps its old stamp and is rewritten below. */
                    if (!flat_used_pin)
                        __atomic_store_n(&((NvnAsagiriBuffer*)flat)->tex_valid_obj_epoch, check_epoch,
                                         __ATOMIC_RELEASE);
                }
                pm_unlock_shared(objs_lock);
                if (fail_root == count) {
                    uint32_t rewrite_count = 0;
                    for (uint32_t v = 0; v < sink.validate_count; v++) {
                        const NvnAsagiriBuffer* flat = sink.validate_items[v].flat;
                        if (__atomic_load_n(&flat->tex_valid_obj_epoch, __ATOMIC_ACQUIRE) != check_epoch)
                            rewrite_count++;
                    }
                    if (rewrite_count) {
                        const uint32_t base = scratch.cap;
                        NvnAsagiriBuffer* grown = NULL;
                        if (base <= UINT32_MAX - rewrite_count &&
                            (size_t)(base + rewrite_count) <= SIZE_MAX / sizeof *grown)
                            grown = realloc(scratch.buffers, (size_t)(base + rewrite_count) * sizeof *grown);
                        if (!grown) {
                            WARN("asagiri: out of memory for %u pinned texture rewrites\n", rewrite_count);
                            fail_root = 0;
                        } else {
                            memset(grown + base, 0, (size_t)rewrite_count * sizeof *grown);
                            buffers = scratch.buffers = grown;
                            scratch.cap = base + rewrite_count;
                            uint32_t next = base;
                            for (uint32_t v = 0; v < sink.validate_count; v++) {
                                const NvnAsagiriBuffer* flat = sink.validate_items[v].flat;
                                if (__atomic_load_n(&flat->tex_valid_obj_epoch, __ATOMIC_ACQUIRE) == check_epoch)
                                    continue;
                                NvnAsagiriBuffer* copy = &buffers[next];
                                asagiri_command_list tmp = {.data = flat->data, .length = flat->used};
                                if (!asagiri_texture_generations_ex(flat, copy, &tmp, &sink)) {
                                    WARN("asagiri: pinned texture rewrite failed for a validated flat\n");
                                    fail_root = 0;
                                    break;
                                }
                                int referenced = 0;
                                for (uint32_t s = 0; s < sink.count; s++) {
                                    NvnAsagiriWireSeg* seg = &sink.items[s];
                                    if (seg->pinned != flat) continue;
                                    seg->pinned = NULL;
                                    seg->scratch_idx = next;
                                    referenced = 1;
                                }
                                if (!referenced) {
                                    WARN("asagiri: pinned texture flat has no pinned segment\n");
                                    fail_root = 0;
                                    break;
                                }
                                next++;
                            }
                        }
                    }
                }
            }
            for (uint32_t r = 0; fail_root == count && r < count; r++) {
                if (root_pinned[r] || !buffers[r].has_texture_binds) continue;
                asagiri_command_list tmp = {.data = buffers[r].data, .length = buffers[r].used};
                if (!asagiri_texture_generations_ex(&buffers[r], &buffers[r], &tmp, &sink)) {
                    fail_root = r;
                    break;
                }
            }
            for (uint32_t s = 0; fail_root == count && s < sink.count; s++) {
                NvnAsagiriWireSeg* seg = &sink.items[s];
                if (!seg->pinned || seg->scratch_idx == UINT32_MAX || !seg->pinned->has_texture_binds ||
                    seg->pinned->tex_gens_baked)
                    continue;
                const uint32_t r = seg->scratch_idx;
                asagiri_command_list tmp = {.data = seg->pinned->data, .length = seg->pinned->used};
                if (!asagiri_texture_generations_ex(seg->pinned, &buffers[r], &tmp, &sink)) {
                    fail_root = r;
                    break;
                }
                seg->pinned = NULL;
                seg->offset = 0;
                seg->length = buffers[r].used;
            }
            if (gen_t0) __atomic_fetch_add(&g_asagiri_rb_ser_gen_ns, asagiri_mono_ns() - gen_t0, __ATOMIC_RELAXED);
            B26_END(b, validate_ns);
            if (fail_root != count) {
                i = fail_root;
            } else if (sink.count > UINT32_MAX - list_offset ||
                       !asagiri_scratch_reserve_lists(&scratch, list_offset + sink.count)) {
                lists_oom = 1;
            } else {
                cmd_lists = scratch.cmd_lists;
                final_wire_count = list_offset + sink.count;
                for (uint32_t s = 0; s < sink.count; s++) {
                    const NvnAsagiriWireSeg* seg = &sink.items[s];
                    const void* data = seg->pinned ? (seg->length ? seg->pinned->data + seg->offset : NULL)
                                                   : (seg->length ? buffers[seg->scratch_idx].data + seg->offset : NULL);
                    const size_t len = seg->length;
                    if (b) {
                        if (seg->pinned) {
                            ++b->c.pinned;
                            b->c.pin_bytes += len;
                            if (len < 256) { ++b->c.pin_small; b->c.pin_small_bytes += len; }
                            else if (len < 4096) { ++b->c.pin_mid; b->c.pin_mid_bytes += len; }
                            else { ++b->c.pin_big; b->c.pin_big_bytes += len; }
                        }
                        else { ++b->c.scratch; b->c.scratch_bytes += len; }
                        b->c.wire_bytes += len;
                    }
                    cmd_lists[list_offset + s] = (asagiri_command_list){.size = sizeof(asagiri_command_list),
                                                                        .version = ASAGIRI_INTERFACE_VERSION,
                                                                        .data = data,
                                                                        .length = len};
                }
            }
        }
    }
    if (metas && metas != stack_metas) free(metas);
    if (root_pinned && root_pinned != stack_root_pinned) free(root_pinned);
    B26_END(b, wire_ns);
    if (b) {
        if (!allow_split || b->c.roots != count || final_wire_count - list_offset != sink.count) b->bad = 1;
        b->c.wire_n = sink.count;
    }
    if (ser_t0) __atomic_fetch_add(&g_asagiri_rb_ser_ns, asagiri_mono_ns() - ser_t0, __ATOMIC_RELAXED);
    if (lists_oom) {
        WARN("asagiri: out of memory for %u command list segments\n", sink.count);
        asagiri_unpin_all(store, lists_lock, &sink);
        asagiri_scratch_put(&scratch);
        asagiri_fence_release(fence, 1);
        free(entry);
        if (present) asagiri_deferred_present_flush(instance, 1, 1);
        return 0;
    }
    if (i != count) {
        WARN("asagiri: serialize failed for frame handle %llx%s\n", (unsigned long long)handles[i],
             stats.budget_exhausted ? ": op budget exhausted" : "");
        asagiri_unpin_all(store, lists_lock, &sink);
        asagiri_scratch_put(&scratch);
        asagiri_fence_release(fence, 1);
        free(entry);
        asagiri_drain_pending_writes(instance);
        __atomic_store_n(&g_asagiri_fallen_back, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_nvn_asagiri_live, 0, __ATOMIC_RELEASE);
        return 0;
    }
#if ASAGIRI_INTERFACE_VERSION >= 6u
    if (final_wire_count > list_offset && asagiri_effects_grade_wanted()) {
        AsagiriEffectGradeScan grade_scan;
        memset(&grade_scan, 0, sizeof grade_scan);
        for (uint32_t s = list_offset; s < final_wire_count && !grade_scan.stopped; s++)
            asagiri_effects_scan_grade_slice(&grade_scan, (const uint8_t*)cmd_lists[s].data, cmd_lists[s].length,
                                             &effect_state);
    }
#endif
    uint8_t present_bind_buf[ASAGIRI_PRESENT_BIND_BYTES];
    VkSemaphore ready_sem = VK_NULL_HANDLE;
    if (present) {
        asagiri_encode_present_bind(present_bind_buf, req->present_texture, req->present_generation);
        cmd_lists[0] = (asagiri_command_list){.size = sizeof(asagiri_command_list),
                                              .version = ASAGIRI_INTERFACE_VERSION,
                                              .data = present_bind_buf,
                                              .length = sizeof present_bind_buf};
        const VkResult created = asagiri_sem_acquire(&ready_sem);
        if (created != VK_SUCCESS || !ready_sem) {
            WARN("asagiri: cannot create display semaphore (result %d)\n", (int)created);
            asagiri_unpin_all(store, lists_lock, &sink);
            asagiri_scratch_put(&scratch);
            asagiri_fence_release(fence, 1);
            free(entry);
            asagiri_deferred_present_flush(instance, 1, 1);
            return 0;
        }
    }
    vk_rec_sync();
    u32 submit_wseen = 0;
    int prepare_ran_epoch = 0;
    int ww_buf_failed = 0;
    B26_START(b);
    const int lazy_ww_ok = asagiri_lazy_watch_prepare(b, instance, &submit_wseen, &prepare_ran_epoch, &ww_buf_failed);
    B26_END(b, sync_tail_ns);
    if (b) {
        b->c.sync_fail = !lazy_ww_ok;
        b->c.empty_sync = lazy_ww_ok && !b->c.live;
    }
    if (ww_buf_failed) {
        WARN("asagiri: write-watch buffer sweep failed, falling back to legacy Vulkan\n");
        asagiri_unpin_all(store, lists_lock, &sink);
        asagiri_scratch_put(&scratch);
        asagiri_fence_release(fence, 1);
        free(entry);
        asagiri_sem_release(ready_sem, 1);
        if (present) asagiri_deferred_present_flush(instance, 1, 1);
        asagiri_drain_pending_writes(instance);
        const asagiri_range all = {.size = (uint32_t)sizeof all,
                                   .version = ASAGIRI_INTERFACE_VERSION,
                                   .address = ASAGIRI_RANGE_ALL_ADDRESS,
                                   .length = ASAGIRI_RANGE_ALL_LENGTH};
        (void)asagiri_range_need_write(instance, &all);
        __atomic_store_n(&g_asagiri_fallen_back, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_nvn_asagiri_live, 0, __ATOMIC_RELEASE);
        return 0;
    }
    asagiri_tex_watch_prepare(instance, present);
    const uint64_t frame_number = g_asagiri_frame_number + 1;
    const asagiri_vulkan_handle wait = req->wait_semaphore;
    const asagiri_vulkan_handle signal = present ? (uint64_t)(uintptr_t)ready_sem : req->signal_semaphore;
    entry->has_syncpoint = !!req->has_syncpoint;
    entry->is_present_frame = !!present;
    entry->frame_number = frame_number;
    entry->syncpoint_id = req->syncpoint_id;
    entry->wait_sem = asagiri_sem(wait, req->wait_value, req->wait_stage_mask);
    entry->signal_sem = asagiri_sem(signal, present ? 0 : req->signal_value, present ? 0 : req->signal_stage_mask);
    entry->fence = fence;
    const uint64_t sync_token = asagiri_in_flight_add(entry);
    if (b) b->serial = sync_token;
#if ASAGIRI_INTERFACE_VERSION >= 5u
    const int stored = effect_state.valid && asagiri_effects_store_frame(sync_token, frame_number, &effect_state);
    uint8_t* mute_bytes = NULL;
    uint32_t mute_size = 0;
    asagiri_host_buffer_bind mute_bind = {0};
    /* The mute needs a stored state and an enabled direct path; vk_vfog_direct_disabled takes no lock. A mute build
       failure clears the stored vfog_on through asagiri_effects_clear_vfog_on, which takes only
       g_asagiri_effect_lock. Lock order: never hold g_asagiri_effect_lock while taking vk_lock, and never the reverse.
       The engine owns mute_bytes and frees it after asagiri_submission_submit returns; the lib copies it during the
       call. */
    const int mute_wanted = stored && !vk_vfog_direct_disabled();
    if (mute_wanted && asagiri_effects_build_vfog_mute(&effect_state, &mute_bytes, &mute_size) && mute_bytes &&
        mute_size >= VFOG_BANK3_MUTE_MIN) {
        mute_bind = (asagiri_host_buffer_bind){.stage = ASAGIRI_EFFECT_BIND_STAGE_FRAGMENT,
                                               .slot = 0u,
                                               .size = mute_size,
                                               .data = mute_bytes};
    } else {
        free(mute_bytes);
        mute_bytes = NULL;
        mute_size = 0;
        if (mute_wanted) asagiri_effects_clear_vfog_on(sync_token);
    }
    const int have_mute = mute_bind.data != NULL;
#if ASAGIRI_INTERFACE_VERSION >= 6u
    uint8_t* grade_bytes = NULL;
    uint32_t grade_size = 0;
    asagiri_host_buffer_bind grade_bind = {0};
    /* The grade copy is owned by the engine and freed after asagiri_submission_submit returns; the lib copies it
       during the call. A refusal sends the frame with the game's bank 3 unchanged. */
    if (asagiri_effects_build_grade_copy(&effect_state, &grade_bytes, &grade_size) && grade_bytes && grade_size) {
        grade_bind = (asagiri_host_buffer_bind){.stage = ASAGIRI_EFFECT_BIND_STAGE_FRAGMENT,
                                                .slot = 0u,
                                                .size = grade_size,
                                                .data = grade_bytes,
                                                .program_address = effect_state.grade_program};
    } else {
        free(grade_bytes);
        grade_bytes = NULL;
        grade_size = 0;
    }
    asagiri_host_buffer_bind host_binds[2];
    uint32_t host_bind_count = 0;
    if (have_mute) host_binds[host_bind_count++] = mute_bind;
    if (grade_bind.data != NULL) host_binds[host_bind_count++] = grade_bind;
#endif
#else
    /* V4 cannot override the game's fog buffer. Leave fog to the game on that interface. */
    effect_state.vfog_on = 0;
    if (effect_state.valid) asagiri_effects_store_frame(sync_token, frame_number, &effect_state);
#endif
    const asagiri_submission submission = {
        .size = sizeof(asagiri_submission),
        .version = ASAGIRI_INTERFACE_VERSION,
        .command_lists = final_wire_count ? cmd_lists : NULL,
        .command_list_count = final_wire_count,
        .sync_token = sync_token,
        .wait_semaphores = wait ? &wait : NULL,
        .wait_semaphore_count = !!wait,
        .signal_semaphores = signal ? &signal : NULL,
        .signal_semaphore_count = !!signal,
        .targets = present ? &g_asagiri_present_target : NULL,
        .target_count = present,
        .frame_number = frame_number,
        .completion_fence = (asagiri_vulkan_handle)(uintptr_t)fence,
        .is_frame_last = req->is_frame_last ? 1u : 0u,
#if ASAGIRI_INTERFACE_VERSION >= 6u
        .host_buffer_count = host_bind_count,
        .host_buffers = host_bind_count ? host_binds : NULL,
#elif ASAGIRI_INTERFACE_VERSION >= 5u
        .host_buffer_count = have_mute ? 1u : 0u,
        .host_buffers = have_mute ? &mute_bind : NULL,
#endif
    };
    const char* reason = NULL;
    pm_lock(&g_asagiri_in_flight_lock);
    int sync_done_seen = 0;
    g_asagiri_current_sync_done = &sync_done_seen;
    g_asagiri_current_submission = entry;
    /* 1C boundary contract: asagiri_submission_submit calls callbacks.object_find synchronously. The engine owns the
       pinned texture records and keeps one extra ref on each until asagiri_unpin_all releases them after the call
       returns. No engine lock is held across asagiri_submission_submit: this flight lock is released below, and
       inside object_find the objs_lock shared path is released before the flight lock is taken. */
    g_asagiri_current_tex_pins = sink.tex_pins;
    g_asagiri_current_tex_pin_count = sink.tex_pin_count;
    pm_unlock(&g_asagiri_in_flight_lock);
    own_watch_begin();
    const uint64_t sub_t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
    const uint64_t submit_start = w_start(w_gpu);
    const asagiri_result result = asagiri_submission_submit(instance, &submission, &reason);
    w_end(w_gpu, W_SUBMIT, submit_start, 0);
#if ASAGIRI_INTERFACE_VERSION >= 6u
    free(grade_bytes);
#endif
#if ASAGIRI_INTERFACE_VERSION >= 5u
    free(mute_bytes);
#endif
    if (sub_t0) __atomic_fetch_add(&g_asagiri_rb_sub_ns, asagiri_mono_ns() - sub_t0, __ATOMIC_RELAXED);
    /* A raw guest load can bypass the CPU hooks. Land remaining writes before the completion callback
       can increment the guest syncpoint, unless lazy-watch is enabled with active write tracking. */
    if (result == ASAGIRI_RESULT_OK) {
        if (lazy_ww_ok) {
            const uint64_t pub_t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
            B26_START(b);
            if (!b && g_pending_radix) (void)own_watch_pending_try_radix(g_pending_radix);
            const size_t pend_n = b ? own_watch_pending_prepare_merged_diag(&g_asagiri_new_spans, &g_asagiri_new_spans_cap, b)
                                    : own_watch_pending_prepare_merged(&g_asagiri_new_spans, &g_asagiri_new_spans_cap);
            B26_END(b, merge_ns);
            if (b) b->c.merged = pend_n;
            uint64_t pub_ww_ns = 0;
            int swept = 1;
            u32 clean_wseen = submit_wseen;
            if (pend_n) {
                /* Absorb pre-existing and T0..T2 OS write-watch dirty bits on pending spans BEFORE
                   publishing so own_watch_publish() stamps clean_wseen in a single ranges lock. */
                swept = 0;
                if (asagiri_sweep_buf_reserve(pend_n)) {
                    AsagiriHostPageSlot pg_cache[256] = {0};
                    size_t sweep_n = 0;
                    for (size_t k = 0; k < pend_n; k++) {
                        const u64 gva = g_asagiri_new_spans[k].gva;
                        const u64 sz = g_asagiri_new_spans[k].size;
                        int dup = 0;
                        u8* host = asagiri_cached_gmem_host(pg_cache, gva, sz, &dup);
                        if (b) {
                            b->c.pub_dup += dup;
                            b->c.pub_miss += !dup && !host;
                        }
                        if (dup || !host) continue;
                        if (sz && sz <= 4096u && (gva >> 12) == ((gva + sz - 1u) >> 12)) {
                            g_asagiri_sweep_hosts[sweep_n] = host - (gva & 4095u);
                            g_asagiri_sweep_lens[sweep_n] = 4096u;
                        } else {
                            g_asagiri_sweep_hosts[sweep_n] = host;
                            g_asagiri_sweep_lens[sweep_n] = sz;
                        }
                        sweep_n++;
                    }
                    const uint64_t ww_t0 = g_asagiri_profile_on ? asagiri_mono_ns() : 0;
                    if (b) b->c.pub_hosts = sweep_n;
                    B26_END(b, pub_host_ns);
                    vk_lock();
                    B26_END(b, pub_wait_ns);
                    swept = sweep_n ? vk_ww_sweep_hosts_sub(g_asagiri_sweep_hosts, g_asagiri_sweep_lens, sweep_n) : 1;
                    if (swept) clean_wseen = vk_ww_now();
                    vk_unlock();
                    B26_END(b, pub_sweep_ns);
                    if (ww_t0) pub_ww_ns = asagiri_mono_ns() - ww_t0;
                }
            }
            B26_END(b, pub_tail_ns);
            const size_t new_n = b ? own_watch_publish_diag(clean_wseen, NULL, NULL, b)
                                   : own_watch_publish(clean_wseen, NULL, NULL);
            if (b) {
                b->c.empty_pub = !pend_n;
                b->c.published = new_n;
                b->c.acquire_all = pend_n && !swept;
            }
            B26_END(b, pub_tail_ns);
            if (pend_n && !swept) {
                own_watch_acquire(0, UINT64_MAX);
                B26_END(b, acquire_ns);
            }
            if (g_asagiri_profile_on) {
                const uint64_t pub_tot = asagiri_mono_ns() - pub_t0;
                __atomic_fetch_add(&g_asagiri_rb_lazy_new_n, (uint64_t)new_n, __ATOMIC_RELAXED);
                __atomic_fetch_add(&g_asagiri_rb_lazy_pub_ns, pub_tot, __ATOMIC_RELAXED);
                __atomic_fetch_add(&g_asagiri_rb_lazy_pub_ww_ns, pub_ww_ns, __ATOMIC_RELAXED);
                __atomic_fetch_add(&g_asagiri_rb_lazy_pub_ow_ns, pub_tot > pub_ww_ns ? pub_tot - pub_ww_ns : 0,
                                   __ATOMIC_RELAXED);
            }
        } else {
            B26_START(b);
            own_watch_flush_bulk(asagiri_land_all, instance);
            B26_END(b, fallback_ns);
            if (b) ++b->c.fallback;
        }
    } else {
        own_watch_cancel();
    }
    (void)prepare_ran_epoch;
    pm_lock(&g_asagiri_in_flight_lock);
    /* Remove failures in this same critical section so a late callback cannot
       signal a syncpoint that now belongs to legacy replay. */
    AsagiriInFlightDone failed = {0};
    AsagiriShaderEntry* ready = NULL;
    if (result != ASAGIRI_RESULT_OK) {
        failed = asagiri_in_flight_take(sync_token);
        ready = asagiri_retired_shaders_take_ready_locked();
    }
    g_asagiri_current_submission = NULL;
    g_asagiri_current_sync_done = NULL;
    g_asagiri_current_tex_pins = NULL;
    g_asagiri_current_tex_pin_count = 0;
    pm_unlock(&g_asagiri_in_flight_lock);
    B26_START(b);
    asagiri_unpin_all(store, lists_lock, &sink);
    asagiri_scratch_put(&scratch);
    B26_END(b, unpin_ns);
    if (result == ASAGIRI_RESULT_OK) {
        if (sync_done_seen && req->has_syncpoint) syncpt_incr(req->syncpoint_id);
        if (present) {
            if (g_nvn_asagiri_async_present >= 2 && g_asagiri_frame_number >= ASAGIRI_DEFER_WARMUP_FRAMES) {
                /* Flush Frame N-1 after Frame N submits so Frame N-1's worker overlaps Frame N's prepare. */
                asagiri_deferred_present_flush(instance, 1, 0);
                g_asagiri_deferred_present.active = 1;
                g_asagiri_deferred_present.frame_number = frame_number;
                g_asagiri_deferred_present.name = ASAGIRI_TARGET_PRESENT;
                g_asagiri_deferred_present.ready = ready_sem;
                g_asagiri_deferred_present.present_width = req->present_width;
                g_asagiri_deferred_present.present_height = req->present_height;
                memcpy(g_asagiri_deferred_present.crop, req->present_crop, sizeof g_asagiri_deferred_present.crop);
                if (req->presented) *req->presented = 1;
            } else {
                if (g_asagiri_deferred_present.active) asagiri_deferred_present_flush(instance, 1, 1);
                const int shown = asagiri_present(instance, frame_number, ASAGIRI_TARGET_PRESENT, ready_sem,
                                                  req->present_width, req->present_height, req->present_crop, 1);
                if (req->presented) *req->presented = shown;
            }
        }
        if (req->is_frame_last) {
            g_asagiri_frame_number++;
            asagiri_rb_profile_frame_tick();
        }
        return 1;
    }
    if (present) asagiri_deferred_present_flush(instance, 1, 1);
    if (result == ASAGIRI_RESULT_UNSUPPORTED) {
        WARN("asagiri: submission unsupported: %s\n", reason ? reason : "(no reason)");
        asagiri_drain_pending_writes(instance);
        __atomic_store_n(&g_asagiri_fallen_back, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_nvn_asagiri_live, 0, __ATOMIC_RELEASE);
    } else {
        WARN("asagiri: submission failed (result %d): %s\n", (int)result, reason ? reason : "(no reason)");
    }
    asagiri_shaders_free(ready);
    /* A missing fence means submission_done already took the record; ready_sem may be signaled. */
    if (failed.fence && !failed.submitted_to_queue) {
        asagiri_effects_retire_submission(sync_token);
        asagiri_fence_release(failed.fence, 1);
        asagiri_sem_release(ready_sem, 1);
    } else if (failed.fence && g_vk.dev) {
        const VkResult wait_result = vkWaitForFences(g_vk.dev, 1, &failed.fence, VK_TRUE, UINT64_MAX);
        if (wait_result == VK_SUCCESS || wait_result == VK_ERROR_DEVICE_LOST) {
            asagiri_effects_retire_submission(sync_token);
            pm_lock(&g_asagiri_in_flight_lock);
            int deferred_fence = 0;
            if (g_asagiri_drain_active) {
                AsagiriDeferredFence* node = malloc(sizeof *node);
                if (node) {
                    *node = (AsagiriDeferredFence){failed.fence, 0, g_asagiri_deferred_fences};
                    g_asagiri_deferred_fences = node;
                    deferred_fence = 1;
                }
            }
            pm_unlock(&g_asagiri_in_flight_lock);
            if (!deferred_fence) vkDestroyFence(g_vk.dev, failed.fence, NULL);
            asagiri_sem_release(ready_sem, 0);
        } else {
            WARN("asagiri: cannot confirm completion of failed submit, retaining fence and effect slot (result %d)\n",
                 (int)wait_result);
        }
    } else {
        asagiri_effects_retire_submission(sync_token);
        asagiri_sem_release(ready_sem, 0);
    }
    return 0;
}

static int bridge_sampled_submit(const NvnAsagiriSubmitReq* req, B26Window* w, uint64_t frame) {
    B26Job job = {.now = asagiri_mono_ns};
    const int ok = asagiri_submit_frame(&job, req);
    b26_fold(w, &job, frame, ok);
    return ok;
}

static int bridge_plain_submit(const NvnAsagiriSubmitReq* req) {
    return asagiri_submit_frame(NULL, req);
}

static int bridge_measured_submit(const NvnAsagiriSubmitReq* req) {
    int submitted;
    const int kind = !!req->is_frame_last;
    const uint64_t frame = g_asagiri_frame_number + 1;
    B26Window* w = &bridge_diag.windows[kind];
    if (b26_sample(bridge_diag.ordinal[kind]++)) {
        submitted = bridge_sampled_submit(req, w, frame);
    } else {
        submitted = asagiri_submit_frame(NULL, req);
        b26_fold(w, NULL, frame, submitted);
    }
    if (w->jobs >= 65536 || bridge_diag.windows[1].jobs >= 600 || !submitted) bridge_flush();
    return submitted;
}

int nvn_asagiri_submit_frame_ex(const NvnAsagiriSubmitReq* req) {
    if (req && req->presented) *req->presented = 0;
    if (!req || !asagiri_call_enter()) return 0;
    const int submitted = bridge_diag.on ? bridge_measured_submit(req) : bridge_plain_submit(req);
    if (!submitted) {
        /* Land earlier lazy writes before the final invalidation, even for one frame of legacy replay. */
        own_watch_flush();
        asagiri_flush_skipped_gmem();
    }
    asagiri_call_leave();
    return submitted;
}

/* Collect CPU aliases before calling Asagiri so we never hold the alias lock or g_wchg_lock during readback.
   Reads can run under vk_lock. Writes deferred under it are flushed in vk_let_go. */
#define ASAGIRI_ALIAS_STACK_MAX 16u /* GPU alias spans held on the stack before a heap list */

typedef struct {
    uint64_t gva, length;
} AsagiriAliasSpan;

typedef struct {
    AsagiriAliasSpan stack[ASAGIRI_ALIAS_STACK_MAX];
    AsagiriAliasSpan* spans;
    size_t count;
    size_t capacity;
    int failed;
} AsagiriAliasCollector;

/* The gmmu_aliases callback: runs under the alias lock and only appends to the list. */
static void asagiri_alias_collect(void* ctx, uint64_t gva, uint64_t n) {
    AsagiriAliasCollector* collector = ctx;
    if (!collector || collector->failed || !n) return;
    if (collector->count == collector->capacity) {
        if (collector->capacity > SIZE_MAX / 2u / sizeof *collector->spans) {
            collector->failed = 1;
            return;
        }
        const size_t capacity = collector->capacity * 2u;
        AsagiriAliasSpan* grown;
        if (collector->spans == collector->stack) {
            grown = malloc(capacity * sizeof *grown);
            if (grown) memcpy(grown, collector->stack, collector->count * sizeof *grown);
        } else {
            grown = realloc(collector->spans, capacity * sizeof *grown);
        }
        if (!grown) {
            collector->failed = 1;
            return;
        }
        collector->spans = grown;
        collector->capacity = capacity;
    }
    collector->spans[collector->count].gva = gva;
    collector->spans[collector->count].length = n;
    collector->count++;
}

#define ASAGIRI_DEFERRED_MAX 32u
typedef enum {
    ASAGIRI_DEFERRED_WRITE = 0,
    ASAGIRI_DEFERRED_WRITE_ALL = 1
} AsagiriDeferredKind;
typedef struct {
    uint64_t gva;
    uint64_t len;
    AsagiriDeferredKind kind;
} AsagiriDeferredCall;
typedef struct {
    AsagiriDeferredCall calls[ASAGIRI_DEFERRED_MAX];
    uint32_t count;
    int write_all; /* an overflowed write call collapsed to the all-range report */
} AsagiriDeferredQueue;
static _Thread_local AsagiriDeferredQueue t_asagiri_deferred;

/* Takes a range admission on the shutdown gate: NULL when the bridge is inactive, fallen back or shutting down. */
static asagiri* asagiri_range_admit(void) {
    if (!nvn_asagiri_active() || nvn_asagiri_fallen_back()) return NULL;
    if (__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST)) return NULL;
    __atomic_add_fetch(&g_asagiri_active_calls, 1, __ATOMIC_SEQ_CST);
    /* The second load closes the race with shutdown's store: seq_cst orders the flag and the counter. */
    if (__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST) || nvn_asagiri_fallen_back()) {
        __atomic_sub_fetch(&g_asagiri_active_calls, 1, __ATOMIC_SEQ_CST);
        return NULL;
    }
    asagiri* instance = asagiri_instance_load();
    if (!instance || !nvn_asagiri_active()) {
        __atomic_sub_fetch(&g_asagiri_active_calls, 1, __ATOMIC_SEQ_CST);
        return NULL;
    }
    return instance;
}

static void asagiri_range_leave(void) {
    __atomic_sub_fetch(&g_asagiri_active_calls, 1, __ATOMIC_SEQ_CST);
}

/* Sends one range to Asagiri on an admitted instance. A refusal logs once for UNSUPPORTED and warns for every
   other error result; neither latches the fallback. */
static void asagiri_range_send_admitted_tagged(asagiri* instance, uint64_t address, uint64_t length, int is_write,
                                               NvnAsagiriReadCaller caller) {
    const asagiri_range range = {.size = (uint32_t)sizeof range,
                                 .version = ASAGIRI_INTERFACE_VERSION,
                                 .address = address,
                                 .length = length};
    if (!is_write) {
        const int is_all = address == ASAGIRI_RANGE_ALL_ADDRESS && length == ASAGIRI_RANGE_ALL_LENGTH;
        asagiri_rb_profile_note(caller, is_all, 0);
    }
    const asagiri_result result =
        is_write ? asagiri_range_need_write(instance, &range) : asagiri_range_need_read(instance, &range);
    if (result == ASAGIRI_RESULT_OK) return;
    if (result == ASAGIRI_RESULT_UNSUPPORTED) {
        if (is_write)
            LOG_LIMIT(1, "asagiri: range_need_write is unsupported, the legacy path stays\n");
        else
            LOG_LIMIT(1, "asagiri: range_need_read is unsupported, the legacy path stays\n");
        return;
    }
    WARN("asagiri: range_need_%s failed address=%llx length=%llx (result %d)\n", is_write ? "write" : "read",
         (unsigned long long)address, (unsigned long long)length, (int)result);
}

static void asagiri_range_send_admitted(asagiri* instance, uint64_t address, uint64_t length, int is_write) {
    asagiri_range_send_admitted_tagged(instance, address, length, is_write, NVN_ASAGIRI_RB_OTHER);
}

static void asagiri_range_send(uint64_t address, uint64_t length, int is_write) {
    asagiri* instance = asagiri_range_admit();
    if (!instance) return;
    if (!is_write) texel_drain(instance);
    asagiri_range_send_admitted(instance, address, length, is_write);
    asagiri_range_leave();
}

void nvn_asagiri_range_need_read_tagged(uint64_t address, uint64_t length, NvnAsagiriReadCaller caller) {
    if (!address || !length) return;
    asagiri* instance = asagiri_range_admit();
    if (!instance) return;
    texel_drain(instance);
    AsagiriRangeBulkCtx bulk_ctx = {.instance = instance, .caller = caller};
    uint64_t offset = 0;
    while (offset < length) {
        uint64_t cpu = 0;
        const uint64_t run = gmmu_run(address + offset, length - offset, &cpu);
        if (!run) {
            LOG_LIMIT(1, "asagiri: range_need_read skipped unmapped address=%llx length=%llx\n",
                      (unsigned long long)(address + offset), (unsigned long long)(length - offset));
            const uint64_t skip = GMMU_PAGE_SIZE - ((address + offset) & GMMU_PAGE_MASK);
            const uint64_t remaining = length - offset;
            offset += skip < remaining ? skip : remaining;
            continue;
        }
        const int landed =
            own_watch_acquire_bulk(cpu, run, asagiri_land_range_bulk, &bulk_ctx, address + offset, run);
        if (!landed) asagiri_range_send_admitted_tagged(instance, address + offset, run, 0, caller);
        offset += run;
    }
    asagiri_range_leave();
}

void nvn_asagiri_range_need_read(uint64_t address, uint64_t length) {
    nvn_asagiri_range_need_read_tagged(address, length, NVN_ASAGIRI_RB_OTHER);
}

void nvn_asagiri_range_need_write(uint64_t address, uint64_t length) {
    if (!address || !length) return;
    asagiri_range_send(address, length, 1);
}

void nvn_asagiri_range_need_read_all(void) {
    own_watch_acquire(0, UINT64_MAX);
    asagiri_range_send(ASAGIRI_RANGE_ALL_ADDRESS, ASAGIRI_RANGE_ALL_LENGTH, 0);
}

void nvn_asagiri_range_need_write_all(void) {
    asagiri_range_send(ASAGIRI_RANGE_ALL_ADDRESS, ASAGIRI_RANGE_ALL_LENGTH, 1);
}

static void asagiri_range_send_cpu(uint64_t cpu_address, uint64_t length, int is_write) {
    if (!cpu_address || !length) return;
    asagiri* instance = asagiri_range_admit();
    if (!instance) return;
    if (!is_write) texel_drain(instance);
    own_watch_acquire(cpu_address, length);
    AsagiriAliasCollector collector = {0};
    collector.spans = collector.stack;
    collector.capacity = ASAGIRI_ALIAS_STACK_MAX;
    gmmu_aliases(cpu_address, length, asagiri_alias_collect, &collector);
    if (collector.failed) {
        WARN("asagiri: out of memory to collect the GPU aliases of cpu=%llx length=%llx\n",
             (unsigned long long)cpu_address, (unsigned long long)length);
    } else {
        for (size_t i = 0; i < collector.count; i++) {
            if (!collector.spans[i].gva || !collector.spans[i].length) continue;
            asagiri_range_send_admitted(instance, collector.spans[i].gva, collector.spans[i].length, is_write);
        }
    }
    if (collector.spans != collector.stack) free(collector.spans);
    asagiri_range_leave();
}

void nvn_asagiri_range_need_read_cpu(uint64_t cpu_address, uint64_t length) {
    asagiri_range_send_cpu(cpu_address, length, 0);
}

void nvn_asagiri_range_need_write_cpu(uint64_t cpu_address, uint64_t length) {
    asagiri_range_send_cpu(cpu_address, length, 1);
}

static int asagiri_range_defer_open(void) {
    return nvn_asagiri_active() && !nvn_asagiri_fallen_back() &&
           !__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST);
}

static void asagiri_range_defer_enqueue(AsagiriDeferredKind kind, uint64_t gva, uint64_t len) {
    if (!asagiri_range_defer_open()) return;
    if (t_asagiri_deferred.count < ASAGIRI_DEFERRED_MAX) {
        AsagiriDeferredCall* call = &t_asagiri_deferred.calls[t_asagiri_deferred.count++];
        call->kind = kind;
        call->gva = gva;
        call->len = len;
        return;
    }
    t_asagiri_deferred.write_all = 1;
}

static void asagiri_range_defer_cpu(uint64_t cpu_address, uint64_t length) {
    if (!cpu_address || !length || !asagiri_range_defer_open()) return;
    AsagiriAliasCollector collector = {0};
    collector.spans = collector.stack;
    collector.capacity = ASAGIRI_ALIAS_STACK_MAX;
    gmmu_aliases(cpu_address, length, asagiri_alias_collect, &collector);
    if (collector.failed) {
        t_asagiri_deferred.write_all = 1;
    } else {
        for (size_t i = 0; i < collector.count; i++) {
            if (!collector.spans[i].gva || !collector.spans[i].length) continue;
            asagiri_range_defer_enqueue(ASAGIRI_DEFERRED_WRITE, collector.spans[i].gva, collector.spans[i].length);
        }
    }
    if (collector.spans != collector.stack) free(collector.spans);
}

void nvn_asagiri_range_defer_write(uint64_t address, uint64_t length) {
    if (!address || !length) return;
    asagiri_range_defer_enqueue(ASAGIRI_DEFERRED_WRITE, address, length);
}

void nvn_asagiri_range_defer_write_cpu(uint64_t cpu_address, uint64_t length) {
    asagiri_range_defer_cpu(cpu_address, length);
}

void nvn_asagiri_range_defer_write_all(void) {
    asagiri_range_defer_enqueue(ASAGIRI_DEFERRED_WRITE_ALL, ASAGIRI_RANGE_ALL_ADDRESS, ASAGIRI_RANGE_ALL_LENGTH);
}

void nvn_asagiri_range_flush_deferred(void) {
    const AsagiriDeferredQueue pending = t_asagiri_deferred;
    t_asagiri_deferred = (AsagiriDeferredQueue){0};
    if (!pending.count && !pending.write_all) return;
    if (!nvn_asagiri_active() || nvn_asagiri_fallen_back() ||
        __atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST))
        return;
    for (uint32_t i = 0; i < pending.count; i++) {
        const AsagiriDeferredCall* call = &pending.calls[i];
        if (call->kind == ASAGIRI_DEFERRED_WRITE)
            asagiri_range_send(call->gva, call->len, 1);
        else
            asagiri_range_send(ASAGIRI_RANGE_ALL_ADDRESS, ASAGIRI_RANGE_ALL_LENGTH, 1);
    }
    if (pending.write_all) asagiri_range_send(ASAGIRI_RANGE_ALL_ADDRESS, ASAGIRI_RANGE_ALL_LENGTH, 1);
}
#else
int nvn_asagiri_start(void) { return 1; }
int nvn_asagiri_texel_owned(uint64_t cpu, uint64_t size, const uint64_t addresses[3]) {
    (void)cpu; (void)size; (void)addresses;
    return 1;
}
int nvn_asagiri_texel_flush(uint64_t handle, uint32_t generation, uint64_t size, const uint64_t addresses[3]) {
    (void)handle; (void)generation; (void)size; (void)addresses;
    return 0;
}
void nvn_asagiri_texel_push(uint64_t address, uint64_t size) { (void)address; (void)size; }
void nvn_asagiri_shutdown(void) {}
void nvn_asagiri_drain_submitted(void) {}
void nvn_asagiri_drain_queue(void) {}
void nvn_asagiri_drain_async_present(void) {}
int nvn_asagiri_active(void) { return 0; }
int nvn_asagiri_submit_frame_ex(const NvnAsagiriSubmitReq* req) {
    if (req && req->presented) *req->presented = 0;
    return 0;
}
int nvn_asagiri_fallen_back(void) { return 0; }
int nvn_asagiri_target_acquire(const char* name, NvnAsagiriTarget* target) {
    (void)name;
    if (target) *target = (NvnAsagiriTarget){0};
    return 0;
}
void nvn_asagiri_target_release(NvnAsagiriTarget* target) { (void)target; }
void nvn_asagiri_shader_cache_remove(uint64_t program_address) { (void)program_address; }
void nvn_asagiri_range_need_read(uint64_t address, uint64_t length) {
    (void)address;
    (void)length;
}
void nvn_asagiri_range_need_read_tagged(uint64_t address, uint64_t length, NvnAsagiriReadCaller caller) {
    (void)address;
    (void)length;
    (void)caller;
}
void nvn_asagiri_profile_note_inv_skip(int is_buf) { (void)is_buf; }
void nvn_asagiri_range_need_write(uint64_t address, uint64_t length) {
    (void)address;
    (void)length;
}
void nvn_asagiri_range_need_read_cpu(uint64_t cpu_address, uint64_t length) {
    (void)cpu_address;
    (void)length;
}
void nvn_asagiri_range_need_write_cpu(uint64_t cpu_address, uint64_t length) {
    (void)cpu_address;
    (void)length;
}
void nvn_asagiri_range_need_read_all(void) {}
void nvn_asagiri_range_need_write_all(void) {}
void nvn_asagiri_range_defer_write(uint64_t address, uint64_t length) {
    (void)address;
    (void)length;
}
void nvn_asagiri_range_defer_write_cpu(uint64_t cpu_address, uint64_t length) {
    (void)cpu_address;
    (void)length;
}
void nvn_asagiri_range_defer_write_all(void) {}
void nvn_asagiri_range_flush_deferred(void) {}
void nvn_asagiri_object_changed(NvnObjKind nvn_kind, uint64_t address, uint32_t generation) {
    (void)nvn_kind;
    (void)address;
    (void)generation;
}
void nvn_asagiri_object_removed(NvnObjKind nvn_kind, uint64_t address, uint32_t generation) {
    (void)nvn_kind;
    (void)address;
    (void)generation;
}
void nvn_asagiri_tex_watch_set(uint64_t tex_handle, uint64_t pool_handle, uint64_t gva, uint64_t alias_gva,
                               uint64_t size, uint32_t generation, int is_atlas_candidate) {
    (void)tex_handle;
    (void)pool_handle;
    (void)gva;
    (void)alias_gva;
    (void)size;
    (void)generation;
    (void)is_atlas_candidate;
}
void nvn_asagiri_tex_watch_remove(uint64_t tex_handle) { (void)tex_handle; }
void nvn_asagiri_tex_watch_remove_pool(uint64_t pool_handle) { (void)pool_handle; }
#endif

int g_nvn_asagiri_async_present, g_nvn_asagiri_lazy_watch, g_nvn_asagiri_ww_buffers;

int nvn_asagiri_submit_frame(const uint64_t* handles, uint32_t count, int is_frame_last) {
    const NvnAsagiriSubmitReq req = {.handles = handles, .count = count, .is_frame_last = is_frame_last};
    return nvn_asagiri_submit_frame_ex(&req);
}

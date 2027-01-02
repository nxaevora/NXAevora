/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Asagiri object_find callback (gpu/nvn/nvn_asagiri.c): object kinds, exact descriptor layouts and per-submission
   descriptor storage, with mocks for the Asagiri and Vulkan calls and a real object table. */
#include "nx/gpu/nvn/nvn_asagiri.h"
#include <stddef.h>
#include <stdio.h>

#if defined(SNX_HAVE_ASAGIRI) && SNX_HAVE_ASAGIRI
#include <asagiri/asagiri.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sched.h>
#endif

enum { TEST_FREED_MAX = 512, TEST_FIND_MAX = 48 };
static void* test_freed[TEST_FREED_MAX];
static int test_freed_count;

static int concurrent;
static _Thread_local int shared_depth;
static int shared_calls, exclusive_calls, allocations_under_lock, fail_slots;
static _Thread_local int mock_inflight_lock_depth;
static int retire_on_growth, heap_calls;
static void retire_submission(void);
static void* test_malloc(size_t size) {
    if (concurrent) return malloc(size);
    heap_calls++;
    if (shared_depth || mock_inflight_lock_depth) allocations_under_lock++;
    if (retire_on_growth) {
        retire_on_growth = 0;
        retire_submission();
    }
    return malloc(size);
}
static void* test_calloc(size_t count, size_t size) {
    if (concurrent) return calloc(count, size);
    heap_calls++;
    if (shared_depth || mock_inflight_lock_depth) allocations_under_lock++;
    if (fail_slots && count == (size_t)fail_slots) return NULL;
    return calloc(count, size);
}
#define malloc test_malloc
#define calloc test_calloc
static void test_free(void* p);
#define free test_free
#include "nx/gpu/nvn/nvn_asagiri.c"
#undef free
#undef malloc
#undef calloc

static void test_free(void* p) {
    if (!concurrent && p && test_freed_count < TEST_FREED_MAX) test_freed[test_freed_count++] = p;
    free(p);
}

static void freed_reset(void) { test_freed_count = 0; }

static int was_freed(const void* p) {
    for (int i = 0; i < test_freed_count; i++)
        if (test_freed[i] == p) return 1;
    return 0;
}

static int failures;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                     \
            __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);                                                        \
        }                                                                                                              \
    } while (0)

/* ------------------------------------------------------------ Asagiri, Vulkan and list mocks */
static int mock_create_calls, mock_submit_calls;
static asagiri_result mock_create_result = ASAGIRI_RESULT_OK;
static asagiri_result mock_submit_result = ASAGIRI_RESULT_OK;
static asagiri_create_info mock_info;
static int mock_instance_marker;
static asagiri_submission mock_submission;
static void (*mock_submit_hook)(void);

asagiri_result asagiri_create(const asagiri_create_info* info, asagiri** out_instance) {
    mock_create_calls++;
    if (info) mock_info = *info;
    if (mock_create_result != ASAGIRI_RESULT_OK) return mock_create_result;
    if (!out_instance) return ASAGIRI_RESULT_INVALID_ARGUMENT;
    *out_instance = (asagiri*)&mock_instance_marker;
    return ASAGIRI_RESULT_OK;
}

asagiri_result asagiri_destroy(asagiri* instance) {
    (void)instance;
    return ASAGIRI_RESULT_OK;
}

asagiri_result asagiri_submission_submit(asagiri* instance, const asagiri_submission* submission,
                                         const char** out_reason) {
    (void)instance;
    mock_submit_calls++;
    if (submission) mock_submission = *submission;
    if (mock_submit_hook) mock_submit_hook();
    if (mock_submit_result != ASAGIRI_RESULT_OK && out_reason) *out_reason = "mock refusal";
    return mock_submit_result;
}

static asagiri_result mock_changed_result = ASAGIRI_RESULT_OK, mock_removed_result = ASAGIRI_RESULT_OK;
static asagiri* mock_event_instance;
static int mock_changed_calls, mock_removed_calls;
static asagiri_object_event mock_changed_event, mock_removed_event;
static size_t asagiri_shader_cache_count(void) { return g_asagiri_shader_tab.count; }

static int asagiri_shader_cache_has_address(uint64_t address) {
    for (size_t i = 0; i < g_asagiri_shader_tab.cap; i++) {
        const AsagiriShaderEntry* entry = g_asagiri_shader_tab.slots[i].entry;
        if (entry && entry->program_address == address) return 1;
    }
    return 0;
}

static int mock_removed_shader_cache_has_address;

asagiri_result asagiri_object_changed(asagiri* instance, const asagiri_object_event* object) {
    mock_changed_calls++;
    mock_event_instance = instance;
    if (object) mock_changed_event = *object;
    return mock_changed_result;
}

asagiri_result asagiri_object_removed(asagiri* instance, const asagiri_object_event* object) {
    mock_removed_calls++;
    mock_event_instance = instance;
    if (object) mock_removed_event = *object;
    mock_removed_shader_cache_has_address = object && asagiri_shader_cache_has_address(object->address);
    return mock_removed_result;
}

static void reset_object_events(void) {
    mock_changed_result = ASAGIRI_RESULT_OK;
    mock_removed_result = ASAGIRI_RESULT_OK;
    mock_event_instance = NULL;
    mock_changed_calls = 0;
    mock_removed_calls = 0;
    memset(&mock_changed_event, 0, sizeof mock_changed_event);
    memset(&mock_removed_event, 0, sizeof mock_removed_event);
    mock_removed_shader_cache_has_address = 0;
}

static NvnObjTab g_objtab;
static PMutex g_objs_lock = PMUTEX_INIT;
static PMutex mock_lists_lock = PMUTEX_INIT;
static _Thread_local int mock_objs_lock_depth, mock_lists_lock_depth;

NvnObjTab* nvn_asagiri_objtab(void) { return &g_objtab; }
PMutex* nvn_asagiri_objs_lock(void) { return &g_objs_lock; }

void pm_lock(PMutex* m) {
#ifndef _WIN32
    if (concurrent) CHECK(!pthread_mutex_lock(&m->l));
#endif
    if (m == &g_objs_lock) mock_objs_lock_depth++, exclusive_calls++;
    else if (m == &mock_lists_lock) mock_lists_lock_depth++;
    else if (m == &g_asagiri_in_flight_lock) mock_inflight_lock_depth++;
}

static void retire_submission(void) {
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
}

static int retire_on_unlock;

int pm_trylock_shared(PMutex* m) { (void)m; return 0; }
void pm_lock_shared(PMutex* m) {
#ifndef _WIN32
    if (concurrent) CHECK(!pthread_mutex_lock(&m->l));
#endif
    if (m == &mock_lists_lock) {
        CHECK(!mock_inflight_lock_depth);
        mock_lists_lock_depth++;
        return;
    }
    CHECK(m == &g_objs_lock && !mock_inflight_lock_depth);
    shared_calls++;
    shared_depth++;
    mock_objs_lock_depth++;
}

void pm_unlock_shared(PMutex* m) {
    if (m == &mock_lists_lock) {
        mock_lists_lock_depth--;
        CHECK(mock_lists_lock_depth >= 0);
#ifndef _WIN32
        if (concurrent) CHECK(!pthread_mutex_unlock(&m->l));
#endif
        return;
    }
    CHECK(m == &g_objs_lock && shared_depth == 1);
    shared_depth--;
    mock_objs_lock_depth--;
    if (retire_on_unlock) {
        retire_on_unlock = 0;
        asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    }
#ifndef _WIN32
    if (concurrent) CHECK(!pthread_mutex_unlock(&m->l));
#endif
}

#ifndef _WIN32
static _Thread_local int draining;
static int ready, checked_submit, drained;
#endif

void pm_unlock(PMutex* m) {
    if (m == &g_objs_lock) mock_objs_lock_depth--;
    else if (m == &mock_lists_lock) mock_lists_lock_depth--;
    else if (m == &g_asagiri_in_flight_lock) mock_inflight_lock_depth--;
    CHECK(mock_objs_lock_depth >= 0 && mock_lists_lock_depth >= 0 && mock_inflight_lock_depth >= 0);
#ifndef _WIN32
    if (draining && m == &g_asagiri_in_flight_lock && !__atomic_load_n(&checked_submit, __ATOMIC_RELAXED)) {
        CHECK(g_asagiri_in_flight && g_asagiri_in_flight->submitted_to_queue == ASAGIRI_SUBMITTING);
        CHECK(!g_asagiri_drain_active);
        __atomic_store_n(&checked_submit, 1, __ATOMIC_RELEASE);
    }
    if (concurrent) CHECK(!pthread_mutex_unlock(&m->l));
#endif
}

static NvnListStore mock_store;
static NvnOpList mock_oplist;
static int mock_serialize_calls;

NvnListStore* nvn_asagiri_lists_store(void) { return &mock_store; }
PMutex* nvn_asagiri_lists_lock(void) { return &mock_lists_lock; }

int nvn_list_ref(NvnListStore* store, uint64_t handle) {
    (void)store;
    (void)handle;
    return 0;
}
void nvn_list_unref(NvnListStore* store, uint64_t handle) {
    (void)store;
    (void)handle;
}

const NvnOpList* nvn_list_find(const NvnListStore* store, uint64_t handle) {
    (void)store;
    (void)handle;
    return &mock_oplist;
}

int nvn_asagiri_serialize_list(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                               const NvnAsagiriSerializer* ser) {
    (void)list;
    (void)side;
    (void)ser;
    if (!out || mock_serialize_calls >= 32) return 0;
    mock_serialize_calls++;
    if (!out->data) out->data = malloc(8);
    if (!out->data) return 0;
    memset(out->data, 0x5a, 8);
    out->used = 8;
    out->cap = 8;
    out->ops = 1;
    return 1;
}

int nvn_asagiri_serialize_list_segs_diag(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                    const NvnAsagiriSerializer* ser, NvnAsagiriSegSink* sink, struct B26Job* b) {
    (void)b;
    return nvn_asagiri_serialize_list_segs(out, list, side, ser, sink);
}

int nvn_asagiri_serialize_list_segs(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                    const NvnAsagiriSerializer* ser, NvnAsagiriSegSink* sink) {
    if (!sink || !nvn_asagiri_serialize_list(out, list, side, ser)) return 0;
    if (sink->count == sink->cap) {
        const uint32_t next_cap = sink->cap ? sink->cap * 2u : 64u;
        NvnAsagiriWireSeg* next = sink->items == sink->stack_items
                                      ? malloc((size_t)next_cap * sizeof *next)
                                      : realloc(sink->items, (size_t)next_cap * sizeof *next);
        if (!next) {
            sink->oom = 1;
            return 0;
        }
        if (sink->items == sink->stack_items && sink->count)
            memcpy(next, sink->stack_items, (size_t)sink->count * sizeof *next);
        sink->items = next;
        sink->cap = next_cap;
    }
    sink->items[sink->count++] = (NvnAsagiriWireSeg){NULL, 0, sink->scratch_idx, 0, out->used};
    return 1;
}

void nvn_asagiri_buffer_free(NvnAsagiriBuffer* buffer) {
    if (!buffer) return;
    for (uint32_t i = 0; i < buffer->tex_pin_count; i++) nvn_pinned_texture_release(buffer->tex_pins[i]);
    free(buffer->tex_pins);
    free(buffer->data);
    free(buffer->tex_checks);
    *buffer = (NvnAsagiriBuffer){0};
}

VkState g_vk;
int g_nvn_asagiri_native;
int g_perf_dyn_ubo;
int g_perf_own_arena;

static uint64_t mock_shader_code_gva;
static u64 mock_shader_code_size;
static int mock_shader_code_calls;

static int probe_brx;
static u8 mock_pool[65536];
static u64 mock_base, mock_size;
static int lookups;
u8* gmem_host(u64 addr, u64 length) {
    CHECK(!shared_depth && !mock_objs_lock_depth && !mock_inflight_lock_depth && !mock_lists_lock_depth);
    ++lookups;
    if (addr < mock_base || length > mock_size || addr - mock_base > mock_size - length) return NULL;
    return mock_pool + (addr - mock_base);
}

static void test_memory_find(void) {
    /* A range read during MapVirtual can already hold the exclusive object lock.
       Even briefly taking it in memory_find would self-deadlock. */
    const int shared_before = shared_calls, exclusive_before = exclusive_calls;
    mock_base = 0x400000000ull;
    mock_size = sizeof mock_pool;
    CHECK(!asagiri_cb_memory_find(NULL, 0, 1));
    CHECK(!asagiri_cb_memory_find(NULL, mock_base, 0));
    CHECK(!asagiri_cb_memory_find(NULL, UINT64_MAX - 8, 16));
    CHECK(!lookups);
    CHECK(asagiri_cb_memory_find(NULL, mock_base + 5, 20) == mock_pool + 5);
    CHECK(!asagiri_cb_memory_find(NULL, mock_base + 65530, 10));
    mock_size = 4096;
    CHECK(!asagiri_cb_memory_find(NULL, mock_base + 4094, 4));
    CHECK(lookups == 3);
    mock_size = 0;
    CHECK(shared_calls == shared_before && exclusive_calls == exclusive_before);
}

void gmem_read_code_raw(u64 gva, void* dst, u64 size) {
    mock_shader_code_gva = gva;
    mock_shader_code_size = size;
    mock_shader_code_calls++;
    if (dst && size) memset(dst, 0x5a, (size_t)size);
}

int shader_vk_set(int stage) {
    switch (stage) {
    case ST_TCS: return 2;
    case ST_TES: return 3;
    case ST_GS: return 4;
    case ST_FS: return 1;
    default: return 0;
    }
}

static int mock_shader_translate_calls;
static int mock_shader_translate_stage;
static ShaderInfo mock_shader_translate_in;
static ShaderInfo mock_shader_translate_out;
static uint32_t* mock_shader_translate_last_spv;
static size_t mock_shader_translate_words;
static int mock_shader_translate_mode; /* 0 ok, 1 NULL, 2 unsupported, 3 resolution scale binding */

u32* vk_translate_spirv(const u8* code, u32 max_bytes, int stage, ShaderInfo* si, size_t* words, VkCbReader read,
                        VkCbReads* reads) {
    if (stage == ST_CS) {
        CHECK(max_bytes == mock_shader_code_size + 80);
        CHECK(!memcmp(code, (u8[80]){0}, 80));
        CHECK(!memcmp(code + 80, "ZZZZZZZZ", 8));
    } else {
        CHECK(max_bytes == 0x20000 && code[0] == 0x5a);
    }
    if (probe_brx) {
        u32 value = 0;
        CHECK(!read(0, 16, &value) && !read(2, 16, &value) && !read(3, 16, &value));
        CHECK(!read(1, 65533, &value) && !read(1, UINT32_MAX, &value) && !read(1, 16, NULL));
        if (stage == ST_VS) {
            CHECK(read(1, 16, &value) && value == 0x87654321u);
            CHECK(read(1, 65532, &value) && value == 0x12345678u);
        } else if (stage == ST_FS) {
            CHECK(read(1, 16, &value) && value == 0x11223344u);
            CHECK(!read(1, 65532, &value)); /* unmapped past the end of the pool */
        } else if (stage == ST_CS) {
            CHECK(read(1, 16, &value) && value == 0x55667788u);
            CHECK(read(1, 252, &value) && !read(1, 253, &value));
        } else {
            CHECK(!read(1, 16, &value));
        }
    }
    (void)reads;
    mock_shader_translate_calls++;
    mock_shader_translate_stage = stage;
    mock_shader_translate_in = *si;
    *si = mock_shader_translate_out;
    *words = 0;
    if (mock_shader_translate_mode == 1) return NULL;
    const size_t n = mock_shader_translate_words;
    u32* spv = malloc(n * sizeof *spv);
    if (!spv) return NULL;
    for (size_t i = 0; i < n; i++)
        spv[i] = 0x20000000u + (u32)mock_shader_translate_calls * 0x100u + (u32)i;
    if (mock_shader_translate_mode == 3) {
        const u32 module[] = {0x07230203u, 0x10000u, 0, 2, 0, (4u << 16) | 71u, 1, 33, SNX_VKB_RS};
        CHECK(n == sizeof module / sizeof *module);
        memcpy(spv, module, sizeof module);
    }
    *words = n;
    if (mock_shader_translate_mode == 2) {
        si->unsupported = 1;
        snprintf(si->first_unsupported, sizeof si->first_unsupported, "mock unsupported");
    }
    mock_shader_translate_last_spv = spv;
    return spv;
}

static void reset_shader_mock(void) {
    mock_shader_code_gva = 0;
    mock_shader_code_size = 0;
    mock_shader_code_calls = 0;
    mock_shader_translate_calls = 0;
    mock_shader_translate_stage = -1;
    memset(&mock_shader_translate_in, 0, sizeof mock_shader_translate_in);
    memset(&mock_shader_translate_out, 0, sizeof mock_shader_translate_out);
    mock_shader_translate_last_spv = NULL;
    mock_shader_translate_words = 7u;
    mock_shader_translate_mode = 0;
}

static int mock_log_calls;

void logf_(int lvl, const char* fmt, ...) {
    (void)lvl;
    (void)fmt;
    mock_log_calls++;
}

void fatal(const char* fmt, ...) {
    (void)fmt;
    exit(1);
}

static VkResult mock_vkCreateFence(VkDevice device, const VkFenceCreateInfo* info, const VkAllocationCallbacks* alloc,
                                   VkFence* out) {
    (void)device;
    (void)info;
    (void)alloc;
    if (out) *out = (VkFence)(uintptr_t)0x1111;
    return VK_SUCCESS;
}

static void mock_vkDestroyFence(VkDevice device, VkFence fence, const VkAllocationCallbacks* alloc) {
    (void)device;
    (void)fence;
    (void)alloc;
}

PFN_vkCreateFence vkCreateFence = mock_vkCreateFence;
#define ASAGIRI_OBJECTS_TEST
#include "nvn_asagiri_test_mocks.h"
PFN_vkDestroyFence vkDestroyFence = mock_vkDestroyFence;

void syncpt_incr(u32 id) { (void)id; }
VkResult vk_submit_external_cbs_ex(const VkCommandBuffer* cbs, u32 count,
                                   const VkSemaphoreSubmitInfo* waits, u32 wait_count,
                                   const VkSemaphoreSubmitInfo* signals, u32 signal_count,
                                   VkFence fence) {
    (void)waits; (void)wait_count; (void)signals; (void)signal_count;
#ifndef _WIN32
    /* Block the first driver call until the drain has inspected its fence. */
    if (concurrent && !__atomic_load_n(&ready, __ATOMIC_RELAXED)) {
        CHECK(!mock_inflight_lock_depth);
        __atomic_store_n(&ready, 1, __ATOMIC_RELEASE);
        while (!__atomic_load_n(&checked_submit, __ATOMIC_ACQUIRE)) {
            if (__atomic_load_n(&drained, __ATOMIC_ACQUIRE)) abort();
            sched_yield();
        }
    }
#endif
    return vk_submit_external_cbs(cbs, count, fence);
}
VkResult vk_submit_external_cbs(const VkCommandBuffer* cbs, u32 count, VkFence fence) {
    (void)cbs;
    (void)count;
    (void)fence;
    return VK_SUCCESS;
}

static VkPhysicalDeviceMemoryProperties mock_memory_properties;

void vmaGetMemoryProperties(VmaAllocator allocator, const VkPhysicalDeviceMemoryProperties** out_properties) {
    (void)allocator;
    if (!out_properties) return;
    memset(&mock_memory_properties, 0, sizeof mock_memory_properties);
    mock_memory_properties.memoryTypeCount = 1u;
    mock_memory_properties.memoryTypes[0].propertyFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    *out_properties = &mock_memory_properties;
}

/* ------------------------------------------------------------ Range and alias mocks */
void vk_rec_sync(void) {}

u64 gmmu_run(u64 gva, u64 max, u64* cpu) {
    if (cpu) *cpu = gva;
    return max;
}

void gmmu_aliases(u64 cpu, u64 size, void (*fn)(void* ctx, u64 gva, u64 n), void* ctx) {
    (void)cpu;
    (void)size;
    (void)fn;
    (void)ctx;
}
void gmmu_aliases_batch(const u64* cpu, const u64* size, u32 count,
                        void (*fn)(void* ctx, u64 gva, u64 n), void* ctx) {
    (void)cpu;
    (void)size;
    (void)count;
    (void)fn;
    (void)ctx;
}

static int mock_range_read_calls, mock_range_write_calls;

asagiri_result asagiri_range_need_read(asagiri* instance, const asagiri_range* range) {
    (void)instance;
    (void)range;
    mock_range_read_calls++;
    return ASAGIRI_RESULT_OK;
}

asagiri_result asagiri_range_need_write(asagiri* instance, const asagiri_range* range) {
    (void)instance;
    (void)range;
    mock_range_write_calls++;
    return ASAGIRI_RESULT_OK;
}

/* ------------------------------------------------------------ object_find test helpers */
static uint64_t hook_addrs[TEST_FIND_MAX], hook_gens[TEST_FIND_MAX];
static asagiri_object_desc hook_descs[TEST_FIND_MAX], hook_before[TEST_FIND_MAX];
static bool hook_results[TEST_FIND_MAX];
static int hook_log_before[TEST_FIND_MAX], hook_log_after[TEST_FIND_MAX];
static int hook_count;

static int find_allocations[TEST_FIND_MAX];
static void hook_find_batch(void) {
    for (int i = 0; i < hook_count; i++) {
        hook_before[i] = hook_descs[i];
        hook_log_before[i] = mock_log_calls;
        const int before = heap_calls;
        hook_results[i] = mock_info.callbacks.object_find(NULL, hook_addrs[i], hook_gens[i], &hook_descs[i]);
        find_allocations[i] = heap_calls - before;
        hook_log_after[i] = mock_log_calls;
        CHECK(mock_objs_lock_depth == 0);
        CHECK(mock_inflight_lock_depth == 0);
    }
}

static uint64_t start_submission(void (*hook)(void)) {
    const uint64_t handles[1] = {0x1000};
    const int before = mock_submit_calls;
    mock_submit_hook = hook;
    mock_submit_result = ASAGIRI_RESULT_OK;
    CHECK(nvn_asagiri_submit_frame(handles, 1, 1) == 1);
    CHECK(mock_submit_calls == before + 1);
    mock_submit_hook = NULL;
    CHECK(g_asagiri_current_submission == NULL);
    CHECK(mock_objs_lock_depth == 0);
    CHECK(mock_inflight_lock_depth == 0);
    return mock_submission.sync_token;
}

static void end_submission(uint64_t token) {
    mock_info.callbacks.submission_done(NULL, token);
    CHECK(g_asagiri_in_flight == NULL);
    CHECK(mock_objs_lock_depth == 0);
    CHECK(mock_inflight_lock_depth == 0);
}

static uint64_t find_batch(const uint64_t* addrs, const uint64_t* gens, int count) {
    CHECK(count > 0 && count <= TEST_FIND_MAX);
    hook_count = count;
    for (int i = 0; i < count; i++) {
        hook_addrs[i] = addrs[i];
        hook_gens[i] = gens[i];
        memset(&hook_descs[i], 0xAB, sizeof hook_descs[i]);
    }
    return start_submission(hook_find_batch);
}

static void check_found(int i) {
    CHECK(hook_results[i]);
    CHECK(hook_log_after[i] == hook_log_before[i]);
    CHECK(hook_descs[i].size == (uint32_t)sizeof(asagiri_object_desc));
    CHECK(hook_descs[i].version == ASAGIRI_INTERFACE_VERSION);
    CHECK(hook_descs[i].data != NULL);
    CHECK(((uintptr_t)hook_descs[i].data % 8u) == 0);
}

static void check_refused(int i) {
    CHECK(!hook_results[i]);
    CHECK(hook_log_after[i] == hook_log_before[i] + 1);
    CHECK(memcmp(&hook_descs[i], &hook_before[i], sizeof hook_descs[i]) == 0);
}

static void reset_objtab(void) {
    nvn_objtab_free(&g_objtab);
    g_objtab = (NvnObjTab){0};
}

static uint64_t put_record(uint64_t addr, NvnObjKind kind, const void* data, size_t size) {
    NvnObj* object = nvn_objtab_put(&g_objtab, addr, kind, size);
    CHECK(object != NULL);
    if (!object) return 0;
    if (data) memcpy(object->data, data, size);
    return object->generation;
}

static void set_vulkan_handles(void) {
    memset(&g_vk, 0, sizeof g_vk);
    g_vk.dev = (VkDevice)(uintptr_t)0x5a;
    g_vk.gfx = (VkQueue)(uintptr_t)0x6b;
    g_vk.gfx_family = 7u;
}

static void start_asagiri(void) {
    set_vulkan_handles();
    g_nvn_asagiri_native = 1;
    mock_create_result = ASAGIRI_RESULT_OK;
    const int before = mock_create_calls;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == before + 1);
    CHECK(nvn_asagiri_active() == 1);
    CHECK(mock_info.callbacks.object_find != NULL);
    CHECK(mock_info.callbacks.submission_done != NULL);
}

/* ------------------------------------------------------------ descriptor layouts */
static void check_layouts(void) {
    CHECK(sizeof(asagiri_texture_desc) == 120u);
    CHECK(offsetof(asagiri_texture_desc, size) == 0u);
    CHECK(offsetof(asagiri_texture_desc, version) == 4u);
    CHECK(offsetof(asagiri_texture_desc, address) == 8u);
    CHECK(offsetof(asagiri_texture_desc, pool) == 16u);
    CHECK(offsetof(asagiri_texture_desc, pool_offset) == 24u);
    CHECK(offsetof(asagiri_texture_desc, storage_size) == 32u);
    CHECK(offsetof(asagiri_texture_desc, layer_stride) == 40u);
    CHECK(offsetof(asagiri_texture_desc, pool_generation) == 48u);
    CHECK(offsetof(asagiri_texture_desc, flags) == 52u);
    CHECK(offsetof(asagiri_texture_desc, target) == 56u);
    CHECK(offsetof(asagiri_texture_desc, format) == 60u);
    CHECK(offsetof(asagiri_texture_desc, width) == 64u);
    CHECK(offsetof(asagiri_texture_desc, height) == 68u);
    CHECK(offsetof(asagiri_texture_desc, depth) == 72u);
    CHECK(offsetof(asagiri_texture_desc, levels) == 76u);
    CHECK(offsetof(asagiri_texture_desc, samples) == 80u);
    CHECK(offsetof(asagiri_texture_desc, linear_stride) == 84u);
    CHECK(offsetof(asagiri_texture_desc, swizzle) == 88u);
    CHECK(offsetof(asagiri_texture_desc, depth_stencil_mode) == 104u);
    CHECK(offsetof(asagiri_texture_desc, bytes_per_block) == 108u);
    CHECK(offsetof(asagiri_texture_desc, block_width) == 109u);
    CHECK(offsetof(asagiri_texture_desc, block_height) == 110u);
    CHECK(offsetof(asagiri_texture_desc, dim) == 111u);
    CHECK(offsetof(asagiri_texture_desc, tile_x) == 112u);
    CHECK(offsetof(asagiri_texture_desc, tile_y) == 113u);
    CHECK(offsetof(asagiri_texture_desc, tile_z) == 114u);
    CHECK(offsetof(asagiri_texture_desc, kind) == 115u);
    CHECK(offsetof(asagiri_texture_desc, depth_stencil) == 116u);
    CHECK(offsetof(asagiri_texture_desc, reserved) == 117u);

    CHECK(sizeof(asagiri_pool_desc) == 64u);
    CHECK(offsetof(asagiri_pool_desc, size) == 0u);
    CHECK(offsetof(asagiri_pool_desc, version) == 4u);
    CHECK(offsetof(asagiri_pool_desc, pool_kind) == 8u);
    CHECK(offsetof(asagiri_pool_desc, flags) == 12u);
    CHECK(offsetof(asagiri_pool_desc, gpu_address) == 16u);
    CHECK(offsetof(asagiri_pool_desc, block_linear_address) == 24u);
    CHECK(offsetof(asagiri_pool_desc, storage_address) == 32u);
    CHECK(offsetof(asagiri_pool_desc, byte_size) == 40u);
    CHECK(offsetof(asagiri_pool_desc, memory_pool) == 48u);
    CHECK(offsetof(asagiri_pool_desc, memory_pool_generation) == 56u);
    CHECK(offsetof(asagiri_pool_desc, entry_count) == 60u);

    CHECK(sizeof(asagiri_program_desc) == 104u);
    CHECK(offsetof(asagiri_program_desc, size) == 0u);
    CHECK(offsetof(asagiri_program_desc, version) == 4u);
    CHECK(offsetof(asagiri_program_desc, device) == 8u);
    CHECK(offsetof(asagiri_program_desc, set_ns) == 16u);
    CHECK(offsetof(asagiri_program_desc, device_generation) == 24u);
    CHECK(offsetof(asagiri_program_desc, stage_mask) == 28u);
    CHECK(offsetof(asagiri_program_desc, shader_base) == 32u);
    CHECK(offsetof(asagiri_program_desc, stage_code_offset) == 40u);
    CHECK(offsetof(asagiri_program_desc, stage_cb_offset) == 64u);
    CHECK(offsetof(asagiri_program_desc, compute_block) == 88u);
    CHECK(offsetof(asagiri_program_desc, compute_shared_bytes) == 100u);

    CHECK(sizeof(asagiri_event_desc) == 40u);
    CHECK(offsetof(asagiri_event_desc, size) == 0u);
    CHECK(offsetof(asagiri_event_desc, version) == 4u);
    CHECK(offsetof(asagiri_event_desc, pool) == 8u);
    CHECK(offsetof(asagiri_event_desc, offset) == 16u);
    CHECK(offsetof(asagiri_event_desc, gpu_address) == 24u);
    CHECK(offsetof(asagiri_event_desc, cpu_address) == 32u);

    CHECK(sizeof(asagiri_sync_desc) == 32u);
    CHECK(offsetof(asagiri_sync_desc, size) == 0u);
    CHECK(offsetof(asagiri_sync_desc, version) == 4u);
    CHECK(offsetof(asagiri_sync_desc, device) == 8u);
    CHECK(offsetof(asagiri_sync_desc, state) == 16u);
    CHECK(offsetof(asagiri_sync_desc, syncpoint) == 20u);
    CHECK(offsetof(asagiri_sync_desc, value) == 24u);
    CHECK(offsetof(asagiri_sync_desc, serial) == 28u);
}

/* ------------------------------------------------------------ object_find refusals */
static void test_refusals(void) {
    reset_objtab();
    const uint64_t dummy = 0x1122334455667788ull;
    const uint64_t tex_gen = put_record(0xD000, NVN_OBJ_TEXTURE, &(NvnTexture){0}, sizeof(NvnTexture));
    const uint64_t dev_gen = put_record(0xD100, NVN_OBJ_DEVICE, &dummy, sizeof dummy);
    const uint64_t buf_gen = put_record(0xD200, NVN_OBJ_BUFFER, &dummy, sizeof dummy);
    const uint64_t rem_gen = put_record(0xD300, NVN_OBJ_SYNC, &(SyncRec){0}, sizeof(SyncRec));
    CHECK(nvn_objtab_remove(&g_objtab, 0xD300));

    const uint64_t addrs[8] = {0xDEADBEEFull, 0xD000, 0xD000, 0xD000, 0xD300, 0xD100, 0xD200, 0};
    const uint64_t gens[8] = {1u, tex_gen + 1u, (uint64_t)UINT32_MAX + 1ull, 0u, rem_gen, dev_gen, buf_gen, 1u};
    const uint64_t token = find_batch(addrs, gens, 8);
    for (int i = 0; i < 8; i++) check_refused(i);
    end_submission(token);

    const int log_before = mock_log_calls;
    CHECK(!mock_info.callbacks.object_find(NULL, 0xD000, tex_gen, NULL));
    CHECK(mock_log_calls == log_before + 1);
    CHECK(mock_objs_lock_depth == 0);
}

/* ------------------------------------------------------------ texture descriptor */
static void test_texture_identities(void) {
    reset_objtab();
    const uint64_t addr = 0xD500;
    const uint64_t generation = put_record(addr, NVN_OBJ_TEXTURE, &(NvnTexture){0}, sizeof(NvnTexture));
    CHECK(nvn_objtab_native_reinit(&g_objtab, addr, NVN_OBJ_TEXTURE));
    NvnObj* obj = nvn_objtab_find(&g_objtab, addr);
    CHECK(obj && obj->native_epoch != generation);
    NvnNativeBindTexture bind = {{NVN_NATIVE_VERSION, sizeof bind}, addr, obj->native_epoch, 1};
    const NvnAsagiriEntryHeader header = {NVN_OP_BIND_TEXTURE, sizeof bind + 1, 1, sizeof bind};
    /* The wire bytes need not align the native payload. The original side block stays immutable. */
    uint8_t raw[sizeof header + 1 + sizeof bind] = {0};
    memcpy(raw, &header, sizeof header);
    memcpy(raw + sizeof header + 1, &bind, sizeof bind);
    asagiri_command_list wire = {.data = raw, .length = sizeof raw};
    NvnAsagiriBuffer scratch = {.has_texture_binds = 1};
    CHECK(asagiri_texture_generations_ex(&scratch, &scratch, &wire, NULL));
    CHECK(wire.data == scratch.data && wire.data != raw);
    NvnNativeBindTexture mapped;
    memcpy(&mapped, scratch.data + sizeof header + 1, sizeof mapped);
    CHECK(mapped.generation == generation && mapped.texture == addr && mapped.resolved);
    CHECK(!memcmp(raw + sizeof header + 1, &bind, sizeof bind));
    CHECK(nvn_objtab_native_reinit(&g_objtab, addr, NVN_OBJ_TEXTURE));
    wire.data = raw;
    CHECK(!asagiri_texture_generations_ex(&scratch, &scratch, &wire, NULL));
    nvn_asagiri_buffer_free(&scratch);

    /* W6-D1 offset-indexed fast path + 64-entry stack cache (kills M2): repeated valid bind hits cache,
       distinct texture resolves its own generation, and a stale epoch for the same texture is rejected. */
    const uint64_t addr2 = 0xD600;
    const uint64_t gen2 = put_record(addr2, NVN_OBJ_TEXTURE, &(NvnTexture){0}, sizeof(NvnTexture));
    NvnObj* obj1 = nvn_objtab_find(&g_objtab, addr);
    NvnObj* obj2 = nvn_objtab_find(&g_objtab, addr2);
    CHECK(obj1 && obj2);
    const uint32_t gen1_now = obj1->generation;
    const uint32_t ep1 = obj1->native_epoch, ep2 = obj2->native_epoch;
    NvnNativeBindTexture b1 = {{NVN_NATIVE_VERSION, sizeof b1}, addr, ep1, 1};
    NvnNativeBindTexture b2 = {{NVN_NATIVE_VERSION, sizeof b2}, addr2, ep2, 1};
    const size_t step = sizeof header + 1 + sizeof b1;
    uint8_t multi[3 * (sizeof header + 1 + sizeof b1)] = {0};
    for (int k = 0; k < 3; k++) {
        memcpy(multi + (size_t)k * step, &header, sizeof header);
        memcpy(multi + (size_t)k * step + sizeof header + 1, k == 1 ? &b2 : &b1, sizeof b1);
    }
    uint32_t offs[3] = {(uint32_t)(sizeof header + 1), (uint32_t)(step + sizeof header + 1),
                        (uint32_t)(2 * step + sizeof header + 1)};
    NvnAsagiriBuffer meta = {.has_texture_binds = 1, .tex_bind_offsets = offs, .tex_bind_count = 3};
    NvnAsagiriBuffer priv = {0};
    asagiri_command_list mwire = {.data = multi, .length = sizeof multi};
    CHECK(asagiri_texture_generations_ex(&meta, &priv, &mwire, NULL));
    CHECK(mwire.data == priv.data && mwire.data != multi);
    for (int k = 0; k < 3; k++) {
        NvnNativeBindTexture got = {0};
        memcpy(&got, priv.data + offs[k], sizeof got);
        CHECK(got.generation == (k == 1 ? (uint32_t)gen2 : gen1_now));
    }
    /* Same texture addr with stale epoch on the 3rd bind MUST fail even after 1st bind warmed cache (kills M2). */
    NvnNativeBindTexture b1_stale = b1;
    b1_stale.generation = ep1 + 1u;
    memcpy(multi + offs[2], &b1_stale, sizeof b1_stale);
    mwire.data = multi;
    CHECK(!asagiri_texture_generations_ex(&meta, &priv, &mwire, NULL));
    /* Overflow fallback path also rejects the stale 3rd bind cleanly. */
    meta.tex_bind_overflow = 1;
    mwire.data = multi;
    CHECK(!asagiri_texture_generations_ex(&meta, &priv, &mwire, NULL));
    nvn_asagiri_buffer_free(&priv);

    CHECK(nvn_objtab_native_finalize(&g_objtab, addr, NVN_OBJ_TEXTURE));
    CHECK(nvn_objtab_valid(&g_objtab, addr, (uint32_t)generation));
    const uint64_t token = find_batch(&addr, &generation, 1);
    check_refused(0);
    end_submission(token);
}

static void test_texture(void) {
    reset_objtab();
    NvnTexture texture;
    memset(&texture, 0, sizeof texture);
    texture.builder.pool = 0x0000000123400000ull;
    texture.builder.offset = 0x24000u;
    texture.builder.flags = 0x1234u;
    texture.builder.target = 2u;
    texture.builder.format = 0x31u;
    texture.builder.width = 0x111u;  /* ignored: the descriptor copies the layout dimensions */
    texture.builder.height = 0x222u;
    texture.builder.depth = 0x333u;
    texture.builder.levels = 0x444u;
    texture.builder.samples = 0x555u;
    texture.builder.swizzle[0] = 1u;
    texture.builder.swizzle[1] = 2u;
    texture.builder.swizzle[2] = 3u;
    texture.builder.swizzle[3] = 4u;
    texture.builder.depth_stencil_mode = 5u;
    texture.layout.size = 0x100000u;
    texture.layout.layer_stride = 0x40000u;
    texture.layout.width = 1024u;
    texture.layout.height = 512u;
    texture.layout.depth = 8u;
    texture.layout.levels = 11u;
    texture.layout.samples = 4u;
    texture.layout.linear_stride = 4096u;
    texture.layout.bytes_per_block = 16u;
    texture.layout.block_width = 1u;
    texture.layout.block_height = 2u;
    texture.layout.dim = 3u;
    texture.layout.tile_x = 4u;
    texture.layout.tile_y = 5u;
    texture.layout.tile_z = 6u;
    texture.layout.kind = 7u;
    texture.layout.depth_stencil = 8u;
    texture.address = 0x420000040ull;
    texture.pool_generation = 0x99u;
    const uint64_t gen = put_record(0xE000, NVN_OBJ_TEXTURE, &texture, sizeof texture);

    const uint64_t addrs[1] = {0xE000};
    const uint64_t gens[1] = {gen};
    const uint64_t token = find_batch(addrs, gens, 1);
    check_found(0);
    CHECK(hook_descs[0].kind == ASAGIRI_OBJECT_TEXTURE);
    CHECK(hook_descs[0].data_size == sizeof(asagiri_texture_desc));
    const asagiri_texture_desc* out = hook_descs[0].data;

    asagiri_texture_desc exp;
    memset(&exp, 0, sizeof exp);
    exp.size = 120u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.address = 0x420000040ull;
    exp.pool = 0x0000000123400000ull;
    exp.pool_offset = 0x24000u;
    exp.storage_size = 0x100000u;
    exp.layer_stride = 0x40000u;
    exp.pool_generation = 0x99u;
    exp.flags = 0x1234u;
    exp.target = 2u;
    exp.format = 0x31u;
    exp.width = 1024u;
    exp.height = 512u;
    exp.depth = 8u;
    exp.levels = 11u;
    exp.samples = 4u;
    exp.linear_stride = 4096u;
    exp.swizzle[0] = 1u;
    exp.swizzle[1] = 2u;
    exp.swizzle[2] = 3u;
    exp.swizzle[3] = 4u;
    exp.depth_stencil_mode = 5u;
    exp.bytes_per_block = 16u;
    exp.block_width = 1u;
    exp.block_height = 2u;
    exp.dim = 3u;
    exp.tile_x = 4u;
    exp.tile_y = 5u;
    exp.tile_z = 6u;
    exp.kind = 7u;
    exp.depth_stencil = 8u;
    exp.reserved[0] = 0u;
    exp.reserved[1] = 0u;
    exp.reserved[2] = 0u;
    CHECK(out->size == exp.size);
    CHECK(out->version == exp.version);
    CHECK(out->address == exp.address);
    CHECK(out->pool == exp.pool);
    CHECK(out->pool_offset == exp.pool_offset);
    CHECK(out->storage_size == exp.storage_size);
    CHECK(out->layer_stride == exp.layer_stride);
    CHECK(out->pool_generation == exp.pool_generation);
    CHECK(out->flags == exp.flags);
    CHECK(out->target == exp.target);
    CHECK(out->format == exp.format);
    CHECK(out->width == exp.width);
    CHECK(out->height == exp.height);
    CHECK(out->depth == exp.depth);
    CHECK(out->levels == exp.levels);
    CHECK(out->samples == exp.samples);
    CHECK(out->linear_stride == exp.linear_stride);
    for (int i = 0; i < 4; i++) CHECK(out->swizzle[i] == exp.swizzle[i]);
    CHECK(out->depth_stencil_mode == exp.depth_stencil_mode);
    CHECK(out->bytes_per_block == exp.bytes_per_block);
    CHECK(out->block_width == exp.block_width);
    CHECK(out->block_height == exp.block_height);
    CHECK(out->dim == exp.dim);
    CHECK(out->tile_x == exp.tile_x);
    CHECK(out->tile_y == exp.tile_y);
    CHECK(out->tile_z == exp.tile_z);
    CHECK(out->kind == exp.kind);
    CHECK(out->depth_stencil == exp.depth_stencil);
    CHECK(out->reserved[0] == 0u && out->reserved[1] == 0u && out->reserved[2] == 0u);
    CHECK(memcmp(out, &exp, sizeof exp) == 0);
    end_submission(token);
}

/* ------------------------------------------------------------ pool descriptors */
static void test_memory_pool(void) {
    reset_objtab();
    MemoryPoolRec pool;
    memset(&pool, 0, sizeof pool);
    pool.device = 0x111ull;
    pool.storage = 0x700000u;
    pool.size = 0x200000u;
    pool.gpu_address = 0x420000000ull;
    pool.block_linear_address = 0x420200000ull;
    /* flags 0x21 = NVN_POOL_CPU_NO_ACCESS (bit 0) | NVN_POOL_GPU_CACHED (bit 5) */
    pool.flags = 0x21u;
    pool.page_cpu = (uint64_t*)(uintptr_t)0x12345678u;
    pool.page_count = 0x12u;
    const uint64_t gen = put_record(0xF000, NVN_OBJ_MEMORY_POOL, &pool, sizeof pool);

    const uint64_t addrs[1] = {0xF000};
    const uint64_t gens[1] = {gen};
    const uint64_t token = find_batch(addrs, gens, 1);
    check_found(0);
    CHECK(hook_descs[0].kind == ASAGIRI_OBJECT_POOL);
    CHECK(hook_descs[0].data_size == sizeof(asagiri_pool_desc));
    const asagiri_pool_desc* out = hook_descs[0].data;

    asagiri_pool_desc exp;
    memset(&exp, 0, sizeof exp);
    exp.size = 64u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.pool_kind = 0u;
    exp.flags = 0x21u;
    exp.gpu_address = 0x420000000ull;
    exp.block_linear_address = 0x420200000ull;
    exp.storage_address = 0x700000u;
    exp.byte_size = 0x200000u;
    exp.memory_pool = 0u;
    exp.memory_pool_generation = 0u;
    exp.entry_count = 0x12u;
    CHECK(out->size == exp.size);
    CHECK(out->version == exp.version);
    CHECK(out->pool_kind == exp.pool_kind);
    CHECK(out->flags == exp.flags);
    CHECK(out->gpu_address == exp.gpu_address);
    CHECK(out->block_linear_address == exp.block_linear_address);
    CHECK(out->storage_address == exp.storage_address);
    CHECK(out->byte_size == exp.byte_size);
    CHECK(out->memory_pool == exp.memory_pool);
    CHECK(out->memory_pool_generation == exp.memory_pool_generation);
    CHECK(out->entry_count == exp.entry_count);
    CHECK(memcmp(out, &exp, sizeof exp) == 0);
    end_submission(token);
}

static void test_descriptor_pools(void) {
    reset_objtab();
    MemoryPoolRec memory;
    memset(&memory, 0, sizeof memory);
    memory.storage = 0x700000u;
    memory.size = 0x10000u;
    memory.gpu_address = 0x420000000ull;
    memory.block_linear_address = 0x42010000ull;
    memory.flags = 0x21u;
    const uint64_t mem_gen = put_record(0x10000, NVN_OBJ_MEMORY_POOL, &memory, sizeof memory);

    DescriptorPoolRec tex_pool = {.memory_pool = 0x10000u, .offset = 0x400u, .count = 0x20u,
                                  .memory_pool_generation = (uint32_t)mem_gen};
    const uint64_t tex_gen = put_record(0x10100, NVN_OBJ_TEXTURE_POOL, &tex_pool, sizeof tex_pool);
    DescriptorPoolRec samp_pool = {.memory_pool = 0x10000u, .offset = 0x800u, .count = 0x10u,
                                   .memory_pool_generation = (uint32_t)mem_gen};
    const uint64_t samp_gen = put_record(0x10200, NVN_OBJ_SAMPLER_POOL, &samp_pool, sizeof samp_pool);
    DescriptorPoolRec orphan_pool = {.memory_pool = 0x1F000u, .offset = 0u, .count = 1u,
                                     .memory_pool_generation = 1u};
    const uint64_t orphan_gen = put_record(0x10300, NVN_OBJ_TEXTURE_POOL, &orphan_pool, sizeof orphan_pool);

    const uint64_t addrs[3] = {0x10100, 0x10200, 0x10300};
    const uint64_t gens[3] = {tex_gen, samp_gen, orphan_gen};
    const uint64_t token = find_batch(addrs, gens, 3);
    check_found(0);
    check_found(1);
    check_refused(2);
    CHECK(hook_descs[0].kind == ASAGIRI_OBJECT_POOL);
    CHECK(hook_descs[1].kind == ASAGIRI_OBJECT_POOL);
    CHECK(hook_descs[0].data_size == sizeof(asagiri_pool_desc));
    CHECK(hook_descs[1].data_size == sizeof(asagiri_pool_desc));

    asagiri_pool_desc exp;
    memset(&exp, 0, sizeof exp);
    exp.size = 64u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.pool_kind = 1u;
    exp.flags = 0u;
    exp.gpu_address = 0x420000400ull;
    exp.block_linear_address = 0u;
    exp.storage_address = 0u;
    exp.byte_size = 0x20u * 32u;
    exp.memory_pool = 0x10000u;
    exp.memory_pool_generation = (uint32_t)mem_gen;
    exp.entry_count = 0x20u;
    const asagiri_pool_desc* tex = hook_descs[0].data;
    CHECK(tex->size == exp.size);
    CHECK(tex->version == exp.version);
    CHECK(tex->pool_kind == exp.pool_kind);
    CHECK(tex->flags == exp.flags);
    CHECK(tex->gpu_address == exp.gpu_address);
    CHECK(tex->block_linear_address == exp.block_linear_address);
    CHECK(tex->storage_address == exp.storage_address);
    CHECK(tex->byte_size == exp.byte_size);
    CHECK(tex->memory_pool == exp.memory_pool);
    CHECK(tex->memory_pool_generation == exp.memory_pool_generation);
    CHECK(tex->entry_count == exp.entry_count);
    CHECK(memcmp(tex, &exp, sizeof exp) == 0);

    memset(&exp, 0, sizeof exp);
    exp.size = 64u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.pool_kind = 2u;
    exp.gpu_address = 0x420000800ull;
    exp.byte_size = 0x10u * 32u;
    exp.memory_pool = 0x10000u;
    exp.memory_pool_generation = (uint32_t)mem_gen;
    exp.entry_count = 0x10u;
    const asagiri_pool_desc* samp = hook_descs[1].data;
    CHECK(samp->pool_kind == exp.pool_kind);
    CHECK(samp->flags == exp.flags);
    CHECK(samp->gpu_address == exp.gpu_address);
    CHECK(samp->block_linear_address == exp.block_linear_address);
    CHECK(samp->storage_address == exp.storage_address);
    CHECK(samp->byte_size == exp.byte_size);
    CHECK(samp->memory_pool == exp.memory_pool);
    CHECK(samp->memory_pool_generation == exp.memory_pool_generation);
    CHECK(samp->entry_count == exp.entry_count);
    CHECK(memcmp(samp, &exp, sizeof exp) == 0);
    end_submission(token);
    CHECK(nvn_objtab_native_finalize(&g_objtab, addrs[0], NVN_OBJ_TEXTURE_POOL));
    CHECK(nvn_objtab_native_finalize(&g_objtab, addrs[1], NVN_OBJ_SAMPLER_POOL));
    const uint64_t finalized = find_batch(addrs, gens, 2);
    check_refused(0);
    check_refused(1);
    end_submission(finalized);
}

/* ------------------------------------------------------------ program descriptors */
static void test_program(void) {
    reset_objtab();
    ProgramRec graphics;
    memset(&graphics, 0, sizeof graphics);
    graphics.device = 0xABCD0000ull;
    graphics.set_ns = 0x1122334455667788ull;
    graphics.device_generation = 0x7u;
    /* vertex is NVN stage 0 (bit 0) and fragment is NVN stage 1 (bit 1): mask = 1 | 2 = 3 */
    graphics.stage_mask = (1u << 0) | (1u << 1);
    graphics.stage[0].code_offset = 0x123456u;
    graphics.stage[0].cb_offset = 0x12345u;
    graphics.stage[1].code_offset = 0x654321u;
    graphics.stage[1].cb_offset = 0x54321u;
    graphics.stage[2].code_offset = 0xDEADu; /* stage 2 is absent from the mask */
    graphics.stage[2].cb_offset = 0xBEEFu;
    const uint64_t graphics_gen = put_record(0x11000, NVN_OBJ_PROGRAM, &graphics, sizeof graphics);

    ProgramRec compute;
    memset(&compute, 0, sizeof compute);
    compute.device = 0x8000u;
    compute.set_ns = 0x99u;
    compute.device_generation = 0x5u;
    compute.stage_mask = (1u << 5); /* compute is NVN stage 5 (bit 5) */
    compute.stage[5].code_offset = 0x8000u;
    compute.stage[5].cb_offset = 0x9000u;
    compute.compute_block[0] = 8u;
    compute.compute_block[1] = 4u;
    compute.compute_block[2] = 2u;
    compute.compute_shared_bytes = 0x100u;
    const uint64_t compute_gen = put_record(0x11100, NVN_OBJ_PROGRAM, &compute, sizeof compute);

    const uint64_t addrs[2] = {0x11000, 0x11100};
    const uint64_t gens[2] = {graphics_gen, compute_gen};
    const uint64_t token = find_batch(addrs, gens, 2);
    check_found(0);
    check_found(1);
    CHECK(hook_descs[0].kind == ASAGIRI_OBJECT_PROGRAM);
    CHECK(hook_descs[1].kind == ASAGIRI_OBJECT_PROGRAM);
    CHECK(hook_descs[0].data_size == sizeof(asagiri_program_desc));
    CHECK(hook_descs[1].data_size == sizeof(asagiri_program_desc));

    asagiri_program_desc exp;
    memset(&exp, 0, sizeof exp);
    exp.size = 104u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.device = 0xABCD0000ull;
    exp.set_ns = 0x1122334455667788ull;
    exp.device_generation = 0x7u;
    exp.stage_mask = 3u;
    exp.shader_base = 0x400000000ull;
    exp.stage_code_offset[0] = 0x123456u;
    exp.stage_code_offset[1] = 0x654321u;
    exp.stage_cb_offset[0] = 0x12345u;
    exp.stage_cb_offset[1] = 0x54321u;
    const asagiri_program_desc* gfx = hook_descs[0].data;
    CHECK(gfx->size == exp.size);
    CHECK(gfx->version == exp.version);
    CHECK(gfx->device == exp.device);
    CHECK(gfx->set_ns == exp.set_ns);
    CHECK(gfx->device_generation == exp.device_generation);
    CHECK(gfx->stage_mask == exp.stage_mask);
    CHECK(gfx->shader_base == exp.shader_base);
    for (int i = 0; i < 6; i++) CHECK(gfx->stage_code_offset[i] == exp.stage_code_offset[i]);
    for (int i = 0; i < 6; i++) CHECK(gfx->stage_cb_offset[i] == exp.stage_cb_offset[i]);
    for (int i = 0; i < 3; i++) CHECK(gfx->compute_block[i] == 0u);
    CHECK(gfx->compute_shared_bytes == 0u);
    CHECK(memcmp(gfx, &exp, sizeof exp) == 0);

    memset(&exp, 0, sizeof exp);
    exp.size = 104u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.device = 0x8000u;
    exp.set_ns = 0x99u;
    exp.device_generation = 0x5u;
    exp.stage_mask = 32u;
    exp.shader_base = 0x400000000ull;
    exp.stage_code_offset[5] = 0x8000u;
    exp.stage_cb_offset[5] = 0x9000u;
    exp.compute_block[0] = 8u;
    exp.compute_block[1] = 4u;
    exp.compute_block[2] = 2u;
    exp.compute_shared_bytes = 0x100u;
    const asagiri_program_desc* cs = hook_descs[1].data;
    CHECK(cs->size == exp.size);
    CHECK(cs->version == exp.version);
    CHECK(cs->device == exp.device);
    CHECK(cs->set_ns == exp.set_ns);
    CHECK(cs->device_generation == exp.device_generation);
    CHECK(cs->stage_mask == exp.stage_mask);
    CHECK(cs->shader_base == exp.shader_base);
    for (int i = 0; i < 6; i++) CHECK(cs->stage_code_offset[i] == exp.stage_code_offset[i]);
    for (int i = 0; i < 6; i++) CHECK(cs->stage_cb_offset[i] == exp.stage_cb_offset[i]);
    for (int i = 0; i < 3; i++) CHECK(cs->compute_block[i] == exp.compute_block[i]);
    CHECK(cs->compute_shared_bytes == exp.compute_shared_bytes);
    CHECK(memcmp(cs, &exp, sizeof exp) == 0);
    end_submission(token);
}

/* ------------------------------------------------------------ event descriptor */
static void test_event(void) {
    reset_objtab();
    MemoryPoolRec memory;
    memset(&memory, 0, sizeof memory);
    memory.storage = 0x700000u;
    memory.size = 0x1000u;
    memory.gpu_address = 0x420000000ull;
    memory.flags = 0u;
    const uint64_t mem_gen = put_record(0x12000, NVN_OBJ_MEMORY_POOL, &memory, sizeof memory);
    (void)mem_gen;
    /* flags bit 0 is NVN_POOL_CPU_NO_ACCESS: no CPU address for this pool. */
    MemoryPoolRec no_cpu;
    memset(&no_cpu, 0, sizeof no_cpu);
    no_cpu.storage = 0x710000u;
    no_cpu.size = 0x1000u;
    no_cpu.gpu_address = 0x421000000ull;
    no_cpu.flags = NVN_POOL_CPU_NO_ACCESS;
    const uint64_t no_cpu_gen = put_record(0x12100, NVN_OBJ_MEMORY_POOL, &no_cpu, sizeof no_cpu);
    (void)no_cpu_gen;

    EventRec event = {.pool = 0x12000u, .offset = 0x80u, .pool_generation = (uint32_t)mem_gen};
    const uint64_t event_gen = put_record(0x12200, NVN_OBJ_EVENT, &event, sizeof event);
    EventRec event_nocpu = {.pool = 0x12100u, .offset = 0x40u};
    const uint64_t event_nocpu_gen = put_record(0x12300, NVN_OBJ_EVENT, &event_nocpu, sizeof event_nocpu);
    EventRec event_bad = {.pool = 0x12000u, .offset = 0x2000u};
    const uint64_t event_bad_gen = put_record(0x12400, NVN_OBJ_EVENT, &event_bad, sizeof event_bad);

    const uint64_t addrs[3] = {0x12200, 0x12300, 0x12400};
    const uint64_t gens[3] = {event_gen, event_nocpu_gen, event_bad_gen};
    const int before = shared_calls;
    const uint64_t token = find_batch(addrs, gens, 3);
    CHECK(shared_calls == before + 3);
    for (int i = 0; i < 3; i++) {
        check_found(i);
        CHECK(hook_descs[i].kind == ASAGIRI_OBJECT_EVENT);
        CHECK(hook_descs[i].data_size == sizeof(asagiri_event_desc));
    }

    asagiri_event_desc exp;
    memset(&exp, 0, sizeof exp);
    exp.size = 40u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.pool = 0x12000u;
    exp.offset = 0x80u;
    exp.gpu_address = 0x420000080ull;
    exp.cpu_address = 0x700080u;
    const asagiri_event_desc* out = hook_descs[0].data;
    CHECK(out->size == exp.size);
    CHECK(out->version == exp.version);
    CHECK(out->pool == exp.pool);
    CHECK(out->offset == exp.offset);
    CHECK(out->gpu_address == exp.gpu_address);
    CHECK(out->cpu_address == exp.cpu_address);
    CHECK(memcmp(out, &exp, sizeof exp) == 0);

    memset(&exp, 0, sizeof exp);
    exp.size = 40u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.pool = 0x12100u;
    exp.offset = 0x40u;
    exp.gpu_address = 0x421000040ull;
    exp.cpu_address = 0u;
    const asagiri_event_desc* nocpu = hook_descs[1].data;
    CHECK(nocpu->gpu_address == exp.gpu_address);
    CHECK(nocpu->cpu_address == exp.cpu_address);
    CHECK(memcmp(nocpu, &exp, sizeof exp) == 0);

    memset(&exp, 0, sizeof exp);
    exp.size = 40u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.pool = 0x12000u;
    exp.offset = 0x2000u;
    const asagiri_event_desc* bad = hook_descs[2].data;
    CHECK(bad->gpu_address == 0u);
    CHECK(bad->cpu_address == 0u);
    CHECK(memcmp(bad, &exp, sizeof exp) == 0);
    end_submission(token);
    CHECK(put_record(0x12000, NVN_OBJ_MEMORY_POOL, &memory, sizeof memory) != mem_gen);
    const uint64_t next = find_batch(addrs, gens, 1);
    check_found(0);
    out = hook_descs[0].data;
    CHECK(!out->gpu_address && !out->cpu_address);
    end_submission(next);

    retire_on_unlock = 1;
    find_batch(addrs, gens, 1);
    CHECK(!retire_on_unlock && !hook_results[0] && !g_asagiri_in_flight);
    retire_on_growth = 1;
    find_batch(addrs, gens, 1);
    CHECK(!retire_on_growth && !hook_results[0] && !g_asagiri_in_flight);
    CHECK(hook_log_after[0] > hook_log_before[0]);
}

/* ------------------------------------------------------------ sync descriptor */
static void test_sync(void) {
    reset_objtab();
    SyncRec sync;
    memset(&sync, 0, sizeof sync);
    sync.device = 0x123456789ull;
    sync.state = NVN_SYNC_PENDING;
    sync.syncpoint = 0x2Au;
    sync.value = 0x11223344u;
    sync.serial = 0x55u;
    const uint64_t gen = put_record(0x13000, NVN_OBJ_SYNC, &sync, sizeof sync);

    const uint64_t addrs[1] = {0x13000};
    const uint64_t gens[1] = {gen};
    const uint64_t token = find_batch(addrs, gens, 1);
    check_found(0);
    CHECK(hook_descs[0].kind == ASAGIRI_OBJECT_SYNC);
    CHECK(hook_descs[0].data_size == sizeof(asagiri_sync_desc));
    const asagiri_sync_desc* out = hook_descs[0].data;

    asagiri_sync_desc exp;
    memset(&exp, 0, sizeof exp);
    exp.size = 32u;
    exp.version = ASAGIRI_INTERFACE_VERSION;
    exp.device = 0x123456789ull;
    exp.state = 3u; /* NVN_SYNC_PENDING */
    exp.syncpoint = 0x2Au;
    exp.value = 0x11223344u;
    exp.serial = 0x55u;
    CHECK(out->size == exp.size);
    CHECK(out->version == exp.version);
    CHECK(out->device == exp.device);
    CHECK(out->state == exp.state);
    CHECK(out->syncpoint == exp.syncpoint);
    CHECK(out->value == exp.value);
    CHECK(out->serial == exp.serial);
    CHECK(memcmp(out, &exp, sizeof exp) == 0);
    end_submission(token);
}

/* ------------------------------------------------------------ per-submission descriptor storage */
static void test_storage(void) {
    reset_objtab();
    NvnTexture texture;
    memset(&texture, 0, sizeof texture);
    texture.address = 0x420000040ull;
    const uint64_t tex_gen = put_record(0x14000, NVN_OBJ_TEXTURE, &texture, sizeof texture);
    SyncRec sync;
    memset(&sync, 0, sizeof sync);
    sync.device = 0x777ull;
    const uint64_t sync_gen = put_record(0x14100, NVN_OBJ_SYNC, &sync, sizeof sync);

    const uint64_t addrs[3] = {0x14000, 0x14100, 0x14000};
    const uint64_t gens[3] = {tex_gen, sync_gen, tex_gen};
    const uint64_t token = find_batch(addrs, gens, 3);
    for (int i = 0; i < 3; i++) check_found(i);
    CHECK(hook_descs[0].data != hook_descs[1].data);
    CHECK(hook_descs[0].data != hook_descs[2].data);
    CHECK(hook_descs[1].data != hook_descs[2].data);
    const asagiri_sync_desc* sync_out = hook_descs[1].data;
    CHECK(sync_out->device == 0x777ull && sync_out->size == 32u && sync_out->version == ASAGIRI_INTERFACE_VERSION);

    AsagiriInFlight* entry = g_asagiri_in_flight;
    CHECK(entry != NULL);
    AsagiriArenaChunk* chunk = entry->arena;
    CHECK(chunk && !chunk->next);
    CHECK(find_allocations[0] == 1 && !find_allocations[1] && !find_allocations[2]);
    for (int i = 0; i < 3; i++) {
        const uintptr_t offset = (uintptr_t)hook_descs[i].data - (uintptr_t)chunk->data;
        CHECK(!(offset & 7u) && offset <= chunk->used - hook_descs[i].data_size);
    }
    const asagiri_texture_desc expected = *(const asagiri_texture_desc*)hook_descs[0].data;
    freed_reset();
    end_submission(token);
    CHECK(was_freed(chunk));

    uint64_t addresses[TEST_FIND_MAX], generations[TEST_FIND_MAX];
    for (int i = 0; i < TEST_FIND_MAX; i++) {
        addresses[i] = addrs[0];
        generations[i] = tex_gen;
    }
    const uint64_t many = find_batch(addresses, generations, TEST_FIND_MAX);
    AsagiriArenaChunk* head = g_asagiri_in_flight->arena;
    AsagiriArenaChunk* first = head->next;
    CHECK(first && !first->next && !allocations_under_lock);
    for (int i = 0; i < TEST_FIND_MAX; i++) {
        check_found(i);
        CHECK(find_allocations[i] == (i == 0 || i == 34));
        CHECK(!memcmp(hook_descs[i].data, &expected, sizeof expected));
    }
    freed_reset();
    end_submission(many);
    CHECK(was_freed(first) && was_freed(head));

    const int log_before = mock_log_calls;
    asagiri_object_desc desc;
    memset(&desc, 0xAB, sizeof desc);
    const asagiri_object_desc before = desc;
    CHECK(!mock_info.callbacks.object_find(NULL, 0x14000, tex_gen, &desc));
    CHECK(memcmp(&desc, &before, sizeof desc) == 0);
    CHECK(mock_log_calls == log_before + 1);
    CHECK(mock_objs_lock_depth == 0);
}

static uint32_t test_rd32(const void* base, size_t offset) {
    uint32_t v;
    memcpy(&v, (const uint8_t*)base + offset, sizeof v);
    return v;
}

static int test_valid_descriptor_type(uint32_t type) {
    switch (type) {
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
        return 1;
    default:
        return 0;
    }
}

static void check_shader_refused(uint64_t addr, uint64_t gen, uint32_t stage, asagiri_result expected) {
    asagiri_shader out;
    memset(&out, 0xAB, sizeof out);
    const asagiri_shader before = out;
    const int log_before = mock_log_calls;
    const asagiri_result got = mock_info.callbacks.shader_get(NULL, addr, gen, stage, &out);
    CHECK(got == expected);
    CHECK(mock_log_calls == log_before + 1);
    CHECK(memcmp(&out, &before, sizeof out) == 0);
    CHECK(mock_objs_lock_depth == 0);
    CHECK(mock_inflight_lock_depth == 0);
}

/* ------------------------------------------------------------ shader_get refusals */
static void test_shader_get_refusals(void) {
    reset_objtab();
    reset_shader_mock();
    ProgramRec program;
    memset(&program, 0, sizeof program);
    program.stage_mask = 1u << NVN_PROGRAM_STAGE_VERTEX;
    program.stage[NVN_PROGRAM_STAGE_VERTEX].code_offset = 0x1234u;
    const uint64_t gen = put_record(0x15000, NVN_OBJ_PROGRAM, &program, sizeof program);

    const int log_before = mock_log_calls;
    CHECK(mock_info.callbacks.shader_get(NULL, 0x15000, gen, 0, NULL) == ASAGIRI_RESULT_INVALID_ARGUMENT);
    CHECK(mock_log_calls == log_before + 1);
    check_shader_refused(0x15000, gen, NVN_PROGRAM_STAGES, ASAGIRI_RESULT_INVALID_ARGUMENT);
    check_shader_refused(0x15000, 0u, 0, ASAGIRI_RESULT_INVALID_ARGUMENT);
    check_shader_refused(0x15000, (uint64_t)UINT32_MAX + 1ull, 0, ASAGIRI_RESULT_INVALID_ARGUMENT);
    check_shader_refused(0x15000, gen + 1u, 0, ASAGIRI_RESULT_INVALID_ARGUMENT);
    check_shader_refused(0xDEADBEEFull, gen, 0, ASAGIRI_RESULT_UNSUPPORTED);
    check_shader_refused(0x15000, gen, NVN_PROGRAM_STAGE_FRAGMENT, ASAGIRI_RESULT_UNSUPPORTED);

    SyncRec sync;
    memset(&sync, 0, sizeof sync);
    const uint64_t sync_gen = put_record(0x15100, NVN_OBJ_SYNC, &sync, sizeof sync);
    check_shader_refused(0x15100, sync_gen, 0, ASAGIRI_RESULT_UNSUPPORTED);

    CHECK(mock_shader_translate_calls == 0);
    CHECK(mock_shader_code_calls == 0);

    mock_shader_translate_mode = 1;
    check_shader_refused(0x15000, gen, NVN_PROGRAM_STAGE_VERTEX, ASAGIRI_RESULT_UNSUPPORTED);
    CHECK(mock_shader_translate_calls == 1);
    CHECK(mock_shader_code_calls == 1);
    CHECK(mock_shader_code_gva == 0x400000000ull + 0x1234u);
    CHECK(mock_shader_code_size == 0x20000u);

    mock_shader_translate_mode = 2;
    freed_reset();
    check_shader_refused(0x15000, gen, NVN_PROGRAM_STAGE_VERTEX, ASAGIRI_RESULT_UNSUPPORTED);
    CHECK(mock_shader_translate_calls == 2);
    CHECK(mock_shader_translate_last_spv != NULL);
    CHECK(was_freed(mock_shader_translate_last_spv));
    CHECK(asagiri_shader_cache_count() == 0);
}

/* ------------------------------------------------------------ shader_get layout and cache */
static void test_shader_get_layout(void) {
    reset_objtab();
    reset_shader_mock();
    ProgramRec program;
    memset(&program, 0, sizeof program);
    program.stage_mask = 1u << NVN_PROGRAM_STAGE_VERTEX;
    program.stage[NVN_PROGRAM_STAGE_VERTEX].code_offset = 0x2A000u;
    const uint64_t gen = put_record(0x16000, NVN_OBJ_PROGRAM, &program, sizeof program);

    mock_shader_translate_out.cbuf_mask = (1u << 0) | (1u << 3);
    mock_shader_translate_out.cbuf_max[0] = 0x40u;
    mock_shader_translate_out.cbuf_max[3] = 0x1234u;
    mock_shader_translate_out.ngbuf = 2;
    mock_shader_translate_out.gbuf_cbuf_off[0] = 0x110u;
    mock_shader_translate_out.gbuf_cbuf_off[1] = (5u << 16) | 0x40u;
    mock_shader_translate_out.gbuf_wmask = 2u;
    mock_shader_translate_out.ntex = 2;
    mock_shader_translate_out.tex[0] = (ShTex){.cbuf_off = 0x30u,
                                               .type = 1u,
                                               .array = 0u,
                                               .shadow = 0u,
                                               .bindless = 1u,
                                               .bl_cbuf = 2u,
                                               .bl2 = 1u,
                                               .bl2_cbuf = 7u,
                                               .flags = 0u,
                                               .bl2_off = 0x12u};
    mock_shader_translate_out.tex[1] = (ShTex){.cbuf_off = 0x55u,
                                               .type = 2u,
                                               .array = 1u,
                                               .shadow = 1u,
                                               .bindless = 0u,
                                               .bl_cbuf = 0u,
                                               .bl2 = 0u,
                                               .bl2_cbuf = 0u,
                                               .flags = SNX_TEX_INDEXED,
                                               .bl2_off = 0u};
    mock_shader_translate_out.nimg = 2;
    mock_shader_translate_out.img[0].cbuf_off = 0x22u;
    mock_shader_translate_out.img[0].type = 0u;
    mock_shader_translate_out.img[0].bindless = 1u;
    mock_shader_translate_out.img[0].bl_cbuf = 4u;
    mock_shader_translate_out.img[0].kind = 1u;
    mock_shader_translate_out.img[1].cbuf_off = 0x33u;
    mock_shader_translate_out.img[1].type = 1u;
    mock_shader_translate_out.img[1].bindless = 0u;
    mock_shader_translate_out.img[1].bl_cbuf = 0u;
    mock_shader_translate_out.img[1].kind = 2u;
    mock_shader_translate_out.in_mask = 0x5u;
    mock_shader_translate_out.out_mask = 0x3u;

    asagiri_shader shader;
    memset(&shader, 0xAB, sizeof shader);
    const int log_before = mock_log_calls;
    CHECK(mock_info.callbacks.shader_get(NULL, 0x16000, gen, NVN_PROGRAM_STAGE_VERTEX, &shader) ==
          ASAGIRI_RESULT_OK);
    CHECK(mock_log_calls == log_before);
    CHECK(mock_shader_translate_calls == 1);
    CHECK(mock_shader_code_calls == 1);
    CHECK(mock_shader_code_gva == 0x400000000ull + 0x2A000u);
    CHECK(mock_shader_code_size == 0x20000u);
    CHECK(mock_shader_translate_stage == ST_VS);
    CHECK(mock_shader_translate_in.attr_int_mask == 0u);
    CHECK(mock_shader_translate_in.attr_sint_mask == 0u);
    CHECK(mock_shader_translate_in.stage_key.clip_enable == 0u);
    CHECK(mock_shader_translate_in.tex_int_mask == 0u);
    CHECK(mock_shader_translate_in.rt_int_mask == 0u);
    CHECK(mock_shader_translate_in.xfb.count[0] == 0u);
    CHECK(shader.size == (uint32_t)sizeof shader);
    CHECK(shader.version == ASAGIRI_INTERFACE_VERSION);
    CHECK(shader.spirv_words != NULL);
    CHECK(shader.spirv_word_count == 7u);
    CHECK(shader.binding_layout != NULL);
    CHECK(shader.binding_layout_size == 416u);
    const uint8_t* bytes = shader.binding_layout;
    CHECK(test_rd32(bytes, 0) == 32u);
    CHECK(test_rd32(bytes, 4) == ASAGIRI_INTERFACE_VERSION);
    CHECK(test_rd32(bytes, 8) == NVN_PROGRAM_STAGE_VERTEX);
    CHECK(test_rd32(bytes, 12) == 0u);
    CHECK(test_rd32(bytes, 16) == 12u);
    CHECK(test_rd32(bytes, 20) == 32u);
    CHECK(test_rd32(bytes, 24) == 0x5u);
    CHECK(test_rd32(bytes, 28) == 0x3u);
    static const uint32_t expected[12][8] = {
        {0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, 0u, 0u, 0x40u, 0u, 0u},
        {3u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, 0u, 3u, 0x1234u, 0u, 0u},
        {18u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, 1u, 0u, 0x110u, 1u, 0u},
        {19u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, 1u, 5u, 0x40u, 0u, 1u},
        {34u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, 2u, 2u, 0x30u, 7u, 0x310012u},
        {98u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, 3u, 4u, 0x22u, 0u, 0x14u},
        {108u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, 4u, 0u, 0u, 0u, 0u},
        {110u, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1u, 3u, 0u, 0x33u, 0u, 0x121u},
        {117u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 256u, 2u, 0u, 0x55u, 0u, 0x040E0000u},
        {118u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, 4u, 0u, 0u, 0u, 0u},
        {119u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 256u, 4u, 0u, 0u, 0u, 0u},
        {120u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, 4u, 0u, 0u, 0u, 0u},
    };
    for (uint32_t i = 0; i < 12u; i++) {
        const size_t at = 32u + (size_t)i * 32u;
        for (uint32_t f = 0; f < 8u; f++) CHECK(test_rd32(bytes, at + (size_t)f * 4u) == expected[i][f]);
        CHECK(test_valid_descriptor_type(test_rd32(bytes, at + 4u)));
    }

    const uint32_t* words = shader.spirv_words;
    const void* layout = shader.binding_layout;
    const uint32_t first_word = words[0];
    asagiri_shader again;
    memset(&again, 0, sizeof again);
    CHECK(mock_info.callbacks.shader_get(NULL, 0x16000, gen, NVN_PROGRAM_STAGE_VERTEX, &again) ==
          ASAGIRI_RESULT_OK);
    CHECK(again.spirv_words == words);
    CHECK(again.binding_layout == layout);
    CHECK(again.spirv_word_count == 7u);
    CHECK(mock_shader_translate_calls == 1);

    const void* spv0 = mock_shader_translate_last_spv;
    freed_reset();
    nvn_asagiri_shader_cache_remove(0x16000);
    CHECK(was_freed(spv0));
    CHECK(was_freed(layout));
    asagiri_shader fresh;
    memset(&fresh, 0, sizeof fresh);
    CHECK(mock_info.callbacks.shader_get(NULL, 0x16000, gen, NVN_PROGRAM_STAGE_VERTEX, &fresh) ==
          ASAGIRI_RESULT_OK);
    CHECK(mock_shader_translate_calls == 2);
    CHECK(fresh.spirv_words != NULL);
    CHECK(fresh.binding_layout != NULL);
    CHECK(fresh.spirv_words[0] != first_word);
    CHECK(fresh.binding_layout_size == 416u);
    CHECK(fresh.spirv_word_count == 7u);
    nvn_asagiri_shader_cache_remove(0x16000);
}

/* The vertex header can be overwritten immediately after SetShaders. Its validated
   packets follow a variable number of graphics words, even when an FS is bound. */
static void test_shader_get_xfb(void) {
    reset_objtab();
    reset_shader_mock();
    const uint64_t addr = 0x16700;
    const uint32_t vs = NVN_PROGRAM_STAGE_VERTEX, fs = NVN_PROGRAM_STAGE_FRAGMENT;
    const int device_xfb = g_vk.has_xfb;
    ProgramRec program = {.stage_mask = (1u << vs) | (1u << fs), .shader_revision = 1};
    program.stage[vs].header = 0x1234000;
    program.stage[vs].code_offset = 0x8000;
    program.stage[fs].code_offset = 0x9000;
    uint8_t blob[NVN_PROGRAM_XFB_BLOB_BYTES] = {0};
    blob[0x610] = 1;
    for (unsigned i = 0; i < 3; i++) {
        blob[i * 0x80] = (uint8_t)(32 + i);
        blob[0x400 + i * 0x80] = i ? 1 : 3;
        blob[0x600 + i * 2] = i ? 4 : 12;
        blob[0x60c + i] = 1;
    }
    const uint32_t prefix = NVN_PROGRAM_VERTEX_WORDS + NVN_PROGRAM_FRAGMENT_WORDS;
    uint32_t count = 0;
    const char* reason = NULL;
    CHECK(nvn_program_xfb_words(blob, program.words + prefix, NVN_PROGRAM_WORDS_MAX - prefix, &count, &reason));
    CHECK(!reason && count == 22);
    program.word_count = prefix + count;
    program.xfb_word_count = (uint8_t)count;
    const uint64_t gen = put_record(addr, NVN_OBJ_PROGRAM, &program, sizeof program);
    memset(blob, 0, sizeof blob);
    g_vk.has_xfb = 0;
    check_shader_refused(addr, gen, vs, ASAGIRI_RESULT_UNSUPPORTED);
    CHECK(!mock_shader_translate_calls);
    g_vk.has_xfb = 1;
    const ShXfb expected = {.count = {3, 1, 1}, .stride = {12, 4, 4}, .layout = {{32, 33, 34}, {36}, {40}}};
    const ShXfb empty = {0};
    asagiri_shader first, again;
    CHECK(mock_info.callbacks.shader_get(NULL, addr, gen, vs, &first) == ASAGIRI_RESULT_OK);
    CHECK(!memcmp(&mock_shader_translate_in.xfb, &expected, sizeof expected));
    CHECK(!mock_shader_translate_in.stage_key.clip_enable && !mock_shader_translate_in.attr_int_mask);
    CHECK(mock_info.callbacks.shader_get(NULL, addr, gen, fs, &again) == ASAGIRI_RESULT_OK);
    CHECK(!memcmp(&mock_shader_translate_in.xfb, &empty, sizeof empty));
    CHECK(mock_info.callbacks.shader_get(NULL, addr, gen, vs, &again) == ASAGIRI_RESULT_OK);
    CHECK(first.spirv_words == again.spirv_words && mock_shader_translate_calls == 2);
    nvn_asagiri_shader_cache_remove(addr);

    ProgramRec* live = nvn_objtab_find(&g_objtab, addr)->data;
    live->xfb_word_count--;
    check_shader_refused(addr, gen, vs, ASAGIRI_RESULT_UNSUPPORTED);
    live->xfb_word_count++;
    live->word_count = NVN_PROGRAM_WORDS_MAX + 1u;
    check_shader_refused(addr, gen, vs, ASAGIRI_RESULT_UNSUPPORTED);
    live->word_count = program.word_count;
    live->words[prefix + 4] = 0x20210a00; /* 33 packed words exceed the 128 slots */
    check_shader_refused(addr, gen, vs, ASAGIRI_RESULT_UNSUPPORTED);
    CHECK(mock_shader_translate_calls == 2);

    /* SetShaders can replace the same generation and leave the previous tail in memory. */
    live->shader_revision++;
    live->word_count = NVN_PROGRAM_VERTEX_WORDS;
    live->xfb_word_count = 0;
    live->stage_mask = 1u << vs;
    CHECK(mock_info.callbacks.shader_get(NULL, addr, gen, vs, &again) == ASAGIRI_RESULT_OK);
    CHECK(mock_shader_translate_calls == 3 && !memcmp(&mock_shader_translate_in.xfb, &empty, sizeof empty));
    nvn_asagiri_shader_cache_remove(addr);
    g_vk.has_xfb = device_xfb;
}

/* ------------------------------------------------------------ shader_get compute and fragment stages */
static uint64_t put_all_stages(void) {
    reset_objtab();
    reset_shader_mock();
    ProgramRec program = {.stage_mask = 63, .early_fragment_tests = 1};
    for (unsigned i = 0; i < 6; i++) program.stage[i].code_offset = 0x1000 * (1 + i);
    /* A zero relative offset binds the first byte of the shader region. */
    program.stage[NVN_PROGRAM_STAGE_VERTEX].cb_offset = 0;
    program.stage[NVN_PROGRAM_STAGE_FRAGMENT].cb_offset = 0x100;
    program.stage[NVN_PROGRAM_STAGE_COMPUTE].cb_offset = 0x200;
    program.word_count = NVN_PROGRAM_COMPUTE_WORDS;
    program.words[2] = 1; /* compute CB1 spans 256 bytes including QMD padding */
    for (unsigned i = 2; i < 5; i++) program.stage[i].cb_offset = 0x10000;
    mock_base = NVN_SHADER_REGION_BASE;
    mock_size = sizeof mock_pool;
    memcpy(mock_pool + 16, (u8[]){0x21, 0x43, 0x65, 0x87}, 4);
    memcpy(mock_pool + 65532, (u8[]){0x78, 0x56, 0x34, 0x12}, 4);
    memcpy(mock_pool + 0x110, (u8[]){0x44, 0x33, 0x22, 0x11}, 4);
    memcpy(mock_pool + 0x210, (u8[]){0x88, 0x77, 0x66, 0x55}, 4);
    return put_record(0x15800, NVN_OBJ_PROGRAM, &program, sizeof program);
}

static void test_all_six_stages(void) {
    static const int stages[] = {ST_VS, ST_FS, ST_GS, ST_TCS, ST_TES, ST_CS};
    static const unsigned sets[] = {0, 1, 4, 2, 3, 0};
    const uint64_t gen = put_all_stages();
    probe_brx = 1;
    for (unsigned i = 0; i < 6; i++) {
        asagiri_shader shader = {0};
        CHECK(asagiri_cb_shader_get(NULL, 0x15800, gen, i, &shader) == ASAGIRI_RESULT_OK);
        CHECK(mock_shader_translate_stage == stages[i]);
        CHECK(mock_shader_translate_in.early_fragment_tests == (i == 1));
        CHECK(shader.binding_layout && test_rd32(shader.binding_layout, 12) == sets[i]);
        u32 value;
        CHECK(!asagiri_shader_cb_read(1, 16, &value));
    }
    check_shader_refused(0x15800, gen, 6, ASAGIRI_RESULT_INVALID_ARGUMENT);
    nvn_asagiri_shader_cache_remove(0x15800);
    mock_shader_translate_mode = 1;
    check_shader_refused(0x15800, gen, 0, ASAGIRI_RESULT_UNSUPPORTED);
    u32 value;
    CHECK(!asagiri_shader_cb_read(1, 16, &value));
    probe_brx = 0;
}

static void test_img_dim_and_texarray_shared_flag(void) {
    const unsigned dims[] = {0, 1, 3, 4, 5};
    ShaderInfo si = {.nimg = 5, .ntex = 2};
    asagiri_binding_entry entries[7] = {0};
    uint32_t count = 0;
    for (unsigned i = 0; i < 5; i++) {
        si.img[i].type = dims[i];
        si.img[i].kind = 2;
        si.img[i].bindless = 1;
    }
    asagiri_binding_add_img(&si, entries, &count);
    CHECK(count == 5);
    for (unsigned i = 0; i < 5; i++) {
        CHECK((entries[i].aux_flags & 63u) == (0x24u | (dims[i] & 3u)));
        CHECK(((entries[i].aux_flags & ASAGIRI_IMG_DIM_MASK) >> ASAGIRI_IMG_DIM_SHIFT) == dims[i]);
    }
    si.tex[0].flags = si.tex[1].flags = SNX_TEX_INDEXED;
    si.tex[1].cbuf_off = 8;
    asagiri_binding_add_tex(&si, entries, &count);
    CHECK(count == 7 && entries[5].binding == SNX_VKB_TEXARRAY && entries[6].binding == SNX_VKB_TEXARRAY);
    CHECK(!(entries[5].aux_flags & ASAGIRI_TEX_FLAG_SHARED_BINDING));
    CHECK(entries[6].aux_flags & ASAGIRI_TEX_FLAG_SHARED_BINDING);
    CHECK(entries[5].source_offset == 0 && entries[6].source_offset == 8);
}

#ifndef _WIN32
/* Force one drain while a submission is still live, then race completion and
   shader retirement against subsequent drains with the real mutexes. */
static void* lookup_loop(void* arg) {
    const uint64_t gen = *(const uint64_t*)arg;
    for (int i = 0; i < 128; i++) {
        CHECK(asagiri_cb_memory_find(NULL, mock_base, 8) == mock_pool);
        asagiri_shader shader = {0};
        CHECK(asagiri_cb_shader_get(NULL, 0x15800, gen, 0, &shader) == ASAGIRI_RESULT_OK);
        nvn_asagiri_shader_cache_remove(0x15800);
    }
    return NULL;
}

static void* submit_loop(void* arg) {
    (void)arg;
    const uint64_t handle = 0x1000;
    const NvnAsagiriSubmitReq req = {.handles = &handle, .count = 1};
    for (int i = 0; i < 512; i++) {
        mock_serialize_calls = 0;
        if (!nvn_asagiri_submit_frame_ex(&req)) abort();
        asagiri_cb_command_buffers_ready(NULL, mock_submission.sync_token, NULL, 0);
        if (!i) {
            while (!__atomic_load_n(&drained, __ATOMIC_ACQUIRE)) sched_yield();
        }
        retire_submission();
    }
    return NULL;
}

static void* drain_loop(void* arg) {
    (void)arg;
    while (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE)) sched_yield();
    const int before = mock_fences_waited;
    draining = 1;
    nvn_asagiri_drain_submitted();
    draining = 0;
    CHECK(mock_fences_waited == before + 1);
    __atomic_store_n(&drained, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < 1024; i++) nvn_asagiri_drain_submitted();
    return NULL;
}

static void test_concurrent_callbacks(void) {
    uint64_t gen = put_all_stages();
    const int waits = mock_fences_waited;
    concurrent = probe_brx = 1;
    pthread_t lookup, submit, drain;
    if (pthread_create(&submit, NULL, submit_loop, NULL) || pthread_create(&drain, NULL, drain_loop, NULL) ||
        pthread_create(&lookup, NULL, lookup_loop, &gen)) abort();
    CHECK(!pthread_join(submit, NULL));
    CHECK(!pthread_join(drain, NULL));
    CHECK(!pthread_join(lookup, NULL));
    concurrent = probe_brx = 0;
    mock_serialize_calls = 0;
    CHECK(mock_fences_waited > waits && mock_shader_translate_calls == 128);
    CHECK(!g_asagiri_in_flight && !g_asagiri_deferred_fences && !g_asagiri_retired_shaders);
}
#endif

static void test_compute_code(void) {
    reset_objtab();
    reset_shader_mock();
    ProgramRec program = {.stage_mask = 1u << NVN_PROGRAM_STAGE_COMPUTE};
    program.stage[NVN_PROGRAM_STAGE_COMPUTE].code_offset = 0x9000;
    mock_base = NVN_SHADER_REGION_BASE + 0x8f00;
    const unsigned sizes[] = {0x400, 0x400, 0x400, 0x78, 0x81, 0x10008, 0x400, 0x80, 0x200, 0x400};
    u8* first = NULL;
    for (unsigned i = 0; i < 10; i++) {
        mock_size = !i ? 0 : i == 6 ? 0x200 : sizeof mock_pool;
        memcpy(mock_pool, (u8[]){0x79, 0x56, 0x34, 0x12}, 4);
        if (i == 2) mock_pool[0] = 0;
        for (unsigned k = 0; k < 4; k++) mock_pool[4 + k] = (u8)(sizes[i] >> (8 * k));
        const u64 addr = 0x30000 + i * 0x100;
        const u64 gen = put_record(addr, NVN_OBJ_PROGRAM, &program, sizeof program);
        asagiri_shader shader = {0};
        CHECK(asagiri_cb_shader_get(NULL, addr, gen, 5, &shader) == ASAGIRI_RESULT_OK);
        CHECK(mock_shader_code_size == (i == 1 || i >= 7 ? sizes[i] : 0x10000));
        CHECK(g_asagiri_code_pool_count == 1);
        if (!i) first = g_asagiri_code_pool[0];
        CHECK(first && first == g_asagiri_code_pool[0]);
        memset(first, 0xff, 80);
        nvn_asagiri_shader_cache_remove(addr);
    }
    mock_size = 0;
}

static void test_shader_get_stage_mapping(void) {
    reset_objtab();
    reset_shader_mock();
    ProgramRec compute;
    memset(&compute, 0, sizeof compute);
    compute.stage_mask = 1u << NVN_PROGRAM_STAGE_COMPUTE;
    compute.stage[NVN_PROGRAM_STAGE_COMPUTE].code_offset = 0x8800u;
    compute.compute_block[0] = 4u;
    compute.compute_block[1] = 2u;
    compute.compute_block[2] = 1u;
    compute.compute_shared_bytes = 0x80u;
    const uint64_t compute_gen = put_record(0x16100, NVN_OBJ_PROGRAM, &compute, sizeof compute);

    mock_shader_translate_words = 3u;
    asagiri_shader cs;
    memset(&cs, 0, sizeof cs);
    CHECK(mock_info.callbacks.shader_get(NULL, 0x16100, compute_gen, NVN_PROGRAM_STAGE_COMPUTE, &cs) ==
          ASAGIRI_RESULT_OK);
    CHECK(mock_shader_translate_stage == ST_CS);
    CHECK(mock_shader_translate_in.cs_local[0] == 4u);
    CHECK(mock_shader_translate_in.cs_local[1] == 2u);
    CHECK(mock_shader_translate_in.cs_local[2] == 1u);
    CHECK(mock_shader_translate_in.shared_size == 0x80);
    CHECK(mock_shader_translate_in.attr_int_mask == 0u);
    CHECK(mock_shader_translate_in.tex_int_mask == 0u);
    CHECK(mock_shader_translate_in.rt_int_mask == 0u);
    CHECK(mock_shader_code_gva == 0x400000000ull + 0x8800u);
    CHECK(cs.spirv_word_count == 3u);
    CHECK(cs.binding_layout_size == 32u);
    CHECK(test_rd32(cs.binding_layout, 8) == NVN_PROGRAM_STAGE_COMPUTE);
    CHECK(test_rd32(cs.binding_layout, 12) == 0u);
    CHECK(test_rd32(cs.binding_layout, 16) == 0u);
    CHECK(test_rd32(cs.binding_layout, 20) == 32u);
    nvn_asagiri_shader_cache_remove(0x16100);

    reset_shader_mock();
    ProgramRec fragment;
    memset(&fragment, 0, sizeof fragment);
    fragment.stage_mask = (1u << NVN_PROGRAM_STAGE_FRAGMENT) | (1u << NVN_PROGRAM_STAGE_VERTEX);
    fragment.stage[NVN_PROGRAM_STAGE_VERTEX].code_offset = 0x9800u;
    fragment.stage[NVN_PROGRAM_STAGE_FRAGMENT].code_offset = 0x9900u;
    const uint64_t fragment_gen = put_record(0x16200, NVN_OBJ_PROGRAM, &fragment, sizeof fragment);
    mock_shader_translate_words = 3u;
    asagiri_shader fs;
    memset(&fs, 0, sizeof fs);
    CHECK(mock_info.callbacks.shader_get(NULL, 0x16200, fragment_gen, NVN_PROGRAM_STAGE_FRAGMENT, &fs) ==
          ASAGIRI_RESULT_OK);
    CHECK(mock_shader_translate_stage == ST_FS);
    CHECK(mock_shader_translate_in.attr_int_mask == 0u);
    CHECK(mock_shader_translate_in.tex_int_mask == 0u);
    CHECK(mock_shader_translate_in.rt_int_mask == 0u);
    CHECK(mock_shader_code_gva == 0x400000000ull + 0x9900u);
    CHECK(fs.binding_layout_size == 32u && test_rd32(fs.binding_layout, 16) == 0);
    nvn_asagiri_shader_cache_remove(0x16200);

    mock_shader_translate_mode = 3;
    mock_shader_translate_words = 9;
    asagiri_shader vs = {0};
    CHECK(mock_info.callbacks.shader_get(NULL, 0x16200, fragment_gen, NVN_PROGRAM_STAGE_VERTEX, &vs) ==
          ASAGIRI_RESULT_OK);
    CHECK(vs.binding_layout_size == 32u && test_rd32(vs.binding_layout, 16) == 0);
    CHECK(mock_info.callbacks.shader_get(NULL, 0x16200, fragment_gen, NVN_PROGRAM_STAGE_FRAGMENT, &fs) ==
          ASAGIRI_RESULT_OK);
    CHECK(fs.binding_layout_size == 64u);
    CHECK(test_rd32(fs.binding_layout, 8) == NVN_PROGRAM_STAGE_FRAGMENT);
    CHECK(test_rd32(fs.binding_layout, 12) == 1u);
    CHECK(test_rd32(fs.binding_layout, 16) == 1u);
    CHECK(test_rd32(fs.binding_layout, 20) == 32u);
    const uint8_t* rs_entry = (const uint8_t*)fs.binding_layout + 32u;
    CHECK(test_rd32(rs_entry, 0) == SNX_VKB_RS);
    CHECK(test_rd32(rs_entry, 4) == (uint32_t)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    CHECK(test_rd32(rs_entry, 8) == 1u);
    CHECK(test_rd32(rs_entry, 12) == 4u /* ASAGIRI_BINDING_AUX */);
    nvn_asagiri_shader_cache_remove(0x16200);
}

static void test_shader_table(void) {
    reset_objtab();
    reset_shader_mock();
    asagiri_shader_cache_clear();
    ProgramRec program = {.stage_mask = 1u << NVN_PROGRAM_STAGE_VERTEX};
    program.stage[NVN_PROGRAM_STAGE_VERTEX].code_offset = 0xAA00u;
    const uint64_t base = 0x20000;
    uint64_t gen[179];
    asagiri_shader out;
    g_perf_dyn_ubo = 3;
    g_perf_own_arena = 1;
    mock_shader_translate_out.cbuf_mask = 1u | (1u << 5) | (1u << 6);
    const int before = shared_calls;
    for (unsigned i = 0; i < 179; i++) {
        gen[i] = put_record(base + i, NVN_OBJ_PROGRAM, &program, sizeof program);
        if (i == 44) {
            fail_slots = 128;
            CHECK(asagiri_cb_shader_get(NULL, base + i, gen[i], NVN_PROGRAM_STAGE_VERTEX, &out) ==
                  ASAGIRI_RESULT_OUT_OF_MEMORY);
            CHECK(asagiri_shader_cache_count() == 44 && g_asagiri_shader_tab.cap == 64);
            fail_slots = 0;
        }
        CHECK(asagiri_cb_shader_get(NULL, base + i, gen[i], NVN_PROGRAM_STAGE_VERTEX, &out) == ASAGIRI_RESULT_OK);
        CHECK(asagiri_shader_cache_count() == i + 1);
        if (i == 0) {
            CHECK(g_asagiri_shader_tab.cap == 64);
            const asagiri_binding_layout* layout = out.binding_layout;
            const asagiri_binding_entry* cb = (const asagiri_binding_entry*)(layout + 1);
            CHECK(layout->entry_count >= 3);
            CHECK(cb[0].source_bank == 0 && cb[1].source_bank == 5 && cb[2].source_bank == 6);
            for (unsigned j = 0; j < 3; j++) CHECK(cb[j].descriptor_type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
        }
        if (i == 100) {
            nvn_asagiri_shader_cache_remove(base);
            CHECK(g_asagiri_shader_tab.tombstones == 1);
            CHECK(asagiri_cb_shader_get(NULL, base, gen[0], NVN_PROGRAM_STAGE_VERTEX, &out) == ASAGIRI_RESULT_OK);
            CHECK(!g_asagiri_shader_tab.tombstones);
        }
    }
    CHECK(shared_calls > before && !exclusive_calls && !allocations_under_lock && !shared_depth);
    CHECK(g_asagiri_shader_tab.cap == 256);
    for (unsigned i = 0; i < 90; i++) nvn_asagiri_shader_cache_remove(base + i);
    CHECK(g_asagiri_shader_tab.tombstones == 90 && asagiri_shader_cache_count() == 89);
    for (unsigned i = 0; i < 179; i++)
        CHECK(!!asagiri_shader_cache_find_locked(base + i, gen[i], NVN_PROGRAM_STAGE_VERTEX) == (i >= 90));
    CHECK(!asagiri_shader_cache_find_locked(base + 100, gen[100] + 1, NVN_PROGRAM_STAGE_VERTEX));
    CHECK(!asagiri_shader_cache_find_locked(base + 100, gen[100], NVN_PROGRAM_STAGE_FRAGMENT));
    for (unsigned i = 0; i < 90; i++)
        CHECK(asagiri_cb_shader_get(NULL, base + i, gen[i], NVN_PROGRAM_STAGE_VERTEX, &out) == ASAGIRI_RESULT_OK);
    CHECK(g_asagiri_shader_tab.cap == 256 && !g_asagiri_shader_tab.tombstones);
    CHECK(asagiri_shader_cache_count() == 179 && !allocations_under_lock);
    const int translated = mock_shader_translate_calls;
    CHECK(asagiri_cb_shader_get(NULL, base, gen[0], NVN_PROGRAM_STAGE_VERTEX, &out) == ASAGIRI_RESULT_OK);
    CHECK(mock_shader_translate_calls == translated);
    freed_reset();
    asagiri_shader_cache_clear();
    CHECK(!g_asagiri_shader_tab.slots && !asagiri_shader_cache_count());
    g_perf_dyn_ubo = g_perf_own_arena = 0;
}

/* ------------------------------------------------------------ shader cache lifetime at shutdown */
static void test_shader_shutdown_frees_cache(void) {
    reset_objtab();
    reset_shader_mock();
    ProgramRec program;
    memset(&program, 0, sizeof program);
    program.stage_mask = 1u << NVN_PROGRAM_STAGE_VERTEX;
    program.stage[NVN_PROGRAM_STAGE_VERTEX].code_offset = 0xAA00u;
    const uint64_t gen = put_record(0x16300, NVN_OBJ_PROGRAM, &program, sizeof program);
    mock_shader_translate_words = 5u;
    asagiri_shader out;
    memset(&out, 0, sizeof out);
    CHECK(mock_info.callbacks.shader_get(NULL, 0x16300, gen, NVN_PROGRAM_STAGE_VERTEX, &out) ==
          ASAGIRI_RESULT_OK);
    const void* words = out.spirv_words;
    const void* layout = out.binding_layout;
    freed_reset();
    nvn_asagiri_shutdown();
    CHECK(nvn_asagiri_active() == 0);
    CHECK(asagiri_shader_cache_count() == 0);
    CHECK(was_freed(words));
    CHECK(was_freed(layout));
}

/* ------------------------------------------------------------ object lifecycle notifications */

/* The expected kind of each NVN object that Asagiri tracks; 0 for every internal NVN kind. */
static int expected_object_kind(NvnObjKind kind, asagiri_object_kind* out) {
    switch (kind) {
    case NVN_OBJ_TEXTURE:
        *out = ASAGIRI_OBJECT_TEXTURE;
        return 1;
    case NVN_OBJ_MEMORY_POOL:
    case NVN_OBJ_TEXTURE_POOL:
    case NVN_OBJ_SAMPLER_POOL:
        *out = ASAGIRI_OBJECT_POOL;
        return 1;
    case NVN_OBJ_PROGRAM:
        *out = ASAGIRI_OBJECT_PROGRAM;
        return 1;
    case NVN_OBJ_EVENT:
        *out = ASAGIRI_OBJECT_EVENT;
        return 1;
    case NVN_OBJ_SYNC:
        *out = ASAGIRI_OBJECT_SYNC;
        return 1;
    default:
        return 0;
    }
}

static void check_event(const asagiri_object_event* event, asagiri_object_kind kind, uint64_t address,
                        uint32_t generation) {
    CHECK(event->size == (uint32_t)sizeof(asagiri_object_event));
    CHECK(event->version == ASAGIRI_INTERFACE_VERSION);
    CHECK(event->kind == kind);
    CHECK(event->address == address);
    CHECK(event->generation == (uint64_t)generation);
}

static void test_object_events_inactive(void) {
    reset_object_events();
    for (int i = 0; i < NVN_OBJ_KIND_COUNT; i++) {
        const NvnObjKind kind = (NvnObjKind)i;
        nvn_asagiri_object_changed(kind, 0x17000u + (uint64_t)i * 0x10u, (uint32_t)i + 1u);
        nvn_asagiri_object_removed(kind, 0x17000u + (uint64_t)i * 0x10u, (uint32_t)i + 1u);
    }
    CHECK(mock_changed_calls == 0);
    CHECK(mock_removed_calls == 0);
}

static void test_object_events_active(void) {
    reset_object_events();
    for (int i = 0; i < NVN_OBJ_KIND_COUNT; i++) {
        const NvnObjKind kind = (NvnObjKind)i;
        asagiri_object_kind expected = ASAGIRI_OBJECT_TEXTURE;
        const int mapped = expected_object_kind(kind, &expected);
        const uint64_t address = 0x17100000ull + (uint64_t)i * 0x10u;
        const uint32_t generation = 0x80000000u + (uint32_t)i;
        const int changed_before = mock_changed_calls;
        const int removed_before = mock_removed_calls;
        nvn_asagiri_object_changed(kind, address, generation);
        if (mapped) {
            CHECK(mock_changed_calls == changed_before + 1);
            CHECK(mock_event_instance == (asagiri*)&mock_instance_marker);
            check_event(&mock_changed_event, expected, address, generation);
        } else {
            CHECK(mock_changed_calls == changed_before);
        }
        nvn_asagiri_object_removed(kind, address, generation);
        if (mapped) {
            CHECK(mock_removed_calls == removed_before + 1);
            CHECK(mock_event_instance == (asagiri*)&mock_instance_marker);
            check_event(&mock_removed_event, expected, address, generation);
        } else {
            CHECK(mock_removed_calls == removed_before);
        }
    }
}

static void test_object_event_errors(void) {
    reset_object_events();
    mock_changed_result = ASAGIRI_RESULT_INVALID_ARGUMENT;
    const int changed_log = mock_log_calls;
    nvn_asagiri_object_changed(NVN_OBJ_TEXTURE, 0x1710, 3u);
    CHECK(mock_changed_calls == 1);
    CHECK(mock_log_calls == changed_log + 1);
    mock_changed_result = ASAGIRI_RESULT_OK;
    const int ok_changed_log = mock_log_calls;
    nvn_asagiri_object_changed(NVN_OBJ_TEXTURE, 0x1710, 3u);
    CHECK(mock_changed_calls == 2);
    CHECK(mock_log_calls == ok_changed_log);
    mock_removed_result = ASAGIRI_RESULT_OUT_OF_MEMORY;
    const int removed_log = mock_log_calls;
    nvn_asagiri_object_removed(NVN_OBJ_TEXTURE, 0x1710, 3u);
    CHECK(mock_removed_calls == 1);
    CHECK(mock_log_calls == removed_log + 1);
    mock_removed_result = ASAGIRI_RESULT_OK;
    const int ok_removed_log = mock_log_calls;
    nvn_asagiri_object_removed(NVN_OBJ_TEXTURE, 0x1710, 3u);
    CHECK(mock_removed_calls == 2);
    CHECK(mock_log_calls == ok_removed_log);
    /* A refused Asagiri call and an internal NVN kind change no further log line or lifecycle state. */
    mock_changed_result = ASAGIRI_RESULT_INVALID_ARGUMENT;
    const int internal_calls = mock_changed_calls, internal_log = mock_log_calls;
    nvn_asagiri_object_changed(NVN_OBJ_BUFFER, 0x1720, 4u);
    CHECK(mock_changed_calls == internal_calls);
    CHECK(mock_log_calls == internal_log);
    reset_object_events();
}

static void retire_during_failed_submit(void) {
    nvn_asagiri_shader_cache_remove(0x17200u);
    CHECK(g_asagiri_retired_shaders);
}

static void test_object_event_program_cache(void) {
    reset_objtab();
    reset_shader_mock();
    ProgramRec program;
    memset(&program, 0, sizeof program);
    program.stage_mask = 1u << NVN_PROGRAM_STAGE_VERTEX;
    program.stage[NVN_PROGRAM_STAGE_VERTEX].code_offset = 0xAA00u;
    const uint64_t address = 0x17200u;
    const uint64_t generation = put_record(address, NVN_OBJ_PROGRAM, &program, sizeof program);
    mock_shader_translate_words = 5u;
    asagiri_shader out;
    memset(&out, 0, sizeof out);
    CHECK(mock_info.callbacks.shader_get(NULL, address, generation, NVN_PROGRAM_STAGE_VERTEX, &out) ==
          ASAGIRI_RESULT_OK);
    const void* words = out.spirv_words;
    const void* layout = out.binding_layout;
    CHECK(asagiri_shader_cache_has_address(address));
    freed_reset();
    reset_object_events();
    nvn_asagiri_object_removed(NVN_OBJ_TEXTURE, address, (uint32_t)generation);
    CHECK(mock_removed_calls == 1);
    CHECK(mock_removed_shader_cache_has_address == 1);
    CHECK(!was_freed(words));
    nvn_asagiri_object_removed(NVN_OBJ_PROGRAM, address, (uint32_t)generation);
    CHECK(mock_removed_calls == 2);
    CHECK(mock_removed_event.kind == ASAGIRI_OBJECT_PROGRAM);
    CHECK(mock_removed_event.address == address);
    CHECK(mock_removed_event.generation == generation);
    CHECK(mock_removed_shader_cache_has_address == 1);
    CHECK(was_freed(words));
    CHECK(was_freed(layout));
    CHECK(asagiri_shader_cache_count() == 0);

    const uint64_t first = start_submission(NULL);
    CHECK(mock_info.callbacks.shader_get(NULL, address, generation, NVN_PROGRAM_STAGE_VERTEX, &out) ==
          ASAGIRI_RESULT_OK);
    words = out.spirv_words;
    layout = out.binding_layout;
    freed_reset();
    nvn_asagiri_object_removed(NVN_OBJ_PROGRAM, address, (uint32_t)generation);
    CHECK(mock_removed_shader_cache_has_address == 1);
    CHECK(!asagiri_shader_cache_has_address(address) && g_asagiri_retired_shaders);
    CHECK(!was_freed(words) && !was_freed(layout));
    const uint64_t second = start_submission(NULL);
    mock_info.callbacks.submission_done(NULL, first);
    CHECK(was_freed(words) && was_freed(layout) && !g_asagiri_retired_shaders);
    CHECK(g_asagiri_in_flight && g_asagiri_in_flight->sync_token == second);
    end_submission(second);

    CHECK(mock_info.callbacks.shader_get(NULL, address, generation, NVN_PROGRAM_STAGE_VERTEX, &out) ==
          ASAGIRI_RESULT_OK);
    freed_reset();
    mock_submit_result = ASAGIRI_RESULT_OUT_OF_MEMORY;
    mock_submit_hook = retire_during_failed_submit;
    const uint64_t handle = 0x1000;
    CHECK(!nvn_asagiri_submit_frame(&handle, 1, 1));
    mock_submit_hook = NULL;
    mock_submit_result = ASAGIRI_RESULT_OK;
    CHECK(!g_asagiri_in_flight && !g_asagiri_retired_shaders);
    CHECK(was_freed(out.spirv_words) && was_freed(out.binding_layout));
    reset_objtab();
    reset_object_events();
}

/* ------------------------------------------------------------ shader cache miss during submission */
static uint64_t mock_submit_shader_address, mock_submit_shader_generation;
static int mock_submit_shader_ok;

static void submit_shader_miss_hook(void) {
    asagiri_shader out;
    memset(&out, 0, sizeof out);
    const asagiri_result got = mock_info.callbacks.shader_get(
        NULL, mock_submit_shader_address, mock_submit_shader_generation, NVN_PROGRAM_STAGE_VERTEX, &out);
    mock_submit_shader_ok = got == ASAGIRI_RESULT_OK;
    if (mock_submit_shader_ok) {
        CHECK(out.size == (uint32_t)sizeof out);
        CHECK(out.spirv_words != NULL);
    }
}

static void test_shader_miss_during_submission(void) {
    reset_objtab();
    reset_shader_mock();
    ProgramRec program;
    memset(&program, 0, sizeof program);
    program.stage_mask = 1u << NVN_PROGRAM_STAGE_VERTEX;
    program.stage[NVN_PROGRAM_STAGE_VERTEX].code_offset = 0x4400u;
    const uint64_t address = 0x16400u;
    const uint64_t generation = put_record(address, NVN_OBJ_PROGRAM, &program, sizeof program);
    mock_shader_translate_words = 4u;
    mock_range_read_calls = 0;
    mock_range_write_calls = 0;
    mock_submit_shader_address = address;
    mock_submit_shader_generation = generation;
    mock_submit_shader_ok = 0;
    const int raw_before = mock_shader_code_calls;
    const uint64_t token = start_submission(submit_shader_miss_hook);
    CHECK(mock_submit_shader_ok);
    CHECK(mock_shader_code_calls == raw_before + 1);
    CHECK(mock_shader_code_gva == 0x400000000ull + 0x4400u);
    CHECK(mock_shader_code_size == 0x20000u);
    CHECK(mock_range_read_calls == 0 && mock_range_write_calls == 0);
    end_submission(token);
    nvn_asagiri_shader_cache_remove(address);
    reset_objtab();
}

int main(void) {
    test_object_events_inactive();
    test_memory_find();
    start_asagiri();
    check_layouts();
    test_refusals();
    test_texture_identities();
    test_texture();
    test_memory_pool();
    test_descriptor_pools();
    test_program();
    test_event();
    test_sync();
    test_storage();
    test_shader_get_refusals();
    test_shader_get_layout();
    test_shader_get_xfb();
    test_compute_code();
    test_all_six_stages();
    test_img_dim_and_texarray_shared_flag();
    test_shader_get_stage_mapping();
    test_shader_table();
    test_shader_miss_during_submission();
    test_object_events_active();
    test_object_event_errors();
    test_object_event_program_cache();
#ifndef _WIN32
    test_concurrent_callbacks();
#endif
    test_shader_shutdown_frees_cache();
    CHECK(!g_asagiri_code_pool_count);
    reset_objtab();
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("nvn_asagiri_objects: ok\n");
    return 0;
}
#else
int main(void) {
    printf("nvn_asagiri_objects: SNX_HAVE_ASAGIRI is not set\n");
    return 0;
}
#endif

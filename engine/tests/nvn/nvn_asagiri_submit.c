/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Asagiri submission path (gpu/nvn/nvn_asagiri.c): frame serialization, the fence lifecycle, the ready callback
   and the fallback latch, with mocks for the Asagiri and Vulkan calls. */
#include "nx/gpu/nvn/nvn_asagiri.h"
#include <stdio.h>

#if defined(SNX_HAVE_ASAGIRI) && SNX_HAVE_ASAGIRI
#include <asagiri/asagiri.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "nx/gpu/vk/vk.h"

static VkPhysicalDeviceMemoryProperties mock_memory_properties;
static int mock_memory_properties_calls;

void vmaGetMemoryProperties(VmaAllocator allocator, const VkPhysicalDeviceMemoryProperties** out_properties) {
    (void)allocator;
    mock_memory_properties_calls++;
    if (!out_properties) return;
    memset(&mock_memory_properties, 0, sizeof mock_memory_properties);
    mock_memory_properties.memoryTypeCount = 1u;
    mock_memory_properties.memoryTypes[0].propertyFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    *out_properties = &mock_memory_properties;
}

/* Shorter shutdown wait bound so the timeout test does not sleep. */
#define NVN_ASAGIRI_SHUTDOWN_WAIT_LIMIT 1
#define NVN_ASAGIRI_SHUTDOWN_WAIT_MS 0
#define NVN_ASAGIRI_SHUTDOWN_WAIT_NS 0
#define ASAGIRI_SUBMIT_TEST
#include "nvn_asagiri_test_mocks.h"
static unsigned mock_allocations, fail_allocation;
static void* count_calloc(size_t n, size_t size) {
    mock_allocations++;
    if (mock_allocations == fail_allocation) return NULL;
    return calloc(n, size);
}
static int fail_snapshot;
static void* submit_malloc(size_t n) { return fail_snapshot ? NULL : malloc(n); }
#define malloc submit_malloc
#define calloc count_calloc
#include "nx/gpu/nvn/nvn_asagiri.c"
#undef calloc
#undef malloc

/* Effect-state mocks for the vfog host-buffer override test. */
static int mock_effect_state_ready, mock_mute_ready;
static int mock_store_frame_result = 1, mock_store_frame_calls, mock_mute_build_calls;
static int mock_clear_vfog_on_calls, mock_vfog_direct_disabled;
static uint64_t mock_clear_vfog_on_token;
static uint32_t mock_mute_size = 1040u;
static uint8_t mock_mute_source[1040u];

int asagiri_effects_enabled(void) { return mock_effect_state_ready; }
int asagiri_effects_prepare_submission(NvnAsagiriBuffer* buffers, uint32_t count, AsagiriEffectFrameState* out_state) {
    (void)buffers;
    (void)count;
    if (!out_state) return 0;
    memset(out_state, 0, sizeof *out_state);
    if (!mock_effect_state_ready) return 1;
    out_state->valid = 1;
    out_state->vfog_lit.valid = 1;
    out_state->vfog_lit.bank3_valid = 1;
    out_state->vfog_lit.bank3_addr = 0x400140ull;
    out_state->vfog_lit.bank3_size = mock_mute_size;
    return 1;
}
int asagiri_effects_store_frame(uint64_t sync_token, uint64_t frame_number, const AsagiriEffectFrameState* state) {
    (void)sync_token;
    (void)frame_number;
    (void)state;
    mock_store_frame_calls++;
    return mock_store_frame_result;
}
void asagiri_effects_clear_vfog_on(uint64_t sync_token) {
    mock_clear_vfog_on_calls++;
    mock_clear_vfog_on_token = sync_token;
}
int vk_vfog_direct_disabled(void) { return mock_vfog_direct_disabled; }
int asagiri_effects_build_vfog_mute(const AsagiriEffectFrameState* state, uint8_t** out_bytes, uint32_t* out_size) {
    mock_mute_build_calls++;
    if (out_bytes) *out_bytes = NULL;
    if (out_size) *out_size = 0;
    if (!mock_mute_ready || !state || !state->vfog_lit.bank3_valid || !out_bytes || !out_size) return 0;
    const uint32_t size = state->vfog_lit.bank3_size;
    if (size < 1040u || size > sizeof mock_mute_source) return 0;
    uint8_t* bytes = malloc(size);
    if (!bytes) return 0;
    memcpy(bytes, mock_mute_source, size);
    memset(bytes + 1020u, 0, 4u);
    *out_bytes = bytes;
    *out_size = size;
    return 1;
}
/* Colour grade mocks for the v6 host-buffer override tests. */
static int mock_grade_wanted, mock_grade_scan_calls, mock_grade_build_calls, mock_grade_ready;
static const uint8_t* mock_grade_scan_data;
static size_t mock_grade_scan_length;
static uint64_t mock_grade_program = 0x123456789abcdef0ull;
static uint32_t mock_grade_size = 96u;
static uint8_t mock_grade_source[256];
int asagiri_effects_grade_wanted(void) { return mock_grade_wanted; }
void asagiri_effects_scan_grade_slice(AsagiriEffectGradeScan* scan, const uint8_t* data, size_t length,
                                      AsagiriEffectFrameState* out_state) {
    mock_grade_scan_calls++;
    mock_grade_scan_data = data;
    mock_grade_scan_length = length;
    if (scan) scan->stopped = 0;
    if (mock_grade_ready && out_state && !out_state->grade_valid) {
        out_state->grade_program = mock_grade_program;
        out_state->grade_bank3_addr = 0x400140ull;
        out_state->grade_bank3_size = mock_grade_size;
        out_state->grade_valid = 1u;
    }
}
int asagiri_effects_build_grade_copy(const AsagiriEffectFrameState* state, uint8_t** out_bytes, uint32_t* out_size) {
    mock_grade_build_calls++;
    if (out_bytes) *out_bytes = NULL;
    if (out_size) *out_size = 0;
    if (!mock_grade_ready || !state || !state->grade_valid || !state->grade_program || !out_bytes || !out_size)
        return 0;
    const uint32_t size = state->grade_bank3_size;
    if (size == 0u || size > sizeof mock_grade_source) return 0;
    uint8_t* bytes = malloc(size);
    if (!bytes) return 0;
    memcpy(bytes, mock_grade_source, size);
    *out_bytes = bytes;
    *out_size = size;
    return 1;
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

enum { MOCK_MAX_LISTS = 8, MOCK_MAX_CBS = 32, MOCK_SERIALIZED_BASE_BYTES = 24 };

static int failures;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                     \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

/* ------------------------------------------------------------ Asagiri and list mocks */
static int sync_done, increments, mock_lists_lock_depth, mock_lists_shared_depth;
static unsigned mock_bulk_write_count;
static u32 last_sync;
static asagiri_vulkan_handle wait_handle, signal_handle;
void syncpt_incr(u32 id) {
    if (id == 12) {
        CHECK(!g_own_watch_any && mock_written == 0 && __atomic_load_n(&g_asagiri_gmem_skipped, __ATOMIC_ACQUIRE) == 1);
    }
    ++increments;
    last_sync = id;
}
static int mock_create_calls, mock_destroy_calls, mock_submit_calls;
static asagiri_result mock_create_result, mock_submit_result;
static asagiri_create_info mock_info;
static asagiri* mock_created;
static asagiri* mock_submitted_instance;
static int mock_instance_marker;
static asagiri_submission mock_submission;
static asagiri_command_list mock_submission_lists[MOCK_MAX_LISTS];
#if ASAGIRI_INTERFACE_VERSION >= 5u
#define MOCK_HOST_BINDS_MAX 4u
static uint32_t mock_host_buffer_count;
static int mock_host_buffers_null;
static asagiri_host_buffer_bind mock_host_bind;
static uint8_t mock_host_data[2048];
static uint32_t mock_host_bind_count;
static asagiri_host_buffer_bind mock_host_binds[MOCK_HOST_BINDS_MAX];
static uint8_t mock_host_data_second[2048];
#endif

/* Display lifecycle. A mock wait delivers frame_done after submit returns, or the producer can finish inline. */
static int target_inline, target_signals, target_waits, target_acquires, target_releases, target_copies;
static int target_created, target_destroyed, target_no_memory, target_invalid, target_copy_failed;
static int target_defer_done, target_defer_ready, target_close_admission, target_expected_waits;
static int async_present_mode, async_present_fail;
static int async_wait_calls, async_copy_calls;
static u32 async_last_wait_slot, async_last_copy_slot;
static int async_releases_at_destroy, async_destroys_at_destroy;
static VkSemaphore async_slot_sems[2], async_sem_q[64], async_acquired_sem;
static int async_sem_head, async_sem_tail, async_copies_at_submit;
static int async_rec_sync_at_copy;
static int mock_vk_rec_sync_calls;
static asagiri_result target_result;
static VkSemaphore target_ready;
static const char target_name[] = ASAGIRI_TARGET_PRESENT;
static VkResult make_ready(VkDevice dev, const VkSemaphoreCreateInfo* info, const VkAllocationCallbacks* allocator,
                           VkSemaphore* out) {
    CHECK(dev == g_vk.dev && info && info->sType == VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    CHECK(!info->pNext && !allocator);
    if (target_no_memory) return VK_ERROR_OUT_OF_HOST_MEMORY;
    target_ready = (VkSemaphore)(uintptr_t)(0x4321 + ++target_created);
    *out = target_ready;
    return VK_SUCCESS;
}
static void destroy_ready(VkDevice dev, VkSemaphore sem, const VkAllocationCallbacks* allocator) {
    CHECK(dev == g_vk.dev && sem && !allocator);
    if (!async_present_mode && !__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_ACQUIRE))
        CHECK(mock_fences_waited == target_expected_waits);
    if (sem == target_ready) target_ready = VK_NULL_HANDLE;
    target_destroyed++;
}
PFN_vkCreateSemaphore vkCreateSemaphore = make_ready;
PFN_vkDestroySemaphore vkDestroySemaphore = destroy_ready;
void pc_signal(PCond* c) {
    CHECK(c == &g_asagiri_present_done && g_asagiri_present_ready_frame > 0);
    target_signals++;
}
void pc_broadcast(PCond* c) { (void)c; }
int pc_wait(PCond* c, PMutex* m, i64 timeout_ns) {
    if (c == &g_asagiri_present_done) {
        CHECK(m == &g_asagiri_in_flight_lock && timeout_ns < 0);
        CHECK(!target_inline && g_asagiri_present_ready_frame < mock_submission.frame_number);
        CHECK(!g_asagiri_current_submission && !mock_lists_lock_depth && !mock_lists_shared_depth);
        target_waits++;
        mock_info.callbacks.frame_done(NULL, mock_submission.frame_number);
    }
    return 0;
}
asagiri_result asagiri_target_acquire(asagiri* instance, asagiri_target* target) {
    CHECK(instance == mock_created && target_signals >= target_acquires + 1);
    if (!async_present_mode) CHECK(g_asagiri_present_ready_frame >= mock_submission.frame_number);
    else CHECK(g_asagiri_present_ready_frame >= 1);
    CHECK(target->size == sizeof *target && target->version == ASAGIRI_INTERFACE_VERSION);
    CHECK(!strcmp(target->name, target_name) && target_ready && !mock_lists_lock_depth && !mock_lists_shared_depth);
    target_acquires++;
    if (target_close_admission) {
        /* Shutdown closes admission before waiting for this submitter. */
        __atomic_store_n(&g_asagiri_shutting_down, 1, __ATOMIC_SEQ_CST);
        asagiri_active_store(0);
    }
    if (target_result != ASAGIRI_RESULT_OK) return target_result;
    target->image = 0xf00d;
    VkSemaphore expect_sem = target_ready;
    if (async_present_mode && async_sem_head < async_sem_tail) {
        expect_sem = async_sem_q[async_sem_head++];
        async_acquired_sem = expect_sem;
    }
    target->semaphore = (uintptr_t)expect_sem + (target_invalid == 1);
    target->width = target_invalid == 2 ? 0 : 2560;
    target->height = 1440;
    target->layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    return ASAGIRI_RESULT_OK;
}
int vk_present_asagiri(VkImage image, VkSemaphore ready, u32 width, u32 height, u32 guest_w, u32 guest_h,
                       VkImageLayout* layout, const i32 crop[4]) {
    CHECK((uintptr_t)image == 0xf00d && ready == target_ready && width == 2560 && height == 1440);
    CHECK(guest_w == 1920 && guest_h == 1080);
    CHECK(*layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && !target_invalid);
    CHECK(crop[0] == 2 && crop[1] == 4 && crop[2] == 1000 && crop[3] == 700);
    target_copies++;
    if (target_copy_failed) return 0;
    *layout = VK_IMAGE_LAYOUT_GENERAL; /* Prove release forwards the actual final layout. */
    return 1;
}
void vk_present_asagiri_wait_slot(u32 slot_idx) {
    CHECK(slot_idx < 2);
    async_wait_calls++;
    async_last_wait_slot = slot_idx;
}
int vk_present_asagiri_async(u32 slot_idx, VkImage image, VkSemaphore ready, u32 width, u32 height, u32 guest_w,
                             u32 guest_h, VkImageLayout* layout, const i32 crop[4]) {
    const VkSemaphore expect_sem = async_acquired_sem ? async_acquired_sem : target_ready;
    CHECK(slot_idx < 2 && (uintptr_t)image == 0xf00d && ready == expect_sem && width == 2560 && height == 1440);
    CHECK(guest_w == 1920 && guest_h == 1080);
    CHECK(*layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && !target_invalid);
    CHECK(crop[0] == 2 && crop[1] == 4 && crop[2] == 1000 && crop[3] == 700);
    async_copy_calls++;
    async_last_copy_slot = slot_idx;
    async_rec_sync_at_copy = mock_vk_rec_sync_calls;
    if (async_present_fail) return 0;
    async_slot_sems[slot_idx] = ready;
    *layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    return 1;
}
asagiri_result asagiri_target_release(asagiri* instance, const asagiri_target* target) {
    if (async_present_mode) {
        CHECK(instance == mock_created && !strcmp(target->name, target_name));
        CHECK(target->image == 0xf00d && target->layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        target_releases++;
        return ASAGIRI_RESULT_OK;
    }
    CHECK(instance == mock_created && !strcmp(target->name, target_name) && target_ready);
    CHECK(mock_fences_waited == target_expected_waits);
    CHECK(target->image == 0xf00d && target_result == ASAGIRI_RESULT_OK);
    CHECK(target->layout == (target_invalid || target_copy_failed ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
                                                                 : VK_IMAGE_LAYOUT_GENERAL));
    target_releases++;
    return ASAGIRI_RESULT_OK;
}

static int mock_find_calls, mock_serialize_calls, mock_buffer_free_calls, mock_serialize_budget_exhausted;
static NvnListStore mock_store;
static PMutex mock_lists_lock = PMUTEX_INIT;
static NvnOpList mock_oplist;
static NvnOpList flat[3];
static int pin_test, refs, unrefs, lock_calls, shared_lock_calls, saturated;
static const void* mock_expected_data[MOCK_MAX_LISTS];
static size_t mock_expected_used[MOCK_MAX_LISTS];

asagiri_result asagiri_create(const asagiri_create_info* info, asagiri** out_instance) {
    mock_create_calls++;
    if (info) mock_info = *info;
    if (mock_create_result != ASAGIRI_RESULT_OK) return mock_create_result;
    if (!out_instance) return ASAGIRI_RESULT_INVALID_ARGUMENT;
    mock_created = (asagiri*)&mock_instance_marker;
    *out_instance = mock_created;
    return ASAGIRI_RESULT_OK;
}

static asagiri* mock_destroyed_instance;
static int mock_range_read_calls_at_destroy;
static int mock_range_read_calls;

asagiri_result asagiri_destroy(asagiri* instance) {
    mock_destroyed_instance = instance;
    mock_range_read_calls_at_destroy = mock_range_read_calls;
    async_releases_at_destroy = target_releases;
    async_destroys_at_destroy = target_destroyed;
    mock_destroy_calls++;
    return ASAGIRI_RESULT_OK;
}

static int mock_rec_sync_at_submit;
static void (*mock_submit_hook)(void);
static const asagiri_submission* mock_hook_submission;

asagiri_result asagiri_submission_submit(asagiri* instance, const asagiri_submission* submission,
                                         const char** out_reason) {
    mock_submit_calls++;
    mock_hook_submission = submission;
    if (mock_submit_hook) mock_submit_hook();
    mock_submitted_instance = instance;
    mock_rec_sync_at_submit = mock_vk_rec_sync_calls;
    if (pin_test) CHECK(lock_calls == 0 && shared_lock_calls == 3 && refs == (saturated ? 1 : 2) && !unrefs);
    CHECK(mock_lists_lock_depth == 0 && mock_lists_shared_depth == 0);
    if (submission) {
        mock_submission = *submission;
        if (submission->wait_semaphore_count)
            wait_handle = *submission->wait_semaphores;
        if (submission->signal_semaphore_count)
            signal_handle = *submission->signal_semaphores;
#if ASAGIRI_INTERFACE_VERSION >= 5u
        mock_host_buffer_count = submission->host_buffer_count;
        mock_host_buffers_null = submission->host_buffers == NULL;
        memset(&mock_host_bind, 0, sizeof mock_host_bind);
        memset(mock_host_data, 0, sizeof mock_host_data);
        mock_host_bind_count = submission->host_buffer_count;
        memset(mock_host_binds, 0, sizeof mock_host_binds);
        memset(mock_host_data_second, 0, sizeof mock_host_data_second);
        if (submission->host_buffer_count != 0 && submission->host_buffers != NULL) {
            mock_host_bind = submission->host_buffers[0];
            if (submission->host_buffers[0].data && submission->host_buffers[0].size <= sizeof mock_host_data)
                memcpy(mock_host_data, submission->host_buffers[0].data, (size_t)submission->host_buffers[0].size);
            for (uint32_t i = 0; i < submission->host_buffer_count && i < MOCK_HOST_BINDS_MAX; i++) {
                mock_host_binds[i] = submission->host_buffers[i];
                if (i == 1 && submission->host_buffers[i].data &&
                    submission->host_buffers[i].size <= sizeof mock_host_data_second)
                    memcpy(mock_host_data_second, submission->host_buffers[i].data,
                           (size_t)submission->host_buffers[i].size);
            }
        }
#endif
        uint32_t n = submission->command_list_count < MOCK_MAX_LISTS ? submission->command_list_count : MOCK_MAX_LISTS;
        for (uint32_t i = 0; i < n; i++) mock_submission_lists[i] = submission->command_lists[i];
    }
    if (mock_submit_result == ASAGIRI_RESULT_UNSUPPORTED) {
        const asagiri_vulkan_handle cb = 123;
        mock_info.callbacks.command_buffers_ready(NULL, submission->sync_token, &cb, 1);
    }
    if (submission->target_count) {
        const asagiri_submission_target* t = submission->targets;
        CHECK(submission->target_count == 1 && submission->is_frame_last);
        CHECK(t && t->size == sizeof *t && t->version == ASAGIRI_INTERFACE_VERSION && !strcmp(t->name, target_name));
        CHECK(t->entry_layout == VK_IMAGE_LAYOUT_UNDEFINED && t->exit_layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        CHECK(submission->signal_semaphore_count == 1 && signal_handle != 0);
        if (!async_present_mode) target_ready = (VkSemaphore)(uintptr_t)signal_handle;
        async_copies_at_submit = async_copy_calls;
        mock_info.callbacks.range_gpu_written(NULL, 0x100080, 32);
        if (mock_submit_result == ASAGIRI_RESULT_OK) {
            if (async_present_mode) {
                CHECK(async_sem_tail < 64);
                if (async_sem_tail < 64) async_sem_q[async_sem_tail++] = (VkSemaphore)(uintptr_t)signal_handle;
            }
            if (!target_defer_ready) mock_info.callbacks.command_buffers_ready(NULL, submission->sync_token, NULL, 0);
            if (!target_defer_done) mock_info.callbacks.submission_done(NULL, submission->sync_token);
            if (!async_present_mode) {
                mock_info.callbacks.frame_done(NULL, submission->frame_number - 1);
                CHECK(g_asagiri_present_ready_frame < submission->frame_number);
                if (target_inline) mock_info.callbacks.frame_done(NULL, submission->frame_number);
            }
        }
    }
    if (mock_bulk_write_count) {
        for (unsigned i = 0; i < mock_bulk_write_count; i++)
            mock_info.callbacks.range_gpu_written(NULL, 0x100000u + (uint64_t)i * 64u, 32u);
    }
    if (sync_done) mock_info.callbacks.submission_done(NULL, submission->sync_token);
    if (mock_submit_result == ASAGIRI_RESULT_UNSUPPORTED && out_reason) *out_reason = "unsupported op";
    return mock_submit_result;
}

static int mock_objs_shared_locks, mock_objs_exclusive_held, mock_objs_shared_while_exclusive;
int pm_trylock_shared(PMutex* m) { (void)m; return 0; }
void pm_lock_shared(PMutex* m) {
    if (m == nvn_asagiri_objs_lock()) {
        mock_objs_shared_locks++;
        if (mock_objs_exclusive_held) mock_objs_shared_while_exclusive++;
    }
    if (m == &mock_lists_lock) mock_lists_shared_depth++, shared_lock_calls++;
}
void pm_unlock_shared(PMutex* m) {
    if (m == &mock_lists_lock) mock_lists_shared_depth--;
}
static int scratch_thread_test;
void pm_lock(PMutex* m) {
    if (m == nvn_asagiri_objs_lock()) mock_objs_exclusive_held = 1;
    if (m == &g_texel_drain_lock || (scratch_thread_test && m == &g_asagiri_in_flight_lock)) {
#ifdef _WIN32
        AcquireSRWLockExclusive(&m->l);
#else
        pthread_mutex_lock(&m->l);
#endif
    }
    if (m == &mock_lists_lock) mock_lists_lock_depth++, lock_calls++;
}

static uint64_t ready_on_unlock;
void pm_unlock(PMutex* m) {
    if (m == nvn_asagiri_objs_lock()) mock_objs_exclusive_held = 0;
    if (m == &g_texel_drain_lock || (scratch_thread_test && m == &g_asagiri_in_flight_lock)) {
#ifdef _WIN32
        ReleaseSRWLockExclusive(&m->l);
#else
        pthread_mutex_unlock(&m->l);
#endif
    }
    if (m == &mock_lists_lock) mock_lists_lock_depth--;
    if (m == &g_asagiri_in_flight_lock && ready_on_unlock) {
        const uint64_t token = ready_on_unlock;
        ready_on_unlock = 0;
        asagiri_cb_command_buffers_ready(NULL, token, NULL, 0);
    }
}

NvnListStore* nvn_asagiri_lists_store(void) { return &mock_store; }
PMutex* nvn_asagiri_lists_lock(void) { return &mock_lists_lock; }

static int mock_split_test, mock_baked_pin_test, mock_baked_note_test;
static NvnAsagiriBuffer mock_split_leaf, mock_baked_copy_flat;
static uint8_t mock_split_leaf_data[NVN_ASAGIRI_ZERO_COPY_MIN_BYTES];

int nvn_list_ref(NvnListStore* store, uint64_t handle) {
    CHECK(store == &mock_store && mock_lists_shared_depth == 1 && mock_lists_lock_depth == 0 &&
          (handle == 1 || handle == 2 || handle == 3 || handle == 77));
    if (saturated && handle == 1) return 0;
    refs++;
    return 1;
}
void nvn_list_unref(NvnListStore* store, uint64_t handle) {
    /* GB1: nvn_list_unref MUST only ever run under exclusive lists_lock, never shared! */
    CHECK(store == &mock_store && mock_lists_lock_depth == 1 && mock_lists_shared_depth == 0 &&
          (handle == 1 || handle == 2 || handle == 3 || handle == 77));
    unrefs++;
}

const NvnOpList* nvn_list_find(const NvnListStore* store, uint64_t handle) {
    (void)store;
    (void)handle;
    mock_find_calls++;
    CHECK(mock_lists_shared_depth > 0 && mock_lists_lock_depth == 0);
    if (pin_test || mock_baked_pin_test) return handle && handle <= 3 ? &flat[handle - 1] : NULL;
    return &mock_oplist;
}

int nvn_asagiri_serialize_list(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                               const NvnAsagiriSerializer* ser) {
    (void)list;
    (void)side;
    CHECK(mock_lists_shared_depth > 0 && mock_lists_lock_depth == 0);
    CHECK(ser && ser->store == &mock_store);
    if (!out || mock_serialize_calls >= MOCK_MAX_LISTS) return 0;
    const int idx = mock_serialize_calls++;
    const size_t bytes = (size_t)MOCK_SERIALIZED_BASE_BYTES + (size_t)idx;
    if (out->cap < bytes) out->data = realloc(out->data, bytes);
    if (!out->data) return 0;
    memset(out->data, 0x5a, bytes);
    out->used = bytes;
    if (out->cap < bytes) out->cap = bytes;
    out->ops = 1;
    mock_expected_data[idx] = out->data;
    mock_expected_used[idx] = bytes;
    if (mock_serialize_budget_exhausted && ser->stats) ser->stats->budget_exhausted = 1;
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
    if (mock_baked_note_test && sink->allow_split && sink->pin_store) {
        if (!nvn_asagiri_sink_note_baked(NULL, sink, &mock_baked_copy_flat, 77, 0)) return 0;
    }
    if (mock_split_test && sink->allow_split && sink->pin_store) {
        if (!nvn_list_ref(sink->pin_store, 77)) return 0;
        if (!asagiri_submit_seg_push(sink, NULL, 0, sink->scratch_idx, 0, 8u) ||
            !asagiri_submit_seg_push(sink, &mock_split_leaf, 77, UINT32_MAX, 0, mock_split_leaf.used) ||
            !asagiri_submit_seg_push(sink, NULL, 0, sink->scratch_idx, 8u, out->used - 8u)) {
            nvn_list_unref(sink->pin_store, 77);
            return 0;
        }
        return 1;
    }
    return asagiri_submit_seg_push(sink, NULL, 0, sink->scratch_idx, 0, out->used);
}

void nvn_asagiri_buffer_free(NvnAsagiriBuffer* buffer) {
    if (!buffer) return;
    mock_buffer_free_calls++;
    for (uint32_t i = 0; i < buffer->tex_pin_count; i++) nvn_pinned_texture_release(buffer->tex_pins[i]);
    free(buffer->tex_pins);
    free(buffer->data);
    free(buffer->tex_bind_offsets);
    free(buffer->tex_bind_epochs);
    free(buffer->tex_checks);
    *buffer = (NvnAsagiriBuffer){0};
}

/* ------------------------------------------------------------ Vulkan and runtime mocks */
VkState g_vk;
int g_nvn_asagiri_native;

static int mock_log_calls, mock_warn_calls;
static char mock_last_warn[256];
static int mock_fatal_calls;

void logf_(int lvl, const char* fmt, ...) {
    mock_log_calls++;
    if (lvl == 0) mock_warn_calls++;
    va_list ap;
    va_start(ap, fmt);
    if (lvl == 0 && fmt) vsnprintf(mock_last_warn, sizeof mock_last_warn, fmt, ap);
    va_end(ap);
}

void fatal(const char* fmt, ...) {
    (void)fmt;
    mock_fatal_calls++;
    exit(1);
}

static VkFence mock_created_fence = (VkFence)(uintptr_t)0x1111;
static VkFence mock_destroyed_fence;
static int mock_fence_create_calls, mock_fence_destroy_calls;
static VkResult mock_fence_create_result;

static VkResult mock_vkCreateFence(VkDevice device, const VkFenceCreateInfo* info, const VkAllocationCallbacks* alloc,
                                   VkFence* out) {
    (void)device;
    (void)info;
    (void)alloc;
    mock_fence_create_calls++;
    if (mock_fence_create_result != VK_SUCCESS) return mock_fence_create_result;
    if (out) *out = mock_created_fence;
    return VK_SUCCESS;
}

static void mock_vkDestroyFence(VkDevice device, VkFence fence, const VkAllocationCallbacks* alloc) {
    (void)device;
    (void)alloc;
    mock_fence_destroy_calls++;
    mock_destroyed_fence = fence;
}

PFN_vkCreateFence vkCreateFence = mock_vkCreateFence;
PFN_vkDestroyFence vkDestroyFence = mock_vkDestroyFence;

static int mock_vk_lock_calls, mock_vk_unlock_calls;
static int mock_vk_queue_lock_calls, mock_vk_queue_unlock_calls, mock_vk_queue_lock_depth;
static int mock_submit_queue_lock_depth;

static int mock_vk_lock_depth;
void vk_lock(void) {
    mock_vk_lock_calls++;
    mock_vk_lock_depth++;
}

void vk_unlock(void) {
    mock_vk_unlock_calls++;
    mock_vk_lock_depth--;
}

/* Simulated Windows GetWriteWatch for P8B/W4-C lazy-watch tests (per 64-byte slot in mock_gmem_ptr_buffer). */
static int mock_ww_enabled;
static u32 mock_ww_clock = 10;
static u32 mock_ww_epoch;
static int mock_ww_new_epoch_calls, mock_ww_sweep_calls;
static u8 mock_ww_os_dirty[192];
static u32 mock_ww_slot_clock[192];
static u32 mock_ww_wide_slot_clock[64];

int vk_ww_ensure_active(void) {
    CHECK(mock_vk_lock_depth > 0);
    return mock_ww_enabled;
}
void vk_ww_new_epoch(void) {
    mock_ww_epoch++;
    mock_ww_new_epoch_calls++;
}
u32 vk_ww_now(void) {
    CHECK(mock_vk_lock_depth > 0);
    return mock_ww_clock;
}
static int mock_ww_slot_range(const u8* host, u64 len, size_t* out_lo, size_t* out_hi) {
    if (!host || !len || host < mock_gmem_ptr_buffer || host >= mock_gmem_ptr_buffer + 0x3000) return 0;
    const size_t off = (size_t)(host - mock_gmem_ptr_buffer);
    const size_t max_len = 0x3000u - off;
    const size_t span = len > max_len ? max_len : (size_t)len;
    *out_lo = off / 64u;
    *out_hi = (off + span - 1u) / 64u;
    return 1;
}
int vk_ww_sweep_hosts(const u8* const* hosts, const u64* lens, size_t count, int bump_epoch) {
    CHECK(mock_vk_lock_depth > 0);
    if (!mock_ww_enabled) return 0;
    mock_ww_sweep_calls++;
    if (bump_epoch) mock_ww_epoch++;
    for (size_t i = 0; i < count; i++) {
        size_t lo = 0, hi = 0;
        if (!hosts || !lens || !mock_ww_slot_range(hosts[i], lens[i], &lo, &hi)) continue;
        for (size_t idx = lo; idx <= hi && idx < 192u; idx++) {
            if (mock_ww_os_dirty[idx]) {
                mock_ww_os_dirty[idx] = 0;
                mock_ww_slot_clock[idx] = ++mock_ww_clock;
            }
        }
    }
    return 1;
}
static int mock_ww_track_calls, mock_ww_track_reset_calls;
static u8 mock_ww_tracked_pages[3];
static int mock_ww_sweep_tracked_calls, mock_ww_sweep_hosts_sub_calls, mock_ww_sweep_hosts_pages_calls;
static int mock_ww_page_written_calls, mock_ww_written_since_calls;
static int mock_ww_fail_sub_sweep;
static size_t mock_ww_sweep_tracked_last_extra;
int vk_ww_sweep_hosts_sub(const u8* const* hosts, const u64* lens, size_t count) {
    CHECK(mock_vk_lock_depth > 0);
    if (!mock_ww_enabled || mock_ww_fail_sub_sweep) return 0;
    mock_ww_sweep_hosts_sub_calls++;
    for (size_t i = 0; i < count; i++) {
        size_t lo = 0, hi = 0;
        if (!hosts || !lens || !mock_ww_slot_range(hosts[i], lens[i], &lo, &hi)) continue;
        for (size_t idx = lo; idx <= hi && idx < 192u; idx++) {
            if (mock_ww_os_dirty[idx]) {
                mock_ww_os_dirty[idx] = 0;
                mock_ww_slot_clock[idx] = ++mock_ww_clock;
            }
        }
    }
    return 1;
}
int vk_ww_sweep_hosts_pages(const u8* const* hosts, const u64* lens, size_t count) {
    CHECK(mock_vk_lock_depth > 0);
    if (!mock_ww_enabled) return 0;
    mock_ww_sweep_hosts_pages_calls++;
    for (size_t i = 0; i < count; i++) {
        size_t lo = 0, hi = 0;
        if (!hosts || !lens || !mock_ww_slot_range(hosts[i], lens[i], &lo, &hi)) continue;
        for (size_t idx = lo; idx <= hi && idx < 192u; idx++) {
            if (mock_ww_os_dirty[idx]) {
                mock_ww_os_dirty[idx] = 0;
                mock_ww_slot_clock[idx] = ++mock_ww_clock;
            }
        }
    }
    return 1;
}
int vk_ww_page_written_since(const u8* host, u64 len, u32 since) {
    CHECK(mock_vk_lock_depth > 0);
    mock_ww_page_written_calls++;
    if (!mock_ww_enabled || !host || !len) return -1;
    if (host >= mock_gmem_wide_buf && host < mock_gmem_wide_buf + sizeof mock_gmem_wide_buf) {
        const size_t off = (size_t)(host - mock_gmem_wide_buf);
        const size_t max_len = sizeof mock_gmem_wide_buf - off;
        const size_t span = len > max_len ? max_len : (size_t)len;
        const size_t p0 = off >> 12, p1 = (off + span - 1u) >> 12;
        for (size_t p = p0; p <= p1 && p < 64u; p++)
            if (mock_ww_wide_slot_clock[p] > since) return 1;
        return 0;
    }
    size_t lo = 0, hi = 0;
    if (!mock_ww_slot_range(host, len, &lo, &hi)) return 0;
    for (size_t idx = lo; idx <= hi && idx < 192u; idx++)
        if (mock_ww_slot_clock[idx] > since) return 1;
    return 0;
}
void vk_ww_track_host(const u8* host, u64 len) {
    mock_ww_track_calls++;
    if (!host || !len) return;
    if (host >= mock_gmem_ptr_buffer && host < mock_gmem_ptr_buffer + 0x3000) {
        const size_t base = (size_t)(host - mock_gmem_ptr_buffer);
        const size_t max_len = 0x3000u - base;
        const size_t span = len > max_len ? max_len : (size_t)len;
        const size_t p0 = base >> 12, p1 = (base + span - 1u) >> 12;
        for (size_t p = p0; p <= p1 && p < 3u; p++) mock_ww_tracked_pages[p] = 1;
    }
}
void vk_ww_track_reset(void) {
    CHECK(mock_vk_lock_depth > 0);
    mock_ww_track_reset_calls++;
    memset(mock_ww_tracked_pages, 0, sizeof mock_ww_tracked_pages);
}
int vk_ww_sweep_tracked(u32 since, int emit_runs, int bump_epoch, const u8* const* extra_hosts, const u64* extra_lens,
                        size_t extra_count, void (*fn)(void*, u64, u64), void* user) {
    CHECK(mock_vk_lock_depth > 0);
    if (!mock_ww_enabled) return 0;
    mock_ww_sweep_tracked_calls++;
    mock_ww_sweep_tracked_last_extra = extra_count;
    if (bump_epoch) mock_ww_epoch++;
    u8 active[3];
    memcpy(active, mock_ww_tracked_pages, sizeof active);
    for (size_t i = 0; i < extra_count; i++) {
        if (!extra_hosts || !extra_lens || !extra_hosts[i] || !extra_lens[i]) continue;
        if (extra_hosts[i] >= mock_gmem_ptr_buffer && extra_hosts[i] < mock_gmem_ptr_buffer + 0x3000) {
            const size_t base = (size_t)(extra_hosts[i] - mock_gmem_ptr_buffer);
            const size_t max_len = 0x3000u - base;
            const size_t span = extra_lens[i] > max_len ? max_len : (size_t)extra_lens[i];
            const size_t p0 = base >> 12, p1 = (base + span - 1u) >> 12;
            for (size_t p = p0; p <= p1 && p < 3u; p++) active[p] = 1;
        }
    }
    for (size_t p = 0; p < 3u; p++) {
        if (!active[p]) continue;
        for (size_t s = p * 64u; s < (p + 1u) * 64u; s++) {
            if (mock_ww_os_dirty[s]) {
                mock_ww_os_dirty[s] = 0;
                mock_ww_slot_clock[s] = ++mock_ww_clock;
            }
        }
    }
    if (emit_runs && fn) {
        int in = 0;
        size_t run_pg = 0;
        for (size_t p = 0; p <= 3u; p++) {
            int dirty = 0;
            if (p < 3u && mock_ww_tracked_pages[p]) {
                for (size_t s = p * 64u; s < (p + 1u) * 64u; s++) {
                    if (mock_ww_slot_clock[s] > since) {
                        dirty = 1;
                        break;
                    }
                }
            }
            if (dirty && !in) {
                run_pg = p;
                in = 1;
            } else if (!dirty && in) {
                fn(user, 0x100000u + (u64)(run_pg << 12), (u64)((p - run_pg) << 12));
                in = 0;
            }
        }
    }
    return 1;
}
int vk_written_since(const u8* host, u64 len, u32 since) {
    CHECK(mock_vk_lock_depth > 0);
    mock_ww_written_since_calls++;
    if (!mock_ww_enabled || !host || !len) return -1;
    if (host >= mock_gmem_wide_buf && host < mock_gmem_wide_buf + sizeof mock_gmem_wide_buf) {
        const size_t off = (size_t)(host - mock_gmem_wide_buf);
        const size_t max_len = sizeof mock_gmem_wide_buf - off;
        const size_t span = len > max_len ? max_len : (size_t)len;
        const size_t p0 = off >> 12, p1 = (off + span - 1u) >> 12;
        for (size_t p = p0; p <= p1 && p < 64u; p++)
            if (mock_ww_wide_slot_clock[p] > since) return 1;
        return 0;
    }
    size_t lo = 0, hi = 0;
    if (!mock_ww_slot_range(host, len, &lo, &hi)) return 0;
    int dirty = 0;
    for (size_t idx = lo; idx <= hi && idx < 192u; idx++) {
        if (mock_ww_os_dirty[idx]) {
            mock_ww_os_dirty[idx] = 0;
            mock_ww_slot_clock[idx] = ++mock_ww_clock;
        }
        if (mock_ww_slot_clock[idx] > since) dirty = 1;
    }
    return dirty;
}

void vk_queue_lock(void) {
    mock_vk_queue_lock_calls++;
    mock_vk_queue_lock_depth++;
}

void vk_queue_unlock(void) {
    mock_vk_queue_unlock_calls++;
    mock_vk_queue_lock_depth--;
}

void vk_rec_sync(void) { mock_vk_rec_sync_calls++; }

static GmmuRunSpan mock_gmmu_runs[16];
static size_t mock_gmmu_runs_n;

size_t gmmu_snapshot_runs(GmmuRunSpan* out, size_t cap) {
    const size_t copy = out && cap < mock_gmmu_runs_n ? cap : (out ? mock_gmmu_runs_n : 0u);
    if (copy) memcpy(out, mock_gmmu_runs, copy * sizeof *out);
    return mock_gmmu_runs_n;
}

void vk_ww_written_runs(const u8* host, u64 len, u32 since, void (*fn)(void*, u64, u64), void* user) {
    CHECK(mock_vk_lock_depth > 0);
    if (!mock_ww_enabled || !host || !len || !fn) return;
    if (host >= mock_gmem_ptr_buffer && host < mock_gmem_ptr_buffer + 0x3000) {
        const size_t base = (size_t)(host - mock_gmem_ptr_buffer);
        const size_t max_len = 0x3000u - base;
        const size_t clamped = len > max_len ? max_len : (size_t)len;
        const size_t p0 = base >> 12, p1 = (base + clamped - 1u) >> 12;
        int in = 0;
        size_t run_pg = 0;
        for (size_t p = p0; p <= p1 + 1u; p++) {
            int dirty = 0;
            if (p <= p1) {
                for (size_t s = p * 64u; s < (p + 1u) * 64u && s < 192u; s++) {
                    if (mock_ww_slot_clock[s] > since) {
                        dirty = 1;
                        break;
                    }
                }
            }
            if (dirty && !in) {
                run_pg = p;
                in = 1;
            } else if (!dirty && in) {
                const size_t a = (run_pg << 12) > base ? (run_pg << 12) - base : 0;
                const size_t b = (p << 12) < base + clamped ? (p << 12) - base : clamped;
                if (b > a) fn(user, (u64)a, (u64)(b - a));
                in = 0;
            }
        }
    }
}

u64 gmmu_run(u64 gva, u64 max, u64* cpu) {
    if (cpu) *cpu = gva;
    return max;
}

static int mock_queue_submit_calls;
static VkQueue mock_submit_queue;
static uint32_t mock_submit_submit_count, mock_submit_cb_count;
static VkCommandBuffer mock_submit_cbs[MOCK_MAX_CBS];
static VkFence mock_submit_fence;
static VkResult mock_queue_submit_result;

static VkSemaphoreSubmitInfo last_wait, last_signal;
static u32 waits_seen, signals_seen;

static VkResult mock_vkQueueSubmit2(VkQueue queue, uint32_t submit_count, const VkSubmitInfo2* submits, VkFence fence) {
    mock_queue_submit_calls++;
    mock_submit_queue = queue;
    mock_submit_submit_count = submit_count;
    mock_submit_cb_count = 0;
    mock_submit_fence = fence;
    mock_submit_queue_lock_depth = mock_vk_queue_lock_depth;
    CHECK(mock_vk_queue_lock_depth > 0);
    if (submits && submit_count > 0) {
        const VkSubmitInfo2* s = &submits[0];
        waits_seen = s->waitSemaphoreInfoCount;
        signals_seen = s->signalSemaphoreInfoCount;
        if (waits_seen) last_wait = s->pWaitSemaphoreInfos[0];
        if (signals_seen) last_signal = s->pSignalSemaphoreInfos[0];
        mock_submit_cb_count = s->commandBufferInfoCount;
        if (s->commandBufferInfoCount) CHECK(s->pCommandBufferInfos != NULL);
        const uint32_t n = s->commandBufferInfoCount < MOCK_MAX_CBS ? s->commandBufferInfoCount : MOCK_MAX_CBS;
        for (uint32_t i = 0; i < n; i++) mock_submit_cbs[i] = s->pCommandBufferInfos[i].commandBuffer;
    }
    return mock_queue_submit_result;
}

PFN_vkQueueSubmit2 vkQueueSubmit2 = mock_vkQueueSubmit2;

/* ------------------------------------------------------------ Range and alias mocks */
void gmem_read_code_raw(u64 gva, void* dst, u64 size) {
    (void)gva;
    if (dst && size) memset(dst, 0, (size_t)size);
}

static int mock_gmmu_aliases_batch_calls;
void gmmu_aliases(u64 cpu, u64 size, void (*fn)(void* ctx, u64 gva, u64 n), void* ctx) {
    if (!size || !fn) return;
    const u64 end = cpu + size;
    for (size_t i = 0; i < mock_gmmu_runs_n; i++) {
        const u64 rlo = mock_gmmu_runs[i].cpu;
        const u64 rhi = rlo + mock_gmmu_runs[i].size;
        const u64 a = rlo > cpu ? rlo : cpu;
        const u64 b = rhi < end ? rhi : end;
        if (a < b) fn(ctx, mock_gmmu_runs[i].gva + (a - rlo), b - a);
    }
}
void gmmu_aliases_batch(const u64* cpu, const u64* size, u32 count,
                        void (*fn)(void* ctx, u64 gva, u64 n), void* ctx) {
    CHECK(mock_vk_lock_depth == 0);
    mock_gmmu_aliases_batch_calls++;
    for (u32 i = 0; i < count; i++) gmmu_aliases(cpu[i], size[i], fn, ctx);
}

static asagiri_result mock_range_read_result = ASAGIRI_RESULT_OK;
static asagiri_range mock_range_read_last;
static asagiri* mock_range_read_instance;
static int mock_range_read_fallen_back, mock_range_write_calls, writes_before_read;

asagiri_result asagiri_range_need_read(asagiri* instance, const asagiri_range* range) {
    writes_before_read = mock_range_write_calls;
    mock_range_read_calls++;
    mock_range_read_instance = instance;
    if (range) mock_range_read_last = *range;
    mock_range_read_fallen_back = __atomic_load_n(&g_asagiri_fallen_back, __ATOMIC_ACQUIRE);
    return mock_range_read_result;
}

static int ring_stress;
static u64 next_seq[3];
static asagiri_range mock_range_write_last;
static asagiri_range mock_range_write_log[16];

asagiri_result asagiri_range_need_write(asagiri* instance, const asagiri_range* range) {
    if (ring_stress) {
        const u64 id = range->length - 1;
        CHECK(id < 3 && range->address == ++next_seq[id]);
        return ASAGIRI_RESULT_OK;
    }
    (void)instance;
    if (range) {
        mock_range_write_last = *range;
        if (mock_range_write_calls >= 0 && mock_range_write_calls < 16)
            mock_range_write_log[mock_range_write_calls] = *range;
    }
    mock_range_write_calls++;
    return ASAGIRI_RESULT_OK;
}

int nvn_pool_range_fits(u64 pool_size, u64 offset, u64 size) {
    return offset <= pool_size && size <= pool_size - offset;
}

u64 nvn_memory_pool_map(u32 flags, u64 cpu_va) {
    (void)flags;
    return cpu_va;
}

VkResult vk_submit_external_cbs_ex(const VkCommandBuffer* cbs, u32 count,
                                   const VkSemaphoreSubmitInfo* waits, u32 wait_count,
                                   const VkSemaphoreSubmitInfo* signals, u32 signal_count,
                                   VkFence fence) {
    CHECK(count <= MOCK_MAX_CBS);
    VkCommandBufferSubmitInfo cb_infos[MOCK_MAX_CBS];
    const uint32_t n = count < MOCK_MAX_CBS ? count : MOCK_MAX_CBS;
    for (uint32_t i = 0; i < n; i++) {
        cb_infos[i] = (VkCommandBufferSubmitInfo){
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
            .commandBuffer = cbs[i],
        };
    }
    const VkSubmitInfo2 si = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .commandBufferInfoCount = n,
        .pCommandBufferInfos = n ? cb_infos : NULL,
        .waitSemaphoreInfoCount = wait_count,
        .pWaitSemaphoreInfos = waits,
        .signalSemaphoreInfoCount = signal_count,
        .pSignalSemaphoreInfos = signals,
    };
    vk_queue_lock();
    const VkResult r = vkQueueSubmit2(g_vk.gfx, 1u, &si, fence);
    vk_queue_unlock();
    return r;
}

VkResult vk_submit_external_cbs(const VkCommandBuffer* cbs, u32 count, VkFence fence) {
    CHECK(count && cbs);
    return vk_submit_external_cbs_ex(cbs, count, NULL, 0, NULL, 0, fence);
}

static void wait_present_signal(uint32_t n, const VkFence* fences) {
    CHECK(n == 1 && fences[0] == (VkFence)(uintptr_t)mock_submission.completion_fence);
    CHECK(target_ready && g_asagiri_active_calls == 1 && !mock_vk_queue_lock_depth);
    CHECK(g_asagiri_present_ready_frame >= mock_submission.frame_number && g_asagiri_in_flight &&
          g_asagiri_drain_active);
}

static void test_present(void) {
    int shown = -1;
    const uint64_t handle = 1;
    NvnAsagiriSubmitReq req = {.is_frame_last = 1, .has_syncpoint = 1, .syncpoint_id = 12,
                               .present_texture = 0x1abcdef90, .present_generation = 7,
                               .present_width = 1920, .present_height = 1080,
                               .present_crop = {2, 4, 1000, 700}, .presented = &shown};
    mock_submit_result = ASAGIRI_RESULT_OK;
    mock_serialize_calls = 0;
    const int before = increments;
    const uint64_t first = g_asagiri_frame_number;
    mock_wait_hook = wait_present_signal;
    for (int i = 0; i < 6; ++i) {
        target_inline = i & 1;
        req.handles = target_inline ? &handle : NULL;
        req.count = target_inline;
        target_invalid = i == 3 ? 1 : i == 4 ? 2 : 0;
        target_copy_failed = i == 5;
        target_result = i == 2 ? ASAGIRI_RESULT_UNSUPPORTED : ASAGIRI_RESULT_OK;
        /* Publish the target before GPU completion. A successful copy has
           its own wait. Every fallback must wait for the producer fence. */
        target_defer_done = i != 0;
        target_close_admission = i == 5;
        target_expected_waits = mock_fences_waited + (i >= 2);
        shown = -1;
        CHECK(nvn_asagiri_submit_frame_ex(&req));
        CHECK(shown == (i < 2));
        CHECK(!g_asagiri_active_calls && !g_asagiri_drain_active);
        if (target_close_admission) {
            asagiri_active_store(1);
            __atomic_store_n(&g_asagiri_shutting_down, 0, __ATOMIC_SEQ_CST);
        }
        if (target_defer_done) {
            CHECK(increments == before + i && g_asagiri_in_flight);
            mock_info.callbacks.submission_done(NULL, mock_submission.sync_token);
        }
        CHECK(signals_seen == 1 && last_signal.value == 0 && (uintptr_t)last_signal.semaphore == signal_handle);
        CHECK(last_signal.stageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
        CHECK(increments == before + i + 1 && last_sync == 12);
        /* W12-B1: shown==1 pools ready_sem (i=0 creates, i=1 reuses); i=2..5 fail (!shown) and destroy immediately. */
        const int expect_created = i <= 2 ? 1 : i - 1;
        const int expect_destroyed = i < 2 ? 0 : i - 1;
        CHECK(target_created == expect_created && target_destroyed == expect_destroyed);
        CHECK(target_acquires == i + 1 && target_releases == i + (i < 2));
        CHECK(g_asagiri_frame_number == first + i + 1 && !g_asagiri_in_flight);
        CHECK(mock_submission.command_list_count == req.count + 1u && mock_submission.command_lists != NULL);
        CHECK(mock_submission_lists[0].length == ASAGIRI_PRESENT_BIND_BYTES);
    }
    mock_wait_hook = NULL;
    target_defer_done = target_close_admission = 0;
    target_expected_waits = mock_fences_waited;
    CHECK(target_copies == 3 && target_waits == 3 && target_signals == 6 + (first > 0));
    shown = -1;
    NvnAsagiriSubmitReq bad_req = req;
    bad_req.present_width = 0;
    CHECK(!nvn_asagiri_submit_frame_ex(&bad_req) && !shown);
    bad_req = req;
    bad_req.present_height = 0;
    CHECK(!nvn_asagiri_submit_frame_ex(&bad_req) && !shown);
    target_no_memory = 1;
    CHECK(!nvn_asagiri_submit_frame_ex(&req) && !shown);
    target_no_memory = 0;
    mock_submit_result = ASAGIRI_RESULT_INVALID_ARGUMENT;
    CHECK(!nvn_asagiri_submit_frame_ex(&req) && !shown);
    /* Pre-submit INVALID_ARGUMENT pools its unsignaled semaphore until shutdown destroys it. */
    CHECK(target_created == 5 && target_destroyed == 4 && g_asagiri_sem_pool_count == 1 && target_acquires == 6);
    CHECK(g_asagiri_present_ready_frame == first + 6 && !g_asagiri_in_flight && increments == before + 6);
    CHECK(g_asagiri_frame_number == first + 6 && !g_own_watch_any);
    mock_submit_result = ASAGIRI_RESULT_OK;
    nvn_asagiri_shutdown();
    CHECK(target_destroyed == target_created && g_asagiri_sem_pool_count == 0);
    CHECK(g_asagiri_present_ready_frame == 0);
}

static void test_frame_sync(void) {
    const uint64_t handle = 1;
    NvnAsagiriSubmitReq req = {.handles = &handle, .count = 1, .has_syncpoint = 1, .syncpoint_id = 7};
    mock_submit_result = ASAGIRI_RESULT_OK;
    mock_serialize_calls = 0;
    for (int i = 0; i < 4; ++i) {
        req.is_frame_last = i == 2;
        sync_done = i == 1;
        CHECK(nvn_asagiri_submit_frame_ex(&req));
        CHECK(mock_submission.is_frame_last == (unsigned)(i == 2));
        CHECK(mock_submission.frame_number == (i == 3 ? 2u : 1u));
        if (!sync_done) {
            CHECK(increments == i);
            asagiri_cb_submission_done(NULL, mock_submission.sync_token);
        }
        CHECK(increments == i + 1 && last_sync == 7);
    }
    req.is_frame_last = sync_done = 1;
    mock_submit_result = ASAGIRI_RESULT_INVALID_ARGUMENT;
    CHECK(!nvn_asagiri_submit_frame_ex(&req));
    CHECK(increments == 4 && g_asagiri_frame_number == 1);
    mock_submit_result = ASAGIRI_RESULT_OK;
    sync_done = 0;
    req.wait_semaphore = 0xaaa;
    req.wait_value = 42;
    req.wait_stage_mask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    req.signal_semaphore = 0xbbb;
    req.signal_value = 43;
    CHECK(nvn_asagiri_submit_frame_ex(&req));
    CHECK(mock_submission.frame_number == 2 && mock_submission.wait_semaphore_count == 1 &&
          mock_submission.signal_semaphore_count == 1 && wait_handle == 0xaaa && signal_handle == 0xbbb);
    asagiri_cb_command_buffers_ready(NULL, mock_submission.sync_token, NULL, 0);
    CHECK(!mock_submit_cb_count && mock_submit_fence == mock_created_fence && waits_seen == 1 && signals_seen == 1);
    CHECK((uintptr_t)last_wait.semaphore == 0xaaa && last_wait.value == 42 && last_wait.stageMask == req.wait_stage_mask);
    CHECK((uintptr_t)last_signal.semaphore == 0xbbb && last_signal.value == 43 &&
          last_signal.stageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    nvn_asagiri_shutdown();
    CHECK(increments == 5 && last_sync == 7);
    mock_fences_reset = mock_fences_waited = 0;
    mock_queue_submit_calls = 0;
}

/* ------------------------------------------------------------ tests */
static void set_vulkan_handles(void) {
    memset(&g_vk, 0, sizeof g_vk);
    g_vk.dev = (VkDevice)(uintptr_t)0x5a;
    g_vk.gfx = (VkQueue)(uintptr_t)0x6b;
    g_vk.gfx_family = 7u;
}

static void test_inactive(void) {
    const uint64_t handles[1] = {0x1001};
    CHECK(nvn_asagiri_active() == 0);
    CHECK(nvn_asagiri_fallen_back() == 0);
    CHECK(nvn_asagiri_submit_frame(handles, 1, 1) == 0);
    CHECK(mock_find_calls == 0);
    CHECK(mock_serialize_calls == 0);
    CHECK(mock_fence_create_calls == 0);
    CHECK(mock_submit_calls == 0);
}

static void start_asagiri(void) {
    g_nvn_asagiri_native = 1;
    mock_create_calls = 0;
    mock_create_result = ASAGIRI_RESULT_OK;
    mock_created = NULL;
    memset(&mock_info, 0, sizeof mock_info);
    mock_memory_properties_calls = 0;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == 1);
    CHECK(nvn_asagiri_active() == 1);
    CHECK(mock_memory_properties_calls == 1);
    CHECK(mock_info.host_memory_type_index == 0u);
    CHECK(mock_info.host_memory_coherent == 1u);
    CHECK(mock_info.callbacks.command_buffers_ready != NULL);
    CHECK(mock_info.callbacks.submission_done != NULL);
    CHECK(mock_info.callbacks.submit_readback != NULL);
    CHECK(mock_info.callbacks.range_gpu_written != NULL);
}

static void test_submit_ok(void) {
    const uint64_t handles[2] = {0x2001, 0x2002};
    mock_find_calls = mock_serialize_calls = mock_buffer_free_calls = 0;
    mock_fence_create_calls = mock_fence_destroy_calls = 0;
    mock_submit_calls = 0;
    mock_lists_lock_depth = 0;
    mock_submit_result = ASAGIRI_RESULT_OK;
    mock_created_fence = (VkFence)(uintptr_t)0x1111;
    mock_vk_rec_sync_calls = 0;
    mock_rec_sync_at_submit = 0;
    const int log_before = mock_log_calls;
    CHECK(nvn_asagiri_submit_frame(handles, 2, 1) == 1);
    CHECK(mock_vk_rec_sync_calls == 1);
    CHECK(mock_rec_sync_at_submit == 1);
    CHECK(mock_find_calls == 2);
    CHECK(mock_serialize_calls == 2);
    CHECK(mock_lists_lock_depth == 0);
    CHECK(mock_fence_create_calls == 1);
    CHECK(mock_fence_destroy_calls == 0);
    CHECK(mock_submit_calls == 1);
    CHECK(mock_submitted_instance == mock_created);
    CHECK(mock_submission.size == sizeof(asagiri_submission));
    CHECK(mock_submission.version == ASAGIRI_INTERFACE_VERSION);
    CHECK(mock_submission.command_list_count == 2);
    CHECK(mock_submission.sync_token != 0);
    CHECK(mock_submission.frame_number != 0);
    CHECK(mock_submission.wait_semaphores == NULL);
    CHECK(mock_submission.wait_semaphore_count == 0);
    CHECK(mock_submission.signal_semaphores == NULL);
    CHECK(mock_submission.signal_semaphore_count == 0);
    CHECK(mock_submission.targets == NULL);
    CHECK(mock_submission.target_count == 0);
    CHECK(mock_submission.completion_fence == (asagiri_vulkan_handle)(uintptr_t)mock_created_fence);
    CHECK(mock_submission.is_frame_last == 1);
    for (uint32_t i = 0; i < 2; i++) {
        CHECK(mock_submission_lists[i].size == sizeof(asagiri_command_list));
        CHECK(mock_submission_lists[i].version == ASAGIRI_INTERFACE_VERSION);
        CHECK(mock_submission_lists[i].data == mock_expected_data[i]);
        CHECK(mock_submission_lists[i].length == mock_expected_used[i]);
    }
    CHECK(mock_buffer_free_calls == 0);
    CHECK(mock_log_calls == log_before);
    const uint64_t token = mock_submission.sync_token;

    const asagiri_vulkan_handle cbs[2] = {0xa1, 0xa2};
    mock_vk_lock_calls = mock_vk_unlock_calls = 0;
    mock_vk_queue_lock_calls = mock_vk_queue_unlock_calls = 0;
    mock_vk_queue_lock_depth = 0;
    mock_queue_submit_calls = 0;
    mock_info.callbacks.command_buffers_ready(NULL, token, cbs, 2);
    CHECK(mock_vk_lock_calls == 0 && mock_vk_unlock_calls == 0);
    CHECK(mock_vk_queue_lock_calls == 1);
    CHECK(mock_vk_queue_unlock_calls == 1);
    CHECK(mock_vk_queue_lock_depth == 0);
    CHECK(mock_submit_queue_lock_depth == 1);
    CHECK(mock_queue_submit_calls == 1);
    CHECK(mock_submit_queue == g_vk.gfx);
    CHECK(mock_submit_submit_count == 1);
    CHECK(mock_submit_cb_count == 2);
    CHECK(mock_submit_cbs[0] == (VkCommandBuffer)(uintptr_t)cbs[0]);
    CHECK(mock_submit_cbs[1] == (VkCommandBuffer)(uintptr_t)cbs[1]);
    CHECK(mock_submit_fence == mock_created_fence);
    CHECK(mock_fatal_calls == 0);

    const uint32_t counts[] = {1, 16, 17, 32};
    asagiri_vulkan_handle batch[MOCK_MAX_CBS];
    for (unsigned i = 0; i < MOCK_MAX_CBS; i++) batch[i] = 0x100 + i;
    for (unsigned i = 0; i < sizeof counts / sizeof *counts; i++) {
        mock_allocations = 0;
        mock_info.callbacks.command_buffers_ready(NULL, token, batch, counts[i]);
        CHECK(mock_allocations == (counts[i] > 16));
        CHECK(mock_submit_cb_count == counts[i] && mock_submit_fence == mock_created_fence);
        for (unsigned j = 0; j < counts[i]; j++)
            CHECK(mock_submit_cbs[j] == (VkCommandBuffer)(uintptr_t)batch[j]);
    }

    mock_info.callbacks.submission_done(NULL, token);
    CHECK(!mock_fence_destroy_calls && !mock_fences_reset && g_asagiri_fence_pool_count == 1);
    CHECK(g_asagiri_scratch.cap == 2 && g_asagiri_in_flight == NULL);
    void* data = g_asagiri_scratch.buffers[0].data;
    mock_serialize_calls = 0;
    CHECK(nvn_asagiri_submit_frame(handles, 2, 1));
    CHECK(mock_fence_create_calls == 1 && mock_fences_reset == 1);
    CHECK(g_asagiri_scratch.buffers[0].data == data);
    mock_info.callbacks.submission_done(NULL, mock_submission.sync_token);
    nvn_asagiri_shutdown();
    CHECK(mock_fence_destroy_calls == 1 && mock_destroyed_fence == mock_created_fence);
    CHECK(!g_asagiri_scratch.buffers && !g_asagiri_scratch.cmd_lists && !g_asagiri_fence_pool_count);
    CHECK(mock_buffer_free_calls == 2);
}

static uint64_t drain_token;
static void during_wait(uint32_t n, const VkFence* fences) {
    CHECK(n == 1 && fences[0] == (VkFence)(uintptr_t)0x1111);
    int destroyed = mock_fence_destroy_calls;
    asagiri_cb_submission_done(NULL, drain_token);
    CHECK(!g_asagiri_fence_pool_count && mock_fence_destroy_calls == destroyed);
}
static unsigned chunk_count;
static void check_chunk(uint32_t n, const VkFence* fences) {
    for (uint32_t i = 0; i < n; ++i) {
        CHECK((uintptr_t)fences[i] == 35 - chunk_count);
        if (++chunk_count > 35) abort();
    }
}

static void test_drain_submitted_and_deferred_fence(void) {
    start_asagiri();
    const u64 handle = 1;
    mock_serialize_calls = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 0));
    drain_token = mock_submission.sync_token;
    asagiri_cb_command_buffers_ready(NULL, drain_token, NULL, 0);
    mock_created_fence = (VkFence)(uintptr_t)0x2222;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 0));
    mock_wait_hook = during_wait;
    /* A failed frame must still drain the previously submitted work before legacy replay. */
    __atomic_store_n(&g_asagiri_fallen_back, 1, __ATOMIC_RELEASE);
    nvn_asagiri_drain_submitted();
    __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);
    CHECK(g_asagiri_fence_pool_count == 1 && !g_asagiri_drain_active && !g_asagiri_deferred_fences);
    nvn_asagiri_drain_submitted();
    CHECK(mock_fences_waited == 1);
    /* The second job was still recording. It reaches the driver as soon
       as the GPU thread releases the lock to let the worker proceed. */
    mock_wait_hook = NULL;
    ready_on_unlock = mock_submission.sync_token;
    __atomic_store_n(&g_asagiri_fallen_back, 1, __ATOMIC_RELEASE);
    nvn_asagiri_drain_queue();
    __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);
    CHECK(!ready_on_unlock && mock_fences_waited == 2);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    for (uintptr_t i = 1; i <= 35; ++i) {
        AsagiriInFlight* e = calloc(1, sizeof *e);
        e->fence = (VkFence)i;
        e->submitted_to_queue = 1;
        asagiri_in_flight_add(e);
    }
    mock_wait_hook = check_chunk;
    fail_snapshot = 1;
    nvn_asagiri_drain_submitted();
    fail_snapshot = 0;
    CHECK(chunk_count == 35 && mock_fences_waited == 5);
    mock_wait_hook = NULL;
    while (g_asagiri_in_flight) asagiri_cb_submission_done(NULL, g_asagiri_in_flight->sync_token);
    nvn_asagiri_shutdown();
    mock_fences_waited = 0;
}

static void test_scratch_limits(void) {
    AsagiriSubmitScratch first, other;
    CHECK(asagiri_scratch_take(1, &first));
    first.buffers[0].data = malloc(8);
    first.buffers[0].cap = 8;
    void* data = first.buffers[0].data;
    asagiri_scratch_put(&first);

    /* Fail the second allocation during growth. The old buffer must still be usable. */
    fail_allocation = mock_allocations + 2;
    CHECK(!asagiri_scratch_take(2, &first));
    fail_allocation = 0;
    CHECK(asagiri_scratch_take(2, &first));
    CHECK(first.buffers[0].data == data && !first.buffers[1].data);
    CHECK(asagiri_scratch_take(1, &other));
    CHECK(first.buffers != other.buffers);
    first.buffers[0].cap = ASAGIRI_SCRATCH_BUFFER_KEEP_MAX + 1;
    asagiri_scratch_put(&first);
    asagiri_scratch_put(&other);
    CHECK(g_asagiri_scratch.cap == 2 && !g_asagiri_scratch.buffers[0].data);
    CHECK(asagiri_scratch_take(ASAGIRI_SCRATCH_SLOTS_KEEP_MAX + 1, &first));
    asagiri_scratch_put(&first);
    CHECK(!g_asagiri_scratch.cap);
}

#ifdef _WIN32
static DWORD WINAPI scratch_return(void* arg) {
#else
static void* scratch_return(void* arg) {
#endif
    asagiri_scratch_put(arg);
    return 0;
}

static void test_extended_scratch(void) {
    const uint32_t slots[] = {64, 65, 77, 78, 128, 129};
    AsagiriSubmitScratch s, other;
    CHECK(!g_asagiri_scratch.cap);
    g_asagiri_scratch_keep = 1;
    for (unsigned i = 0; i < sizeof slots / sizeof *slots; ++i) {
        uint32_t n = slots[i];
        CHECK(asagiri_scratch_take(n, &s));
        NvnAsagiriBuffer* b = &s.buffers[n - 1];
        b->data = malloc(32);
        b->cap = 32;
        b->used = 17;
        b->ops = 2;
        b->tex_gens_baked = b->has_bind_side = b->has_texture_binds = 1;
        b->tex_bind_count = b->tex_bind_cap = 1;
        b->tex_bind_offsets = malloc(sizeof *b->tex_bind_offsets);
        b->tex_bind_epochs = malloc(sizeof *b->tex_bind_epochs);
        b->tex_checks = malloc(sizeof *b->tex_checks);
        b->tex_valid_obj_epoch = 99;
        void* data = b->data;
        s.cmd_lists[0].data = data;
        asagiri_scratch_put(&s);
        CHECK(!s.buffers && !s.cmd_lists);
        if (n == 129) {
            CHECK(!g_asagiri_scratch.cap);
            continue;
        }
        CHECK(g_asagiri_scratch.cap == n);
        unsigned before = mock_allocations;
        CHECK(asagiri_scratch_take(n, &s));
        CHECK(before == mock_allocations);
        b = &s.buffers[n - 1];
        CHECK(b->data == data && b->cap == 32);
        if (n == 64) {
            CHECK(b->used == 17 && b->tex_bind_offsets);
        } else {
            CHECK(!s.cmd_lists[0].data && !b->used && !b->ops && !b->tex_bind_count && !b->tex_bind_cap);
            CHECK(!b->tex_bind_offsets && !b->tex_checks && !b->tex_bind_epochs && !b->tex_valid_obj_epoch);
            CHECK(!b->tex_gens_baked && !b->has_bind_side && !b->has_texture_binds);
        }
        asagiri_scratch_free(&s);
    }

    for (int delta = -1; delta <= 1; ++delta) {
        CHECK(asagiri_scratch_take(77, &s));
        CHECK(asagiri_scratch_reserve_lists(&s, 512));
        size_t overhead = 77 * sizeof *s.buffers + 512 * sizeof *s.cmd_lists;
        s.buffers[0].cap = 4194304;
        s.buffers[76].cap = 4194304 - overhead + delta;
        s.buffers[0].data = malloc(s.buffers[0].cap);
        s.buffers[76].data = malloc(s.buffers[76].cap);
        asagiri_scratch_put(&s);
        CHECK(g_asagiri_scratch.cap == (delta <= 0 ? 77u : 0u));
        if (delta <= 0) {
            CHECK(g_asagiri_scratch.cmd_lists_cap == 512 && g_asagiri_scratch.buffers[0].data);
            asagiri_scratch_free(&g_asagiri_scratch);
        }
    }
    CHECK(asagiri_scratch_take(78, &s));
    CHECK(asagiri_scratch_reserve_lists(&s, 513));
    s.buffers[1].data = malloc(4194305);
    s.buffers[1].cap = 4194305;
    asagiri_scratch_put(&s);
    CHECK(g_asagiri_scratch.cap == 78 && !g_asagiri_scratch.buffers[1].data);
    CHECK(!g_asagiri_scratch.cmd_lists_cap && !g_asagiri_scratch.cmd_lists);
    fail_allocation = mock_allocations + 2;
    CHECK(!asagiri_scratch_take(128, &s));
    fail_allocation = 0;
    CHECK(g_asagiri_scratch.cap == 78);
    CHECK(asagiri_scratch_take(78, &s) && asagiri_scratch_take(77, &other));
    CHECK(s.buffers != other.buffers);
    scratch_thread_test = 1;
#ifdef _WIN32
    HANDLE thread = CreateThread(NULL, 0, scratch_return, &other, 0, NULL);
    CHECK(thread != NULL);
    asagiri_scratch_put(&s);
    CHECK(WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(thread);
#else
    pthread_t thread;
    CHECK(!pthread_create(&thread, NULL, scratch_return, &other));
    asagiri_scratch_put(&s);
    CHECK(!pthread_join(thread, NULL));
#endif
    scratch_thread_test = 0;
    CHECK(!s.buffers && !other.buffers);
    CHECK(g_asagiri_scratch.cap == 78 || g_asagiri_scratch.cap == 77);
    CHECK(asagiri_scratch_take(77, &s));
    __atomic_store_n(&g_asagiri_shutting_down, 1, __ATOMIC_SEQ_CST);
    asagiri_scratch_put(&s);
    CHECK(!g_asagiri_scratch.cap);
    __atomic_store_n(&g_asagiri_shutting_down, 0, __ATOMIC_SEQ_CST);
    CHECK(asagiri_scratch_take(77, &s));
    asagiri_scratch_put(&s);
    nvn_asagiri_shutdown();
    CHECK(!g_asagiri_scratch.cap && !g_asagiri_scratch_keep);
}

static void test_submit_readback_fence_ownership(void) {
    CHECK(mock_info.callbacks.submit_readback != NULL);
    if (!mock_info.callbacks.submit_readback) return;
    mock_fence_create_calls = mock_fence_destroy_calls = 0;
    mock_vk_lock_calls = mock_vk_unlock_calls = 0;
    mock_vk_queue_lock_calls = mock_vk_queue_unlock_calls = 0;
    mock_vk_queue_lock_depth = 0;
    mock_queue_submit_calls = 0;
    mock_queue_submit_result = VK_SUCCESS;
    const asagiri_vulkan_handle command_buffer = (asagiri_vulkan_handle)(uintptr_t)0x5151;
    const asagiri_vulkan_handle fence = (asagiri_vulkan_handle)(uintptr_t)0x6161;
    CHECK(mock_info.callbacks.submit_readback(NULL, command_buffer, fence) == ASAGIRI_RESULT_OK);
    CHECK(mock_vk_lock_calls == 0 && mock_vk_unlock_calls == 0);
    CHECK(mock_vk_queue_lock_calls == 1 && mock_vk_queue_unlock_calls == 1);
    CHECK(mock_vk_queue_lock_depth == 0 && mock_submit_queue_lock_depth == 1);
    CHECK(mock_queue_submit_calls == 1);
    CHECK(mock_submit_fence == (VkFence)(uintptr_t)fence);
    CHECK(mock_submit_cb_count == 1u);
    CHECK(mock_submit_cbs[0] == (VkCommandBuffer)(uintptr_t)command_buffer);
    CHECK(mock_fence_destroy_calls == 0);
}

static void test_unsupported_and_fallback(void) {
    const uint64_t handles[1] = {0x3001};
    mock_find_calls = mock_serialize_calls = mock_buffer_free_calls = 0;
    mock_fence_create_calls = mock_fence_destroy_calls = 0;
    mock_submit_calls = 0;
    mock_warn_calls = 0;
    mock_last_warn[0] = '\0';
    mock_created_fence = (VkFence)(uintptr_t)0x2222;
    mock_submit_result = ASAGIRI_RESULT_UNSUPPORTED;
    mock_range_read_calls = 0;
    mock_range_read_fallen_back = -1;
    CHECK(nvn_asagiri_submit_frame(handles, 1, 1) == 0);
    CHECK(mock_range_read_calls == 1);
    CHECK(mock_range_read_instance == mock_created);
    CHECK(mock_range_read_last.address == ASAGIRI_RANGE_ALL_ADDRESS);
    CHECK(mock_range_read_last.length == ASAGIRI_RANGE_ALL_LENGTH);
    CHECK(mock_range_read_fallen_back == 0);
    CHECK(mock_fence_create_calls == 1);
    CHECK(mock_submit_calls == 1);
    CHECK(mock_fence_destroy_calls == 1);
    CHECK(mock_destroyed_fence == mock_created_fence);
    CHECK(!mock_buffer_free_calls && !g_asagiri_fence_pool_count && mock_fences_waited == 1);
    CHECK(mock_warn_calls == 1);
    CHECK(strstr(mock_last_warn, "unsupported op") != NULL);
    CHECK(nvn_asagiri_fallen_back() == 1);
    CHECK(g_asagiri_in_flight == NULL);

    const int find_before = mock_find_calls, serialize_before = mock_serialize_calls;
    const int fence_before = mock_fence_create_calls, submit_before = mock_submit_calls;
    CHECK(nvn_asagiri_submit_frame(handles, 1, 1) == 0);
    CHECK(nvn_asagiri_fallen_back() == 1);
    CHECK(mock_find_calls == find_before);
    CHECK(mock_serialize_calls == serialize_before);
    CHECK(mock_fence_create_calls == fence_before);
    CHECK(mock_submit_calls == submit_before);
    CHECK(mock_range_read_calls == 1);
}

static void test_budget_exhausted_and_fallback(void) {
    const uint64_t handles[1] = {0x4001};
    __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);
    mock_find_calls = mock_serialize_calls = mock_buffer_free_calls = 0;
    mock_fence_create_calls = mock_fence_destroy_calls = 0;
    mock_submit_calls = 0;
    mock_warn_calls = 0;
    mock_last_warn[0] = '\0';
    mock_created_fence = (VkFence)(uintptr_t)0x3333;
    mock_serialize_budget_exhausted = 1;
    mock_range_read_calls = 0;
    mock_range_read_fallen_back = -1;
    CHECK(nvn_asagiri_submit_frame(handles, 1, 1) == 0);
    mock_serialize_budget_exhausted = 0;
    CHECK(mock_range_read_calls == 1);
    CHECK(mock_range_read_instance == mock_created);
    CHECK(mock_range_read_last.address == ASAGIRI_RANGE_ALL_ADDRESS);
    CHECK(mock_range_read_last.length == ASAGIRI_RANGE_ALL_LENGTH);
    CHECK(mock_range_read_fallen_back == 0);
    CHECK(mock_find_calls == 1);
    CHECK(mock_serialize_calls == 1);
    CHECK(mock_fence_create_calls == 1);
    CHECK(!mock_fence_destroy_calls && g_asagiri_fence_pool_count == 1);
    CHECK(!mock_submit_calls && !mock_buffer_free_calls);
    CHECK(mock_warn_calls == 1);
    CHECK(strstr(mock_last_warn, "op budget exhausted") != NULL);
    CHECK(nvn_asagiri_fallen_back() == 1);
    __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);
    mock_reset_result = VK_ERROR_DEVICE_LOST;
    CHECK(!nvn_asagiri_submit_frame(handles, 1, 1));
    CHECK(!g_asagiri_fence_pool_count && mock_fence_destroy_calls == 1);
    CHECK(mock_destroyed_fence == mock_created_fence && !mock_submit_calls);
    mock_reset_result = VK_SUCCESS;
    CHECK(g_asagiri_in_flight == NULL);
    CHECK(g_asagiri_active_calls == 0);
}

static void test_flat_submit(void) {
    uint8_t data[2][16] = {{1}, {2}};
    flat[0] = (NvnOpList){.asagiri_flat_state = NVN_FLAT_READY,
                          .asagiri_flat = {.data = data[0], .used = 16, .cap = 16, .ops = 1}};
    flat[1] = (NvnOpList){.has_call = 1};
    flat[2] = (NvnOpList){.asagiri_flat_state = NVN_FLAT_READY,
                          .asagiri_flat = {.data = data[1], .used = 16, .cap = 16, .ops = 1}};
    const uint64_t handles[] = {1, 2, 3};
    pin_test = 1;
    for (int i = 0; i < 3; ++i) {
        saturated = i == 2;
        refs = unrefs = lock_calls = shared_lock_calls = mock_serialize_calls = 0;
        mock_submit_result = i == 1 ? ASAGIRI_RESULT_INVALID_ARGUMENT : ASAGIRI_RESULT_OK;
        CHECK(nvn_asagiri_submit_frame(handles, 3, 1) == (i != 1));
        CHECK(lock_calls == 1 && shared_lock_calls == 3 && refs == 2 - saturated && refs == unrefs);
        CHECK(mock_serialize_calls == 1 + saturated);
        if (!saturated) CHECK(mock_submission_lists[0].data == data[0]);
        CHECK(mock_submission_lists[2].data == data[1] && mock_submission_lists[2].length == 16);
        if (i != 1) asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    }
    saturated = 0;
    flat[1].asagiri_flat_state = NVN_FLAT_BUDGET;
    uint64_t many[34];
    for (unsigned i = 0; i < 33; i++) many[i] = 1;
    for (int i = 0; i < 2; i++) {
        refs = unrefs = lock_calls = shared_lock_calls = 0;
        many[33] = i ? 99 : 2;
        CHECK(!nvn_asagiri_submit_frame(many, 34, 1) && nvn_asagiri_fallen_back());
        CHECK(refs == 33 && refs == unrefs && lock_calls == 1 && shared_lock_calls == 34);
        __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);
    }
    /* V4 zero-copy present prepend (Mutant M5): BIND_TARGET_NAME("present") goes in stack cmd_lists[0],
       leaving NVN_FLAT_READY lists untouched at cmd_lists[1..count] with exact pointer identity. */
    {
        flat[1].asagiri_flat_state = NVN_FLAT_NONE;
        int shown = -1;
        NvnAsagiriSubmitReq preq = {.handles = handles, .count = 3, .is_frame_last = 1,
                                    .present_texture = 0x1abcdef90ull, .present_generation = 7u,
                                    .present_width = 1920u, .present_height = 1080u,
                                    .present_crop = {2, 4, 1000, 700}, .presented = &shown};
        refs = unrefs = lock_calls = shared_lock_calls = mock_serialize_calls = 0;
        mock_submit_result = ASAGIRI_RESULT_OK;
        target_inline = 1;
        target_result = ASAGIRI_RESULT_OK;
        target_defer_done = 0;
        target_invalid = target_copy_failed = 0;
        target_expected_waits = mock_fences_waited;
        CHECK(nvn_asagiri_submit_frame_ex(&preq) == 1);
        CHECK(shown == 1);
        CHECK(mock_submission.command_list_count == 4u);
        CHECK(mock_submission_lists[0].length == ASAGIRI_PRESENT_BIND_BYTES);
        CHECK(mock_submission_lists[1].data == data[0] && mock_submission_lists[1].length == 16u);
        CHECK(mock_submission_lists[3].data == data[1] && mock_submission_lists[3].length == 16u);
        CHECK(lock_calls == 1 && shared_lock_calls == 3 && refs == 2 && refs == unrefs && mock_serialize_calls == 1);
        target_inline = 0;
        target_created = target_destroyed = target_acquires = target_releases = 0;
        target_copies = target_waits = target_signals = 0;
    }
    pin_test = 0;
    nvn_asagiri_shutdown();
}

static void test_shutdown_timeout_leaks(void) {
    __atomic_store_n(&g_asagiri_active_calls, 1, __ATOMIC_SEQ_CST);
    const int destroy_before = mock_destroy_calls;
    mock_warn_calls = 0;
    mock_last_warn[0] = '\0';
    nvn_asagiri_shutdown();
    CHECK(mock_destroy_calls == destroy_before);
    CHECK(g_asagiri_instance != NULL);
    CHECK(nvn_asagiri_active() == 0);
    CHECK(__atomic_load_n(&g_asagiri_active, __ATOMIC_ACQUIRE) == 0);
    CHECK(g_asagiri_shutting_down == 1);
    CHECK(mock_warn_calls == 1);
    CHECK(strstr(mock_last_warn, "instance leaked") != NULL);
    __atomic_store_n(&g_asagiri_active_calls, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_asagiri_shutting_down, 0, __ATOMIC_SEQ_CST);
}

static void test_shutdown_drain(void) {
    __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);
    mock_range_read_result = ASAGIRI_RESULT_OK;
    mock_range_read_calls = 0;
    mock_range_read_calls_at_destroy = 0;
    mock_range_read_fallen_back = -1;
    mock_warn_calls = 0;
    const int destroy_before = mock_destroy_calls;
    nvn_asagiri_shutdown();
    CHECK(mock_destroy_calls == destroy_before + 1);
    CHECK(mock_range_read_calls == 1);
    CHECK(mock_range_read_calls_at_destroy == 1);
    CHECK(mock_range_read_instance == mock_created);
    CHECK(mock_destroyed_instance == mock_created);
    CHECK(mock_range_read_last.address == ASAGIRI_RANGE_ALL_ADDRESS);
    CHECK(mock_range_read_last.length == ASAGIRI_RANGE_ALL_LENGTH);
    CHECK(mock_range_read_fallen_back == 0);
    CHECK(mock_warn_calls == 0);
    CHECK(g_asagiri_instance == NULL);

    start_asagiri();
    mock_range_read_result = ASAGIRI_RESULT_UNSUPPORTED;
    mock_range_read_calls = 0;
    mock_range_read_calls_at_destroy = 0;
    mock_warn_calls = 0;
    mock_last_warn[0] = '\0';
    const int destroy_before_fail = mock_destroy_calls;
    nvn_asagiri_shutdown();
    CHECK(mock_destroy_calls == destroy_before_fail + 1);
    CHECK(mock_range_read_calls == 1);
    CHECK(mock_range_read_calls_at_destroy == 1);
    CHECK(mock_warn_calls == 1);
    CHECK(strstr(mock_last_warn, "pending write drain failed") != NULL);
    mock_range_read_result = ASAGIRI_RESULT_OK;
    CHECK(nvn_asagiri_active() == 0);
}

static void test_bulk_write_flush(void) {
    const uint64_t handle = 1;
    mock_submit_result = ASAGIRI_RESULT_OK;
    mock_serialize_calls = 0;
    mock_range_read_calls = 0;
    mock_range_read_result = ASAGIRI_RESULT_OK;
    mock_written = 0;
    mock_written_all = 0;
    mock_bulk_write_count = 128;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    mock_bulk_write_count = 0;
    CHECK(mock_range_read_calls == 1);
    CHECK(mock_range_read_instance == mock_created);
    CHECK(mock_range_read_last.address == ASAGIRI_RANGE_ALL_ADDRESS);
    CHECK(mock_range_read_last.length == ASAGIRI_RANGE_ALL_LENGTH);
    /* W12-B3: active Asagiri skips per-span gpu_mem_written_cpu() and flushes gpu_mem_written_all() at shutdown. */
    CHECK(mock_written == 0 && mock_written_all == 0);
    CHECK(!g_own_watch_any);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* A failed bulk readback must return 0 without marking gpu_mem_written_cpu or g_asagiri_gmem_skipped. */
    const OwnWatchSpan spans[2] = {{0x100000, 32, 0x100000}, {0x100040, 32, 0x100040}};
    mock_range_read_result = ASAGIRI_RESULT_UNSUPPORTED;
    mock_range_read_calls = 0;
    mock_written = 0;
    CHECK(asagiri_land_all(mock_created, spans, 2) == 0);
    CHECK(mock_range_read_calls == 1 && mock_written == 0);
    mock_range_read_result = ASAGIRI_RESULT_OK;
    nvn_asagiri_shutdown();
    CHECK(mock_written_all == 1);
}

static void test_async_present(void) {
    int shown = -1;
    NvnAsagiriSubmitReq req = {.is_frame_last = 1, .present_texture = 0x1abcdef90, .present_generation = 7,
                               .present_width = 1920, .present_height = 1080,
                               .present_crop = {2, 4, 1000, 700}, .presented = &shown};
    g_nvn_asagiri_async_present = 1;
    async_present_mode = 1;
    async_present_fail = 0;
    target_defer_done = 1;
    target_inline = 0;
    target_invalid = 0;
    target_result = ASAGIRI_RESULT_OK;
    mock_submit_result = ASAGIRI_RESULT_OK;
    mock_serialize_calls = 0;
    target_waits = target_signals = target_acquires = target_releases = target_created = target_destroyed = 0;
    async_wait_calls = async_copy_calls = 0;
    async_sem_head = async_sem_tail = 0;
    async_acquired_sem = VK_NULL_HANDLE;
    target_ready = VK_NULL_HANDLE;

    /* 4 consecutive async presents alternate slots 0, 1, 0, 1 with 0 frame_done waits.
       W12-B1: retiring slot 0 at f=2 pools its semaphore for f=3 (only 3 created across 4 frames, 0 destroyed until shutdown!). */
    for (int f = 0; f < 4; f++) {
        shown = -1;
        CHECK(nvn_asagiri_submit_frame_ex(&req) && shown == 1);
        CHECK(target_waits == 0);
        CHECK(async_copy_calls == f + 1 && async_last_copy_slot == (u32)(f & 1));
        CHECK(async_wait_calls == (f >= 2 ? f - 1 : 0));
        if (f >= 2) CHECK(async_last_wait_slot == (u32)(f & 1));
        CHECK(target_releases == (f >= 2 ? f - 1 : 0));
        CHECK(target_destroyed == 0);
        CHECK(target_created == (f < 3 ? f + 1 : 3));
        asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    }
    /* Shutdown drains both remaining active async present slots + pool BEFORE asagiri_destroy. */
    nvn_asagiri_shutdown();
    CHECK(async_wait_calls == 4 && async_releases_at_destroy == 4 && async_destroys_at_destroy == 3);
    CHECK(target_releases == 4 && target_destroyed == 3 && target_created == 3 && g_asagiri_sem_pool_count == 0);

    /* Fallback when vk_present_asagiri_async fails before submit must drain producer fence and destroy (not pool!). */
    start_asagiri();
    async_present_fail = 1;
    mock_fences_waited = 0;
    shown = -1;
    CHECK(nvn_asagiri_submit_frame_ex(&req) && shown == 0);
    CHECK(mock_fences_waited == 1 && target_releases == 5 && target_destroyed == 4 && target_created == 4 &&
          g_asagiri_sem_pool_count == 0);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    nvn_asagiri_shutdown();

    async_present_fail = 0;
    async_present_mode = 0;
    async_sem_head = async_sem_tail = 0;
    async_acquired_sem = VK_NULL_HANDLE;
    g_nvn_asagiri_async_present = 0;
    target_defer_done = 0;
    target_ready = VK_NULL_HANDLE;
    target_waits = target_signals = target_acquires = target_releases = target_created = target_destroyed = 0;
    target_copies = 0;
    mock_fences_waited = 0;
}

static void test_deferred_async_present(void) {
    /* Strict parser accepts 0, 1, 2 and rejects anything else. */
    int bad = 0;
    CHECK(nvn_asagiri_async_present_parse(NULL, &bad) == 2 && !bad);
    CHECK(nvn_asagiri_async_present_parse("", &bad) == 0 && !bad);
    CHECK(nvn_asagiri_async_present_parse("0", &bad) == 0 && !bad);
    CHECK(nvn_asagiri_async_present_parse("1", &bad) == 1 && !bad);
    CHECK(nvn_asagiri_async_present_parse("2", &bad) == 2 && !bad);
    CHECK(nvn_asagiri_async_present_parse("3", &bad) == 0 && bad == 1);
    CHECK(nvn_asagiri_async_present_parse("-1", &bad) == 0 && bad == 1);
    CHECK(nvn_asagiri_async_present_parse("yes", &bad) == 0 && bad == 1);

    int shown = -1;
    const uint64_t handle = 1;
    NvnAsagiriSubmitReq req = {.is_frame_last = 1, .present_texture = 0x1abcdef90, .present_generation = 7,
                               .present_width = 1920, .present_height = 1080,
                               .present_crop = {2, 4, 1000, 700}, .presented = &shown};
    g_nvn_asagiri_async_present = 2;
    async_present_mode = 1;
    async_present_fail = 0;
    target_defer_done = 1;
    target_defer_ready = 1;
    target_inline = 0;
    target_invalid = 0;
    target_no_memory = 0;
    target_result = ASAGIRI_RESULT_OK;
    mock_submit_result = ASAGIRI_RESULT_OK;
    mock_serialize_calls = 0;
    target_waits = target_signals = target_acquires = target_releases = target_created = target_destroyed = 0;
    async_wait_calls = async_copy_calls = 0;
    async_sem_head = async_sem_tail = 0;
    async_acquired_sem = VK_NULL_HANDLE;
    target_ready = VK_NULL_HANDLE;

    /* T5 (S2-A): Boot warm-up frames 1..16 present immediately under ASYNC_PRESENT=2 and call
       vk_rec_sync() right after vk_present_asagiri_async() returns (kills M5). */
    CHECK(g_asagiri_frame_number == 0);
    target_defer_ready = 0;
    target_defer_done = 0;
    for (unsigned w = 0; w < ASAGIRI_DEFER_WARMUP_FRAMES; w++) {
        shown = -1;
        const int syncs_before = mock_vk_rec_sync_calls;
        CHECK(nvn_asagiri_submit_frame_ex(&req) && shown == 1);
        CHECK(g_asagiri_deferred_present.active == 0);
        CHECK(async_copy_calls == (int)(w + 1u));
        CHECK(mock_vk_rec_sync_calls == syncs_before + 2);
        CHECK(mock_vk_rec_sync_calls == async_rec_sync_at_copy + 1);
    }
    CHECK(g_asagiri_frame_number == ASAGIRI_DEFER_WARMUP_FRAMES);
    /* Drain the 2 warm-up async slots + sem pool before measuring steady-state frames 17+ cleanly. */
    nvn_asagiri_drain_async_present();
    CHECK(target_acquires == (int)ASAGIRI_DEFER_WARMUP_FRAMES &&
          target_releases == (int)ASAGIRI_DEFER_WARMUP_FRAMES &&
          target_created == 3 && target_destroyed == 3 && g_asagiri_sem_pool_count == 0);

    /* Steady-state frames 17+: switch to deferred post-submit overlap. */
    target_defer_done = 1;
    target_defer_ready = 1;
    target_waits = target_signals = target_acquires = target_releases = target_created = target_destroyed = 0;
    async_wait_calls = async_copy_calls = 0;
    async_sem_head = async_sem_tail = 0;
    async_acquired_sem = VK_NULL_HANDLE;
    target_ready = VK_NULL_HANDLE;

    /* Frame 17 returns immediately while worker is still recording (0 waits, 0 display copies). */
    CHECK(nvn_asagiri_submit_frame_ex(&req) && shown == 1);
    const uint64_t tok1 = mock_submission.sync_token;
    const uint64_t frame1 = mock_submission.frame_number;
    const VkSemaphore sem1 = target_ready;
    CHECK(target_waits == 0 && async_copy_calls == 0 && g_asagiri_deferred_present.active == 1);
    CHECK(g_asagiri_present_ready_frame < frame1);

    /* Intermediate non-present flush must NOT wait on or flush Frame 17's deferred present. */
    NvnAsagiriSubmitReq flush_req = {.handles = &handle, .count = 1, .is_frame_last = 0};
    mock_serialize_calls = 0;
    CHECK(nvn_asagiri_submit_frame_ex(&flush_req) == 1);
    const uint64_t flush_tok = mock_submission.sync_token;
    CHECK(target_waits == 0 && async_copy_calls == 0 && g_asagiri_deferred_present.active == 1);
    asagiri_cb_command_buffers_ready(NULL, flush_tok, NULL, 0);
    asagiri_cb_submission_done(NULL, flush_tok);

    /* Worker finishes Frame 17 while Guest prepares Frame 18 -> Frame 18 submits BEFORE flushing Frame 17 (0 waits)
       and skips post-present vk_rec_sync() on steady-state ASYNC_PRESENT>=2 (only pre-submit vk_rec_sync runs). */
    asagiri_cb_command_buffers_ready(NULL, tok1, NULL, 0);
    asagiri_cb_submission_done(NULL, tok1);
    CHECK(g_asagiri_present_ready_frame == frame1);
    shown = -1;
    async_copies_at_submit = -1;
    const int syncs_before_f18 = mock_vk_rec_sync_calls;
    CHECK(nvn_asagiri_submit_frame_ex(&req) && shown == 1);
    const uint64_t tok2 = mock_submission.sync_token;
    const uint64_t frame2 = mock_submission.frame_number;
    CHECK(async_copies_at_submit == 0);
    CHECK(target_waits == 0 && async_copy_calls == 1 && target_acquires == 1 && async_slot_sems[0] == sem1);
    CHECK(mock_vk_rec_sync_calls == syncs_before_f18 + 1 && mock_vk_rec_sync_calls == async_rec_sync_at_copy);
    CHECK(g_asagiri_deferred_present.active == 1 && g_asagiri_present_ready_frame == frame1 && frame2 == frame1 + 1);

    /* nvn_asagiri_drain_queue() flushes deferred Frame 18 to screen WITH post-present vk_rec_sync(). */
    asagiri_cb_command_buffers_ready(NULL, tok2, NULL, 0);
    asagiri_cb_submission_done(NULL, tok2);
    CHECK(g_asagiri_present_ready_frame == frame2);
    const int syncs_before_drain = mock_vk_rec_sync_calls;
    nvn_asagiri_drain_queue();
    CHECK(async_copy_calls == 2 && target_acquires == 2 && g_asagiri_deferred_present.active == 0);
    CHECK(mock_vk_rec_sync_calls == syncs_before_drain + 1 && mock_vk_rec_sync_calls == async_rec_sync_at_copy + 1);

    /* Frame 19 stays deferred; shutdown must flush Frame 19 (acquire+release+destroy), retire slots 0..1
       BEFORE asagiri_destroy, and reset both g_asagiri_frame_number and g_asagiri_present_ready_frame to 0. */
    shown = -1;
    CHECK(nvn_asagiri_submit_frame_ex(&req) && shown == 1);
    const uint64_t tok3 = mock_submission.sync_token;
    CHECK(g_asagiri_deferred_present.active == 1 && async_copy_calls == 2);
    asagiri_cb_command_buffers_ready(NULL, tok3, NULL, 0);
    mock_fences_waited = 0;
    nvn_asagiri_shutdown();
    CHECK(g_asagiri_deferred_present.active == 0 && async_copy_calls == 2 && g_asagiri_present_ready_frame == 0);
    CHECK(g_asagiri_frame_number == 0);
    CHECK(mock_fences_waited == 2 && async_wait_calls == 2);
    CHECK(target_acquires == 3 && target_releases == 3 && target_created == 3 && target_destroyed == 3);
    CHECK(async_releases_at_destroy == 3 && async_destroys_at_destroy == 3);

    /* Re-init after shutdown repeats warm-up on Frame 1 (does not defer), then steady-state refusal checks. */
    start_asagiri();
    target_waits = target_signals = target_acquires = target_releases = target_created = target_destroyed = 0;
    async_wait_calls = async_copy_calls = 0;
    async_sem_head = async_sem_tail = 0;
    async_acquired_sem = VK_NULL_HANDLE;
    target_ready = VK_NULL_HANDLE;
    target_defer_ready = 0;
    target_defer_done = 0;
    shown = -1;
    CHECK(nvn_asagiri_submit_frame_ex(&req) && shown == 1);
    CHECK(g_asagiri_deferred_present.active == 0 && async_copy_calls == 1 && g_asagiri_frame_number == 1);
    /* ASYNC_PRESENT=1 on steady-state frame >= 17 MUST still call post-present vk_rec_sync(). */
    g_asagiri_frame_number = ASAGIRI_DEFER_WARMUP_FRAMES;
    g_nvn_asagiri_async_present = 1;
    shown = -1;
    const int syncs_before_ap1 = mock_vk_rec_sync_calls;
    CHECK(nvn_asagiri_submit_frame_ex(&req) && shown == 1);
    CHECK(mock_vk_rec_sync_calls == syncs_before_ap1 + 2 && mock_vk_rec_sync_calls == async_rec_sync_at_copy + 1);
    g_nvn_asagiri_async_present = 2;
    nvn_asagiri_shutdown();

    /* Early present==1 refusal (vkCreateSemaphore OOM, bad generation, or non-UNSUPPORTED submit failure)
       must flush prior deferred frame so Frame N-1 never displays out of order after legacy Frame N. */
    start_asagiri();
    g_asagiri_frame_number = ASAGIRI_DEFER_WARMUP_FRAMES;
    target_defer_ready = 1;
    target_defer_done = 1;
    target_waits = target_signals = target_acquires = target_releases = target_created = target_destroyed = 0;
    async_wait_calls = async_copy_calls = 0;
    async_sem_head = async_sem_tail = 0;
    async_acquired_sem = VK_NULL_HANDLE;
    target_ready = VK_NULL_HANDLE;
    shown = -1;
    CHECK(nvn_asagiri_submit_frame_ex(&req) && shown == 1);
    const uint64_t tok4 = mock_submission.sync_token;
    asagiri_cb_command_buffers_ready(NULL, tok4, NULL, 0);
    asagiri_cb_submission_done(NULL, tok4);
    target_no_memory = 1;
    const int syncs_before_oom = mock_vk_rec_sync_calls;
    CHECK(nvn_asagiri_submit_frame_ex(&req) == 0);
    target_no_memory = 0;
    CHECK(async_copy_calls == 1 && g_asagiri_deferred_present.active == 0);
    CHECK(mock_vk_rec_sync_calls == syncs_before_oom + 1 && mock_vk_rec_sync_calls == async_rec_sync_at_copy + 1);

    shown = -1;
    CHECK(nvn_asagiri_submit_frame_ex(&req) && shown == 1);
    const uint64_t tok5 = mock_submission.sync_token;
    asagiri_cb_command_buffers_ready(NULL, tok5, NULL, 0);
    asagiri_cb_submission_done(NULL, tok5);
    NvnAsagiriSubmitReq bad_req = req;
    bad_req.present_generation = 0;
    CHECK(nvn_asagiri_submit_frame_ex(&bad_req) == 0);
    CHECK(async_copy_calls == 2 && g_asagiri_deferred_present.active == 0);

    /* Non-UNSUPPORTED submit error (OUT_OF_MEMORY) must also flush prior deferred frame (kills M1). */
    shown = -1;
    CHECK(nvn_asagiri_submit_frame_ex(&req) && shown == 1);
    const uint64_t tok5b = mock_submission.sync_token;
    asagiri_cb_command_buffers_ready(NULL, tok5b, NULL, 0);
    asagiri_cb_submission_done(NULL, tok5b);
    mock_submit_result = ASAGIRI_RESULT_OUT_OF_MEMORY;
    CHECK(nvn_asagiri_submit_frame_ex(&req) == 0);
    mock_submit_result = ASAGIRI_RESULT_OK;
    CHECK(async_copy_calls == 3 && g_asagiri_deferred_present.active == 0);
    nvn_asagiri_shutdown();
    CHECK(target_releases == 3 && target_created == 4 && target_destroyed == 4 && g_asagiri_sem_pool_count == 0);

    /* ASAGIRI_RESULT_UNSUPPORTED fallback drains deferred present cleanly with 0 leaked targets/semaphores. */
    start_asagiri();
    g_asagiri_frame_number = ASAGIRI_DEFER_WARMUP_FRAMES;
    target_waits = target_signals = target_acquires = target_releases = target_created = target_destroyed = 0;
    async_wait_calls = async_copy_calls = 0;
    async_sem_head = async_sem_tail = 0;
    async_acquired_sem = VK_NULL_HANDLE;
    target_ready = VK_NULL_HANDLE;
    shown = -1;
    CHECK(nvn_asagiri_submit_frame_ex(&req) && shown == 1);
    const uint64_t tok6 = mock_submission.sync_token;
    asagiri_cb_command_buffers_ready(NULL, tok6, NULL, 0);
    asagiri_cb_submission_done(NULL, tok6);
    mock_submit_result = ASAGIRI_RESULT_UNSUPPORTED;
    CHECK(nvn_asagiri_submit_frame_ex(&req) == 0);
    mock_submit_result = ASAGIRI_RESULT_OK;
    CHECK(g_asagiri_deferred_present.active == 0 && async_copy_calls == 1);
    CHECK(target_releases == 1 && target_created == 2 && target_destroyed == 2 && g_asagiri_sem_pool_count == 0);
    nvn_asagiri_shutdown();
    __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);

    async_present_fail = 0;
    async_present_mode = 0;
    async_sem_head = async_sem_tail = 0;
    async_acquired_sem = VK_NULL_HANDLE;
    g_nvn_asagiri_async_present = 0;
    target_defer_done = 0;
    target_defer_ready = 0;
    target_ready = VK_NULL_HANDLE;
    target_waits = target_signals = target_acquires = target_releases = target_created = target_destroyed = 0;
    target_copies = 0;
    mock_fences_waited = 0;
}

static void test_lazy_watch_and_dirty_sync(int measured) {
    const uint64_t handle = 1;
    g_nvn_asagiri_lazy_watch = measured ? 2 : 1;
    bridge_diag.on = measured;
    B26Window* w = &bridge_diag.windows[1];
    mock_submit_result = ASAGIRI_RESULT_OK;
    mock_ww_enabled = 1;
    mock_ww_clock = 10;
    memset(mock_ww_slot_clock, 0, sizeof mock_ww_slot_clock);
    /* Seed pre-existing OS GetWriteWatch dirty bits on all 128 spans BEFORE Frame 1. */
    memset(mock_ww_os_dirty, 1, sizeof mock_ww_os_dirty);

    /* Frame 1: 128 GPU writes stay lazy-held (0 readbacks) and pre-existing dirty bits are absorbed
       via exact 4 KiB vk_ww_sweep_hosts_pages without calling vk_ww_new_epoch (0 ww_scanner wakeups).
       Clock advances from 10 -> 138 so wseen refreshes to 138. */
    mock_ww_new_epoch_calls = 0;
    mock_ww_sweep_calls = 0;
    mock_ww_sweep_hosts_sub_calls = 0;
    mock_ww_sweep_hosts_pages_calls = 0;
    mock_ww_page_written_calls = 0;
    mock_ww_written_since_calls = 0;
    mock_serialize_calls = 0;
    mock_range_read_calls = 0;
    mock_range_write_calls = 0;
    mock_bulk_write_count = 128;
    bridge_diag.ordinal[1] = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    mock_bulk_write_count = 0;
    CHECK(mock_range_read_calls == 0 && mock_range_write_calls == 0 && g_own_watch_any);
    CHECK(mock_ww_new_epoch_calls == 0 && mock_ww_sweep_calls == 0 && mock_ww_sweep_hosts_sub_calls == 1 &&
          mock_ww_clock == 138);
    {
        OwnWatchLiveSpan* snap = NULL;
        size_t cap = 0;
        CHECK(own_watch_snapshot_live(&snap, &cap) == 128 && snap[0].wseen == 138u);
        free(snap);
    }
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* Frame 2: W12-B2 WW_BUFFERS=0 lazy_sync sweeps via vk_ww_sweep_hosts_sub + vk_ww_page_written_since. */
    mock_serialize_calls = 0;
    mock_bulk_write_count = 128;
    bridge_diag.ordinal[1] = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    mock_bulk_write_count = 0;
    CHECK(mock_range_read_calls == 0 && mock_range_write_calls == 0 && g_own_watch_any);
    CHECK(mock_ww_new_epoch_calls == 0 && mock_ww_sweep_calls == 0 && mock_ww_sweep_hosts_sub_calls == 3 &&
          mock_ww_page_written_calls == 128 && mock_ww_written_since_calls == 0 && mock_ww_clock == 138);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* Frame 3: real CPU write to span #42 invalidates ONLY span #42. */
    mock_ww_os_dirty[42] = 1;
    mock_serialize_calls = 0;
    mock_bulk_write_count = 0;
    bridge_diag.ordinal[1] = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    CHECK(mock_range_read_calls == 0 && mock_range_write_calls == 1);
    CHECK(mock_range_write_last.address == 0x100000u + 42u * 64u && mock_range_write_last.length == 32u);
    CHECK(mock_ww_new_epoch_calls == 0 && mock_ww_sweep_hosts_sub_calls == 4);
    CHECK(g_own_watch_any);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    if (measured) {
        CHECK(w->jobs == 3 && w->sampled == 3 && !w->bad && w->accepted == 3);
        CHECK(w->c.pending == 256 && w->c.published == 128 && w->c.exact == 128);
        CHECK(w->c.live == 256 && w->c.dirty == 1 && w->c.drop == 1 && w->c.dirty_runs == 1);
        CHECK(w->c.invalidations == 1 && w->c.inv_bytes == 32 && w->c.roots == 3);
        CHECK(w->c.empty_sync == 1 && w->c.empty_pub == 1 && w->first && w->last > w->first);
    } else {
        CHECK(!w->jobs && !bridge_diag.ordinal[1]);
    }
    memset(&bridge_diag, 0, sizeof bridge_diag);
    g_nvn_asagiri_lazy_watch = 1;
    /* Bulk-land on tagged range_need_read covering first 32 spans: MUST be 1 batched readback (not 32+1!). */
    g_asagiri_profile_on = 1;
    g_asagiri_rb_calls[NVN_ASAGIRI_RB_MEMPOOL_INV] = 0;
    g_asagiri_rb_total_entries = 0;
    g_asagiri_rb_inv_skip_mp = g_asagiri_rb_inv_skip_buf = 0;
    mock_range_read_calls = 0;
    mock_written = 0;
    mock_written_all = 0;
    nvn_asagiri_range_need_read_tagged(0x100000u, 32u * 64u, NVN_ASAGIRI_RB_MEMPOOL_INV);
    CHECK(mock_range_read_calls == 1 && mock_written == 0 && mock_written_all == 0);
    CHECK(mock_range_read_last.address == 0x100000u && mock_range_read_last.length == 32u * 64u);
    CHECK(g_asagiri_rb_calls[NVN_ASAGIRI_RB_MEMPOOL_INV] == 1 && g_asagiri_rb_total_entries == 32);
    nvn_asagiri_profile_note_inv_skip(0);
    nvn_asagiri_profile_note_inv_skip(1);
    CHECK(g_asagiri_rb_inv_skip_mp == 1 && g_asagiri_rb_inv_skip_buf == 1);
    g_asagiri_profile_on = 0;
    CHECK(g_own_watch_any); /* remaining 95 spans stay lazy-held */

    /* Shutdown drains the remaining 95 live spans in 1 bulk readback (+ 1 final drain sentinel = 2, not 96).
       Because Asagiri is already inactive during shutdown drain, late landings call gpu_mem_written_cpu()
       AND asagiri_drain_pending_writes flushes the earlier skipped active read via gpu_mem_written_all(). */
    mock_range_read_calls = 0;
    mock_written = 0;
    mock_written_all = 0;
    nvn_asagiri_shutdown();
    CHECK(!g_own_watch_any && mock_written == 95 && mock_written_all == 1 && mock_range_read_calls == 2);

    /* Out-of-order adjacent dirty spans (distinct wseen) sort and coalesce into 1 range_need_write. */
    start_asagiri();
    mock_ww_enabled = 1;
    mock_ww_clock = 101;
    memset(mock_ww_slot_clock, 0, sizeof mock_ww_slot_clock);
    memset(mock_ww_os_dirty, 0, sizeof mock_ww_os_dirty);
    own_watch_begin();
    own_watch_write(0x100040u, 64u, 0x100040u, asagiri_land, mock_created);
    CHECK(own_watch_publish(100u, NULL, NULL) == 1);
    own_watch_begin();
    own_watch_write(0x100000u, 64u, 0x100000u, asagiri_land, mock_created);
    CHECK(own_watch_publish(101u, NULL, NULL) == 1);
    mock_ww_os_dirty[0] = 1;
    mock_ww_os_dirty[1] = 1;
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    mock_bulk_write_count = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    CHECK(mock_range_write_calls == 1);
    CHECK(mock_range_write_last.address == 0x100000u && mock_range_write_last.length == 128u);
    CHECK(!g_own_watch_any);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    nvn_asagiri_shutdown();

    /* W4-C page-grouped coalescing: single-page dirty spans on the same or adjacent 4 KiB pages
       with no clean live spans coalesce into 1 call, while non-adjacent pages stay separate. */
    start_asagiri();
    mock_ww_enabled = 1;
    mock_ww_clock = 200;
    memset(mock_ww_slot_clock, 0, sizeof mock_ww_slot_clock);
    memset(mock_ww_os_dirty, 0, sizeof mock_ww_os_dirty);
    own_watch_begin();
    own_watch_write(0x100000u, 16u, 0x100000u, asagiri_land, mock_created);
    own_watch_write(0x100040u, 16u, 0x100040u, asagiri_land, mock_created);
    own_watch_write(0x101080u, 16u, 0x101080u, asagiri_land, mock_created);
    own_watch_write(0x104000u, 16u, 0x104000u, asagiri_land, mock_created);
    CHECK(own_watch_publish(200u, NULL, NULL) == 4);
    mock_ww_os_dirty[0] = 1;   /* 0x100000 */
    mock_ww_os_dirty[1] = 1;   /* 0x100040 */
    mock_ww_os_dirty[66] = 1;  /* 0x101080 */
    mock_ww_os_dirty[128] = 1; /* 0x104000 (non-adjacent page!) */
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    mock_bulk_write_count = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    CHECK(mock_range_write_calls == 2);
    CHECK(mock_range_write_log[0].address == 0x100000u && mock_range_write_log[0].length == 0x1090u);
    CHECK(mock_range_write_log[1].address == 0x104000u && mock_range_write_log[1].length == 16u);
    CHECK(!g_own_watch_any);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    nvn_asagiri_shutdown();

    /* W4-C multi-page guard (kills M5): a multi-page dirty span [0x100800, 0x101200) whose first
       page may be clean must NOT cross-gap merge with a single-page dirty span [0x100000, 0x100010). */
    start_asagiri();
    mock_ww_enabled = 1;
    mock_ww_clock = 210;
    memset(mock_ww_slot_clock, 0, sizeof mock_ww_slot_clock);
    memset(mock_ww_os_dirty, 0, sizeof mock_ww_os_dirty);
    own_watch_begin();
    own_watch_write(0x100000u, 16u, 0x100000u, asagiri_land, mock_created);
    own_watch_write(0x100800u, 0x0a00u, 0x100800u, asagiri_land, mock_created);
    CHECK(own_watch_publish(210u, NULL, NULL) == 2);
    mock_ww_os_dirty[0] = 1;  /* 0x100000 */
    mock_ww_os_dirty[64] = 1; /* 0x101000 (second page of multi-page span) */
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    mock_bulk_write_count = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    CHECK(mock_range_write_calls == 2);
    CHECK(mock_range_write_log[0].address == 0x100000u && mock_range_write_log[0].length == 16u);
    CHECK(mock_range_write_log[1].address == 0x100800u && mock_range_write_log[1].length == 0x0a00u);
    CHECK(!g_own_watch_any);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    nvn_asagiri_shutdown();

    /* W4-C mixed-wseen clean-span guard (kills M6): clean span C (wseen=225) sitting between dirty
       spans A and B (wseen=220) on the same 4 KiB page blocks cross-gap merge and stays live. */
    start_asagiri();
    mock_ww_enabled = 1;
    mock_ww_clock = 225;
    memset(mock_ww_slot_clock, 0, sizeof mock_ww_slot_clock);
    memset(mock_ww_os_dirty, 0, sizeof mock_ww_os_dirty);
    own_watch_begin();
    own_watch_write(0x100000u, 16u, 0x100000u, asagiri_land, mock_created);
    own_watch_write(0x100200u, 16u, 0x100200u, asagiri_land, mock_created);
    CHECK(own_watch_publish(220u, NULL, NULL) == 2);
    own_watch_begin();
    own_watch_write(0x100100u, 16u, 0x100100u, asagiri_land, mock_created);
    CHECK(own_watch_publish(225u, NULL, NULL) == 1);
    /* Page write at clock 222: dirty for A and B (222 > 220), clean for C (222 <= 225). */
    mock_ww_slot_clock[0] = 222;
    mock_ww_slot_clock[4] = 222;
    mock_ww_slot_clock[8] = 222;
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    mock_bulk_write_count = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    CHECK(mock_range_write_calls == 2);
    CHECK(mock_range_write_log[0].address == 0x100000u && mock_range_write_log[0].length == 16u);
    CHECK(mock_range_write_log[1].address == 0x100200u && mock_range_write_log[1].length == 16u);
    CHECK(g_own_watch_any);
    OwnWatchLiveSpan* rem = NULL;
    size_t rem_cap = 0;
    CHECK(own_watch_snapshot_live(&rem, &rem_cap) == 1);
    CHECK(rem[0].gva == 0x100100u && rem[0].size == 16u && rem[0].wseen == 225u);
    free(rem);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    nvn_asagiri_shutdown();

    /* W5-A2 wide-clean Case A: a clean 128 KiB span at [0x200000, 0x220000) does NOT disable
       page-grouped coalescing for unrelated dirty spans on page 0x100000. */
    start_asagiri();
    mock_ww_enabled = 1;
    mock_ww_clock = 230;
    memset(mock_ww_slot_clock, 0, sizeof mock_ww_slot_clock);
    memset(mock_ww_wide_slot_clock, 0, sizeof mock_ww_wide_slot_clock);
    memset(mock_ww_os_dirty, 0, sizeof mock_ww_os_dirty);
    own_watch_begin();
    own_watch_write(0x200000u, 0x20000u, 0x200000u, asagiri_land, mock_created);
    own_watch_write(0x100000u, 16u, 0x100000u, asagiri_land, mock_created);
    own_watch_write(0x100040u, 16u, 0x100040u, asagiri_land, mock_created);
    CHECK(own_watch_publish(230u, NULL, NULL) == 3);
    mock_ww_os_dirty[0] = 1; /* 0x100000 */
    mock_ww_os_dirty[1] = 1; /* 0x100040 */
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    mock_bulk_write_count = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    CHECK(mock_range_write_calls == 1);
    CHECK(mock_range_write_log[0].address == 0x100000u && mock_range_write_log[0].length == 0x50u);
    CHECK(g_own_watch_any);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    nvn_asagiri_shutdown();

    /* W5-A2 wide-clean Case B (kills M2): a clean 128 KiB span [0x200100, 0x220100) overlapping
       page 0x200000 MUST block cross-gap merge between dirty spans on that same page. */
    start_asagiri();
    mock_ww_enabled = 1;
    mock_ww_clock = 245;
    memset(mock_ww_slot_clock, 0, sizeof mock_ww_slot_clock);
    memset(mock_ww_wide_slot_clock, 0, sizeof mock_ww_wide_slot_clock);
    memset(mock_ww_os_dirty, 0, sizeof mock_ww_os_dirty);
    own_watch_begin();
    own_watch_write(0x200000u, 16u, 0x200000u, asagiri_land, mock_created);
    own_watch_write(0x200080u, 16u, 0x200080u, asagiri_land, mock_created);
    CHECK(own_watch_publish(240u, NULL, NULL) == 2);
    own_watch_begin();
    own_watch_write(0x200100u, 0x20000u, 0x200100u, asagiri_land, mock_created);
    CHECK(own_watch_publish(245u, NULL, NULL) == 1);
    mock_ww_wide_slot_clock[0] = 242; /* dirty for 240, clean for 245 */
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    mock_bulk_write_count = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    CHECK(mock_range_write_calls == 2);
    CHECK(mock_range_write_log[0].address == 0x200000u && mock_range_write_log[0].length == 16u);
    CHECK(mock_range_write_log[1].address == 0x200080u && mock_range_write_log[1].length == 16u);
    CHECK(g_own_watch_any);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    nvn_asagiri_shutdown();

    /* Verify lazy_watch strict parser accepts 0, 1, 2 and rejects anything else. */
    int bad = 0;
    CHECK(nvn_asagiri_lazy_watch_parse(NULL, &bad) == 2 && !bad);
    CHECK(nvn_asagiri_lazy_watch_parse("", &bad) == 0 && !bad);
    CHECK(nvn_asagiri_lazy_watch_parse("0", &bad) == 0 && !bad);
    CHECK(nvn_asagiri_lazy_watch_parse("1", &bad) == 1 && !bad);
    CHECK(nvn_asagiri_lazy_watch_parse("2", &bad) == 2 && !bad);
    CHECK(nvn_asagiri_lazy_watch_parse("3", &bad) == 0 && bad == 1);
    CHECK(nvn_asagiri_lazy_watch_parse("yes", &bad) == 0 && bad == 1);

    /* When write-watch is unavailable (ww_ok==0), auto-fallback to P4 own_watch_flush_bulk. */
    start_asagiri();
    mock_ww_enabled = 0;
    mock_serialize_calls = 0;
    mock_range_read_calls = 0;
    mock_range_write_calls = 0;
    mock_written = 0;
    mock_bulk_write_count = 128;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    mock_bulk_write_count = 0;
    CHECK(mock_range_read_calls == 1 && mock_written == 0 && !g_own_watch_any);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    nvn_asagiri_shutdown();

    g_nvn_asagiri_lazy_watch = 0;
}

static int mock_ww_t1_dirty_slot = -1;
static void mock_ww_t1_dirty_hook(void) {
    if (mock_ww_t1_dirty_slot >= 0 && mock_ww_t1_dirty_slot < 192) {
        mock_ww_os_dirty[mock_ww_t1_dirty_slot] = 1;
        mock_ww_t1_dirty_slot = -1;
    }
}

static void test_ww_buffers(void) {
    const uint64_t handle = 1;
    /* Parser check for SNX_ARCEUS_ASAGIRI_WW_BUFFERS. */
    int bad = 0;
    CHECK(nvn_asagiri_ww_buffers_parse(NULL, &bad) == 0 && !bad);
    CHECK(nvn_asagiri_ww_buffers_parse("", &bad) == 0 && !bad);
    CHECK(nvn_asagiri_ww_buffers_parse("0", &bad) == 0 && !bad);
    CHECK(nvn_asagiri_ww_buffers_parse("1", &bad) == 1 && !bad);
    CHECK(nvn_asagiri_ww_buffers_parse("2", &bad) == 0 && bad == 1);
    CHECK(nvn_asagiri_ww_buffers_parse("yes", &bad) == 0 && bad == 1);

    /* Case 1: WW_BUFFERS=0 does zero vk_ww_sweep_tracked, vk_ww_track_host, or gmmu_aliases_batch calls. */
    g_nvn_asagiri_ww_buffers = 0;
    g_nvn_asagiri_lazy_watch = 1;
    mock_ww_enabled = 1;
    mock_ww_clock = 300;
    mock_gmmu_runs[0] = (GmmuRunSpan){0x100000u, 0x100000u, 0x2000u};
    mock_gmmu_runs_n = 1;
    mock_ww_sweep_tracked_calls = 0;
    mock_ww_track_calls = 0;
    mock_gmmu_aliases_batch_calls = 0;
    mock_submit_result = ASAGIRI_RESULT_OK;
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    mock_bulk_write_count = 0;
    CHECK(asagiri_cb_memory_find(NULL, 0x100000u, 0x1000u) != NULL);
    CHECK(mock_ww_track_calls == 0);
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    CHECK(mock_ww_sweep_tracked_calls == 0 && mock_gmmu_aliases_batch_calls == 0 && mock_range_write_calls == 0);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    nvn_asagiri_shutdown();

    /* Case 2 (T7b: vk_ww_track_host via asagiri_cb_memory_find + multi-GVA aliases + unmapped CPU skip +
       exact clean_lazy subtraction; kills Mutant M9):
       cpu 0x100000..0x102000 mapped at GVA 0x100000 AND aliased at GVA 0x200000 (first page);
       cpu 0x102000 is unmapped in GMMU and must emit 0 invalidations. */
    g_nvn_asagiri_ww_buffers = 1;
    g_nvn_asagiri_lazy_watch = 1;
    start_asagiri();
    mock_ww_enabled = 1;
    mock_ww_clock = 300;
    mock_ww_epoch = 10;
    memset(mock_ww_slot_clock, 0, sizeof mock_ww_slot_clock);
    memset(mock_ww_os_dirty, 0, sizeof mock_ww_os_dirty);
    mock_gmmu_runs[0] = (GmmuRunSpan){0x100000u, 0x100000u, 0x2000u};
    mock_gmmu_runs[1] = (GmmuRunSpan){0x200000u, 0x100000u, 0x1000u};
    mock_gmmu_runs_n = 2;
    mock_ww_sweep_tracked_calls = 0;
    mock_ww_track_calls = 0;
    mock_gmmu_aliases_batch_calls = 0;
    mock_range_write_calls = 0;
    mock_bulk_write_count = 0;
    /* Track pages 0x100000..0x102000 via memory_find while verifying memory_find_run does NOT track (W10-C2).
       Leave page 0x104000 (slot 2) UNTRACKED to verify unseen GPU-written spans still invalidate via dirty_lazy! */
    uint64_t found_run = 0;
    CHECK(asagiri_cb_memory_find(NULL, 0x100000u, 0x1000u) != NULL);
    CHECK(asagiri_cb_memory_find_run(NULL, 0x101000u, 0x1000u, &found_run) != NULL && found_run == 0x1000u);
    CHECK(mock_ww_track_calls == 1);
    CHECK(asagiri_cb_memory_find(NULL, 0x101000u, 0x1000u) != NULL);
    CHECK(mock_ww_track_calls == 2);
    /* Frame 1 establishes g_asagiri_ww_buf_clock = 300 with 1 vk_ww_sweep_tracked call and 0 invalidations. */
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    CHECK(mock_ww_sweep_tracked_calls == 1 && mock_gmmu_aliases_batch_calls == 0 && mock_range_write_calls == 0);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    /* Publish clean lazy spans S and S2 (wseen=305) plus an UNTRACKED dirty lazy span S3 on page 0x104000 (wseen=300),
       then mark all 3 CPU pages dirty at clock=302 (>300). */
    own_watch_begin();
    own_watch_write(0x100000u, 8u, 0x100000u, asagiri_land, mock_created);
    own_watch_write(0x101000u, 0x1000u, 0x101000u, asagiri_land, mock_created);
    CHECK(own_watch_publish(305u, NULL, NULL) == 2);
    own_watch_begin();
    own_watch_write(0x104000u, 64u, 0x104000u, asagiri_land, mock_created);
    CHECK(own_watch_publish(300u, NULL, NULL) == 1);
    mock_ww_slot_clock[0] = 302;   /* cpu 0x100000: mapped at 0x100000 (has clean S) and alias 0x200000 */
    mock_ww_slot_clock[64] = 302;  /* cpu 0x101000: fully covered by clean S2 */
    mock_ww_slot_clock[128] = 302; /* cpu 0x104000: untracked by memory_find, dirty lazy S3 MUST still invalidate */
    mock_ww_clock = 305;
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    mock_bulk_write_count = 0;
    mock_ww_written_since_calls = 0;
    mock_ww_page_written_calls = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    CHECK(mock_ww_sweep_tracked_last_extra == 3u);
    CHECK(mock_ww_written_since_calls == 0 && mock_ww_page_written_calls == 3);
    CHECK(mock_gmmu_aliases_batch_calls == 1);
    CHECK(mock_range_write_calls == 3);
    CHECK(mock_range_write_log[0].address == 0x100008u && mock_range_write_log[0].length == 0xff8u);
    CHECK(mock_range_write_log[1].address == 0x104000u && mock_range_write_log[1].length == 64u);
    CHECK(mock_range_write_log[2].address == 0x200000u && mock_range_write_log[2].length == 0x1000u);
    OwnWatchLiveSpan* rem = NULL;
    size_t rem_cap = 0;
    const size_t rem_n = own_watch_snapshot_live(&rem, &rem_cap);
    CHECK(rem_n == 2u);
    int saw_s = 0, saw_s2 = 0;
    for (size_t k = 0; k < rem_n; k++) {
        if (rem[k].gva == 0x100000u && rem[k].size == 8u) saw_s = 1;
        if (rem[k].gva == 0x101000u && rem[k].size == 0x1000u) saw_s2 = 1;
    }
    CHECK(saw_s && saw_s2);
    free(rem);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* Case 2b (T7 / kills Mutant M6): concurrent T1 guest CPU write to neighbor B on shared page 0x100000
       during asagiri_submission_submit() is absorbed by lazy_pub's targeted vk_ww_sweep_hosts_sub(new_spans),
       so on Frame N+1 newly-published GPU span S=[0x100000,0x100020) stays live in clean_lazy while
       neighbor B=[0x100020,0x101000) AND alias 0x200000 ARE invalidated, with 0 extra epoch bumps! */
    const int reset_before = mock_ww_track_reset_calls;
    nvn_asagiri_shutdown();
    CHECK(mock_ww_track_reset_calls == reset_before + 1);
    g_nvn_asagiri_ww_buffers = 1;
    g_nvn_asagiri_lazy_watch = 1;
    start_asagiri();
    mock_ww_enabled = 1;
    mock_ww_clock = 500;
    mock_ww_epoch = 20;
    memset(mock_ww_slot_clock, 0, sizeof mock_ww_slot_clock);
    memset(mock_ww_os_dirty, 0, sizeof mock_ww_os_dirty);
    mock_gmmu_runs[0] = (GmmuRunSpan){0x100000u, 0x100000u, 0x2000u};
    mock_gmmu_runs[1] = (GmmuRunSpan){0x200000u, 0x100000u, 0x1000u};
    mock_gmmu_runs_n = 2;
    CHECK(asagiri_cb_memory_find(NULL, 0x100000u, 0x1000u) != NULL);
    mock_ww_sweep_tracked_calls = 0;
    mock_ww_sweep_calls = 0;
    mock_ww_sweep_hosts_sub_calls = 0;
    mock_ww_sweep_hosts_pages_calls = 0;
    mock_range_write_calls = 0;
    mock_bulk_write_count = 1; /* emits new span S=[0x100000,0x100020) during submit */
    mock_ww_t1_dirty_slot = 0; /* T1 neighbor write on shared page 0x100000 during submit */
    mock_submit_hook = mock_ww_t1_dirty_hook;
    const u32 epoch_before = mock_ww_epoch;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    mock_submit_hook = NULL;
    mock_bulk_write_count = 0;
    CHECK(mock_ww_sweep_tracked_calls == 1 && mock_ww_sweep_hosts_sub_calls == 1 && mock_ww_sweep_calls == 0);
    CHECK(mock_ww_epoch == epoch_before + 1u);
    CHECK(mock_ww_os_dirty[0] == 0); /* T1 dirty bit absorbed by lazy_pub sub-leaf sweep */
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    /* Frame N+1: S=[0x100000,0x100020) must remain live while neighbor [0x100020,0x101000) + alias 0x200000 invalidate. */
    mock_range_write_calls = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    CHECK(mock_range_write_calls == 2);
    CHECK(mock_range_write_log[0].address == 0x100020u && mock_range_write_log[0].length == 0xfe0u);
    CHECK(mock_range_write_log[1].address == 0x200000u && mock_range_write_log[1].length == 0x1000u);
    rem = NULL;
    rem_cap = 0;
    const size_t t1_rem_n = own_watch_snapshot_live(&rem, &rem_cap);
    CHECK(t1_rem_n == 1u && rem[0].gva == 0x100000u && rem[0].size == 32u);
    free(rem);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    nvn_asagiri_shutdown();

    /* Case 3: WW_BUFFERS=1 with LAZY_WATCH=0 still emits dirty buffer runs AND runs own_watch_flush_bulk. */
    g_nvn_asagiri_ww_buffers = 1;
    g_nvn_asagiri_lazy_watch = 0;
    start_asagiri();
    mock_ww_enabled = 1;
    mock_ww_clock = 400;
    memset(mock_ww_slot_clock, 0, sizeof mock_ww_slot_clock);
    memset(mock_ww_os_dirty, 0, sizeof mock_ww_os_dirty);
    mock_gmmu_runs[0] = (GmmuRunSpan){0x100000u, 0x100000u, 0x1000u};
    mock_gmmu_runs_n = 1;
    CHECK(asagiri_cb_memory_find(NULL, 0x100000u, 0x1000u) != NULL);
    mock_range_write_calls = 0;
    mock_range_read_calls = 0;
    mock_bulk_write_count = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    mock_ww_os_dirty[2] = 1; /* dirty page 0x100000 */
    mock_range_write_calls = 0;
    mock_range_read_calls = 0;
    mock_written = 0;
    mock_bulk_write_count = 4;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    mock_bulk_write_count = 0;
    CHECK(mock_range_write_calls == 1);
    CHECK(mock_range_write_log[0].address == 0x100000u && mock_range_write_log[0].length == 0x1000u);
    CHECK(mock_range_read_calls == 1 && mock_written == 0 && !g_own_watch_any);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    nvn_asagiri_shutdown();

    /* Case 4: sweep failure under WW_BUFFERS=1 drains pending writes, sends ALL invalidate, and falls back. */
    g_nvn_asagiri_ww_buffers = 1;
    g_nvn_asagiri_lazy_watch = 1;
    start_asagiri();
    mock_ww_enabled = 0;
    mock_range_read_calls = 0;
    mock_range_write_calls = 0;
    mock_serialize_calls = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 0);
    CHECK(nvn_asagiri_fallen_back() == 1);
    CHECK(mock_range_read_calls == 1);
    CHECK(mock_range_read_last.address == ASAGIRI_RANGE_ALL_ADDRESS &&
          mock_range_read_last.length == ASAGIRI_RANGE_ALL_LENGTH);
    CHECK(mock_range_write_calls == 1);
    CHECK(mock_range_write_log[0].address == ASAGIRI_RANGE_ALL_ADDRESS &&
          mock_range_write_log[0].length == ASAGIRI_RANGE_ALL_LENGTH);
    nvn_asagiri_shutdown();

    /* Case 4b (W10-C2 T8 / kills Mutant M8): memory_find_run is readback-only and MUST NOT call vk_ww_track_host,
       while memory_find DOES track the page for WW_BUFFERS=1. */
    __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);
    g_nvn_asagiri_ww_buffers = 1;
    g_nvn_asagiri_lazy_watch = 1;
    start_asagiri();
    mock_gmmu_runs[0] = (GmmuRunSpan){0x104000u, 0x104000u, 0x1000u};
    mock_gmmu_runs_n = 1;
    mock_ww_track_calls = 0;
    memset(mock_ww_tracked_pages, 0, sizeof mock_ww_tracked_pages);
    uint64_t find_run_len = 0;
    void* run_ptr = asagiri_cb_memory_find_run(NULL, 0x104000u, 0x1000u, &find_run_len);
    CHECK(run_ptr == mock_gmem_ptr_buffer + 0x2000u && find_run_len == 0x1000u);
    CHECK(mock_ww_track_calls == 0 && mock_ww_tracked_pages[2] == 0);
    void* find_ptr = asagiri_cb_memory_find(NULL, 0x104000u, 0x1000u);
    CHECK(find_ptr == mock_gmem_ptr_buffer + 0x2000u);
    CHECK(mock_ww_track_calls == 1 && mock_ww_tracked_pages[2] == 1);
    nvn_asagiri_shutdown();

    __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);
    mock_gmmu_runs_n = 0;
    g_nvn_asagiri_ww_buffers = 0;
    g_nvn_asagiri_lazy_watch = 0;
}

static void test_wave12_bridge(void) {
    const uint64_t handle = 1;

    /* T3 (W12-B1): multi-segment zero-copy CALL leaf submission + pin/unpin lifecycle (success + error rollback). */
    start_asagiri();
    memset(mock_split_leaf_data, 0xCC, sizeof mock_split_leaf_data);
    mock_split_leaf = (NvnAsagiriBuffer){.data = mock_split_leaf_data,
                                         .used = sizeof mock_split_leaf_data,
                                         .cap = sizeof mock_split_leaf_data,
                                         .ops = 16};
    mock_split_test = 1;
    refs = unrefs = 0;
    mock_serialize_calls = 0;
    mock_submit_result = ASAGIRI_RESULT_OK;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    CHECK(refs == 1 && unrefs == 1);
    CHECK(mock_submission.command_list_count == 3u);
    CHECK(mock_submission_lists[0].length == 8u);
    CHECK(mock_submission_lists[1].data == mock_split_leaf_data &&
          mock_submission_lists[1].length == sizeof mock_split_leaf_data);
    CHECK(mock_submission_lists[2].length == (size_t)MOCK_SERIALIZED_BASE_BYTES - 8u);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* Error path (budget exhausted after pinning leaf 77) MUST still unpin leaf 77 cleanly. */
    refs = unrefs = 0;
    mock_serialize_calls = 0;
    mock_serialize_budget_exhausted = 1;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 0 && nvn_asagiri_fallen_back() == 1);
    CHECK(refs == 1 && unrefs == 1);
    mock_serialize_budget_exhausted = 0;
    mock_split_test = 0;
    nvn_asagiri_shutdown();
    __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);

    /* T4 (W12-B1): FIFO ready_sem pool reuses across 12 frames (<=3 created), NEVER pools on !shown / post-submit fail. */
    start_asagiri();
    g_nvn_asagiri_async_present = 1;
    async_present_mode = 1;
    async_present_fail = 0;
    target_defer_done = 1;
    target_defer_ready = 0;
    target_result = ASAGIRI_RESULT_OK;
    mock_submit_result = ASAGIRI_RESULT_OK;
    target_waits = target_signals = target_acquires = target_releases = target_created = target_destroyed = 0;
    async_wait_calls = async_copy_calls = 0;
    async_sem_head = async_sem_tail = 0;
    async_acquired_sem = VK_NULL_HANDLE;
    target_ready = VK_NULL_HANDLE;
    int shown = -1;
    NvnAsagiriSubmitReq preq = {.is_frame_last = 1, .present_texture = 0x1abcdef90, .present_generation = 7,
                                .present_width = 1920, .present_height = 1080,
                                .present_crop = {2, 4, 1000, 700}, .presented = &shown};
    for (int f = 0; f < 12; f++) {
        shown = -1;
        CHECK(nvn_asagiri_submit_frame_ex(&preq) && shown == 1);
        asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    }
    CHECK(target_created == 3 && target_destroyed == 0 && g_asagiri_sem_pool_count == 1);
    /* Force post-submit failure (ASAGIRI_RESULT_UNSUPPORTED runs command_buffers_ready -> submitted_to_queue!=0):
       that semaphore MUST be destroyed immediately (never returned to pool!). */
    const uint32_t pool_before = g_asagiri_sem_pool_count;
    mock_submit_result = ASAGIRI_RESULT_UNSUPPORTED;
    CHECK(nvn_asagiri_submit_frame_ex(&preq) == 0 && nvn_asagiri_fallen_back() == 1);
    CHECK(target_destroyed == 3 && g_asagiri_sem_pool_count == 0 && pool_before == 1);
    mock_submit_result = ASAGIRI_RESULT_OK;
    nvn_asagiri_shutdown();
    CHECK(target_created == target_destroyed);
    __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);
    async_present_mode = 0;
    g_nvn_asagiri_async_present = 0;
    target_defer_done = 0;
    async_sem_head = async_sem_tail = 0;
    async_acquired_sem = VK_NULL_HANDLE;
    target_ready = VK_NULL_HANDLE;

    /* T6 (W12-B2): WW_BUFFERS=0 lazy_pub absorbs T0..T2 write on shared page via vk_ww_sweep_hosts_pages (kills M4). */
    start_asagiri();
    g_nvn_asagiri_lazy_watch = 1;
    g_nvn_asagiri_ww_buffers = 0;
    mock_ww_enabled = 1;
    mock_ww_clock = 700;
    memset(mock_ww_slot_clock, 0, sizeof mock_ww_slot_clock);
    memset(mock_ww_os_dirty, 0, sizeof mock_ww_os_dirty);
    /* Seed an existing live span on slot 1 so lazy_sync runs and sets prepare_ran_epoch = 1. */
    own_watch_begin();
    own_watch_write(0x100040u, 32u, 0x100040u, asagiri_land, mock_created);
    CHECK(own_watch_publish(700u, NULL, NULL) == 1);
    mock_ww_sweep_hosts_sub_calls = 0;
    mock_ww_sweep_hosts_pages_calls = 0;
    mock_range_write_calls = 0;
    mock_serialize_calls = 0;
    mock_bulk_write_count = 1; /* publishes new span on slot 0 [0x100000,0x100020) */
    mock_ww_t1_dirty_slot = 0; /* T1 write on slot 0 during submit! */
    mock_submit_hook = mock_ww_t1_dirty_hook;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    mock_submit_hook = NULL;
    mock_bulk_write_count = 0;
    CHECK(mock_ww_sweep_hosts_sub_calls == 2 && mock_ww_sweep_hosts_pages_calls == 0);
    CHECK(mock_ww_os_dirty[0] == 0); /* T1 dirty bit absorbed by lazy_pub! */
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    /* Frame N+1: slot 0 MUST stay live (zero false drop!). */
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    CHECK(mock_range_write_calls == 0);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    nvn_asagiri_shutdown();
    g_nvn_asagiri_lazy_watch = 0;

    /* T11 (W12-B3): single-frame refusal (submitted == 0) & drain_queue flush gpu_mem_written_all() (kills M7);
       once fallen back, asagiri_land_all() calls gpu_mem_written_cpu() directly. */
    start_asagiri();
    mock_written = 0;
    mock_written_all = 0;
    mock_serialize_calls = 0;
    mock_bulk_write_count = 4;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    mock_bulk_write_count = 0;
    CHECK(mock_written == 0 && mock_written_all == 0);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    /* Single-frame refusal (OUT_OF_MEMORY, does NOT latch fallen_back) MUST flush gpu_mem_written_all() once. */
    mock_serialize_calls = 0;
    mock_submit_result = ASAGIRI_RESULT_OUT_OF_MEMORY;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 0 && !nvn_asagiri_fallen_back());
    CHECK(mock_written_all == 1);
    mock_submit_result = ASAGIRI_RESULT_OK;
    /* Second refusal with no new skipped landings does not spuriously re-call gpu_mem_written_all(). */
    mock_serialize_calls = 0;
    mock_submit_result = ASAGIRI_RESULT_OUT_OF_MEMORY;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 0);
    CHECK(mock_written_all == 1);
    mock_submit_result = ASAGIRI_RESULT_OK;
    /* Queue drain flushes skipped gmem too. */
    mock_serialize_calls = 0;
    mock_bulk_write_count = 2;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 1) == 1);
    mock_bulk_write_count = 0;
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    nvn_asagiri_drain_queue();
    CHECK(mock_written_all == 2);
    /* Once fallen back, asagiri_land_all calls gpu_mem_written_cpu() directly. */
    __atomic_store_n(&g_asagiri_fallen_back, 1, __ATOMIC_RELEASE);
    const OwnWatchSpan fb_spans[2] = {{0x100000, 32, 0x100000}, {0x100040, 32, 0x100040}};
    mock_written = 0;
    CHECK(asagiri_land_all(mock_created, fb_spans, 2) == 1 && mock_written == 2);
    __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);
    nvn_asagiri_shutdown();
    target_waits = target_signals = target_acquires = target_releases = target_created = target_destroyed = 0;
    target_copies = 0;
    mock_written = mock_written_all = 0;
    target_ready = VK_NULL_HANDLE;
}

static void test_wave14_bridge(void) {
    /* T5c (W14-B3): baked NVN_FLAT_READY root zero-copy submit with O(1) tex_epoch fast path,
       re-validation on unrelated texture epoch bump, finalized-texture rejection, and G2 owned_ref unref! */
    start_asagiri();
    NvnObjTab* objs = nvn_asagiri_objtab();
    NvnObj* t1 = nvn_objtab_put(objs, 0x50000u, NVN_OBJ_TEXTURE, 16);
    NvnObj* t2 = nvn_objtab_put(objs, 0x50100u, NVN_OBJ_TEXTURE, 16);
    CHECK(t1 && t2);
    const uint32_t t1_epoch = t1->native_epoch;
    const uint32_t t1_gen = t1->generation;
    const uint64_t e0 = nvn_objtab_tex_epoch(objs);

    uint8_t wire[sizeof(NvnAsagiriEntryHeader) + sizeof(NvnOpBindTexture) + sizeof(NvnNativeBindTexture)] = {0};
    const NvnAsagiriEntryHeader hdr = {NVN_OP_BIND_TEXTURE,
                                       sizeof(NvnOpBindTexture) + sizeof(NvnNativeBindTexture),
                                       sizeof(NvnOpBindTexture), sizeof(NvnNativeBindTexture)};
    const NvnNativeBindTexture nb = {.header = {NVN_NATIVE_VERSION, sizeof nb},
                                     .texture = 0x50000u,
                                     .generation = t1_gen,
                                     .resolved = 1};
    memcpy(wire, &hdr, sizeof hdr);
    memcpy(wire + sizeof hdr + sizeof(NvnOpBindTexture), &nb, sizeof nb);
    uint32_t off0 = sizeof(NvnAsagiriEntryHeader) + sizeof(NvnOpBindTexture);
    uint32_t ep0 = t1_epoch;
    NvnAsagiriTexCheck chk0 = {.texture = 0x50000u, .epoch = t1_epoch};

    memset(flat, 0, sizeof flat);
    flat[0].asagiri_flat_state = NVN_FLAT_READY;
    flat[0].asagiri_flat = (NvnAsagiriBuffer){.data = wire,
                                              .used = sizeof wire,
                                              .cap = sizeof wire,
                                              .ops = 1,
                                              .tex_bind_offsets = &off0,
                                              .tex_bind_count = 1,
                                              .tex_bind_cap = 1,
                                              .tex_bind_epochs = &ep0,
                                              .tex_checks = &chk0,
                                              .tex_check_count = 1,
                                              .tex_check_cap = 1,
                                              .tex_valid_obj_epoch = e0,
                                              .has_bind_side = 1,
                                              .has_texture_binds = 1,
                                              .tex_gens_baked = 1};
    mock_baked_pin_test = 1;
    saturated = 0;
    const uint64_t h1 = 1;
    /* Frame 1: tex_epoch unchanged -> zero-copy pinned AND 0 objs_lock acquisitions! */
    refs = unrefs = lock_calls = mock_objs_shared_locks = 0;
    mock_submit_result = ASAGIRI_RESULT_OK;
    CHECK(nvn_asagiri_submit_frame(&h1, 1, 1) == 1);
    CHECK(refs == 1 && unrefs == 1 && mock_objs_shared_locks == 0);
    CHECK(mock_submission.command_list_count == 1u && mock_submission_lists[0].data == wire);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* Frame 2: unrelated texture t2 finalized -> tex_epoch advances, triggers 1 shared objs_lock validation,
       updates tex_valid_obj_epoch to e1, and stays zero-copy pinned! */
    CHECK(nvn_objtab_native_finalize(objs, 0x50100u, NVN_OBJ_TEXTURE) == 1);
    const uint64_t e1 = nvn_objtab_tex_epoch(objs);
    CHECK(e1 > e0);
    refs = unrefs = lock_calls = mock_objs_shared_locks = 0;
    CHECK(nvn_asagiri_submit_frame(&h1, 1, 1) == 1);
    CHECK(refs == 1 && unrefs == 1 && mock_objs_shared_locks == 1);
    CHECK(flat[0].asagiri_flat.tex_valid_obj_epoch == e1);
    CHECK(mock_submission_lists[0].data == wire);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* Frame 3: back to O(1) fast path (0 objs_lock acquisitions)! */
    refs = unrefs = lock_calls = mock_objs_shared_locks = 0;
    CHECK(nvn_asagiri_submit_frame(&h1, 1, 1) == 1);
    CHECK(refs == 1 && unrefs == 1 && mock_objs_shared_locks == 0);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* Frame 4: bound texture t1 finalized -> tex_epoch advances, validation rejects submit cleanly (kills M4)! */
    CHECK(nvn_objtab_native_finalize(objs, 0x50000u, NVN_OBJ_TEXTURE) == 1);
    refs = unrefs = lock_calls = mock_objs_shared_locks = 0;
    CHECK(nvn_asagiri_submit_frame(&h1, 1, 1) == 0 && nvn_asagiri_fallen_back() == 1);
    CHECK(refs == 1 && unrefs == 1 && mock_objs_shared_locks == 1);
    mock_baked_pin_test = 0;
    nvn_asagiri_shutdown();
    __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);

    /* G2: validate_items with owned_ref == 1 MUST be unreffed on BOTH success and validation failure! */
    start_asagiri();
    NvnObj* t3 = nvn_objtab_put(objs, 0x50200u, NVN_OBJ_TEXTURE, 16);
    CHECK(t3);
    NvnAsagiriTexCheck chk3 = {.texture = 0x50200u, .epoch = t3->native_epoch};
    mock_baked_copy_flat = (NvnAsagiriBuffer){.tex_checks = &chk3,
                                              .tex_check_count = 1,
                                              .tex_check_cap = 1,
                                              .tex_valid_obj_epoch = 1u, /* stale vs current tex_epoch */
                                              .has_texture_binds = 1,
                                              .tex_gens_baked = 1};
    mock_baked_note_test = 1;
    refs = unrefs = mock_serialize_calls = 0;
    CHECK(nvn_asagiri_submit_frame(&h1, 1, 1) == 1);
    CHECK(refs == 1 && unrefs == 1);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    CHECK(nvn_objtab_native_finalize(objs, 0x50200u, NVN_OBJ_TEXTURE) == 1);
    refs = unrefs = mock_serialize_calls = 0;
    CHECK(nvn_asagiri_submit_frame(&h1, 1, 1) == 0 && nvn_asagiri_fallen_back() == 1);
    CHECK(refs == 1 && unrefs == 1); /* owned_ref == 1 unreffed on validation failure! */
    mock_baked_note_test = 0;
    nvn_asagiri_shutdown();
    __atomic_store_n(&g_asagiri_fallen_back, 0, __ATOMIC_RELEASE);
}

/* Option 1C: pinned texture records keep object_find valid across finalize and reinit through one submission. */
static size_t e2_make_bind_wire(uint8_t* wire, size_t cap, uint64_t texture, uint32_t stored_gen) {
    memset(wire, 0, cap);
    const NvnAsagiriEntryHeader hdr = {NVN_OP_BIND_TEXTURE,
                                       sizeof(NvnOpBindTexture) + sizeof(NvnNativeBindTexture),
                                       sizeof(NvnOpBindTexture), sizeof(NvnNativeBindTexture)};
    const NvnNativeBindTexture nb = {.header = {NVN_NATIVE_VERSION, sizeof nb},
                                     .texture = texture,
                                     .generation = stored_gen,
                                     .resolved = 1};
    memcpy(wire, &hdr, sizeof hdr);
    memcpy(wire + sizeof hdr + sizeof(NvnOpBindTexture), &nb, sizeof nb);
    return sizeof(NvnAsagiriEntryHeader) + sizeof(NvnOpBindTexture);
}

static NvnPinnedTexture* e2_pin;
static uint32_t e2_pin_refs_in_flight;
static asagiri_object_desc e2_pin_desc;
static int e2_pin_found;
static uint64_t e2_find_addr, e2_find_gen;
static int e2_find_second_wanted, e2_find_second_found;
static uint64_t e2_find_second_addr, e2_find_second_gen;
static asagiri_object_desc e2_find_second_desc;

static void e2_pin_hook(void) {
    e2_pin_refs_in_flight = e2_pin ? e2_pin->refs : 0u;
    memset(&e2_pin_desc, 0, sizeof e2_pin_desc);
    e2_pin_found = mock_info.callbacks.object_find(NULL, e2_find_addr, e2_find_gen, &e2_pin_desc) ? 1 : 0;
    if (e2_find_second_wanted) {
        memset(&e2_find_second_desc, 0, sizeof e2_find_second_desc);
        e2_find_second_found =
            mock_info.callbacks.object_find(NULL, e2_find_second_addr, e2_find_second_gen, &e2_find_second_desc) ? 1 : 0;
    }
}

static void test_e2_pinned_texture_lifetime(void) {
    static uint8_t wire[sizeof(NvnAsagiriEntryHeader) + sizeof(NvnOpBindTexture) + sizeof(NvnNativeBindTexture)];
    static uint32_t offset, epoch_stored;
    static NvnAsagiriTexCheck check;
    start_asagiri();
    NvnObjTab* objs = nvn_asagiri_objtab();
    CHECK(objs != NULL);

    /* 1. Finalize after EndRecording (before submit): validation and object_find resolve the pinned record. */
    NvnObj* live = nvn_objtab_put(objs, 0x51000u, NVN_OBJ_TEXTURE, sizeof(NvnTexture));
    CHECK(live && live->data);
    NvnTexture* tex = (NvnTexture*)live->data;
    tex->address = 0x20000000ull;
    tex->builder.flags = 0x1111u;
    tex->layout.width = 100u;
    const uint64_t e0 = nvn_objtab_tex_epoch(objs);
    const NvnTexture snapshot = *tex;
    const uint32_t gen = live->generation, epoch = live->native_epoch;
    NvnPinnedTexture* pin1 = nvn_pinned_texture_new(&snapshot, 0x51000u, gen, epoch);
    e2_pin = pin1;
    CHECK(pin1 && pin1->refs == 1u);
    offset = (uint32_t)e2_make_bind_wire(wire, sizeof wire, 0x51000u, gen);
    epoch_stored = epoch;
    check = (NvnAsagiriTexCheck){.texture = 0x51000u, .epoch = epoch};
    flat[0] = (NvnOpList){.asagiri_flat_state = NVN_FLAT_READY,
                          .asagiri_flat = (NvnAsagiriBuffer){.data = wire,
                                                             .used = sizeof wire,
                                                             .cap = sizeof wire,
                                                             .ops = 1,
                                                             .tex_bind_offsets = &offset,
                                                             .tex_bind_count = 1,
                                                             .tex_bind_cap = 1,
                                                             .tex_bind_epochs = &epoch_stored,
                                                             .tex_checks = &check,
                                                             .tex_check_count = 1,
                                                             .tex_check_cap = 1,
                                                             .tex_pins = &e2_pin,
                                                             .tex_pin_count = 1,
                                                             .tex_pin_cap = 1,
                                                             .tex_valid_obj_epoch = e0,
                                                             .has_texture_binds = 1,
                                                             .tex_gens_baked = 1}};
    CHECK(nvn_objtab_native_finalize(objs, 0x51000u, NVN_OBJ_TEXTURE) == 1);
    mock_baked_pin_test = 1;
    mock_submit_result = ASAGIRI_RESULT_OK;
    e2_find_addr = 0x51000u;
    e2_find_gen = NVN_PIN_GEN_BIT | epoch;
    e2_find_second_wanted = 0;
    e2_pin_refs_in_flight = 0;
    mock_submit_hook = e2_pin_hook;
    refs = unrefs = 0;
    const uint64_t h = 1;
    CHECK(nvn_asagiri_submit_frame(&h, 1, 1) == 1);
    mock_submit_hook = NULL;
    CHECK(refs == 1 && unrefs == 1);
    CHECK(e2_pin_found == 1 && e2_pin_refs_in_flight == 2u);
    CHECK(flat[0].asagiri_flat.tex_valid_obj_epoch == e0);
    const asagiri_texture_desc* found = e2_pin_desc.data;
    CHECK(found && found->address == snapshot.address && found->flags == snapshot.builder.flags &&
          found->width == snapshot.layout.width);
    /* 3. After submit returns and unpin runs, only the flat base ref remains (no leak). */
    CHECK(e2_pin->refs == 1u);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* 2. Same addr with a new generation (in-place reinit path) resolves the pinned old record while in flight,
       and object_find with the new generation resolves the live record. */
    NvnObj* live2 = nvn_objtab_put(objs, 0x52000u, NVN_OBJ_TEXTURE, sizeof(NvnTexture));
    CHECK(live2 && live2->data);
    NvnTexture* tex2 = (NvnTexture*)live2->data;
    tex2->address = 0x30000000ull;
    tex2->builder.flags = 0x2222u;
    tex2->layout.width = 200u;
    const NvnTexture snapshot2 = *tex2;
    const uint32_t gen2 = live2->generation, epoch2 = live2->native_epoch;
    NvnPinnedTexture* pin2 = nvn_pinned_texture_new(&snapshot2, 0x52000u, gen2, epoch2);
    CHECK(pin2 && pin2->refs == 1u);
    offset = (uint32_t)e2_make_bind_wire(wire, sizeof wire, 0x52000u, gen2);
    epoch_stored = epoch2;
    check = (NvnAsagiriTexCheck){.texture = 0x52000u, .epoch = epoch2};
    flat[0].asagiri_flat.tex_checks = &check;
    flat[0].asagiri_flat.tex_pins = &pin2;
    flat[0].asagiri_flat.tex_valid_obj_epoch = nvn_objtab_tex_epoch(objs);
    NvnObj* replaced = nvn_objtab_put(objs, 0x52000u, NVN_OBJ_TEXTURE, sizeof(NvnTexture));
    CHECK(replaced && replaced->generation != gen2);
    NvnTexture* new_tex = (NvnTexture*)replaced->data;
    new_tex->address = 0x40000000ull;
    new_tex->builder.flags = 0x3333u;
    new_tex->layout.width = 300u;
    const uint32_t gen3 = replaced->generation;
    e2_pin = pin2;
    e2_find_addr = 0x52000u;
    e2_find_gen = NVN_PIN_GEN_BIT | epoch2;
    e2_find_second_wanted = 1;
    e2_find_second_addr = 0x52000u;
    e2_find_second_gen = gen3;
    e2_find_second_found = 0;
    e2_pin_refs_in_flight = 0;
    mock_submit_hook = e2_pin_hook;
    refs = unrefs = 0;
    CHECK(nvn_asagiri_submit_frame(&h, 1, 1) == 1);
    mock_submit_hook = NULL;
    CHECK(refs == 1 && unrefs == 1);
    CHECK(e2_pin_found == 1 && e2_pin_refs_in_flight == 2u);
    const asagiri_texture_desc* old_found = e2_pin_desc.data;
    CHECK(old_found && old_found->address == snapshot2.address && old_found->flags == snapshot2.builder.flags &&
          old_found->width == snapshot2.layout.width);
    CHECK(e2_find_second_found == 1);
    const asagiri_texture_desc* new_found = e2_find_second_desc.data;
    CHECK(new_found && new_found->address == new_tex->address && new_found->flags == new_tex->builder.flags &&
          new_found->width == new_tex->layout.width);
    CHECK(pin2->refs == 1u);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* 3b. A later submission without pins sees the live record again. */
    flat[0] = (NvnOpList){.asagiri_flat_state = NVN_FLAT_READY,
                          .asagiri_flat = (NvnAsagiriBuffer){.data = wire, .used = sizeof wire, .cap = sizeof wire, .ops = 1}};
    e2_pin = NULL;
    e2_find_addr = 0x52000u;
    e2_find_gen = gen3;
    e2_find_second_wanted = 0;
    e2_pin_refs_in_flight = 0;
    mock_submit_hook = e2_pin_hook;
    refs = unrefs = 0;
    CHECK(nvn_asagiri_submit_frame(&h, 1, 1) == 1);
    mock_submit_hook = NULL;
    CHECK(refs == 1 && unrefs == 1);
    CHECK(e2_pin_found == 1);
    const asagiri_texture_desc* live_found = e2_pin_desc.data;
    CHECK(live_found && live_found->address == new_tex->address && live_found->flags == new_tex->builder.flags &&
          live_found->width == new_tex->layout.width);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    mock_baked_pin_test = 0;
    flat[0] = (NvnOpList){0};
    e2_pin = NULL;
    CHECK(pin1->refs == 1u && pin2->refs == 1u);
    nvn_pinned_texture_release(pin1);
    nvn_pinned_texture_release(pin2);
    nvn_asagiri_shutdown();
}

static NvnPinnedTexture* e2_r_pin1, *e2_r_pin2;
static uint32_t e2_r_refs1, e2_r_refs2, e2_r_wire_gen1, e2_r_wire_gen2, e2_r_bind_off;
static uint64_t e2_r_addr;
static int e2_r_found1, e2_r_found2;
static asagiri_object_desc e2_r_desc1, e2_r_desc2;

static void e2_reinit_hook(void) {
    e2_r_refs1 = e2_r_pin1 ? e2_r_pin1->refs : 0u;
    e2_r_refs2 = e2_r_pin2 ? e2_r_pin2->refs : 0u;
    e2_r_wire_gen1 = e2_r_wire_gen2 = 0;
    const asagiri_submission* sub = mock_hook_submission;
    if (sub && sub->command_lists && sub->command_list_count >= 2) {
        NvnNativeBindTexture b1, b2;
        memcpy(&b1, (const uint8_t*)sub->command_lists[0].data + e2_r_bind_off, sizeof b1);
        memcpy(&b2, (const uint8_t*)sub->command_lists[1].data + e2_r_bind_off, sizeof b2);
        e2_r_wire_gen1 = b1.generation;
        e2_r_wire_gen2 = b2.generation;
    }
    memset(&e2_r_desc1, 0, sizeof e2_r_desc1);
    memset(&e2_r_desc2, 0, sizeof e2_r_desc2);
    e2_r_found1 = mock_info.callbacks.object_find(NULL, e2_r_addr, e2_r_wire_gen1, &e2_r_desc1) ? 1 : 0;
    e2_r_found2 = mock_info.callbacks.object_find(NULL, e2_r_addr, e2_r_wire_gen2, &e2_r_desc2) ? 1 : 0;
}

static void test_e2_inplace_reinit_pinned_wire(void) {
    static uint8_t wire1[sizeof(NvnAsagiriEntryHeader) + sizeof(NvnOpBindTexture) + sizeof(NvnNativeBindTexture)];
    static uint8_t wire2[sizeof(NvnAsagiriEntryHeader) + sizeof(NvnOpBindTexture) + sizeof(NvnNativeBindTexture)];
    static uint32_t off1, off2, ep1, ep2;
    static NvnAsagiriTexCheck chk1, chk2;
    static NvnPinnedTexture* pins1[1];
    static NvnPinnedTexture* pins2[1];
    start_asagiri();
    NvnObjTab* objs = nvn_asagiri_objtab();
    CHECK(objs != NULL);
    const uint64_t addr = 0x53000u;
    NvnObj* live = nvn_objtab_put(objs, addr, NVN_OBJ_TEXTURE, sizeof(NvnTexture));
    CHECK(live && live->data);
    if (!live || !live->data) {
        nvn_asagiri_shutdown();
        return;
    }
    NvnTexture* tex = (NvnTexture*)live->data;
    tex->address = 0x21000000ull;
    tex->builder.flags = 0x4444u;
    tex->layout.width = 200u;
    const uint64_t e0 = nvn_objtab_tex_epoch(objs);
    const NvnTexture snap1 = *tex;
    const uint32_t gen = live->generation, epoch1 = live->native_epoch;
    NvnPinnedTexture* pin1 = nvn_pinned_texture_new(&snap1, addr, gen, epoch1);
    CHECK(pin1 && pin1->refs == 1u);
    pins1[0] = pin1;
    off1 = (uint32_t)e2_make_bind_wire(wire1, sizeof wire1, addr, gen);
    ep1 = epoch1;
    chk1 = (NvnAsagiriTexCheck){.texture = addr, .epoch = epoch1};
    flat[0] = (NvnOpList){.asagiri_flat_state = NVN_FLAT_READY,
                          .asagiri_flat = (NvnAsagiriBuffer){.data = wire1,
                                                             .used = sizeof wire1,
                                                             .cap = sizeof wire1,
                                                             .ops = 1,
                                                             .tex_bind_offsets = &off1,
                                                             .tex_bind_count = 1,
                                                             .tex_bind_cap = 1,
                                                             .tex_bind_epochs = &ep1,
                                                             .tex_checks = &chk1,
                                                             .tex_check_count = 1,
                                                             .tex_check_cap = 1,
                                                             .tex_pins = pins1,
                                                             .tex_pin_count = 1,
                                                             .tex_pin_cap = 1,
                                                             .tex_valid_obj_epoch = e0,
                                                             .has_texture_binds = 1,
                                                             .tex_gens_baked = 1}};
    CHECK(nvn_objtab_native_reinit(objs, addr, NVN_OBJ_TEXTURE) == 1);
    NvnObj* live2 = nvn_objtab_find(objs, addr);
    CHECK(live2 && live2->generation == gen);
    if (!live2) {
        nvn_asagiri_shutdown();
        return;
    }
    const uint32_t epoch2 = live2->native_epoch;
    CHECK(epoch2 != epoch1);
    NvnTexture* tex2 = (NvnTexture*)live2->data;
    tex2->layout.width = 300u;
    const NvnTexture snap2 = *tex2;
    NvnPinnedTexture* pin2 = nvn_pinned_texture_new(&snap2, addr, gen, epoch2);
    CHECK(pin2 && pin2->refs == 1u);
    pins2[0] = pin2;
    off2 = (uint32_t)e2_make_bind_wire(wire2, sizeof wire2, addr, gen);
    ep2 = epoch2;
    chk2 = (NvnAsagiriTexCheck){.texture = addr, .epoch = epoch2};
    const uint64_t e2 = nvn_objtab_tex_epoch(objs);
    flat[1] = (NvnOpList){.asagiri_flat_state = NVN_FLAT_READY,
                          .asagiri_flat = (NvnAsagiriBuffer){.data = wire2,
                                                             .used = sizeof wire2,
                                                             .cap = sizeof wire2,
                                                             .ops = 1,
                                                             .tex_bind_offsets = &off2,
                                                             .tex_bind_count = 1,
                                                             .tex_bind_cap = 1,
                                                             .tex_bind_epochs = &ep2,
                                                             .tex_checks = &chk2,
                                                             .tex_check_count = 1,
                                                             .tex_check_cap = 1,
                                                             .tex_pins = pins2,
                                                             .tex_pin_count = 1,
                                                             .tex_pin_cap = 1,
                                                             .tex_valid_obj_epoch = e2,
                                                             .has_texture_binds = 1,
                                                             .tex_gens_baked = 1}};
    mock_baked_pin_test = 1;
    mock_submit_result = ASAGIRI_RESULT_OK;
    e2_r_pin1 = pin1;
    e2_r_pin2 = pin2;
    e2_r_addr = addr;
    e2_r_bind_off = off1;
    e2_r_refs1 = e2_r_refs2 = e2_r_wire_gen1 = e2_r_wire_gen2 = 0;
    e2_r_found1 = e2_r_found2 = 0;
    mock_submit_hook = e2_reinit_hook;
    refs = unrefs = 0;
    const uint64_t handles[2] = {1, 2};
    CHECK(nvn_asagiri_submit_frame(handles, 2, 1) == 1);
    mock_submit_hook = NULL;
    CHECK(refs == 2 && unrefs == 2);
    CHECK(e2_r_wire_gen1 == (NVN_PIN_GEN_BIT | epoch1));
    CHECK(e2_r_wire_gen2 == gen);
    CHECK(e2_r_refs1 == 2u && e2_r_refs2 == 2u);
    CHECK(e2_r_found1 == 1 && e2_r_found2 == 1);
    const asagiri_texture_desc* d1 = e2_r_desc1.data;
    const asagiri_texture_desc* d2 = e2_r_desc2.data;
    CHECK(d1 && d1->width == 200u && d1->flags == snap1.builder.flags && d1->address == snap1.address);
    CHECK(d2 && d2->width == 300u && d2->flags == snap2.builder.flags && d2->address == snap2.address);
    CHECK(flat[0].asagiri_flat.tex_valid_obj_epoch == e0);
    CHECK(flat[1].asagiri_flat.tex_valid_obj_epoch == e2);
    CHECK(pin1->refs == 1u && pin2->refs == 1u);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    mock_baked_pin_test = 0;
    flat[0] = (NvnOpList){0};
    flat[1] = (NvnOpList){0};
    nvn_pinned_texture_release(pin1);
    nvn_pinned_texture_release(pin2);
    nvn_asagiri_shutdown();
}

static uint64_t e2_nf_addr, e2_nf_gen;
static uint32_t e2_nf_epoch, e2_nf_live_width;
static int e2_nf_tagged_live, e2_nf_tagged_missing, e2_nf_live_found;

static void e2_nf_hook(void) {
    asagiri_object_desc tagged = {0}, missing = {0}, live = {0};
    e2_nf_tagged_live =
        mock_info.callbacks.object_find(NULL, e2_nf_addr, (uint64_t)(NVN_PIN_GEN_BIT | e2_nf_epoch), &tagged) ? 1 : 0;
    e2_nf_tagged_missing =
        mock_info.callbacks.object_find(NULL, e2_nf_addr, (uint64_t)(NVN_PIN_GEN_BIT | (e2_nf_epoch + 1u)), &missing)
            ? 1
            : 0;
    e2_nf_live_found = mock_info.callbacks.object_find(NULL, e2_nf_addr, e2_nf_gen, &live) ? 1 : 0;
    const asagiri_texture_desc* d = live.data;
    e2_nf_live_width = (e2_nf_live_found && d) ? d->width : 0u;
}

static void test_e2_tagged_no_live_fallthrough(void) {
    static uint8_t wire[8] = {0};
    start_asagiri();
    NvnObjTab* objs = nvn_asagiri_objtab();
    CHECK(objs != NULL);
    NvnObj* live = nvn_objtab_put(objs, 0x54000u, NVN_OBJ_TEXTURE, sizeof(NvnTexture));
    CHECK(live && live->data);
    if (!live || !live->data) {
        nvn_asagiri_shutdown();
        return;
    }
    NvnTexture* tex = (NvnTexture*)live->data;
    tex->layout.width = 111u;
    e2_nf_addr = 0x54000u;
    e2_nf_gen = live->generation;
    e2_nf_epoch = live->native_epoch;
    memset(flat, 0, sizeof flat);
    flat[0] = (NvnOpList){.asagiri_flat_state = NVN_FLAT_READY,
                          .asagiri_flat = (NvnAsagiriBuffer){.data = wire,
                                                             .used = sizeof wire,
                                                             .cap = sizeof wire,
                                                             .ops = 1}};
    mock_baked_pin_test = 1;
    mock_submit_result = ASAGIRI_RESULT_OK;
    e2_nf_tagged_live = e2_nf_tagged_missing = e2_nf_live_found = 0;
    e2_nf_live_width = 0;
    mock_submit_hook = e2_nf_hook;
    refs = unrefs = 0;
    const uint64_t h = 1;
    CHECK(nvn_asagiri_submit_frame(&h, 1, 1) == 1);
    mock_submit_hook = NULL;
    CHECK(refs == 1 && unrefs == 1);
    CHECK(e2_nf_tagged_live == 0 && e2_nf_tagged_missing == 0);
    CHECK(e2_nf_live_found == 1 && e2_nf_live_width == 111u);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    mock_baked_pin_test = 0;
    flat[0] = (NvnOpList){0};
    nvn_asagiri_shutdown();
}

static NvnPinnedTexture* e2_lk_pin;
static uint64_t e2_lk_addr;
static uint32_t e2_lk_epoch, e2_lk_refs_in_flight, e2_lk_width;
static int e2_lk_found, e2_lk_shared_attempts;

static void e2_lk_hook(void) {
    PMutex* lock = nvn_asagiri_objs_lock();
    asagiri_object_desc desc = {0};
    e2_lk_refs_in_flight = e2_lk_pin ? e2_lk_pin->refs : 0u;
    pm_lock(lock);
    const int before = mock_objs_shared_while_exclusive;
    e2_lk_found =
        mock_info.callbacks.object_find(NULL, e2_lk_addr, (uint64_t)(NVN_PIN_GEN_BIT | e2_lk_epoch), &desc) ? 1 : 0;
    e2_lk_shared_attempts = mock_objs_shared_while_exclusive - before;
    pm_unlock(lock);
    const asagiri_texture_desc* d = desc.data;
    e2_lk_width = (e2_lk_found && d) ? d->width : 0u;
}

static void test_e2_pinned_lock_order_and_unpin(void) {
    static uint8_t wire[sizeof(NvnAsagiriEntryHeader) + sizeof(NvnOpBindTexture) + sizeof(NvnNativeBindTexture)];
    static uint32_t offset, epoch_stored;
    static NvnAsagiriTexCheck check;
    static NvnPinnedTexture* pins[1];
    start_asagiri();
    NvnObjTab* objs = nvn_asagiri_objtab();
    CHECK(objs != NULL);
    const uint64_t addr = 0x55000u;
    NvnObj* live = nvn_objtab_put(objs, addr, NVN_OBJ_TEXTURE, sizeof(NvnTexture));
    CHECK(live && live->data);
    if (!live || !live->data) {
        nvn_asagiri_shutdown();
        return;
    }
    NvnTexture* tex = (NvnTexture*)live->data;
    tex->address = 0x22000000ull;
    tex->builder.flags = 0x5555u;
    tex->layout.width = 220u;
    const uint64_t e0 = nvn_objtab_tex_epoch(objs);
    const NvnTexture snap = *tex;
    const uint32_t gen = live->generation, epoch = live->native_epoch;
    NvnPinnedTexture* pin = nvn_pinned_texture_new(&snap, addr, gen, epoch);
    CHECK(pin && pin->refs == 1u);
    pins[0] = pin;
    offset = (uint32_t)e2_make_bind_wire(wire, sizeof wire, addr, gen);
    epoch_stored = epoch;
    check = (NvnAsagiriTexCheck){.texture = addr, .epoch = epoch};
    flat[0] = (NvnOpList){.asagiri_flat_state = NVN_FLAT_READY,
                          .asagiri_flat = (NvnAsagiriBuffer){.data = wire,
                                                             .used = sizeof wire,
                                                             .cap = sizeof wire,
                                                             .ops = 1,
                                                             .tex_bind_offsets = &offset,
                                                             .tex_bind_count = 1,
                                                             .tex_bind_cap = 1,
                                                             .tex_bind_epochs = &epoch_stored,
                                                             .tex_checks = &check,
                                                             .tex_check_count = 1,
                                                             .tex_check_cap = 1,
                                                             .tex_pins = pins,
                                                             .tex_pin_count = 1,
                                                             .tex_pin_cap = 1,
                                                             .tex_valid_obj_epoch = e0,
                                                             .has_texture_binds = 1,
                                                             .tex_gens_baked = 1}};
    CHECK(nvn_objtab_native_finalize(objs, addr, NVN_OBJ_TEXTURE) == 1);
    mock_baked_pin_test = 1;
    mock_submit_result = ASAGIRI_RESULT_OK;
    mock_objs_shared_while_exclusive = 0;
    e2_lk_pin = pin;
    e2_lk_addr = addr;
    e2_lk_epoch = epoch;
    e2_lk_found = 0;
    e2_lk_refs_in_flight = 0;
    e2_lk_shared_attempts = -1;
    e2_lk_width = 0;
    mock_submit_hook = e2_lk_hook;
    refs = unrefs = 0;
    const uint64_t h = 1;
    CHECK(nvn_asagiri_submit_frame(&h, 1, 1) == 1);
    mock_submit_hook = NULL;
    CHECK(refs == 1 && unrefs == 1);
    CHECK(e2_lk_found == 1 && e2_lk_width == 220u);
    CHECK(e2_lk_refs_in_flight == 2u);
    CHECK(e2_lk_shared_attempts == 0 && mock_objs_shared_while_exclusive == 0);
    CHECK(pin->refs == 1u);
    asagiri_object_desc after = {0};
    CHECK(mock_info.callbacks.object_find(NULL, addr, (uint64_t)(NVN_PIN_GEN_BIT | epoch), &after) == 0);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    mock_baked_pin_test = 0;
    flat[0] = (NvnOpList){0};
    e2_lk_pin = NULL;
    nvn_pinned_texture_release(pin);
    nvn_asagiri_shutdown();
}

static int producers_done;
#ifdef _WIN32
static DWORD WINAPI ring_worker(void* arg) {
#else
static void* ring_worker(void* arg) {
#endif
    const uintptr_t id = (uintptr_t)arg;
    if (id < 3) {
        for (u64 i = 1; i <= 34000; i++) nvn_asagiri_texel_push(i, id + 1);
        __atomic_fetch_add(&producers_done, 1, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(&producers_done, __ATOMIC_ACQUIRE) < 3) texel_drain(asagiri_instance_load());
    }
    return 0;
}

static WDiag diag;
static unsigned diag_host(void) { return W_HOST; }
static uint64_t diag_clock(void) { static uint64_t n; return n += 1000000; }

static void test_texel_ring(void) {
    start_asagiri();
    texel_init(1);
    nvn_gt_profile_set(1, asagiri_mono_ns());
    w_gpu = &diag;
    diag.now = diag_clock;
    diag.current = diag_host;
    diag.on = 1;
    diag.frame = 512;
    WRow* host = &diag.rows[W_HOST];
    const u64 h = 1;
    mock_range_write_calls = 0;
    nvn_asagiri_texel_push(0x100000u, 16);
    CHECK(mock_range_write_calls == 0);
    CHECK(nvn_asagiri_submit_frame(&h, 1, 1));
    CHECK(mock_range_write_calls == 1 && mock_range_write_last.address == 0x100000u);
    NvnGtProfile profile = {0};
    nvn_gt_profile_take(&profile, asagiri_mono_ns());
    CHECK(profile.sh_ns > 0); /* pm_trylock_shared always fails in this fixture */
    CHECK(host->count[W_SERIAL] && host->ns[W_SERIAL] && !host->count[W_CALL]);
    CHECK(host->count[W_SUBMIT] == 1 && diag.jobs == 1);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);
    CHECK(!diag.jobs && host->count[W_COMPLETE] == 1);
    const int reads = mock_range_read_calls;
    CHECK(!asagiri_land(asagiri_instance_load(), 0x500000u, 0x500100u, 16));
    CHECK(mock_range_read_calls == reads && host->count[W_TEXEL] == 1 &&
          host->count[W_MAP] == 1 && !host->count[W_READ]);
    CHECK(asagiri_land(asagiri_instance_load(), 0x500000u, 0x500000u, 16));
    CHECK(mock_range_read_calls == reads+1 && host->count[W_TEXEL] == 2 &&
          host->count[W_MAP] == 2 && host->count[W_READ] == 1);
    nvn_gt_profile_set(0, 0);
    w_gpu = NULL;
    mock_range_write_calls = 0;
    for (int i = 1; i <= 4096; i++) nvn_asagiri_texel_push((u64)i, 1);
    CHECK(mock_range_write_calls == 15 * 257 && mock_range_write_last.address == 15 * 257);
    nvn_asagiri_range_need_read(0x100000u, 16);
    CHECK(writes_before_read == 4096 && mock_range_write_calls == 4096 && mock_range_write_last.address == 4096);
    const u64 aliases[3] = {0x100000u, 0, 0};
    CHECK(!nvn_asagiri_texel_owned(0x500000u, 16, aliases));
    own_watch_begin();
    asagiri_cb_range_gpu_written(NULL, 0x100008u, 4u);
    CHECK(nvn_asagiri_texel_owned(0x500000u, 16, aliases));
    own_watch_cancel();
    own_watch_begin();
    own_watch_write(0x500000u, 16, 0x500000u, asagiri_land, asagiri_instance_load());
    own_watch_publish(1, NULL, NULL);
    const u64 plain[3] = {0x500000u, 0, 0};
    CHECK(nvn_asagiri_texel_owned(0x500000u, 16, plain));
    nvn_asagiri_texel_push(0x500000u, 16);
    own_watch_acquire(0x500000u, 16);
    CHECK(writes_before_read == 4097 && !g_own_watch_any);
    ring_stress = 1;
#ifdef _WIN32
    HANDLE workers[5];
    for (uintptr_t i = 0; i < 5; i++) {
        workers[i] = CreateThread(NULL, 0, ring_worker, (void*)i, 0, NULL);
        CHECK(workers[i] != NULL);
    }
    WaitForMultipleObjects(5, workers, TRUE, INFINITE);
    for (int i = 0; i < 5; i++) CloseHandle(workers[i]);
#else
    pthread_t workers[5];
    for (uintptr_t i = 0; i < 5; i++) CHECK(!pthread_create(&workers[i], NULL, ring_worker, (void*)i));
    for (int i = 0; i < 5; i++) pthread_join(workers[i], NULL);
#endif
    texel_drain(asagiri_instance_load());
    ring_stress = 0;
    for (int i = 0; i < 3; i++) CHECK(next_seq[i] == 34000);
    nvn_asagiri_texel_push(0x510000u, 4);
    nvn_asagiri_tex_watch_set(0x1234, 0x2345, 0x500000u, 0, 16, 1, 0);
    CHECK(nvn_asagiri_texel_flush(0x1234, 1, 16, plain));
    nvn_asagiri_shutdown();
    CHECK(writes_before_read == 4099 && !g_nvn_texel_defer);
}

static void test_5090_tex_watch(int defer) {
    /* T3: WW direct CPU write detection + hash FP suppression + GT1/GT2 (with g_own_watch_any == 0!). */
    start_asagiri();
    g_nvn_asagiri_lazy_watch = 2;
    g_nvn_asagiri_ww_buffers = 0;
    g_asagiri_profile_on = 1;
    mock_ww_enabled = 1;
    mock_ww_fail_sub_sweep = 0;
    mock_ww_clock = 50;
    memset(mock_ww_os_dirty, 0, sizeof mock_ww_os_dirty);
    memset(mock_ww_slot_clock, 0, sizeof mock_ww_slot_clock);
    memset(mock_gmem_ptr_buffer, 0x11, 0x2000u);

    const uint64_t h1 = 1u;
    mock_submit_result = ASAGIRI_RESULT_OK;
    CHECK(!__atomic_load_n(&g_own_watch_any, __ATOMIC_ACQUIRE));

    texel_init(defer);
    /* Register Tex A (0x100000, alias 0x700000, atlas=1) and Tex B (0x101000, atlas=0). */
    nvn_asagiri_tex_watch_set(0x51000u, 0x71000u, 0x100000u, 0x700000u, 0x1000u, 1u, 1);
    nvn_asagiri_tex_watch_set(0x51020u, 0x71000u, 0x101000u, 0u, 0x1000u, 1u, 0);
    /* GT2: Re-init same tex_handle updates in place (no duplicate entry). */
    nvn_asagiri_tex_watch_set(0x51000u, 0x71000u, 0x100000u, 0x700000u, 0x1000u, 2u, 1);
    CHECK(g_tex_watch_len == 2u && g_tex_watch_count == 2u);

    /* Submit 1 (first sight): invalidates Tex A (gva + alias) and Tex B once and records baseline hashes. */
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    g_asagiri_rb_tex_w_inv = g_asagiri_rb_tex_w_fp = 0;
    CHECK(nvn_asagiri_submit_frame(&h1, 1, 1) == 1);
    CHECK(mock_range_write_calls == 3);
    CHECK(mock_range_write_log[0].address == 0x100000u && mock_range_write_log[0].length == 0x1000u);
    CHECK(mock_range_write_log[1].address == 0x700000u && mock_range_write_log[1].length == 0x1000u);
    CHECK(mock_range_write_log[2].address == 0x101000u && mock_range_write_log[2].length == 0x1000u);
    CHECK(g_asagiri_rb_tex_w_inv == 2u && g_asagiri_rb_tex_w_fp == 0u);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* Submit 2 (clean WW): zero dirty pages -> zero invalidations, zero false positives. */
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    g_asagiri_rb_tex_w_inv = g_asagiri_rb_tex_w_fp = 0;
    CHECK(nvn_asagiri_submit_frame(&h1, 1, 1) == 1);
    CHECK(mock_range_write_calls == 0 && g_asagiri_rb_tex_w_inv == 0u && g_asagiri_rb_tex_w_fp == 0u);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* Submit 3 (WW dirty page, bytes UNCHANGED -> hash FP filter suppresses invalidation!). */
    mock_ww_os_dirty[0] = 1;
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    g_asagiri_rb_tex_w_inv = g_asagiri_rb_tex_w_fp = 0;
    CHECK(nvn_asagiri_submit_frame(&h1, 1, 1) == 1);
    CHECK(mock_range_write_calls == 0 && g_asagiri_rb_tex_w_inv == 0u && g_asagiri_rb_tex_w_fp == 1u);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* Submit 4 (WW dirty page + 1 glyph byte modified in Tex A -> invalidates Tex A + alias only!). */
    mock_gmem_ptr_buffer[123] ^= 0xFFu;
    mock_ww_os_dirty[1] = 1;
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    g_asagiri_rb_tex_w_inv = g_asagiri_rb_tex_w_fp = 0;
    CHECK(nvn_asagiri_submit_frame(&h1, 1, 1) == 1);
    CHECK(mock_range_write_calls == 2);
    CHECK(mock_range_write_log[0].address == 0x100000u && mock_range_write_log[0].length == 0x1000u);
    CHECK(mock_range_write_log[1].address == 0x700000u && mock_range_write_log[1].length == 0x1000u);
    CHECK(g_asagiri_rb_tex_w_inv == 1u && g_asagiri_rb_tex_w_fp == 0u);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* Submit 5 (GT1 WW sweep failure fallback): sweep returns 0, conservative hash STILL catches Tex B write! */
    mock_gmem_ptr_buffer[0x1000u + 77u] ^= 0x55u;
    mock_ww_fail_sub_sweep = 1;
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    g_asagiri_rb_tex_w_inv = g_asagiri_rb_tex_w_fp = 0;
    CHECK(nvn_asagiri_submit_frame(&h1, 1, 1) == 1);
    CHECK(mock_range_write_calls == 1);
    CHECK(mock_range_write_log[0].address == 0x101000u && mock_range_write_log[0].length == 0x1000u);
    CHECK(g_asagiri_rb_tex_w_inv == 1u && g_asagiri_rb_tex_w_fp == 1u);
    mock_ww_fail_sub_sweep = 0;
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* Removal via nvn_asagiri_object_removed(TEXTURE) and (MEMORY_POOL). */
    nvn_asagiri_object_removed(NVN_OBJ_TEXTURE, 0x51000u, 2u);
    CHECK(g_tex_watch_len == 1u && g_tex_watch_count == 1u);
    nvn_asagiri_object_removed(NVN_OBJ_MEMORY_POOL, 0x71000u, 1u);
    CHECK(g_tex_watch_len == 0u && g_tex_watch_count == 0u);

    /* T4: Non-WW fallback (macOS / Linux) hashes is_atlas_candidate entries on present frames. */
    mock_ww_enabled = 0;
    nvn_asagiri_tex_watch_set(0x52000u, 0x72000u, 0x100000u, 0u, 0x1000u, 1u, 1);
    nvn_asagiri_tex_watch_set(0x52020u, 0x72000u, 0x101000u, 0u, 0x1000u, 1u, 0);

    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    CHECK(nvn_asagiri_submit_frame(&h1, 1, 0) == 1);
    CHECK(mock_range_write_calls == 1 && mock_range_write_log[0].address == 0x100000u);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* Modify Tex A; non-present submit does not re-hash yet. */
    mock_gmem_ptr_buffer[17] ^= 0x33u;
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    CHECK(nvn_asagiri_submit_frame(&h1, 1, 0) == 1);
    CHECK(mock_range_write_calls == 0);
    asagiri_cb_submission_done(NULL, mock_submission.sync_token);

    /* Present submit catches the 1-byte glyph change via non-WW atlas fallback! */
    target_inline = 1;
    target_invalid = 0;
    target_copy_failed = 0;
    target_result = ASAGIRI_RESULT_OK;
    target_defer_done = 0;
    target_close_admission = 0;
    NvnAsagiriSubmitReq preq = {.handles = &h1, .count = 1, .is_frame_last = 1,
                                .present_texture = 0x99900u, .present_generation = 1u,
                                .present_width = 1920u, .present_height = 1080u,
                                .present_crop = {2, 4, 1000, 700}};
    int presented = 0;
    preq.presented = &presented;
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    CHECK(nvn_asagiri_submit_frame_ex(&preq) == 1);
    CHECK(mock_range_write_calls == 1 && mock_range_write_log[0].address == 0x100000u);

    /* Subsequent present with unchanged bytes produces 0 invalidations. */
    mock_serialize_calls = 0;
    mock_range_write_calls = 0;
    CHECK(nvn_asagiri_submit_frame_ex(&preq) == 1);
    CHECK(mock_range_write_calls == 0);

    g_asagiri_profile_on = 0;
    g_nvn_asagiri_lazy_watch = 0;
    if (defer) {
        const u64 addresses[3] = {0x101000u, 0, 0};
        for (int buffers = 0; buffers <= 1; buffers++) {
            g_nvn_asagiri_ww_buffers = buffers;
            mock_gmem_ptr_buffer[0x1003] ^= 1;
            mock_range_write_calls = 0;
            CHECK(nvn_asagiri_texel_flush(0x52020u, 1, 4096, addresses));
            CHECK(mock_range_write_calls == 0);
            asagiri_tex_watch_prepare(asagiri_instance_load(), 0);
            CHECK(mock_range_write_calls == 1 && mock_range_write_last.address == addresses[0]);
            CHECK(nvn_asagiri_texel_flush(0x52020u, 1, 4096, addresses));
            asagiri_tex_watch_prepare(asagiri_instance_load(), 0);
            CHECK(mock_range_write_calls == 1 && !g_tex_watch[1].flush_dirty);
        }
        g_nvn_asagiri_ww_buffers = 0;
    }
    /* GT2: Shutdown frees both g_tex_watch and g_tex_watch_snap cleanly (zero leaks under ASan). */
    nvn_asagiri_shutdown();
    CHECK(g_tex_watch == NULL && g_tex_watch_snap == NULL && g_tex_watch_count == 0u);
}

#if ASAGIRI_INTERFACE_VERSION >= 5u
static void test_submit_vfog_host_override(void) {
    const uint64_t handles[1] = {0x5201};
    mock_effect_state_ready = 1;
    mock_mute_ready = 1;
    mock_mute_size = 1040u;
    mock_store_frame_result = 1;
    mock_vfog_direct_disabled = 0;
    for (uint32_t i = 0; i < sizeof mock_mute_source; i++) mock_mute_source[i] = 0x11u;
    memset(mock_mute_source + 1020u, 0x22, 4u);
    mock_find_calls = mock_serialize_calls = mock_buffer_free_calls = 0;
    mock_fence_create_calls = mock_fence_destroy_calls = 0;
    mock_submit_calls = 0;
    mock_lists_lock_depth = 0;
    mock_submit_result = ASAGIRI_RESULT_OK;
    mock_created_fence = (VkFence)(uintptr_t)0x1111;
    mock_host_buffer_count = 0;
    mock_host_buffers_null = 0;
    mock_host_bind = (asagiri_host_buffer_bind){0, 0u, 0u, NULL, 0};
    mock_store_frame_calls = mock_mute_build_calls = mock_clear_vfog_on_calls = 0;
    CHECK(nvn_asagiri_submit_frame(handles, 1, 0) == 1);
    CHECK(mock_submit_calls == 1);
    CHECK(mock_store_frame_calls == 1);
    CHECK(mock_mute_build_calls == 1);
    CHECK(mock_clear_vfog_on_calls == 0);
    CHECK(mock_host_buffer_count == 1);
    CHECK(mock_host_buffers_null == 0);
    CHECK(mock_submission.host_buffer_count == 1);
    CHECK(mock_submission.host_buffers != NULL);
    CHECK(mock_host_bind.stage == 1u);
    CHECK(mock_host_bind.slot == 0u);
    CHECK(mock_host_bind.size == 1040u);
    CHECK(mock_host_bind.data != NULL);
    for (uint32_t i = 0; i < 4u; i++) CHECK(mock_host_data[1020u + i] == 0u);
    CHECK(mock_host_data[0] == 0x11u && mock_host_data[1019u] == 0x11u && mock_host_data[1024u] == 0x11u);
    mock_info.callbacks.submission_done(NULL, mock_submission.sync_token);

    /* Refused store: the mute is not built and the submission carries no override. */
    mock_store_frame_result = 0;
    mock_submit_calls = 0;
    mock_host_buffer_count = 0;
    mock_host_buffers_null = 0;
    mock_host_bind = (asagiri_host_buffer_bind){0, 0u, 0u, NULL, 0};
    mock_store_frame_calls = mock_mute_build_calls = mock_clear_vfog_on_calls = 0;
    CHECK(nvn_asagiri_submit_frame(handles, 1, 0) == 1);
    CHECK(mock_submit_calls == 1);
    CHECK(mock_store_frame_calls == 1);
    CHECK(mock_mute_build_calls == 0);
    CHECK(mock_clear_vfog_on_calls == 0);
    CHECK(mock_host_buffer_count == 0);
    CHECK(mock_host_buffers_null == 1);
    CHECK(mock_submission.host_buffer_count == 0);
    CHECK(mock_submission.host_buffers == NULL);
    mock_info.callbacks.submission_done(NULL, mock_submission.sync_token);

    /* Disabled direct path: the mute is not built and the submission carries no override. */
    mock_store_frame_result = 1;
    mock_vfog_direct_disabled = 1;
    mock_submit_calls = 0;
    mock_host_buffer_count = 0;
    mock_host_buffers_null = 0;
    mock_host_bind = (asagiri_host_buffer_bind){0, 0u, 0u, NULL, 0};
    mock_store_frame_calls = mock_mute_build_calls = mock_clear_vfog_on_calls = 0;
    CHECK(nvn_asagiri_submit_frame(handles, 1, 0) == 1);
    CHECK(mock_submit_calls == 1);
    CHECK(mock_store_frame_calls == 1);
    CHECK(mock_mute_build_calls == 0);
    CHECK(mock_clear_vfog_on_calls == 0);
    CHECK(mock_host_buffer_count == 0);
    CHECK(mock_host_buffers_null == 1);
    CHECK(mock_submission.host_buffer_count == 0);
    CHECK(mock_submission.host_buffers == NULL);
    mock_info.callbacks.submission_done(NULL, mock_submission.sync_token);
    mock_vfog_direct_disabled = 0;

    /* Mute build refusal after a stored state: clears the stored vfog_on and sends no override. */
    mock_mute_ready = 0;
    mock_submit_calls = 0;
    mock_host_buffer_count = 0;
    mock_host_buffers_null = 0;
    mock_host_bind = (asagiri_host_buffer_bind){0, 0u, 0u, NULL, 0};
    mock_store_frame_calls = mock_mute_build_calls = mock_clear_vfog_on_calls = 0;
    mock_clear_vfog_on_token = 0;
    CHECK(nvn_asagiri_submit_frame(handles, 1, 0) == 1);
    CHECK(mock_submit_calls == 1);
    CHECK(mock_store_frame_calls == 1);
    CHECK(mock_mute_build_calls == 1);
    CHECK(mock_clear_vfog_on_calls == 1);
    CHECK(mock_clear_vfog_on_token == mock_submission.sync_token);
    CHECK(mock_host_buffer_count == 0);
    CHECK(mock_host_buffers_null == 1);
    CHECK(mock_submission.host_buffer_count == 0);
    CHECK(mock_submission.host_buffers == NULL);
    mock_info.callbacks.submission_done(NULL, mock_submission.sync_token);
    mock_mute_ready = 0;
    mock_effect_state_ready = 0;
}

static void reset_grade_submit_mocks(void) {
    mock_effect_state_ready = 0;
    mock_mute_ready = 0;
    mock_store_frame_result = 1;
    mock_vfog_direct_disabled = 0;
    mock_grade_wanted = 1;
    mock_grade_ready = 1;
    mock_grade_program = 0xabcdef0123456789ull;
    mock_grade_size = 96u;
    for (uint32_t i = 0; i < sizeof mock_grade_source; i++) mock_grade_source[i] = (uint8_t)(0x90u + i);
    mock_find_calls = mock_serialize_calls = mock_buffer_free_calls = 0;
    mock_fence_create_calls = mock_fence_destroy_calls = 0;
    mock_submit_calls = 0;
    mock_lists_lock_depth = 0;
    mock_submit_result = ASAGIRI_RESULT_OK;
    mock_created_fence = (VkFence)(uintptr_t)0x1111;
    refs = unrefs = lock_calls = shared_lock_calls = 0;
    mock_grade_scan_calls = mock_grade_build_calls = 0;
    mock_grade_scan_data = NULL;
    mock_grade_scan_length = 0;
    mock_host_buffer_count = 0;
    mock_host_buffers_null = 0;
    mock_host_bind = (asagiri_host_buffer_bind){0};
    mock_host_bind_count = 0;
    memset(mock_host_binds, 0, sizeof mock_host_binds);
    memset(mock_host_data, 0, sizeof mock_host_data);
    memset(mock_host_data_second, 0, sizeof mock_host_data_second);
}

static void test_submit_grade_host_override(void) {
    static uint8_t wire[32];
    for (uint32_t i = 0; i < sizeof wire; i++) wire[i] = (uint8_t)(0x40u + i);
    memset(flat, 0, sizeof flat);
    flat[0].asagiri_flat_state = NVN_FLAT_READY;
    flat[0].asagiri_flat = (NvnAsagiriBuffer){.data = wire, .used = sizeof wire, .cap = sizeof wire, .ops = 1};
    mock_baked_pin_test = 1;
    pin_test = 0;
    reset_grade_submit_mocks();
    const uint64_t handle = 1;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 0) == 1);
    CHECK(mock_submit_calls == 1);
    /* Wave 26 split-list pinning stays on: the NVN_FLAT_READY root is not copied or serialized. */
    CHECK(mock_serialize_calls == 0);
    CHECK(mock_submission.command_list_count == 1u);
    CHECK(mock_submission_lists[0].data == wire && mock_submission_lists[0].length == sizeof wire);
    CHECK(refs == 1 && unrefs == 1);
#if ASAGIRI_INTERFACE_VERSION >= 6u
    CHECK(mock_grade_scan_calls == 1);
    CHECK(mock_grade_scan_data == wire && mock_grade_scan_length == sizeof wire);
    CHECK(mock_grade_build_calls == 1);
    CHECK(mock_host_buffer_count == 1);
    CHECK(mock_host_buffers_null == 0);
    CHECK(mock_submission.host_buffer_count == 1);
    CHECK(mock_submission.host_buffers != NULL);
    CHECK(mock_host_bind.stage == 1u);
    CHECK(mock_host_bind.slot == 0u);
    CHECK(mock_host_bind.size == mock_grade_size);
    CHECK(mock_host_bind.program_address == mock_grade_program);
    CHECK(mock_host_bind.data != NULL);
    if (mock_host_bind.size == mock_grade_size)
        CHECK(memcmp(mock_host_data, mock_grade_source, mock_grade_size) == 0);
#else
    /* v5 has no per-program host override: grading adds no host buffer and runs no grade scan. */
    CHECK(mock_grade_scan_calls == 0);
    CHECK(mock_grade_build_calls == 0);
    CHECK(mock_host_buffer_count == 0);
    CHECK(mock_host_buffers_null == 1);
    CHECK(mock_submission.host_buffer_count == 0);
    CHECK(mock_submission.host_buffers == NULL);
#endif
    mock_info.callbacks.submission_done(NULL, mock_submission.sync_token);

    /* Neutral grade: the scan is skipped and the host buffer count is unchanged. */
    mock_baked_pin_test = 0;
    reset_grade_submit_mocks();
    mock_grade_wanted = 0;
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 0) == 1);
    CHECK(mock_submit_calls == 1);
    CHECK(mock_grade_scan_calls == 0);
    CHECK(mock_host_buffer_count == 0);
    CHECK(mock_host_buffers_null == 1);
    mock_info.callbacks.submission_done(NULL, mock_submission.sync_token);

    /* Neutral grade with the vfog mute: only the mute bind is sent, still no grade scan. */
    reset_grade_submit_mocks();
    mock_grade_wanted = 0;
    mock_effect_state_ready = 1;
    mock_mute_ready = 1;
    mock_mute_size = 1040u;
    for (uint32_t i = 0; i < sizeof mock_mute_source; i++) mock_mute_source[i] = 0x11u;
    memset(mock_mute_source + 1020u, 0x22, 4u);
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 0) == 1);
    CHECK(mock_submit_calls == 1);
    CHECK(mock_grade_scan_calls == 0);
    CHECK(mock_host_buffer_count == 1);
    CHECK(mock_host_bind.stage == 1u);
    CHECK(mock_host_bind.slot == 0u);
    CHECK(mock_host_bind.size == 1040u);
    CHECK(mock_host_bind.program_address == 0u);
    mock_info.callbacks.submission_done(NULL, mock_submission.sync_token);

#if ASAGIRI_INTERFACE_VERSION >= 6u
    /* Non-neutral grade with both the vfog mute and the grade: mute first, grade second. */
    reset_grade_submit_mocks();
    mock_effect_state_ready = 1;
    mock_mute_ready = 1;
    mock_mute_size = 1040u;
    for (uint32_t i = 0; i < sizeof mock_mute_source; i++) mock_mute_source[i] = 0x11u;
    memset(mock_mute_source + 1020u, 0x22, 4u);
    CHECK(nvn_asagiri_submit_frame(&handle, 1, 0) == 1);
    CHECK(mock_submit_calls == 1);
    CHECK(mock_grade_scan_calls == 1);
    CHECK(mock_host_buffer_count == 2);
    CHECK(mock_host_bind_count == 2);
    CHECK(mock_host_binds[0].stage == 1u && mock_host_binds[0].slot == 0u);
    CHECK(mock_host_binds[0].program_address == 0u && mock_host_binds[0].size == 1040u);
    CHECK(mock_host_binds[1].stage == 1u && mock_host_binds[1].slot == 0u);
    CHECK(mock_host_binds[1].program_address == mock_grade_program);
    CHECK(mock_host_binds[1].size == mock_grade_size);
    CHECK(mock_host_binds[1].data != NULL);
    if (mock_host_binds[1].size == mock_grade_size)
        CHECK(memcmp(mock_host_data_second, mock_grade_source, mock_grade_size) == 0);
    mock_info.callbacks.submission_done(NULL, mock_submission.sync_token);
#endif
    mock_baked_pin_test = 0;
    mock_grade_wanted = mock_grade_ready = 0;
    mock_effect_state_ready = 0;
    mock_mute_ready = 0;
    mock_store_frame_result = 1;
    mock_vfog_direct_disabled = 0;
}
#endif

int main(void) {
    set_vulkan_handles();
    test_inactive();
    start_asagiri();
    test_frame_sync();
    start_asagiri();
    test_submit_ok();
    test_drain_submitted_and_deferred_fence();
    test_scratch_limits();
    test_extended_scratch();
    start_asagiri();
#if ASAGIRI_INTERFACE_VERSION >= 5u
    test_submit_vfog_host_override();
    test_submit_grade_host_override();
    nvn_asagiri_shutdown();
    start_asagiri();
#endif
    test_flat_submit();
    start_asagiri();
    test_submit_readback_fence_ownership();
    test_unsupported_and_fallback();
    test_budget_exhausted_and_fallback();
    test_shutdown_timeout_leaks();
    test_shutdown_drain();
    start_asagiri();
    test_bulk_write_flush();
    start_asagiri();
    test_async_present();
    start_asagiri();
    test_deferred_async_present();
    start_asagiri();
    test_lazy_watch_and_dirty_sync(0);
    start_asagiri();
    test_lazy_watch_and_dirty_sync(1);
    start_asagiri();
    test_ww_buffers();
    test_wave12_bridge();
    test_wave14_bridge();
    test_e2_pinned_texture_lifetime();
    test_e2_inplace_reinit_pinned_wire();
    test_e2_tagged_no_live_fallthrough();
    test_e2_pinned_lock_order_and_unpin();
    start_asagiri();
    test_present();
    test_5090_tex_watch(0);
    test_5090_tex_watch(1);
    test_texel_ring();
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("nvn_asagiri_submit: ok\n");
    return 0;
}
#else
int main(void) {
    printf("nvn_asagiri_submit: SNX_HAVE_ASAGIRI is not set\n");
    return 0;
}
#endif

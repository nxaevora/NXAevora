/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Asagiri instance lifecycle (gpu/nvn/nvn_asagiri.c): the native switch, creation, the create_info fields, the
   stub callbacks, the failure fallback and destruction, with mocks for asagiri_create and asagiri_destroy. */
#include "nx/gpu/nvn/nvn_asagiri.h"
#include <stdio.h>

#if defined(SNX_HAVE_ASAGIRI) && SNX_HAVE_ASAGIRI
#include <asagiri/asagiri.h>
#include <string.h>

/* Shorter shutdown wait bound so the timeout test does not sleep. */
#define NVN_ASAGIRI_SHUTDOWN_WAIT_LIMIT 1
#define NVN_ASAGIRI_SHUTDOWN_WAIT_MS 0
#define NVN_ASAGIRI_SHUTDOWN_WAIT_NS 0

static int failures;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                     \
            failures++;                                                                                                \
        }                                                                                                             \
    } while (0)

static int mock_create_calls, mock_destroy_calls;
static asagiri_result mock_create_result;
static asagiri_create_info mock_info;
static asagiri* mock_created;
static asagiri* mock_destroyed;
static int mock_instance_marker;
static void (*mock_destroy_hook)(asagiri* instance);

asagiri_result asagiri_create(const asagiri_create_info* info, asagiri** out_instance) {
    mock_create_calls++;
    if (info) mock_info = *info;
    if (mock_create_result != ASAGIRI_RESULT_OK) return mock_create_result;
    if (!out_instance) return ASAGIRI_RESULT_INVALID_ARGUMENT;
    mock_created = (asagiri*)&mock_instance_marker;
    *out_instance = mock_created;
    return ASAGIRI_RESULT_OK;
}

asagiri_result asagiri_destroy(asagiri* instance) {
    CHECK(!nvn_asagiri_active());
    mock_destroy_calls++;
    mock_destroyed = instance;
    if (mock_destroy_hook) mock_destroy_hook(instance);
    return ASAGIRI_RESULT_OK;
}

asagiri_result asagiri_submission_submit(asagiri* instance, const asagiri_submission* submission,
                                         const char** out_reason) {
    (void)instance;
    (void)submission;
    (void)out_reason;
    return ASAGIRI_RESULT_OK;
}

/* This test drives the readback submit result. */
#define ASAGIRI_LIFECYCLE_TEST
#include "nvn_asagiri_test_mocks.h"

static VkPhysicalDeviceMemoryProperties mock_memory_properties;
static int mock_memory_properties_calls;

void vmaGetMemoryProperties(VmaAllocator allocator, const VkPhysicalDeviceMemoryProperties** out_properties) {
    (void)allocator;
    mock_memory_properties_calls++;
    if (out_properties) *out_properties = &mock_memory_properties;
}

static VkResult mock_submit_result;
static int mock_submit_calls;
static uint32_t mock_submit_count;
static VkCommandBuffer mock_submit_cb;
static VkFence mock_submit_fence;

VkResult vk_submit_external_cbs(const VkCommandBuffer* cbs, u32 count, VkFence fence) {
    mock_submit_calls++;
    mock_submit_count = count;
    mock_submit_cb = (cbs && count) ? cbs[0] : VK_NULL_HANDLE;
    mock_submit_fence = fence;
    return mock_submit_result;
}

static int mock_fence_destroy_calls;

static void lifecycle_vk_destroy_fence(VkDevice device, VkFence fence, const VkAllocationCallbacks* alloc) {
    (void)device;
    (void)fence;
    (void)alloc;
    mock_fence_destroy_calls++;
}

static void test_note_atomic_store(const void* ptr);
#define __atomic_store_n(ptr, val, order) \
    (test_note_atomic_store((const void*)(ptr)), __atomic_store_n((ptr), (val), (order)))
#include <stdlib.h>
static const char* p2_switch;
static const char* p2_value;
static int p2_test_mode;
static unsigned bridge_pair;
static const char* const host_winners[] = {
    "ASAGIRI_W26_PIN_VIEW", "SNX_ARCEUS_ASAGIRI_W26_PIN_VIEW",
    "ASAGIRI_W26_STAGE_FAST", "SNX_ARCEUS_ASAGIRI_W26_STAGE_FAST",
};
static char* fixture_env(const char* key) {
    if (p2_test_mode == 2) return !strcmp(key, "SNX_ARCEUS_ASAGIRI_TEXEL_DEFER") ? (char*)p2_value : NULL;
    if (!p2_test_mode) return getenv(key);
    if (p2_switch && !strcmp(key, p2_switch)) return (char*)p2_value;
    if (p2_test_mode == 8) return NULL; /* Empty environment except for the optional override above. */
    if (p2_test_mode == 9) {
        for (unsigned i = 0; i < sizeof host_winners / sizeof *host_winners; ++i)
            if (!strcmp(key, host_winners[i])) return "1";
        return NULL;
    }
    if (p2_test_mode == 7) {
        if (!strcmp(key, "SNX_ARCEUS_ASAGIRI_W26_SCRATCH_KEEP")) return bridge_pair & 1 ? "1" : "0";
        if (!strcmp(key, "SNX_ARCEUS_ASAGIRI_W26_PENDING_RADIX")) return bridge_pair & 2 ? "1" : "0";
        if (!strcmp(key, "SNX_ARCEUS_ASAGIRI_PROFILE") || !strcmp(key, "SNX_ARCEUS_PERF_TIMES")) return "1";
        return NULL;
    }
    if (p2_test_mode == 6) return !strcmp(key, "SNX_ARCEUS_ASAGIRI_W26_PENDING_RADIX") ? "1" : NULL;
    if (p2_test_mode == 5) return !strcmp(key, "SNX_ARCEUS_ASAGIRI_W26_SCRATCH_KEEP") ? "1" : NULL;
    if (p2_test_mode == 4 && !strcmp(key, "SNX_ARCEUS_ASAGIRI_W26_BRIDGE_DIAG")) return "1";
    if (p2_test_mode == 4 && !strcmp(key, "SNX_ARCEUS_W25_COUNT")) return NULL;
    if (!strcmp(key, "SNX_ARCEUS_ASAGIRI_PROFILE") || !strcmp(key, "SNX_ARCEUS_PERF_TIMES") ||
        !strcmp(key, p2_test_mode == 3 ? "SNX_ARCEUS_W26_JOIN" : "SNX_ARCEUS_W25_COUNT")) return "1";
    return NULL;
}
#define getenv fixture_env
#include "nx/gpu/nvn/nvn_asagiri.c"
#undef getenv
#undef __atomic_store_n

static int mock_instance_store_calls, mock_active_store_calls, mock_instance_stores_before_active;
static asagiri* mock_active_store_instance;

static void test_note_atomic_store(const void* ptr) {
    if (ptr == (const void*)&g_asagiri_instance) {
        mock_instance_store_calls++;
    } else if (ptr == (const void*)&g_asagiri_active) {
        mock_active_store_calls++;
        mock_instance_stores_before_active = mock_instance_store_calls;
        mock_active_store_instance = __atomic_load_n(&g_asagiri_instance, __ATOMIC_ACQUIRE);
    }
}

static int mock_destroy_saw_active_closed, mock_destroy_saw_instance_null;

static void check_destroy_state(asagiri* instance) {
    (void)instance;
    mock_destroy_saw_active_closed = __atomic_load_n(&g_asagiri_active, __ATOMIC_ACQUIRE) == 0;
    mock_destroy_saw_instance_null = __atomic_load_n(&g_asagiri_instance, __ATOMIC_ACQUIRE) == NULL;
}

static int lifecycle_gate_bad;

static void lifecycle_gate_hook(void) {
    if (__atomic_load_n(&g_asagiri_active_submissions, __ATOMIC_SEQ_CST) != 1) lifecycle_gate_bad = 1;
}

static void set_host_memory_default(void) {
    memset(&mock_memory_properties, 0, sizeof mock_memory_properties);
    mock_memory_properties.memoryTypeCount = 1u;
    mock_memory_properties.memoryTypes[0].propertyFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
}

static void set_vulkan_handles(void) {
    memset(&g_vk, 0, sizeof g_vk);
    memset(&g_vk.dev, 0x5a, sizeof g_vk.dev);
    memset(&g_vk.gfx, 0x5a, sizeof g_vk.gfx);
    g_vk.gfx_family = 7u;
    set_host_memory_default();
}

static void setup_start_mocks(void) {
    g_nvn_asagiri_native = 1;
    mock_create_calls = 0;
    mock_destroy_calls = 0;
    mock_create_result = ASAGIRI_RESULT_OK;
    mock_created = NULL;
    mock_destroyed = NULL;
    memset(&mock_info, 0, sizeof mock_info);
}

static void test_native_off(void) {
    g_nvn_asagiri_native = 0;
    mock_create_calls = 0;
    mock_create_result = ASAGIRI_RESULT_OK;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == 0);
    CHECK(!g_asagiri_scratch_keep && !g_pending_radix);
    CHECK(nvn_asagiri_active() == 0);
}

static int event_calls;
static void shutdown_during_event(void) {
    event_calls++;
    CHECK(g_asagiri_active_calls == 1);
    nvn_asagiri_shutdown();
    CHECK(!mock_destroy_calls && g_asagiri_shutting_down);
}

static void test_create_and_shutdown(void) {
    g_nvn_asagiri_native = 1;
    mock_create_calls = 0;
    mock_destroy_calls = 0;
    mock_create_result = ASAGIRI_RESULT_OK;
    mock_created = NULL;
    mock_destroyed = NULL;
    memset(&mock_info, 0, sizeof mock_info);
    mock_instance_store_calls = mock_active_store_calls = mock_instance_stores_before_active = 0;
    mock_active_store_instance = NULL;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == 1);
    CHECK(nvn_asagiri_active() == 1);
    CHECK(mock_instance_store_calls >= 1);
    CHECK(mock_active_store_calls == 1);
    CHECK(mock_instance_stores_before_active >= 1);
    CHECK(mock_active_store_instance == mock_created);
    CHECK(mock_info.size == sizeof(asagiri_create_info));
    CHECK(mock_info.version == ASAGIRI_INTERFACE_VERSION);
    CHECK(mock_info.device == (asagiri_vulkan_handle)(uintptr_t)g_vk.dev);
    CHECK(mock_info.queue == (asagiri_vulkan_handle)(uintptr_t)g_vk.gfx);
    CHECK(mock_info.queue_family_index == (uint32_t)g_vk.gfx_family);
    CHECK(mock_info.host_memory_type_index == 0u);
    CHECK(mock_info.host_memory_coherent == 1u);
    CHECK(mock_memory_properties_calls >= 1);
    CHECK(mock_info.settings.size == sizeof(asagiri_settings));
    CHECK(mock_info.settings.version == ASAGIRI_INTERFACE_VERSION);
    CHECK(mock_info.settings.flags == 0u);
    CHECK(mock_info.callbacks.size == sizeof(asagiri_callbacks));
    CHECK(mock_info.callbacks.version == ASAGIRI_INTERFACE_VERSION);
    CHECK(mock_info.callbacks.memory_find != NULL);
    CHECK(mock_info.callbacks.memory_find_run == asagiri_cb_memory_find_run);
    CHECK(mock_info.callbacks.object_find != NULL);
    CHECK(mock_info.callbacks.shader_get != NULL);
    CHECK(mock_info.callbacks.submission_done != NULL);
    CHECK(mock_info.callbacks.frame_done != NULL);
    CHECK(mock_info.callbacks.effect_point != NULL);
    CHECK(mock_info.callbacks.log != NULL);
    CHECK(mock_info.callbacks.command_buffers_ready != NULL);
    CHECK(mock_info.callbacks.submit_readback != NULL);
    CHECK(mock_info.callbacks.range_gpu_written != NULL);
    CHECK(mock_info.user_data == NULL);
    CHECK(mock_info.callbacks.memory_find(NULL, 0x1000u, 0x10u) == NULL);
    CHECK(!mock_info.callbacks.object_find(NULL, 0x1000u, 1u, NULL));
    CHECK(mock_info.callbacks.shader_get(NULL, 0x1000u, 1u, 0u, NULL) == ASAGIRI_RESULT_INVALID_ARGUMENT);
    mock_info.callbacks.submission_done(NULL, 1u);
    mock_info.callbacks.frame_done(NULL, 1u);
    mock_info.callbacks.effect_point(NULL, "target", 0u, NULL, 0u);
    const int log_before = mock_log_calls;
    mock_info.callbacks.log(NULL, ASAGIRI_LOG_INFO, "info");
    mock_info.callbacks.log(NULL, ASAGIRI_LOG_WARNING, "warning");
    mock_info.callbacks.log(NULL, ASAGIRI_LOG_ERROR, NULL);
    CHECK(mock_log_calls == log_before + 3);
    AsagiriInFlight* in_flight = calloc(1, sizeof *in_flight);
    CHECK(in_flight != NULL);
    if (in_flight) {
        in_flight->sync_token = 1u;
        in_flight->fence = (VkFence)(uintptr_t)0x9999;
        asagiri_in_flight_add(in_flight);
        mock_info.callbacks.command_buffers_ready(NULL, 1u, NULL, 0u);
        mock_info.callbacks.submission_done(NULL, 1u);
    }
    /* Simulate shutdown racing each callback. The timeout keeps admission closed. */
    mock_object_event_hook = shutdown_during_event;
    nvn_asagiri_object_changed(NVN_OBJ_TEXTURE, 1, 1);
    CHECK(event_calls == 1 && !g_asagiri_active_calls);
    nvn_asagiri_object_changed(NVN_OBJ_TEXTURE, 1, 1);
    nvn_asagiri_object_removed(NVN_OBJ_TEXTURE, 1, 1);
    CHECK(event_calls == 1);
    asagiri_active_store(1);
    __atomic_store_n(&g_asagiri_shutting_down, 0, __ATOMIC_SEQ_CST);
    nvn_asagiri_object_removed(NVN_OBJ_TEXTURE, 1, 1);
    CHECK(event_calls == 2 && !g_asagiri_active_calls);
    mock_object_event_hook = NULL;

    AsagiriInFlight* pending = calloc(1, sizeof *pending);
    pending->arena = asagiri_arena_chunk_new(8);
    pending->fence = (VkFence)(uintptr_t)1;
    asagiri_in_flight_add(pending);
    g_asagiri_current_submission = pending;
    asagiri_shaders_retire(calloc(1, sizeof(AsagiriShaderEntry)));
    CHECK(g_asagiri_retired_shaders);
    mock_destroy_saw_active_closed = mock_destroy_saw_instance_null = 0;
    mock_destroy_hook = check_destroy_state;
    nvn_asagiri_shutdown();
    CHECK(mock_destroy_calls == 1);
    CHECK(mock_destroyed == mock_created);
    CHECK(mock_fences_destroyed == 2 && !g_asagiri_current_submission);
    CHECK(!g_asagiri_in_flight && !g_asagiri_retired_shaders);
    CHECK(mock_destroy_saw_active_closed == 1);
    CHECK(mock_destroy_saw_instance_null == 1);
    CHECK(nvn_asagiri_active() == 0);
    mock_destroy_hook = NULL;
    nvn_asagiri_shutdown();
    CHECK(mock_destroy_calls == 1);
}

static void test_create_failure(void) {
    const asagiri_result results[] = {ASAGIRI_RESULT_UNSUPPORTED, ASAGIRI_RESULT_INVALID_ARGUMENT};
    for (unsigned i = 0; i < sizeof results / sizeof *results; ++i) {
        g_nvn_asagiri_native = 1;
        mock_create_calls = 0;
        mock_destroy_calls = 0;
        mock_create_result = results[i];
        CHECK(nvn_asagiri_start() == 1);
        CHECK(mock_create_calls == 1);
        CHECK(nvn_asagiri_active() == 0);
        nvn_asagiri_shutdown();
        CHECK(mock_destroy_calls == 0);
    }
}

static void test_object_event_gate(void) {
    g_nvn_asagiri_native = 1;
    mock_create_calls = 0;
    mock_destroy_calls = 0;
    mock_create_result = ASAGIRI_RESULT_OK;
    mock_created = NULL;
    mock_destroyed = NULL;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(nvn_asagiri_active() == 1);
    mock_object_changed_calls = 0;
    mock_object_removed_calls = 0;
    lifecycle_gate_bad = 0;
    mock_object_event_hook = lifecycle_gate_hook;
    nvn_asagiri_object_changed(NVN_OBJ_TEXTURE, 0x1800u, 2u);
    nvn_asagiri_object_removed(NVN_OBJ_TEXTURE, 0x1800u, 2u);
    CHECK(mock_object_changed_calls == 1 && mock_object_removed_calls == 1);
    CHECK(lifecycle_gate_bad == 0);
    CHECK(__atomic_load_n(&g_asagiri_active_submissions, __ATOMIC_SEQ_CST) == 0);
    mock_object_event_hook = NULL;
    mock_destroy_hook = NULL;
    nvn_asagiri_shutdown();
    CHECK(mock_destroy_calls == 1);
    CHECK(nvn_asagiri_active() == 0);
}

static void test_host_memory_selection(void) {
    setup_start_mocks();
    memset(&mock_memory_properties, 0, sizeof mock_memory_properties);
    mock_memory_properties.memoryTypeCount = 4u;
    mock_memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    mock_memory_properties.memoryTypes[1].propertyFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    mock_memory_properties.memoryTypes[2].propertyFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    mock_memory_properties.memoryTypes[3].propertyFlags =
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == 1);
    CHECK(mock_info.host_memory_type_index == 2u);
#if ASAGIRI_INTERFACE_VERSION >= 5u
    CHECK(mock_info.device_memory_type_index == 3u);
#endif
    CHECK(mock_info.host_memory_coherent == 0u);
    CHECK(nvn_asagiri_active() == 1);
    nvn_asagiri_shutdown();
    CHECK(nvn_asagiri_active() == 0);

    setup_start_mocks();
    memset(&mock_memory_properties, 0, sizeof mock_memory_properties);
    mock_memory_properties.memoryTypeCount = 3u;
    mock_memory_properties.memoryTypes[0].propertyFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    mock_memory_properties.memoryTypes[1].propertyFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    mock_memory_properties.memoryTypes[2].propertyFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == 1);
    CHECK(mock_info.host_memory_type_index == 1u);
    CHECK(mock_info.host_memory_coherent == 1u);
    nvn_asagiri_shutdown();

    setup_start_mocks();
    memset(&mock_memory_properties, 0, sizeof mock_memory_properties);
    mock_memory_properties.memoryTypeCount = 2u;
    mock_memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    mock_memory_properties.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == 1);
    CHECK(mock_info.host_memory_type_index == 1u);
    CHECK(mock_info.host_memory_coherent == 0u);
    nvn_asagiri_shutdown();

    setup_start_mocks();
    memset(&mock_memory_properties, 0, sizeof mock_memory_properties);
    mock_memory_properties.memoryTypeCount = 1u;
    mock_memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    const int log_before = mock_log_calls;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == 0);
    CHECK(nvn_asagiri_active() == 0);
    CHECK(mock_log_calls > log_before);
#if ASAGIRI_INTERFACE_VERSION >= 5u
    /* A host-visible heap alone cannot back V5 images. */
    setup_start_mocks();
    mock_memory_properties.memoryTypeCount = 1u;
    mock_memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == 0);
    CHECK(nvn_asagiri_active() == 0);
#endif
    set_host_memory_default();
}

static void test_submit_readback(void) {
    set_host_memory_default();
    setup_start_mocks();
    vkDestroyFence = lifecycle_vk_destroy_fence;
    mock_fence_destroy_calls = 0;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_info.callbacks.submit_readback != NULL);
    asagiri_submit_readback_fn cb = mock_info.callbacks.submit_readback;
    if (!cb) {
        nvn_asagiri_shutdown();
        return;
    }
    const asagiri_vulkan_handle cb_handle = (asagiri_vulkan_handle)(uintptr_t)0x7777;
    const asagiri_vulkan_handle fence_handle = (asagiri_vulkan_handle)(uintptr_t)0x8888;

    mock_submit_calls = 0;
    CHECK(cb(NULL, 0u, fence_handle) == ASAGIRI_RESULT_INVALID_ARGUMENT);
    CHECK(cb(NULL, cb_handle, 0u) == ASAGIRI_RESULT_INVALID_ARGUMENT);
    CHECK(mock_submit_calls == 0);

    const VkDevice saved_dev = g_vk.dev;
    const VkQueue saved_gfx = g_vk.gfx;
    g_vk.dev = VK_NULL_HANDLE;
    CHECK(cb(NULL, cb_handle, fence_handle) == ASAGIRI_RESULT_UNSUPPORTED);
    g_vk.dev = saved_dev;
    g_vk.gfx = VK_NULL_HANDLE;
    CHECK(cb(NULL, cb_handle, fence_handle) == ASAGIRI_RESULT_UNSUPPORTED);
    g_vk.gfx = saved_gfx;

    mock_submit_result = VK_SUCCESS;
    mock_submit_count = 0u;
    mock_submit_cb = VK_NULL_HANDLE;
    mock_submit_fence = VK_NULL_HANDLE;
    CHECK(cb(NULL, cb_handle, fence_handle) == ASAGIRI_RESULT_OK);
    CHECK(mock_submit_calls == 1);
    CHECK(mock_submit_count == 1u);
    CHECK(mock_submit_cb == (VkCommandBuffer)(uintptr_t)cb_handle);
    CHECK(mock_submit_fence == (VkFence)(uintptr_t)fence_handle);
    CHECK(mock_fence_destroy_calls == 0);

    mock_submit_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    CHECK(cb(NULL, cb_handle, fence_handle) == ASAGIRI_RESULT_OUT_OF_MEMORY);
    mock_submit_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    CHECK(cb(NULL, cb_handle, fence_handle) == ASAGIRI_RESULT_OUT_OF_MEMORY);
    mock_submit_result = VK_ERROR_UNKNOWN;
    CHECK(cb(NULL, cb_handle, fence_handle) == ASAGIRI_RESULT_UNSUPPORTED);
    CHECK(mock_fence_destroy_calls == 0);
    mock_submit_result = VK_SUCCESS;
    nvn_asagiri_shutdown();
}

static void test_range_gpu_written(void) {
    set_host_memory_default();
    setup_start_mocks();
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_info.callbacks.range_gpu_written != NULL);
    asagiri_range_gpu_written_fn cb = mock_info.callbacks.range_gpu_written;
    if (!cb) {
        nvn_asagiri_shutdown();
        return;
    }
    const int before = mock_range_read_calls;
    cb(NULL, 0x100000u, 0x100u);
    CHECK(g_own_watch_any && mock_range_read_calls == before);
    cb(NULL, 0u, 0x100u);
    cb(NULL, 0x1000u, 0u);
    cb(NULL, 0u, 0u);
    cb(NULL, UINT64_MAX - 8u, 16u);
    nvn_asagiri_shutdown();
    CHECK(!g_own_watch_any && mock_range_read_calls == before + 2); /* pending bytes and all-range drain */
    CHECK(mock_written == 1 && mock_written_cpu == 0x100000u && mock_written_size == 0x100u);
}

static void test_shutdown_timeout(void) {
    g_nvn_asagiri_native = 1;
    mock_create_calls = 0;
    mock_destroy_calls = 0;
    mock_create_result = ASAGIRI_RESULT_OK;
    mock_created = NULL;
    mock_destroyed = NULL;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(nvn_asagiri_active() == 1);
    const int destroy_before = mock_destroy_calls;
    const int log_before = mock_log_calls;
    __atomic_store_n(&g_asagiri_active_submissions, 1, __ATOMIC_SEQ_CST);
    nvn_asagiri_shutdown();
    CHECK(mock_destroy_calls == destroy_before);
    CHECK(nvn_asagiri_active() == 0);
    CHECK(__atomic_load_n(&g_asagiri_active, __ATOMIC_ACQUIRE) == 0);
    CHECK(__atomic_load_n(&g_asagiri_instance, __ATOMIC_ACQUIRE) == mock_created);
    CHECK(__atomic_load_n(&g_asagiri_shutting_down, __ATOMIC_SEQ_CST) == 1);
    CHECK(mock_log_calls > log_before);
    mock_object_changed_calls = 0;
    mock_object_removed_calls = 0;
    nvn_asagiri_object_changed(NVN_OBJ_TEXTURE, 0x1000u, 1u);
    nvn_asagiri_object_removed(NVN_OBJ_TEXTURE, 0x1000u, 1u);
    CHECK(mock_object_changed_calls == 0 && mock_object_removed_calls == 0);
}

static void fixture_edge(unsigned a, uint64_t b, uint64_t c, uint64_t d, unsigned e) {
    (void)a; (void)b; (void)c; (void)d; (void)e;
}
static void test_native_defaults(void) {
    const char* values[] = {NULL, "", "0", "1", "2", "01", "yes"};
    p2_test_mode = 2;
    for (unsigned i = 0; i < sizeof values / sizeof *values; ++i) {
        const int on = i == 0 || i == 3;
        int bad = -1;
        CHECK(nvn_asagiri_native_parse(values[i], 0, &bad) == on && bad == (i > 3));
        CHECK(!nvn_asagiri_native_parse(values[i], 1, &bad) && bad == (i > 3));
        p2_value = values[i];
        setup_start_mocks();
        CHECK(nvn_asagiri_start() == 1 && nvn_asagiri_active());
        CHECK(g_nvn_texel_defer == on && !g_asagiri_profile_on && !p2_mode(0));
        nvn_asagiri_shutdown();
        CHECK(!g_nvn_texel_defer);
    }
    p2_test_mode = 0;
    p2_value = NULL;
}

static uint64_t fixture_clock(void) { static uint64_t tick; return ++tick; }

static void test_p2_start(void) {
    static WDiag diag;
    WDiag* saved = w_gpu;
    w_gpu = &diag;
    diag.edge = fixture_edge;
    p2_test_mode = 1;
    const char* conflicts[] = {"W25_JOIN","W25_SPARSE","W25_CV","W23_GATES_ONLY","W23_DIAG","W24_CV","PROFILE"};
    char env[80];
    for (unsigned i=0; i<sizeof conflicts/sizeof *conflicts; ++i) {
        snprintf(env, sizeof env, "SNX_ARCEUS_%s", conflicts[i]);
        p2_switch = env;
        p2_value = "1";
        CHECK(p2_mode(1) < 0);
        p2_value = "";
        CHECK(p2_mode(1) < 0);
        p2_value = "0";
        CHECK(p2_mode(1) == P2_COUNT);
    }
    p2_switch = "SNX_ARCEUS_W25_COUNT";
    p2_value = "0";
    CHECK(!p2_mode(1));
    p2_value = "1 ";
    setup_start_mocks();
    CHECK(nvn_asagiri_start() == 1 && !diag.on && !diag.p2);
    nvn_asagiri_shutdown();
    p2_switch = "SNX_ARCEUS_PERF_TIMES";
    p2_value = "0";
    CHECK(p2_mode(1) < 0);
    p2_switch = NULL;
    CHECK(p2_mode(0) < 0);
    setup_start_mocks();
    CHECK(nvn_asagiri_start() == 1 && diag.on == W_CV_ONLY && diag.p2 && diag.p2->mode == P2_COUNT);
    nvn_asagiri_shutdown();
    free(diag.p2);
    diag.p2 = NULL;
    diag.on = 0;
    diag.now = fixture_clock;
    p2_test_mode = 3;
    g_nvn_asagiri_lazy_watch = 2;
    for (unsigned i = 0; i < sizeof host_winners / sizeof *host_winners; ++i) {
        p2_switch = host_winners[i];
        p2_value = "0";
        CHECK(w26_requested() == 1);
        p2_value = "1";
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && !diag.on && !diag.p2);
        nvn_asagiri_shutdown();
    }
    p2_switch = "SNX_ARCEUS_W26_JOIN";
    p2_value = "1 ";
    setup_start_mocks();
    CHECK(nvn_asagiri_start() && !diag.on && !diag.p2);
    nvn_asagiri_shutdown();
    p2_switch = "SNX_ARCEUS_W25_COUNT";
    p2_value = "1";
    setup_start_mocks();
    CHECK(nvn_asagiri_start() && !diag.on && !diag.p2);
    nvn_asagiri_shutdown();
    p2_switch = NULL;
    P2* first = NULL;
    for (int i = 0; i < 2; ++i) {
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && diag.on == W_CV_ONLY && diag.p2 && diag.p2->mode == P2_HOST);
        CHECK(diag.p2->host.resolution == 1 && (!i || diag.p2 == first));
        CHECK(!g_asagiri_scratch_keep && !g_pending_radix && !bridge_diag.on);
        first = diag.p2;
        nvn_asagiri_shutdown();
    }
    free(diag.p2);
    diag.p2 = NULL;
    diag.on = 0;
    w_gpu = saved;
    g_nvn_asagiri_lazy_watch = 0;
    p2_test_mode = 0;
}

#if ASAGIRI_INTERFACE_VERSION >= 6u
static void test_render_scale(void) {
    set_vulkan_handles();
    g_vk_scale = 1.5f;
    setup_start_mocks();
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == 1);
    CHECK(mock_info.version == ASAGIRI_INTERFACE_VERSION);
    CHECK(mock_info.render_scale == g_vk_scale);
    nvn_asagiri_shutdown();
    g_vk_scale = 1.0f;
}

static void test_max_anisotropy(void) {
    set_vulkan_handles();
    g_vk.feat.samplerAnisotropy = 1;
    g_vk.props.limits.maxSamplerAnisotropy = 4.0f;
    g_vk_anisotropy = 16;
    setup_start_mocks();
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == 1);
    CHECK(mock_info.max_anisotropy == 4u);
    nvn_asagiri_shutdown();

    set_vulkan_handles();
    g_vk.feat.samplerAnisotropy = 1;
    g_vk.props.limits.maxSamplerAnisotropy = 64.0f;
    g_vk_anisotropy = 8;
    setup_start_mocks();
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_info.max_anisotropy == 8u);
    nvn_asagiri_shutdown();

    set_vulkan_handles();
    g_vk.feat.samplerAnisotropy = 1;
    g_vk.props.limits.maxSamplerAnisotropy = 64.0f;
    g_vk_anisotropy = 32;
    setup_start_mocks();
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_info.max_anisotropy == NVN_ASAGIRI_MAX_ANISOTROPY);
    nvn_asagiri_shutdown();

    set_vulkan_handles();
    g_vk.feat.samplerAnisotropy = 1;
    g_vk.props.limits.maxSamplerAnisotropy = 16.0f;
    g_vk_anisotropy = 1;
    setup_start_mocks();
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_info.max_anisotropy == 0u);
    nvn_asagiri_shutdown();

    set_vulkan_handles();
    g_vk.feat.samplerAnisotropy = 0;
    g_vk.props.limits.maxSamplerAnisotropy = 16.0f;
    g_vk_anisotropy = 16;
    setup_start_mocks();
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_info.max_anisotropy == 0u);
    nvn_asagiri_shutdown();
    g_vk_anisotropy = 0;
}
#endif

static void test_bridge_start(void) {
    const char* keys[] = {"SNX_ARCEUS_ASAGIRI_W26_BRIDGE_DIAG", "SNX_ARCEUS_ASAGIRI_W26_BRIDGE_DIAG",
                          "ASAGIRI_WW_BUFFERS", "SNX_ARCEUS_ASAGIRI_W26_STAGE_DIAG", "SNX_ARCEUS_W26_JOIN",
                          "SNX_ARCEUS_PERF_TIMES", "SNX_ARCEUS_ASAGIRI_PROFILE", "SNX_ARCEUS_ASAGIRI_LAZY_WATCH"};
    const char* values[] = {"0", "1 ", "1", "1", "1", "0", "0", "1"};
    p2_test_mode = 4;
    g_nvn_asagiri_lazy_watch = 2;
    for (unsigned i = 0; i < sizeof keys / sizeof *keys; ++i) {
        p2_switch = keys[i];
        p2_value = values[i];
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && !bridge_diag.on);
        nvn_asagiri_shutdown();
    }
    p2_switch = NULL;
    for (int i = 0; i < 2; ++i) {
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && bridge_diag.on == (ASAGIRI_INTERFACE_VERSION >= 5u));
        CHECK(!g_asagiri_scratch_keep && !g_pending_radix);
        CHECK(!bridge_diag.ordinal[0] && !bridge_diag.windows[0].jobs);
        bridge_diag.ordinal[0] = 5;
        bridge_diag.windows[0].jobs = 1;
        nvn_asagiri_shutdown();
        CHECK(!bridge_diag.on);
    }
    const char* scratch = "SNX_ARCEUS_ASAGIRI_W26_SCRATCH_KEEP";
    const char* radix = "SNX_ARCEUS_ASAGIRI_W26_PENDING_RADIX";
    const struct { int mode; const char *key, *value; int keep, radix; } defaults[] = {
        {8, NULL, NULL, 1, 1}, {9, NULL, NULL, 1, 1},
        {8, scratch, "0", 0, 1}, {8, radix, "0", 1, 0},
        {9, "ASAGIRI_W26_SCRATCH_KEEP", "0", 0, 1}, {9, "ASAGIRI_W26_PENDING_RADIX", "0", 1, 0},
        {5, "ASAGIRI_W26_SCRATCH_KEEP", "0", 0, 1}, {6, "ASAGIRI_W26_PENDING_RADIX", "0", 1, 0},
        {8, "ASAGIRI_W26_SCRATCH_KEEP", "01", 0, 0}, {8, radix, "bad", 0, 0},
        {8, "SNX_ARCEUS_ASAGIRI_WW_BUFFERS", "1", 0, 0}, {8, "SNX_ARCEUS_W26_JOIN", "1", 0, 0}
    };
    for (unsigned i = 0; i < sizeof defaults / sizeof *defaults; ++i) {
        p2_test_mode = defaults[i].mode;
        p2_switch = defaults[i].key;
        p2_value = defaults[i].value;
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && !bridge_diag.on);
        CHECK(g_asagiri_scratch_keep == (ASAGIRI_INTERFACE_VERSION >= 5u && defaults[i].keep));
        CHECK(!!g_pending_radix == (ASAGIRI_INTERFACE_VERSION >= 5u && defaults[i].radix));
        nvn_asagiri_shutdown();
        CHECK(!g_asagiri_scratch_keep && !g_pending_radix);
    }
    p2_test_mode = 8;
    p2_switch = NULL;
    for (int ww = 0; ww <= 1; ++ww) {
        g_nvn_asagiri_lazy_watch = ww ? 2 : 1;
        g_nvn_asagiri_ww_buffers = ww;
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && !g_asagiri_scratch_keep && !g_pending_radix && !bridge_diag.on);
        nvn_asagiri_shutdown();
    }
    g_nvn_asagiri_ww_buffers = 0;
    p2_test_mode = 5;
    const char* bad[] = {"", "0", "2", "01", "1 ", "true"};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        p2_switch = scratch;
        p2_value = bad[i];
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && !g_asagiri_scratch_keep);
        nvn_asagiri_shutdown();
    }
    const char* conflicts[] = {"SNX_ARCEUS_ASAGIRI_W26_BRIDGE_DIAG", "ASAGIRI_WW_BUFFERS",
                               "SNX_ARCEUS_W26_JOIN", "ASAGIRI_W26_PIN_CACHE", "SNX_ARCEUS_ASAGIRI_LAZY_WATCH"};
    for (unsigned i = 0; i < sizeof conflicts / sizeof *conflicts; ++i) {
        p2_switch = conflicts[i];
        p2_value = "1";
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && !g_asagiri_scratch_keep && !bridge_diag.on);
        nvn_asagiri_shutdown();
    }
    for (int i = 0; i < 2; ++i) {
        p2_switch = i ? "SNX_ARCEUS_ASAGIRI_PROFILE" : NULL;
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && g_asagiri_scratch_keep == (ASAGIRI_INTERFACE_VERSION >= 5u));
        CHECK(!g_asagiri_scratch.cap);
        AsagiriSubmitScratch pool;
        CHECK(asagiri_scratch_take(77, &pool));
        asagiri_scratch_put(&pool);
        CHECK(g_asagiri_scratch.cap == (ASAGIRI_INTERFACE_VERSION >= 5u ? 77u : 0u));
        nvn_asagiri_shutdown();
        CHECK(!g_asagiri_scratch_keep && !g_asagiri_scratch.cap);
    }
    p2_test_mode = 6;
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        p2_switch = "SNX_ARCEUS_ASAGIRI_W26_PENDING_RADIX";
        p2_value = bad[i];
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && !g_pending_radix);
        nvn_asagiri_shutdown();
    }
    for (unsigned i = 0; i < sizeof conflicts / sizeof *conflicts; ++i) {
        p2_switch = conflicts[i];
        p2_value = "1";
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && !g_pending_radix && !g_asagiri_scratch_keep && !bridge_diag.on);
        nvn_asagiri_shutdown();
    }
    for (int i = 0; i < 2; ++i) {
        p2_switch = i ? "SNX_ARCEUS_ASAGIRI_PROFILE" : NULL;
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && !!g_pending_radix == (ASAGIRI_INTERFACE_VERSION >= 5u));
        nvn_asagiri_shutdown();
        CHECK(!g_pending_radix);
    }
    p2_test_mode = 7;
    p2_switch = NULL;
    for (int pair = 3; pair >= 0; --pair) {
        bridge_pair = (unsigned)pair;
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && !bridge_diag.on);
        CHECK(g_asagiri_scratch_keep == (ASAGIRI_INTERFACE_VERSION >= 5u && (pair & 1)));
        CHECK(!!g_pending_radix == (ASAGIRI_INTERFACE_VERSION >= 5u && (pair & 2)));
        nvn_asagiri_shutdown();
        CHECK(!g_asagiri_scratch_keep && !g_pending_radix);
    }
    bridge_pair = 3;
    for (unsigned i = 0; i < sizeof host_winners / sizeof *host_winners; ++i) {
        p2_switch = host_winners[i];
        p2_value = "1";
        p2_test_mode = 4;
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && !bridge_diag.on);
        nvn_asagiri_shutdown();
        p2_test_mode = 7;
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && (g_asagiri_scratch_keep && g_pending_radix) == (ASAGIRI_INTERFACE_VERSION >= 5u));
        nvn_asagiri_shutdown();
        p2_value = "0";
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && (g_asagiri_scratch_keep && g_pending_radix) == (ASAGIRI_INTERFACE_VERSION >= 5u));
        nvn_asagiri_shutdown();
    }
    const struct { const char *key, *value; } veto[] = {
        {"SNX_ARCEUS_ASAGIRI_W26_BRIDGE_DIAG", "1"}, {"SNX_ARCEUS_W26_JOIN", "1"},
        {"SNX_ARCEUS_W25_COUNT", "1"}, {"SNX_ARCEUS_W24_CV", "1"},
        {"ASAGIRI_W26_PIN_EPOCH_DIAG", "1"}, {"SNX_ARCEUS_ASAGIRI_W26_PIN_EPOCH_DIAG", "1"},
        {"SNX_ARCEUS_ASAGIRI_WW_BUFFERS", "1"}, {"SNX_ARCEUS_ASAGIRI_W26_BRIDGE_DIAG", "01"},
        {scratch, "01"}, {"SNX_ARCEUS_ASAGIRI_W26_PENDING_RADIX", "01"}
    };
    for (unsigned i = 0; i < sizeof veto / sizeof *veto; ++i) {
        p2_switch = veto[i].key;
        p2_value = veto[i].value;
        setup_start_mocks();
        CHECK(nvn_asagiri_start() && !g_asagiri_scratch_keep && !g_pending_radix && !bridge_diag.on);
        nvn_asagiri_shutdown();
    }
    p2_switch = NULL;
    g_nvn_asagiri_lazy_watch = 0;
    p2_test_mode = 0;
}

int main(void) {
    set_vulkan_handles();
    test_native_off();
    test_create_and_shutdown();
    test_create_failure();
    test_object_event_gate();
    test_host_memory_selection();
    test_submit_readback();
    test_range_gpu_written();
    test_native_defaults();
    test_p2_start();
#if ASAGIRI_INTERFACE_VERSION >= 6u
    test_render_scale();
    test_max_anisotropy();
#endif
    test_bridge_start();
    test_shutdown_timeout();
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("nvn_asagiri_lifecycle: ok\n");
    return 0;
}
#else
int main(void) {
    printf("nvn_asagiri_lifecycle: SNX_HAVE_ASAGIRI is not set\n");
    return 0;
}
#endif

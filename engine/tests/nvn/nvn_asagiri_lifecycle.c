/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Asagiri instance lifecycle (gpu/nvn/nvn_asagiri.c): the native switch, creation, the create_info fields, the
   stub callbacks, the failure fallback and destruction, with mocks for asagiri_create and asagiri_destroy. */
#include "nx/gpu/nvn/nvn_asagiri.h"
#include <stdio.h>

#if defined(SNX_HAVE_ASAGIRI) && SNX_HAVE_ASAGIRI
#include <asagiri/asagiri.h>
#include <string.h>

static int failures;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                     \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static int mock_create_calls, mock_destroy_calls, mock_log_calls;
static asagiri_result mock_create_result;
static asagiri_create_info mock_info;
static asagiri* mock_created;
static asagiri* mock_destroyed;
static int mock_instance_marker;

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
    mock_destroy_calls++;
    mock_destroyed = instance;
    return ASAGIRI_RESULT_OK;
}

#include "nx/gpu/nvn/nvn_asagiri.c"

VkState g_vk;
int g_nvn_asagiri_native;

void logf_(int lvl, const char* fmt, ...) {
    (void)lvl;
    (void)fmt;
    mock_log_calls++;
}

static void set_vulkan_handles(void) {
    memset(&g_vk, 0, sizeof g_vk);
    memset(&g_vk.dev, 0x5a, sizeof g_vk.dev);
    memset(&g_vk.gfx, 0x5a, sizeof g_vk.gfx);
    g_vk.gfx_family = 7u;
}

static void test_native_off(void) {
    g_nvn_asagiri_native = 0;
    mock_create_calls = 0;
    mock_create_result = ASAGIRI_RESULT_OK;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == 0);
    CHECK(nvn_asagiri_active() == 0);
}

static void test_create_and_shutdown(void) {
    g_nvn_asagiri_native = 1;
    mock_create_calls = 0;
    mock_destroy_calls = 0;
    mock_create_result = ASAGIRI_RESULT_OK;
    mock_created = NULL;
    mock_destroyed = NULL;
    memset(&mock_info, 0, sizeof mock_info);
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == 1);
    CHECK(nvn_asagiri_active() == 1);
    CHECK(mock_info.size == sizeof(asagiri_create_info));
    CHECK(mock_info.version == ASAGIRI_INTERFACE_VERSION);
    CHECK(mock_info.device == (asagiri_vulkan_handle)(uintptr_t)g_vk.dev);
    CHECK(mock_info.queue == (asagiri_vulkan_handle)(uintptr_t)g_vk.gfx);
    CHECK(mock_info.queue_family_index == (uint32_t)g_vk.gfx_family);
    CHECK(mock_info.settings.size == sizeof(asagiri_settings));
    CHECK(mock_info.settings.version == ASAGIRI_INTERFACE_VERSION);
    CHECK(mock_info.settings.flags == 0u);
    CHECK(mock_info.callbacks.size == sizeof(asagiri_callbacks));
    CHECK(mock_info.callbacks.version == ASAGIRI_INTERFACE_VERSION);
    CHECK(mock_info.callbacks.memory_find != NULL);
    CHECK(mock_info.callbacks.object_find != NULL);
    CHECK(mock_info.callbacks.shader_get != NULL);
    CHECK(mock_info.callbacks.submission_done != NULL);
    CHECK(mock_info.callbacks.frame_done != NULL);
    CHECK(mock_info.callbacks.effect_point != NULL);
    CHECK(mock_info.callbacks.log != NULL);
    CHECK(mock_info.callbacks.command_buffers_ready != NULL);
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
    mock_info.callbacks.command_buffers_ready(NULL, 1u, NULL, 0u);
    nvn_asagiri_shutdown();
    CHECK(mock_destroy_calls == 1);
    CHECK(mock_destroyed == mock_created);
    CHECK(nvn_asagiri_active() == 0);
    nvn_asagiri_shutdown();
    CHECK(mock_destroy_calls == 1);
}

static void test_create_failure(void) {
    g_nvn_asagiri_native = 1;
    mock_create_calls = 0;
    mock_destroy_calls = 0;
    mock_create_result = ASAGIRI_RESULT_UNSUPPORTED;
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == 1);
    CHECK(nvn_asagiri_active() == 0);
    nvn_asagiri_shutdown();
    CHECK(mock_destroy_calls == 0);
}

int main(void) {
    set_vulkan_handles();
    test_native_off();
    test_create_and_shutdown();
    test_create_failure();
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

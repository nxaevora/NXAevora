/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Asagiri target wrappers, synthetic emitters, and canonical V4 present handoff (gpu/nvn/nvn_asagiri.c)
   with mocks for Asagiri and Vulkan. */
#include "nx/gpu/nvn/nvn_asagiri.h"
#include <stddef.h>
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

/* ------------------------------------------------------------ Asagiri instance mocks */
static int mock_create_calls, mock_submit_calls;
static asagiri_result mock_create_result, mock_submit_result;
static asagiri_create_info mock_info;
static asagiri* mock_created;
static int mock_instance_marker;
static asagiri_submission mock_submission;
#define MOCK_STREAM_MAX 256u
static uint8_t mock_stream0[MOCK_STREAM_MAX];
static uint32_t mock_stream0_length;
static uint8_t mock_stream1[MOCK_STREAM_MAX];
static uint32_t mock_stream1_length;
static int mock_submit_deliver_frame_done;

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
    (void)instance;
    return ASAGIRI_RESULT_OK;
}

asagiri_result asagiri_submission_submit(asagiri* instance, const asagiri_submission* submission,
                                         const char** out_reason) {
    (void)instance;
    mock_submit_calls++;
    if (submission) mock_submission = *submission;
    mock_stream0_length = 0;
    mock_stream1_length = 0;
    if (submission && submission->command_lists && submission->command_list_count > 0) {
        const asagiri_command_list* list0 = &submission->command_lists[0];
        const size_t len0 = list0->length < sizeof mock_stream0 ? (size_t)list0->length : sizeof mock_stream0;
        if (list0->data && len0) memcpy(mock_stream0, list0->data, len0);
        mock_stream0_length = (uint32_t)len0;
        if (submission->command_list_count > 1) {
            const asagiri_command_list* list1 = &submission->command_lists[1];
            const size_t len1 = list1->length < sizeof mock_stream1 ? (size_t)list1->length : sizeof mock_stream1;
            if (list1->data && len1) memcpy(mock_stream1, list1->data, len1);
            mock_stream1_length = (uint32_t)len1;
        }
    }
    if (mock_submit_result == ASAGIRI_RESULT_OK && submission && mock_submit_deliver_frame_done) {
        mock_info.callbacks.submission_done(NULL, submission->sync_token);
        mock_info.callbacks.frame_done(NULL, submission->frame_number);
    }
    if (out_reason && mock_submit_result == ASAGIRI_RESULT_UNSUPPORTED) *out_reason = "unsupported";
    return mock_submit_result;
}

#define ASAGIRI_TARGETS_TEST
#include "nvn_asagiri_test_mocks.h"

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

#include "nx/gpu/nvn/nvn_asagiri.c"

/* The real synthetic-op emitters of nvn_cmdlist.c; the list store stays mocked above. */
#define nvn_asagiri_serialize_list test_cmdlist_serialize_list_unused
#define nvn_asagiri_serialize_list_segs test_cmdlist_serialize_list_segs_unused
#define nvn_asagiri_serialize_list_segs_diag test_cmdlist_serialize_list_segs_diag_unused
#define nvn_asagiri_buffer_free test_cmdlist_buffer_free_unused
#define nvn_list_find test_cmdlist_list_find_unused
#define g_nvn_asagiri_native test_cmdlist_asagiri_native_unused
extern int g_nvn_asagiri_native;
const NvnOpList* nvn_list_find(const NvnListStore* store, uint64_t handle);
int nvn_asagiri_serialize_list(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                               const NvnAsagiriSerializer* ser);
int nvn_asagiri_serialize_list_segs_diag(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                         const NvnAsagiriSerializer* ser, NvnAsagiriSegSink* sink, struct B26Job* b);
int nvn_asagiri_serialize_list_segs(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                    const NvnAsagiriSerializer* ser, NvnAsagiriSegSink* sink);
void nvn_asagiri_buffer_free(NvnAsagiriBuffer* buffer);
#include "nx/gpu/nvn/nvn_side.c"
#include "nx/gpu/nvn/nvn_cmdlist.c"
#undef g_nvn_asagiri_native
#undef nvn_list_find
#undef nvn_asagiri_buffer_free
#undef nvn_asagiri_serialize_list_segs
#undef nvn_asagiri_serialize_list_segs_diag
#undef nvn_asagiri_serialize_list

/* ------------------------------------------------------------ test state and helpers */
static int target_seen_pm_depth[2], target_seen_vk_depth[2];

static void target_lock_hook(int release) {
    target_seen_pm_depth[release] = mock_pm_lock_depth;
    target_seen_vk_depth[release] = mock_vk_lock_depth;
}

static void reset_test_state(void) {
    mock_target_acquire_calls = 0;
    mock_target_release_calls = 0;
    mock_target_acquire_result = ASAGIRI_RESULT_OK;
    mock_target_release_result = ASAGIRI_RESULT_OK;
    memset(&mock_target_acquire_request, 0, sizeof mock_target_acquire_request);
    memset(&mock_target_release_request, 0, sizeof mock_target_release_request);
    mock_target_hook = target_lock_hook;
    target_seen_pm_depth[0] = target_seen_pm_depth[1] = -1;
    target_seen_vk_depth[0] = target_seen_vk_depth[1] = -1;
    mock_pc_init_calls = 0;
    mock_pc_signal_calls = 0;
    mock_pc_broadcast_calls = 0;
    mock_pc_wait_calls = 0;
    mock_pc_last_cond = NULL;
    mock_pc_wait_hook = NULL;
    mock_present_asagiri_calls = 0;
    mock_present_asagiri_async_calls = 0;
    mock_present_asagiri_result = 1;
    mock_present_asagiri_image = VK_NULL_HANDLE;
    mock_present_asagiri_semaphore = VK_NULL_HANDLE;
    mock_present_asagiri_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    mock_present_asagiri_width = mock_present_asagiri_height = 0;
    mock_present_asagiri_guest_w = mock_present_asagiri_guest_h = 0;
    mock_present_asagiri_async_width = mock_present_asagiri_async_height = 0;
    mock_present_asagiri_async_guest_w = mock_present_asagiri_async_guest_h = 0;
    mock_submit_calls = 0;
    mock_submit_result = ASAGIRI_RESULT_OK;
    mock_submit_deliver_frame_done = 1;
    memset(&mock_submission, 0, sizeof mock_submission);
    mock_stream0_length = 0;
    mock_stream1_length = 0;
    memset(mock_stream0, 0, sizeof mock_stream0);
    memset(mock_stream1, 0, sizeof mock_stream1);
    mock_log_calls = 0;
}

static void set_vulkan_handles(void) {
    memset(&g_vk, 0, sizeof g_vk);
    g_vk.dev = (VkDevice)(uintptr_t)0x5a;
    g_vk.gfx = (VkQueue)(uintptr_t)0x6b;
    g_vk.gfx_family = 7u;
}

static void start_asagiri(void) {
    g_nvn_asagiri_native = 1;
    mock_create_calls = 0;
    mock_create_result = ASAGIRI_RESULT_OK;
    mock_created = NULL;
    memset(&mock_info, 0, sizeof mock_info);
    CHECK(nvn_asagiri_start() == 1);
    CHECK(mock_create_calls == 1);
    CHECK(nvn_asagiri_active() == 1);
    CHECK(mock_created != NULL);
    CHECK(mock_info.callbacks.submission_done == asagiri_cb_submission_done);
    CHECK(mock_info.callbacks.frame_done == asagiri_cb_frame_done);
    CHECK(mock_info.callbacks.memory_find_run == asagiri_cb_memory_find_run);
}

#define TEST_PRESENT_TEXTURE 0x1000ull
#define TEST_PRESENT_GENERATION 7u
#define TEST_GUEST_WIDTH 1920u
#define TEST_GUEST_HEIGHT 1080u
#define TEST_SCALED_WIDTH 2560u
#define TEST_SCALED_HEIGHT 1440u

static uint32_t read_le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t read_le64(const uint8_t* p) {
    return (uint64_t)read_le32(p) | ((uint64_t)read_le32(p + 4) << 32);
}

/* ------------------------------------------------------------ tests */
static void test_target_round_trip(void) {
    reset_test_state();
    NvnAsagiriTarget target;
    memset(&target, 0xA5, sizeof target);
    CHECK(nvn_asagiri_target_acquire(NVN_ASAGIRI_PRESENT_TARGET_NAME, &target) == 1);
    CHECK(mock_target_acquire_calls == 1);
    CHECK(mock_target_acquire_request.size == (uint32_t)sizeof(asagiri_target));
    CHECK(mock_target_acquire_request.version == ASAGIRI_INTERFACE_VERSION);
    CHECK(mock_target_acquire_request.name != NULL);
    CHECK(mock_target_acquire_request.name && strcmp(mock_target_acquire_request.name, "present") == 0);
    CHECK(target.name && strcmp(target.name, "present") == 0);
    CHECK(target.image == 0x7101ull);
    CHECK(target.semaphore == 0x7102ull);
    CHECK(target.layout == 7u);
    CHECK(target.width == TEST_SCALED_WIDTH && target.height == TEST_SCALED_HEIGHT);
    CHECK(target_seen_pm_depth[0] == 0 && target_seen_vk_depth[0] == 0);
    CHECK(nvn_asagiri_fallen_back() == 0);

    target.layout = 9u;
    nvn_asagiri_target_release(&target);
    CHECK(mock_target_release_calls == 1);
    CHECK(mock_target_release_request.size == (uint32_t)sizeof(asagiri_target));
    CHECK(mock_target_release_request.version == ASAGIRI_INTERFACE_VERSION);
    CHECK(mock_target_release_request.name && strcmp(mock_target_release_request.name, "present") == 0);
    CHECK(mock_target_release_request.image == 0x7101ull);
    CHECK(mock_target_release_request.semaphore == 0x7102ull);
    CHECK(mock_target_release_request.layout == 9u);
    CHECK(mock_target_release_request.width == TEST_SCALED_WIDTH &&
          mock_target_release_request.height == TEST_SCALED_HEIGHT);
    CHECK(target_seen_pm_depth[1] == 0 && target_seen_vk_depth[1] == 0);
    CHECK(mock_pm_lock_depth == 0 && mock_vk_lock_depth == 0);

    reset_test_state();
    CHECK(nvn_asagiri_target_acquire("present", NULL) == 0);
    CHECK(nvn_asagiri_target_acquire(NULL, &target) == 0);
    CHECK(mock_target_acquire_calls == 0);
}

static void test_emit_effect_point(void) {
    NvnAsagiriBuffer buf = {0};
    CHECK(nvn_asagiri_emit_effect_point(&buf, "post_lit_ao") == 1);
    CHECK(buf.used == 40u && buf.ops == 1u);
    if (buf.data && buf.used == 40u) {
        const uint8_t* p = buf.data;
        CHECK(read_le32(p + 0) == NVN_ASAGIRI_OP_EFFECT_POINT);
        CHECK(read_le32(p + 0) == 0x100u);
        CHECK(read_le32(p + 4) == 24u);
        CHECK(read_le32(p + 8) == 24u);
        CHECK(read_le32(p + 12) == 0u);
        CHECK(read_le32(p + 16) == 11u);
        CHECK(read_le32(p + 20) == 0u);
        CHECK(memcmp(p + 24, "post_lit_ao", 11) == 0);
        const uint8_t pad[5] = {0};
        CHECK(memcmp(p + 35, pad, sizeof pad) == 0);
    }
    NvnAsagiriBuffer empty = buf;
    CHECK(nvn_asagiri_emit_effect_point(NULL, "post_lit_ao") == 0);
    CHECK(nvn_asagiri_emit_effect_point(&empty, NULL) == 0);
    CHECK(nvn_asagiri_emit_effect_point(&empty, "") == 0);
    CHECK(empty.data == buf.data && empty.used == buf.used && empty.ops == buf.ops);
    nvn_asagiri_buffer_free(&buf);
}

static void test_emit_bind_target_name(void) {
    NvnAsagiriBuffer buf = {0};
    const uint64_t texture = 0x1122334455667788ull;
    const uint32_t generation = 0x99aabbccu;
    CHECK(nvn_asagiri_emit_bind_target_name(&buf, texture, generation, "present") == 1);
    CHECK(buf.used == 40u && buf.ops == 1u);
    if (buf.data && buf.used == 40u) {
        const uint8_t* p = buf.data;
        CHECK(read_le32(p + 0) == NVN_ASAGIRI_OP_BIND_TARGET_NAME);
        CHECK(read_le32(p + 0) == 0x101u);
        CHECK(read_le32(p + 4) == 24u);
        CHECK(read_le32(p + 8) == 24u);
        CHECK(read_le32(p + 12) == 0u);
        CHECK(read_le64(p + 16) == texture);
        CHECK(read_le32(p + 24) == generation);
        CHECK(read_le32(p + 28) == 7u);
        CHECK(memcmp(p + 32, "present", 7) == 0);
        CHECK(p[39] == 0u);
    }
    NvnAsagiriBuffer empty = buf;
    CHECK(nvn_asagiri_emit_bind_target_name(NULL, texture, generation, "present") == 0);
    CHECK(nvn_asagiri_emit_bind_target_name(&empty, texture, generation, NULL) == 0);
    CHECK(nvn_asagiri_emit_bind_target_name(&empty, texture, generation, "") == 0);
    CHECK(empty.data == buf.data && empty.used == buf.used && empty.ops == buf.ops);
    nvn_asagiri_buffer_free(&buf);
}

static void test_target_unsupported_fallback(void) {
    reset_test_state();
    mock_target_acquire_result = ASAGIRI_RESULT_UNSUPPORTED;
    NvnAsagiriTarget target;
    memset(&target, 0x5A, sizeof target);
    CHECK(nvn_asagiri_target_acquire(NVN_ASAGIRI_PRESENT_TARGET_NAME, &target) == 0);
    CHECK(mock_target_acquire_calls == 1);
    CHECK(mock_target_release_calls == 0);
    CHECK(nvn_asagiri_fallen_back() == 0);
    CHECK(mock_log_calls == 1);
    CHECK(target.image == 0 && target.semaphore == 0 && target.layout == 0 && target.width == 0 && target.height == 0);

    /* Second UNSUPPORTED is rate-limited (no extra log). */
    CHECK(nvn_asagiri_target_acquire(NVN_ASAGIRI_PRESENT_TARGET_NAME, &target) == 0);
    CHECK(mock_target_acquire_calls == 2);
    CHECK(mock_log_calls == 1);
}

static void test_submit_present_bind_and_handoff(void) {
    reset_test_state();
    const uint64_t handles[1] = {0x1234ull};
    int shown = -1;
    const NvnAsagiriSubmitReq req = {
        .handles = handles,
        .count = 1u,
        .is_frame_last = 1,
        .present_texture = TEST_PRESENT_TEXTURE,
        .present_generation = TEST_PRESENT_GENERATION,
        .present_width = TEST_GUEST_WIDTH,
        .present_height = TEST_GUEST_HEIGHT,
        .presented = &shown,
    };
    CHECK(nvn_asagiri_submit_frame_ex(&req) == 1);
    CHECK(shown == 1);
    CHECK(mock_submit_calls == 1);
    CHECK(mock_submission.is_frame_last == 1u);
    CHECK(mock_submission.targets != NULL && mock_submission.target_count == 1u);
    if (mock_submission.targets) {
        CHECK(mock_submission.targets->size == (uint32_t)sizeof(asagiri_submission_target));
        CHECK(mock_submission.targets->version == ASAGIRI_INTERFACE_VERSION);
        CHECK(mock_submission.targets->name && strcmp(mock_submission.targets->name, "present") == 0);
        CHECK(mock_submission.targets->entry_layout == (uint32_t)VK_IMAGE_LAYOUT_UNDEFINED);
        CHECK(mock_submission.targets->exit_layout == (uint32_t)VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    }
    /* cmd_lists[0] carries the 40-byte stack BIND_TARGET_NAME("present"); cmd_lists[1] carries the guest list. */
    CHECK(mock_submission.command_list_count == 2u);
    CHECK(mock_stream0_length == 40u);
    if (mock_stream0_length == 40u) {
        const uint8_t* p = mock_stream0;
        CHECK(read_le32(p + 0) == NVN_ASAGIRI_OP_BIND_TARGET_NAME);
        CHECK(read_le32(p + 4) == 24u);
        CHECK(read_le32(p + 8) == 24u);
        CHECK(read_le32(p + 12) == 0u);
        CHECK(read_le64(p + 16) == TEST_PRESENT_TEXTURE);
        CHECK(read_le32(p + 24) == TEST_PRESENT_GENERATION);
        CHECK(read_le32(p + 28) == 7u);
        CHECK(memcmp(p + 32, "present", 7) == 0);
        CHECK(p[39] == 0u);
    }
    CHECK(mock_stream1_length == 8u);
    for (uint32_t i = 0; i < mock_stream1_length; i++) CHECK(mock_stream1[i] == 0x5au);
    CHECK(mock_target_acquire_calls == 1);
    CHECK(mock_target_acquire_request.name && strcmp(mock_target_acquire_request.name, "present") == 0);
    CHECK(mock_present_asagiri_calls == 1);
    CHECK(mock_present_asagiri_image == (VkImage)(uintptr_t)0x7101ull);
    CHECK(mock_present_asagiri_width == TEST_SCALED_WIDTH && mock_present_asagiri_height == TEST_SCALED_HEIGHT);
    CHECK(mock_present_asagiri_guest_w == TEST_GUEST_WIDTH && mock_present_asagiri_guest_h == TEST_GUEST_HEIGHT);
    CHECK(mock_target_release_calls == 1);
    CHECK(mock_target_release_request.layout == (uint32_t)VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    CHECK(mock_pm_lock_depth == 0 && mock_vk_lock_depth == 0);
    CHECK(nvn_asagiri_fallen_back() == 0);

    /* Present-only submission (count == 0) still sends command_list_count == 1 with BIND_TARGET_NAME("present"). */
    reset_test_state();
    shown = -1;
    const NvnAsagiriSubmitReq empty_req = {
        .handles = NULL,
        .count = 0u,
        .is_frame_last = 1,
        .present_texture = TEST_PRESENT_TEXTURE,
        .present_generation = TEST_PRESENT_GENERATION,
        .present_width = TEST_GUEST_WIDTH,
        .present_height = TEST_GUEST_HEIGHT,
        .presented = &shown,
    };
    CHECK(nvn_asagiri_submit_frame_ex(&empty_req) == 1);
    CHECK(shown == 1);
    CHECK(mock_submission.command_list_count == 1u);
    CHECK(mock_stream0_length == 40u);
    CHECK(read_le32(mock_stream0 + 0) == NVN_ASAGIRI_OP_BIND_TARGET_NAME);
    CHECK(mock_target_acquire_calls == 1 && mock_target_release_calls == 1);

    /* Direct async present passes the same guest and scaled dimensions. */
    reset_test_state();
    g_nvn_asagiri_async_present = 1;
    shown = -1;
    CHECK(nvn_asagiri_submit_frame_ex(&empty_req) == 1);
    CHECK(shown == 1);
    CHECK(mock_present_asagiri_async_calls == 1);
    CHECK(mock_present_asagiri_async_width == TEST_SCALED_WIDTH &&
          mock_present_asagiri_async_height == TEST_SCALED_HEIGHT);
    CHECK(mock_present_asagiri_async_guest_w == TEST_GUEST_WIDTH &&
          mock_present_asagiri_async_guest_h == TEST_GUEST_HEIGHT);
    nvn_asagiri_drain_async_present();
    CHECK(mock_target_release_calls == 1);
    g_nvn_asagiri_async_present = 0;
}

int main(void) {
    set_vulkan_handles();
    start_asagiri();
    test_target_round_trip();
    test_emit_effect_point();
    test_emit_bind_target_name();
    test_target_unsupported_fallback();
    test_submit_present_bind_and_handoff();
    nvn_asagiri_shutdown();
    CHECK(nvn_asagiri_active() == 0);
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("nvn_asagiri_targets: ok\n");
    return 0;
}
#else
int main(void) {
    printf("nvn_asagiri_targets: SNX_HAVE_ASAGIRI is not set\n");
    return 0;
}
#endif

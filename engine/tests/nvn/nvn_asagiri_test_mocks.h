/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* Shared infrastructure mocks for the Asagiri host tests that include nvn_asagiri.c directly. Include this header
   before #include "nx/gpu/nvn/nvn_asagiri.c". Each test defines its own asagiri_create/asagiri_destroy/
   asagiri_submission_submit mocks above this include. Each test executable gets its own copy of the static state. */
#ifndef SNX_NVN_ASAGIRI_TEST_MOCKS_H
#define SNX_NVN_ASAGIRI_TEST_MOCKS_H

#include "nx/gpu/nvn/nvn_asagiri.h"
#include <asagiri/asagiri.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ Asagiri event mocks (called from nvn_asagiri.c) */
asagiri_result asagiri_object_changed(asagiri* instance, const asagiri_object_event* object) {
    (void)instance;
    (void)object;
    return ASAGIRI_RESULT_OK;
}

asagiri_result asagiri_object_removed(asagiri* instance, const asagiri_object_event* object) {
    (void)instance;
    (void)object;
    return ASAGIRI_RESULT_OK;
}

/* ------------------------------------------------------------ Object table mocks */
static NvnObjTab g_objtab;
static PMutex g_objs_lock = PMUTEX_INIT;
static PMutex mock_lists_lock = PMUTEX_INIT;

NvnObjTab* nvn_asagiri_objtab(void) { return &g_objtab; }
PMutex* nvn_asagiri_objs_lock(void) { return &g_objs_lock; }

void pm_lock(PMutex* m) { (void)m; }
void pm_unlock(PMutex* m) { (void)m; }

/* ------------------------------------------------------------ List store mocks */
static NvnListStore mock_store;
static NvnOpList mock_oplist;

NvnListStore* nvn_asagiri_lists_store(void) { return &mock_store; }
PMutex* nvn_asagiri_lists_lock(void) { return &mock_lists_lock; }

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
    if (!out) return 0;
    out->data = malloc(8);
    if (!out->data) return 0;
    memset(out->data, 0x5a, 8);
    out->used = 8;
    out->cap = 8;
    out->ops = 1;
    return 1;
}

void nvn_asagiri_buffer_free(NvnAsagiriBuffer* buffer) {
    if (!buffer) return;
    free(buffer->data);
    *buffer = (NvnAsagiriBuffer){0};
}

/* ------------------------------------------------------------ Global state */
VkState g_vk;
int g_nvn_asagiri_native;
int g_perf_dyn_ubo;
int g_perf_own_arena;

/* ------------------------------------------------------------ Memory and shader mocks */
void gmem_read_code(u64 gva, void* dst, u64 size) {
    (void)gva;
    if (dst && size) memset(dst, 0, (size_t)size);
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

u32* vk_translate_spirv(const u8* code, u32 max_bytes, int stage, ShaderInfo* si, size_t* words, VkCbReader read,
                        VkCbReads* reads) {
    (void)code;
    (void)max_bytes;
    (void)stage;
    (void)read;
    (void)reads;
    memset(si, 0, sizeof *si);
    *words = 0;
    return NULL;
}

int vk_dyn_ubo_index_stage(int perf, int set_index, int own_arena, u32 index) {
    (void)perf;
    (void)set_index;
    (void)own_arena;
    (void)index;
    return -1;
}

/* ------------------------------------------------------------ Logging */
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

/* ------------------------------------------------------------ Vulkan mocks */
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
PFN_vkDestroyFence vkDestroyFence = mock_vkDestroyFence;

VkResult vk_submit_external_cbs(const VkCommandBuffer* cbs, u32 count, VkFence fence) {
    (void)cbs;
    (void)count;
    (void)fence;
    return VK_SUCCESS;
}

#endif /* SNX_NVN_ASAGIRI_TEST_MOCKS_H */

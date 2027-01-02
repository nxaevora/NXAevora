/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* Shared infrastructure mocks for the Asagiri host tests that include nvn_asagiri.c directly.
   All four tests share the fence mocks. The object test provides the rest itself. */
#ifndef SNX_NVN_ASAGIRI_TEST_MOCKS_H
#define SNX_NVN_ASAGIRI_TEST_MOCKS_H

#include "nx/gpu/nvn/nvn_asagiri.h"
#include "nx/gpu/vk/vk.h"
#include "nx/gpu/shader/shader.h"
#include "nx/hle/services/nvdrv.h"
#include "nx/runtime/platform/log.h"
#include <asagiri/asagiri.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "nx/runtime/platform/plat.h"
#include "nx/memory/own.h"

static int mock_written, mock_written_all;
static u64 mock_written_cpu, mock_written_size;
void gpu_mem_written_cpu(u64 cpu, u64 size) {
    mock_written++;
    mock_written_cpu = cpu;
    mock_written_size = size;
}
void gpu_mem_written_all(void) { mock_written_all++; }
void pm_wait_note(const void* m, const void* at, int cond) {
    (void)m;
    (void)at;
    (void)cond;
}
static int mock_pc_init_calls, mock_pc_signal_calls, mock_pc_broadcast_calls, mock_pc_wait_calls;
static const PCond* mock_pc_last_cond;
static void (*mock_pc_wait_hook)(void);
void pc_init(PCond* c) {
    (void)c;
    mock_pc_init_calls++;
}
#ifndef ASAGIRI_SUBMIT_TEST
void pc_signal(PCond* c) {
    mock_pc_signal_calls++;
    mock_pc_last_cond = c;
}
void pc_broadcast(PCond* c) {
    mock_pc_broadcast_calls++;
    mock_pc_last_cond = c;
}
int pc_wait(PCond* c, PMutex* m, i64 timeout_ns) {
    (void)c;
    (void)m;
    (void)timeout_ns;
    mock_pc_wait_calls++;
    if (mock_pc_wait_hook) mock_pc_wait_hook();
    return 0;
}
static VkResult mock_vkCreateSemaphore(VkDevice dev, const VkSemaphoreCreateInfo* info,
                                       const VkAllocationCallbacks* alloc, VkSemaphore* out) {
    (void)dev;
    (void)info;
    (void)alloc;
    if (out) *out = (VkSemaphore)(uintptr_t)0x7102ull;
    return VK_SUCCESS;
}
static void mock_vkDestroySemaphore(VkDevice dev, VkSemaphore sem, const VkAllocationCallbacks* alloc) {
    (void)dev;
    (void)sem;
    (void)alloc;
}
PFN_vkCreateSemaphore vkCreateSemaphore = mock_vkCreateSemaphore;
PFN_vkDestroySemaphore vkDestroySemaphore = mock_vkDestroySemaphore;
static int mock_target_acquire_calls, mock_target_release_calls;
static asagiri_result mock_target_acquire_result = ASAGIRI_RESULT_OK;
static asagiri_result mock_target_release_result = ASAGIRI_RESULT_OK;
static asagiri_target mock_target_acquire_request;
static asagiri_target mock_target_release_request;
static void (*mock_target_hook)(int release);
asagiri_result asagiri_target_acquire(asagiri* instance, asagiri_target* target) {
    (void)instance;
    mock_target_acquire_calls++;
    if (target) mock_target_acquire_request = *target;
    if (mock_target_hook) mock_target_hook(0);
    if (mock_target_acquire_result != ASAGIRI_RESULT_OK) return mock_target_acquire_result;
    if (!target) return ASAGIRI_RESULT_INVALID_ARGUMENT;
    target->image = 0x7101ull;
    target->semaphore = 0x7102ull;
    target->layout = 7u;
    target->width = 2560u;
    target->height = 1440u;
    return ASAGIRI_RESULT_OK;
}
asagiri_result asagiri_target_release(asagiri* instance, const asagiri_target* target) {
    (void)instance;
    mock_target_release_calls++;
    if (target) mock_target_release_request = *target;
    if (mock_target_hook) mock_target_hook(1);
    return mock_target_release_result;
}
static int mock_present_asagiri_calls, mock_present_asagiri_async_calls, mock_present_asagiri_result = 1;
static VkImage mock_present_asagiri_image;
static VkSemaphore mock_present_asagiri_semaphore;
static VkImageLayout mock_present_asagiri_layout;
static u32 mock_present_asagiri_width, mock_present_asagiri_height;
static u32 mock_present_asagiri_guest_w, mock_present_asagiri_guest_h;
static u32 mock_present_asagiri_async_width, mock_present_asagiri_async_height;
static u32 mock_present_asagiri_async_guest_w, mock_present_asagiri_async_guest_h;
int vk_present_asagiri(VkImage image, VkSemaphore ready, u32 width, u32 height, u32 guest_w, u32 guest_h,
                       VkImageLayout* layout, const i32 crop[4]) {
    (void)crop;
    mock_present_asagiri_calls++;
    mock_present_asagiri_image = image;
    mock_present_asagiri_semaphore = ready;
    mock_present_asagiri_layout = layout ? *layout : VK_IMAGE_LAYOUT_UNDEFINED;
    mock_present_asagiri_width = width;
    mock_present_asagiri_height = height;
    mock_present_asagiri_guest_w = guest_w;
    mock_present_asagiri_guest_h = guest_h;
    if (layout) *layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    return mock_present_asagiri_result;
}
void vk_present_asagiri_wait_slot(u32 slot_idx) { (void)slot_idx; }
int vk_present_asagiri_async(u32 slot_idx, VkImage image, VkSemaphore ready, u32 width, u32 height, u32 guest_w,
                             u32 guest_h, VkImageLayout* layout, const i32 crop[4]) {
    (void)slot_idx;
    mock_present_asagiri_async_calls++;
    mock_present_asagiri_async_width = width;
    mock_present_asagiri_async_height = height;
    mock_present_asagiri_async_guest_w = guest_w;
    mock_present_asagiri_async_guest_h = guest_h;
    return vk_present_asagiri(image, ready, width, height, guest_w, guest_h, layout, crop);
}
static int mock_vk_lock_depth, mock_vk_lock_calls, mock_vk_unlock_calls;
void vk_lock(void) {
    mock_vk_lock_calls++;
    mock_vk_lock_depth++;
}
void vk_unlock(void) {
    mock_vk_unlock_calls++;
    if (mock_vk_lock_depth > 0) mock_vk_lock_depth--;
}
int vk_ww_ensure_active(void) { return 0; }
int vk_ww_sweep_hosts(const u8* const* hosts, const u64* lens, size_t count, int bump_epoch) {
    (void)hosts;
    (void)lens;
    (void)count;
    (void)bump_epoch;
    return 0;
}
int vk_ww_sweep_hosts_sub(const u8* const* hosts, const u64* lens, size_t count) {
    (void)hosts;
    (void)lens;
    (void)count;
    return 0;
}
int vk_ww_sweep_hosts_pages(const u8* const* hosts, const u64* lens, size_t count) {
    (void)hosts;
    (void)lens;
    (void)count;
    return 0;
}
int vk_ww_page_written_since(const u8* host, u64 len, u32 since) {
    (void)host;
    (void)len;
    (void)since;
    return -1;
}
void vk_ww_track_host(const u8* host, u64 len) {
    (void)host;
    (void)len;
}
void vk_ww_track_reset(void) {}
int vk_ww_sweep_tracked(u32 since, int emit_runs, int bump_epoch, const u8* const* extra_hosts, const u64* extra_lens,
                        size_t extra_count, void (*fn)(void*, u64, u64), void* user) {
    (void)since;
    (void)emit_runs;
    (void)bump_epoch;
    (void)extra_hosts;
    (void)extra_lens;
    (void)extra_count;
    (void)fn;
    (void)user;
    return 0;
}
void vk_ww_new_epoch(void) {}
u32 vk_ww_now(void) { return 0; }
int vk_written_since(const u8* host, u64 len, u32 since) {
    (void)host;
    (void)len;
    (void)since;
    return -1;
}
void vk_ww_written_runs(const u8* host, u64 len, u32 since, void (*fn)(void*, u64, u64), void* user) {
    (void)host;
    (void)len;
    (void)since;
    (void)fn;
    (void)user;
}
size_t gmmu_snapshot_runs(GmmuRunSpan* out, size_t cap) {
    (void)out;
    (void)cap;
    return 0;
}
#endif

/* ------------------------------------------------------------ Fence mocks */
static int mock_fences_reset, mock_fences_waited;
static VkResult mock_reset_result;
static VkResult mock_vkResetFences(VkDevice dev, uint32_t count, const VkFence* fences) {
    if (!dev || count != 1 || !fences || !*fences) return VK_ERROR_UNKNOWN;
    mock_fences_reset++;
    return mock_reset_result;
}

static void (*mock_wait_hook)(uint32_t count, const VkFence* fences);
static VkResult mock_vkWaitForFences(VkDevice dev, uint32_t count, const VkFence* fences, VkBool32 all,
                                     uint64_t timeout) {
    if (!dev || !count || !fences || !*fences || !all || timeout != UINT64_MAX) return VK_ERROR_UNKNOWN;
    if (mock_wait_hook) mock_wait_hook(count, fences);
    mock_fences_waited++;
    return VK_SUCCESS;
}

PFN_vkResetFences vkResetFences = mock_vkResetFences;
PFN_vkWaitForFences vkWaitForFences = mock_vkWaitForFences;

#ifndef ASAGIRI_TARGETS_TEST
void nvn_list_unref_batch(NvnListStore* store, uint64_t handle, NvnFreeBatch* batch) {
    (void)batch;
    nvn_list_unref(store, handle);
}
void nvn_free_drain(NvnFreeBatch* batch) { (void)batch; }
#endif

/* nvn_asagiri.c references g_vk_anisotropy and g_vk_scale under interface >= 6u.
   Every asagiri test binary mocks them here. */
int g_vk_anisotropy;
float g_vk_scale = 1.0f;

#ifndef ASAGIRI_OBJECTS_TEST

/* ------------------------------------------------------------ Asagiri event mocks (called from nvn_asagiri.c) */
/* The memory tests use the original name for the shared shutdown counter. */
#define g_asagiri_active_submissions g_asagiri_active_calls
static int mock_object_changed_calls, mock_object_removed_calls;
static void (*mock_object_event_hook)(void);

asagiri_result asagiri_object_changed(asagiri* instance, const asagiri_object_event* object) {
    (void)instance;
    (void)object;
    mock_object_changed_calls++;
    if (mock_object_event_hook) mock_object_event_hook();
    return ASAGIRI_RESULT_OK;
}

asagiri_result asagiri_object_removed(asagiri* instance, const asagiri_object_event* object) {
    (void)instance;
    (void)object;
    mock_object_removed_calls++;
    if (mock_object_event_hook) mock_object_event_hook();
    return ASAGIRI_RESULT_OK;
}

/* ------------------------------------------------------------ Object table mocks */
static NvnObjTab g_objtab;
static PMutex g_objs_lock = PMUTEX_INIT;

NvnObjTab* nvn_asagiri_objtab(void) { return &g_objtab; }
PMutex* nvn_asagiri_objs_lock(void) { return &g_objs_lock; }

#ifndef ASAGIRI_SUBMIT_TEST
static PMutex mock_lists_lock = PMUTEX_INIT;
static int mock_pm_lock_depth, mock_pm_shared_depth;
#ifdef ASAGIRI_EFFECTS_TEST
#define MOCK_PM_LOCK_POINTERS_MAX 64
static PMutex* mock_pm_lock_pointers[MOCK_PM_LOCK_POINTERS_MAX];
static int mock_pm_lock_pointer_count, mock_pm_shared_calls, mock_pm_exclusive_calls;
#endif
int pm_trylock_shared(PMutex* m) { (void)m; return 0; }
void pm_lock_shared(PMutex* m) {
    (void)m;
#ifdef ASAGIRI_EFFECTS_TEST
    mock_pm_shared_calls++;
#endif
    mock_pm_shared_depth++;
}
void pm_unlock_shared(PMutex* m) {
    (void)m;
    if (mock_pm_shared_depth > 0) mock_pm_shared_depth--;
}
void pm_lock(PMutex* m) {
#ifdef ASAGIRI_EFFECTS_TEST
    mock_pm_exclusive_calls++;
    if (mock_pm_lock_pointer_count < MOCK_PM_LOCK_POINTERS_MAX)
        mock_pm_lock_pointers[mock_pm_lock_pointer_count++] = m;
#endif
    (void)m;
    mock_pm_lock_depth++;
}
void pm_unlock(PMutex* m) {
    (void)m;
    if (mock_pm_lock_depth > 0) mock_pm_lock_depth--;
}

/* ------------------------------------------------------------ List store mocks */
static NvnListStore mock_store;
static NvnOpList mock_oplist;

NvnListStore* nvn_asagiri_lists_store(void) { return &mock_store; }
PMutex* nvn_asagiri_lists_lock(void) { return &mock_lists_lock; }

#ifndef ASAGIRI_TARGETS_TEST
int nvn_list_ref(NvnListStore* store, uint64_t handle) {
    (void)store;
    (void)handle;
    return 0;
}
void nvn_list_unref(NvnListStore* store, uint64_t handle) {
    (void)store;
    (void)handle;
}
#endif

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
    free(out->data);
    out->data = malloc(8);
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
    free(buffer->data);
    *buffer = (NvnAsagiriBuffer){0};
}

/* ------------------------------------------------------------ Global state */
VkState g_vk;
int g_nvn_asagiri_native;
#endif
int g_perf_dyn_ubo;
int g_perf_own_arena;

/* ------------------------------------------------------------ Memory and shader mocks */
#ifndef ASAGIRI_MEMORY_TEST
/* The two mapped ranges of the memory tests: [0x100000, 0x102000) and [0x104000, 0x105000). */
static u8 mock_gmem_ptr_buffer[0x3000];
#ifdef ASAGIRI_SUBMIT_TEST
static u8 mock_gmem_wide_buf[0x24000];
#endif

u8* gmem_host(u64 gva, u64 size) {
    if (gva >= 0x100000ull && gva - 0x100000ull < 0x2000ull && size <= 0x2000ull - (gva - 0x100000ull))
        return mock_gmem_ptr_buffer + (gva - 0x100000ull);
    if (gva >= 0x104000ull && gva - 0x104000ull < 0x1000ull && size <= 0x1000ull - (gva - 0x104000ull))
        return mock_gmem_ptr_buffer + 0x2000ull + (gva - 0x104000ull);
#ifdef ASAGIRI_SUBMIT_TEST
    if (gva >= 0x200000ull && gva - 0x200000ull < sizeof mock_gmem_wide_buf &&
        size <= sizeof mock_gmem_wide_buf - (gva - 0x200000ull))
        return mock_gmem_wide_buf + (gva - 0x200000ull);
#endif
    return NULL;
}
#endif

#ifndef ASAGIRI_SUBMIT_TEST
#ifdef ASAGIRI_EFFECTS_TEST
/* The effect scanner reads a program's code window and hashes it; the test hook fills the words of a known program. */
static void (*mock_effect_code_hook)(u64 gva, void* dst, u64 size);
#endif
void gmem_read_code_raw(u64 gva, void* dst, u64 size) {
    (void)gva;
    if (dst && size) memset(dst, 0, (size_t)size);
#ifdef ASAGIRI_EFFECTS_TEST
    if (mock_effect_code_hook) mock_effect_code_hook(gva, dst, size);
#endif
}

#ifndef ASAGIRI_EFFECTS_TEST
int nvn_pool_range_fits(u64 pool_size, u64 offset, u64 size) {
    return offset <= pool_size && size <= pool_size - offset;
}

u64 nvn_memory_pool_map(u32 flags, u64 cpu_va) {
    (void)flags;
    return cpu_va;
}
#endif
#endif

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

/* vk_dyn_ubo_index_stage is a static inline in dyn_ubo.h (via vk.h); no mock needed. */

#ifndef ASAGIRI_SUBMIT_TEST
/* ------------------------------------------------------------ Logging */
static int mock_log_calls;
#ifdef ASAGIRI_EFFECTS_TEST
static int mock_effect_log_calls, mock_effect_warn_calls;
static char mock_effect_last_log[512];
#endif

void logf_(int lvl, const char* fmt, ...) {
#ifdef ASAGIRI_EFFECTS_TEST
    mock_effect_log_calls++;
    if (lvl == 0) mock_effect_warn_calls++;
    va_list ap;
    va_start(ap, fmt);
    if (fmt) vsnprintf(mock_effect_last_log, sizeof mock_effect_last_log, fmt, ap);
    va_end(ap);
#else
    (void)lvl;
    (void)fmt;
#endif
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

static int mock_fences_destroyed;
static void mock_vkDestroyFence(VkDevice device, VkFence fence, const VkAllocationCallbacks* alloc) {
    (void)device;
    (void)fence;
    mock_fences_destroyed++;
    (void)alloc;
}

PFN_vkCreateFence vkCreateFence = mock_vkCreateFence;
PFN_vkDestroyFence vkDestroyFence = mock_vkDestroyFence;

void syncpt_incr(u32 id) { (void)id; }
VkResult vk_submit_external_cbs_ex(const VkCommandBuffer* cbs, u32 count,
                                   const VkSemaphoreSubmitInfo* waits, u32 wait_count,
                                   const VkSemaphoreSubmitInfo* signals, u32 signal_count,
                                   VkFence fence) {
    (void)waits;
    (void)wait_count;
    (void)signals;
    (void)signal_count;
    return vk_submit_external_cbs(cbs, count, fence);
}
#ifndef ASAGIRI_LIFECYCLE_TEST
VkResult vk_submit_external_cbs(const VkCommandBuffer* cbs, u32 count, VkFence fence) {
    (void)cbs;
    (void)count;
    (void)fence;
    return VK_SUCCESS;
}
#endif

/* ------------------------------------------------------------ Range and alias mocks
   Tests that supply their own mocks for these symbols define ASAGIRI_MEMORY_TEST
   before this header. */
static int mock_vk_rec_sync_calls;
void vk_rec_sync(void) { mock_vk_rec_sync_calls++; }

#ifndef ASAGIRI_MEMORY_TEST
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
#endif /* ASAGIRI_MEMORY_TEST */

#ifdef ASAGIRI_EFFECTS_TEST
/* ------------------------------------------------------------ Effect-point and direct AO mocks */
Settings g_settings;
static int mock_effect_instance_marker;
static int mock_effect_create_calls;
static asagiri* mock_effect_created;
static asagiri_create_info mock_effect_info;

asagiri_result asagiri_create(const asagiri_create_info* info, asagiri** out_instance) {
    mock_effect_create_calls++;
    if (info) mock_effect_info = *info;
    if (!out_instance) return ASAGIRI_RESULT_INVALID_ARGUMENT;
    mock_effect_created = (asagiri*)&mock_effect_instance_marker;
    *out_instance = mock_effect_created;
    return ASAGIRI_RESULT_OK;
}

asagiri_result asagiri_destroy(asagiri* instance) {
    (void)instance;
    return ASAGIRI_RESULT_OK;
}

static asagiri_result mock_effect_submit_result = ASAGIRI_RESULT_OK;
static void (*mock_effect_submit_hook)(const asagiri_submission* submission);

asagiri_result asagiri_submission_submit(asagiri* instance, const asagiri_submission* submission,
                                         const char** out_reason) {
    (void)instance;
    if (out_reason) *out_reason = "mock";
    if (mock_effect_submit_hook) mock_effect_submit_hook(submission);
    return mock_effect_submit_result;
}

static VkPhysicalDeviceMemoryProperties mock_effect_memory_properties;

void vmaGetMemoryProperties(VmaAllocator allocator, const VkPhysicalDeviceMemoryProperties** out_properties) {
    (void)allocator;
    if (!out_properties) return;
    memset(&mock_effect_memory_properties, 0, sizeof mock_effect_memory_properties);
    mock_effect_memory_properties.memoryTypeCount = 1u;
    mock_effect_memory_properties.memoryTypes[0].propertyFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    *out_properties = &mock_effect_memory_properties;
}

void vk_finish(void) {}

/* Guest memory mapped at [0x400000, 0x401000) for the scanner's bank reads. */
#define MOCK_EFFECT_GUEST_BASE 0x400000ull
#define MOCK_EFFECT_GUEST_WORDS 1024u
/* NVN_SHADER_REGION_BASE of nvn_native.h: the shader pool and the program constant buffers live here. */
#define MOCK_EFFECT_SHADER_BASE 0x400000000ull
static u32 mock_effect_guest[MOCK_EFFECT_GUEST_WORDS];

u32 gmem_r32(u64 gva) {
    if (gva >= MOCK_EFFECT_SHADER_BASE) {
        const u64 off = gva - MOCK_EFFECT_SHADER_BASE;
        if (off + 4u > (u64)MOCK_EFFECT_GUEST_WORDS * 4u || (off & 3u)) return 0;
        return mock_effect_guest[off / 4u];
    }
    if (gva < MOCK_EFFECT_GUEST_BASE) return 0;
    const u64 off = gva - MOCK_EFFECT_GUEST_BASE;
    if (off + 4u > (u64)MOCK_EFFECT_GUEST_WORDS * 4u || (off & 3u)) return 0;
    return mock_effect_guest[off / 4u];
}

int gmem_read(u64 gva, void* dst, u64 size) {
    if (!dst) return 0;
    memset(dst, 0, (size_t)size);
    for (u64 i = 0; i + 4u <= size; i += 4u) {
        const u32 word = gmem_r32(gva + i);
        memcpy((u8*)dst + i, &word, 4);
    }
    return 1;
}

/* Format queries used by format.c and ao.c. */
static void mock_effect_format_properties2(VkPhysicalDevice dev, VkFormat format, VkFormatProperties2* props) {
    (void)dev;
    (void)format;
    if (!props) return;
    props->formatProperties.optimalTilingFeatures = ~0u;
    if (props->pNext && ((const VkBaseInStructure*)props->pNext)->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) {
        VkFormatProperties3* p3 = (VkFormatProperties3*)props->pNext;
        p3->optimalTilingFeatures = ~0ull;
        p3->linearTilingFeatures = ~0ull;
        p3->bufferFeatures = ~0ull;
    }
}
PFN_vkGetPhysicalDeviceFormatProperties2 vkGetPhysicalDeviceFormatProperties2 = mock_effect_format_properties2;

static VkResult mock_effect_image_format_properties(VkPhysicalDevice dev, VkFormat format, VkImageType type,
                                                    VkImageTiling tiling, VkImageUsageFlags usage,
                                                    VkImageCreateFlags flags, VkImageFormatProperties* out) {
    (void)dev;
    (void)format;
    (void)type;
    (void)tiling;
    (void)usage;
    (void)flags;
    if (out) memset(out, 0, sizeof *out);
    return VK_SUCCESS;
}
PFN_vkGetPhysicalDeviceImageFormatProperties vkGetPhysicalDeviceImageFormatProperties =
    mock_effect_image_format_properties;

static void mock_effect_format_properties(VkPhysicalDevice dev, VkFormat format, VkFormatProperties* props) {
    (void)dev;
    (void)format;
    if (props) {
        props->optimalTilingFeatures = ~0u;
        props->linearTilingFeatures = ~0u;
        props->bufferFeatures = ~0u;
    }
}
PFN_vkGetPhysicalDeviceFormatProperties vkGetPhysicalDeviceFormatProperties = mock_effect_format_properties;

/* Effect image-view, descriptor and uniform-ring mocks. */
#define MOCK_EFFECT_VIEW_HISTORY_MAX 128u
static VkImage mock_effect_view_images[MOCK_EFFECT_VIEW_HISTORY_MAX];
static VkImageAspectFlags mock_effect_view_aspects[MOCK_EFFECT_VIEW_HISTORY_MAX];
static int mock_effect_view_create_calls, mock_effect_view_destroy_calls, mock_effect_fail_view;
static VkFormat mock_effect_last_view_format;
static VkImageAspectFlags mock_effect_last_view_aspect;
static int mock_effect_pool_create_calls, mock_effect_pool_destroy_calls, mock_effect_pool_reset_calls;
static int mock_effect_alloc_set_calls, mock_effect_fail_set;
static int mock_effect_update_set_calls;
static VkDescriptorPool mock_effect_last_alloc_pool;
static int mock_effect_image_create_calls, mock_effect_image_destroy_calls;
static int mock_effect_pipeline_destroy_calls, mock_effect_pipeline_layout_destroy_calls;
static int mock_effect_dsl_destroy_calls, mock_effect_sampler_destroy_calls;
static int mock_effect_defer_image_calls, mock_effect_defer_call_calls, mock_effect_vk_cmd_calls;

static VkResult mock_effect_create_image_view(VkDevice dev, const VkImageViewCreateInfo* info,
                                              const VkAllocationCallbacks* alloc, VkImageView* out) {
    (void)dev;
    (void)alloc;
    mock_effect_view_create_calls++;
    if (mock_effect_fail_view || !info || !out) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    mock_effect_last_view_format = info->format;
    mock_effect_last_view_aspect = info->subresourceRange.aspectMask;
    const uint32_t view_index = (uint32_t)mock_effect_view_create_calls - 1u;
    if (view_index < MOCK_EFFECT_VIEW_HISTORY_MAX) {
        mock_effect_view_images[view_index] = info->image;
        mock_effect_view_aspects[view_index] = info->subresourceRange.aspectMask;
    }
    *out = (VkImageView)(uintptr_t)(0x9100u + (uint32_t)mock_effect_view_create_calls);
    return VK_SUCCESS;
}
PFN_vkCreateImageView vkCreateImageView = mock_effect_create_image_view;

static void mock_effect_destroy_image_view(VkDevice dev, VkImageView view, const VkAllocationCallbacks* alloc) {
    (void)dev;
    (void)view;
    (void)alloc;
    mock_effect_view_destroy_calls++;
}
PFN_vkDestroyImageView vkDestroyImageView = mock_effect_destroy_image_view;

static VkResult mock_effect_create_descriptor_pool(VkDevice dev, const VkDescriptorPoolCreateInfo* info,
                                                   const VkAllocationCallbacks* alloc, VkDescriptorPool* out) {
    (void)dev;
    (void)info;
    (void)alloc;
    mock_effect_pool_create_calls++;
    if (!out) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *out = (VkDescriptorPool)(uintptr_t)(0x7100u + (uint32_t)mock_effect_pool_create_calls);
    return VK_SUCCESS;
}
PFN_vkCreateDescriptorPool vkCreateDescriptorPool = mock_effect_create_descriptor_pool;

static void mock_effect_destroy_descriptor_pool(VkDevice dev, VkDescriptorPool pool, const VkAllocationCallbacks* alloc) {
    (void)dev;
    (void)pool;
    (void)alloc;
    mock_effect_pool_destroy_calls++;
}
PFN_vkDestroyDescriptorPool vkDestroyDescriptorPool = mock_effect_destroy_descriptor_pool;

static VkResult mock_effect_reset_descriptor_pool(VkDevice dev, VkDescriptorPool pool,
                                                  VkDescriptorPoolResetFlags flags) {
    (void)dev;
    (void)pool;
    (void)flags;
    mock_effect_pool_reset_calls++;
    return VK_SUCCESS;
}
PFN_vkResetDescriptorPool vkResetDescriptorPool = mock_effect_reset_descriptor_pool;

static VkResult mock_effect_allocate_descriptor_sets(VkDevice dev, const VkDescriptorSetAllocateInfo* info,
                                                     VkDescriptorSet* out) {
    (void)dev;
    mock_effect_alloc_set_calls++;
    mock_effect_last_alloc_pool = info ? info->descriptorPool : VK_NULL_HANDLE;
    if (mock_effect_fail_set || !info || !info->descriptorSetCount || !info->pSetLayouts || !out)
        return VK_ERROR_OUT_OF_POOL_MEMORY;
    for (uint32_t i = 0; i < info->descriptorSetCount; i++)
        out[i] = (VkDescriptorSet)(uintptr_t)(0x8100u + (uint32_t)mock_effect_alloc_set_calls * 4u + i);
    return VK_SUCCESS;
}
PFN_vkAllocateDescriptorSets vkAllocateDescriptorSets = mock_effect_allocate_descriptor_sets;

static void mock_effect_update_descriptor_sets(VkDevice dev, uint32_t writes, const VkWriteDescriptorSet* w,
                                               uint32_t copies, const VkCopyDescriptorSet* c) {
    (void)dev;
    (void)writes;
    (void)w;
    (void)copies;
    (void)c;
    mock_effect_update_set_calls++;
}
PFN_vkUpdateDescriptorSets vkUpdateDescriptorSets = mock_effect_update_descriptor_sets;

#define MOCK_EFFECT_UBO_SLOTS 8u
#define MOCK_EFFECT_UBO_CAPACITY 65536u
static u8 mock_effect_ubo_storage[MOCK_EFFECT_UBO_SLOTS][MOCK_EFFECT_UBO_CAPACITY];
static int mock_effect_ubo_create_calls, mock_effect_ubo_destroy_calls, mock_effect_ubo_flush_calls;

static VkResult mock_effect_vma_create_buffer(VmaAllocator allocator, const VkBufferCreateInfo* info,
                                              const VmaAllocationCreateInfo* aci, VkBuffer* out_buf,
                                              VmaAllocation* out_mem, VmaAllocationInfo* out_info) {
    (void)allocator;
    (void)info;
    (void)aci;
    const int slot = mock_effect_ubo_create_calls;
    mock_effect_ubo_create_calls++;
    if (!out_buf || !out_mem || !out_info || slot >= (int)MOCK_EFFECT_UBO_SLOTS) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *out_buf = (VkBuffer)(uintptr_t)(0x6100u + (uint32_t)slot);
    *out_mem = (VmaAllocation)(uintptr_t)(0x6200u + (uint32_t)slot);
    memset(out_info, 0, sizeof *out_info);
    out_info->pMappedData = mock_effect_ubo_storage[slot];
    out_info->size = MOCK_EFFECT_UBO_CAPACITY;
    return VK_SUCCESS;
}
VkResult vmaCreateBuffer(VmaAllocator allocator, const VkBufferCreateInfo* info, const VmaAllocationCreateInfo* aci,
                         VkBuffer* out_buf, VmaAllocation* out_mem, VmaAllocationInfo* out_info) {
    return mock_effect_vma_create_buffer(allocator, info, aci, out_buf, out_mem, out_info);
}
void vmaDestroyBuffer(VmaAllocator allocator, VkBuffer buf, VmaAllocation mem) {
    (void)allocator;
    (void)buf;
    (void)mem;
    mock_effect_ubo_destroy_calls++;
}
VkResult vmaFlushAllocation(VmaAllocator allocator, VmaAllocation mem, VkDeviceSize off, VkDeviceSize size) {
    (void)allocator;
    (void)mem;
    (void)off;
    (void)size;
    mock_effect_ubo_flush_calls++;
    return VK_SUCCESS;
}

/* Direct command recording: every vkCmd* call records on one expected borrowed cb. */
#define MOCK_EFFECT_BARRIERS_MAX 256
static int mock_cmd_calls, mock_cmd_bad_cb, mock_cmd_dispatch_calls, mock_cmd_draw_calls;
static int mock_cmd_begin_rendering_calls, mock_cmd_end_rendering_calls, mock_cmd_barrier_calls;
static VkCommandBuffer mock_cmd_expected_cb;
static VkImage mock_barrier_images[MOCK_EFFECT_BARRIERS_MAX];
static VkImageLayout mock_barrier_old_layouts[MOCK_EFFECT_BARRIERS_MAX];
static VkImageLayout mock_barrier_new_layouts[MOCK_EFFECT_BARRIERS_MAX];
static VkImageAspectFlags mock_barrier_aspects[MOCK_EFFECT_BARRIERS_MAX];
static VkPipelineStageFlags2 mock_barrier_dst_stages[MOCK_EFFECT_BARRIERS_MAX];
static VkAccessFlags2 mock_barrier_dst_access[MOCK_EFFECT_BARRIERS_MAX];
static uint32_t mock_barrier_level_counts[MOCK_EFFECT_BARRIERS_MAX];
static int mock_barrier_count;
static uint8_t mock_cmd_last_push[128];
static uint32_t mock_cmd_last_push_size;

static void mock_cmd_note(VkCommandBuffer cb) {
    mock_cmd_calls++;
    if (cb != mock_cmd_expected_cb) mock_cmd_bad_cb++;
}

static void mock_cmd_pipeline_barrier2(VkCommandBuffer cb, const VkDependencyInfo* d) {
    mock_cmd_note(cb);
    mock_cmd_barrier_calls++;
    if (!d) return;
    for (uint32_t i = 0; i < d->imageMemoryBarrierCount; i++) {
        if (mock_barrier_count >= MOCK_EFFECT_BARRIERS_MAX) break;
        const VkImageMemoryBarrier2* b = &d->pImageMemoryBarriers[i];
        mock_barrier_images[mock_barrier_count] = b->image;
        mock_barrier_old_layouts[mock_barrier_count] = b->oldLayout;
        mock_barrier_new_layouts[mock_barrier_count] = b->newLayout;
        mock_barrier_aspects[mock_barrier_count] = b->subresourceRange.aspectMask;
        mock_barrier_dst_stages[mock_barrier_count] = b->dstStageMask;
        mock_barrier_dst_access[mock_barrier_count] = b->dstAccessMask;
        mock_barrier_level_counts[mock_barrier_count] = b->subresourceRange.levelCount;
        mock_barrier_count++;
    }
}
PFN_vkCmdPipelineBarrier2 vkCmdPipelineBarrier2 = mock_cmd_pipeline_barrier2;

static void mock_cmd_bind_pipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline pipe) {
    (void)bp;
    (void)pipe;
    mock_cmd_note(cb);
}
PFN_vkCmdBindPipeline vkCmdBindPipeline = mock_cmd_bind_pipeline;

static void mock_cmd_bind_descriptor_sets(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout,
                                          uint32_t first, uint32_t n, const VkDescriptorSet* sets,
                                          uint32_t dyn_n, const uint32_t* dyn) {
    (void)bp;
    (void)layout;
    (void)first;
    (void)n;
    (void)sets;
    (void)dyn_n;
    (void)dyn;
    mock_cmd_note(cb);
}
PFN_vkCmdBindDescriptorSets vkCmdBindDescriptorSets = mock_cmd_bind_descriptor_sets;

static void mock_cmd_push_constants(VkCommandBuffer cb, VkPipelineLayout layout, VkShaderStageFlags stages,
                                    uint32_t offset, uint32_t size, const void* data) {
    (void)layout;
    (void)stages;
    (void)offset;
    mock_cmd_last_push_size = size < sizeof mock_cmd_last_push ? size : (uint32_t)sizeof mock_cmd_last_push;
    memset(mock_cmd_last_push, 0, sizeof mock_cmd_last_push);
    if (data && mock_cmd_last_push_size) memcpy(mock_cmd_last_push, data, mock_cmd_last_push_size);
    mock_cmd_note(cb);
}
PFN_vkCmdPushConstants vkCmdPushConstants = mock_cmd_push_constants;

static void mock_cmd_dispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    (void)x;
    (void)y;
    (void)z;
    mock_cmd_note(cb);
    mock_cmd_dispatch_calls++;
}
PFN_vkCmdDispatch vkCmdDispatch = mock_cmd_dispatch;

static void mock_cmd_begin_rendering(VkCommandBuffer cb, const VkRenderingInfo* ri) {
    (void)ri;
    mock_cmd_note(cb);
    mock_cmd_begin_rendering_calls++;
}
PFN_vkCmdBeginRendering vkCmdBeginRendering = mock_cmd_begin_rendering;

static void mock_cmd_end_rendering(VkCommandBuffer cb) {
    mock_cmd_note(cb);
    mock_cmd_end_rendering_calls++;
}
PFN_vkCmdEndRendering vkCmdEndRendering = mock_cmd_end_rendering;

static void mock_cmd_set_viewport(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkViewport* vp) {
    (void)first;
    (void)n;
    (void)vp;
    mock_cmd_note(cb);
}
PFN_vkCmdSetViewport vkCmdSetViewport = mock_cmd_set_viewport;

static void mock_cmd_set_scissor(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkRect2D* r) {
    (void)first;
    (void)n;
    (void)r;
    mock_cmd_note(cb);
}
PFN_vkCmdSetScissor vkCmdSetScissor = mock_cmd_set_scissor;

static void mock_cmd_draw(VkCommandBuffer cb, uint32_t vertices, uint32_t instances, uint32_t first,
                          uint32_t first_instance) {
    (void)vertices;
    (void)instances;
    (void)first;
    (void)first_instance;
    mock_cmd_note(cb);
    mock_cmd_draw_calls++;
}
PFN_vkCmdDraw vkCmdDraw = mock_cmd_draw;

/* The legacy AO entry points' unused dependencies. */
static int mock_legacy_rec_calls;
void rec_CmdBeginRendering(VkCommandBuffer cb, const VkRenderingInfo* ri) {
    (void)cb; (void)ri; mock_legacy_rec_calls++;
}
void rec_CmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout pl, u32 first, u32 n,
                               const VkDescriptorSet* sets, u32 dyn_n, const u32* dyn) {
    (void)cb; (void)bp; (void)pl; (void)first; (void)n; (void)sets; (void)dyn_n; (void)dyn; mock_legacy_rec_calls++;
}
void rec_CmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline pipe) {
    (void)cb; (void)bp; (void)pipe; mock_legacy_rec_calls++;
}
void rec_CmdClearColorImage(VkCommandBuffer cb, VkImage img, VkImageLayout layout, const VkClearColorValue* c, u32 n,
                            const VkImageSubresourceRange* r) {
    (void)cb; (void)img; (void)layout; (void)c; (void)n; (void)r; mock_legacy_rec_calls++;
}
void rec_CmdDispatch(VkCommandBuffer cb, u32 x, u32 y, u32 z) {
    (void)cb; (void)x; (void)y; (void)z; mock_legacy_rec_calls++;
}
void rec_CmdDraw(VkCommandBuffer cb, u32 count, u32 instances, u32 first, u32 first_instance) {
    (void)cb; (void)count; (void)instances; (void)first; (void)first_instance; mock_legacy_rec_calls++;
}
void rec_CmdEndRendering(VkCommandBuffer cb) { (void)cb; mock_legacy_rec_calls++; }
void rec_CmdPushConstants(VkCommandBuffer cb, VkPipelineLayout pl, VkShaderStageFlags stages, u32 off, u32 size,
                          const void* data) {
    (void)cb; (void)pl; (void)stages; (void)off; (void)size; (void)data; mock_legacy_rec_calls++;
}
void rec_CmdSetScissor(VkCommandBuffer cb, u32 first, u32 n, const VkRect2D* r) {
    (void)cb; (void)first; (void)n; (void)r; mock_legacy_rec_calls++;
}
void rec_CmdSetViewport(VkCommandBuffer cb, u32 first, u32 n, const VkViewport* v) {
    (void)cb; (void)first; (void)n; (void)v; mock_legacy_rec_calls++;
}
void rec_CmdPipelineBarrier2(VkCommandBuffer cb, const VkDependencyInfo* d) {
    (void)cb; (void)d; mock_legacy_rec_calls++;
}

static int mock_effect_vk_create_calls;
static VkResult mock_effect_create_pipeline_layout(VkDevice dev, const VkPipelineLayoutCreateInfo* info,
                                                   const VkAllocationCallbacks* alloc, VkPipelineLayout* out) {
    (void)dev; (void)info; (void)alloc;
    if (!out) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *out = (VkPipelineLayout)(uintptr_t)(0x3100u + (uint32_t)++mock_effect_vk_create_calls);
    return VK_SUCCESS;
}
PFN_vkCreatePipelineLayout vkCreatePipelineLayout = mock_effect_create_pipeline_layout;

static VkResult mock_effect_create_descriptor_set_layout(VkDevice dev, const VkDescriptorSetLayoutCreateInfo* info,
                                                         const VkAllocationCallbacks* alloc,
                                                         VkDescriptorSetLayout* out) {
    (void)dev; (void)info; (void)alloc;
    if (!out) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *out = (VkDescriptorSetLayout)(uintptr_t)(0x3200u + (uint32_t)++mock_effect_vk_create_calls);
    return VK_SUCCESS;
}
PFN_vkCreateDescriptorSetLayout vkCreateDescriptorSetLayout = mock_effect_create_descriptor_set_layout;

static VkResult mock_effect_create_sampler(VkDevice dev, const VkSamplerCreateInfo* info,
                                           const VkAllocationCallbacks* alloc, VkSampler* out) {
    (void)dev; (void)info; (void)alloc;
    if (!out) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *out = (VkSampler)(uintptr_t)(0x3300u + (uint32_t)++mock_effect_vk_create_calls);
    return VK_SUCCESS;
}
PFN_vkCreateSampler vkCreateSampler = mock_effect_create_sampler;

static VkResult mock_effect_create_compute_pipelines(VkDevice dev, VkPipelineCache cache, uint32_t count,
                                                     const VkComputePipelineCreateInfo* info,
                                                     const VkAllocationCallbacks* alloc, VkPipeline* out) {
    (void)dev; (void)cache; (void)info; (void)alloc;
    for (uint32_t i = 0; i < count; i++)
        if (out) out[i] = (VkPipeline)(uintptr_t)(0x3400u + (uint32_t)++mock_effect_vk_create_calls);
    return VK_SUCCESS;
}
PFN_vkCreateComputePipelines vkCreateComputePipelines = mock_effect_create_compute_pipelines;

static VkResult mock_effect_create_graphics_pipelines(VkDevice dev, VkPipelineCache cache, uint32_t count,
                                                      const VkGraphicsPipelineCreateInfo* info,
                                                      const VkAllocationCallbacks* alloc, VkPipeline* out) {
    (void)dev; (void)cache; (void)info; (void)alloc;
    for (uint32_t i = 0; i < count; i++)
        if (out) out[i] = (VkPipeline)(uintptr_t)(0x3500u + (uint32_t)++mock_effect_vk_create_calls);
    return VK_SUCCESS;
}
PFN_vkCreateGraphicsPipelines vkCreateGraphicsPipelines = mock_effect_create_graphics_pipelines;

static void mock_effect_destroy_pipeline(VkDevice dev, VkPipeline p, const VkAllocationCallbacks* alloc) {
    (void)dev; (void)p; (void)alloc;
    mock_effect_pipeline_destroy_calls++;
}
PFN_vkDestroyPipeline vkDestroyPipeline = mock_effect_destroy_pipeline;

static void mock_effect_destroy_pipeline_layout(VkDevice dev, VkPipelineLayout p, const VkAllocationCallbacks* alloc) {
    (void)dev; (void)p; (void)alloc;
    mock_effect_pipeline_layout_destroy_calls++;
}
PFN_vkDestroyPipelineLayout vkDestroyPipelineLayout = mock_effect_destroy_pipeline_layout;

static void mock_effect_destroy_descriptor_set_layout(VkDevice dev, VkDescriptorSetLayout l,
                                                      const VkAllocationCallbacks* alloc) {
    (void)dev; (void)l; (void)alloc;
    mock_effect_dsl_destroy_calls++;
}
PFN_vkDestroyDescriptorSetLayout vkDestroyDescriptorSetLayout = mock_effect_destroy_descriptor_set_layout;

static void mock_effect_destroy_sampler(VkDevice dev, VkSampler s, const VkAllocationCallbacks* alloc) {
    (void)dev; (void)s; (void)alloc;
    mock_effect_sampler_destroy_calls++;
}
PFN_vkDestroySampler vkDestroySampler = mock_effect_destroy_sampler;

static void mock_effect_destroy_shader_module(VkDevice dev, VkShaderModule m, const VkAllocationCallbacks* alloc) {
    (void)dev; (void)m; (void)alloc;
}
PFN_vkDestroyShaderModule vkDestroyShaderModule = mock_effect_destroy_shader_module;

int vk_image_create(const VkImageCreateInfo* ii, VkImage* img, VmaAllocation* mem) {
    (void)ii;
    mock_effect_image_create_calls++;
    if (!img) return 0;
    *img = (VkImage)(uintptr_t)(0x5100u + (uint32_t)mock_effect_image_create_calls);
    if (mem) *mem = (VmaAllocation)(uintptr_t)(0x5200u + (uint32_t)mock_effect_image_create_calls);
    return 1;
}
void vk_image_destroy(VkImage img, VmaAllocation mem) {
    (void)img;
    (void)mem;
    mock_effect_image_destroy_calls++;
}
void vk_defer_image(VkImage img, VmaAllocation a, VkImageView v1, VkImageView v2) {
    (void)img; (void)a; (void)v1; (void)v2;
    mock_effect_defer_image_calls++;
}
void vk_defer_call(void (*fn)(void*), void* arg) {
    (void)fn;
    (void)arg;
    mock_effect_defer_call_calls++;
}
void vk_defer_pipeline_destroy(void* arg) { (void)arg; }
VkShaderModule vk_module_spv(const u32* words, size_t count) {
    (void)words; (void)count;
    return (VkShaderModule)(uintptr_t)0x3601u;
}
VkPipelineCache vk_pipeline_cache(void) { return (VkPipelineCache)(uintptr_t)0x3602u; }
void vk_barrier(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect, VkPipelineStageFlags2 ss,
                VkAccessFlags2 sa, VkImageLayout from, VkPipelineStageFlags2 ds, VkAccessFlags2 da,
                VkImageLayout to) {
    (void)cb; (void)img; (void)aspect; (void)ss; (void)sa; (void)from; (void)ds; (void)da; (void)to;
}
VkCommandBuffer vk_cmd(void) {
    mock_effect_vk_cmd_calls++;
    return VK_NULL_HANDLE;
}
VkDescriptorSet vk_desc_alloc(VkDescriptorSetLayout layout) { (void)layout; return VK_NULL_HANDLE; }
u8* vk_stage(u64 size, u64 align, VkBuffer* buf, u64* off) {
    (void)size; (void)align; (void)buf; (void)off;
    return NULL;
}
u64 vk_stage_align(void) { return 256u; }
void vk_render_end(void) {}
void vk_render_forget_state(void) {}
void vk_surf_use(VkCommandBuffer cb, Surf* s, VkImageLayout layout, VkPipelineStageFlags2 stage,
                 VkAccessFlags2 access) {
    (void)cb; (void)s; (void)layout; (void)stage; (void)access;
}
void vk_surf_wrote(Surf* s) { (void)s; }
void vk_rt_drawn(Surf* s) { (void)s; }
VkImageView vk_tex_view(Surf* s, VkImageViewType type, int srgb, const VkComponentMapping* map, int stencil) {
    (void)s; (void)type; (void)srgb; (void)map; (void)stencil;
    return VK_NULL_HANDLE;
}
Surf* vk_tex_slot_surface(GpuChannel* ch, const VkSh* fs0, u32 word) {
    (void)ch; (void)fs0; (void)word;
    return NULL;
}
int vk_temporal_probe_read(VkAoProbe* out) { if (out) memset(out, 0, sizeof *out); return 0; }
int vk_temporal_probe_read_prelit(VkAoProbe* out, const Surf* scene) {
    (void)scene;
    if (out) memset(out, 0, sizeof *out);
    return 0;
}
int vk_temporal_gbuffer_draw(const Surf* zt, u32 colours) { (void)zt; (void)colours; return 0; }
#include "nx/gpu/vk/bls.h"
int vk_bls_on(void) { return 0; }
int vk_bls_session_off(void) { return 0; }
int vk_bls_debug_view(void) { return 0; }
int vk_bls_ao_target(void) { return 0; }
int vk_bls_lit_program(const VkSh* fs) { (void)fs; return 0; }
int vk_bls_first_lit_program(const VkSh* s) { (void)s; return 0; }
#include "nx/gpu/vk/perf_shaders_4k.h"
#include "nx/gpu/vk/ao_spv.h"
u32 g_vk_epoch, g_vk_present;
int g_perf_shaders_4k;
int vk_ok_(VkResult r, const char* what, const char* file, int line) {
    (void)what;
    (void)file;
    (void)line;
    return r == VK_SUCCESS;
}
const u32 xegtao_prefilter_spv[4] = {0};
const u64 xegtao_prefilter_spv_size = sizeof xegtao_prefilter_spv;
const u32 xegtao_main_spv[4] = {0};
const u64 xegtao_main_spv_size = sizeof xegtao_main_spv;
const u32 xegtao_denoise_spv[4] = {0};
const u64 xegtao_denoise_spv_size = sizeof xegtao_denoise_spv;
const u32 ao_blur_spv[4] = {0};
const u64 ao_blur_spv_size = sizeof ao_blur_spv;
const u32 ao_apply_spv[4] = {0};
const u64 ao_apply_spv_size = sizeof ao_apply_spv;
const u32 ao_resolve_spv[4] = {0};
const u64 ao_resolve_spv_size = sizeof ao_resolve_spv;
/* The scanner's shader hash: the code hook wrote the wanted hash into the first eight bytes. */
u64 vk_shader_hash(const u8* code, u32 max_bytes, u32* out_len, VkCbReader read) {
    (void)read;
    u64 h = 0;
    if (code && max_bytes >= 8u) memcpy(&h, code, 8);
    if (out_len) *out_len = 8u;
    return h;
}
#include "nx/gpu/vk/post_spv.h"
#include "nx/gpu/vk/foliage.h"
#include "nx/gpu/vk/vfog.h"
const u32 post_vs_spv[4] = {0};
const u64 post_vs_spv_size = sizeof post_vs_spv;
const u32 foliage_apply_spv[4] = {0};
const u64 foliage_apply_spv_size = sizeof foliage_apply_spv;
int vk_vfog_on(void) { return __atomic_load_n(&g_settings.volumetric_fog, __ATOMIC_RELAXED) != 0; }
VkViewport vk_render_viewport(const u32* r) { (void)r; return (VkViewport){0, 0, 64, 64, 0, 1}; }
#endif /* ASAGIRI_EFFECTS_TEST */

#endif
#endif /* ASAGIRI_OBJECTS_TEST */
#endif /* SNX_NVN_ASAGIRI_TEST_MOCKS_H */

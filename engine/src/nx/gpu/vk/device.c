/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Vulkan instance, device, queues and swapchain. Vulkan 1.3 is required: timeline semaphores (1.2),
   synchronization2 and dynamic rendering (1.3) are what the renderer is built on. */
#include <stdlib.h>
#include <string.h>
#include "nx/runtime/options.h"
#include "nx/runtime/arceus_graphics.h"
#include "nx/runtime/platform/backend.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include "nx/gpu/gpu.h"
#include "nx/gpu/vk/vk.h"
#include "nx/gpu/perf_times.h"
#include "nx/gpu/vk/upscaler_needs.h"
#include "nx/gpu/vk/validation_lines.h"
#include "common/gpu/vk/swapchain.h"
#include "common/gpu/vk/vk_common.h"

int g_vk_preserve_infnan;
int g_vk_preserve_infnan64;
int g_vk_flush_denorm;
VkShaderStageFlags g_vk_subgroup_stages;

VkState g_vk;
/* reentrant on the thread that holds it: landing compute results writes guest memory, which can come back here */
static PMutex g_vklock;
static _Thread_local int t_vkdepth;
static u32 g_vk_owner; /* the thread holding it (plat_tid), 0 when none: a trap's fault on it can't be answered */
static u32 g_vk_waiters; /* threads in the contended path, before the blocking pm_lock */
static u32 g_vk_takes;   /* contended takes of g_vklock: the handoff's clock */
static PMutex g_vkhand;  /* the handoff's, for g_vk_takes and its condition */
static PCond g_vkhand_c;
int vk_lock_depth(void) { return t_vkdepth; }
int vk_lock_waiters(void) { return (int)__atomic_load_n(&g_vk_waiters, __ATOMIC_RELAXED); }
/* the contended take: the count the handoff waits on, and the wake for a thread that let go for it */
static void vk_take_noted(void) {
    pm_lock(&g_vkhand);
    g_vk_takes++;
    pc_broadcast(&g_vkhand_c);
    pm_unlock(&g_vkhand);
}
void vk_lock(void) {
    if (!t_vkdepth++) {
        if (!pm_trylock(&g_vklock)) { /* held: the GPU thread says so for the stall report */
            __atomic_add_fetch(&g_vk_waiters, 1, __ATOMIC_RELAXED); /* before it blocks, for a handoff's check */
            /* Only a contended acquisition gets a zone. */
            SNX_ZONE(z_wait, "vk lock wait");
            gpu_wait_note("vk_lock, which another thread holds", 0);
            const int phase = g_perf_probes ? __atomic_load_n(&g_vk_hold_phase, __ATOMIC_RELAXED) : 0;
            const u64 w0 = g_perf_probes ? plat_ns() : 0; /* PERF-36G: the wait by caller and holder */
            pm_lock(&g_vklock);
            __atomic_sub_fetch(&g_vk_waiters, 1, __ATOMIC_RELAXED);
            if (w0) perf_vklock_note(phase, __builtin_return_address(0), plat_ns() - w0);
            gpu_wait_note(NULL, 0);
            vk_take_noted(); /* after g_vklock: the handoff's wait sees the take that let it go */
        }
        __atomic_store_n(&g_vk_owner, plat_tid(), __ATOMIC_RELAXED);
    }
}
/* gives vk_lock to a waiter, then takes it again: an unlock and lock of ours may otherwise take it first (not fair) */
void vk_lock_handoff(void) {
    if (t_vkdepth != 1) return; /* a caller that holds it deeper keeps one section */
    if (g_perf_times) perf_count(&g_perf, PC_VKLOCK_HANDOFFS, 1); /* the hold is let go below */
    pm_lock(&g_vkhand);
    const u32 takes = g_vk_takes; /* read while g_vklock is ours: no contended take can pass this */
    pm_unlock(&g_vkhand);
    vk_unlock();
    pm_lock(&g_vkhand);
    while (g_vk_takes == takes) pc_wait(&g_vkhand_c, &g_vkhand, -1);
    pm_unlock(&g_vkhand);
    vk_lock();
}
/* lets go of this thread's last hold, then signals the event slots its releases under it reached */
static void vk_let_go(void) {
    __atomic_store_n(&g_vk_owner, 0, __ATOMIC_RELAXED);
    pm_unlock(&g_vklock);
    vk_release_events();
}
void vk_unlock(void) {
    if (!--t_vkdepth) vk_let_go();
}
static int vk_lock_mine(void) { return t_vkdepth > 0; } /* gpu_lock_mine (PERF-34's probe) */
int vk_trylock(void) {
    if (!t_vkdepth && !pm_trylock(&g_vklock)) return 0;
    if (!t_vkdepth++) __atomic_store_n(&g_vk_owner, plat_tid(), __ATOMIC_RELAXED);
    return 1;
}
u32 vk_lock_owner(void) { return __atomic_load_n(&g_vk_owner, __ATOMIC_RELAXED); }

int vk_ok_(VkResult r, const char* what, const char* file, int line) {
    if (r >= 0) return 1;
    WARN("vulkan: %s failed: %s (%d) at %s:%d\n", what, snx_vk_result_str(r), (int)r, file, line);
    return 0;
}

u32 g_vk_validation_messages;
/* With the validation option, log only: what a report of a run keeps, under a prefix of its own
   (validation_lines.h). The lock is a word beside the state. It covers the tables, the counters and the
   counter above, which goes up under it. A callback can come before the status lines are written. */
_Static_assert(VALIDATION_LIST_HAS == SNX_VK_LAYER_HAS && VALIDATION_LIST_LACKS == SNX_VK_LAYER_LACKS &&
                   VALIDATION_LIST_PART == SNX_VK_LAYER_PART &&
                   VALIDATION_LIST_COUNT_FAILED == SNX_VK_LAYER_COUNT_FAILED &&
                   VALIDATION_LIST_LIST_FAILED == SNX_VK_LAYER_LIST_FAILED &&
                   VALIDATION_LIST_NO_MEMORY == SNX_VK_LAYER_NO_MEMORY,
               "the states of a list's reading, as the status lines take them");
static ValidationLines g_validation;
static int g_validation_lock;
static void validation_line(void* user, const char* line) {
    (void)user;
    /* what was not got and what was lost are warnings, the rest are plain lines */
    if (strstr(line, "NOT ") || !strncmp(line, "LIMIT MET", 9) || !strncmp(line, "no message callback", 19))
        WARN("arceus-validation: %s\n", line);
    else
        LOG("arceus-validation: %s\n", line);
}
static VKAPI_ATTR VkBool32 VKAPI_CALL debug_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev,
                                               VkDebugUtilsMessageTypeFlagsEXT type,
                                               const VkDebugUtilsMessengerCallbackDataEXT* d, void* user) {
    (void)type;
    (void)user;
    /* the inherited line, as it was */
    if (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
        WARN("vulkan validation: %s\n", d->pMessage);
    else
        LOG("vulkan validation: %s\n", d->pMessage);
    validation_lines_said(&g_validation_lock, &g_validation, &g_vk_validation_messages, d->pMessageIdName,
                          d->messageIdNumber, d->pMessage, validation_line, NULL);
    return VK_FALSE;
}

/* VkPhysicalDevicePortabilitySubsetFeaturesKHR, which vulkan_beta.h holds back */
#define PORTABILITY_FEATURES_STYPE ((VkStructureType)1000163000)
typedef struct {
    VkStructureType sType;
    void* pNext;
    VkBool32 constantAlphaColorBlendFactors, events, imageViewFormatReinterpretation, imageViewFormatSwizzle,
        imageView2DOn3DImage, multisampleArrayImage, mutableComparisonSamplers, pointPolygons, samplerMipLodBias,
        separateStencilMaskRef, shaderSampleRateInterpolationFunctions, tessellationIsolines, tessellationPointMode,
        triangleFans, vertexAttributeAccessBeyondStride;
} PortabilityFeatures;
/* set when SNX_ARCEUS_UPSCALER named an adapter but the backend listed too many instance extensions for the copy
   they are added to: the instance has none of the adapter's, so the device does not ask the adapter either */
static int g_upscaler_instance_skipped;
/* MoltenVK (macOS, iOS) is a portability driver: the loader lists it only for an instance that asks for those */
static int create_instance(void) {
    u32 nbe = 0;
    const char* const* be = g_opt_headless ? NULL : backend_vk_extensions(&nbe);
    /* With SNX_ARCEUS_UPSCALER naming an adapter: its instance extensions behind the backend's, on a copy, each
       only when the instance lists it (DL2). Without the switch the backend's list is used as it is. */
    const char* upscaler = arceus_graphics("SNX_ARCEUS_UPSCALER");
    const char* with[64];
    u32 nwith = 0;
    const int named = upscaler && upscaler[0] && strcmp(upscaler, "0") && strcmp(upscaler, "off") &&
                      strcmp(upscaler, "spatial");
    const int asks = named && (!be || nbe <= 32);
    g_upscaler_instance_skipped = named && !asks;
    if (g_upscaler_instance_skipped)
        WARN("arceus-upscaler: %s is not available: the window system asks for %u instance extensions, more than "
             "the 32 the adapter's are added to\n",
             upscaler, nbe);
    if (asks) {
        for (u32 i = 0; be && i < nbe; i++) with[nwith++] = be[i];
        const u32 room = (u32)(sizeof with / sizeof with[0]);
        if (!vk_upscaler_instance_ask(upscaler, with, &nwith, room)) nwith = be ? nbe : 0;
    }
    SnxVkInstanceInfo info = {.app_name = "ScarletNX",
                              .extensions = asks ? (nwith ? with : NULL) : be,
                              .extension_count = asks ? nwith : be ? nbe : 0,
                              .validation = g_settings.vulkan_validation_layer != 0,
                              /* main asks for the synchronisation checks with every validation run;
                                 SNX_ARCEUS_VK_VALIDATION=2 asks for them as well */
                              .synchronization = g_settings.vulkan_validation_layer != 0 || g_vk_sync_validation != 0,
                              .message_limit_off = g_settings.vulkan_validation_layer != 0,
                              .portability = true,
                              .debug = debug_cb};
    SnxVkInstance made;
    if (!VK_OK(snx_vk_instance_create(&info, &made))) return 0;
    if (info.validation && !made.validation)
        WARN("vulkan: validation was asked for (vk_validation), but "
             "VK_LAYER_KHRONOS_validation is not installed\n");
    /* With the validation option: what a run with it really has, each in a line of its own under the prefix a
       report keeps. That no warning above is printed says nothing about a callback that works. */
    if (info.validation) {
        /* each way of not having the synchronisation checks has its own words */
        static const char* const why[] = {"",
                                          "the layer's list of extensions, read whole, does not hold it",
                                          "the layer's list stayed incomplete after three tries, so whether it "
                                          "holds it is not known",
                                          "the call for the count of the layer's extensions failed",
                                          "the call for the list of the layer's extensions failed",
                                          "there was no memory for the list of the layer's extensions, so the "
                                          "call for it was not made"};
        /* a result is printed only for a call that was made: with no memory for the list none was */
        validation_lines_lock(&g_validation_lock);
        validation_lines_status(made.validation_why, snx_vk_result_str(made.validation_result),
                                (int)made.validation_result, made.synchronization, why[made.synchronization_why],
                                made.synchronization_why != SNX_VK_LAYER_NO_MEMORY,
                                snx_vk_result_str(made.synchronization_result), (int)made.synchronization_result,
                                !made.messenger_asked ? -1 : made.messenger_result == VK_SUCCESS,
                                snx_vk_result_str(made.messenger_result), (int)made.messenger_result,
                                validation_line, NULL);
        if (made.validation)
            validation_lines_limit(made.limit_asked, made.limit_built, made.limit_why,
                                   snx_vk_result_str(made.limit_result), (int)made.limit_result, validation_line,
                                   NULL);
        validation_lines_unlock(&g_validation_lock);
    }
    g_vk.instance = made.instance;
    g_vk.debug = made.messenger;
    return 1;
}

/* the queue family that decodes H.264 with Vulkan Video, other than the graphics and compute ones; ~0u when none */
static u32 video_decode_family(void) {
    u32 n = 0, found = ~0u;
    vkGetPhysicalDeviceQueueFamilyProperties2(g_vk.phys, &n, NULL);
    VkQueueFamilyProperties2* q = calloc(n ? n : 1, sizeof *q);
    VkQueueFamilyVideoPropertiesKHR* v = calloc(n ? n : 1, sizeof *v);
    if (!q || !v) fatal("vulkan: out of memory for the queue families");
    for (u32 i = 0; i < n; i++) {
        v[i].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR;
        q[i].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
        q[i].pNext = &v[i];
    }
    vkGetPhysicalDeviceQueueFamilyProperties2(g_vk.phys, &n, q);
    for (u32 i = 0; i < n && found == ~0u; i++)
        if ((q[i].queueFamilyProperties.queueFlags & VK_QUEUE_VIDEO_DECODE_BIT_KHR) &&
            (v[i].videoCodecOperations & VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR) && i != g_vk.gfx_family &&
            i != g_vk.compute_family)
            found = i;
    free(q);
    free(v);
    return found;
}

/* Vulkan 1.3 and a graphics queue. Only windowed runs need WSI and presentation support.
   *gfx_queues: how many queues the graphics family has */
static int device_score(VkPhysicalDevice pd, const VkPhysicalDeviceProperties* p, u32* gfx, u32* compute,
                        u32* gfx_queues) {
    SnxVkExtensions e;
    int swapchain = snx_vk_device_extensions(pd, &e) && snx_vk_extensions_has(&e, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    snx_vk_extensions_free(&e);
    if (!g_opt_headless && !swapchain) return -1;
    u32 nq = 0;
    VkQueueFamilyProperties* q = snx_vk_queue_families(pd, &nq);
    /* ASTC uploads use compute */
    *gfx = snx_vk_queue_family(pd, VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT,
                               g_opt_headless ? VK_NULL_HANDLE : g_vk.surface, 0);
    *compute = ~0u;
    /* a compute family without graphics runs alongside the graphics queue */
    for (u32 i = 0; i < nq; i++)
        if ((q[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && !(q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && *compute == ~0u)
            *compute = i;
    if (*compute == ~0u) *compute = *gfx;
    *gfx_queues = *gfx < nq ? q[*gfx].queueCount : 0;
    free(q);
    if (*gfx == ~0u) return -1;
    return p->deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 3
           : p->deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                                                                     : 1;
}
/* device_score as snx_vk_best_device rates a device */
static int device_rating(VkPhysicalDevice pd, const VkPhysicalDeviceProperties* p, void* user) {
    u32 gf, cf, gq;
    (void)user;
    return device_score(pd, p, &gf, &cf, &gq);
}

static int create_device(void) {
    g_vk.phys = snx_vk_best_device(g_vk.instance, VK_API_VERSION_1_3, device_rating, NULL);
    if (!g_vk.phys) {
        WARN("vulkan: no Vulkan 1.3 device with a suitable %s queue\n", g_opt_headless ? "graphics" : "presentation");
        return 0;
    }
    vkGetPhysicalDeviceProperties(g_vk.phys, &g_vk.props);
    u32 gfx_queues = 0;
    device_score(g_vk.phys, &g_vk.props, &g_vk.gfx_family, &g_vk.compute_family, &gfx_queues);
    VkPhysicalDeviceSubgroupProperties subgroup = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceVulkan12Properties p12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES,
                                              .pNext = &subgroup};
    VkPhysicalDeviceProperties2 pp2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12};
    vkGetPhysicalDeviceProperties2(g_vk.phys, &pp2);
    g_vk_subgroup_stages =
        subgroup.subgroupSize >= 32 &&
                (subgroup.supportedOperations & (VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT |
                                                 VK_SUBGROUP_FEATURE_ARITHMETIC_BIT)) ==
                    (VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT |
                     VK_SUBGROUP_FEATURE_ARITHMETIC_BIT)
            ? subgroup.supportedStages
            : 0;
    g_shader_quad = (g_vk_subgroup_stages & VK_SHADER_STAGE_FRAGMENT_BIT) &&
                    (subgroup.supportedOperations & VK_SUBGROUP_FEATURE_QUAD_BIT);
    g_vk_preserve_infnan = p12.shaderSignedZeroInfNanPreserveFloat32 != 0;
    /* MoltenVK fails every pipeline that lists VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE (Metal's dynamic stride) */
    g_vk.has_dynamic_stride = p12.driverID != VK_DRIVER_ID_MOLTENVK;
    g_vk_preserve_infnan64 = p12.shaderSignedZeroInfNanPreserveFloat64 != 0;
    g_vk.has_minmax_swizzle = p12.filterMinmaxImageComponentMapping != 0;
    /* 32 bit alone: a device whose denorm modes can't differ per width would need 16 and 64 bit declared too.
       Qualcomm's driver claims the mode but miscompiles with it: a fragment shader of one game's waterfalls, all of
       its FMUL, FADD and FFMA FTZ as NVIDIA's compiler made them, drew the background's colour on an Adreno 740
       (driver 512.676), and right with the execution mode taken out of the same SPIR-V. Its FTZ is done per
       instruction there, as on a device without the mode */
    g_vk_flush_denorm = p12.shaderDenormFlushToZeroFloat32 &&
                        p12.denormBehaviorIndependence != VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_NONE &&
                        p12.driverID != VK_DRIVER_ID_QUALCOMM_PROPRIETARY;
    /* without it, vk_pipeline_init measures whether the device flushes by itself (vk_ftz_native) */
    if (!g_vk_preserve_infnan) WARN("vulkan: FP32 signed-zero/Inf/NaN preservation unavailable on this GPU\n");

    /* compute gets a queue of its own: of a compute-only family, or else a second one of the graphics family */
    int second = g_vk.compute_family == g_vk.gfx_family && gfx_queues >= 2;
    float prio[2] = {1.0f, 1.0f};
    VkDeviceQueueCreateInfo qci[3] = {{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                       .queueFamilyIndex = g_vk.gfx_family,
                                       .queueCount = second ? 2 : 1,
                                       .pQueuePriorities = prio},
                                      {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                       .queueFamilyIndex = g_vk.compute_family,
                                       .queueCount = 1,
                                       .pQueuePriorities = prio}};
    /* the features drawing uses, where the device has them */
    VkPhysicalDeviceFeatures have;
    vkGetPhysicalDeviceFeatures(g_vk.phys, &have);
    VkPhysicalDeviceFeatures* want = &g_vk.feat;
#define WANT(f) want->f = have.f
    /* constant buffers are bound with the bytes the shader reads, not the 64K it declares: reads past them stay in
       bounds (their values are undefined) */
    WANT(robustBufferAccess);
    WANT(imageCubeArray);
    WANT(independentBlend);
    WANT(dualSrcBlend);
    WANT(logicOp);
    WANT(depthClamp);
    WANT(depthBiasClamp);
    WANT(fillModeNonSolid);
    WANT(depthBounds);
    WANT(wideLines);
    WANT(largePoints);
    WANT(multiViewport);
    WANT(samplerAnisotropy);
    WANT(occlusionQueryPrecise); /* samples-passed counts (query.c) are exact */
    WANT(sampleRateShading);
    /* BCn, ASTC and ETC2 sampled as they are (format.c) where the settings ask for it and the device has them, else
       decoded on the GPU as they are uploaded */
    if (g_settings.native_bc) WANT(textureCompressionBC);
    if (g_settings.native_astc) WANT(textureCompressionASTC_LDR);
    if (g_settings.native_etc2) WANT(textureCompressionETC2);
    if (g_settings.native_bc && !want->textureCompressionBC)
        WARN("vulkan: the GPU can't sample BCn textures: they are decoded on the GPU as they are loaded\n");
    if (g_settings.native_astc && !want->textureCompressionASTC_LDR)
        WARN("vulkan: native ASTC textures were asked for, but the GPU can't sample ASTC: they are decoded to RGBA8\n");
    if (g_settings.native_etc2 && !want->textureCompressionETC2)
        WARN("vulkan: native ETC2 textures were asked for, but the GPU can't sample ETC2: they are decoded\n");
    WANT(vertexPipelineStoresAndAtomics);
    WANT(fragmentStoresAndAtomics);
    WANT(shaderImageGatherExtended);
    WANT(shaderStorageImageExtendedFormats);
    WANT(shaderStorageImageWriteWithoutFormat);
    WANT(shaderStorageImageReadWithoutFormat);
    WANT(shaderClipDistance);
    WANT(shaderCullDistance);
    WANT(shaderFloat64);
    WANT(shaderInt64);
    WANT(shaderInt16);
    WANT(geometryShader);
    WANT(tessellationShader);
    WANT(shaderTessellationAndGeometryPointSize);
    /* images bigger than one allocation may be are bound in pieces, on the graphics queue (memory.c) */
    int sparse_queue = 0;
    {
        u32 nq = 0;
        VkQueueFamilyProperties* q = snx_vk_queue_families(g_vk.phys, &nq);
        sparse_queue = g_vk.gfx_family < nq && (q[g_vk.gfx_family].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT);
        free(q);
    }
    if (sparse_queue) WANT(sparseBinding);
#undef WANT
    /* points out of tessellation and geometry programs take the size those write, as the vertex program's do */
    g_shader_stage_point_size = want->shaderTessellationAndGeometryPointSize != 0;
    g_shader_geometry = want->geometryShader != 0;
    g_shader_tessellation = want->tessellationShader != 0;
    const char** ext = g_vk.dev_ext;
    int has_pipeline_robustness = 0, has_robustness2 = 0;
    int has_budget = 0;
    u32 next = 0;
    int has_shader_clock = 0, has_feedback_dynamic = 0, has_cond = 0, has_provoking = 0, video_exts = 0;
    int has_portability = 0, has_reconvergence = 0;
    int has_calibrated = 0;
    if (!g_opt_headless) ext[next++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    {
        SnxVkExtensions e;
        snx_vk_device_extensions(g_vk.phys, &e);
        g_vk.has_divisor = snx_vk_extensions_has(&e, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
        g_vk.has_xfb = snx_vk_extensions_has(&e, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);
        g_vk.has_border_color = snx_vk_extensions_has(&e, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
        has_shader_clock = snx_vk_extensions_has(&e, VK_KHR_SHADER_CLOCK_EXTENSION_NAME);
        has_reconvergence = snx_vk_extensions_has(&e, VK_KHR_SHADER_MAXIMAL_RECONVERGENCE_EXTENSION_NAME);
        g_vk.has_feedback = snx_vk_extensions_has(&e, VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME);
        has_feedback_dynamic = snx_vk_extensions_has(&e, VK_EXT_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_EXTENSION_NAME);
        g_vk.has_local_read = snx_vk_extensions_has(&e, VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME);
        has_cond = snx_vk_extensions_has(&e, VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);
        has_provoking = snx_vk_extensions_has(&e, VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME);
        has_pipeline_robustness = snx_vk_extensions_has(&e, VK_EXT_PIPELINE_ROBUSTNESS_EXTENSION_NAME);
        has_robustness2 = snx_vk_extensions_has(&e, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
        /* the driver's budget for each heap, the other processes' use taken out, for VMA: without it VMA took
           80% of a heap's size as its budget, blind to what the desktop and other programs hold */
        has_budget = snx_vk_extensions_has(&e, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        /* the GPU's clock next to the client's, for the profiler's GPU track (gpuprof.c's calibration) */
        has_calibrated = snx_vk_extensions_has(&e, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
        /* a portability driver's subset must be enabled when it has one (MoltenVK) */
        has_portability = snx_vk_extensions_has(&e, "VK_KHR_portability_subset");
        if (has_portability) ext[next++] = "VK_KHR_portability_subset";
        video_exts = snx_vk_extensions_has(&e, VK_KHR_VIDEO_QUEUE_EXTENSION_NAME) +
                     snx_vk_extensions_has(&e, VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME) +
                     snx_vk_extensions_has(&e, VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME);
        snx_vk_extensions_free(&e);
    }
    if (has_budget) ext[next++] = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
    /* the extension only with a host time domain among the calibrateable ones: CLOCK_MONOTONIC_RAW is the clock
       the Tracy client keeps its own time in, so the two domains' pair maps the GPU's timestamps onto it */
    if (has_calibrated) {
        u32 nd = 0;
        if (VK_OK(vkGetPhysicalDeviceCalibrateableTimeDomainsEXT(g_vk.phys, &nd, NULL)) && nd) {
            VkTimeDomainEXT* dom = malloc(sizeof *dom * nd);
            if (dom) {
                if (VK_OK(vkGetPhysicalDeviceCalibrateableTimeDomainsEXT(g_vk.phys, &nd, dom)))
                    for (u32 i = 0; i < nd; i++)
                        if (dom[i] == VK_TIME_DOMAIN_CLOCK_MONOTONIC_RAW_EXT) g_vk.has_calibrated_host = 1;
                free(dom);
            }
        }
        if (g_vk.has_calibrated_host) ext[next++] = VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
    }
    g_vk.video_family = g_settings.vulkan_video_decode && video_exts == 3 ? video_decode_family() : ~0u;
    if (g_vk.video_family != ~0u) {
        ext[next++] = VK_KHR_VIDEO_QUEUE_EXTENSION_NAME;
        ext[next++] = VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME;
        ext[next++] = VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME;
        LOG("vulkan: H.264 movies decode with Vulkan Video, on queue family %u (experimental)\n", g_vk.video_family);
    } else if (g_settings.vulkan_video_decode)
        WARN("vulkan: Vulkan Video decode was asked for, but the device has no H.264 decode queue: FFmpeg decodes "
             "movies on the CPU\n");
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT fdiv = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT fbc = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    VkPhysicalDeviceTransformFeedbackFeaturesEXT fxfb = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT};
    VkPhysicalDeviceShaderClockFeaturesKHR qclock = {.sType =
                                                         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_CLOCK_FEATURES_KHR};
    VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR qreconv = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR};
    VkPhysicalDevicePipelineRobustnessFeaturesEXT qpipeline = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_FEATURES_EXT};
    VkPhysicalDeviceRobustness2FeaturesEXT qrobust = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
    VkPhysicalDeviceVulkan12Features q12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan11Features q11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT qloop = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT};
    VkPhysicalDeviceAttachmentFeedbackLoopDynamicStateFeaturesEXT qloop_dyn = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_FEATURES_EXT};
    VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR qlocal = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR};
    VkPhysicalDeviceConditionalRenderingFeaturesEXT qcond = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
    VkPhysicalDeviceProvokingVertexFeaturesEXT qprov = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT};
    /* with the subset enabled, each of its features is off until the device asks for it: a view's swizzle, for one */
    PortabilityFeatures qport = {.sType = PORTABILITY_FEATURES_STYPE};
    int robustness = has_pipeline_robustness && has_robustness2;
    void* const query[] = {&f2,
                           &q11,
                           &q12,
                           g_vk.has_divisor ? &fdiv : NULL,
                           g_vk.has_border_color ? &fbc : NULL,
                           g_vk.has_xfb ? &fxfb : NULL,
                           g_vk.has_feedback ? &qloop : NULL,
                           has_feedback_dynamic ? &qloop_dyn : NULL,
                           g_vk.has_local_read ? &qlocal : NULL,
                           has_cond ? &qcond : NULL,
                           has_provoking ? &qprov : NULL,
                           has_portability ? &qport : NULL,
                           has_reconvergence ? &qreconv : NULL,
                           robustness ? &qpipeline : NULL,
                           robustness ? &qrobust : NULL,
                           has_shader_clock ? &qclock : NULL};
    snx_vk_chain(query, sizeof query / sizeof *query);
    vkGetPhysicalDeviceFeatures2(g_vk.phys, &f2);
    g_vk.has_vertex_robustness2 = qpipeline.pipelineRobustness && qrobust.robustBufferAccess2;
    g_vk.has_cond_render = has_cond && qcond.conditionalRendering;
    g_vk.has_provoking_last = has_provoking && qprov.provokingVertexLast;
    /* the dynamic state and the barriers within a pass only serve feedback loops */
    g_vk.has_feedback = g_vk.has_feedback && qloop.attachmentFeedbackLoopLayout;
    g_vk.has_feedback_dynamic =
        g_vk.has_feedback && has_feedback_dynamic && qloop_dyn.attachmentFeedbackLoopDynamicState;
    g_vk.has_local_read = g_vk.has_feedback && g_vk.has_local_read && qlocal.dynamicRenderingLocalRead;
    g_shader_maximal_reconvergence = has_reconvergence && qreconv.shaderMaximalReconvergence;
    g_shader_clock_scopes =
        has_shader_clock ? (qclock.shaderSubgroupClock ? 1 : 0) | (qclock.shaderDeviceClock ? 2 : 0) : 0;
    g_vk.has_divisor = g_vk.has_divisor && fdiv.vertexAttributeInstanceRateDivisor;
    g_vk.has_xfb = g_vk.has_xfb && fxfb.transformFeedback;
    g_vk.has_border_color = g_vk.has_border_color && fbc.customBorderColors && fbc.customBorderColorWithoutFormat;
    if (g_vk.has_border_color) { /* how many samplers may have a custom border color: as few as 32 */
        VkPhysicalDeviceCustomBorderColorPropertiesEXT cbp = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 cp2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &cbp};
        vkGetPhysicalDeviceProperties2(g_vk.phys, &cp2);
        g_vk.border_color_max = cbp.maxCustomBorderColorSamplers;
    }
    /* FFmpeg's decoder makes views of its two plane pictures */
    VkPhysicalDeviceVulkan11Features f11 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
        .shaderDrawParameters = q11.shaderDrawParameters,
        .samplerYcbcrConversion = g_vk.video_family != ~0u && q11.samplerYcbcrConversion};
    g_vk.has_shader_draw_parameters = q11.shaderDrawParameters != 0;
    /* Enable mirror clamp and vertex shader Layer output when the device supports them. */
    g_vk.has_mirror_clamp = q12.samplerMirrorClampToEdge;
    VkPhysicalDeviceVulkan12Features f12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                            .pNext = &f11,
                                            .samplerMirrorClampToEdge = q12.samplerMirrorClampToEdge,
                                            .samplerFilterMinmax = q12.samplerFilterMinmax,
                                            .timelineSemaphore = VK_TRUE,
                                            .shaderFloat16 = q12.shaderFloat16,
                                            .shaderBufferInt64Atomics = q12.shaderBufferInt64Atomics,
                                            .shaderOutputViewportIndex = q12.shaderOutputViewportIndex,
                                            .shaderOutputLayer = q12.shaderOutputLayer,
                                            .shaderSampledImageArrayNonUniformIndexing =
                                                q12.shaderSampledImageArrayNonUniformIndexing};
    /* shaders pick an indexed texture per invocation from an array (SNX_VKB_TEXARRAY) */
    g_shader_texture_arrays = q12.shaderSampledImageArrayNonUniformIndexing != 0;
    g_shader_float16 = q12.shaderFloat16 != 0;
    g_shader_int64_atomics = q12.shaderBufferInt64Atomics != 0;
    g_shader_output_layer = q12.shaderOutputLayer != 0; /* ShaderLayer: a vertex or tessellation program's layer */
    g_shader_viewport_index = have.multiViewport ? 2 | (q12.shaderOutputViewportIndex ? 1 : 0) : 0;
    VkPhysicalDeviceVulkan13Features f13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .pNext = &f12,
                                            .synchronization2 = VK_TRUE,
                                            .dynamicRendering = VK_TRUE,
                                            /* KIL demotes the lane; S2R queries its helper status */
                                            .shaderDemoteToHelperInvocation = VK_TRUE};
    void* chain = &f13;
    if (g_vk.has_divisor) {
        fdiv = (VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT){
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT,
            .pNext = chain,
            .vertexAttributeInstanceRateDivisor = VK_TRUE};
        chain = &fdiv;
        ext[next++] = VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME;
    }
    if (g_vk.has_border_color) {
        fbc = (VkPhysicalDeviceCustomBorderColorFeaturesEXT){
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT,
            .pNext = chain,
            .customBorderColors = VK_TRUE,
            .customBorderColorWithoutFormat = VK_TRUE};
        chain = &fbc;
        ext[next++] = VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME;
    }
    if (g_vk.has_xfb) {
        fxfb = (VkPhysicalDeviceTransformFeedbackFeaturesEXT){
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT,
            .pNext = chain,
            .transformFeedback = VK_TRUE};
        chain = &fxfb;
        ext[next++] = VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME;
    }
    VkPhysicalDeviceShaderClockFeaturesKHR fclock = {.sType =
                                                         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_CLOCK_FEATURES_KHR,
                                                     .pNext = chain,
                                                     .shaderSubgroupClock = !!(g_shader_clock_scopes & 1),
                                                     .shaderDeviceClock = !!(g_shader_clock_scopes & 2)};
    if (g_shader_clock_scopes) {
        chain = &fclock;
        ext[next++] = VK_KHR_SHADER_CLOCK_EXTENSION_NAME;
    }
    VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR freconv = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR,
        .pNext = chain,
        .shaderMaximalReconvergence = VK_TRUE};
    if (g_shader_maximal_reconvergence) {
        chain = &freconv;
        ext[next++] = VK_KHR_SHADER_MAXIMAL_RECONVERGENCE_EXTENSION_NAME;
    }
    PortabilityFeatures fport = qport;
    fport.pNext = chain;
    if (has_portability) chain = &fport;
    VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT floop = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT,
        .pNext = chain,
        .attachmentFeedbackLoopLayout = VK_TRUE};
    if (g_vk.has_feedback) {
        chain = &floop;
        ext[next++] = VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME;
    }
    VkPhysicalDeviceAttachmentFeedbackLoopDynamicStateFeaturesEXT floop_dyn = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_FEATURES_EXT,
        .pNext = chain,
        .attachmentFeedbackLoopDynamicState = VK_TRUE};
    if (g_vk.has_feedback_dynamic) {
        chain = &floop_dyn;
        ext[next++] = VK_EXT_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_EXTENSION_NAME;
    }
    /* a barrier within a vkCmdBeginRendering pass needs this feature (VUID-vkCmdPipelineBarrier2-None-09553) */
    VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR flocal = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR,
        .pNext = chain,
        .dynamicRenderingLocalRead = VK_TRUE};
    if (g_vk.has_local_read) {
        chain = &flocal;
        ext[next++] = VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME;
    }
    /* the render enable's comparison of an occlusion query's count, made on the GPU (gpu/vk/query.c) */
    VkPhysicalDeviceConditionalRenderingFeaturesEXT fcond = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT,
        .pNext = chain,
        .conditionalRendering = VK_TRUE};
    if (g_vk.has_cond_render) {
        chain = &fcond;
        ext[next++] = VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME;
    }
    VkPhysicalDeviceProvokingVertexFeaturesEXT fprov = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT,
        .pNext = chain,
        .provokingVertexLast = VK_TRUE};
    if (g_vk.has_provoking_last) {
        chain = &fprov;
        ext[next++] = VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME;
    }
    VkPhysicalDevicePipelineRobustnessFeaturesEXT fpipeline = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_FEATURES_EXT,
        .pNext = chain,
        .pipelineRobustness = VK_TRUE};
    if (g_vk.has_vertex_robustness2) {
        chain = &fpipeline;
        ext[next++] = VK_EXT_PIPELINE_ROBUSTNESS_EXTENSION_NAME;
        ext[next++] = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;
    }
    u32 nq = g_vk.compute_family == g_vk.gfx_family ? 1 : 2;
    if (g_vk.video_family != ~0u)
        qci[nq++] = (VkDeviceQueueCreateInfo){.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                              .queueFamilyIndex = g_vk.video_family,
                                              .queueCount = 1,
                                              .pQueuePriorities = prio};
    /* Only with SNX_ARCEUS_UPSCALER naming an adapter: what that adapter needs of the device, checked and copied
       by the host (upscaler_host.c). The additions stand behind the game's own count and in front of its own
       chain head, on copies: neither is changed in place, and without the switch nothing here runs. */
    const char* upscaler = arceus_graphics("SNX_ARCEUS_UPSCALER");
    VkUpscalerDeviceAsk ask;
    const u32 room = (u32)(sizeof g_vk.dev_ext / sizeof g_vk.dev_ext[0]);
    u32 with_count = next;
    int accepted = 0;
    if (upscaler && upscaler[0] && strcmp(upscaler, "0") && strcmp(upscaler, "off") && !g_upscaler_instance_skipped) {
        /* the core bits the physical device has, as its own 1.0 and 1.2 questions answered, and its 1.3 features
           asked here alone, with the switch on */
        VkPhysicalDeviceVulkan13Features q13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2 a13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &q13};
        vkGetPhysicalDeviceFeatures2(g_vk.phys, &a13);
        const u32 has = (q12.separateDepthStencilLayouts ? SNX_NEEDS_CORE_SEPARATE_DEPTH_STENCIL : 0) |
                        (q12.bufferDeviceAddress ? SNX_NEEDS_CORE_BUFFER_DEVICE_ADDRESS : 0) |
                        (f2.features.shaderStorageImageWriteWithoutFormat ? SNX_NEEDS_CORE_STORAGE_WRITE_WITHOUT_FORMAT
                                                                          : 0) |
                        (q12.shaderInt8 ? SNX_NEEDS_CORE_SHADER_INT8 : 0) |
                        (q12.scalarBlockLayout ? SNX_NEEDS_CORE_SCALAR_BLOCK_LAYOUT : 0) |
                        (q13.shaderIntegerDotProduct ? SNX_NEEDS_CORE_INTEGER_DOT_PRODUCT : 0);
        accepted = vk_upscaler_device_ask(upscaler, g_vk.instance, g_vk.phys, vkGetInstanceProcAddr, has, &ask) &&
                   vk_upscaler_device_names(&ask, ext, &with_count, room);
    }
    /* the host's structures in front of the game's chain: the derivatives', then the mutable descriptor type's */
    void* head = chain;
    if (accepted && ask.mutable_have) {
        ask.mutable_desc.pNext = head;
        head = &ask.mutable_desc;
    }
    if (accepted && ask.have) {
        ask.derivatives.pNext = head;
        head = &ask.derivatives;
    }
    /* A core bit the adapter needs goes into the game's OWN 1.0, 1.2 or 1.3 structure, for the creation with the
       additions only: the game's own value is kept and put back before a creation without them. */
    const VkBool32 own_separate = f12.separateDepthStencilLayouts, own_address = f12.bufferDeviceAddress;
    const VkBool32 own_storage = g_vk.feat.shaderStorageImageWriteWithoutFormat, own_int8 = f12.shaderInt8,
                   own_dot = f13.shaderIntegerDotProduct, own_scalar = f12.scalarBlockLayout;
    const u32 bits = accepted ? ask.core : 0;
    f12.separateDepthStencilLayouts =
        (VkBool32)snx_needs_core_bit(own_separate != 0, accepted, bits, SNX_NEEDS_CORE_SEPARATE_DEPTH_STENCIL);
    f12.bufferDeviceAddress =
        (VkBool32)snx_needs_core_bit(own_address != 0, accepted, bits, SNX_NEEDS_CORE_BUFFER_DEVICE_ADDRESS);
    g_vk.feat.shaderStorageImageWriteWithoutFormat =
        (VkBool32)snx_needs_core_bit(own_storage != 0, accepted, bits, SNX_NEEDS_CORE_STORAGE_WRITE_WITHOUT_FORMAT);
    f12.shaderInt8 = (VkBool32)snx_needs_core_bit(own_int8 != 0, accepted, bits, SNX_NEEDS_CORE_SHADER_INT8);
    f12.scalarBlockLayout =
        (VkBool32)snx_needs_core_bit(own_scalar != 0, accepted, bits, SNX_NEEDS_CORE_SCALAR_BLOCK_LAYOUT);
    f13.shaderIntegerDotProduct =
        (VkBool32)snx_needs_core_bit(own_dot != 0, accepted, bits, SNX_NEEDS_CORE_INTEGER_DOT_PRODUCT);
    const SnxNeedsPlan plan = snx_needs_plan(next, chain, accepted, with_count, head);
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                              .pNext = plan.head,
                              .queueCreateInfoCount = nq,
                              .pQueueCreateInfos = qci,
                              .enabledExtensionCount = plan.count,
                              .ppEnabledExtensionNames = ext,
                              .pEnabledFeatures = &g_vk.feat};
    int made_with = 0;
    if (plan.augmented) {
        const VkResult with = vkCreateDevice(g_vk.phys, &dci, NULL, &g_vk.dev);
        made_with = with == VK_SUCCESS;
        if (!made_with) vk_upscaler_device_failed(&ask, (int)with);
    }
    if (!made_with) {
        /* as without the switch: the game's own count and chain head, and no name of an adapter behind them */
        for (u32 i = next; i < room; i++) ext[i] = NULL;
        f12.separateDepthStencilLayouts = own_separate;
        f12.bufferDeviceAddress = own_address;
        g_vk.feat.shaderStorageImageWriteWithoutFormat = own_storage;
        f12.shaderInt8 = own_int8;
        f12.scalarBlockLayout = own_scalar;
        f13.shaderIntegerDotProduct = own_dot;
        dci.pNext = chain;
        dci.enabledExtensionCount = next;
        if (!VK_OK(vkCreateDevice(g_vk.phys, &dci, NULL, &g_vk.dev))) return 0;
    } else {
        next = plan.count;
        vk_upscaler_device_made(&ask);
    }
    g_vk.gfx_queues = second ? 2 : 1;
    g_vk.dev_ext_n = next;
    g_vk.feat11 = f11;
    g_vk.feat12 = f12;
    g_vk.feat13 = f13;
    g_vk.feat11.pNext = &g_vk.feat12;
    g_vk.feat12.pNext = &g_vk.feat13;
    g_vk.feat13.pNext = NULL;
    g_vk.feat2 = (VkPhysicalDeviceFeatures2){
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &g_vk.feat11, .features = g_vk.feat};
    volkLoadDevice(g_vk.dev);
    pm_lock_announce(&g_vklock, "vulkan"); /* the device's calls, every thread's */
    vkGetDeviceQueue(g_vk.dev, g_vk.gfx_family, 0, &g_vk.gfx);
    vkGetDeviceQueue(g_vk.dev, g_vk.compute_family, second ? 1 : 0, &g_vk.compute);
    VmaVulkanFunctions vf = {.vkGetInstanceProcAddr = vkGetInstanceProcAddr,
                             .vkGetDeviceProcAddr = vkGetDeviceProcAddr};
    vk_mem_init(sparse_queue);
    /* VMA's blocks are 256 MiB at most already, and kept within a smaller cap */
    VmaAllocatorCreateInfo vai = {.physicalDevice = g_vk.phys,
                                  .device = g_vk.dev,
                                  .instance = g_vk.instance,
                                  .preferredLargeHeapBlockSize = g_vk.alloc_cap < (256ull << 20) ? g_vk.alloc_cap : 0,
                                  .vulkanApiVersion = VK_API_VERSION_1_3,
                                  .pVulkanFunctions = &vf,
                                  .flags = has_budget ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0};
    if (!VK_OK(vmaCreateAllocator(&vai, &g_vk.vma))) return 0;
    LOG("vulkan: %s, Vulkan %u.%u.%u, driver %08x, graphics queue family %u, compute %u%s\n", g_vk.props.deviceName,
        VK_API_VERSION_MAJOR(g_vk.props.apiVersion), VK_API_VERSION_MINOR(g_vk.props.apiVersion),
        VK_API_VERSION_PATCH(g_vk.props.apiVersion), g_vk.props.driverVersion, g_vk.gfx_family, g_vk.compute_family,
        g_vk.compute_family != g_vk.gfx_family ? " (separate family)"
        : second                               ? " (a second queue)"
                                               : " (the graphics queue)");
    if (g_vk.has_feedback)
        LOG("vulkan: draws sample the color targets they render to in place (attachment feedback loops, %s, %s)\n",
            g_vk.has_feedback_dynamic ? "enabled by dynamic state" : "enabled per pipeline",
            g_vk.has_local_read ? "ordered by barriers within the pass" : "ordered by beginning the pass again");
    else
        LOG("vulkan: draws that sample a color target they render to read a copy of it (no attachment feedback "
            "loops)\n");
    return 1;
}

/* the swapchain destroyed. Its images' semaphores: a present may still wait on one after the device is idle (the
   presentation engine isn't covered by vkDeviceWaitIdle), so they go a swapchain later, when those presents are long
   done */
static void swapchain_retire(void) {
    static VkSemaphore retired[VK_SC_MAX];
    static u32 nretired;
    for (u32 i = 0; i < nretired; i++) vkDestroySemaphore(g_vk.dev, retired[i], NULL);
    nretired = 0;
    for (u32 i = 0; i < g_vk.sc_count; i++) retired[nretired++] = g_vk.sc_done[i];
    vk_imgui_swapchain_gone();
    vk_ui_swapchain_gone();
    vkDestroySwapchainKHR(g_vk.dev, g_vk.swapchain, NULL);
    g_vk.swapchain = VK_NULL_HANDLE;
    g_vk.sc_count = 0;
}

/* the window's surface made anew, its swapchain to follow: Android destroys a window's surface while the app is in
   the background, and the Vulkan surface on it is lost for good */
int vk_surface_recreate(void) {
    vk_rec_sync(); /* the device wait covers only what was submitted */
    vkDeviceWaitIdle(g_vk.dev);
    if (g_vk.swapchain) swapchain_retire();
    vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, NULL);
    g_vk.surface = VK_NULL_HANDLE;
    if (backend_vk_surface(g_vk.instance, &g_vk.surface)) {
        VkBool32 present = VK_FALSE; /* the queue chosen for the old surface, asked again for the new one */
        if (vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.phys, g_vk.gfx_family, g_vk.surface, &present) == VK_SUCCESS &&
            present)
            return 1;
        WARN_LIMIT(4, "vulkan: the window's new surface can't be presented to from the graphics queue\n");
        return 0;
    }
    WARN_LIMIT(4, "vulkan: the window's surface could not be made again\n");
    return 0;
}

int vk_window_release(void) {
    int waited = 0;
    /* a thread that holds the renderer and doesn't let go (stuck on a lost device) must not keep the error unseen */
    while (!vk_trylock()) {
        if (++waited == 200) return 0;
        plat_sleep_ns(10000000);
    }
    vk_rec_sync();
    vkDeviceWaitIdle(g_vk.dev); /* a lost device answers at once */
    if (g_vk.swapchain) swapchain_retire();
    if (g_vk.surface) vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, NULL);
    g_vk.surface = VK_NULL_HANDLE;
    /* every hold of this thread's at once: it won't return to the callers that took them */
    t_vkdepth = 0;
    vk_let_go();
    return 1;
}

int vk_swapchain_create(int srgb) {
    if (g_opt_headless) return 0; /* no WSI calls, even on a resize/recreate path */
    VkSurfaceCapabilitiesKHR caps;
    VkResult cr = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.phys, g_vk.surface, &caps);
    if (cr != VK_SUCCESS) { /* asked again on each present while it fails: said a few times */
        WARN_LIMIT(4, "vulkan: the window's surface could not be queried: %s (%d)\n", snx_vk_result_str(cr), (int)cr);
        if (cr == VK_ERROR_SURFACE_LOST_KHR) g_vk.sc_lost = 1;
        return 0;
    }
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        WARN("vulkan: the window's surface can't be drawn to by copies, which presenting needs\n");
        return 0;
    }
    int ww, wh; /* what presents compare against, whatever the surface makes of it */
    backend_window_size(&ww, &wh);
    /* Wayland: the swapchain decides, so the window's size */
    VkExtent2D ext = snx_vk_swap_extent(&caps, (VkExtent2D){ww > 0 ? (u32)ww : 0, wh > 0 ? (u32)wh : 0});
    if (!ext.width || !ext.height) return 0;

    /* 8-bit, in the encoding of the frames presented: a blit from an sRGB target to a UNORM image decodes the bytes,
       where the console's display shows them as they are */
    static const VkFormat srgb_formats[] = {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB};
    static const VkFormat unorm_formats[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
    VkSurfaceFormatKHR fmt;
    if (!(srgb && snx_vk_surface_format(g_vk.phys, g_vk.surface, srgb_formats, 2, &fmt)))
        snx_vk_surface_format(g_vk.phys, g_vk.surface, unorm_formats, 2, &fmt);
    if (srgb && fmt.format != VK_FORMAT_B8G8R8A8_SRGB && fmt.format != VK_FORMAT_R8G8B8A8_SRGB) {
        LOG_LIMIT(1, "vulkan: the window has no sRGB format: frames in sRGB show darker\n");
    }

    /* vsync 1: FIFO, which every device has. 2: mailbox, else FIFO. 0: immediate, else mailbox, else FIFO. Read once: the
       main thread's .ini reload writes it */
    int vsync = __atomic_load_n(&g_settings.vsync, __ATOMIC_RELAXED);
    if (vsync < 0 || vsync > 2) vsync = 1; /* the .ini keeps it within 0 to 2 (options.c) */
    u32 nm = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, g_vk.surface, &nm, NULL);
    VkPresentModeKHR* ms = calloc(nm ? nm : 1, sizeof *ms);
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, g_vk.surface, &nm, ms);
    const VkPresentModeKHR wanted[3][2] = {{VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR},
                                           {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_FIFO_KHR},
                                           {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_FIFO_KHR}};
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    for (int w = 2; w-- > 0;) { /* the second choice first, so that the first one overrides it */
        for (u32 i = 0; i < nm; i++)
            if (ms[i] == wanted[vsync][w]) mode = ms[i];
    }
    free(ms);

    /* an image for each frame in flight beyond what the driver keeps: a frame's present waits in the recording ring
       (vk_rec_present) while the next frame acquires, which takes no wait, so with one image fewer it found none */
    u32 count = snx_vk_swap_image_count(&caps, VK_FRAMES, VK_SC_MAX);
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & alpha)) /* the lowest one it has */
        alpha = (VkCompositeAlphaFlagBitsKHR)(caps.supportedCompositeAlpha & -caps.supportedCompositeAlpha);
    /* frames are drawn upright: a display held other than its own way (a phone held wide) has its compositor turn
       them, where its current transform would say they come turned already */
    VkSurfaceTransformFlagBitsKHR transform = caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                  ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                  : caps.currentTransform;
    VkSwapchainKHR old = g_vk.swapchain;
    if (old) {
        vk_rec_sync();
        vkDeviceWaitIdle(g_vk.dev);
    }
    vk_rec_present_result(); /* the old swapchain's presents, all made (a retire drained the ring), say nothing of it */
    VkSwapchainCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
                                   .surface = g_vk.surface,
                                   .minImageCount = count,
                                   .imageFormat = fmt.format,
                                   .imageColorSpace = fmt.colorSpace,
                                   .imageExtent = ext,
                                   .imageArrayLayers = 1,
                                   .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                   .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                   .preTransform = transform,
                                   .compositeAlpha = alpha,
                                   .presentMode = mode,
                                   .clipped = VK_TRUE,
                                   .oldSwapchain = old};
    /* old is retired by the create, made or not: on any failure it goes too, and the next present starts anew */
    VkSwapchainKHR sc;
    VkSemaphore done[VK_SC_MAX];
    u32 nimg = 0, ndone = 0;
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    cr = vkCreateSwapchainKHR(g_vk.dev, &ci, NULL, &sc);
    if (cr != VK_SUCCESS) { /* tried again on each present while it fails: said a few times */
        WARN_LIMIT(4, "vulkan: the swapchain could not be made: %s (%d)\n", snx_vk_result_str(cr), (int)cr);
        if (cr == VK_ERROR_SURFACE_LOST_KHR) g_vk.sc_lost = 1;
        if (old) swapchain_retire();
        return 0;
    }
    vkGetSwapchainImagesKHR(g_vk.dev, sc, &nimg, NULL);
    if (nimg > VK_SC_MAX) WARN("vulkan: the swapchain has %u images, more than the %d taken\n", nimg, VK_SC_MAX);
    while (nimg <= VK_SC_MAX && ndone < nimg && VK_OK(vkCreateSemaphore(g_vk.dev, &si, NULL, &done[ndone]))) ndone++;
    if (nimg > VK_SC_MAX || ndone < nimg) {
        while (ndone) vkDestroySemaphore(g_vk.dev, done[--ndone], NULL);
        vkDestroySwapchainKHR(g_vk.dev, sc, NULL);
        if (old) swapchain_retire();
        return 0;
    }
    if (old) swapchain_retire();
    g_vk.swapchain = sc;
    g_vk.sc_extent = ext;
    g_vk.sc_win_w = ww;
    g_vk.sc_win_h = wh;
    g_vk.sc_srgb = fmt.format == VK_FORMAT_B8G8R8A8_SRGB || fmt.format == VK_FORMAT_R8G8B8A8_SRGB;
    g_vk.sc_format = fmt.format;
    g_vk.sc_composite_alpha = alpha;
    g_vk.sc_turned = transform != caps.currentTransform;
    g_vk.sc_vsync = vsync;
    g_vk.sc_count = nimg;
    vkGetSwapchainImagesKHR(g_vk.dev, sc, &g_vk.sc_count, g_vk.sc_images);
    memcpy(g_vk.sc_done, done, sizeof done[0] * nimg);
    LOG("vulkan: swapchain %ux%u, %u images%s, %s\n", ext.width, ext.height, g_vk.sc_count,
        g_vk.sc_srgb ? ", sRGB" : "",
        mode == VK_PRESENT_MODE_MAILBOX_KHR     ? "mailbox"
        : mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate"
                                                : "fifo");
    return 1;
}

int vk_init(void) {
    gpu_lock_mine = vk_lock_mine;
    pm_init(&g_vklock);
    pm_init(&g_vkhand);
    pc_init(&g_vkhand_c);
    if (g_opt_headless) {
        /* Load libvulkan/vulkan-1 directly, or the driver the program's folders carry (an Apple app's MoltenVK): no SDL
           video driver or headless-surface extension is needed. */
        void* own = backend_vk_driver();
        if (own) volkInitializeCustom((PFN_vkGetInstanceProcAddr)own);
        else if (!VK_OK(volkInitialize())) return 0;
    } else {
        PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)backend_vk_loader();
        if (!gipa) {
            WARN("vulkan: no Vulkan loader (is a Vulkan driver installed?)\n");
            return 0;
        }
        volkInitializeCustom(gipa);
    }
    vk_renderdoc_load(); /* its capture layer is enabled when the instance is created */
    if (!create_instance()) return 0;
    if (!g_opt_headless && !backend_vk_surface(g_vk.instance, &g_vk.surface)) {
        WARN("vulkan: the window backend could not create a surface\n");
        return 0;
    }
    if (!create_device()) return 0;
    return g_opt_headless ? 1 : vk_swapchain_create(0);
}

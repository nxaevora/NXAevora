/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "common/gpu/vk/vk_common.h"
#include <stdlib.h>
#include <string.h>

const char* snx_vk_result_str(VkResult r) {
    switch (r) {
        case VK_SUCCESS: return "VK_SUCCESS";
        case VK_NOT_READY: return "VK_NOT_READY";
        case VK_TIMEOUT: return "VK_TIMEOUT";
        case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
        case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
        case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
        case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
        case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
        case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
        case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
        case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
        case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
        case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
        case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
        default: return "VkResult";
    }
}

bool snx_vk_has_instance_extension(const char* name) {
    uint32_t n = 0;
    if (vkEnumerateInstanceExtensionProperties(NULL, &n, NULL) != VK_SUCCESS || !n) return false;
    VkExtensionProperties* e = calloc(n, sizeof *e);
    if (!e) return false;
    bool found = false;
    if (vkEnumerateInstanceExtensionProperties(NULL, &n, e) >= 0)
        for (uint32_t i = 0; i < n && !found; i++) found = !strcmp(e[i].extensionName, name);
    free(e);
    return found;
}

int snx_vk_layer_search(const char* name, VkResult* result) {
    VkLayerProperties* list = NULL;
    uint32_t n = 0;
    VkResult r = VK_INCOMPLETE;
    int found = 0, why = SNX_VK_LAYER_PART;
    /* as snx_vk_layer_extension: an incomplete list is asked again, three times at most */
    for (int tries = 0; tries < 3 && r == VK_INCOMPLETE; tries++) {
        free(list);
        list = NULL;
        n = 0;
        r = vkEnumerateInstanceLayerProperties(&n, NULL);
        if (r < 0) {
            why = SNX_VK_LAYER_COUNT_FAILED;
            break;
        }
        list = calloc(n ? n : 1, sizeof *list);
        if (!list) { /* the list's call is not made: r stays the count's result, and why says what happened */
            why = SNX_VK_LAYER_NO_MEMORY;
            break;
        }
        r = vkEnumerateInstanceLayerProperties(&n, list);
        if (r < 0) {
            why = SNX_VK_LAYER_LIST_FAILED;
            break;
        }
        for (uint32_t i = 0; i < n; i++) found |= !strcmp(list[i].layerName, name);
        if (found || r == VK_SUCCESS) break;
    }
    free(list);
    *result = r;
    if (found) return SNX_VK_LAYER_HAS;
    return r == VK_SUCCESS && why != SNX_VK_LAYER_NO_MEMORY ? SNX_VK_LAYER_LACKS : why;
}
int snx_vk_layer_extension(const char* layer, const char* name, VkResult* result) {
    VkExtensionProperties* list = NULL;
    uint32_t n = 0;
    VkResult r = VK_INCOMPLETE;
    int found = 0, why = SNX_VK_LAYER_PART;
    /* the count can change between the two calls: an incomplete list is asked again, three times at most */
    for (int tries = 0; tries < 3 && r == VK_INCOMPLETE; tries++) {
        free(list);
        list = NULL;
        n = 0;
        r = vkEnumerateInstanceExtensionProperties(layer, &n, NULL);
        if (r < 0) {
            why = SNX_VK_LAYER_COUNT_FAILED;
            break;
        }
        list = calloc(n ? n : 1, sizeof *list);
        if (!list) { /* the list's call is not made: r stays the count's result, and why says what happened */
            why = SNX_VK_LAYER_NO_MEMORY;
            break;
        }
        r = vkEnumerateInstanceExtensionProperties(layer, &n, list);
        if (r < 0) {
            why = SNX_VK_LAYER_LIST_FAILED;
            break;
        }
        for (uint32_t i = 0; i < n; i++) found |= !strcmp(list[i].extensionName, name);
        if (found || r == VK_SUCCESS) break;
    }
    free(list);
    *result = r;
    if (found) return SNX_VK_LAYER_HAS;
    return r == VK_SUCCESS && why != SNX_VK_LAYER_NO_MEMORY ? SNX_VK_LAYER_LACKS : why;
}
VkResult snx_vk_instance_create(const SnxVkInstanceInfo* info, SnxVkInstance* out) {
    *out = (SnxVkInstance){0};
    /* the window's, then debug utils, the validation features, the layer's settings and portability enumeration */
    const char** ext = calloc((size_t)info->extension_count + 4, sizeof *ext);
    if (!ext) return VK_ERROR_OUT_OF_HOST_MEMORY;
    uint32_t next = 0;
    bool asked = false; /* the window system may ask for portability enumeration itself */
    for (uint32_t i = 0; i < info->extension_count; i++) {
        ext[next++] = info->extensions[i];
        asked |= !strcmp(info->extensions[i], VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    }
    const char* layers[1];
    uint32_t nlayers = 0;
    /* One look at the loader's list decides, and its answer is kept: a list that failed, or that stayed
       incomplete without the layer, is not a layer that is not installed. */
    if (info->validation)
        out->validation_why = snx_vk_layer_search("VK_LAYER_KHRONOS_validation", &out->validation_result);
    if (info->validation && out->validation_why == SNX_VK_LAYER_HAS) {
        layers[nlayers++] = "VK_LAYER_KHRONOS_validation";
        ext[next++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        out->validation = true;
    }
    /* The synchronisation checks are a feature of the layer, asked for through an extension the layer itself
       lists. Found in the list, also in a part of it, is found. Not found in a list that stays incomplete is
       not resolved: that, a list that cannot be read and a whole list without it ask for nothing. */
    const VkValidationFeatureEnableEXT enables[1] = {VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT};
    VkValidationFeaturesEXT checks = {.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT,
                                      .enabledValidationFeatureCount = 1,
                                      .pEnabledValidationFeatures = enables};
    const void* chain = NULL;
    if (out->validation && info->synchronization) {
        out->synchronization_why = snx_vk_layer_extension("VK_LAYER_KHRONOS_validation",
                                                          VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME,
                                                          &out->synchronization_result);
        out->synchronization = out->synchronization_why == SNX_VK_LAYER_HAS;
        if (out->synchronization) ext[next++] = VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME;
    }
    /* By its default the layer stops reporting a rule after ten repeats. Asked off through the layer's own
       settings, with the same care: only when the layer lists the extension for them. */
#ifdef VK_EXT_layer_settings
    const VkBool32 limit = VK_FALSE;
    const VkLayerSettingEXT setting = {"VK_LAYER_KHRONOS_validation", "enable_message_limit",
                                       VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &limit};
    const VkLayerSettingsCreateInfoEXT settings = {
        .sType = VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT, .settingCount = 1, .pSettings = &setting};
    out->limit_built = true;
    if (out->validation && info->message_limit_off) {
        out->limit_why = snx_vk_layer_extension("VK_LAYER_KHRONOS_validation", VK_EXT_LAYER_SETTINGS_EXTENSION_NAME,
                                                &out->limit_result);
        out->limit_asked = out->limit_why == SNX_VK_LAYER_HAS;
        if (out->limit_asked) {
            ext[next++] = VK_EXT_LAYER_SETTINGS_EXTENSION_NAME;
            chain = &settings;
        }
    }
#endif
    /* The two nodes go into the chain together: the checks' in front of the settings', neither in place of the
       other. */
    if (out->synchronization) {
        checks.pNext = chain;
        chain = &checks;
    }
    out->portability = asked;
    if (info->portability && !asked && snx_vk_has_instance_extension(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        ext[next++] = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
        out->portability = true;
    }
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                             .pApplicationName = info->app_name,
                             .pEngineName = "ScarletNX",
                             .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                               .pNext = chain,
                               .flags = out->portability ? VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR : 0,
                               .pApplicationInfo = &app,
                               .enabledLayerCount = nlayers,
                               .ppEnabledLayerNames = nlayers ? layers : NULL,
                               .enabledExtensionCount = next,
                               .ppEnabledExtensionNames = next ? ext : NULL};
    VkResult r = vkCreateInstance(&ci, NULL, &out->instance);
    free(ext);
    if (r != VK_SUCCESS) {
        *out = (SnxVkInstance){0};
        return r;
    }
    volkLoadInstance(out->instance);
    if (out->validation && info->debug) {
        VkDebugUtilsMessengerCreateInfoEXT di = {.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
                                                 .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                                                    VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
                                                 .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                                                                VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                                                VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
                                                 .pfnUserCallback = info->debug};
        r = vkCreateDebugUtilsMessengerEXT(out->instance, &di, NULL, &out->messenger);
        out->messenger_asked = true;
        out->messenger_result = r;
        if (r != VK_SUCCESS) out->messenger = VK_NULL_HANDLE; /* the instance stands without it */
    }
    return VK_SUCCESS;
}

bool snx_vk_device_extensions(VkPhysicalDevice phys, SnxVkExtensions* out) {
    *out = (SnxVkExtensions){0};
    uint32_t n = 0;
    if (vkEnumerateDeviceExtensionProperties(phys, NULL, &n, NULL) != VK_SUCCESS || !n) return false;
    out->list = calloc(n, sizeof *out->list);
    if (!out->list) return false;
    if (vkEnumerateDeviceExtensionProperties(phys, NULL, &n, out->list) < 0) {
        snx_vk_extensions_free(out);
        return false;
    }
    out->count = n;
    return true;
}
bool snx_vk_extensions_has(const SnxVkExtensions* extensions, const char* name) {
    for (uint32_t i = 0; i < extensions->count; ++i)
        if (!strcmp(extensions->list[i].extensionName, name)) return true;
    return false;
}
void snx_vk_extensions_free(SnxVkExtensions* extensions) {
    free(extensions->list);
    *extensions = (SnxVkExtensions){0};
}

VkQueueFamilyProperties* snx_vk_queue_families(VkPhysicalDevice phys, uint32_t* count) {
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &n, NULL);
    VkQueueFamilyProperties* q = n ? calloc(n, sizeof *q) : NULL;
    if (q) vkGetPhysicalDeviceQueueFamilyProperties(phys, &n, q);
    *count = q ? n : 0;
    return q;
}
uint32_t snx_vk_queue_family(VkPhysicalDevice phys, VkQueueFlags flags, VkSurfaceKHR surface, uint32_t first) {
    uint32_t n = 0;
    VkQueueFamilyProperties* q = snx_vk_queue_families(phys, &n);
    uint32_t found = UINT32_MAX;
    for (uint32_t f = first; f < n && found == UINT32_MAX; ++f) {
        VkBool32 present = VK_TRUE; /* a query that fails is no support */
        if (surface && vkGetPhysicalDeviceSurfaceSupportKHR(phys, f, surface, &present) != VK_SUCCESS)
            present = VK_FALSE;
        if ((q[f].queueFlags & flags) == flags && present) found = f;
    }
    free(q);
    return found;
}

/* the instance's physical devices, *count of them (calloc'd, NULL for none) */
static VkPhysicalDevice* physical_devices(VkInstance instance, uint32_t* count) {
    uint32_t n = 0;
    *count = 0;
    if (vkEnumeratePhysicalDevices(instance, &n, NULL) != VK_SUCCESS || !n) return NULL;
    VkPhysicalDevice* devices = calloc(n, sizeof *devices);
    if (devices && vkEnumeratePhysicalDevices(instance, &n, devices) >= 0) {
        *count = n;
        return devices;
    }
    free(devices);
    return NULL;
}
VkPhysicalDevice snx_vk_best_device(VkInstance instance, uint32_t api_version, SnxVkScore score, void* user) {
    uint32_t count = 0;
    VkPhysicalDevice* devices = physical_devices(instance, &count);
    VkPhysicalDevice best = VK_NULL_HANDLE;
    int best_score = -1;
    for (uint32_t i = 0; i < count; ++i) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(devices[i], &p);
        if (p.apiVersion < api_version) continue;
        int s = score(devices[i], &p, user);
        if (s > best_score) {
            best_score = s;
            best = devices[i];
        }
    }
    free(devices);
    return best;
}

void* snx_vk_chain(void* const* links, size_t count) {
    void* head = NULL;
    /* from the last one back, each pointing at the one after it: pNext is written as bytes at its offset, which every
       Vulkan structure shares with VkBaseOutStructure, so no structure is accessed as another type */
    for (size_t i = count; i-- > 0;) {
        if (!links[i]) continue;
        memcpy((unsigned char*)links[i] + offsetof(VkBaseOutStructure, pNext), &head, sizeof head);
        head = links[i];
    }
    return head;
}

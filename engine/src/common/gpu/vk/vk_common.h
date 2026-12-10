/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_COMMON_VK_COMMON_H
#define SNX_COMMON_VK_COMMON_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <volk.h>
/* What the Vulkan frontend (the Switch's src/nx/gpu/vk) shares of setting up a device: the instance, the extension
   and layer queries, the choice of a physical device and queue family, pNext chains and the names of
   results. The frontend keeps its own feature lists, queues and resources. The calls go through volk, whose loader
   the frontend initialized. */

/* VkResult's name ("VkResult" for one it doesn't name) */
const char* snx_vk_result_str(VkResult r);

/* the instance has the extension (of the loader or its implicit layers) */
bool snx_vk_has_instance_extension(const char* name);

/* An instance of Vulkan 1.3, volk loaded for it. extensions are the window's (SDL's or a backend's). validation adds
   VK_LAYER_KHRONOS_validation with VK_EXT_debug_utils when it is installed, and a messenger of warnings and errors
   to debug when that is given; portability enumerates portability drivers when the loader can */
typedef struct {
    const char* app_name;
    const char* const* extensions;
    uint32_t extension_count;
    bool validation, portability;
    /* with validation: the layer's synchronisation checks too, where the layer lists the extension for them */
    bool synchronization;
    /* with validation: the layer's limit of repeated messages asked off, where the layer lists its settings */
    bool message_limit_off;
    PFN_vkDebugUtilsMessengerCallbackEXT debug;
} SnxVkInstanceInfo;
typedef struct {
    VkInstance instance;
    VkDebugUtilsMessengerEXT messenger;
    bool validation;  /* the layer is on: false when it was asked for and was not found */
    /* when it was asked for and is not on, why: SNX_VK_LAYER_* of the loader's list, and the last call's result.
       Only "the whole list does not hold it" means that it is not installed. */
    int validation_why;
    VkResult validation_result;
    bool portability; /* VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR */
    /* the synchronisation checks were asked for and the instance was made with them. What the layer then does
       cannot be read back. When they were wanted and not asked for, why: SNX_VK_LAYER_* below, and the result
       of the call that failed. */
    bool synchronization;
    int synchronization_why;
    VkResult synchronization_result;
    /* The layer's limit of repeated messages was asked off (enable_message_limit = false) and the instance was
       made with that. Asked, not confirmed: a setting cannot be read back. When it was wanted and not asked:
       SNX_VK_LAYER_* of the layer's list for its settings' extension with the last call's result, or
       limit_built false when the headers this was built with do not have the extension. */
    bool limit_asked, limit_built;
    int limit_why;
    VkResult limit_result;
    bool messenger_asked;      /* a messenger was to be made: the layer is on and a callback was given */
    VkResult messenger_result; /* what making it gave: the messenger is there only with VK_SUCCESS */
} SnxVkInstance;
/* How a layer's own list of instance extensions answered for one name: it is in the list (also in a part of
   it), the list was read whole and does not hold it, the list stayed incomplete after three tries so that its
   absence is not known, or a call failed (the count's, the list's, or no memory for the list). */
enum { SNX_VK_LAYER_HAS, SNX_VK_LAYER_LACKS, SNX_VK_LAYER_PART, SNX_VK_LAYER_COUNT_FAILED, SNX_VK_LAYER_LIST_FAILED,
       SNX_VK_LAYER_NO_MEMORY };
int snx_vk_layer_extension(const char* layer, const char* name, VkResult* result);
/* the same answers for a layer's own name in the loader's list of layers */
int snx_vk_layer_search(const char* name, VkResult* result);
VkResult snx_vk_instance_create(const SnxVkInstanceInfo* info, SnxVkInstance* out);

/* a physical device's extensions, queried once and asked for by name */
typedef struct {
    VkExtensionProperties* list;
    uint32_t count;
} SnxVkExtensions;
bool snx_vk_device_extensions(VkPhysicalDevice phys, SnxVkExtensions* out);
bool snx_vk_extensions_has(const SnxVkExtensions* extensions, const char* name);
void snx_vk_extensions_free(SnxVkExtensions* extensions);

/* a physical device's queue families, *count of them (calloc'd, NULL when it has none or memory ran out) */
VkQueueFamilyProperties* snx_vk_queue_families(VkPhysicalDevice phys, uint32_t* count);
/* the first queue family from first on with every flag of flags that presents to surface (any, when surface is
   VK_NULL_HANDLE); UINT32_MAX for none */
uint32_t snx_vk_queue_family(VkPhysicalDevice phys, VkQueueFlags flags, VkSurfaceKHR surface, uint32_t first);

/* The device of api_version or newer that score rates highest, the first of equal ones; a negative score rejects it.
   VK_NULL_HANDLE when none is left */
typedef int (*SnxVkScore)(VkPhysicalDevice phys, const VkPhysicalDeviceProperties* properties, void* user);
VkPhysicalDevice snx_vk_best_device(VkInstance instance, uint32_t api_version, SnxVkScore score, void* user);

/* Links the structures of links that are not NULL (each a Vulkan structure with sType and pNext) into one pNext chain
   in their order, the last one ending it. The first, NULL when there is none */
void* snx_vk_chain(void* const* links, size_t count);
#endif

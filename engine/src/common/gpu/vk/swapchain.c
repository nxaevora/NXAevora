/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "common/gpu/vk/swapchain.h"
#include <stdlib.h>

bool snx_vk_surface_format(VkPhysicalDevice phys, VkSurfaceKHR surface, const VkFormat* wanted, uint32_t count,
                           VkSurfaceFormatKHR* out) {
    *out = (VkSurfaceFormatKHR){0};
    uint32_t n = 0;
    if (vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &n, NULL) != VK_SUCCESS || !n) return false;
    VkSurfaceFormatKHR* formats = calloc(n, sizeof *formats);
    if (!formats) return false;
    bool found = false;
    if (vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &n, formats) >= 0 && n) {
        *out = formats[0];
        for (uint32_t i = 0; i < n && !found; ++i)
            for (uint32_t w = 0; w < count && !found; ++w)
                if (formats[i].format == wanted[w] && formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                    *out = formats[i];
                    found = true;
                }
    }
    free(formats);
    return found;
}

VkExtent2D snx_vk_swap_extent(const VkSurfaceCapabilitiesKHR* caps, VkExtent2D window) {
    VkExtent2D e = caps->currentExtent.width == UINT32_MAX ? window : caps->currentExtent;
    if (e.width < caps->minImageExtent.width) e.width = caps->minImageExtent.width;
    if (e.height < caps->minImageExtent.height) e.height = caps->minImageExtent.height;
    if (e.width > caps->maxImageExtent.width) e.width = caps->maxImageExtent.width;
    if (e.height > caps->maxImageExtent.height) e.height = caps->maxImageExtent.height;
    return e;
}

uint32_t snx_vk_swap_image_count(const VkSurfaceCapabilitiesKHR* caps, uint32_t extra, uint32_t most) {
    uint32_t count = caps->minImageCount + extra;
    if (caps->maxImageCount && count > caps->maxImageCount) count = caps->maxImageCount;
    /* never fewer than the surface takes, whatever most says */
    if (count > most) count = most > caps->minImageCount ? most : caps->minImageCount;
    return count;
}

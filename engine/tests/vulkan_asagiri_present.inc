/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* Stand in for the producer using a real transfer-source image and a binary semaphore. Free each
   producer image immediately after presentation, then read the retained pixels through the renderer. */
#include "nx/runtime/platform/plat.h"
#include "nx/gpu/vk/shot.h"
static int check_asagiri_present(void) {
    /* This short fixture can finish before the pipeline loader. Let its Vulkan calls complete
       before process teardown unloads the validation layer. */
    RendererPrepare progress;
    do {
        vk_pipeline_prepare(&progress);
        if (!progress.done) plat_yield();
    } while (!progress.done);
    enum { W = 32, H = 16 };
    const u32 messages = g_vk_validation_messages;
    const i32 crop[4] = {4, 2, 20, 10};
    u8 pixels[H][W][4], actual[H * W * 4];
    VkSemaphoreCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore ready;
    CHECK(vkCreateSemaphore(g_vk.dev, &sci, NULL, &ready) == VK_SUCCESS);
    for (u32 i = 0; i < 3; i++) {
        const u32 w = i == 2 ? W / 2 : W, h = i == 2 ? H / 2 : H;
        const u32 x0 = i == 1 ? 4 : 0, y0 = i == 1 ? 2 : 0;
        const u32 dw = i == 1 ? 16 : w, dh = i == 1 ? 8 : h;
        VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                                .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VkImage image;
        VmaAllocation mem;
        CHECK(vmaCreateImage(g_vk.vma, &ii, &ai, &image, &mem, NULL) == VK_SUCCESS);
        vk_lock();
        VkBuffer buffer;
        u64 offset;
        u8* data = vk_stage(w * h * 4, vk_stage_align(), &buffer, &offset);
        CHECK(data);
        for (u32 y = 0; y < h; y++) {
            for (u32 x = 0; x < w; x++) {
                pixels[y][x][0] = (u8)(i * 90 + x);
                pixels[y][x][1] = (u8)(y * 7);
                pixels[y][x][2] = (u8)(255 - x * 3);
                pixels[y][x][3] = 255;
            }
            memcpy(data + y * w * 4, pixels[y], w * 4);
        }
        VkCommandBuffer cb = vk_cmd();
        vk_barrier(cb, image, VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                   VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy region = {.bufferOffset = offset, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                    .imageExtent = {w, h, 1}};
        rec_CmdCopyBufferToImage(cb, buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        vk_barrier(cb, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        vk_submit(VK_NULL_HANDLE, 0, ready);
        vk_wait_submit(vk_last_submit()); /* frame_done */
        vk_unlock();

        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        CHECK(!vk_present_asagiri(image, ready, w, h, w, h, &layout, NULL));
        CHECK(layout == VK_IMAGE_LAYOUT_UNDEFINED);
        layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        CHECK(!vk_present_asagiri(image, ready, 0, h, w, h, &layout, NULL));
        CHECK(vk_present_asagiri(image, ready, w, h, w, h, &layout, i == 1 ? crop : NULL));
        CHECK(layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        vmaDestroyImage(g_vk.vma, image, mem);
        CHECK(g_renderer->thumbnail(actual, dw, dh) == 0);
        for (u32 y = 0; y < dh; y++) CHECK(!memcmp(actual + y * dw * 4, pixels[y + y0][x0], dw * 4));
        CHECK(g_renderer->screenshot(i == 1 ? getenv("SNX_TEST_ASAGIRI_SHOT") : NULL) == shot_hash(actual, dw, dh));
    }
    vkDestroySemaphore(g_vk.dev, ready, NULL);

    /* Unit P8A: 2-slot async present ring across 4 frames (including crop + resize) without deadlock or sync errors. */
    VkSemaphore async_sems[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkImage async_imgs[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VmaAllocation async_mems[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    for (u32 i = 0; i < 5; i++) {
        const u32 slot = i & 1u;
        if (async_imgs[slot]) {
            vk_present_asagiri_wait_slot(slot);
            vmaDestroyImage(g_vk.vma, async_imgs[slot], async_mems[slot]);
            vkDestroySemaphore(g_vk.dev, async_sems[slot], NULL);
            async_imgs[slot] = VK_NULL_HANDLE;
            async_mems[slot] = VK_NULL_HANDLE;
            async_sems[slot] = VK_NULL_HANDLE;
        }
        const u32 w = i == 3 ? W / 2 : W, h = i == 3 ? H / 2 : H;
        const u32 x0 = i == 1 ? 4 : 0, y0 = i == 1 ? 2 : 0;
        const u32 dw = i == 1 ? 16 : w, dh = i == 1 ? 8 : h;
        CHECK(vkCreateSemaphore(g_vk.dev, &sci, NULL, &async_sems[slot]) == VK_SUCCESS);
        VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                                .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        CHECK(vmaCreateImage(g_vk.vma, &ii, &ai, &async_imgs[slot], &async_mems[slot], NULL) == VK_SUCCESS);
        vk_lock();
        VkBuffer buffer;
        u64 offset;
        u8* data = vk_stage(w * h * 4, vk_stage_align(), &buffer, &offset);
        CHECK(data);
        for (u32 y = 0; y < h; y++) {
            for (u32 x = 0; x < w; x++) {
                pixels[y][x][0] = (u8)((i + 1) * 53 + x);
                pixels[y][x][1] = (u8)(y * 11 + i);
                pixels[y][x][2] = (u8)(200 - x * 2);
                pixels[y][x][3] = 255;
            }
            memcpy(data + y * w * 4, pixels[y], w * 4);
        }
        VkCommandBuffer cb = vk_cmd();
        vk_barrier(cb, async_imgs[slot], VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                   VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy region = {.bufferOffset = offset, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                    .imageExtent = {w, h, 1}};
        rec_CmdCopyBufferToImage(cb, buffer, async_imgs[slot], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        vk_barrier(cb, async_imgs[slot], VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                   VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                   VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        /* Submit without waiting on frame_done; vk_present_asagiri_async syncs on async_sems[slot]. */
        vk_submit(VK_NULL_HANDLE, 0, async_sems[slot]);
        vk_unlock();

        VkImageLayout layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        CHECK(vk_present_asagiri_async(slot, async_imgs[slot], async_sems[slot], w, h, w, h, &layout,
                                       i == 1 ? crop : NULL));
        CHECK(layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        /* On the last iteration, skip thumbnail() so no extra timeline submit masks a vk_submit_number() wait bug. */
        if (i < 4) {
            CHECK(g_renderer->thumbnail(actual, dw, dh) == 0);
            for (u32 y = 0; y < dh; y++) CHECK(!memcmp(actual + y * dw * 4, pixels[y + y0][x0], dw * 4));
        }
    }
    for (u32 slot = 0; slot < 2; slot++) {
        if (async_imgs[slot]) {
            vk_present_asagiri_wait_slot(slot);
            vmaDestroyImage(g_vk.vma, async_imgs[slot], async_mems[slot]);
            vkDestroySemaphore(g_vk.dev, async_sems[slot], NULL);
        }
    }
    g_renderer->reset();
    CHECK(g_renderer->thumbnail(actual, W, H) == -1);
    CHECK(g_renderer->screenshot(NULL) == SHOT_HASH_BASIS);
    g_renderer->idle();
    CHECK(!vk_rec_submit_failed() && g_vk_validation_messages == messages);
    puts("PASS Asagiri headless presentation (sync + 2-slot async ring), retained pixels, crop, resize and semaphores");
    return 0;
}

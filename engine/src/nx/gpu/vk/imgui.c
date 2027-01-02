/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* Dear ImGui's windows over the presented image (docs/records/ui/imgui-plan.md). ImGui's backend calls Vulkan directly, so the
   recording ring is drained first (vk_rec_sync, under vk_lock), and ImGui records into the frame's command buffer in
   order with the commands queued after it. A frame is drawn only while a window shows. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nx/gpu/vk/vk.h"
#include "nx/gpu/vk/engine_menu.h"
#include "nx/gpu/vk/engine_menu_about.h"
#include "nx/gpu/vk/engine_menu_game.h"
#include "nx/gpu/vk/imgui_glue.h"
#include "common/utilities/common.h"
#include "common/utilities/window_icon.h"
#include "nx/runtime/main.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/overlay.h"
#include "nx/runtime/platform/ui.h"
#include "nx/gpu/vk/imgui_input.h"
#include "nx/gpu/vk/menu_spv.h"
#include "nx/runtime/platform/plat.h"

enum { FONT_PX = 18, FONT_PATH_MAX = 1100 };
static const char LATIN_FONT[] = "fonts/Roboto-Variable.ttf";
static const char LATIN_MEDIUM_FONT[] = "fonts/Roboto-Medium.ttf";
static const char JAPANESE_FONT[] = "fonts/NotoSansJP-Regular.otf";
static const char ICON_FONT[] = "fonts/MaterialSymbolsRounded-Subset.ttf";
/* the copies compiled into the program (cmake/menu_fonts.cmake and cmake/shared_fonts.cmake) */
extern const unsigned char snx_font_latin[], snx_font_latin_medium[], snx_font_japanese[], snx_font_icons[];
extern const size_t snx_font_latin_size, snx_font_latin_medium_size, snx_font_japanese_size, snx_font_icons_size;

static u64 g_last_ns;
/* the box's texts are the sizes that ImguiKeyboard holds */
_Static_assert(IMGUI_KB_TEXT == OVERLAY_KB_TEXT, "the keyboard's line");
_Static_assert(sizeof(((ImguiKeyboard*)0)->header) == sizeof(((OverlayKeyboardView*)0)->header), "the keyboard's header");
_Static_assert(sizeof(((ImguiKeyboard*)0)->sub) == sizeof(((OverlayKeyboardView*)0)->sub), "the keyboard's sub text");
_Static_assert(sizeof(((ImguiKeyboard*)0)->guide) == sizeof(((OverlayKeyboardView*)0)->guide), "the keyboard's guide");
_Static_assert(sizeof(((ImguiKeyboard*)0)->ok) == sizeof(((OverlayKeyboardView*)0)->ok), "the keyboard's OK");
static int g_failed, g_hook_set; /* g_failed: the backend did not start or failed, not tried again until the swapchain is made again */
/* what the renderer's upscaler did for the next frame (imgui_frame_upscaler) */
static int g_frame_upscaler, g_frame_upscaler_quality;
static int g_frame_upscaler_in_w, g_frame_upscaler_in_h, g_frame_upscaler_out_w, g_frame_upscaler_out_h;
static int windows_running(void) { return imgui_input_running(); }

void imgui_frame_upscaler(int upscaler, int quality, int in_w, int in_h, int out_w, int out_h) {
    g_frame_upscaler = upscaler;
    g_frame_upscaler_quality = quality;
    g_frame_upscaler_in_w = in_w;
    g_frame_upscaler_in_h = in_h;
    g_frame_upscaler_out_w = out_w;
    g_frame_upscaler_out_h = out_h;
}

static int font_path(char* out, const char* name) {
    FILE* f;
    snprintf(out, FONT_PATH_MAX, "%s%s", g_datadir, name);
    f = fopen(out, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

/* one menu font's source: the data folder's file first, else the compiled-in copy (menu_fonts.c) */
static ImguiGlueFont menu_font(char* path, const char* name, const unsigned char* data, size_t size) {
    int have = font_path(path, name);
    return snx_menu_font_source(path, have, data, size);
}

/* the rendering device's UUID, asked once: NVML names the same GPU with it */
static const unsigned char* gpu_uuid(void) {
    static unsigned char uuid[VK_UUID_SIZE];
    static int have;
    if (!have) {
        VkPhysicalDeviceIDProperties id = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &id};
        vkGetPhysicalDeviceProperties2(g_vk.phys, &p2);
        memcpy(uuid, id.deviceUUID, sizeof uuid);
        have = 1;
    }
    return uuid;
}

static int ready(void) {
    char latin[FONT_PATH_MAX], latin_medium[FONT_PATH_MAX], japanese[FONT_PATH_MAX], icons[FONT_PATH_MAX];
    ImguiGlueFont latin_font, latin_medium_font, japanese_font, icon_font;
    ImguiGlueInit in;
    if (!g_hook_set) { /* the hook is the same for the whole run: set once, before the first window frame */
        overlay_keyboard_external_set(windows_running);
        g_hook_set = 1;
    }
    if (g_failed) return 0;
    if (imgui_glue_ready()) {
        imgui_input_state_set(IMGUI_INPUT_RUNNING);
        return 1;
    }
    latin_font = menu_font(latin, LATIN_FONT, snx_font_latin, snx_font_latin_size);
    latin_medium_font = menu_font(latin_medium, LATIN_MEDIUM_FONT, snx_font_latin_medium, snx_font_latin_medium_size);
    japanese_font = menu_font(japanese, JAPANESE_FONT, snx_font_japanese, snx_font_japanese_size);
    icon_font = menu_font(icons, ICON_FONT, snx_font_icons, snx_font_icons_size);
    in = (ImguiGlueInit){.instance = g_vk.instance,
                         .phys = g_vk.phys,
                         .dev = g_vk.dev,
                         .family = g_vk.gfx_family,
                         .queue = g_vk.gfx,
                         .image_count = g_vk.sc_count > g_vk_frames ? g_vk.sc_count : g_vk_frames,
                         .format = g_vk.sc_format,
                         .latin_font = latin_font,
                         .japanese_font = japanese_font,
                         .icon_font = icon_font,
                         .latin_medium_font = latin_medium_font,
                         .font_px = FONT_PX};
    if (latin_font.path == NULL && latin_font.data == NULL) LOG("imgui: no Latin font, the built-in font is used\n");
    else if (latin_medium_font.path == NULL && latin_medium_font.data == NULL)
        LOG("imgui: no medium Latin font, the regular weight is used\n");
    else if (icon_font.path == NULL && icon_font.data == NULL)
        LOG("imgui: no icon font, the text font is used\n");
    g_failed = !imgui_glue_init(&in);
    if (g_failed) LOG("imgui: the Vulkan backend did not start\n");
    imgui_input_state_set(g_failed ? IMGUI_INPUT_FAILED : IMGUI_INPUT_RUNNING);
    return !g_failed;
}

/* a barrier straight into cb, in order with the commands that the drain has recorded */
void vk_ui_barrier_direct(VkCommandBuffer cb, VkImage img, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                          VkImageLayout from, VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access,
                          VkImageLayout to) {
    VkImageMemoryBarrier2 b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                               .srcStageMask = src_stage,
                               .srcAccessMask = src_access,
                               .dstStageMask = dst_stage,
                               .dstAccessMask = dst_access,
                               .oldLayout = from,
                               .newLayout = to,
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .image = img,
                               .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo d = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                          .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(cb, &d);
}

/* the same barrier through the recording ring, for a pass whose draws it holds: it is recorded in their order */
static void image_barrier_rec(VkCommandBuffer cb, VkImage img, VkPipelineStageFlags2 src_stage,
                              VkAccessFlags2 src_access, VkImageLayout from, VkPipelineStageFlags2 dst_stage,
                              VkAccessFlags2 dst_access, VkImageLayout to) {
    VkImageMemoryBarrier2 b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                               .srcStageMask = src_stage,
                               .srcAccessMask = src_access,
                               .dstStageMask = dst_stage,
                               .dstAccessMask = dst_access,
                               .oldLayout = from,
                               .newLayout = to,
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .image = img,
                               .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo d = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                          .pImageMemoryBarriers = &b};
    rec_CmdPipelineBarrier2(cb, &d);
}

/* the game's keyboard box into the frame: its state, under ui_lock (vk_lock then ui_lock, as vk_ui_draw takes them) */
static void keyboard_view(ImguiKeyboard* k) {
    OverlayKeyboardView v;
    ui_lock();
    k->shown = overlay_keyboard_view(&v);
    ui_unlock();
    if (!k->shown) return;
    k->ticket = v.ticket;
    k->units = v.units;
    k->min = v.min;
    k->max = v.max;
    k->password = v.password;
    k->numbers = v.numbers;
    memcpy(k->header, v.header, sizeof k->header);
    memcpy(k->sub, v.sub, sizeof k->sub);
    memcpy(k->guide, v.guide, sizeof k->guide);
    memcpy(k->ok, v.ok, sizeof k->ok);
    memcpy(k->text, v.text, sizeof k->text);
}

/* what the window answered, for the request that it showed: the line, then the key. The box takes it only while that
   request is still its own (overlay_keyboard_apply checks the ticket under ui_lock) */
static void keyboard_answer(const ImguiKeyboard* k) {
    int key = k->answer == IMGUI_KB_ENTER ? OVERLAY_KEY_ENTER : k->answer == IMGUI_KB_CANCEL ? OVERLAY_KEY_CANCEL : -1;
    if (!k->shown || (!k->text_changed && key < 0)) return;
    ui_lock();
    overlay_keyboard_apply(k->ticket, k->text_changed ? k->text : NULL, key);
    ui_unlock();
}

/* ---- the engine menu's offscreen layer: the panel fades as one picture (docs/dev/engine/engine-menu.md) ---- */
static VkImage g_menu_img;
static VmaAllocation g_menu_mem;
static VkImageView g_menu_view;
static VkExtent2D g_menu_extent;
/* These live for the process like the device: the engine has no device destroy path; g_menu_pipe is remade on a
   format change */
static VkDescriptorSetLayout g_menu_dsl;
static VkPipelineLayout g_menu_layout;
static VkPipeline g_menu_pipe;
static VkFormat g_menu_pipe_format;
static VkSampler g_menu_sampler;

static void menu_image_gone(void) {
    if (g_menu_img) vk_defer_image(g_menu_img, g_menu_mem, g_menu_view, VK_NULL_HANDLE);
    g_menu_img = VK_NULL_HANDLE;
    g_menu_mem = VK_NULL_HANDLE;
    g_menu_view = VK_NULL_HANDLE;
    g_menu_extent = (VkExtent2D){0, 0};
}

/* one color image of the swapchain's format and size, made again after an extent change */
static int menu_image_ready(void) {
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = g_vk.sc_format,
                            .extent = {g_vk.sc_extent.width, g_vk.sc_extent.height, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = g_vk.sc_format,
                                 .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (g_menu_img && g_menu_extent.width == g_vk.sc_extent.width &&
        g_menu_extent.height == g_vk.sc_extent.height)
        return 1;
    menu_image_gone();
    if (!vk_image_create(&ii, &g_menu_img, &g_menu_mem)) {
        g_menu_img = VK_NULL_HANDLE;
        return 0;
    }
    vci.image = g_menu_img;
    if (!VK_OK(vkCreateImageView(g_vk.dev, &vci, NULL, &g_menu_view))) {
        vk_image_destroy(g_menu_img, g_menu_mem);
        g_menu_img = VK_NULL_HANDLE;
        return 0;
    }
    g_menu_extent = g_vk.sc_extent;
    return 1;
}

static int menu_objects_ready(void) {
    VkDescriptorSetLayoutBinding binding = {.binding = 0,
                                            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                            .descriptorCount = 1,
                                            .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorSetLayoutCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &binding};
    VkPushConstantRange push = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(float)};
    VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .setLayoutCount = 1,
                                      .pSetLayouts = &g_menu_dsl,
                                      .pushConstantRangeCount = 1,
                                      .pPushConstantRanges = &push};
    VkSamplerCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                               .magFilter = VK_FILTER_NEAREST,
                               .minFilter = VK_FILTER_NEAREST,
                               .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                               .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    if (g_menu_layout) return 1;
    if (!g_menu_dsl && !VK_OK(vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &g_menu_dsl))) return 0;
    if (!VK_OK(vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &g_menu_layout))) return 0;
    if (!g_menu_sampler && !VK_OK(vkCreateSampler(g_vk.dev, &sci, NULL, &g_menu_sampler))) return 0;
    return 1;
}

static int menu_pipeline_ready(VkFormat format) {
    VkShaderModule vs, fs;
    VkPipelineShaderStageCreateInfo st[2] = {{.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                              .stage = VK_SHADER_STAGE_VERTEX_BIT,
                                              .pName = "main"},
                                             {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                              .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
                                              .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL,
                                                 .cullMode = VK_CULL_MODE_NONE,
                                                 .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    /* the image holds premultiplied color (ImGui's blend), so the panel alpha premultiplies it too */
    VkPipelineColorBlendAttachmentState ba = {.blendEnable = VK_TRUE,
                                              .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                              .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                              .colorBlendOp = VK_BLEND_OP_ADD,
                                              .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                              .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                              .alphaBlendOp = VK_BLEND_OP_ADD,
                                              .colorWriteMask = 0xF};
    VkPipelineColorBlendStateCreateInfo cb = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &format};
    VkGraphicsPipelineCreateInfo gci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                        .pNext = &ri,
                                        .stageCount = 2,
                                        .pStages = st,
                                        .pVertexInputState = &vi,
                                        .pInputAssemblyState = &ia,
                                        .pViewportState = &vp,
                                        .pRasterizationState = &rs,
                                        .pMultisampleState = &ms,
                                        .pColorBlendState = &cb,
                                        .pDynamicState = &ds};
    if (g_menu_pipe && g_menu_pipe_format == format) return 1;
    if (!menu_objects_ready()) return 0;
    gci.layout = g_menu_layout; /* made by menu_objects_ready on the first call */
    if (g_menu_pipe) vkDestroyPipeline(g_vk.dev, g_menu_pipe, NULL); /* the swapchain changed format and waited */
    g_menu_pipe = VK_NULL_HANDLE;
    vs = vk_module_spv(menu_composite_vs_spv, (size_t)(menu_composite_vs_spv_size / 4));
    fs = vk_module_spv(menu_composite_fs_spv, (size_t)(menu_composite_fs_spv_size / 4));
    st[0].module = vs;
    st[1].module = fs;
    if (vs && fs && VK_OK(vkCreateGraphicsPipelines(g_vk.dev, vk_pipeline_cache(), 1, &gci, NULL, &g_menu_pipe)))
        g_menu_pipe_format = format;
    else
        g_menu_pipe = VK_NULL_HANDLE;
    if (vs) vkDestroyShaderModule(g_vk.dev, vs, NULL);
    if (fs) vkDestroyShaderModule(g_vk.dev, fs, NULL);
    return g_menu_pipe != VK_NULL_HANDLE;
}

/* the ImGui draw into the offscreen image, then the image over the swapchain image with the panel alpha */
static void menu_record(VkCommandBuffer cb, VkImage sc, VkImageView view) {
    const float alpha = engine_menu_panel_alpha();
    VkDescriptorSet set;
    if (!menu_pipeline_ready(g_vk.sc_format)) return; /* the frame stays as it was drawn */
    /* the previous frame sampled the image: wait for that, and discard its contents (they are cleared) */
    vk_ui_barrier_direct(cb, g_menu_img, VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                         VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    {
        VkRenderingAttachmentInfo at = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                        .imageView = g_menu_view,
                                        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                        .clearValue = {.color = {.float32 = {0.0f, 0.0f, 0.0f, 0.0f}}}};
        VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                              .renderArea = {{0, 0}, g_vk.sc_extent},
                              .layerCount = 1,
                              .colorAttachmentCount = 1,
                              .pColorAttachments = &at};
        vkCmdBeginRendering(cb, &ri);
        imgui_glue_record_rest(cb);
        vkCmdEndRendering(cb);
    }
    vk_render_forget_state();
    vk_ui_barrier_direct(cb, g_menu_img, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                         VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    set = vk_desc_alloc(g_menu_dsl);
    if (!set) return;
    {
        VkDescriptorImageInfo di = {g_menu_sampler, g_menu_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet wr = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .dstSet = set,
                                   .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                   .pImageInfo = &di};
        vkUpdateDescriptorSets(g_vk.dev, 1, &wr, 0, NULL);
    }
    image_barrier_rec(cb, sc, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    {
        VkRenderingAttachmentInfo at = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                        .imageView = view,
                                        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                              .renderArea = {{0, 0}, g_vk.sc_extent},
                              .layerCount = 1,
                              .colorAttachmentCount = 1,
                              .pColorAttachments = &at};
        VkViewport vport = {0, 0, (float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, 0, 1};
        VkRect2D sci = {{0, 0}, g_vk.sc_extent};
        rec_CmdBeginRendering(cb, &ri);
        vk_render_forget_state();
        rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_menu_pipe);
        rec_CmdSetViewport(cb, 0, 1, &vport);
        rec_CmdSetScissor(cb, 0, 1, &sci);
        rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_menu_layout, 0, 1, &set, 0, NULL);
        rec_CmdPushConstants(cb, g_menu_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof alpha, &alpha);
        rec_CmdDraw(cb, 3, 1, 0, 0);
        rec_CmdEndRendering(cb);
    }
    vk_render_forget_state();
    image_barrier_rec(cb, sc, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
}

/* ---- the save states' thumbnails: one RGBA8 atlas, a cell per slot (engine_menu_game.h), written when the runtime
   publishes a new list. The page marks a cell, and the frame records the copies before the draw data samples them.
   The cells of a slot without a used copy are never sampled: the page draws its outline box ---- */
static VkImage g_thumb_img;
static VmaAllocation g_thumb_mem;
static VkImageView g_thumb_view;
static VkDescriptorSet g_thumb_set;
static const unsigned char* g_thumb_cells[ENGINE_MENU_THUMB_CELLS];
static unsigned long long g_thumb_dirty; /* one bit per cell: its copy waits for this frame */
static int g_thumb_uploaded;   /* the atlas has been in SHADER_READ_ONLY at least once */
static int g_thumb_failed;     /* the atlas cannot be made: the page draws outlines only */

/* the atlas image, its view and its descriptor set, made at the page's first row */
static int thumb_atlas_ready(void) {
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM,
                            .extent = {ENGINE_MENU_THUMB_COLUMNS * STATE_THUMB_W,
                                       ENGINE_MENU_THUMB_ROWS * STATE_THUMB_H, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = VK_FORMAT_R8G8B8A8_UNORM,
                                 .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (g_thumb_img) return 1;
    if (g_thumb_failed) return 0;
    if (!vk_image_create(&ii, &g_thumb_img, &g_thumb_mem)) {
        g_thumb_img = VK_NULL_HANDLE;
        g_thumb_failed = 1;
        LOG("engine menu: the save states' thumbnail atlas could not be made\n");
        return 0;
    }
    vci.image = g_thumb_img;
    if (!VK_OK(vkCreateImageView(g_vk.dev, &vci, NULL, &g_thumb_view))) {
        vk_image_destroy(g_thumb_img, g_thumb_mem);
        g_thumb_img = VK_NULL_HANDLE;
        g_thumb_failed = 1;
        LOG("engine menu: the save states' thumbnail view could not be made\n");
        return 0;
    }
    g_thumb_set = imgui_glue_thumb_register(g_thumb_view);
    if (!g_thumb_set) {
        vkDestroyImageView(g_vk.dev, g_thumb_view, NULL);
        g_thumb_view = VK_NULL_HANDLE;
        vk_image_destroy(g_thumb_img, g_thumb_mem);
        g_thumb_img = VK_NULL_HANDLE;
        g_thumb_failed = 1;
        LOG("engine menu: the save states' thumbnail texture could not be registered\n");
        return 0;
    }
    return 1;
}

unsigned long long imgui_state_thumbs_texture(void) {
    if (!thumb_atlas_ready()) return 0;
    return (unsigned long long)(uintptr_t)g_thumb_set;
}

void imgui_state_thumbs_dirty(int cell, const unsigned char* rgba) {
    if (rgba == NULL || cell < 0 || cell >= ENGINE_MENU_THUMB_CELLS) return;
    if (!thumb_atlas_ready()) return;
    g_thumb_cells[cell] = rgba;
    g_thumb_dirty |= 1ull << cell;
}

/* every cell forgotten: the page calls it before it marks a new list's cells, so no cell keeps the old block. The
   atlas is not needed: the cells and their dirty bits are cleared either way */
void imgui_state_thumbs_forget(void) {
    int cell;
    for (cell = 0; cell < ENGINE_MENU_THUMB_CELLS; ++cell) g_thumb_cells[cell] = NULL;
    g_thumb_dirty = 0;
}

/* the dirty cells' copies into the frame, before the draw data; a cell that the frame's staging cannot hold waits */
static void thumb_upload(VkCommandBuffer cb) {
    const VkDeviceSize cell_bytes = (VkDeviceSize)STATE_THUMB_W * STATE_THUMB_H * 4;
    const VkImageLayout from = g_thumb_uploaded ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    const VkAccessFlags2 from_access = g_thumb_uploaded ? VK_ACCESS_2_SHADER_SAMPLED_READ_BIT : 0;
    int cell;
    if (!g_thumb_img) return;
    if (g_thumb_uploaded && !g_thumb_dirty) return;
    vk_barrier(cb, g_thumb_img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, from_access, from,
               VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    for (cell = 0; cell < ENGINE_MENU_THUMB_CELLS; ++cell) {
        VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                  .imageOffset = {(int32_t)(cell % ENGINE_MENU_THUMB_COLUMNS * STATE_THUMB_W),
                                                  (int32_t)(cell / ENGINE_MENU_THUMB_COLUMNS * STATE_THUMB_H), 0},
                                  .imageExtent = {STATE_THUMB_W, STATE_THUMB_H, 1}};
        VkBuffer buf;
        u64 off;
        u8* to;
        if (!(g_thumb_dirty & (1ull << cell))) continue;
        if (g_thumb_cells[cell] == NULL) {
            g_thumb_dirty &= ~(1ull << cell);
            continue;
        }
        to = vk_stage(cell_bytes, 4, &buf, &off);
        if (!to) {
            LOG_LIMIT(1, "engine menu: the save states' thumbnail upload has no staging room, the cell waits\n");
            break; /* the frame's staging is full: this cell and the later ones wait for the next frame */
        }
        memcpy(to, g_thumb_cells[cell], (size_t)cell_bytes);
        copy.bufferOffset = off;
        rec_CmdCopyBufferToImage(cb, buf, g_thumb_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        g_thumb_dirty &= ~(1ull << cell);
    }
    vk_barrier(cb, g_thumb_img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
               VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    g_thumb_uploaded = 1;
}

/* the atlas removed before the backend's descriptor pool goes. The page's buffers live on, so the cells that it
   filled are copied again into the next atlas (a new swapchain makes one) */
static void thumbs_gone(void) {
    int cell;
    if (g_thumb_set) {
        imgui_glue_thumb_unregister(g_thumb_set);
        g_thumb_set = VK_NULL_HANDLE;
    }
    if (g_thumb_img) vk_defer_image(g_thumb_img, g_thumb_mem, g_thumb_view, VK_NULL_HANDLE);
    g_thumb_img = VK_NULL_HANDLE;
    g_thumb_mem = VK_NULL_HANDLE;
    g_thumb_view = VK_NULL_HANDLE;
    g_thumb_dirty = 0;
    for (cell = 0; cell < ENGINE_MENU_THUMB_CELLS; ++cell)
        if (g_thumb_cells[cell] != NULL) g_thumb_dirty |= 1ull << cell;
    g_thumb_uploaded = 0;
    g_thumb_failed = 0;
}

/* ---- the About page's logo: the program's window icon, converted to RGBA8 and uploaded once into one texture, in the
   same way as the thumbnails' atlas. imgui.c owns it; the page draws it with AddImageRounded and no placeholder ---- */
static VkImage g_logo_img;
static VmaAllocation g_logo_mem;
static VkImageView g_logo_view;
static VkDescriptorSet g_logo_set;
static unsigned char* g_logo_pixels;
static VkDeviceSize g_logo_bytes;
static int g_logo_width, g_logo_height;
static int g_logo_dirty;    /* the pixels wait for the frame's copy */
static int g_logo_uploaded; /* the image has been in SHADER_READ_ONLY at least once */
static int g_logo_failed;   /* the logo cannot be made: the page draws the header without it */

/* frees the logo's state and writes the failure, for every path that cannot make it */
static void logo_fail(const char* fmt, ...) {
    char why[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, sizeof why, fmt, ap);
    va_end(ap);
    free(g_logo_pixels);
    g_logo_pixels = NULL;
    g_logo_img = VK_NULL_HANDLE;
    g_logo_mem = VK_NULL_HANDLE;
    g_logo_view = VK_NULL_HANDLE;
    g_logo_width = g_logo_height = 0;
    g_logo_bytes = 0;
    g_logo_failed = 1;
    LOG("%s\n", why);
}

/* the image, its view and its descriptor set, made at the page's first draw */
static int logo_ready(void) {
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM,
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = VK_FORMAT_R8G8B8A8_UNORM,
                                 .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    SDL_Surface* icon;
    SDL_Surface* rgba;
    int y;
    int w, h;
    if (g_logo_img) return 1;
    if (g_logo_failed) return 0;
    icon = snx_window_icon_surface();
    if (!icon) {
        logo_fail("engine menu: the About page's logo could not be decoded: %s", SDL_GetError());
        return 0;
    }
    rgba = SDL_ConvertSurface(icon, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(icon);
    if (!rgba) {
        logo_fail("engine menu: the About page's logo could not be converted: %s", SDL_GetError());
        return 0;
    }
    w = rgba->w;
    h = rgba->h;
    if (w <= 0 || h <= 0) {
        SDL_DestroySurface(rgba);
        logo_fail("engine menu: the About page's logo has an empty size");
        return 0;
    }
    g_logo_width = w;
    g_logo_height = h;
    g_logo_bytes = (VkDeviceSize)w * (VkDeviceSize)h * 4;
    g_logo_pixels = malloc((size_t)g_logo_bytes);
    if (!g_logo_pixels) {
        SDL_DestroySurface(rgba);
        logo_fail("engine menu: the About page's logo has no memory");
        return 0;
    }
    for (y = 0; y < rgba->h; ++y)
        memcpy(g_logo_pixels + (size_t)y * (size_t)rgba->w * 4,
               (const unsigned char*)rgba->pixels + (size_t)y * (size_t)rgba->pitch, (size_t)rgba->w * 4);
    SDL_DestroySurface(rgba);
    ii.extent = (VkExtent3D){(uint32_t)g_logo_width, (uint32_t)g_logo_height, 1};
    if (!vk_image_create(&ii, &g_logo_img, &g_logo_mem)) {
        logo_fail("engine menu: the About page's logo image could not be made");
        return 0;
    }
    vci.image = g_logo_img;
    if (!VK_OK(vkCreateImageView(g_vk.dev, &vci, NULL, &g_logo_view))) {
        vk_image_destroy(g_logo_img, g_logo_mem);
        logo_fail("engine menu: the About page's logo view could not be made");
        return 0;
    }
    g_logo_set = imgui_glue_thumb_register(g_logo_view);
    if (!g_logo_set) {
        vkDestroyImageView(g_vk.dev, g_logo_view, NULL);
        vk_image_destroy(g_logo_img, g_logo_mem);
        logo_fail("engine menu: the About page's logo texture could not be registered");
        return 0;
    }
    g_logo_dirty = 1;
    return 1;
}

unsigned long long imgui_about_logo_texture(void) {
    if (!logo_ready()) return 0;
    if (!g_logo_uploaded) return 0;
    return (unsigned long long)(uintptr_t)g_logo_set;
}

/* the logo's copy into the frame, before the draw data samples it; a frame whose staging is full waits */
static void logo_upload(VkCommandBuffer cb) {
    const VkImageLayout from = g_logo_uploaded ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    const VkAccessFlags2 from_access = g_logo_uploaded ? VK_ACCESS_2_SHADER_SAMPLED_READ_BIT : 0;
    VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              .imageOffset = {0, 0, 0},
                              .imageExtent = {(uint32_t)g_logo_width, (uint32_t)g_logo_height, 1}};
    VkBuffer buf;
    u64 off;
    u8* to;
    if (!g_logo_img || !g_logo_dirty) return;
    to = vk_stage(g_logo_bytes, 4, &buf, &off);
    if (!to) {
        LOG_LIMIT(1, "engine menu: the About page's logo upload has no staging room, it waits\n");
        return;
    }
    memcpy(to, g_logo_pixels, (size_t)g_logo_bytes);
    vk_barrier(cb, g_logo_img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, from_access, from,
               VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    copy.bufferOffset = off;
    rec_CmdCopyBufferToImage(cb, buf, g_logo_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    vk_barrier(cb, g_logo_img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
               VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    g_logo_uploaded = 1;
    g_logo_dirty = 0;
}

/* the logo removed before the backend's descriptor pool goes, as the thumbnails' atlas */
static void logo_gone(void) {
    if (g_logo_set) {
        imgui_glue_thumb_unregister(g_logo_set);
        g_logo_set = VK_NULL_HANDLE;
    }
    if (g_logo_img) vk_defer_image(g_logo_img, g_logo_mem, g_logo_view, VK_NULL_HANDLE);
    free(g_logo_pixels);
    g_logo_pixels = NULL;
    g_logo_img = VK_NULL_HANDLE;
    g_logo_mem = VK_NULL_HANDLE;
    g_logo_view = VK_NULL_HANDLE;
    g_logo_bytes = 0;
    g_logo_width = g_logo_height = 0;
    g_logo_dirty = 0;
    g_logo_uploaded = 0;
    g_logo_failed = 0;
}

/* the log's absolute path (the state folder's <game>.log), 1 when the file is there */
int imgui_about_log_path(char* out, size_t size) {
    char path[1400];
    char* full;
    if (!out || size == 0) return 0;
    out[0] = 0;
    snprintf(path, sizeof path, "%s%s.log", g_statedir, g_exename);
    full = snx_absolute(path);
    if (full) {
        if (strlen(full) < size) memcpy(out, full, strlen(full) + 1);
        free(full);
    }
    if (!out[0]) return 0;
    return snx_is_file(out) ? 1 : 0;
}

void vk_imgui_swapchain_gone(void) {
    ImguiWants none = {0};
    menu_image_gone();
    thumbs_gone();
    logo_gone();
    imgui_input_state_set(IMGUI_INPUT_REBUILDING);
    imgui_input_publish(&none);
    imgui_glue_shutdown();
    g_failed = 0;
}

static void fail_frame(void) {
    int cancelled;
    g_failed = 1;
    imgui_input_state_set(IMGUI_INPUT_FAILED);
    LOG("imgui: the Vulkan backend reported an error, the windows are off\n");
    /* no window can answer an open keyboard box: it ends as cancelled, or am waits for it forever */
    ui_lock();
    cancelled = overlay_keyboard_key(OVERLAY_KEY_CANCEL) == OVERLAY_KEYBOARD;
    ui_unlock();
    if (cancelled) LOG("imgui: the software keyboard's box is cancelled, the windows are off\n");
    imgui_glue_unwanted();
}

static int prepare_frame(VkImage sc, VkImageView* view, u32 game_w, u32 game_h, u32 frame_no) {
    u64 now = plat_ns();
    float dt = g_last_ns ? (float)((double)(now - g_last_ns) * 1e-9) : 0;
    static ImguiFrame frame; /* the keyboard's texts make it big */
    char limit[16];
    int drawn;
    g_last_ns = now;
    if (!ready() || (view && !(*view = vk_ui_swapchain_view(sc)))) return 0;
    fps_limit_text(g_opt_fps, limit, sizeof limit);
    frame = (ImguiFrame){0};
    keyboard_view(&frame.kb);
    {
        /* the clear part of the swapchain: vpad_copy's boxes count from it, and the ImGui display is the swapchain's
           pixels (frame.w and frame.h below) */
        int safe[4];
        vk_ui_clear_part(safe);
        ui_lock();
        prepare_screen_copy(&frame.prepare);
        overlay_toast_copy(&frame.toast, now);
        vpad_copy(&frame.vpad, safe);
        ui_unlock();
    }
    frame.w = (float)g_vk.sc_extent.width;
    frame.h = (float)g_vk.sc_extent.height;
    frame.dt = dt;
    frame.window_w = g_vk.sc_win_w;
    frame.window_h = g_vk.sc_win_h;
    frame.display_scale = (float)overlay_display_percent() / 100.0f;
    frame.game_w = (int)game_w;
    frame.game_h = (int)game_h;
    frame.vsync = __atomic_load_n(&g_settings.vsync, __ATOMIC_RELAXED);
    frame.anti_aliasing = __atomic_load_n(&g_settings.anti_aliasing, __ATOMIC_RELAXED);
    frame.aa_frame = vk_temporal_frame(frame_no, &frame.aa_reason);
    frame.scaling_filter = __atomic_load_n(&g_settings.scaling_filter, __ATOMIC_RELAXED);
    frame.fps_limit = limit;
    frame.gpu_uuid = gpu_uuid();
    frame.upscaler = g_frame_upscaler;
    frame.upscaling_quality = g_frame_upscaler_quality;
    frame.upscaler_in_w = g_frame_upscaler_in_w;
    frame.upscaler_in_h = g_frame_upscaler_in_h;
    frame.upscaler_out_w = g_frame_upscaler_out_w;
    frame.upscaler_out_h = g_frame_upscaler_out_h;
    drawn = imgui_glue_frame(&frame);
    if (imgui_glue_vk_failed()) { /* the backend stays until the swapchain goes: frames may still use it */
        fail_frame();
        return 0;
    }
    keyboard_answer(&frame.kb);
    return drawn;
}

static int upload_frame(VkCommandBuffer cb) {
    /* These copies go through the recording ring ahead of ImGui's direct commands. The frame's own cb is recorded
       under vk_lock before vk_rec_sync and rendering; the frame submit owns the queue. */
    thumb_upload(cb);
    logo_upload(cb);
    return imgui_glue_upload_textures(cb);
}

int vk_imgui_prepare(VkCommandBuffer cb, u32 game_w, u32 game_h, u32 frame_no, int* menu_active) {
    /* The merged path already has a swapchain view. */
    int drawn = prepare_frame(VK_NULL_HANDLE, NULL, game_w, game_h, frame_no);
    if (drawn && !upload_frame(cb)) {
        *menu_active = 0;
        fail_frame();
        return 0;
    }
    *menu_active = drawn && engine_menu_active() && menu_image_ready();
    return drawn;
}

void vk_imgui_record_inpass(VkCommandBuffer cb) {
    imgui_glue_record_overlays(cb);
    imgui_glue_record_rest(cb);
}

static void record_legacy(VkCommandBuffer cb, VkImage sc, VkImageView view, int menu_active) {
    if (menu_active) {
        if (imgui_glue_overlay_count() > 0) {
            /* the overlays first, straight to the swapchain image, so the panel covers them while they fade out */
            vk_ui_barrier_direct(cb, sc, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            {
                VkRenderingAttachmentInfo at = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                                .imageView = view,
                                                .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                                .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                                .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
                VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                      .renderArea = {{0, 0}, g_vk.sc_extent},
                                      .layerCount = 1,
                                      .colorAttachmentCount = 1,
                                      .pColorAttachments = &at};
                vkCmdBeginRendering(cb, &ri);
                imgui_glue_record_overlays(cb);
                vkCmdEndRendering(cb);
            }
            vk_render_forget_state();
            vk_ui_barrier_direct(cb, sc, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                 VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        }
        menu_record(cb, sc, view);
        return;
    }
    vk_ui_barrier_direct(cb, sc, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    {
        VkRenderingAttachmentInfo at = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                        .imageView = view,
                                        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                              .renderArea = {{0, 0}, g_vk.sc_extent},
                              .layerCount = 1,
                              .colorAttachmentCount = 1,
                              .pColorAttachments = &at};
        vkCmdBeginRendering(cb, &ri);
        vk_imgui_record_inpass(cb);
        vkCmdEndRendering(cb);
    }
    vk_render_forget_state(); /* ImGui bound its own pipeline and buffers */
    vk_ui_barrier_direct(cb, sc, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT,
                         VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
}

void vk_imgui_finish_legacy(VkCommandBuffer cb, VkImage sc, int menu_active) {
    vk_barrier_mark_dirty();
    vk_rec_sync();
    record_legacy(cb, sc, vk_ui_swapchain_view(sc), menu_active);
}

void vk_imgui_draw(VkCommandBuffer cb, VkImage sc, u32 game_w, u32 game_h, u32 frame_no) {
    vk_barrier_mark_dirty(); /* ImGui also records directly into the frame buffer. */
    VkImageView view;
    if (!prepare_frame(sc, &view, game_w, game_h, frame_no)) return;
    if (!upload_frame(cb)) {
        fail_frame();
        return;
    }
    vk_rec_sync();
    record_legacy(cb, sc, view, engine_menu_active() && menu_image_ready());
}

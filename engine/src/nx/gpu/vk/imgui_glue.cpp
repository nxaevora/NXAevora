/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The ImGui context, its fonts and its Vulkan backend (imgui_glue.h) */
#define IMGUI_IMPL_VULKAN_USE_VOLK
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "nx/gpu/vk/imgui_glue.h"
#include "imgui.h"
#include "imgui_impl_vulkan.h"
#include "nx/gpu/vk/engine_menu.h"
#include "nx/gpu/vk/imgui_events.h"
#include "nx/gpu/vk/imgui_input.h"
#include "nx/gpu/vk/imgui_style.h"
#include "nx/gpu/vk/imgui_ui.h"
#include "nx/gpu/vk/md3/md3_motion.h"
#include "nx/gpu/vk/md3/md3_theme.h"
extern "C" {
#include "nx/gpu/vk/vk.h"
#include "nx/runtime/platform/log.h"
}

namespace {
constexpr uint32_t TEXTURE_SLOTS = 16; /* sampler descriptors: the font atlas and a few more images */
/* Two draw parts are recorded in a frame (the overlays and the rest), so each swapchain image needs two buffers: the
   backend moves to the next buffer at each call, and a buffer that a frame in flight still reads must not be written. */
constexpr uint32_t BUFFERS_PER_IMAGE = 2;
constexpr uint32_t ATLAS_BYTES_PER_PIXEL = 4;
constexpr u64 ATLAS_STAGE_ALIGN = 4;
bool g_ready;
bool g_vk_failed; /* the backend got an error result: set on the frame's thread, under vk_lock */
ImGuiContext* g_ctx;
debug_overlay::OverlayDrawLists g_overlays{};
uint32_t g_atlas_destroy_frames; /* the backend's ImageCount: the UnusedFrames threshold for a destroy */

/* An engine-owned ImGui texture: imgui_glue.cpp creates it and releases it on WantDestroy or at shutdown. */
struct ImguiAtlasTex {
    VkImage img;
    VmaAllocation mem;
    VkImageView view;
    VkDescriptorSet set;
    int uploaded;
};

struct AtlasCopy {
    VkBuffer buf;
    VkBufferImageCopy region;
};

/* The background draw list carries the on-screen controls. It is not an overlay list, and it draws under every
   window: it goes first in the direct part and stays out of the rest part, which the menu image renders. The toast
   is on the foreground list (toast_view.cpp) and goes into the rest part. */
ImDrawList* background_list() { return ImGui::GetBackgroundDrawList(); }
bool has_background_list() { return background_list()->VtxBuffer.Size > 0; }
int direct_part_list_count() { return g_overlays.count + (has_background_list() ? 1 : 0); }

/* The windows are off: the menu closes and wants no input. */
void reset_hard() {
    imgui_ui_reset();
    g_overlays = debug_overlay::OverlayDrawLists{};
    ImguiWants none = {};
    imgui_input_publish(&none);
}

void check_vk_result(VkResult r) {
    if (r < 0) g_vk_failed = true;
}

bool IsOverlayList(const ImDrawList* list) {
    for (int i = 0; i < g_overlays.count; ++i)
        if (g_overlays.lists[i] == list) return true;
    return false;
}

/* The draw data of one part: the direct swapchain part (the background and the overlay lists), or every other list. */
void BuildPart(ImDrawData* out, bool overlays) {
    const ImDrawData* all = ImGui::GetDrawData();
    out->DisplayPos = all->DisplayPos;
    out->DisplaySize = all->DisplaySize;
    out->FramebufferScale = all->FramebufferScale;
    out->OwnerViewport = all->OwnerViewport;
    out->Valid = true;
    if (overlays) {
        if (has_background_list()) out->AddDrawList(background_list());
        for (int i = 0; i < g_overlays.count; ++i) out->AddDrawList(g_overlays.lists[i]);
        return;
    }
    for (ImDrawList* list : all->CmdLists)
        if (list != background_list() && !IsOverlayList(list)) out->AddDrawList(list);
}

bool has_font(const ImguiGlueFont& font) {
    return font.path != nullptr || (font.data != nullptr && font.size != 0);
}

/* One font from its file or its compiled-in copy; a memory copy stays the program's (ImGui does not own it) */
bool add_font(const ImguiGlueFont& font, float px, const ImFontConfig* base) {
    ImGuiIO& io = ImGui::GetIO();
    if (font.path != nullptr) return io.Fonts->AddFontFromFileTTF(font.path, px, base) != nullptr;
    if (font.data == nullptr || font.size == 0 || font.size > static_cast<size_t>(INT_MAX)) return false;
    ImFontConfig config = base != nullptr ? *base : ImFontConfig();
    config.FontDataOwnedByAtlas = false;
    return io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(font.data), static_cast<int>(font.size), px,
                                          &config) != nullptr;
}

bool add_merges(const ImguiGlueInit* in) {
    ImFontConfig merge;
    merge.MergeMode = true;
    if (has_font(in->japanese_font) && !add_font(in->japanese_font, in->font_px, &merge)) return false;
    if (has_font(in->icon_font)) {
        ImFontConfig icons;
        icons.MergeMode = true;
        icons.GlyphOffset = ImVec2(0.0f, 1.0f);
        if (!add_font(in->icon_font, in->font_px, &icons)) return false;
    }
    return true;
}

bool add_fonts(const ImguiGlueInit* in) {
    if (!has_font(in->latin_font)) return true;
    if (!add_font(in->latin_font, in->font_px, nullptr)) return false;
    if (!add_merges(in)) return false;
    if (!has_font(in->latin_medium_font)) return true;
    ImFontConfig medium;
    std::snprintf(medium.Name, sizeof medium.Name, "%s", md3::kMediumFontName);
    if (!add_font(in->latin_medium_font, in->font_px, &medium)) {
        LOG("imgui: no medium Latin font, the regular weight is used\n");
        return true;
    }
    return add_merges(in);
}

void atlas_fail(const char* why) {
    LOG("imgui: %s, the windows are off\n", why);
    g_vk_failed = true;
}

bool atlas_texture_valid(const ImTextureData* tex) {
    return tex != nullptr && tex->Width > 0 && tex->Height > 0 && tex->Format == ImTextureFormat_RGBA32 &&
           tex->Pixels != nullptr && tex->BytesPerPixel == (int)ATLAS_BYTES_PER_PIXEL;
}

/* Copies the rectangle into frame-ring staging, one row strip per vk_stage call, without recording commands yet. */
bool atlas_stage_rect(ImTextureData* tex, unsigned int x, unsigned int y, unsigned int w, unsigned int h,
                      AtlasCopy** out_copies, unsigned int* out_count) {
    const u64 pitch = (u64)w * ATLAS_BYTES_PER_PIXEL;
    const u64 cap = g_vk.alloc_cap;
    const unsigned char* pixels;
    AtlasCopy* copies;
    unsigned int count;
    unsigned int rows_per_strip;
    unsigned int row = 0;
    unsigned int i = 0;
    *out_copies = nullptr;
    *out_count = 0;
    if (pitch == 0 || cap < pitch || h == 0) return false;
    rows_per_strip = (unsigned int)(cap / pitch < h ? cap / pitch : h);
    count = (h - 1) / rows_per_strip + 1;
    copies = (AtlasCopy*)calloc((size_t)count, sizeof *copies);
    if (copies == nullptr) return false;
    pixels = (const unsigned char*)tex->Pixels;
    while (row < h) {
        const unsigned int rows = h - row < rows_per_strip ? h - row : rows_per_strip;
        const u64 size = (u64)rows * pitch;
        VkBuffer buf;
        u64 off;
        u8* to = vk_stage(size, ATLAS_STAGE_ALIGN, &buf, &off);
        if (to == nullptr) {
            free(copies);
            return false;
        }
        for (unsigned int r = 0; r < rows; ++r) {
            const size_t at = ((size_t)(y + row + r) * (size_t)tex->Width + (size_t)x) * ATLAS_BYTES_PER_PIXEL;
            memcpy(to + (size_t)r * (size_t)pitch, pixels + at, (size_t)pitch);
        }
        copies[i].buf = buf;
        copies[i].region.bufferOffset = off;
        copies[i].region.bufferRowLength = 0;
        copies[i].region.bufferImageHeight = 0;
        copies[i].region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copies[i].region.imageSubresource.mipLevel = 0;
        copies[i].region.imageSubresource.baseArrayLayer = 0;
        copies[i].region.imageSubresource.layerCount = 1;
        copies[i].region.imageOffset.x = (int32_t)x;
        copies[i].region.imageOffset.y = (int32_t)(y + row);
        copies[i].region.imageOffset.z = 0;
        copies[i].region.imageExtent.width = w;
        copies[i].region.imageExtent.height = rows;
        copies[i].region.imageExtent.depth = 1;
        ++i;
        row += rows;
    }
    *out_copies = copies;
    *out_count = count;
    return true;
}

void atlas_emit_copies(VkCommandBuffer cb, VkImage img, const AtlasCopy* copies, unsigned int count) {
    for (unsigned int i = 0; i < count; ++i)
        rec_CmdCopyBufferToImage(cb, copies[i].buf, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copies[i].region);
}

bool atlas_make_objects(ImTextureData* tex, ImguiAtlasTex** out_at) {
    ImguiAtlasTex* at = (ImguiAtlasTex*)calloc(1, sizeof *at);
    VkImageCreateInfo ii;
    VkImageViewCreateInfo vci;
    VkResult r;
    if (at == nullptr) {
        atlas_fail("a texture has no memory for its state");
        return false;
    }
    memset(&ii, 0, sizeof ii);
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R8G8B8A8_UNORM;
    ii.extent.width = (uint32_t)tex->Width;
    ii.extent.height = (uint32_t)tex->Height;
    ii.extent.depth = 1;
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!vk_image_create(&ii, &at->img, &at->mem)) {
        free(at);
        atlas_fail("a texture image could not be made");
        return false;
    }
    memset(&vci, 0, sizeof vci);
    vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image = at->img;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = VK_FORMAT_R8G8B8A8_UNORM;
    vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vci.subresourceRange.levelCount = 1;
    vci.subresourceRange.layerCount = 1;
    r = vkCreateImageView(g_vk.dev, &vci, nullptr, &at->view);
    if (r != VK_SUCCESS) {
        vk_image_destroy(at->img, at->mem);
        free(at);
        LOG("imgui: a texture view could not be made (%d), the windows are off\n", (int)r);
        g_vk_failed = true;
        return false;
    }
    at->set = ImGui_ImplVulkan_AddTexture(at->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (at->set == VK_NULL_HANDLE) {
        vkDestroyImageView(g_vk.dev, at->view, nullptr);
        vk_image_destroy(at->img, at->mem);
        free(at);
        atlas_fail("a texture descriptor could not be made");
        return false;
    }
    *out_at = at;
    return true;
}

bool atlas_create_texture(ImTextureData* tex, VkCommandBuffer cb) {
    AtlasCopy* copies = nullptr;
    unsigned int count = 0;
    ImguiAtlasTex* at = nullptr;
    if (!atlas_texture_valid(tex) || tex->BackendUserData != nullptr || tex->TexID != ImTextureID_Invalid) {
        atlas_fail("a new texture has invalid input");
        return false;
    }
    if (!atlas_stage_rect(tex, 0, 0, (unsigned int)tex->Width, (unsigned int)tex->Height, &copies, &count)) {
        atlas_fail("a new texture has no staging room");
        return false;
    }
    if (!atlas_make_objects(tex, &at)) {
        free(copies);
        return false;
    }
    vk_barrier(cb, at->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
               VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    atlas_emit_copies(cb, at->img, copies, count);
    vk_barrier(cb, at->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
               VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    free(copies);
    at->uploaded = 1;
    tex->BackendUserData = at;
    tex->SetTexID((ImTextureID)at->set);
    tex->SetStatus(ImTextureStatus_OK);
    return true;
}

bool atlas_update_texture(ImTextureData* tex, VkCommandBuffer cb) {
    const int x = tex != nullptr ? (int)tex->UpdateRect.x : 0;
    const int y = tex != nullptr ? (int)tex->UpdateRect.y : 0;
    const int w = tex != nullptr ? (int)tex->UpdateRect.w : 0;
    const int h = tex != nullptr ? (int)tex->UpdateRect.h : 0;
    ImguiAtlasTex* at = tex != nullptr ? (ImguiAtlasTex*)tex->BackendUserData : nullptr;
    AtlasCopy* copies = nullptr;
    unsigned int count = 0;
    if (!atlas_texture_valid(tex) || at == nullptr || at->img == VK_NULL_HANDLE || at->set == VK_NULL_HANDLE ||
        !at->uploaded) {
        atlas_fail("a texture update has no uploaded atlas image");
        return false;
    }
    if (x < 0 || y < 0 || w < 0 || h < 0 || x > tex->Width || y > tex->Height || w > tex->Width - x ||
        h > tex->Height - y) {
        atlas_fail("a texture update rectangle is outside the texture");
        return false;
    }
    if (w == 0 || h == 0) {
        tex->SetStatus(ImTextureStatus_OK);
        return true;
    }
    if (!atlas_stage_rect(tex, (unsigned int)x, (unsigned int)y, (unsigned int)w, (unsigned int)h, &copies, &count)) {
        LOG_LIMIT(1, "imgui: a texture update has no staging room, it retries\n");
        return true;
    }
    vk_barrier(cb, at->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
               VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
               VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    atlas_emit_copies(cb, at->img, copies, count);
    vk_barrier(cb, at->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
               VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    free(copies);
    tex->SetStatus(ImTextureStatus_OK);
    return true;
}

void atlas_destroy_texture(ImTextureData* tex) {
    ImguiAtlasTex* at;
    if (tex == nullptr || tex->UnusedFrames < (int)g_atlas_destroy_frames) return;
    at = (ImguiAtlasTex*)tex->BackendUserData;
    if (at != nullptr) {
        if (at->set != VK_NULL_HANDLE) ImGui_ImplVulkan_RemoveTexture(at->set);
        if (at->img != VK_NULL_HANDLE || at->view != VK_NULL_HANDLE)
            vk_defer_image(at->img, at->mem, at->view, VK_NULL_HANDLE);
        free(at);
        tex->BackendUserData = nullptr;
    }
    tex->SetTexID(ImTextureID_Invalid);
    tex->SetStatus(ImTextureStatus_Destroyed);
}
} // namespace

extern "C" int imgui_glue_add_fonts(const ImguiGlueInit* in) { return add_fonts(in) ? 1 : 0; }

extern "C" int imgui_glue_init(const ImguiGlueInit* in) {
    if (g_ready) return 1;
    if (in == nullptr) return 0;
    IMGUI_CHECKVERSION();
    g_ctx = ImGui::CreateContext();
    md3::ResetAllTweens(); /* no tween may keep a time from an older context */
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    imgui_style_apply();
    imgui_events_init();
    if (!add_fonts(in)) { /* a font that cannot be read leaves the built-in one */
        ImGui::DestroyContext(g_ctx);
        g_ctx = ImGui::CreateContext();
        md3::ResetAllTweens(); /* the new context's GetTime starts at 0 */
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().LogFilename = nullptr;
        imgui_style_apply();
        imgui_events_init();
    }
    ImGui_ImplVulkan_InitInfo vi = {};
    vi.ApiVersion = VK_API_VERSION_1_3;
    vi.Instance = in->instance;
    vi.PhysicalDevice = in->phys;
    vi.Device = in->dev;
    vi.QueueFamily = in->family;
    vi.Queue = in->queue;
    vi.DescriptorPoolSize = TEXTURE_SLOTS;
    vi.MinImageCount = 2;
    vi.ImageCount = BUFFERS_PER_IMAGE * (in->image_count < 2 ? 2 : in->image_count);
    vi.UseDynamicRendering = true;
    vi.CheckVkResultFn = check_vk_result;
    vi.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    vi.PipelineInfoMain.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
    vi.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    vi.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &in->format;
    if (!ImGui_ImplVulkan_Init(&vi)) {
        reset_hard();
        ImGui::DestroyContext(g_ctx);
        g_ctx = nullptr;
        g_atlas_destroy_frames = 0;
        return 0;
    }
    g_vk_failed = false;
    g_atlas_destroy_frames = vi.ImageCount;
    g_ready = true;
    return 1;
}

extern "C" void imgui_glue_shutdown(void) {
    if (!g_ready) return;
    imgui_ui_reset_rebuild();
    g_overlays = debug_overlay::OverlayDrawLists{};
    /* Release every engine atlas before the backend's destroy loop would free VMA handles as plain memory. */
    for (ImTextureData* tex : ImGui::GetPlatformIO().Textures) {
        ImguiAtlasTex* at;
        if (tex == nullptr) continue;
        at = (ImguiAtlasTex*)tex->BackendUserData;
        if (at != nullptr) {
            if (at->set != VK_NULL_HANDLE) ImGui_ImplVulkan_RemoveTexture(at->set);
            if (at->img != VK_NULL_HANDLE || at->view != VK_NULL_HANDLE)
                vk_defer_image(at->img, at->mem, at->view, VK_NULL_HANDLE);
            free(at);
            tex->BackendUserData = nullptr;
        }
        tex->SetTexID(ImTextureID_Invalid);
    }
    g_atlas_destroy_frames = 0;
    ImGui_ImplVulkan_Shutdown();
    ImGui::DestroyContext(g_ctx);
    g_ctx = nullptr;
    g_ready = false;
}

extern "C" int imgui_glue_ready(void) { return g_ready; }

extern "C" VkDescriptorSet imgui_glue_thumb_register(VkImageView view) {
    if (view == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    return ImGui_ImplVulkan_AddTexture(view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

extern "C" void imgui_glue_thumb_unregister(VkDescriptorSet set) {
    if (set != VK_NULL_HANDLE) ImGui_ImplVulkan_RemoveTexture(set);
}

extern "C" int imgui_glue_vk_failed(void) { return g_vk_failed; }

extern "C" int imgui_glue_frame(ImguiFrame* f) {
    if (!g_ready) return 0;
    ImGuiIO& io = ImGui::GetIO();
    /* the menu's navigation is on only while its panel shows or the software keyboard's dialog shows, so the windows
       keep their behavior */
    const bool menu_shows = engine_menu_visible() || f->kb.shown != 0;
    if (menu_shows) {
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    } else {
        io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad);
        io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    }
    io.DisplaySize = ImVec2(f->w, f->h);
    io.DeltaTime = f->dt > 0 ? f->dt : 1.0f / 60;
    imgui_events_feed();
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    const ImguiUiDraw ui = imgui_ui_draw(f);
    g_overlays = ui.overlays;
    ImGui::Render(); /* the end of the frame: the IME callback has run */
    imgui_events_publish(ui.menu_shown);
    return ImGui::GetDrawData()->TotalVtxCount > 0;
}

extern "C" void imgui_glue_unwanted(void) { reset_hard(); }

extern "C" int imgui_glue_overlay_count(void) { return direct_part_list_count(); }

extern "C" void imgui_glue_record_overlays(VkCommandBuffer cb) {
    if (!g_ready || direct_part_list_count() <= 0) return;
    ImDrawData part;
    BuildPart(&part, true);
    part.Textures = nullptr;
    ImGui_ImplVulkan_RenderDrawData(&part, cb);
}

extern "C" void imgui_glue_record_rest(VkCommandBuffer cb) {
    if (!g_ready) return;
    ImDrawData part;
    BuildPart(&part, false);
    part.Textures = nullptr;
    if (part.TotalVtxCount > 0) ImGui_ImplVulkan_RenderDrawData(&part, cb);
}

extern "C" int imgui_glue_upload_textures(VkCommandBuffer cb) {
    ImVector<ImTextureData*>* textures;
    if (!g_ready || cb == VK_NULL_HANDLE) {
        LOG("imgui: a texture upload was called without a ready context or command buffer\n");
        g_vk_failed = true;
        return 0;
    }
    textures = &ImGui::GetPlatformIO().Textures;
    for (int i = 0; i < textures->Size; ++i) {
        ImTextureData* tex = (*textures)[i];
        if (tex == nullptr) {
            atlas_fail("a texture list entry is NULL");
            return 0;
        }
        if (tex->Status == ImTextureStatus_WantCreate) {
            if (!atlas_create_texture(tex, cb)) return 0;
        } else if (tex->Status == ImTextureStatus_WantUpdates) {
            if (!atlas_update_texture(tex, cb)) return 0;
        } else if (tex->Status == ImTextureStatus_WantDestroy) {
            atlas_destroy_texture(tex);
        } else if (tex->Status != ImTextureStatus_OK && tex->Status != ImTextureStatus_Destroyed) {
            atlas_fail("a texture has an unknown status");
            return 0;
        }
    }
    return 1;
}

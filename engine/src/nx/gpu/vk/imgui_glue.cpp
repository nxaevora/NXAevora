/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The ImGui context, its fonts and its Vulkan backend (imgui_glue.h) */
#define IMGUI_IMPL_VULKAN_USE_VOLK
#include <climits>
#include "nx/gpu/vk/imgui_glue.h"
#include "imgui.h"
#include "imgui_impl_vulkan.h"
#include "nx/gpu/vk/engine_menu.h"
#include "nx/gpu/vk/imgui_events.h"
#include "nx/gpu/vk/imgui_input.h"
#include "nx/gpu/vk/imgui_style.h"
#include "nx/gpu/vk/imgui_ui.h"
#include "nx/gpu/vk/md3/md3_motion.h"

namespace {
constexpr uint32_t TEXTURE_SLOTS = 16; /* sampler descriptors: the font atlas and a few more images */
/* Two draw parts are recorded in a frame (the overlays and the rest), so each swapchain image needs two buffers: the
   backend moves to the next buffer at each call, and a buffer that a frame in flight still reads must not be written. */
constexpr uint32_t BUFFERS_PER_IMAGE = 2;
bool g_ready;
bool g_vk_failed; /* the backend got an error result: set on the frame's thread, under vk_lock */
ImGuiContext* g_ctx;
debug_overlay::OverlayDrawLists g_overlays{};

/* The background draw list carries the on-screen controls. It is not an overlay list, and it draws under every
   window: it goes first in the direct part and stays out of the rest part, which the menu image renders. The toast
   is on the foreground list (toast_view.cpp) and goes into the rest part. */
ImDrawList* background_list() { return ImGui::GetBackgroundDrawList(); }
bool has_background_list() { return background_list()->VtxBuffer.Size > 0; }
int direct_part_list_count() { return g_overlays.count + (has_background_list() ? 1 : 0); }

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

bool add_fonts(const ImguiGlueInit* in) {
    ImFontConfig merge;
    if (!has_font(in->latin_font)) return true;
    if (!add_font(in->latin_font, in->font_px, nullptr)) return false;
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
} // namespace

extern "C" int imgui_glue_add_fonts(const ImguiGlueInit* in) { return add_fonts(in) ? 1 : 0; }

extern "C" int imgui_glue_init(const ImguiGlueInit* in) {
    if (g_ready) return 1;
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
    vi.PipelineInfoMain.PipelineRenderingCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR};
    vi.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    vi.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &in->format;
    if (!ImGui_ImplVulkan_Init(&vi)) {
        ImGui::DestroyContext(g_ctx);
        g_ctx = nullptr;
        return 0;
    }
    g_vk_failed = false;
    g_ready = true;
    return 1;
}

extern "C" void imgui_glue_shutdown(void) {
    if (!g_ready) return;
    imgui_ui_reset();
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

extern "C" void imgui_glue_unwanted(void) {
    imgui_ui_reset();
    g_overlays = debug_overlay::OverlayDrawLists{};
    ImguiWants none = {};
    imgui_input_publish(&none);
}

extern "C" int imgui_glue_overlay_count(void) { return direct_part_list_count(); }

extern "C" void imgui_glue_record_overlays(VkCommandBuffer cb) {
    if (!g_ready || direct_part_list_count() <= 0) return;
    ImDrawData part;
    BuildPart(&part, true);
    /* This part always carries the texture updates, so it draws at 0 vertices too: a 0-vertex
       overlay list (a fade at alpha 0) must not lose them. */
    part.Textures = ImGui::GetDrawData()->Textures;
    ImGui_ImplVulkan_RenderDrawData(&part, cb);
}

extern "C" void imgui_glue_record_rest(VkCommandBuffer cb) {
    if (!g_ready) return;
    ImDrawData part;
    BuildPart(&part, false);
    /* The direct part went first, so it carries the texture updates: a second list would repeat them. */
    part.Textures = direct_part_list_count() > 0 ? nullptr : ImGui::GetDrawData()->Textures;
    /* Only a part without Textures may skip at 0 vertices; the part that carries them always draws. */
    if (part.Textures != nullptr || part.TotalVtxCount > 0) ImGui_ImplVulkan_RenderDrawData(&part, cb);
}

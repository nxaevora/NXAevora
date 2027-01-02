// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The engine-owned ImGui atlas upload (src/nx/gpu/vk/imgui_glue.cpp): the real glue code against stub Vulkan and
// backend calls. It checks layout transitions, exact copy rectangles, the destroy threshold, staging failures,
// shutdown ownership, and that the record paths pass nullptr Textures with no queue submit or wait.

#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "nx/gpu/vk/imgui_glue.cpp"

struct BarrierRecord {
    int seq;
    VkCommandBuffer cb;
    VkImage img;
    VkImageAspectFlags aspect;
    VkPipelineStageFlags2 src_stage;
    VkAccessFlags2 src_access;
    VkImageLayout from;
    VkPipelineStageFlags2 dst_stage;
    VkAccessFlags2 dst_access;
    VkImageLayout to;
};

struct CopyRecord {
    int seq;
    VkCommandBuffer cb;
    VkBuffer src;
    VkImage dst;
    VkImageLayout layout;
    VkBufferImageCopy region;
    unsigned char bytes[256];
    unsigned int byte_count;
};

struct DeferRecord {
    int seq;
    VkImage img;
    VmaAllocation mem;
    VkImageView view;
};

struct RenderRecord {
    int seq;
    VkCommandBuffer cb;
    int textures_null;
};

static int g_seq;
static int g_log_count;
static BarrierRecord g_barriers[64];
static int g_barrier_count;
static CopyRecord g_copies[64];
static int g_copy_count;
static DeferRecord g_defers[32];
static int g_defer_count;
static RenderRecord g_renders[8];
static int g_render_count;
static int g_render_non_null;
static VkDescriptorSet g_added_sets[32];
static VkImageView g_added_views[32];
static int g_add_count;
static VkDescriptorSet g_removed_sets[32];
static int g_removed_seq[32];
static int g_remove_count;
static int g_shutdown_calls;
static int g_shutdown_seq;
static int g_shutdown_saw_backend;
static int g_shutdown_saw_texid;
static int g_image_create_count;
static int g_image_destroy_count;
static int g_view_create_count;
static int g_view_destroy_count;
static VkImageCreateInfo g_last_image_info;
static int g_fail_image_create;
static int g_fail_view_create;
static int g_fail_add_texture;
static int g_queue_submit_calls;
static int g_queue_wait_calls;
static int g_stage_calls;
static u64 g_stage_sizes[64];
static u64 g_stage_used;
static int g_stage_fail_mode;
static unsigned char g_stage_mem[8u << 20];
static uint32_t g_handle_serial;
static int g_stub_draw;

static void ResetCapture(void) {
    g_seq = 0;
    g_log_count = 0;
    g_barrier_count = 0;
    g_copy_count = 0;
    g_defer_count = 0;
    g_render_count = 0;
    g_render_non_null = 0;
    g_add_count = 0;
    g_remove_count = 0;
    g_shutdown_calls = 0;
    g_shutdown_seq = 0;
    g_shutdown_saw_backend = 0;
    g_shutdown_saw_texid = 0;
    g_image_create_count = 0;
    g_image_destroy_count = 0;
    g_view_create_count = 0;
    g_view_destroy_count = 0;
    g_fail_image_create = 0;
    g_fail_view_create = 0;
    g_fail_add_texture = 0;
    g_queue_submit_calls = 0;
    g_queue_wait_calls = 0;
    g_stage_calls = 0;
    g_stage_used = 0;
    g_stage_fail_mode = 0;
    memset(&g_last_image_info, 0, sizeof g_last_image_info);
}

extern "C" void logf_(int lvl, const char* fmt, ...) {
    (void)lvl;
    (void)fmt;
    ++g_log_count;
}

void imgui_ui_reset(void) {}
void imgui_ui_reset_rebuild(void) {}

void imgui_style_apply(void) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.Fonts != nullptr) io.Fonts->AddFontDefault();
}

void imgui_events_init(void) {}
void imgui_events_feed(void) {}
void imgui_events_publish(bool menu_visible) {
    (void)menu_visible;
}

extern "C" void imgui_input_publish(const ImguiWants* wants) {
    (void)wants;
}

bool engine_menu_visible(void) { return false; }

namespace md3 {
void ResetAllTweens() {}
} // namespace md3

ImguiUiDraw imgui_ui_draw(ImguiFrame* f) {
    ImguiUiDraw out = {};
    (void)f;
    if (g_stub_draw) {
        ImGui::Begin("stub");
        ImGui::TextUnformatted("x");
        ImGui::End();
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2(8.0f, 8.0f),
                                                      IM_COL32(255, 255, 255, 255));
    }
    return out;
}

extern "C" {
VkState g_vk;

int vk_image_create(const VkImageCreateInfo* ii, VkImage* img, VmaAllocation* mem) {
    assert(ii != nullptr && img != nullptr && mem != nullptr);
    if (g_fail_image_create) return 0;
    g_last_image_info = *ii;
    ++g_image_create_count;
    *img = (VkImage)(uintptr_t)(0x1000u + (++g_handle_serial));
    *mem = (VmaAllocation)(uintptr_t)(0x2000u + g_handle_serial);
    return 1;
}

void vk_image_destroy(VkImage img, VmaAllocation mem) {
    assert(img != VK_NULL_HANDLE && mem != VK_NULL_HANDLE);
    ++g_image_destroy_count;
}

u8* vk_stage(u64 size, u64 align, VkBuffer* buf, u64* off) {
    u64 at;
    u8* p;
    if (g_stage_calls < 64) g_stage_sizes[g_stage_calls] = size;
    ++g_stage_calls;
    if (g_stage_fail_mode || size > g_vk.alloc_cap || align == 0) return nullptr;
    at = (g_stage_used + align - 1) & ~(align - 1);
    if (at + size > sizeof g_stage_mem) return nullptr;
    *buf = (VkBuffer)(uintptr_t)0x5157;
    *off = at;
    p = g_stage_mem + at;
    g_stage_used = at + size;
    return p;
}

void vk_barrier(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect, VkPipelineStageFlags2 src_stage,
                VkAccessFlags2 src_access, VkImageLayout from, VkPipelineStageFlags2 dst_stage,
                VkAccessFlags2 dst_access, VkImageLayout to) {
    BarrierRecord* b;
    assert(g_barrier_count < 64);
    b = &g_barriers[g_barrier_count++];
    b->seq = ++g_seq;
    b->cb = cb;
    b->img = img;
    b->aspect = aspect;
    b->src_stage = src_stage;
    b->src_access = src_access;
    b->from = from;
    b->dst_stage = dst_stage;
    b->dst_access = dst_access;
    b->to = to;
}

void rec_CmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer src, VkImage dst, VkImageLayout dl, u32 n,
                              const VkBufferImageCopy* r) {
    for (u32 i = 0; i < n; ++i) {
        CopyRecord* c;
        u64 byte_count;
        assert(g_copy_count < 64);
        c = &g_copies[g_copy_count++];
        c->seq = ++g_seq;
        c->cb = cb;
        c->src = src;
        c->dst = dst;
        c->layout = dl;
        c->region = r[i];
        byte_count = (u64)r[i].imageExtent.width * r[i].imageExtent.height * r[i].imageExtent.depth * 4u;
        if (byte_count > sizeof c->bytes) byte_count = sizeof c->bytes;
        assert(r[i].bufferOffset + byte_count <= sizeof g_stage_mem);
        memcpy(c->bytes, g_stage_mem + r[i].bufferOffset, (size_t)byte_count);
        c->byte_count = (unsigned int)byte_count;
    }
}

void vk_defer_image(VkImage img, VmaAllocation a, VkImageView v1, VkImageView v2) {
    DeferRecord* d;
    assert(v2 == VK_NULL_HANDLE);
    assert(g_defer_count < 32);
    d = &g_defers[g_defer_count++];
    d->seq = ++g_seq;
    d->img = img;
    d->mem = a;
    d->view = v1;
}
} // extern "C"

static VKAPI_ATTR VkResult VKAPI_CALL StubQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits,
                                                      VkFence fence) {
    (void)queue;
    (void)count;
    (void)submits;
    (void)fence;
    ++g_queue_submit_calls;
    return VK_ERROR_UNKNOWN;
}

static VKAPI_ATTR VkResult VKAPI_CALL StubQueueWaitIdle(VkQueue queue) {
    (void)queue;
    ++g_queue_wait_calls;
    return VK_ERROR_UNKNOWN;
}

static VKAPI_ATTR VkResult VKAPI_CALL StubCreateImageView(VkDevice dev, const VkImageViewCreateInfo* ci,
                                                           const VkAllocationCallbacks* alloc, VkImageView* view) {
    (void)dev;
    (void)alloc;
    assert(ci != nullptr && ci->image != VK_NULL_HANDLE && view != nullptr);
    if (g_fail_view_create) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    ++g_view_create_count;
    *view = (VkImageView)(uintptr_t)(0x3000u + (++g_handle_serial));
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL StubDestroyImageView(VkDevice dev, VkImageView view,
                                                       const VkAllocationCallbacks* alloc) {
    (void)dev;
    (void)alloc;
    assert(view != VK_NULL_HANDLE);
    ++g_view_destroy_count;
}

PFN_vkQueueSubmit vkQueueSubmit = StubQueueSubmit;
PFN_vkQueueWaitIdle vkQueueWaitIdle = StubQueueWaitIdle;
PFN_vkCreateImageView vkCreateImageView = StubCreateImageView;
PFN_vkDestroyImageView vkDestroyImageView = StubDestroyImageView;

bool ImGui_ImplVulkan_Init(ImGui_ImplVulkan_InitInfo* info) {
    ImGuiIO& io = ImGui::GetIO();
    assert(info != nullptr);
    io.BackendRendererName = "imgui_impl_vulkan";
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    return true;
}

void ImGui_ImplVulkan_NewFrame(void) {}

void ImGui_ImplVulkan_Shutdown(void) {
    ImVector<ImTextureData*>& list = ImGui::GetPlatformIO().Textures;
    for (int i = 0; i < list.Size; ++i) {
        ImTextureData* tex = list[i];
        if (tex == nullptr) continue;
        if (tex->BackendUserData != nullptr) g_shutdown_saw_backend = 1;
        if (tex->TexID != ImTextureID_Invalid) g_shutdown_saw_texid = 1;
    }
    ++g_shutdown_calls;
    g_shutdown_seq = ++g_seq;
}

void ImGui_ImplVulkan_RenderDrawData(ImDrawData* draw_data, VkCommandBuffer cb, VkPipeline pipeline) {
    RenderRecord* r;
    (void)pipeline;
    assert(draw_data != nullptr);
    assert(g_render_count < 8);
    r = &g_renders[g_render_count++];
    r->seq = ++g_seq;
    r->cb = cb;
    r->textures_null = draw_data->Textures == nullptr;
    if (!r->textures_null) ++g_render_non_null;
}

VkDescriptorSet ImGui_ImplVulkan_AddTexture(VkImageView image_view, VkImageLayout image_layout) {
    VkDescriptorSet set;
    assert(image_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    assert(image_view != VK_NULL_HANDLE);
    if (g_fail_add_texture) return VK_NULL_HANDLE;
    set = (VkDescriptorSet)(uintptr_t)(0x4000u + (++g_handle_serial));
    assert(g_add_count < 32);
    g_added_views[g_add_count] = image_view;
    g_added_sets[g_add_count] = set;
    ++g_add_count;
    return set;
}

void ImGui_ImplVulkan_RemoveTexture(VkDescriptorSet set) {
    assert(set != VK_NULL_HANDLE);
    assert(g_remove_count < 32);
    g_removed_sets[g_remove_count] = set;
    g_removed_seq[g_remove_count] = ++g_seq;
    ++g_remove_count;
}

static ImTextureData* NewTestTexture(int width, int height) {
    ImTextureData* tex = IM_NEW(ImTextureData)();
    tex->Create(ImTextureFormat_RGBA32, width, height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            for (int c = 0; c < 4; ++c)
                tex->Pixels[((size_t)y * (size_t)width + (size_t)x) * 4u + (size_t)c] =
                    (unsigned char)((y * 31 + x * 17 + c * 5 + 3) & 0xff);
    tex->SetStatus(ImTextureStatus_WantCreate);
    ImGui::GetPlatformIO().Textures.push_back(tex);
    return tex;
}

static void RemoveTestTexture(ImTextureData* tex) {
    ImVector<ImTextureData*>& list = ImGui::GetPlatformIO().Textures;
    for (int i = 0; i < list.Size; ++i) {
        if (list[i] != tex) continue;
        for (int j = i + 1; j < list.Size; ++j) list[j - 1] = list[j];
        list.resize(list.Size - 1);
        IM_DELETE(tex);
        return;
    }
    assert(false);
}

static void InitGlue(int image_count) {
    ImguiGlueInit in = {};
    ResetCapture();
    g_stub_draw = 0;
    g_vk.dev = (VkDevice)(uintptr_t)0x11;
    g_vk.alloc_cap = 4u * 1024u * 1024u;
    in.instance = (VkInstance)(uintptr_t)0x10;
    in.phys = (VkPhysicalDevice)(uintptr_t)0x12;
    in.dev = g_vk.dev;
    in.family = 0;
    in.queue = (VkQueue)(uintptr_t)0x13;
    in.image_count = (unsigned int)image_count;
    in.format = VK_FORMAT_B8G8R8A8_UNORM;
    assert(imgui_glue_init(&in) == 1);
    assert(imgui_glue_ready() == 1);
}

static void ShutdownGlue(void) {
    imgui_glue_shutdown();
    assert(imgui_glue_ready() == 0);
    assert(g_shutdown_calls == 1);
    assert(g_shutdown_saw_backend == 0);
    assert(g_shutdown_saw_texid == 0);
    assert(g_queue_submit_calls == 0);
    assert(g_queue_wait_calls == 0);
}

static void CheckBarrier(int index, VkCommandBuffer cb, VkImage img, VkImageLayout from,
                         VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access, VkImageLayout to,
                         VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    const BarrierRecord* b = &g_barriers[index];
    assert(index < g_barrier_count);
    assert(b->cb == cb);
    assert(b->img == img);
    assert(b->aspect == VK_IMAGE_ASPECT_COLOR_BIT);
    assert(b->from == from);
    assert(b->src_stage == src_stage);
    assert(b->src_access == src_access);
    assert(b->to == to);
    assert(b->dst_stage == dst_stage);
    assert(b->dst_access == dst_access);
}

static void CheckCopy(int index, VkCommandBuffer cb, VkImage img, int x, int y, unsigned int w, unsigned int h) {
    const CopyRecord* c = &g_copies[index];
    assert(index < g_copy_count);
    assert(c->cb == cb);
    assert(c->dst == img);
    assert(c->layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    assert(c->region.imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT);
    assert(c->region.imageSubresource.mipLevel == 0);
    assert(c->region.imageSubresource.baseArrayLayer == 0);
    assert(c->region.imageSubresource.layerCount == 1);
    assert(c->region.imageOffset.x == x);
    assert(c->region.imageOffset.y == y);
    assert(c->region.imageOffset.z == 0);
    assert(c->region.imageExtent.width == w);
    assert(c->region.imageExtent.height == h);
    assert(c->region.imageExtent.depth == 1);
}

static void CheckCopyBytes(int index, const ImTextureData* tex, int x, int y, unsigned int w, unsigned int h) {
    const CopyRecord* c = &g_copies[index];
    const unsigned int bytes = w * h * 4u;
    assert(index < g_copy_count);
    assert(bytes <= sizeof c->bytes);
    assert(c->byte_count == bytes);
    for (unsigned int row = 0; row < h; ++row) {
        for (unsigned int col = 0; col < w; ++col) {
            for (unsigned int ch = 0; ch < 4; ++ch) {
                const size_t out = ((size_t)row * w + col) * 4u + ch;
                const size_t src = ((size_t)(y + (int)row) * (size_t)tex->Width + (size_t)(x + (int)col)) * 4u + ch;
                assert(c->bytes[out] == tex->Pixels[src]);
            }
        }
    }
}

static void DestroyTestAtlas(ImTextureData* tex, VkCommandBuffer cb, int threshold) {
    tex->WantDestroyNextFrame = true;
    tex->SetStatus(ImTextureStatus_WantDestroy);
    tex->UnusedFrames = threshold;
    assert(imgui_glue_upload_textures(cb) == 1);
    assert(tex->Status == ImTextureStatus_Destroyed);
    assert(tex->BackendUserData == nullptr);
    assert(tex->TexID == ImTextureID_Invalid);
}

static void TestCreateUpdateDestroy(void) {
    const int threshold = 6;
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0xC0;
    ImTextureData* tex;
    ImguiAtlasTex* at;
    VkImage saved_img;
    VmaAllocation saved_mem;
    VkImageView saved_view;
    VkDescriptorSet saved_set;
    InitGlue(3);
    ResetCapture();
    g_vk.alloc_cap = 1024;
    tex = NewTestTexture(4, 8);
    assert(imgui_glue_upload_textures(cb) == 1);
    assert(tex->Status == ImTextureStatus_OK);
    at = (ImguiAtlasTex*)tex->BackendUserData;
    assert(at != nullptr);
    assert(at->img != VK_NULL_HANDLE && at->mem != VK_NULL_HANDLE);
    assert(at->view != VK_NULL_HANDLE && at->set != VK_NULL_HANDLE);
    assert(at->uploaded == 1);
    assert(tex->TexID == (ImTextureID)at->set);
    assert(g_image_create_count == 1);
    assert(g_last_image_info.format == VK_FORMAT_R8G8B8A8_UNORM);
    assert(g_last_image_info.extent.width == 4 && g_last_image_info.extent.height == 8);
    assert(g_last_image_info.initialLayout == VK_IMAGE_LAYOUT_UNDEFINED);
    assert(g_last_image_info.usage ==
           (VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT));
    assert(g_view_create_count == 1 && g_view_destroy_count == 0);
    assert(g_add_count == 1 && g_added_views[0] == at->view && g_added_sets[0] == at->set);
    assert(g_stage_calls == 1 && g_stage_sizes[0] == 4u * 8u * 4u);
    assert(g_barrier_count == 2 && g_copy_count == 1);
    CheckBarrier(0, cb, at->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT);
    CheckCopy(0, cb, at->img, 0, 0, 4, 8);
    CheckCopyBytes(0, tex, 0, 0, 4, 8);
    CheckBarrier(1, cb, at->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                 VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    assert(g_barriers[0].seq < g_copies[0].seq);
    assert(g_copies[0].seq < g_barriers[1].seq);

    saved_img = at->img;
    saved_mem = at->mem;
    saved_view = at->view;
    saved_set = at->set;
    tex->UpdateRect.x = 1;
    tex->UpdateRect.y = 2;
    tex->UpdateRect.w = 2;
    tex->UpdateRect.h = 3;
    tex->SetStatus(ImTextureStatus_WantUpdates);
    ResetCapture();
    g_vk.alloc_cap = 16;
    assert(imgui_glue_upload_textures(cb) == 1);
    assert(tex->Status == ImTextureStatus_OK);
    assert(tex->BackendUserData == at);
    assert(tex->TexID == (ImTextureID)saved_set);
    assert(g_image_create_count == 0 && g_view_create_count == 0 && g_add_count == 0);
    assert(g_stage_calls == 2 && g_stage_sizes[0] == 16 && g_stage_sizes[1] == 8);
    assert(g_barrier_count == 2 && g_copy_count == 2);
    CheckBarrier(0, cb, saved_img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                 VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT);
    CheckCopy(0, cb, saved_img, 1, 2, 2, 2);
    CheckCopyBytes(0, tex, 1, 2, 2, 2);
    CheckCopy(1, cb, saved_img, 1, 4, 2, 1);
    CheckCopyBytes(1, tex, 1, 4, 2, 1);
    CheckBarrier(1, cb, saved_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                 VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    assert(g_barriers[0].seq < g_copies[0].seq);
    assert(g_copies[1].seq < g_barriers[1].seq);

    tex->WantDestroyNextFrame = true;
    tex->SetStatus(ImTextureStatus_WantDestroy);
    tex->UnusedFrames = threshold - 1;
    ResetCapture();
    assert(imgui_glue_upload_textures(cb) == 1);
    assert(tex->Status == ImTextureStatus_WantDestroy);
    assert(tex->BackendUserData == at);
    assert(tex->TexID == (ImTextureID)saved_set);
    assert(g_remove_count == 0 && g_defer_count == 0);
    assert(g_barrier_count == 0 && g_copy_count == 0);
    tex->UnusedFrames = threshold;
    ResetCapture();
    assert(imgui_glue_upload_textures(cb) == 1);
    assert(tex->Status == ImTextureStatus_Destroyed);
    assert(tex->BackendUserData == nullptr);
    assert(tex->TexID == ImTextureID_Invalid);
    assert(g_remove_count == 1 && g_removed_sets[0] == saved_set);
    assert(g_defer_count == 1);
    assert(g_defers[0].img == saved_img);
    assert(g_defers[0].mem == saved_mem);
    assert(g_defers[0].view == saved_view);
    assert(g_removed_seq[0] < g_defers[0].seq);
    RemoveTestTexture(tex);
    ShutdownGlue();
}

static void TestCreateSplitsRows(void) {
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0xD0;
    ImTextureData* tex;
    ImguiAtlasTex* at;
    const int threshold = 4;
    InitGlue(1);
    ResetCapture();
    g_vk.alloc_cap = 32;
    tex = NewTestTexture(4, 8);
    assert(imgui_glue_upload_textures(cb) == 1);
    assert(tex->Status == ImTextureStatus_OK);
    at = (ImguiAtlasTex*)tex->BackendUserData;
    assert(at != nullptr && at->uploaded == 1);
    assert(g_image_create_count == 1 && g_add_count == 1);
    assert(g_stage_calls == 4);
    for (int i = 0; i < 4; ++i) assert(g_stage_sizes[i] == 32);
    assert(g_barrier_count == 2 && g_copy_count == 4);
    CheckBarrier(0, cb, at->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT);
    for (int i = 0; i < 4; ++i) {
        CheckCopy(i, cb, at->img, 0, i * 2, 4, 2);
        CheckCopyBytes(i, tex, 0, i * 2, 4, 2);
    }
    CheckBarrier(1, cb, at->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                 VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    assert(g_copies[3].seq < g_barriers[1].seq);
    DestroyTestAtlas(tex, cb, threshold);
    assert(g_remove_count == 1 && g_defer_count == 1);
    RemoveTestTexture(tex);
    ShutdownGlue();
}

static void TestUpdateStageFailureRetries(void) {
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0xE0;
    ImTextureData* tex;
    ImguiAtlasTex* at;
    VkImage saved_img;
    VmaAllocation saved_mem;
    VkImageView saved_view;
    VkDescriptorSet saved_set;
    InitGlue(3);
    ResetCapture();
    g_vk.alloc_cap = 1024;
    tex = NewTestTexture(4, 8);
    assert(imgui_glue_upload_textures(cb) == 1);
    at = (ImguiAtlasTex*)tex->BackendUserData;
    assert(at != nullptr);
    saved_img = at->img;
    saved_mem = at->mem;
    saved_view = at->view;
    saved_set = at->set;
    tex->UpdateRect.x = 1;
    tex->UpdateRect.y = 1;
    tex->UpdateRect.w = 2;
    tex->UpdateRect.h = 2;
    tex->SetStatus(ImTextureStatus_WantUpdates);
    ResetCapture();
    g_vk.alloc_cap = 1024;
    g_stage_fail_mode = 1;
    assert(imgui_glue_upload_textures(cb) == 1);
    assert(imgui_glue_vk_failed() == 0);
    assert(tex->Status == ImTextureStatus_WantUpdates);
    assert(tex->BackendUserData == at);
    assert(tex->TexID == (ImTextureID)saved_set);
    assert(at->img == saved_img && at->mem == saved_mem && at->view == saved_view && at->uploaded == 1);
    assert(g_stage_calls == 1 && g_barrier_count == 0 && g_copy_count == 0);
    assert(g_remove_count == 0 && g_defer_count == 0 && g_add_count == 0);
    assert(g_log_count > 0);
    ResetCapture();
    g_vk.alloc_cap = 1024;
    assert(imgui_glue_upload_textures(cb) == 1);
    assert(tex->Status == ImTextureStatus_OK);
    assert(g_barrier_count == 2 && g_copy_count == 1);
    CheckCopy(0, cb, saved_img, 1, 1, 2, 2);
    assert(g_barriers[0].from == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    assert(g_barriers[0].to == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    assert(g_barriers[1].from == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    assert(g_barriers[1].to == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    DestroyTestAtlas(tex, cb, 6);
    RemoveTestTexture(tex);
    ShutdownGlue();
}

static void TestCreateStageFailureFatal(void) {
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0xF0;
    ImTextureData* tex;
    InitGlue(2);
    ResetCapture();
    tex = NewTestTexture(2, 2);
    g_stage_fail_mode = 1;
    assert(imgui_glue_upload_textures(cb) == 0);
    assert(imgui_glue_vk_failed() == 1);
    assert(tex->Status == ImTextureStatus_WantCreate);
    assert(tex->BackendUserData == nullptr);
    assert(tex->TexID == ImTextureID_Invalid);
    assert(g_image_create_count == 0 && g_view_create_count == 0 && g_add_count == 0);
    assert(g_barrier_count == 0 && g_copy_count == 0);
    assert(g_log_count > 0);
    RemoveTestTexture(tex);
    ShutdownGlue();
}

static void TestCreateFailureCase(int which) {
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x90;
    ImTextureData* tex;
    InitGlue(2);
    ResetCapture();
    g_vk.alloc_cap = 1024;
    tex = NewTestTexture(2, 2);
    if (which == 0)
        g_fail_image_create = 1;
    else if (which == 1)
        g_fail_view_create = 1;
    else
        g_fail_add_texture = 1;
    assert(imgui_glue_upload_textures(cb) == 0);
    assert(imgui_glue_vk_failed() == 1);
    assert(tex->Status == ImTextureStatus_WantCreate);
    assert(tex->BackendUserData == nullptr);
    assert(tex->TexID == ImTextureID_Invalid);
    assert(g_image_create_count == (which == 0 ? 0 : 1));
    assert(g_image_destroy_count == (which == 0 ? 0 : 1));
    assert(g_view_create_count == (which == 2 ? 1 : 0));
    assert(g_view_destroy_count == (which == 2 ? 1 : 0));
    assert(g_add_count == 0);
    assert(g_barrier_count == 0 && g_copy_count == 0);
    assert(g_log_count > 0);
    RemoveTestTexture(tex);
    ShutdownGlue();
}

static void TestUpdateBadRectFatal(int x, int y, int w, int h) {
    const int threshold = 6;
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x100;
    ImTextureData* tex;
    ImguiAtlasTex* at;
    VkImage saved_img;
    VmaAllocation saved_mem;
    VkImageView saved_view;
    VkDescriptorSet saved_set;
    InitGlue(3);
    ResetCapture();
    g_vk.alloc_cap = 1024;
    tex = NewTestTexture(4, 4);
    assert(imgui_glue_upload_textures(cb) == 1);
    at = (ImguiAtlasTex*)tex->BackendUserData;
    assert(at != nullptr && at->uploaded == 1);
    saved_img = at->img;
    saved_mem = at->mem;
    saved_view = at->view;
    saved_set = at->set;
    tex->UpdateRect.x = x;
    tex->UpdateRect.y = y;
    tex->UpdateRect.w = w;
    tex->UpdateRect.h = h;
    tex->SetStatus(ImTextureStatus_WantUpdates);
    ResetCapture();
    assert(imgui_glue_upload_textures(cb) == 0);
    assert(imgui_glue_vk_failed() == 1);
    assert(g_log_count > 0);
    assert(tex->Status == ImTextureStatus_WantUpdates);
    assert(tex->BackendUserData == at);
    assert(tex->TexID == (ImTextureID)saved_set);
    assert(at->img == saved_img && at->mem == saved_mem && at->view == saved_view && at->uploaded == 1);
    assert(g_barrier_count == 0 && g_copy_count == 0);
    DestroyTestAtlas(tex, cb, threshold);
    RemoveTestTexture(tex);
    ShutdownGlue();
}

static void TestWrongBytesPerPixelFatal(void) {
    const int threshold = 6;
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x101;
    ImTextureData* tex;
    ImguiAtlasTex* at;
    VkImage saved_img;
    VmaAllocation saved_mem;
    VkImageView saved_view;
    VkDescriptorSet saved_set;
    InitGlue(3);
    ResetCapture();
    g_vk.alloc_cap = 1024;
    tex = NewTestTexture(4, 4);
    assert(imgui_glue_upload_textures(cb) == 1);
    at = (ImguiAtlasTex*)tex->BackendUserData;
    assert(at != nullptr && at->uploaded == 1);
    saved_img = at->img;
    saved_mem = at->mem;
    saved_view = at->view;
    saved_set = at->set;
    tex->BytesPerPixel = 3;
    tex->UpdateRect.x = 0;
    tex->UpdateRect.y = 0;
    tex->UpdateRect.w = 1;
    tex->UpdateRect.h = 1;
    tex->SetStatus(ImTextureStatus_WantUpdates);
    ResetCapture();
    assert(imgui_glue_upload_textures(cb) == 0);
    assert(imgui_glue_vk_failed() == 1);
    assert(g_log_count > 0);
    assert(tex->Status == ImTextureStatus_WantUpdates);
    assert(tex->BackendUserData == at);
    assert(tex->TexID == (ImTextureID)saved_set);
    assert(at->img == saved_img && at->mem == saved_mem && at->view == saved_view && at->uploaded == 1);
    assert(g_barrier_count == 0 && g_copy_count == 0);
    DestroyTestAtlas(tex, cb, threshold);
    RemoveTestTexture(tex);
    ShutdownGlue();
}

static void TestUnknownStatusFatal(void) {
    const int threshold = 6;
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x102;
    ImTextureData* tex;
    ImguiAtlasTex* at;
    VkImage saved_img;
    VmaAllocation saved_mem;
    VkImageView saved_view;
    VkDescriptorSet saved_set;
    InitGlue(3);
    ResetCapture();
    g_vk.alloc_cap = 1024;
    tex = NewTestTexture(4, 4);
    assert(imgui_glue_upload_textures(cb) == 1);
    at = (ImguiAtlasTex*)tex->BackendUserData;
    assert(at != nullptr && at->uploaded == 1);
    saved_img = at->img;
    saved_mem = at->mem;
    saved_view = at->view;
    saved_set = at->set;
    tex->SetStatus((ImTextureStatus)99);
    ResetCapture();
    assert(imgui_glue_upload_textures(cb) == 0);
    assert(imgui_glue_vk_failed() == 1);
    assert(g_log_count > 0);
    assert(tex->Status == (ImTextureStatus)99);
    assert(tex->BackendUserData == at);
    assert(tex->TexID == (ImTextureID)saved_set);
    assert(at->img == saved_img && at->mem == saved_mem && at->view == saved_view && at->uploaded == 1);
    assert(g_barrier_count == 0 && g_copy_count == 0);
    DestroyTestAtlas(tex, cb, threshold);
    RemoveTestTexture(tex);
    ShutdownGlue();
}

static void TestInvalidTextureFatal(void) {
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x100;
    ImTextureData* tex;
    InitGlue(2);
    ResetCapture();
    tex = IM_NEW(ImTextureData)();
    tex->Format = ImTextureFormat_RGBA32;
    tex->Width = 0;
    tex->Height = 1;
    tex->Pixels = nullptr;
    tex->SetStatus(ImTextureStatus_WantCreate);
    ImGui::GetPlatformIO().Textures.push_back(tex);
    assert(imgui_glue_upload_textures(cb) == 0);
    assert(imgui_glue_vk_failed() == 1);
    assert(g_stage_calls == 0 && g_image_create_count == 0);
    assert(g_barrier_count == 0 && g_copy_count == 0);
    assert(g_log_count > 0);
    RemoveTestTexture(tex);
    ShutdownGlue();
}

static void TestShutdownDestroysObjects(void) {
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x110;
    ImTextureData* tex;
    ImguiAtlasTex* at;
    VkImage img;
    VmaAllocation mem;
    VkImageView view;
    VkDescriptorSet set;
    InitGlue(2);
    ResetCapture();
    g_vk.alloc_cap = 1024;
    tex = NewTestTexture(2, 2);
    assert(imgui_glue_upload_textures(cb) == 1);
    at = (ImguiAtlasTex*)tex->BackendUserData;
    assert(at != nullptr);
    img = at->img;
    mem = at->mem;
    view = at->view;
    set = at->set;
    ResetCapture();
    imgui_glue_shutdown();
    assert(g_shutdown_calls == 1);
    assert(g_shutdown_saw_backend == 0);
    assert(g_shutdown_saw_texid == 0);
    assert(g_remove_count == 1 && g_removed_sets[0] == set);
    assert(g_defer_count == 1);
    assert(g_defers[0].img == img && g_defers[0].mem == mem && g_defers[0].view == view);
    assert(g_removed_seq[0] < g_shutdown_seq);
    assert(g_defers[0].seq < g_shutdown_seq);
    assert(g_queue_submit_calls == 0 && g_queue_wait_calls == 0);
    assert(imgui_glue_ready() == 0);
    IM_DELETE(tex);
}

static void TestRecordPathsAndUploadOrder(void) {
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x120;
    ImguiFrame frame = {};
    ImTextureData* tex;
    ImguiAtlasTex* at;
    VkImage saved_img;
    VmaAllocation saved_mem;
    VkImageView saved_view;
    VkDescriptorSet saved_set;
    int upload_last_seq = 0;
    int copies_before;
    int barriers_before;
    int found_remove = 0;
    int found_defer = 0;
    InitGlue(3);
    g_stub_draw = 1;
    frame.w = 1280.0f;
    frame.h = 720.0f;
    frame.dt = 1.0f / 60.0f;
    assert(imgui_glue_frame(&frame) == 1);
    assert(imgui_glue_frame(&frame) == 1); /* A new ImGui window is hidden for render on its first frame. */
    ResetCapture();
    g_vk.alloc_cap = 4u * 1024u * 1024u;
    tex = NewTestTexture(4, 4);
    assert(imgui_glue_upload_textures(cb) == 1);
    assert(tex->Status == ImTextureStatus_OK);
    at = (ImguiAtlasTex*)tex->BackendUserData;
    assert(at != nullptr && at->uploaded == 1);
    saved_img = at->img;
    saved_mem = at->mem;
    saved_view = at->view;
    saved_set = at->set;
    assert(g_copy_count > 0 && g_barrier_count > 0);
    for (int i = 0; i < g_copy_count; ++i)
        if (g_copies[i].seq > upload_last_seq) upload_last_seq = g_copies[i].seq;
    for (int i = 0; i < g_barrier_count; ++i)
        if (g_barriers[i].seq > upload_last_seq) upload_last_seq = g_barriers[i].seq;
    tex->UpdateRect.x = 0;
    tex->UpdateRect.y = 0;
    tex->UpdateRect.w = 2;
    tex->UpdateRect.h = 2;
    tex->SetStatus(ImTextureStatus_WantUpdates);
    copies_before = g_copy_count;
    barriers_before = g_barrier_count;
    imgui_glue_record_overlays(cb);
    imgui_glue_record_rest(cb);
    assert(tex->Status == ImTextureStatus_WantUpdates);
    assert(g_copy_count == copies_before);
    assert(g_barrier_count == barriers_before);
    assert(g_render_count == 2);
    assert(g_render_non_null == 0);
    assert(g_renders[0].cb == cb && g_renders[1].cb == cb);
    assert(g_renders[0].seq > upload_last_seq);
    assert(g_renders[1].seq > g_renders[0].seq);
    assert(g_queue_submit_calls == 0 && g_queue_wait_calls == 0);
    ResetCapture();
    imgui_glue_shutdown();
    assert(g_shutdown_calls == 1);
    assert(g_shutdown_saw_backend == 0);
    assert(g_shutdown_saw_texid == 0);
    for (int i = 0; i < g_remove_count; ++i)
        if (g_removed_sets[i] == saved_set) found_remove = 1;
    for (int i = 0; i < g_defer_count; ++i)
        if (g_defers[i].img == saved_img && g_defers[i].mem == saved_mem && g_defers[i].view == saved_view)
            found_defer = 1;
    assert(found_remove == 1);
    assert(found_defer == 1);
    assert(g_queue_submit_calls == 0 && g_queue_wait_calls == 0);
    assert(imgui_glue_ready() == 0);
    IM_DELETE(tex);
}

int main(void) {
    TestCreateUpdateDestroy();
    TestCreateSplitsRows();
    TestUpdateStageFailureRetries();
    TestCreateFailureCase(0);
    TestCreateFailureCase(1);
    TestCreateFailureCase(2);
    TestCreateStageFailureFatal();
    TestUpdateBadRectFatal(0, 0, -1, 1);
    TestUpdateBadRectFatal(0, 0, 1, -1);
    TestUpdateBadRectFatal(3, 0, 2, 1);
    TestWrongBytesPerPixelFatal();
    TestUnknownStatusFatal();
    TestInvalidTextureFatal();
    TestShutdownDestroysObjects();
    TestRecordPathsAndUploadOrder();
    std::puts("imgui_texture_upload passed");
    return 0;
}

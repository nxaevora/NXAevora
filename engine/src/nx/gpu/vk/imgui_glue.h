/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* Dear ImGui's windows over the game. imgui_glue.cpp is the only C++ here: it holds the ImGui context and its Vulkan
   backend, and takes and gives plain Vulkan handles. imgui.c decides when a frame is drawn and records it (the lock
   and the recording thread are described there). Every function is called under vk_lock, so the context has one
   user at a time */
#ifndef SNX_IMGUI_GLUE_H
#define SNX_IMGUI_GLUE_H
#include <stdint.h>
#include "volk.h"
#include "nx/gpu/vk/menu_fonts.h"

#ifdef __cplusplus
extern "C" {
#endif

#include "nx/runtime/platform/prepare_screen.h"
#include "nx/runtime/platform/overlay.h"
#include "nx/runtime/platform/vpad.h"

typedef struct {
    VkInstance instance;
    VkPhysicalDevice phys;
    VkDevice dev;
    uint32_t family;
    VkQueue queue;
    uint32_t image_count; /* the buffers of the backend: at least the frames in flight */
    VkFormat format;      /* of the images drawn on */
    ImguiGlueFont latin_font;    /* a TTF file, or its compiled-in copy; none for ImGui's own font */
    ImguiGlueFont japanese_font; /* merged into the first, none for none */
    ImguiGlueFont icon_font;     /* merged into the first, none for none */
    ImguiGlueFont latin_medium_font; /* the weight 500 Latin font after the first, none for the regular weight */
    float font_px;
} ImguiGlueInit;

int imgui_glue_init(const ImguiGlueInit* in); /* 1 when ready */
/* Adds in's fonts to the current ImGui context, which may be another one than the engine's (the crash page's): 1 when
   every font loaded; a font that cannot be read leaves the built-in one */
int imgui_glue_add_fonts(const ImguiGlueInit* in);
void imgui_glue_shutdown(void);               /* the device is idle */
int imgui_glue_ready(void);
int imgui_glue_vk_failed(void); /* the backend got a Vulkan error since init: the caller shuts it down */
/* one frame for a picture w x h, dt seconds after the last one. Returns 1
   when there is something to draw */
/* the game's keyboard box, as the window shows it (overlay.h's OverlayKeyboardView) and what the window answers. The
   sizes are those of the box's texts */
enum { IMGUI_KB_HEADER = 193, IMGUI_KB_SUB = 385, IMGUI_KB_GUIDE = 769, IMGUI_KB_OK = 25, IMGUI_KB_TEXT = 3073 };
enum { IMGUI_KB_NONE, IMGUI_KB_ENTER, IMGUI_KB_CANCEL };
/* the upscaler that a frame carries: the values of debug_overlays_layout.h's FrameUpscaler */
enum {
    IMGUI_UPSCALER_NONE = 0,
    IMGUI_UPSCALER_DLSS,
    IMGUI_UPSCALER_FSR,
    IMGUI_UPSCALER_XESS,
    IMGUI_UPSCALER_SPATIAL
};
/* its quality: the values of debug_overlays_layout.h's FrameUpscalingQuality */
enum {
    IMGUI_UPSCALING_NATIVE = 0,
    IMGUI_UPSCALING_QUALITY,
    IMGUI_UPSCALING_BALANCED,
    IMGUI_UPSCALING_PERFORMANCE,
    IMGUI_UPSCALING_ULTRA_PERFORMANCE
};
typedef struct ImguiKeyboard {
    int shown;
    unsigned ticket, units, min, max;
    int password, numbers;
    char header[IMGUI_KB_HEADER], sub[IMGUI_KB_SUB], guide[IMGUI_KB_GUIDE], ok[IMGUI_KB_OK];
    char text[IMGUI_KB_TEXT]; /* in: the box's line. out: the window's, when text_changed */
    int text_changed, answer; /* out: the line to take, and IMGUI_KB_ENTER or IMGUI_KB_CANCEL */
} ImguiKeyboard;
typedef struct {
    float w, h, dt;
    /* what the Debug page reports of the display and the game */
    int window_w, window_h;
    int game_w, game_h;     /* the game's picture, as the renderer makes it: the console's size times the render scale */
    float display_scale;    /* the display's scale, 1.0 for none: the engine menu's UI scale (overlay_display_percent) */
    int vsync;
    int anti_aliasing; /* the setting: 0 off, 1 FXAA, 2 SMAA, 3 TAA */
    int aa_frame;      /* the temporal pass's result for this frame: AA_FRAME_* (aa_label.h) */
    int aa_reason;     /* why it did not run, when aa_frame is AA_FRAME_TAA_NOT_RUN */
    int scaling_filter; /* the setting: 0 bilinear, 1 bicubic */
    const char* fps_limit;  /* the setting's text: game, 0 or a number */
    const unsigned char* gpu_uuid; /* the rendering device: 16 bytes */
    int upscaler;                  /* what ran in this frame: IMGUI_UPSCALER_* */
    int upscaling_quality;         /* IMGUI_UPSCALING_* */
    int upscaler_in_w, upscaler_in_h;   /* the size the upscaler took, 0 when it did not scale */
    int upscaler_out_w, upscaler_out_h; /* the size the upscaler made, 0 when unknown */
    ImguiKeyboard kb;
    SnxPrepareCopy prepare; /* the shader prepare screen's state, under ui_lock (imgui.c) */
    SnxOverlayToastCopy toast; /* the toast's state, under ui_lock (imgui.c), for toast_view.cpp */
    SnxVpadCopy vpad;          /* the on-screen controls' state, under ui_lock (imgui.c), for vpad_view.cpp */
} ImguiFrame;
int imgui_glue_frame(ImguiFrame* f); /* the keyboard's answer goes in f->kb */
/* what the renderer's upscaler did for the next frame: vk_imgui_draw copies it to ImguiFrame */
void imgui_frame_upscaler(int upscaler, int quality, int in_w, int in_h, int out_w, int out_h);
void imgui_glue_unwanted(void); /* the windows are off: they want no input */
/* The frame's draw data into cb, inside a rendering scope on the picture, in two parts: the direct swapchain part
   first (the background draw list, then the overlay windows), then every other window. The draw data passes no
   textures: imgui_glue_upload_textures records the atlas copies before the draw data. */
int imgui_glue_overlay_count(void); /* the direct part's lists of this frame (the background and the overlays) */
void imgui_glue_record_overlays(VkCommandBuffer cb);
void imgui_glue_record_rest(VkCommandBuffer cb);
/* The dynamic textures into cb, under vk_lock and outside every rendering scope. No queue call is made: the frame's
   staging ring and submit own cb. Returns 1, or 0 on a fatal texture failure. */
int imgui_glue_upload_textures(VkCommandBuffer cb);

/* The save states' thumbnails (imgui.c owns the atlas image). The image's descriptor set is made here, where the
   backend's C++ header is: VK_NULL_HANDLE when it cannot be made, and removed before the backend goes. */
VkDescriptorSet imgui_glue_thumb_register(VkImageView view);
void imgui_glue_thumb_unregister(VkDescriptorSet set);
/* The page's calls: the atlas made at its first call, its texture for ImGui's Image (0 for none), and the cells that
   changed. imgui.c records the copies of the dirty cells into the frame before the draw data. */
unsigned long long imgui_state_thumbs_texture(void);
void imgui_state_thumbs_dirty(int cell, const unsigned char* rgba);
/* every cell forgotten, also when the atlas is not ready: the page calls it before it marks a new list's cells */
void imgui_state_thumbs_forget(void);

#ifdef __cplusplus
}
#endif
#endif

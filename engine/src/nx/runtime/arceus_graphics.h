/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#ifndef SNX_ARCEUS_GRAPHICS_H
#define SNX_ARCEUS_GRAPHICS_H
#include <stdlib.h>
#include <string.h>
#include "snx_settings.h" /* g_settings.anti_aliasing, upscaler, upscaling_quality, render_resolution */
#include "nx/gpu/vk/scale.h" /* vk_render_scale, vk_render_word: the render resolution sizes and words */
#include "nx/gpu/vk/temporal_spatial.h" /* temporal_spatial_size: the size the spatial hand-over takes */
#include "nx/runtime/platform/log.h" /* LOG_LIMIT: a row value this build does not offer */
enum {
    ARCEUS_ANTI_ALIASING_OFF,
    ARCEUS_ANTI_ALIASING_FXAA,
    ARCEUS_ANTI_ALIASING_SMAA,
    ARCEUS_ANTI_ALIASING_TAA
};
/* The values of the Upscaler row. This build does not offer DLSS. */
enum {
    ARCEUS_UPSCALER_OFF,
    ARCEUS_UPSCALER_DLSS,
    ARCEUS_UPSCALER_FSR,
    ARCEUS_UPSCALER_XESS,
    ARCEUS_UPSCALER_SPATIAL
};
/* The values of the Upscaling quality row. This build does not offer Ultra Performance. */
enum {
    ARCEUS_UPSCALING_QUALITY_NATIVE,
    ARCEUS_UPSCALING_QUALITY_QUALITY,
    ARCEUS_UPSCALING_QUALITY_BALANCED,
    ARCEUS_UPSCALING_QUALITY_PERFORMANCE,
    ARCEUS_UPSCALING_QUALITY_ULTRA_PERFORMANCE
};
/* The scale of a scaled Upscaling quality value: p and q of p / q, and its text in settings.txt. */
typedef struct {
    int p, q;
    const char* text;
} ArceusGraphicsQualityScale;
/* The table's row of a scaled value, NULL for Native, Ultra Performance and a value outside the row. */
static inline const ArceusGraphicsQualityScale* arceus_graphics_quality_scale(int value) {
    static const ArceusGraphicsQualityScale scales[3] = {{2, 3, "2/3"}, {3, 5, "3/5"}, {1, 2, "1/2"}};
    const int index = value - ARCEUS_UPSCALING_QUALITY_QUALITY;
    return index >= 0 && index < 3 ? &scales[index] : NULL;
}
/* The console's 1920 x 1080 that scale.h's render_resolution scale multiplies (settings.txt render_resolution). */
enum { ARCEUS_RENDER_WIDTH = 1920, ARCEUS_RENDER_HEIGHT = 1080 };
/* The W x H of a render_resolution choice, rounded as the engine's render targets are (surface.c vk_sc). */
static inline void arceus_graphics_render_size(int choice, int* W, int* H) {
    const float scale = vk_render_scale(choice);
    *W = (int)((float)ARCEUS_RENDER_WIDTH * scale + 0.5f);
    *H = (int)((float)ARCEUS_RENDER_HEIGHT * scale + 0.5f);
}
/* 1 when the value gives a temporal_spatial_size target at this render_resolution choice, the scene covering the
   pixels whose centres lie inside W x p / q (#188: a viewport need not be whole). Native 1, Ultra Performance 0. */
static inline int arceus_graphics_quality_usable(int quality, int render_resolution) {
    if (quality == ARCEUS_UPSCALING_QUALITY_NATIVE) return 1;
    const ArceusGraphicsQualityScale* scale = arceus_graphics_quality_scale(quality);
    if (!scale || scale->q <= 0) return 0;
    int W, H;
    arceus_graphics_render_size(render_resolution, &W, &H);
    if (W <= 0 || H <= 0) return 0;
    const int w = (int)((2 * (int64_t)W * scale->p + scale->q - 1) / (2 * scale->q)); /* ceil(W p / q - 0.5) */
    const int h = (int)((2 * (int64_t)H * scale->p + scale->q - 1) / (2 * scale->q));
    int M, N;
    const double fraction = (double)scale->p / (double)scale->q;
    return temporal_spatial_size(W, H, w, h, fraction, fraction, &M, &N);
}
/* The Upscaling quality row's word, as settings.txt has it. */
static inline const char* arceus_graphics_quality_word(int value) {
    if (value == ARCEUS_UPSCALING_QUALITY_NATIVE) return "Native";
    if (value == ARCEUS_UPSCALING_QUALITY_QUALITY) return "Quality";
    if (value == ARCEUS_UPSCALING_QUALITY_BALANCED) return "Balanced";
    if (value == ARCEUS_UPSCALING_QUALITY_PERFORMANCE) return "Performance";
    if (value == ARCEUS_UPSCALING_QUALITY_ULTRA_PERFORMANCE) return "Ultra Performance";
    return "unknown";
}
/* 1 for the Upscaler row's values that scale the scene: FSR, XeSS and Spatial. Off and DLSS do not. */
static inline int arceus_graphics_upscaler_active(int value) {
    return value == ARCEUS_UPSCALER_FSR || value == ARCEUS_UPSCALER_XESS || value == ARCEUS_UPSCALER_SPATIAL;
}
/* The switch's name for the Upscaler row: fsr, xess or spatial, else none. */
static inline const char* arceus_graphics_upscaler(int value) {
    if (!arceus_graphics_upscaler_active(value)) return NULL;
    return value == ARCEUS_UPSCALER_FSR ? "fsr" : value == ARCEUS_UPSCALER_XESS ? "xess" : "spatial";
}
/* The SNX_ARCEUS_SCENE_SCALE text for the Upscaling quality row: Native and Ultra Performance give none. */
static inline const char* arceus_graphics_scene_scale(int value) {
    const ArceusGraphicsQualityScale* scale = arceus_graphics_quality_scale(value);
    return scale ? scale->text : NULL;
}
/* The TAA options the Anti-aliasing row turns on, by switch name; NULL for a switch it does not set. An active
   upscaler turns the set on and leaves out REJECT. */
static inline const char* arceus_graphics_taa(const char* name, int upscaler_active) {
    if (!name) return NULL;
    if (upscaler_active && !strcmp(name, "SNX_ARCEUS_TEMPORAL_REJECT")) return NULL;
    if (!strcmp(name, "SNX_ARCEUS_TEMPORAL")) return "taa";
    if (!strcmp(name, "SNX_ARCEUS_TEMPORAL_VECTORS")) return "object";
    if (!strcmp(name, "SNX_ARCEUS_TEMPORAL_REJECT")) return "1";
    if (!strcmp(name, "SNX_ARCEUS_TEMPORAL_CLAMP")) return "variance";
    if (!strcmp(name, "SNX_ARCEUS_TEMPORAL_BLEND")) return "adaptive";
    if (!strcmp(name, "SNX_ARCEUS_TEMPORAL_NEAREST")) return "1";
    return NULL;
}
/* One line names a row value that this build does not offer, or a scale that this render resolution cannot take.
   The value counts as Off or Native. */
void arceus_graphics_note_disabled(int upscaler, int quality, int render_resolution);
/* The row's value of a switch, with no environment value: NULL for a switch that no row sets. */
static inline const char* arceus_graphics_row(const char* name) {
    if (!name) return NULL;
    const int upscaler = arceus_graphics_upscaler_active(g_settings.upscaler);
    const char* scene_scale = upscaler ? arceus_graphics_scene_scale(g_settings.upscaling_quality) : NULL;
    if (scene_scale && !arceus_graphics_quality_usable(g_settings.upscaling_quality, g_settings.render_resolution))
        scene_scale = NULL;
    if (!strcmp(name, "SNX_ARCEUS_UPSCALER")) return arceus_graphics_upscaler(g_settings.upscaler);
    if (!strcmp(name, "SNX_ARCEUS_SCENE_SCALE")) return scene_scale;
    /* The row gives "1" only to show the intent: the fixed resolution is on by default, so "1" and no value act
       the same (temporal.c's fixed_resolution_on). */
    if (!strcmp(name, "SNX_ARCEUS_FIXED_RESOLUTION")) return scene_scale ? "1" : NULL;
    /* The Spatial upscaler needs the rectangle: its start refuses without one. */
    if (!strcmp(name, "SNX_ARCEUS_TEMPORAL_RECT"))
        return g_settings.upscaler == ARCEUS_UPSCALER_SPATIAL ? "1" : NULL;
    if (g_settings.anti_aliasing != ARCEUS_ANTI_ALIASING_TAA && !upscaler) return NULL;
    return arceus_graphics_taa(name, upscaler);
}
/* The environment value replaces a missing row or a different row value. */
static inline int arceus_graphics_overrides(const char* value, const char* row) {
    if (!value) return 0;
    return !row || strcmp(value, row) != 0;
}
/* A graphics switch's value: the environment's when set, else the row's own, else none. One line names the first
   environment value that wins over a row value. */
static inline const char* arceus_graphics(const char* name) {
    if (!name) return NULL;
    const char* value = getenv(name);
    const char* row = arceus_graphics_row(name);
    if (value) {
        if (arceus_graphics_overrides(value, row))
            LOG_LIMIT(1, "arceus-graphics: the environment gives %s=%s; the row gives %s\n", name, value,
                      row ? row : "none");
        return value;
    }
    arceus_graphics_note_disabled(g_settings.upscaler, g_settings.upscaling_quality, g_settings.render_resolution);
    return row;
}
#endif

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The pure rules of the debug overlays: where the three overlays go, the row
// count of each performance level, and the HUD line. No ImGui, no locks and no
// globals, so the host test links this file alone.

#pragma once

#include <stddef.h>

#include "nx/gpu/vk/debug_stats.h"

namespace debug_overlay {

enum Corner {
    kCornerTopLeft = 0,
    kCornerTopRight,
    kCornerBottomLeft,
    kCornerBottomRight,
    kCornerCount
};

enum Level {
    kLevelOff = 0,
    kLevelMinimal,
    kLevelStandard,
    kLevelDetailed,
    kLevelCount
};

// The coordinates start at the top left of the viewport, in pixels.
struct OverlayRect {
    float x, y, w, h;
};

struct OverlayPlacementInput {
    bool perf_shown;
    bool input_shown;
    bool hud_shown;
    int perf_corner;
    int input_corner;
    float screen_w;
    float screen_h;
    float margin;
    float gap;
    float perf_w;
    float perf_h;
    float input_w;
    float input_h;
    float hud_w;
    float hud_h;
};

struct OverlayPlacement {
    OverlayRect perf;
    OverlayRect input;
    OverlayRect hud;
};

// The upscaler and the quality that a frame carries. The values match
// ImguiFrame's (imgui_glue.h) so the drawing passes them through unchanged.
enum FrameUpscaler {
    kFrameUpscalerNone = 0,
    kFrameUpscalerDlss,
    kFrameUpscalerFsr,
    kFrameUpscalerXess,
    kFrameUpscalerSpatial
};

enum FrameUpscalingQuality {
    kFrameQualityNative = 0,
    kFrameQualityQuality,
    kFrameQualityBalanced,
    kFrameQualityPerformance,
    kFrameQualityUltraPerformance
};

// The words of the Upscaler row: the upscaler's name, or NULL for none.
const char* UpscalerName(int upscaler);
// The words of the Upscaling quality: Native to Ultra Performance, or NULL.
const char* UpscalingQualityName(int quality);
// 1 when the Detail level shows the Upscaler row: an upscaler ran in the frame.
int UpscalerRowShown(int upscaler);
// The Render row's value: "<in_w>x<in_h> -> <out_w>x<out_h>" when the quality is
// not Native and the extents differ, else the output's "<out_w> x <out_h>". out
// gets an em dash when unknown.
void FormatRenderValue(char* out, size_t size, int upscaler, int quality, int in_w, int in_h, int out_w, int out_h);
// The Upscaler row's value: "<name> . <quality>" (a middle dot), empty for none.
void FormatUpscalerValue(char* out, size_t size, int upscaler, int quality);
// The place of each shown overlay. The HUD is at the top middle, a top corner
// overlay moves down by its height and the gap, and two overlays in one corner
// stack with the gap between them (the bottom corners upward). The performance
// overlay width is clamped to screen_w - 2 * margin.
OverlayPlacement PlaceOverlays(const OverlayPlacementInput& in);

// Returns "CPU-bound" or "GPU-bound" from the higher load, or NULL when either
// load is unknown (-1).
const char* BoundBadge(int cpu_load, int gpu_load);
// Formats an int with format, or an em dash when value is -1 or less.
void FormatDashedInt(char* out, size_t size, int value, const char* format);
// Formats a non-negative tenths value with an optional unit, or an em dash.
void FormatDashedTenths(char* out, size_t size, float value, const char* unit);
// Formats megabytes as "%.1f GB", or an em dash when negative.
void FormatGbTenths(char* out, size_t size, int megabytes);
// Formats megabytes as "%d MB" below 1024 MiB and "%.1f GB" at or above, or an em dash when negative.
void FormatMbSize(char* out, size_t size, int megabytes);
// Formats a pool count and its megabytes as "%d (%s)" with FormatMbSize, or an em dash when either is negative.
void FormatPoolValue(char* out, size_t size, int count, int megabytes);
// Formats a used/total megabyte pair as "%.1f GB / %.1f GB", or an em dash.
void FormatGbPair(char* out, size_t size, int used_megabytes, int total_megabytes);
// Formats the Submits pending row as "<gfx> gfx . <compute> compute", or an em dash when either count is negative.
void FormatSubmitsPending(char* out, size_t size, int gfx_pending, int compute_pending);
// Formats the CPU landings / readbacks row as "<landings> . <readbacks>", or an em dash when either total is negative.
void FormatLandingsReadbacks(char* out, size_t size, int landings, int readbacks);
// Formats the Texture uploads row as "<count>/f . <rate> MB/s", with an em dash for an unknown count or rate.
void FormatTextureUploads(char* out, size_t size, int upload_count, float mb_per_sec);
// Formats the Pipelines row as "<gfx> gfx . <compute> compute", or an em dash when either count is negative.
void FormatPipelines(char* out, size_t size, int gfx_pipes, int compute_pipes);
// Formats the Prewarm row as "<made> made . <left> left", or an em dash when either count is negative.
void FormatPrewarm(char* out, size_t size, int made, int left);
// Formats the Pipeline wait row as "<mean> ms/f . <hits> hits", with an em dash for an unknown mean or hits.
void FormatPipelineWait(char* out, size_t size, float ms_per_frame, int hits);
// Formats the Draws / dispatches row as "<draws>/f . <dispatches>/f", or an em dash when either count is negative.
void FormatDrawsDispatches(char* out, size_t size, int draws, int dispatches);
// The used fraction in 0..1 of a used/total megabyte pair, or 0 when either
// value is unknown or the total is not positive.
float MemoryUsageFraction(int used_megabytes, int total_megabytes);
// Formats seconds as HH:MM:SS, or an em dash when negative or not finite.
void FormatUptime(char* out, size_t size, float seconds);
// The GPU estimate: frame_last_ms - prep_ms - pipeline_wait_ms clamped to
// [0, inf), or -1 when frame_last_ms is invalid or prep/wait is invalid.
float GpuEstimateMs(const DebugStats& stats);

// The widths of the performance panel at scale 1.0. All levels render at
// kPerfScale of the theme scale (Minimal and Standard 272 px, Detailed 680 px).
inline constexpr float kPerfMinimalWidthPx = 320.0f;
inline constexpr float kPerfStandardWidthPx = 320.0f;
inline constexpr float kPerfScale = 0.85f;
inline constexpr float kPerfDetailedWidthPx = 800.0f;
// The fixed metrics of the new Minimal and Standard views at scale 1.0.
inline constexpr float kPerfMinimalGraphHeightPx = 50.0f;
inline constexpr float kPerfStandardGraphHeightPx = 64.0f;
inline constexpr float kPerfCompactRingDiameterPx = 42.0f;
inline constexpr int kPerfStandardStatsCount = 2;

// The card width of a performance level at scale; 0 for Off and invalid levels
// or scales that are not positive and finite.
float PerfCardWidthPx(int level, float scale);

// The rows of a performance level: Off 0, Minimal 2 (header, bottom row),
// Standard 6 (header, stats, latency, rings, RAM, VRAM), Detailed 9 (10 while
// the Upscaler row shows). The frame-time graph is not a row.
int PerfRowCount(int level, int upscaler_row);

// Wraps a HUD list into lines within max_width (measure gives a text's width).
// The first line starts with HUD_DEBUG_LEAD; a line breaks at ", " when the next
// item is wider than max_width. A cut ends out with "..." and stops. Returns the
// line count of out; a NULL or empty list gives 0 lines and no HUD.
int HudWrapText(const char* list, float max_width, float (*measure)(const char* text, void* ctx), void* ctx,
                char* out, size_t size);

} // namespace debug_overlay

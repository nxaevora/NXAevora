// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The pure rules of the debug overlays (debug_overlays_layout.h).

#include "nx/gpu/vk/debug_overlays_layout.h"

#include <cmath>
#include <cstdio>
#include <cstring>

extern "C" {
#include "nx/runtime/platform/hud.h"
}

#include "nx/gpu/vk/md3/md3_layout.h"

namespace debug_overlay {
namespace {

const char kMiddleDot[] = "\xC2\xB7";
const char* const kUnknownValue = "\xE2\x80\x94"; // em dash
constexpr double kMiBPerGiB = 1024.0;
constexpr size_t kSizeTextMax = 32;
constexpr char kCutMark[] = "...";
constexpr size_t kCutMarkLength = sizeof(kCutMark) - 1;
constexpr size_t kHudItemMax = 127;
static_assert(kHudItemMax > kCutMarkLength, "the item limit holds the cut mark");

bool IsTop(int corner) { return corner == kCornerTopLeft || corner == kCornerTopRight; }

bool IsLeft(int corner) { return corner == kCornerTopLeft || corner == kCornerBottomLeft; }

bool OverlapX(const OverlayRect& a, const OverlayRect& b) { return a.x < b.x + b.w && b.x < a.x + a.w; }

// Appends text to out, cut to its room with kCutMark. Returns true when it cut.
bool AppendText(char* out, size_t size, const char* text) {
    if (out == nullptr || text == nullptr || size == 0) return true;
    const size_t used = std::strlen(out);
    const size_t length = std::strlen(text);
    if (used + length + 1 <= size) {
        std::memcpy(out + used, text, length + 1);
        return false;
    }
    if (size < kCutMarkLength + 1) {
        out[0] = '\0';
        return true;
    }
    const size_t keep = size - 1 - kCutMarkLength;
    const size_t from_out = used < keep ? used : keep;
    const size_t from_text = keep - from_out;
    std::memcpy(out + from_out, text, from_text);
    std::memcpy(out + keep, kCutMark, kCutMarkLength);
    out[size - 1] = '\0';
    return true;
}

} // namespace

float PerfCardWidthPx(int level, float scale) {
    float base_width = 0.0f;
    switch (level) {
    case kLevelMinimal:
        base_width = kPerfMinimalWidthPx;
        break;
    case kLevelStandard:
        base_width = kPerfStandardWidthPx;
        break;
    case kLevelDetailed:
        base_width = kPerfDetailedWidthPx;
        break;
    default:
        return 0.0f;
    }
    if (!(scale > 0.0f) || !std::isfinite(scale)) return 0.0f;
    return base_width * kPerfScale * scale;
}

int PerfRowCount(int level, int upscaler_row) {
    switch (level) {
    case kLevelMinimal:
        return 2;
    case kLevelStandard:
        return 6;
    case kLevelDetailed:
        return 9 + (upscaler_row ? 1 : 0);
    default:
        return 0;
    }
}

const char* UpscalerName(int upscaler) {
    switch (upscaler) {
    case kFrameUpscalerDlss:
        return "DLSS";
    case kFrameUpscalerFsr:
        return "FSR";
    case kFrameUpscalerXess:
        return "XeSS";
    case kFrameUpscalerSpatial:
        return "Spatial";
    default:
        return nullptr;
    }
}

const char* UpscalingQualityName(int quality) {
    switch (quality) {
    case kFrameQualityNative:
        return "Native";
    case kFrameQualityQuality:
        return "Quality";
    case kFrameQualityBalanced:
        return "Balanced";
    case kFrameQualityPerformance:
        return "Performance";
    case kFrameQualityUltraPerformance:
        return "Ultra Performance";
    default:
        return nullptr;
    }
}

int UpscalerRowShown(int upscaler) { return UpscalerName(upscaler) != nullptr; }

void FormatRenderValue(char* out, size_t size, int upscaler, int quality, int in_w, int in_h, int out_w, int out_h) {
    if (out == nullptr || size == 0) return;
    if (UpscalerRowShown(upscaler) && quality != kFrameQualityNative && in_w > 0 && in_h > 0 && out_w > 0 &&
        out_h > 0 && (in_w != out_w || in_h != out_h)) {
        std::snprintf(out, size, "%dx%d -> %dx%d", in_w, in_h, out_w, out_h);
    } else if (out_w > 0 && out_h > 0) {
        std::snprintf(out, size, "%d x %d", out_w, out_h);
    } else {
        std::snprintf(out, size, "%s", kUnknownValue);
    }
}

void FormatUpscalerValue(char* out, size_t size, int upscaler, int quality) {
    if (out == nullptr || size == 0) return;
    out[0] = '\0';
    const char* name = UpscalerName(upscaler);
    if (name == nullptr) return;
    const char* quality_name = UpscalingQualityName(quality);
    if (quality_name == nullptr)
        std::snprintf(out, size, "%s", name);
    else
        std::snprintf(out, size, "%s %s %s", name, kMiddleDot, quality_name);
}

int HudWrapText(const char* list, float max_width, float (*measure)(const char* text, void* ctx), void* ctx,
                char* out, size_t size) {
    if (out == nullptr || size == 0) return 0;
    out[0] = '\0';
    if (list == nullptr || list[0] == '\0') return 0;

    if (AppendText(out, size, HUD_DEBUG_LEAD)) return out[0] != '\0' ? 1 : 0;
    bool line_has_item = false;
    size_t line_start = 0;

    const char* cursor = list;
    while (*cursor != '\0') {
        const char* end = std::strstr(cursor, ", ");
        const size_t item_length = end != nullptr ? static_cast<size_t>(end - cursor) : std::strlen(cursor);
        const bool item_cut = item_length > kHudItemMax;
        char item[kHudItemMax + 1];
        const size_t copy = item_cut ? kHudItemMax - kCutMarkLength : item_length;
        std::memcpy(item, cursor, copy);
        if (item_cut) std::memcpy(item + copy, kCutMark, kCutMarkLength);
        item[item_cut ? kHudItemMax : copy] = '\0';

        const size_t line_end = std::strlen(out);
        bool stop = false;
        if (line_has_item && AppendText(out, size, ", ")) stop = true;
        if (!stop && AppendText(out, size, item)) stop = true;
        if (stop) break;
        const bool too_wide = line_has_item && measure != nullptr && measure(out + line_start, ctx) > max_width;
        if (too_wide) {
            out[line_end] = '\0';
            if (AppendText(out, size, "\n")) break;
            line_start = std::strlen(out);
            if (AppendText(out, size, item)) break;
        }
        line_has_item = true;
        cursor = end != nullptr ? end + 2 : cursor + item_length;
    }

    int lines = 0;
    if (out[0] != '\0') {
        lines = 1;
        for (const char* p = out; *p != '\0'; ++p) {
            if (*p == '\n') lines += 1;
        }
    }
    return lines;
}

OverlayPlacement PlaceOverlays(const OverlayPlacementInput& in) {
    OverlayPlacement out{};
    const auto x_for = [&](int corner, float width) {
        return IsLeft(corner) ? in.margin : in.screen_w - in.margin - width;
    };

    if (in.hud_shown) {
        out.hud.w = in.hud_w;
        out.hud.h = in.hud_h;
        out.hud.x = (in.screen_w - in.hud_w) * 0.5f;
        if (out.hud.x < in.margin) out.hud.x = in.margin;
        out.hud.y = in.margin;
    }
    const float hud_bottom = out.hud.y + out.hud.h + in.gap;

    const bool same_corner = in.perf_shown && in.input_shown && in.perf_corner == in.input_corner;
    float perf_w = in.perf_w;
    const float perf_limit = in.screen_w - 2.0f * in.margin;
    if (!(perf_w <= perf_limit)) perf_w = perf_limit;
    if (!(perf_w > 0.0f)) perf_w = 0.0f;
    if (in.perf_shown) {
        out.perf.w = perf_w;
        out.perf.h = in.perf_h;
        out.perf.x = x_for(in.perf_corner, perf_w);
        out.perf.y = IsTop(in.perf_corner) ? in.margin : in.screen_h - in.margin - in.perf_h;
    }
    if (in.input_shown) {
        out.input.w = in.input_w;
        out.input.h = in.input_h;
        out.input.x = x_for(in.input_corner, in.input_w);
        out.input.y = IsTop(in.input_corner) ? in.margin : in.screen_h - in.margin - in.input_h;
    }

    if (same_corner) {
        if (IsTop(in.perf_corner)) {
            out.perf.y = in.margin;
            out.input.y = out.perf.y + in.perf_h + in.gap;
            if (in.hud_shown && OverlapX(out.perf, out.hud)) {
                out.perf.y = hud_bottom;
                out.input.y = out.perf.y + in.perf_h + in.gap;
            }
        } else {
            out.perf.y = in.screen_h - in.margin - in.perf_h;
            out.input.y = out.perf.y - in.gap - in.input_h;
        }
        return out;
    }

    if (in.perf_shown && IsTop(in.perf_corner) && in.hud_shown && OverlapX(out.perf, out.hud)) {
        out.perf.y = hud_bottom;
    }
    if (in.input_shown && IsTop(in.input_corner) && in.hud_shown && OverlapX(out.input, out.hud)) {
        out.input.y = hud_bottom;
    }
    return out;
}

const char* BoundBadge(int cpu_load, int gpu_load) {
    if (cpu_load < 0 || gpu_load < 0) return nullptr;
    return cpu_load >= gpu_load ? "CPU-bound" : "GPU-bound";
}

void FormatDashedInt(char* out, size_t size, int value, const char* format) {
    if (out == nullptr || size == 0) return;
    if (value < 0 || format == nullptr) {
        std::snprintf(out, size, "%s", kUnknownValue);
        return;
    }
    std::snprintf(out, size, format, value);
}

void FormatDashedTenths(char* out, size_t size, float value, const char* unit) {
    if (out == nullptr || size == 0) return;
    if (!std::isfinite(value) || value < 0.0f) {
        std::snprintf(out, size, "%s", kUnknownValue);
        return;
    }
    if (unit != nullptr && unit[0] != '\0')
        std::snprintf(out, size, "%.1f %s", static_cast<double>(value), unit);
    else
        std::snprintf(out, size, "%.1f", static_cast<double>(value));
}

void FormatGbTenths(char* out, size_t size, int megabytes) {
    if (out == nullptr || size == 0) return;
    if (megabytes < 0) {
        std::snprintf(out, size, "%s", kUnknownValue);
        return;
    }
    std::snprintf(out, size, "%.1f GB", static_cast<double>(megabytes) / kMiBPerGiB);
}

void FormatMbSize(char* out, size_t size, int megabytes) {
    if (out == nullptr || size == 0) return;
    if (megabytes < 0) {
        std::snprintf(out, size, "%s", kUnknownValue);
        return;
    }
    if (static_cast<double>(megabytes) < kMiBPerGiB)
        std::snprintf(out, size, "%d MB", megabytes);
    else
        std::snprintf(out, size, "%.1f GB", static_cast<double>(megabytes) / kMiBPerGiB);
}

void FormatPoolValue(char* out, size_t size, int count, int megabytes) {
    if (out == nullptr || size == 0) return;
    if (count < 0 || megabytes < 0) {
        std::snprintf(out, size, "%s", kUnknownValue);
        return;
    }
    char size_text[kSizeTextMax];
    FormatMbSize(size_text, sizeof size_text, megabytes);
    std::snprintf(out, size, "%d (%s)", count, size_text);
}

void FormatGbPair(char* out, size_t size, int used_megabytes, int total_megabytes) {
    if (out == nullptr || size == 0) return;
    if (used_megabytes < 0 || total_megabytes < 0) {
        std::snprintf(out, size, "%s", kUnknownValue);
        return;
    }
    std::snprintf(out, size, "%.1f GB / %.1f GB", static_cast<double>(used_megabytes) / kMiBPerGiB,
                  static_cast<double>(total_megabytes) / kMiBPerGiB);
}

void FormatSubmitsPending(char* out, size_t size, int gfx_pending, int compute_pending) {
    if (out == nullptr || size == 0) return;
    if (gfx_pending < 0 || compute_pending < 0) {
        std::snprintf(out, size, "%s", kUnknownValue);
        return;
    }
    std::snprintf(out, size, "%d gfx %s %d compute", gfx_pending, kMiddleDot, compute_pending);
}

void FormatLandingsReadbacks(char* out, size_t size, int landings, int readbacks) {
    if (out == nullptr || size == 0) return;
    if (landings < 0 || readbacks < 0) {
        std::snprintf(out, size, "%s", kUnknownValue);
        return;
    }
    std::snprintf(out, size, "%d %s %d", landings, kMiddleDot, readbacks);
}

void FormatTextureUploads(char* out, size_t size, int upload_count, float mb_per_sec) {
    if (out == nullptr || size == 0) return;
    char count_text[kSizeTextMax];
    if (upload_count < 0)
        std::snprintf(count_text, sizeof count_text, "%s", kUnknownValue);
    else
        std::snprintf(count_text, sizeof count_text, "%d/f", upload_count);
    if (!std::isfinite(mb_per_sec) || mb_per_sec < 0.0f)
        std::snprintf(out, size, "%s %s %s", count_text, kMiddleDot, kUnknownValue);
    else
        std::snprintf(out, size, "%s %s %.1f MB/s", count_text, kMiddleDot, static_cast<double>(mb_per_sec));
}

void FormatPipelines(char* out, size_t size, int gfx_pipes, int compute_pipes) {
    if (out == nullptr || size == 0) return;
    if (gfx_pipes < 0 || compute_pipes < 0) {
        std::snprintf(out, size, "%s", kUnknownValue);
        return;
    }
    std::snprintf(out, size, "%d gfx %s %d compute", gfx_pipes, kMiddleDot, compute_pipes);
}

void FormatPrewarm(char* out, size_t size, int made, int left) {
    if (out == nullptr || size == 0) return;
    if (made < 0 || left < 0) {
        std::snprintf(out, size, "%s", kUnknownValue);
        return;
    }
    std::snprintf(out, size, "%d made %s %d left", made, kMiddleDot, left);
}

void FormatPipelineWait(char* out, size_t size, float ms_per_frame, int hits) {
    if (out == nullptr || size == 0) return;
    char mean_text[kSizeTextMax];
    if (!std::isfinite(ms_per_frame) || ms_per_frame < 0.0f)
        std::snprintf(mean_text, sizeof mean_text, "%s", kUnknownValue);
    else
        std::snprintf(mean_text, sizeof mean_text, "%.1f ms/f", static_cast<double>(ms_per_frame));
    if (hits < 0)
        std::snprintf(out, size, "%s %s %s", mean_text, kMiddleDot, kUnknownValue);
    else
        std::snprintf(out, size, "%s %s %d hits", mean_text, kMiddleDot, hits);
}

void FormatDrawsDispatches(char* out, size_t size, int draws, int dispatches) {
    if (out == nullptr || size == 0) return;
    if (draws < 0 || dispatches < 0) {
        std::snprintf(out, size, "%s", kUnknownValue);
        return;
    }
    std::snprintf(out, size, "%d/f %s %d/f", draws, kMiddleDot, dispatches);
}

float MemoryUsageFraction(int used_megabytes, int total_megabytes) {
    if (used_megabytes < 0 || total_megabytes <= 0) return 0.0f;
    return md3::ProgressFraction(static_cast<float>(used_megabytes) / static_cast<float>(total_megabytes));
}

void FormatUptime(char* out, size_t size, float seconds) {
    if (out == nullptr || size == 0) return;
    if (!std::isfinite(seconds) || seconds < 0.0f) {
        std::snprintf(out, size, "%s", kUnknownValue);
        return;
    }
    const double clamped =
        seconds < 4294967295.0 ? static_cast<double>(seconds) : 4294967295.0;
    const unsigned total = static_cast<unsigned>(clamped);
    const unsigned hours = total / 3600u;
    const unsigned minutes = (total / 60u) % 60u;
    const unsigned secs = total % 60u;
    std::snprintf(out, size, "%02u:%02u:%02u", hours, minutes, secs);
}

float GpuEstimateMs(const DebugStats& stats) {
    if (!(stats.frame_last_ms > 0.0f) || !std::isfinite(stats.frame_last_ms)) return -1.0f;
    if (stats.prep_ms < 0.0f || !std::isfinite(stats.prep_ms)) return -1.0f;
    if (stats.pipeline_wait_ms < 0.0f || !std::isfinite(stats.pipeline_wait_ms)) return -1.0f;
    const float estimate = stats.frame_last_ms - stats.prep_ms - stats.pipeline_wait_ms;
    return estimate > 0.0f ? estimate : 0.0f;
}

} // namespace debug_overlay

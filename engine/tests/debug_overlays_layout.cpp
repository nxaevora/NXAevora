// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The pure rules of the debug overlays (src/nx/gpu/vk/debug_overlays_layout.cpp):
// the place of each overlay, the rows of each performance level and the HUD
// wrap.

#include "nx/gpu/vk/debug_overlays_layout.h"

#include <cassert>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

constexpr float kScreenW = 1280.0f;
constexpr float kScreenH = 720.0f;
constexpr float kMargin = 16.0f;
constexpr float kGap = 8.0f;
constexpr float kPerfW = 200.0f;
constexpr float kPerfH = 100.0f;
constexpr float kInputW = 220.0f;
constexpr float kInputH = 140.0f;
constexpr float kHudW = 400.0f;
constexpr float kHudH = 40.0f;
constexpr float kEpsilon = 0.001f;

bool Near(float a, float b) { return std::fabs(a - b) < kEpsilon; }

debug_overlay::OverlayPlacementInput Base() {
    debug_overlay::OverlayPlacementInput in{};
    in.screen_w = kScreenW;
    in.screen_h = kScreenH;
    in.margin = kMargin;
    in.gap = kGap;
    in.perf_w = kPerfW;
    in.perf_h = kPerfH;
    in.input_w = kInputW;
    in.input_h = kInputH;
    in.hud_w = kHudW;
    in.hud_h = kHudH;
    return in;
}

// The x of a corner by the margin and the overlay's own width.
float CornerX(int corner, float width) {
    const bool left = corner == debug_overlay::kCornerTopLeft || corner == debug_overlay::kCornerBottomLeft;
    return left ? kMargin : kScreenW - kMargin - width;
}

float CornerY(int corner, float height) {
    const bool top = corner == debug_overlay::kCornerTopLeft || corner == debug_overlay::kCornerTopRight;
    return top ? kMargin : kScreenH - kMargin - height;
}

void PerfAlone() {
    for (int corner = 0; corner < debug_overlay::kCornerCount; ++corner) {
        debug_overlay::OverlayPlacementInput in = Base();
        in.perf_shown = true;
        in.perf_corner = corner;
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.perf.x, CornerX(corner, kPerfW)));
        assert(Near(out.perf.y, CornerY(corner, kPerfH)));
        assert(Near(out.perf.w, kPerfW) && Near(out.perf.h, kPerfH));
        assert(Near(out.input.w, 0.0f) && Near(out.input.h, 0.0f));
        assert(Near(out.hud.w, 0.0f) && Near(out.hud.h, 0.0f));
    }
}

void InputAlone() {
    for (int corner = 0; corner < debug_overlay::kCornerCount; ++corner) {
        debug_overlay::OverlayPlacementInput in = Base();
        in.input_shown = true;
        in.input_corner = corner;
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.input.x, CornerX(corner, kInputW)));
        assert(Near(out.input.y, CornerY(corner, kInputH)));
        assert(Near(out.perf.w, 0.0f) && Near(out.perf.h, 0.0f));
    }
}

void SameCorner() {
    {
        debug_overlay::OverlayPlacementInput in = Base();
        in.perf_shown = true;
        in.input_shown = true;
        in.perf_corner = debug_overlay::kCornerTopLeft;
        in.input_corner = debug_overlay::kCornerTopLeft;
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.perf.y, kMargin));
        assert(Near(out.input.y, kMargin + kPerfH + kGap));
        assert(Near(out.perf.x, kMargin) && Near(out.input.x, kMargin));
    }
    {
        debug_overlay::OverlayPlacementInput in = Base();
        in.perf_shown = true;
        in.input_shown = true;
        in.perf_corner = debug_overlay::kCornerBottomRight;
        in.input_corner = debug_overlay::kCornerBottomRight;
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.perf.y, kScreenH - kMargin - kPerfH));
        assert(Near(out.input.y, out.perf.y - kGap - kInputH)); // the bottom corners stack upward
    }
}

void HudPlacement() {
    // The HUD is at the top middle.
    {
        debug_overlay::OverlayPlacementInput in = Base();
        in.hud_shown = true;
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.hud.x, (kScreenW - kHudW) * 0.5f));
        assert(Near(out.hud.y, kMargin));
        assert(Near(out.hud.w, kHudW) && Near(out.hud.h, kHudH));
    }
    // A top corner overlay that overlaps it moves down by the HUD's height and the gap.
    {
        debug_overlay::OverlayPlacementInput in = Base();
        in.perf_shown = true;
        in.hud_shown = true;
        in.perf_corner = debug_overlay::kCornerTopLeft;
        in.hud_w = 1200.0f; // the HUD covers the corner
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.hud.x, (kScreenW - 1200.0f) * 0.5f));
        assert(Near(out.perf.y, kMargin + kHudH + kGap));
    }
    // A top corner overlay that does not overlap it stays.
    {
        debug_overlay::OverlayPlacementInput in = Base();
        in.perf_shown = true;
        in.hud_shown = true;
        in.perf_corner = debug_overlay::kCornerTopLeft;
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.perf.y, kMargin));
    }
    // A bottom corner overlay does not move.
    {
        debug_overlay::OverlayPlacementInput in = Base();
        in.perf_shown = true;
        in.hud_shown = true;
        in.perf_corner = debug_overlay::kCornerBottomLeft;
        in.hud_w = 1200.0f;
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.perf.y, kScreenH - kMargin - kPerfH));
    }
    // Two overlays in one top corner with the HUD: both move down, the input below the performance overlay.
    {
        debug_overlay::OverlayPlacementInput in = Base();
        in.perf_shown = true;
        in.input_shown = true;
        in.hud_shown = true;
        in.perf_corner = debug_overlay::kCornerTopLeft;
        in.input_corner = debug_overlay::kCornerTopLeft;
        in.hud_w = 1200.0f;
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.perf.y, kMargin + kHudH + kGap));
        assert(Near(out.input.y, out.perf.y + kPerfH + kGap));
    }
    // Nothing shown: every rect stays at zero.
    {
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(Base());
        assert(Near(out.perf.w, 0.0f) && Near(out.perf.h, 0.0f));
        assert(Near(out.input.w, 0.0f) && Near(out.input.h, 0.0f));
        assert(Near(out.hud.w, 0.0f) && Near(out.hud.h, 0.0f));
    }
}

void DetailedPlacement() {
    const float detailed_w = 680.0f;
    const float detailed_h = 459.0f;
    for (int corner = 0; corner < debug_overlay::kCornerCount; ++corner) {
        debug_overlay::OverlayPlacementInput in = Base();
        in.perf_shown = true;
        in.perf_corner = corner;
        in.perf_w = detailed_w;
        in.perf_h = detailed_h;
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.perf.w, detailed_w));
        assert(Near(out.perf.x, CornerX(corner, detailed_w)));
        assert(Near(out.perf.y, CornerY(corner, detailed_h)));
    }
    // A narrow viewport clamps the panel to screen_w - 2 * margin.
    {
        debug_overlay::OverlayPlacementInput in = Base();
        in.screen_w = 500.0f;
        in.perf_shown = true;
        in.perf_corner = debug_overlay::kCornerTopRight;
        in.perf_w = detailed_w;
        in.perf_h = detailed_h;
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.perf.w, 500.0f - 2.0f * kMargin));
        assert(Near(out.perf.x, kMargin));
        assert(Near(out.perf.y, kMargin));
    }
    // HUD X-overlap moves the detailed panel below the HUD.
    {
        debug_overlay::OverlayPlacementInput in = Base();
        in.perf_shown = true;
        in.hud_shown = true;
        in.perf_corner = debug_overlay::kCornerTopLeft;
        in.perf_w = detailed_w;
        in.perf_h = detailed_h;
        in.hud_w = 1200.0f;
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.perf.y, kMargin + kHudH + kGap));
    }
    // The input display stacks below the detailed panel, after the HUD shift.
    {
        debug_overlay::OverlayPlacementInput in = Base();
        in.perf_shown = true;
        in.input_shown = true;
        in.hud_shown = true;
        in.perf_corner = debug_overlay::kCornerTopLeft;
        in.input_corner = debug_overlay::kCornerTopLeft;
        in.perf_w = detailed_w;
        in.perf_h = detailed_h;
        in.hud_w = 1200.0f;
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.perf.y, kMargin + kHudH + kGap));
        assert(Near(out.input.y, out.perf.y + detailed_h + kGap));
    }
}

void NarrowPlacement() {
    // A screen at or below two margins clamps the panel width to zero.
    {
        debug_overlay::OverlayPlacementInput in = Base();
        in.screen_w = 2.0f * kMargin;
        in.perf_shown = true;
        in.perf_corner = debug_overlay::kCornerTopLeft;
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.perf.w, 0.0f));
        assert(Near(out.perf.x, kMargin));
        assert(Near(out.perf.y, kMargin));
    }
    {
        debug_overlay::OverlayPlacementInput in = Base();
        in.screen_w = 2.0f * kMargin - 8.0f;
        in.perf_shown = true;
        in.perf_corner = debug_overlay::kCornerTopRight;
        const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
        assert(Near(out.perf.w, 0.0f));
        assert(Near(out.perf.x, in.screen_w - kMargin));
        assert(Near(out.perf.y, kMargin));
    }
}

void MinimalStandardPlacement() {
    const int levels[] = {debug_overlay::kLevelMinimal, debug_overlay::kLevelStandard};
    const float heights[] = {153.0f, 204.0f};
    for (int i = 0; i < 2; ++i) {
        const int level = levels[i];
        const float width = debug_overlay::PerfCardWidthPx(level, 1.0f);
        assert(Near(width, 272.0f));
        const float height = heights[i];
        for (int corner = 0; corner < debug_overlay::kCornerCount; ++corner) {
            debug_overlay::OverlayPlacementInput in = Base();
            in.perf_shown = true;
            in.perf_corner = corner;
            in.perf_w = width;
            in.perf_h = height;
            const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
            assert(Near(out.perf.w, width));
            assert(Near(out.perf.x, CornerX(corner, width)));
            assert(Near(out.perf.y, CornerY(corner, height)));
        }
        // A narrow viewport clamps the panel to screen_w - 2 * margin.
        {
            debug_overlay::OverlayPlacementInput in = Base();
            in.screen_w = 250.0f;
            in.perf_shown = true;
            in.perf_corner = debug_overlay::kCornerTopRight;
            in.perf_w = width;
            in.perf_h = height;
            const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
            assert(Near(out.perf.w, 250.0f - 2.0f * kMargin));
            assert(Near(out.perf.x, kMargin));
            assert(Near(out.perf.y, kMargin));
        }
        // HUD X-overlap moves the panel below the HUD; the input stacks below it.
        {
            debug_overlay::OverlayPlacementInput in = Base();
            in.perf_shown = true;
            in.input_shown = true;
            in.hud_shown = true;
            in.perf_corner = debug_overlay::kCornerTopLeft;
            in.input_corner = debug_overlay::kCornerTopLeft;
            in.perf_w = width;
            in.perf_h = height;
            in.hud_w = 1200.0f;
            const debug_overlay::OverlayPlacement out = debug_overlay::PlaceOverlays(in);
            assert(Near(out.perf.y, kMargin + kHudH + kGap));
            assert(Near(out.input.y, out.perf.y + height + kGap));
        }
    }
}

void PerfCardMetrics() {
    assert(debug_overlay::kPerfMinimalWidthPx == 320.0f);
    assert(debug_overlay::kPerfStandardWidthPx == 320.0f);
    assert(debug_overlay::kPerfScale == 0.85f);
    assert(debug_overlay::kPerfMinimalGraphHeightPx == 50.0f);
    assert(debug_overlay::kPerfStandardGraphHeightPx == 64.0f);
    assert(debug_overlay::kPerfCompactRingDiameterPx == 42.0f);
    assert(debug_overlay::kPerfStandardStatsCount == 2);
    assert(Near(debug_overlay::PerfCardWidthPx(debug_overlay::kLevelOff, 1.0f), 0.0f));
    assert(Near(debug_overlay::PerfCardWidthPx(debug_overlay::kLevelMinimal, 1.0f), 272.0f));
    assert(Near(debug_overlay::PerfCardWidthPx(debug_overlay::kLevelStandard, 1.0f), 272.0f));
    assert(Near(debug_overlay::PerfCardWidthPx(debug_overlay::kLevelDetailed, 1.0f), 680.0f));
    assert(Near(debug_overlay::PerfCardWidthPx(debug_overlay::kLevelMinimal, 1.5f), 408.0f));
    assert(Near(debug_overlay::PerfCardWidthPx(debug_overlay::kLevelStandard, 2.0f), 544.0f));
    assert(Near(debug_overlay::PerfCardWidthPx(debug_overlay::kLevelDetailed, 0.5f), 340.0f));
    assert(Near(debug_overlay::PerfCardWidthPx(debug_overlay::kLevelMinimal, 0.0f), 0.0f));
    assert(Near(debug_overlay::PerfCardWidthPx(debug_overlay::kLevelMinimal, -1.0f), 0.0f));
    assert(Near(debug_overlay::PerfCardWidthPx(debug_overlay::kLevelMinimal, NAN), 0.0f));
    assert(Near(debug_overlay::PerfCardWidthPx(debug_overlay::kLevelMinimal, INFINITY), 0.0f));
    assert(Near(debug_overlay::PerfCardWidthPx(-1, 1.0f), 0.0f));
    assert(Near(debug_overlay::PerfCardWidthPx(debug_overlay::kLevelCount, 1.0f), 0.0f));
}

void FormatFallback() {
    const char* const dash = "\xE2\x80\x94";
    char out[64];
    debug_overlay::FormatDashedInt(out, sizeof out, -1, "%d \xC2\xB0" "C");
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatDashedInt(out, sizeof out, 54, "%d \xC2\xB0" "C");
    assert(std::strcmp(out, "54 \xC2\xB0" "C") == 0);
    debug_overlay::FormatDashedInt(out, sizeof out, -1, "%d W");
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatDashedInt(out, sizeof out, 68, "%d W");
    assert(std::strcmp(out, "68 W") == 0);
    debug_overlay::FormatDashedInt(out, sizeof out, -1, "%d MHz");
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatGbTenths(out, sizeof out, -1);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatGbTenths(out, sizeof out, 1536);
    assert(std::strcmp(out, "1.5 GB") == 0);
    debug_overlay::FormatGbPair(out, sizeof out, -1, 32768);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatGbPair(out, sizeof out, 1536, 32768);
    assert(std::strcmp(out, "1.5 GB / 32.0 GB") == 0);
    debug_overlay::FormatGbPair(out, sizeof out, 1536, -1);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatGbPair(out, sizeof out, -1, -1);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatDashedTenths(out, sizeof out, -1.0f, "ms");
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatDashedTenths(out, sizeof out, 2.5f, "ms");
    assert(std::strcmp(out, "2.5 ms") == 0);
    debug_overlay::FormatDashedTenths(out, sizeof out, NAN, "ms");
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatDashedTenths(out, sizeof out, 2.5f, nullptr);
    assert(std::strcmp(out, "2.5") == 0);
    debug_overlay::FormatUptime(out, sizeof out, -1.0f);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatUptime(out, sizeof out, NAN);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatUptime(out, sizeof out, 494.0f);
    assert(std::strcmp(out, "00:08:14") == 0);
    debug_overlay::FormatUptime(out, sizeof out, 0.0f);
    assert(std::strcmp(out, "00:00:00") == 0);
    debug_overlay::FormatUptime(out, sizeof out, 3600.0f);
    assert(std::strcmp(out, "01:00:00") == 0);
    debug_overlay::FormatUptime(out, sizeof out, 3661.0f);
    assert(std::strcmp(out, "01:01:01") == 0);
}

void FormatVramPools() {
    const char* const dash = "\xE2\x80\x94";
    char out[64];
    debug_overlay::FormatMbSize(out, sizeof out, -1);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatMbSize(out, sizeof out, 0);
    assert(std::strcmp(out, "0 MB") == 0);
    debug_overlay::FormatMbSize(out, sizeof out, 512);
    assert(std::strcmp(out, "512 MB") == 0);
    debug_overlay::FormatMbSize(out, sizeof out, 1024);
    assert(std::strcmp(out, "1.0 GB") == 0);
    debug_overlay::FormatMbSize(out, sizeof out, 1536);
    assert(std::strcmp(out, "1.5 GB") == 0);
    out[0] = 'x';
    debug_overlay::FormatMbSize(nullptr, sizeof out, 512);
    debug_overlay::FormatMbSize(out, 0, 512);
    assert(out[0] == 'x');
    debug_overlay::FormatPoolValue(out, sizeof out, -1, 10);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatPoolValue(out, sizeof out, 10, -1);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatPoolValue(out, sizeof out, 0, 0);
    assert(std::strcmp(out, "0 (0 MB)") == 0);
    debug_overlay::FormatPoolValue(out, sizeof out, 12, 256);
    assert(std::strcmp(out, "12 (256 MB)") == 0);
    debug_overlay::FormatPoolValue(out, sizeof out, 40, 1536);
    assert(std::strcmp(out, "40 (1.5 GB)") == 0);
    out[0] = 'x';
    debug_overlay::FormatPoolValue(nullptr, sizeof out, 12, 256);
    debug_overlay::FormatPoolValue(out, 0, 12, 256);
    assert(out[0] == 'x');
}

void FormatTransfers() {
    const char* const dash = "\xE2\x80\x94";
    char out[64];
    // Submits pending: both pending counts with a middle dot, any negative gives the em dash.
    debug_overlay::FormatSubmitsPending(out, sizeof out, -1, 0);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatSubmitsPending(out, sizeof out, 0, -1);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatSubmitsPending(out, sizeof out, -1, -1);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatSubmitsPending(out, sizeof out, 0, 0);
    assert(std::strcmp(out, "0 gfx \xC2\xB7 0 compute") == 0);
    debug_overlay::FormatSubmitsPending(out, sizeof out, 3, 2);
    assert(std::strcmp(out, "3 gfx \xC2\xB7 2 compute") == 0);
    debug_overlay::FormatSubmitsPending(out, sizeof out, INT_MAX, INT_MAX);
    assert(std::strcmp(out, "2147483647 gfx \xC2\xB7 2147483647 compute") == 0);
    out[0] = 'x';
    debug_overlay::FormatSubmitsPending(nullptr, sizeof out, 3, 2);
    debug_overlay::FormatSubmitsPending(out, 0, 3, 2);
    assert(out[0] == 'x');
    // CPU landings / readbacks: the two cumulative totals with a middle dot, any negative gives the em dash.
    debug_overlay::FormatLandingsReadbacks(out, sizeof out, -1, 0);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatLandingsReadbacks(out, sizeof out, 0, -1);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatLandingsReadbacks(out, sizeof out, -1, -1);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatLandingsReadbacks(out, sizeof out, 0, 0);
    assert(std::strcmp(out, "0 \xC2\xB7 0") == 0);
    debug_overlay::FormatLandingsReadbacks(out, sizeof out, 14, 2);
    assert(std::strcmp(out, "14 \xC2\xB7 2") == 0);
    out[0] = 'x';
    debug_overlay::FormatLandingsReadbacks(nullptr, sizeof out, 14, 2);
    debug_overlay::FormatLandingsReadbacks(out, 0, 14, 2);
    assert(out[0] == 'x');
    // Texture uploads: "<count>/f . <rate> MB/s"; an unknown count or a negative or non-finite rate gives the em dash
    // in its part.
    debug_overlay::FormatTextureUploads(out, sizeof out, 4, 1.8f);
    assert(std::strcmp(out, "4/f \xC2\xB7 1.8 MB/s") == 0);
    debug_overlay::FormatTextureUploads(out, sizeof out, 4, -1.0f);
    assert(std::strcmp(out, "4/f \xC2\xB7 \xE2\x80\x94") == 0);
    debug_overlay::FormatTextureUploads(out, sizeof out, 4, NAN);
    assert(std::strcmp(out, "4/f \xC2\xB7 \xE2\x80\x94") == 0);
    debug_overlay::FormatTextureUploads(out, sizeof out, 4, INFINITY);
    assert(std::strcmp(out, "4/f \xC2\xB7 \xE2\x80\x94") == 0);
    debug_overlay::FormatTextureUploads(out, sizeof out, 0, 0.0f);
    assert(std::strcmp(out, "0/f \xC2\xB7 0.0 MB/s") == 0);
    debug_overlay::FormatTextureUploads(out, sizeof out, -1, 1.8f);
    assert(std::strcmp(out, "\xE2\x80\x94 \xC2\xB7 1.8 MB/s") == 0);
    out[0] = 'x';
    debug_overlay::FormatTextureUploads(nullptr, sizeof out, 4, 1.8f);
    debug_overlay::FormatTextureUploads(out, 0, 4, 1.8f);
    assert(out[0] == 'x');
}

void FormatRuntime() {
    const char* const dash = "\xE2\x80\x94";
    char out[64];
    // Pipelines: "<gfx> gfx . <compute> compute", plain numbers, any negative gives the em dash.
    debug_overlay::FormatPipelines(out, sizeof out, -1, 0);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatPipelines(out, sizeof out, 0, -1);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatPipelines(out, sizeof out, 0, 0);
    assert(std::strcmp(out, "0 gfx \xC2\xB7 0 compute") == 0);
    debug_overlay::FormatPipelines(out, sizeof out, 2841, 142);
    assert(std::strcmp(out, "2841 gfx \xC2\xB7 142 compute") == 0);
    debug_overlay::FormatPipelines(out, sizeof out, INT_MAX, INT_MAX);
    assert(std::strcmp(out, "2147483647 gfx \xC2\xB7 2147483647 compute") == 0);
    out[0] = 'x';
    debug_overlay::FormatPipelines(nullptr, sizeof out, 3, 2);
    debug_overlay::FormatPipelines(out, 0, 3, 2);
    assert(out[0] == 'x');
    // Prewarm: "<made> made . <left> left", plain numbers, any negative gives the em dash.
    debug_overlay::FormatPrewarm(out, sizeof out, -1, 0);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatPrewarm(out, sizeof out, 0, -1);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatPrewarm(out, sizeof out, 0, 0);
    assert(std::strcmp(out, "0 made \xC2\xB7 0 left") == 0);
    debug_overlay::FormatPrewarm(out, sizeof out, 1920, 7);
    assert(std::strcmp(out, "1920 made \xC2\xB7 7 left") == 0);
    debug_overlay::FormatPrewarm(out, sizeof out, INT_MAX, INT_MAX);
    assert(std::strcmp(out, "2147483647 made \xC2\xB7 2147483647 left") == 0);
    out[0] = 'x';
    debug_overlay::FormatPrewarm(nullptr, sizeof out, 3, 2);
    debug_overlay::FormatPrewarm(out, 0, 3, 2);
    assert(out[0] == 'x');
    // Pipeline wait: "<mean> ms/f . <hits> hits", an unknown part shows the em dash.
    debug_overlay::FormatPipelineWait(out, sizeof out, 0.0f, 0);
    assert(std::strcmp(out, "0.0 ms/f \xC2\xB7 0 hits") == 0);
    debug_overlay::FormatPipelineWait(out, sizeof out, 1.5f, 1412);
    assert(std::strcmp(out, "1.5 ms/f \xC2\xB7 1412 hits") == 0);
    debug_overlay::FormatPipelineWait(out, sizeof out, -1.0f, 1412);
    assert(std::strcmp(out, "\xE2\x80\x94 \xC2\xB7 1412 hits") == 0);
    debug_overlay::FormatPipelineWait(out, sizeof out, 1.5f, -1);
    assert(std::strcmp(out, "1.5 ms/f \xC2\xB7 \xE2\x80\x94") == 0);
    debug_overlay::FormatPipelineWait(out, sizeof out, NAN, 1412);
    assert(std::strcmp(out, "\xE2\x80\x94 \xC2\xB7 1412 hits") == 0);
    debug_overlay::FormatPipelineWait(out, sizeof out, INFINITY, 1412);
    assert(std::strcmp(out, "\xE2\x80\x94 \xC2\xB7 1412 hits") == 0);
    debug_overlay::FormatPipelineWait(out, sizeof out, 1.5f, INT_MAX);
    assert(std::strcmp(out, "1.5 ms/f \xC2\xB7 2147483647 hits") == 0);
    out[0] = 'x';
    debug_overlay::FormatPipelineWait(nullptr, sizeof out, 1.5f, 1412);
    debug_overlay::FormatPipelineWait(out, 0, 1.5f, 1412);
    assert(out[0] == 'x');
    // Draws / dispatches: "<draws>/f . <dispatches>/f", any negative gives the em dash.
    debug_overlay::FormatDrawsDispatches(out, sizeof out, -1, 0);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatDrawsDispatches(out, sizeof out, 0, -1);
    assert(std::strcmp(out, dash) == 0);
    debug_overlay::FormatDrawsDispatches(out, sizeof out, 0, 0);
    assert(std::strcmp(out, "0/f \xC2\xB7 0/f") == 0);
    debug_overlay::FormatDrawsDispatches(out, sizeof out, 618, 24);
    assert(std::strcmp(out, "618/f \xC2\xB7 24/f") == 0);
    debug_overlay::FormatDrawsDispatches(out, sizeof out, INT_MAX, INT_MAX);
    assert(std::strcmp(out, "2147483647/f \xC2\xB7 2147483647/f") == 0);
    out[0] = 'x';
    debug_overlay::FormatDrawsDispatches(nullptr, sizeof out, 3, 2);
    debug_overlay::FormatDrawsDispatches(out, 0, 3, 2);
    assert(out[0] == 'x');
}

void BoundBadgeRules() {
    assert(std::strcmp(debug_overlay::BoundBadge(45, 41), "CPU-bound") == 0);
    assert(std::strcmp(debug_overlay::BoundBadge(10, 90), "GPU-bound") == 0);
    assert(std::strcmp(debug_overlay::BoundBadge(50, 50), "CPU-bound") == 0);
    assert(debug_overlay::BoundBadge(-1, -1) == nullptr);
    assert(debug_overlay::BoundBadge(-1, 40) == nullptr);
    assert(debug_overlay::BoundBadge(40, -1) == nullptr);
}

void MemoryUsageFractionRules() {
    assert(Near(debug_overlay::MemoryUsageFraction(-1, 32768), 0.0f));
    assert(Near(debug_overlay::MemoryUsageFraction(1024, -1), 0.0f));
    assert(Near(debug_overlay::MemoryUsageFraction(-1, -1), 0.0f));
    assert(Near(debug_overlay::MemoryUsageFraction(0, 0), 0.0f));
    assert(Near(debug_overlay::MemoryUsageFraction(1024, 0), 0.0f));
    assert(Near(debug_overlay::MemoryUsageFraction(0, 32768), 0.0f));
    assert(Near(debug_overlay::MemoryUsageFraction(16384, 32768), 0.5f));
    assert(Near(debug_overlay::MemoryUsageFraction(40000, 32768), 1.0f));
}

void GpuEstimateMsRules() {
    DebugStats stats{};
    stats.frame_last_ms = 16.6f;
    stats.prep_ms = 3.0f;
    stats.pipeline_wait_ms = 1.0f;
    assert(Near(debug_overlay::GpuEstimateMs(stats), 12.6f));
    stats.frame_last_ms = -1.0f;
    stats.prep_ms = -1.0f;
    stats.pipeline_wait_ms = -1.0f;
    assert(Near(debug_overlay::GpuEstimateMs(stats), -1.0f));
    stats.frame_last_ms = 10.0f;
    stats.prep_ms = 6.0f;
    stats.pipeline_wait_ms = 6.0f;
    assert(Near(debug_overlay::GpuEstimateMs(stats), 0.0f));
    stats.frame_last_ms = NAN;
    stats.prep_ms = 0.0f;
    stats.pipeline_wait_ms = 0.0f;
    assert(Near(debug_overlay::GpuEstimateMs(stats), -1.0f));
    stats.frame_last_ms = INFINITY;
    stats.prep_ms = 0.0f;
    stats.pipeline_wait_ms = 0.0f;
    assert(Near(debug_overlay::GpuEstimateMs(stats), -1.0f));
    stats.frame_last_ms = 16.0f;
    stats.prep_ms = NAN;
    stats.pipeline_wait_ms = 1.0f;
    assert(Near(debug_overlay::GpuEstimateMs(stats), -1.0f));
    stats.prep_ms = 2.0f;
    stats.pipeline_wait_ms = NAN;
    assert(Near(debug_overlay::GpuEstimateMs(stats), -1.0f));
}

void Rows() {
    assert(debug_overlay::PerfRowCount(debug_overlay::kLevelOff, 0) == 0);
    // Minimal: header and the bottom row of rings with RAM/VRAM.
    assert(debug_overlay::PerfRowCount(debug_overlay::kLevelMinimal, 0) == 2);
    // Standard: header, stats, latency, rings, RAM and VRAM.
    assert(debug_overlay::PerfRowCount(debug_overlay::kLevelStandard, 0) == 6);
    // Detailed: Load, Memory, Prep/busy, Waits/uploads, Render, Scaling, Anti-aliasing,
    // Frame limit, V-sync (the Upscaler row adds one while it shows).
    assert(debug_overlay::PerfRowCount(debug_overlay::kLevelDetailed, 0) == 9);
    assert(debug_overlay::PerfRowCount(debug_overlay::kLevelDetailed, 1) == 10);
    assert(debug_overlay::PerfRowCount(debug_overlay::kLevelMinimal, 1) ==
           debug_overlay::PerfRowCount(debug_overlay::kLevelMinimal, 0));
    assert(debug_overlay::PerfRowCount(debug_overlay::kLevelStandard, 1) ==
           debug_overlay::PerfRowCount(debug_overlay::kLevelStandard, 0));
    assert(debug_overlay::PerfRowCount(debug_overlay::kLevelMinimal, 0) <
           debug_overlay::PerfRowCount(debug_overlay::kLevelStandard, 0));
    assert(debug_overlay::PerfRowCount(debug_overlay::kLevelStandard, 0) <
           debug_overlay::PerfRowCount(debug_overlay::kLevelDetailed, 0));
    assert(debug_overlay::PerfRowCount(debug_overlay::kLevelDetailed, 1) ==
           debug_overlay::PerfRowCount(debug_overlay::kLevelDetailed, 0) + 1);
}

// The width of a text at 10 pixels for each byte.
float TenPxPerByte(const char* text, void* ctx) {
    (void)ctx;
    return 10.0f * static_cast<float>(std::strlen(text));
}

void UpscalerText() {
    char out[64];
    // Render: no upscaler keeps the output's resolution.
    debug_overlay::FormatRenderValue(out, sizeof out, debug_overlay::kFrameUpscalerNone,
                                     debug_overlay::kFrameQualityNative, 1280, 720, 1920, 1080);
    assert(std::strcmp(out, "1920 x 1080") == 0);
    // Render: an upscaler at Native with equal extents keeps the resolution.
    debug_overlay::FormatRenderValue(out, sizeof out, debug_overlay::kFrameUpscalerFsr,
                                     debug_overlay::kFrameQualityNative, 1920, 1080, 1920, 1080);
    assert(std::strcmp(out, "1920 x 1080") == 0);
    // Render: a 3/4 extent ratio at Quality shows its input, then its output.
    debug_overlay::FormatRenderValue(out, sizeof out, debug_overlay::kFrameUpscalerFsr,
                                     debug_overlay::kFrameQualityQuality, 1440, 810, 1920, 1080);
    assert(std::strcmp(out, "1440x810 -> 1920x1080") == 0);
    // Render: an upscaler at a quality other than Native with equal extents shows one extent, no arrow.
    debug_overlay::FormatRenderValue(out, sizeof out, debug_overlay::kFrameUpscalerSpatial,
                                     debug_overlay::kFrameQualityQuality, 1920, 1080, 1920, 1080);
    assert(std::strcmp(out, "1920 x 1080") == 0);
    // Render: an upscaler at Native shows the output extent, no arrow, even when the extents differ.
    debug_overlay::FormatRenderValue(out, sizeof out, debug_overlay::kFrameUpscalerSpatial,
                                     debug_overlay::kFrameQualityNative, 1280, 720, 1920, 1080);
    assert(std::strcmp(out, "1920 x 1080") == 0);
    // The Upscaler row's value for each name and quality.
    const struct {
        int upscaler;
        const char* name;
    } names[] = {{debug_overlay::kFrameUpscalerDlss, "DLSS"},
                 {debug_overlay::kFrameUpscalerFsr, "FSR"},
                 {debug_overlay::kFrameUpscalerXess, "XeSS"},
                 {debug_overlay::kFrameUpscalerSpatial, "Spatial"}};
    const char* qualities[] = {"Native", "Quality", "Balanced", "Performance", "Ultra Performance"};
    for (const auto& name : names) {
        for (int q = 0; q < 5; ++q) {
            debug_overlay::FormatUpscalerValue(out, sizeof out, name.upscaler, q);
            char want[64];
            std::snprintf(want, sizeof want, "%s \xC2\xB7 %s", name.name, qualities[q]);
            assert(std::strcmp(out, want) == 0);
        }
    }
    // A 3/4 quality mode gives the quality name on the Upscaler row.
    debug_overlay::FormatUpscalerValue(out, sizeof out, debug_overlay::kFrameUpscalerFsr,
                                       debug_overlay::kFrameQualityQuality);
    assert(std::strcmp(out, "FSR \xC2\xB7 Quality") == 0);
    // No upscaler: no Upscaler row and no value.
    assert(!debug_overlay::UpscalerRowShown(debug_overlay::kFrameUpscalerNone));
    debug_overlay::FormatUpscalerValue(out, sizeof out, debug_overlay::kFrameUpscalerNone,
                                       debug_overlay::kFrameQualityNative);
    assert(out[0] == '\0');
}

void HudWrap() {
    char out[96];
    // A list that fits gives one line.
    assert(debug_overlay::HudWrapText("a=1, b=2", 200.0f, TenPxPerByte, nullptr, out, sizeof out) == 1);
    assert(std::strcmp(out, "Debug on: a=1, b=2") == 0);
    // A list that is too wide breaks between the items; the second line starts with the item.
    assert(debug_overlay::HudWrapText("a=1, b=2", 150.0f, TenPxPerByte, nullptr, out, sizeof out) == 2);
    assert(std::strcmp(out, "Debug on: a=1\nb=2") == 0);
    // An item wider than the maximum stays on its own line.
    assert(debug_overlay::HudWrapText("a=1, very_long_item=1", 150.0f, TenPxPerByte, nullptr, out, sizeof out) == 2);
    assert(std::strcmp(out, "Debug on: a=1\nvery_long_item=1") == 0);
    // An empty and a NULL list give no HUD: 0 lines.
    assert(debug_overlay::HudWrapText("", 150.0f, TenPxPerByte, nullptr, out, sizeof out) == 0);
    assert(out[0] == '\0');
    assert(debug_overlay::HudWrapText(nullptr, 150.0f, TenPxPerByte, nullptr, out, sizeof out) == 0);
    // An item over the 127-byte limit is cut: it ends with the mark at 127 bytes.
    {
        char list[136];
        std::memset(list, 'x', 135);
        list[135] = '\0';
        char cut_out[160];
        assert(debug_overlay::HudWrapText(list, 100000.0f, TenPxPerByte, nullptr, cut_out, sizeof cut_out) == 1);
        assert(std::strlen(cut_out) == 10 + 127);
        assert(std::strncmp(cut_out, "Debug on: ", 10) == 0);
        assert(cut_out[10 + 127] == '\0');
        assert(std::strcmp(cut_out + 10 + 127 - 3, "...") == 0);
    }
    // A cut item does not stop the wrap: the next item follows the mark.
    {
        char list[144];
        std::memset(list, 'y', 135);
        list[135] = ',';
        list[136] = ' ';
        list[137] = 'b';
        list[138] = '=';
        list[139] = '2';
        list[140] = '\0';
        char cut_out[160];
        const int lines = debug_overlay::HudWrapText(list, 100000.0f, TenPxPerByte, nullptr, cut_out,
                                                     sizeof cut_out);
        assert(lines == 1);
        char want[143];
        std::memcpy(want, "Debug on: ", 10);
        std::memset(want + 10, 'y', 124);
        std::memcpy(want + 10 + 124, "...", 3);
        std::memcpy(want + 10 + 124 + 3, ", b=2", 5);
        want[142] = '\0';
        assert(std::strcmp(cut_out, want) == 0);
        assert(std::strlen(cut_out) == 142);
    }
    // A buffer too small for all items cuts with the mark, adds no item after
    // the cut, keeps the NUL, and returns the lines that are in the text.
    {
        char small_out[20];
        const int lines = debug_overlay::HudWrapText("a=1, b=2, c=3", 150.0f, TenPxPerByte, nullptr, small_out,
                                                     sizeof small_out);
        assert(std::strcmp(small_out, "Debug on: a=1\nb=...") == 0);
        assert(std::strlen(small_out) == 19);
        assert(small_out[19] == '\0');
        assert(std::strstr(small_out, "c=3") == nullptr);
        int newlines = 0;
        for (const char* p = small_out; *p != '\0'; ++p)
            if (*p == '\n') newlines += 1;
        assert(lines == 2 && lines == newlines + 1);
    }
    // A buffer of exact size for the text has no mark and holds all items.
    {
        char exact_out[19];
        const int lines = debug_overlay::HudWrapText("a=1, b=2", 200.0f, TenPxPerByte, nullptr, exact_out,
                                                     sizeof exact_out);
        assert(lines == 1);
        assert(std::strcmp(exact_out, "Debug on: a=1, b=2") == 0);
        assert(std::strlen(exact_out) == 18);
        assert(exact_out[18] == '\0');
        assert(std::strstr(exact_out, "...") == nullptr);
    }
    // The line count of a normal wrap is the newlines in the text plus one.
    {
        char wrap_out[96];
        const int lines = debug_overlay::HudWrapText("a=1, b=2, c=3", 60.0f, TenPxPerByte, nullptr, wrap_out,
                                                     sizeof wrap_out);
        assert(std::strcmp(wrap_out, "Debug on: a=1\nb=2\nc=3") == 0);
        int newlines = 0;
        for (const char* p = wrap_out; *p != '\0'; ++p)
            if (*p == '\n') newlines += 1;
        assert(lines == 3 && lines == newlines + 1);
    }
}

} // namespace

int main() {
    PerfAlone();
    InputAlone();
    SameCorner();
    HudPlacement();
    DetailedPlacement();
    NarrowPlacement();
    MinimalStandardPlacement();
    PerfCardMetrics();
    FormatFallback();
    FormatVramPools();
    FormatTransfers();
    FormatRuntime();
    MemoryUsageFractionRules();
    BoundBadgeRules();
    GpuEstimateMsRules();
    Rows();
    UpscalerText();
    HudWrap();
    std::puts("debug_overlays_layout passed");
    return 0;
}

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The three debug overlays over the game (debug_overlays.h): the performance
// overlay, the input display and the HUD. They draw only while the engine menu
// is closed and take no input.

#include "nx/gpu/vk/debug_overlays.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "nx/gpu/vk/debug_overlays_layout.h"
#include "nx/gpu/vk/debug_stats.h"
#include "nx/gpu/vk/aa_label.h"
#include "nx/gpu/vk/engine_menu.h"
#include "nx/gpu/vk/imgui_text.h"
#include "nx/gpu/vk/md3/md3_motion.h"
#include "nx/gpu/vk/md3/md3_theme.h"
#include "nx/gpu/vk/md3/md3_widgets.h"
// The runtime's C headers have no extern "C" guard: a C++ unit needs the block.
extern "C" {
#include "common/utilities/build_info.h"
#include "nx/runtime/platform/hud.h"
#include "nx/runtime/platform/stats.h"
#include "nx/runtime/platform/vpad.h"
}

namespace debug_overlay {
namespace {

// Overlay sizes, alphas, durations and counts in pixels at 1080p (or their own
// unit). Each pixel value is multiplied by the theme scale.
constexpr float kOverlayMarginPx = 16.0f;
constexpr float kOverlayGapPx = 8.0f;
constexpr float kOverlayCardAlpha = 0.85f;
constexpr float kOverlayCardPaddingPx = 12.0f;
constexpr float kOverlayCardCornerPx = 12.0f;
constexpr int kOverlayFadeMs = 150;

constexpr float kPerfDetailedPadXPx = 18.0f;
constexpr float kPerfDetailedPadYPx = 16.0f;
constexpr float kPerfDetailedColumnGapPx = 24.0f;
constexpr float kPerfDetailedSectionGapPx = 13.0f;
constexpr float kPerfMinimalSectionGapPx = 11.0f;
constexpr float kPerfDetailedBlockGapPx = 6.0f;
constexpr float kPerfDetailedListGapPx = 4.0f;
constexpr float kPerfDetailedKvGapPx = 4.0f;
constexpr float kPerfDetailedGraphHeightPx = 64.0f;
constexpr float kPerfDetailedGraphPadXPx = 8.0f;
constexpr float kPerfDetailedGraphPadYPx = 5.0f;
constexpr float kPerfDetailedFpsPx = 34.0f;
constexpr float kPerfDetailedFpsUnitGapPx = 6.0f;
constexpr float kPerfDetailedBadgePadXPx = 8.0f;
constexpr float kPerfDetailedBadgePadYPx = 1.0f;
constexpr float kPerfDetailedBadgeCornerPx = 6.0f;
constexpr float kPerfDetailedBadgeGapPx = 7.0f;
constexpr float kPerfDetailedHeaderMsGapPx = 2.0f;
constexpr float kPerfDetailedRingLabelGapPx = 3.0f;
constexpr float kPerfDetailedRingGapPx = 12.0f;
constexpr float kPerfDetailedDotPx = 7.0f;
constexpr float kPerfDetailedLegendGapPx = 12.0f;
constexpr float kPerfDetailedLegendItemGapPx = 5.0f;
constexpr float kPerfDetailedStatGapXPx = 12.0f;
constexpr float kPerfDetailedStatGapYPx = 8.0f;
constexpr float kPerfDetailedChipGapXPx = 6.0f;
constexpr float kPerfDetailedChipGapYPx = 4.0f;
constexpr float kPerfDetailedChipPadXPx = 8.0f;
constexpr float kPerfDetailedChipPadYPx = 1.0f;
constexpr float kPerfDetailedChipCornerPx = 6.0f;
constexpr float kPerfDetailedOtherBarAlpha = 0.42f;
constexpr float kPerfDetailedGraphTroughAlpha = 0.55f;
constexpr int kPerfDetailedStatsCols = 3;
constexpr int kPerfDetailedStatsCount = 6;
constexpr int kPerfDetailedChipMax = 4;
constexpr float kPerfFpsLargePx = 28.0f;

static_assert(kPerfCompactRingDiameterPx == md3::kRingGaugeCompactDiameterPx,
              "the compact ring metric matches the MD3 widget");
static_assert(kPerfStandardStatsCount == 2, "the Standard stats row has two items");

constexpr float kShowcaseWidthPx = 220.0f;
constexpr float kShowcaseHeightPx = 120.0f;
constexpr float kShowcaseRingPx = 15.0f;
constexpr float kShowcaseDotPx = 6.0f;
constexpr float kShowcaseTravelPx = 10.0f;
constexpr float kStickLeftXPx = 34.0f;
constexpr float kStickRightXPx = 186.0f;
constexpr float kStickYPx = 92.0f;
constexpr float kDpadCenterXPx = 34.0f;
constexpr float kDpadCenterYPx = 46.0f;
constexpr float kDpadArmPx = 14.0f;
constexpr float kDpadThickPx = 10.0f;
constexpr float kDpadRoundPx = 2.0f;
constexpr float kFaceCenterXPx = 186.0f;
constexpr float kFaceCenterYPx = 46.0f;
constexpr float kFaceRadiusPx = 8.0f;
constexpr float kFaceOffsetPx = 14.0f;
constexpr float kFaceLetterPx = 11.0f;
constexpr float kPillWidthPx = 38.0f;
constexpr float kPillHeightPx = 11.0f;
constexpr float kPillLetterPx = 9.0f;
constexpr float kPillLeftXPx = 8.0f;
constexpr float kPillRightXPx = 174.0f;
constexpr float kPillTopYPx = 2.0f;
constexpr float kPillRowGapPx = 13.0f;
constexpr float kSmallButtonCenterXPx = 98.0f;
constexpr float kSmallButtonCenterYPx = 10.0f;
constexpr float kSmallButtonGapPx = 24.0f;
constexpr float kSmallButtonRadiusPx = 6.0f;
constexpr float kSmallButtonGlyphPx = 11.0f;
constexpr float kShowcaseOutlinePx = 2.0f;

constexpr float kHudMaxWidthRatio = 0.6f;
constexpr float kHudLineGapPx = 2.0f;
// Each wrap replaces ", " (2 bytes) with "\n" (1 byte), so newlines never grow
// the list; the lead is the only gain. kHudTextMax holds that, the list and a NUL.
constexpr int kHudTextMax = HUD_DEBUG_MAX + static_cast<int>(sizeof(HUD_DEBUG_LEAD)) - 1;
constexpr int kHudLineMax = 768;

constexpr int kValueTextMax = 32;
constexpr int kLineTextMax = 192;
constexpr float kGameTargetMs = 1000.0f / 30.0f;
constexpr float kMillisecondsPerSecond = 1000.0f;
const char* const kUnknownValue = "\xE2\x80\x94"; // em dash

// The HidNpadButton bits of the controls that the input display shows.
constexpr unsigned kButtonA = 1u << 0;
constexpr unsigned kButtonB = 1u << 1;
constexpr unsigned kButtonX = 1u << 2;
constexpr unsigned kButtonY = 1u << 3;
constexpr unsigned kButtonL = 1u << 6;
constexpr unsigned kButtonR = 1u << 7;
constexpr unsigned kButtonZL = 1u << 8;
constexpr unsigned kButtonZR = 1u << 9;
constexpr unsigned kButtonPlus = 1u << 10;
constexpr unsigned kButtonMinus = 1u << 11;
constexpr unsigned kButtonLeft = 1u << 12;
constexpr unsigned kButtonUp = 1u << 13;
constexpr unsigned kButtonRight = 1u << 14;
constexpr unsigned kButtonDown = 1u << 15;

// The tween keys of the overlay fades. The high range keeps them away from the
// widget keys, which mix a widget id with a salt.
constexpr md3::TweenId kPerfFadeTweenId = 0x4D4F0001u;
constexpr md3::TweenId kInputFadeTweenId = 0x4D4F0002u;
constexpr md3::TweenId kHudFadeTweenId = 0x4D4F0003u;

struct InputState {
    bool a, b, x, y, l, r, zl, zr, minus, plus, up, down, left, right;
    float lx, ly, rx, ry; // right and down positive
};

float g_perf_alpha;
float g_input_alpha;
float g_hud_alpha;
int g_perf_last_level;
bool g_fades_started;
char g_hud_text[kHudTextMax];
int g_hud_lines;

float TextWidth(const char* text, float px) {
    ImFont* font = ImGui::GetFont();
    if (font == nullptr || text == nullptr) return 0.0f;
    return font->CalcTextSizeA(px, FLT_MAX, 0.0f, text).x;
}

// The width function of the HUD wrap: the text at the font size in ctx.
float HudTextWidth(const char* text, void* ctx) { return TextWidth(text, *static_cast<const float*>(ctx)); }

ImVec2 TextSize(const char* text, float px) {
    ImFont* font = ImGui::GetFont();
    if (font == nullptr || text == nullptr) return ImVec2(0.0f, px);
    return font->CalcTextSizeA(px, FLT_MAX, 0.0f, text);
}

// The distance from the top of a line at px to its baseline.
float TextAscent(ImFont* font, float px) {
    if (font == nullptr) return px;
    ImFontBaked* baked = font->GetFontBaked(px);
    return baked != nullptr ? baked->Ascent : px;
}

void TextAt(ImDrawList* draw, const char* text, ImVec2 pos, float px, ImU32 color, float alpha) {
    ImFont* font = ImGui::GetFont();
    if (draw == nullptr || font == nullptr || text == nullptr) return;
    draw->AddText(font, px, pos, md3::FadeColor(color, alpha), text);
}

void TextRightAt(ImDrawList* draw, const char* text, float right, float y, float px, ImU32 color, float alpha) {
    TextAt(draw, text, ImVec2(right - TextWidth(text, px), y), px, color, alpha);
}

void TextCentered(ImDrawList* draw, const char* text, const ImVec2& center, float px, ImU32 color, float alpha) {
    const ImVec2 size = TextSize(text, px);
    TextAt(draw, text, ImVec2(center.x - size.x * 0.5f, center.y - size.y * 0.5f), px, color, alpha);
}

float TextWidthFont(const char* text, float px, ImFont* font) {
    if (font == nullptr || text == nullptr) return 0.0f;
    return font->CalcTextSizeA(px, FLT_MAX, 0.0f, text).x;
}

float LineHeight(float px) { return TextSize("Ag", px).y; }

void MediumTextAt(const char* text, ImVec2 pos, float px, ImU32 color, float alpha) {
    md3::DrawTextAt(text, pos, px, color, alpha, md3::CurrentTheme().medium_font);
}

void MediumTextRightAt(const char* text, float right, float y, float px, ImU32 color, float alpha) {
    const float width = TextWidthFont(text, px, md3::CurrentTheme().medium_font);
    MediumTextAt(text, ImVec2(right - width, y), px, color, alpha);
}

// Calls visit for each line of a wrapped HUD text, without the "\n".
template <typename Visit>
void ForEachHudLine(const char* text, Visit visit) {
    const char* cursor = text;
    while (cursor != nullptr && *cursor != '\0') {
        const char* end = std::strchr(cursor, '\n');
        const size_t length = end != nullptr ? static_cast<size_t>(end - cursor) : std::strlen(cursor);
        char buffer[kHudLineMax];
        const size_t copy = length < sizeof(buffer) - 1 ? length : sizeof(buffer) - 1;
        std::memcpy(buffer, cursor, copy);
        buffer[copy] = 0;
        visit(buffer);
        cursor = end != nullptr ? end + 1 : cursor + length;
    }
}

void DrawOverlayCard(ImDrawList* draw, const ImVec2& pos, const ImVec2& size, float alpha, uint32_t color,
                     float corner) {
    draw->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y),
                        md3::FadeColor(md3::ToImU32(color), kOverlayCardAlpha * alpha), corner);
}

void BeginOverlayWindow(const char* id, const ImVec2& pos, const ImVec2& size) {
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
    ImGui::Begin(id, nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground);
}

void EndOverlayWindow() {
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

struct DetailedMetrics {
    float section_gap, block_gap, list_gap, kv_gap;
    float line_medium, line_large, line_title;
    float badge_height, header_height, graph_height;
    float stat_cell_height, stats_height;
    float bar_height, latency_height;
    float ring_height, header_section_height;
    float cpu_height;
    float gpu_kv_height, gpu_visual_height, chips_height, chip_height, gpu_height;
    float memory_height, vram_height, transfers_height, runtime_height, footer_height;
};

// A copy of the theme with the whole performance panel scaled by kPerfScale.
md3::Theme PerfTheme(const md3::Theme& base) {
    md3::Theme scaled = base;
    const float f = kPerfScale;
    scaled.scale = base.scale * f;
    scaled.corner_small = base.corner_small * f;
    scaled.corner_medium = base.corner_medium * f;
    scaled.corner_large = base.corner_large * f;
    scaled.title_large = base.title_large * f;
    scaled.headline_medium = base.headline_medium * f;
    scaled.title_medium = base.title_medium * f;
    scaled.body_large = base.body_large * f;
    scaled.body_medium = base.body_medium * f;
    scaled.label_large = base.label_large * f;
    scaled.label_medium = base.label_medium * f;
    return scaled;
}

float DetailedSectionHeaderHeight(const md3::Theme& theme, const char* meta) {
    float height = md3::kSectionHeaderAccentHeightPx * theme.scale;
    height = std::max(height, LineHeight(theme.label_large));
    if (meta != nullptr) height = std::max(height, LineHeight(theme.label_medium));
    return height + md3::kSectionHeaderBottomPx * theme.scale;
}

void DetailedChipsForFrame(const ImguiFrame& frame, const char* chips[kPerfDetailedChipMax]) {
    chips[0] = aa_label(frame.anti_aliasing, frame.aa_frame, frame.aa_reason);
    chips[1] = frame.scaling_filter == 1 ? "Bicubic" : "Bilinear";
    chips[2] = frame.fps_limit != nullptr ? frame.fps_limit : kUnknownValue;
    chips[3] = frame.vsync == 2 ? "On (Mailbox)" : frame.vsync ? "On (FIFO)" : "Off";
}

int DetailedChipRows(const md3::Theme& theme, float width, const char* const* chips, int count) {
    const float pad_x = kPerfDetailedChipPadXPx * theme.scale;
    const float gap_x = kPerfDetailedChipGapXPx * theme.scale;
    float chip_x = 0.0f;
    int rows = 0;
    for (int i = 0; i < count; ++i) {
        if (chips[i] == nullptr) continue;
        const float chip_w = TextWidth(chips[i], theme.label_medium) + 2.0f * pad_x;
        if (rows > 0 && chip_x + chip_w > width) {
            rows += 1;
            chip_x = 0.0f;
        }
        if (rows == 0) rows = 1;
        chip_x += chip_w + gap_x;
    }
    return rows;
}

DetailedMetrics ComputeDetailedMetrics(const md3::Theme& theme, float width, const char* const* chips, int count) {
    const float s = theme.scale;
    DetailedMetrics m{};
    m.section_gap = kPerfDetailedSectionGapPx * s;
    m.block_gap = kPerfDetailedBlockGapPx * s;
    m.list_gap = kPerfDetailedListGapPx * s;
    m.kv_gap = kPerfDetailedKvGapPx * s;
    m.line_medium = LineHeight(theme.label_medium);
    m.line_large = LineHeight(theme.label_large);
    m.line_title = LineHeight(theme.title_medium);
    m.badge_height = m.line_medium + 2.0f * kPerfDetailedBadgePadYPx * s;
    m.header_height = std::max(kPerfDetailedFpsPx * s,
                               m.line_title + kPerfDetailedHeaderMsGapPx * s + m.badge_height);
    m.graph_height = kPerfDetailedGraphHeightPx * s;
    m.stat_cell_height = m.line_title + m.line_medium;
    m.stats_height = 2.0f * m.stat_cell_height + kPerfDetailedStatGapYPx * s;
    m.bar_height = md3::kSegmentedBarHeightPx * s;
    m.latency_height = m.line_large + m.block_gap + m.bar_height + m.block_gap + m.line_medium;
    m.ring_height = md3::kRingGaugeDiameterPx * s + kPerfDetailedRingLabelGapPx * s + m.line_medium;
    m.header_section_height = DetailedSectionHeaderHeight(theme, nullptr);
    m.cpu_height = m.header_section_height + m.ring_height + m.block_gap + m.line_medium;
    m.gpu_kv_height = 3.0f * m.line_medium + 2.0f * m.kv_gap;
    m.gpu_visual_height = std::max(m.ring_height, m.gpu_kv_height);
    m.chip_height = m.line_medium + 2.0f * kPerfDetailedChipPadYPx * s;
    const int chip_rows = DetailedChipRows(theme, width, chips, count);
    m.chips_height = chip_rows > 0
                         ? static_cast<float>(chip_rows) * m.chip_height +
                               static_cast<float>(chip_rows - 1) * kPerfDetailedChipGapYPx * s
                         : 0.0f;
    m.gpu_height = m.header_section_height + m.gpu_visual_height + m.list_gap + m.line_medium + m.list_gap +
                   m.chips_height;
    m.memory_height = m.header_section_height + m.line_large + m.block_gap + m.bar_height + m.list_gap +
                      m.line_medium + m.block_gap + m.line_large + m.block_gap + m.bar_height;
    m.vram_height = m.header_section_height + m.bar_height + m.block_gap + 6.0f * m.line_medium + 5.0f * m.kv_gap;
    m.transfers_height = m.header_section_height + 3.0f * m.line_medium + 2.0f * m.kv_gap;
    m.runtime_height = m.header_section_height + 4.0f * m.line_medium + 3.0f * m.kv_gap;
    m.footer_height = m.line_medium;
    return m;
}

float DetailedLeftHeight(const DetailedMetrics& m) {
    return m.header_height + m.graph_height + m.stats_height + m.latency_height + m.cpu_height + m.gpu_height +
           5.0f * m.section_gap;
}

float DetailedRightHeight(const DetailedMetrics& m) {
    return m.memory_height + m.vram_height + m.transfers_height + m.runtime_height + m.footer_height +
           4.0f * m.section_gap;
}

struct MinimalMetrics {
    float section_gap, line_medium, line_title;
    float badge_height, header_height, graph_height;
    float ring_height, kv_gap, bottom_height;
};

MinimalMetrics ComputeMinimalMetrics(const md3::Theme& theme) {
    const float s = theme.scale;
    MinimalMetrics m{};
    m.section_gap = kPerfMinimalSectionGapPx * s;
    m.line_medium = LineHeight(theme.label_medium);
    m.line_title = LineHeight(theme.title_medium);
    m.badge_height = m.line_medium + 2.0f * kPerfDetailedBadgePadYPx * s;
    m.header_height = std::max(kPerfFpsLargePx * s,
                               m.line_title + kPerfDetailedHeaderMsGapPx * s + m.badge_height);
    m.graph_height = kPerfMinimalGraphHeightPx * s;
    m.ring_height = kPerfCompactRingDiameterPx * s + kPerfDetailedRingLabelGapPx * s + m.line_medium;
    m.kv_gap = kPerfDetailedKvGapPx * s;
    m.bottom_height = std::max(m.ring_height, 2.0f * m.line_medium + m.kv_gap);
    return m;
}

float MinimalHeight(const MinimalMetrics& m) {
    return m.header_height + m.graph_height + m.bottom_height + 2.0f * m.section_gap;
}

DetailedMetrics ComputeStandardMetrics(const md3::Theme& theme) {
    const float s = theme.scale;
    DetailedMetrics m{};
    m.section_gap = kPerfDetailedSectionGapPx * s;
    m.block_gap = kPerfDetailedBlockGapPx * s;
    m.kv_gap = kPerfDetailedKvGapPx * s;
    m.line_medium = LineHeight(theme.label_medium);
    m.line_large = LineHeight(theme.label_large);
    m.line_title = LineHeight(theme.title_medium);
    m.badge_height = m.line_medium + 2.0f * kPerfDetailedBadgePadYPx * s;
    m.header_height = std::max(kPerfDetailedFpsPx * s,
                               m.line_title + kPerfDetailedHeaderMsGapPx * s + m.badge_height);
    m.graph_height = kPerfStandardGraphHeightPx * s;
    m.stat_cell_height = m.line_title + m.line_medium;
    m.stats_height = m.stat_cell_height;
    m.bar_height = md3::kSegmentedBarHeightPx * s;
    m.latency_height = m.line_large + m.block_gap + m.bar_height;
    m.ring_height = kPerfCompactRingDiameterPx * s + kPerfDetailedRingLabelGapPx * s + m.line_medium;
    m.memory_height = 2.0f * m.line_medium + m.kv_gap;
    return m;
}

float StandardHeight(const DetailedMetrics& m) {
    return m.header_height + m.graph_height + m.stats_height + m.latency_height + m.ring_height + m.memory_height +
           5.0f * m.section_gap;
}

void PerfCardSize(int level, float scale, const ImguiFrame* frame, float viewport_width, float* width,
                  float* height) {
    const md3::Theme& theme = md3::CurrentTheme();
    const float card_width = PerfCardWidthPx(level, scale);
    if (width != nullptr) *width = card_width;
    if (height == nullptr) return;
    const md3::Theme perf_theme = PerfTheme(theme);
    if (level == kLevelDetailed) {
        float panel_w = card_width;
        const float limit = viewport_width - 2.0f * kOverlayMarginPx * scale;
        if (!(panel_w <= limit)) panel_w = limit;
        if (!(panel_w > 0.0f)) panel_w = 0.0f;
        const float pad_x = kPerfDetailedPadXPx * perf_theme.scale;
        const float column_gap = kPerfDetailedColumnGapPx * perf_theme.scale;
        const float col_w = (panel_w - 2.0f * pad_x - column_gap) * 0.5f;
        const char* chips[kPerfDetailedChipMax] = {};
        if (frame != nullptr) DetailedChipsForFrame(*frame, chips);
        const DetailedMetrics m = ComputeDetailedMetrics(perf_theme, col_w, chips, kPerfDetailedChipMax);
        const float left = DetailedLeftHeight(m);
        const float right = DetailedRightHeight(m);
        *height = 2.0f * kPerfDetailedPadYPx * perf_theme.scale + std::max(left, right);
        return;
    }
    if (level == kLevelStandard) {
        *height = 2.0f * kPerfDetailedPadYPx * perf_theme.scale + StandardHeight(ComputeStandardMetrics(perf_theme));
        return;
    }
    if (level == kLevelMinimal) {
        *height = 2.0f * kPerfDetailedPadYPx * perf_theme.scale + MinimalHeight(ComputeMinimalMetrics(perf_theme));
        return;
    }
    *height = 0.0f;
}

void ShowcaseCardSize(float scale, float* width, float* height) {
    const float pad = kOverlayCardPaddingPx * scale;
    if (width != nullptr) *width = kShowcaseWidthPx * scale + 2.0f * pad;
    if (height != nullptr) *height = kShowcaseHeightPx * scale + 2.0f * pad;
}

void FrameTimes(char* out, size_t size, const DebugStats& stats) {
    char last[kValueTextMax], max[kValueTextMax];
    FormatDashedTenths(last, sizeof last, stats.frame_last_ms, nullptr);
    FormatDashedTenths(max, sizeof max, stats.frame_max_ms, nullptr);
    std::snprintf(out, size, "%s / %s ms", last, max);
}

void FormatFpsFromMs(char* out, size_t size, float ms) {
    if (out == nullptr || size == 0) return;
    if (!std::isfinite(ms) || ms <= 0.0f)
        std::snprintf(out, size, "%s", kUnknownValue);
    else
        std::snprintf(out, size, "%.0f", 1000.0 / static_cast<double>(ms));
}

void FormatMsFromFps(char* out, size_t size, float fps) {
    if (out == nullptr || size == 0) return;
    if (!std::isfinite(fps) || fps <= 0.0f)
        std::snprintf(out, size, "%s", kUnknownValue);
    else
        std::snprintf(out, size, "%.1f", 1000.0 / static_cast<double>(fps));
}

void FormatPercentFloat(char* out, size_t size, float percent) {
    if (out == nullptr || size == 0) return;
    if (!std::isfinite(percent) || percent < 0.0f)
        std::snprintf(out, size, "%s", kUnknownValue);
    else
        std::snprintf(out, size, "%.0f%%", static_cast<double>(percent));
}

void DrawSegmentedBarAt(const ImVec2& pos, const float* fractions, const ImU32* colors, int count, float width,
                        float budget_tick, float alpha, const md3::Theme& theme) {
    ImGui::SetCursorScreenPos(pos);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    md3::SegmentedBar(fractions, colors, count, width, budget_tick, theme.scale);
    ImGui::PopStyleVar();
}

void DrawRingGaugeAt(const ImVec2& pos, float fraction, md3::RingGaugeSize size, ImU32 color,
                     const char* percent_text, float alpha, const md3::Theme& theme) {
    ImGui::SetCursorScreenPos(pos);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    md3::RingGauge(fraction, size, color, percent_text, theme.scale);
    ImGui::PopStyleVar();
}

float DrawSectionHeaderAt(float x, float y, const char* title, const char* meta, uint32_t accent, float alpha,
                          const md3::Theme& theme) {
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    md3::SectionHeader(title, meta, md3::ToImU32(accent), theme.scale);
    ImGui::PopStyleVar();
    return y + DetailedSectionHeaderHeight(theme, meta);
}

void DrawKvRow(ImDrawList* draw, float x, float width, float y, const char* key, const char* value,
               const md3::Theme& theme, float alpha) {
    TextAt(draw, key, ImVec2(x, y), theme.label_medium, md3::ToImU32(theme.scheme.on_surface_variant), alpha);
    MediumTextRightAt(value, x + width, y, theme.label_medium, md3::ToImU32(theme.scheme.on_surface), alpha);
}

void DrawBetweenRow(ImDrawList* draw, float x, float width, float y, const char* left, const char* right,
                    float left_px, float right_px, uint32_t left_color, uint32_t right_color, float alpha) {
    (void)draw;
    MediumTextAt(left, ImVec2(x, y), left_px, md3::ToImU32(left_color), alpha);
    MediumTextRightAt(right, x + width, y, right_px, md3::ToImU32(right_color), alpha);
}

void DrawPoolItem(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m, const char* name,
                  const char* value, ImU32 dot_color, float alpha) {
    const md3::Theme theme = PerfTheme(md3::CurrentTheme());
    const float dot = kPerfDetailedDotPx * theme.scale;
    draw->AddCircleFilled(ImVec2(x + dot * 0.5f, y + m.line_medium * 0.5f), dot * 0.5f,
                          md3::FadeColor(dot_color, alpha));
    TextAt(draw, name, ImVec2(x + dot + kPerfDetailedLegendItemGapPx * theme.scale, y), theme.label_medium,
           md3::ToImU32(theme.scheme.on_surface_variant), alpha);
    MediumTextRightAt(value, x + width, y, theme.label_medium, md3::ToImU32(theme.scheme.on_surface), alpha);
}

void DrawPerfFps(const md3::Theme& theme, const char* fps, float x, float y, float fps_px, float alpha) {
    const float s = theme.scale;
    ImFont* medium = theme.medium_font;
    const float baseline = y + TextAscent(medium, fps_px);
    MediumTextAt(fps, ImVec2(x, y), fps_px, md3::ToImU32(theme.scheme.on_surface), alpha);
    const float fps_w = TextWidthFont(fps, fps_px, medium);
    MediumTextAt("FPS", ImVec2(x + fps_w + kPerfDetailedFpsUnitGapPx * s,
                              baseline - TextAscent(medium, theme.label_large)),
                 theme.label_large, md3::ToImU32(theme.scheme.primary), alpha);
}

float PerfBadgeWidth(const md3::Theme& theme, const char* badge) {
    if (badge == nullptr) return 0.0f;
    return TextWidthFont(badge, theme.label_medium, theme.medium_font) +
           2.0f * kPerfDetailedBadgePadXPx * theme.scale;
}

void DrawPerfBadge(ImDrawList* draw, const md3::Theme& theme, const char* badge, float x, float y, float height,
                   float alpha) {
    if (badge == nullptr) return;
    const float s = theme.scale;
    draw->AddRectFilled(ImVec2(x, y), ImVec2(x + PerfBadgeWidth(theme, badge), y + height),
                        md3::FadeColor(md3::ToImU32(theme.scheme.secondary_container), alpha),
                        kPerfDetailedBadgeCornerPx * s);
    MediumTextAt(badge, ImVec2(x + kPerfDetailedBadgePadXPx * s, y + kPerfDetailedBadgePadYPx * s), theme.label_medium,
                 md3::ToImU32(theme.scheme.on_secondary_container), alpha);
}

float DrawDetailedHeader(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m,
                         const md3::Theme& theme, const DebugStats& stats, float alpha) {
    const float s = theme.scale;
    char fps[kValueTextMax], ms[kValueTextMax];
    FormatDashedTenths(fps, sizeof fps, stats.fps, nullptr);
    FormatDashedTenths(ms, sizeof ms, stats.frame_last_ms, "ms");
    DrawPerfFps(theme, fps, x, y, kPerfDetailedFpsPx * s, alpha);
    const float right = x + width;
    MediumTextRightAt(ms, right, y, theme.title_medium, md3::ToImU32(theme.scheme.on_surface), alpha);

    const float bound_y = y + m.line_title + kPerfDetailedHeaderMsGapPx * s;
    const char* badge = BoundBadge(stats.cpu_load, stats.gpu_load);
    char gpu_value[kValueTextMax], gpu_text[kLineTextMax];
    FormatDashedTenths(gpu_value, sizeof gpu_value, GpuEstimateMs(stats), "ms");
    std::snprintf(gpu_text, sizeof gpu_text, "Other/GPU %s", gpu_value);
    const float gpu_w = TextWidth(gpu_text, theme.label_medium);
    const float badge_w = PerfBadgeWidth(theme, badge);
    const float badge_gap = badge != nullptr ? kPerfDetailedBadgeGapPx * s : 0.0f;
    float row_x = right - (badge_w + badge_gap + gpu_w);
    if (row_x < x) row_x = x;
    if (badge != nullptr) {
        DrawPerfBadge(draw, theme, badge, row_x, bound_y, m.badge_height, alpha);
        row_x += badge_w + badge_gap;
    }
    TextAt(draw, gpu_text, ImVec2(row_x, bound_y + kPerfDetailedBadgePadYPx * s), theme.label_medium,
           md3::ToImU32(theme.scheme.on_surface_variant), alpha);
    return y + m.header_height;
}

float DrawPerfGraph(ImDrawList* draw, float x, float width, float y, float graph_height, const md3::Theme& theme,
                    const DebugStats& stats, const ImguiFrame& frame, float alpha) {
    const float s = theme.scale;
    draw->AddRectFilled(ImVec2(x, y), ImVec2(x + width, y + graph_height),
                        md3::FadeColor(md3::ToImU32(theme.scheme.surface_container_lowest),
                                       kPerfDetailedGraphTroughAlpha * alpha),
                        theme.corner_small);
    const float graph_x = x + kPerfDetailedGraphPadXPx * s;
    const float graph_y = y + kPerfDetailedGraphPadYPx * s;
    const float graph_w = width - 2.0f * kPerfDetailedGraphPadXPx * s;
    const float graph_h = graph_height - 2.0f * kPerfDetailedGraphPadYPx * s;
    if (graph_w > 0.0f && graph_h > 0.0f) {
        ImGui::SetCursorScreenPos(ImVec2(graph_x, graph_y));
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
        md3::FrameTimeGraph("##overlay_frame_graph", stats.frame_ms, stats.frame_count,
                            FrameTargetMs(frame.fps_limit), ImVec2(graph_w, graph_h), s);
        ImGui::PopStyleVar();
    }
    return y + graph_height;
}

float DrawDetailedStats(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m,
                        const DebugStats& stats, float alpha) {
    const md3::Theme theme = PerfTheme(md3::CurrentTheme());
    const float s = theme.scale;
    static const char* const kLabels[kPerfDetailedStatsCount] = {
        "Avg ms", "1% low fps", "0.1% low fps", "Min ms", "Max ms", "99th pct ms",
    };
    char values[kPerfDetailedStatsCount][kValueTextMax];
    FormatMsFromFps(values[0], sizeof values[0], stats.fps);
    FormatFpsFromMs(values[1], sizeof values[1], stats.low_1pct_ms);
    FormatFpsFromMs(values[2], sizeof values[2], stats.low_01pct_ms);
    std::snprintf(values[3], sizeof values[3], "%s", kUnknownValue);
    FormatDashedTenths(values[4], sizeof values[4], stats.frame_max_ms, nullptr);
    std::snprintf(values[5], sizeof values[5], "%s", kUnknownValue);
    const float gap_x = kPerfDetailedStatGapXPx * s;
    const float gap_y = kPerfDetailedStatGapYPx * s;
    const float cell_w =
        (width - static_cast<float>(kPerfDetailedStatsCols - 1) * gap_x) / static_cast<float>(kPerfDetailedStatsCols);
    for (int i = 0; i < kPerfDetailedStatsCount; ++i) {
        const int col = i % kPerfDetailedStatsCols;
        const int row = i / kPerfDetailedStatsCols;
        const float cell_x = x + static_cast<float>(col) * (std::max(0.0f, cell_w) + gap_x);
        const float cell_y = y + static_cast<float>(row) * (m.stat_cell_height + gap_y);
        MediumTextAt(values[i], ImVec2(cell_x, cell_y), theme.title_medium, md3::ToImU32(theme.scheme.on_surface),
                     alpha);
        TextAt(draw, kLabels[i], ImVec2(cell_x, cell_y + m.line_title), theme.label_medium,
               md3::ToImU32(theme.scheme.on_surface_variant), alpha);
    }
    return y + m.stats_height;
}

void LatencyFractions(const DebugStats& stats, float fractions[3]) {
    fractions[0] = 0.0f;
    fractions[1] = 0.0f;
    fractions[2] = 0.0f;
    const float total_ms = stats.frame_last_ms;
    if (total_ms > 0.0f && std::isfinite(total_ms)) {
        fractions[0] = md3::ProgressFraction(stats.prep_ms / total_ms);
        fractions[1] = md3::ProgressFraction(stats.pipeline_wait_ms / total_ms);
        fractions[2] = md3::ProgressFraction(GpuEstimateMs(stats) / total_ms);
    }
}

float DrawDetailedLatency(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m,
                          const DebugStats& stats, float alpha) {
    const md3::Theme theme = PerfTheme(md3::CurrentTheme());
    const float s = theme.scale;
    char total[kValueTextMax];
    FormatDashedTenths(total, sizeof total, stats.frame_last_ms, "ms");
    MediumTextAt("Latency", ImVec2(x, y), theme.label_large, md3::ToImU32(theme.scheme.on_surface), alpha);
    const float label_w = TextWidthFont("Latency", theme.label_large, theme.medium_font);
    TextAt(draw, "frame breakdown",
           ImVec2(x + label_w + kPerfDetailedFpsUnitGapPx * s, y + (m.line_large - theme.label_medium) * 0.5f),
           theme.label_medium, md3::ToImU32(theme.scheme.on_surface_variant), alpha);
    MediumTextRightAt(total, x + width, y, theme.label_large, md3::ToImU32(theme.scheme.on_surface), alpha);
    float bar_y = y + m.line_large + m.block_gap;
    float fractions[3];
    LatencyFractions(stats, fractions);
    const ImU32 colors[3] = {md3::ToImU32(theme.scheme.primary), md3::ToImU32(theme.scheme.error),
                             md3::ToImU32(theme.scheme.tertiary)};
    DrawSegmentedBarAt(ImVec2(x, bar_y), fractions, colors, 3, width, -1.0f, alpha, theme);
    bar_y += m.bar_height + m.block_gap;

    char prep[kValueTextMax], wait[kValueTextMax], gpu[kValueTextMax];
    FormatDashedTenths(prep, sizeof prep, stats.prep_ms, nullptr);
    FormatDashedTenths(wait, sizeof wait, stats.pipeline_wait_ms, nullptr);
    FormatDashedTenths(gpu, sizeof gpu, GpuEstimateMs(stats), nullptr);
    char items[3][kLineTextMax];
    std::snprintf(items[0], sizeof items[0], "Prep %s", prep);
    std::snprintf(items[1], sizeof items[1], "Wait %s", wait);
    std::snprintf(items[2], sizeof items[2], "Other/GPU %s", gpu);
    const float dot = kPerfDetailedDotPx * s;
    float legend_x = x;
    for (int i = 0; i < 3; ++i) {
        draw->AddCircleFilled(ImVec2(legend_x + dot * 0.5f, bar_y + m.line_medium * 0.5f), dot * 0.5f,
                              md3::FadeColor(colors[i], alpha));
        const float text_x = legend_x + dot + kPerfDetailedLegendItemGapPx * s;
        TextAt(draw, items[i], ImVec2(text_x, bar_y), theme.label_medium,
               md3::ToImU32(theme.scheme.on_surface_variant), alpha);
        legend_x = text_x + TextWidth(items[i], theme.label_medium) + kPerfDetailedLegendGapPx * s;
    }
    return y + m.latency_height;
}

float DrawDetailedCpu(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m, const DebugStats& stats,
                      float alpha) {
    const md3::Theme theme = PerfTheme(md3::CurrentTheme());
    const float s = theme.scale;
    y = DrawSectionHeaderAt(x, y, "CPU", "Host CPU", theme.scheme.tertiary, alpha, theme);
    const float diameter = md3::kRingGaugeDiameterPx * s;
    char system_text[kValueTextMax], process_text[kValueTextMax];
    FormatDashedInt(system_text, sizeof system_text, stats.cpu_load, "%d%%");
    FormatPercentFloat(process_text, sizeof process_text, stats.cpu_percent);
    const float system_fraction =
        stats.cpu_load >= 0 ? md3::ProgressFraction(static_cast<float>(stats.cpu_load) / 100.0f) : 0.0f;
    const float process_fraction = stats.cpu_percent >= 0.0f && std::isfinite(stats.cpu_percent)
                                       ? md3::ProgressFraction(stats.cpu_percent / 100.0f)
                                       : 0.0f;
    DrawRingGaugeAt(ImVec2(x, y), system_fraction, md3::RingGaugeSize::kDetailed,
                    md3::ToImU32(theme.scheme.tertiary), system_text, alpha, theme);
    const float process_x = x + diameter + kPerfDetailedRingGapPx * s;
    DrawRingGaugeAt(ImVec2(process_x, y), process_fraction, md3::RingGaugeSize::kDetailed,
                    md3::ToImU32(theme.scheme.primary), process_text, alpha, theme);
    const float label_center_y = y + diameter + kPerfDetailedRingLabelGapPx * s + m.line_medium * 0.5f;
    TextCentered(draw, "System", ImVec2(x + diameter * 0.5f, label_center_y), theme.label_medium,
                 md3::ToImU32(theme.scheme.on_surface_variant), alpha);
    TextCentered(draw, "Process", ImVec2(process_x + diameter * 0.5f, label_center_y), theme.label_medium,
                 md3::ToImU32(theme.scheme.on_surface_variant), alpha);
    y += m.ring_height + m.block_gap;
    char busy[kValueTextMax], temp[kValueTextMax], power[kValueTextMax], line[kLineTextMax];
    FormatDashedTenths(busy, sizeof busy, stats.cpu_ms, "ms/frame");
    FormatDashedInt(temp, sizeof temp, stats.cpu_temp, "%d \xC2\xB0" "C");
    FormatDashedInt(power, sizeof power, stats.cpu_power, "%d W");
    std::snprintf(line, sizeof line, "Process CPU %s \xC2\xB7 Temp %s \xC2\xB7 Power %s", busy, temp, power);
    TextAt(draw, line, ImVec2(x, y), theme.label_medium, md3::ToImU32(theme.scheme.on_surface_variant), alpha);
    return y + m.line_medium;
}

void DrawDetailedChips(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m,
                       const char* const* chips, int count, float alpha) {
    const md3::Theme theme = PerfTheme(md3::CurrentTheme());
    const float s = theme.scale;
    const float pad_x = kPerfDetailedChipPadXPx * s;
    const float pad_y = kPerfDetailedChipPadYPx * s;
    float chip_x = x;
    float chip_y = y;
    for (int i = 0; i < count; ++i) {
        if (chips[i] == nullptr) continue;
        const float chip_w = TextWidth(chips[i], theme.label_medium) + 2.0f * pad_x;
        if (chip_x > x && chip_x + chip_w > x + width) {
            chip_x = x;
            chip_y += m.chip_height + kPerfDetailedChipGapYPx * s;
        }
        draw->AddRectFilled(ImVec2(chip_x, chip_y), ImVec2(chip_x + chip_w, chip_y + m.chip_height),
                            md3::FadeColor(md3::ToImU32(theme.scheme.surface_container_highest), alpha),
                            kPerfDetailedChipCornerPx * s);
        TextAt(draw, chips[i], ImVec2(chip_x + pad_x, chip_y + pad_y), theme.label_medium,
               md3::ToImU32(theme.scheme.on_surface_variant), alpha);
        chip_x += chip_w + kPerfDetailedChipGapXPx * s;
    }
}

float DrawDetailedGpu(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m, const DebugStats& stats,
                      const ImguiFrame& frame, float alpha) {
    const md3::Theme theme = PerfTheme(md3::CurrentTheme());
    const float s = theme.scale;
    y = DrawSectionHeaderAt(x, y, "GPU", nullptr, theme.scheme.primary, alpha, theme);
    const float diameter = md3::kRingGaugeDiameterPx * s;
    char load_text[kValueTextMax];
    FormatDashedInt(load_text, sizeof load_text, stats.gpu_load, "%d%%");
    const float load_fraction =
        stats.gpu_load >= 0 ? md3::ProgressFraction(static_cast<float>(stats.gpu_load) / 100.0f) : 0.0f;
    DrawRingGaugeAt(ImVec2(x, y), load_fraction, md3::RingGaugeSize::kDetailed,
                    md3::ToImU32(theme.scheme.primary), load_text, alpha, theme);
    TextCentered(draw, "Load",
                 ImVec2(x + diameter * 0.5f,
                        y + diameter + kPerfDetailedRingLabelGapPx * s + m.line_medium * 0.5f),
                 theme.label_medium, md3::ToImU32(theme.scheme.on_surface_variant), alpha);
    const float kv_x = x + diameter + kPerfDetailedRingGapPx * s;
    const float kv_w = width - diameter - kPerfDetailedRingGapPx * s;
    if (kv_w > 0.0f) {
        char core[kValueTextMax], mem[kValueTextMax], clock[kLineTextMax], temp[kValueTextMax], power[kValueTextMax];
        FormatDashedInt(core, sizeof core, stats.gpu_clock_mhz, "%d");
        FormatDashedInt(mem, sizeof mem, stats.vram_clock_mhz, "%d");
        if (stats.gpu_clock_mhz < 0 && stats.vram_clock_mhz < 0)
            std::snprintf(clock, sizeof clock, "%s", kUnknownValue);
        else
            std::snprintf(clock, sizeof clock, "%s / %s MHz", core, mem);
        FormatDashedInt(temp, sizeof temp, stats.gpu_temp, "%d \xC2\xB0" "C");
        FormatDashedInt(power, sizeof power, stats.gpu_power, "%d W");
        float kv_y = y + (m.gpu_visual_height - m.gpu_kv_height) * 0.5f;
        if (kv_y < y) kv_y = y;
        DrawKvRow(draw, kv_x, kv_w, kv_y, "Clock (core / mem)", clock, theme, alpha);
        kv_y += m.line_medium + m.kv_gap;
        DrawKvRow(draw, kv_x, kv_w, kv_y, "Temperature", temp, theme, alpha);
        kv_y += m.line_medium + m.kv_gap;
        DrawKvRow(draw, kv_x, kv_w, kv_y, "Power", power, theme, alpha);
    }
    y += m.gpu_visual_height + m.list_gap;
    const int out_w = frame.upscaler_out_w > 0 ? frame.upscaler_out_w : frame.game_w;
    const int out_h = frame.upscaler_out_h > 0 ? frame.upscaler_out_h : frame.game_h;
    char render[kLineTextMax], upscaler[kLineTextMax];
    FormatRenderValue(render, sizeof render, frame.upscaler, frame.upscaling_quality, frame.upscaler_in_w,
                      frame.upscaler_in_h, out_w, out_h);
    FormatUpscalerValue(upscaler, sizeof upscaler, frame.upscaler, frame.upscaling_quality);
    const float upscaler_w =
        upscaler[0] != '\0' ? TextWidthFont(upscaler, theme.label_medium, theme.medium_font) : 0.0f;
    if (upscaler[0] != '\0')
        MediumTextRightAt(upscaler, x + width, y, theme.label_medium, md3::ToImU32(theme.scheme.primary), alpha);
    if (upscaler_w > 0.0f) {
        draw->PushClipRect(ImVec2(x, y), ImVec2(x + std::max(0.0f, width - upscaler_w - kPerfDetailedBadgeGapPx * s),
                                                y + m.line_medium),
                           true);
    }
    TextAt(draw, render, ImVec2(x, y), theme.label_medium, md3::ToImU32(theme.scheme.on_surface), alpha);
    if (upscaler_w > 0.0f) draw->PopClipRect();
    y += m.line_medium + m.list_gap;
    const char* chips[kPerfDetailedChipMax];
    DetailedChipsForFrame(frame, chips);
    DrawDetailedChips(draw, x, width, y, m, chips, kPerfDetailedChipMax, alpha);
    return y + m.chips_height;
}

float DrawDetailedMemory(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m,
                         const DebugStats& stats, float alpha) {
    const md3::Theme theme = PerfTheme(md3::CurrentTheme());
    const float s = theme.scale;
    y = DrawSectionHeaderAt(x, y, "Memory", nullptr, theme.scheme.secondary, alpha, theme);
    char pair[kLineTextMax];
    FormatGbPair(pair, sizeof pair, stats.ram_used_mb, stats.ram_total_mb);
    DrawBetweenRow(draw, x, width, y, "RAM", pair, theme.label_large, theme.label_medium, theme.scheme.on_surface,
                   theme.scheme.on_surface_variant, alpha);
    y += m.line_large + m.block_gap;
    float fractions[2] = {0.0f, 0.0f};
    const ImU32 secondary = md3::ToImU32(theme.scheme.secondary);
    const ImU32 secondary_soft = md3::FadeColor(secondary, kPerfDetailedOtherBarAlpha);
    const ImU32 ram_colors[2] = {secondary, secondary_soft};
    int segments = 2;
    if (stats.ram_total_mb > 0 && stats.ram_used_mb >= 0) {
        const float total = static_cast<float>(stats.ram_total_mb);
        if (stats.game_ram_mb >= 0) {
            fractions[0] = md3::ProgressFraction(static_cast<float>(stats.game_ram_mb) / total);
            fractions[1] = md3::ProgressFraction(
                (static_cast<float>(stats.ram_used_mb) - static_cast<float>(stats.game_ram_mb)) / total);
        } else {
            fractions[0] = md3::ProgressFraction(static_cast<float>(stats.ram_used_mb) / total);
            segments = 1;
        }
    }
    DrawSegmentedBarAt(ImVec2(x, y), fractions, ram_colors, segments, width, -1.0f, alpha, theme);
    y += m.bar_height + m.list_gap;
    char game[kValueTextMax], other[kValueTextMax];
    FormatGbTenths(game, sizeof game, stats.game_ram_mb);
    int other_mb = -1;
    if (stats.ram_used_mb >= 0 && stats.game_ram_mb >= 0)
        other_mb = std::max(0, stats.ram_used_mb - stats.game_ram_mb);
    FormatGbTenths(other, sizeof other, other_mb);
    const float half = width * 0.5f;
    DrawPoolItem(draw, x, std::max(0.0f, half - m.list_gap), y, m, "Game", game, secondary, alpha);
    DrawPoolItem(draw, x + half, std::max(0.0f, half - m.list_gap), y, m, "Other programs", other, secondary_soft,
                 alpha);
    y += m.line_medium + m.block_gap;
    char commit_pair[kLineTextMax];
    FormatGbPair(commit_pair, sizeof commit_pair, stats.commit_used_mb, stats.commit_total_mb);
    DrawBetweenRow(draw, x, width, y, "Commit", commit_pair, theme.label_large, theme.label_medium,
                   theme.scheme.on_surface, theme.scheme.on_surface_variant, alpha);
    y += m.line_large + m.block_gap;
    const float commit_fraction[1] = {MemoryUsageFraction(stats.commit_used_mb, stats.commit_total_mb)};
    const ImU32 commit_colors[1] = {md3::ToImU32(theme.scheme.secondary_container)};
    DrawSegmentedBarAt(ImVec2(x, y), commit_fraction, commit_colors, 1, width, -1.0f, alpha, theme);
    (void)s;
    return y + m.bar_height;
}

float DrawDetailedVram(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m, const DebugStats& stats,
                       float alpha) {
    const md3::Theme theme = PerfTheme(md3::CurrentTheme());
    char used[kValueTextMax], total[kValueTextMax], meta[kLineTextMax];
    FormatGbTenths(used, sizeof used, stats.vram_used_mb);
    FormatGbTenths(total, sizeof total, stats.vram_total_mb);
    if (stats.vram_used_mb < 0 && stats.vram_total_mb < 0)
        std::snprintf(meta, sizeof meta, "%s", kUnknownValue);
    else
        std::snprintf(meta, sizeof meta, "%s / %s", used, total);
    y = DrawSectionHeaderAt(x, y, "VRAM", meta, theme.scheme.tertiary, alpha, theme);
    float fractions[1] = {0.0f};
    if (stats.vram_total_mb > 0 && stats.vram_used_mb >= 0)
        fractions[0] = md3::ProgressFraction(static_cast<float>(stats.vram_used_mb) /
                                             static_cast<float>(stats.vram_total_mb));
    const ImU32 colors[1] = {md3::ToImU32(theme.scheme.tertiary)};
    DrawSegmentedBarAt(ImVec2(x, y), fractions, colors, 1, width, -1.0f, alpha, theme);
    y += m.bar_height + m.block_gap;
    char rt[kValueTextMax], tex[kValueTextMax], buf[kValueTextMax], parked[kValueTextMax], trimmed[kValueTextMax];
    char other[kValueTextMax];
    FormatPoolValue(rt, sizeof rt, stats.vram_rt_count, stats.vram_rt_mb);
    FormatPoolValue(tex, sizeof tex, stats.vram_tex_count, stats.vram_tex_mb);
    FormatPoolValue(buf, sizeof buf, stats.vram_buf_count, stats.vram_buf_mb);
    FormatDashedInt(parked, sizeof parked, stats.vram_rt_parked, "%d");
    FormatMbSize(trimmed, sizeof trimmed, stats.vram_trimmed_mb);
    FormatMbSize(other, sizeof other, stats.vram_driver_other_mb);
    DrawKvRow(draw, x, width, y, "Render targets", rt, theme, alpha);
    y += m.line_medium + m.kv_gap;
    DrawKvRow(draw, x, width, y, "Textures", tex, theme, alpha);
    y += m.line_medium + m.kv_gap;
    DrawKvRow(draw, x, width, y, "Buffers", buf, theme, alpha);
    y += m.line_medium + m.kv_gap;
    DrawKvRow(draw, x, width, y, "Parked RTs", parked, theme, alpha);
    y += m.line_medium + m.kv_gap;
    DrawKvRow(draw, x, width, y, "Trimmed total", trimmed, theme, alpha);
    y += m.line_medium + m.kv_gap;
    DrawKvRow(draw, x, width, y, "Driver & other", other, theme, alpha);
    return y + m.line_medium;
}

float DrawDetailedTransfers(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m,
                            const DebugStats& stats, float alpha) {
    const md3::Theme theme = PerfTheme(md3::CurrentTheme());
    y = DrawSectionHeaderAt(x, y, "Transfers", nullptr, theme.scheme.secondary, alpha, theme);
    char uploads[kLineTextMax];
    char submits[kLineTextMax], landings[kLineTextMax];
    const int upload_count = stats.texture_uploads >= 0.0f && std::isfinite(stats.texture_uploads)
                                 ? static_cast<int>(stats.texture_uploads + 0.5f)
                                 : -1;
    FormatTextureUploads(uploads, sizeof uploads, upload_count, stats.tex_upload_mb_s);
    FormatSubmitsPending(submits, sizeof submits, stats.submits_pending_gfx, stats.submits_pending_compute);
    FormatLandingsReadbacks(landings, sizeof landings, stats.cpu_landings, stats.rt_readbacks);
    DrawKvRow(draw, x, width, y, "Texture uploads", uploads, theme, alpha);
    y += m.line_medium + m.kv_gap;
    DrawKvRow(draw, x, width, y, "Submits pending", submits, theme, alpha);
    y += m.line_medium + m.kv_gap;
    DrawKvRow(draw, x, width, y, "CPU landings / readbacks", landings, theme, alpha);
    return y + m.line_medium;
}

float DrawDetailedRuntime(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m,
                          const DebugStats& stats, float alpha) {
    const md3::Theme theme = PerfTheme(md3::CurrentTheme());
    y = DrawSectionHeaderAt(x, y, "Runtime", nullptr, theme.scheme.primary, alpha, theme);
    char pipelines[kLineTextMax], prewarm[kLineTextMax], wait_value[kLineTextMax], draws[kLineTextMax];
    FormatPipelines(pipelines, sizeof pipelines, stats.pipes_gfx, stats.pipes_compute);
    FormatPrewarm(prewarm, sizeof prewarm, stats.prewarm_made, stats.prewarm_left);
    FormatPipelineWait(wait_value, sizeof wait_value, stats.pipeline_wait_ms_avg, stats.pipeline_wait_hits);
    FormatDrawsDispatches(draws, sizeof draws, stats.draws_per_frame, stats.dispatches_per_frame);
    DrawKvRow(draw, x, width, y, "Pipelines", pipelines, theme, alpha);
    y += m.line_medium + m.kv_gap;
    DrawKvRow(draw, x, width, y, "Prewarm", prewarm, theme, alpha);
    y += m.line_medium + m.kv_gap;
    DrawKvRow(draw, x, width, y, "Pipeline wait", wait_value, theme, alpha);
    y += m.line_medium + m.kv_gap;
    DrawKvRow(draw, x, width, y, "Draws / dispatches", draws, theme, alpha);
    return y + m.line_medium;
}

float DrawDetailedFooter(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m,
                         const DebugStats& stats, float alpha) {
    (void)width;
    const md3::Theme theme = PerfTheme(md3::CurrentTheme());
    char uptime[kValueTextMax], line[kLineTextMax];
    FormatUptime(uptime, sizeof uptime, stats.uptime_s);
    const char* commit = stats.commit != nullptr ? stats.commit : kUnknownValue;
    std::snprintf(line, sizeof line, "NXAevora Engine (%s) \xC2\xB7 %s", commit, uptime);
    TextAt(draw, line, ImVec2(x, y), theme.label_medium, md3::ToImU32(theme.scheme.outline), alpha);
    return y + m.footer_height;
}

float DrawMinimalHeader(ImDrawList* draw, float x, float width, float y, const MinimalMetrics& m,
                        const DebugStats& stats, const md3::Theme& theme, float alpha) {
    const float s = theme.scale;
    char fps[kValueTextMax], times[kLineTextMax];
    FormatDashedTenths(fps, sizeof fps, stats.fps, nullptr);
    DrawPerfFps(theme, fps, x, y, kPerfFpsLargePx * s, alpha);
    FrameTimes(times, sizeof times, stats);
    const float right = x + width;
    MediumTextRightAt(times, right, y, theme.title_medium, md3::ToImU32(theme.scheme.on_surface), alpha);
    const char* badge = BoundBadge(stats.cpu_load, stats.gpu_load);
    if (badge != nullptr) {
        float badge_x = right - PerfBadgeWidth(theme, badge);
        if (badge_x < x) badge_x = x;
        const float bound_y = y + m.line_title + kPerfDetailedHeaderMsGapPx * s;
        DrawPerfBadge(draw, theme, badge, badge_x, bound_y, m.badge_height, alpha);
    }
    return y + m.header_height;
}

// Draws the CPU and GPU compact rings and their labels. Returns the ring row advance.
float DrawCompactRings(ImDrawList* draw, const ImVec2& pos, const DebugStats& stats, const md3::Theme& theme,
                       float alpha, float line_height) {
    const float s = theme.scale;
    const float diameter = kPerfCompactRingDiameterPx * s;
    char cpu_text[kValueTextMax], gpu_text[kValueTextMax];
    FormatDashedInt(cpu_text, sizeof cpu_text, stats.cpu_load, "%d%%");
    FormatDashedInt(gpu_text, sizeof gpu_text, stats.gpu_load, "%d%%");
    const float cpu_fraction =
        stats.cpu_load >= 0 ? md3::ProgressFraction(static_cast<float>(stats.cpu_load) / 100.0f) : 0.0f;
    const float gpu_fraction =
        stats.gpu_load >= 0 ? md3::ProgressFraction(static_cast<float>(stats.gpu_load) / 100.0f) : 0.0f;
    DrawRingGaugeAt(pos, cpu_fraction, md3::RingGaugeSize::kCompact, md3::ToImU32(theme.scheme.tertiary), cpu_text,
                    alpha, theme);
    const float gpu_x = pos.x + diameter + kPerfDetailedRingGapPx * s;
    DrawRingGaugeAt(ImVec2(gpu_x, pos.y), gpu_fraction, md3::RingGaugeSize::kCompact,
                    md3::ToImU32(theme.scheme.primary), gpu_text, alpha, theme);
    const float label_center_y = pos.y + diameter + kPerfDetailedRingLabelGapPx * s + line_height * 0.5f;
    TextCentered(draw, "CPU", ImVec2(pos.x + diameter * 0.5f, label_center_y), theme.label_medium,
                 md3::ToImU32(theme.scheme.on_surface_variant), alpha);
    TextCentered(draw, "GPU", ImVec2(gpu_x + diameter * 0.5f, label_center_y), theme.label_medium,
                 md3::ToImU32(theme.scheme.on_surface_variant), alpha);
    return diameter + kPerfDetailedRingLabelGapPx * s + line_height;
}

float DrawMinimalBottom(ImDrawList* draw, float x, float width, float y, const MinimalMetrics& m,
                        const DebugStats& stats, const md3::Theme& theme, float alpha) {
    const float s = theme.scale;
    DrawCompactRings(draw, ImVec2(x, y), stats, theme, alpha, m.line_medium);
    const float diameter = kPerfCompactRingDiameterPx * s;
    const float kv_x = x + 2.0f * (diameter + kPerfDetailedRingGapPx * s);
    const float kv_w = x + width - kv_x;
    if (kv_w > 0.0f) {
        char ram[kLineTextMax], vram[kValueTextMax];
        FormatGbPair(ram, sizeof ram, stats.ram_used_mb, stats.ram_total_mb);
        FormatGbTenths(vram, sizeof vram, stats.vram_used_mb);
        const float kv_height = 2.0f * m.line_medium + m.kv_gap;
        float kv_y = y + (m.bottom_height - kv_height) * 0.5f;
        DrawKvRow(draw, kv_x, kv_w, kv_y, "RAM", ram, theme, alpha);
        kv_y += m.line_medium + m.kv_gap;
        DrawKvRow(draw, kv_x, kv_w, kv_y, "VRAM", vram, theme, alpha);
    }
    return y + m.bottom_height;
}

void DrawMinimalPerformance(ImDrawList* draw, const ImVec2& origin, const ImVec2& size, const DebugStats& stats,
                            const ImguiFrame& frame, float alpha) {
    const md3::Theme theme = PerfTheme(md3::CurrentTheme());
    const float s = theme.scale;
    if (!(size.x > 0.0f) || !(size.y > 0.0f)) return;
    const float pad_x = kPerfDetailedPadXPx * s;
    const float pad_y = kPerfDetailedPadYPx * s;
    const float content_w = size.x - 2.0f * pad_x;
    if (!(content_w > 0.0f) || !(size.y - 2.0f * pad_y > 0.0f)) return;
    const MinimalMetrics m = ComputeMinimalMetrics(theme);
    const float x = origin.x + pad_x;
    float y = origin.y + pad_y;
    y = DrawMinimalHeader(draw, x, content_w, y, m, stats, theme, alpha);
    y += m.section_gap;
    y = DrawPerfGraph(draw, x, content_w, y, m.graph_height, theme, stats, frame, alpha);
    y += m.section_gap;
    DrawMinimalBottom(draw, x, content_w, y, m, stats, theme, alpha);
}

float DrawStandardStats(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m,
                        const DebugStats& stats, const md3::Theme& theme, float alpha) {
    const float s = theme.scale;
    static const char* const kLabels[kPerfStandardStatsCount] = {"Avg ms", "1% low fps"};
    char values[kPerfStandardStatsCount][kValueTextMax];
    FormatMsFromFps(values[0], sizeof values[0], stats.fps);
    FormatFpsFromMs(values[1], sizeof values[1], stats.low_1pct_ms);
    const float gap_x = kPerfDetailedStatGapXPx * s;
    const float cell_w = (width - static_cast<float>(kPerfStandardStatsCount - 1) * gap_x) /
                         static_cast<float>(kPerfStandardStatsCount);
    for (int i = 0; i < kPerfStandardStatsCount; ++i) {
        const float cell_x = x + static_cast<float>(i) * (std::max(0.0f, cell_w) + gap_x);
        MediumTextAt(values[i], ImVec2(cell_x, y), theme.title_medium, md3::ToImU32(theme.scheme.on_surface), alpha);
        TextAt(draw, kLabels[i], ImVec2(cell_x, y + m.line_title), theme.label_medium,
               md3::ToImU32(theme.scheme.on_surface_variant), alpha);
    }
    return y + m.stats_height;
}

float DrawStandardLatency(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m,
                          const DebugStats& stats, const md3::Theme& theme, float alpha) {
    const float s = theme.scale;
    char total[kValueTextMax];
    FormatDashedTenths(total, sizeof total, stats.frame_last_ms, "ms");
    MediumTextAt("Latency", ImVec2(x, y), theme.label_large, md3::ToImU32(theme.scheme.on_surface), alpha);
    const float label_w = TextWidthFont("Latency", theme.label_large, theme.medium_font);
    TextAt(draw, "frame breakdown",
           ImVec2(x + label_w + kPerfDetailedFpsUnitGapPx * s, y + (m.line_large - theme.label_medium) * 0.5f),
           theme.label_medium, md3::ToImU32(theme.scheme.on_surface_variant), alpha);
    MediumTextRightAt(total, x + width, y, theme.label_large, md3::ToImU32(theme.scheme.on_surface), alpha);
    float fractions[3];
    LatencyFractions(stats, fractions);
    const ImU32 colors[3] = {md3::ToImU32(theme.scheme.primary), md3::ToImU32(theme.scheme.error),
                             md3::ToImU32(theme.scheme.tertiary)};
    DrawSegmentedBarAt(ImVec2(x, y + m.line_large + m.block_gap), fractions, colors, 3, width, -1.0f, alpha, theme);
    return y + m.latency_height;
}

float DrawStandardMemory(ImDrawList* draw, float x, float width, float y, const DetailedMetrics& m,
                         const DebugStats& stats, const md3::Theme& theme, float alpha) {
    char ram[kLineTextMax], vram[kValueTextMax];
    FormatGbPair(ram, sizeof ram, stats.ram_used_mb, stats.ram_total_mb);
    FormatGbTenths(vram, sizeof vram, stats.vram_used_mb);
    DrawKvRow(draw, x, width, y, "RAM", ram, theme, alpha);
    y += m.line_medium + m.kv_gap;
    DrawKvRow(draw, x, width, y, "VRAM", vram, theme, alpha);
    return y + m.line_medium;
}

void DrawStandardPerformance(ImDrawList* draw, const ImVec2& origin, const ImVec2& size, const DebugStats& stats,
                             const ImguiFrame& frame, float alpha) {
    const md3::Theme theme = PerfTheme(md3::CurrentTheme());
    const float s = theme.scale;
    if (!(size.x > 0.0f) || !(size.y > 0.0f)) return;
    const float pad_x = kPerfDetailedPadXPx * s;
    const float pad_y = kPerfDetailedPadYPx * s;
    const float content_w = size.x - 2.0f * pad_x;
    if (!(content_w > 0.0f) || !(size.y - 2.0f * pad_y > 0.0f)) return;
    const DetailedMetrics m = ComputeStandardMetrics(theme);
    const float x = origin.x + pad_x;
    float y = origin.y + pad_y;
    y = DrawDetailedHeader(draw, x, content_w, y, m, theme, stats, alpha);
    y += m.section_gap;
    y = DrawPerfGraph(draw, x, content_w, y, m.graph_height, theme, stats, frame, alpha);
    y += m.section_gap;
    y = DrawStandardStats(draw, x, content_w, y, m, stats, theme, alpha);
    y += m.section_gap;
    y = DrawStandardLatency(draw, x, content_w, y, m, stats, theme, alpha);
    y += m.section_gap;
    y += DrawCompactRings(draw, ImVec2(x, y), stats, theme, alpha, m.line_medium);
    y += m.section_gap;
    DrawStandardMemory(draw, x, content_w, y, m, stats, theme, alpha);
}

void DrawDetailedPerformance(ImDrawList* draw, const ImVec2& origin, const ImVec2& size, const DebugStats& stats,
                             const ImguiFrame& frame, float alpha, OverlayDrawLists* out) {
    (void)draw;
    const md3::Theme theme = PerfTheme(md3::CurrentTheme());
    const float s = theme.scale;
    if (!(size.x > 0.0f) || !(size.y > 0.0f)) return;
    const float pad_x = kPerfDetailedPadXPx * s;
    const float pad_y = kPerfDetailedPadYPx * s;
    const float content_w = size.x - 2.0f * pad_x;
    const float column_gap = kPerfDetailedColumnGapPx * s;
    const float col_w = (content_w - column_gap) * 0.5f;
    const float col_h = size.y - 2.0f * pad_y;
    if (!(col_w > 0.0f) || !(col_h > 0.0f)) return;
    const char* chips[kPerfDetailedChipMax];
    DetailedChipsForFrame(frame, chips);
    const DetailedMetrics m = ComputeDetailedMetrics(theme, col_w, chips, kPerfDetailedChipMax);
    const ImVec2 left_origin(origin.x + pad_x, origin.y + pad_y);
    const ImVec2 right_origin(left_origin.x + col_w + column_gap, left_origin.y);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::SetCursorScreenPos(left_origin);
    if (ImGui::BeginChild("##perf_detailed_left", ImVec2(col_w, col_h), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                              ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoInputs)) {
        ImDrawList* left_draw = ImGui::GetWindowDrawList();
        if (out != nullptr && out->count < OverlayDrawLists::kMaxCount) out->lists[out->count++] = left_draw;
        const float x = ImGui::GetWindowPos().x;
        float y = ImGui::GetWindowPos().y;
        y = DrawDetailedHeader(left_draw, x, col_w, y, m, theme, stats, alpha);
        y += m.section_gap;
        y = DrawPerfGraph(left_draw, x, col_w, y, m.graph_height, theme, stats, frame, alpha);
        y += m.section_gap;
        y = DrawDetailedStats(left_draw, x, col_w, y, m, stats, alpha);
        y += m.section_gap;
        y = DrawDetailedLatency(left_draw, x, col_w, y, m, stats, alpha);
        y += m.section_gap;
        y = DrawDetailedCpu(left_draw, x, col_w, y, m, stats, alpha);
        y += m.section_gap;
        DrawDetailedGpu(left_draw, x, col_w, y, m, stats, frame, alpha);
    }
    ImGui::EndChild();

    ImGui::SetCursorScreenPos(right_origin);
    if (ImGui::BeginChild("##perf_detailed_right", ImVec2(col_w, col_h), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                              ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoInputs)) {
        ImDrawList* right_draw = ImGui::GetWindowDrawList();
        if (out != nullptr && out->count < OverlayDrawLists::kMaxCount) out->lists[out->count++] = right_draw;
        const float x = ImGui::GetWindowPos().x;
        float y = ImGui::GetWindowPos().y;
        y = DrawDetailedMemory(right_draw, x, col_w, y, m, stats, alpha);
        y += m.section_gap;
        y = DrawDetailedVram(right_draw, x, col_w, y, m, stats, alpha);
        y += m.section_gap;
        y = DrawDetailedTransfers(right_draw, x, col_w, y, m, stats, alpha);
        y += m.section_gap;
        y = DrawDetailedRuntime(right_draw, x, col_w, y, m, stats, alpha);
        y += m.section_gap;
        DrawDetailedFooter(right_draw, x, col_w, y, m, stats, alpha);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

OverlayDrawLists DrawPerformanceWindow(const OverlayRect& rect, const ImVec2& viewport_pos, float alpha,
                                       const ImguiFrame& frame) {
    const md3::Theme& theme = md3::CurrentTheme();
    const int level = g_perf_last_level;
    DebugStats stats{};
    debug_stats_get(&stats);
    const ImVec2 pos(viewport_pos.x + rect.x, viewport_pos.y + rect.y);
    const ImVec2 size(rect.w, rect.h);
    BeginOverlayWindow("##performance_overlay", pos, size);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    OverlayDrawLists out{};
    out.lists[out.count++] = draw;
    if (!ImGui::IsWindowCollapsed()) {
        const ImVec2 origin = ImGui::GetWindowPos();
        const float corner = PerfTheme(theme).corner_large;
        DrawOverlayCard(draw, origin, size, alpha, theme.scheme.surface_container, corner);
        if (level == kLevelDetailed) {
            DrawDetailedPerformance(draw, origin, size, stats, frame, alpha, &out);
        } else if (level == kLevelStandard) {
            DrawStandardPerformance(draw, origin, size, stats, frame, alpha);
        } else {
            DrawMinimalPerformance(draw, origin, size, stats, frame, alpha);
        }
    }
    EndOverlayWindow();
    return out;
}

void DrawPartBox(ImDrawList* draw, const ImVec2& min, const ImVec2& max, float rounding, bool pressed, float alpha,
                 float scale, const char* letter, float letter_px) {
    const md3::Theme& theme = md3::CurrentTheme();
    const ImU32 primary = md3::ToImU32(theme.scheme.primary);
    const ImU32 outline = md3::ToImU32(theme.scheme.outline_variant);
    if (pressed) {
        draw->AddRectFilled(min, max, md3::FadeColor(primary, alpha), rounding);
    } else {
        draw->AddRect(min, max, md3::FadeColor(outline, alpha), rounding, 0, kShowcaseOutlinePx * scale);
    }
    if (letter != nullptr) {
        const ImU32 color =
            pressed ? md3::ToImU32(theme.scheme.on_primary) : md3::ToImU32(theme.scheme.on_surface_variant);
        TextCentered(draw, letter, ImVec2((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f), letter_px, color, alpha);
    }
}

void DrawPartCircle(ImDrawList* draw, const ImVec2& center, float radius, bool pressed, float alpha, float scale,
                    const char* letter, float letter_px) {
    const md3::Theme& theme = md3::CurrentTheme();
    const ImU32 primary = md3::ToImU32(theme.scheme.primary);
    const ImU32 outline = md3::ToImU32(theme.scheme.outline_variant);
    if (pressed) {
        draw->AddCircleFilled(center, radius, md3::FadeColor(primary, alpha), 0);
    } else {
        draw->AddCircle(center, radius, md3::FadeColor(outline, alpha), 0, kShowcaseOutlinePx * scale);
    }
    if (letter != nullptr) {
        const ImU32 color =
            pressed ? md3::ToImU32(theme.scheme.on_primary) : md3::ToImU32(theme.scheme.on_surface_variant);
        TextCentered(draw, letter, center, letter_px, color, alpha);
    }
}

void DrawInputContent(ImDrawList* draw, const ImVec2& origin, float scale, const InputState& in, float alpha) {
    const md3::Theme& theme = md3::CurrentTheme();
    const ImU32 outline = md3::ToImU32(theme.scheme.outline_variant);
    const auto at = [&](float x, float y) { return ImVec2(origin.x + x * scale, origin.y + y * scale); };

    const ImVec2 left_center = at(kStickLeftXPx, kStickYPx);
    const ImVec2 right_center = at(kStickRightXPx, kStickYPx);
    const float ring = kShowcaseRingPx * scale;
    const float dot = kShowcaseDotPx * scale;
    const float travel = kShowcaseTravelPx * scale;
    draw->AddCircle(left_center, ring, md3::FadeColor(outline, alpha), 0, kShowcaseOutlinePx * scale);
    draw->AddCircle(right_center, ring, md3::FadeColor(outline, alpha), 0, kShowcaseOutlinePx * scale);
    const ImVec2 left_dot(left_center.x + in.lx * travel, left_center.y + in.ly * travel);
    const ImVec2 right_dot(right_center.x + in.rx * travel, right_center.y + in.ry * travel);
    DrawPartCircle(draw, left_dot, dot, in.lx * in.lx + in.ly * in.ly > 0.09f, alpha, scale, nullptr, 0.0f);
    DrawPartCircle(draw, right_dot, dot, in.rx * in.rx + in.ry * in.ry > 0.09f, alpha, scale, nullptr, 0.0f);

    const float dpad_x = kDpadCenterXPx;
    const float dpad_y = kDpadCenterYPx;
    const float arm = kDpadArmPx;
    const float thick = kDpadThickPx;
    const float half = thick * 0.5f;
    const float rounding = kDpadRoundPx * scale;
    DrawPartBox(draw, at(dpad_x - half, dpad_y - arm), at(dpad_x + half, dpad_y - 2.0f), rounding, in.up, alpha,
                scale, nullptr, 0.0f);
    DrawPartBox(draw, at(dpad_x - half, dpad_y + 2.0f), at(dpad_x + half, dpad_y + arm), rounding, in.down, alpha,
                scale, nullptr, 0.0f);
    DrawPartBox(draw, at(dpad_x - arm, dpad_y - half), at(dpad_x - 2.0f, dpad_y + half), rounding, in.left, alpha,
                scale, nullptr, 0.0f);
    DrawPartBox(draw, at(dpad_x + 2.0f, dpad_y - half), at(dpad_x + arm, dpad_y + half), rounding, in.right, alpha,
                scale, nullptr, 0.0f);

    const float face = kFaceOffsetPx;
    const float face_r = kFaceRadiusPx * scale;
    DrawPartCircle(draw, at(kFaceCenterXPx, kFaceCenterYPx - face), face_r, in.x, alpha, scale, "X",
                   kFaceLetterPx * scale);
    DrawPartCircle(draw, at(kFaceCenterXPx - face, kFaceCenterYPx), face_r, in.y, alpha, scale, "Y",
                   kFaceLetterPx * scale);
    DrawPartCircle(draw, at(kFaceCenterXPx + face, kFaceCenterYPx), face_r, in.a, alpha, scale, "A",
                   kFaceLetterPx * scale);
    DrawPartCircle(draw, at(kFaceCenterXPx, kFaceCenterYPx + face), face_r, in.b, alpha, scale, "B",
                   kFaceLetterPx * scale);

    const float pill_height = kPillHeightPx * scale;
    const float pill_round = pill_height * 0.5f;
    const float letter_px = kPillLetterPx * scale;
    DrawPartBox(draw, at(kPillLeftXPx, kPillTopYPx), at(kPillLeftXPx + kPillWidthPx, kPillTopYPx + kPillHeightPx),
                pill_round, in.zl, alpha, scale, "ZL", letter_px);
    DrawPartBox(draw, at(kPillLeftXPx, kPillTopYPx + kPillRowGapPx),
                at(kPillLeftXPx + kPillWidthPx, kPillTopYPx + kPillRowGapPx + kPillHeightPx), pill_round, in.l, alpha,
                scale, "L", letter_px);
    DrawPartBox(draw, at(kPillRightXPx, kPillTopYPx), at(kPillRightXPx + kPillWidthPx, kPillTopYPx + kPillHeightPx),
                pill_round, in.zr, alpha, scale, "ZR", letter_px);
    DrawPartBox(draw, at(kPillRightXPx, kPillTopYPx + kPillRowGapPx),
                at(kPillRightXPx + kPillWidthPx, kPillTopYPx + kPillRowGapPx + kPillHeightPx), pill_round, in.r, alpha,
                scale, "R", letter_px);

    const float small_r = kSmallButtonRadiusPx * scale;
    DrawPartCircle(draw, at(kSmallButtonCenterXPx, kSmallButtonCenterYPx), small_r, in.minus, alpha, scale, "-",
                   kSmallButtonGlyphPx * scale);
    DrawPartCircle(draw, at(kSmallButtonCenterXPx + kSmallButtonGapPx, kSmallButtonCenterYPx), small_r, in.plus, alpha,
                   scale, "+", kSmallButtonGlyphPx * scale);
}

InputState ReadInput() {
    SnxVpadShowcaseInput state{};
    vpad_showcase_state(&state);
    InputState in{};
    in.a = (state.buttons & kButtonA) != 0;
    in.b = (state.buttons & kButtonB) != 0;
    in.x = (state.buttons & kButtonX) != 0;
    in.y = (state.buttons & kButtonY) != 0;
    in.l = (state.buttons & kButtonL) != 0;
    in.r = (state.buttons & kButtonR) != 0;
    in.zl = (state.buttons & kButtonZL) != 0;
    in.zr = (state.buttons & kButtonZR) != 0;
    in.minus = (state.buttons & kButtonMinus) != 0;
    in.plus = (state.buttons & kButtonPlus) != 0;
    in.up = (state.buttons & kButtonUp) != 0;
    in.down = (state.buttons & kButtonDown) != 0;
    in.left = (state.buttons & kButtonLeft) != 0;
    in.right = (state.buttons & kButtonRight) != 0;
    in.lx = state.lx;
    in.ly = state.ly;
    in.rx = state.rx;
    in.ry = state.ry;
    return in;
}

ImDrawList* DrawInputWindow(const OverlayRect& rect, const ImVec2& viewport_pos, float alpha) {
    const md3::Theme& theme = md3::CurrentTheme();
    const float s = theme.scale;
    const ImVec2 pos(viewport_pos.x + rect.x, viewport_pos.y + rect.y);
    const ImVec2 size(rect.w, rect.h);
    BeginOverlayWindow("##input_overlay", pos, size);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (!ImGui::IsWindowCollapsed()) {
        const ImVec2 origin = ImGui::GetWindowPos();
        DrawOverlayCard(draw, origin, size, alpha, theme.scheme.surface_container, kOverlayCardCornerPx * s);
        const float pad = kOverlayCardPaddingPx * s;
        const InputState input = ReadInput();
        DrawInputContent(draw, ImVec2(origin.x + pad, origin.y + pad), s, input, alpha);
    }
    EndOverlayWindow();
    return draw;
}

void HudSize(float scale, int lines, float text_width, float* width, float* height) {
    const md3::Theme& theme = md3::CurrentTheme();
    const float pad = kOverlayCardPaddingPx * scale;
    const float icon = md3::kIconSizePx * scale;
    const float line_height = std::max(theme.label_large, icon) + kHudLineGapPx * scale;
    if (width != nullptr) *width = 2.0f * pad + icon + kOverlayGapPx * scale + text_width;
    if (height != nullptr) *height = 2.0f * pad + static_cast<float>(lines) * line_height;
}

ImDrawList* DrawHudWindow(const OverlayRect& rect, const ImVec2& viewport_pos, float alpha) {
    const md3::Theme& theme = md3::CurrentTheme();
    const float s = theme.scale;
    const ImVec2 pos(viewport_pos.x + rect.x, viewport_pos.y + rect.y);
    const ImVec2 size(rect.w, rect.h);
    BeginOverlayWindow("##debug_hud", pos, size);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (!ImGui::IsWindowCollapsed()) {
        const ImVec2 origin = ImGui::GetWindowPos();
        DrawOverlayCard(draw, origin, size, alpha, theme.scheme.tertiary_container, kOverlayCardCornerPx * s);

        const float pad = kOverlayCardPaddingPx * s;
        const float icon = md3::kIconSizePx * s;
        const float line_height = std::max(theme.label_large, icon) + kHudLineGapPx * s;
        char glyph[5];
        imgui_text_utf8_encode(md3::icon::kDebug, glyph);
        const ImU32 color = md3::ToImU32(theme.scheme.on_tertiary_container);
        TextAt(draw, glyph, ImVec2(origin.x + pad, origin.y + pad + (line_height - icon) * 0.5f), icon, color, alpha);

        const float text_x = origin.x + pad + icon + kOverlayGapPx * s;
        float line_y = origin.y + pad;
        ForEachHudLine(g_hud_text, [&](const char* line) {
            TextAt(draw, line, ImVec2(text_x, line_y), theme.label_large, color, alpha);
            line_y += line_height;
        });
    }
    EndOverlayWindow();
    return draw;
}

void UpdateFades(bool panel_closed, const char* hud_list) {
    if (!g_fades_started) {
        md3::ResetTween(kPerfFadeTweenId, 0.0f);
        md3::ResetTween(kInputFadeTweenId, 0.0f);
        md3::ResetTween(kHudFadeTweenId, 0.0f);
        g_fades_started = true;
    }
    const int level = stats_level();
    if (level != kLevelOff) g_perf_last_level = level;
    const bool perf_on = level != kLevelOff;
    const bool input_on = __atomic_load_n(&g_settings.showcase, __ATOMIC_RELAXED) != 0;
    const bool hud_on = hud_list[0] != '\0';
    const float perf_target = (perf_on && panel_closed) ? 1.0f : 0.0f;
    const float input_target = (input_on && panel_closed) ? 1.0f : 0.0f;
    const float hud_target = (hud_on && panel_closed) ? 1.0f : 0.0f;
    g_perf_alpha = md3::Tween(kPerfFadeTweenId, perf_target, kOverlayFadeMs, md3::kCurveStandard);
    g_input_alpha = md3::Tween(kInputFadeTweenId, input_target, kOverlayFadeMs, md3::kCurveStandard);
    g_hud_alpha = md3::Tween(kHudFadeTweenId, hud_target, kOverlayFadeMs, md3::kCurveStandard);
}

} // namespace

void Reset() {
    g_perf_alpha = 0.0f;
    g_input_alpha = 0.0f;
    g_hud_alpha = 0.0f;
    g_perf_last_level = kLevelMinimal;
    g_fades_started = false;
    g_hud_text[0] = 0;
    g_hud_lines = 0;
}

OverlayDrawLists Draw(const ImguiFrame* frame, bool panel_closed) {
    OverlayDrawLists out{};
    if (frame == nullptr) return out;

    const ImGuiStyle saved = ImGui::GetStyle();
    md3::ApplyTheme(md3::SchemeFromSeed(engine_menu_scheme_seed()),
                    md3::UiScale(frame->window_h, frame->display_scale));
    md3::SetReduceMotion(engine_menu_reduce_motion());

    char hud_list[HUD_DEBUG_MAX];
    hud_debug_get(hud_list, sizeof hud_list);
    UpdateFades(panel_closed, hud_list);

    const bool perf_shown = g_perf_alpha > 0.0f;
    const bool input_shown = g_input_alpha > 0.0f;
    const bool hud_shown = g_hud_alpha > 0.0f;
    if (!perf_shown && !input_shown && !hud_shown) {
        ImGui::GetStyle() = saved;
        return out;
    }

    const md3::Theme& theme = md3::CurrentTheme();
    const float s = theme.scale;
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 viewport_pos = viewport->Pos;
    const ImVec2 viewport_size = viewport->Size;
    const float margin = kOverlayMarginPx * s;
    const float gap = kOverlayGapPx * s;

    OverlayPlacementInput in{};
    in.margin = margin;
    in.gap = gap;
    in.screen_w = viewport_size.x;
    in.screen_h = viewport_size.y;
    in.perf_shown = perf_shown;
    in.input_shown = input_shown;
    in.hud_shown = hud_shown;
    in.perf_corner = stats_corner();
    in.input_corner = vpad_showcase_corner();
    if (perf_shown)
        PerfCardSize(g_perf_last_level, s, frame, viewport_size.x, &in.perf_w, &in.perf_h);
    if (input_shown) ShowcaseCardSize(s, &in.input_w, &in.input_h);
    if (hud_shown) {
        if (hud_list[0] != '\0') {
            const float max_width = kHudMaxWidthRatio * viewport_size.x;
            float text_px = theme.label_large;
            g_hud_lines = HudWrapText(hud_list, max_width, HudTextWidth, &text_px, g_hud_text, sizeof g_hud_text);
        }
        float widest = 0.0f;
        ForEachHudLine(g_hud_text, [&](const char* line) {
            const float width = TextWidth(line, theme.label_large);
            if (width > widest) widest = width;
        });
        HudSize(s, g_hud_lines, widest, &in.hud_w, &in.hud_h);
        const float limit = viewport_size.x - 2.0f * margin;
        if (in.hud_w > limit) in.hud_w = limit;
    }

    const OverlayPlacement placement = PlaceOverlays(in);
    out.count = 0;
    if (perf_shown) {
        const OverlayDrawLists perf = DrawPerformanceWindow(placement.perf, viewport_pos, g_perf_alpha, *frame);
        for (int i = 0; i < perf.count; ++i) out.lists[out.count++] = perf.lists[i];
    }
    if (input_shown) out.lists[out.count++] = DrawInputWindow(placement.input, viewport_pos, g_input_alpha);
    if (hud_shown) out.lists[out.count++] = DrawHudWindow(placement.hud, viewport_pos, g_hud_alpha);

    ImGui::GetStyle() = saved;
    return out;
}

void DashedInt(char* out, size_t size, int value, const char* format) {
    if (value < 0)
        std::snprintf(out, size, "%s", kUnknownValue);
    else
        std::snprintf(out, size, format, value);
}

void DashedTenths(char* out, size_t size, float value) {
    if (value < 0.0f)
        std::snprintf(out, size, "%s", kUnknownValue);
    else
        std::snprintf(out, size, "%.1f", static_cast<double>(value));
}

float FrameTargetMs(const char* fps_limit) {
    if (fps_limit == nullptr) return 0.0f;
    if (std::strcmp(fps_limit, "game") == 0) return kGameTargetMs;
    const int fps = std::atoi(fps_limit);
    return fps > 0 ? kMillisecondsPerSecond / static_cast<float>(fps) : 0.0f;
}

} // namespace debug_overlay

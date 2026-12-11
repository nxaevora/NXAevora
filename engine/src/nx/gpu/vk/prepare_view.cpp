// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The shader prepare screen as an engine ImGui page (prepare_view.h): the game's name, the steps as chips, the step
// at work with its detail, the percent and the progress bar, the count and time left, the newest note and the key
// hints. It draws the copy that imgui.c took under ui_lock and keeps its last model for the fade out after the screen
// hides. It runs on the main thread (vkr_refresh) and later on the presenting thread, both under vk_lock.

#include "nx/gpu/vk/prepare_view.h"

#include <cfloat>
#include <cmath>
#include <cstdio>

#include "imgui.h"
#include "nx/gpu/vk/engine_menu.h"
#include "nx/gpu/vk/md3/md3_layout.h"
#include "nx/gpu/vk/md3/md3_motion.h"
#include "nx/gpu/vk/md3/md3_scale.h"
#include "nx/gpu/vk/md3/md3_theme.h"
#include "nx/gpu/vk/md3/md3_widgets.h"

namespace {

constexpr float kPagePaddingPx = 48.0f;
constexpr float kTitleToSubtitleGapPx = 4.0f;
constexpr float kChipHeightPx = 26.0f;
constexpr float kChipGapPx = 10.0f;
constexpr float kChipPaddingPx = 12.0f;
constexpr float kChipMarkerPx = 7.0f;
constexpr float kChipMarkerGapPx = 8.0f;
constexpr float kChipsToStepGapPx = 14.0f;
constexpr float kStepToBarGapPx = 10.0f;
constexpr float kBarToCountGapPx = 8.0f;
constexpr float kCountToNoteGapPx = 8.0f;
constexpr float kBlockToHintsGapPx = 20.0f;
constexpr float kPercentPx = 22.0f;
constexpr float kHintChipHeightPx = 26.0f;
constexpr float kKeyChipPaddingPx = 10.0f;
constexpr float kBarFollowSeconds = 0.12f;
constexpr int kChipTweenMs = md3::kDurationMediumMs;
constexpr md3::TweenId kChipTweenSalt = 0x43484950u; // "CHIP"

const char kSubtitle[] = "Preparing graphics \xC2\xB7 NXAevora";
const char kAnyKey[] = "Any key";
const char kAnyHint[] = "start now \xC2\xB7 the rest is prepared while you play";
const char kEscKey[] = "Esc";
const char kEscHint[] = "quit";

SnxPrepareModel g_last;
bool g_have_last;
bool g_was_shown;
bool g_fading;
float g_fade_ms;
float g_bar_value;

ImVec2 TextWidth(const char* text, float size) {
    ImFont* font = ImGui::GetFont();
    if (font == nullptr || text == nullptr) return ImVec2(0.0f, size);
    return font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
}

void TextAt(const char* text, ImVec2 pos, float size, ImU32 color) {
    if (text == nullptr) return;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    if (draw == nullptr || font == nullptr) return;
    draw->AddText(font, size, pos, md3::FadeColor(color), text);
}

void TextWrappedAt(const char* text, ImVec2 pos, float size, ImU32 color, float wrap_width) {
    if (text == nullptr) return;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    if (draw == nullptr || font == nullptr) return;
    draw->AddText(font, size, pos, md3::FadeColor(color), text, nullptr, wrap_width);
}

ImU32 LerpColor(ImU32 from, ImU32 to, float amount) {
    if (amount <= 0.0f) return from;
    if (amount >= 1.0f) return to;
    const ImVec4 a = ImGui::ColorConvertU32ToFloat4(from);
    const ImVec4 b = ImGui::ColorConvertU32ToFloat4(to);
    return ImGui::ColorConvertFloat4ToU32(
        ImVec4(a.x + (b.x - a.x) * amount, a.y + (b.y - a.y) * amount, a.z + (b.z - a.z) * amount,
               a.w + (b.w - a.w) * amount));
}

// The chip colours at the eased state value: 0 wait, 1 work, 2 done. Wait and done are an outline on the page; work
// is filled, so the fill goes from the surface to the work colour and back.
ImU32 ChipFill(const md3::Theme& theme, float value) {
    const ImU32 flat = md3::ToImU32(theme.scheme.surface);
    const ImU32 work = md3::ToImU32(theme.scheme.primary_container);
    if (value <= 1.0f) return LerpColor(flat, work, value);
    return LerpColor(work, flat, value - 1.0f);
}

ImU32 ChipOutline(const md3::Theme& theme, float value) {
    const ImU32 wait = md3::ToImU32(theme.scheme.outline_variant);
    const ImU32 work = md3::ToImU32(theme.scheme.primary_container);
    const ImU32 done = md3::ToImU32(theme.scheme.primary);
    if (value <= 1.0f) return LerpColor(wait, work, value);
    return LerpColor(work, done, value - 1.0f);
}

ImU32 ChipText(const md3::Theme& theme, float value) {
    const ImU32 wait = md3::ToImU32(theme.scheme.on_surface_variant);
    const ImU32 work = md3::ToImU32(theme.scheme.on_primary_container);
    const ImU32 done = md3::ToImU32(theme.scheme.primary);
    if (value <= 1.0f) return LerpColor(wait, work, value);
    return LerpColor(work, done, value - 1.0f);
}

// A check for done and a dot for work; wait has no marker.
void DrawChipMarker(int state, ImVec2 center, float radius, float thickness, ImU32 color) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (draw == nullptr) return;
    const ImU32 faded = md3::FadeColor(color);
    if (state == SNX_PREPARE_CHIP_DONE) {
        draw->AddLine(ImVec2(center.x - radius * 0.6f, center.y), ImVec2(center.x - radius * 0.1f, center.y + radius * 0.5f),
                      faded, thickness);
        draw->AddLine(ImVec2(center.x - radius * 0.1f, center.y + radius * 0.5f),
                      ImVec2(center.x + radius * 0.6f, center.y - radius * 0.5f), faded, thickness);
    } else if (state == SNX_PREPARE_CHIP_WORK) {
        draw->AddCircleFilled(center, radius * 0.5f, faded);
    }
}

float KeyChipWidth(const char* label, const md3::Theme& theme) {
    return TextWidth(label, theme.body_medium).x + 2.0f * kKeyChipPaddingPx * theme.scale;
}

void DrawKeyChip(const char* label, ImVec2 pos, const md3::Theme& theme) {
    const float s = theme.scale;
    const float height = kHintChipHeightPx * s;
    const float pad = kKeyChipPaddingPx * s;
    const ImVec2 text = TextWidth(label, theme.body_medium);
    const float width = KeyChipWidth(label, theme);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (draw != nullptr) {
        draw->AddRect(pos, ImVec2(pos.x + width, pos.y + height),
                      md3::FadeColor(md3::ToImU32(theme.scheme.outline)), theme.corner_small, 0, s);
    }
    TextAt(label, ImVec2(pos.x + pad, pos.y + (height - text.y) * 0.5f), theme.body_medium,
           md3::ToImU32(theme.scheme.on_surface_variant));
}

float ChipWidth(const char* label, const md3::Theme& theme) {
    const float s = theme.scale;
    return 2.0f * kChipPaddingPx * s + 2.0f * kChipMarkerPx * s + kChipMarkerGapPx * s +
           TextWidth(label, theme.label_large).x;
}

int ChipRows(const SnxPrepareModel& model, float width, const md3::Theme& theme) {
    const float gap = kChipGapPx * theme.scale;
    float chip_x = 0.0f;
    int rows = 1;
    for (int i = 0; i < model.count; ++i) {
        const float chip_w = ChipWidth(model.step[i].label, theme);
        if (chip_x > 0.0f && chip_x + chip_w > width) {
            ++rows;
            chip_x = 0.0f;
        }
        chip_x += chip_w + gap;
    }
    return rows;
}

float ChipBlockHeight(const SnxPrepareModel& model, float width, const md3::Theme& theme) {
    const float s = theme.scale;
    const float rows = static_cast<float>(ChipRows(model, width, theme));
    return rows * kChipHeightPx * s + (rows - 1.0f) * kChipGapPx * s;
}

// Draws the chip row from top and returns the y below its last row.
float DrawSteps(const SnxPrepareModel& model, float x, float top, float width, const md3::Theme& theme) {
    const float s = theme.scale;
    const float chip_h = kChipHeightPx * s;
    const float marker = kChipMarkerPx * s;
    const float gap = kChipGapPx * s;
    const float pad = kChipPaddingPx * s;
    const float marker_gap = kChipMarkerGapPx * s;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    float chip_x = x;
    float y = top;
    for (int i = 0; i < model.count; ++i) {
        const float chip_w = ChipWidth(model.step[i].label, theme);
        if (chip_x > x && chip_x + chip_w > x + width) {
            chip_x = x;
            y += chip_h + gap;
        }
        const float state = md3::Tween(kChipTweenSalt + static_cast<md3::TweenId>(i),
                                       static_cast<float>(model.chip[i]), kChipTweenMs, md3::kCurveStandard);
        const ImU32 fill = ChipFill(theme, state);
        const ImU32 outline = ChipOutline(theme, state);
        const ImU32 text = ChipText(theme, state);
        if (draw != nullptr) {
            draw->AddRectFilled(ImVec2(chip_x, y), ImVec2(chip_x + chip_w, y + chip_h),
                                md3::FadeColor(fill), theme.corner_small);
            draw->AddRect(ImVec2(chip_x, y), ImVec2(chip_x + chip_w, y + chip_h),
                          md3::FadeColor(outline), theme.corner_small, 0, s);
            DrawChipMarker(model.chip[i], ImVec2(chip_x + pad + marker, y + chip_h * 0.5f), marker, 2.0f * s,
                           text);
        }
        TextAt(model.step[i].label, ImVec2(chip_x + pad + 2.0f * marker + marker_gap,
                                           y + (chip_h - theme.label_large) * 0.5f),
               theme.label_large, text);
        chip_x += chip_w + gap;
    }
    return y + chip_h;
}

void DrawPage(const SnxPrepareModel& model, float bar, float alpha) {
    const md3::Theme& theme = md3::CurrentTheme();
    const float s = theme.scale;
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, md3::ToImU32(theme.scheme.surface));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                   ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                   ImGuiWindowFlags_NoFocusOnAppearing;
    if (ImGui::Begin("##prepare_screen", nullptr, flags)) {
        const float pad = kPagePaddingPx * s;
        const float x = viewport->Pos.x + pad;
        const float width = viewport->Size.x - 2.0f * pad;
        const float bottom = viewport->Pos.y + viewport->Size.y - pad;

        float y = viewport->Pos.y + pad;
        if (model.name[0]) {
            TextAt(model.name, ImVec2(x, y), theme.title_large, md3::ToImU32(theme.scheme.on_surface));
            y += theme.title_large + kTitleToSubtitleGapPx * s;
        }
        TextAt(kSubtitle, ImVec2(x, y), theme.body_medium, md3::ToImU32(theme.scheme.on_surface_variant));

        /* The progress block sits at the bottom: measure it from the hint line up. */
        const float hint_h = kHintChipHeightPx * s;
        const float hint_y = bottom - hint_h;
        const float progress_bottom = hint_y - kBlockToHintsGapPx * s;
        const float note_h = model.note[0] ? theme.body_medium : 0.0f;
        const float count_h = theme.body_medium;
        const float percent_h = kPercentPx * s;
        const float step_h = model.fraction >= 0.0f && percent_h > theme.body_large ? percent_h : theme.body_large;
        const float chips_h = ChipBlockHeight(model, width, theme);
        float block_h = chips_h + kChipsToStepGapPx * s + step_h + kStepToBarGapPx * s +
                        md3::kProgressBarHeightPx * s + kBarToCountGapPx * s + count_h;
        if (note_h > 0.0f) block_h += kCountToNoteGapPx * s + note_h;
        y = progress_bottom - block_h;

        y = DrawSteps(model, x, y, width, theme);
        y += kChipsToStepGapPx * s;

        if (model.count > 0) {
            const int active = model.current >= 0 ? model.current : model.count - 1;
            const char* label = model.step[active].label;
            const float label_y = y + (step_h - theme.body_large);
            TextAt(label, ImVec2(x, label_y), theme.body_large, md3::ToImU32(theme.scheme.on_surface));
            const float label_w = TextWidth(label, theme.body_large).x;
            TextAt(model.step[active].detail,
                   ImVec2(x + label_w + kChipGapPx * s, label_y + theme.body_large - theme.body_medium),
                   theme.body_medium, md3::ToImU32(theme.scheme.on_surface_variant));
            if (model.fraction >= 0.0f) {
                char percent[16];
                std::snprintf(percent, sizeof percent, "%d%%", static_cast<int>(model.fraction * 100.0f + 0.5f));
                const float percent_w = TextWidth(percent, percent_h).x;
                TextAt(percent, ImVec2(x + width - percent_w, y + step_h - percent_h), percent_h,
                       md3::ToImU32(theme.scheme.on_surface));
            }
        }
        y += step_h + kStepToBarGapPx * s;

        ImGui::SetCursorScreenPos(ImVec2(x, y));
        md3::ProgressBar(bar, static_cast<float>(std::fmod(ImGui::GetTime(), md3::kProgressPeriodSeconds)), width);
        y += md3::kProgressBarHeightPx * s + kBarToCountGapPx * s;

        if (model.count_text[0])
            TextAt(model.count_text, ImVec2(x, y), theme.body_medium, md3::ToImU32(theme.scheme.on_surface_variant));
        if (model.left_text[0]) {
            const float left_w = TextWidth(model.left_text, theme.body_medium).x;
            TextAt(model.left_text, ImVec2(x + width - left_w, y), theme.body_medium,
                   md3::ToImU32(theme.scheme.on_surface_variant));
        }
        y += count_h + kCountToNoteGapPx * s;

        if (model.note[0])
            TextWrappedAt(model.note, ImVec2(x, y), theme.body_medium, md3::ToImU32(theme.scheme.on_surface_variant),
                          width);

        const float any_w = KeyChipWidth(kAnyKey, theme);
        DrawKeyChip(kAnyKey, ImVec2(x, hint_y), theme);
        TextAt(kAnyHint, ImVec2(x + any_w + kChipGapPx * s, hint_y + (hint_h - theme.body_medium) * 0.5f),
               theme.body_medium, md3::ToImU32(theme.scheme.on_surface_variant));
        const float esc_w = KeyChipWidth(kEscKey, theme);
        const float quit_w = TextWidth(kEscHint, theme.body_medium).x;
        const float group_x = x + width - (esc_w + kChipGapPx * s + quit_w);
        DrawKeyChip(kEscKey, ImVec2(group_x, hint_y), theme);
        TextAt(kEscHint, ImVec2(group_x + esc_w + kChipGapPx * s, hint_y + (hint_h - theme.body_medium) * 0.5f),
               theme.body_medium, md3::ToImU32(theme.scheme.on_surface_variant));
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(4);
}

} // namespace

void prepare_view_draw(ImguiFrame* frame) {
    if (frame == nullptr) return;
    const bool shown = frame->prepare.shown != 0;
    if (!shown && !g_was_shown && !g_fading) return;

    ImGuiStyle saved = ImGui::GetStyle();
    md3::ApplyTheme(md3::SchemeFromSeed(engine_menu_scheme_seed()),
                    md3::UiScale(frame->window_h, frame->display_scale));
    md3::SetReduceMotion(engine_menu_reduce_motion());

    if (shown) {
        prepare_screen_model(&frame->prepare, &g_last);
        g_have_last = true;
        /* a new page or a bar that was indeterminate starts at the value, not on its way up from -1 */
        if (!g_was_shown || g_bar_value < 0.0f) g_bar_value = g_last.fraction;
        g_was_shown = true;
        g_fading = false;
    } else if (g_was_shown) {
        g_was_shown = false;
        g_fading = true;
        g_fade_ms = 0.0f;
    } else {
        g_fade_ms += frame->dt * 1000.0f;
    }

    float alpha = 1.0f;
    if (g_fading) {
        alpha = md3::PrepareFadeAlpha(g_fade_ms > 0.0f ? static_cast<int>(g_fade_ms) : 0, md3::ReduceMotion());
        if (alpha <= 0.0f) {
            g_fading = false;
            g_have_last = false;
            ImGui::GetStyle() = saved;
            return;
        }
    }
    if (!g_have_last) {
        ImGui::GetStyle() = saved;
        return;
    }
    float bar = g_last.fraction;
    if (bar >= 0.0f) {
        if (md3::ReduceMotion())
            g_bar_value = bar;
        else
            g_bar_value = md3::FollowStep(g_bar_value, bar, frame->dt, kBarFollowSeconds);
        bar = g_bar_value;
    }
    DrawPage(g_last, bar, alpha);
    ImGui::GetStyle() = saved;
}

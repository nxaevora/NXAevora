// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The game's notification as an engine ImGui snackbar (toast_view.h): one line of body text on an inverse surface
// container with the theme's inverse text colour, centred at the bottom of the frame above the bottom safe inset. Its
// width comes from the text plus the padding, limited to the frame's width minus the margins. It fades in and out
// through md3::ToastAlpha. It runs on the presenting thread under vk_lock.

#include "nx/gpu/vk/toast_view.h"

#include <cfloat>

#include "imgui.h"
#include "nx/gpu/vk/engine_menu.h"
#include "nx/gpu/vk/md3/md3_layout.h"
#include "nx/gpu/vk/md3/md3_motion.h"
#include "nx/gpu/vk/md3/md3_scale.h"
#include "nx/gpu/vk/md3/md3_theme.h"

namespace {

// The snackbar's sizes in pixels at 1080p, each multiplied by the theme scale.
constexpr float kToastPaddingPx = 16.0f;
constexpr float kToastMarginPx = 16.0f;
constexpr float kToastBottomGapPx = 24.0f;

} // namespace

void toast_view_draw(ImguiFrame* frame) {
    if (frame == nullptr || frame->toast.shown == 0) return;

    const ImGuiStyle saved = ImGui::GetStyle();
    md3::ApplyTheme(md3::SchemeFromSeed(engine_menu_scheme_seed()),
                    md3::UiScale(frame->window_h, frame->display_scale));
    md3::SetReduceMotion(engine_menu_reduce_motion());

    const md3::Theme& theme = md3::CurrentTheme();
    const float alpha = md3::ToastAlpha(frame->toast.since_ms, frame->toast.left_ms, md3::ReduceMotion());
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    if (alpha > 0.0f && draw != nullptr && font != nullptr) {
        const float s = theme.scale;
        const float padding = kToastPaddingPx * s;
        const float margin = kToastMarginPx * s;
        const ImVec2 text = font->CalcTextSizeA(theme.body_medium, FLT_MAX, 0.0f, frame->toast.text);
        const float max_width = frame->w - 2.0f * margin;
        float width = text.x + 2.0f * padding;
        if (width > max_width) width = max_width;
        if (width < 0.0f) width = 0.0f;
        const float height = text.y + 2.0f * padding;
        const float safe_bottom = frame->vpad.safe[1] + frame->vpad.safe[3];
        const float x = (frame->w - width) * 0.5f;
        float y = safe_bottom - kToastBottomGapPx * s - height;
        if (y < 0.0f) y = 0.0f;
        // An inverse container in the dark scheme: the light on-surface fill with the dark surface text.
        const ImU32 fill = md3::ToImU32(theme.scheme.on_surface);
        const ImU32 ink = md3::ToImU32(theme.scheme.surface);
        draw->AddRectFilled(ImVec2(x, y), ImVec2(x + width, y + height), md3::FadeColor(fill, alpha),
                            theme.corner_small);
        /* a line wider than the limited snackbar is cut to its rectangle: no wrap */
        draw->PushClipRect(ImVec2(x, y), ImVec2(x + width, y + height), true);
        draw->AddText(font, theme.body_medium,
                      ImVec2(x + (width - text.x) * 0.5f, y + (height - text.y) * 0.5f),
                      md3::FadeColor(ink, alpha), frame->toast.text);
        draw->PopClipRect();
    }

    ImGui::GetStyle() = saved;
}

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The on-screen controls as an engine ImGui page (vpad_view.h): each control as an MD3 shape with its label, the D-pad
// as four segments, the stick as a ring and a knob, and edit mode's grid, selected outline and bar. All of it is drawn
// on the background draw list, with every colour's alpha multiplied by the control alpha. It takes no input.

#include "nx/gpu/vk/vpad_view.h"

#include <cfloat>

#include "imgui.h"
#include "nx/gpu/vk/engine_menu.h"
#include "nx/gpu/vk/md3/md3_motion.h"
#include "nx/gpu/vk/md3/md3_scale.h"
#include "nx/gpu/vk/md3/md3_theme.h"

namespace {

// The controls' sizes in pixels at 1080p, each multiplied by the theme scale.
constexpr float kBarPaddingPx = 8.0f;
constexpr float kSelectedOutlinePx = 2.0f;
constexpr float kDpadSegments = 3.0f; // the D-pad is this many segments wide

ImVec2 BoxMin(const float box[4]) { return ImVec2(box[0], box[1]); }
ImVec2 BoxMax(const float box[4]) { return ImVec2(box[0] + box[2], box[1] + box[3]); }
float BoxShorter(const float box[4]) { return box[2] < box[3] ? box[2] : box[3]; }

void DrawCentered(ImDrawList* draw, ImFont* font, const char* text, const float box[4], float size, ImU32 color,
                  float alpha) {
    if (draw == nullptr || font == nullptr || text == nullptr || text[0] == '\0') return;
    const ImVec2 text_size = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    draw->AddText(font, size,
                  ImVec2(box[0] + (box[2] - text_size.x) * 0.5f, box[1] + (box[3] - text_size.y) * 0.5f),
                  md3::FadeColor(color, alpha), text);
}

// Draws the shape of a button, released or pressed, and returns its label's colour (not faded).
ImU32 DrawShape(ImDrawList* draw, const float box[4], int round, int pressed, const md3::Theme& theme, float alpha) {
    const ImU32 fill = md3::ToImU32(pressed ? theme.scheme.primary : theme.scheme.surface_container);
    const ImU32 outline = md3::ToImU32(pressed ? theme.scheme.primary : theme.scheme.outline);
    if (round) {
        const ImVec2 center(box[0] + box[2] * 0.5f, box[1] + box[3] * 0.5f);
        const float radius = BoxShorter(box) * 0.5f;
        draw->AddCircleFilled(center, radius, md3::FadeColor(fill, alpha), 0);
        draw->AddCircle(center, radius, md3::FadeColor(outline, alpha), 0, theme.scale);
    } else {
        const float corner = theme.corner_medium;
        draw->AddRectFilled(BoxMin(box), BoxMax(box), md3::FadeColor(fill, alpha), corner);
        draw->AddRect(BoxMin(box), BoxMax(box), md3::FadeColor(outline, alpha), corner, 0, theme.scale);
    }
    return md3::ToImU32(pressed ? theme.scheme.on_primary : theme.scheme.on_surface);
}

void DrawButton(ImDrawList* draw, ImFont* font, const SnxVpadControlCopy& control, const md3::Theme& theme,
                float alpha) {
    const ImU32 ink = DrawShape(draw, control.box, control.round, control.pressed, theme, alpha);
    DrawCentered(draw, font, control.label, control.box, theme.label_large, ink, alpha);
}

// The D-pad's four segments around its middle, each pressed on its own.
void DrawDpad(ImDrawList* draw, const float box[4], unsigned dpad, const md3::Theme& theme, float alpha) {
    const float t = BoxShorter(box) / kDpadSegments;
    float seg[4];
    seg[0] = box[0] + t;
    seg[1] = box[1];
    seg[2] = box[2] - 2.0f * t;
    seg[3] = t;
    DrawShape(draw, seg, 0, (dpad & SNX_VPAD_DPAD_UP) != 0, theme, alpha);
    seg[1] = box[1] + box[3] - t;
    DrawShape(draw, seg, 0, (dpad & SNX_VPAD_DPAD_DOWN) != 0, theme, alpha);
    seg[0] = box[0];
    seg[1] = box[1] + t;
    seg[2] = t;
    seg[3] = box[3] - 2.0f * t;
    DrawShape(draw, seg, 0, (dpad & SNX_VPAD_DPAD_LEFT) != 0, theme, alpha);
    seg[0] = box[0] + box[2] - t;
    DrawShape(draw, seg, 0, (dpad & SNX_VPAD_DPAD_RIGHT) != 0, theme, alpha);
}

// The stick's ring and its knob at the knob position, the pressed knob in the primary colour.
void DrawStick(ImDrawList* draw, const float box[4], float knob_x, float knob_y, int pressed, const md3::Theme& theme,
               float alpha) {
    const ImVec2 center(box[0] + box[2] * 0.5f, box[1] + box[3] * 0.5f);
    const float radius = BoxShorter(box) * 0.5f;
    const ImU32 outline = md3::ToImU32(theme.scheme.outline);
    const ImU32 knob_fill = md3::ToImU32(pressed ? theme.scheme.primary : theme.scheme.surface_container_highest);
    const ImVec2 knob(center.x + knob_x * radius, center.y + knob_y * radius);
    const float knob_radius = radius / SNX_VPAD_STICK_KNOB;
    draw->AddCircle(center, radius, md3::FadeColor(outline, alpha), 0, theme.scale);
    draw->AddCircleFilled(knob, knob_radius, md3::FadeColor(knob_fill, alpha), 0);
    draw->AddCircle(knob, knob_radius, md3::FadeColor(outline, alpha), 0, theme.scale);
}

// Edit mode: the grid, and the bar as a surface strip with its labels.
void DrawEdit(ImDrawList* draw, ImFont* font, const SnxVpadCopy& vpad, const md3::Theme& theme, float alpha) {
    if (vpad.snap && vpad.grid > 0.0f) {
        const ImU32 line = md3::FadeColor(md3::ToImU32(theme.scheme.outline_variant), alpha);
        const float right = vpad.safe[0] + vpad.safe[2], bottom = vpad.safe[1] + vpad.safe[3];
        for (float x = vpad.safe[0]; x <= right; x += vpad.grid)
            draw->AddLine(ImVec2(x, vpad.safe[1]), ImVec2(x, bottom), line, theme.scale);
        for (float y = vpad.safe[1]; y <= bottom; y += vpad.grid)
            draw->AddLine(ImVec2(vpad.safe[0], y), ImVec2(right, y), line, theme.scale);
    }
    const float pad = kBarPaddingPx * theme.scale;
    const float* first = vpad.bar[0].box;
    float left = first[0], top = first[1], right = first[0] + first[2], bottom = first[1] + first[3];
    for (int i = 1; i < SNX_VPAD_BAR_COUNT; ++i) {
        const float* box = vpad.bar[i].box;
        if (box[0] < left) left = box[0];
        if (box[1] < top) top = box[1];
        if (box[0] + box[2] > right) right = box[0] + box[2];
        if (box[1] + box[3] > bottom) bottom = box[1] + box[3];
    }
    draw->AddRectFilled(ImVec2(left - pad, top - pad * 0.5f), ImVec2(right + pad, bottom + pad * 0.5f),
                        md3::FadeColor(md3::ToImU32(theme.scheme.surface_container), alpha), theme.corner_small);
    for (int i = 0; i < SNX_VPAD_BAR_COUNT; ++i)
        DrawCentered(draw, font, vpad.bar[i].label, vpad.bar[i].box, theme.body_medium,
                     md3::ToImU32(theme.scheme.on_surface), alpha);
}

} // namespace

void vpad_view_draw(ImguiFrame* frame) {
    if (frame == nullptr || frame->vpad.shown == 0) return;

    const ImGuiStyle saved = ImGui::GetStyle();
    md3::ApplyTheme(md3::SchemeFromSeed(engine_menu_scheme_seed()),
                    md3::UiScale(frame->window_h, frame->display_scale));
    md3::SetReduceMotion(engine_menu_reduce_motion());

    const md3::Theme& theme = md3::CurrentTheme();
    const SnxVpadCopy& vpad = frame->vpad;
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    ImFont* font = ImGui::GetFont();
    if (draw != nullptr) {
        if (vpad.editing) DrawEdit(draw, font, vpad, theme, vpad.alpha);
        for (int c = 0; c < SNX_VPAD_COUNT; ++c) {
            const SnxVpadControlCopy& control = vpad.control[c];
            if (!control.shown) continue;
            if (control.kind == SNX_VPAD_KIND_BUTTON)
                DrawButton(draw, font, control, theme, vpad.alpha);
            else if (control.kind == SNX_VPAD_KIND_DPAD)
                DrawDpad(draw, control.box, control.dpad, theme, vpad.alpha);
            else if (control.kind == SNX_VPAD_KIND_STICK)
                DrawStick(draw, control.box, control.knob_x, control.knob_y, control.pressed, theme, vpad.alpha);
        }
        /* the selected control's outline goes after the controls, so their fill and border do not cover it */
        if (vpad.editing && vpad.selected >= 0 && vpad.selected < SNX_VPAD_COUNT) {
            const float* box = vpad.control[vpad.selected].box;
            draw->AddRect(BoxMin(box), BoxMax(box), md3::FadeColor(md3::ToImU32(theme.scheme.primary), vpad.alpha),
                          theme.corner_small, 0, kSelectedOutlinePx * theme.scale);
        }
    }

    ImGui::GetStyle() = saved;
}

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The software keyboard's dialog (engine_keyboard.h). The pure rules (the key
// grid, the line edit and its limits, the password mask) are above the ImGui
// guard, so the pure test links them alone. The dialog lives below it.

#include "nx/gpu/vk/engine_keyboard.h"

#include <cstring>

#include "nx/gpu/vk/imgui_text.h"

namespace {

const char* const kLetterRows[kEngineKeyboardGridRows] = {"1234567890", "qwertyuiop",
                                                          "asdfghjkl-", "zxcvbnm,.?"};
const char* const kSymbolRows[kEngineKeyboardGridRows] = {"1234567890", "@#$%&*()!+",
                                                          "-_=[]{}<>/", "\\|;:'\",.?/"};
const char* const kNumberRows[kEngineKeyboardNumberRows] = {"123", "456", "789", ".0-"};

int EncodeCodepoint(unsigned codepoint, char out[4]) {
    if (codepoint < 0x80u) {
        out[0] = static_cast<char>(codepoint);
        return 1;
    }
    if (codepoint < 0x800u) {
        out[0] = static_cast<char>(0xC0u | (codepoint >> 6));
        out[1] = static_cast<char>(0x80u | (codepoint & 0x3Fu));
        return 2;
    }
    if (codepoint < 0x10000u) {
        if (codepoint >= 0xD800u && codepoint <= 0xDFFFu) return 0;
        out[0] = static_cast<char>(0xE0u | (codepoint >> 12));
        out[1] = static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu));
        out[2] = static_cast<char>(0x80u | (codepoint & 0x3Fu));
        return 3;
    }
    if (codepoint <= 0x10FFFFu) {
        out[0] = static_cast<char>(0xF0u | (codepoint >> 18));
        out[1] = static_cast<char>(0x80u | ((codepoint >> 12) & 0x3Fu));
        out[2] = static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu));
        out[3] = static_cast<char>(0x80u | (codepoint & 0x3Fu));
        return 4;
    }
    return 0;
}

bool InsertBytes(EngineKeyboardState& state, const char* bytes, int length, unsigned units,
                 unsigned max) {
    const int text_length = static_cast<int>(std::strlen(state.text));
    if (state.cursor < 0) state.cursor = 0;
    if (state.cursor > text_length) state.cursor = text_length;
    while (state.cursor > 0 &&
           (static_cast<unsigned char>(state.text[state.cursor]) & 0xC0u) == 0x80u)
        --state.cursor;
    if (EngineKeyboardUnits(state.text) + units > max) return false;
    if (static_cast<size_t>(text_length) + static_cast<size_t>(length) >= sizeof state.text)
        return false;
    std::memmove(state.text + state.cursor + length, state.text + state.cursor,
                 static_cast<size_t>(text_length - state.cursor + 1));
    std::memcpy(state.text + state.cursor, bytes, static_cast<size_t>(length));
    state.cursor += length;
    return true;
}

// The length of the complete UTF-8 character at text[i]: 1 for ASCII, 0 for a byte at or above 0x80 that
// does not start a complete sequence (a stray continuation byte, a bad continuation, or a byte cut by
// length).
int CompleteCharacter(const char* text, int i, int length) {
    const unsigned char lead = static_cast<unsigned char>(text[i]);
    if (lead < 0x80u) return 1;
    const int step = imgui_text_utf8_len(lead);
    if (step < 2 || i + step > length) return 0;
    for (int j = 1; j < step; ++j)
        if ((static_cast<unsigned char>(text[i + j]) & 0xC0u) != 0x80u) return 0;
    return step;
}

} // namespace

int EngineKeyboardPrevBoundary(const char* text, int pos) {
    if (text == nullptr || pos <= 0) return 0;
    int prev = pos - 1;
    while (prev > 0 && (static_cast<unsigned char>(text[prev]) & 0xC0u) == 0x80u) --prev;
    return prev;
}

int EngineKeyboardNextBoundary(const char* text, int pos) {
    if (text == nullptr) return 0;
    const int length = static_cast<int>(std::strlen(text));
    if (pos >= length) return length;
    if (pos < 0) return 0;
    int next = pos + 1;
    while (next < length && (static_cast<unsigned char>(text[next]) & 0xC0u) == 0x80u) ++next;
    return next;
}

unsigned EngineKeyboardUnits(const char* text) {
    if (text == nullptr) return 0;
    return imgui_text_utf16_units(text, std::strlen(text));
}

unsigned EngineKeyboardCount(const char* text) {
    if (text == nullptr) return 0;
    unsigned count = 0;
    for (int i = 0; text[i] != '\0'; ++count) {
        int step = imgui_text_utf8_len(static_cast<unsigned char>(text[i]));
        if (step < 1) step = 1;
        i += step;
    }
    return count;
}

char EngineKeyboardGridKey(int layer, bool shift, int row, int col) {
    if (row < 0 || row >= kEngineKeyboardGridRows || col < 0 || col >= kEngineKeyboardGridCols)
        return 0;
    const char* const* rows = layer == kEngineKeyboardLayerSymbols ? kSymbolRows : kLetterRows;
    char key = rows[row][col];
    if (layer == kEngineKeyboardLayerLetters && shift && key >= 'a' && key <= 'z')
        key = static_cast<char>(key - 'a' + 'A');
    return key;
}

char EngineKeyboardNumberKey(int row, int col) {
    if (row < 0 || row >= kEngineKeyboardNumberRows || col < 0 || col >= kEngineKeyboardNumberCols)
        return 0;
    return kNumberRows[row][col];
}

bool EngineKeyboardAccepts(bool numbers, unsigned codepoint) {
    if (codepoint < 0x20u || codepoint == 0x7Fu) return false;
    if (numbers && (codepoint < '0' || codepoint > '9')) return false;
    return true;
}

bool EngineKeyboardToggleShift(bool shift) { return !shift; }

int EngineKeyboardToggleLayer(int layer) {
    return layer == kEngineKeyboardLayerLetters ? kEngineKeyboardLayerSymbols
                                                : kEngineKeyboardLayerLetters;
}

void EngineKeyboardReset(EngineKeyboardState& state, const char* initial, unsigned max) {
    const char* source = initial != nullptr ? initial : "";
    size_t length = std::strlen(source);
    if (length >= sizeof state.text) length = sizeof state.text - 1;
    const int source_length = static_cast<int>(length);
    unsigned units = 0;
    size_t out = 0;
    for (int i = 0; i < source_length;) {
        const int step = CompleteCharacter(source, i, source_length);
        if (step == 0) { // the same rule as a paste: skip a byte that is not a complete sequence
            ++i;
            continue;
        }
        if (out + static_cast<size_t>(step) >= sizeof state.text) break;
        const unsigned add = step == 4 ? 2u : 1u;
        if (units + add > max) break;
        std::memcpy(state.text + out, source + i, static_cast<size_t>(step));
        out += static_cast<size_t>(step);
        units += add;
        i += step;
    }
    state.text[out] = '\0';
    state.cursor = static_cast<int>(out);
    state.layer = kEngineKeyboardLayerLetters;
    state.shift = false;
    state.password_shown = false;
    state.attempted = false;
    state.closing = false;
    state.answer = 0;
}

bool EngineKeyboardInsert(EngineKeyboardState& state, unsigned codepoint, unsigned max) {
    if (codepoint < 0x20u || codepoint == 0x7Fu) return false;
    char bytes[4];
    const int length = EncodeCodepoint(codepoint, bytes);
    if (length == 0) return false;
    const unsigned units = codepoint >= 0x10000u ? 2u : 1u;
    return InsertBytes(state, bytes, length, units, max);
}

bool EngineKeyboardInsertText(EngineKeyboardState& state, const char* text, unsigned max) {
    if (text == nullptr) return false;
    const int length = static_cast<int>(std::strlen(text));
    bool inserted = false;
    for (int i = 0; i < length;) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        const int step = CompleteCharacter(text, i, length);
        if (step == 0) { // a byte at or above 0x80 that is not a complete sequence is skipped
            ++i;
            continue;
        }
        if (step == 1 && lead < 0x80u && (lead < 0x20u || lead == 0x7Fu)) {
            ++i;
            continue;
        }
        const unsigned units = step == 4 ? 2u : 1u;
        if (!InsertBytes(state, text + i, step, units, max)) break;
        inserted = true;
        i += step;
    }
    return inserted;
}

bool EngineKeyboardBackspace(EngineKeyboardState& state) {
    const int length = static_cast<int>(std::strlen(state.text));
    if (state.cursor <= 0) return false;
    const int prev = EngineKeyboardPrevBoundary(state.text, state.cursor);
    std::memmove(state.text + prev, state.text + state.cursor,
                 static_cast<size_t>(length - state.cursor + 1));
    state.cursor = prev;
    return true;
}

bool EngineKeyboardDelete(EngineKeyboardState& state) {
    const int length = static_cast<int>(std::strlen(state.text));
    if (state.cursor >= length) return false;
    const int next = EngineKeyboardNextBoundary(state.text, state.cursor);
    std::memmove(state.text + state.cursor, state.text + next,
                 static_cast<size_t>(length - next + 1));
    return true;
}

void EngineKeyboardMoveLeft(EngineKeyboardState& state) {
    state.cursor = EngineKeyboardPrevBoundary(state.text, state.cursor);
}

void EngineKeyboardMoveRight(EngineKeyboardState& state) {
    state.cursor = EngineKeyboardNextBoundary(state.text, state.cursor);
}

void EngineKeyboardMoveHome(EngineKeyboardState& state) { state.cursor = 0; }

void EngineKeyboardMoveEnd(EngineKeyboardState& state) {
    state.cursor = static_cast<int>(std::strlen(state.text));
}

bool EngineKeyboardMinMet(const EngineKeyboardState& state, unsigned min) {
    return EngineKeyboardUnits(state.text) >= min;
}

#ifndef ENGINE_KEYBOARD_PURE_TEST

#include <cfloat>
#include <cstdio>

#include <SDL3/SDL.h>
#include <SDL3/SDL_gamepad.h>

#include "imgui.h"
#include "imgui_internal.h"
#include "nx/gpu/vk/imgui_glue.h"
#include "nx/gpu/vk/imgui_input.h"
#include "nx/runtime/platform/input_mode.h"
#include "nx/gpu/vk/md3/md3_theme.h"
#include "nx/gpu/vk/md3/md3_widgets.h"

static_assert(kEngineKeyboardTextMax == IMGUI_KB_TEXT, "the keyboard's line");

namespace {

constexpr const char* kDialogId = "software_keyboard_dialog";
constexpr float kDialogWidthPx = 712.0f;
constexpr float kKeyGapPx = 6.0f;
constexpr float kRowGapPx = 8.0f;
constexpr float kNumberKeyWidthPx = 140.0f;
constexpr float kCounterHeightPx = 22.0f;
constexpr float kHintHeightPx = 32.0f;
constexpr float kShiftWidthPx = 96.0f;
constexpr float kLayerWidthPx = 64.0f;
constexpr float kIconWidthPx = 64.0f;
constexpr float kButtonsGapPx = 8.0f;
constexpr float kHintGroupGapPx = 24.0f;
constexpr float kHintSmallGapPx = 8.0f;
constexpr float kHintDotPx = 24.0f;
constexpr float kHintPillPaddingPx = 8.0f;
constexpr float kStickDeadzone = 0.5f;
constexpr float kTriggerDown = 0.5f;

EngineKeyboardState g_keyboard{};
ImguiKeyboard g_last_box{};
bool g_open = false;

enum class HintDevice { Keyboard, Gamepad };
HintDevice g_hint_device = HintDevice::Keyboard;

void CloseStaleDialog() {
    if (!ImGui::IsPopupOpen(kDialogId, ImGuiPopupFlags_None)) return;
    ImGuiContext* context = ImGui::GetCurrentContext();
    if (context != nullptr && context->OpenPopupStack.Size > 0)
        ImGui::ClosePopupToLevel(context->OpenPopupStack.Size - 1, false);
}

void HandlePhysicalInput(bool numbers, unsigned max) {
    ImGuiIO& io = ImGui::GetIO();
    for (int i = 0; i < io.InputQueueCharacters.Size; ++i) {
        const unsigned codepoint = static_cast<unsigned>(io.InputQueueCharacters[i]);
        if (!EngineKeyboardAccepts(numbers, codepoint)) continue;
        EngineKeyboardInsert(g_keyboard, codepoint, max);
    }
    if (io.InputQueueCharacters.Size > 0) io.InputQueueCharacters.resize(0);
    if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) EngineKeyboardBackspace(g_keyboard);
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) EngineKeyboardDelete(g_keyboard);
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false)) EngineKeyboardMoveLeft(g_keyboard);
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, false)) EngineKeyboardMoveRight(g_keyboard);
    if (ImGui::IsKeyPressed(ImGuiKey_Home, false)) EngineKeyboardMoveHome(g_keyboard);
    if (ImGui::IsKeyPressed(ImGuiKey_End, false)) EngineKeyboardMoveEnd(g_keyboard);
}

void ReadDialogKeys(bool appearing, bool numbers, unsigned max, bool& submit_ok,
                    bool& submit_cancel) {
    const ImGuiID dialog_id = ImGui::GetID("##software_keyboard_input");
    const ImGuiKey owned[] = {ImGuiKey_Space,
                              ImGuiKey_Enter,
                              ImGuiKey_KeypadEnter,
                              ImGuiKey_Escape,
                              ImGuiKey_LeftArrow,
                              ImGuiKey_RightArrow,
                              ImGuiKey_Home,
                              ImGuiKey_End,
                              ImGuiKey_GamepadFaceDown,
                              ImGuiKey_GamepadFaceRight,
                              ImGuiKey_GamepadFaceLeft,
                              ImGuiKey_GamepadFaceUp};
    for (ImGuiKey key : owned) ImGui::SetKeyOwner(key, dialog_id);

    const bool gp_a = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false);
    const bool gp_b = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
    const bool gp_x = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft, false);
    const bool gp_y = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false);
    const bool gp_l = ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false);
    const bool gp_r = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false);
    const bool gp_start = ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false);
    if (gp_b) EngineKeyboardBackspace(g_keyboard);
    if (gp_x && EngineKeyboardAccepts(numbers, ' ')) EngineKeyboardInsert(g_keyboard, ' ', max);
    if (gp_y) g_keyboard.shift = EngineKeyboardToggleShift(g_keyboard.shift);
    if (gp_l) EngineKeyboardMoveLeft(g_keyboard);
    if (gp_r) EngineKeyboardMoveRight(g_keyboard);
    if (gp_start) submit_ok = true;
    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
        ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))
        submit_ok = true;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) submit_cancel = true;
    if (gp_a || gp_b || gp_x || gp_y || gp_l || gp_r || gp_start) ImGui::SetNavCursorVisible(true);
    if (gp_a && !appearing) {
        ImGuiContext* context = ImGui::GetCurrentContext();
        if (context != nullptr && context->NavId != 0 &&
            context->NavWindow == ImGui::GetCurrentWindow())
            ImGui::ActivateItemByID(context->NavId);
    }
}

void DrawLetterGrid(float width, bool appearing, unsigned max) {
    const md3::Theme& theme = md3::CurrentTheme();
    const float s = theme.scale;
    const float gap = kKeyGapPx * s;
    const float key_width = (width - 9.0f * gap) / 10.0f;
    const float row_step = md3::kButtonHeightPx * s + kRowGapPx * s;
    const ImVec2 start = ImGui::GetCursorPos();
    char id[48];
    for (int row = 0; row < kEngineKeyboardGridRows; ++row) {
        for (int col = 0; col < kEngineKeyboardGridCols; ++col) {
            char label[2];
            label[0] = EngineKeyboardGridKey(g_keyboard.layer, g_keyboard.shift, row, col);
            label[1] = '\0';
            if (label[0] == '\0') continue;
            ImGui::SetCursorPos(
                ImVec2(start.x + col * (key_width + gap), start.y + row * row_step));
            std::snprintf(id, sizeof id, "##software_keyboard_key_%d_%d", row, col);
            const bool pressed = md3::KeyButton(id, label, key_width, md3::ButtonKind::Tonal);
            if (appearing && row == 2 && col == 0) ImGui::SetItemDefaultFocus();
            if (pressed) EngineKeyboardInsert(g_keyboard, static_cast<unsigned char>(label[0]), max);
        }
    }

    const float y = start.y + 4.0f * row_step;
    const float shift_width = kShiftWidthPx * s;
    const float layer_width = kLayerWidthPx * s;
    const float icon_width = kIconWidthPx * s;
    const float space_width = width - (shift_width + layer_width + 3.0f * icon_width) - 5.0f * gap;
    float x = start.x;
    ImGui::SetCursorPos(ImVec2(x, y));
    if (md3::KeyButton("##software_keyboard_shift", "Shift", shift_width,
                       g_keyboard.shift ? md3::ButtonKind::Filled : md3::ButtonKind::Tonal))
        g_keyboard.shift = EngineKeyboardToggleShift(g_keyboard.shift);
    x += shift_width + gap;
    ImGui::SetCursorPos(ImVec2(x, y));
    if (md3::KeyButton("##software_keyboard_layer",
                       g_keyboard.layer == kEngineKeyboardLayerLetters ? "123" : "abc", layer_width,
                       md3::ButtonKind::Tonal))
        g_keyboard.layer = EngineKeyboardToggleLayer(g_keyboard.layer);
    x += layer_width + gap;
    ImGui::SetCursorPos(ImVec2(x, y));
    if (md3::KeyButton("##software_keyboard_space", "Space", space_width, md3::ButtonKind::Tonal))
        EngineKeyboardInsert(g_keyboard, ' ', max);
    x += space_width + gap;
    ImGui::SetCursorPos(ImVec2(x, y));
    if (md3::KeyIconButton("##software_keyboard_backspace", md3::icon::kBackspace, icon_width,
                           md3::ButtonKind::Tonal))
        EngineKeyboardBackspace(g_keyboard);
    x += icon_width + gap;
    ImGui::SetCursorPos(ImVec2(x, y));
    if (md3::KeyIconButton("##software_keyboard_left", md3::icon::kChevronLeft, icon_width,
                           md3::ButtonKind::Tonal))
        EngineKeyboardMoveLeft(g_keyboard);
    x += icon_width + gap;
    ImGui::SetCursorPos(ImVec2(x, y));
    if (md3::KeyIconButton("##software_keyboard_right", md3::icon::kChevronRight, icon_width,
                           md3::ButtonKind::Tonal))
        EngineKeyboardMoveRight(g_keyboard);
    ImGui::SetCursorPos(ImVec2(start.x, start.y + 5.0f * row_step));
}

void DrawNumberPad(float width, bool appearing, unsigned max) {
    const md3::Theme& theme = md3::CurrentTheme();
    const float s = theme.scale;
    const float gap = kKeyGapPx * s;
    const float key_width = kNumberKeyWidthPx * s;
    const float row_step = md3::kButtonHeightPx * s + kRowGapPx * s;
    const float grid_width = 3.0f * key_width + 2.0f * gap;
    const ImVec2 start = ImGui::GetCursorPos();
    const float offset = (width - grid_width) * 0.5f;
    char id[48];
    for (int row = 0; row < kEngineKeyboardNumberRows; ++row) {
        for (int col = 0; col < kEngineKeyboardNumberCols; ++col) {
            char label[2];
            label[0] = EngineKeyboardNumberKey(row, col);
            label[1] = '\0';
            ImGui::SetCursorPos(
                ImVec2(start.x + offset + col * (key_width + gap), start.y + row * row_step));
            std::snprintf(id, sizeof id, "##software_keyboard_number_%d_%d", row, col);
            const bool pressed = md3::KeyButton(id, label, key_width, md3::ButtonKind::Tonal);
            if (appearing && row == 0 && col == 0) ImGui::SetItemDefaultFocus();
            if (pressed) EngineKeyboardInsert(g_keyboard, static_cast<unsigned char>(label[0]), max);
        }
    }
    ImGui::SetCursorPos(ImVec2(start.x + offset, start.y + 4.0f * row_step));
    if (md3::KeyIconButton("##software_keyboard_number_backspace", md3::icon::kBackspace,
                           grid_width, md3::ButtonKind::Tonal))
        EngineKeyboardBackspace(g_keyboard);
    ImGui::SetCursorPos(ImVec2(start.x, start.y + 5.0f * row_step));
}

float ButtonWidth(const char* label, const md3::Theme& theme) {
    ImFont* font = ImGui::GetFont();
    if (font == nullptr) return md3::kButtonMinWidthPx * theme.scale;
    const ImVec2 size = font->CalcTextSizeA(theme.label_large, FLT_MAX, 0.0f, label);
    const float min_width = md3::kButtonMinWidthPx * theme.scale;
    const float text_width = size.x + 2.0f * md3::kButtonPaddingPx * theme.scale;
    return text_width > min_width ? text_width : min_width;
}

void DrawButtons(float width, const char* ok_label, bool& submit_ok, bool& submit_cancel) {
    const md3::Theme& theme = md3::CurrentTheme();
    const float s = theme.scale;
    const float gap = kButtonsGapPx * s;
    const float cancel_width = ButtonWidth("Cancel", theme);
    const float ok_width = ButtonWidth(ok_label, theme);
    const ImVec2 start = ImGui::GetCursorPos();
    ImGui::SetCursorPos(ImVec2(start.x + width - cancel_width - gap - ok_width, start.y));
    if (md3::Button("##software_keyboard_cancel", "Cancel", md3::ButtonKind::Text))
        submit_cancel = true;
    ImGui::SameLine(0.0f, gap);
    if (md3::Button("##software_keyboard_ok", ok_label, md3::ButtonKind::Filled)) submit_ok = true;
}

void DrawCounter(const ImguiKeyboard& box, float width) {
    const md3::Theme& theme = md3::CurrentTheme();
    const float s = theme.scale;
    const unsigned units = EngineKeyboardUnits(g_keyboard.text);
    char counter[32];
    std::snprintf(counter, sizeof counter, "%u / %u", units, box.max);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const ImVec2 line_origin = ImGui::GetCursorScreenPos();
    const float line_height = kCounterHeightPx * s;
    ImGui::Dummy(ImVec2(width, line_height));
    if (font == nullptr) return;
    const ImVec2 counter_size = font->CalcTextSizeA(theme.body_medium, FLT_MAX, 0.0f, counter);
    const float line_text_y = line_origin.y + (line_height - counter_size.y) * 0.5f;
    draw->AddText(font, theme.body_medium,
                  ImVec2(line_origin.x + width - counter_size.x, line_text_y),
                  md3::FadeColor(md3::ToImU32(theme.scheme.on_surface_variant)), counter);
    if (box.min > 0 && g_keyboard.attempted && units < box.min) {
        char error[48];
        std::snprintf(error, sizeof error, "At least %u character%s", box.min,
                      box.min == 1 ? "" : "s");
        draw->AddText(font, theme.body_medium, ImVec2(line_origin.x, line_text_y),
                      md3::FadeColor(md3::ToImU32(theme.scheme.error)), error);
    }
}

ImVec2 HintTextSize(const char* text, float px) {
    ImFont* font = ImGui::GetFont();
    if (font == nullptr || text == nullptr) return ImVec2(0.0f, px);
    return font->CalcTextSizeA(px, FLT_MAX, 0.0f, text);
}

void HintTextAt(ImDrawList* draw, const char* text, ImVec2 pos, float px, ImU32 color) {
    ImFont* font = ImGui::GetFont();
    if (draw == nullptr || font == nullptr || text == nullptr) return;
    draw->AddText(font, px, pos, color, text);
}

enum class HintKind { Round, Pill, Outline };

float HintRound(ImDrawList* draw, const char* glyph, float x, float center_y,
                const md3::Theme& theme) {
    const float diameter = kHintDotPx * theme.scale;
    const ImU32 fill = md3::FadeColor(md3::ToImU32(theme.scheme.on_surface_variant));
    const ImVec2 center(x + diameter * 0.5f, center_y);
    draw->AddCircleFilled(center, diameter * 0.5f, fill, 0);
    const ImVec2 size = HintTextSize(glyph, theme.label_large);
    HintTextAt(draw, glyph, ImVec2(center.x - size.x * 0.5f, center.y - size.y * 0.5f),
               theme.label_large, md3::FadeColor(md3::ToImU32(theme.scheme.surface)));
    return x + diameter;
}

float HintPill(ImDrawList* draw, const char* text, float x, float center_y,
               const md3::Theme& theme, bool outlined) {
    const float height = kHintDotPx * theme.scale;
    const float padding = kHintPillPaddingPx * theme.scale;
    const ImVec2 size = HintTextSize(text, theme.label_large);
    const float text_width = size.x + 2.0f * padding;
    const float width = text_width > height ? text_width : height;
    const ImRect box(ImVec2(x, center_y - height * 0.5f), ImVec2(x + width, center_y + height * 0.5f));
    const float rounding = height * 0.5f;
    if (outlined) {
        draw->AddRect(box.Min, box.Max, md3::FadeColor(md3::ToImU32(theme.scheme.outline)), rounding,
                      0, theme.scale);
    } else {
        draw->AddRectFilled(box.Min, box.Max,
                            md3::FadeColor(md3::ToImU32(theme.scheme.on_surface_variant)), rounding);
    }
    HintTextAt(draw, text, ImVec2(box.Min.x + (width - size.x) * 0.5f,
                                  box.Min.y + (height - size.y) * 0.5f),
               theme.label_large,
               outlined ? md3::FadeColor(md3::ToImU32(theme.scheme.on_surface_variant))
                        : md3::FadeColor(md3::ToImU32(theme.scheme.surface)));
    return x + width;
}

float HintGroup(ImDrawList* draw, float x, float center_y, const char* glyph, const char* label,
                HintKind kind, const md3::Theme& theme) {
    const float gap = kHintSmallGapPx * theme.scale;
    if (kind == HintKind::Round)
        x = HintRound(draw, glyph, x, center_y, theme);
    else
        x = HintPill(draw, glyph, x, center_y, theme, kind == HintKind::Outline);
    if (label == nullptr) return x;
    const ImVec2 size = HintTextSize(label, theme.label_large);
    HintTextAt(draw, label, ImVec2(x + gap, center_y - size.y * 0.5f), theme.label_large,
               md3::FadeColor(md3::ToImU32(theme.scheme.on_surface_variant)));
    return x + gap + size.x;
}

void UpdateHintDevice() {
    // The hint line follows the input mode, not the last input device: the Controller mode types with the pad, the
    // Keyboard and mouse mode with the keys.
    g_hint_device = input_mode_accept(input_mode_current(), INPUT_CLASS_GAMEPAD) ? HintDevice::Gamepad
                                                                                : HintDevice::Keyboard;
}

void DrawHintLine(float width, const md3::Theme& theme) {
    const float s = theme.scale;
    const float height = kHintHeightPx * s;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(width, height));
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float center_y = origin.y + height * 0.5f;
    const float group_gap = kHintGroupGapPx * s;
    float x = origin.x;
    if (g_hint_device == HintDevice::Gamepad) {
        x = HintGroup(draw, x, center_y, "A", "Type", HintKind::Round, theme) + group_gap;
        x = HintGroup(draw, x, center_y, "B", "Delete", HintKind::Round, theme) + group_gap;
        x = HintGroup(draw, x, center_y, "X", "Space", HintKind::Round, theme) + group_gap;
        x = HintGroup(draw, x, center_y, "Y", "Shift", HintKind::Round, theme) + group_gap;
        x = HintGroup(draw, x, center_y, "L", nullptr, HintKind::Pill, theme) +
            kHintSmallGapPx * s;
        x = HintGroup(draw, x, center_y, "R", "Cursor", HintKind::Pill, theme) + group_gap;
        HintGroup(draw, x, center_y, "+", "OK", HintKind::Pill, theme);
    } else {
        x = HintGroup(draw, x, center_y, "Enter", "OK", HintKind::Outline, theme) + group_gap;
        HintGroup(draw, x, center_y, "Esc", "Cancel", HintKind::Outline, theme);
    }
}

} // namespace

void EngineKeyboardResetUi(void) {
    g_keyboard = EngineKeyboardState{};
    g_last_box = ImguiKeyboard{};
    g_hint_device = HintDevice::Keyboard;
    /* g_open stays: a popup left open in the context closes in the next frame, where the current window is valid */
}

void EngineKeyboardDraw(ImguiKeyboard& k) {
    if (k.shown) {
        const bool fresh = !g_keyboard.was_shown || g_keyboard.ticket != k.ticket;
        if (fresh) {
            EngineKeyboardReset(g_keyboard, k.text, k.max);
            g_keyboard.ticket = k.ticket;
            g_keyboard.was_shown = true;
            g_open = false;
            g_hint_device = HintDevice::Keyboard;
        }
        g_last_box = k;
    }
    if (!k.shown && !g_keyboard.closing && g_open) {
        CloseStaleDialog();
        g_open = false;
        g_keyboard = EngineKeyboardState{};
        g_last_box = ImguiKeyboard{};
        return;
    }
    if (!k.shown && !g_keyboard.closing) return;
    if (k.shown && !g_open) {
        md3::DialogOpen(kDialogId);
        g_open = true;
    }

    const ImguiKeyboard& box = k.shown ? k : g_last_box;
    const md3::Theme& theme = md3::CurrentTheme();
    const float s = theme.scale;
    const float width = kDialogWidthPx * s;
    const bool open = md3::DialogBegin(kDialogId, box.header, width, false);
    if (open) {
        const bool appearing = ImGui::IsWindowAppearing();
        if (appearing) {
            g_keyboard.attempted = false;
            g_keyboard.password_shown = false;
            g_keyboard.layer = kEngineKeyboardLayerLetters;
            g_keyboard.shift = false;
        }
        bool submit_ok = false;
        bool submit_cancel = false;
        if (!g_keyboard.closing) {
            UpdateHintDevice();
            HandlePhysicalInput(box.numbers != 0, box.max);
            ReadDialogKeys(appearing, box.numbers != 0, box.max, submit_ok, submit_cancel);
        }
        if (box.sub[0] != '\0') md3::BodyText(box.sub);

        md3::TextFieldOptions options{};
        options.guide = box.guide[0] != '\0' ? box.guide : nullptr;
        options.password = box.password != 0;
        options.max_units = box.max;
        options.password_shown = &g_keyboard.password_shown;
        options.cursor = &g_keyboard.cursor;
        md3::TextField("##software_keyboard_input", g_keyboard.text, sizeof g_keyboard.text,
                       &options);
        DrawCounter(box, width);
        if (box.numbers)
            DrawNumberPad(width, appearing, box.max);
        else
            DrawLetterGrid(width, appearing, box.max);
        DrawButtons(width, box.ok[0] != '\0' ? box.ok : "OK", submit_ok, submit_cancel);
        ImGui::Spacing();
        DrawHintLine(width, theme);

        if (!g_keyboard.closing) {
            if (submit_cancel) {
                g_keyboard.closing = true;
                g_keyboard.answer = IMGUI_KB_CANCEL;
                md3::DialogClose();
            } else if (submit_ok) {
                if (EngineKeyboardMinMet(g_keyboard, box.min)) {
                    g_keyboard.closing = true;
                    g_keyboard.answer = IMGUI_KB_ENTER;
                    md3::DialogClose();
                } else {
                    g_keyboard.attempted = true;
                }
            }
        }
    }
    md3::DialogEnd(open);
    if (!ImGui::IsPopupOpen(kDialogId, ImGuiPopupFlags_None)) {
        g_open = false;
        g_keyboard.closing = false;
        if (k.shown) g_keyboard.was_shown = false;
    }
    if (k.shown) {
        if (std::strcmp(g_keyboard.text, k.text) != 0) {
            std::snprintf(k.text, sizeof k.text, "%s", g_keyboard.text);
            k.text_changed = 1;
        }
        if (g_keyboard.answer != IMGUI_KB_NONE) {
            k.answer = g_keyboard.answer;
            g_keyboard.answer = IMGUI_KB_NONE;
        }
    }
    if (!k.shown && !ImGui::IsPopupOpen(kDialogId, ImGuiPopupFlags_None)) {
        g_keyboard = EngineKeyboardState{};
        g_last_box = ImguiKeyboard{};
    }
}

namespace {

void PushPadEvent(int key, bool down, float value, bool axis) {
    ImguiEvent event = {
        .type = axis ? IMGUI_EV_GAMEPAD_AXIS : IMGUI_EV_GAMEPAD,
        .x = 0.0f,
        .y = 0.0f,
        .button = 0,
        .down = down ? 1 : 0,
        .key = key,
        .mods = 0,
        .value = value,
    };
    imgui_input_push(&event);
}

int PadButtonKey(int sdl_button) {
    switch (sdl_button) {
        case SDL_GAMEPAD_BUTTON_SOUTH: return ImGuiKey_GamepadFaceDown;
        case SDL_GAMEPAD_BUTTON_EAST: return ImGuiKey_GamepadFaceRight;
        case SDL_GAMEPAD_BUTTON_WEST: return ImGuiKey_GamepadFaceLeft;
        case SDL_GAMEPAD_BUTTON_NORTH: return ImGuiKey_GamepadFaceUp;
        case SDL_GAMEPAD_BUTTON_BACK: return ImGuiKey_GamepadBack;
        case SDL_GAMEPAD_BUTTON_START: return ImGuiKey_GamepadStart;
        case SDL_GAMEPAD_BUTTON_LEFT_STICK: return ImGuiKey_GamepadL3;
        case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return ImGuiKey_GamepadR3;
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ImGuiKey_GamepadL1;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ImGuiKey_GamepadR1;
        case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
        default: return -1;
    }
}

} // namespace

extern "C" void engine_keyboard_gamepad_button(int sdl_button, int down) {
    const int key = PadButtonKey(sdl_button);
    if (key < 0) return;
    PushPadEvent(key, down != 0, 0.0f, false);
}

extern "C" void engine_keyboard_gamepad_axis(int sdl_axis, int value) {
    float magnitude = static_cast<float>(value < 0 ? -value : value) / 32767.0f;
    if (magnitude > 1.0f) magnitude = 1.0f;
    switch (sdl_axis) {
        case SDL_GAMEPAD_AXIS_LEFTX:
            PushPadEvent(ImGuiKey_GamepadLStickRight, value > 0 && magnitude >= kStickDeadzone,
                         magnitude, true);
            PushPadEvent(ImGuiKey_GamepadLStickLeft, value < 0 && magnitude >= kStickDeadzone,
                         magnitude, true);
            break;
        case SDL_GAMEPAD_AXIS_LEFTY:
            PushPadEvent(ImGuiKey_GamepadLStickDown, value > 0 && magnitude >= kStickDeadzone,
                         magnitude, true);
            PushPadEvent(ImGuiKey_GamepadLStickUp, value < 0 && magnitude >= kStickDeadzone,
                         magnitude, true);
            break;
        case SDL_GAMEPAD_AXIS_RIGHTX:
            PushPadEvent(ImGuiKey_GamepadRStickRight, value > 0 && magnitude >= kStickDeadzone,
                         magnitude, true);
            PushPadEvent(ImGuiKey_GamepadRStickLeft, value < 0 && magnitude >= kStickDeadzone,
                         magnitude, true);
            break;
        case SDL_GAMEPAD_AXIS_RIGHTY:
            PushPadEvent(ImGuiKey_GamepadRStickDown, value > 0 && magnitude >= kStickDeadzone,
                         magnitude, true);
            PushPadEvent(ImGuiKey_GamepadRStickUp, value < 0 && magnitude >= kStickDeadzone,
                         magnitude, true);
            break;
        case SDL_GAMEPAD_AXIS_LEFT_TRIGGER:
            PushPadEvent(ImGuiKey_GamepadL2, magnitude >= kTriggerDown, magnitude, true);
            break;
        case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER:
            PushPadEvent(ImGuiKey_GamepadR2, magnitude >= kTriggerDown, magnitude, true);
            break;
        default: break;
    }
}

#endif // ENGINE_KEYBOARD_PURE_TEST

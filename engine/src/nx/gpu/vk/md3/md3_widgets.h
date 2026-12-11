// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The MD3 widgets of the mockup. Each widget is one ImGui item: ItemAdd and
// ButtonBehavior give it an id, so keyboard and gamepad navigation move to it.
// The focus ring and the focus state layer use ImGuiContext::NavCursorVisible,
// so a mouse click leaves no focus ring.

#pragma once

#include <stddef.h>

#include <cstdint>

#include "imgui.h"
#include "nx/gpu/vk/md3/md3_layout.h"

struct ImGuiWindow;
struct ImRect;

namespace md3 {

// The Material Symbols Rounded code points of the icons that the mockup uses.
// Source: google/material-design-icons, variablefont/
// MaterialSymbolsRounded[FILL,GRAD,opsz,wght].codepoints (Apache-2.0), read on
// 2026-11-25.
namespace icon {
inline constexpr uint32_t kGame = 0xEA28;             // sports_esports
inline constexpr uint32_t kDisplay = 0xE30C;          // desktop_windows
inline constexpr uint32_t kGraphics = 0xE40A;         // palette
inline constexpr uint32_t kPerformance = 0xE9E4;      // speed
inline constexpr uint32_t kMouse = 0xE323;            // mouse
inline constexpr uint32_t kKeyboard = 0xE312;         // keyboard
inline constexpr uint32_t kControllers = 0xE30F;      // gamepad
inline constexpr uint32_t kOnScreenControls = 0xE913; // touch_app
inline constexpr uint32_t kDebug = 0xE868;            // bug_report
inline constexpr uint32_t kAbout = 0xE88E;            // info
inline constexpr uint32_t kClose = 0xE5CD;            // close
inline constexpr uint32_t kBuild = 0xF8CD;            // build (wrench)
inline constexpr uint32_t kRestart = 0xE5D5;          // refresh
inline constexpr uint32_t kArrowDropDown = 0xE5C5;    // arrow_drop_down
inline constexpr uint32_t kArrowDropUp = 0xE5C7;      // arrow_drop_up
inline constexpr uint32_t kExpandMore = 0xE5CF;       // expand_more
inline constexpr uint32_t kVisibility = 0xE8F4;       // visibility
inline constexpr uint32_t kVisibilityOff = 0xE8F5;    // visibility_off
inline constexpr uint32_t kBackspace = 0xE14A;        // backspace
inline constexpr uint32_t kChevronLeft = 0xE5CB;      // chevron_left
inline constexpr uint32_t kChevronRight = 0xE5CC;     // chevron_right
} // namespace icon

// Sizes in pixels at 1080p. Each one is multiplied by the theme scale.
inline constexpr float kSwitchWidthPx = 44.0f;
inline constexpr float kSwitchHeightPx = 26.0f;
inline constexpr float kSwitchHandlePx = 20.0f;
// The handle grows from this diameter to kSwitchHandlePx when the switch is on.
inline constexpr float kSwitchHandleUnselectedPx = 16.0f;
inline constexpr float kSwitchHandleMarginPx = 3.0f;
inline constexpr float kButtonHeightPx = 36.0f;
inline constexpr float kButtonMinWidthPx = 64.0f;
inline constexpr float kButtonPaddingPx = 20.0f;
inline constexpr float kRowHeightPx = 48.0f;
inline constexpr float kRowHeightTwoLinePx = 64.0f;
inline constexpr float kRailItemHeightPx = 52.0f;
inline constexpr float kRailIndicatorWidthPx = 48.0f;
inline constexpr float kRailIndicatorHeightPx = 28.0f;
inline constexpr float kRailIndicatorTopPx = 4.0f;
inline constexpr float kRailLabelPx = 12.0f;
inline constexpr float kRailLabelGapPx = 2.0f;
inline constexpr float kIconSizePx = 20.0f;
inline constexpr float kSmallIconSizePx = 16.0f;
inline constexpr float kFocusRingPx = 2.0f;
inline constexpr float kStateHover = 0.08f;
inline constexpr float kStateFocus = 0.10f;
inline constexpr float kStatePress = 0.10f;
inline constexpr float kRowPaddingPx = 16.0f;
// Inner padding of a card on all 4 sides. A row inside a card drops its own
// horizontal padding, so every item of the card starts at the card padding.
inline constexpr float kCardPaddingPx = 16.0f;
inline constexpr float kRowIconGapPx = 6.0f;
inline constexpr float kTwoLineGapPx = 2.0f;
// Gap between the text column and the right part of a settings row (the MD3
// list item gap), 16 px at 1080p.
inline constexpr float kRowTextGapPx = 16.0f;

// A save state slot row: its height, its inner padding, the 16:9 thumbnail and its corner, and the gap to the text.
inline constexpr float kSlotRowHeightPx = 70.0f;
inline constexpr float kSlotPaddingPx = 8.0f;
inline constexpr float kSlotThumbnailWidthPx = 96.0f;
inline constexpr float kSlotThumbnailCornerPx = 4.0f;
inline constexpr float kSlotTextGapPx = 12.0f;

// Exposed dropdown menu (decision 5 of the UI brief).
inline constexpr float kDropdownHeightPx = 44.0f;
inline constexpr float kDropdownCornerPx = 4.0f;
inline constexpr float kDropdownPaddingPx = 12.0f;
inline constexpr float kDropdownIconPx = 20.0f;
inline constexpr float kDropdownIndicatorPx = 1.0f;
inline constexpr float kDropdownIndicatorActivePx = 2.0f;
// Outline and caret of the number field, 1px at 1080p.
inline constexpr float kTextFieldOutlinePx = 1.0f;
inline constexpr float kTextFieldCaretPx = 1.0f;
// The field of the software keyboard's dialog: the mockup's height and inner padding, and the longest line it takes
// (OVERLAY_KB_TEXT, the game's box).
inline constexpr float kTextFieldDialogHeightPx = 56.0f;
inline constexpr float kTextFieldDialogPaddingPx = 16.0f;
inline constexpr size_t kTextFieldExternalMax = 3073;
inline constexpr float kMenuCornerPx = 4.0f;
inline constexpr float kMenuItemHeightPx = 40.0f;
inline constexpr float kMenuItemPaddingPx = 12.0f;
inline constexpr float kMenuVerticalPaddingPx = 8.0f;
// Distance of the menu to the edge of the visible area of the page.
inline constexpr float kMenuEdgeMarginPx = 8.0f;

// Frame time graph: the line over the last samples, the dashed target line.
inline constexpr int kFrameGraphSamples = 120;
inline constexpr float kFrameGraphHeightPx = 48.0f;
inline constexpr float kFrameGraphLinePx = 1.5f;
inline constexpr float kFrameGraphDashPx = 4.0f;
inline constexpr float kFrameGraphDashGapPx = 4.0f;
inline constexpr float kFrameGraphLabelGapPx = 2.0f;
// A sample above this factor of the target is drawn in the error color.
inline constexpr float kFrameGraphSpikeFactor = 1.5f;

// Slider (decision 6 of the UI brief).
inline constexpr float kSliderItemHeightPx = 32.0f;
inline constexpr float kSliderTrackPx = 4.0f;
inline constexpr float kSliderHandleRadiusPx = 8.0f;
inline constexpr float kSliderStateRadiusPx = 16.0f;
inline constexpr float kSliderValueHeightPx = 24.0f;
inline constexpr float kSliderValuePaddingPx = 10.0f;
inline constexpr float kSliderValueGapPx = 2.0f;
inline constexpr float kSliderTextGapPx = 8.0f;

enum class ButtonKind { Filled, Tonal, Outlined, Text, ErrorOutlined };

// Draws a button of the given MD3 kind. Returns true when it is pressed.
bool Button(const char* id, const char* label, ButtonKind kind);

// Draws a round icon button of 36x36 at 1080p.
bool IconButton(const char* id, uint32_t icon_code);

// Draws a key of the software keyboard's grid: the same box as IconButton but
// of the given width and the corner of the MD3 buttons. Returns true when the
// key is pressed.
bool KeyButton(const char* id, const char* label, float width, ButtonKind kind);
bool KeyIconButton(const char* id, uint32_t icon_code, float width, ButtonKind kind);

// A row of the save state list: the slot's thumbnail at the left and its name and detail at the right. A used slot
// draws its atlas cell through thumbnail and the cell's uv0/uv1; a used slot with no texture, and an empty slot,
// draw an outline in place of the picture. error draws the detail in the error color. Returns true on activate.
bool StateSlotRow(const char* id, const char* name, const char* detail, bool used, bool error, bool selected,
                  ImTextureRef thumbnail, const ImVec2& uv0, const ImVec2& uv1);

// Draws a switch of 44x26 at 1080p and toggles the value when it is pressed.
bool Switch(const char* id, bool* value);

// Draws a navigation rail item: the icon over the label, with the active
// indicator pill behind the icon when selected.
bool NavItem(const char* id, uint32_t icon_code, const char* label, bool selected);

// A card: a rounded surfaceContainerLow child that sizes itself to its content.
void CardBegin(const char* id);
void CardEnd();

// The height that the last card grew by in this frame, above the size that
// ImGui gave it at Begin from the last frame's content. The page scroll adds it
// so the clamp uses this frame's content (decision 6).
float LastCardGrowth();

// A title medium line at the top of a page section.
void SectionTitle(const char* text);

// A body text line wrapped to the available width.
void BodyText(const char* text);

struct RowLayout {
    ImVec2 right_origin;
    float right_width;
    bool focused;
};

// Draws the row background, the label, the optional supporting text and the
// restart mark, advances the row, and moves the cursor to the right part. The
// caller draws one right part of right_width x right_height pixels, then calls
// RowEnd().
RowLayout RowBegin(const char* id, const char* label, const char* supporting, bool restart,
                   float right_width, float right_height);
void RowEnd();

// A dropdown field. The items are shown in a popup. disabled holds the count
// indexes of the items that are greyed out and take no press; it may be null.
// Returns true on a change.
bool Combo(const char* id, int* index, const char* const* items, int count, const int* disabled = nullptr,
           int disabled_count = 0);

// A slider with an optional step. Returns true on a change.
bool SliderInt(const char* id, int* value, int min, int max, int step, const char* format);

// A full-width row that opens and closes a section. The expand_more icon at
// the right turns 180 degrees with the open state. Returns true on a toggle.
bool ExpandHeader(const char* id, const char* label, bool* open);

// Draws the last count samples of ms in a primary line, a dashed reference
// line at target_ms with its value at the right end, and each sample above
// 1.5 x target_ms in the error color. It takes no input.
void FrameTimeGraph(const char* id, const float* ms, int count, float target_ms, ImVec2 size);

// An MD3 outlined text field of the dropdown height, the same look as the
// number field. A click, Enter or A starts the edit. Enter or a loss of focus
// commits into value (size of the line, as snprintf takes it), Esc cancels. A
// page change commits the edit and a menu close cancels it. Returns true on a
// commit whose text differs from value. A size above kTextFieldMax draws
// nothing and returns false.
//
// The options draw the field of the software keyboard's dialog instead: the
// caller owns the line and its byte cursor, the field draws them and only the
// visibility button changes the state. guide is the hint of an empty line,
// password hides each character as a dot, max_units is the UTF-16 unit limit of
// the line, and password_shown toggles the visibility button. A null cursor
// draws the caret at the end of the line. A size above kTextFieldExternalMax
// draws nothing.
struct TextFieldOptions {
    const char* guide;
    bool password;
    unsigned max_units;
    bool* password_shown;
    int* cursor;
};

bool TextField(const char* id, char* value, size_t size, const TextFieldOptions* options = nullptr);

// An MD3 outlined number field of the dropdown height. A click, Enter or A
// starts the edit. Enter or a loss of focus commits, Esc cancels, and only
// digits go in. A page change commits the edit and a menu close cancels it.
// Returns true on each valid commit and each Left/Right step that changes it.
bool NumberField(const char* id, int* value, int lo, int hi, int step);

// A read-only chip.
void Chip(const char* text);

// A linear progress bar of the given width. A fraction of 0 or more is
// determinate, clamped to 0..1 (a NaN gives 0); a negative fraction is the
// indeterminate form, moved by time seconds. The indicator is the primary
// colour, the track outline_variant.
inline constexpr float kProgressBarHeightPx = 8.0f;
void ProgressBar(float fraction, float seconds, float width);

// Opens the dialog of this id. BeginPopupModal with the MD3 dialog look.
void DialogOpen(const char* id);
// Starts the close fade of the dialog that DialogBegin began. Call it in place
// of ImGui::CloseCurrentPopup().
void DialogClose();
// content_width_px fixes the content width before the first measure frame, so the
// wrapped body text has its final width when the window sizes itself. 0 keeps the
// width from the measured content. gamepad_back_closes starts the close fade on
// the gamepad's B; the software keyboard's dialog passes false, where B is Backspace.
bool DialogBegin(const char* id, const char* header, float content_width_px = 0.0f,
                 bool gamepad_back_closes = true);
// Must be called once for each DialogBegin; it pops only what BeginPopup pushed.
void DialogEnd(bool open);

// True when any ImGui popup or dialog is open (a dropdown or a dialog).
bool AnyPopupOpen();

// True while a number or text field of this frame or the frame before takes the text keys.
bool TextEditing();

// Cancels every number and text field edit without a commit. Call it when the menu closes.
void CancelTextEditing();

// The id and screen box of the first nav item drawn inside the page. The rail
// uses it to send D-pad right to the first page control.
struct NavAnchor {
    ImGuiID id;
    ImVec2 min;
    ImVec2 max;
    ImGuiWindow* window;
};

void BeginNavAnchorCapture();
NavAnchor EndNavAnchorCapture();
// Captures the nav anchor of an item that md3_widgets.cpp does not draw itself (the float slider).
void CaptureNavAnchor(ImGuiID id, const ImRect& box);
// Marks the focused row of the page for an item that md3_widgets.cpp does not draw through RunItem, such as
// ImGui's float slider or text field. The item takes the row box and index of the RowBegin that holds it.
void MarkFocusedItemRow(ImGuiID id, bool focused);

// The row of a settings page that holds the nav item the keyboard or the gamepad
// moved to in the frame just drawn. top and bottom are in the page's content
// coordinates; index and count are among the rows with a right part.
struct FocusedRow {
    bool valid;
    ImGuiID nav_id;
    float top;
    float bottom;
    int index;
    int count;
};

FocusedRow LastFocusedRow();

} // namespace md3

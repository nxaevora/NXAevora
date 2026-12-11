// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The software keyboard's dialog (engine_keyboard.cpp): its pure rules, the
// gamepad events that the frontend pushes to the ImGui dialog, and the reset of
// the dialog state with the ImGui context.

#ifndef SNX_ENGINE_KEYBOARD_H
#define SNX_ENGINE_KEYBOARD_H

#include <stddef.h>

#ifdef __cplusplus

struct ImguiKeyboard;

// The line's bytes, as OVERLAY_KB_TEXT (overlay.h): the game's box holds the
// same line. The dialog and the overlay keep one line of it.
inline constexpr int kEngineKeyboardTextMax = 3073;

inline constexpr int kEngineKeyboardLayerLetters = 0;
inline constexpr int kEngineKeyboardLayerSymbols = 1;
inline constexpr int kEngineKeyboardGridRows = 4;
inline constexpr int kEngineKeyboardGridCols = 10;
inline constexpr int kEngineKeyboardNumberRows = 4;
inline constexpr int kEngineKeyboardNumberCols = 3;

// The dialog's own typing state, reset when a new box opens. The line is UTF-8
// and cursor is its byte offset at a character boundary.
struct EngineKeyboardState {
    char text[kEngineKeyboardTextMax];
    int cursor;
    int layer;
    bool shift;
    bool password_shown;
    bool attempted;
    bool closing;
    int answer;
    unsigned ticket;
    bool was_shown;
};

// The key at a grid position of a layer, with Shift applied to the letter layer.
// It is 0 outside the grid.
char EngineKeyboardGridKey(int layer, bool shift, int row, int col);
// The key at a number pad position, 0 outside the pad.
char EngineKeyboardNumberKey(int row, int col);
// The inserted code point of the outside input: a control is refused, and number
// mode takes only the digits '0'-'9'.
bool EngineKeyboardAccepts(bool numbers, unsigned codepoint);
// Shift flips.
bool EngineKeyboardToggleShift(bool shift);
// The layer switch flips between letters and symbols.
int EngineKeyboardToggleLayer(int layer);

int EngineKeyboardPrevBoundary(const char* text, int pos);
int EngineKeyboardNextBoundary(const char* text, int pos);
// The line in the game's units (UTF-16) and in characters (code points).
unsigned EngineKeyboardUnits(const char* text);
unsigned EngineKeyboardCount(const char* text);
// The line starts as initial, cut to max units at a whole character, with the
// cursor at its end and the rest of the typing state fresh.
void EngineKeyboardReset(EngineKeyboardState& state, const char* initial, unsigned max);
// Inserts one code point at the cursor when it keeps the line within max units.
// A control character and a code point past U+10FFFF are refused.
bool EngineKeyboardInsert(EngineKeyboardState& state, unsigned codepoint, unsigned max);
// Inserts a UTF-8 text at the cursor and cuts it at max units at a whole
// character. Controls are left out. Returns true when it inserted one character.
bool EngineKeyboardInsertText(EngineKeyboardState& state, const char* text, unsigned max);
bool EngineKeyboardBackspace(EngineKeyboardState& state);
bool EngineKeyboardDelete(EngineKeyboardState& state);
void EngineKeyboardMoveLeft(EngineKeyboardState& state);
void EngineKeyboardMoveRight(EngineKeyboardState& state);
void EngineKeyboardMoveHome(EngineKeyboardState& state);
void EngineKeyboardMoveEnd(EngineKeyboardState& state);
// True when the line holds at least min units.
bool EngineKeyboardMinMet(const EngineKeyboardState& state, unsigned min);

// The dialog of the box in k: reads and writes its state, answers through k.
void EngineKeyboardDraw(ImguiKeyboard& k);
// The ImGui context is made again: the dialog state starts fresh.
void EngineKeyboardResetUi(void);

#endif

#ifdef __cplusplus
extern "C" {
#endif

// A gamepad button or axis of the frontend's thread, as the SDL event carries
// it: pushed to the ImGui queue while the dialog shows.
void engine_keyboard_gamepad_button(int sdl_button, int down);
void engine_keyboard_gamepad_axis(int sdl_axis, int value);

#ifdef __cplusplus
}
#endif

#endif

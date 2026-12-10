/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "common/utilities/pad_sdl.h"
#include <stdio.h>

/* each control's button; the triggers are axes */
static const SDL_GamepadButton BUTTONS[SNX_PAD_CONTROLS] = {
    SDL_GAMEPAD_BUTTON_SOUTH,       SDL_GAMEPAD_BUTTON_EAST,          SDL_GAMEPAD_BUTTON_WEST,
    SDL_GAMEPAD_BUTTON_NORTH,       SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
    SDL_GAMEPAD_BUTTON_INVALID,     SDL_GAMEPAD_BUTTON_INVALID,       SDL_GAMEPAD_BUTTON_LEFT_STICK,
    SDL_GAMEPAD_BUTTON_RIGHT_STICK, SDL_GAMEPAD_BUTTON_BACK,          SDL_GAMEPAD_BUTTON_START,
    SDL_GAMEPAD_BUTTON_DPAD_UP,     SDL_GAMEPAD_BUTTON_DPAD_DOWN,     SDL_GAMEPAD_BUTTON_DPAD_LEFT,
    SDL_GAMEPAD_BUTTON_DPAD_RIGHT};

int snx_pad_of_button(int button) {
    for (int c = 0; c < SNX_PAD_CONTROLS; ++c)
        if (BUTTONS[c] != SDL_GAMEPAD_BUTTON_INVALID && (int)BUTTONS[c] == button) return c;
    return -1;
}
int snx_pad_held(SDL_Gamepad* g, int control) {
    if (control == SNX_PAD_LT || control == SNX_PAD_RT)
        return SDL_GetGamepadAxis(g, control == SNX_PAD_LT ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER
                                                           : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > SNX_PAD_TRIGGER;
    return control >= 0 && control < SNX_PAD_CONTROLS && SDL_GetGamepadButton(g, BUTTONS[control]);
}
int snx_pad_slot(const char* guid, int alike, const char* const* players, int count, unsigned taken) {
    char want[48];
    if (alike)
        snprintf(want, sizeof want, "%s/%d", guid, alike + 1);
    else
        snprintf(want, sizeof want, "%s", guid);
    for (int i = 0; i < count; i++)
        if (!(taken >> i & 1u) && players[i] && !SDL_strcasecmp(players[i], want)) return i;
    for (int i = 0; i < count; i++)
        if (!(taken >> i & 1u) && (!players[i] || !players[i][0])) return i;
    return -1;
}

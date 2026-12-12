/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#include "nx/runtime/platform/backend/imgui_sdl.h"
#include <string.h>
#include "nx/gpu/vk/imgui_input.h"
#include "nx/runtime/platform/input_mode.h"

enum { NO_MOUSE = -1000000000 };
static int g_grabbed; /* the buttons whose press the windows took: bit n for SDL button n */
static int g_was_captured = 1;
static int g_text_on; /* this file started the window's text input */
static SDL_Rect g_area;

static void push_pos(float x, float y) {
    ImguiEvent ev = {.type = IMGUI_EV_MOUSE_POS, .x = x, .y = y};
    imgui_input_push(&ev);
}

/* the windows see no mouse while the mouse look holds the cursor, and the cursor's place once it is let go, if the
   cursor is over the window: else SDL has no place for it, and a stale position would leave a stale hover on a window
   there; the debug windows show only by g_settings.imgui and no menu. The Controller mode gives the windows a place
   only in a menu with no gamepad player slot: else the pointer is for display only */
static void follow_capture(int captured, float density) {
    float x, y;
    if (captured == g_was_captured) return;
    g_was_captured = captured;
    if (captured || !SDL_GetMouseFocus() ||
        (input_mode_accept(input_mode_current(), INPUT_CLASS_GAMEPAD) && input_mode_pad_connected())) {
        push_pos(NO_MOUSE, NO_MOUSE);
        return;
    }
    SDL_GetMouseState(&x, &y);
    push_pos(x * density, y * density);
}

static int button_event(const SDL_Event* e, ImguiWants w) {
    int bit = 1 << e->button.button, down = e->type == SDL_EVENT_MOUSE_BUTTON_DOWN, taken;
    ImguiEvent ev = {.type = IMGUI_EV_MOUSE_BUTTON, .button = e->button.button, .down = down};
    if (e->button.which == SDL_TOUCH_MOUSEID) return 0;
    imgui_input_push(&ev);
    if (down) {
        taken = w.mouse;
        if (taken) g_grabbed |= bit;
        return taken;
    }
    taken = (g_grabbed & bit) != 0; /* the release of a press that the windows took */
    g_grabbed &= ~bit;
    return taken;
}

static void focus_lost(void) {
    ImguiEvent ev = {.type = IMGUI_EV_FOCUS};
    g_grabbed = 0;
    imgui_input_push(&ev);
}

void imgui_sdl_release_all(void) { focus_lost(); }

static int mouse_event(const SDL_Event* e, float density, ImguiWants w) {
    ImguiEvent ev = {.type = IMGUI_EV_WHEEL};
    switch (e->type) {
        case SDL_EVENT_MOUSE_MOTION:
            if (e->motion.which == SDL_TOUCH_MOUSEID) return 0;
            push_pos(e->motion.x * density, e->motion.y * density);
            return w.mouse;
        case SDL_EVENT_MOUSE_WHEEL:
            ev.x = e->wheel.x;
            ev.y = e->wheel.y;
            imgui_input_push(&ev);
            return w.mouse;
        default: return button_event(e, w);
    }
}

static int key_event(const SDL_Event* e, ImguiWants w) {
    int down = e->type == SDL_EVENT_KEY_DOWN;
    ImguiEvent ev = {.type = IMGUI_EV_KEY, .key = (int)e->key.key, .mods = (int)e->key.mod, .down = down};
    imgui_input_push(&ev);
    return down && w.keyboard;
}

/* the loading screen has the controls: the windows get the ends of what they began (a release, a lost focus) and
   nothing new */
static void pass_ends(const SDL_Event* e) {
    ImguiWants none = {0};
    switch (e->type) {
        case SDL_EVENT_KEY_UP: key_event(e, none); break;
        case SDL_EVENT_MOUSE_BUTTON_UP: button_event(e, none); break;
        case SDL_EVENT_WINDOW_FOCUS_LOST: focus_lost(); break;
    }
}

int imgui_sdl_event(const SDL_Event* e, float density, int captured, int owned, int menu, int keyboard_box) {
    ImguiWants w = imgui_input_wants();
    int mode = input_mode_current();
    int pad = input_mode_pad_connected();
    int menu_input = menu || keyboard_box;
    int key_class = INPUT_CLASS_KEY;
    if (menu_input && (e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP) && e->key.key == SDLK_ESCAPE)
        key_class = INPUT_CLASS_HOTKEY; /* Esc closes the menu in both modes */
    int key_ok = menu_input ? input_mode_menu_accept(mode, key_class, pad) : input_mode_accept(mode, key_class);
    int mouse_ok = menu_input ? input_mode_menu_accept(mode, INPUT_CLASS_MOUSE, pad)
                              : input_mode_accept(mode, INPUT_CLASS_MOUSE);
    follow_capture(captured, density);
    if (!owned) {
        pass_ends(e);
        return 0;
    }
    if (menu) { /* the engine menu owns the mouse; its keys wait for menu_event, which the game cannot pass */
        switch (e->type) {
            case SDL_EVENT_MOUSE_BUTTON_UP: /* the end of a press passes the gate */
                if (!captured) mouse_event(e, density, w);
                return 1;
            case SDL_EVENT_MOUSE_MOTION:
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_WHEEL:
                if (!mouse_ok) return 1; /* the Controller mode: the mouse has no effect */
                if (!captured) mouse_event(e, density, w);
                return 1;
            case SDL_EVENT_KEY_DOWN:
                if (key_ok) key_event(e, w);
                return 0;
            case SDL_EVENT_KEY_UP: /* the end of an input passes the gate */
                key_event(e, w);
                return 0;
            case SDL_EVENT_TEXT_INPUT:
                if (key_ok) imgui_input_push_text(e->text.text);
                return 0;
            case SDL_EVENT_WINDOW_MOUSE_LEAVE: push_pos(NO_MOUSE, NO_MOUSE); return 0;
            case SDL_EVENT_WINDOW_FOCUS_LOST: focus_lost(); return 0;
        }
        return 0;
    }
    switch (e->type) {
        case SDL_EVENT_MOUSE_BUTTON_UP: /* the end of a press passes the gate */
            return captured ? 0 : mouse_event(e, density, w);
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_WHEEL:
            if (!mouse_ok) return 1; /* the Controller mode: the mouse has no effect */
            return captured ? 0 : mouse_event(e, density, w);
        case SDL_EVENT_KEY_DOWN: return key_ok ? key_event(e, w) : 0;
        case SDL_EVENT_KEY_UP: /* the end of an input passes the gate */
            key_event(e, w);
            return 0;
        case SDL_EVENT_TEXT_INPUT:
            if (!key_ok) return 0; /* the Controller mode: the keys have no effect */
            if (!w.text) return 0;
            imgui_input_push_text(e->text.text);
            return 1;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE: /* no place: a bar at the top edge goes when the cursor leaves there */
            push_pos(NO_MOUSE, NO_MOUSE);
            return 0;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            focus_lost();
            return 0;
    }
    return 0;
}

void imgui_sdl_text_input(SDL_Window* win, float density) {
    ImguiWants w = imgui_input_wants();
    int want = w.text;
    SDL_Rect area;
    if (want && density > 0) { /* where the input method puts its window: the field's cursor, in points */
        area = (SDL_Rect){(int)(w.ime_x / density), (int)(w.ime_y / density), 1, (int)(w.ime_h / density)};
        if (memcmp(&area, &g_area, sizeof area)) {
            SDL_SetTextInputArea(win, &area, 0);
            g_area = area;
        }
    }
    /* asked at each poll, not on a change: the box may have stopped the input that this file needs */
    if (want && !SDL_TextInputActive(win))
        SDL_StartTextInput(win);
    else if (!want && g_text_on && SDL_TextInputActive(win))
        SDL_StopTextInput(win);
    g_text_on = want;
}

/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The window's events for the ImGui windows (gpu/vk/imgui_input.h). Main thread only */
#ifndef SNX_IMGUI_SDL_H
#define SNX_IMGUI_SDL_H
#include <SDL3/SDL.h>

/* An event, given to the windows. 1 when they take it, so the game and the old menu do not get it. density is the
   picture's pixels for each point of the window, captured when the mouse look holds the cursor. owned is 0 while the
   old menu or the loading screen has the controls: the windows get only releases and a lost focus. menu is 1 while
   the engine menu is open or closing: it takes the whole mouse, and its keys go to the queue (0 here). keyboard_box is
   1 while the software keyboard dialog is the windows': the menu's input rule applies there too */
int imgui_sdl_event(const SDL_Event* e, float density, int captured, int owned, int menu, int keyboard_box);
/* releases the keys and the buttons that the windows hold: a lost focus, or a change of the input mode */
void imgui_sdl_release_all(void);
/* turns the window's text input on while a text field is active */
void imgui_sdl_text_input(SDL_Window* win, float density);
#endif

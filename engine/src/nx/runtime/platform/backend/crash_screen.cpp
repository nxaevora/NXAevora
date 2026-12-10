// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The crash page's host: the second ImGui context and its SDL3 / SDL renderer backends on the window and renderer that
// fatal_screen made, the events and the save of the frame. It is C++ because the Dear ImGui backends are, while the
// page itself stays in gpu/vk/crash_view.cpp.

#include "nx/gpu/vk/crash_view.h"
#include "nx/gpu/vk/md3/md3_motion.h"
#include <cstdio>
extern "C" {
#include "nx/runtime/platform/log.h"
}

#include <SDL3/SDL.h>

#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"

constexpr Uint64 kCrashInputGateMs = 500;

static_assert(SNX_CRASH_SDLK_SCANCODE_MASK == SDLK_SCANCODE_MASK);
static_assert(SDLK_TAB == 9u);
static_assert(SDLK_RETURN == 13u);
static_assert(SDLK_SPACE == 32u);
static_assert(SDLK_KP_ENTER == (SNX_CRASH_SDLK_SCANCODE_MASK | 88u));
static_assert(SDLK_RIGHT == (SNX_CRASH_SDLK_SCANCODE_MASK | 79u));
static_assert(SDLK_LEFT == (SNX_CRASH_SDLK_SCANCODE_MASK | 80u));
static_assert(SDLK_DOWN == (SNX_CRASH_SDLK_SCANCODE_MASK | 81u));
static_assert(SDLK_UP == (SNX_CRASH_SDLK_SCANCODE_MASK | 82u));
static_assert(SDLK_LCTRL == (SNX_CRASH_SDLK_SCANCODE_MASK | 224u));
static_assert(SDLK_RGUI == (SNX_CRASH_SDLK_SCANCODE_MASK | 231u));

/* The input event kinds: before the gate they do not reach ImGui, while window and quit events still do (a key, mouse,
   touch or gamepad event during the first 500 ms is not the page's) */
static bool IsGameInputEvent(SDL_EventType type) {
    switch (type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
        case SDL_EVENT_TEXT_EDITING:
        case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        case SDL_EVENT_MOUSE_WHEEL:
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
        case SDL_EVENT_GAMEPAD_ADDED:
        case SDL_EVENT_GAMEPAD_REMOVED:
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_MOTION:
            return true;
        default: return false;
    }
}

/* The gamepad controls that move the focus or activate it: their release never closes the page */
static bool IsGamepadNavigation(int button) {
    return button == SDL_GAMEPAD_BUTTON_DPAD_UP || button == SDL_GAMEPAD_BUTTON_DPAD_DOWN ||
           button == SDL_GAMEPAD_BUTTON_DPAD_LEFT || button == SDL_GAMEPAD_BUTTON_DPAD_RIGHT ||
           button == SDL_GAMEPAD_BUTTON_SOUTH;
}

static ImGuiContext* make_crash_context(void) {
    ImGuiContext* context = ImGui::CreateContext();
    if (context == nullptr) return nullptr;
    ImGui::SetCurrentContext(context);
    md3::ResetAllTweens(); /* no tween may keep a time from an older context */
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    return context;
}

extern "C" int snx_crash_screen_run(SDL_Window* window, SDL_Renderer* renderer, SnxCrashModel* model,
                                    const SnxCrashHandlers* handlers, float display_scale) {
    Uint64 since;
    int done = 0, first = 1, held_button = -1;
    if (window == nullptr || renderer == nullptr || model == nullptr) return 0;
    IMGUI_CHECKVERSION();
    ImGuiContext* context = make_crash_context();
    if (context == nullptr) {
        LOG("video: no ImGui context for the error's page\n");
        return 0;
    }
    if (!snx_crash_view_fonts()) {
        /* a font that cannot be read leaves the built-in one: make the context again, as imgui_glue.cpp:85 */
        ImGui::DestroyContext(context);
        context = make_crash_context();
        if (context == nullptr) return 0;
    }
    if (!ImGui_ImplSDL3_InitForSDLRenderer(window, renderer)) {
        LOG("video: no ImGui SDL3 backend for the error's page: %s\n", SDL_GetError());
        ImGui::DestroyContext(context);
        return 0;
    }
    if (!ImGui_ImplSDLRenderer3_Init(renderer)) {
        LOG("video: no ImGui SDL renderer for the error's page: %s\n", SDL_GetError());
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext(context);
        return 0;
    }
    since = SDL_GetTicks();
    while (!done) {
        SDL_Event event;
        int action;
        while (SDL_PollEvent(&event)) {
            const bool after_gate = SDL_GetTicks() - since > kCrashInputGateMs;
            switch (event.type) {
                case SDL_EVENT_QUIT:
                case SDL_EVENT_WINDOW_CLOSE_REQUESTED: done = 1; break;
                /* the keys of the old panel: the arrows, Tab, Enter and Space do the items, a modifier never closes
                   (so Shift+Tab and Alt+Tab work), any other closes. A key held from the game, or one that came as
                   the error did, is not the box's */
                case SDL_EVENT_KEY_DOWN:
                    if (after_gate && !event.key.repeat && !snx_crash_key_navigates(event.key.key)) done = 1;
                    break;
                /* a gamepad's the same: the D-pad moves and A does the item in focus. Another button closes on its
                   release, and only when its press came after the gate: a held button from the game does not */
                case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
                    if (after_gate) held_button = event.gbutton.button;
                    break;
                case SDL_EVENT_GAMEPAD_BUTTON_UP:
                    if (after_gate && event.gbutton.button == held_button) {
                        if (!IsGamepadNavigation(event.gbutton.button)) done = 1;
                        held_button = -1;
                    }
                    break;
                default: break;
            }
            if (after_gate || !IsGameInputEvent(static_cast<SDL_EventType>(event.type)))
                ImGui_ImplSDL3_ProcessEvent(&event);
        }
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        action = snx_crash_view_draw(model, static_cast<int>(SDL_GetTicks() - since), first, display_scale);
        if (SDL_GetTicks() - since <= kCrashInputGateMs) action = SNX_CRASH_ACTION_NONE;
        first = 0;
        ImGui::Render();
        SDL_SetRenderDrawColor(renderer, 0x14, 0x14, 0x16, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
        if (action & SNX_CRASH_ACTION_CLOSE) done = 1;
        if ((action & SNX_CRASH_ACTION_SHARE) && handlers != nullptr && handlers->share != nullptr)
            handlers->share(handlers->user, model);
        if ((action & SNX_CRASH_ACTION_COPY) && handlers != nullptr && handlers->copy != nullptr)
            handlers->copy(handlers->user, model);
        if ((action & SNX_CRASH_ACTION_OPEN_LOG) && model->log_is_link && model->log_url[0])
            if (!SDL_OpenURL(model->log_url)) LOG("video: could not open the log: %s\n", SDL_GetError());
        SDL_Delay(16);
    }
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext(context);
    return 1;
}

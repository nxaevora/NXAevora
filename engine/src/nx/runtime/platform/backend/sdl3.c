/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* SDL3 backend, the window backend on Linux and Windows: the window and its Vulkan surface, keyboard, gamepads
   and touch. Runs natively on Wayland and on X11 (SDL_VIDEO_DRIVER=x11 picks X11), and takes the unattended-run
   options (seconds, frames, shot, shot_every, press_len, script: platform/unattended.c). */
#include "nx/runtime/main.h"
#include "nx/runtime/options.h"
#include "nx/runtime/pause.h"
#include "nx/runtime/clock.h"
#include "nx/runtime/state.h"
#include "nx/hle/hle.h" /* g_hle.hid: the players and the touch screen hid samples */
#include "nx/hle/services/hid.h"
#include "nx/hle/services/services.h" /* am_keyboard_answered: the keyboard's box's answer */
#include "nx/hle/kernel/kernel.h"
#include "nx/memory/mem.h" /* g_mem: the guest words of the native mouse look */
#include "nx/runtime/platform/backend.h"
#include "nx/runtime/platform/backend/imgui_sdl.h"
#include "nx/runtime/platform/backend/keybind.h"
#include "nx/gpu/vk/engine_menu.h"
#include "nx/gpu/vk/engine_menu_game.h"
#include "nx/gpu/vk/engine_keyboard.h"
#include "nx/runtime/platform/prepare_screen.h"
#include "nx/gpu/vk/imgui_input.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include "nx/runtime/platform/tracy.h"
#include "nx/runtime/platform/unattended.h"
#include "nx/runtime/platform/overlay.h"
#include "nx/runtime/platform/fatal_screen.h"
#include "nx/runtime/platform/touch.h"
#include "nx/runtime/platform/ui.h"
#include "nx/runtime/platform/stats.h"
#include "nx/runtime/platform/vpad.h"
#include "nx/runtime/platform/gamepad.h"
#include "nx/runtime/platform/input_capture.h"
#include "nx/runtime/platform/input_mode.h"
#include "common/utilities/pad_sdl.h"
#include "common/utilities/exit_codes.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nx/gpu/renderer.h"
#include <SDL3/SDL_vulkan.h>
#include <SDL3/SDL.h>
#include <time.h>
#include "common/utilities/common.h"
#include "common/utilities/window_icon.h"
#include "nx/runtime/platform/controls_png.h"
#include "common/utilities/build_info.h"

/* the mode of this moment: the frontend resolves it after gamepad_scan and on a change of input_mode, and the renderer
   reads it for the UI's hints. Atomic: the frontend writes it, the frontend and the renderer read it */
static int g_input_mode = INPUT_MODE_KEYBOARD_MOUSE;
static int g_input_mode_setting = -1; /* the input_mode setting of the last resolve */
/* 1 when a gamepad has a player slot: the frontend updates it on a pad's add or remove and on a resolve */
static int g_pad_connected;
static void input_mode_release_all(void);
int input_mode_current(void) { return __atomic_load_n(&g_input_mode, __ATOMIC_RELAXED); }
int input_mode_pad_connected(void) { return __atomic_load_n(&g_pad_connected, __ATOMIC_RELAXED); }
/* a pad's add or remove: the menu's rule and the hints read it, but the mode stays (Auto picks once) */
static void input_mode_pads_changed(void) {
    int pad = 0;
    for (int i = 0; i < SNX_GAMEPADS; i++) pad |= gamepad_slot_connected(i);
    __atomic_store_n(&g_pad_connected, pad, __ATOMIC_RELAXED);
}
static void input_mode_refresh(void) {
    int first = g_input_mode_setting == -1, was = __atomic_load_n(&g_input_mode, __ATOMIC_RELAXED), now;
    input_mode_pads_changed();
    g_input_mode_setting = g_settings.input_mode;
    now = input_mode_resolve(g_settings.input_mode, __atomic_load_n(&g_pad_connected, __ATOMIC_RELAXED));
    __atomic_store_n(&g_input_mode, now, __ATOMIC_RELAXED);
    /* the input of the old mode must not stay down in the new: the keys, the mouse look's buttons, the windows' keys
       and pad buttons */
    if (!first && now != was) input_mode_release_all();
}

static SDL_Window* g_win;
/* the window's size in pixels, width | height << 32: the renderer reads it on its own thread, and one atomic keeps
   a width from one resize from pairing with the height of another */
static u64 g_wsize = 1280 | (720ull << 32); /* atomic */
static u64 keys_held;
/* the buttons that the press of each key set, so that its release clears those (the map may have changed since) and the
   buttons of the keys still down stay */
static u64 g_key_bits[SDL_SCANCODE_COUNT];
static void keys_release_all(void) {
    keys_held = 0;
    memset(g_key_bits, 0, sizeof g_key_bits);
}
static u64 g_menu_held;      /* keyboard, scripted and on-screen buttons held while the menu had them */
static u64 g_menu_held_pad0; /* No1's physical pad, tracked separately so a replacement has fresh presses */
static u64 g_menu_held_extra[SNX_GAMEPADS - 1];
static int g_fullscreen;
static void set_fullscreen(int on);
static int g_shot_req;
static int g_audio_ready;
static int g_hidden;      /* the app is in the background */
static int g_given_up;    /* the window went to a fatal error's screen: the renderer presents nothing more */
static char g_title[256]; /* the game's name, for that screen */
/* The press that skips main.c's prepare screen (backend_pressed), taken while that screen asks for one: from its
   first call until the frontend's first pass once the game's first thread runs (frontend_frame), before the game
   has drawn. It is that screen's alone: the press doesn't reach the menu or the game, nor do the moves and the lift
   of a finger that pressed, and a pad's buttons held then reach the game only once let go. A pad's buttons and
   triggers count from up to down only, so one held as the pad came (from the launcher) doesn't skip when SDL knew it
   held as the screen began to listen (press_pad_held) */
enum { PRESS_NONE, PRESS_KEY, PRESS_TOUCH, PRESS_BUTTON, PRESS_TRIGGER };
static struct {
    int listening;
    int kind, code;      /* the press since the last call: PRESS_*, and the key's scancode or the pad's button */
    SDL_TouchID touch;   /* a finger that pressed, by its device and id, whose moves and lift are the screen's too */
    SDL_FingerID finger; /* (0 for none) */
    struct {
        SDL_JoystickID id; /* 0 for a free slot */
        u32 held;          /* its buttons down (bit by SDL_GamepadButton), and its triggers past half (bits 30, 31) */
    } pad[SNX_GAMEPADS];
    char said[64];
} g_press;
static SDL_Haptic* g_buzzer; /* a haptic device for the on-screen controls' taps, when one serves */
static u32 g_generation;     /* the window's surface came back this many times */

struct PAudio {
    SDL_AudioStream* stream;
    int logged_data, logged_nonzero;
};

PAudio* plat_audio_open(u32 rate, u32 channels) {
    if (g_opt_headless || !g_audio_ready) return NULL;
    SDL_AudioSpec spec = {SDL_AUDIO_S16LE, (int)channels, (int)rate};
    /* Keep the logical device tied to the system default on every SDL audio backend. */
    SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!stream) {
        WARN("audio: SDL could not open the default output: %s\n", SDL_GetError());
        return NULL;
    }
    PAudio* a = calloc(1, sizeof *a);
    if (!a) {
        SDL_DestroyAudioStream(stream);
        return NULL;
    }
    a->stream = stream;
    const char* name = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(stream));
    LOG("audio: SDL %s output opened on %s (%u Hz, %u channels, signed 16-bit PCM)\n", SDL_GetCurrentAudioDriver(),
        name ? name : "the system default", rate, channels);
    return a;
}

void plat_audio_close(PAudio* a) {
    if (!a) return;
    SDL_DestroyAudioStream(a->stream); /* OpenAudioDeviceStream also closes its device here. */
    free(a);
}

int plat_audio_queue(PAudio* a, const void* samples, u32 bytes) {
    if (!a || !bytes) return 0;
    /* SDL's length is signed. Split only at whole stereo frames, without truncating a large guest buffer. */
    const u8* p = samples;
    u32 left = bytes;
    while (left) {
        u32 n = left > 0x7FFFFFFCu ? 0x7FFFFFFCu : left;
        if (!SDL_PutAudioStreamData(a->stream, p, (int)n)) {
            WARN_LIMIT(4, "audio: SDL could not queue PCM: %s\n", SDL_GetError());
            return 0;
        }
        p += n;
        left -= n;
    }
    if (!a->logged_data) {
        a->logged_data = 1;
        LOG("audio: queued %u bytes of guest PCM\n", bytes);
    }
    if (!a->logged_nonzero) {
        u32 peak = 0;
        u32 inspect = bytes < 65536 ? bytes : 65536;
        for (u32 i = 0; i + 1 < inspect; i += 2) {
            i16 sample = (i16)snx_ld_le16((const u8*)samples + i);
            u32 magnitude = sample < 0 ? (u32) - (i32)sample : (u32)sample;
            if (magnitude > peak) peak = magnitude;
        }
        if (peak) {
            a->logged_nonzero = 1;
            LOG("audio: queued nonzero guest PCM (s16 peak %u)\n", peak);
        }
    }
    return 1;
}

void plat_audio_start(PAudio* a, int started) {
    if (!a) return;
    bool ok = started ? SDL_ResumeAudioStreamDevice(a->stream) : SDL_PauseAudioStreamDevice(a->stream);
    if (!ok) WARN_LIMIT(4, "audio: SDL could not %s output: %s\n", started ? "start" : "pause", SDL_GetError());
}

void plat_audio_clear(PAudio* a) {
    if (a && !SDL_ClearAudioStream(a->stream)) WARN_LIMIT(4, "audio: SDL could not clear PCM: %s\n", SDL_GetError());
}

u32 plat_audio_queued(PAudio* a) {
    int n = a ? SDL_GetAudioStreamQueued(a->stream) : 0;
    return n > 0 ? (u32)n : 0;
}

void plat_audio_volume(PAudio* a, float volume) {
    if (a && !SDL_SetAudioStreamGain(a->stream, volume))
        WARN_LIMIT(4, "audio: SDL could not set output volume: %s\n", SDL_GetError());
}

/* the game's touch screen is g_settings.touch_screen: 0 nothing, 1 the fingers, 2 the fingers and the mouse's left
   button (ini key touch) */
static u64 g_touch_ids[SNX_HID_TOUCHES]; /* the finger in each slot of g_hle.hid.touch */
/* a finger (or the mouse) down, moved or up on the game's touch screen: under input_lock, which hid's update reads
   the touch screen under (hid_take_input) */
enum { TOUCH_DOWN, TOUCH_MOVE, TOUCH_UP };
static void touch_set(int how, u64 id, const int picture[4], float px, float py) {
    pm_lock(&g_host.hid.input_lock);
    if (how == TOUCH_DOWN)
        touch_down(&g_hle.hid.touch, g_touch_ids, id, picture, px, py);
    else if (how == TOUCH_MOVE)
        touch_move(&g_hle.hid.touch, g_touch_ids, id, picture, px, py);
    else
        touch_up(&g_hle.hid.touch, g_touch_ids, id);
    pm_unlock(&g_host.hid.input_lock);
}

/* the touch screen's setting changed (the .ini's setter, on the main thread): the fingers or the mouse it no longer
   takes are lifted by the next video_poll, under the input_lock it holds already. Not here: the in-game menu sets it
   under the UI's lock, where taking the lock again would hang the thread */
static int g_touch_lift;
void backend_touch_mode_set(const IniOpt* o, const char* v) {
    (void)o;
    (void)v;
    g_touch_lift = 1;
}
static void touch_lift(void) { /* under input_lock */
    if (!g_touch_lift) return;
    g_touch_lift = 0;
    if (!g_settings.touch_screen) g_hle.hid.touch.down = 0;
    if (g_settings.touch_screen != 2) touch_up(&g_hle.hid.touch, g_touch_ids, SNX_TOUCH_MOUSE);
}
int backend_ini(const char* k, const char* v) {
    const IniOpt* o = ini_find(g_backend_ini, k);
    int known;
    if (!o) o = ini_find(g_mouse_ini, k);
    if (!o) o = ini_find(g_keyboard_ini, k);
    /* the in-game menu reads the touch mode, and the renderer the on-screen controls, under ui_lock */
    ui_lock();
    if (o) ini_read(o, v);
    known = o || vpad_ini(k, v) || gamepad_ini(k, v);
    ui_unlock();
    return known || unattended_ini(k, v);
}

static void wsize_set(int w, int h) {
    if (w > 0 && h > 0) __atomic_store_n(&g_wsize, (u64)(u32)w | (u64)(u32)h << 32, __ATOMIC_RELAXED);
}
/* the window's part clear of the system's bars, in pixels, x | y << 16 | w << 32 | h << 48, or 0 for all of it: set
   on the main thread with the size, read by the renderer on its own */
static u64 g_wsafe;
static void wsafe_set(void) {
    SDL_Rect r;
    float d = g_win ? SDL_GetWindowPixelDensity(g_win) : 0;
    u64 v = 0;
    if (!g_fullscreen && d > 0 && SDL_GetWindowSafeArea(g_win, &r))
        v = (u64)(u16)(r.x * d) | (u64)(u16)(r.y * d) << 16 | (u64)(u16)(r.w * d) << 32 | (u64)(u16)(r.h * d) << 48;
    __atomic_store_n(&g_wsafe, v, __ATOMIC_RELEASE);
}
void backend_window_safe(int* x, int* y, int* w, int* h) {
    u64 v = __atomic_load_n(&g_wsafe, __ATOMIC_ACQUIRE);
    *x = (int)(u16)v;
    *y = (int)(u16)(v >> 16);
    *w = (int)(u16)(v >> 32);
    *h = (int)(u16)(v >> 48);
    if (!*w || !*h) {
        *x = *y = 0;
        backend_window_size(w, h);
    }
}
/* as SDL queues each event, from its own thread: the main loop may be held while the app is in the
   background, and presenting must stop before that */
static bool SDLCALL lifecycle(void* unused, SDL_Event* e) {
    (void)unused;
    /* what the system did to the app, in the log: a GPU lost after a minute with nobody touching the screen was the
       system locking it (the app goes to the background and loses the GPU), and a low memory event comes before a kill */
    switch (e->type) {
        case SDL_EVENT_WILL_ENTER_BACKGROUND: LOG("lifecycle: the app will enter the background\n"); break;
        case SDL_EVENT_DID_ENTER_BACKGROUND: LOG("lifecycle: the app is in the background\n"); break;
        case SDL_EVENT_WILL_ENTER_FOREGROUND: LOG("lifecycle: the app will enter the foreground\n"); break;
        case SDL_EVENT_DID_ENTER_FOREGROUND: LOG("lifecycle: the app is in the foreground\n"); break;
        case SDL_EVENT_LOW_MEMORY: LOG("lifecycle: the system warns of low memory\n"); break;
        case SDL_EVENT_TERMINATING: LOG("lifecycle: the system is ending the app\n"); break;
        default: break;
    }
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) __atomic_store_n(&g_hidden, 1, __ATOMIC_RELEASE);
    if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) {
        /* the system makes the window's surface anew when the app comes back */
        __atomic_add_fetch(&g_generation, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_hidden, 0, __ATOMIC_RELEASE);
    }
    return true;
}
/* minimized or covered: a compositor shows nothing of it, and may never hand its swapchain's images back (Wayland
   with FIFO), so presenting stops until it is back (the main thread sets it, the renderer reads it) */
static int g_minimized;
int backend_window_shown(void) {
    return !g_opt_headless && !__atomic_load_n(&g_hidden, __ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&g_minimized, __ATOMIC_ACQUIRE) && !__atomic_load_n(&g_given_up, __ATOMIC_ACQUIRE);
}
u32 backend_window_generation(void) { return __atomic_load_n(&g_generation, __ATOMIC_ACQUIRE); }
void backend_window_size(int* w, int* h) {
    u64 s = g_opt_headless ? 0 : __atomic_load_n(&g_wsize, __ATOMIC_RELAXED);
    *w = (int)(u32)s;
    *h = (int)(u32)(s >> 32);
}
int backend_keyboard_show(const OverlayKeyboard* k) {
    if (g_opt_headless || !g_win) return -1;
    ui_lock();
    overlay_keyboard_show(k);
    ui_unlock();
    return 0;
}
void backend_keyboard_hide(u32 ticket) {
    ui_lock();
    overlay_keyboard_hide(ticket);
    ui_unlock();
}

/* the on-screen controls' sprites, decoded from the PNG compiled in, to the atlas the renderer uploads */
static void controls_atlas(void) {
    SDL_Surface* png = SDL_LoadPNG_IO(SDL_IOFromConstMem(snx_controls_png, snx_controls_png_size), true);
    SDL_Surface* rgba = png ? SDL_ConvertSurface(png, SDL_PIXELFORMAT_RGBA32) : NULL;
    u32* px = rgba ? malloc((size_t)rgba->w * (size_t)rgba->h * 4) : NULL;
    if (px) {
        for (int y = 0; y < rgba->h; y++)
            memcpy(px + (size_t)y * (size_t)rgba->w, (const u8*)rgba->pixels + (size_t)y * (size_t)rgba->pitch,
                   (size_t)rgba->w * 4);
        ui_atlas_set(px, rgba->w, rgba->h);
    } else
        WARN("input: the on-screen controls' image could not be read: %s\n", SDL_GetError());
    free(px);
    SDL_DestroySurface(rgba);
    SDL_DestroySurface(png);
}
/* a gamepad's motors are no buzz for a finger */
static void buzzer_open(void) {
}

void video_init(const char* title, const char* addons) {
    if (g_opt_headless) {
        /* No SDL video subsystem: this also works without DISPLAY, WAYLAND_DISPLAY or a seat. */
        unattended_start();
        if (!g_renderer->start()) fatal("Headless Vulkan could not start (see the log). Vulkan 1.3 is required.");
        LOG("renderer: Vulkan headless (no window, surface or swapchain)\n");
        /* the renderer runs: a fatal from here exits SNX_EXIT_CRASH, and the box keeps its headless guard */
        plat_window_ready();
        return;
    }
    /* a finger and the mouse each reach the touch screen once: SDL would also send each as the other, and a pen as both
       (it stays a finger) */
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_PEN_MOUSE_EVENTS, "0");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) fatal("SDL could not start its video: %s", SDL_GetError());
    gamepad_scan();
    input_mode_refresh();
    /* SDL subsystem initialization belongs to the main thread, before the guest can open audout sessions. */
    g_audio_ready = SDL_InitSubSystem(SDL_INIT_AUDIO);
    if (!g_audio_ready) WARN("audio: SDL could not start its audio: %s\n", SDL_GetError());
    LOG("video: SDL %d.%d.%d on %s\n", SDL_VERSIONNUM_MAJOR(SDL_GetVersion()), SDL_VERSIONNUM_MINOR(SDL_GetVersion()),
        SDL_VERSIONNUM_MICRO(SDL_GetVersion()), SDL_GetCurrentVideoDriver());
    unattended_start();
    SDL_AddEventWatch(lifecycle, NULL);
    /* a game runs for minutes with nobody touching the screen: a phone that locks it takes the GPU from the app */
    SDL_DisableScreenSaver();
    int w, h;
    char header[768];
    snprintf(g_title, sizeof g_title, "%s", title);
    backend_window_size(&w, &h);
    if (addons[0])
        snprintf(header, sizeof header, "%s (%s) - %s", title, addons, snx_build_info());
    else
        snprintf(header, sizeof header, "%s - %s", title, snx_build_info());
    g_win = SDL_CreateWindow(header, w, h, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);
    if (!g_win) fatal("SDL could not open a Vulkan window: %s", SDL_GetError());
    snx_window_icon(g_win);
    overlay_set_display_scale(SDL_GetWindowDisplayScale(g_win));
    controls_atlas();
    vpad_set_store(ini_set);
    buzzer_open();
    SDL_GetWindowSizeInPixels(g_win, &w, &h);
    wsize_set(w, h);
    wsafe_set();
    if (!g_renderer->start())
        fatal("Vulkan could not start (see the log). " SNX_PROGRAM_NAME
              " needs a GPU and driver with Vulkan 1.3.");
    LOG("renderer: Vulkan\n");
    /* the window and the renderer both run: from here fatal shows its box and a crash exits SNX_EXIT_CRASH */
    plat_window_ready();
    /* not for an unattended run: nobody is at the screen, and it would cover the desktop of whoever is */
    if (g_settings.fullscreen && !unattended_active()) set_fullscreen(1);
#ifdef _WIN32
    /* keep the display and the system awake while playing (it was set with the crash handler, headless runs too) */
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
#endif
}

void* backend_vk_loader(void) { return (void*)SDL_Vulkan_GetVkGetInstanceProcAddr(); }
void* backend_vk_driver(void) {
    return NULL;
}
const char* const* backend_vk_extensions(u32* n) {
    Uint32 c = 0;
    const char* const* e = SDL_Vulkan_GetInstanceExtensions(&c);
    *n = c;
    return e;
}
int backend_vk_surface(VkInstance instance, VkSurfaceKHR* surface) {
    if (SDL_Vulkan_CreateSurface(g_win, instance, NULL, surface)) return 1;
    LOG("video: no Vulkan surface: %s\n", SDL_GetError());
    return 0;
}
/* F1's text. It follows keymap (the game's buttons), hotkey and menu_event (the runtime's keys): a binding changed there
   changes here */
static const char* HELP =
    "Controller: A, B, X and Y sit where the console has them (gamepad_swap_ab=1 swaps A and B). "
    "Home opens the game's menu.\n\n"
    "Keyboard, by key position on a US layout (keyboard_map in the .ini changes it):\n"
    "  Buttons      A: F    B: Left Shift    X: R    Y: Space\n"
    "  Shoulders    L: Q    R: E    L3: Left Ctrl (ZL and ZR are the mouse buttons)\n"
    "  Plus, minus  +: G    -: M\n"
    "  D-Pad        the arrow keys\n"
    "  Left stick   W, A, S and D\n"
    "  Right stick  the mouse\n\n"
    "Runtime keys:\n"
    "  F1  this help\n"
    "  F2  open or close the game's menu\n"
    "  F3  take a screenshot\n"
    "  F4  turn the FPS limit off or back on\n"
    "  F5  write every thread's state to the log\n"
    "  F6  turn the input display on or off\n"
    "  F7  save the game's state to the selected slot\n"
    "  F8  load the selected slot's state\n"
    "  F9  select the next save state slot\n"
#if defined(SNX_TRACY)
    "  F10 record a 60 second Tracy capture\n"
#endif
    "  Pause  pause the whole game, and resume it\n"
    "  F11 or Alt+Enter  switch fullscreen\n"
    "  F12  step the performance overlay: off, minimal, standard, detailed\n"
    "  Esc  quit the game";

static PadKind gamepad_kind(int type) {
    switch (type) {
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT: return SNX_PAD_JOY_LEFT;
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: return SNX_PAD_JOY_RIGHT;
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return SNX_PAD_JOY_DUAL;
        default: return SNX_PAD_FULL_KEY;
    }
}

/* the keyboard's table: keybind_default's, over which the .ini's keyboard_map puts its own. Main thread only */
static u64 g_keybind[SDL_SCANCODE_COUNT];
static int g_keybind_ready;
static void keybind_reset(void) {
    for (int k = 0; k < SDL_SCANCODE_COUNT; ++k) g_keybind[k] = keybind_default((SDL_Scancode)k);
    g_keybind_ready = 1;
}
static u64 keymap(SDL_Scancode k) {
    if (!g_keybind_ready) keybind_reset();
    return k > 0 && k < SDL_SCANCODE_COUNT ? g_keybind[k] : 0;
}

/* the text of the map in use, for the window's view; written under ui_lock (backend_ini holds it) */
static char g_keybind_accepted[sizeof g_settings.keyboard_map];
/* An unreadable word changes nothing and is said */
void keyboard_map_set(const IniOpt* o, const char* v) {
    u64 map[SDL_SCANCODE_COUNT];
    (void)o;
    if (keybind_compile(v, map, 1)) return;
    memcpy(g_keybind, map, sizeof g_keybind);
    snprintf(g_keybind_accepted, sizeof g_keybind_accepted, "%s", v ? v : "");
    g_keybind_ready = 1;
}

/* ---- what the Settings window changes (backend.h). The window runs on the renderer's thread. A change waits here under
   ui_lock, and the main thread applies it in video_poll, where the input code that reads the settings runs ---- */
enum { CHANGES_MAX = 16, CHANGE_KEY_MAX = 64, CHANGE_VALUE_MAX = 64 };
typedef struct {
    char key[CHANGE_KEY_MAX];
    char value[CHANGE_VALUE_MAX];
} SettingChange;
static SettingChange g_changes[CHANGES_MAX];
static int g_nchanges;

void backend_setting_request(const char* key, const char* value) {
    if (strlen(key) >= CHANGE_KEY_MAX || strlen(value) >= CHANGE_VALUE_MAX) {
        LOG("settings: the window's change of %.40s is too long and is left out\n", key);
        return;
    }
    ui_lock();
    int at = 0;
    while (at < g_nchanges && strcmp(g_changes[at].key, key)) ++at; /* the same key: the later value replaces it */
    int room = at < CHANGES_MAX;
    if (room) {
        if (at == g_nchanges) {
            snprintf(g_changes[at].key, sizeof g_changes[at].key, "%s", key);
            ++g_nchanges;
        }
        snprintf(g_changes[at].value, sizeof g_changes[at].value, "%s", value);
    }
    ui_unlock();
    if (!room) LOG("settings: too many changes at once, %.40s is not changed\n", key);
}

/* ---- the key bindings of the window: it edits keyboard_map's text. g_keybind belongs to the main thread, so a new text
   waits in g_keybind_next, and the view shows it until keybind_apply has made it the text in use ---- */
_Static_assert(KEYBIND_BUTTON_COUNT == BACKEND_KEYBIND_COUNT, "the view lists every button");
static char g_keybind_next[sizeof g_settings.keyboard_map];
static int g_keybind_pending; /* g_keybind_next waits to be applied */

/* keyboard_map as it will be: the text that waits, else the one in use. Under ui_lock */
static const char* keybind_text(void) { return g_keybind_pending ? g_keybind_next : g_keybind_accepted; }

void backend_keybind_view(BackendKeybind v[BACKEND_KEYBIND_COUNT]) {
    char text[sizeof g_keybind_next];
    u64 map[SDL_SCANCODE_COUNT];
    ui_lock();
    snprintf(text, sizeof text, "%s", keybind_text());
    ui_unlock();
    /* only a text that compiles is in use or waits, so this fails never; no keys is the safe line if it does */
    if (keybind_compile(text, map, 0)) memset(map, 0, sizeof map);
    u64 named = keybind_named(text);
    int locked = options_overridden("keyboard_map");
    for (int i = 0; i < BACKEND_KEYBIND_COUNT; ++i) {
        u64 bit = 1ull << KEYBIND_BUTTONS[i].bit;
        v[i].button = KEYBIND_BUTTONS[i].name;
        v[i].custom = (named & bit) != 0;
        v[i].locked = locked;
        keybind_keys(map, bit, v[i].keys, sizeof v[i].keys);
    }
}

void backend_keybind_request(const char* button, const char* key) {
    char next[sizeof g_keybind_next];
    if (options_overridden("keyboard_map")) return; /* the command line holds it for this run */
    ui_lock();
    char text[sizeof next];
    snprintf(text, sizeof text, "%s", keybind_text());
    int failed = keybind_edit(text, button, key, next, sizeof next);
    if (!failed) {
        memcpy(g_keybind_next, next, sizeof next);
        g_keybind_pending = 1;
    }
    ui_unlock();
    if (failed) LOG("settings: keyboard_map would be longer than %zu bytes, so the change is not made\n", sizeof next - 1);
}

/* the main thread: the text the window left becomes the map in use, and is saved with the .ini's other settings. A text
   that does not compile is dropped, as one that the command line holds */
static void keybind_apply(const char* text) {
    u64 check[SDL_SCANCODE_COUNT];
    if (keybind_compile(text, check, 0))
        LOG("settings: the window made a keyboard_map that cannot be read, so it is dropped\n");
    else if (options_change("keyboard_map", text) != OPTIONS_OK)
        LOG("settings: keyboard_map is not changed by the window\n");
    ui_lock();
    if (!strcmp(text, g_keybind_next)) g_keybind_pending = 0; /* not asked again meanwhile */
    ui_unlock();
}

/* ---- the gamepad button map of the window: it edits gamepad_map's text. The map in use belongs to the main thread, so a
   new map waits in g_padmap_next, and the view shows it until padmap_apply has made it the one in use ---- */
static SnxPadMap g_padmap_next;
static int g_padmap_pending; /* g_padmap_next waits to be applied */

/* gamepad_map as it will be: the map that waits, else the one in use. Under ui_lock */
static SnxPadMap padmap_own(void) { return g_padmap_pending ? g_padmap_next : gamepad_config()->own; }

void backend_padmap_view(BackendPadMap* v) {
    ui_lock();
    SnxPadMap own = padmap_own();
    ui_unlock();
    SnxPadMap shown = snx_pad_map_resolve(&own, g_settings.swap_a_b);
    v->custom = 0;
    for (int c = 0; c < BACKEND_PADMAP_CONTROLS; ++c) {
        v->bit[c] = shown.bit[c];
        v->custom |= own.bit[c] != SNX_PAD_UNSET;
    }
    v->locked = options_overridden("gamepad_map");
}

void backend_padmap_request(int control, int bit) {
    if (options_overridden("gamepad_map")) return; /* the command line holds it for this run */
    int all = control == BACKEND_PADMAP_ALL;
    int refused = 0;
    ui_lock();
    SnxPadMap own = padmap_own();
    if (all) {
        snx_pad_map_unset(&own);
    } else {
        SnxPadMap shown = snx_pad_map_resolve(&own, g_settings.swap_a_b);
        refused = snx_pad_map_assign(&shown, control, bit);
        if (g_settings.swap_a_b) snx_pad_map_swap_ab(&shown); /* own is kept without the swap, which goes over it */
        own = shown;
    }
    if (!refused) {
        g_padmap_next = own;
        g_padmap_pending = 1;
    }
    ui_unlock();
}

/* the main thread: the map the window left becomes the one in use and is saved with the .ini's other settings */
static void padmap_apply(const SnxPadMap* map) {
    char text[SNX_PAD_MAP_TEXT];
    snx_pad_map_write(map, text, sizeof text);
    if (options_change("gamepad_map", text) != OPTIONS_OK) LOG("settings: gamepad_map is not changed by the window\n");
    ui_lock();
    if (!memcmp(map, &g_padmap_next, sizeof *map)) g_padmap_pending = 0; /* not asked again meanwhile */
    ui_unlock();
}

/* the main thread, once a pass: the window's changes of settings, of the key map and of the button map */
static void window_changes_apply(void) {
    SettingChange taken[CHANGES_MAX];
    char map[sizeof g_keybind_next];
    ui_lock();
    int n = g_nchanges;
    memcpy(taken, g_changes, (size_t)n * sizeof *taken);
    g_nchanges = 0;
    int map_waits = g_keybind_pending;
    if (map_waits) memcpy(map, g_keybind_next, sizeof map);
    int padmap_waits = g_padmap_pending;
    SnxPadMap padmap = g_padmap_next;
    ui_unlock();
    for (int i = 0; i < n; ++i) {
        if (options_change(taken[i].key, taken[i].value) != OPTIONS_OK)
            LOG("settings: the window's change %s=%s is not taken\n", taken[i].key, taken[i].value);
    }
    if (map_waits) keybind_apply(map);
    if (padmap_waits) padmap_apply(&padmap);
}

/* The capture that the window waits for: a keyboard key or a gamepad control. The event rule is input_capture.c; this
   file only fills its fields and turns its answer into the state. Esc, a left click and a loss of the focus cancel it,
   a key the runtime keeps (keybind_key_reserved) is held back and not taken, and a key that has no name that gives the
   same key back cannot be written in keyboard_map: that capture ends with KEYCAP_UNNAMED */
enum { KEYCAP_OFF, KEYCAP_WAIT, KEYCAP_GOT, KEYCAP_CANCEL, KEYCAP_UNNAMED };
static int g_keycap;         /* atomic */
static int g_keycap_device;  /* INPUT_CAPTURE_..., written before KEYCAP_WAIT */
static char g_keycap_name[48]; /* written before KEYCAP_GOT is published */
static int g_keycap_control;   /* written before KEYCAP_GOT is published */
/* the sticks' travel that the menu's axes take as a deflection: below it a stick is inside its dead zone */
#define KEYCAP_STICK_REST 16384
/* the triggers of each open pad, followed even while no capture waits: one already above the threshold when a capture
   begins waits for it to go below, so only a rise counts */
typedef struct {
    SDL_JoystickID id;
    int above[2];
} KeycapPad;
static KeycapPad g_keycap_pads[SNX_GAMEPADS];
static int g_keycap_pad_count;
static void keycap_begin(int device) {
    g_keycap_device = device;
    g_keycap_control = -1;
    g_keycap_name[0] = 0;
    __atomic_store_n(&g_keycap, KEYCAP_WAIT, __ATOMIC_RELEASE);
}
void backend_key_capture(int on) {
    if (on)
        keycap_begin(INPUT_CAPTURE_KEYBOARD);
    else
        __atomic_store_n(&g_keycap, KEYCAP_OFF, __ATOMIC_RELEASE);
}
void backend_pad_capture(int on) {
    if (on)
        keycap_begin(INPUT_CAPTURE_GAMEPAD);
    else
        __atomic_store_n(&g_keycap, KEYCAP_OFF, __ATOMIC_RELEASE);
}
int backend_key_captured(char* name, size_t n) {
    int state = __atomic_load_n(&g_keycap, __ATOMIC_ACQUIRE);
    if (state < KEYCAP_GOT || __atomic_load_n(&g_keycap_device, __ATOMIC_RELAXED) != INPUT_CAPTURE_KEYBOARD)
        return 0;
    if (state == KEYCAP_GOT) snprintf(name, n, "%s", g_keycap_name);
    __atomic_store_n(&g_keycap, KEYCAP_OFF, __ATOMIC_RELEASE);
    return state == KEYCAP_GOT ? 1 : state == KEYCAP_CANCEL ? -1 : -2;
}
int backend_pad_captured(int* control) {
    int state = __atomic_load_n(&g_keycap, __ATOMIC_ACQUIRE);
    if (state < KEYCAP_GOT || __atomic_load_n(&g_keycap_device, __ATOMIC_RELAXED) != INPUT_CAPTURE_GAMEPAD) return 0;
    if (state == KEYCAP_GOT && control) *control = g_keycap_control;
    __atomic_store_n(&g_keycap, KEYCAP_OFF, __ATOMIC_RELEASE);
    return state == KEYCAP_GOT ? 1 : state == KEYCAP_CANCEL ? -1 : -2;
}
static void keycap_from_wait(int state) {
    int waiting = KEYCAP_WAIT;
    __atomic_compare_exchange_n(&g_keycap, &waiting, state, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}
static void keycap_cancel(void) { keycap_from_wait(KEYCAP_CANCEL); }
/* the key's name for keyboard_map (a space is written as _), or NULL for a key that cannot be written */
static const char* keycap_name(SDL_Scancode k) {
    const char* name = SDL_GetScancodeName(k);
    if (!name[0] || strlen(name) >= sizeof g_keycap_name || strchr(name, '_') || SDL_GetScancodeFromName(name) != k)
        return NULL;
    return name;
}
/* whether a gamepad capture waits for a control or its result is not taken yet: the pad is the capture's meanwhile */
static int keycap_pad_hold(void) {
    int state = __atomic_load_n(&g_keycap, __ATOMIC_ACQUIRE);
    return (state == KEYCAP_WAIT || state == KEYCAP_GOT) &&
           __atomic_load_n(&g_keycap_device, __ATOMIC_RELAXED) == INPUT_CAPTURE_GAMEPAD;
}
/* the trigger state of one pad, added below the threshold on its first event */
static KeycapPad* keycap_pad(SDL_JoystickID id) {
    for (int i = 0; i < g_keycap_pad_count; ++i)
        if (g_keycap_pads[i].id == id) return &g_keycap_pads[i];
    if (g_keycap_pad_count >= SNX_GAMEPADS) return NULL;
    KeycapPad* pad = &g_keycap_pads[g_keycap_pad_count++];
    pad->id = id;
    pad->above[0] = pad->above[1] = 0;
    return pad;
}
/* a pad that goes away leaves its state: a new pad takes a new id, so the table would fill up */
static void keycap_pad_remove(SDL_JoystickID id) {
    for (int i = 0; i < g_keycap_pad_count; ++i)
        if (g_keycap_pads[i].id == id) {
            g_keycap_pads[i] = g_keycap_pads[--g_keycap_pad_count];
            return;
        }
}
static int keycap_event(const SDL_Event* e) {
    const int waiting = __atomic_load_n(&g_keycap, __ATOMIC_ACQUIRE) == KEYCAP_WAIT;
    const int trigger_axis = e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION &&
                             (e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ||
                              e->gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
    /* a trigger's state is followed even while no capture waits, so its edge stays its own */
    int trigger_index = 0, trigger_above = 0, trigger_was = 0;
    KeycapPad* trigger_pad = NULL;
    if (trigger_axis) {
        trigger_index = e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? 0 : 1;
        trigger_above = e->gaxis.value > SNX_PAD_TRIGGER;
        trigger_pad = keycap_pad(e->gaxis.which);
        trigger_was = trigger_pad != NULL ? trigger_pad->above[trigger_index] : trigger_above;
        if (trigger_pad != NULL) trigger_pad->above[trigger_index] = trigger_above;
    }
    if (!waiting) return 0;
    InputCaptureEvent event = {0};
    event.device = __atomic_load_n(&g_keycap_device, __ATOMIC_RELAXED);
    event.control = -1;
    if (e->type == SDL_EVENT_KEY_DOWN) {
        event.kind = INPUT_CAPTURE_EVENT_KEY_DOWN;
        event.escaped = e->key.key == SDLK_ESCAPE;
        event.reserved = keybind_key_reserved(e->key.scancode);
        event.repeat = e->key.repeat;
        event.f2 = e->key.key == SDLK_F2;
    } else if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && e->button.which != SDL_TOUCH_MOUSEID &&
               e->button.button == SDL_BUTTON_LEFT) {
        event.kind = INPUT_CAPTURE_EVENT_MOUSE_DOWN;
    } else if (event.device == INPUT_CAPTURE_GAMEPAD && e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        event.kind = INPUT_CAPTURE_EVENT_PAD_BUTTON_DOWN;
        event.guide = e->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE;
        event.control = snx_pad_of_button(e->gbutton.button);
    } else if (event.device == INPUT_CAPTURE_GAMEPAD && e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
        event.kind = INPUT_CAPTURE_EVENT_PAD_AXIS;
        if (trigger_axis) {
            event.trigger = 1;
            event.control = trigger_index == 0 ? SNX_PAD_LT : SNX_PAD_RT;
            event.above = trigger_above;
            event.was_above = trigger_was;
        } else {
            event.above = abs(e->gaxis.value) >= KEYCAP_STICK_REST;
        }
    } else if (event.device == INPUT_CAPTURE_GAMEPAD && e->type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
        event.kind = INPUT_CAPTURE_EVENT_PAD_END;
    } else {
        event.kind = INPUT_CAPTURE_EVENT_OTHER;
    }
    switch (input_capture_decide(&event)) {
        case INPUT_CAPTURE_CONSUME: return 1;
        case INPUT_CAPTURE_CANCEL: keycap_cancel(); return 1;
        case INPUT_CAPTURE_TAKE_KEY: {
            const char* name = keycap_name(e->key.scancode);
            if (name) {
                for (size_t i = 0; i <= strlen(name); ++i) g_keycap_name[i] = name[i] == ' ' ? '_' : name[i];
                keycap_from_wait(KEYCAP_GOT);
            } else {
                keycap_from_wait(KEYCAP_UNNAMED);
            }
            return 1;
        }
        case INPUT_CAPTURE_TAKE_CONTROL:
            g_keycap_control = event.control;
            keycap_from_wait(KEYCAP_GOT);
            return 1;
        default: return 0;
    }
}

/* g_fullscreen follows the window: also set from the fullscreen events, for a change the window manager made */
static void set_fullscreen(int on) {
    if (SDL_SetWindowFullscreen(g_win, on))
        g_fullscreen = on;
    else
        LOG("video: fullscreen %s failed: %s\n", on ? "on" : "off", SDL_GetError());
}
/* ---- a fatal error's box (plat.c's fatal): the game's menu panel (overlay.c) with the error, what it means and what
   to do, until the player closes it. The game's renderer lets go of the window first (its device may be what was
   lost), and an SDL renderer of its own draws the panel's quads from the same atlas ---- */
static char* g_fatal_left; /* an error another thread left for the main thread to show */
static int g_fatal_taken;  /* the main thread is showing it */

/* ui.h's quads, as the Vulkan renderer draws them (gpu/vk/ui.c): the atlas's premultiplied texels times their colour */
static void ui_draw_sdl(SDL_Renderer* r, SDL_Texture* atlas, int aw, int ah, const SnxUiList* l) {
    static const int corners[6] = {0, 1, 2, 0, 2, 3};
    int i;
    for (i = 0; i < l->n; ++i) {
        const SnxUiQuad* q = &l->q[i];
        float a = (float)(q->rgba >> 24) / 255.0f;
        SDL_FColor c = {(float)(q->rgba & 0xFF) / 255.0f * a, (float)(q->rgba >> 8 & 0xFF) / 255.0f * a,
                        (float)(q->rgba >> 16 & 0xFF) / 255.0f * a, a};
        float u0 = (float)q->u / (float)aw, v0 = (float)q->v / (float)ah;
        float u1 = (float)(q->u + q->uw) / (float)aw, v1 = (float)(q->v + q->vh) / (float)ah;
        SDL_Vertex v[4] = {{{q->x, q->y}, c, {u0, v0}},
                           {{q->x + q->w, q->y}, c, {u1, v0}},
                           {{q->x + q->w, q->y + q->h}, c, {u1, v1}},
                           {{q->x, q->y + q->h}, c, {u0, v1}}};
        SDL_RenderGeometry(r, atlas, v, 4, corners, 6);
    }
}
/* 0 when no box could be shown (no window, the renderer didn't let go, no renderer or atlas here) */
/* Share Log, as the launcher's: scarletnx.log beside the game's log; its
   path in saved once written (else left as it was), what it did in said */
static void fatal_share(const char* msg, const char* game_log, char* saved, size_t saved_size, char* said,
                        size_t size) {
    char made[1300], *folder = snx_dirname(game_log);
    int ok = folder && !fatal_share_log(folder, snx_build_info(), msg, game_log, made, sizeof made);
    if (!ok) snprintf(said, size, "The log could not be saved: %s", folder ? made : game_log);
    else
        snprintf(said, size, "Log saved to %s.", made);
    if (ok) snprintf(saved, saved_size, "%s", made);
    free(folder);
}
/* Copy path: the log Share Log saved, else the game's own, to paste where it is asked for */
static void fatal_copy(const char* path, char* said, size_t size) {
    if (SDL_SetClipboardText(path))
        snprintf(said, size, "Path copied: %s", path);
    else
        snprintf(said, size, "The path could not be copied: %s", SDL_GetError());
}
enum { FATAL_LINK = SNX_OVERLAY_ERROR_ITEMS, FATAL_OUT }; /* past the items: the log's link, and the rest */
/* what a press at x, y is on: an item, the link or the rest */
static int fatal_at(const SnxOverlayError* panel, float x, float y) {
    int i;
    if (overlay_error_hit(&panel->link, x, y)) return FATAL_LINK;
    for (i = 0; i < SNX_OVERLAY_ERROR_ITEMS; ++i)
        if (overlay_error_hit(&panel->items[i], x, y)) return i;
    return FATAL_OUT;
}
static int fatal_screen(const char* msg) {
    static const char* const how = "The game's log has what ran last: ";
    char log_url[3608];
    static SnxUiQuad quads[4096]; /* as many as the renderer's list: a long message's rows on a wide window */
    SnxUiList l = {quads, 0, 4096};
    char name[256], what[1400], log_path[1200], said[1400], saved[1300] = "", *full;
    SnxOverlayError panel;
    SDL_FingerID finger = 0;
    int pointer = 0, pressed = FATAL_OUT, button = -1; /* pointer: 1 the left button, 2 a finger, 3 another button */
    SDL_Renderer* r;
    SDL_Texture* atlas = NULL;
    const u32* px;
    int aw = 0, ah = 0, done = 0, i;
    u32 version;
    Uint64 since;
    if (!g_win) return 0;
    __atomic_store_n(&g_given_up, 1, __ATOMIC_RELEASE);
    if (g_renderer_up && g_renderer->release_window && !g_renderer->release_window()) return 0;
    /* Vulkan first: the window was made for it */
    r = SDL_CreateRenderer(g_win, "vulkan");
    if (!r) r = SDL_CreateRenderer(g_win, NULL);
    if (!r) {
        LOG("video: no renderer for the error's box: %s\n", SDL_GetError());
        return 0;
    }
    controls_atlas(); /* the renderer freed its copy once it had it */
    ui_lock();
    px = ui_atlas(&aw, &ah, &version);
    if (px) {
        SDL_Surface* image = SDL_CreateSurfaceFrom(aw, ah, SDL_PIXELFORMAT_RGBA32, (void*)px, aw * 4);
        if (image) atlas = SDL_CreateTextureFromSurface(r, image);
        SDL_DestroySurface(image);
    }
    ui_unlock();
    if (!atlas) {
        LOG("video: no atlas for the error's box: %s\n", SDL_GetError());
        SDL_DestroyRenderer(r);
        return 0;
    }
    SDL_SetTextureBlendMode(atlas, SDL_BLENDMODE_BLEND_PREMULTIPLIED);
    SDL_SetTextureScaleMode(atlas, SDL_SCALEMODE_NEAREST);
    for (i = 0; g_title[i] && i < (int)sizeof name - 1; ++i)
        name[i] = g_title[i] >= 'a' && g_title[i] <= 'z' ? (char)(g_title[i] - 32) : g_title[i];
    name[i] = 0;
    memset(&panel, 0, sizeof panel);
    panel.name = name;
    panel.msg = msg;
    panel.how = what;
    panel.focus = SNX_OVERLAY_ERROR_CLOSE;
    /* the log plat.c writes, in the state folder. Beside the game that is argv[0]'s folder, which may be relative (./
       for ./MyGame): Share Log and a file URI need an absolute path */
    snprintf(log_path, sizeof log_path, "%s%s.log", g_statedir, g_exename);
    full = snx_absolute(log_path);
    if (full && strlen(full) < sizeof log_path) memcpy(log_path, full, strlen(full) + 1);
    free(full);
    /* a link only to a log that is there: plat.c makes it once the game's code has loaded, so an error before that has
       none, and the path stays plain text */
    if (snx_is_file(log_path) && fatal_log_url(log_path, log_url, sizeof log_url)) {
        snprintf(what, sizeof what, "%s", how);
        panel.log = log_path;
    } else
        snprintf(what, sizeof what, "%s%s", how, log_path);
    since = SDL_GetTicks();
    while (!done) {
        SDL_Event e;
        int w = 0, h = 0, item = -1, at;
        float x, y;
        SDL_GetRenderOutputSize(r, &w, &h);
        l.n = 0;
        overlay_error_draw(&l, w, h, &panel);
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
                case SDL_EVENT_QUIT:
                case SDL_EVENT_WINDOW_CLOSE_REQUESTED: done = 1; break;
                /* a press made on this box: not a key held from the game, nor one that came as the error did. Up and
                   Down move between the items, Enter and Space do the one in focus, any other key closes */
                case SDL_EVENT_KEY_DOWN:
                    if (e.key.repeat || SDL_GetTicks() - since <= 500) break;
                    if (e.key.key == SDLK_UP)
                        panel.focus = (panel.focus + SNX_OVERLAY_ERROR_ITEMS - 1) % SNX_OVERLAY_ERROR_ITEMS;
                    else if (e.key.key == SDLK_DOWN || e.key.key == SDLK_TAB)
                        panel.focus = (panel.focus + 1) % SNX_OVERLAY_ERROR_ITEMS;
                    else if (e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER || e.key.key == SDLK_SPACE)
                        item = panel.focus;
                    else
                        done = 1;
                    break;
                /* a gamepad's the same: the D-pad moves, A does the item in focus, any other button closes */
                case SDL_EVENT_GAMEPAD_BUTTON_DOWN: button = e.gbutton.button; break;
                case SDL_EVENT_GAMEPAD_BUTTON_UP:
                    if (e.gbutton.button != button) break;
                    button = -1;
                    if (e.gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_UP)
                        panel.focus = (panel.focus + SNX_OVERLAY_ERROR_ITEMS - 1) % SNX_OVERLAY_ERROR_ITEMS;
                    else if (e.gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_DOWN)
                        panel.focus = (panel.focus + 1) % SNX_OVERLAY_ERROR_ITEMS;
                    else if (e.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH)
                        item = panel.focus;
                    else
                        done = 1;
                    break;
                /* a click or a tap does what it is let go on, if it went down there: an item, the log's link (which
                   opens it), anywhere else closes. Any other mouse button closes, as before there were items */
                case SDL_EVENT_MOUSE_BUTTON_DOWN:
                    if (e.button.which == SDL_TOUCH_MOUSEID || pointer) break;
                    pointer = e.button.button == SDL_BUTTON_LEFT ? 1 : 3;
                    pressed = SDL_RenderCoordinatesFromWindow(r, e.button.x, e.button.y, &x, &y)
                                  ? fatal_at(&panel, x, y)
                                  : FATAL_OUT;
                    break;
                case SDL_EVENT_FINGER_DOWN:
                    if (pointer) break;
                    pointer = 2;
                    finger = e.tfinger.fingerID;
                    pressed = fatal_at(&panel, e.tfinger.x * (float)w, e.tfinger.y * (float)h);
                    break;
                case SDL_EVENT_MOUSE_BUTTON_UP:
                case SDL_EVENT_FINGER_UP:
                    if (e.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                        if ((pointer != 1 && pointer != 3) || e.button.which == SDL_TOUCH_MOUSEID) break;
                        at = pointer == 3 ? FATAL_OUT
                             : SDL_RenderCoordinatesFromWindow(r, e.button.x, e.button.y, &x, &y)
                                 ? fatal_at(&panel, x, y)
                                 : FATAL_OUT;
                    } else {
                        if (pointer != 2 || e.tfinger.fingerID != finger) break;
                        at = fatal_at(&panel, e.tfinger.x * (float)w, e.tfinger.y * (float)h);
                    }
                    if (pointer == 3 || (at == pressed && at == FATAL_OUT))
                        done = 1;
                    else if (at == pressed && at == FATAL_LINK) {
                        if (!SDL_OpenURL(log_url)) LOG("video: could not open the log: %s\n", SDL_GetError());
                    } else if (at == pressed)
                        item = at;
                    pointer = 0;
                    pressed = FATAL_OUT;
                    break;
                case SDL_EVENT_FINGER_CANCELED:
                    if (pointer == 2 && e.tfinger.fingerID == finger) {
                        pointer = 0;
                        pressed = FATAL_OUT;
                    }
                    break;
            }
            if (item == SNX_OVERLAY_ERROR_CLOSE) done = 1;
            if (item == SNX_OVERLAY_ERROR_SHARE || item == SNX_OVERLAY_ERROR_COPY) {
                panel.focus = item;
                if (item == SNX_OVERLAY_ERROR_SHARE)
                    fatal_share(msg, log_path, saved, sizeof saved, said, sizeof said);
                else
                    fatal_copy(saved[0] ? saved : log_path, said, sizeof said);
                panel.said = said;
            }
            item = -1;
        }
        /* where the game's picture was: the device that drew it may be gone */
        SDL_SetRenderDrawColor(r, 0x14, 0x14, 0x16, 255);
        SDL_RenderClear(r);
        ui_draw_sdl(r, atlas, aw, ah, &l);
        SDL_RenderPresent(r);
        SDL_Delay(16);
    }
    SDL_DestroyTexture(atlas);
    SDL_DestroyRenderer(r);
    return 1;
}
/* The early error file's path: main.c's snx_early_error_path, with the folder made before the write */
static char* early_error_path(void) { return snx_early_error_path(1); }
/* appends text to the early error file. 1 when the state folder is known (the write was tried), 0 when it is not */
static int win_early_error_line(const char* text) {
    char* path = early_error_path();
    if (!path) return 0;
    if (snx_log_lines(path, text)) {
        char why[256];
        fprintf(stderr, "%s could not be written (%s)\n", path, snx_os_error(why, sizeof why));
    }
    free(path);
    return 1;
}
/* plat.c's fatal error, its line in the early error file */
void win_fatal_log(const char* msg) {
    char* line = snx_format("%s: %s", g_exename[0] ? g_exename : "scarletnx", msg);
    win_early_error_line(line);
    free(line);
}
/* plat.c's fatal error: the screen above on the main thread, which owns the window; SDL's box when it can't be drawn.
   From another thread, the main thread's loop (video_poll) shows it, and this thread waits for the exit; when the main
   thread doesn't come (held up elsewhere), Windows' own box (it takes any thread) and none on Linux: the error is in
   the log and on stderr. Nothing for an unattended run, where nobody would close it */
void win_fatal_box(const char* msg) {
    if (g_opt_headless || unattended_active()) return;
    if (SDL_IsMainThread()) {
        /* an error another thread left first: this one followed from it */
        char* left = __atomic_load_n(&g_fatal_left, __ATOMIC_ACQUIRE);
        __atomic_store_n(&g_fatal_taken, 1, __ATOMIC_RELEASE);
        if (!fatal_screen(left ? left : msg))
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, SNX_PROGRAM_NAME, left ? left : msg, g_win);
        return;
    }
    if (g_win) {
        char* none = NULL;
        char* copy = SDL_strdup(msg);
        int i;
        /* the renderer stops presenting and lets go of the window here: the main thread may be waiting for it */
        __atomic_store_n(&g_given_up, 1, __ATOMIC_RELEASE);
        if (g_renderer_up && g_renderer->release_window) g_renderer->release_window();
        if (!copy || !__atomic_compare_exchange_n(&g_fatal_left, &none, copy, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            SDL_free(copy); /* a second error: the first one shows */
        for (i = 0; i < 300; ++i) {
            if (__atomic_load_n(&g_fatal_taken, __ATOMIC_ACQUIRE))
                for (;;) SDL_Delay(1000); /* the main thread shows it and ends the process */
            SDL_Delay(10);
        }
    }
#ifdef _WIN32
    wchar_t w[4096]; /* on the stack: this also runs in the crash report, where the heap may be what broke */
    if (MultiByteToWideChar(CP_UTF8, 0, msg, -1, w, 4096))
        MessageBoxW(NULL, w, L"" SNX_PROGRAM_NAME, MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    else
        MessageBoxA(NULL, msg, SNX_PROGRAM_NAME, MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
#endif
}

/* the window's title says so while the player has the game paused */
static void title_paused(int paused) {
    static const char mark[] = " (paused)";
    const char* t = g_win ? SDL_GetWindowTitle(g_win) : NULL;
    char title[1024];
    size_t n;
    if (!t) return;
    n = strlen(t);
    if (n >= sizeof mark - 1 && !strcmp(t + n - (sizeof mark - 1), mark)) n -= sizeof mark - 1;
    snprintf(title, sizeof title, "%.*s%s", (int)n, t, paused ? mark : "");
    SDL_SetWindowTitle(g_win, title);
}
/* the player's pause as the Pause key does it: pause.h's toggle and the window title's mark */
static void pause_key(void) {
    game_pause_toggle();
    title_paused(game_paused());
}
/* The engine menu's actions, from its frame on the renderer's thread (overlay.h): they wait here and video_poll (the
   frontend's thread) does them, where the game's pause and g_quit belong. A count for Pause, so two presses are two
   toggles */
static int g_menu_pause_requests, g_menu_exit_request;
void overlay_action_request(int action) {
    if (action == OVERLAY_ACTION_PAUSE)
        __atomic_add_fetch(&g_menu_pause_requests, 1, __ATOMIC_RELEASE);
    else if (action == OVERLAY_ACTION_EXIT)
        __atomic_store_n(&g_menu_exit_request, 1, __ATOMIC_RELEASE);
}
static void overlay_actions_apply(void) {
    int toggles = __atomic_exchange_n(&g_menu_pause_requests, 0, __ATOMIC_ACQUIRE);
    if (__atomic_exchange_n(&g_menu_exit_request, 0, __ATOMIC_ACQUIRE)) {
        g_quit = 1;
        return;
    }
    while (toggles-- > 0) pause_key();
}
/* The Game page's C surface (engine_menu_game.h): the runtime's calls that the C++ page cannot make through
   their own headers, whose cpu.h is C only */
void EngineMenuGameCardLoad(EngineMenuGameCard* out) {
    SnxGameInfo game = {0};
    snx_game_info(&game);
    snprintf(out->title, sizeof out->title, "%s", game.title);
    snprintf(out->version, sizeof out->version, "%s", game.version);
    snprintf(out->content, sizeof out->content, "%s", game.content);
    out->title_id = game.title_id;
}
unsigned long long EngineMenuGameElapsedNs(void) { return (unsigned long long)guest_ns(); }
int EngineMenuGamePlayerPaused(void) { return game_player_paused(); }
void EngineMenuGameAction(int action) {
    overlay_action_request(action == ENGINE_MENU_GAME_PAUSE ? OVERLAY_ACTION_PAUSE : OVERLAY_ACTION_EXIT);
}
/* The save states' card (engine_menu_game.h): state.c keeps the list, and the page reads a copy of it and sends its
   requests */
int EngineMenuStateSlotsCopy(StateSlotCopy* out, int max, unsigned* generation) {
    return state_slots_copy(out, max, generation);
}
void EngineMenuStateRequest(int op, int slot) { state_request(op, slot); }
void EngineMenuStateRefresh(void) { state_slots_refresh(); }
int EngineMenuStateAutoBackup(void) { return g_settings.save_state_backup; }
int EngineMenuStateLoadSupported(void) { return mem_restore_supported(); }
static void hotkey(SDL_Keycode k) {
    switch (k) {
        case SDLK_F1: {
            int fs = g_fullscreen;
            if (fs) set_fullscreen(0);
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, SNX_PROGRAM_NAME, HELP, g_win);
            if (fs) set_fullscreen(1);
            break;
        }
        case SDLK_F3: g_shot_req = 1; break;
        case SDLK_F4: {
            /* off and back to the limit the player set (fps_limit=120 stays 120), or to the game's pace when it
               started off */
            static int was = SNX_FPS_GAME;
            if (g_opt_fps) {
                was = g_opt_fps;
                __atomic_store_n(&g_opt_fps, 0, __ATOMIC_RELAXED); /* present_pace reads it on the game's threads */
            } else
                __atomic_store_n(&g_opt_fps, was, __ATOMIC_RELAXED);
            char v[16];
            fps_limit_text(g_opt_fps, v, sizeof v);
            ini_set("fps_limit", v);
            if (g_opt_fps == SNX_FPS_GAME)
                LOG("FPS limit: the game's pace\n");
            else if (g_opt_fps)
                LOG("FPS limit: %d\n", g_opt_fps);
            else
                LOG("FPS limit: off\n");
            break;
        }
        case SDLK_F5: kernel_dump_threads(); break;
        case SDLK_F6: {
            int on = !__atomic_load_n(&g_settings.showcase, __ATOMIC_RELAXED);
            __atomic_store_n(&g_settings.showcase, on, __ATOMIC_RELAXED); /* a run's --showcase stays out of the file */
            ini_set("showcase", on ? "1" : "0");
            if (on)
                LOG("showcase: on, showcase_corner=%s\n", g_settings.showcase_corner);
            else
                LOG("showcase: off\n");
            break;
        }
        case SDLK_F7: state_ask(STATE_SAVE, -1); break;
        case SDLK_F8: state_ask(STATE_LOAD, -1); break;
        case SDLK_F9: state_slot_next(); break;
        case SDLK_F12: {
            int level = stats_level_next(stats_level());
            char value[8];
            __atomic_store_n(&g_settings.stats, level, __ATOMIC_RELAXED);
            snprintf(value, sizeof value, "%d", level);
            ini_set("stats", value);
            LOG("stats: level %d, stats_corner=%s\n", level, g_settings.stats_corner);
            break;
        }
#if defined(SNX_TRACY)
        case SDLK_F10: snx_tracy_capture_now(); break;
#endif
        case SDLK_F11: set_fullscreen(!g_fullscreen); break;
        case SDLK_PAUSE:
            pause_key();
            break;
    }
}

/* The game's menu takes the keys, the buttons, the fingers and the mouse while it is open, and the keyboard's box
   while it shows and the menu doesn't. Back, Home and F2 open and close the menu, and they and Esc end the on-screen
   controls' edit mode. Under ui_lock: the renderer draws them on its thread */
/* a finger's id, the pen's apart: SDL gives a pen's touch the id 1 on every platform, the id some systems
   give a first finger and any finger may have, and no real finger's id sets bit 63 */
static u64 finger_id(const SDL_TouchFingerEvent* f) {
    return (u64)f->fingerID | (f->touchID == SDL_PEN_TOUCHID ? 1ull << 63 : 0);
}
static u64 g_menu_pointer_finger; /* the finger that drives the engine menu's pointer, 0 when none */
/* The menu of this run: the engine menu while the Dear ImGui windows run, else none. */
static int engine_choice(void) { return engine_menu_choice(imgui_input_running()); }
/* One line, once per run: an opener found no menu because the engine menu's windows did not start. */
static void menu_unavailable(void) {
    LOG_LIMIT(1, "engine menu: not available, the ImGui windows did not start\n");
}
/* Opens or closes the engine menu, with the releases that a menu takes. */
static void game_menu_toggle(void) {
    if (engine_choice() != ENGINE_MENU_ENGINE) {
        menu_unavailable();
        return;
    }
    int was = engine_menu_active();
    engine_menu_toggle();
    if (!was) g_menu_pointer_finger = 0; /* a new open starts with no finger */
    vpad_release();
    keys_release_all();
    keycap_cancel();
}
/* the menu of the run closed on the frontend's thread: a load from the Game page calls this first */
void overlay_menu_close(void) {
    if (!engine_menu_active()) return;
    engine_menu_close();
    vpad_release();
    keys_release_all();
    keycap_cancel();
}
/* One finger on the engine menu's pointer: the first finger drives it as the mouse's left button does. */
static void menu_pointer_event(const SDL_Event* e) {
    int w, h, phase;
    EngineMenuPointer p;
    backend_window_size(&w, &h);
    switch (e->type) {
        case SDL_EVENT_FINGER_DOWN: phase = ENGINE_MENU_FINGER_DOWN; break;
        case SDL_EVENT_FINGER_MOTION: phase = ENGINE_MENU_FINGER_MOTION; break;
        case SDL_EVENT_FINGER_UP: phase = ENGINE_MENU_FINGER_UP; break;
        default: phase = ENGINE_MENU_FINGER_CANCELED; break;
    }
    p = engine_menu_pointer(phase, finger_id(&e->tfinger), e->tfinger.x, e->tfinger.y, w, h, &g_menu_pointer_finger);
    if (p.action == ENGINE_MENU_POINTER_IGNORED) return;
    ImguiEvent pos = {.type = IMGUI_EV_MOUSE_POS, .x = p.x, .y = p.y};
    imgui_input_push(&pos);
    if (p.action == ENGINE_MENU_POINTER_PRESS || p.action == ENGINE_MENU_POINTER_RELEASE) {
        ImguiEvent btn = {.type = IMGUI_EV_MOUSE_BUTTON, .button = SDL_BUTTON_LEFT,
                          .down = p.action == ENGINE_MENU_POINTER_PRESS};
        imgui_input_push(&btn);
    }
}
static int menu_event(const SDL_Event* e) {
    int choice = engine_choice();
    int mode = input_mode_current();
    /* F2 is an engine hotkey, so it opens and closes the menu in both modes; the back key is a key, the pad's Guide a
       gamepad's input */
    int open_key = e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && e->key.key == SDLK_AC_BACK &&
                   input_mode_accept(mode, INPUT_CLASS_KEY);
    int open_f2 = e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && e->key.key == SDLK_F2 &&
                  input_mode_accept(mode, INPUT_CLASS_HOTKEY);
    int open_pad = e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && e->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE &&
                   input_mode_accept(mode, INPUT_CLASS_GAMEPAD);
    if (open_key || open_f2 || open_pad) {
        if (choice == ENGINE_MENU_ENGINE) {
            if (vpad_editing())
                vpad_edit(0);
            else
                game_menu_toggle();
            return 1;
        }
        menu_unavailable();
        return 0;
    }
    if (vpad_editing() && e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_ESCAPE) {
        vpad_edit(0);
        return 1;
    }
    if (!engine_menu_active() && overlay_keyboard_shown()) {
        /* the box has the input while it shows; the ImGui dialog gets the gamepad and the fingers when it runs */
        if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e->type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
            /* a button's start is the mode's, its end always passes */
            if (overlay_windows_run() &&
                (e->type == SDL_EVENT_GAMEPAD_BUTTON_UP || input_mode_accept(mode, INPUT_CLASS_GAMEPAD)))
                engine_keyboard_gamepad_button(e->gbutton.button, e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
            return 1;
        }
        if (e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
            /* a stick back to center is an end: it always passes */
            if (overlay_windows_run() && (e->gaxis.value == 0 || input_mode_accept(mode, INPUT_CLASS_GAMEPAD)))
                engine_keyboard_gamepad_axis(e->gaxis.axis, (int)e->gaxis.value);
            return 1;
        }
        if (e->type == SDL_EVENT_FINGER_DOWN || e->type == SDL_EVENT_FINGER_MOTION ||
            e->type == SDL_EVENT_FINGER_UP || e->type == SDL_EVENT_FINGER_CANCELED) {
            if (overlay_windows_run()) menu_pointer_event(e);
            return 1;
        }
        /* the keys, the text and the mouse are the dialog's: they must not reach the game */
        if (e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_TEXT_INPUT ||
            e->type == SDL_EVENT_MOUSE_BUTTON_DOWN || e->type == SDL_EVENT_MOUSE_BUTTON_UP ||
            e->type == SDL_EVENT_MOUSE_MOTION || e->type == SDL_EVENT_MOUSE_WHEEL)
            return 1;
    }
    if (choice == ENGINE_MENU_ENGINE) {
        /* the engine menu is the only user of the input while it shows; the ImGui queue already has the keys and mouse */
        if (!engine_menu_active()) return 0;
        /* the button's and the stick's ends always pass, so a press before a mode change cannot stay down */
        if (input_mode_accept(mode, INPUT_CLASS_GAMEPAD) || e->type == SDL_EVENT_GAMEPAD_BUTTON_UP ||
            (e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION && e->gaxis.value == 0)) {
            if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e->type == SDL_EVENT_GAMEPAD_BUTTON_UP)
                engine_menu_gamepad_button(e->gbutton.button, e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
            else if (e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION)
                engine_menu_gamepad_axis(e->gaxis.axis, (int)e->gaxis.value);
        }
        switch (e->type) {
            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP:
            case SDL_EVENT_TEXT_INPUT:
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
            case SDL_EVENT_MOUSE_MOTION:
            case SDL_EVENT_MOUSE_WHEEL:
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            case SDL_EVENT_GAMEPAD_BUTTON_UP:
            case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            case SDL_EVENT_FINGER_DOWN:
            case SDL_EVENT_FINGER_MOTION:
            case SDL_EVENT_FINGER_UP:
            case SDL_EVENT_FINGER_CANCELED:
                menu_pointer_event(e);
                return 1;
            default: break;
        }
        return 0;
    }
    return 0;
}
static int overlay_event(const SDL_Event* e) {
    int taken;
    ui_lock();
    taken = menu_event(e);
    ui_unlock();
    return taken;
}

/* the picture the renderer shows, in the window's pixels: where a finger lands on the game's touch screen */
static void touch_window(int picture[4]) {
    int x, y, w, h;
    backend_window_safe(&x, &y, &w, &h);
    touch_picture(x, y, w, h, picture);
}
/* a finger on an on-screen control is the controls', the others the game's touch screen's */
static void touch_finger(const SDL_Event* e) {
    int w, h, picture[4], safe[4], taken = 0;
    float px, py;
    backend_window_size(&w, &h);
    px = e->tfinger.x * (float)w;
    py = e->tfinger.y * (float)h;
    backend_window_safe(&safe[0], &safe[1], &safe[2], &safe[3]);
    ui_lock();
    if (e->type == SDL_EVENT_FINGER_DOWN)
        taken = vpad_down(finger_id(&e->tfinger), px, py, safe);
    else if (e->type == SDL_EVENT_FINGER_MOTION)
        vpad_move(finger_id(&e->tfinger), px, py, safe);
    else
        vpad_up(finger_id(&e->tfinger));
    ui_unlock();
    if (taken || !g_settings.touch_screen) return;
    touch_window(picture);
    touch_set(e->type == SDL_EVENT_FINGER_DOWN     ? TOUCH_DOWN
              : e->type == SDL_EVENT_FINGER_MOTION ? TOUCH_MOVE
                                                   : TOUCH_UP,
              finger_id(&e->tfinger), picture, px, py);
}
/* The mouse look. While the mouse is the input in use it is captured: its motion drives the right stick, its left
   button is ZR and its right button ZL. A controller's input makes the controller the input in use, and the mouse is
   the touch screen again. The game reads no mouse of its own (nn::hid::GetMouseState has no caller in Arceus). */
#define MOUSE_ZL          (1ull << 8)
#define MOUSE_ZR          (1ull << 9)
#define MOUSE_MIN_DT      0.004  /* s: a shorter poll does not make a speed spike */
#define MOUSE_SMOOTH      0.35   /* the share of the last speed kept, against the bursts of the mouse's reports */
#define MOUSE_STOP        0.005  /* a deflection below it is none */
#define MOUSE_SENS_UNIT   10000.0 /* sensitivity 10: full deflection at 1000 pixels a second */
#define PAD_AXIS_SWITCH   16000  /* the stick travel (of 32767) that makes the controller the input in use */
static int g_use_mouse, g_mouse_captured, g_alt_held;
static u64 g_mouse_buttons, g_mouse_poll_ns;
static float g_mouse_dx, g_mouse_dy;
static double g_mouse_vx, g_mouse_vy;
/* a change of the resolved mode: let go of everything that the old mode held */
static void input_mode_release_all(void) {
    keys_release_all();
    g_mouse_buttons = 0;
    imgui_sdl_release_all();
}

/* The native mouse look (mouse_native_address): the game's code patch (recomp/patches/native-mouse-look.pchtxt) takes the
   64 bit word at that guest address (8 aligned), a float of yaw in radians and then a float of the camera's pitch
   arc, and clears it. The motion is added here as it arrives. */
#define MOUSE_NATIVE_CAP  0.5f   /* what may wait for the game: a game that does not take it gets no jump later */
#define MOUSE_NATIVE_UNIT 1e-6f  /* the settings are in millionths */
static void mouse_native_motion(float dx, float dy) {
    u64* word = (u64*)(g_mem + (u32)g_settings.mouse_native_address);
    float add[2] = {-dx * (float)g_settings.mouse_native_yaw * MOUSE_NATIVE_UNIT * (g_settings.mouse_invert_x ? -1.0f : 1.0f),
                    dy * (float)g_settings.mouse_native_pitch * MOUSE_NATIVE_UNIT * (g_settings.mouse_invert_y ? -1.0f : 1.0f)};
    u64 old = __atomic_load_n(word, __ATOMIC_RELAXED), next;
    do {
        float cur[2];
        int axis;
        memcpy(cur, &old, sizeof cur);
        for (axis = 0; axis < 2; ++axis)
            if (fabsf(cur[axis]) < MOUSE_NATIVE_CAP || cur[axis] * add[axis] < 0) cur[axis] += add[axis];
        memcpy(&next, cur, sizeof next);
    } while (!__atomic_compare_exchange_n(word, &old, next, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
}
/* a real mouse event while captured: taken here, 1; else 0 and the touch screen has it */
static int mouse_look_event(const SDL_Event* e) {
    if (e->type == SDL_EVENT_MOUSE_MOTION ? e->motion.which == SDL_TOUCH_MOUSEID : e->button.which == SDL_TOUCH_MOUSEID)
        return 0;
    if (g_settings.mouse_look) g_use_mouse = 1;
    if (!g_mouse_captured) return 0;
    if (e->type == SDL_EVENT_MOUSE_MOTION) {
        if (g_settings.mouse_native_address)
            mouse_native_motion(e->motion.xrel, e->motion.yrel);
        else {
            g_mouse_dx += e->motion.xrel;
            g_mouse_dy += e->motion.yrel;
        }
    } else {
        u64 bit = e->button.button == SDL_BUTTON_LEFT ? MOUSE_ZR : e->button.button == SDL_BUTTON_RIGHT ? MOUSE_ZL : 0;
        if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN)
            g_mouse_buttons |= bit;
        else
            g_mouse_buttons &= ~bit;
    }
    return 1;
}
/* a controller button or stick travel: the controller is the input in use */
static void mouse_pad_input(const SDL_Event* e) {
    if (e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION && abs(e->gaxis.value) < PAD_AXIS_SWITCH) return;
    g_use_mouse = 0;
}
/* the Controller mode hides the pointer, and shows it while Alt is held or in a menu with no gamepad player slot; else
   captured while the mouse look is on, the mouse is in use, the window has the focus, no menu is open and Alt is up */
static void mouse_capture_update(int menu_shown) {
    int want = input_mode_accept(input_mode_current(), INPUT_CLASS_GAMEPAD)
                   ? !g_opt_headless && !g_alt_held && !(menu_shown && !input_mode_pad_connected())
                   : g_settings.mouse_look && g_use_mouse && !g_opt_headless && !menu_shown && !g_alt_held &&
                         (SDL_GetWindowFlags(g_win) & SDL_WINDOW_INPUT_FOCUS);
    if (want == g_mouse_captured) return;
    g_mouse_captured = want;
    SDL_SetWindowRelativeMouseMode(g_win, want != 0);
    g_mouse_buttons = 0;
    g_mouse_dx = g_mouse_dy = 0;
    g_mouse_vx = g_mouse_vy = 0;
    g_mouse_poll_ns = SDL_GetTicksNS();
    if (want) touch_set(TOUCH_UP, SNX_TOUCH_MOUSE, NULL, 0, 0); /* a click that began as a finger ends here */
}
/* the right stick from the motion since the last poll: a speed, smoothed, shaped by the curve, and moved past the
   dead zone of the game so that a slow motion still turns the camera */
static void mouse_stick(i32* x, i32* y) {
    u64 now = SDL_GetTicksNS();
    double dt = (double)(now - g_mouse_poll_ns) / 1e9, sens = g_settings.mouse_sensitivity / MOUSE_SENS_UNIT;
    double dx, dy, m, out, top, floor_ = g_settings.mouse_dead_zone_offset / 100.0;
    g_mouse_poll_ns = now;
    *x = *y = 0;
    if (!g_mouse_captured) return;
    if (dt < MOUSE_MIN_DT) dt = MOUSE_MIN_DT;
    g_mouse_vx = g_mouse_vx * MOUSE_SMOOTH + (g_mouse_dx / dt) * (1.0 - MOUSE_SMOOTH);
    g_mouse_vy = g_mouse_vy * MOUSE_SMOOTH + (g_mouse_dy / dt) * (1.0 - MOUSE_SMOOTH);
    g_mouse_dx = g_mouse_dy = 0;
    dx = g_mouse_vx * sens;
    dy = -g_mouse_vy * sens * (g_settings.mouse_vertical_sensitivity / 100.0) * (g_settings.mouse_invert_y ? -1.0 : 1.0);
    m = sqrt(dx * dx + dy * dy);
    if (m < MOUSE_STOP) {
        g_mouse_vx = g_mouse_vy = 0;
        return;
    }
    top = g_settings.mouse_overdrive / 100.0;
    out = pow(m > top ? top : m, g_settings.mouse_curve / 100.0);
    out = floor_ + (1.0 - floor_) * out;
    *x = (i32)(dx / m * out * 32767.0);
    *y = (i32)(dy / m * out * 32767.0);
}

/* the mouse's left button as one more finger: on the on-screen controls when they are on, and on the touch screen
   when the touch option asks for it; positions come in window points */
static void touch_mouse(const SDL_Event* e) {
    int picture[4], safe[4], taken = 0;
    float d = SDL_GetWindowPixelDensity(g_win);
    backend_window_safe(&safe[0], &safe[1], &safe[2], &safe[3]);
    if (e->type == SDL_EVENT_MOUSE_MOTION) {
        if (e->motion.which == SDL_TOUCH_MOUSEID) return;
        ui_lock();
        vpad_move(SNX_TOUCH_MOUSE, e->motion.x * d, e->motion.y * d, safe);
        ui_unlock();
        touch_window(picture);
        if (g_settings.touch_screen == 2 && (e->motion.state & SDL_BUTTON_LMASK))
            touch_set(TOUCH_MOVE, SNX_TOUCH_MOUSE, picture, e->motion.x * d, e->motion.y * d);
    } else if (e->button.which != SDL_TOUCH_MOUSEID && e->button.button == SDL_BUTTON_LEFT) {
        ui_lock();
        if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN)
            taken = vpad_down(SNX_TOUCH_MOUSE, e->button.x * d, e->button.y * d, safe);
        else
            taken = vpad_up(SNX_TOUCH_MOUSE);
        ui_unlock();
        if (taken || g_settings.touch_screen != 2) return;
        touch_window(picture);
        touch_set(e->type == SDL_EVENT_MOUSE_BUTTON_DOWN ? TOUCH_DOWN : TOUCH_UP, SNX_TOUCH_MOUSE, picture,
                  e->button.x * d, e->button.y * d);
    }
}
/* the keys that skip: the letters, digits, Return, Backspace, Tab, Space and the punctuation after them, the arrows
   and the keypad. Not Esc, which quits, the function keys (the runtime's own: F2 opens the menu), Home and the keys
   around it, the lock and modifier keys, media keys or a back key; nor a key with Ctrl, Alt or the system key, the
   desktop's shortcuts (the system key alone skipped one run) */
static int press_key(const SDL_KeyboardEvent* k) {
    SDL_Scancode c = k->scancode;
    return !k->repeat && !(k->mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) &&
           ((c >= SDL_SCANCODE_A && c <= SDL_SCANCODE_SLASH && c != SDL_SCANCODE_ESCAPE) ||
            c == SDL_SCANCODE_NONUSBACKSLASH || /* the ISO layouts' key beside left shift */
            c == SDL_SCANCODE_INTERNATIONAL1 || c == SDL_SCANCODE_INTERNATIONAL3 || /* JIS's Ro and Yen */
            (c >= SDL_SCANCODE_RIGHT && c <= SDL_SCANCODE_UP) ||
            (c >= SDL_SCANCODE_KP_DIVIDE && c <= SDL_SCANCODE_KP_PERIOD));
}
/* a pad's slot in g_press, by its id: a free one taken for one not seen yet (NULL when none is) */
static u32* press_pad(SDL_JoystickID id) {
    int i, free_at = -1;
    for (i = 0; i < SNX_GAMEPADS; ++i) {
        if (g_press.pad[i].id == id) return &g_press.pad[i].held;
        if (!g_press.pad[i].id && free_at < 0) free_at = i;
    }
    if (free_at < 0) return NULL;
    g_press.pad[free_at].id = id;
    g_press.pad[free_at].held = 0;
    return &g_press.pad[free_at].held;
}
/* What a pad holds as SDL knows it, which doesn't press until let go: from nothing for a pad just opened
   (gamepad_open), else added to what was followed. SDL starts an opened pad at nothing and sends what it holds as
   presses with the pad's first report. What SDL knows is taken when the screen begins to listen and when gamepad_close
   opens a waiting pad (press_pads_held), so a report that came before then doesn't press. One that comes after does:
   no event tells a pad's first report from a press */
static void press_pad_held(SDL_JoystickID id, int opened) {
    SDL_Gamepad* pad = SDL_GetGamepadFromID(id);
    u32* held = pad ? press_pad(id) : NULL;
    if (!held) return;
    if (opened) *held = 0;
    for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && b < 30; ++b)
        if (SDL_GetGamepadButton(pad, (SDL_GamepadButton)b)) *held |= 1u << b;
    if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) >= SNX_PAD_TRIGGER) *held |= 1u << 30;
    if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) >= SNX_PAD_TRIGGER) *held |= 1u << 31;
}
/* every open pad's (gamepad_close opens a waiting one in a freed slot without an event of its own) */
static void press_pads_held(void) {
    int n = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&n);
    for (int i = 0; ids && i < n; i++) press_pad_held(ids[i], 0);
    SDL_free(ids);
}
/* What the event is to the prepare screen's press: 1 when the screen takes it. Every pad's buttons and triggers are
   followed, listening or not, so one held from before counts only once let go. While the menu or the controls' edit
   mode is over the screen, they take what they would take over the game, and nothing presses */
static int press_event(const SDL_Event* e) {
    u32* held;
    int bit, listening = g_press.listening && !vpad_editing() && !engine_menu_active();
    switch (e->type) {
        case SDL_EVENT_GAMEPAD_REMOVED:
            for (bit = 0; bit < SNX_GAMEPADS; ++bit)
                if (g_press.pad[bit].id == e->gdevice.which) g_press.pad[bit].id = 0;
            return 0;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: {
            int was, ok = input_mode_accept(input_mode_current(), INPUT_CLASS_GAMEPAD);
            if (e->gbutton.button >= 30 || !(held = press_pad(e->gbutton.which))) return 0;
            was = (*held >> e->gbutton.button) & 1;
            if (e->type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
                *held &= ~(1u << e->gbutton.button);
                return 0;
            }
            *held |= 1u << e->gbutton.button;
            /* not Home (the guide button), which opens the menu */
            if (!ok || !listening || was || e->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) return 0;
            g_press.kind = PRESS_BUTTON;
            g_press.code = e->gbutton.button;
            return 1;
        }
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: { /* ZL and ZR, as far as the game holds them (SNX_PAD_TRIGGER) */
            int over = e->gaxis.value >= SNX_PAD_TRIGGER;
            int ok = input_mode_accept(input_mode_current(), INPUT_CLASS_GAMEPAD);
            if (e->gaxis.axis != SDL_GAMEPAD_AXIS_LEFT_TRIGGER && e->gaxis.axis != SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)
                return 0;
            if (!(held = press_pad(e->gaxis.which))) return 0;
            bit = e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? 30 : 31;
            if (!over) {
                *held &= ~(1u << bit);
                return 0;
            }
            if ((*held >> bit) & 1) return 0;
            *held |= 1u << bit;
            if (!ok || !listening) return 0;
            g_press.kind = PRESS_TRIGGER;
            g_press.code = bit == 30 ? 'L' : 'R';
            return 1;
        }
        case SDL_EVENT_KEY_DOWN:
            if (!input_mode_accept(input_mode_current(), INPUT_CLASS_KEY) || !listening || !press_key(&e->key))
                return 0;
            g_press.kind = PRESS_KEY;
            g_press.code = e->key.scancode;
            return 1;
        /* A finger on the screen itself presses, or a pen's tip (SDL makes it a touch of a direct device,
           SDL_PEN_TOUCHID), not a trackpad's (an indirect device), nor the mouse: the click that gives the window the
           focus arrives as one, and so does the pen's. While the screen listens every pointer is its own: the
           on-screen controls it hides (Home, Capture) take none */
        case SDL_EVENT_FINGER_DOWN:
            if (!input_mode_accept(input_mode_current(), INPUT_CLASS_FINGER) || !listening) return 0;
            if (!g_press.finger && SDL_GetTouchDeviceType(e->tfinger.touchID) == SDL_TOUCH_DEVICE_DIRECT) {
                g_press.kind = PRESS_TOUCH;
                g_press.touch = e->tfinger.touchID;
                g_press.finger = e->tfinger.fingerID;
            }
            return 1;
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            if (!input_mode_accept(input_mode_current(), INPUT_CLASS_FINGER)) return 0;
            if (g_press.finger && e->tfinger.fingerID == g_press.finger && e->tfinger.touchID == g_press.touch) {
                if (e->type != SDL_EVENT_FINGER_MOTION) g_press.finger = 0;
                return 1;
            }
            /* a lift goes on, so a finger that went down before the screen listened doesn't stay down in the game
               (touch_up and vpad_up pass over one they don't know) */
            return listening && e->type == SDL_EVENT_FINGER_MOTION;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_WHEEL:
            return input_mode_accept(input_mode_current(), INPUT_CLASS_MOUSE) && listening;
    }
    return 0;
}
/* The keyboard's box answer goes to am once no lock of the UI's is held, as am shows the box under its own. The
   dialog's text input is the ImGui window's (imgui_sdl.c) */
static void keyboard_sync(void) {
    char text[OVERLAY_KB_TEXT];
    u32 ticket = 0;
    int answer;
    ui_lock();
    answer = overlay_keyboard_take(&ticket, text, sizeof text);
    ui_unlock();
    if (answer >= 0) am_keyboard_answered(ticket, answer, text);
}
/* the picture's pixels for each point of the window: the windows work in pixels, SDL's mouse in points */
static float imgui_density(void) {
    float d = SDL_GetWindowPixelDensity(g_win);
    return d > 0 ? d : 1.0f;
}
/* the physical state of Alt, before the windows can take the event: a window that took the press must not leave the
   mouse look to grab the cursor again */
static void alt_track(const SDL_Event* e) {
    if (e->type != SDL_EVENT_KEY_DOWN && e->type != SDL_EVENT_KEY_UP) return;
    if (e->key.key == SDLK_LALT || e->key.key == SDLK_RALT) g_alt_held = e->type == SDL_EVENT_KEY_DOWN;
}
void video_poll(void) {
    SDL_Event e;
    char* left = __atomic_load_n(&g_fatal_left, __ATOMIC_ACQUIRE);
    if (left) { /* another thread's fatal error, left for this thread to show */
        __atomic_store_n(&g_fatal_taken, 1, __ATOMIC_RELEASE);
        if (!fatal_screen(left)) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, SNX_PROGRAM_NAME, left, g_win);
        plat_exit_now(SNX_EXIT_CRASH);
    }
    /* the menu, or the keyboard's box, had the controls when this poll began: the press that closes it (B, or A that
       gives the box's line) is in this poll's state */
    int menu_had = vpad_editing() || overlay_keyboard_shown() || engine_menu_active();
    window_changes_apply();
    /* the window's change and an .ini reload both set g_settings.input_mode: resolve it again when it changed, before
       the first gate of this poll */
    if (g_settings.input_mode != g_input_mode_setting) input_mode_refresh();
    overlay_actions_apply();
    while (!g_opt_headless && SDL_PollEvent(&e)) {
        alt_track(&e);
        /* SDL3 puts the clipboard on the main thread: read a Ctrl+V of the software keyboard's ImGui dialog here and
           give it to the dialog as text, so the paste follows the same insert rule as the typed text */
        if (input_mode_menu_accept(input_mode_current(), INPUT_CLASS_KEY, input_mode_pad_connected()) &&
            e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_V &&
            (e.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) && !engine_menu_active() &&
            overlay_keyboard_shown() && overlay_windows_run()) {
            char* paste = SDL_GetClipboardText();
            if (paste != NULL) {
                imgui_input_push_text(paste);
                SDL_free(paste);
            }
        }
        if (keycap_event(&e)) continue; /* a key capture is the user's explicit action: it works in both modes */
        if (imgui_sdl_event(&e, imgui_density(), g_mouse_captured,
                            engine_menu_active() || overlay_keyboard_shown() || !prepare_screen_shown(),
                            engine_menu_active(), overlay_keyboard_shown() && overlay_windows_run()))
            continue;
        if (press_event(&e)) continue;
        if (overlay_event(&e)) continue;
        switch (e.type) {
            case SDL_EVENT_QUIT: g_quit = 1; break;
            case SDL_EVENT_WINDOW_MINIMIZED:
            case SDL_EVENT_WINDOW_OCCLUDED: __atomic_store_n(&g_minimized, 1, __ATOMIC_RELEASE); break;
            case SDL_EVENT_WINDOW_RESTORED:
            case SDL_EVENT_WINDOW_MAXIMIZED:
            case SDL_EVENT_WINDOW_EXPOSED:
            case SDL_EVENT_WINDOW_SHOWN: __atomic_store_n(&g_minimized, 0, __ATOMIC_RELEASE); break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                if (e.window.windowID == SDL_GetWindowID(g_win)) wsize_set(e.window.data1, e.window.data2);
                wsafe_set();
                break;
            case SDL_EVENT_WINDOW_SAFE_AREA_CHANGED: wsafe_set(); break;
            case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
                overlay_set_display_scale(SDL_GetWindowDisplayScale(g_win));
                break;
            case SDL_EVENT_FINGER_DOWN:
            case SDL_EVENT_FINGER_MOTION:
            case SDL_EVENT_FINGER_UP:
            case SDL_EVENT_FINGER_CANCELED: touch_finger(&e); break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
            case SDL_EVENT_MOUSE_MOTION:
                if (input_mode_accept(input_mode_current(), INPUT_CLASS_MOUSE) && !mouse_look_event(&e)) touch_mouse(&e);
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            case SDL_EVENT_GAMEPAD_AXIS_MOTION:
                if (input_mode_accept(input_mode_current(), INPUT_CLASS_GAMEPAD)) mouse_pad_input(&e);
                break;
            case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
                g_fullscreen = 1;
                wsafe_set();
                break;
            case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
                g_fullscreen = 0;
                wsafe_set();
                break;
            case SDL_EVENT_KEY_DOWN: {
                int key_ok = input_mode_accept(input_mode_current(), INPUT_CLASS_KEY);
                if (key_ok && keymap(e.key.scancode) && g_settings.mouse_look) g_use_mouse = 1;
                if (e.key.key == SDLK_ESCAPE) { /* a fresh press: the repeats of the Esc that closed the menu don't */
                    if (!e.key.repeat) g_quit = 1;
                    break;
                }
                if (e.key.key == SDLK_RETURN && (e.key.mod & SDL_KMOD_ALT)) {
                    if (!e.key.repeat) set_fullscreen(!g_fullscreen);
                    break;
                }
                /* not with Ctrl, Alt or the system key: Alt+F4 also arrives as F4 on Windows */
                if (!e.key.repeat && !(e.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) hotkey(e.key.key);
                /* a repeat doesn't press again: a key held as the menu closed (which cleared keys_held) stays from
                   the game until it is let go */
                if (key_ok && !e.key.repeat) {
                    g_key_bits[e.key.scancode] = keymap(e.key.scancode);
                    keys_held |= g_key_bits[e.key.scancode];
                }
                break;
            }
            case SDL_EVENT_KEY_UP:
                keys_held &= ~g_key_bits[e.key.scancode];
                g_key_bits[e.key.scancode] = 0;
                for (int k = 0; k < SDL_SCANCODE_COUNT; ++k) keys_held |= g_key_bits[k]; /* a button another key holds */
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                keys_release_all();
                keycap_cancel();
                g_alt_held = 0;
                ui_lock();
                vpad_release();
                ui_unlock();
                /* SDL leaves a held mouse button to the system's implicit grab, whose release may go to the window
                   that took the focus: the game's touch from the mouse lifts now (a later release finds it up) */
                touch_set(TOUCH_UP, SNX_TOUCH_MOUSE, NULL, 0, 0);
                break;
            case SDL_EVENT_JOYSTICK_ADDED:
                gamepad_detect(e.jdevice.which);
                input_mode_pads_changed();
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
                gamepad_open(e.gdevice.which);
                input_mode_pads_changed();
                press_pad_held(e.gdevice.which, 1);
                break;
            case SDL_EVENT_GAMEPAD_REMOVED:
                keycap_pad_remove(e.gdevice.which);
                gamepad_close(e.gdevice.which);
                input_mode_pads_changed();
                press_pads_held();
                break;
        }
    }
    /* the scripted presses act like keys, stick keys included. Bits 16..23 (the stick directions as buttons) can be
       scripted too, but the stick keys (40..47) are no npad buttons */
    static u64 script_was; /* the scripted buttons of the last poll: a Home press opens or closes the menu */
    if (!g_opt_headless) {
        imgui_sdl_text_input(g_win, imgui_density());
        mouse_capture_update(vpad_editing() || overlay_keyboard_shown() || engine_menu_active() ||
                             imgui_input_wants().release);
    }
    int mode = input_mode_current();
    int key_ok = input_mode_accept(mode, INPUT_CLASS_KEY);
    int mouse_ok = input_mode_accept(mode, INPUT_CLASS_MOUSE);
    int pad_ok = input_mode_accept(mode, INPUT_CLASS_GAMEPAD);
    u64 s = unattended_buttons(), k = (key_ok ? keys_held : 0) | s | (mouse_ok ? g_mouse_buttons : 0);
    if (s & ~script_was & SNX_SCRIPT_HOME) {
        ui_lock();
        game_menu_toggle();
        ui_unlock();
    }
    script_was = s;
    u64 nonpad = (k & 0xFFFFull) | (s & 0xFF0000ull), b;
    i32 st[4], pad[4], pad0[4];
    u64 pb;
    input_key_sticks(k, st);
    i32 lx = st[0], ly = st[1], rx = st[2], ry = st[3];
    pm_lock(&g_host.hid.input_lock);
    touch_lift();
    /* Each SDL slot is one guest Npad. Keyboard, scripted and on-screen input also drive No1. */
    static u32 previous_ids[SNX_GAMEPADS];
    pad0[0] = pad0[1] = pad0[2] = pad0[3] = 0;
    for (int i = 0; i < SNX_GAMEPADS; i++) {
        PadState* player = i ? &g_hle.hid.pad_extra[i - 1] : &g_hle.hid.pad1;
        u64 one_buttons;
        i32 one_sticks[4];
        u32 id = gamepad_slot_id(i);
        int connected = id != 0;
        /* A disconnect and replacement can happen in one poll. Do not send the old player's rumble to the new pad. */
        if (previous_ids[i] != id) {
            __atomic_store_n(&player->rumble[0], 0, __ATOMIC_RELAXED);
            __atomic_store_n(&player->rumble[1], 0, __ATOMIC_RELAXED);
            if (i)
                g_menu_held_extra[i - 1] = 0;
            else
                g_menu_held_pad0 = 0;
            previous_ids[i] = id;
        }
        gamepad_state_slot(i, &one_buttons, one_sticks);
        if (!pad_ok) { /* the Keyboard and mouse mode: the pad has no effect on the game */
            one_buttons = 0;
            one_sticks[0] = one_sticks[1] = one_sticks[2] = one_sticks[3] = 0;
        }
        gamepad_rumble_slot(i, __atomic_load_n(&player->rumble[0], __ATOMIC_RELAXED),
                            __atomic_load_n(&player->rumble[1], __ATOMIC_RELAXED));
        /* each player as its settings say: seen or not, and the kind of controller the game sees */
        __atomic_store_n(&player->connected, (connected && gamepad_player_seen(i)) || i == 0, __ATOMIC_RELAXED);
        __atomic_store_n(&player->kind,
                         gamepad_player_kind(i, connected ? gamepad_kind(gamepad_slot_type(i)) : SNX_PAD_FULL_KEY),
                         __ATOMIC_RELAXED);
        player->source_id = id;
        player->buttons = one_buttons;
        player->lx = one_sticks[0];
        player->ly = one_sticks[1];
        player->rx = one_sticks[2];
        player->ry = one_sticks[3];
        gamepad_motion(i, player->motion);
        if (!pad_ok) memset(player->motion, 0, sizeof player->motion);
        if (i == 0) memcpy(pad0, one_sticks, sizeof pad0);
    }
    gamepad_state(&pb, pad); /* the combined state drives the menu and its held-control display */
    if (!pad_ok) {           /* the Keyboard and mouse mode: no pad drives the game's menu */
        pb = 0;
        pad[0] = pad[1] = pad[2] = pad[3] = 0;
    }
    /* a waiting gamepad capture takes the pad: neither the menu nor the game sees it from the poll */
    const int capture_pad = keycap_pad_hold();
    if (capture_pad) {
        pb = 0;
        pad[0] = pad[1] = pad[2] = pad[3] = 0;
    }
    if (!lx && !ly) {
        lx = pad0[0];
        ly = pad0[1];
    }
    if (!rx && !ry) {
        rx = pad0[2];
        ry = pad0[3];
    }
    int mouse_used = 0;
    if (mouse_ok) {
        i32 mx, my;
        mouse_stick(&mx, &my);
        mouse_used = mx || my;
        if (mouse_used) {
            rx = mx;
            ry = my;
        }
    }
    { /* the on-screen controls, as one more pad: their sticks over the others' while held */
        u64 vb;
        i32 vs[4];
        unsigned acts;
        ui_lock();
        vpad_state(&vb, vs);
        acts = vpad_actions();
        if (acts & SNX_VPAD_DO_MENU) game_menu_toggle();
        ui_unlock();
        nonpad |= vb;
        if (vs[0] || vs[1]) {
            lx = vs[0];
            ly = vs[1];
        }
        if (vs[2] || vs[3]) {
            rx = vs[2];
            ry = vs[3];
        }
        if (acts & SNX_VPAD_DO_SHOT) g_shot_req = 1;
        if ((acts & SNX_VPAD_DO_BUZZ) && g_buzzer) SDL_PlayHapticRumble(g_buzzer, 0.5f, 15);
    }
    input_stick_clamp(&lx, &ly);
    if (!mouse_used) input_stick_clamp(&rx, &ry); /* the mouse look may go past the range (mouse_overdrive) */
    if (g_press.listening) { /* the loading screen's: a pad's buttons held then reach the game only once let go */
        g_menu_held_pad0 |= g_hle.hid.pad1.buttons;
        for (int i = 0; i < SNX_GAMEPADS - 1; i++) g_menu_held_extra[i] |= g_hle.hid.pad_extra[i].buttons;
    }
    /* the game's menu, the controls' edit mode, the keyboard's box or the engine menu has them */
    if (menu_had || vpad_editing() || overlay_keyboard_shown() || engine_menu_active()) {
        g_menu_held = nonpad;
        g_menu_held_pad0 = g_hle.hid.pad1.buttons;
        b = 0;
        lx = ly = rx = ry = 0;
        g_hle.hid.touch.down = 0;
        for (int i = 0; i < SNX_GAMEPADS - 1; i++) {
            g_menu_held_extra[i] = g_hle.hid.pad_extra[i].buttons;
            g_hle.hid.pad_extra[i].buttons = 0;
            g_hle.hid.pad_extra[i].lx = g_hle.hid.pad_extra[i].ly = 0;
            g_hle.hid.pad_extra[i].rx = g_hle.hid.pad_extra[i].ry = 0;
            memset(g_hle.hid.pad_extra[i].motion, 0, sizeof g_hle.hid.pad_extra[i].motion);
        }
        memset(g_hle.hid.pad1.motion, 0, sizeof g_hle.hid.pad1.motion);
    } else {
        g_menu_held &= nonpad;
        g_menu_held_pad0 &= g_hle.hid.pad1.buttons;
        b = (nonpad & ~g_menu_held) | (g_hle.hid.pad1.buttons & ~g_menu_held_pad0);
        for (int i = 0; i < SNX_GAMEPADS - 1; i++) {
            g_menu_held_extra[i] &= g_hle.hid.pad_extra[i].buttons;
            g_hle.hid.pad_extra[i].buttons &= ~g_menu_held_extra[i];
        }
    }
    if (capture_pad) {
        /* the pad is the capture's until it ends, and its held buttons stay out until let go */
        b = 0;
        lx = ly = rx = ry = 0;
    }
    g_hle.hid.pad1.buttons = b;
    g_hle.hid.pad1.lx = lx;
    g_hle.hid.pad1.ly = ly;
    g_hle.hid.pad1.rx = rx;
    g_hle.hid.pad1.ry = ry;
    {
        i32 shown[4] = {lx, ly, rx, ry};
        ui_lock();
        vpad_showcase_input(b, shown);
        ui_unlock();
    }
    pm_unlock(&g_host.hid.input_lock);
    keyboard_sync();
}

char* backend_launcher_folder(void) {
    return snx_strdup(g_exedir[0] ? g_exedir : ".");
}
const char* backend_pressed(void) {
    if (g_opt_headless) return NULL; /* no window, and SDL isn't started for one */
    if (!g_press.listening) press_pads_held();
    g_press.listening = 1;
    switch (g_press.kind) {
        case PRESS_KEY:
            snprintf(g_press.said, sizeof g_press.said, "the key %s",
                     SDL_GetKeyName(SDL_GetKeyFromScancode((SDL_Scancode)g_press.code, SDL_KMOD_NONE, false)));
            break;
        case PRESS_TOUCH: snprintf(g_press.said, sizeof g_press.said, "a touch"); break;
        case PRESS_BUTTON: {
            const char* name = SDL_GetGamepadStringForButton((SDL_GamepadButton)g_press.code);
            snprintf(g_press.said, sizeof g_press.said, "a gamepad's button %s", name ? name : "?");
            break;
        }
        case PRESS_TRIGGER: snprintf(g_press.said, sizeof g_press.said, "a gamepad's Z%c", (char)g_press.code); break;
        default: return NULL;
    }
    g_press.kind = PRESS_NONE;
    return g_press.said;
}
void frontend_frame(void) {
    char p[1200];
    int full = log_full_take();
    g_press.listening = 0; /* the game's first thread runs: its presses are its own */
    g_press.kind = PRESS_NONE;
    if (full) { /* the log's first cut (plat.c), said over the game once */
        snprintf(p, sizeof p, "Log full at %d MiB: older lines cut (Debug > Log size limit)", full);
        ui_lock();
        overlay_toast(p, plat_ns());
        ui_unlock();
    }
    /* the controls and the menu stay on the window while the game shows nothing new, and so does its last frame while
       it is paused */
    if (g_renderer->refresh &&
        (overlay_keyboard_shown() || vpad_shown() || engine_menu_active() || game_paused() ||
         overlay_toasting(plat_ns()) || __atomic_load_n(&g_settings.showcase, __ATOMIC_RELAXED) ||
         __atomic_load_n(&g_settings.stats, __ATOMIC_RELAXED) || imgui_input_refresh_wanted()))
        g_renderer->refresh();
    if (g_shot_req) {
        g_shot_req = 0;
        time_t now = time(NULL);
        struct tm t;
#ifdef _WIN32
        localtime_s(&t, &now);
#else
        localtime_r(&now, &t);
#endif
        snprintf(p, sizeof p, "%scaptures", g_exedir);
        plat_mkdir(p);
        snprintf(p, sizeof p, "%scaptures/screenshot_%04d%02d%02d_%02d%02d%02d", g_exedir, t.tm_year + 1900,
                 t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
        g_renderer->screenshot(p);
        ui_lock();
        overlay_toast("Screenshot saved in captures", plat_ns());
        ui_unlock();
    }
    if (unattended_periodic_shot(p, sizeof p)) g_renderer->screenshot(p);
    if (unattended_done()) {
        /* the size of the image the renderer saved isn't known here: the window's would be a different one */
        unattended_exit(g_renderer->screenshot(unattended_shot()), 0, 0);
    }
}

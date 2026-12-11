// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The C2 crash page: the plain view model that fatal_screen fills, the host exception's text, and the ImGui + MD3 page
// that a second ImGui context draws on an SDL renderer (crash_screen.cpp). The C++ units take the page; the C units
// (runtime/crash.c, runtime/platform/backend/sdl3.c) take only the plain struct and the pure builders, so this header
// has no ImGui, SDL or heap.

#ifndef SNX_CRASH_VIEW_H
#define SNX_CRASH_VIEW_H
#include <stddef.h>
#include <stdio.h>

/* the fields' sizes, as the old panel's buffers (runtime/platform/backend/sdl3.c) */
#define SNX_CRASH_GAME_NAME 256
#define SNX_CRASH_MESSAGE   1400
#define SNX_CRASH_HINT      1400
#define SNX_CRASH_LOG_PATH  1400
#define SNX_CRASH_LOG_URL   3608
#define SNX_CRASH_SAID      1400

/* What the page reads: the left column's game name, and the right column's error, hint, log and what Share log or
   Copy path said. The view reads only this struct (decision 2). */
typedef struct {
    char game_name[SNX_CRASH_GAME_NAME];
    char message[SNX_CRASH_MESSAGE];
    char hint[SNX_CRASH_HINT]; /* "" for an error with no known cause: no WHAT YOU CAN DO card text */
    char log_path[SNX_CRASH_LOG_PATH];
    char log_url[SNX_CRASH_LOG_URL]; /* the log's file URI, for the LOG link */
    char said[SNX_CRASH_SAID];
    int log_is_link; /* 1 when log_url is a URI the page may open */
} SnxCrashModel;

/* pure: copy text into out, at most size - 1 bytes and a zero; a NULL text gives "" */
static inline void snx_crash_copy(char* out, size_t size, const char* text) {
    size_t n;
    if (!out || size == 0) return;
    if (!text) {
        out[0] = 0;
        return;
    }
    for (n = 0; n + 1 < size && text[n]; ++n) out[n] = text[n];
    out[n] = 0;
}

/* pure: copy text into out with the ASCII letters a-z and the Latin-1 letters U+00E0 to U+00FE (except U+00F7) upper
   cased, at most size - 1 bytes and a zero; a NULL text gives "". A multi-byte character that does not fit is not split:
   the copy stops before it. Returns the bytes written. */
static inline size_t snx_crash_upper_utf8(char* out, size_t size, const char* text) {
    const unsigned char* p = (const unsigned char*)text;
    size_t n = 0;
    if (!out || size == 0) return 0;
    out[0] = 0;
    if (!text) return 0;
    while (*p) {
        unsigned char upper[4] = {0, 0, 0, 0};
        size_t len = 1;
        size_t i;
        if (*p < 0x80) {
            upper[0] = *p >= 'a' && *p <= 'z' ? (unsigned char)(*p - 32) : *p;
        } else if (*p == 0xC3 && p[1] >= 0xA0 && p[1] <= 0xBE && p[1] != 0xB7) {
            /* U+00E0..U+00FE except U+00F7 -> U+00C0..U+00DE */
            upper[0] = 0xC3;
            upper[1] = (unsigned char)(p[1] - 0x20);
            len = 2;
        } else if (*p == 0xC3 && p[1] == 0xBF) {
            /* U+00FF (y with diaeresis) -> U+0178 */
            upper[0] = 0xC5;
            upper[1] = 0xB8;
            len = 2;
        } else {
            /* another UTF-8 character or a stray byte: copy its bytes unchanged */
            if ((*p & 0xE0) == 0xC0) len = 2;
            else if ((*p & 0xF0) == 0xE0) len = 3;
            else if ((*p & 0xF8) == 0xF0) len = 4;
            for (i = 0; i < len && p[i]; ++i) upper[i] = p[i];
            if (i < len) len = i;
        }
        if (n + len + 1 > size) break; /* no room for the whole character and the zero */
        for (i = 0; i < len; ++i) out[n + i] = (char)upper[i];
        n += len;
        out[n] = 0;
        p += len;
    }
    return n;
}

/* pure: each field from its source string; a NULL hint leaves WHAT YOU CAN DO with no text (decision 2) */
static inline void snx_crash_model_fill(SnxCrashModel* out, const char* game_name, const char* message, const char* hint,
                                        const char* log_path, const char* log_url, int log_is_link, const char* said) {
    if (!out) return;
    snx_crash_copy(out->game_name, sizeof out->game_name, game_name);
    snx_crash_copy(out->message, sizeof out->message, message);
    snx_crash_copy(out->hint, sizeof out->hint, hint);
    snx_crash_copy(out->log_path, sizeof out->log_path, log_path);
    snx_crash_copy(out->log_url, sizeof out->log_url, log_url);
    snx_crash_copy(out->said, sizeof out->said, said);
    out->log_is_link = log_is_link;
}

/* pure: the host exception's text, "The game stopped: <exception name> in the engine.", a blank line, "The log has what
   ran last:" and the log path. Writes at most size - 1 bytes, always ends with a zero inside the buffer, and cuts a
   long path at the end (decision 9). Returns the bytes written. */
static inline size_t snx_crash_host_message(char* out, size_t size, const char* exception_name, const char* log_path) {
    int w;
    if (!out || size == 0) return 0;
    w = snprintf(out, size, "The game stopped: %s in the engine.\n\nThe log has what ran last:\n%s",
                 exception_name ? exception_name : "exception", log_path ? log_path : "");
    if (w < 0) {
        out[0] = 0;
        return 0;
    }
    if ((size_t)w >= size) return size - 1;
    return (size_t)w;
}

/* pure: 1 when key does not close the crash page: a navigation key (Tab, Enter, Space, the keypad's Enter, the
   arrows) or a modifier (Shift, Ctrl, Alt and GUI on both sides). 0 for any other key, which closes the page. The
   values are SDL3's SDL_Keycode numbers, kept here so a plain C test includes this header without SDL. */
#define SNX_CRASH_SDLK_SCANCODE_MASK 0x40000000u
static inline int snx_crash_key_navigates(int key) {
    const unsigned k = (unsigned)key;
    switch (k) {
        case 9u:  /* SDLK_TAB */
        case 13u: /* SDLK_RETURN */
        case 32u: /* SDLK_SPACE */
        case SNX_CRASH_SDLK_SCANCODE_MASK | 88u: /* SDLK_KP_ENTER */
        case SNX_CRASH_SDLK_SCANCODE_MASK | 79u: /* SDLK_RIGHT */
        case SNX_CRASH_SDLK_SCANCODE_MASK | 80u: /* SDLK_LEFT */
        case SNX_CRASH_SDLK_SCANCODE_MASK | 81u: /* SDLK_DOWN */
        case SNX_CRASH_SDLK_SCANCODE_MASK | 82u: /* SDLK_UP */
            return 1;
        default: break;
    }
    return k >= (SNX_CRASH_SDLK_SCANCODE_MASK | 224u) && k <= (SNX_CRASH_SDLK_SCANCODE_MASK | 231u);
}

/* what a frame of the page asks its host to do */
enum {
    SNX_CRASH_ACTION_NONE = 0,
    SNX_CRASH_ACTION_CLOSE = 1,
    SNX_CRASH_ACTION_SHARE = 2,
    SNX_CRASH_ACTION_COPY = 4,
    SNX_CRASH_ACTION_OPEN_LOG = 8
};

struct SDL_Window;
struct SDL_Renderer;

#ifdef __cplusplus
extern "C" {
#endif

/* One page frame between ImGui::NewFrame and ImGui::Render, on the second context (current). elapsed_ms drives the
   fade-in, first_frame puts the focus on Close. Returns the SNX_CRASH_ACTION_* bits pressed. */
int snx_crash_view_draw(SnxCrashModel* model, int elapsed_ms, int first_frame, float display_scale);
/* Sets the page's fonts on the current context, as the engine context's (imgui_glue.cpp's add_fonts). 1 when the
   primary font loaded, and also when its file is absent (the ImGui built-in font stays); 0 when the file is there but
   cannot be read, so the caller makes the context again for the built-in font. */
int snx_crash_view_fonts(void);

/* Share log and Copy path, as fatal_share and fatal_copy (backend/sdl3.c): set the model's said */
typedef struct {
    void (*share)(void* user, SnxCrashModel* model);
    void (*copy)(void* user, SnxCrashModel* model);
    void* user;
} SnxCrashHandlers;

/* 1 once the crash report has shown its own message box: fatal's box then does nothing, because the heap may be what
   broke and no SDL or ImGui may run (runtime/crash.c, backend/sdl3.c) */
int snx_crash_report_boxed(void);

/* fatal_screen's second context: creates it, sets it current, makes the SDL3 and SDL renderer backends on window and
   renderer, draws the page until the player closes it, then destroys the context. 1 when it ran; 0 when the context,
   the window, the renderer or a backend could not start (the caller then uses its own fallback box). */
int snx_crash_screen_run(struct SDL_Window* window, struct SDL_Renderer* renderer, SnxCrashModel* model,
                         const SnxCrashHandlers* handlers, float display_scale);

#ifdef __cplusplus
}
#endif

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The runtime's dialogs over the game in the theme's look (src/gui, the YoRHa theme): the stopped game's panel, drawn
   by the renderer as quads (ui.h), the state of the software keyboard's box, and the toast's state, which the engine
   ImGui snackbar draws (gpu/vk/toast_view.cpp). The in-game menu is the engine menu (gpu/vk/engine_menu.h) */
#ifndef SNX_OVERLAY_H
#define SNX_OVERLAY_H
#include <stddef.h>
#include <stdint.h>
/* The C++ units that include this header (gpu/vk/imgui_glue.h) take only the toast's copy: ui.h is the C dialect's */
#ifdef __cplusplus
typedef uint64_t u64;
typedef uint32_t u32;
#else
#include "nx/runtime/platform/ui.h"
#endif

#define OVERLAY_COLS     40 /* a dialog, in cells of the 8x16 font: the narrowest */
#define OVERLAY_COLS_MAX 72 /* and the widest, as far as three quarters of the picture let it */
#define OVERLAY_ROWS     16 /* the tallest dialog's: the others are as tall as their paragraphs and items */
/* what the keyboard's box leaves to its caller: the box answered (overlay_keyboard_take) */
enum { OVERLAY_NONE, OVERLAY_KEYBOARD };

/* The engine menu's actions that the frontend's thread must do: its frame draws on the renderer's thread, where the
   game's pause and g_quit do not belong. Each press waits here, and video_poll (the frontend's thread) does it with
   the menu's other actions. Two presses of Pause are two toggles */
enum { OVERLAY_ACTION_PAUSE, OVERLAY_ACTION_EXIT };
void overlay_action_request(int action);
/* The About page's clipboard text and log folder URL, which SDL3 lets the main thread only do: its frame runs on the
   renderer's thread. overlay_about_request copies the text into the kind's buffer, under ui_lock, and video_poll does
   it. A new request replaces the old one; a text that does not fit is refused with one log line */
enum { OVERLAY_ABOUT_COPY, OVERLAY_ABOUT_OPEN };
#define OVERLAY_ABOUT_COPY_TEXT 1024 /* the clipboard text's bytes, a 0 after them */
#define OVERLAY_ABOUT_OPEN_TEXT 3608 /* the folder URL's bytes, a 0 after them */
void overlay_about_request(int kind, const char* text);
/* the menu of the run closed on the frontend's thread: a load from the Game page goes back to the game it restores */
void overlay_menu_close(void);

/* the display's own scale (SDL's: dpi / 160 on a phone), which the dialogs' letters follow; 1 until told */
void overlay_set_display_scale(float scale);
int overlay_display_percent(void); /* that scale, in percent */
/* where a dialog goes on a picture of sw x sh pixels: its corner and the whole number it is scaled by */
void overlay_place(int sw, int sh, int* x, int* y, int* scale);
/* a notification of one line for SNX_OVERLAY_TOAST_MS from now_ns: a save state saved or loaded, a screenshot taken.
   Under ui_lock */
#define SNX_OVERLAY_TOAST_MS 3000
#define SNX_OVERLAY_TOAST_TEXT (OVERLAY_COLS_MAX + 1) /* its bytes, a 0 after them */
void overlay_toast(const char* text, u64 now_ns);
int overlay_toasting(u64 now_ns); /* one shows */
/* the toast's state at one moment, for the engine ImGui snackbar (gpu/vk/toast_view.cpp): its line, whether it shows,
   and the time since it started and until it ends, both in ms (0 when it does not show) */
typedef struct {
    char text[SNX_OVERLAY_TOAST_TEXT];
    int shown;
    int since_ms, left_ms;
} SnxOverlayToastCopy;
void overlay_toast_copy(SnxOverlayToastCopy* out, u64 now_ns); /* under ui_lock */
/* the columns a dialog takes at scale on a picture sw wide: as many as three quarters of it holds, within OVERLAY_COLS
   and OVERLAY_COLS_MAX */
int overlay_cols(int sw, int scale);
/* a fatal error's panel (backend/sdl3.c): the head, the game's name, the error, what it means and what to do, cut to its
   width, then Share Log, Copy path and Close, one in focus */
typedef struct {
    float x, y, w, h;
} SnxOverlayRect;
enum { SNX_OVERLAY_ERROR_SHARE, SNX_OVERLAY_ERROR_COPY, SNX_OVERLAY_ERROR_CLOSE, SNX_OVERLAY_ERROR_ITEMS };
typedef struct {
    const char *name, *msg, *how;
    const char* log;  /* the game's log, underlined as a link; NULL for none */
    const char* said; /* what Share Log or Copy path did, over the items; NULL before either */
    int focus;        /* one of SNX_OVERLAY_ERROR_SHARE, _COPY and _CLOSE */
    /* drawn: where the log's link and each item are, empty when not shown */
    SnxOverlayRect link, items[SNX_OVERLAY_ERROR_ITEMS];
} SnxOverlayError;
#ifndef __cplusplus /* a SnxUiList is the C units' (ui.h) */
void overlay_error_draw(SnxUiList* l, int sw, int sh, SnxOverlayError* e);
#endif
/* 1 when x, y falls in r, an empty one taking nothing */
int overlay_error_hit(const SnxOverlayRect* r, float x, float y);

/* The software keyboard's box, for a game that asks the player for text (am.c, through backend_keyboard_show): the
   engine menu's ImGui dialog, with the game's header, sub and guide texts, the line the player types into, how many
   characters it holds against the game's limits, and the game's OK and Cancel. This file keeps its state and answer.
   A request without the ImGui windows is cancelled with one log line. Under ui_lock */
#define OVERLAY_KB_UNITS 1024                       /* the most UTF-16 units a line holds, as the game counts them */
#define OVERLAY_KB_TEXT  (3 * OVERLAY_KB_UNITS + 1) /* its bytes in UTF-8, a 0 after them */
typedef struct {
    char text[OVERLAY_KB_TEXT]; /* the game's initial text, UTF-8: the line starts as it, cut to max */
    /* the game's texts, UTF-8, "" for none: over the line, under it and the OK item's label */
    char header[3 * 64 + 1], sub[3 * 128 + 1], guide[3 * 256 + 1], ok[3 * 8 + 1];
    /* the line's UTF-16 units: the least it is given with, and the most (0, or past OVERLAY_KB_UNITS: that) */
    u32 min, max;
    int password; /* each character drawn as an asterisk */
    int numbers;  /* the game's number pad: a system keyboard of digits */
    u32 ticket;   /* the asker's, handed back with the answer */
} OverlayKeyboard;
/* the box for k, in place of one that shows */
void overlay_keyboard_show(const OverlayKeyboard* k);
/* the box for ticket taken away unanswered, as the game takes its keyboard away; another one stays */
void overlay_keyboard_hide(u32 ticket);
int overlay_keyboard_shown(void); /* for any thread */
/* a key on the line: OVERLAY_KEYBOARD once it answers (the box gone), else OVERLAY_NONE */
enum { OVERLAY_KEY_BACKSPACE, OVERLAY_KEY_ENTER, OVERLAY_KEY_CANCEL };
int overlay_keyboard_key(int key);
/* the answer, each taken once: 0 with the line in out (size bytes), 1 cancelled, and the ticket it is for; -1 for none */
int overlay_keyboard_take(u32* ticket, char* out, size_t size);
/* The Dear ImGui window draws the box and the line's editing (gpu/vk/imgui.c), and this file keeps the state, the
   limits and the answer. A copy of the state, 1 while the box shows (under ui_lock) */
typedef struct {
    u32 ticket, units, min, max; /* units: the line's UTF-16 units; min and max as the game's, max within the box's most */
    int password, numbers;
    char header[sizeof(((OverlayKeyboard*)0)->header)], sub[sizeof(((OverlayKeyboard*)0)->sub)],
        guide[sizeof(((OverlayKeyboard*)0)->guide)], ok[sizeof(((OverlayKeyboard*)0)->ok)];
    char text[OVERLAY_KB_TEXT];
} OverlayKeyboardView;
int overlay_keyboard_view(OverlayKeyboardView* v);
/* the window's check that it runs: NULL while the ImGui windows have not started */
void overlay_keyboard_external_set(int (*running)(void));
/* 1 while the Dear ImGui windows run, whatever the setting imgui says of its debug windows */
int overlay_windows_run(void);
/* What the window answers, for the request that it showed (ticket): the line (NULL: unchanged), cut as typing it would
   be, then the key (OVERLAY_KEY_ENTER or OVERLAY_KEY_CANCEL, or -1 for none). 0, and nothing done, when that request
   is no longer the box's (the game took it away or asked again meanwhile). Under ui_lock */
int overlay_keyboard_apply(u32 ticket, const char* text, int key);

#endif

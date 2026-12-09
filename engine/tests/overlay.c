/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The game's menu (runtime/platform/overlay.c): where it goes, its pages, what a tap, a move or a step does, its look;
   and ui.c's atlas and text */
#include "nx/runtime/platform/overlay.h"
#include "nx/runtime/platform/prepare_screen.h"
#include "nx/runtime/platform/fatal_screen.h"
#include "nx/runtime/platform/backend.h"
#include "nx/runtime/platform/touch.h"
#include "nx/runtime/platform/stats.h"
#include "nx/runtime/platform/vpad.h"
#include "nx/runtime/platform/controls_atlas.h"
#include "nx/runtime/platform/plat.h"
#include "common/utilities/font.h"
#include "gui/icons.h"
#include "gui_theme_colors.h"
#include "common/utilities/users.h"
#include "common/utilities/picture.h"
#include "common/utilities/endian.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* vpad.c's check of settings.txt's keys against its controls: a mismatch fails the test */
void fatal(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    abort();
}
/* settings.txt's Display table names options.c's setter of the game's language */
void options_language_set(const IniOpt* o, const char* v) {
    (void)o;
    (void)v;
}
/* the platform's lock and the backend's touch screen, without either */
void pm_lock(PMutex* m) { (void)m; }
void pm_unlock(PMutex* m) { (void)m; }

enum { SW = 2424, SH = 1080 };
static int px, py, s, C; /* C: the dialog's columns, overlay_cols' */
/* ui.c's warning for a picture that does not draw */
void logf_(int lvl, const char* fmt, ...) {
    (void)lvl;
    (void)fmt;
}
static SnxUiQuad quads[2048];
static SnxUiList list;
static void reset_list(void) {
    list.q = quads;
    list.n = 0;
    list.max = 2048;
}
/* the quad of a glyph at a cell, or -1 */
static int glyph_at(int col, int row, u8 c) {
    int i;
    for (i = 0; i < list.n; ++i)
        if (list.q[i].x == (float)(px + col * 8 * s) && list.q[i].y == (float)(py + row * 16 * s) &&
            list.q[i].u == SNX_CONTROLS_FONT_X + c % 16 * 8 && list.q[i].v == SNX_CONTROLS_FONT_Y + c / 16 * 16)
            return i;
    return -1;
}
/* whether a line of text is drawn from that cell on, in the font's glyphs (a space draws none) */
static int text_at(int col, int row, const char* text) {
    int k;
    for (k = 0; text[k]; ++k)
        if (text[k] != ' ' && glyph_at(col + k, row, (u8)text[k]) < 0) return 0;
    return 1;
}

/* a stopped panel's texts, Close in focus */
static SnxOverlayError panel_of(const char* name, const char* msg, const char* how, const char* log, const char* said) {
    SnxOverlayError e;
    memset(&e, 0, sizeof e);
    e.name = name;
    e.msg = msg;
    e.how = how;
    e.log = log;
    e.said = said;
    e.focus = SNX_OVERLAY_ERROR_CLOSE;
    return e;
}
/* The screen before the game (prepare_screen.c): hidden until told, then up with the name and the steps, and hidden
   again; the copy that the render thread takes says the same */
static void prepare_screen(void) {
    static char notes[SNX_PREPARE_NOTES][SNX_PREPARE_NOTE_SIZE];
    SnxPrepareStep st[3] = {{0}};
    SnxPrepareCopy copy;
    assert(!prepare_screen_shown());
    prepare_screen_copy(&copy);
    assert(!copy.shown);
    st[0].label = "FINDING SHADERS";
    st[0].value = st[0].total = 10;
    st[0].done = 1;
    st[1].label = "PREPARING SHADERS";
    st[1].value = 5;
    st[1].total = 20;
    st[2].label = NULL; /* kept as no label */
    prepare_screen_set("GAME", st, 3, (const char (*)[SNX_PREPARE_NOTE_SIZE])notes, SNX_PREPARE_NOTES, 1000);
    assert(prepare_screen_shown());
    prepare_screen_copy(&copy);
    assert(copy.shown && copy.count == 3 && !strcmp(copy.name, "GAME"));
    prepare_screen_set(NULL, NULL, 0, NULL, 0, 0);
    assert(!prepare_screen_shown());
    prepare_screen_copy(&copy);
    assert(!copy.shown);
}
static int g_windows_run = 1;
static int windows_run(void) { return g_windows_run; }
/* The software keyboard's box: the state machine and its answer, the typing, the limits and the password; a request
   without the ImGui windows is cancelled. The ImGui dialog draws the box (imgui.c) */
static void keyboard_box(void) {
    OverlayKeyboard k = {0};
    OverlayKeyboardView v;
    char out[OVERLAY_KB_TEXT];
    u32 ticket = 0;
    overlay_keyboard_external_set(windows_run);
    assert(overlay_keyboard_take(&ticket, out, sizeof out) == -1);
    snprintf(k.text, sizeof k.text, "Ann");
    snprintf(k.header, sizeof k.header, "Your rival's name");
    snprintf(k.sub, sizeof k.sub, "Up to six letters");
    snprintf(k.guide, sizeof k.guide, "Pick a name");
    snprintf(k.ok, sizeof k.ok, "Done");
    k.min = 4;
    k.max = 6;
    k.ticket = 7;
    overlay_keyboard_show(&k);
    assert(overlay_keyboard_shown());
    assert(overlay_keyboard_view(&v) && v.ticket == 7 && v.units == 3 && !v.password && !v.numbers);
    assert(!strcmp(v.text, "Ann") && !strcmp(v.header, "Your rival's name"));
    /* Enter short of the least: still there, until the line changes */
    assert(overlay_keyboard_key(OVERLAY_KEY_ENTER) == OVERLAY_NONE && overlay_keyboard_shown());
    assert(overlay_keyboard_take(&ticket, out, sizeof out) == -1);
    /* typed: the controls left out, up to the most */
    assert(overlay_keyboard_apply(7, "Anni\te!x", -1));
    assert(overlay_keyboard_view(&v) && v.units == 6 && !strcmp(v.text, "Annie!"));
    /* Backspace a character at a time; one past U+FFFF is two units, and doesn't fit in one */
    assert(overlay_keyboard_key(OVERLAY_KEY_BACKSPACE) == OVERLAY_NONE);
    overlay_keyboard_key(OVERLAY_KEY_BACKSPACE);
    assert(overlay_keyboard_apply(7, "Anni\xC3\xA9\xF0\x9F\x98\x80", -1));
    assert(overlay_keyboard_view(&v) && v.units == 5 && !strcmp(v.text, "Anni\xC3\xA9"));
    overlay_keyboard_key(OVERLAY_KEY_BACKSPACE);
    assert(overlay_keyboard_apply(7, "Anni\xF0\x9F\x98\x80", -1));
    assert(overlay_keyboard_view(&v) && v.units == 6);
    overlay_keyboard_key(OVERLAY_KEY_BACKSPACE);
    assert(overlay_keyboard_view(&v) && v.units == 4 && !strcmp(v.text, "Anni"));
    /* Enter gives the line: the box goes, and its answer is taken once */
    assert(overlay_keyboard_key(OVERLAY_KEY_ENTER) == OVERLAY_KEYBOARD && !overlay_keyboard_shown());
    assert(overlay_keyboard_take(&ticket, out, sizeof out) == 0 && ticket == 7 && !strcmp(out, "Anni"));
    assert(overlay_keyboard_take(&ticket, out, sizeof out) == -1);
    /* nothing is typed into a box that doesn't show */
    assert(!overlay_keyboard_apply(7, "zz", -1));
    assert(overlay_keyboard_key(OVERLAY_KEY_ENTER) == OVERLAY_NONE && overlay_keyboard_take(&ticket, out, 8) == -1);
    /* Esc cancels */
    k.ticket = 8;
    overlay_keyboard_show(&k);
    assert(overlay_keyboard_key(OVERLAY_KEY_CANCEL) == OVERLAY_KEYBOARD);
    assert(overlay_keyboard_take(&ticket, out, sizeof out) == 1 && ticket == 8);
    /* the window's answer: the line and then the key, only for the box's own ticket */
    k.ticket = 9;
    snprintf(k.text, sizeof k.text, "Bo");
    overlay_keyboard_show(&k);
    assert(!overlay_keyboard_apply(8, "X", -1) && overlay_keyboard_shown());
    assert(overlay_keyboard_apply(9, "Bob", -1) && overlay_keyboard_view(&v) && !strcmp(v.text, "Bob"));
    assert(overlay_keyboard_apply(9, NULL, OVERLAY_KEY_CANCEL) && !overlay_keyboard_shown());
    assert(overlay_keyboard_take(&ticket, out, sizeof out) == 1 && ticket == 9);
    /* a password shows its kind; the game's hide keeps another box and hides its own unanswered */
    snprintf(k.text, sizeof k.text, "abc");
    k.password = 1;
    k.ticket = 10;
    overlay_keyboard_show(&k);
    assert(overlay_keyboard_view(&v) && v.password && !strcmp(v.text, "abc"));
    overlay_keyboard_hide(99);
    assert(overlay_keyboard_shown());
    overlay_keyboard_hide(10);
    assert(!overlay_keyboard_shown() && overlay_keyboard_take(&ticket, out, sizeof out) == -1);
    /* no window to draw the box: the request is cancelled with one log line */
    g_windows_run = 0;
    k.password = 0;
    k.ticket = 11;
    overlay_keyboard_show(&k);
    assert(!overlay_keyboard_shown());
    assert(overlay_keyboard_take(&ticket, out, sizeof out) == 1 && ticket == 11);
    g_windows_run = 1;
}
int main(void) {
    int x, y, sc;
    prepare_screen();
    /* letters half the screen's height at most, in whole steps, in the middle: a phone held wide, a small window. The
       tallest dialog sets the scale, and the width is three quarters of the picture, between 40 and 72 columns */
    overlay_place(SW, SH, &px, &py, &s);
    C = overlay_cols(SW, s);
    assert(s == 2 && C == OVERLAY_COLS_MAX && px == (SW - C * 16) / 2 && py == (SH - 16 * s) / 2);
    assert(overlay_cols(1280, 2) == 60 && overlay_cols(500, 1) == 46 && overlay_cols(400, 1) == OVERLAY_COLS &&
           overlay_cols(3840, 4) == OVERLAY_COLS_MAX);
    overlay_place(500, 152, &x, &y, &sc);
    assert(sc == 1 && x == (500 - 46 * 8) / 2 && y == (152 - 16 * sc) / 2);
    /* a phone's display scale: the Poco F8 (408 dpi, 2510x1156) and the Pixel 9 (420 dpi) at 3x, where half the
       picture gave 2x; a 4K picture at 100% keeps the 4x half of it gives */
    overlay_set_display_scale(408.0f / 160);
    overlay_place(2510, 1156, &x, &y, &sc);
    assert(sc == 3);
    overlay_set_display_scale(420.0f / 160);
    overlay_place(SW, SH, &x, &y, &sc);
    assert(sc == 3);
    overlay_set_display_scale(1.0f);
    overlay_place(3840, 2160, &x, &y, &sc);
    assert(sc == 4);

    /* the toast's copy, which the engine ImGui snackbar draws (toast_view.cpp): its line and the time since it started
       and left, until its 3000 ms are up; not shown for an empty line */
    {
        SnxOverlayToastCopy t;
        overlay_toast("Saved to slot 2", 1000);
        assert(overlay_toasting(1000));
        overlay_toast_copy(&t, 1000);
        assert(t.shown && !strcmp(t.text, "Saved to slot 2"));
        assert(t.since_ms == 0 && t.left_ms == SNX_OVERLAY_TOAST_MS);
        overlay_toast_copy(&t, 1000 + 1000ull * 1000000u);
        assert(t.shown && t.since_ms == 1000 && t.left_ms == SNX_OVERLAY_TOAST_MS - 1000);
        assert(!overlay_toasting(1000 + (u64)SNX_OVERLAY_TOAST_MS * 1000000u));
        overlay_toast_copy(&t, 1000 + (u64)SNX_OVERLAY_TOAST_MS * 1000000u);
        assert(!t.shown);
        overlay_toast_copy(&t, 1000 + (u64)SNX_OVERLAY_TOAST_MS * 1000000u + 1000000u);
        assert(!t.shown);
        overlay_toast("", 0);
        overlay_toast_copy(&t, 0);
        assert(!t.shown && !t.text[0]);
    }

    /* ui.c: the atlas with the font's glyphs, white where a glyph's bit is, and sprites' alpha premultiplied */
    {
        u32* sprites = calloc((size_t)SNX_CONTROLS_ATLAS_WIDTH * SNX_CONTROLS_ATLAS_HEIGHT, 4);
        const u32* a;
        int w, h;
        u32 version;
        assert(sprites);
        sprites[0] = snx_le32(0x80FF8040u); /* half alpha, in the bytes R G B A as SDL's RGBA32 has them */
        assert(!ui_atlas(&w, &h, &version) && !version);
        ui_atlas_set(sprites, 4, 4); /* not the atlas the header is for */
        assert(!ui_atlas(&w, &h, &version));
        ui_atlas_set(sprites, SNX_CONTROLS_ATLAS_WIDTH, SNX_CONTROLS_ATLAS_HEIGHT);
        a = ui_atlas(&w, &h, &version);
        assert(a && version == 1 && w == SNX_CONTROLS_ATLAS_WIDTH && h == SNX_CONTROLS_ATLAS_HEIGHT + SNX_UI_PICTURE);
        /* no user read yet: the picture's rows are transparent */
        for (y = 0; y < SNX_UI_PICTURE; ++y)
            for (x = 0; x < SNX_UI_PICTURE; ++x) assert(!a[(SNX_CONTROLS_ATLAS_HEIGHT + y) * w + x]);
        assert(snx_le32(a[0]) == 0x80804020u); /* the texels are the GPU's bytes */
        /* every glyph, white where its bit is: 'A' has both */
        for (sc = 0; sc < 256; ++sc)
            for (y = 0; y < 16; ++y)
                for (x = 0; x < 8; ++x)
                    assert(a[(SNX_CONTROLS_FONT_Y + sc / 16 * 16 + y) * w + SNX_CONTROLS_FONT_X + sc % 16 * 8 + x] ==
                           (gui_vga_font[sc * 16 + y] & (0x80 >> x) ? 0xFFFFFFFFu : 0));
        assert(gui_vga_font['A' * 16 + 5] && gui_vga_font['A' * 16 + 5] != 0xFF);
        assert(a[(SNX_CONTROLS_WHITE_Y + 1) * w + SNX_CONTROLS_WHITE_X + 1] == 0xFFFFFFFFu);
        /* each icon beside the picture, white where its glyph's bit is (gui_icon_font: its halves, left then right) */
        for (sc = 0; sc < GUI_ICON_COUNT; ++sc)
            for (y = 0; y < 16; ++y)
                for (x = 0; x < 16; ++x)
                    assert(a[(SNX_CONTROLS_ATLAS_HEIGHT + y) * w + SNX_UI_ICONS_X + sc * 16 + x] ==
                           (gui_icon_font[(sc * 2 + x / 8) * 16 + y] & (0x80 >> x % 8) ? 0xFFFFFFFFu : 0));
        ui_atlas_done();
        assert(!ui_atlas(&w, &h, &version) && version == 1);
        free(sprites);
    }
    /* a fatal error's panel: a dialog centred on its own rows; the head, the game's name, the error in the failure's
       colour, its hint, then Share Log and Close at its foot, Close in focus. UTF-8 comes out in the font's bytes, and
       on a short picture the last paragraphs give up rows so the panel stays on it, what Share Log did last */
    {
        float top, row_h;
        int total, i, close_band = -1, share_band = -1;
        unsigned plain, focused;
        SnxOverlayError panel = panel_of("ENDER MAGNOLIA", "vulkan: the GPU device was lost (driver reset or crash)",
                                         "Share Log sends the game's log, which has what ran last.", NULL, NULL);
        reset_list();
        overlay_error_draw(&list, SW, SH, &panel);
        overlay_place(SW, SH, &px, &py, &s);
        row_h = 16.0f * (float)s;
        top = list.q[0].y;
        total = (int)(list.q[0].h / row_h);
        C = overlay_cols(SW, s);
        assert(list.n > 4 && list.q[0].x == (float)px && list.q[0].w == (float)(C * 8 * s) &&
               list.q[0].rgba >> 24 == 0xFFu);
        assert(top >= 0 && top + list.q[0].h <= (float)SH && list.q[1].y == top && list.q[1].h == row_h);
        py = (int)top;
        assert(text_at(1, 0, "SCARLETNX  /  STOPPED") && text_at(1, 1, "ENDER MAGNOLIA"));
        assert(
            text_at(1, 3, "vulkan: the GPU device was lost (driver reset or crash)")); /* one row, as wide as it is */
        i = glyph_at(1, 3, 'v');
        assert(i >= 0 && list.q[i].rgba == 0xFF3C47A5u);
        assert(text_at(1, 5, "The GPU stopped answering and its"));
        for (i = 0; i < list.n; ++i)
            if (list.q[i].y == top + row_h * (float)(total - 2) && list.q[i].h == row_h && list.q[i].w == list.q[0].w)
                close_band = i;
        assert(close_band >= 0 && text_at(1, total - 2, "\xFE Close") && text_at(1, total - 3, "\xFE Copy path") &&
               text_at(1, total - 4, "\xFE Share Log"));
        i = glyph_at(3, total - 4, 'S');
        assert(i >= 0);
        plain = list.q[i].rgba;
        i = glyph_at(3, total - 2, 'C');
        assert(i >= 0 && list.q[i].rgba != plain);
        focused = list.q[i].rgba;
        for (i = 0; i < SNX_OVERLAY_ERROR_ITEMS; ++i)
            assert(panel.items[i].y == top + row_h * (float)(total - 1 - SNX_OVERLAY_ERROR_ITEMS + i) &&
                   panel.items[i].h == row_h && panel.items[i].x == list.q[0].x && panel.items[i].w == list.q[0].w);
        assert(overlay_error_hit(&panel.items[SNX_OVERLAY_ERROR_SHARE], panel.items[0].x + 1, panel.items[0].y + 1));
        assert(!overlay_error_hit(&panel.items[SNX_OVERLAY_ERROR_SHARE], panel.items[1].x + 1, panel.items[1].y + 1));
        /* the band follows the focus */
        panel.focus = SNX_OVERLAY_ERROR_SHARE;
        list.n = 0;
        overlay_error_draw(&list, SW, SH, &panel);
        for (i = 0; i < list.n; ++i)
            if (list.q[i].y == top + row_h * (float)(total - 4) && list.q[i].h == row_h && list.q[i].w == list.q[0].w)
                share_band = i;
        assert(share_band >= 0);
        i = glyph_at(3, total - 2, 'C');
        assert(i >= 0 && list.q[i].rgba == plain);
        i = glyph_at(3, total - 4, 'S');
        assert(i >= 0 && list.q[i].rgba == focused);
        /* what Share Log did, over the items, and kept when the picture is short */
        panel.said = "Log saved to /home/player/.local/state/nxaevora/games/0100ABCD12345000/scarletnx.log.";
        list.n = 0;
        overlay_error_draw(&list, SW, 260, &panel);
        overlay_place(SW, 260, &px, &py, &s);
        py = (int)list.q[0].y;
        assert(list.q[0].y >= 0 && list.q[0].y + list.q[0].h <= 260.0f);
        total = (int)(list.q[0].h / (16.0f * (float)s));
        for (i = 1, share_band = 0; i < total - 5; ++i) share_band |= text_at(1, i, "Log saved to");
        assert(share_band);
        list.n = 0;
        panel = panel_of("CAF\xC3\x89", "x", "y", NULL, NULL);
        overlay_error_draw(&list, SW, SH, &panel);
        overlay_place(SW, SH, &px, &py, &s);
        py = (int)list.q[0].y;
        assert(text_at(1, 1, "CAF\x90"));
        list.n = 0;
        panel =
            panel_of("N", "message",
                     "a b c d e f g h i j k l m n o p q r s t u v w x y z a b c d e f g h i j k l m n o p q r s t u "
                     "v w x y z a b c d e f g h i j k l m n o p q r s t u v w x y z",
                     NULL, NULL);
        overlay_error_draw(&list, SW, 200, &panel);
        assert(list.q[0].y >= 0 && list.q[0].y + list.q[0].h <= 200.0f);
    }
    /* Only visible log rows are a link. Wrapped paths remain one target, and a
       short screen that hides the path leaves no invisible click target. */
    {
        int i, underlines = 0;
        const char* path = "/home/player/.local/state/nxaevora/A game with a long name.log";
        SnxOverlayError panel = panel_of("GAME", "message", "The game's log:", path, NULL);
        SnxOverlayRect link;
        list.n = 0;
        overlay_error_draw(&list, SW, SH, &panel);
        link = panel.link;
        assert(link.w > 0 && link.h >= 16.0f * (float)s);
        /* right under its label, no blank row between */
        overlay_place(SW, SH, &px, &py, &s);
        py = (int)list.q[0].y;
        assert(text_at(1, (int)((link.y - (float)py) / (16.0f * (float)s)) - 1, "The game's log:"));
        assert(overlay_error_hit(&link, link.x, link.y));
        assert(overlay_error_hit(&link, link.x + link.w - 1, link.y + link.h - 1));
        assert(!overlay_error_hit(&link, link.x - 1, link.y));
        assert(!overlay_error_hit(&link, link.x + link.w, link.y));
        assert(!overlay_error_hit(&link, link.x, link.y + link.h));
        for (i = 0; i < list.n; ++i)
            if (list.q[i].x == link.x && list.q[i].h == (float)s && list.q[i].w > 0 && list.q[i].y >= link.y &&
                list.q[i].y < link.y + link.h)
                ++underlines;
        assert(underlines == (int)(link.h / (16.0f * (float)s)));
        list.n = 0;
        overlay_error_draw(&list, SW, 160, &panel);
        assert(!overlay_error_hit(&panel.link, panel.link.x, panel.link.y) && !panel.link.h);
        list.n = 0;
        panel = panel_of("GAME", "message", "Share Log", NULL, NULL);
        overlay_error_draw(&list, SW, SH, &panel);
        assert(!panel.link.w && !panel.link.h && !overlay_error_hit(NULL, 0, 0));
        /* Share Log's line takes room from the log's label and the hint first: on a picture the panel just fills with
           both, the whole path is still there and still a link */
        {
            const char* said =
                "Log saved to /home/player/.local/state/nxaevora/games/0100ABCD12345000/scarletnx.log (path copied).";
            int whole;
            panel = panel_of("GAME", "Unsupported instruction ce62c820 at 801b67c",
                             "The game's log has what ran last:", path, NULL);
            list.n = 0;
            overlay_error_draw(&list, 1280, 720, &panel);
            overlay_place(1280, 720, &px, &py, &s);
            whole = (int)(panel.link.h / (16.0f * (float)s));
            for (int height = 720, cut = 0; height >= 200; height -= 4) {
                int label = 0, rows;
                panel.said = NULL; /* the log whole at this size, its columns and scale */
                list.n = 0;
                overlay_error_draw(&list, 1280, height, &panel);
                overlay_place(1280, height, &px, &py, &s);
                whole = (int)(panel.link.h / (16.0f * (float)s));
                panel.said = said;
                list.n = 0;
                overlay_error_draw(&list, 1280, height, &panel);
                py = (int)list.q[0].y;
                assert(list.q[0].y >= 0 && list.q[0].y + list.q[0].h <= (float)height);
                rows = (int)(panel.link.h / (16.0f * (float)s));
                for (int r = 0; r < 64; ++r) label |= text_at(1, r, "The game's log has");
                assert(rows == whole || !label);
                cut |= !label;
                if (height == 200) assert(cut); /* the sweep got to where rows are cut */
            }
        }
    }
    {
        char url[256];
        assert(fatal_log_url("/tmp/a b#c%?.log", url, sizeof url));
        assert(!strcmp(url, "file:///tmp/a%20b%23c%25%3F.log"));
        assert(fatal_log_url("C:\\games\\a b.log", url, sizeof url));
        assert(!strcmp(url, "file:///C:/games/a%20b.log"));
        assert(fatal_log_url("\\\\server\\share\\a.log", url, sizeof url));
        assert(!strcmp(url, "file://server/share/a.log"));
        assert(fatal_log_url("/tmp/caf\xC3\xA9\\x.log", url, sizeof url));
        assert(!strcmp(url, "file:///tmp/caf%C3%A9%5Cx.log"));
        assert(!fatal_log_url("relative.log", url, sizeof url) && !*url);
        assert(!fatal_log_url("https://example.org", url, sizeof url) && !*url);
        assert(!fatal_log_url("/tmp/a.log", url, 8) && !*url);
        assert(!fatal_log_url(NULL, url, sizeof url) && !*url);
        assert(!fatal_log_url("", url, sizeof url) && !*url);
        assert(!fatal_log_url("/tmp/a.log", NULL, 0));
    }
    /* the user playing's picture in the atlas under the sprites: Player, without users.ini, and Wimsy, as the YoRHa
       theme has it (square) */
    {
        char why[256];
        u32* sprites = calloc((size_t)SNX_CONTROLS_ATLAS_WIDTH * SNX_CONTROLS_ATLAS_HEIGHT, 4);
        const u32* a;
        int w, h, white = 0;
        u32 version;
        assert(sprites && !snx_users_load("/nonexistent/users", 1, why, sizeof why));
        assert(g_user_count == 1 && !strcmp(snx_users_selected()->nickname, "Player"));
        assert(SNX_GUI_THEME_YORHA_PICTURE == 1);
        ui_atlas_set(sprites, SNX_CONTROLS_ATLAS_WIDTH, SNX_CONTROLS_ATLAS_HEIGHT);
        a = ui_atlas(&w, &h, &version);
        assert(a && h == SNX_CONTROLS_ATLAS_HEIGHT + SNX_UI_PICTURE);
        for (y = 0; y < SNX_UI_PICTURE; ++y)
            for (x = 0; x < SNX_UI_PICTURE; ++x) {
                u32 p = snx_le32(a[(SNX_CONTROLS_ATLAS_HEIGHT + y) * w + x]); /* the GPU's bytes R G B A */
                assert(p >> 24 == 0xFF);                                      /* square: every texel opaque */
                white += p == 0xFFFFFFFFu;
            }
        assert(a[SNX_CONTROLS_ATLAS_HEIGHT * w] == 0xFFFFFFFFu && white < SNX_UI_PICTURE * SNX_UI_PICTURE * 9 / 10);
        { /* texel for texel the picture drawn ARGB, R G B A from the low byte: Wimsy has texels whose red and blue
             differ, which the order would swap */
            static u32 argb[SNX_UI_PICTURE * SNX_UI_PICTURE];
            int unlike = 0;
            assert(!snx_splash_picture(NULL, 0, SNX_UI_PICTURE, SNX_GUI_THEME_YORHA_PICTURE == 2, argb,
                                       SNX_UI_PICTURE * 4));
            for (y = 0; y < SNX_UI_PICTURE; ++y)
                for (x = 0; x < SNX_UI_PICTURE; ++x) {
                    u32 p = argb[y * SNX_UI_PICTURE + x];
                    unlike += (p >> 16 & 0xFFu) != (p & 0xFFu);
                    assert(snx_le32(a[(SNX_CONTROLS_ATLAS_HEIGHT + y) * w + x]) ==
                           ((p & 0xFF00FF00u) | (p >> 16 & 0xFFu) | (p & 0xFFu) << 16));
                }
            assert(unlike > 0);
        }
        ui_atlas_done();
        free(sprites);
    }
    keyboard_box();
    puts("overlay: placing, the toast, the error's panel, the atlas and the keyboard's box passed");
    return 0;
}

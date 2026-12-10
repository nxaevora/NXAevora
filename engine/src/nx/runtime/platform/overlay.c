/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "nx/runtime/platform/overlay.h"
#include "nx/runtime/platform/fatal_screen.h"
#include "nx/runtime/platform/log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { VISIBLE = OVERLAY_ROWS - 4 }; /* the items of a dialog that show at once */
static char toast[OVERLAY_COLS_MAX + 1];
static u64 toast_until;
/* the fatal dialog's YoRHa colours, 0xRRGGBB, and as R G B A bytes */
#define YORHA_INK                0x45413Au
#define YORHA_SOFT               0x8A8676u
#define YORHA_PAGE               0xDAD6BEu
#define YORHA_FAILURE            0xA5473Cu
#define SNX_OVERLAY_RGBA(rgb, a) ((u32)(a) << 24 | ((rgb) & 0xFFu) << 16 | ((rgb) & 0xFF00u) | ((rgb) >> 16 & 0xFFu))
#define INK                      SNX_OVERLAY_RGBA(YORHA_INK, 0xFFu)
#define SOFT                     SNX_OVERLAY_RGBA(YORHA_SOFT, 0xFFu)
#define LIGHT                    SNX_OVERLAY_RGBA(YORHA_PAGE, 0xFFu)
#define FAILURE                  SNX_OVERLAY_RGBA(YORHA_FAILURE, 0xFFu)

void overlay_toast(const char* text, u64 now_ns) {
    snprintf(toast, sizeof toast, "%s", text);
    toast_until = now_ns + (u64)SNX_OVERLAY_TOAST_MS * 1000000u;
}
int overlay_toasting(u64 now_ns) { return toast[0] && now_ns < toast_until; }
static int display_percent = 100; /* set on the event thread, read by the renderer's */
void overlay_set_display_scale(float scale) {
    __atomic_store_n(&display_percent, scale > 0.0f ? (int)(scale * 100.0f) : 100, __ATOMIC_RELAXED);
}
int overlay_display_percent(void) { return __atomic_load_n(&display_percent, __ATOMIC_RELAXED); }
void overlay_place(int sw, int sh, int* x, int* y, int* scale) {
    /* the tallest dialog sets the scale, so the letters keep their size: half the picture, or twice the display's
       scale as the menu's UI scale Auto (src/gui) if that is more, within three quarters of it. A phone's short
       picture held its letters at 2x by the half alone */
    int w = OVERLAY_COLS * 8, h = OVERLAY_ROWS * 16;
    int s = sw / 2 / w < sh / 2 / h ? sw / 2 / w : sh / 2 / h;
    int dense = 2 * __atomic_load_n(&display_percent, __ATOMIC_RELAXED) / 100;
    if (dense > s) s = dense;
    if (s > sw * 3 / 4 / w) s = sw * 3 / 4 / w;
    if (s > sh * 3 / 4 / h) s = sh * 3 / 4 / h;
    *scale = s < 1 ? 1 : s;
    *x = (sw - overlay_cols(sw, *scale) * 8 * *scale) / 2;
    *y = (sh - 16 * *scale) / 2;
}
int overlay_cols(int sw, int scale) {
    int cols = sw * 3 / 4 / (8 * (scale < 1 ? 1 : scale));
    return cols < OVERLAY_COLS ? OVERLAY_COLS : cols > OVERLAY_COLS_MAX ? OVERLAY_COLS_MAX : cols;
}
/* ---- a dialog over the game: a stopped game's panel, laid out and drawn ---- */
enum { DIALOG_PARAS = 6, DIALOG_LINES = 12 };
typedef struct {
    const char* text; /* UTF-8, wrapped to the box; NULL for none */
    u32 rgba;
    int link; /* underlined: its rows are a target (DialogDrawn's link) */
    int on;   /* right under the paragraph before it, no blank row between */
    int cut;  /* on a short picture the lowest gives up its rows first; 0 never does */
} DialogPara;
typedef struct {
    const char* title;
    DialogPara para[DIALOG_PARAS];
    int paras;
    const char* label[VISIBLE];   /* the items showing, from top on */
    unsigned icon[VISIBLE];       /* beside them, gui/icons.h's; GUI_ICON_NONE for none */
    const char* value[VISIBLE];   /* at their right; NULL for none */
    int items, top, shown, focus; /* all the items, the first showing, how many show, the one in focus */
} Dialog;
typedef struct {
    SnxOverlayRect box, link, item[VISIBLE];
    int cols, scale;
} DialogDrawn;
/* the rows paragraphs wrap into: each thread that lays a dialog out has its own */
typedef char DialogRows[DIALOG_PARAS][DIALOG_LINES][FATAL_ROW];
/* the keyboard's box's answer */
enum { KB_WAITING, KB_GIVEN, KB_CANCELLED };
/* The keyboard's box: what the game asked, the line as typed (kb.text) and its UTF-16 units, whether it shows (the
   renderer and the backend read it), Enter pressed short of the least (said until the line changes), and the answer
   until it is taken */
static struct {
    OverlayKeyboard kb;
    u32 units;
    int kb_shown, refused, answer;
} g_overlay;
/* d on a picture sw x sh, into l (NULL: only where it all goes, in out): the head, each paragraph after a blank row,
   a blank row, the items and a blank row; overlay_cols wide, in the middle */
static void dialog_draw(SnxUiList* l, int sw, int sh, const Dialog* d, DialogRows rows_of, DialogDrawn* out) {
    char line[OVERLAY_COLS_MAX + 4];
    int px, py, s, cols, n[DIALOG_PARAS], k, i, total, room, row, last;
    float cw, ch, x, y, w;
    memset(out, 0, sizeof *out);
    overlay_place(sw, sh, &px, &py, &s);
    cols = overlay_cols(sw, s);
    cw = 8.0f * (float)s;
    ch = 16.0f * (float)s;
    w = cw * (float)cols;
    for (k = 0; k < d->paras; ++k) {
        if (!d->para[k].text)
            n[k] = 0;
        else
            n[k] = fatal_wrap(d->para[k].text, cols - 2, rows_of[k], DIALOG_LINES);
        if (n[k] > DIALOG_LINES) n[k] = DIALOG_LINES;
    }
    room = sh / (int)ch;
    for (;;) {
        int pick = -1;
        total = 1 + 1 + d->shown + 1;
        for (k = 0, last = -1; k < d->paras; ++k) {
            if (!n[k]) continue;
            total += n[k] + (last >= 0 && !(d->para[k].on && last == k - 1));
            last = k;
            if (d->para[k].cut && (pick < 0 || d->para[k].cut < d->para[pick].cut)) pick = k;
        }
        if (total <= room || pick < 0) break;
        --n[pick];
    }
    x = (float)((sw - cols * 8 * s) / 2);
    y = (float)((sh - total * (int)ch) / 2);
    out->box.x = x;
    out->box.y = y;
    out->box.w = w;
    out->box.h = ch * (float)total;
    out->cols = cols;
    out->scale = s;
    if (l) {
        ui_fill(l, x, y, w, ch * (float)total, LIGHT);
        ui_fill(l, x, y, w, ch, INK);
        ui_text(l, x + cw, y, s, d->title, LIGHT);
    }
    row = 1;
    for (k = 0, last = -1; k < d->paras; ++k) {
        if (!n[k]) continue;
        if (last >= 0 && !(d->para[k].on && last == k - 1)) ++row;
        last = k;
        for (i = 0; i < n[k]; ++i, ++row) {
            float width, at = y + ch * (float)row;
            fatal_cp437(rows_of[k][i], line, sizeof line);
            width = (float)strlen(line) * cw;
            if (l) ui_text(l, x + cw, at, s, line, d->para[k].rgba);
            if (!d->para[k].link || width <= 0) continue;
            if (l) ui_fill(l, x + cw, at + ch - (float)s, width, (float)s, d->para[k].rgba);
            if (!out->link.h) {
                out->link.x = x + cw;
                out->link.y = at;
            }
            if (width > out->link.w) out->link.w = width;
            out->link.h += ch;
        }
    }
    for (i = 0; i < d->shown; ++i) {
        SnxOverlayRect* at = &out->item[i];
        int on = d->top + i == d->focus;
        at->x = x;
        at->y = y + ch * (float)(total - 1 - d->shown + i);
        at->w = w;
        at->h = ch;
        if (!l) continue;
        if (on) ui_fill(l, x, at->y, w, ch, INK);
        if (d->icon[i]) { /* the marker, the icon's two cells and one, then the label */
            ui_text(l, x + cw, at->y, s, "\xFE", on ? LIGHT : INK);
            ui_icon(l, x + 3 * cw, at->y, s, d->icon[i], on ? LIGHT : INK);
            ui_text(l, x + 6 * cw, at->y, s, d->label[i], on ? LIGHT : INK);
        } else {
            snprintf(line, sizeof line, "\xFE %s", d->label[i]);
            ui_text(l, x + cw, at->y, s, line, on ? LIGHT : INK);
        }
        if (d->value[i])
            ui_text(l, x + cw * (float)(cols - 1 - (int)strlen(d->value[i])), at->y, s, d->value[i], on ? LIGHT : INK);
    }
    /* more above or under: the font's arrows at the edge */
    if (l && d->shown && d->top) ui_text(l, x + cw * (float)(cols - 1), out->item[0].y, s, "\x18", SOFT);
    if (l && d->shown && d->top + d->shown < d->items)
        ui_text(l, x + cw * (float)(cols - 1), out->item[d->shown - 1].y, s, "\x19", SOFT);
}

/* ---- the software keyboard's box ---- */
/* the bytes of the UTF-8 character at s: a lead byte's continuations, three at most; any other byte alone */
static size_t kb_step(const char* s) {
    size_t n = 1;
    if ((unsigned char)s[0] >= 0xC0)
        while (n < 4 && s[n] && ((unsigned char)s[n] & 0xC0) == 0x80) ++n;
    return n;
}
/* text added to the line: its characters while the line's most has room for each (two units for one past U+FFFF,
   which UTF-16 makes a pair of), controls left out */
static void kb_add(const char* text) {
    size_t at = strlen(g_overlay.kb.text);
    while (*text) {
        size_t n = kb_step(text);
        u32 units = n == 4 ? 2 : 1;
        if ((unsigned char)*text >= 0x20 && *text != 0x7f) {
            if (g_overlay.units + units > g_overlay.kb.max || at + n >= sizeof g_overlay.kb.text) break;
            memcpy(g_overlay.kb.text + at, text, n);
            at += n;
            g_overlay.units += units;
        }
        text += n;
    }
    g_overlay.kb.text[at] = 0;
}
void overlay_keyboard_show(const OverlayKeyboard* k) {
    if (!k) return;
    g_overlay.kb = *k;
    if (!overlay_windows_run()) { /* no window to draw the box: the request is cancelled */
        LOG_LIMIT(1, "overlay: the software keyboard needs the ImGui windows, which did not start: the request is "
                     "cancelled\n");
        g_overlay.units = 0;
        g_overlay.refused = 0;
        g_overlay.answer = KB_CANCELLED;
        __atomic_store_n(&g_overlay.kb_shown, 0, __ATOMIC_RELEASE);
        return;
    }
    if (!g_overlay.kb.max || g_overlay.kb.max > OVERLAY_KB_UNITS) g_overlay.kb.max = OVERLAY_KB_UNITS;
    if (g_overlay.kb.min > g_overlay.kb.max) g_overlay.kb.min = g_overlay.kb.max;
    g_overlay.kb.text[0] = 0;
    g_overlay.units = 0;
    kb_add(k->text);
    g_overlay.refused = 0;
    g_overlay.answer = KB_WAITING;
    __atomic_store_n(&g_overlay.kb_shown, 1, __ATOMIC_RELEASE);
}
void overlay_keyboard_hide(u32 ticket) {
    if (g_overlay.kb.ticket == ticket) __atomic_store_n(&g_overlay.kb_shown, 0, __ATOMIC_RELEASE);
}
int overlay_keyboard_shown(void) { return __atomic_load_n(&g_overlay.kb_shown, __ATOMIC_ACQUIRE); }
/* the window of Dear ImGui draws the box, whatever the setting imgui says of its debug windows */
static int (*g_external)(void);
void overlay_keyboard_external_set(int (*running)(void)) { __atomic_store_n(&g_external, running, __ATOMIC_RELEASE); }
int overlay_windows_run(void) {
    int (*running)(void) = __atomic_load_n(&g_external, __ATOMIC_ACQUIRE);
    return running && running();
}
int overlay_keyboard_view(OverlayKeyboardView* v) {
    const OverlayKeyboard* k = &g_overlay.kb;
    if (!g_overlay.kb_shown) return 0;
    v->ticket = k->ticket;
    v->units = g_overlay.units;
    v->min = k->min;
    v->max = k->max;
    v->password = k->password;
    v->numbers = k->numbers;
    memcpy(v->header, k->header, sizeof v->header);
    memcpy(v->sub, k->sub, sizeof v->sub);
    memcpy(v->guide, k->guide, sizeof v->guide);
    memcpy(v->ok, k->ok, sizeof v->ok);
    memcpy(v->text, k->text, sizeof v->text);
    return 1;
}
int overlay_keyboard_apply(u32 ticket, const char* text, int key) {
    if (!g_overlay.kb_shown || g_overlay.kb.ticket != ticket) return 0;
    if (text) {
        g_overlay.kb.text[0] = 0;
        g_overlay.units = 0;
        kb_add(text);
        g_overlay.refused = 0;
    }
    if (key >= 0) overlay_keyboard_key(key);
    return 1;
}
static int kb_answer(int answer) {
    g_overlay.answer = answer;
    __atomic_store_n(&g_overlay.kb_shown, 0, __ATOMIC_RELEASE);
    return OVERLAY_KEYBOARD;
}
int overlay_keyboard_key(int key) {
    size_t end, at;
    if (!g_overlay.kb_shown) return OVERLAY_NONE;
    if (key == OVERLAY_KEY_CANCEL) return kb_answer(KB_CANCELLED);
    if (key == OVERLAY_KEY_ENTER) {
        if (g_overlay.units >= g_overlay.kb.min) return kb_answer(KB_GIVEN);
        g_overlay.refused = 1;
        return OVERLAY_NONE;
    }
    end = strlen(g_overlay.kb.text); /* Backspace: the last character, from the byte that leads it */
    if (end) {
        for (at = end - 1; at && ((unsigned char)g_overlay.kb.text[at] & 0xC0) == 0x80; --at) {}
        g_overlay.units -= end - at == 4 ? 2 : 1;
        g_overlay.kb.text[at] = 0;
    }
    g_overlay.refused = 0;
    return OVERLAY_NONE;
}
int overlay_keyboard_take(u32* ticket, char* out, size_t size) {
    int answer = g_overlay.answer;
    if (answer == KB_WAITING) return -1;
    g_overlay.answer = KB_WAITING;
    *ticket = g_overlay.kb.ticket;
    if (answer == KB_CANCELLED) return 1;
    snprintf(out, size, "%s", g_overlay.kb.text);
    return 0;
}
/* the toast's state for the engine ImGui snackbar (gpu/vk/toast_view.cpp): not shown once its time is up or with no
   text, and otherwise the time since it started and the time left */
void overlay_toast_copy(SnxOverlayToastCopy* out, u64 now_ns) {
    int left;
    if (!out) return;
    memset(out, 0, sizeof *out);
    snprintf(out->text, sizeof out->text, "%s", toast);
    if (!toast[0] || now_ns >= toast_until) return;
    left = (int)((toast_until - now_ns) / 1000000u);
    if (left > SNX_OVERLAY_TOAST_MS) left = SNX_OVERLAY_TOAST_MS;
    out->shown = 1;
    out->left_ms = left;
    out->since_ms = SNX_OVERLAY_TOAST_MS - left;
}
int overlay_error_hit(const SnxOverlayRect* r, float x, float y) {
    return r && r->w > 0 && r->h > 0 && x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h;
}
void overlay_error_draw(SnxUiList* l, int sw, int sh, SnxOverlayError* e) {
    static DialogRows rows_of; /* the thread that shows the panel's */
    static const char* const labels[SNX_OVERLAY_ERROR_ITEMS] = {"Share Log", "Copy path", "Close"};
    /* on a short picture the log's label gives up rows first, then the hint, the log and the error; never the game's
       name or what Share Log or Copy path did. The log goes right under its label */
    const DialogPara para[] = {
        {e->name, SOFT, 0, 0, 0}, {e->msg, FAILURE, 0, 0, 4}, {fatal_hint(e->msg), INK, 0, 0, 2},
        {e->how, SOFT, 0, 0, 1},  {e->log, INK, 1, 1, 3},     {e->said, SOFT, 0, 0, 0}};
    Dialog d;
    DialogDrawn at;
    int i;
    memset(&d, 0, sizeof d);
    d.title = "SCARLETNX  /  STOPPED";
    memcpy(d.para, para, sizeof para);
    d.paras = (int)(sizeof para / sizeof *para);
    d.items = d.shown = SNX_OVERLAY_ERROR_ITEMS;
    d.focus = e->focus;
    for (i = 0; i < SNX_OVERLAY_ERROR_ITEMS; ++i) d.label[i] = labels[i];
    dialog_draw(l, sw, sh, &d, rows_of, &at);
    e->link = at.link;
    for (i = 0; i < SNX_OVERLAY_ERROR_ITEMS; ++i) e->items[i] = at.item[i];
}

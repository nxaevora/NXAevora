/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "nx/runtime/platform/ui.h"
#include "nx/runtime/platform/plat.h"

static PMutex g_lock = PMUTEX_INIT;

void ui_lock(void) { pm_lock(&g_lock); }
void ui_unlock(void) { pm_unlock(&g_lock); }

static void quad(SnxUiList* l, float x, float y, float w, float h, int u, int v, int uw, int vh, u32 rgba) {
    SnxUiQuad* q;
    if (l->n >= l->max || w <= 0 || h <= 0) return;
    q = &l->q[l->n++];
    q->x = x;
    q->y = y;
    q->w = w;
    q->h = h;
    q->u = (u16)u;
    q->v = (u16)v;
    q->uw = (u16)uw;
    q->vh = (u16)vh;
    q->rgba = rgba;
}
void ui_fill(SnxUiList* l, float x, float y, float w, float h, u32 rgba) {
    /* the block's inner texels: a blend at its edge never reaches the transparent ones around it */
    quad(l, x, y, w, h, SNX_UI_WHITE_X + 1, SNX_UI_WHITE_Y + 1, 2, 2, rgba);
}
float ui_text(SnxUiList* l, float x, float y, int scale, const char* s, u32 rgba) {
    float x0 = x;
    for (; *s; ++s, x += 8.0f * (float)scale) {
        u8 c = (u8)*s;
        if (c != ' ')
            quad(l, x, y, 8.0f * (float)scale, 16.0f * (float)scale, SNX_UI_FONT_X + c % 16 * 8,
                 SNX_UI_FONT_Y + c / 16 * 16, 8, 16, rgba);
    }
    return x - x0;
}

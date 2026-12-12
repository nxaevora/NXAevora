/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* What a fatal error's box (overlay.c's panel, drawn by sdl3.c) is made of: quads of one small atlas, the menu's 8x16
   CP437 font with a white block for plain fills under it, made in code when the box opens */
#ifndef SNX_UI_H
#define SNX_UI_H
#include "common/cpu/aarch64/cpu.h"

typedef struct {
    float x, y, w, h; /* where, in the pixels of the picture drawn on */
    u16 u, v, uw, vh; /* the atlas texels drawn there */
    u32 rgba;         /* each texel times this colour, R G B A from the low byte */
} SnxUiQuad;
typedef struct {
    SnxUiQuad* q;
    int n, max; /* quads past max are dropped */
} SnxUiList;

/* the atlas: glyph c at SNX_UI_FONT_X + c % 16 * 8, SNX_UI_FONT_Y + c / 16 * 16, and 4x4 white texels under them */
#define SNX_UI_ATLAS_WIDTH  128
#define SNX_UI_ATLAS_HEIGHT 260
#define SNX_UI_FONT_X       0
#define SNX_UI_FONT_Y       0
#define SNX_UI_WHITE_X      0
#define SNX_UI_WHITE_Y      256

/* a plain rectangle */
void ui_fill(SnxUiList* l, float x, float y, float w, float h, u32 rgba);
/* ASCII text, 0xFE the font's square, in 8x16 glyphs at a whole scale; returns the width drawn */
float ui_text(SnxUiList* l, float x, float y, int scale, const char* s, u32 rgba);

/* The atlas, SNX_UI_ATLAS_WIDTH x SNX_UI_ATLAS_HEIGHT texels, each 0 or opaque white (the same in any byte order, and
   premultiplied as it is): ui_atlas_make takes ui_lock itself, and ui_atlas and ui_atlas_done do not, so their caller
   must hold ui_lock. version counts the atlases made, 0 for none yet */
void ui_atlas_make(void);
const u32* ui_atlas(int* w, int* h, u32* version);
void ui_atlas_done(void);

/* the controls and the menu change on the main thread while the renderer draws them on its own: both under this */
void ui_lock(void);
void ui_unlock(void);
#endif

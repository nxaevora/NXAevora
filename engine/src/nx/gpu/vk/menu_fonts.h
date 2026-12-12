/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The engine menu's font sources (menu_fonts.c): each menu font is a file in the data folder, or else the copy compiled
   into the program, or else none */
#ifndef SNX_MENU_FONTS_H
#define SNX_MENU_FONTS_H
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char* path;          /* a font file in the data folder, NULL for none */
    const unsigned char* data; /* the compiled-in copy, NULL for none */
    size_t size;               /* data's bytes */
} ImguiGlueFont;

/* The source of one menu font: path when the data folder has the file, else data when it has bytes, else none. Pure:
   it reads no file and keeps no state */
ImguiGlueFont snx_menu_font_source(const char* path, int file_exists, const unsigned char* data, size_t size);

#ifdef __cplusplus
}
#endif
#endif

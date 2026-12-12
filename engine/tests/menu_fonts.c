/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The engine menu's font source rule (gpu/vk/menu_fonts.c): a file in the data folder wins, else the compiled-in copy,
   else no font; and each compiled-in copy has bytes */
#include "nx/gpu/vk/menu_fonts.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const unsigned char snx_font_latin[], snx_font_japanese[], snx_font_icons[];
extern const size_t snx_font_latin_size, snx_font_japanese_size, snx_font_icons_size;

static unsigned checks;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(x)) {                                                                                                    \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                                                    \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

int main(void) {
    static const char kPath[] = "fonts/Roboto-Variable.ttf";
    static const unsigned char kBlock[] = {0x00, 0x01, 0x00, 0x00};
    ImguiGlueFont font;

    font = snx_menu_font_source(kPath, 1, kBlock, sizeof kBlock);
    CHECK(font.path == kPath && font.data == NULL && font.size == 0);

    font = snx_menu_font_source(kPath, 0, kBlock, sizeof kBlock);
    CHECK(font.path == NULL && font.data == kBlock && font.size == sizeof kBlock);

    font = snx_menu_font_source(kPath, 0, NULL, 0);
    CHECK(font.path == NULL && font.data == NULL && font.size == 0);

    font = snx_menu_font_source(NULL, 1, kBlock, sizeof kBlock);
    CHECK(font.path == NULL && font.data == kBlock && font.size == sizeof kBlock);

    font = snx_menu_font_source(kPath, 0, kBlock, 0);
    CHECK(font.path == NULL && font.data == NULL && font.size == 0);

    CHECK(snx_font_latin_size > 0);
    CHECK(snx_font_japanese_size > 0);
    CHECK(snx_font_icons_size > 0);

    printf("Menu fonts: %u checks passed\n", checks);
    return 0;
}

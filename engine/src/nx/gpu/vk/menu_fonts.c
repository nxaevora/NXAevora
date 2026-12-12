/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The engine menu's font source rule (menu_fonts.h) */
#include "nx/gpu/vk/menu_fonts.h"

ImguiGlueFont snx_menu_font_source(const char* path, int file_exists, const unsigned char* data, size_t size) {
    ImguiGlueFont font = {NULL, NULL, 0};
    if (file_exists && path != NULL) {
        font.path = path;
    } else if (data != NULL && size != 0) {
        font.data = data;
        font.size = size;
    }
    return font;
}

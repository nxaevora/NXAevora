/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The user picture's drawing: Wimsy in Fuddles' colours (dist/splash), compiled in as SVG text (cmake/splash.cmake) and
   drawn by lunasvg (picture.cpp) for a game's user picture or the game menu's */
#ifndef SNX_COMMON_UTILITIES_PICTURE_H
#define SNX_COMMON_UTILITIES_PICTURE_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char* name; /* its file's, without .svg */
    const char* text;
    size_t size;
} SnxSplashSvg;
extern const SnxSplashSvg snx_splash_svgs[];
extern const int snx_splash_svg_count;

/* the drawing named name (its file's, without .svg) filling a side x side square over white, as a JPEG of the
   quality given (1 to 100), handed out through write in pieces; 0 when written */
typedef void (*SnxSplashWrite)(void* closure, void* data, int size);
int snx_splash_jpeg(const char* name, int side, int quality, SnxSplashWrite write, void* closure);

/* a user's picture filling a side x side square of pixels, ARGB8888 with the alpha premultiplied, stride bytes a row:
   the middle square of the JPEG (size bytes), or with none Wimsy in Fuddles' colours over white, as acc gives a game.
   round: cut to the circle the square holds, the rest transparent. 0 when drawn; 1 for a JPEG that does not decode */
int snx_splash_picture(const void* jpeg, size_t size, int side, int round, void* pixels, int stride);
#ifdef __cplusplus
}
#endif
#endif

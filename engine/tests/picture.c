/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The user picture (snx_splash_picture): a JPEG's middle square, square or round, and Wimsy in Fuddles' colours over
   white with none. snx_splash_svgs: the drawings compiled in, each the SVG text without its metadata and comments */
#include "common/utilities/picture.h"
#include <stdint.h>
#include <plutovg.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* a JPEG of w x h, its first half (the left one if wide, the top one if tall) red and the rest blue */
typedef struct {
    unsigned char data[16384];
    int size;
} Jpeg;
static void jpeg_write(void* closure, void* data, int size) {
    Jpeg* j = closure;
    assert(j->size + size <= (int)sizeof j->data);
    memcpy(j->data + j->size, data, (size_t)size);
    j->size += size;
}
static void halves(Jpeg* j, int w, int h) {
    plutovg_surface_t* s = plutovg_surface_create(w, h);
    plutovg_canvas_t* c = plutovg_canvas_create(s);
    plutovg_canvas_set_rgba(c, 0, 0, 1, 1);
    plutovg_canvas_fill_rect(c, 0, 0, (float)w, (float)h);
    plutovg_canvas_set_rgba(c, 1, 0, 0, 1);
    plutovg_canvas_fill_rect(c, 0, 0, w > h ? w / 2.0f : (float)w, w > h ? (float)h : h / 2.0f);
    plutovg_canvas_destroy(c);
    j->size = 0;
    assert(plutovg_surface_write_to_jpg_stream(s, jpeg_write, j, 95));
    plutovg_surface_destroy(s);
}
enum { SIDE = 40 };
/* pixel x, y of a side-wide picture is r, g, b (within a JPEG's error) at alpha a */
static int is(const uint32_t* p, int side, int x, int y, int r, int g, int b, int a) {
    uint32_t v = p[y * side + x];
    return abs((int)(v >> 16 & 255) - r) < 48 && abs((int)(v >> 8 & 255) - g) < 48 && abs((int)(v & 255) - b) < 48 &&
           abs((int)(v >> 24) - a) < 8;
}
static void pictures(uint32_t* p) {
    Jpeg j;
    int x, white = 0;
    /* a wide one keeps its middle square: red on the left, blue on the right, every pixel opaque */
    halves(&j, 64, 32);
    assert(!snx_splash_picture(j.data, (size_t)j.size, SIDE, 0, p, SIDE * 4));
    assert(is(p, SIDE, 8, 20, 255, 0, 0, 255) && is(p, SIDE, 32, 20, 0, 0, 255, 255));
    assert(is(p, SIDE, 0, 0, 255, 0, 0, 255) && is(p, SIDE, SIDE - 1, SIDE - 1, 0, 0, 255, 255));
    /* round: the corners are transparent, the middle is not, and nothing outside the circle shows */
    assert(!snx_splash_picture(j.data, (size_t)j.size, SIDE, 1, p, SIDE * 4));
    assert(!(p[0] >> 24) && !(p[SIDE - 1] >> 24) && !(p[SIDE * SIDE - 1] >> 24));
    assert(is(p, SIDE, 8, 20, 255, 0, 0, 255) && is(p, SIDE, 32, 20, 0, 0, 255, 255));
    /* a tall one: red on top, blue under it */
    halves(&j, 32, 64);
    assert(!snx_splash_picture(j.data, (size_t)j.size, SIDE, 0, p, SIDE * 4));
    assert(is(p, SIDE, 20, 8, 255, 0, 0, 255) && is(p, SIDE, 20, 32, 0, 0, 255, 255));
    /* none: Wimsy over white, its corners white and opaque, or transparent cut round */
    assert(!snx_splash_picture(NULL, 0, SIDE, 0, p, SIDE * 4));
    assert(is(p, SIDE, 0, 0, 255, 255, 255, 255));
    for (x = 0; x < SIDE * SIDE; ++x) white += (p[x] & 0xFFFFFFu) == 0xFFFFFFu;
    assert(white < SIDE * SIDE * 9 / 10); /* Wimsy is there */
    assert(!snx_splash_picture(NULL, 0, SIDE, 1, p, SIDE * 4) && !(p[0] >> 24));
    /* a JPEG that does not decode, and what is no picture, say so */
    memset(j.data + 2, 0x55, 64);
    assert(snx_splash_picture(j.data, 66, SIDE, 0, p, SIDE * 4));
    assert(snx_splash_picture(NULL, 0, 0, 0, p, 0) && snx_splash_picture(NULL, 0, SIDE, 0, p, SIDE * 4 - 1));
    puts("pictures: a JPEG's middle square, square or round, Wimsy for none");
}

int main(void) {
    int i, k;
    uint32_t* pixels = malloc(SIDE * SIDE * 4);
    assert(pixels);
    /* the drawings compiled in: Wimsy in Fuddles' colours first, each the SVG text without its metadata and comments */
    assert(snx_splash_svg_count >= 1 && !strcmp(snx_splash_svgs[0].name, "wimsy-fuddles"));
    for (i = 0; i < snx_splash_svg_count; ++i) {
        const SnxSplashSvg* svg = &snx_splash_svgs[i];
        char* text = malloc(svg->size + 1);
        assert(text);
        memcpy(text, svg->text, svg->size);
        text[svg->size] = 0;
        assert(!strncmp(text, "<svg ", 5) && !strcmp(text + svg->size - 6, "</svg>"));
        assert(!strstr(text, "<metadata") && !strstr(text, "<!--") && !strstr(text, "\n"));
        for (k = 0; k < i; ++k) assert(strcmp(snx_splash_svgs[k].name, svg->name));
        free(text);
    }
    pictures(pixels);
    free(pixels);
    return 0;
}

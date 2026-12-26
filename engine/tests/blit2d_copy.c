/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#include <assert.h>
#include <stddef.h>
#include "nx/gpu/vk/blit2d_copy.h"

static void check_parse(void) {
    const struct {
        const char* value;
        int enabled, bad;
    } cases[] = {
        {NULL, 0, 0}, {"", 0, 0}, {"0", 0, 0}, {"1", 1, 0}, {"2", 2, 0}, {"3", 0, 1}, {"20", 0, 1}, {"-1", 0, 1},
        {"01", 0, 1}, {"10", 0, 1}, {"1 ", 0, 1}, {" 1", 0, 1}, {"+1", 0, 1}, {"true", 0, 1}};
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        int bad = -1;
        assert(vk_blit2d_copy_parse(cases[i].value, &bad) == cases[i].enabled);
        assert(bad == cases[i].bad);
        assert(vk_blit2d_copy_parse(cases[i].value, NULL) == cases[i].enabled);
    }
}

static void check_rect(void) {
    assert(vk_blit2d_rect_unscaled(0, 0, 1920, 1080, 0, 0, 1920, 1080));
    assert(vk_blit2d_rect_unscaled(3, 5, 10, 14, 17, 21, 24, 30));
    assert(vk_blit2d_rect_unscaled(0, 0, INT32_MAX, INT32_MAX, 0, 0, INT32_MAX, INT32_MAX));
    assert(vk_blit2d_rect_unscaled(INT32_MAX - 1, 4, INT32_MAX, 5, 0, 0, 1, 1));
    assert(!vk_blit2d_rect_unscaled(-1, 0, 1, 2, 0, 0, 2, 2));
    assert(!vk_blit2d_rect_unscaled(0, -1, 2, 1, 0, 0, 2, 2));
    assert(!vk_blit2d_rect_unscaled(0, 0, 2, 2, -1, 0, 1, 2));
    assert(!vk_blit2d_rect_unscaled(0, 0, 2, 2, 0, -1, 2, 1));
    assert(!vk_blit2d_rect_unscaled(INT32_MIN, 0, INT32_MAX, 2, 0, 0, 2, 2));
    assert(!vk_blit2d_rect_unscaled(1, 0, 1, 2, 3, 0, 3, 2));
    assert(!vk_blit2d_rect_unscaled(0, 1, 2, 1, 0, 3, 2, 3));
    assert(!vk_blit2d_rect_unscaled(2, 0, 1, 2, 4, 0, 3, 2));
    assert(!vk_blit2d_rect_unscaled(0, 2, 2, 1, 0, 4, 2, 3));
    assert(!vk_blit2d_rect_unscaled(0, 0, 2, 2, 0, 0, 1, 2));
    assert(!vk_blit2d_rect_unscaled(0, 0, 2, 2, 0, 0, 2, 3));
}

static void check_depth_shader(void) {
    assert(vk_blit2d_depth_extents_ok(1920, 1080, 480, 270));
    assert(vk_blit2d_depth_extents_ok(65535, 65535, 65535, 65535));
    for (unsigned i = 0; i < 4; i++) {
        uint32_t dims[4] = {1, 1, 1, 1};
        dims[i] = 65536;
        assert(!vk_blit2d_depth_extents_ok(dims[0], dims[1], dims[2], dims[3]));
        dims[i] = 0;
        assert(!vk_blit2d_depth_extents_ok(dims[0], dims[1], dims[2], dims[3]));
    }

    for (int mode = 0; mode <= 2; mode++) {
        assert(vk_blit2d_use_depth_copy(mode, 1, 1) == (mode != 0));
        assert(vk_blit2d_use_color_copy(mode, 1, 1, 1) == (mode != 0));
        for (unsigned mask = 0; mask < 512; mask++) {
            int unscaled = mask & 1, blit = mask & 2, sampled = mask & 4, attachment = mask & 8;
            int single = mask & 16, full = mask & 32, defined = mask & 64;
            int stencil = mask & 128, transfer = mask & 256;
            int expected = (!stencil || transfer) && mode == 2 && (mask & 31) == 28 && (full || defined);
            assert(vk_blit2d_use_depth_shader(mode, unscaled, blit, sampled, attachment, transfer, single,
                                               full, defined, stencil) == expected);
        }
    }
}

int main(void) {
    check_depth_shader();
    check_parse();
    check_rect();
    for (unsigned mask = 0; mask < 16; mask++) {
        int enabled = mask & 1, unscaled = (mask >> 1) & 1, xfer = (mask >> 2) & 1, compatible = mask >> 3;
        assert(vk_blit2d_use_depth_copy(enabled, unscaled, xfer) == ((mask & 7) == 7));
        assert(vk_blit2d_use_color_copy(enabled, unscaled, compatible, xfer) == (mask == 15));
    }
    return 0;
}

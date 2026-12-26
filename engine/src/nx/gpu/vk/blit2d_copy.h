/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#pragma once
#include <stdint.h>

static inline int vk_blit2d_copy_parse(const char* value, int* bad) {
    if (bad) *bad = 0;
    if (!value || !*value || (value[0] == '0' && !value[1])) return 0;
    if ((value[0] == '1' || value[0] == '2') && !value[1]) return value[0] - '0';
    if (bad) *bad = 1;
    return 0;
}

static inline int vk_blit2d_rect_unscaled(int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                                          int32_t dx, int32_t dy, int32_t X1, int32_t Y1) {
    if (x0 < 0 || y0 < 0 || dx < 0 || dy < 0) return 0;
    if (x1 <= x0 || y1 <= y0 || X1 <= dx || Y1 <= dy) return 0;
    return (x1 - x0) == (X1 - dx) && (y1 - y0) == (Y1 - dy);
}

static inline int vk_blit2d_use_depth_copy(int enabled, int unscaled, int xfer_ok) {
    return enabled && unscaled && xfer_ok;
}

static inline int vk_blit2d_use_color_copy(int enabled, int unscaled, int same_or_raw_bytes, int xfer_ok) {
    return enabled && unscaled && same_or_raw_bytes && xfer_ok;
}

static inline int vk_blit2d_use_depth_shader(int mode, int unscaled, int has_blit, int sampled_ok, int ds_att_ok,
                                             int transfer_dst_ok, int single_layer, int full_cover, int dst_defined,
                                             int stencil) {
    return mode >= 2 && !unscaled && !has_blit && sampled_ok && ds_att_ok && (!stencil || transfer_dst_ok) &&
           single_layer && (full_cover || dst_defined);
}

/* The shader computes pixel * source + source / 2 in 32 bits on each axis. */
static inline int vk_blit2d_depth_extents_ok(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh) {
    return sw && sh && dw && dh && sw <= UINT16_MAX && sh <= UINT16_MAX && dw <= UINT16_MAX && dh <= UINT16_MAX;
}

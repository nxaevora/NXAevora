// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
#ifndef NX_GPU_VK_SRC_FAST_H
#define NX_GPU_VK_SRC_FAST_H

#include <string.h>

/* A page match alone does not establish a byte overlap. Mapping failures still count as possible hits. */
static inline int vk_src_fast_parse(const char* v, int* bad) {
    if (bad) *bad = 0;
    if (!v) return 1;
    if (!*v || strcmp(v, "0") == 0) return 0;
    if (strcmp(v, "1") == 0) return 1;
    if (bad) *bad = 1;
    return 0;
}

static inline int vk_src_fast_empty_miss(int enabled, int has_byte_hit) {
    return enabled != 0 && !has_byte_hit;
}

#endif

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
#ifndef NX_GPU_VK_OWN_DEFER_H
#define NX_GPU_VK_OWN_DEFER_H

#include <stdint.h>
#include <string.h>

/* Bit 0 keeps small copies out of an open pass. Bit 1 waits longer for small ranges to stabilize. */
enum { OWN_DEFER_SMALL = 4096, OWN_DEFER_CHECKS = 8, OWN_NORMAL_CHECKS = 2 };

static inline int vk_own_defer_parse(const char* v, int* bad) {
    if (bad) *bad = 0;
    if (!v) return 3;
    if (!*v || strcmp(v, "0") == 0) return 0;
    if (v[0] >= '1' && v[0] <= '3' && !v[1]) return v[0] - '0';
    if (bad) *bad = 1;
    return 0;
}

static inline int vk_own_should_promote(int mode, uint32_t stable, uint64_t len, uint64_t patch_min, int ww_on,
                                        int rp_open) {
    if ((mode & 1) && rp_open && len < patch_min) return 0;
    const uint32_t min_stable = ((mode & 2) && len < OWN_DEFER_SMALL) ? OWN_DEFER_CHECKS : OWN_NORMAL_CHECKS;
    return stable >= min_stable || (len >= patch_min && ww_on);
}

#endif

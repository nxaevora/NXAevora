// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
/* The guest shader layout, stage offsets and bind reuse without Vulkan. */
#include "nx/gpu/vk/dyn_ubo.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d failed: %s\n", __LINE__, #x); exit(1); } } while (0)

static void modes(void) {
    const char* inputs[] = {NULL, "", "0", "1", "2", "3", "4", "00", "-1", " 2", "3 ", "0x1"};
    const int expected[] = {3, 0, 0, 1, 2, 3, 0, 0, 0, 0, 0, 0};
    for (unsigned i = 0; i < sizeof inputs / sizeof *inputs; i++) {
        int bad = -1;
        CHECK(vk_dyn_ubo_parse(inputs[i], &bad) == expected[i]);
        CHECK(bad == (i > 5));
    }
    const unsigned masks[] = {0, 0x40, 0x60, 0x61};
    CHECK(VK_POOL_TYPES_MAX == 6 && VK_DYN_UBO_MAX_PER_STAGE == 4);
    for (int mode = 0; mode <= 3; mode++) {
        CHECK(vk_dyn_ubo_mask(mode) == masks[mode]);
        CHECK(vk_dyn_ubo_count(mode) == (unsigned)mode);
        CHECK(vk_dyn_ubo_pool_types(mode) == (mode ? 6u : 5u));
        int next = 0;
        for (unsigned slot = 0; slot < 18; slot++) {
            int index = masks[mode] >> slot & 1 ? next++ : -1;
            CHECK(vk_dyn_ubo_index(mode, slot) == index);
        }
        CHECK(vk_dyn_ubo_index(mode, UINT32_MAX) == -1);
        for (unsigned stages = 2; stages <= 5; stages += 3) {
            unsigned need = stages * (unsigned)mode;
            CHECK(vk_dyn_ubo_fits_limit(mode, stages, need));
            if (need) CHECK(!vk_dyn_ubo_fits_limit(mode, stages, need - 1));
        }
    }
    CHECK(vk_dyn_ubo_fits_limit(1, 5, 8));
    CHECK(!vk_dyn_ubo_fits_limit(3, 5, 8));
    CHECK(!vk_dyn_ubo_fits_limit(3, UINT32_MAX, UINT32_MAX));
}

static void split(void) {
    const uint64_t values[] = {0, 256, 0xffffff00, 0x100000000ull, 0x100000100ull, UINT64_MAX - 255};
    for (unsigned i = 0; i < sizeof values / sizeof *values; i++) {
        uint64_t base;
        uint32_t dyn;
        vk_dyn_ubo_split_offset(values[i], &base, &dyn);
        CHECK(base + dyn == values[i] && dyn == (uint32_t)values[i]);
        CHECK(!(base & 255) && !(dyn & 255));
    }
}

static void binds(void) {
    for (int mode = 0; mode <= 3; mode++) {
        uint32_t nd = vk_dyn_ubo_count(mode);
        uint32_t offsets[6] = {0}, last[6] = {0};
        /* A VS using cb6 and FS using cb0. Unused dynamic slots still count and stay zero. */
        uint64_t vs = 0x100000100ull, fs = 512;
        CHECK(vk_dyn_ubo_offset(mode, 6, &vs, offsets) == (mode != 0));
        CHECK(vk_dyn_ubo_offset(mode, 0, &fs, offsets + nd) == (mode == 3));
        CHECK(vs == (mode ? 0x100000000ull : 0x100000100ull));
        CHECK(fs == (mode == 3 ? 0u : 512u));
        for (unsigned i = 0; i < 6; i++)
            CHECK(offsets[i] == (i + 1 == nd ? 256u : mode == 3 && i == nd ? 512u : 0u));
        CHECK(vk_dyn_ubo_changed(last, offsets, 2 * nd) == (mode != 0));
        memcpy(last, offsets, sizeof last);
        CHECK(!vk_dyn_ubo_changed(last, offsets, 2 * nd));
        /* Same descriptor handles, different offset in the last binding of the second set. */
        fs = 768;
        vk_dyn_ubo_offset(mode, 6, &fs, offsets + nd);
        CHECK(!vk_dyn_ubo_changed(last, offsets, nd));
        CHECK(vk_dyn_ubo_changed(last, offsets, 2 * nd) == (mode != 0));
        CHECK(vk_dyn_ubo_changed(last + nd, offsets + nd, nd) == (mode != 0));
        uint64_t other = 0x100000800ull;
        CHECK(!vk_dyn_ubo_offset(mode, 4, &other, offsets) && other == 0x100000800ull);
    }
}

int main(void) {
    modes();
    split();
    binds();
    puts("dyn_ubo PASS");
    return 0;
}

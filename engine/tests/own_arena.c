// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
#include "nx/gpu/vk/own_arena.h"
#include "nx/gpu/vk/dyn_ubo.h"
#include <assert.h>
#include <stdio.h>

static OwnArena arena;

static void classes(void) {
    assert(OWN_BYTES == 64u * 1024 * 1024 && OWN_CLASSES == 9);
    assert(!own_capacity(0, 256) && !own_capacity(65537, 256) && !own_capacity(UINT64_MAX, 16));
    assert(!own_capacity(64, 0) && !own_capacity(64, 384) && !own_capacity(64, 131072));
    assert(own_capacity(1, 16) == 256 && own_capacity(256, 256) == 256 && own_capacity(257, 256) == 512);
    assert(own_capacity(65536, 256) == 65536 && !own_capacity(144u * 1024, 256));
    for (unsigned al = 16; al <= 65536; al *= 2) {
        own_reset(&arena);
        uint32_t off, end = 0;
        for (unsigned len = 1; len <= 65536; len *= 2) {
            uint32_t cap = own_capacity(len, al);
            assert(cap >= 256 && cap >= al && cap >= len && !(cap & (cap - 1)));
            assert(own_take(&arena, cap, &off) && off == end && !(off % al));
            end += cap;
        }
    }
}

static void retirement(void) {
    const uint64_t submit = UINT64_C(0x100000001);
    for (unsigned cap = 256; cap <= 65536; cap *= 2) {
        own_reset(&arena);
        uint32_t off = 7;
        assert(!own_take(&arena, 128, &off));
        assert(!own_take(&arena, 0, &off) && !own_take(&arena, 384, &off) && !own_take(&arena, 131072, &off));
        for (unsigned pos = 0; pos < OWN_BYTES; pos += cap) {
            assert(own_take(&arena, cap, &off) && off == pos);
            own_retire(&arena, off, cap, submit + !!pos);
        }
        own_collect(&arena, submit - 1);
        assert(!own_take(&arena, cap, &off));
        own_collect(&arena, submit);
        assert(!own_take(&arena, cap == 256 ? 512 : 256, &off));
        assert(own_take(&arena, cap, &off) && !off && !own_take(&arena, cap, &off));
        own_collect(&arena, submit + 1);
        assert(!arena.head && !arena.tail);
        for (unsigned pos = OWN_BYTES - cap; pos; pos -= cap)
            assert(own_take(&arena, cap, &off) && off == pos);
        assert(!own_take(&arena, cap, &off));
        own_retire(&arena, 0, cap, submit + 2);
        own_retire(&arena, cap, cap, submit + 3);
        own_collect(&arena, submit + 2);
        own_reset(&arena);
        own_collect(&arena, UINT64_MAX);
        assert(own_take(&arena, cap, &off) && off == 0);
        assert(own_take(&arena, cap, &off) && off == cap);
    }
}

static void layouts(void) {
    for (int mode = 0; mode <= 3; ++mode) {
        for (int on = 0; on <= 1; ++on) {
            int split = on && mode == 3;
            assert(vk_dyn_ubo_max_count(mode, on) == (unsigned)(split ? 4 : mode));
            unsigned total = 0;
            for (int s = 0; s < 5; ++s) {
                unsigned mask = split ? (s == 0 ? 0x261 : s == 1 ? 0x61 : 0) : vk_dyn_ubo_mask(mode);
                assert(vk_dyn_ubo_mask_stage(mode, s, on) == mask);
                uint32_t offsets[4] = {0};
                unsigned count = 0;
                for (unsigned slot = 0; slot < 18; ++slot) {
                    uint64_t off = (UINT64_C(1) << 32) + (slot + 1) * 256;
                    uint64_t original = off;
                    int dynamic = !!(mask & (1u << slot));
                    assert(vk_dyn_ubo_index_stage(mode, s, on, slot) == (dynamic ? (int)count : -1));
                    assert(vk_dyn_ubo_offset_stage(mode, s, on, slot, &off, offsets) == dynamic);
                    if (dynamic) {
                        assert(off == (UINT64_C(1) << 32) && off + offsets[count] == original);
                        count++;
                    } else assert(off == original);
                    if (split && !s && slot == 7) assert(!offsets[3]); /* compute stops here */
                }
                assert(vk_dyn_ubo_index_stage(mode, s, on, UINT32_MAX) == -1);
                assert(count == vk_dyn_ubo_count_stage(mode, s, on));
                total += count;
                assert(vk_dyn_ubo_total_sets(mode, s + 1, on) == total);
                assert(vk_dyn_ubo_fits_limit_stage(mode, s + 1, on, total));
                if (total) assert(!vk_dyn_ubo_fits_limit_stage(mode, s + 1, on, total - 1));
            }
        }
    }
    assert(vk_dyn_ubo_total_sets(3, 5, 1) == 7 && vk_dyn_ubo_fits_limit_stage(3, 5, 1, 8));
    assert(!vk_dyn_ubo_fits_limit_stage(3, 5, 0, 8));
}

int main(void) {
    classes();
    retirement();
    layouts();
    puts("own_arena passed");
    return 0;
}

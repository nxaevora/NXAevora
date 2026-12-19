// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
#include "nx/gpu/vk/own_defer.h"

#include <stdio.h>

static int g_fail;

static void check(int ok, const char* msg) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", msg);
        g_fail++;
    }
}

static void test_parse(void) {
    int bad = -1;
    check(vk_own_defer_parse(NULL, &bad) == 3 && !bad, "NULL -> 3");
    check(vk_own_defer_parse("", &bad) == 0 && !bad, "empty -> 0");
    check(vk_own_defer_parse("0", &bad) == 0 && !bad, "0 -> 0");
    check(vk_own_defer_parse("1", &bad) == 1 && !bad, "1 -> 1");
    check(vk_own_defer_parse("2", &bad) == 2 && !bad, "2 -> 2");
    check(vk_own_defer_parse("3", &bad) == 3 && !bad, "3 -> 3");
    check(vk_own_defer_parse("4", &bad) == 0 && bad, "4 -> invalid");
    check(vk_own_defer_parse("-1", &bad) == 0 && bad, "-1 -> invalid");
    check(vk_own_defer_parse("1x", &bad) == 0 && bad, "1x -> invalid");
    check(vk_own_defer_parse(" 1", &bad) == 0 && bad, "space -> invalid");
    check(vk_own_defer_parse("3", NULL) == 3, "NULL bad pointer ok");
}

static void test_mode0_parity(void) {
    const uint64_t patch_min = 256u << 10;
    const uint32_t stables[] = {0, 1, 2, 7, 8, 100};
    const uint64_t lens[] = {64, 512, 4095, 4096, 65536, patch_min - 1, patch_min, patch_min + 4096};
    for (size_t i = 0; i < sizeof(stables) / sizeof(stables[0]); i++) {
        for (size_t j = 0; j < sizeof(lens) / sizeof(lens[0]); j++) {
            for (int ww = 0; ww <= 1; ww++) {
                for (int rp = 0; rp <= 1; rp++) {
                    const int stock = stables[i] >= 2 || (lens[j] >= patch_min && ww);
                    const int got = vk_own_should_promote(0, stables[i], lens[j], patch_min, ww, rp);
                    check(got == stock, "mode=0 matches stock exactly");
                }
            }
        }
    }
}

static void test_bit0_rp_open(void) {
    const uint64_t patch_min = 256u << 10;
    check(vk_own_should_promote(1, 10, 1024, patch_min, 1, 1) == 0, "bit0 skips <PATCH_MIN while rp_open");
    check(vk_own_should_promote(1, 10, patch_min - 1, patch_min, 1, 1) == 0, "bit0 skips PATCH_MIN-1 while rp_open");
    check(vk_own_should_promote(1, 2, 1024, patch_min, 1, 0) == 1, "bit0 promotes <PATCH_MIN when !rp_open");
    check(vk_own_should_promote(1, 0, patch_min, patch_min, 1, 1) == 1, "bit0 still promotes >=PATCH_MIN w/ ww");
    check(vk_own_should_promote(1, 2, patch_min, patch_min, 0, 1) == 1, "bit0 still promotes >=PATCH_MIN w/ stable>=2");
    check(vk_own_should_promote(1, 1, patch_min, patch_min, 0, 1) == 0, "bit0 respects stable<2 when !ww");
}

static void test_bit1_small_threshold(void) {
    const uint64_t patch_min = 256u << 10;
    check(vk_own_should_promote(2, 2, 512, patch_min, 1, 0) == 0, "bit1 blocks <4KiB at stable=2");
    check(vk_own_should_promote(2, 7, 4095, patch_min, 1, 0) == 0, "bit1 blocks 4095B at stable=7");
    check(vk_own_should_promote(2, 8, 4095, patch_min, 1, 0) == 1, "bit1 promotes 4095B at stable=8");
    check(vk_own_should_promote(2, 2, 4096, patch_min, 1, 0) == 1, "bit1 keeps 4096B at stable=2");
    check(vk_own_should_promote(2, 8, 512, patch_min, 1, 1) == 1, "bit1 alone allows rp_open at stable=8");
}

static void test_combined_mode3(void) {
    const uint64_t patch_min = 256u << 10;
    check(vk_own_should_promote(3, 8, 512, patch_min, 1, 1) == 0, "mode3 skips <4KiB while rp_open");
    check(vk_own_should_promote(3, 7, 512, patch_min, 1, 0) == 0, "mode3 skips <4KiB at stable=7 even !rp_open");
    check(vk_own_should_promote(3, 8, 512, patch_min, 1, 0) == 1, "mode3 promotes <4KiB at stable=8 when !rp_open");
    check(vk_own_should_promote(3, 2, 4096, patch_min, 1, 0) == 1, "mode3 promotes 4KiB at stable=2 when !rp_open");
    check(vk_own_should_promote(3, 0, patch_min, patch_min, 1, 1) == 1, "mode3 promotes >=PATCH_MIN w/ ww even rp_open");
}

int main(void) {
    test_parse();
    test_mode0_parity();
    test_bit0_rp_open();
    test_bit1_small_threshold();
    test_combined_mode3();
    if (g_fail) {
        fprintf(stderr, "own_defer: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("own_defer: ok\n");
    return 0;
}

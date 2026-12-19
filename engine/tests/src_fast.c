// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
#include "nx/gpu/vk/src_fast.h"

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
    check(vk_src_fast_parse(NULL, &bad) == 1 && !bad, "NULL -> 1");
    check(vk_src_fast_parse("", &bad) == 0 && !bad, "empty -> 0");
    check(vk_src_fast_parse("0", &bad) == 0 && !bad, "0 -> 0");
    check(vk_src_fast_parse("1", &bad) == 1 && !bad, "1 -> 1");
    check(vk_src_fast_parse("2", &bad) == 0 && bad, "2 -> invalid");
    check(vk_src_fast_parse("-1", &bad) == 0 && bad, "-1 -> invalid");
    check(vk_src_fast_parse("1x", &bad) == 0 && bad, "1x -> invalid");
    check(vk_src_fast_parse(" 1", &bad) == 0 && bad, "space -> invalid");
    check(vk_src_fast_parse("1", NULL) == 1, "NULL bad pointer ok");
}

static void test_empty_miss(void) {
    check(vk_src_fast_empty_miss(0, 0) == 0, "disabled + no hit -> 0");
    check(vk_src_fast_empty_miss(0, 1) == 0, "disabled + hit -> 0");
    check(vk_src_fast_empty_miss(1, 0) == 1, "enabled + no hit -> 1");
    check(vk_src_fast_empty_miss(1, 1) == 0, "enabled + hit -> 0");
}

int main(void) {
    test_parse();
    test_empty_miss();
    if (g_fail) {
        fprintf(stderr, "src_fast: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("src_fast: ok\n");
    return 0;
}

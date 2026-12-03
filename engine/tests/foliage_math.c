/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The rules of the foliage light pass (gpu/vk/foliage_math.h): the leaf and grass masks, the id of an alpha byte, the
   class weight, the scene viewport, the bank sizes, the sun direction and the injection point. The expected values
   come from the caller's decisions, not from the code under test. */
#include "nx/gpu/vk/foliage_math.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The masks hold exactly the leaf ids, exactly the grass ids, and no bit in common; their OR is the material mask. */
static void test_masks(void) {
    const uint64_t leaf = foliage_leaf_mask();
    const uint64_t grass = foliage_grass_mask();
    const uint64_t leaf_expected = (UINT64_C(1) << 13) | (UINT64_C(1) << 17) | (UINT64_C(1) << 18);
    const uint64_t grass_expected = (UINT64_C(1) << 15) | (UINT64_C(1) << 19);
    assert(leaf == leaf_expected);
    assert(grass == grass_expected);
    assert((leaf & grass) == 0);
    assert((leaf | grass) == foliage_mask());
}

/* The mask holds exactly the five ids the pass changes, and the id test says yes for them and no for other ids. */
static void test_mask(void) {
    const uint64_t mask = foliage_mask();
    const uint32_t selected[5] = {13u, 15u, 17u, 18u, 19u};
    const uint32_t refused[6] = {0u, 2u, 7u, 10u, 14u, 63u};
    for (int i = 0; i < 5; ++i) assert(foliage_selected(mask, selected[i]) == 1);
    for (int i = 0; i < 6; ++i) assert(foliage_selected(mask, refused[i]) == 0);
    assert(foliage_selected(mask, 64u) == 0);
    const uint64_t expected = (UINT64_C(1) << 13) | (UINT64_C(1) << 15) | (UINT64_C(1) << 17) |
                              (UINT64_C(1) << 18) | (UINT64_C(1) << 19);
    assert(mask == expected);
}

/* The id of an alpha byte: its low six bits. */
static void test_id(void) {
    assert(foliage_id_from_byte(0x91u) == 17u);
    assert(foliage_id_from_byte(0xFFu) == 63u);
    assert(foliage_id_from_byte(0x0Du) == 13u);
}

/* The class weight: leaves 1.0 for 13, 17 and 18, grass 0.7 for 15 and 19, 0 for any other id. */
static void test_class_weight(void) {
    const uint32_t leaves[3] = {13u, 17u, 18u};
    const uint32_t grass[2] = {15u, 19u};
    const uint32_t other[3] = {0u, 14u, 63u};
    for (int i = 0; i < 3; ++i) assert(foliage_class_weight(leaves[i]) == 1.0f);
    for (int i = 0; i < 2; ++i) assert(foliage_class_weight(grass[i]) == 0.7f);
    for (int i = 0; i < 3; ++i) assert(foliage_class_weight(other[i]) == 0.0f);
}

/* The scene viewport: a normal viewport and a flipped one are accepted; a zero width, a zero height and NULL are
   refused. */
static void test_viewport(void) {
    const float normal[4] = {0.0f, 0.0f, 1920.0f, 1080.0f};
    const float flipped[4] = {0.0f, 1080.0f, 1920.0f, -1080.0f};
    const float zero_width[4] = {0.0f, 0.0f, 0.0f, 1080.0f};
    const float zero_height[4] = {0.0f, 0.0f, 1920.0f, 0.0f};
    assert(foliage_viewport_ok(normal) == 1);
    assert(foliage_viewport_ok(flipped) == 1);
    assert(foliage_viewport_ok(zero_width) == 0);
    assert(foliage_viewport_ok(zero_height) == 0);
    assert(foliage_viewport_ok(NULL) == 0);
}

/* The bank sizes: bank 3 needs 0x960 bytes and bank 4 needs 0x140; one byte less is too small. */
static void test_banks(void) {
    assert(foliage_bank3_ok(0x960u) == 1);
    assert(foliage_bank3_ok(0x95Fu) == 0);
    assert(foliage_bank4_ok(0x140u) == 1);
    assert(foliage_bank4_ok(0x13Fu) == 0);
    assert(foliage_bank1_ok(4u) == 1);
    assert(foliage_bank1_ok(3u) == 0);
}

/* The sun vector: a zero vector and a vector shorter than the epsilon are refused, and (0, -2, 0) gives (0, -1, 0). */
static void test_sun(void) {
    float out[3];
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    const float tiny[3] = {FOLIAGE_SUN_EPSILON * 0.5f, 0.0f, 0.0f};
    const float down[3] = {0.0f, -2.0f, 0.0f};
    assert(foliage_sun(zero, out) == 0);
    assert(foliage_sun(tiny, out) == 0);
    assert(foliage_sun(NULL, out) == 0);
    assert(foliage_sun(down, NULL) == 0);
    assert(foliage_sun(down, out) == 1);
    assert(out[0] == 0.0f);
    assert(out[1] == -1.0f);
    assert(out[2] == 0.0f);
}

/* The injection rule: a later pass with the same colour 0 and depth fires; the lit pass itself, an earlier pass, or
   another colour 0 or depth does not. A frame that already injected refuses every draw. */
static void test_inject(void) {
    const uint64_t color = 0x1000;
    const uint64_t depth = 0x2000;
    assert(foliage_inject(1, color, depth, 5, color, depth, 6, 0) == 1);
    assert(foliage_inject(1, color, depth, 5, color, depth, 6, 1) == 0);
    assert(foliage_inject(1, color, depth, 5, color, depth, 5, 0) == 0);
    assert(foliage_inject(1, color, depth, 5, color, depth, 4, 0) == 0);
    assert(foliage_inject(1, color, depth, 5, 0x1004, depth, 6, 0) == 0);
    assert(foliage_inject(1, color, depth, 5, color, 0x2004, 6, 0) == 0);
    assert(foliage_inject(0, color, depth, 5, color, depth, 6, 0) == 0);
    assert(foliage_inject(1, 0, depth, 5, 0, depth, 6, 0) == 0);
    assert(foliage_inject(1, color, 0, 5, color, 0, 6, 0) == 0);
}

/* The NO_INJECT rule: a capture and no match counts; a match, or no capture, does not. */
static void test_no_inject(void) {
    assert(foliage_no_inject(0, 0) == 0);
    assert(foliage_no_inject(0, 1) == 0);
    assert(foliage_no_inject(1, 0) == 1);
    assert(foliage_no_inject(1, 1) == 0);
}

/* The stats period: 299 frames is not due, 300 is due, and 0 is not. */
static void test_stats_due(void) {
    assert(foliage_stats_due(299) == 0);
    assert(foliage_stats_due(300) == 1);
    assert(foliage_stats_due(0) == 0);
}

/* The light check: a finite colour and intensity of 0 or more pass; a NaN, an infinity, a negative part and NULL
   fail. */
static void test_light_ok(void) {
    const float colour[3] = {1.0f, 0.9f, 0.8f};
    const float nan_colour[3] = {NAN, 0.9f, 0.8f};
    const float neg_colour[3] = {1.0f, -0.1f, 0.8f};
    const float nan_index2[3] = {1.0f, 0.9f, NAN};
    const float neg_index2[3] = {1.0f, 0.9f, -0.1f};
    const float neg_zero_colour[3] = {-0.0f, 0.9f, 0.8f};
    assert(foliage_light_ok(colour, 2.0f) == 1);
    assert(foliage_light_ok(colour, 0.0f) == 1);
    assert(foliage_light_ok(nan_colour, 2.0f) == 0);
    assert(foliage_light_ok(colour, INFINITY) == 0);
    assert(foliage_light_ok(neg_colour, 2.0f) == 0);
    assert(foliage_light_ok(colour, -0.1f) == 0);
    assert(foliage_light_ok(NULL, 2.0f) == 0);
    assert(foliage_light_ok(nan_index2, 2.0f) == 0);
    assert(foliage_light_ok(neg_index2, 2.0f) == 0);
    assert(foliage_light_ok(colour, NAN) == 0);
    assert(foliage_light_ok(neg_zero_colour, 2.0f) == 1);
    assert(foliage_light_ok(colour, -0.0f) == 1);
}

/* The debug mode: 0, 1 and 4 stay, and a value out of 0 to 4 gives 0. */
static void test_debug_mode(void) {
    assert(foliage_debug_mode(0) == 0);
    assert(foliage_debug_mode(1) == 1);
    assert(foliage_debug_mode(4) == 4);
    assert(foliage_debug_mode(-1) == 0);
    assert(foliage_debug_mode(5) == 0);
}

int main(void) {
    test_masks();
    test_mask();
    test_id();
    test_class_weight();
    test_viewport();
    test_banks();
    test_sun();
    test_inject();
    test_no_inject();
    test_stats_due();
    test_light_ok();
    test_debug_mode();
    puts("foliage_math: ok");
    return 0;
}

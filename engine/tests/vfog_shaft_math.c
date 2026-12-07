/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The rules of the screen-space radial sun shafts (gpu/vk/vfog_shaft_math.h): the direction to the sun, its screen
   position, the two fades, the source mask, the weight sum and the composite. The expected values come from the
   caller's decisions, not from the code under test. */
#include "nx/gpu/vk/vfog_shaft_math.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

static int close_to(float got, float want) { return fabsf(got - want) <= 1e-5f; }

/* stored (0, 0, 3) gives (0, 0, -1) and 1; stored (0, 0, 0) gives 0 and (0, 0, 0). A NULL pointer is refused. */
static void test_to_sun(void) {
    const float stored[3] = {0.0f, 0.0f, 3.0f};
    float out[3] = {9.0f, 9.0f, 9.0f};
    assert(vfog_shaft_to_sun(stored, out) == 1);
    assert(close_to(out[0], 0.0f) && close_to(out[1], 0.0f) && close_to(out[2], -1.0f));
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    out[0] = out[1] = out[2] = 9.0f;
    assert(vfog_shaft_to_sun(zero, out) == 0);
    assert(close_to(out[0], 0.0f) && close_to(out[1], 0.0f) && close_to(out[2], 0.0f));
    assert(vfog_shaft_to_sun(NULL, out) == 0);
    assert(vfog_shaft_to_sun(stored, NULL) == 0);
}

/* vp is the identity except row 3 = (0, 0, 1, 0), so clip.w = to_sun.z. Column-major: the row 3 words are the last
   element of each column. (0, 0, 1) gives uv (0.5, 0.5), w 1 and 1; (0, 0, -1) gives 0 and w -1; (2, 0, 1) clamps uv x. */
static void test_sun_uv(void) {
    const float vp[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0};
    float uv[2] = {9.0f, 9.0f};
    float w = 0.0f;
    const float front[3] = {0.0f, 0.0f, 1.0f};
    assert(vfog_shaft_sun_uv(vp, front, uv, &w) == 1);
    assert(close_to(uv[0], 0.5f) && close_to(uv[1], 0.5f) && close_to(w, 1.0f));
    const float behind[3] = {0.0f, 0.0f, -1.0f};
    uv[0] = uv[1] = 9.0f;
    w = 0.0f;
    assert(vfog_shaft_sun_uv(vp, behind, uv, &w) == 0);
    assert(close_to(uv[0], 0.5f) && close_to(uv[1], 0.5f) && close_to(w, -1.0f));
    const float right[3] = {2.0f, 0.0f, 1.0f};
    assert(vfog_shaft_sun_uv(vp, right, uv, &w) == 1);
    assert(close_to(uv[0], 0.999f) && close_to(uv[1], 0.5f));
    assert(vfog_shaft_sun_uv(NULL, front, uv, &w) == 0);
    assert(vfog_shaft_sun_uv(vp, front, NULL, &w) == 0);
}

/* w -0.1 gives 0, w 0 gives 0, w 0.075 gives 0.5, w 0.15 gives 1. */
static void test_behind_fade(void) {
    assert(close_to(vfog_shaft_behind_fade(-0.1f), 0.0f));
    assert(close_to(vfog_shaft_behind_fade(0.0f), 0.0f));
    assert(close_to(vfog_shaft_behind_fade(0.075f), 0.5f));
    assert(close_to(vfog_shaft_behind_fade(0.15f), 1.0f));
}

/* (0, 0) gives 1, (0.95, 0) gives 0.5, (1.05, 0) gives 0. */
static void test_edge_fade(void) {
    assert(close_to(vfog_shaft_edge_fade(0.0f, 0.0f), 1.0f));
    assert(close_to(vfog_shaft_edge_fade(0.95f, 0.0f), 0.5f));
    assert(close_to(vfog_shaft_edge_fade(1.05f, 0.0f), 0.0f));
}

/* depth 0, luma 2 gives 1; depth 0.5, luma 2 gives 0.25; depth 0, luma 0 gives 0; depth 0, luma 1 gives 0.5. */
static void test_source(void) {
    assert(close_to(vfog_shaft_source(0.0f, 2.0f), 1.0f));
    assert(close_to(vfog_shaft_source(0.5f, 2.0f), 0.25f));
    assert(close_to(vfog_shaft_source(0.0f, 0.0f), 0.0f));
    assert(close_to(vfog_shaft_source(0.0f, 1.0f), 0.5f));
}

/* n 1 gives 1; n 2, decay 0.5 gives 1.5; n 24, decay 0.96 gives 15.6147; n 0 gives 0. */
static void test_weight_sum(void) {
    assert(close_to(vfog_shaft_weight_sum(1, 0.5f), 1.0f));
    assert(close_to(vfog_shaft_weight_sum(2, 0.5f), 1.5f));
    assert(fabsf(vfog_shaft_weight_sum(24, 0.96f) - 15.6147f) <= 1e-3f);
    assert(close_to(vfog_shaft_weight_sum(0, 0.5f), 0.0f));
}

/* scene (0.1, 0.2, 0.3), shafts (1, 1, 1), sun (1, 0.5, 0), strength 2, fade 0.5 gives (1.1, 0.7, 0.3). */
static void test_composite(void) {
    const float scene[3] = {0.1f, 0.2f, 0.3f};
    const float shafts[3] = {1.0f, 1.0f, 1.0f};
    const float sun[3] = {1.0f, 0.5f, 0.0f};
    float out[3] = {0.0f, 0.0f, 0.0f};
    assert(vfog_shaft_composite(scene, shafts, sun, 2.0f, 0.5f, out) == 1);
    assert(close_to(out[0], 1.1f) && close_to(out[1], 0.7f) && close_to(out[2], 0.3f));
    assert(vfog_shaft_composite(NULL, shafts, sun, 2.0f, 0.5f, out) == 0);
    assert(vfog_shaft_composite(scene, shafts, sun, 2.0f, 0.5f, NULL) == 0);
}

int main(void) {
    test_to_sun();
    test_sun_uv();
    test_behind_fade();
    test_edge_fade();
    test_source();
    test_weight_sum();
    test_composite();
    puts("vfog_shaft_math: ok");
    return 0;
}

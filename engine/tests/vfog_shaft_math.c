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

/* The captured direction is valid when every element is finite and the length is not zero: (0, -0.793, 0.6) is valid;
   the zero vector, a NaN element and a NULL are not. */
static void test_dir_valid(void) {
    const float ok[3] = {0.0f, -0.793f, 0.6f};
    assert(vfog_shaft_dir_valid(ok) == 1);
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    assert(vfog_shaft_dir_valid(zero) == 0);
    const float nan_y[3] = {0.0f, NAN, 0.6f};
    assert(vfog_shaft_dir_valid(nan_y) == 0);
    assert(vfog_shaft_dir_valid(NULL) == 0);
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

/* vp is the identity except row 3 = (0, 0, 1, 0), so clip.w = to_sun.z. (2, 0, 1) gives ndc (2, 0), w 1 and 1, not
   clamped; (0, 0, -1) gives 0, w -1 and ndc (0, 0). */
static void test_sun_ndc(void) {
    const float vp[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0};
    float ndc[2] = {9.0f, 9.0f};
    float w = 0.0f;
    const float front[3] = {2.0f, 0.0f, 1.0f};
    assert(vfog_shaft_sun_ndc(vp, front, ndc, &w) == 1);
    assert(close_to(ndc[0], 2.0f) && close_to(ndc[1], 0.0f) && close_to(w, 1.0f));
    const float behind[3] = {0.0f, 0.0f, -1.0f};
    ndc[0] = ndc[1] = 9.0f;
    w = 0.0f;
    assert(vfog_shaft_sun_ndc(vp, behind, ndc, &w) == 0);
    assert(close_to(ndc[0], 0.0f) && close_to(ndc[1], 0.0f) && close_to(w, -1.0f));
    /* A NULL pointer is refused and changes nothing. A NaN clip.w gives 0 and ndc (0, 0), and w stays clip.w, NaN. */
    ndc[0] = ndc[1] = 9.0f;
    w = 9.0f;
    assert(vfog_shaft_sun_ndc(NULL, front, ndc, &w) == 0);
    assert(vfog_shaft_sun_ndc(vp, NULL, ndc, &w) == 0);
    assert(vfog_shaft_sun_ndc(vp, front, NULL, &w) == 0);
    assert(vfog_shaft_sun_ndc(vp, front, ndc, NULL) == 0);
    assert(close_to(ndc[0], 9.0f) && close_to(ndc[1], 9.0f) && close_to(w, 9.0f));
    const float nan_z[3] = {0.0f, 0.0f, NAN};
    ndc[0] = ndc[1] = 9.0f;
    w = 9.0f;
    assert(vfog_shaft_sun_ndc(vp, nan_z, ndc, &w) == 0);
    assert(close_to(ndc[0], 0.0f) && close_to(ndc[1], 0.0f) && isnan(w));
}

/* viewport (0, 0, 100, 50), extent (200, 100), uv (0.5, 0.5) gives (0.25, 0.25); viewport (0, 50, 100, -50), extent
   (100, 50), uv (0.5, 0.25) gives (0.5, 0.75); extent width 0 gives 0. A NULL pointer, a non-finite or negative extent,
   or a zero or non-finite viewport size gives 0 and changes nothing. */
static void test_scene_uv(void) {
    const float vp_a[4] = {0.0f, 0.0f, 100.0f, 50.0f};
    const float uv_a[2] = {0.5f, 0.5f};
    float out[2] = {9.0f, 9.0f};
    assert(vfog_shaft_scene_uv(vp_a, uv_a, 200.0f, 100.0f, out) == 1);
    assert(close_to(out[0], 0.25f) && close_to(out[1], 0.25f));
    const float vp_b[4] = {0.0f, 50.0f, 100.0f, -50.0f};
    const float uv_b[2] = {0.5f, 0.25f};
    out[0] = out[1] = 9.0f;
    assert(vfog_shaft_scene_uv(vp_b, uv_b, 100.0f, 50.0f, out) == 1);
    assert(close_to(out[0], 0.5f) && close_to(out[1], 0.75f));
    assert(vfog_shaft_scene_uv(vp_a, uv_a, 0.0f, 100.0f, out) == 0);
    out[0] = out[1] = 9.0f;
    assert(vfog_shaft_scene_uv(NULL, uv_a, 200.0f, 100.0f, out) == 0);
    assert(vfog_shaft_scene_uv(vp_a, NULL, 200.0f, 100.0f, out) == 0);
    assert(vfog_shaft_scene_uv(vp_a, uv_a, 200.0f, 100.0f, NULL) == 0);
    assert(close_to(out[0], 9.0f) && close_to(out[1], 9.0f));
    assert(vfog_shaft_scene_uv(vp_a, uv_a, INFINITY, 100.0f, out) == 0);
    assert(vfog_shaft_scene_uv(vp_a, uv_a, 200.0f, NAN, out) == 0);
    assert(vfog_shaft_scene_uv(vp_a, uv_a, -1.0f, 100.0f, out) == 0);
    const float vp_nan[4] = {0.0f, 0.0f, NAN, 50.0f};
    assert(vfog_shaft_scene_uv(vp_nan, uv_a, 200.0f, 100.0f, out) == 0);
    const float vp_inf[4] = {0.0f, 0.0f, 100.0f, INFINITY};
    assert(vfog_shaft_scene_uv(vp_inf, uv_a, 200.0f, 100.0f, out) == 0);
    const float vp_zero[4] = {0.0f, 0.0f, 0.0f, 50.0f};
    assert(vfog_shaft_scene_uv(vp_zero, uv_a, 200.0f, 100.0f, out) == 0);
    assert(close_to(out[0], 9.0f) && close_to(out[1], 9.0f));
}

/* w -0.1 gives 0, w 0 gives 0, w 0.075 gives 0.5, w 0.15 gives 1. */
static void test_behind_fade(void) {
    assert(close_to(vfog_shaft_behind_fade(-0.1f), 0.0f));
    assert(close_to(vfog_shaft_behind_fade(0.0f), 0.0f));
    assert(close_to(vfog_shaft_behind_fade(0.075f), 0.5f));
    assert(close_to(vfog_shaft_behind_fade(0.15f), 1.0f));
}

/* 1 at ndc (0, 0), (1, 0) and (-1, 1); between 0 and 1 at (1.3, 0); 0 at (1.6, 0) and (0, -2). */
static void test_offscreen_fade(void) {
    assert(close_to(vfog_shaft_offscreen_fade(0.0f, 0.0f), 1.0f));
    assert(close_to(vfog_shaft_offscreen_fade(1.0f, 0.0f), 1.0f));
    assert(close_to(vfog_shaft_offscreen_fade(-1.0f, 1.0f), 1.0f));
    const float mid = vfog_shaft_offscreen_fade(1.3f, 0.0f);
    assert(mid > 0.0f && mid < 1.0f);
    assert(close_to(vfog_shaft_offscreen_fade(1.6f, 0.0f), 0.0f));
    assert(close_to(vfog_shaft_offscreen_fade(0.0f, -2.0f), 0.0f));
}

/* The source: the sky depth 0 gives 1 and geometry depth 0.5 gives 0. */
static void test_source(void) {
    assert(close_to(vfog_shaft_source(0.0f), 1.0f));
    assert(close_to(vfog_shaft_source(0.5f), 0.0f));
}

/* The ray weight: in [VFOG_SHAFT_RAY_FLOOR, 1] over the full circle, right at the join, periodic, and with rays (a span
   over the circle of more than 0.3). */
static void test_ray(void) {
    const float step = VFOG_SHAFT_TWO_PI / 720.0f;
    float lo = 1.0f;
    float hi = 0.0f;
    for (int i = 0; i < 720; ++i) {
        const float v = vfog_shaft_ray((float)i * step);
        assert(v >= VFOG_SHAFT_RAY_FLOOR - 1e-5f && v <= 1.0f + 1e-5f);
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    assert(hi - lo > 0.3f);
    for (int i = 0; i < 8; ++i) {
        const float th = 0.37f * (float)i;
        assert(fabsf(vfog_shaft_ray(th) - vfog_shaft_ray(th + VFOG_SHAFT_TWO_PI)) <= 1e-4f);
    }
    assert(fabsf(vfog_shaft_ray(VFOG_SHAFT_TWO_PI - 1e-4f) - vfog_shaft_ray(0.0f)) < 0.01f);
}

/* The ray falloff: 1 at 0, 0 at the reach and at 3, between at half the reach, and it does not rise with d. */
static void test_ray_falloff(void) {
    assert(close_to(vfog_shaft_ray_falloff(0.0f), 1.0f));
    assert(close_to(vfog_shaft_ray_falloff(VFOG_SHAFT_RAY_REACH), 0.0f));
    assert(close_to(vfog_shaft_ray_falloff(3.0f), 0.0f));
    const float mid = vfog_shaft_ray_falloff(VFOG_SHAFT_RAY_REACH * 0.5f);
    assert(mid > 0.0f && mid < 1.0f);
    float prev = vfog_shaft_ray_falloff(0.0f);
    for (int i = 1; i <= 20; ++i) {
        const float v = vfog_shaft_ray_falloff(3.0f * (float)i / 20.0f);
        assert(v <= prev + 1e-6f);
        prev = v;
    }
}

/* The core fade: 0 at the disc centre and at 0.03, 1 at 0.18 and at 1, and between 0 and 1 at 0.1. */
static void test_ray_core(void) {
    assert(close_to(vfog_shaft_ray_core(0.0f), 0.0f));
    assert(close_to(vfog_shaft_ray_core(0.03f), 0.0f));
    assert(close_to(vfog_shaft_ray_core(0.18f), 1.0f));
    assert(close_to(vfog_shaft_ray_core(1.0f), 1.0f));
    const float mid = vfog_shaft_ray_core(0.1f);
    assert(mid > 0.0f && mid < 1.0f);
}

/* The soft bound: 0 at x 0 and x -1, 0 at m 0 and for a NaN x; slope 1 near 0; 0.4 * (1 - e^-1) at x 0.4, m 0.4; at most
   0.4 and above 0.399 at x 100, and it grows with x. */
static void test_soft_add(void) {
    assert(close_to(vfog_shaft_soft_add(0.0f, VFOG_SHAFT_ADD_MAX), 0.0f));
    assert(close_to(vfog_shaft_soft_add(-1.0f, VFOG_SHAFT_ADD_MAX), 0.0f));
    assert(close_to(vfog_shaft_soft_add(0.5f, 0.0f), 0.0f));
    assert(close_to(vfog_shaft_soft_add(NAN, VFOG_SHAFT_ADD_MAX), 0.0f));
    assert(fabsf(vfog_shaft_soft_add(0.01f, VFOG_SHAFT_ADD_MAX) - 0.01f) <= 0.001f);
    assert(fabsf(vfog_shaft_soft_add(0.4f, VFOG_SHAFT_ADD_MAX) - 0.25285f) <= 0.0005f);
    const float big = vfog_shaft_soft_add(100.0f, VFOG_SHAFT_ADD_MAX);
    assert(big <= VFOG_SHAFT_ADD_MAX && big > 0.399f);
    const float a = vfog_shaft_soft_add(0.1f, VFOG_SHAFT_ADD_MAX);
    const float b = vfog_shaft_soft_add(0.5f, VFOG_SHAFT_ADD_MAX);
    const float c = vfog_shaft_soft_add(2.0f, VFOG_SHAFT_ADD_MAX);
    assert(a < b && b < c);
}

/* The sky capture is fresh at age 0 and 1 and stale at age 2: the shaft pass accepts the current and the previous
   frame only, and a capture ahead of the current frame. */
static void test_sky_age_ok(void) {
    assert(vfog_sky_age_ok(0u, 0u) == 1);
    assert(vfog_sky_age_ok(0u, 1u) == 1);
    assert(vfog_sky_age_ok(0u, 2u) == 0);
    assert(vfog_sky_age_ok(7u, 7u) == 1);
    assert(vfog_sky_age_ok(7u, 9u) == 0);
    assert(vfog_sky_age_ok(9u, 7u) == 0);
}

/* n 1 gives 1; n 2, decay 0.5 gives 1.5; n 24, decay 0.96 gives 15.6147; n 40 gives 20.1159; n 0 gives 0. */
static void test_weight_sum(void) {
    assert(close_to(vfog_shaft_weight_sum(1, 0.5f), 1.0f));
    assert(close_to(vfog_shaft_weight_sum(2, 0.5f), 1.5f));
    assert(fabsf(vfog_shaft_weight_sum(24, 0.96f) - 15.6147f) <= 1e-3f);
    assert(fabsf(vfog_shaft_weight_sum(VFOG_SHAFT_SAMPLES, VFOG_SHAFT_DECAY) - 20.1159f) <= 1e-3f);
    assert(close_to(vfog_shaft_weight_sum(0, 0.5f), 0.0f));
}

/* The normalised weight of a constant source of 1 is 1 for 24 and 40 samples: a change of the count does not change
   the brightness. */
static void test_weight_normalise(void) {
    const int counts[2] = {24, 40};
    for (int i = 0; i < 2; ++i) {
        const float total = vfog_shaft_weight_sum(counts[i], 0.96f) * vfog_shaft_inv_weight_sum(counts[i], 0.96f);
        assert(close_to(total, 1.0f));
    }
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
    test_dir_valid();
    test_sun_uv();
    test_sun_ndc();
    test_scene_uv();
    test_behind_fade();
    test_offscreen_fade();
    test_source();
    test_ray();
    test_ray_falloff();
    test_ray_core();
    test_soft_add();
    test_sky_age_ok();
    test_weight_sum();
    test_weight_normalise();
    test_composite();
    puts("vfog_shaft_math: ok");
    return 0;
}

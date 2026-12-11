/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The rules of the volumetric fog pass (gpu/vk/vfog_math.h): the lit program hashes, the bank sizes, the mute of the
   fog alpha, the fog factor and the replica colour. The expected values come from the caller's decisions and the
   board formula, not from the code under test. */
#include "nx/gpu/vk/vfog_math.h"
#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The board formula of the fog factor, written from the caller's brief: two saturating ramps of the distance and the
   height, their sum clamped to 1, times the fog alpha; each normaliser is max(range, floor). The height term is the
   absolute world height difference, as the shader passes it. */
static float board_k(float dist, float height, float ex, float ey, float ez, float ew, float floor_value,
                     float alpha) {
    const float denom_d = fmaxf(ey - ex, floor_value);
    const float denom_h = fmaxf(ew - ez, floor_value);
    const float d = denom_d > 0.0f ? (dist - ex) / denom_d : 0.0f;
    const float h = denom_h > 0.0f ? (height - ez) / denom_h : 0.0f;
    const float ramp_d = fminf(fmaxf(d, 0.0f), 1.0f);
    const float ramp_h = fminf(fmaxf(h, 0.0f), 1.0f);
    return fminf(ramp_d + ramp_h, 1.0f) * alpha;
}

static int close_to(float got, float want) { return fabsf(got - want) <= 1e-5f; }

/* The four lit program hashes pass; the P15 and sky hashes do not. */
static void test_lit_program(void) {
    assert(vfog_lit_program(UINT64_C(0x89619027ba43e5d3)) == 1);
    assert(vfog_lit_program(UINT64_C(0xfddd1ce88da11da0)) == 1);
    assert(vfog_lit_program(UINT64_C(0xe02c1a109a77fac4)) == 1);
    assert(vfog_lit_program(UINT64_C(0xf4d83b716644640f)) == 1);
    assert(vfog_lit_program(UINT64_C(0xddb254413349486e)) == 0);
    assert(vfog_lit_program(UINT64_C(0xa3ad6feda202b5fa)) == 0);
}

/* The sky program hash passes; 0, a lit hash and one bit off fail. */
static void test_sky_program(void) {
    assert(vfog_sky_program(UINT64_C(0xa3ad6feda202b5fa)) == 1);
    assert(vfog_sky_program(0) == 0);
    assert(vfog_sky_program(VFOG_LIT_HASH_A) == 0);
    assert(vfog_sky_program(UINT64_C(0xa3ad6feda202b5fb)) == 0);
}

/* The capture needs 2400 bytes and the mute 1040: one byte less is refused. Bank 4 needs 320 and bank 1 needs 36. */
static void test_banks(void) {
    assert(vfog_bank3_capture_ok(2399u) == 0);
    assert(vfog_bank3_capture_ok(2400u) == 1);
    assert(vfog_bank3_mute_ok(1039u) == 0);
    assert(vfog_bank3_mute_ok(1040u) == 1);
    assert(vfog_bank4_capture_ok(319u) == 0);
    assert(vfog_bank4_capture_ok(320u) == 1);
    assert(vfog_bank1_capture_ok(35u) == 0);
    assert(vfog_bank1_capture_ok(36u) == 1);
    assert(vfog_bank5_capture_ok(127u) == 0);
    assert(vfog_bank5_capture_ok(128u) == 1);
}

/* The two shadow programs pass; the lit and sky hashes do not. */
static void test_shadow_program(void) {
    assert(vfog_shadow_program(UINT64_C(0xB75440CCA42D33F5)) == 1);
    assert(vfog_shadow_program(UINT64_C(0x815803708190E019)) == 1);
    assert(vfog_shadow_program(UINT64_C(0x89619027ba43e5d3)) == 0);
    assert(vfog_shadow_program(UINT64_C(0xddb254413349486e)) == 0);
}

/* The cascade of the ratios from the brief, count 2 and splits 0.33, 0.40, 0.50: 0.2 and 0.33 give 0, 0.34 and 0.6 give
   1 (0.6 capped by count - 1), count 1 gives 0, count 0 and a NaN ratio give -1. */
static void test_cascade_index(void) {
    const float splits[3] = {0.33f, 0.40f, 0.50f};
    assert(vfog_cascade_index(0.2f, 2, splits) == 0);
    assert(vfog_cascade_index(0.33f, 2, splits) == 0);
    assert(vfog_cascade_index(0.34f, 2, splits) == 1);
    assert(vfog_cascade_index(0.6f, 2, splits) == 1);
    assert(vfog_cascade_index(0.6f, 1, splits) == 0);
    assert(vfog_cascade_index(0.6f, 0, splits) == -1);
    assert(vfog_cascade_index(NAN, 2, splits) == -1);
    assert(vfog_cascade_index(INFINITY, 2, splits) == -1);
    assert(vfog_cascade_index(0.6f, 2, NULL) == -1);
}

/* The fold from the caller's numbers: host size 2048 x 2048, viewport (0, 2048, 2048, -2048), identity matrix and
   translate 0 scale 1; ndc (0, 0, 0.5) gives uv (0.5, 0.5), ndc (0.5, 0.5, 0.5) gives uv (0.75, 0.25). A map size of
   0 and a NULL pointer are refused. */
static void test_cascade_fold(void) {
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const float view[4] = {0.0f, 2048.0f, 2048.0f, -2048.0f};
    float folded[16];
    float uv[2] = {9.0f, 9.0f};
    float depth = 9.0f;
    const float mid[3] = {0.0f, 0.0f, 0.5f};
    assert(vfog_cascade_fold(identity, view, 2048u, 2048u, 0.0f, 1.0f, folded) == 1);
    assert(vfog_cascade_project(folded, mid, uv, &depth) == 1);
    assert(close_to(uv[0], 0.5f) && close_to(uv[1], 0.5f));
    assert(close_to(depth, 0.5f));
    const float corner[3] = {0.5f, 0.5f, 0.5f};
    assert(vfog_cascade_project(folded, corner, uv, &depth) == 1);
    assert(close_to(uv[0], 0.75f) && close_to(uv[1], 0.25f));
    assert(vfog_cascade_fold(identity, view, 0u, 2048u, 0.0f, 1.0f, folded) == 0);
    assert(vfog_cascade_fold(identity, view, 2048u, 0u, 0.0f, 1.0f, folded) == 0);
    assert(vfog_cascade_fold(NULL, view, 2048u, 2048u, 0.0f, 1.0f, folded) == 0);
    assert(vfog_cascade_fold(identity, NULL, 2048u, 2048u, 0.0f, 1.0f, folded) == 0);
    assert(vfog_cascade_fold(identity, view, 2048u, 2048u, 0.0f, 1.0f, NULL) == 0);
    /* the projection refuses a uv outside [0, 1], w = 0 and NULL pointers */
    const float wide[3] = {2.0f, 0.0f, 0.0f};
    assert(vfog_cascade_project(identity, wide, uv, &depth) == 0);
    const float zero[16] = {0};
    assert(vfog_cascade_project(zero, mid, uv, &depth) == 0);
    assert(vfog_cascade_project(NULL, mid, uv, &depth) == 0);
    assert(vfog_cascade_project(identity, mid, NULL, &depth) == 0);
    assert(vfog_cascade_project(identity, mid, uv, NULL) == 0);
}

/* The fold's depth rule: translate 0.5 and scale 0.5 give ndc z 0 -> depth 0.5 and ndc z -1 -> depth 0; translate 1
   and scale -1 give ndc z 0 -> depth 1. */
static void test_cascade_fold_depth(void) {
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const float view[4] = {0.0f, 0.0f, 2048.0f, 2048.0f};
    float folded[16];
    float uv[2];
    float depth;
    const float z0[3] = {0.0f, 0.0f, 0.0f};
    const float zm1[3] = {0.0f, 0.0f, -1.0f};
    assert(vfog_cascade_fold(identity, view, 2048u, 2048u, 0.5f, 0.5f, folded) == 1);
    assert(vfog_cascade_project(folded, z0, uv, &depth) == 1);
    assert(close_to(depth, 0.5f));
    assert(vfog_cascade_project(folded, zm1, uv, &depth) == 1);
    assert(close_to(depth, 0.0f));
    assert(vfog_cascade_fold(identity, view, 2048u, 2048u, 1.0f, -1.0f, folded) == 1);
    assert(vfog_cascade_project(folded, z0, uv, &depth) == 1);
    assert(close_to(depth, 1.0f));
}

/* Depth grows along +y with the sun up (a stored (0, -1, 0)): toward the sun the depth grows, so sign -1. Depth
   grows along -y gives +1. A matrix with no depth change gives 0. A camera outside the map box still gets the sign:
   p (0, 0.5, 0) moves to (0, 1.5, 0), whose uv.y is 1.5 and which vfog_cascade_project rejects, yet the sign is -1,
   the same as for a camera inside the box. */
static void test_cascade_depth_sign(void) {
    const float p[3] = {0.0f, 0.0f, 0.0f};
    const float sun_up[3] = {0.0f, -1.0f, 0.0f};
    const float grows_y[16] = {1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    assert(vfog_cascade_depth_sign(grows_y, p, sun_up) == -1);
    const float p_out[3] = {0.0f, 0.5f, 0.0f};
    const float moved_out[3] = {0.0f, 1.5f, 0.0f};
    float uv[2];
    float depth;
    assert(vfog_cascade_depth_sign(grows_y, p_out, sun_up) == -1);
    assert(vfog_cascade_project(grows_y, moved_out, uv, &depth) == 0);
    const float grows_down[16] = {1, 0, 0, 0, 0, 1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    assert(vfog_cascade_depth_sign(grows_down, p, sun_up) == 1);
    const float flat[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0.5f, 1};
    assert(vfog_cascade_depth_sign(flat, p, sun_up) == 0);
    assert(vfog_cascade_depth_sign(NULL, p, sun_up) == 0);
    assert(vfog_cascade_depth_sign(grows_y, p, NULL) == 0);
}

/* Sign +1, stored 0.5: frag 0.4 is lit, 0.6 shadowed, 0.5 + bias / 2 lit. Sign -1 mirrors it. Sign 0 gives 1. */
static void test_shadow_vis(void) {
    const float bias = VFOG_CASCADE_BIAS;
    assert(vfog_shadow_vis(0.5f, 0.4f, bias, 1) == 1.0f);
    assert(vfog_shadow_vis(0.5f, 0.6f, bias, 1) == 0.0f);
    assert(vfog_shadow_vis(0.5f, 0.5f + bias * 0.5f, bias, 1) == 1.0f);
    assert(vfog_shadow_vis(0.5f, 0.6f, bias, -1) == 1.0f);
    assert(vfog_shadow_vis(0.5f, 0.4f, bias, -1) == 0.0f);
    assert(vfog_shadow_vis(0.5f, 0.4f, bias, 0) == 1.0f);
    assert(vfog_shadow_vis(NAN, 0.4f, bias, 1) == 1.0f);
}

/* The mute changes the four bytes 1020..1023 of a 2400-byte buffer only: C.r at 1008 and e64 at 1024 stay. A short
   buffer and NULL are refused and change nothing. */
static void test_mute_alpha(void) {
    uint8_t bytes[2400];
    memset(bytes, 0xAB, sizeof bytes);
    const float c[4] = {1.0f, 2.0f, 3.0f, 4.0f};
    const float e64[4] = {5.0f, 6.0f, 7.0f, 8.0f};
    memcpy(bytes + 1008, c, sizeof c);
    memcpy(bytes + 1024, e64, sizeof e64);
    uint8_t before[2400];
    memcpy(before, bytes, sizeof before);
    assert(vfog_mute_alpha(bytes, sizeof bytes) == 1);
    for (int i = 0; i < (int)sizeof bytes; ++i) {
        const uint8_t want = (i >= 1020 && i < 1024) ? 0u : before[i];
        assert(bytes[i] == want);
    }
    float cr, e64x;
    memcpy(&cr, bytes + 1008, sizeof cr);
    memcpy(&e64x, bytes + 1024, sizeof e64x);
    assert(cr == 1.0f);
    assert(e64x == 5.0f);
    memcpy(bytes, before, sizeof bytes);
    assert(vfog_mute_alpha(bytes, 1039u) == 0);
    assert(memcmp(bytes, before, sizeof bytes) == 0);
    assert(vfog_mute_alpha(NULL, sizeof bytes) == 0);
}

/* The fog factor equals the board formula for a nominal case, a case whose distance range is below the floor, a
   clamped case and a zero normaliser. */
static void test_fog_k(void) {
    const float alpha = 0.8f;
    const float nominal = vfog_fog_k(2.5f, 50.0f, -5.0f, 10.0f, 0.0f, 100.0f, 0.5f, alpha);
    assert(close_to(nominal, board_k(2.5f, 50.0f, -5.0f, 10.0f, 0.0f, 100.0f, 0.5f, alpha)));
    assert(close_to(nominal, 0.8f));
    const float below_floor = vfog_fog_k(0.1f, 5.0f, 0.0f, 0.2f, 0.0f, 10.0f, 1.0f, 0.5f);
    assert(close_to(below_floor, board_k(0.1f, 5.0f, 0.0f, 0.2f, 0.0f, 10.0f, 1.0f, 0.5f)));
    assert(close_to(below_floor, 0.3f));
    const float clamped = vfog_fog_k(100.0f, 100.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.1f, 0.5f);
    assert(close_to(clamped, 0.5f));
    const float zero = vfog_fog_k(3.0f, 4.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f);
    assert(close_to(zero, 0.0f));
}

/* The replica output: S = C.rgb * k and T = 1 - k for k = 0, 0.25 and 1. k = 0 is the sky: S = 0 and T = 1. */
static void test_replica(void) {
    const float c[3] = {0.2f, 0.4f, 0.6f};
    const float ks[3] = {0.0f, 0.25f, 1.0f};
    const float want_s[3][3] = {{0.0f, 0.0f, 0.0f}, {0.05f, 0.10f, 0.15f}, {0.2f, 0.4f, 0.6f}};
    for (int i = 0; i < 3; ++i) {
        float s[3];
        float t;
        vfog_replica(c, ks[i], s, &t);
        for (int j = 0; j < 3; ++j) assert(close_to(s[j], want_s[i][j]));
        assert(close_to(t, 1.0f - ks[i]));
    }
    float s[3];
    float t;
    vfog_replica(NULL, 0.0f, s, &t);
    vfog_replica(c, 0.0f, NULL, &t);
    vfog_replica(c, 0.0f, s, NULL);
}

/* The normalised Henyey-Greenstein phase: 1 / (4 pi) for g 0 and ct 0, and the forward peak grows with ct for g 0.6.
   At ct 1 the formula is (1 - g^2) / (4 pi (1 - g)^3), which reduces to (1 + g) / (4 pi (1 - g)^2). */
static void test_hg(void) {
    assert(fabsf(vfog_hg(0.0f, 0.0f) - 1.0f / (4.0f * VFOG_PI)) <= 1e-6f);
    const float g = 0.6f;
    const float forward = vfog_hg(1.0f, g);
    const float side = vfog_hg(0.0f, g);
    const float back = vfog_hg(-1.0f, g);
    assert(forward > side && side > back);
    assert(fabsf(forward - (1.0f + g) / (4.0f * VFOG_PI * (1.0f - g) * (1.0f - g))) <= 1e-6f);
    /* g is clamped to [0, VFOG_LIGHT_ANISOTROPY_MAX] */
    assert(close_to(vfog_hg(0.5f, 2.0f), vfog_hg(0.5f, VFOG_LIGHT_ANISOTROPY_MAX)));
    assert(close_to(vfog_hg(0.5f, -1.0f), vfog_hg(0.5f, 0.0f)));
    /* ct is clamped to [-1, 1] and the result stays finite */
    assert(close_to(vfog_hg(2.0f, g), vfog_hg(1.0f, g)));
    assert(close_to(vfog_hg(-2.0f, g), vfog_hg(-1.0f, g)));
    assert(isfinite(vfog_hg(2.0f, g)) && isfinite(vfog_hg(-2.0f, g)));
    /* a NaN cosine clamps to -1, as the `!(ct >= -1.0f)` branch does */
    assert(close_to(vfog_hg(NAN, g), vfog_hg(-1.0f, g)));
}

/* The stored vector (0, -1, 0) points down, so the sun is up: a view of (0, 1, 0) looks straight at it (1) and a view of
   (0, -1, 0) looks away (-1). A zero vector gives 0. */
static void test_sun_cos(void) {
    const float stored[3] = {0.0f, -1.0f, 0.0f};
    const float at[3] = {0.0f, 1.0f, 0.0f};
    const float away[3] = {0.0f, -1.0f, 0.0f};
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    assert(close_to(vfog_sun_cos(at, stored), 1.0f));
    assert(close_to(vfog_sun_cos(away, stored), -1.0f));
    assert(close_to(vfog_sun_cos(zero, stored), 0.0f));
    assert(close_to(vfog_sun_cos(at, NULL), 0.0f));
    /* a zero stored vector gives 0; a non-unit stored vector is normalised */
    assert(close_to(vfog_sun_cos(at, zero), 0.0f));
    const float stored2[3] = {0.0f, -2.0f, 0.0f};
    assert(close_to(vfog_sun_cos(at, stored2), 1.0f));
    assert(close_to(vfog_sun_cos(away, stored2), -1.0f));
}

/* The sun scale is 0 when the light is off, the strength is 0, the intensity is 0 or less, the direction has zero
   length or a NaN, strength, intensity or their product is not finite, and strength * intensity otherwise. */
static void test_sun_scale(void) {
    const float dir[3] = {-0.56f, -0.79f, -0.24f};
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    const float nan_dir[3] = {NAN, 0.0f, 0.0f};
    assert(vfog_sun_scale(0, 1.0f, 1.0f, dir) == 0.0f);
    assert(vfog_sun_scale(1, 0.0f, 1.0f, dir) == 0.0f);
    assert(vfog_sun_scale(1, 1.0f, 0.0f, dir) == 0.0f);
    assert(vfog_sun_scale(1, 1.0f, -2.0f, dir) == 0.0f);
    assert(vfog_sun_scale(1, 1.0f, 1.0f, zero) == 0.0f);
    assert(vfog_sun_scale(1, 1.0f, 1.0f, nan_dir) == 0.0f);
    assert(vfog_sun_scale(1, 1.0f, 1.0f, NULL) == 0.0f);
    assert(vfog_sun_scale(1, INFINITY, 1.0f, dir) == 0.0f);
    assert(vfog_sun_scale(1, 1.0f, INFINITY, dir) == 0.0f);
    assert(vfog_sun_scale(1, FLT_MAX, 2.0f, dir) == 0.0f);
    assert(close_to(vfog_sun_scale(1, 1.5f, 2.0f, dir), 3.0f));
}

/* The sun medium is off for the light off, a sun scale of 0, negative or NaN, and on for the light on with a sun scale
   of 0.5. */
static void test_sun_medium_on(void) {
    assert(vfog_sun_medium_on(0, 0.5f) == 0);
    assert(vfog_sun_medium_on(1, 0.0f) == 0);
    assert(vfog_sun_medium_on(1, -0.5f) == 0);
    assert(vfog_sun_medium_on(1, NAN) == 0);
    assert(vfog_sun_medium_on(1, 0.5f) == 1);
}

/* The voxel colour sum: with sun scale 0 the stage-1 colour is unchanged exactly; with scale 2 and phase 0.125 the sun
   colour (1, 0.5, 0.25) adds (0.25, 0.125, 0.0625). */
static void test_light_voxel(void) {
    const float c[3] = {0.2f, 0.4f, 0.6f};
    const float sun[3] = {1.0f, 0.5f, 0.25f};
    float out[3];
    vfog_light_voxel(c, sun, 0.0f, 0.75f, out);
    for (int i = 0; i < 3; ++i) assert(out[i] == c[i]);
    vfog_light_voxel(c, sun, 2.0f, 0.125f, out);
    assert(close_to(out[0], 0.45f));
    assert(close_to(out[1], 0.525f));
    assert(close_to(out[2], 0.6625f));
    vfog_light_voxel(NULL, sun, 1.0f, 0.0f, out);
    vfog_light_voxel(c, NULL, 1.0f, 0.0f, out);
    vfog_light_voxel(c, sun, 1.0f, 0.0f, NULL);
}
/* The haze's extinction from the setting: -ln(1 - haze) / 100, held to [0, 0.5]. 0.1 gives -ln(0.9) / 100 =
   0.00105361, 0.5 gives 0.00693147, a value above 0.5 gives the value of 0.5, and 0 or less gives 0. */
static void test_haze_sigma(void) {
    assert(vfog_haze_sigma(0.0f) == 0.0f);
    assert(vfog_haze_sigma(-0.2f) == 0.0f);
    assert(fabsf(vfog_haze_sigma(0.1f) - 0.00105361f) <= 1e-7f);
    assert(fabsf(vfog_haze_sigma(0.5f) - 0.00693147f) <= 1e-7f);
    assert(fabsf(vfog_haze_sigma(0.9f) - 0.00693147f) <= 1e-7f);
}
/* The stored medium is E and sigma: with sigma_h = 0 it is sigma_f * (C + S) at sigma_f; with sigma_f = 0 it is
   sigma_h * S at sigma_h. With sigma_f = 0.02 and sigma_h = 0.01, E = 0.02 * (C + S) + 0.01 * S =
   (0.034, 0.023, 0.0195) and sigma = 0.03; C = (0.2, 0.4, 0.6) and S = (1, 0.5, 0.25). */
static void test_haze_voxel(void) {
    const float c[3] = {0.2f, 0.4f, 0.6f};
    const float s[3] = {1.0f, 0.5f, 0.25f};
    float out[4];
    vfog_haze_voxel(c, s, 0.02f, 0.0f, out);
    assert(close_to(out[0], 0.024f));
    assert(close_to(out[1], 0.018f));
    assert(close_to(out[2], 0.017f));
    assert(close_to(out[3], 0.02f));
    vfog_haze_voxel(c, s, 0.0f, 0.01f, out);
    assert(close_to(out[0], 0.01f));
    assert(close_to(out[1], 0.005f));
    assert(close_to(out[2], 0.0025f));
    assert(close_to(out[3], 0.01f));
    vfog_haze_voxel(c, s, 0.02f, 0.01f, out);
    assert(close_to(out[0], 0.034f));
    assert(close_to(out[1], 0.023f));
    assert(close_to(out[2], 0.0195f));
    assert(close_to(out[3], 0.03f));
    vfog_haze_voxel(NULL, s, 0.02f, 0.01f, out);
    vfog_haze_voxel(c, NULL, 0.02f, 0.01f, out);
    vfog_haze_voxel(c, s, 0.02f, 0.01f, NULL);
}
/* The two-lobe sun phase: 0.75 * HG(ct, g1) + 0.25 * HG(ct, 0.1). With g1 0.6, HG(0.6) is 0.7958 at ct = 1 and
   0.03211 at ct = 0, HG(0.1) is 0.10807 and 0.07762, so the mix is 0.6239 and 0.04348. g1 above the max clamps as
   vfog_hg does. */
static void test_phase2(void) {
    assert(fabsf(vfog_phase2(1.0f, 0.6f) - 0.6239f) <= 1e-4f);
    assert(fabsf(vfog_phase2(0.0f, 0.6f) - 0.04348f) <= 1e-4f);
    assert(close_to(vfog_phase2(0.5f, 2.0f), vfog_phase2(0.5f, VFOG_LIGHT_ANISOTROPY_MAX)));
    assert(close_to(vfog_phase2(0.5f, -1.0f), vfog_phase2(0.5f, 0.0f)));
}
/* The shaft density from its setting: 0 or less gives 0, 0.012 gives 0.012, and the max 0.03 clamps a larger value. */
static void test_shaft_sigma(void) {
    assert(vfog_shaft_sigma(0.0f) == 0.0f);
    assert(vfog_shaft_sigma(-0.2f) == 0.0f);
    assert(fabsf(vfog_shaft_sigma(0.012f) - 0.012f) <= 1e-7f);
    assert(vfog_shaft_sigma(0.03f) == 0.03f);
    assert(vfog_shaft_sigma(0.2f) == 0.03f);
}
/* The shaft emission: sigma_s 1 and light 1 give 1 lit, 0.1 shadowed and 0.55 at half shadow; vis above 1 clamps to
   the lit value, and a negative or NaN vis clamps to the shadowed value. */
static void test_shaft_emission(void) {
    const float s[3] = {1.0f, 1.0f, 1.0f};
    float out[3];
    vfog_shaft_emission(s, 1.0f, 1.0f, out);
    for (int i = 0; i < 3; ++i) assert(close_to(out[i], 1.0f));
    vfog_shaft_emission(s, 1.0f, 0.0f, out);
    for (int i = 0; i < 3; ++i) assert(close_to(out[i], 0.1f));
    vfog_shaft_emission(s, 1.0f, 0.5f, out);
    for (int i = 0; i < 3; ++i) assert(close_to(out[i], 0.55f));
    vfog_shaft_emission(s, 1.0f, -1.0f, out);
    for (int i = 0; i < 3; ++i) assert(close_to(out[i], 0.1f));
    vfog_shaft_emission(s, 1.0f, NAN, out);
    for (int i = 0; i < 3; ++i) assert(close_to(out[i], 0.1f));
    vfog_shaft_emission(s, 0.03f, 2.0f, out);
    for (int i = 0; i < 3; ++i) assert(close_to(out[i], 0.03f));
    vfog_shaft_emission(NULL, 1.0f, 1.0f, out);
    vfog_shaft_emission(s, 1.0f, 1.0f, NULL);
}
/* With the shaft medium 0 the value is vfog_haze_voxel's exactly, and the extinction is sigma_f + sigma_h. A sigma_s
   above 0 adds to the extinction only, not to the emission. The largest E for density 0.03, strength 2, g1 0.95 and
   phase at 0 degrees is 0.03 * 2 * 1 (the red sun) * phase, where phase = 0.75 * HG(0.95) + 0.25 * HG(0.1) = 46.5798,
   so E.red = 2.79479 and finite, below 65504. */
static void test_shaft_voxel(void) {
    const float c[3] = {0.2f, 0.4f, 0.6f};
    const float s[3] = {1.0f, 0.5f, 0.25f};
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    float want[4], got[4];
    vfog_haze_voxel(c, s, 0.02f, 0.0f, want);
    vfog_shaft_voxel(c, s, zero, 0.02f, 0.0f, 0.0f, got);
    for (int i = 0; i < 4; ++i) assert(got[i] == want[i]);
    vfog_haze_voxel(c, s, 0.02f, 0.01f, want);
    vfog_shaft_voxel(c, s, zero, 0.02f, 0.01f, 0.0f, got);
    for (int i = 0; i < 4; ++i) assert(got[i] == want[i]);
    vfog_shaft_voxel(c, s, NULL, 0.02f, 0.01f, 0.0f, got);
    for (int i = 0; i < 4; ++i) assert(got[i] == want[i]);
    const float shaft[3] = {0.5f, 0.25f, 0.125f};
    vfog_shaft_voxel(c, s, shaft, 0.02f, 0.01f, 0.0f, got);
    assert(close_to(got[0], 0.034f + shaft[0]));
    assert(close_to(got[1], 0.023f + shaft[1]));
    assert(close_to(got[2], 0.0195f + shaft[2]));
    assert(close_to(got[3], 0.03f));
    vfog_shaft_voxel(c, s, shaft, 0.02f, 0.01f, 0.015f, got);
    assert(close_to(got[0], 0.034f + shaft[0]));
    assert(close_to(got[1], 0.023f + shaft[1]));
    assert(close_to(got[2], 0.0195f + shaft[2]));
    assert(close_to(got[3], 0.045f));
    const float g1 = 0.95f, g2 = 0.1f;
    const float hg1 = (1.0f + g1) / (4.0f * VFOG_PI * (1.0f - g1) * (1.0f - g1));
    const float hg2 = (1.0f + g2) / (4.0f * VFOG_PI * (1.0f - g2) * (1.0f - g2));
    const float phase_at_0 = 0.75f * hg1 + 0.25f * hg2;
    const float largest[3] = {0.03f * 2.0f * 1.0f * phase_at_0, 0.0f, 0.0f};
    vfog_shaft_voxel(zero, zero, largest, 0.0f, 0.0f, 0.0f, got);
    assert(close_to(got[0], largest[0]));
    assert(got[3] == 0.0f);
    assert(isfinite(got[0]) && got[0] < 65504.0f);
    vfog_shaft_voxel(NULL, s, shaft, 0.02f, 0.01f, 0.015f, got);
    vfog_shaft_voxel(c, NULL, shaft, 0.02f, 0.01f, 0.015f, got);
    vfog_shaft_voxel(c, s, shaft, 0.02f, 0.01f, 0.015f, NULL);
}

/* The debug view: 0 to 4 stay, and a value out of 0 to 4 gives 0. */
static void test_debug_mode(void) {
    assert(vfog_debug_mode(0) == 0);
    assert(vfog_debug_mode(1) == 1);
    assert(vfog_debug_mode(2) == 2);
    assert(vfog_debug_mode(3) == 3);
    assert(vfog_debug_mode(4) == 4);
    assert(vfog_debug_mode(-1) == 0);
    assert(vfog_debug_mode(5) == 0);
}

/* The light debug view of the setting, held to [0, 3]: -1 and 4 clamp, and 0, 1, 2 and 3 stay. */
static void test_light_debug(void) {
    assert(vfog_light_debug(-1) == 0);
    assert(vfog_light_debug(0) == 0);
    assert(vfog_light_debug(1) == 1);
    assert(vfog_light_debug(2) == 2);
    assert(vfog_light_debug(3) == 3);
    assert(vfog_light_debug(4) == VFOG_LIGHT_DEBUG_MAX);
}

/* The slices: d(0) = near, d(64) = far, d strictly grows; the round trip s(d(s)) = s for 0, 17, 63.5 and 64; s(d)
   clamps to 0 below near and to 64 above far. The literal distances are near * (far / near)^(s / n), so s = 16 gives
   0.5 * 1600^(1/4), s = 32 gives 0.5 * sqrt(1600) and s = 48 gives 0.5 * 1600^(3/4). */
static void test_slices(void) {
    const float near_dist = 0.5f, far_dist = 800.0f, n = 64.0f;
    assert(close_to(vfog_slice_depth(0.0f, near_dist, far_dist, n), near_dist));
    assert(close_to(vfog_slice_depth(n, near_dist, far_dist, n), far_dist));
    assert(close_to(vfog_slice_depth(16.0f, near_dist, far_dist, n), 3.1622777f));
    assert(close_to(vfog_slice_depth(32.0f, near_dist, far_dist, n), 20.0f));
    assert(close_to(vfog_slice_depth(48.0f, near_dist, far_dist, n), 126.491106f));
    float prev = vfog_slice_depth(0.0f, near_dist, far_dist, n);
    for (int s = 1; s <= 64; ++s) {
        const float d = vfog_slice_depth((float)s, near_dist, far_dist, n);
        assert(d > prev);
        prev = d;
    }
    const float want[4] = {0.0f, 17.0f, 63.5f, 64.0f};
    for (int i = 0; i < 4; ++i) {
        const float back = vfog_slice_index(vfog_slice_depth(want[i], near_dist, far_dist, n), near_dist, far_dist, n);
        assert(fabsf(back - want[i]) <= 1e-4f);
    }
    assert(vfog_slice_index(0.1f, near_dist, far_dist, n) == 0.0f);
    assert(vfog_slice_index(2000.0f, near_dist, far_dist, n) == 64.0f);
}

/* The apply's continuous slice of a slice centre is the texel centre (i + 0.5) / 64, for far = 50, 800 and 5000. */
static void test_slice_center(void) {
    const float near_dist = 0.5f, n = 64.0f;
    const float fars[3] = {50.0f, 800.0f, 5000.0f};
    for (int f = 0; f < 3; ++f) {
        const float far_dist = fars[f];
        for (int i = 0; i < 64; ++i) {
            const float centre = (float)i + 0.5f;
            const float back =
                vfog_slice_index(vfog_slice_depth(centre, near_dist, far_dist, n), near_dist, far_dist, n);
            assert(fabsf(back - centre) <= 1e-3f);
        }
    }
}

/* The far range clamps the game's fog end to 50..5000. */
static void test_far(void) {
    assert(close_to(vfog_far(10.0f), 50.0f));
    assert(close_to(vfog_far(800.0f), 800.0f));
    assert(close_to(vfog_far(9000.0f), 5000.0f));
}

/* The optical depth: 0 for k 0 and k -1, -ln(0.5) for 0.5, and -ln(1 - VFOG_K_MAX) for k 1 and k 2. */
static void test_optical_depth(void) {
    assert(close_to(vfog_optical_depth(0.0f), 0.0f));
    assert(close_to(vfog_optical_depth(-1.0f), 0.0f));
    assert(close_to(vfog_optical_depth(0.5f), -logf(0.5f)));
    assert(close_to(vfog_optical_depth(1.0f), -logf(1.0f - VFOG_K_MAX)));
    assert(close_to(vfog_optical_depth(2.0f), -logf(1.0f - VFOG_K_MAX)));
}

/* The slice's sigma: 0 when k1 is not above k0 and for len 0, and (depth(0.5) - depth(0.2)) / 10 for k0 0.2, k1 0.5
   and len 10 with density 1, noise 1 and height 1. The literal is (-ln(0.5) + ln(0.8)) / 10, because depth(0.5) =
   -ln(0.5) and depth(0.2) = -ln(0.8). Twice that with density 2. */
static void test_slice_sigma(void) {
    assert(close_to(vfog_slice_sigma(0.5f, 0.2f, 10.0f, 1.0f, 1.0f, 1.0f), 0.0f));
    assert(close_to(vfog_slice_sigma(0.2f, 0.2f, 10.0f, 1.0f, 1.0f, 1.0f), 0.0f));
    assert(close_to(vfog_slice_sigma(0.2f, 0.5f, 0.0f, 1.0f, 1.0f, 1.0f), 0.0f));
    const float want = (-logf(0.5f) + logf(0.8f)) / 10.0f;
    assert(close_to(vfog_slice_sigma(0.2f, 0.5f, 10.0f, 1.0f, 1.0f, 1.0f), want));
    assert(close_to(vfog_slice_sigma(0.2f, 0.5f, 10.0f, 2.0f, 1.0f, 1.0f), 2.0f * want));
}

/* The key test: a column along a flat ray (height 0) with C.a 0.706, e64 (5, 800, 30, 200), floor 1e-4, near 0.5 and
   far 800. The sigma of each slice comes from vfog_slice_sigma with density 1, noise 1 and height 1, and the 64
   slices are integrated over their full length. After slice i the transmittance is 1 - k(d(i + 1)) for i = 0, 31 and
   63. The same holds at i = 63 for a ray whose height is 0.2 * d. */
static void test_game_match(void) {
    const float e64x = 5.0f, e64y = 800.0f, e64z = 30.0f, e64w = 200.0f;
    const float floor_value = 1e-4f, alpha = 0.706f, near_dist = 0.5f, far_dist = 800.0f;
    const float emission[3] = {1.0f, 1.0f, 1.0f};
    float s[3] = {0.0f, 0.0f, 0.0f};
    float t = 1.0f;
    for (int i = 0; i < 64; ++i) {
        const float d0 = near_dist * powf(far_dist / near_dist, (float)i / 64.0f);
        const float d1 = near_dist * powf(far_dist / near_dist, (float)(i + 1) / 64.0f);
        const float k0 = board_k(d0, 0.0f, e64x, e64y, e64z, e64w, floor_value, alpha);
        const float k1 = board_k(d1, 0.0f, e64x, e64y, e64z, e64w, floor_value, alpha);
        const float sigma = vfog_slice_sigma(k0, k1, d1 - d0, 1.0f, 1.0f, 1.0f);
        vfog_integrate_step(emission, sigma, d1 - d0, s, &t);
        if (i == 0 || i == 31 || i == 63) {
            const float want = 1.0f - board_k(d1, 0.0f, e64x, e64y, e64z, e64w, floor_value, alpha);
            assert(fabsf(t - want) <= 1e-4f);
        }
    }
    float s2[3] = {0.0f, 0.0f, 0.0f};
    float t2 = 1.0f;
    for (int i = 0; i < 64; ++i) {
        const float d0 = near_dist * powf(far_dist / near_dist, (float)i / 64.0f);
        const float d1 = near_dist * powf(far_dist / near_dist, (float)(i + 1) / 64.0f);
        const float k0 = board_k(d0, 0.2f * d0, e64x, e64y, e64z, e64w, floor_value, alpha);
        const float k1 = board_k(d1, 0.2f * d1, e64x, e64y, e64z, e64w, floor_value, alpha);
        const float sigma = vfog_slice_sigma(k0, k1, d1 - d0, 1.0f, 1.0f, 1.0f);
        vfog_integrate_step(emission, sigma, d1 - d0, s2, &t2);
    }
    const float top = near_dist * (far_dist / near_dist);
    const float want = 1.0f - board_k(top, 0.2f * top, e64x, e64y, e64z, e64w, floor_value, alpha);
    assert(fabsf(t2 - want) <= 1e-4f);
}

/* The noise factor with mean 1: 0.7 for noise 0, 1 for 0.5, 1.3 for 1, and it stays in [0.7, 1.3]. */
static void test_noise_factor(void) {
    assert(close_to(vfog_noise_factor(0.0f), 0.7f));
    assert(close_to(vfog_noise_factor(0.5f), 1.0f));
    assert(close_to(vfog_noise_factor(1.0f), 1.3f));
    for (float noise = 0.0f; noise <= 1.0f; noise += 0.05f) {
        const float n = vfog_noise_factor(noise);
        assert(n >= 0.7f - 1e-6f && n <= 1.3f + 1e-6f);
    }
}

/* The height falloff: 1 at and below the camera height and exp(-falloff * 10) at 10 above. */
static void test_height(void) {
    const float e19y = 10.0f, falloff = 0.1f;
    assert(close_to(vfog_height(10.0f, e19y, falloff), 1.0f));
    assert(close_to(vfog_height(5.0f, e19y, falloff), 1.0f));
    assert(close_to(vfog_height(20.0f, e19y, falloff), expf(-falloff * 10.0f)));
}

/* The noise: the same point gives the same value, and values stay in [0, 1] over a grid of points. */
static void test_noise(void) {
    assert(vfog_noise3(12.3f, -4.5f, 6.7f) == vfog_noise3(12.3f, -4.5f, 6.7f));
    for (float x = -3.0f; x <= 3.0f; x += 0.37f)
        for (float y = -3.0f; y <= 3.0f; y += 0.41f)
            for (float z = -3.0f; z <= 3.0f; z += 0.43f) {
                const float v = vfog_noise3(x, y, z);
                assert(v >= 0.0f && v <= 1.0f);
            }
}

/* The debug grey: 0 for sigma 0, and 1 - exp(-1) for sigma 0.01 (distance 100). */
static void test_debug_grey(void) {
    assert(close_to(vfog_debug_grey(0.0f), 0.0f));
    assert(close_to(vfog_debug_grey(0.01f), 1.0f - expf(-1.0f)));
}

/* The froxel world point: with an identity matrix, a centre column and e19 at the origin, the direction is +z, so a
   distance of 2 gives (0, 0, 2); NULL is refused. */
static void test_froxel_world(void) {
    const float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const float e19[3] = {0.0f, 0.0f, 0.0f};
    const float ndc[2] = {0.0f, 0.0f};
    float out[3] = {9.0f, 9.0f, 9.0f};
    assert(vfog_froxel_world(m, e19, ndc, VFOG_DIR_DEPTH, 2.0f, out) == 1);
    assert(close_to(out[0], 0.0f) && close_to(out[1], 0.0f) && close_to(out[2], 2.0f));
    assert(vfog_froxel_world(NULL, e19, ndc, VFOG_DIR_DEPTH, 2.0f, out) == 0);
    assert(vfog_froxel_world(m, e19, ndc, VFOG_DIR_DEPTH, 2.0f, NULL) == 0);
}

/* The extinction: 1 for sigma 0 or len 0, and exp(-1) for sigma 0.01 over 100. */
static void test_extinction(void) {
    assert(close_to(vfog_extinction(0.0f, 5.0f), 1.0f));
    assert(fabsf(vfog_extinction(0.01f, 100.0f) - expf(-1.0f)) <= 1e-6f);
    assert(close_to(vfog_extinction(0.5f, 0.0f), 1.0f));
}

/* One step uses T before the update: the emission E = colour * sigma (2, 1, 0.5) at sigma 2 and len ln 2 gives
   ext 0.25 and f = (1 - 0.25) / 2 = 0.375, so S = (0.75, 0.375, 0.1875) and T = 0.25. A sigma 0 step adds E * len
   and keeps T = 1. */
static void test_integrate_step(void) {
    const float emission[3] = {2.0f, 1.0f, 0.5f};
    float s[3] = {0.0f, 0.0f, 0.0f};
    float t = 1.0f;
    vfog_integrate_step(emission, 2.0f, logf(2.0f), s, &t);
    assert(fabsf(s[0] - 0.75f) <= 1e-6f);
    assert(fabsf(s[1] - 0.375f) <= 1e-6f);
    assert(fabsf(s[2] - 0.1875f) <= 1e-6f);
    assert(fabsf(t - 0.25f) <= 1e-6f);
    const float shaft[3] = {0.3f, 0.4f, 0.5f};
    float s2[3] = {0.0f, 0.0f, 0.0f};
    float t2 = 1.0f;
    vfog_integrate_step(shaft, 0.0f, 2.0f, s2, &t2);
    for (int i = 0; i < 3; ++i) assert(fabsf(s2[i] - shaft[i] * 2.0f) <= 1e-6f);
    assert(close_to(t2, 1.0f));
}

/* With emission E = sigma, S.r + T stays 1 over 64 steps of different sigma and len, including sigma 0. */
static void test_integrate_conservation(void) {
    float s[3] = {0.0f, 0.0f, 0.0f};
    float t = 1.0f;
    for (int i = 0; i < 64; ++i) {
        const float sigma = (i % 7 == 0) ? 0.0f : 0.001f * (float)(i % 5 + 1);
        const float emission[3] = {sigma, sigma, sigma};
        const float len = 0.5f + 0.01f * (float)i;
        vfog_integrate_step(emission, sigma, len, s, &t);
        assert(fabsf(s[0] + t - 1.0f) <= 1e-5f);
    }
}

/* The column: constant sigma 0.002 and emission 0.002, near 0.5 and far 800 give texel i S = 1 - exp(-0.002 * L) and
   T = exp(-0.002 * L) for L = d(i + 0.5) - near, i = 0, 31 and 63, and T falls from texel to texel. */
static void test_integrate_column(void) {
    float voxels[64][4];
    float out[64][4];
    for (int i = 0; i < 64; ++i) {
        voxels[i][0] = 0.002f;
        voxels[i][1] = 0.002f;
        voxels[i][2] = 0.002f;
        voxels[i][3] = 0.002f;
    }
    vfog_integrate_column(voxels, 0.5f, 800.0f, out);
    const int check[3] = {0, 31, 63};
    for (int c = 0; c < 3; ++c) {
        const int i = check[c];
        const float centre = 0.5f * powf(800.0f / 0.5f, ((float)i + 0.5f) / 64.0f);
        const float want_t = expf(-0.002f * (centre - 0.5f));
        const float want_s = 1.0f - want_t;
        assert(fabsf(out[i][3] - want_t) <= 1e-4f);
        assert(fabsf(out[i][0] - want_s) <= 1e-4f);
    }
    for (int i = 1; i < 64; ++i) assert(out[i][3] < out[i - 1][3]);
}

/* A column of sigma 0 and emission 0: every texel is S = 0 and T = 1. */
static void test_integrate_column_clear(void) {
    float voxels[64][4];
    float out[64][4];
    for (int i = 0; i < 64; ++i) {
        voxels[i][0] = 0.0f;
        voxels[i][1] = 0.0f;
        voxels[i][2] = 0.0f;
        voxels[i][3] = 0.0f;
    }
    vfog_integrate_column(voxels, 0.5f, 800.0f, out);
    for (int i = 0; i < 64; ++i) {
        assert(close_to(out[i][0], 0.0f) && close_to(out[i][1], 0.0f) && close_to(out[i][2], 0.0f));
        assert(close_to(out[i][3], 1.0f));
    }
}

/* A huge emission with sigma 0 stores S at the half-float max and keeps T = 1. */
static void test_integrate_column_half_max(void) {
    float voxels[64][4];
    float out[64][4];
    for (int i = 0; i < 64; ++i) {
        voxels[i][0] = 1e9f;
        voxels[i][1] = 1e9f;
        voxels[i][2] = 1e9f;
        voxels[i][3] = 0.0f;
    }
    vfog_integrate_column(voxels, 0.5f, 800.0f, out);
    assert(out[0][0] == VFOG_HALF_FLOAT_MAX);
    assert(out[0][1] == VFOG_HALF_FLOAT_MAX);
    assert(out[0][2] == VFOG_HALF_FLOAT_MAX);
    assert(close_to(out[0][3], 1.0f));
}

/* The jitter: frames 0, 1, 2, 3 give 0.5, 0.25, 0.75, 0.125, frame 8 repeats frame 0, and frames 0 to 15 are in
   [0, 1). The values are the base-2 radical inverse of (frame % 8) + 1. */
static void test_jitter(void) {
    const float want[4] = {0.5f, 0.25f, 0.75f, 0.125f};
    for (uint32_t f = 0; f < 4; ++f) assert(close_to(vfog_jitter(f), want[f]));
    assert(close_to(vfog_jitter(8), vfog_jitter(0)));
    for (uint32_t f = 0; f < 16; ++f) {
        const float j = vfog_jitter(f);
        assert(j >= 0.0f && j < 1.0f);
    }
}

/* The noise offset: 0 at t 0, 10 * VFOG_WIND at t 10, and the same at t 3600 + 10. The noise at 1000 points along
   the offset path stays in [0, 1] and is the same when the point is sampled twice. */
static void test_noise_offset(void) {
    float o[3];
    vfog_noise_offset(0.0, o);
    for (int i = 0; i < 3; ++i) assert(close_to(o[i], 0.0f));
    vfog_noise_offset(10.0, o);
    for (int i = 0; i < 3; ++i) assert(fabsf(o[i] - 10.0f * VFOG_WIND[i]) <= 1e-4f);
    float a[3], b[3];
    vfog_noise_offset(3600.0 + 10.0, a);
    vfog_noise_offset(10.0, b);
    for (int i = 0; i < 3; ++i) assert(fabsf(a[i] - b[i]) <= 1e-4f);
    for (int p = 0; p < 1000; ++p) {
        vfog_noise_offset((double)p * 0.1, o);
        const float v1 = vfog_noise3(o[0], o[1], o[2]);
        const float v2 = vfog_noise3(o[0], o[1], o[2]);
        assert(v1 >= 0.0f && v1 <= 1.0f);
        assert(v1 == v2);
    }
}

/* Column-major 4 x 4 multiply, the same convention as vfog_unproject: out[4 * j + i] is row i of column j. */
static void mat_mul(const float a[16], const float b[16], float out[16]) {
    for (int j = 0; j < 4; ++j)
        for (int i = 0; i < 4; ++i) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) sum += a[4 * k + i] * b[4 * j + k];
            out[4 * j + i] = sum;
        }
}

/* The inverse of a reversed-Z perspective-like M gives M * inv = identity. A matrix with a zero row is refused and
   leaves out unchanged. */
static void test_mat4_inverse(void) {
    const float m[16] = {0.6666666667f, 0.0f, 0.0f, 0.0f, 0.0f, 0.6666666667f, 0.0f, 0.0f,
                         0.0f, 0.0f, 0.0f, -0.2f, 0.0f, 0.0f, -1.0f, 0.20004f};
    float inv[16];
    assert(vfog_mat4_inverse(m, inv) == 1);
    float r[16];
    mat_mul(m, inv, r);
    for (int j = 0; j < 4; ++j)
        for (int i = 0; i < 4; ++i) assert(fabsf(r[4 * j + i] - (i == j ? 1.0f : 0.0f)) <= 1e-5f);
    const float zero[16] = {0};
    float out[16];
    for (int i = 0; i < 16; ++i) out[i] = 7.0f;
    assert(vfog_mat4_inverse(zero, out) == 0);
    for (int i = 0; i < 16; ++i) assert(out[i] == 7.0f);
}

/* With prev = current, the world point of froxel (u, v, s) reprojects to the same (u, v, s / 64) for a near, a middle
   and a far slice. A point behind the camera is refused. */
static void test_reproject(void) {
    const float m[16] = {0.6666666667f, 0.0f, 0.0f, 0.0f, 0.0f, 0.6666666667f, 0.0f, 0.0f,
                         0.0f, 0.0f, 0.0f, -0.2f, 0.0f, 0.0f, -1.0f, 0.20004f};
    const float e19[3] = {0.0f, 0.0f, 0.0f};
    const float far_dist = 800.0f;
    const float u = 0.25f, v = 0.5f;
    const float ndc[2] = {2.0f * u - 1.0f, 2.0f * v - 1.0f};
    float inv[16];
    assert(vfog_mat4_inverse(m, inv) == 1);
    const float slices[3] = {0.5f, 32.5f, 63.5f};
    for (int i = 0; i < 3; ++i) {
        const float dist = vfog_slice_depth(slices[i], VFOG_NEAR, far_dist, (float)VFOG_SLICES);
        float p[3];
        assert(vfog_froxel_world(m, e19, ndc, VFOG_DIR_DEPTH, dist, p) == 1);
        float uvw[3];
        assert(vfog_reproject(inv, e19, far_dist, p, uvw) == 1);
        assert(fabsf(uvw[0] - u) <= 1e-3f);
        assert(fabsf(uvw[1] - v) <= 1e-3f);
        assert(fabsf(uvw[2] - slices[i] / 64.0f) <= 1e-3f);
    }
    const float behind[3] = {0.0f, 0.0f, 10.0f};
    float uvw[3];
    assert(vfog_reproject(inv, e19, far_dist, behind, uvw) == 0);
    float before[3];
    assert(vfog_froxel_world(m, e19, ndc, VFOG_DIR_DEPTH, 0.25f, before) == 1);
    assert(vfog_reproject(inv, e19, far_dist, before, uvw) == 0);
    float after[3];
    assert(vfog_froxel_world(m, e19, ndc, VFOG_DIR_DEPTH, 900.0f, after) == 1);
    assert(vfog_reproject(inv, e19, far_dist, after, uvw) == 0);
}

/* The history weight is VFOG_HISTORY_KEEP only when both flags are set. A zero weight returns the current value
   exactly, and a weight of 0.9 blends cur 1 and hist 0 to 0.1. */
static void test_history_weight_blend(void) {
    assert(close_to(vfog_history_weight(0, 1), 0.0f));
    assert(close_to(vfog_history_weight(1, 0), 0.0f));
    assert(close_to(vfog_history_weight(0, 0), 0.0f));
    assert(close_to(vfog_history_weight(1, 1), VFOG_HISTORY_KEEP));
    const float cur[4] = {1.0f, 2.0f, 3.0f, 4.0f};
    const float hist[4] = {4.0f, 3.0f, 2.0f, 1.0f};
    float out[4];
    vfog_history_blend(cur, hist, 0.0f, out);
    for (int i = 0; i < 4; ++i) assert(out[i] == cur[i]);
    const float cur1[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    const float hist0[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    vfog_history_blend(cur1, hist0, 0.9f, out);
    for (int i = 0; i < 4; ++i) assert(fabsf(out[i] - 0.1f) <= 1e-6f);
}

/* The cut: the same pose 0, a 5 m move 1, a 3 m move 0, a 40 degree turn 1 and a 20 degree turn 0. */
static void test_history_cut(void) {
    const float origin[3] = {0.0f, 0.0f, 0.0f};
    const float dir[3] = {0.0f, 0.0f, -1.0f};
    assert(vfog_history_cut(origin, origin, dir, dir) == 0);
    const float moved5[3] = {5.0f, 0.0f, 0.0f};
    assert(vfog_history_cut(origin, moved5, dir, dir) == 1);
    const float moved3[3] = {3.0f, 0.0f, 0.0f};
    assert(vfog_history_cut(origin, moved3, dir, dir) == 0);
    const float rad40 = 40.0f * 3.14159265358979323846f / 180.0f;
    const float dir40[3] = {sinf(rad40), 0.0f, -cosf(rad40)};
    assert(vfog_history_cut(origin, origin, dir, dir40) == 1);
    const float rad20 = 20.0f * 3.14159265358979323846f / 180.0f;
    const float dir20[3] = {sinf(rad20), 0.0f, -cosf(rad20)};
    assert(vfog_history_cut(origin, origin, dir, dir20) == 0);
}

/* The history drops on a light-on change in both directions, on a light debug view change, and in each Sun shadow frame
   with the light on; it stays for no change with the view Off. */
static void test_history_drop(void) {
    assert(vfog_history_drop(0, 1, VFOG_LIGHT_DEBUG_OFF, VFOG_LIGHT_DEBUG_OFF) == 1);
    assert(vfog_history_drop(1, 0, VFOG_LIGHT_DEBUG_OFF, VFOG_LIGHT_DEBUG_OFF) == 1);
    assert(vfog_history_drop(1, 1, VFOG_LIGHT_DEBUG_OFF, VFOG_LIGHT_DEBUG_SUN_ONLY) == 1);
    assert(vfog_history_drop(1, 1, VFOG_LIGHT_DEBUG_SUN_SHADOW, VFOG_LIGHT_DEBUG_SUN_SHADOW) == 1);
    assert(vfog_history_drop(1, 1, VFOG_LIGHT_DEBUG_OFF, VFOG_LIGHT_DEBUG_OFF) == 0);
    assert(vfog_history_drop(0, 0, VFOG_LIGHT_DEBUG_OFF, VFOG_LIGHT_DEBUG_OFF) == 0);
}

/* The tint: the neutral (1, 0, 1) returns C, saturation 0 gives the Rec. 709 luma in all three channels, and
   brightness 2 gives 2 * C. Temperature 1 gives the gains (1.1, 1, 0.9) / 1.01404, and saturation 2 with edge
   (0, 1, 1) makes r = -(0.7152 + 0.0722) clamp to 0. */
static void test_tint(void) {
    const float c[3] = {0.8f, 0.5f, 0.2f};
    float out[3];
    vfog_tint(c, 1.0f, 0.0f, 1.0f, out);
    for (int i = 0; i < 3; ++i) assert(close_to(out[i], c[i]));
    vfog_tint(c, 0.0f, 0.0f, 1.0f, out);
    const float luma = 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
    for (int i = 0; i < 3; ++i) assert(close_to(out[i], luma));
    vfog_tint(c, 1.0f, 0.0f, 2.0f, out);
    for (int i = 0; i < 3; ++i) assert(close_to(out[i], 2.0f * c[i]));
    vfog_tint(c, 1.0f, 1.0f, 1.0f, out);
    assert(close_to(out[0], 0.8678159f));
    assert(close_to(out[1], 0.4930772f));
    assert(close_to(out[2], 0.1775078f));
    const float edge[3] = {0.0f, 1.0f, 1.0f};
    vfog_tint(edge, 2.0f, 0.0f, 1.0f, out);
    assert(close_to(out[0], 0.0f));
    assert(close_to(out[1], 1.2126f));
    assert(close_to(out[2], 1.2126f));
}

int main(void) {
    test_lit_program();
    test_sky_program();
    test_banks();
    test_shadow_program();
    test_cascade_index();
    test_cascade_fold();
    test_cascade_fold_depth();
    test_cascade_depth_sign();
    test_shadow_vis();
    test_mute_alpha();
    test_fog_k();
    test_replica();
    test_hg();
    test_phase2();
    test_sun_cos();
    test_sun_scale();
    test_sun_medium_on();
    test_light_voxel();
    test_haze_sigma();
    test_shaft_sigma();
    test_shaft_emission();
    test_haze_voxel();
    test_shaft_voxel();
    test_debug_mode();
    test_light_debug();
    test_slices();
    test_slice_center();
    test_far();
    test_optical_depth();
    test_slice_sigma();
    test_game_match();
    test_noise_factor();
    test_height();
    test_noise();
    test_jitter();
    test_noise_offset();
    test_mat4_inverse();
    test_reproject();
    test_history_weight_blend();
    test_history_cut();
    test_history_drop();
    test_tint();
    test_debug_grey();
    test_froxel_world();
    test_extinction();
    test_integrate_step();
    test_integrate_conservation();
    test_integrate_column();
    test_integrate_column_clear();
    test_integrate_column_half_max();
    puts("vfog_math: ok");
    return 0;
}

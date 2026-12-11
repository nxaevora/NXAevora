/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The screen-space stylized sun rays without the renderer: the direction to the sun, its screen position, the two fades,
   the sky source mask, the weight sum, the stylized ray pattern and the composite. Pure C, no Vulkan call, no global and
   no allocation; a refused call returns 0 and changes nothing. */
#ifndef SNX_VK_VFOG_SHAFT_MATH_H
#define SNX_VK_VFOG_SHAFT_MATH_H
#include <math.h>
#include <stdint.h>

/* The oldest sky capture the shaft pass accepts, in frames: the sky draw can come after the shaft pass in a frame. */
#define VFOG_SKY_AGE_MAX 1u

/* The distance in front of the camera over which a sun behind the camera fades in. */
#define VFOG_SHAFT_BEHIND_MARGIN 0.15f
/* The NDC distance past the screen edge over which the shafts fade out. */
#define VFOG_SHAFT_OFFSCREEN_MARGIN 0.6f
/* The clamped UV range that keeps the blur direction stable. */
#define VFOG_SHAFT_UV_MIN 0.001f
#define VFOG_SHAFT_UV_MAX 0.999f
/* The full circle in radians: the ray pattern repeats over it. */
#define VFOG_SHAFT_TWO_PI 6.28318530718f
/* The sample count, the march length and the weight decay of the sun-first march. The length 1.0 makes the march reach
   the pixel, so the pixel's own occluders cut the rays. The decay 0.96 keeps the sun-end samples the heaviest. */
#define VFOG_SHAFT_SAMPLES 40
#define VFOG_SHAFT_LENGTH 1.0f
#define VFOG_SHAFT_DECAY 0.96f
/* The stylized ray pattern: the cells around the full circle, the darkest ray weight and the falloff reach in screen
   heights. The 28 cells keep the rays soft, the 0.10 floor keeps the gaps dark, and the 0.8 reach ends the rays near the
   sun so the pattern does not fill the screen. */
#define VFOG_SHAFT_RAY_COUNT 28
#define VFOG_SHAFT_RAY_FLOOR 0.10f
#define VFOG_SHAFT_RAY_REACH 0.8f
/* The core fade: the rays add no light inside VFOG_SHAFT_RAY_CORE_INNER screen heights and reach full at
   VFOG_SHAFT_RAY_CORE_OUTER, so the sun disc stays unlit and the rays start soft just outside it. */
#define VFOG_SHAFT_RAY_CORE_INNER 0.03f
#define VFOG_SHAFT_RAY_CORE_OUTER 0.18f
/* The largest linear value the shafts add, below the tone map white. */
#define VFOG_SHAFT_ADD_MAX 0.4f

/* The smoothstep from e0 to e1 over x: 0 below e0, 1 above e1, and the Hermite blend between. 0 when e1 <= e0 and
   x < e1, else 1. */
static inline float vfog_shaft_smoothstep(float e0, float e1, float x) {
    if (!(e1 > e0)) return x < e1 ? 0.0f : 1.0f;
    float t = (x - e0) / (e1 - e0);
    t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    return t * t * (3.0f - 2.0f * t);
}

/* The direction to the sun from the game's stored sun direction: -stored / |stored|. 0 and (0, 0, 0) when |stored| is 0
   or not finite, or a pointer is NULL. */
static inline int vfog_shaft_to_sun(const float stored[3], float out[3]) {
    if (!stored || !out) return 0;
    const float len = sqrtf(stored[0] * stored[0] + stored[1] * stored[1] + stored[2] * stored[2]);
    if (!isfinite(len) || !(len > 0.0f)) {
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = 0.0f;
        return 0;
    }
    out[0] = -stored[0] / len;
    out[1] = -stored[1] / len;
    out[2] = -stored[2] / len;
    return 1;
}

/* The captured direction is valid: every element is finite and the length is not zero. A zero vector, a NaN or an
   infinite element, or a NULL pointer is not valid. */
static inline int vfog_shaft_dir_valid(const float dir[3]) {
    if (!dir) return 0;
    if (!isfinite(dir[0]) || !isfinite(dir[1]) || !isfinite(dir[2])) return 0;
    const float len2 = dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2];
    return len2 > 0.0f;
}

/* 1 when the sky capture's frame is the current or the previous one: the sky draw can come after the shaft pass in a
   frame. 0 for an older frame or a capture ahead of the current frame. */
static inline int vfog_sky_age_ok(uint32_t capture_frame, uint32_t frame) {
    return capture_frame <= frame && frame - capture_frame <= VFOG_SKY_AGE_MAX;
}

/* The unclamped NDC of the direction to the sun: clip = vp * vec4(to_sun, 0), and ndc = clip.xy / clip.w. The matrix is
   column-major as vfog_mat4_inverse: element [4 * col + row]. *out_w is clip.w. 1 when clip.w > 0, else 0 and ndc
   (0, 0). 0 and no change when a pointer is NULL. */
static inline int vfog_shaft_sun_ndc(const float vp[16], const float to_sun[3], float out_ndc[2], float *out_w) {
    if (!vp || !to_sun || !out_ndc || !out_w) return 0;
    float clip[4];
    for (int row = 0; row < 4; ++row)
        clip[row] = vp[row] * to_sun[0] + vp[4 + row] * to_sun[1] + vp[8 + row] * to_sun[2];
    *out_w = clip[3];
    if (!(clip[3] > 0.0f)) {
        out_ndc[0] = 0.0f;
        out_ndc[1] = 0.0f;
        return 0;
    }
    out_ndc[0] = clip[0] / clip[3];
    out_ndc[1] = clip[1] / clip[3];
    return 1;
}

/* The screen position of the direction to the sun: the unclamped NDC from vfog_shaft_sun_ndc mapped to UV and held to
   [VFOG_SHAFT_UV_MIN, VFOG_SHAFT_UV_MAX]. 0 and uv (0.5, 0.5) when clip.w <= 0 or a pointer is NULL. */
static inline int vfog_shaft_sun_uv(const float vp[16], const float to_sun[3], float out_uv[2], float *out_w) {
    if (!vp || !to_sun || !out_uv || !out_w) return 0;
    float ndc[2];
    if (!vfog_shaft_sun_ndc(vp, to_sun, ndc, out_w)) {
        out_uv[0] = 0.5f;
        out_uv[1] = 0.5f;
        return 0;
    }
    const float u = ndc[0] * 0.5f + 0.5f;
    const float v = ndc[1] * 0.5f + 0.5f;
    out_uv[0] = u < VFOG_SHAFT_UV_MIN ? VFOG_SHAFT_UV_MIN : (u > VFOG_SHAFT_UV_MAX ? VFOG_SHAFT_UV_MAX : u);
    out_uv[1] = v < VFOG_SHAFT_UV_MIN ? VFOG_SHAFT_UV_MIN : (v > VFOG_SHAFT_UV_MAX ? VFOG_SHAFT_UV_MAX : v);
    return 1;
}

/* The scene UV of a viewport UV: out = (viewport.xy + uv * viewport.zw) / extent, the inverse of the apply shader's
   ndc = 2 * (frag - viewport.xy) / viewport.zw - 1. 0 and no change for a NULL pointer, a zero or non-finite extent, or
   a zero or non-finite viewport size. */
static inline int vfog_shaft_scene_uv(const float viewport[4], const float uv[2], float extent_w, float extent_h,
                                      float out[2]) {
    if (!viewport || !uv || !out) return 0;
    if (!(extent_w > 0.0f) || !(extent_h > 0.0f) || !isfinite(extent_w) || !isfinite(extent_h)) return 0;
    if (!isfinite(viewport[2]) || !isfinite(viewport[3]) || viewport[2] == 0.0f || viewport[3] == 0.0f) return 0;
    out[0] = (viewport[0] + uv[0] * viewport[2]) / extent_w;
    out[1] = (viewport[1] + uv[1] * viewport[3]) / extent_h;
    return 1;
}

/* smoothstep(0, VFOG_SHAFT_BEHIND_MARGIN, w): 0 behind the camera, 1 in front. */
static inline float vfog_shaft_behind_fade(float w) {
    return vfog_shaft_smoothstep(0.0f, VFOG_SHAFT_BEHIND_MARGIN, w);
}

/* The off-screen fade: 1 inside the screen (max(|ndc_x|, |ndc_y|) <= 1) and a smoothstep to 0 at
   1 + VFOG_SHAFT_OFFSCREEN_MARGIN. */
static inline float vfog_shaft_offscreen_fade(float ndc_x, float ndc_y) {
    const float edge = fmaxf(fabsf(ndc_x), fabsf(ndc_y));
    return 1.0f - vfog_shaft_smoothstep(1.0f, 1.0f + VFOG_SHAFT_OFFSCREEN_MARGIN, edge);
}

/* The source mask: the sky (stored_depth <= 0) is the only source, so geometry blocks the light and adds none. */
static inline float vfog_shaft_source(float stored_depth) { return stored_depth <= 0.0f ? 1.0f : 0.0f; }

/* The integer hash of a ray cell, identical to the GLSL shaft_ray_hash: the same cell gives the same value on both. */
static inline unsigned int vfog_shaft_ray_hash(unsigned int x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

/* One value-noise octave over an angle in radians: a fixed hash per cell, a smoothstep blend between the cell and the
   next, and the last cell joins the first, so there is no seam at the full circle. */
static inline float vfog_shaft_ray_octave(float theta, int cells) {
    const float x = theta / VFOG_SHAFT_TWO_PI * (float)cells;
    const float fl = floorf(x);
    const int i0 = (int)fl;
    const int c0 = ((i0 % cells) + cells) % cells;
    const int c1 = (c0 + 1) % cells;
    const float f = x - fl;
    const float s = f * f * (3.0f - 2.0f * f);
    const float v0 = (float)(vfog_shaft_ray_hash((unsigned int)c0) >> 8) * (1.0f / 16777216.0f);
    const float v1 = (float)(vfog_shaft_ray_hash((unsigned int)c1) >> 8) * (1.0f / 16777216.0f);
    return v0 + (v1 - v0) * s;
}

/* The stylized ray weight at an angle in radians: two octaves of cell noise (the second with twice the cells and half
   the weight) renormalised to [0, 1], mapped to [VFOG_SHAFT_RAY_FLOOR, 1]. The pattern has no frame index, so it does
   not move by itself. */
static inline float vfog_shaft_ray(float theta) {
    theta = fmodf(theta, VFOG_SHAFT_TWO_PI);
    if (theta < 0.0f) theta += VFOG_SHAFT_TWO_PI;
    const float a = vfog_shaft_ray_octave(theta, VFOG_SHAFT_RAY_COUNT);
    const float b = vfog_shaft_ray_octave(theta, 2 * VFOG_SHAFT_RAY_COUNT);
    const float n = (a + 0.5f * b) / 1.5f;
    return VFOG_SHAFT_RAY_FLOOR + (1.0f - VFOG_SHAFT_RAY_FLOOR) * n;
}

/* The ray falloff at an aspect-corrected distance in screen heights: 1 at the sun and 0 at VFOG_SHAFT_RAY_REACH. */
static inline float vfog_shaft_ray_falloff(float d) {
    return 1.0f - vfog_shaft_smoothstep(0.0f, VFOG_SHAFT_RAY_REACH, d);
}

/* The core fade at an aspect-corrected distance in screen heights: 0 on the disc and inside VFOG_SHAFT_RAY_CORE_INNER,
   and 1 at VFOG_SHAFT_RAY_CORE_OUTER and beyond, so the rays add no light on the disc and start soft just outside it. */
static inline float vfog_shaft_ray_core(float d) {
    return vfog_shaft_smoothstep(VFOG_SHAFT_RAY_CORE_INNER, VFOG_SHAFT_RAY_CORE_OUTER, d);
}

/* The soft bound of the added value: m * (1 - exp(-x / m)) for x > 0 and m > 0, which has slope 1 at 0 and never exceeds
   m. 0 for x <= 0, m <= 0 or a non-finite x. */
static inline float vfog_shaft_soft_add(float x, float m) {
    if (!(x > 0.0f) || !(m > 0.0f) || !isfinite(x)) return 0.0f;
    return m * (1.0f - expf(-x / m));
}

/* The sum of decay^i for i in [0, n): 0 for n <= 0. */
static inline float vfog_shaft_weight_sum(int n, float decay) {
    if (n <= 0) return 0.0f;
    float sum = 0.0f;
    float weight = 1.0f;
    for (int i = 0; i < n; ++i) {
        sum += weight;
        weight *= decay;
    }
    return sum;
}

/* The inverse of the weight sum, so a change of the sample count does not change the brightness: 0 for a zero sum. */
static inline float vfog_shaft_inv_weight_sum(int n, float decay) {
    const float sum = vfog_shaft_weight_sum(n, decay);
    return sum > 0.0f ? 1.0f / sum : 0.0f;
}

/* The additive composite: out = scene + shafts * sun * strength * fade, per channel. 0 and no change when a pointer is
   NULL. */
static inline int vfog_shaft_composite(const float scene[3], const float shafts[3], const float sun[3], float strength,
                                       float fade, float out[3]) {
    if (!scene || !shafts || !sun || !out) return 0;
    for (int i = 0; i < 3; ++i) out[i] = scene[i] + shafts[i] * sun[i] * strength * fade;
    return 1;
}

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The screen-space radial sun shafts without the renderer: the direction to the sun, its screen position, the two
   fades, the source mask, the weight sum and the composite. Pure C, no Vulkan call, no global and no allocation; a
   refused call returns 0 and changes nothing. */
#ifndef SNX_VK_VFOG_SHAFT_MATH_H
#define SNX_VK_VFOG_SHAFT_MATH_H
#include <math.h>

/* The distance in front of the camera over which a sun behind the camera fades in. */
#define VFOG_SHAFT_BEHIND_MARGIN 0.15f
/* The NDC distance from the screen edge over which the shafts fade. */
#define VFOG_SHAFT_EDGE_MARGIN 0.1f
/* The source knee: the luma threshold and its half width. */
#define VFOG_SHAFT_SOURCE_THRESHOLD 1.0f
#define VFOG_SHAFT_SOURCE_KNEE 0.5f
/* The weight of sunlit geometry in the source, against the sky. */
#define VFOG_SHAFT_GEOMETRY_SOURCE 0.25f
/* The clamped UV range that keeps the blur direction stable. */
#define VFOG_SHAFT_UV_MIN 0.001f
#define VFOG_SHAFT_UV_MAX 0.999f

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

/* The screen position of the direction to the sun: clip = vp * vec4(to_sun, 0), and the UV when clip.w > 0. The matrix
   is column-major as vfog_mat4_inverse: element [4 * col + row]. *out_w is clip.w. 0 and uv (0.5, 0.5) when clip.w <= 0
   or a pointer is NULL. */
static inline int vfog_shaft_sun_uv(const float vp[16], const float to_sun[3], float out_uv[2], float *out_w) {
    if (!vp || !to_sun || !out_uv || !out_w) return 0;
    float clip[4];
    for (int row = 0; row < 4; ++row)
        clip[row] = vp[row] * to_sun[0] + vp[4 + row] * to_sun[1] + vp[8 + row] * to_sun[2];
    *out_w = clip[3];
    if (!(clip[3] > 0.0f)) {
        out_uv[0] = 0.5f;
        out_uv[1] = 0.5f;
        return 0;
    }
    const float u = clip[0] / clip[3] * 0.5f + 0.5f;
    const float v = clip[1] / clip[3] * 0.5f + 0.5f;
    out_uv[0] = u < VFOG_SHAFT_UV_MIN ? VFOG_SHAFT_UV_MIN : (u > VFOG_SHAFT_UV_MAX ? VFOG_SHAFT_UV_MAX : u);
    out_uv[1] = v < VFOG_SHAFT_UV_MIN ? VFOG_SHAFT_UV_MIN : (v > VFOG_SHAFT_UV_MAX ? VFOG_SHAFT_UV_MAX : v);
    return 1;
}

/* smoothstep(0, VFOG_SHAFT_BEHIND_MARGIN, w): 0 behind the camera, 1 in front. */
static inline float vfog_shaft_behind_fade(float w) {
    return vfog_shaft_smoothstep(0.0f, VFOG_SHAFT_BEHIND_MARGIN, w);
}

/* smoothstep(0, VFOG_SHAFT_EDGE_MARGIN, 1 - max(|ndc_x|, |ndc_y|)): 1 at the centre, 0 at or past the edge. */
static inline float vfog_shaft_edge_fade(float ndc_x, float ndc_y) {
    const float edge = 1.0f - fmaxf(fabsf(ndc_x), fabsf(ndc_y));
    return vfog_shaft_smoothstep(0.0f, VFOG_SHAFT_EDGE_MARGIN, edge);
}

/* The source mask: the sky (stored_depth <= 0) is the full source and sunlit geometry a quarter of it, both gated by
   the luma knee. */
static inline float vfog_shaft_source(float stored_depth, float luma) {
    const float sky = stored_depth <= 0.0f ? 1.0f : 0.0f;
    const float bright = vfog_shaft_smoothstep(VFOG_SHAFT_SOURCE_THRESHOLD - VFOG_SHAFT_SOURCE_KNEE,
                                               VFOG_SHAFT_SOURCE_THRESHOLD + VFOG_SHAFT_SOURCE_KNEE, luma);
    return sky * bright + (1.0f - sky) * VFOG_SHAFT_GEOMETRY_SOURCE * bright;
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

/* The additive composite: out = scene + shafts * sun * strength * fade, per channel. 0 and no change when a pointer is
   NULL. */
static inline int vfog_shaft_composite(const float scene[3], const float shafts[3], const float sun[3], float strength,
                                       float fade, float out[3]) {
    if (!scene || !shafts || !sun || !out) return 0;
    for (int i = 0; i < 3; ++i) out[i] = scene[i] + shafts[i] * sun[i] * strength * fade;
    return 1;
}

#endif

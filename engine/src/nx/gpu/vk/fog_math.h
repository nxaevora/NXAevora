/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The game lit draw's fog factor, shared by the AO and volumetric fog math headers. */
#ifndef SNX_VK_FOG_MATH_H
#define SNX_VK_FOG_MATH_H

/* Two linear saturating ramps (distance and height), their sum clamped to 1, times the fog alpha. Each ramp's
   normaliser is max(range, floor); a zero normaliser leaves its ramp at 0. */
static inline float vk_fog_k(float dist, float height, float e64x, float e64y, float e64z, float e64w,
                             float floor_value, float alpha) {
    const float span_d = e64y - e64x;
    const float span_h = e64w - e64z;
    const float denom_d = span_d > floor_value ? span_d : floor_value;
    const float denom_h = span_h > floor_value ? span_h : floor_value;
    const float d = denom_d > 0.0f ? (dist - e64x) / denom_d : 0.0f;
    const float h = denom_h > 0.0f ? (height - e64z) / denom_h : 0.0f;
    const float ramp_d = d < 0.0f ? 0.0f : (d > 1.0f ? 1.0f : d);
    const float ramp_h = h < 0.0f ? 0.0f : (h > 1.0f ? 1.0f : h);
    const float sum = ramp_d + ramp_h;
    return (sum < 1.0f ? sum : 1.0f) * alpha;
}

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The rules of the ambient occlusion pass without the renderer: the constants of a frame, the quality table, the AO
   size, the draw that runs the pass and the settings' value. Pure C, no Vulkan, no global and no allocation; a refused
   call returns its reason and changes nothing. */
/* Constants and formulas from XeGTAO (Copyright (C) 2016-2021, Intel Corporation, MIT), commit a5b1686c */
#ifndef SNX_VK_AO_MATH_H
#define SNX_VK_AO_MATH_H
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "nx/gpu/vk/fog_math.h"
#include "nx/gpu/vk/temporal_math.h"

/* The XeGTAO defaults of that commit (XE_GTAO_DEFAULT_*). */
#define AO_FINAL_POWER 2.2f
#define AO_FALLOFF_RANGE 0.615f
#define AO_RADIUS_MULTIPLIER 1.457f
#define AO_SAMPLE_DISTRIBUTION_POWER 2.0f
#define AO_THIN_OCCLUDER_COMPENSATION 0.0f
#define AO_DEPTH_MIP_OFFSET 3.30f
#define AO_DENOISE_BLUR_BETA 1.2f
/* The factor the earlier denoise passes divide the blur beta by (XeGTAO's 1/5). */
#define AO_DENOISE_BETA_DIVISOR 5.0f
#define AO_DENOISE_PASSES 3 /* the denoise passes of every mode, to average the fixed noise */
/* The apply reads the denoised image, which the last pass writes only when its index is even: the count is odd. */
_Static_assert(AO_DENOISE_PASSES % 2 == 1, "AO_DENOISE_PASSES must be odd for the apply to read the denoised image");
#define AO_NOISE_INDEX 0 /* the fixed noise index of every mode: the AO has no history and the TAA variance clip drops
                            a per-frame noise, so a moving index gives a moving grain */
#define AO_NORMAL_BLUR_DEPTH 0.02f /* the 3x3 normal blur's depth tolerance: 2% of the center depth */
#define AO_DEPTH_MIPS 5
/* The XeGTAO noise of the sample's SpatioTemporalNoise: the Hilbert index of a position in the 64 x 64 tile, 288
   index steps a noise index, then the R2 sequence. The main pass stores the term 1.5 smaller for the R8 target. */
#define AO_HILBERT_LEVEL 6
#define AO_HILBERT_WIDTH (1 << AO_HILBERT_LEVEL)
#define AO_NOISE_FRAME_STRIDE 288
#define AO_NOISE_R2_X 0.75487766624669276005f
#define AO_NOISE_R2_Y 0.5698402909980532659114f
#define AO_OCCLUSION_TERM_SCALE 1.5f
#define AO_BLUR_RADIUS 3        /* the taps each side of the centre of the wide AO blur, 7 taps */
#define AO_BLUR_SIGMA 2.0f      /* the Gaussian sigma of the wide AO blur, in taps */
#define AO_BLUR_DEPTH_REL 0.02f /* the depth stop of the wide AO blur: 2% of the centre depth times the tap */

/* 1 on the last denoise pass, which writes the denoised image and restores the term scale. */
static inline int ao_denoise_final(int pass) { return pass + 1 == AO_DENOISE_PASSES; }

/* The blur beta of a denoise pass: the full beta on the last pass, a fifth of it on the others. */
static inline float ao_denoise_beta(float blur_beta, int final_pass) {
    return final_pass ? blur_beta : blur_beta / AO_DENOISE_BETA_DIVISOR;
}

/* The Gaussian spatial weight of tap i of the wide AO blur: exp(-i*i / (2 * sigma * sigma)). */
static inline float ao_blur_spatial(int i) {
    return expf(-(float)(i * i) / (2.0f * AO_BLUR_SIGMA * AO_BLUR_SIGMA));
}

/* The depth stop of tap i of the wide AO blur: 1 at the centre, else max(0, 1 - |zi - zc| / (rel * zc * |i|)). A
   depth that gives no positive divisor, or a NaN, closes the tap. */
static inline float ao_blur_depth(float zc, float zi, int i) {
    if (i == 0) return 1.0f;
    const int step = i < 0 ? -i : i;
    const float denom = AO_BLUR_DEPTH_REL * zc * (float)step;
    if (!(denom > 0.0f)) return 0.0f;
    const float w = 1.0f - fabsf(zi - zc) / denom;
    return w > 0.0f ? w : 0.0f;
}

/* The Hilbert index of a position in the tile: XeGTAO.h's HilbertIndex (XE_HILBERT_LEVEL 6) in uint. The tile
   repeats, so the position is taken modulo the width. */
static inline uint32_t ao_hilbert_index(uint32_t x, uint32_t y) {
    x &= (uint32_t)(AO_HILBERT_WIDTH - 1);
    y &= (uint32_t)(AO_HILBERT_WIDTH - 1);
    uint32_t index = 0;
    for (uint32_t level = (uint32_t)(AO_HILBERT_WIDTH / 2); level > 0; level /= 2) {
        const uint32_t region_x = (x & level) > 0 ? 1u : 0u;
        const uint32_t region_y = (y & level) > 0 ? 1u : 0u;
        index += level * level * ((3u * region_x) ^ region_y);
        if (region_y == 0) {
            if (region_x == 1u) {
                x = (uint32_t)(AO_HILBERT_WIDTH - 1) - x;
                y = (uint32_t)(AO_HILBERT_WIDTH - 1) - y;
            }
            const uint32_t temp = x;
            x = y;
            y = temp;
        }
    }
    return index;
}

/* The noise pair of a pixel: the Hilbert index of its tile position plus AO_NOISE_FRAME_STRIDE a noise index, then
   the R2 sequence of that one scalar. Both values are in [0, 1). A NULL out is skipped. */
static inline void ao_noise(uint32_t x, uint32_t y, int32_t noise_index, float out[2]) {
    if (out == NULL) return;
    const uint32_t index =
        ao_hilbert_index(x, y) + (uint32_t)AO_NOISE_FRAME_STRIDE * (uint32_t)noise_index;
    const float value_x = 0.5f + (float)index * AO_NOISE_R2_X;
    const float value_y = 0.5f + (float)index * AO_NOISE_R2_Y;
    out[0] = value_x - floorf(value_x);
    out[1] = value_y - floorf(value_y);
}

/* The game lit draw's fog factor: two linear saturating ramps (distance and height), their sum clamped to 1, times the
   fog alpha. Each ramp's normaliser is the game's max(range, floor). A zero normaliser (no range and no floor) leaves
   its ramp at 0. */
static inline float ao_fog_k(float dist, float height, float e64x, float e64y, float e64z, float e64w,
                             float floor_value, float alpha) {
    return vk_fog_k(dist, height, e64x, e64y, e64z, e64w, floor_value, alpha);
}

/* The 0x2C G-buffer texel's octahedral normal (lit1:1016-1321). 15.9375 = 255/16 splits G into the two nibbles, the
   low nibble and B complete y; 4080 = 255*16 and 4096 = 16*256 are the two 12-bit ranges. scale is bank 1 element 0
   component 0. The game keeps the z of 1-|x|-|y| (negative after the fold) and normalizes; 0 on a bad input. */
static inline int ao_normal_decode(float r, float g, float b, float scale, float out[3]) {
    if (out == NULL) return 0;
    if (!isfinite(r) || !isfinite(g) || !isfinite(b) || !isfinite(scale) || scale == 0.0f) return 0;
    const float g16 = g * 15.9375f;
    const float ghi = floorf(g16);
    const float xraw = r * 4080.0f + ghi;
    const float yraw = (g16 - ghi) * 4096.0f + b * 255.0f;
    float x = xraw * scale - 1.0f;
    float y = yraw * scale - 1.0f;
    x = x < -1.0f ? -1.0f : (x > 1.0f ? 1.0f : x);
    y = y < -1.0f ? -1.0f : (y > 1.0f ? 1.0f : y);
    const float z = 1.0f - fabsf(x) - fabsf(y);
    if (z < 0.0f) {
        const float sx = x < 0.0f ? -1.0f : 1.0f;
        const float sy = y < 0.0f ? -1.0f : 1.0f;
        const float ax = fabsf(x), ay = fabsf(y);
        x = sx * (1.0f - ay);
        y = sy * (1.0f - ax);
    }
    const float len = sqrtf(x * x + y * y + z * z);
    if (!(len > 0.0f)) return 0;
    out[0] = x / len;
    out[1] = y / len;
    out[2] = z / len;
    return 1;
}

/* The inverse of a row-major 3x3, out[3r+c]. 0 when the determinant is near zero. */
static inline int ao_mat3_inverse(const float m[9], float out[9]) {
    if (m == NULL || out == NULL) return 0;
    const float a = m[0], b = m[1], c = m[2], d = m[3], e = m[4], f = m[5], g = m[6], h = m[7], i = m[8];
    const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (!(fabsf(det) > 1e-12f)) return 0;
    const float inv = 1.0f / det;
    out[0] = (e * i - f * h) * inv; out[1] = (c * h - b * i) * inv; out[2] = (b * f - c * e) * inv;
    out[3] = (f * g - d * i) * inv; out[4] = (a * i - c * g) * inv; out[5] = (c * d - a * f) * inv;
    out[6] = (d * h - e * g) * inv; out[7] = (b * g - a * h) * inv; out[8] = (a * e - b * d) * inv;
    return 1;
}

/* The world-to-view 3x3 for the AO: the game's row-vector view-projection vp[16] and projection p[16] (bank 4 +0x00
   and +0x80) give V = VP * inverse(P). out is V row-major, which a GLSL column-major mat3 reads as V transposed, so
   the shader's out * n_world is n_world * V. 0 when P has no inverse. */
static inline int ao_normal_view_matrix(const float vp[16], const float p[16], float out[9]) {
    if (vp == NULL || p == NULL || out == NULL) return 0;
    const float vpm[9] = {vp[0], vp[1], vp[2], vp[4], vp[5], vp[6], vp[8], vp[9], vp[10]};
    const float pm[9] = {p[0], p[1], p[2], p[4], p[5], p[6], p[8], p[9], p[10]};
    float pinv[9];
    if (!ao_mat3_inverse(pm, pinv)) return 0;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            out[3 * r + c] =
                vpm[3 * r + 0] * pinv[0 + c] + vpm[3 * r + 1] * pinv[3 + c] + vpm[3 * r + 2] * pinv[6 + c];
    return 1;
}

/* The view normal in XeGTAO's frame: the column-major 3x3 out of ao_normal_view_matrix times a world normal, with its
   z negated because the game's view z is negative in front and XeGTAO works with +z = the view depth. */
static inline void ao_normal_view(const float m[9], const float n[3], float out[3]) {
    if (m == NULL || n == NULL || out == NULL) return;
    for (int r = 0; r < 3; r++) out[r] = m[0 + r] * n[0] + m[3 + r] * n[1] + m[6 + r] * n[2];
    out[2] = -out[2];
}

/* The depth-guided weight of one 3x3 normal tap: 1 at the same depth, 0 beyond 2% of the center depth. */
static inline float ao_normal_blur_weight(float z_center, float z_neighbor) {
    if (!(z_center > 0.0f)) return 0.0f;
    const float w = 1.0f - fabsf(z_center - z_neighbor) / (AO_NORMAL_BLUR_DEPTH * z_center);
    return w < 0.0f ? 0.0f : (w > 1.0f ? 1.0f : w);
}

/* The frame's jitter in viewport NDC to the NDC of the AO source: jitter * viewport size / source size. A negative
   viewport height keeps its sign. 0 on success, else AO_JITTER_INPUT. */
enum { AO_JITTER_OK = 0, AO_JITTER_INPUT = 102 };
static inline int ao_jitter_source(const float jitter[2], const float viewport[4], int source_w, int source_h,
                                   float out[2]) {
    if (jitter == NULL || viewport == NULL || out == NULL) return AO_JITTER_INPUT;
    if (source_w < 1 || source_h < 1) return AO_JITTER_INPUT;
    if (!isfinite(jitter[0]) || !isfinite(jitter[1])) return AO_JITTER_INPUT;
    if (!isfinite(viewport[0]) || !isfinite(viewport[1]) || !isfinite(viewport[2]) || !isfinite(viewport[3]))
        return AO_JITTER_INPUT;
    out[0] = jitter[0] * viewport[2] / (float)source_w;
    out[1] = jitter[1] * viewport[3] / (float)source_h;
    return AO_JITTER_OK;
}

/* The value of the ambient_occlusion setting that runs the pass. */
enum { AO_MODE_OFF = 0, AO_MODE_XEGTAO = 1 };

/* The value of the ao_debug_view setting that shows the AO value as a grey mask. */
enum { AO_DEBUG_VIEW_OFF = 0, AO_DEBUG_VIEW_MASK = 1 };

/* 1 when the ao_debug_view setting asks for the grey mask, else 0. */
static inline int ao_debug_mask(int value) { return value == AO_DEBUG_VIEW_MASK; }

/* XeGTAO's GTAOConstants in its order and its types: 7 pairs and 10 singles, 24 32-bit words (96 bytes). */
typedef struct {
    int32_t ViewportSize[2];
    float ViewportPixelSize[2];
    float DepthUnpackConsts[2];
    float CameraTanHalfFOV[2];
    float NDCToViewMul[2];
    float NDCToViewAdd[2];
    float NDCToViewMul_x_PixelSize[2];
    float EffectRadius;
    float EffectFalloffRange;
    float RadiusMultiplier;
    float Padding0;
    float FinalValuePower;
    float DenoiseBlurBeta;
    float SampleDistributionPower;
    float ThinOccluderCompensation;
    float DepthMIPSamplingOffset;
    int32_t NoiseIndex;
} AoConstants;
_Static_assert(sizeof(AoConstants) == 96, "the XeGTAO constants are 24 words");

/* ao_constants' own refusal, away from the TEMPORAL_PROJECTION_* codes (0 to 8). */
enum { AO_CONSTANTS_INPUT = 100 };

/* Fills the XeGTAO constants of a frame from the game's projection, the depth translate and scale of the viewport,
   the AO size, the radius, the strength, the temporal flag and the frame's jitter in the AO source's NDC. 0 on success,
   else the temporal projection's code or AO_CONSTANTS_INPUT; a refusal leaves out all zero. The projection is the block
   without the TAA jitter. */
static inline int ao_constants(const float proj[16], float depth_translate, float depth_scale, int ao_w, int ao_h,
                               float radius, float strength, int temporal, const float jitter[2],
                               AoConstants* out) {
    if (out == NULL) return AO_CONSTANTS_INPUT;
    *out = (AoConstants){0};
    if (proj == NULL) return AO_CONSTANTS_INPUT;
    if (ao_w < 1 || ao_h < 1) return AO_CONSTANTS_INPUT;
    if (!isfinite(depth_translate) || !isfinite(depth_scale) || depth_scale == 0.0f) return AO_CONSTANTS_INPUT;
    TemporalProjection camera;
    const int code = temporal_projection_camera(proj, &camera);
    if (code != TEMPORAL_PROJECTION_OK) return code;
    const float tan_x = 1.0f / proj[0];
    const float tan_y = 1.0f / proj[5];
    const float pixel_x = 1.0f / (float)ao_w;
    const float pixel_y = 1.0f / (float)ao_h;
    /* XeGTAO decodes the view depth d = Mul / (Add - raw) with d = -z (XeGTAO.hlsli:112-118). The game stores
       s = (A z + B) / (-z) and raw = translate + scale * s, so Mul = -B * scale and Add = translate - A * scale. */
    out->ViewportSize[0] = ao_w;
    out->ViewportSize[1] = ao_h;
    out->ViewportPixelSize[0] = pixel_x;
    out->ViewportPixelSize[1] = pixel_y;
    out->DepthUnpackConsts[0] = -proj[14] * depth_scale;
    out->DepthUnpackConsts[1] = depth_translate - proj[10] * depth_scale;
    out->CameraTanHalfFOV[0] = tan_x;
    out->CameraTanHalfFOV[1] = tan_y;
    out->NDCToViewMul[0] = tan_x * 2.0f;
    out->NDCToViewMul[1] = tan_y * -2.0f;
    out->NDCToViewAdd[0] = tan_x * -1.0f;
    out->NDCToViewAdd[1] = tan_y * 1.0f;
    /* The scene depth was drawn with the host jitter: the pixel centre of the jittered image is the projection's
       pixel centre moved by -jitter in the AO source's NDC, so the NDC-to-view add moves by -tan_x * jx and
       +tan_y * jy. */
    if (temporal && jitter != NULL && isfinite(jitter[0]) && isfinite(jitter[1])) {
        out->NDCToViewAdd[0] -= tan_x * jitter[0];
        out->NDCToViewAdd[1] += tan_y * jitter[1];
    }
    out->NDCToViewMul_x_PixelSize[0] = out->NDCToViewMul[0] * pixel_x;
    out->NDCToViewMul_x_PixelSize[1] = out->NDCToViewMul[1] * pixel_y;
    out->EffectRadius = radius;
    out->EffectFalloffRange = AO_FALLOFF_RANGE;
    out->RadiusMultiplier = AO_RADIUS_MULTIPLIER;
    out->Padding0 = 0.0f;
    out->FinalValuePower = AO_FINAL_POWER * strength;
    out->DenoiseBlurBeta = AO_DENOISE_BLUR_BETA;
    out->SampleDistributionPower = AO_SAMPLE_DISTRIBUTION_POWER;
    out->ThinOccluderCompensation = AO_THIN_OCCLUDER_COMPENSATION;
    out->DepthMIPSamplingOffset = AO_DEPTH_MIP_OFFSET;
    out->NoiseIndex = AO_NOISE_INDEX;
    return TEMPORAL_PROJECTION_OK;
}

/* The rays of one AO pixel: a count of slices and a count of steps in each slice. */
typedef struct {
    int slices;
    int steps;
} AoQuality;

/* The XeGTAO quality presets, Low to Ultra. A level outside them has no rays. */
static inline AoQuality ao_quality(int level) {
    static const AoQuality table[4] = {{1, 2}, {2, 2}, {3, 3}, {9, 3}};
    if (level < 0 || level > 3) return (AoQuality){0, 0};
    return table[level];
}

/* The AO size: full is the scene size, half is ceil(size / 2). A size below 1 gives 0 x 0; a NULL out is skipped. */
static inline void ao_size(int w, int h, int half, int* aw, int* ah) {
    int width = 0;
    int height = 0;
    if (w >= 1 && h >= 1) {
        width = half ? (w + 1) / 2 : w;
        height = half ? (h + 1) / 2 : h;
    }
    if (aw != NULL) *aw = width;
    if (ah != NULL) *ah = height;
}

/* The scene pixel of an AO pixel p: origin + p * (half ? 2 : 1). */
static inline int ao_scene_pixel(int p, int origin, int half) { return origin + p * (half ? 2 : 1); }

/* The AO pixel of a scene pixel q: (q - origin) / (half ? 2 : 1). */
static inline int ao_ao_pixel(int q, int origin, int half) { return (q - origin) / (half ? 2 : 1); }

/* 1 when the AO runs: the mode is XeGTAO and the strength is above 0 and finite. Strength 0 runs no pass, because
   the apply step's pow(0, 0) is undefined in GLSL. */
static inline int ao_active(int mode, float strength) {
    return mode == AO_MODE_XEGTAO && isfinite(strength) && strength > 0.0f;
}

/* One draw of the frame as the hook reads it: colour target 0 (address, size, channels), the depth target (address,
   size), whether it writes depth, its render pass index, and whether it is the G-buffer draw (where camera_take
   runs). The depth size is 0 x 0 when the draw has no depth target. */
typedef struct {
    uint64_t color0;
    int w, h, components;
    uint64_t depth;
    int depth_w, depth_h;
    int depth_write;
    int pass;
    int gbuffer;
} AoDraw;

/* The hook's state in one frame: the G-buffer depth, its size and its pass, the lit scene colour and its pass, and
   the fired flag. ao_hook_reset at each present. */
typedef struct {
    uint64_t depth;
    int depth_w, depth_h, gbuffer_pass;
    uint64_t lit;
    int lit_pass;
    int fired;
} AoHook;

/* The pass index of a frame that has no G-buffer draw yet. */
#define AO_NO_PASS (-1)

/* Drops the state of the frame: the next frame finds its own G-buffer draw and lit colour. */
static inline void ao_hook_reset(AoHook* hook) {
    if (hook == NULL) return;
    *hook = (AoHook){0, 0, 0, AO_NO_PASS, 0, 0, 0};
}

/* 1 at the draw where the AO runs: the first draw of a later pass than the lit draw that writes the lit scene colour
   with the G-buffer depth, whether it writes depth or not. Each other draw returns 0 and changes nothing. The
   G-buffer draw keeps the size of its depth target, because it has no target in colour slot 0. */
static inline int ao_hook_step(AoHook* hook, const AoDraw* draw) {
    if (hook == NULL || draw == NULL || hook->fired) return 0;
    if (draw->gbuffer) {
        hook->depth = draw->depth;
        hook->depth_w = draw->depth_w;
        hook->depth_h = draw->depth_h;
        hook->gbuffer_pass = draw->pass;
        hook->lit = 0;
        hook->lit_pass = 0;
        return 0;
    }
    if (hook->gbuffer_pass == AO_NO_PASS) return 0;
    if (hook->lit == 0) {
        if (draw->pass > hook->gbuffer_pass && draw->color0 != 0 && draw->depth == hook->depth &&
            draw->w == hook->depth_w && draw->h == hook->depth_h && draw->components >= 3) {
            hook->lit = draw->color0;
            hook->lit_pass = draw->pass;
        }
        return 0;
    }
    if (draw->pass > hook->lit_pass && draw->color0 == hook->lit && draw->depth == hook->depth) {
        hook->fired = 1;
        return 1;
    }
    return 0;
}

/* The size of one prefilter MIP level of a width or height: the level above halved, rounded down, at least 1. 0 for
   a size below 1 or a level outside 0 to AO_DEPTH_MIPS - 1. */
static inline int ao_mip_size(int size, int level) {
    if (size < 1 || level < 0 || level >= AO_DEPTH_MIPS) return 0;
    const int value = size >> level;
    return value > 0 ? value : 1;
}

/* The workgroups of a compute pass over size texels: the count rounded up to the group, 0 when size or group is
   below 1. */
static inline int ao_groups(int size, int group) {
    if (size < 1 || group < 1) return 0;
    return (size + group - 1) / group;
}

/* The colour targets a pass key holds: the renderer's eight slots. */
#define AO_PASS_TARGETS 8

/* What makes a new pass in the frame, as the pass census reads it: the draw kind, the count of colour targets, the
   depth target and each colour target's address. */
typedef struct {
    int valid;
    int kind;
    int n;
    int has_depth;
    uint64_t depth;
    uint64_t color[AO_PASS_TARGETS];
} AoPassKey;

/* 1 when the draw begins a new pass: a change from the last pass, or no last pass. 0 keeps the pass. */
static inline int ao_pass_changed(const AoPassKey* last, const AoPassKey* now) {
    if (now == NULL) return 1;
    if (last == NULL || !last->valid) return 1;
    if (last->kind != now->kind || last->n != now->n || last->has_depth != now->has_depth) return 1;
    if (now->has_depth && last->depth != now->depth) return 1;
    for (int i = 0; i < now->n && i < AO_PASS_TARGETS; i++)
        if (last->color[i] != now->color[i]) return 1;
    return 0;
}

#endif

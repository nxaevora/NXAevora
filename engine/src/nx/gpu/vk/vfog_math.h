/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The rules of the volumetric fog pass without the renderer: the lit draw's program hashes, the fragment bank sizes
   and their captured words, the mute of the game's fog alpha, the fog factor and the replica colour. Pure C, no Vulkan
   call, no global and no allocation; a refused call returns 0 and changes nothing. */
#ifndef SNX_VK_VFOG_MATH_H
#define SNX_VK_VFOG_MATH_H
#include "nx/gpu/vk/grade_math.h"
#include <math.h>
#include <stdint.h>
#include <string.h>

/* The fragment programs of the game's lit draws, from the caller's decision. */
#define VFOG_LIT_HASH_A UINT64_C(0x89619027ba43e5d3)
#define VFOG_LIT_HASH_B UINT64_C(0xfddd1ce88da11da0)
#define VFOG_LIT_HASH_C UINT64_C(0xe02c1a109a77fac4)
#define VFOG_LIT_HASH_D UINT64_C(0xf4d83b716644640f)

/* The fragment program of the game's sky draw, from the caller's decision. */
#define VFOG_SKY_HASH UINT64_C(0xa3ad6feda202b5fa)

/* The first fragment programs of the game's sun shadow passes, from the board: D32 maps before the lit draws. */
#define VFOG_SHADOW_HASH_A UINT64_C(0xB75440CCA42D33F5)
#define VFOG_SHADOW_HASH_B UINT64_C(0x815803708190E019)

/* The most sun shadow cascades this pass reads. */
#define VFOG_CASCADE_MAX 2

/* The fragment bank sizes the capture needs: bank 3 keeps C, e64, e121 and the sun at +2396, bank 4 the world matrix
   and e19 at +304, and bank 1 the floor at +32. */
#define VFOG_BANK3_CAPTURE_MIN 2400u
#define VFOG_BANK4_CAPTURE_MIN 320u
#define VFOG_BANK1_CAPTURE_MIN 36u
/* The fragment bank 3 size the mute needs: C.a ends at byte 1023. */
#define VFOG_BANK3_MUTE_MIN 1040u

/* The captured words of the lit draw's fragment banks 3, 4 and 1. */
#define VFOG_C_OFFSET 1008u        /* bank 3 element 63: rgb fog colour, a fog alpha */
#define VFOG_C_ALPHA_OFFSET 1020u  /* the a part of C */
#define VFOG_E64_OFFSET 1024u      /* bank 3 element 64: x, y distance ramp; z, w height ramp */
#define VFOG_E121_OFFSET 1936u     /* bank 3 element 121: probe only */
#define VFOG_SUN_DIR_OFFSET 1168u  /* bank 3 element 73: the sun direction, 3 floats */
#define VFOG_SKY_DISC_DIR_OFFSET 0x4E0u /* sky vertex program, vertex bank 3: world direction, points from the sun */
/* The least vertex bank 3 size the sky capture accepts: the end of the disc direction +0x4E0..+0x4EB.
   Below it the read is refused. */
#define VFOG_SKY_BANK3_MIN 0x4ECu
#define VFOG_SUN_COLOUR_OFFSET 2384u
#define VFOG_SUN_INTENSITY_OFFSET 2396u
#define VFOG_E19_OFFSET 304u       /* bank 4 element 19: xyz reference point */
#define VFOG_M_OFFSET 192u         /* bank 4 elements 12-15: the four columns of M */
#define VFOG_FLOOR_OFFSET 32u      /* bank 1 element 2.x: the small floor of both normalisers */

/* The sun shadow cascades, from the board: bank 3 reach, count and the three split ratios, and fragment bank 5 one
   64-byte world-to-clip matrix a cascade. */
#define VFOG_CASCADE_REACH_OFFSET 0x650u
#define VFOG_CASCADE_COUNT_OFFSET 0x65Cu
#define VFOG_CASCADE_SPLIT0_OFFSET 0x660u
#define VFOG_CASCADE_SPLIT1_OFFSET 0x664u
#define VFOG_CASCADE_SPLIT2_OFFSET 0x668u
#define VFOG_CASCADE_SPLITS 3
#define VFOG_CASCADE_M_STRIDE 64u /* bytes from one cascade's matrix to the next in bank 5 */
#define VFOG_CASCADE_BANK5_MIN (VFOG_CASCADE_MAX * VFOG_CASCADE_M_STRIDE)

/* The cascade compare: the start depth bias (a named start value), the step toward the sun that gives the depth sign,
   and the map flags of the uniform. */
#define VFOG_CASCADE_BIAS 0.002f
#define VFOG_CASCADE_SIGN_STEP 1.0f
#define VFOG_CASCADE_FLAG_MAP0 0x1u
#define VFOG_CASCADE_FLAG_MAP1 0x2u

/* The probe line: a value change above this absolute delta, and the least frames between two lines. */
#define VFOG_LOG_DELTA 1e-3f
#define VFOG_LOG_FRAMES 60u

/* The light: pi, and the anisotropy clamp and default. */
#define VFOG_PI 3.14159265358979323846f
#define VFOG_LIGHT_ANISOTROPY_MAX 0.95f
#define VFOG_LIGHT_ANISOTROPY_DEFAULT 0.6f

/* The haze: the distance over which the setting removes its fraction, and the largest accepted setting. */
#define VFOG_HAZE_REFERENCE 100.0f
#define VFOG_HAZE_MAX 0.5f

/* The two-lobe sun phase: the forward lobe's weight and the wide lobe's anisotropy. */
#define VFOG_LIGHT_PHASE_WEIGHT 0.75f
#define VFOG_LIGHT_PHASE_G2 0.1f
/* The shaft medium: the largest density per metre, and the fraction of the lit value a shadowed froxel keeps. */
#define VFOG_SHAFT_DENSITY_MAX 0.03f
#define VFOG_SHAFT_SHADOW_FLOOR 0.1f
/* The optical depth sigma * len below which the integrate step uses the series of its emission weight. */
#define VFOG_INTEGRATE_SMALL_OPTICAL 1e-4f
/* The largest value an rgba16f texture holds, used to clamp the integrated S before the store. */
#define VFOG_HALF_FLOAT_MAX 65504.0f

/* The debug view values. */
#define VFOG_DEBUG_OFF 0
#define VFOG_DEBUG_REPLICA 1
#define VFOG_DEBUG_FLAT 2
#define VFOG_DEBUG_DENSITY 3
#define VFOG_DEBUG_FOG_ONLY 4
/* The light debug view's Sun shadow: the cascade visibility in red and the HG phase in green, a value of the light
   debug setting, not of the fog debug setting. */
#define VFOG_DEBUG_SUN_SHADOW 5
/* The light debug setting: 0 Off, 1 Sun only, 2 Sun shadow, 3 Shafts, and its largest value. */
#define VFOG_LIGHT_DEBUG_OFF 0
#define VFOG_LIGHT_DEBUG_SUN_ONLY 1
#define VFOG_LIGHT_DEBUG_SUN_SHADOW 2
#define VFOG_LIGHT_DEBUG_SHAFTS 3
#define VFOG_LIGHT_DEBUG_MAX VFOG_LIGHT_DEBUG_SHAFTS

/* The noise drift in noise units per second, the time wrap of the offset and the jitter cycle. */
#define VFOG_NOISE_WRAP_SECONDS 3600.0
#define VFOG_JITTER_FRAMES 8u
static const float VFOG_WIND[3] = {0.03f, 0.005f, 0.015f};
/* The history keep, and the camera move that drops it. */
#define VFOG_HISTORY_KEEP 0.9f
#define VFOG_CUT_DISTANCE 4.0f
#define VFOG_CUT_ANGLE_DEG 30.0f

/* The density volume: a fixed 160 x 90 grid of columns and 64 slices. */
#define VFOG_GRID_X 160
#define VFOG_GRID_Y 90
#define VFOG_SLICES 64
/* The slice distances: near is fixed, far is the game's fog end clamped to this range. */
#define VFOG_NEAR 0.5f
#define VFOG_FAR_MIN 50.0f
#define VFOG_FAR_MAX 5000.0f
/* The froxel direction's depth in the inverse projection: the stored depth is reversed, so use 0.5. */
#define VFOG_DIR_DEPTH 0.5f
/* The density's start values from the caller's decision. */
#define VFOG_K_MAX 0.999f
#define VFOG_NOISE_AMOUNT 0.3f
#define VFOG_NOISE_SCALE 0.05f
/* The density debug view: the grey's distance. */
#define VFOG_DEBUG_SIGMA_DISTANCE 100.0f

/* 1 when the hash is a lit program of the game. */
static inline int vfog_lit_program(uint64_t hash) {
    return hash == VFOG_LIT_HASH_A || hash == VFOG_LIT_HASH_B || hash == VFOG_LIT_HASH_C ||
           hash == VFOG_LIT_HASH_D;
}

/* 1 when the hash is the sky draw's program: gradient, sun disc and clouds on one full-screen triangle. */
static inline int vfog_sky_program(uint64_t hash) { return hash == VFOG_SKY_HASH; }

/* 1 when the hash is a first fragment program of the game's sun shadow passes. */
static inline int vfog_shadow_program(uint64_t hash) {
    return hash == VFOG_SHADOW_HASH_A || hash == VFOG_SHADOW_HASH_B;
}

/* 1 when bank 5 holds one matrix a cascade. */
static inline int vfog_bank5_capture_ok(uint32_t size) { return size >= VFOG_CASCADE_BANK5_MIN; }

/* 1 when bank 3 holds C, e64, e121 and the sun. */
static inline int vfog_bank3_capture_ok(uint32_t size) { return size >= VFOG_BANK3_CAPTURE_MIN; }

/* 1 when bank 4 holds M and e19. */
static inline int vfog_bank4_capture_ok(uint32_t size) { return size >= VFOG_BANK4_CAPTURE_MIN; }

/* 1 when bank 1 holds the floor. */
static inline int vfog_bank1_capture_ok(uint32_t size) { return size >= VFOG_BANK1_CAPTURE_MIN; }

/* 1 when bank 3 holds C, so that its alpha can be muted. */
static inline int vfog_bank3_mute_ok(uint32_t size) { return size >= VFOG_BANK3_MUTE_MIN; }

/* Sets the four alpha bytes of C to 0 in a host copy of fragment bank 3. 1 when written; 0 and no change for a NULL
   buffer or a buffer shorter than the mute needs. */
static inline int vfog_mute_alpha(uint8_t* bytes, uint32_t size) {
    if (bytes == NULL || !vfog_bank3_mute_ok(size)) return 0;
    memset(bytes + VFOG_C_ALPHA_OFFSET, 0, 4);
    return 1;
}

/* The game lit draw's fog factor: two linear saturating ramps (distance and height), their sum clamped to 1, times the
   fog alpha. Each ramp's normaliser is the game's max(range, floor). A zero normaliser (no range and no floor) leaves
   its ramp at 0. The height is the absolute world height difference, so the caller passes |world.y - e19.y|.
   The shader copies are the k block in vfog_apply.frag and fog_k in vfog_inject.comp. */
static inline float vfog_fog_k(float dist, float height, float e64x, float e64y, float e64z, float e64w,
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

/* The optical depth of the game's fog factor k: -ln(1 - min(k, VFOG_K_MAX)). k <= 0 gives 0.
   The shader copy is optical_depth in vfog_inject.comp. */
static inline float vfog_optical_depth(float k) {
    if (!(k > 0.0f)) return 0.0f;
    const float kk = k < VFOG_K_MAX ? k : VFOG_K_MAX;
    return -logf(1.0f - kk);
}

/* One slice's extinction from the game's fog factor at its two ends: density * n * hd * max(0, depth(k1) - depth(k0))
   / len. A zero or negative len, or a k1 not above k0, gives 0.
   The shader copy is slice_sigma in vfog_inject.comp. */
static inline float vfog_slice_sigma(float k0, float k1, float len, float density, float noise_factor,
                                     float height_factor) {
    if (!(len > 0.0f)) return 0.0f;
    const float diff = vfog_optical_depth(k1) - vfog_optical_depth(k0);
    if (!(diff > 0.0f)) return 0.0f;
    return density * noise_factor * height_factor * diff / len;
}

/* The debug view: the value 0 to 4, else 0. */
static inline int vfog_debug_mode(int value) { return value >= 0 && value <= VFOG_DEBUG_FOG_ONLY ? value : 0; }

/* The light debug view of the setting, held to [0, VFOG_LIGHT_DEBUG_MAX]: 0 Off, 1 Sun only, 2 Sun shadow, 3 Shafts. */
static inline int vfog_light_debug(int value) {
    return value < 0 ? VFOG_LIGHT_DEBUG_OFF : (value > VFOG_LIGHT_DEBUG_MAX ? VFOG_LIGHT_DEBUG_MAX : value);
}

/* The game's fog end clamped to the froxel far range. The shader copy is the far clamp in vfog_apply.frag and
   vfog_inject.comp. */
static inline float vfog_far(float e64y) {
    return e64y < VFOG_FAR_MIN ? VFOG_FAR_MIN : (e64y > VFOG_FAR_MAX ? VFOG_FAR_MAX : e64y);
}

/* The distance of a continuous slice s in [0, n]: near * (far / near)^(s / n). s = 0 gives near and s = n gives far.
   A near of 0 or less, a far not past near, or an n of 0 or less is refused with 0.
   The shader copy is slice_depth in vfog_integrate.comp. */
static inline float vfog_slice_depth(float s, float near_dist, float far_dist, float n) {
    if (!(near_dist > 0.0f) || !(far_dist > near_dist) || !(n > 0.0f)) return 0.0f;
    if (!(s > 0.0f)) return near_dist;
    if (s >= n) return far_dist;
    return near_dist * powf(far_dist / near_dist, s / n);
}

/* The continuous slice of a distance d: n * ln(d / near) / ln(far / near), clamped to [0, n]. A zero or negative d,
   a near of 0 or less, a far not past near or an n of 0 or less is refused with 0.
   The shader copy is the slice index in vfog_apply.frag. */
static inline float vfog_slice_index(float d, float near_dist, float far_dist, float n) {
    if (!(near_dist > 0.0f) || !(far_dist > near_dist) || !(n > 0.0f) || !(d > 0.0f)) return 0.0f;
    const float index = n * logf(d / near_dist) / logf(far_dist / near_dist);
    return index < 0.0f ? 0.0f : (index > n ? n : index);
}

/* The height falloff: exp(-falloff * max(0, py - e19y)); 1 at and below the camera height.
   The shader copy is hd in vfog_inject.comp. */
static inline float vfog_height(float py, float e19y, float falloff) {
    const float h = py - e19y;
    return expf(-falloff * (h > 0.0f ? h : 0.0f));
}

/* One 32-bit hash of a lattice point. The shader copy is noise_hash in vfog_inject.comp. */
static inline uint32_t vfog_noise_hash(int32_t x, int32_t y, int32_t z) {
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + (uint32_t)z * 2147483647u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

/* A lattice point's value in [0, 1]. The shader copy is noise_unit in vfog_inject.comp. */
static inline float vfog_noise_unit(int32_t x, int32_t y, int32_t z) {
    return (float)(vfog_noise_hash(x, y, z) >> 8) * (1.0f / 16777216.0f);
}

/* A static 3D value noise at a world point: a trilinear blend of the eight lattice values, each in [0, 1], so the
   result is in [0, 1] too. The same point gives the same value in every run.
   The shader copy is value_noise in vfog_inject.comp. */
static inline float vfog_noise3(float x, float y, float z) {
    const float fx = floorf(x), fy = floorf(y), fz = floorf(z);
    const int32_t ix = (int32_t)fx, iy = (int32_t)fy, iz = (int32_t)fz;
    float tx = x - fx, ty = y - fy, tz = z - fz;
    tx = tx * tx * (3.0f - 2.0f * tx);
    ty = ty * ty * (3.0f - 2.0f * ty);
    tz = tz * tz * (3.0f - 2.0f * tz);
    const float c000 = vfog_noise_unit(ix, iy, iz), c100 = vfog_noise_unit(ix + 1, iy, iz);
    const float c010 = vfog_noise_unit(ix, iy + 1, iz), c110 = vfog_noise_unit(ix + 1, iy + 1, iz);
    const float c001 = vfog_noise_unit(ix, iy, iz + 1), c101 = vfog_noise_unit(ix + 1, iy, iz + 1);
    const float c011 = vfog_noise_unit(ix, iy + 1, iz + 1), c111 = vfog_noise_unit(ix + 1, iy + 1, iz + 1);
    const float c00 = c000 + (c100 - c000) * tx, c10 = c010 + (c110 - c010) * tx;
    const float c01 = c001 + (c101 - c001) * tx, c11 = c011 + (c111 - c011) * tx;
    const float c0 = c00 + (c10 - c00) * ty, c1 = c01 + (c11 - c01) * ty;
    return c0 + (c1 - c0) * tz;
}

/* The noise factor with mean 1: 1 + amount * (2 * noise - 1), in [1 - amount, 1 + amount].
   The shader copy is n in vfog_inject.comp. */
static inline float vfog_noise_factor(float noise) {
    return 1.0f + VFOG_NOISE_AMOUNT * (2.0f * noise - 1.0f);
}

/* The transmittance over len of a medium with extinction sigma: exp(-sigma * len). A zero or negative len, or a zero
   or negative sigma, gives 1. The shader copy is extinction in vfog_integrate.comp. */
static inline float vfog_extinction(float sigma, float len) {
    if (!(len > 0.0f) || !(sigma > 0.0f)) return 1.0f;
    return expf(-sigma * len);
}

/* The emission weight of one step over len at extinction sigma: (1 - exp(-sigma * len)) / sigma. sigma * len below
   VFOG_INTEGRATE_SMALL_OPTICAL uses the series len * (1 - sigma * len / 2), so sigma 0 gives len. A zero or negative
   len gives 0. The shader copy is integrate_f in vfog_integrate.comp. */
static inline float vfog_integrate_f(float sigma, float len) {
    if (!(len > 0.0f)) return 0.0f;
    if (!(sigma > 0.0f)) return len;
    const float optical = sigma * len;
    if (optical < VFOG_INTEGRATE_SMALL_OPTICAL) return len * (1.0f - 0.5f * optical);
    return (1.0f - expf(-optical)) / sigma;
}

/* One front-to-back step: S += emission * f(sigma, len) * T with T before the update, then T *= ext. A NULL pointer
   changes nothing. The shader copy is integrate_step in vfog_integrate.comp. */
static inline void vfog_integrate_step(const float emission[3], float sigma, float len, float s[3], float* t) {
    if (emission == NULL || s == NULL || t == NULL) return;
    const float weight = vfog_integrate_f(sigma, len) * *t;
    for (int i = 0; i < 3; ++i) s[i] += emission[i] * weight;
    *t *= vfog_extinction(sigma, len);
}

/* One column of VFOG_SLICES voxels front to back: step to d(i + 0.5), store vec4(S, T) at texel i, then step to
   d(i + 1). voxels[i] is rgb = emission and a = sigma. A NULL pointer changes nothing.
   The shader copy is main in vfog_integrate.comp. */
static inline void vfog_integrate_column(const float voxels[][4], float near_dist, float far_dist, float out[][4]) {
    if (voxels == NULL || out == NULL) return;
    float s[3] = {0.0f, 0.0f, 0.0f};
    float t = 1.0f;
    for (int i = 0; i < VFOG_SLICES; ++i) {
        const float d0 = vfog_slice_depth((float)i, near_dist, far_dist, (float)VFOG_SLICES);
        const float dc = vfog_slice_depth((float)i + 0.5f, near_dist, far_dist, (float)VFOG_SLICES);
        const float d1 = vfog_slice_depth((float)i + 1.0f, near_dist, far_dist, (float)VFOG_SLICES);
        vfog_integrate_step(voxels[i], voxels[i][3], dc - d0, s, &t);
        out[i][0] = s[0] < VFOG_HALF_FLOAT_MAX ? s[0] : VFOG_HALF_FLOAT_MAX;
        out[i][1] = s[1] < VFOG_HALF_FLOAT_MAX ? s[1] : VFOG_HALF_FLOAT_MAX;
        out[i][2] = s[2] < VFOG_HALF_FLOAT_MAX ? s[2] : VFOG_HALF_FLOAT_MAX;
        out[i][3] = t;
        vfog_integrate_step(voxels[i], voxels[i][3], d1 - dc, s, &t);
    }
}

/* The density debug view's grey: 1 - exp(-sigma * distance), 0 for sigma 0.
   The shader copy is g in vfog_apply.frag. */
static inline float vfog_debug_grey(float sigma) { return 1.0f - expf(-sigma * VFOG_DEBUG_SIGMA_DISTANCE); }

/* The inverse projection of a column: (m * vec4(ndc, depth, 1)), four components, column-major m.
   The shader copy is the unprojection in vfog_inject.comp. */
static inline void vfog_unproject(const float m[16], const float ndc[2], float depth, float out[4]) {
    if (!m || !ndc || !out) return;
    for (int row = 0; row < 4; ++row)
        out[row] = m[row] * ndc[0] + m[4 + row] * ndc[1] + m[8 + row] * depth + m[12 + row];
}

/* The froxel's world point: e19 + normalize(unproject(ndc, dir_depth) - e19) * dist. 1 when written; 0 and no change
   for a NULL pointer or a zero w or a zero direction length.
   The shader copy is the froxel point p in vfog_inject.comp. */
static inline int vfog_froxel_world(const float m[16], const float e19[3], const float ndc[2], float dir_depth,
                                    float dist, float out[3]) {
    if (!m || !e19 || !ndc || !out) return 0;
    float clip[4];
    vfog_unproject(m, ndc, dir_depth, clip);
    if (!(fabsf(clip[3]) > 1e-9f)) return 0;
    float dir[3] = {clip[0] / clip[3] - e19[0], clip[1] / clip[3] - e19[1], clip[2] / clip[3] - e19[2]};
    const float len = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (!(len > 1e-9f)) return 0;
    for (int i = 0; i < 3; ++i) out[i] = e19[i] + dir[i] / len * dist;
    return 1;
}

/* The replica colour: S = C.rgb * k and T = 1 - k. The caller gives k = 0 for the sky (stored depth 0), which gives
   S = 0 and T = 1, so the sky keeps the scene colour. A NULL pointer changes nothing.
   The shader copy is the Replica output in vfog_apply.frag. */
static inline void vfog_replica(const float c[3], float k, float out_s[3], float* out_t) {
    if (c == NULL || out_s == NULL || out_t == NULL) return;
    out_s[0] = c[0] * k;
    out_s[1] = c[1] * k;
    out_s[2] = c[2] * k;
    *out_t = 1.0f - k;
}

/* The normalised Henyey-Greenstein phase of the cosine cos_theta with anisotropy g: (1 - g * g) /
   (4 * pi * (1 + g * g - 2 * g * cos_theta)^1.5). g is clamped to [0, VFOG_LIGHT_ANISOTROPY_MAX] and cos_theta to
   [-1, 1], so the divisor is never zero. The shader copy is hg in vfog_inject.comp. */
static inline float vfog_hg(float cos_theta, float g) {
    if (!(g >= 0.0f)) g = 0.0f;
    if (g > VFOG_LIGHT_ANISOTROPY_MAX) g = VFOG_LIGHT_ANISOTROPY_MAX;
    float ct = cos_theta;
    if (!(ct >= -1.0f)) ct = -1.0f;
    if (ct > 1.0f) ct = 1.0f;
    const float denom = 1.0f + g * g - 2.0f * g * ct;
    return (1.0f - g * g) / (4.0f * VFOG_PI * powf(denom, 1.5f));
}

/* The two-lobe sun phase: VFOG_LIGHT_PHASE_WEIGHT * HG(cos_theta, g1) + (1 - VFOG_LIGHT_PHASE_WEIGHT) *
   HG(cos_theta, VFOG_LIGHT_PHASE_G2). g1 is clamped by vfog_hg. The shader copy is phase2 in vfog_inject.comp. */
static inline float vfog_phase2(float cos_theta, float g1) {
    return VFOG_LIGHT_PHASE_WEIGHT * vfog_hg(cos_theta, g1) +
           (1.0f - VFOG_LIGHT_PHASE_WEIGHT) * vfog_hg(cos_theta, VFOG_LIGHT_PHASE_G2);
}

/* The cosine between the view direction and the direction to the sun. The stored vector points in the travel direction
   of the light, so the direction to the sun is its negative. 0 for a NULL or a zero-length vector.
   The shader copy is the cosine in vfog_inject.comp. */
static inline float vfog_sun_cos(const float view[3], const float stored_dir[3]) {
    if (!view || !stored_dir) return 0.0f;
    const float vlen = sqrtf(view[0] * view[0] + view[1] * view[1] + view[2] * view[2]);
    const float slen =
        sqrtf(stored_dir[0] * stored_dir[0] + stored_dir[1] * stored_dir[1] + stored_dir[2] * stored_dir[2]);
    if (!(vlen > 1e-9f) || !(slen > 1e-9f)) return 0.0f;
    float cos = -(view[0] * stored_dir[0] + view[1] * stored_dir[1] + view[2] * stored_dir[2]) / (vlen * slen);
    cos = cos < -1.0f ? -1.0f : (cos > 1.0f ? 1.0f : cos);
    return cos;
}

/* The sun scale that multiplies the phase: intensity * strength, and 0 when the light is off, the strength is 0 or
   less or not finite, the intensity is 0 or less or not finite, their product is not finite, the direction is NULL, or
   the direction is not finite or has zero length. The shader copy is the sun scale in vfog_inject.comp. */
static inline float vfog_sun_scale(int on, float strength, float intensity, const float stored_dir[3]) {
    if (!on || !(strength > 0.0f) || !(intensity > 0.0f) || !stored_dir) return 0.0f;
    if (!isfinite(strength) || !isfinite(intensity)) return 0.0f;
    if (!isfinite(stored_dir[0]) || !isfinite(stored_dir[1]) || !isfinite(stored_dir[2])) return 0.0f;
    const float len2 = stored_dir[0] * stored_dir[0] + stored_dir[1] * stored_dir[1] + stored_dir[2] * stored_dir[2];
    if (!(len2 > 1e-12f)) return 0.0f;
    const float scale = strength * intensity;
    if (!isfinite(scale)) return 0.0f;
    return scale;
}

/* 1 when the sun medium (the haze and the shaft medium) is on: the light is on and the sun scale is above 0. A NaN
   scale is off. */
static inline int vfog_sun_medium_on(int light_on, float sun_scale) { return light_on && sun_scale > 0.0f; }

/* The haze's extinction from its setting, the fraction the haze removes over VFOG_HAZE_REFERENCE metres:
   -ln(1 - haze) / VFOG_HAZE_REFERENCE. The setting is clamped to [0, VFOG_HAZE_MAX], so 0 or less gives 0; the caller
   gives 0 while the light is off. The inject reads the result from its uniform haze sigma. */
static inline float vfog_haze_sigma(float haze) {
    if (!(haze > 0.0f)) return 0.0f;
    const float h = haze < VFOG_HAZE_MAX ? haze : VFOG_HAZE_MAX;
    return -logf(1.0f - h) / VFOG_HAZE_REFERENCE;
}

/* The shaft medium's density from its setting, clamped to [0, VFOG_SHAFT_DENSITY_MAX]: 0 or less gives 0; the caller
   gives 0 while the light is off. The inject reads the result from its uniform shaft sigma. */
static inline float vfog_shaft_sigma(float density) {
    if (!(density > 0.0f)) return 0.0f;
    return density < VFOG_SHAFT_DENSITY_MAX ? density : VFOG_SHAFT_DENSITY_MAX;
}

/* The shaft medium's emission: s_shaft * sigma_s * (VFOG_SHAFT_SHADOW_FLOOR + (1 - VFOG_SHAFT_SHADOW_FLOOR) * vis),
   with vis clamped to [0, 1]. A NULL pointer changes nothing. The shader copy is shaft_emission in vfog_inject.comp. */
static inline void vfog_shaft_emission(const float s_shaft[3], float sigma_s, float vis, float out[3]) {
    if (!s_shaft || !out) return;
    if (!(vis >= 0.0f)) vis = 0.0f;
    if (vis > 1.0f) vis = 1.0f;
    const float shadow = VFOG_SHAFT_SHADOW_FLOOR + (1.0f - VFOG_SHAFT_SHADOW_FLOOR) * vis;
    for (int i = 0; i < 3; ++i) out[i] = s_shaft[i] * sigma_s * shadow;
}

/* The cascade of a point's ratio to the reach, as the game's receive-shadow pass picks it: the number of the three
   splits that the ratio is strictly greater than, held to count - 1. -1 for a NULL splits, a count below 1 or a ratio
   that is not finite. The shader copy is cascade_index in vfog_inject.comp. */
static inline int vfog_cascade_index(float ratio, int count, const float splits[3]) {
    if (!splits || count < 1 || !isfinite(ratio)) return -1;
    int index = 0;
    for (int i = 0; i < VFOG_CASCADE_SPLITS; ++i)
        if (ratio > splits[i]) index++;
    const int last = count - 1;
    return index < last ? index : last;
}

/* A cascade matrix with its map's depth rule and the pass's viewport transform folded in. viewport is (x, y, width,
   height) as vk_render_viewport gives it (the height can be negative); the fold turns the clip into the map texel:
   texel x = ndc.x * width / 2 + (x + width / 2) and texel y = ndc.y * height / 2 + (y + height / 2), then uv = texel /
   (map_w, map_h). The z row gets frag depth = depth_translate + depth_scale * ndc.z. So clip.xy / clip.w is the uv
   after the fold. 1 when written; 0 and no change for a NULL pointer or a map size of 0. */
static inline int vfog_cascade_fold(const float m[16], const float viewport[4], uint32_t map_w, uint32_t map_h,
                                    float depth_translate, float depth_scale, float out[16]) {
    if (!m || !viewport || !out || map_w == 0 || map_h == 0) return 0;
    float src[16];
    memcpy(src, m, sizeof src);
    const float sx = viewport[2] / (2.0f * (float)map_w);
    const float tx = (viewport[0] + viewport[2] * 0.5f) / (float)map_w;
    const float sy = viewport[3] / (2.0f * (float)map_h);
    const float ty = (viewport[1] + viewport[3] * 0.5f) / (float)map_h;
    for (int col = 0; col < 4; ++col) {
        const int x = 4 * col, y = 4 * col + 1, z = 4 * col + 2, w = 4 * col + 3;
        out[x] = sx * src[x] + tx * src[w];
        out[y] = sy * src[y] + ty * src[w];
        out[z] = depth_scale * src[z] + depth_translate * src[w];
        out[w] = src[w];
    }
    return 1;
}

/* A world point in a cascade: 1 with the map uv and the raw ndc z, or 0 for a NULL pointer, w <= 0, a value that is
   not finite, or a uv outside [0, 1]. The host folds the map's depth rule and viewport into the matrix before the
   call, so the uv is clip.xy / clip.w directly. The shader copy is the projection in cascade_vis of vfog_inject.comp. */
static inline int vfog_cascade_project(const float m[16], const float p[3], float out_uv[2], float* out_depth) {
    if (!m || !p || !out_uv || !out_depth) return 0;
    float clip[4];
    for (int row = 0; row < 4; ++row)
        clip[row] = m[row] * p[0] + m[4 + row] * p[1] + m[8 + row] * p[2] + m[12 + row];
    for (int i = 0; i < 4; ++i)
        if (!isfinite(clip[i])) return 0;
    if (!(clip[3] > 0.0f)) return 0;
    const float ndc[3] = {clip[0] / clip[3], clip[1] / clip[3], clip[2] / clip[3]};
    if (!isfinite(ndc[0]) || !isfinite(ndc[1]) || !isfinite(ndc[2])) return 0;
    const float u = ndc[0];
    const float v = ndc[1];
    if (!(u >= 0.0f && u <= 1.0f) || !(v >= 0.0f && v <= 1.0f)) return 0;
    out_uv[0] = u;
    out_uv[1] = v;
    *out_depth = ndc[2];
    return 1;
}

/* The raw ndc z of a world point in a cascade, as clip.z / clip.w: 1 with the depth, 0 for a NULL pointer, a value
   that is not finite, or clip.w <= 0. It does not check the uv bounds, so a point outside the map box still
   gives the depth. */
static inline int vfog_cascade_depth_clip(const float m[16], const float p[3], float* out_depth) {
    if (!m || !p || !out_depth) return 0;
    float clip[4];
    for (int row = 0; row < 4; ++row)
        clip[row] = m[row] * p[0] + m[4 + row] * p[1] + m[8 + row] * p[2] + m[12 + row];
    for (int i = 0; i < 4; ++i)
        if (!isfinite(clip[i])) return 0;
    if (!(clip[3] > 0.0f)) return 0;
    const float z = clip[2] / clip[3];
    if (!isfinite(z)) return 0;
    *out_depth = z;
    return 1;
}

/* The compare direction of a cascade: +1 when a smaller stored depth is nearer the sun, -1 when larger is, and 0 when
   it cannot tell (equal depths or a failed clip). It takes the depth of p and of p moved toward the sun by
   VFOG_CASCADE_SIGN_STEP as clip.z / clip.w directly, so a camera outside the map box still gets the sign;
   stored_dir is the light's travel direction, so the move is its negative. The shader copy uses the host's sign in
   the uniform. */
static inline int vfog_cascade_depth_sign(const float m[16], const float p[3], const float stored_dir[3]) {
    if (!m || !p || !stored_dir) return 0;
    const float len = sqrtf(stored_dir[0] * stored_dir[0] + stored_dir[1] * stored_dir[1] +
                            stored_dir[2] * stored_dir[2]);
    if (!(len > 1e-9f) || !isfinite(len)) return 0;
    float moved[3];
    for (int i = 0; i < 3; ++i) moved[i] = p[i] - stored_dir[i] / len * VFOG_CASCADE_SIGN_STEP;
    float depth_p, depth_moved;
    if (!vfog_cascade_depth_clip(m, p, &depth_p)) return 0;
    if (!vfog_cascade_depth_clip(m, moved, &depth_moved)) return 0;
    const float diff = depth_moved - depth_p;
    if (!isfinite(diff) || diff == 0.0f) return 0;
    return diff < 0.0f ? 1 : -1;
}

/* The shadow visibility of one depth compare: sign * (frag - stored) <= bias is lit (1), else shadowed (0). sign 0 or a
   value that is not finite gives 1. The shader copy is the compare in cascade_vis of vfog_inject.comp. */
static inline float vfog_shadow_vis(float stored, float frag, float bias, int sign) {
    if (sign == 0) return 1.0f;
    if (!isfinite(stored) || !isfinite(frag) || !isfinite(bias)) return 1.0f;
    const float s = sign > 0 ? 1.0f : -1.0f;
    return s * (frag - stored) <= bias ? 1.0f : 0.0f;
}

/* The voxel colour: the stage-1 colour plus the sun colour times the sun scale times the phase, additive. A NULL
   pointer changes nothing. The shader copy is the voxel colour in vfog_inject.comp. */
static inline void vfog_light_voxel(const float c[3], const float sun_colour[3], float sun_scale, float phase,
                                    float out[3]) {
    if (!c || !sun_colour || !out) return;
    for (int i = 0; i < 3; ++i) out[i] = c[i] + sun_colour[i] * sun_scale * phase;
}

/* The stored froxel value vec4(emission, sigma) of the game fog and the haze: the fog emits sigma_f * (C + S) and the
   haze emits sigma_h * S, and the extinction is sigma_f + sigma_h. vfog_integrate_step scales the emission by the
   step's f = (1 - exp(-sigma * len)) / sigma. A NULL pointer changes nothing.
   The shader uses shaft_voxel in vfog_inject.comp, which adds the shaft emission to this value. */
static inline void vfog_haze_voxel(const float c[3], const float s[3], float sigma_f, float sigma_h, float out[4]) {
    if (!c || !s || !out) return;
    for (int i = 0; i < 3; ++i) out[i] = sigma_f * (c[i] + s[i]) + sigma_h * s[i];
    out[3] = sigma_f + sigma_h;
}

/* The stored froxel value vec4(emission, sigma) with the shaft medium: the fog and haze emission adds the shaft
   emission, and the extinction is sigma_f + sigma_h + sigma_s, because the shaft medium scatters and so attenuates too.
   A zero sigma_s gives the old result. A NULL shaft pointer adds nothing; a NULL c, s or out changes nothing. The
   shader copy is shaft_voxel in vfog_inject.comp. */
static inline void vfog_shaft_voxel(const float c[3], const float s[3], const float shaft[3], float sigma_f,
                                    float sigma_h, float sigma_s, float out[4]) {
    if (!c || !s || !out) return;
    for (int i = 0; i < 3; ++i) out[i] = sigma_f * (c[i] + s[i]) + sigma_h * s[i] + (shaft ? shaft[i] : 0.0f);
    out[3] = sigma_f + sigma_h + sigma_s;
}

/* The base-2 radical inverse of (frame % VFOG_JITTER_FRAMES) + 1: frames 0, 1, 2, 3 give 0.5, 0.25, 0.75, 0.125. */
static inline float vfog_jitter(uint32_t frame) {
    uint32_t n = frame % VFOG_JITTER_FRAMES + 1u;
    float value = 0.0f, place = 0.5f;
    while (n) {
        if (n & 1u) value += place;
        n >>= 1;
        place *= 0.5f;
    }
    return value;
}

/* The noise offset of VFOG_WIND * fmod(t, VFOG_NOISE_WRAP_SECONDS), in noise units. */
static inline void vfog_noise_offset(double t, float out[3]) {
    if (!out) return;
    const float wrapped = (float)fmod(t, VFOG_NOISE_WRAP_SECONDS);
    for (int i = 0; i < 3; ++i) out[i] = VFOG_WIND[i] * wrapped;
}

/* The inverse of a column-major 4 x 4. 0 and no change when |det| < 1e-12 or a pointer is NULL. */
static inline int vfog_mat4_inverse(const float m[16], float out[16]) {
    if (!m || !out) return 0;
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] +
             m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] -
             m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] +
             m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] -
              m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] -
             m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] +
             m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] -
             m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] +
              m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] +
             m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] -
             m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] +
              m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] -
              m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] -
             m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] +
             m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] -
              m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] +
              m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (!(fabsf(det) > 1e-12f)) return 0;
    const float inv_det = 1.0f / det;
    for (int i = 0; i < 16; ++i) out[i] = inv[i] * inv_det;
    return 1;
}

/* The previous texture coordinate of a world point p, from the previous inverse M, e19 and far: ndc = clip.xy / clip.w,
   the slice from |p - prev_e19|, and uvw = (ndc * 0.5 + 0.5, slice / VFOG_SLICES). 1 when inside, else 0.
   The shader copy is reproject in vfog_inject.comp. */
static inline int vfog_reproject(const float prev_inv_m[16], const float prev_e19[3], float prev_far, const float p[3],
                                 float out_uvw[3]) {
    if (!prev_inv_m || !prev_e19 || !p || !out_uvw) return 0;
    float clip[4];
    for (int row = 0; row < 4; ++row)
        clip[row] = prev_inv_m[row] * p[0] + prev_inv_m[4 + row] * p[1] + prev_inv_m[8 + row] * p[2] +
                    prev_inv_m[12 + row];
    if (!(clip[3] > 0.0f)) return 0;
    const float dx = p[0] - prev_e19[0], dy = p[1] - prev_e19[1], dz = p[2] - prev_e19[2];
    const float dist = sqrtf(dx * dx + dy * dy + dz * dz);
    /* the bounds are on the distance before the clamp, so a point before near or past far is outside */
    if (!(prev_far > VFOG_NEAR) || !(dist >= VFOG_NEAR && dist <= prev_far)) return 0;
    const float s = vfog_slice_index(dist, VFOG_NEAR, prev_far, (float)VFOG_SLICES);
    const float uvw[3] = {clip[0] / clip[3] * 0.5f + 0.5f, clip[1] / clip[3] * 0.5f + 0.5f,
                          s / (float)VFOG_SLICES};
    if (uvw[0] < 0.0f || uvw[0] > 1.0f || uvw[1] < 0.0f || uvw[1] > 1.0f || uvw[2] < 0.0f || uvw[2] > 1.0f)
        return 0;
    for (int i = 0; i < 3; ++i) out_uvw[i] = uvw[i];
    return 1;
}

/* The history weight: VFOG_HISTORY_KEEP only when both the history and the reprojection are valid. */
static inline float vfog_history_weight(int have_history, int inside) {
    return have_history && inside ? VFOG_HISTORY_KEEP : 0.0f;
}

/* result = mix(current, history, w) on the four channels. A NULL pointer changes nothing. */
static inline void vfog_history_blend(const float cur[4], const float hist[4], float w, float out[4]) {
    if (!cur || !hist || !out) return;
    for (int i = 0; i < 4; ++i) out[i] = cur[i] + (hist[i] - cur[i]) * w;
}

/* 1 when the camera moved more than VFOG_CUT_DISTANCE or turned more than VFOG_CUT_ANGLE_DEG. */
static inline int vfog_history_cut(const float prev_e19[3], const float e19[3], const float prev_dir[3],
                                   const float dir[3]) {
    if (!prev_e19 || !e19 || !prev_dir || !dir) return 0;
    const float dx = e19[0] - prev_e19[0], dy = e19[1] - prev_e19[1], dz = e19[2] - prev_e19[2];
    if (dx * dx + dy * dy + dz * dz > VFOG_CUT_DISTANCE * VFOG_CUT_DISTANCE) return 1;
    float dot = prev_dir[0] * dir[0] + prev_dir[1] * dir[1] + prev_dir[2] * dir[2];
    dot = dot < -1.0f ? -1.0f : (dot > 1.0f ? 1.0f : dot);
    const float angle = acosf(dot) * (180.0f / 3.14159265358979323846f);
    return angle > VFOG_CUT_ANGLE_DEG;
}

/* 1 when the density history must be dropped: the light-on flag changed, the light debug view changed, or the Sun
   shadow view runs with the light on, which writes debug values into the volume. */
static inline int vfog_history_drop(int prev_light_on, int light_on, int prev_debug, int debug) {
    if (light_on != prev_light_on) return 1;
    if (debug != prev_debug) return 1;
    return light_on && debug == VFOG_LIGHT_DEBUG_SUN_SHADOW;
}

/* The fog colour c corrected by the grade U of vfog_math's grade_correction with a neutral contrast: the offset is 0, so
   only U * c is left. Each channel is clamped to >= 0. A NULL pointer changes nothing. */
static inline void vfog_tint(const float c[3], float saturation, float temperature, float brightness, float out[3]) {
    if (!c || !out) return;
    float u[3][3], offset[3];
    grade_correction(saturation, GRADE_CONTRAST_NEUTRAL, brightness, temperature, u, offset);
    for (int i = 0; i < 3; ++i) {
        float value = offset[i];
        for (int j = 0; j < 3; ++j) value += u[i][j] * c[j];
        out[i] = value > 0.0f ? value : 0.0f;
    }
}

#endif

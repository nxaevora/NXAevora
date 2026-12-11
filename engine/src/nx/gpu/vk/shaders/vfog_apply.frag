// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The volumetric fog, fourth unit: the real apply on the lit scene colour. With the debug view Off it samples the
// integrated volume, so the blend writes S + scene * T. The game's own fog mix is already removed from the scene, so
// the debug views still add it back from the captured constants (Replica), write a flat fog colour (Flat colour) or
// sample the density volume as grey (Density). Fog only writes S over black. The sky (stored depth 0) writes S = 0 and
// T = 1 so it keeps the scene, and black in Fog only.
#version 450
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_fog;
layout(set = 0, binding = 0) uniform sampler2D u_depth; // the scene depth, the raw value in R
layout(set = 0, binding = 2) uniform sampler3D u_volume; // the injected density volume, rgb the emission and a sigma
layout(set = 0, binding = 3) uniform sampler3D u_integrated; // the integrated volume, rgb S and a T
layout(set = 0, binding = 1) uniform Vfog {
    vec4 c;         // bank 3 element 63: rgb fog colour, a fog alpha
    vec4 e64;       // bank 3 element 64: x, y distance ramp; z, w height ramp
    vec4 e19;       // bank 4 element 19: xyz the reference point
    mat4 m;         // bank 4 elements 12-15: the four columns of M
    vec4 viewport;  // scene viewport x, y, width, height (height may be negative)
    vec4 floorv;    // x: the floor of both normalisers; y: 1 when the values are valid; z: the haze and shaft sigma
} fog;
layout(push_constant) uniform VfogPush {
    uvec4 mode; // x: the debug view, 1 Replica, 2 Flat colour, 3 Density or 4 Fog only
} pc;

// The froxel grid and its slices, as vfog_math.h; near is fixed, far is e64.y clamped.
const int GRID_X = 160;
const int GRID_Y = 90;
const int SLICES = 64;
const float NEAR = 0.5;
const float FAR_MIN = 50.0;
const float FAR_MAX = 5000.0;
const float DEBUG_SIGMA_DISTANCE = 100.0;

void main() {
    ivec2 pix = ivec2(gl_FragCoord.xy);
    float stored = texelFetch(u_depth, pix, 0).r;
    // The far plane (stored depth 0, no geometry) is not fogged. Fog only shows the fog over black, so it is black.
    if (!(stored > 0.0)) {
        o_fog = pc.mode.x == 4u ? vec4(0.0) : vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    if (pc.mode.x == 2u) {
        o_fog = vec4(fog.c.rgb, 0.0);
        return;
    }
    // Sun shadow: the injected froxel's cascade visibility (red) and HG phase (green), at this pixel's froxel.
    if (pc.mode.x == 5u) {
        if (fog.viewport.z == 0.0 || fog.viewport.w == 0.0) {
            o_fog = vec4(0.0, 0.0, 0.0, 0.0);
            return;
        }
        vec2 ndc = 2.0 * (gl_FragCoord.xy - fog.viewport.xy) / fog.viewport.zw - 1.0;
        vec4 p = fog.m * vec4(ndc, stored, 1.0);
        if (!(abs(p.w) > 1e-9)) {
            o_fog = vec4(0.0, 0.0, 0.0, 0.0);
            return;
        }
        float dist = length(p.xyz / p.w - fog.e19.xyz);
        float far = clamp(fog.e64.y, FAR_MIN, FAR_MAX); // as vfog_far in vfog_math.h
        float index = 0.0;
        // as vfog_slice_index in vfog_math.h
        if (far > NEAR && dist > 0.0) index = clamp(float(SLICES) * log(dist / NEAR) / log(far / NEAR), 0.0, float(SLICES));
        vec2 t = (gl_FragCoord.xy - fog.viewport.xy) / fog.viewport.zw;
        ivec2 cell = clamp(ivec2(t * vec2(float(GRID_X), float(GRID_Y))), ivec2(0), ivec2(GRID_X - 1, GRID_Y - 1));
        int slice = clamp(int(index), 0, SLICES - 1);
        vec4 v = texelFetch(u_volume, ivec3(cell, slice), 0);
        o_fog = vec4(v.r, v.g, 0.0, 0.0);
        return;
    }
    // The density view: the volume at the pixel's froxel, grey 1 - exp(-sigma * distance), so T = 0.
    if (pc.mode.x == 3u) {
        if (fog.viewport.z == 0.0 || fog.viewport.w == 0.0) {
            o_fog = vec4(0.0, 0.0, 0.0, 1.0);
            return;
        }
        vec2 ndc = 2.0 * (gl_FragCoord.xy - fog.viewport.xy) / fog.viewport.zw - 1.0;
        vec4 p = fog.m * vec4(ndc, stored, 1.0);
        if (!(abs(p.w) > 1e-9)) {
            o_fog = vec4(0.0, 0.0, 0.0, 1.0);
            return;
        }
        float dist = length(p.xyz / p.w - fog.e19.xyz);
        float far = clamp(fog.e64.y, FAR_MIN, FAR_MAX); // as vfog_far in vfog_math.h
        float index = 0.0;
        // as vfog_slice_index in vfog_math.h
        if (far > NEAR && dist > 0.0) index = clamp(float(SLICES) * log(dist / NEAR) / log(far / NEAR), 0.0, float(SLICES));
        vec2 t = (gl_FragCoord.xy - fog.viewport.xy) / fog.viewport.zw;
        // the game fog only: the stored sigma holds the haze and the shaft medium too
        float sigma = max(0.0, texture(u_volume, vec3(t, index / float(SLICES))).a - fog.floorv.z);
        float g = 1.0 - exp(-sigma * DEBUG_SIGMA_DISTANCE); // as vfog_debug_grey in vfog_math.h
        o_fog = vec4(g, g, g, 0.0);
        return;
    }
    // Replica: the lit draw's fog factor k, the two ramps of D and H, their sum clamped, times the fog alpha.
    if (pc.mode.x == 1u) {
        // as vfog_fog_k in vfog_math.h
        float k = 0.0;
        if (fog.floorv.y > 0.5 && fog.viewport.z != 0.0 && fog.viewport.w != 0.0) {
            vec2 ndc = 2.0 * (gl_FragCoord.xy - fog.viewport.xy) / fog.viewport.zw - 1.0;
            vec4 p = fog.m * vec4(ndc, stored, 1.0);
            if (abs(p.w) > 1e-9) {
                vec3 world = p.xyz / p.w;
                float dist = length(world - fog.e19.xyz);
                float height = abs(world.y - fog.e19.y);
                float denom_d = max(fog.e64.y - fog.e64.x, fog.floorv.x);
                float denom_h = max(fog.e64.w - fog.e64.z, fog.floorv.x);
                float ramp_d = denom_d > 0.0 ? clamp((dist - fog.e64.x) / denom_d, 0.0, 1.0) : 0.0;
                float ramp_h = denom_h > 0.0 ? clamp((height - fog.e64.z) / denom_h, 0.0, 1.0) : 0.0;
                k = clamp(ramp_d + ramp_h, 0.0, 1.0) * fog.c.a;
            }
        }
        // as vfog_replica in vfog_math.h
        o_fog = vec4(fog.c.rgb * k, 1.0 - k);
        return;
    }
    // Off: the real apply samples the integrated volume at the pixel's froxel, S = rgb and T = a.
    if (fog.viewport.z == 0.0 || fog.viewport.w == 0.0) {
        o_fog = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    vec2 ndc = 2.0 * (gl_FragCoord.xy - fog.viewport.xy) / fog.viewport.zw - 1.0;
    vec4 p = fog.m * vec4(ndc, stored, 1.0);
    if (!(abs(p.w) > 1e-9)) {
        o_fog = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    float dist = length(p.xyz / p.w - fog.e19.xyz);
    float far = clamp(fog.e64.y, FAR_MIN, FAR_MAX); // as vfog_far in vfog_math.h
    float index = 0.0;
    // as vfog_slice_index in vfog_math.h
    if (far > NEAR && dist > 0.0) index = clamp(float(SLICES) * log(dist / NEAR) / log(far / NEAR), 0.0, float(SLICES));
    vec2 t = (gl_FragCoord.xy - fog.viewport.xy) / fog.viewport.zw;
    vec4 outv = texture(u_integrated, vec3(t, index / float(SLICES)));
    // Fog only writes S with T = 0, so the blend leaves the fog over black.
    o_fog = pc.mode.x == 4u ? vec4(outv.rgb, 0.0) : outv;
}

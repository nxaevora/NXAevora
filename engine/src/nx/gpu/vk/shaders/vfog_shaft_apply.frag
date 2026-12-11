// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The screen-space radial sun shafts, composite: rgb = tint * soft bound of shaft * gain with alpha keep. The blend is
// the vfog apply's: source ONE and destination SRC_ALPHA, so keep 1 adds the shafts and keep 0 writes them over black.
#version 450
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_shaft;
layout(set = 0, binding = 0) uniform sampler2D u_shaft;
layout(push_constant) uniform VfogShaftApplyPush {
    vec4 colour; // rgb the shaft tint, a the keep
    vec4 flags; // x 1 when the shaft compute ran, y the gain, z VFOG_SHAFT_ADD_MAX
} pc;

// as vfog_shaft_soft_add in vfog_shaft_math.h: m * (1 - exp(-x / m)), 0 for x <= 0, m <= 0 or a non-finite x.
float shaft_soft_add(float x, float m) {
    if (!(x > 0.0) || !(m > 0.0) || isnan(x) || isinf(x)) return 0.0;
    return m * (1.0 - exp(-x / m));
}

void main() {
    vec3 rgb = vec3(0.0);
    if (pc.flags.x != 0.0) rgb = pc.colour.rgb * shaft_soft_add(texture(u_shaft, v_uv).r * pc.flags.y, pc.flags.z);
    o_shaft = vec4(rgb, pc.colour.a);
}

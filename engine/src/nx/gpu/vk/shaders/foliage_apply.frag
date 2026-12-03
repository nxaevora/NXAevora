// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The foliage light on the lit scene colour: a back light for leaves and grass from a view lobe and a view-independent
// transmission. It reads the albedo and material mask, the world normal, the depth and the sun shadow mask, and adds
// its light with a ONE/ONE blend. It never reads the colour target, and it changes only the pixels whose material id is
// in the mask.
#version 450
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_light;
layout(set = 0, binding = 0) uniform sampler2D u_albedo; // tex 4: linear RGB albedo, A the material byte
layout(set = 0, binding = 1) uniform sampler2D u_normal; // 0x2C: the octahedral world normal
layout(set = 0, binding = 2) uniform sampler2D u_depth;  // the scene depth, the raw value in R
layout(set = 0, binding = 3) uniform sampler2D u_shadow; // the R8 sun mask, read only for the sun mask bit pixels, else the sun visibility is 1
layout(set = 0, binding = 4) uniform FoliageScene {
    mat4 world;  // NDC xy and the raw depth to world
    vec4 camera; // xyz: the camera point in world
} scene;
layout(push_constant) uniform FoliagePush {
    vec4 sun;    // xyz: T, the direction the light travels; w: the intensity times the strength
    vec4 colour; // rgb: the sun colour; a: the normal decode scale
    vec4 params; // x: distortion, y: power, z: the leaves weight, w: the grass weight
    uvec2 leaf;  // the material ids of the leaves
    uvec2 grass; // the material ids of the grass
    vec4 viewport; // x, y, width, height of the lit draw's scene viewport (height may be negative)
    uvec4 mode;  // x: the debug view, 0 to 4; y: the transmission weight, as float bits
} pc;

#define FOLIAGE_W_EPSILON 1e-9
#define FOLIAGE_DIR_EPSILON 1e-9
#define FOLIAGE_DEBUG_LIGHT_SCALE 4.0
/* The game writes the 0xC sun mask only for the pixels whose material byte has this bit; the others use a sun
   visibility of 1. */
#define FOLIAGE_SUN_MASK_BIT 2u

// The G-buffer 0x2C world normal: the same octahedral decode as ao_math.h's ao_normal_decode, without the view turn.
vec3 gbuffer_normal(vec3 t, float scale) {
    float g16 = t.g * 15.9375;
    float ghi = floor(g16);
    vec2 d = clamp(vec2(t.r * 4080.0 + ghi, (g16 - ghi) * 4096.0 + t.b * 255.0) * scale - 1.0, -1.0, 1.0);
    float z = 1.0 - abs(d.x) - abs(d.y);
    if (z < 0.0) d = vec2((d.x < 0.0 ? -1.0 : 1.0) * (1.0 - abs(d.y)),
                          (d.y < 0.0 ? -1.0 : 1.0) * (1.0 - abs(d.x)));
    return normalize(vec3(d, z));
}

// The foliage light: its light is added to the scene colour; the material masks pick the leaves' or the grass' weight.
// The light is the view lobe plus the transmission weight times the sun that comes through the leaf from behind. A debug
// mode writes a grey value in place of the scene colour for every pixel, also the pixels with no mask bit.
void main() {
    ivec2 pix = ivec2(gl_FragCoord.xy);
    vec4 albedo = texelFetch(u_albedo, pix, 0);
    uint material = uint(round(clamp(albedo.a, 0.0, 1.0) * 255.0));
    uint id = material & 63u;
    uint word = id >> 5u;
    uint bit = 1u << (id & 31u);
    bool is_leaf = (pc.leaf[word] & bit) != 0u;
    bool is_grass = (pc.grass[word] & bit) != 0u;
    bool selected = is_leaf || is_grass;
    uint mode = pc.mode.x;
    bool debug = mode >= 1u && mode <= 4u;
    if (!debug && !selected) discard;
    float raw = texelFetch(u_depth, pix, 0).r;
    vec2 ndc = 2.0 * (gl_FragCoord.xy - pc.viewport.xy) / pc.viewport.zw - 1.0;
    vec4 p = scene.world * vec4(ndc, raw, 1.0);
    bool has_world = raw > 0.0 && abs(p.w) > FOLIAGE_W_EPSILON;
    vec3 world = has_world ? p.xyz / p.w : vec3(0.0);
    vec3 T = pc.sun.xyz;
    vec3 to_camera = scene.camera.xyz - world;
    float to_camera_length = length(to_camera);
    bool has_view = has_world && to_camera_length > FOLIAGE_DIR_EPSILON;
    vec3 V = has_view ? to_camera / to_camera_length : vec3(0.0);
    vec3 N = gbuffer_normal(texelFetch(u_normal, pix, 0).rgb, pc.colour.a);
    /* Two-sided leaves keep the stored normal on their back side. Grass stores a constant up normal, so a turn there
       would flip it at the camera height. */
    if (is_leaf && has_view && dot(N, V) < 0.0) N = -N;
    vec3 half_dir = -T + N * pc.params.x;
    float half_length = length(half_dir);
    bool has_half = half_length > FOLIAGE_DIR_EPSILON;
    vec3 H = has_half ? half_dir / half_length : vec3(0.0);
    float lobe = (has_view && has_half) ? pow(clamp(dot(V, -H), 0.0, 1.0), pc.params.y) : 0.0;
    float transmission = (has_view && has_half) ? clamp(dot(N, T), 0.0, 1.0) : 0.0;
    float back = lobe + uintBitsToFloat(pc.mode.y) * transmission;
    ivec2 depth_size = textureSize(u_depth, 0);
    ivec2 mask_size = textureSize(u_shadow, 0);
    ivec2 mask_pix = mask_size == depth_size ? pix : ivec2(((2 * pix + 1) * mask_size) / (2 * depth_size));
    float shadow = ((material & FOLIAGE_SUN_MASK_BIT) != 0u) ? texelFetch(u_shadow, mask_pix, 0).r : 1.0;
    float weight = is_leaf ? pc.params.z : (is_grass ? pc.params.w : 0.0);
    vec3 light = albedo.rgb * pc.colour.rgb * pc.sun.w * shadow * back * weight;
    if (debug) {
        float grey = 0.0;
        if (mode == 1u) grey = is_leaf ? 1.0 : (is_grass ? 0.5 : 0.0);
        else if (selected && mode == 2u) grey = clamp(back, 0.0, 1.0);
        else if (selected && mode == 3u) grey = shadow;
        else if (selected && mode == 4u)
            grey = clamp(dot(light, vec3(0.2126, 0.7152, 0.0722)) * FOLIAGE_DEBUG_LIGHT_SCALE, 0.0, 1.0);
        o_light = vec4(vec3(grey), 1.0);
        return;
    }
    if (!(raw > 0.0)) discard;
    if (!(abs(p.w) > FOLIAGE_W_EPSILON)) discard;
    if (!(to_camera_length > FOLIAGE_DIR_EPSILON)) discard;
    if (!(half_length > FOLIAGE_DIR_EPSILON)) discard;
    o_light = vec4(light, 0.0);
}

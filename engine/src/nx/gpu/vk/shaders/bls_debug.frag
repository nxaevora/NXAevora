// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The Better Lighting System's debug view: one G-buffer channel of the lit draw, written in place of the game's lit
// colour. It declares the game program's interface (fragment set 1, the textures at 34 + slot, the constant banks, the
// render scale, the 48-byte push constant and output 0) and reads the G-buffer at the translated program's pixel. One
// build for each view: BLS_VIEW is 1 material, 2 normal, 3 roughness, 4 metalness, 5 occlusion and 6 shadow.
#version 450
#ifndef BLS_VIEW
#define BLS_VIEW 1
#endif

layout(location = 0) in vec4 v_attr0; // the translated program's fragment input
layout(location = 0) out vec4 o_colour;

// The translated program's fragment set 1: its texture slots and constant banks. Only the G-buffer reads are used.
layout(set = 1, binding = 34) uniform sampler2D u_normal;      // slot 0, 0x2C: the octahedral normal and roughness
layout(set = 1, binding = 35) uniform sampler2D u_depth;       // slot 1, 0x32
layout(set = 1, binding = 36) uniform sampler2D u_size;        // slot 2, 0x36 as 2D
layout(set = 1, binding = 37) uniform sampler2D u_occlusion;   // slot 3, 0x38
layout(set = 1, binding = 38) uniform sampler2D u_material;    // slot 4, 0x2A: base colour and the material byte
layout(set = 1, binding = 39) uniform sampler2D u_metal;       // slot 5, 0x2E: 1 - occlusion in R, metalness in G
layout(set = 1, binding = 40) uniform samplerCube u_diffuse;    // slot 6, 0x34
layout(set = 1, binding = 41) uniform sampler2D u_diffuse_vol;  // slot 7, 0x8
layout(set = 1, binding = 42) uniform samplerCube u_reflection; // slot 8, 0x36 as a cube
layout(set = 1, binding = 43) uniform sampler2D u_specular_vol; // slot 9, 0xA
layout(set = 1, binding = 44) uniform sampler2D u_shadow;       // slot 10, 0xC: the sun shadow mask
layout(set = 1, binding = 45) uniform sampler2D u_emissive;     // slot 11, 0x30
layout(set = 1, binding = 46) uniform sampler2D u_unknown;      // slot 12, 0x3A
layout(set = 1, binding = 1) uniform BlsBank1 { uvec4 word[4096]; } bank1;
layout(set = 1, binding = 3) uniform BlsBank3 { uvec4 word[4096]; } bank3;
layout(set = 1, binding = 4) uniform BlsBank4 { uvec4 word[4096]; } bank4;
layout(set = 1, binding = 16) uniform BlsBank16 { uvec4 word[4096]; } bank16;
layout(set = 1, binding = 106) uniform BlsScale { vec4 scale[1]; } render_scale; // x: 1 / the resolution scale

layout(push_constant) uniform BlsPush {
    vec4 vert;   // offset 0
    vec4 frag;   // offset 16, the translated program's fragment part
    uvec4 texel; // offset 32: x/y the scaled slots 0-31/32-63, z/w the same for the own-position bit
} pc;

// The palette levels of bls_math.h's 4x4x4 cube: bits 0-1 red, 2-3 green and 4-5 blue.
float palette_level(uint level) {
    if (level == 0u) return 0.0;
    if (level == 1u) return 0.33333334;
    if (level == 2u) return 0.6666667;
    return 1.0;
}

vec3 palette_colour(uint id) {
    return vec3(palette_level(id & 3u), palette_level((id >> 2) & 3u), palette_level((id >> 4) & 3u));
}

// The standard octahedral decode of the stored red and green: z = 1 - |x| - |y|, folded where it is negative.
vec3 octahedral(vec2 stored) {
    vec2 f = stored * 2.0 - 1.0;
    float z = 1.0 - abs(f.x) - abs(f.y);
    vec2 d = f;
    if (z < 0.0)
        d = (1.0 - abs(f.yx)) * vec2(f.x < 0.0 ? -1.0 : 1.0, f.y < 0.0 ? -1.0 : 1.0);
    return normalize(vec3(d, z));
}

// One axis of spirv_translate.c's scaled_coords (the fetch form), as bls_math.h's bls_fetch_pixel.
int fetch_axis(float frag, float reciprocal, float scale, bool scaled, bool own) {
    int guest = int(frag * reciprocal);
    float factor = scaled ? scale : 1.0;
    float pixel = own ? float(guest) * factor + mod(frag, factor) : (float(guest) + 0.5) * factor;
    return int(floor(pixel));
}

// The pixel of a G-buffer slot: its scaled and own-position bits in the push block give the mapping.
ivec2 fetch_pixel(uint slot) {
    float reciprocal = render_scale.scale[0].x;
    float scale = render_scale.scale[0].z;
    bool scaled = ((pc.texel.x >> slot) & 1u) != 0u;
    bool own = ((pc.texel.z >> slot) & 1u) != 0u;
    return ivec2(fetch_axis(gl_FragCoord.x, reciprocal, scale, scaled, own),
                 fetch_axis(gl_FragCoord.y, reciprocal, scale, scaled, own));
}

// The material byte of the base colour's alpha.
uint material_id(ivec2 pix) {
    float a = texelFetch(u_material, pix, 0).a;
    return uint(clamp(a, 0.0, 1.0) * 255.0 + 0.5);
}

void main() {
    // Each G-buffer texture is read at the pixel that the translated program's scaled_coords gives for its slot.
    vec4 colour = vec4(0.0, 0.0, 0.0, 1.0);
#if BLS_VIEW == 1
    uint m = material_id(fetch_pixel(4u));
    float shade = (m & 2u) != 0u ? 1.0 : 0.5;
    colour = vec4(palette_colour(m & 63u) * shade, 1.0);
#elif BLS_VIEW == 2
    colour = vec4(octahedral(texelFetch(u_normal, fetch_pixel(0u), 0).rg) * 0.5 + 0.5, 1.0);
#elif BLS_VIEW == 3
    colour = vec4(vec3(texelFetch(u_normal, fetch_pixel(0u), 0).a), 1.0);
#elif BLS_VIEW == 4
    colour = vec4(vec3(texelFetch(u_metal, fetch_pixel(5u), 0).g), 1.0);
#elif BLS_VIEW == 5
    colour = vec4(vec3(1.0 - texelFetch(u_metal, fetch_pixel(5u), 0).r), 1.0);
#elif BLS_VIEW == 6
    if ((material_id(fetch_pixel(4u)) & 2u) != 0u)
        colour = vec4(vec3(texelFetch(u_shadow, fetch_pixel(10u), 0).r), 1.0);
    else colour = vec4(0.0, 0.0, 1.0, 1.0);
#endif
    o_colour = colour;
}

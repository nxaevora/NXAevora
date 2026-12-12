/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The rules of the Better Lighting System without the renderer: the lit program that the debug view replaces, its
   texture slot table and constant bank set, the interface compare, the substitution decision, the material bit fields,
   the palette and the debug view. Pure C, no Vulkan call, no global and no allocation; a refused call returns its
   reason and changes nothing. */
#ifndef SNX_VK_BLS_MATH_H
#define SNX_VK_BLS_MATH_H
#include <math.h>
#include <stddef.h>
#include <stdint.h>

/* The fragment program of the game's lit draws that the debug view replaces (89619027ba43e5d3). */
#define BLS_LIT_HASH UINT64_C(0x89619027ba43e5d3)
/* The second lit program, printed by the diagnostic and never replaced (fddd1ce88da11da0). */
#define BLS_LIT_HASH_SECOND UINT64_C(0xfddd1ce88da11da0)
/* The texture slots of 89619027: the handle word, the ShaderInfo type (1 2D, 3 cube) and the constant banks. */
#define BLS_SLOT_COUNT 13
#define BLS_IFACE_OK (-1)
#define BLS_IFACE_BANKS BLS_SLOT_COUNT
#define BLS_HANDLE_NORMAL 0x2Cu
#define BLS_HANDLE_DEPTH 0x32u
#define BLS_HANDLE_SIZE 0x36u
#define BLS_HANDLE_OCCLUSION 0x38u
#define BLS_HANDLE_MATERIAL 0x2Au
#define BLS_HANDLE_METAL 0x2Eu
#define BLS_HANDLE_DIFFUSE 0x34u
#define BLS_HANDLE_DIFFUSE_VOLUME 0x8u
#define BLS_HANDLE_SPECULAR_VOLUME 0xAu
#define BLS_HANDLE_SUN_SHADOW 0xCu
#define BLS_HANDLE_EMISSIVE 0x30u
#define BLS_HANDLE_UNKNOWN 0x3Au
/* The banks the program reads: 1, 3, 4 and 16. */
#define BLS_BANK_MASK ((UINT32_C(1) << 1) | (UINT32_C(1) << 3) | (UINT32_C(1) << 4) | (UINT32_C(1) << 16))

/* The debug views, in the order the setting lists them. 0 is off, so no host program is drawn. */
enum {
    BLS_VIEW_OFF = 0,
    BLS_VIEW_MATERIAL = 1,
    BLS_VIEW_NORMAL = 2,
    BLS_VIEW_ROUGHNESS = 3,
    BLS_VIEW_METALNESS = 4,
    BLS_VIEW_OCCLUSION = 5,
    BLS_VIEW_SHADOW = 6
};

/* The material byte's fields: the low six bits are the id, bit 1 the sun shadow, bits 2..4 the light index, bit 5
   the roughness remap and bits 6..7 the shading model. */
#define BLS_MATERIAL_ID_BITS 0x3Fu
#define BLS_MATERIAL_SUN_SHIFT 1u
#define BLS_MATERIAL_LIGHT_SHIFT 2u
#define BLS_MATERIAL_LIGHT_BITS 0x7u
#define BLS_MATERIAL_REMAP_SHIFT 5u
#define BLS_MATERIAL_MODEL_SHIFT 6u
#define BLS_MATERIAL_MODEL_BITS 0x3u
/* The palette holds one colour for each of the low six id bits. */
#define BLS_PALETTE_SIZE 64u
/* The two levels a colour is scaled by: half when the sun shadow bit is 0, the whole when it is 1. */
#define BLS_PALETTE_SHADE 0.5f

/* The handle word of a slot, 0 for a slot out of the table. */
static inline uint32_t bls_slot_handle(int slot) {
    switch (slot) {
        case 0: return BLS_HANDLE_NORMAL;
        case 1: return BLS_HANDLE_DEPTH;
        case 2: return BLS_HANDLE_SIZE;
        case 3: return BLS_HANDLE_OCCLUSION;
        case 4: return BLS_HANDLE_MATERIAL;
        case 5: return BLS_HANDLE_METAL;
        case 6: return BLS_HANDLE_DIFFUSE;
        case 7: return BLS_HANDLE_DIFFUSE_VOLUME;
        case 8: return BLS_HANDLE_SIZE;
        case 9: return BLS_HANDLE_SPECULAR_VOLUME;
        case 10: return BLS_HANDLE_SUN_SHADOW;
        case 11: return BLS_HANDLE_EMISSIVE;
        case 12: return BLS_HANDLE_UNKNOWN;
        default: return 0u;
    }
}

/* The ShaderInfo type of a slot: 3 for the two cube slots, 1 for the 2D ones, 0 for a slot out of the table. */
static inline uint8_t bls_slot_type(int slot) {
    switch (slot) {
        case 0:
        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
        case 7:
        case 9:
        case 10:
        case 11:
        case 12: return 1u;
        case 6:
        case 8: return 3u;
        default: return 0u;
    }
}

/* The bank set of 89619027. */
static inline uint32_t bls_bank_mask(void) { return BLS_BANK_MASK; }

/* The pixel of one axis of a fragment's texture fetch, as spirv_translate.c's scaled_coords: the guest pixel from the
   fragment's position over the reciprocal, then the scaled and rounded pixel or, with the own-position bit, the
   fragment's own pixel. */
static inline int32_t bls_fetch_pixel(float fragment, float reciprocal, float scale, int scaled, int own) {
    const int32_t guest = (int32_t)(fragment * reciprocal);
    const float factor = scaled ? scale : 1.0f;
    const float rounded = ((float)guest + 0.5f) * factor;
    const float own_pixel = (float)guest * factor + fmodf(fragment, factor);
    return (int32_t)floorf(own ? own_pixel : rounded);
}

/* The first difference of a program's interface against the table: a slot 0..12, BLS_IFACE_BANKS when only the bank
   mask differs, or BLS_IFACE_OK. A NULL table is refused with BLS_IFACE_BANKS. The table has no array slot. */
static inline int bls_iface_diff(const uint32_t handle[BLS_SLOT_COUNT], const uint8_t type[BLS_SLOT_COUNT],
                                 const uint8_t array[BLS_SLOT_COUNT], uint32_t bank_mask) {
    if (handle == NULL || type == NULL || array == NULL) return BLS_IFACE_BANKS;
    for (int i = 0; i < BLS_SLOT_COUNT; ++i)
        if (handle[i] != bls_slot_handle(i) || type[i] != bls_slot_type(i) || array[i] != 0u) return i;
    if (bank_mask != bls_bank_mask()) return BLS_IFACE_BANKS;
    return BLS_IFACE_OK;
}

/* 1 when the host program replaces the drawn one: the setting on, a debug view chosen, the game program 89619027,
   no variant key and a matching interface. */
static inline int bls_substitute(int better_lighting, int debug_view, uint64_t hash, int fk_zero, int iface_ok) {
    return better_lighting && debug_view != BLS_VIEW_OFF && hash == BLS_LIT_HASH && fk_zero && iface_ok;
}

/* The material id: the low six bits of the alpha byte. */
static inline uint32_t bls_material_id(uint32_t material) { return material & BLS_MATERIAL_ID_BITS; }

/* The sun shadow bit: 1 when the 0xC shadow mask is valid for the pixel. */
static inline uint32_t bls_material_sun_bit(uint32_t material) { return (material >> BLS_MATERIAL_SUN_SHIFT) & 1u; }

/* The light index of bits 2..4. */
static inline uint32_t bls_material_light(uint32_t material) {
    return (material >> BLS_MATERIAL_LIGHT_SHIFT) & BLS_MATERIAL_LIGHT_BITS;
}

/* The roughness remap bit 5. */
static inline uint32_t bls_material_remap(uint32_t material) { return (material >> BLS_MATERIAL_REMAP_SHIFT) & 1u; }

/* The shading model of bits 6..7. */
static inline uint32_t bls_material_model(uint32_t material) {
    return (material >> BLS_MATERIAL_MODEL_SHIFT) & BLS_MATERIAL_MODEL_BITS;
}

/* The palette's shade: half without the sun shadow, the whole with it. */
static inline float bls_material_shade(uint32_t material) {
    return bls_material_sun_bit(material) ? 1.0f : BLS_PALETTE_SHADE;
}

/* One channel of the 4x4x4 palette: four levels from 0 to 1. */
static inline float bls_palette_level(uint32_t level) {
    switch (level & 3u) {
        case 0: return 0.0f;
        case 1: return 1.0f / 3.0f;
        case 2: return 2.0f / 3.0f;
        default: return 1.0f;
    }
}

/* The colour of an id: bits 0-1 red, 2-3 green and 4-5 blue, so 64 distinct colours. 0 and no change of out for a
   NULL pointer. */
static inline void bls_palette_colour(uint32_t id, float out[3]) {
    if (out == NULL) return;
    out[0] = bls_palette_level(id);
    out[1] = bls_palette_level(id >> 2);
    out[2] = bls_palette_level(id >> 4);
}

/* The debug view of a setting value: the value 0 to 6, else 0. */
static inline int bls_debug_view(int value) {
    return value >= BLS_VIEW_OFF && value <= BLS_VIEW_SHADOW ? value : BLS_VIEW_OFF;
}

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The rules of the foliage light pass without the renderer: the lit draw's program hash, the material ids and their
   class weights, the leaf and grass masks, the viewport check, the input bank sizes, the sun direction and the
   injection point. Pure C, no Vulkan call, no global and no allocation; a refused call returns its reason and changes
   nothing. */
#ifndef SNX_VK_FOLIAGE_MATH_H
#define SNX_VK_FOLIAGE_MATH_H
#include <math.h>
#include <stdint.h>

/* The fragment program of the game's lit draws (89619027ba43e5d3). */
#define FOLIAGE_LIT_HASH UINT64_C(0x89619027ba43e5d3)
/* The fragment bank sizes the captured inputs need: bank 1 keeps the normal scale at 0, bank 3 the sun at +0x490,
   +0x950 and +0x95C, and bank 4 the world matrix at +0xC0 and the camera at +0x130. */
#define FOLIAGE_BANK1_SIZE 0x004u
#define FOLIAGE_BANK3_SIZE 0x960u
#define FOLIAGE_BANK4_SIZE 0x140u
/* The sentinel of a zero-length sun vector: a shorter vector is refused. */
#define FOLIAGE_SUN_EPSILON 1e-6f
/* The back-light shape: the normal distortion, the power of its lobe and the weight of the transmission. */
#define FOLIAGE_DISTORTION 0.2f
#define FOLIAGE_POWER 6.0f
/* The weight of the view-independent transmission term against the lobe. */
#define FOLIAGE_TRANSMISSION 0.5f
/* The class weights that stand for the transmittance of the material. */
#define FOLIAGE_LEAF_WEIGHT 1.0f
#define FOLIAGE_GRASS_WEIGHT 0.7f
/* The presented frames between the stats lines. */
#define FOLIAGE_STATS_PERIOD_FRAMES 300u
/* The material ids of tex 4's alpha byte: leaves 13, 17 and 18, grass 15 and 19. */
#define FOLIAGE_ID_LEAF_A 13u
#define FOLIAGE_ID_LEAF_B 17u
#define FOLIAGE_ID_LEAF_C 18u
#define FOLIAGE_ID_GRASS_A 15u
#define FOLIAGE_ID_GRASS_B 19u
/* The material id of an alpha byte: its low six bits. */
#define FOLIAGE_ID_BITS 63u
/* The material ids an id can hold. */
#define FOLIAGE_ID_COUNT 64u

/* 1 when bank 1 holds the normal scale at 0. */
static inline int foliage_bank1_ok(uint32_t size) { return size >= FOLIAGE_BANK1_SIZE; }

/* 1 when bank 3 holds the sun direction, colour and intensity. */
static inline int foliage_bank3_ok(uint32_t size) { return size >= FOLIAGE_BANK3_SIZE; }

/* 1 when bank 4 holds the world matrix and the camera point. */
static inline int foliage_bank4_ok(uint32_t size) { return size >= FOLIAGE_BANK4_SIZE; }

/* The material id of a texel: the low six bits of its alpha byte. */
static inline uint32_t foliage_id_from_byte(uint8_t byte) { return (uint32_t)byte & FOLIAGE_ID_BITS; }

/* 1 for a leaf id, 0 for any other. */
static inline int foliage_is_leaf(uint32_t id) {
    return id == FOLIAGE_ID_LEAF_A || id == FOLIAGE_ID_LEAF_B || id == FOLIAGE_ID_LEAF_C;
}

/* 1 for a grass id, 0 for any other. */
static inline int foliage_is_grass(uint32_t id) {
    return id == FOLIAGE_ID_GRASS_A || id == FOLIAGE_ID_GRASS_B;
}

/* The 64-bit leaf mask: exactly the bits of the leaf ids. */
static inline uint64_t foliage_leaf_mask(void) {
    return (UINT64_C(1) << FOLIAGE_ID_LEAF_A) | (UINT64_C(1) << FOLIAGE_ID_LEAF_B) |
           (UINT64_C(1) << FOLIAGE_ID_LEAF_C);
}

/* The 64-bit grass mask: exactly the bits of the grass ids. */
static inline uint64_t foliage_grass_mask(void) {
    return (UINT64_C(1) << FOLIAGE_ID_GRASS_A) | (UINT64_C(1) << FOLIAGE_ID_GRASS_B);
}

/* The 64-bit material mask: the leaf and the grass masks. */
static inline uint64_t foliage_mask(void) { return foliage_leaf_mask() | foliage_grass_mask(); }

/* 1 when the scene viewport can place a pixel: every part finite, and a width and a height that are not zero. The
   height may be negative. */
static inline int foliage_viewport_ok(const float viewport[4]) {
    if (viewport == NULL) return 0;
    if (!isfinite(viewport[0]) || !isfinite(viewport[1]) || !isfinite(viewport[2]) || !isfinite(viewport[3]))
        return 0;
    return viewport[2] != 0.0f && viewport[3] != 0.0f;
}

/* 1 when the mask holds the id. An id of 64 or more is not in the mask. */
static inline int foliage_selected(uint64_t mask, uint32_t id) {
    if (id >= FOLIAGE_ID_COUNT) return 0;
    return (int)((mask >> id) & UINT64_C(1));
}

/* The class weight of an id: the leaves weight for a leaf, the grass weight for grass, 0 for any other id. */
static inline float foliage_class_weight(uint32_t id) {
    if (foliage_is_leaf(id)) return FOLIAGE_LEAF_WEIGHT;
    if (foliage_is_grass(id)) return FOLIAGE_GRASS_WEIGHT;
    return 0.0f;
}

/* The debug view: the value 1 to 4, else 0. */
static inline int foliage_debug_mode(int value) { return value >= 0 && value <= 4 ? value : 0; }

/* 1 when a stats line is due for this many presented frames in the period. */
static inline int foliage_stats_due(uint32_t frames_in_period) {
    return frames_in_period >= FOLIAGE_STATS_PERIOD_FRAMES;
}

/* 1 when the sun colour and intensity are finite and 0 or more. A NULL colour gives 0. */
static inline int foliage_light_ok(const float colour[3], float intensity) {
    if (colour == NULL) return 0;
    for (int i = 0; i < 3; ++i)
        if (!isfinite(colour[i]) || colour[i] < 0.0f) return 0;
    return isfinite(intensity) && intensity >= 0.0f;
}

/* The unit direction the light travels from the stored vector that points away from the sun. 0 and no change of out
   for a NULL pointer or a vector shorter than FOLIAGE_SUN_EPSILON. */
static inline int foliage_sun(const float stored[3], float out[3]) {
    if (stored == NULL || out == NULL) return 0;
    const float length2 = stored[0] * stored[0] + stored[1] * stored[1] + stored[2] * stored[2];
    if (!(length2 >= FOLIAGE_SUN_EPSILON * FOLIAGE_SUN_EPSILON)) return 0;
    const float length = sqrtf(length2);
    if (!(length > 0.0f)) return 0;
    out[0] = stored[0] / length;
    out[1] = stored[1] / length;
    out[2] = stored[2] / length;
    return 1;
}

/* 1 when the draw begins the pass: the lit draw is known, the colour target 0 and the depth are the lit draw's, and
   the draw is in a later pass. The lit draw itself and an earlier pass are refused, and so is a zero address. A frame
   that already injected refuses every later draw. */
static inline int foliage_inject(int have_lit, uint64_t lit_color, uint64_t lit_depth, int lit_pass, uint64_t color,
                                 uint64_t depth, int pass, int ran_frame) {
    if (ran_frame) return 0;
    if (!have_lit) return 0;
    if (lit_color == 0 || color == 0 || color != lit_color) return 0;
    if (lit_depth == 0 || depth == 0 || depth != lit_depth) return 0;
    return pass > lit_pass;
}

/* 1 when the frame counts NO_INJECT: a capture passed and no later pass matched it. */
static inline int foliage_no_inject(int had_capture, int had_match) { return had_capture && !had_match; }

#endif

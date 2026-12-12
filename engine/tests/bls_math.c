/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The rules of the Better Lighting System (gpu/vk/bls_math.h): the lit program's slot table and bank set, the interface
   compare, the substitution decision, the material bit fields, the palette and the debug view. The expected values come
   from the caller's decisions, not from the code under test. */
#include "nx/gpu/vk/bls_math.h"
#include <assert.h>
#include <stdio.h>

/* The 13 slots of 89619027 in ShaderInfo order, with their types: 1 is 2D and 3 cube. The banks are 1, 3, 4 and 16. */
static void test_slots(void) {
    const uint32_t handle[13] = {0x2Cu, 0x32u, 0x36u, 0x38u, 0x2Au, 0x2Eu, 0x34u,
                                 0x08u, 0x36u, 0x0Au, 0x0Cu, 0x30u, 0x3Au};
    const uint8_t type[13] = {1u, 1u, 1u, 1u, 1u, 1u, 3u, 1u, 3u, 1u, 1u, 1u, 1u};
    for (int i = 0; i < BLS_SLOT_COUNT; ++i) {
        assert(bls_slot_handle(i) == handle[i]);
        assert(bls_slot_type(i) == type[i]);
    }
    assert(bls_slot_handle(-1) == 0u);
    assert(bls_slot_handle(BLS_SLOT_COUNT) == 0u);
    assert(bls_slot_type(-1) == 0u);
    assert(bls_bank_mask() == ((1u << 1) | (1u << 3) | (1u << 4) | (1u << 16)));
}

/* An equal table passes; slot 10 changed gives the first difference at 10; a missing bank 16 fails; an array texture
   at slot 7 gives 7. */
static void test_iface(void) {
    uint32_t handle[BLS_SLOT_COUNT];
    uint8_t type[BLS_SLOT_COUNT];
    uint8_t array[BLS_SLOT_COUNT] = {0};
    for (int i = 0; i < BLS_SLOT_COUNT; ++i) {
        handle[i] = bls_slot_handle(i);
        type[i] = bls_slot_type(i);
    }
    assert(bls_iface_diff(handle, type, array, bls_bank_mask()) == BLS_IFACE_OK);
    handle[10] = 0x99u;
    assert(bls_iface_diff(handle, type, array, bls_bank_mask()) == 10);
    handle[10] = bls_slot_handle(10);
    assert(bls_iface_diff(handle, type, array, bls_bank_mask() & ~(1u << 16)) == BLS_IFACE_BANKS);
    type[6] = 1u;
    assert(bls_iface_diff(handle, type, array, bls_bank_mask()) == 6);
    type[6] = 3u;
    array[7] = 1u;
    assert(bls_iface_diff(handle, type, array, bls_bank_mask()) == 7);
    array[7] = 0u;
    assert(bls_iface_diff(NULL, type, array, bls_bank_mask()) == BLS_IFACE_BANKS);
}

/* The substitution needs all five conditions: the setting on, a view, the program 89619027, no variant key and the
   interface. Each one false alone refuses it. */
static void test_substitute(void) {
    const uint64_t hash = BLS_LIT_HASH;
    assert(bls_substitute(1, BLS_VIEW_MATERIAL, hash, 1, 1) == 1);
    assert(bls_substitute(0, BLS_VIEW_MATERIAL, hash, 1, 1) == 0);
    assert(bls_substitute(1, BLS_VIEW_OFF, hash, 1, 1) == 0);
    assert(bls_substitute(1, BLS_VIEW_MATERIAL, BLS_LIT_HASH_SECOND, 1, 1) == 0);
    assert(bls_substitute(1, BLS_VIEW_MATERIAL, hash, 0, 1) == 0);
    assert(bls_substitute(1, BLS_VIEW_MATERIAL, hash, 1, 0) == 0);
}

/* m = 0b10100110: the low six bits 0b100110 are 38; bit 1 is 1; bits 2..4 are 0b001 = 1; bit 5 is 1; bits 6..7 are
   0b10 = 2. The shade is the whole without a sun shadow and half with it. */
static void test_material(void) {
    const uint32_t m = 0xA6u;
    assert(bls_material_id(m) == 38u);
    assert(bls_material_sun_bit(m) == 1u);
    assert(bls_material_light(m) == 1u);
    assert(bls_material_remap(m) == 1u);
    assert(bls_material_model(m) == 2u);
    assert(bls_material_shade(m) == 1.0f);
    assert(bls_material_shade(0x00u) == 0.5f);
}

/* The palette holds 64 colours and each is different from the others; id 0 is black. */
static void test_palette(void) {
    float colour[BLS_PALETTE_SIZE][3];
    for (uint32_t i = 0; i < BLS_PALETTE_SIZE; ++i) bls_palette_colour(i, colour[i]);
    for (uint32_t i = 0; i < BLS_PALETTE_SIZE; ++i)
        for (uint32_t j = i + 1; j < BLS_PALETTE_SIZE; ++j)
            assert(!(colour[i][0] == colour[j][0] && colour[i][1] == colour[j][1] &&
                     colour[i][2] == colour[j][2]));
    assert(colour[0][0] == 0.0f && colour[0][1] == 0.0f && colour[0][2] == 0.0f);
    bls_palette_colour(0, NULL);
}

/* The names of the debug views map to their values and off is 0; a value out of 0 to 6 gives 0. */
static void test_debug_view(void) {
    assert(BLS_VIEW_OFF == 0);
    assert(BLS_VIEW_MATERIAL == 1);
    assert(BLS_VIEW_NORMAL == 2);
    assert(BLS_VIEW_ROUGHNESS == 3);
    assert(BLS_VIEW_METALNESS == 4);
    assert(BLS_VIEW_OCCLUSION == 5);
    assert(BLS_VIEW_SHADOW == 6);
    for (int i = 0; i <= BLS_VIEW_SHADOW; ++i) assert(bls_debug_view(i) == i);
    assert(bls_debug_view(-1) == 0);
    assert(bls_debug_view(7) == 0);
}

/* frag 10.5 at scale 2 (reciprocal 0.5) is guest pixel 5: bit off floor((5+0.5)*1)=5, own floor(5*2+fmod(10.5,2))=10,
   no own floor((5+0.5)*2)=11; scale 1 gives 10 either way. */
static void test_fetch_pixel(void) {
    assert(bls_fetch_pixel(10.5f, 0.5f, 2.0f, 0, 0) == 5);
    assert(bls_fetch_pixel(10.5f, 0.5f, 2.0f, 1, 1) == 10);
    assert(bls_fetch_pixel(10.5f, 0.5f, 2.0f, 1, 0) == 11);
    assert(bls_fetch_pixel(10.5f, 1.0f, 1.0f, 1, 0) == 10);
}

int main(void) {
    test_slots();
    test_iface();
    test_substitute();
    test_material();
    test_palette();
    test_debug_view();
    test_fetch_pixel();
    puts("bls_math: ok");
    return 0;
}

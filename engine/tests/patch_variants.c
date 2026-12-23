/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The shared patch table: its guards, words, pinned cell addresses and the discrete variant states the AOT build
   emits for the six runtime timing patches. */
#include "common/utilities/endian.h"
#include "nx/loader/patch_variants.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) {                                                                                                    \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                                                    \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

typedef struct {
    SnxU64 function_base;
    unsigned char* image;
    size_t size;
} FakeFunction;

static int fake_read(void* user, SnxU64 address, SnxU32* word) {
    const FakeFunction* f = (const FakeFunction*)user;
    if (address < f->function_base) return -1;
    const SnxU64 offset = address - f->function_base;
    if (offset > f->size || f->size - offset < 4) return -1;
    *word = snx_ld_le32(f->image + (size_t)offset);
    return 0;
}

static void fake_write(void* user, SnxU64 address, SnxU32 word) {
    FakeFunction* f = (FakeFunction*)user;
    const SnxU64 offset = address - f->function_base;
    if (address < f->function_base || offset > f->size || f->size - offset < 4) return;
    snx_st_le32(f->image + (size_t)offset, word);
}

static void test_cells(void) {
    static const SnxU64 bases[] = {0x08000000UL, 0x08005000, 0x0a000000};
    for (unsigned i = 0; i < sizeof bases / sizeof bases[0]; ++i) {
        const SnxU64 frame = snx_patch_cell_address(bases[i], SNX_PATCH_CELL_FRAME);
        const SnxU64 water = snx_patch_cell_address(bases[i], SNX_PATCH_CELL_WATER);
        CHECK(frame == bases[i] + SNX_PATCH_FRAME_STEP_OFFSET);
        CHECK(water == bases[i] + SNX_PATCH_WATER_STEP_OFFSET);
        CHECK((frame & (SNX_PATCH_CELL_SIZE - 1)) == 0 && (water & (SNX_PATCH_CELL_SIZE - 1)) == 0);
        CHECK(water - frame == SNX_PATCH_CELL_SIZE);
        /* the cells stay inside the range the runtime searches for them (main+0x60F7000..main+0x40000000) */
        CHECK(SNX_PATCH_FRAME_STEP_OFFSET >= 0x60F7000UL && SNX_PATCH_WATER_STEP_OFFSET + SNX_PATCH_CELL_SIZE <= 0x40000000UL);
    }
    const SnxU64 base = 0x08005000;
    const SnxU64 frame = snx_patch_cell_address(base, SNX_PATCH_CELL_FRAME);
    const SnxU64 pc = base + 0x25540e8 + 0x2f4;
    /* the ADRP the climb mover writes: the same word the runtime's pinned-address formula gives */
    CHECK(snx_patch_adrp(pc, 9, frame) == 0x9001dd69u);
    CHECK((snx_patch_adrp(pc, 9, frame) & 31) == 9);
    /* the page delta is independent of a page-aligned module base */
    CHECK(snx_patch_adrp(pc + 0x1000, 9, frame + 0x1000) == snx_patch_adrp(pc, 9, frame));
    const SnxU64 water = snx_patch_cell_address(base, SNX_PATCH_CELL_WATER);
    CHECK(snx_patch_adrp(base + 0x29faf8c, 8, water) == 0xf001b828u);
}

static void test_identity(void) {
    static const u8 expected[] = {0xae,0xe8,0xf1,0x50,0xdd,0xa1,0xb5,0xa8,0x38,0x80,0x6e,0x1a,0x5e,0xa6,0x82,0x7a,
                                  0xd9,0xf3,0xc5,0x1e,0,0,0,0,0,0,0,0,0,0,0,0};
    CHECK(!memcmp(snx_patch_main_build_id, expected, sizeof expected));
}

static void test_sites(void) {
    CHECK(SNX_PATCH_SITE_COUNT == 17);
    CHECK(snx_patch_site(SNX_PATCH_SITE_COUNT) == NULL);
    const SnxPatchSite* capped = snx_patch_site(SNX_PATCH_SITE_CAPPED_FALL);
    CHECK(capped && capped->owner == 0x19843a0 && capped->size == 0xb18 && capped->head == 0xd102c3ff);
    CHECK(capped && capped->mask_bit == SNX_PATCH_ALWAYS && capped->word_count == 1);
    CHECK(capped && capped->words[0].at == 0xfc && capped->words[0].old_word == 0x14000002 &&
          capped->words[0].word == 0xb400005f && capped->words[0].kind == SNX_PATCH_WORD_LITERAL);
    const SnxPatchSite* vertical = snx_patch_site(SNX_PATCH_SITE_MOVEMENT_CAPPED_FALL);
    CHECK(vertical && vertical->owner == 0x19843a0 && vertical->size == 0xb18 && vertical->mask_bit == 1);
    CHECK(vertical && vertical->words[0].at == 0x6d0 && vertical->words[0].kind == SNX_PATCH_WORD_ADRP &&
          vertical->words[0].word == 0x90000008 && vertical->words[0].old_word == 0x52911128);
    CHECK(vertical && vertical->words[1].at == 0x6d4 && vertical->words[1].word == 0xb9400508 &&
          vertical->words[1].old_word == 0x72b7a108);
    const SnxPatchSite* ride = snx_patch_site(SNX_PATCH_SITE_RIDE_SWAP);
    CHECK(ride && ride->owner == 0x2537b28 && ride->size == 0x7964 && ride->words[0].at == 0x48 &&
          ride->words[0].old_word == 0xaa0003f3 && ride->words[0].word == 0x91000013);
    const SnxPatchSite* mover = snx_patch_site(SNX_PATCH_SITE_CLIMB_MOVER);
    CHECK(mover && mover->owner == 0x25540e8 && mover->size == 0x2c38 && mover->word_count == 12 &&
          mover->words[0].at == 0x2f4 && mover->words[0].kind == SNX_PATCH_WORD_ADRP &&
          mover->words[0].old_word == 0x1e27d000 && mover->words[0].word == 0x90000009);
    const SnxPatchSite* anim = snx_patch_site(SNX_PATCH_SITE_CLIMB_ANIM);
    CHECK(anim && anim->owner == 0x2549fa0 && anim->size == 0xef4 && anim->word_count == 8 &&
          anim->words[3].at == 0x94c && anim->words[3].kind == SNX_PATCH_WORD_ADRP &&
          anim->words[3].old_word == 0x4e221c00 && anim->words[3].word == 0x90000009);
    const SnxPatchSite* stop = snx_patch_site(SNX_PATCH_SITE_CLIMB_STOP);
    CHECK(stop && stop->owner == 0x2549fa0 && stop->size == 0xef4 && stop->words[0].at == 0x38 &&
          stop->words[0].old_word == 0xaa0003f3 && stop->words[0].word == 0x91000013);
    const SnxPatchSite* field = snx_patch_site(SNX_PATCH_SITE_FIELD_WAZA);
    CHECK(field && field->owner == 0x1dc32c0 && field->size == 0x26c0 && field->words[0].at == 0x34 &&
          field->words[0].old_word == 0xaa0003f3 && field->words[0].word == 0x91000013);
    const SnxPatchSite* waza = snx_patch_site(SNX_PATCH_SITE_WAZA_OBJECT);
    CHECK(waza && waza->owner == 0x1d91df4 && waza->size == 0x6478 && waza->words[0].at == 0x34 &&
          waza->words[0].old_word == 0xaa0003f3 && waza->words[0].word == 0x91000013);
    /* the movement mask bits: 0..8 and 10, with 9 left to capped_fall_init */
    static const SnxPatchSiteId movement[] = {
        SNX_PATCH_SITE_MOVEMENT_AIRBORNE, SNX_PATCH_SITE_MOVEMENT_CAPPED_FALL,
        SNX_PATCH_SITE_MOVEMENT_PLAYER_ACCEL_A, SNX_PATCH_SITE_MOVEMENT_PLAYER_ACCEL_B,
        SNX_PATCH_SITE_MOVEMENT_PLAYER_COUNTDOWN, SNX_PATCH_SITE_MOVEMENT_AIRBORNE_FORCE,
        SNX_PATCH_SITE_MOVEMENT_VERTICAL, SNX_PATCH_SITE_MOVEMENT_STATE_ACCEL,
        SNX_PATCH_SITE_MOVEMENT_STATE_FORCE, SNX_PATCH_SITE_MOVEMENT_HORIZONTAL};
    unsigned seen_mask = 0;
    for (unsigned i = 0; i < sizeof movement / sizeof movement[0]; ++i) {
        const SnxPatchSite* site = snx_patch_site(movement[i]);
        CHECK(site && site->mask_bit <= 10 && site->mask_bit != 9);
        if (site) seen_mask |= 1u << site->mask_bit;
        CHECK(site && !strcmp(site->name, "arceus-movement-fix"));
    }
    CHECK(seen_mask == ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 6) |
                        (1u << 7) | (1u << 8) | (1u << 10)));
    CHECK(SNX_PATCH_DEFAULT_MOVEMENT_MASK == 0x5fcul);
}

static void test_apply(void) {
    const SnxU64 mod_base = 0x08005000;
    for (unsigned id = 0; id < SNX_PATCH_SITE_COUNT; ++id) {
        const SnxPatchSite* site = snx_patch_site((SnxPatchSiteId)id);
        CHECK(site && site->words && site->word_count);
        if (!site) continue;
        unsigned char* image = (unsigned char*)calloc(site->size ? site->size : 1, 1);
        CHECK(image != NULL);
        if (!image) continue;
        FakeFunction fake = {mod_base + site->owner, image, site->size};
        snx_st_le32(image, site->head);
        for (unsigned k = 0; k < site->word_count; ++k) snx_st_le32(image + site->words[k].at, site->words[k].old_word);
        CHECK(snx_patch_site_match(site, mod_base, fake_read, &fake) == 1);
        /* a wrong head word is refused */
        snx_st_le32(image, site->head ^ 1);
        CHECK(snx_patch_site_match(site, mod_base, fake_read, &fake) == 0);
        snx_st_le32(image, site->head);
        /* a wrong old word is refused, and leaves the function unwritten */
        unsigned k = 0;
        while (k < site->word_count && site->words[k].old_word == site->words[k].word) ++k;
        CHECK(k < site->word_count);
        if (k < site->word_count) {
            unsigned char* before = (unsigned char*)malloc(site->size ? site->size : 1);
            CHECK(before != NULL);
            snx_st_le32(image + site->words[k].at, site->words[k].old_word ^ 1);
            CHECK(snx_patch_site_match(site, mod_base, fake_read, &fake) == 0);
            if (before) {
                memcpy(before, image, site->size);
                CHECK(snx_patch_site_apply(site, mod_base, fake_read, &fake, fake_write, &fake) != 0);
                CHECK(!memcmp(image, before, site->size));
            }
            free(before);
            snx_st_le32(image + site->words[k].at, site->words[k].old_word);
        }
        CHECK(snx_patch_site_match(site, mod_base, fake_read, &fake) == 1);
        CHECK(snx_patch_site_apply(site, mod_base, fake_read, &fake, fake_write, &fake) == 0);
        CHECK(snx_ld_le32(image) == site->head);
        for (unsigned j = 0; j < site->word_count; ++j) {
            const SnxU32 want = snx_patch_word_value(&site->words[j], fake.function_base, mod_base);
            CHECK(snx_ld_le32(image + site->words[j].at) == want);
            if (site->words[j].kind == SNX_PATCH_WORD_ADRP) {
                const SnxU64 pc = fake.function_base + site->words[j].at;
                const SnxU64 cell = snx_patch_cell_address(mod_base, (SnxPatchCell)site->words[j].cell);
                CHECK(want == snx_patch_adrp(pc, site->words[j].word & 31, cell));
            }
        }
        /* the words are no longer the game's own: the guard refuses a second application */
        CHECK(snx_patch_site_apply(site, mod_base, fake_read, &fake, fake_write, &fake) != 0);
        free(image);
    }
    /* the ADRP word for the movement vertical site with the pinned frame cell */
    const SnxPatchSite* vertical = snx_patch_site(SNX_PATCH_SITE_MOVEMENT_VERTICAL);
    CHECK(vertical && snx_patch_word_value(&vertical->words[0], mod_base + vertical->owner, mod_base) ==
                          snx_patch_adrp(mod_base + vertical->owner + 0x948, 8,
                                         snx_patch_cell_address(mod_base, SNX_PATCH_CELL_FRAME)));
}

static void test_variants(void) {
    size_t count = 0;
    const SnxPatchVariant* variants = snx_patch_variants(&count);
    static const struct {
        const char* name;
        SnxU32 mode, sites;
    } expected[] = {
        {"arceus-capped-fall", 0, 1}, {"arceus-capped-fall-movement", 1, 1},
        {"arceus-capped-fall-movement-both", 0, 2}, {"arceus-ride-swap", 0, 1},
        {"arceus-climb-mover", 0, 1}, {"arceus-climb-anim", 1, 1}, {"arceus-climb-anim", 2, 2},
        {"arceus-movement-1a08560", 0, 3}, {"arceus-movement-1a0e0ec", 0, 1},
        {"arceus-movement-1a14f80", 0, 1}, {"arceus-movement-1a173b0", 0, 2},
        {"arceus-movement-1a0d9dc", 0, 1}, {"arceus-field-waza", 0, 1}, {"arceus-waza-object", 0, 1},
    };
    CHECK(count == sizeof expected / sizeof expected[0]);
    CHECK(variants != NULL);
    if (count != sizeof expected / sizeof expected[0]) return;
    unsigned movement_sites_in_default = 0;
    for (unsigned i = 0; i < count; ++i) {
        const SnxPatchVariant* v = &variants[i];
        CHECK(!strcmp(v->name, expected[i].name));
        CHECK(v->mode == expected[i].mode);
        CHECK(v->site_count == expected[i].sites);
        CHECK(v->sites != NULL && v->site_count);
        const SnxPatchSite* first = NULL;
        for (unsigned k = 0; k < v->site_count; ++k) {
            const SnxPatchSite* site = snx_patch_site(v->sites[k]);
            CHECK(site != NULL);
            if (!site) continue;
            if (!first) first = site;
            /* a variant patches one function only */
            CHECK(site->owner == first->owner && site->size == first->size);
            if (site->mask_bit != SNX_PATCH_ALWAYS && !strncmp(v->name, "arceus-movement-", 16)) {
                CHECK((SNX_PATCH_DEFAULT_MOVEMENT_MASK >> site->mask_bit) & 1);
                movement_sites_in_default++;
            }
        }
        if (!strcmp(v->name, "arceus-climb-anim") && v->mode == 1) {
            CHECK(v->site_count == 1 && v->sites[0] == SNX_PATCH_SITE_CLIMB_ANIM);
        }
        if (!strcmp(v->name, "arceus-climb-anim") && v->mode == 2) {
            CHECK(v->site_count == 2 && v->sites[0] == SNX_PATCH_SITE_CLIMB_ANIM &&
                  v->sites[1] == SNX_PATCH_SITE_CLIMB_STOP);
        }
        if (!strcmp(v->name, "arceus-capped-fall")) {
            CHECK(v->sites[0] == SNX_PATCH_SITE_CAPPED_FALL && v->mode == 0);
        }
        if (!strcmp(v->name, "arceus-capped-fall-movement")) {
            CHECK(v->sites[0] == SNX_PATCH_SITE_MOVEMENT_CAPPED_FALL && v->mode == 1);
        }
        if (!strcmp(v->name, "arceus-capped-fall-movement-both")) {
            CHECK(v->mode == 0 && v->site_count == 2 && v->sites[0] == SNX_PATCH_SITE_CAPPED_FALL &&
                  v->sites[1] == SNX_PATCH_SITE_MOVEMENT_CAPPED_FALL);
        }
    }
    /* the default movement mask selects eight sites: bits 2..8 and bit 10 */
    CHECK(movement_sites_in_default == 8);
    /* the setting-dependent states: three capped-fall states and two climb-animation states */
    unsigned capped_states = 0, climb_anim_states = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (!strcmp(variants[i].name, "arceus-capped-fall") || !strcmp(variants[i].name, "arceus-capped-fall-movement") ||
            !strcmp(variants[i].name, "arceus-capped-fall-movement-both"))
            capped_states++;
        if (!strcmp(variants[i].name, "arceus-climb-anim")) climb_anim_states++;
    }
    CHECK(capped_states == 3 && climb_anim_states == 2);
}

int main(void) {
    test_identity();
    test_cells();
    test_sites();
    test_apply();
    test_variants();
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("patch_variants: ok");
    return 0;
}

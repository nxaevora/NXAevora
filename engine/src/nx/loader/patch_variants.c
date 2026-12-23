/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The timing fixes' shared patch table and the AOT build's patched function variants. */
#include "nx/loader/patch_variants.h"
#include "nx/loader/module_variants.h"
#include "nx/loader/loader.h"
#include "nx/loader/module.h"
#include "common/cpu/aarch64/a64_decoder.h"
#include "common/cpu/recompiler/codegen.h"
#include "common/cpu/recompiler/llvm/ir.h"
#include "common/utilities/endian.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The supported main module's build id (Arceus 1.1.1). */
const u8 snx_patch_main_build_id[32] = {
    0xae, 0xe8, 0xf1, 0x50, 0xdd, 0xa1, 0xb5, 0xa8, 0x38, 0x80, 0x6e, 0x1a, 0x5e, 0xa6, 0x82, 0x7a,
    0xd9, 0xf3, 0xc5, 0x1e, 0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0};

static const SnxPatchWord capped_fall_words[] = {
    {0xfc, 0x14000002, 0xb400005f, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord movement_capped_fall_words[] = {
    {0x6d0, 0x52911128, 0x90000008, SNX_PATCH_WORD_ADRP, SNX_PATCH_CELL_FRAME},
    {0x6d4, 0x72b7a108, 0xb9400508, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord movement_airborne_words[] = {
    {0x83c, 0x52911128, 0x90000008, SNX_PATCH_WORD_ADRP, SNX_PATCH_CELL_FRAME},
    {0x840, 0x72a7a108, 0xb9400108, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord movement_player_accel_a_words[] = {
    {0x3984, 0x52911128, 0x90000008, SNX_PATCH_WORD_ADRP, SNX_PATCH_CELL_FRAME},
    {0x3988, 0x72a7a108, 0xb9400108, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord movement_player_accel_b_words[] = {
    {0x3590, 0x52911128, 0x90000008, SNX_PATCH_WORD_ADRP, SNX_PATCH_CELL_FRAME},
    {0x3594, 0x72a7a108, 0xb9400108, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord movement_player_countdown_words[] = {
    {0x2e4c, 0x52911128, 0x90000008, SNX_PATCH_WORD_ADRP, SNX_PATCH_CELL_FRAME},
    {0x2e50, 0x72b7a108, 0xb9400508, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord movement_airborne_force_words[] = {
    {0xdb4, 0x52911128, 0x90000008, SNX_PATCH_WORD_ADRP, SNX_PATCH_CELL_FRAME},
    {0xdb8, 0x72a7a108, 0xb9400108, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord movement_vertical_words[] = {
    {0x948, 0x52911128, 0x90000008, SNX_PATCH_WORD_ADRP, SNX_PATCH_CELL_FRAME},
    {0x94c, 0x72b7a108, 0xb9400508, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord movement_state_accel_words[] = {
    {0x760, 0x52911128, 0x90000008, SNX_PATCH_WORD_ADRP, SNX_PATCH_CELL_FRAME},
    {0x764, 0x72a7a108, 0xb9400108, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord movement_state_force_words[] = {
    {0xb8c, 0x52911128, 0x90000008, SNX_PATCH_WORD_ADRP, SNX_PATCH_CELL_FRAME},
    {0xb90, 0x72a7a108, 0xb9400108, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord movement_horizontal_words[] = {
    {0x44, 0x52911128, 0x90000008, SNX_PATCH_WORD_ADRP, SNX_PATCH_CELL_FRAME},
    {0x48, 0x72a7a108, 0xb9400108, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord ride_swap_words[] = {
    {0x48, 0xaa0003f3, 0x91000013, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord climb_mover_words[] = {
    {0x2f4, 0x1e27d000, 0x90000009, SNX_PATCH_WORD_ADRP, SNX_PATCH_CELL_FRAME},
    {0x2f8, 0x1e201900, 0xbd400120, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x2fc, 0x3cd503a1, 0x1e200900, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x300, 0x4f809020, 0x3cd503a1, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x304, 0xaa1303e0, 0x4f809020, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x308, 0x3c9503a0, 0xaa1303e0, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x30c, 0x3d8027e0, 0x3c9503a0, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x310, 0x3dc34a60, 0x3d8027e0, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x314, 0x3c9403a0, 0x3dc34a60, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x318, 0xa97423a9, 0x3c9403a0, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x31c, 0xa93323a9, 0x3c9303a0, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x320, 0x910d83e8, 0x910d83e8, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord climb_anim_words[] = {
    {0x940, 0x4ea0d822, 0x4ea0d822, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x944, 0x6e205842, 0x4e621c00, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x948, 0x6ea1f821, 0x6ea1f821, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x94c, 0x4e221c00, 0x90000009, SNX_PATCH_WORD_ADRP, SNX_PATCH_CELL_FRAME},
    {0x950, 0x1e27d002, 0xbd400122, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x954, 0x1e221902, 0x1e220902, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x958, 0x1e2e1008, 0x1e2e1008, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
    {0x95c, 0x1e22182a, 0x1e22182a, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord climb_stop_words[] = {
    {0x38, 0xaa0003f3, 0x91000013, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord field_waza_words[] = {
    {0x34, 0xaa0003f3, 0x91000013, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};
static const SnxPatchWord waza_object_words[] = {
    {0x34, 0xaa0003f3, 0x91000013, SNX_PATCH_WORD_LITERAL, SNX_PATCH_CELL_FRAME},
};

static const SnxPatchSite patch_sites[SNX_PATCH_SITE_COUNT] = {
    {"arceus-capped-fall", "capped fall branch", 0x19843a0, 0xb18, SNX_PATCH_ALWAYS, 0xd102c3ff, capped_fall_words, 1},
    {"arceus-movement-fix", "shared vertical", 0x19843a0, 0xb18, 1, 0xd102c3ff, movement_capped_fall_words, 2},
    {"arceus-movement-fix", "shared airborne force", 0x198d7e4, 0x998, 0, 0xd10503ff, movement_airborne_words, 2},
    {"arceus-movement-fix", "player velocity accel", 0x1a08560, 0x4bb0, 2, 0xd103c3ff, movement_player_accel_a_words, 2},
    {"arceus-movement-fix", "player speed accel", 0x1a08560, 0x4bb0, 3, 0xd103c3ff, movement_player_accel_b_words, 2},
    {"arceus-movement-fix", "player countdown +750", 0x1a08560, 0x4bb0, 4, 0xd103c3ff, movement_player_countdown_words, 2},
    {"arceus-movement-fix", "player airborne force", 0x1a0e0ec, 0x118c, 5, 0xa9ba6ffc, movement_airborne_force_words, 2},
    {"arceus-movement-fix", "player vertical", 0x1a14f80, 0xc54, 6, 0xd10283ff, movement_vertical_words, 2},
    {"arceus-movement-fix", "player state accel", 0x1a173b0, 0x22a4, 7, 0xfc180fea, movement_state_accel_words, 2},
    {"arceus-movement-fix", "player state force", 0x1a173b0, 0x22a4, 8, 0xfc180fea, movement_state_force_words, 2},
    {"arceus-movement-fix", "player horizontal displacement", 0x1a0d9dc, 0x11c, 10, 0xd10203ff, movement_horizontal_words, 2},
    {"arceus-ride-swap", "ride swap", 0x2537b28, 0x7964, SNX_PATCH_ALWAYS, 0xfc190fe8, ride_swap_words, 1},
    {"arceus-climb", "climb mover", 0x25540e8, 0x2c38, SNX_PATCH_ALWAYS, 0x6db63bef, climb_mover_words, 12},
    {"arceus-climb", "climb anim", 0x2549fa0, 0xef4, SNX_PATCH_ALWAYS, 0xd10303ff, climb_anim_words, 8},
    {"arceus-climb", "climb stop", 0x2549fa0, 0xef4, SNX_PATCH_ALWAYS, 0xd10303ff, climb_stop_words, 1},
    {"arceus-field-waza", "field waza", 0x1dc32c0, 0x26c0, SNX_PATCH_ALWAYS, 0x6db63bef, field_waza_words, 1},
    {"arceus-waza-object", "waza object", 0x1d91df4, 0x6478, SNX_PATCH_ALWAYS, 0x6db63bef, waza_object_words, 1},
};

static const SnxPatchSiteId capped_fall_sites[] = {SNX_PATCH_SITE_CAPPED_FALL};
static const SnxPatchSiteId capped_fall_movement_sites[] = {SNX_PATCH_SITE_MOVEMENT_CAPPED_FALL};
static const SnxPatchSiteId capped_fall_movement_both_sites[] = {
    SNX_PATCH_SITE_CAPPED_FALL, SNX_PATCH_SITE_MOVEMENT_CAPPED_FALL};
static const SnxPatchSiteId ride_swap_sites[] = {SNX_PATCH_SITE_RIDE_SWAP};
static const SnxPatchSiteId climb_mover_sites[] = {SNX_PATCH_SITE_CLIMB_MOVER};
static const SnxPatchSiteId climb_anim_sites[] = {SNX_PATCH_SITE_CLIMB_ANIM};
static const SnxPatchSiteId climb_anim_stop_sites[] = {SNX_PATCH_SITE_CLIMB_ANIM, SNX_PATCH_SITE_CLIMB_STOP};
static const SnxPatchSiteId movement_player_accel_sites[] = {
    SNX_PATCH_SITE_MOVEMENT_PLAYER_ACCEL_A, SNX_PATCH_SITE_MOVEMENT_PLAYER_ACCEL_B,
    SNX_PATCH_SITE_MOVEMENT_PLAYER_COUNTDOWN};
static const SnxPatchSiteId movement_airborne_force_sites[] = {SNX_PATCH_SITE_MOVEMENT_AIRBORNE_FORCE};
static const SnxPatchSiteId movement_vertical_sites[] = {SNX_PATCH_SITE_MOVEMENT_VERTICAL};
static const SnxPatchSiteId movement_state_sites[] = {SNX_PATCH_SITE_MOVEMENT_STATE_ACCEL,
                                                      SNX_PATCH_SITE_MOVEMENT_STATE_FORCE};
static const SnxPatchSiteId movement_horizontal_sites[] = {SNX_PATCH_SITE_MOVEMENT_HORIZONTAL};
static const SnxPatchSiteId field_waza_sites[] = {SNX_PATCH_SITE_FIELD_WAZA};
static const SnxPatchSiteId waza_object_sites[] = {SNX_PATCH_SITE_WAZA_OBJECT};

static const SnxPatchVariant patch_variants[] = {
    {"arceus-capped-fall", 0, capped_fall_sites, 1},
    {"arceus-capped-fall-movement", 1, capped_fall_movement_sites, 1},
    /* movement bit 1 and air steering on: both patches on 0x19843a0 */
    {"arceus-capped-fall-movement-both", 0, capped_fall_movement_both_sites, 2},
    {"arceus-ride-swap", 0, ride_swap_sites, 1},
    {"arceus-climb-mover", 0, climb_mover_sites, 1},
    {"arceus-climb-anim", 1, climb_anim_sites, 1},
    {"arceus-climb-anim", 2, climb_anim_stop_sites, 2},
    {"arceus-movement-1a08560", 0, movement_player_accel_sites, 3},
    {"arceus-movement-1a0e0ec", 0, movement_airborne_force_sites, 1},
    {"arceus-movement-1a14f80", 0, movement_vertical_sites, 1},
    {"arceus-movement-1a173b0", 0, movement_state_sites, 2},
    {"arceus-movement-1a0d9dc", 0, movement_horizontal_sites, 1},
    {"arceus-field-waza", 0, field_waza_sites, 1},
    {"arceus-waza-object", 0, waza_object_sites, 1},
};

const SnxPatchSite* snx_patch_site(SnxPatchSiteId id) {
    if ((unsigned)id >= SNX_PATCH_SITE_COUNT) return NULL;
    return &patch_sites[id];
}

const SnxPatchVariant* snx_patch_variants(size_t* count) {
    if (count) *count = sizeof patch_variants / sizeof patch_variants[0];
    return patch_variants;
}

SnxU64 snx_patch_cell_address(SnxU64 mod_base, SnxPatchCell cell) {
    return mod_base + (cell == SNX_PATCH_CELL_WATER ? SNX_PATCH_WATER_STEP_OFFSET : SNX_PATCH_FRAME_STEP_OFFSET);
}

SnxU32 snx_patch_adrp(SnxU64 pc, SnxU32 rd, SnxU64 page_address) {
    const SnxU64 pages = ((page_address >> 12) - (pc >> 12)) & 0x1fffff;
    return 0x90000000u | (rd & 31) | (SnxU32)((pages & 3) << 29) | (SnxU32)((pages >> 2) << 5);
}

SnxU32 snx_patch_word_value(const SnxPatchWord* word, SnxU64 function_base, SnxU64 mod_base) {
    if (word->kind == SNX_PATCH_WORD_ADRP)
        return snx_patch_adrp(function_base + word->at, word->word & 31,
                              snx_patch_cell_address(mod_base, (SnxPatchCell)word->cell));
    return word->word;
}

int snx_patch_site_match(const SnxPatchSite* site, SnxU64 mod_base, SnxPatchRead read, void* user) {
    SnxU32 word;
    if (!site || !read) return 0;
    const SnxU64 function_base = mod_base + site->owner;
    if (read(user, function_base, &word) || word != site->head) return 0;
    for (SnxU32 i = 0; i < site->word_count; ++i)
        if (read(user, function_base + site->words[i].at, &word) || word != site->words[i].old_word) return 0;
    return 1;
}

int snx_patch_site_apply(const SnxPatchSite* site, SnxU64 mod_base, SnxPatchRead read, void* read_user,
                         SnxPatchWrite write, void* write_user) {
    if (!site || !write || !snx_patch_site_match(site, mod_base, read, read_user)) return -1;
    const SnxU64 function_base = mod_base + site->owner;
    for (SnxU32 i = 0; i < site->word_count; ++i)
        write(write_user, function_base + site->words[i].at, snx_patch_word_value(&site->words[i], function_base, mod_base));
    return 0;
}

/* ---- the AOT build: compile each variant function from a patched copy of the main module ---- */

typedef struct {
    SnxCodeImage* views;
    size_t count;
} PatchViews;

static int patch_image_word(void* user, SnxU64 address, SnxU32* word) {
    const PatchViews* views = (const PatchViews*)user;
    for (size_t i = 0; i < views->count; ++i) {
        const SnxCodeImage* m = &views->views[i];
        const SnxU64 start = m->base + m->text_off;
        if (m->text_size < 4 || address < start || address - start > (SnxU64)m->text_size - 4) continue;
        const SnxU64 offset = address - m->base;
        if (offset + 4 > m->image_size) continue;
        *word = snx_ld_le32(m->image + (size_t)offset);
        return 0;
    }
    return -1;
}

typedef struct {
    unsigned char* image;
    size_t image_size;
    SnxU64 base;
} PatchImage;

static int patch_image_read(void* user, SnxU64 address, SnxU32* word) {
    const PatchImage* image = (const PatchImage*)user;
    if (address < image->base) return -1;
    const SnxU64 offset = address - image->base;
    if (offset > image->image_size || image->image_size - offset < 4) return -1;
    *word = snx_ld_le32(image->image + (size_t)offset);
    return 0;
}

static void patch_image_write(void* user, SnxU64 address, SnxU32 word) {
    PatchImage* image = (PatchImage*)user;
    if (address < image->base) return;
    const SnxU64 offset = address - image->base;
    if (offset > image->image_size || image->image_size - offset < 4) return;
    snx_st_le32(image->image + (size_t)offset, word);
}

/* index of address in function, whose addresses may have gaps; SIZE_MAX when absent */
static size_t function_index(const SnxFunction* function, SnxU64 address) {
    size_t lo = 0, hi = function->count;
    while (lo < hi) {
        const size_t middle = lo + (hi - lo) / 2;
        if (snx_function_address(function, middle) < address)
            lo = middle + 1;
        else
            hi = middle;
    }
    return lo < function->count && snx_function_address(function, lo) == address ? lo : SIZE_MAX;
}

static void function_mark_leader(SnxFunction* function, SnxU64 address) {
    const size_t index = function_index(function, address);
    if (index != SIZE_MAX && !function->leaders[index]) {
        function->leaders[index] = 1;
        function->leader_count++;
    }
}

typedef struct {
    const SnxModuleImage* main_module;
    const SnxCodegen* original;
    SnxCodeImage* views;
    PatchViews* patch_views;
    size_t main_index, module_count;
    const SnxCodegenOptions* options;
    char opt;
    const SnxIrTuning* tuning;
    unsigned char* copy;
    SnxPatchBuild* build;
    char* error;
    size_t error_size;
} PatchCompile;

static int patch_build_add(SnxPatchBuild* build, const SnxPatchCompiled* variant, unsigned char* object,
                           size_t object_size) {
    SnxPatchCompiled* grown_variants = (SnxPatchCompiled*)realloc(
        build->variants, (build->count + 1) * sizeof(*build->variants));
    if (!grown_variants) return -1;
    build->variants = grown_variants;
    unsigned char** grown_objects = (unsigned char**)realloc(build->objects, (build->count + 1) * sizeof(*build->objects));
    if (!grown_objects) return -1;
    build->objects = grown_objects;
    size_t* grown_sizes = (size_t*)realloc(build->object_sizes, (build->count + 1) * sizeof(*build->object_sizes));
    if (!grown_sizes) return -1;
    build->object_sizes = grown_sizes;
    build->variants[build->count] = *variant;
    build->objects[build->count] = object;
    build->object_sizes[build->count] = object_size;
    build->count++;
    return 0;
}

/* Build the patched codegen directly from source's instruction layout and the patched image copy. The source
   function is the unpatched AOT function; its leaders are kept and any branch target the patched words add is
   merged in, as codegen.c's leaders() would find it. */
static int patch_codegen_build(SnxCodegen* patched, const SnxCodeImage* views, size_t module_count,
                               const SnxFunction* source, SnxU64 owner_pc, SnxU32 size, const unsigned char* image,
                               size_t image_size, SnxU64 mod_base, SnxU64 features, char* error, size_t error_size) {
    memset(patched, 0, sizeof(*patched));
    if (!source || !source->count || !source->leaders || snx_function_address(source, 0) != owner_pc ||
        snx_function_address(source, source->count - 1) + 4 != owner_pc + size) {
        snprintf(error, error_size, "patched function does not match its AOT source");
        return -1;
    }
    for (size_t j = 0; j < source->count; ++j) {
        const SnxU64 address = snx_function_address(source, j);
        if (address < owner_pc || address >= owner_pc + size || ((address - owner_pc) & 3)) {
            snprintf(error, error_size, "patched function has instructions outside its range");
            return -1;
        }
    }
    patched->features = features;
    patched->modules = (SnxCodeImage*)snx_alloc((module_count ? module_count : 1) * sizeof(*patched->modules));
    memcpy(patched->modules, views, module_count * sizeof(*views));
    patched->module_count = module_count;
    patched->functions = (SnxFunction*)calloc(1, sizeof(*patched->functions));
    if (!patched->functions) {
        snx_codegen_free(patched);
        snprintf(error, error_size, "out of memory");
        return -1;
    }
    patched->function_capacity = 1;
    patched->function_count = 1;
    SnxFunction* function = &patched->functions[0];
    function->start = owner_pc;
    function->end = owner_pc + size;
    function->count = source->count;
    if (source->addresses) {
        function->addresses = (SnxU64*)malloc(source->count * sizeof(*function->addresses));
        if (!function->addresses) {
            snx_codegen_free(patched);
            snprintf(error, error_size, "out of memory");
            return -1;
        }
        memcpy(function->addresses, source->addresses, source->count * sizeof(*function->addresses));
    }
    function->leaders = (unsigned char*)calloc(source->count, 1);
    if (!function->leaders) {
        snx_codegen_free(patched);
        snprintf(error, error_size, "out of memory");
        return -1;
    }
    for (size_t j = 0; j < source->count; ++j)
        if (source->leaders[j]) function_mark_leader(function, snx_function_address(source, j));
    function_mark_leader(function, owner_pc);
    int previous_terminal = 0;
    for (size_t j = 0; j < source->count; ++j) {
        const SnxU64 address = snx_function_address(function, j);
        if (previous_terminal) function_mark_leader(function, address);
        SnxA64Flow kind = SNX_A64_FLOW_UNDEF;
        SnxA64Insn insn;
        if (address >= mod_base) {
            const SnxU64 offset = address - mod_base;
            if (offset <= image_size && image_size - (size_t)offset >= 4) {
                const SnxU32 word = snx_ld_le32(image + (size_t)offset);
                snx_a64_decode_word(word, features, &insn);
                kind = insn.flow;
                if (kind == SNX_A64_FLOW_B || kind == SNX_A64_FLOW_BC) {
                    const SnxU64 target = snx_a64_branch_target(&insn, address);
                    if (target >= owner_pc && target < owner_pc + size) function_mark_leader(function, target);
                } else if (kind == SNX_A64_FLOW_BL || kind == SNX_A64_FLOW_BLR) {
                    if (address + 4 < owner_pc + size) function_mark_leader(function, address + 4);
                }
            }
        }
        previous_terminal = kind == SNX_A64_FLOW_B || kind == SNX_A64_FLOW_BR || kind == SNX_A64_FLOW_RET ||
                             kind == SNX_A64_FLOW_BRK || kind == SNX_A64_FLOW_UNDEF;
    }
    return 0;
}

/* A direct call in a patched variant names the AOT module's snx_aot_<target> wrapper of any function it calls. */
static SnxU64 patch_direct(void* user, SnxU64 target) {
    const SnxCodegen* original = (const SnxCodegen*)user;
    return snx_codegen_function(original, target) != NULL;
}

/* The patched function's leader addresses and contiguous instruction runs, and their hashes. */
static int patch_variant_metadata(const SnxFunction* function, SnxU64** out_leaders, size_t* out_leader_count,
                                  SnxVariantRun** out_runs, size_t* out_run_count, char* error, size_t error_size) {
    size_t run_count = 1, leader_count = 0;
    for (size_t j = 0; j < function->count; ++j) {
        if (function->leaders[j]) leader_count++;
        if (j && snx_function_address(function, j) != snx_function_address(function, j - 1) + 4) run_count++;
    }
    SnxVariantRun* runs = (SnxVariantRun*)malloc(run_count * sizeof(*runs));
    SnxU64* leaders = (SnxU64*)malloc(leader_count * sizeof(*leaders));
    if (!runs || !leaders) {
        free(runs);
        free(leaders);
        snprintf(error, error_size, "out of memory");
        return -1;
    }
    size_t run = 0, run_words = 0, li = 0;
    SnxU64 run_start = 0, previous = 0;
    for (size_t j = 0; j < function->count; ++j) {
        const SnxU64 address = snx_function_address(function, j);
        if (function->leaders[j]) leaders[li++] = address;
        if (!j || address != previous + 4) {
            if (j) {
                runs[run].address = run_start;
                runs[run++].words = (SnxU32)run_words;
            }
            run_start = address;
            run_words = 0;
        }
        run_words++;
        previous = address;
    }
    runs[run].address = run_start;
    runs[run++].words = (SnxU32)run_words;
    *out_leaders = leaders;
    *out_leader_count = leader_count;
    *out_runs = runs;
    *out_run_count = run_count;
    return 0;
}

static int patch_variant_emit(PatchCompile* c, const SnxFunction* function, SnxCodegen* patched,
                              unsigned char** out_object, size_t* out_size) {
    SnxIr* ir = snx_ir_new("patched", c->opt, c->error, c->error_size);
    if (!ir) {
        if (!c->error[0]) snprintf(c->error, c->error_size, "cannot make IR");
        return -1;
    }
    snx_ir_tune(ir, c->tuning);
    ir->direct = patch_direct;
    ir->direct_user = (void*)c->original;
    snx_ir_emit(ir, patched, function);
    LLVMValueRef fn = snx_ir_guest_function(ir, function->start);
    LLVMSetLinkage(fn, LLVMInternalLinkage);
    LLVMSetVisibility(fn, LLVMDefaultVisibility);
    char table_name[40];
    snprintf(table_name, sizeof(table_name), "snx_patch_variant_%lu", (unsigned long)c->build->count);
    LLVMValueRef table_global = LLVMAddGlobal(ir->mod, LLVMArrayType(ir->t_ptr, 1), table_name);
    LLVMSetInitializer(table_global, LLVMConstArray(ir->t_ptr, &fn, 1));
    LLVMSetGlobalConstant(table_global, 1);
    LLVMSetVisibility(table_global, LLVMHiddenVisibility);
    unsigned char* object = NULL;
    size_t object_size = 0;
    if (snx_ir_object(ir, c->opt, &object, &object_size, c->error, c->error_size)) {
        free(object);
        object = NULL;
    }
    snx_ir_free(ir);
    if (!object) {
        if (!c->error[0]) snprintf(c->error, c->error_size, "cannot compile patched function");
        return -1;
    }
    *out_object = object;
    *out_size = object_size;
    return 0;
}

/* Apply one variant's sites to a copy of the main image, build its codegen, hash it and emit its object. */
static int patch_variant_compile(PatchCompile* c, const SnxPatchVariant* variant) {
    const SnxPatchSite* first = variant->site_count ? snx_patch_site(variant->sites[0]) : NULL;
    if (!first) {
        snprintf(c->error, c->error_size, "variant %s has no patch site", variant->name);
        return -1;
    }
    const SnxU32 owner = first->owner, size = first->size;
    const SnxU64 owner_pc = c->main_module->base + owner;
    if ((SnxU64)owner + size > c->main_module->text_off + c->main_module->text_size ||
        owner < c->main_module->text_off || (SnxU64)owner + size > c->main_module->image_size) {
        snprintf(c->error, c->error_size, "variant %s is outside the main module text", variant->name);
        return -1;
    }
    const SnxFunction* source = snx_codegen_function(c->original, owner_pc);
    if (!source || !source->count || !source->leaders || snx_function_address(source, 0) != owner_pc ||
        snx_function_address(source, source->count - 1) + 4 != owner_pc + size) {
        snprintf(c->error, c->error_size, "variant %s has no matching AOT function", variant->name);
        return -1;
    }
    memcpy(c->copy, c->main_module->image, c->main_module->image_size);
    c->views[c->main_index].image = c->copy;
    int rc = -1, patched_built = 0;
    SnxCodegen patched;
    memset(&patched, 0, sizeof(patched));
    SnxU64 *leaders = NULL, h1 = 0, h2 = 0;
    SnxVariantRun* runs = NULL;
    unsigned char* object = NULL;
    size_t leader_count = 0, run_count = 0, object_size = 0;
    PatchImage image = {c->copy, c->main_module->image_size, c->main_module->base};
    for (SnxU32 s = 0; s < variant->site_count; ++s) {
        const SnxPatchSite* site = snx_patch_site(variant->sites[s]);
        if (!site || site->owner != owner || site->size != size) {
            snprintf(c->error, c->error_size, "variant %s has a site for another function", variant->name);
            goto done;
        }
        if (snx_patch_site_apply(site, c->main_module->base, patch_image_read, &image, patch_image_write,
                                 &image)) {
            fprintf(stderr, "warning: variant %s refused the guard of %s; skipped\n", variant->name, site->label);
            /* the runtime falls back to its JIT for a skipped variant */
            rc = 0;
            goto done;
        }
    }
    if (patch_codegen_build(&patched, c->views, c->module_count, source, owner_pc, size, c->copy,
                            c->main_module->image_size, c->main_module->base, c->original->features, c->error,
                            c->error_size))
        goto done;
    patched_built = 1;
    const SnxFunction* function = &patched.functions[0];
    int valid = function->count && snx_function_address(function, 0) == owner_pc &&
                snx_function_address(function, function->count - 1) + 4 == owner_pc + size && function->leader_count;
    for (size_t j = 0; valid && j < source->count; ++j)
        if (source->leaders[j] && !function->leaders[j]) valid = 0;
    if (!valid) {
        snprintf(c->error, c->error_size, "variant %s failed function validation", variant->name);
        goto done;
    }
    patched.hook_direct_calls = c->options->hook_direct_calls;
    patched.direct_svc = 1;
    if (patch_variant_metadata(function, &leaders, &leader_count, &runs, &run_count, c->error, c->error_size))
        goto done;
    if (snx_variant_hash(patch_image_word, c->patch_views, runs, run_count, &h1, &h2) || !h1 || !h2) {
        snprintf(c->error, c->error_size, "variant %s cannot be hashed", variant->name);
        goto done;
    }
    if (patch_variant_emit(c, function, &patched, &object, &object_size)) {
        if (!c->error[0]) snprintf(c->error, c->error_size, "cannot compile patched variant %s", variant->name);
        goto done;
    }
    SnxPatchCompiled compiled;
    memset(&compiled, 0, sizeof(compiled));
    snprintf(compiled.table, sizeof(compiled.table), "snx_patch_variant_%lu", (unsigned long)c->build->count);
    compiled.start = owner_pc;
    compiled.leader_count = leader_count;
    compiled.leaders = leaders;
    compiled.run_count = run_count;
    compiled.runs = runs;
    compiled.h1 = h1;
    compiled.h2 = h2;
    if (patch_build_add(c->build, &compiled, object, object_size)) {
        snprintf(c->error, c->error_size, "out of memory");
        goto done;
    }
    leaders = NULL;
    runs = NULL;
    object = NULL;
    rc = 0;
done:
    free(object);
    free(leaders);
    free(runs);
    if (patched_built) snx_codegen_free(&patched);
    c->views[c->main_index].image = c->main_module->image;
    return rc;
}

void snx_patch_variants_free(SnxPatchBuild* build) {
    if (!build) return;
    for (size_t i = 0; i < build->count; ++i) {
        free(build->variants[i].leaders);
        free(build->variants[i].runs);
        free(build->objects ? build->objects[i] : NULL);
    }
    free(build->variants);
    free(build->objects);
    free(build->object_sizes);
    *build = (SnxPatchBuild){0};
}

int snx_patch_variants_compile(const SnxProgram* loaded, const SnxCodegenOptions* options, const SnxCodegen* original,
                               char opt, const SnxIrTuning* tuning, SnxPatchBuild* build, char* error,
                               size_t error_size) {
    memset(build, 0, sizeof(*build));
    if (error && error_size) error[0] = 0;
    if (!loaded || !options || !original) {
        snprintf(error, error_size, "no program to patch");
        return -1;
    }
    /* The table is for the supported Arceus main module. */
    size_t main_index = SIZE_MAX;
    for (size_t i = 0; i < loaded->module_count; ++i) {
        const SnxModuleImage* m = &loaded->modules[i];
        if (!strcmp(m->name, "main") && !memcmp(m->build_id, snx_patch_main_build_id, sizeof snx_patch_main_build_id)) {
            main_index = i;
            break;
        }
    }
    if (main_index == SIZE_MAX) return 0;
    const SnxModuleImage* main_module = &loaded->modules[main_index];
    if (!main_module->image || !main_module->text_size) return 0;

    SnxCodeImage* views = (SnxCodeImage*)calloc(loaded->module_count ? loaded->module_count : 1, sizeof(*views));
    unsigned char* copy = (unsigned char*)malloc(main_module->image_size ? main_module->image_size : 1);
    if (!views || !copy) {
        free(views);
        free(copy);
        snprintf(error, error_size, "out of memory");
        return -1;
    }
    for (size_t i = 0; i < loaded->module_count; ++i) {
        const SnxModuleImage* m = &loaded->modules[i];
        views[i].image = m->image;
        views[i].image_size = m->image_size;
        views[i].base = m->base;
        views[i].text_off = m->text_off;
        views[i].text_size = m->text_size;
        views[i].functions = m->functions;
        views[i].function_count = m->function_count;
        views[i].relptrs = m->relptrs;
        views[i].relptr_count = m->relptr_count;
        views[i].fde = m->fde;
        views[i].fde_count = m->fde_count;
    }
    PatchViews patch_views = {views, loaded->module_count};
    PatchCompile c = {main_module, original, views, &patch_views, main_index, loaded->module_count, options,
                      opt, tuning, copy, build, error, error_size};
    size_t variant_count = 0;
    const SnxPatchVariant* table = snx_patch_variants(&variant_count);
    int result = 0;
    for (size_t v = 0; v < variant_count && !result; ++v) {
        if (!table[v].site_count) continue;
        if (patch_variant_compile(&c, &table[v])) result = -1;
    }
    free(copy);
    free(views);
    if (result) snx_patch_variants_free(build);
    return result;
}

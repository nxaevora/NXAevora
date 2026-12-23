/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The shared patch table of the runtime timing fixes: every guest word a fix writes, the function it belongs to and
   the state that selects it. The runtime applies the table's writes and the recompiler builds the same patched
   functions as AOT variants from it, so the two cannot drift apart. */
#ifndef SNX_NX_LOADER_PATCH_VARIANTS_H
#define SNX_NX_LOADER_PATCH_VARIANTS_H

#include "common/cpu/recompiler/variants.h"
#include "common/utilities/common.h"
#include <stddef.h>

/* The two shared timing cells are mapped at fixed pages from the main module's base, so the ADRP words the patches
   build do not depend on what else mapped first and match the precompiled variants. */
#define SNX_PATCH_FRAME_STEP_OFFSET 0x6100000UL
#define SNX_PATCH_WATER_STEP_OFFSET 0x6101000UL
#define SNX_PATCH_CELL_SIZE         0x1000UL

/* The main module build the table's offsets are for. */
extern const u8 snx_patch_main_build_id[32];

typedef enum {
    SNX_PATCH_WORD_LITERAL = 0,
    SNX_PATCH_WORD_ADRP = 1
} SnxPatchWordKind;

typedef enum {
    SNX_PATCH_CELL_FRAME = 0,
    SNX_PATCH_CELL_WATER = 1
} SnxPatchCell;

/* One written guest word: at is the offset from the patch's function head. For SNX_PATCH_WORD_ADRP, word is the ADRP
   instruction with the destination register in bits 0-4, and cell names the pinned page it builds. old_word is the
   game's own word the patch replaces (a guard). */
typedef struct {
    SnxU32 at;
    SnxU32 old_word;
    SnxU32 word;
    u8 kind;
    u8 cell;
} SnxPatchWord;

#define SNX_PATCH_ALWAYS                0xffffffffu
#define SNX_PATCH_DEFAULT_MOVEMENT_MASK 0x5fcul

typedef struct {
    const char* name;   /* the fix that writes the site, e.g. "arceus-movement-fix" */
    const char* label;  /* the site for logs and tests */
    SnxU32 owner;       /* the patched function's offset from the main module's base */
    SnxU32 size;        /* the function's size in bytes */
    SnxU32 mask_bit;    /* its bit in SNX_ARCEUS_MOVEMENT_SITES, or SNX_PATCH_ALWAYS */
    SnxU32 head;        /* the function's own first word (a guard) */
    const SnxPatchWord* words;
    SnxU32 word_count;
} SnxPatchSite;

typedef enum {
    SNX_PATCH_SITE_CAPPED_FALL = 0,
    SNX_PATCH_SITE_MOVEMENT_CAPPED_FALL,
    SNX_PATCH_SITE_MOVEMENT_AIRBORNE,
    SNX_PATCH_SITE_MOVEMENT_PLAYER_ACCEL_A,
    SNX_PATCH_SITE_MOVEMENT_PLAYER_ACCEL_B,
    SNX_PATCH_SITE_MOVEMENT_PLAYER_COUNTDOWN,
    SNX_PATCH_SITE_MOVEMENT_AIRBORNE_FORCE,
    SNX_PATCH_SITE_MOVEMENT_VERTICAL,
    SNX_PATCH_SITE_MOVEMENT_STATE_ACCEL,
    SNX_PATCH_SITE_MOVEMENT_STATE_FORCE,
    SNX_PATCH_SITE_MOVEMENT_HORIZONTAL,
    SNX_PATCH_SITE_RIDE_SWAP,
    SNX_PATCH_SITE_CLIMB_MOVER,
    SNX_PATCH_SITE_CLIMB_ANIM,
    SNX_PATCH_SITE_CLIMB_STOP,
    SNX_PATCH_SITE_FIELD_WAZA,
    SNX_PATCH_SITE_WAZA_OBJECT,
    SNX_PATCH_SITE_COUNT
} SnxPatchSiteId;

typedef struct {
    const char* name;   /* the variant's name, for logs and tests */
    SnxU32 mode;        /* the state of a setting-dependent fix (0 when there is one) */
    const SnxPatchSiteId* sites;
    SnxU32 site_count;
} SnxPatchVariant;

/* One site's words; id is SNX_PATCH_SITE_*. NULL for an id out of range */
const SnxPatchSite* snx_patch_site(SnxPatchSiteId id);
/* The variants the AOT build emits: one entry per discrete patched code state */
const SnxPatchVariant* snx_patch_variants(size_t* count);

/* reads one guest word: 0 on success */
typedef int (*SnxPatchRead)(void* user, SnxU64 address, SnxU32* word);
/* writes one guest word */
typedef void (*SnxPatchWrite)(void* user, SnxU64 address, SnxU32 word);

/* the address of a pinned cell for a module base */
SnxU64 snx_patch_cell_address(SnxU64 mod_base, SnxPatchCell cell);
/* ADRP Rd, page (page_address is any address in the target page) relative to pc */
SnxU32 snx_patch_adrp(SnxU64 pc, SnxU32 rd, SnxU64 page_address);
/* the word a table entry writes for a function at function_base in a module at mod_base */
SnxU32 snx_patch_word_value(const SnxPatchWord* word, SnxU64 function_base, SnxU64 mod_base);
/* 1 when the function head and every old word are the game's own, else 0 */
int snx_patch_site_match(const SnxPatchSite* site, SnxU64 mod_base, SnxPatchRead read, void* user);
/* checks the guard and writes every word. 0 on success; -1 on a guard mismatch or failed read */
int snx_patch_site_apply(const SnxPatchSite* site, SnxU64 mod_base, SnxPatchRead read, void* read_user,
                         SnxPatchWrite write, void* write_user);

#endif

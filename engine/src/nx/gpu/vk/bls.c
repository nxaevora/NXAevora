/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Better Lighting System's program substitution: when a debug view is on, the game's lit fragment program is drawn
   as the host's, with the same ShaderInfo, textures, banks, render scale and push constants. The substitution copies the
   game program's interface, keeps sh.fs0 so the other hooks still see the game's program, and adds nothing to guest
   memory. The host modules live for the process: the g_pcache key holds the handle. The rules are in bls_math.h. */
#include <string.h>

#include "nx/gpu/vk/bls.h"
#include "nx/gpu/vk/bls_math.h"
#include "nx/gpu/vk/vk.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"

/* One debug view's host program: the module and the VkSh the renderer draws it by. made is set on the first try, so a
   failed make is not retried. */
typedef struct {
    VkShaderModule mod;
    VkSh sh;
    int made;
    int failed;
} BlsView;

static BlsView g_bls_views[BLS_VIEW_SHADOW + 1];
/* Set by a refused interface or a failed make: the session draws the game program. */
static int g_bls_off;
/* The game program object whose interface was compared last, and the result for it. */
static const VkSh* g_bls_checked;
static int g_bls_checked_ok;

/* The generated SPIR-V of a view's fragment program, NULL for none. */
static const u32* bls_view_spv(int view) {
    switch (view) {
        case BLS_VIEW_MATERIAL: return bls_debug_material_spv;
        case BLS_VIEW_NORMAL: return bls_debug_normal_spv;
        case BLS_VIEW_ROUGHNESS: return bls_debug_roughness_spv;
        case BLS_VIEW_METALNESS: return bls_debug_metalness_spv;
        case BLS_VIEW_OCCLUSION: return bls_debug_occlusion_spv;
        case BLS_VIEW_SHADOW: return bls_debug_shadow_spv;
        default: return NULL;
    }
}

/* The size, in bytes, of a view's generated SPIR-V; 0 for none. */
static u64 bls_view_spv_size(int view) {
    switch (view) {
        case BLS_VIEW_MATERIAL: return bls_debug_material_spv_size;
        case BLS_VIEW_NORMAL: return bls_debug_normal_spv_size;
        case BLS_VIEW_ROUGHNESS: return bls_debug_roughness_spv_size;
        case BLS_VIEW_METALNESS: return bls_debug_metalness_spv_size;
        case BLS_VIEW_OCCLUSION: return bls_debug_occlusion_spv_size;
        case BLS_VIEW_SHADOW: return bls_debug_shadow_spv_size;
        default: return 0;
    }
}

int vk_bls_on(void) { return __atomic_load_n(&g_settings.better_lighting, __ATOMIC_RELAXED) != 0; }

int vk_bls_debug_view(void) {
    if (!vk_bls_on()) return BLS_VIEW_OFF; /* the sub-option needs the main one, as volumetric_light needs fog */
    return bls_debug_view(__atomic_load_n(&g_settings.bls_debug_view, __ATOMIC_RELAXED));
}

/* 1 when the game program's interface is the table's. Compared once for each program object; a difference refuses the
   substitution for the session and writes one line with the first one. */
static int bls_iface(const VkSh* game) {
    if (g_bls_checked == game) return g_bls_checked_ok;
    uint32_t handle[BLS_SLOT_COUNT];
    uint8_t type[BLS_SLOT_COUNT];
    uint8_t array[BLS_SLOT_COUNT];
    for (int i = 0; i < BLS_SLOT_COUNT; ++i) {
        const int have = i < game->si.ntex;
        handle[i] = have ? game->si.tex[i].cbuf_off : 0u;
        type[i] = have ? game->si.tex[i].type : 0u;
        array[i] = have ? game->si.tex[i].array : 0u;
    }
    const int diff = bls_iface_diff(handle, type, array, game->si.cbuf_mask);
    g_bls_checked = game;
    g_bls_checked_ok = diff == BLS_IFACE_OK;
    if (!g_bls_checked_ok) {
        g_bls_off = 1;
        if (diff == BLS_IFACE_BANKS)
            LOG("bls: lit program %llx refuses the interface: constant bank mask %x, the table has %x\n",
                (unsigned long long)game->hash, game->si.cbuf_mask, bls_bank_mask());
        else
            LOG("bls: lit program %llx refuses the interface: slot %d is handle %x type %u array %u, the table has %x "
                "type %u array 0\n",
                (unsigned long long)game->hash, diff, handle[diff], (unsigned)type[diff], (unsigned)array[diff],
                bls_slot_handle(diff), (unsigned)bls_slot_type(diff));
    }
    return g_bls_checked_ok;
}

/* Makes a view's module once and fills its VkSh, which copies the game program's interface. 0 and one log line when the
   module cannot be made, and the session keeps the game program. */
static int bls_view_make(int view, const VkSh* game) {
    BlsView* v = &g_bls_views[view];
    if (v->made) return !v->failed;
    v->made = 1;
    const u32* spv = bls_view_spv(view);
    const u64 bytes = bls_view_spv_size(view);
    VkShaderModule mod = spv && bytes ? vk_module_spv(spv, (size_t)(bytes / 4)) : VK_NULL_HANDLE;
    if (!mod) {
        v->failed = 1;
        g_bls_off = 1;
        LOG("bls: the debug view %d cannot make its fragment module: the game's lit program is drawn\n", view);
        return 0;
    }
    v->mod = mod;
    memset(&v->sh, 0, sizeof v->sh);
    v->sh.hash = game->hash;
    v->sh.stage = ST_FS;
    v->sh.si = game->si;
    v->sh.indexed = game->indexed;
    v->sh.mod = mod;
    v->sh.failed = 0;
    return 1;
}

VkSh* vk_bls_substitute(const VkSh* game) {
    if (game == NULL) return NULL;
    if (!vk_bls_on() || g_bls_off) return (VkSh*)game;
    const int view = vk_bls_debug_view();
    if (view == BLS_VIEW_OFF) return (VkSh*)game;
    if (game->hash != BLS_LIT_HASH) return (VkSh*)game;
    const int iface_ok = bls_iface(game);
    if (!bls_substitute(1, view, game->hash, 1, iface_ok)) return (VkSh*)game;
    if (!bls_view_make(view, game)) return (VkSh*)game;
    return &g_bls_views[view].sh;
}

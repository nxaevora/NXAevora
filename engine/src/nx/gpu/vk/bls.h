/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Better Lighting System: a host fragment program replaces the game's lit draw when a debug view is on, in the
   same pipeline and with the same resource interface. All modules are the host's; nothing is written to guest memory.
   The rules are in bls_math.h. */
#ifndef SNX_VK_BLS_H
#define SNX_VK_BLS_H
#include "nx/gpu/vk/bls_math.h"
#include "nx/gpu/vk/vk.h"

/* The debug view's fragment programs (shaders/bls_debug.frag built once for each view), in generated/spirv/. */
extern const u32 bls_debug_material_spv[];
extern const u64 bls_debug_material_spv_size;
extern const u32 bls_debug_normal_spv[];
extern const u64 bls_debug_normal_spv_size;
extern const u32 bls_debug_roughness_spv[];
extern const u64 bls_debug_roughness_spv_size;
extern const u32 bls_debug_metalness_spv[];
extern const u64 bls_debug_metalness_spv_size;
extern const u32 bls_debug_occlusion_spv[];
extern const u64 bls_debug_occlusion_spv_size;
extern const u32 bls_debug_shadow_spv[];
extern const u64 bls_debug_shadow_spv_size;

/* 1 when the Better lighting setting is on. */
int vk_bls_on(void);
/* The debug view of this frame, 0 when the setting is off. */
int vk_bls_debug_view(void);
/* The program a lit draw is drawn by: the host debug program when it replaces this draw, else game unchanged. */
VkSh* vk_bls_substitute(const VkSh* game);

#endif

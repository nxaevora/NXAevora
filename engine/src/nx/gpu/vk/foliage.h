/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The foliage light: a back light from a lobe and a transmission for leaves and grass on the lit scene colour. All
   images, views, pipelines and descriptor sets are the host's; nothing is written to guest memory. With the setting
   off, nothing is captured and no pass is recorded. The rules are in foliage_math.h. */
#ifndef SNX_VK_FOLIAGE_H
#define SNX_VK_FOLIAGE_H
#include "nx/gpu/vk/vk.h"

/* The pass's fragment program (shaders/foliage_apply.frag), in generated/spirv/foliage_apply_spv.c. */
extern const u32 foliage_apply_spv[];
extern const u64 foliage_apply_spv_size;

/* 1 when the setting runs the pass this frame. */
int vk_foliage_on(void);
/* One draw of the frame, at its setup and before its textures are resolved. It captures the lit draw's inputs and
   records the pass on the first draw of a later pass with the same colour target 0 and depth. fs0 is the draw's first
   fragment program (NULL without one), rt its colour targets, n their count and zt its depth target. Called on the
   draw's thread. */
void vk_foliage_before(GpuChannel* ch, const VkSh* fs0, Surf* const* rt, u32 n, Surf* zt);

#endif

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
#pragma once
#include <stdint.h>
#include <string.h>

enum { VK_DYN_UBO_MAX_PER_STAGE = 4, VK_POOL_TYPES_MAX = 6 };

static inline int vk_dyn_ubo_parse(const char* v, int* bad) {
    *bad = 0;
    if (!v) return 3;
    if (!*v) return 0;
    if (v[0] >= '0' && v[0] <= '3' && !v[1]) return v[0] - '0';
    *bad = 1;
    return 0;
}

static inline uint32_t vk_dyn_ubo_mask(int mode) {
    switch (mode) {
    case 1: return 1u << 6;
    case 2: return (1u << 5) | (1u << 6);
    case 3: return 1u | (1u << 5) | (1u << 6);
    default: return 0;
    }
}

static inline uint32_t vk_dyn_ubo_count(int mode) {
    return (uint32_t)__builtin_popcount(vk_dyn_ubo_mask(mode));
}

/* Vulkan consumes one offset for every dynamic binding in set and binding order, even if the shader skips it. */
static inline int vk_dyn_ubo_index(int mode, uint32_t slot) {
    const uint32_t mask = vk_dyn_ubo_mask(mode);
    if (slot > 6 || !(mask & (1u << slot))) return -1;
    return __builtin_popcount(mask & ((1u << slot) - 1u));
}

static inline int vk_dyn_ubo_fits_limit(int mode, uint32_t stage_sets, uint32_t limit) {
    return (uint64_t)vk_dyn_ubo_count(mode) * stage_sets <= limit;
}

static inline uint32_t vk_dyn_ubo_pool_types(int mode) {
    return vk_dyn_ubo_count(mode) ? VK_POOL_TYPES_MAX : VK_POOL_TYPES_MAX - 1;
}

/* The staging offset is already aligned. The 4 GiB boundary preserves the alignment of both parts. */
static inline void vk_dyn_ubo_split_offset(uint64_t off, uint64_t* base, uint32_t* dynamic) {
    *base = off & ~UINT64_C(0xffffffff);
    *dynamic = (uint32_t)(off - *base);
}

static inline int vk_dyn_ubo_offset(int mode, uint32_t slot, uint64_t* off, uint32_t* offsets) {
    const int i = vk_dyn_ubo_index(mode, slot);
    if (i < 0) return 0;
    vk_dyn_ubo_split_offset(*off, off, &offsets[i]);
    return 1;
}

/* Set zero is shared by vertex and compute. At level three move the auxiliary stages back to static
   bindings to fit cb9 within the layout's dynamic descriptor budget. */
static inline uint32_t vk_dyn_ubo_mask_stage(int mode, int set_index, int own_arena) {
    if (!own_arena || mode < 3) return vk_dyn_ubo_mask(mode);
    if (set_index == 0) return vk_dyn_ubo_mask(3) | (1u << 9);
    return set_index == 1 ? vk_dyn_ubo_mask(3) : 0;
}

static inline uint32_t vk_dyn_ubo_count_stage(int mode, int set_index, int own_arena) {
    return (uint32_t)__builtin_popcount(vk_dyn_ubo_mask_stage(mode, set_index, own_arena));
}

static inline uint32_t vk_dyn_ubo_max_count(int mode, int own_arena) {
    return vk_dyn_ubo_count_stage(mode, 0, own_arena);
}

static inline int vk_dyn_ubo_index_stage(int mode, int set_index, int own_arena, uint32_t slot) {
    const uint32_t mask = vk_dyn_ubo_mask_stage(mode, set_index, own_arena);
    if (slot >= 18 || !(mask & (1u << slot))) return -1;
    return __builtin_popcount(mask & ((1u << slot) - 1u));
}

static inline int vk_dyn_ubo_offset_stage(int mode, int set_index, int own_arena, uint32_t slot,
                                          uint64_t* off, uint32_t* offsets) {
    const int i = vk_dyn_ubo_index_stage(mode, set_index, own_arena, slot);
    if (i < 0) return 0;
    vk_dyn_ubo_split_offset(*off, off, &offsets[i]);
    return 1;
}

static inline uint64_t vk_dyn_ubo_total_sets(int mode, uint32_t sets, int own_arena) {
    if (!own_arena || mode < 3) return (uint64_t)vk_dyn_ubo_count(mode) * sets;
    return (sets ? vk_dyn_ubo_count_stage(mode, 0, own_arena) : 0) +
           (sets > 1 ? vk_dyn_ubo_count_stage(mode, 1, own_arena) : 0);
}

static inline int vk_dyn_ubo_fits_limit_stage(int mode, uint32_t sets, int own_arena, uint32_t limit) {
    return vk_dyn_ubo_total_sets(mode, sets, own_arena) <= limit;
}

static inline int vk_dyn_ubo_changed(const uint32_t* bound, const uint32_t* next, uint32_t count) {
    return count && memcmp(bound, next, count * sizeof *next) != 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The colour grade on the game's own look matrix: at the composite pass's fragment bank 3, a host copy of the bank
   with the matrix and offset corrected by the four Visuals settings. Guest memory is not written and no other
   constant word changes; with all four settings at their neutral values the game's bytes go to the GPU unchanged. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "nx/gpu/gpu.h"
#include "nx/gpu/vk/grade_math.h"
#include "nx/gpu/vk/vk.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"

/* The reasons a call is refused: each reason says its line once. */
enum {
    GRADE_SAID_POINTERS,
    GRADE_SAID_ADDRESS,
    GRADE_SAID_SMALL,
    GRADE_SAID_SIZE,
    GRADE_SAID_LIMIT,
    GRADE_SAID_STAGE,
    GRADE_SAID_NONFINITE,
    GRADE_SAID_MEMORY,
    GRADE_SAID_COUNT
};

/* One log line the first time a reason refuses a call, with the values of the call. */
static void grade_refuse(int reason, const char* text, u64 address, u32 bound, u32 size) {
    static int said[GRADE_SAID_COUNT];
    if (said[reason]) return;
    said[reason] = 1;
    LOG("arceus-grade: %s (address %llx, bound %u, size %u): the game's bytes go unchanged\n", text,
        (unsigned long long)address, bound, size);
}

/* 1 when the 9 matrix floats and the 3 offset floats that the correction uses are finite; the unused floats are
   not checked. */
static int grade_look_finite(const float look[GRADE_LOOK_FLOATS]) {
    for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i)
            if (!isfinite(look[4 * j + i])) return 0;
    for (int i = 0; i < 3; ++i)
        if (!isfinite(look[GRADE_MATRIX_FLOATS + i])) return 0;
    return 1;
}

/* The four grade settings, each loaded once with a relaxed atomic load. */
static void grade_read_settings(float* saturation, float* contrast, float* brightness, float* temperature) {
    __atomic_load((const float*)&g_settings.saturation, saturation, __ATOMIC_RELAXED);
    __atomic_load((const float*)&g_settings.contrast, contrast, __ATOMIC_RELAXED);
    __atomic_load((const float*)&g_settings.brightness, brightness, __ATOMIC_RELAXED);
    __atomic_load((const float*)&g_settings.color_temperature, temperature, __ATOMIC_RELAXED);
}

int vk_grade_is_neutral(void) {
    float saturation, contrast, brightness, temperature;
    grade_read_settings(&saturation, &contrast, &brightness, &temperature);
    return grade_is_neutral(saturation, contrast, brightness, temperature);
}

/* 1 when out[0..bound) holds the look bank of address with the four settings applied; 0 on a refusal (one log line).
   The caller has already checked that the settings are not neutral. The guest's bytes are read but not changed. */
static int grade_build_bytes(u64 address, u32 bound, u32 size, u8 out[GRADE_BANK_LIMIT]) {
    if (!address) {
        grade_refuse(GRADE_SAID_ADDRESS, "no address", address, bound, size);
        return 0;
    }
    if (bound < GRADE_LOOK_BYTES) {
        grade_refuse(GRADE_SAID_SMALL, "a bank smaller than the look matrix", address, bound, size);
        return 0;
    }
    if (size > bound) {
        grade_refuse(GRADE_SAID_SIZE, "a read larger than the bank", address, bound, size);
        return 0;
    }
    if (bound > GRADE_BANK_LIMIT) {
        grade_refuse(GRADE_SAID_LIMIT, "a bank larger than the limit", address, bound, size);
        return 0;
    }
    gmem_read(address, out, bound);
    float look[GRADE_LOOK_FLOATS];
    memcpy(look, out, GRADE_LOOK_BYTES);
    if (!grade_look_finite(look)) {
        grade_refuse(GRADE_SAID_NONFINITE, "a non-finite game matrix", address, bound, size);
        return 0;
    }
    float saturation, contrast, brightness, temperature;
    grade_read_settings(&saturation, &contrast, &brightness, &temperature);
    float u[3][3], shift[3];
    grade_correction(saturation, contrast, brightness, temperature, u, shift);
    grade_apply(look, u, shift);
    if (!grade_look_finite(look)) {
        grade_refuse(GRADE_SAID_NONFINITE, "a non-finite corrected matrix", address, bound, size);
        return 0;
    }
    memcpy(out, look, GRADE_LOOK_BYTES);
    return 1;
}

/* The look bank 3 of a composite with the four settings applied, as a host copy: 1 when buffer and offset hold it.
   The guest's bytes are read and changed on the host only, and a refused call changes nothing. */
int vk_grade_look_block(u64 address, u32 bound, u32 size, VkBuffer* buffer, u64* offset) {
    if (!buffer || !offset) {
        grade_refuse(GRADE_SAID_POINTERS, "no output for the copy", address, bound, size);
        return 0;
    }
    /* the neutral values come first, so that no refusal line shows while the grade makes no change */
    if (vk_grade_is_neutral()) return 0;
    u8 bytes[GRADE_BANK_LIMIT];
    if (!grade_build_bytes(address, bound, size, bytes)) return 0;
    u8* staged = vk_stage(bound, vk_stage_align(), buffer, offset);
    if (!staged) {
        grade_refuse(GRADE_SAID_STAGE, "no room for the look copy", address, bound, size);
        return 0;
    }
    memcpy(staged, bytes, bound);
    return 1;
}

/* 1 with a calloc'd host copy of the look bank of bound bytes in *out_bytes and its size in *out_size; 0 with both
   NULL/0 on neutral settings or a refusal (one log line). No lock is taken and guest memory is not changed. */
int vk_grade_build_host_copy(u64 address, u32 bound, uint8_t** out_bytes, uint32_t* out_size) {
    if (!out_bytes || !out_size) {
        grade_refuse(GRADE_SAID_POINTERS, "no output for the copy", address, bound, bound);
        return 0;
    }
    *out_bytes = NULL;
    *out_size = 0;
    if (vk_grade_is_neutral()) return 0;
    u8 staged[GRADE_BANK_LIMIT];
    if (!grade_build_bytes(address, bound, bound, staged)) return 0;
    uint8_t* bytes = calloc(1u, bound);
    if (!bytes) {
        grade_refuse(GRADE_SAID_MEMORY, "no memory for the look copy", address, bound, bound);
        return 0;
    }
    memcpy(bytes, staged, bound);
    *out_bytes = bytes;
    *out_size = bound;
    return 1;
}

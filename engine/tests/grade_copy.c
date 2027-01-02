/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The colour grade host copy and neutrality check (gpu/vk/grade.c): the neutral test, the byte equality with
   grade_correction and grade_apply, the preserved tail, and the refused copies. */
#include <stdio.h>

#if defined(SNX_GRADE_COPY_TEST) && SNX_GRADE_COPY_TEST
#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "nx/gpu/gpu.h"
#include "nx/gpu/vk/grade_math.h"
#include "nx/gpu/vk/vk.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"

Settings g_settings;

#define TEST_GUEST_BASE 0x400000ull
#define TEST_GUEST_BYTES 0x1000u
static uint8_t test_guest[TEST_GUEST_BYTES];
static int test_log_calls;
static char test_last_log[256];

void logf_(int lvl, const char* fmt, ...) {
    (void)lvl;
    test_log_calls++;
    va_list ap;
    va_start(ap, fmt);
    if (fmt) vsnprintf(test_last_log, sizeof test_last_log, fmt, ap);
    va_end(ap);
}

int gmem_read(u64 gva, void* dst, u64 size) {
    if (!dst || gva < TEST_GUEST_BASE) return 0;
    const u64 off = gva - TEST_GUEST_BASE;
    if (off > TEST_GUEST_BYTES || size > TEST_GUEST_BYTES - off) return 0;
    memcpy(dst, test_guest + off, (size_t)size);
    return 1;
}

static uint8_t test_stage[GRADE_BANK_LIMIT];
u8* vk_stage(u64 size, u64 align, VkBuffer* buf, u64* off) {
    (void)align;
    if (!buf || !off || size > sizeof test_stage) return NULL;
    *buf = (VkBuffer)(uintptr_t)0x1234;
    *off = 0;
    return test_stage;
}
u64 vk_stage_align(void) { return 256u; }

static int test_calloc_fails;
static void* test_calloc(size_t n, size_t size) {
    if (test_calloc_fails) return NULL;
    return calloc(n, size);
}
#define calloc test_calloc
#include "nx/gpu/vk/grade.c"
#undef calloc

static void set_grade(float saturation, float contrast, float brightness, float temperature) {
    g_settings.saturation = saturation;
    g_settings.contrast = contrast;
    g_settings.brightness = brightness;
    g_settings.color_temperature = temperature;
}

static void put_float(uint32_t off, float value) { memcpy(test_guest + off, &value, sizeof value); }

/* The default values of settings.txt (1.2, 1.25, 0.9, 0.3) are not neutral; changing any one of the neutral
   values (1, 1, 1, 0) makes the grade non-neutral. */
static void test_neutral(void) {
    set_grade(1.2f, 1.25f, 0.9f, 0.3f);
    assert(vk_grade_is_neutral() == 0);
    set_grade(1.0f, 1.0f, 1.0f, 0.0f);
    assert(vk_grade_is_neutral() == 1);
    set_grade(0.0f, 1.0f, 1.0f, 0.0f);
    assert(vk_grade_is_neutral() == 0);
    set_grade(1.0f, 0.5f, 1.0f, 0.0f);
    assert(vk_grade_is_neutral() == 0);
    set_grade(1.0f, 1.0f, 2.0f, 0.0f);
    assert(vk_grade_is_neutral() == 0);
    set_grade(1.0f, 1.0f, 1.0f, -1.0f);
    assert(vk_grade_is_neutral() == 0);
}

/* A made-up bank: identity matrix, an offset and a tail pattern. The copy equals grade_correction + grade_apply on
   the first 64 bytes, keeps bytes [64..bound), and leaves guest memory unchanged. */
static void test_host_copy(void) {
    const uint32_t bound = 0x180u;
    uint8_t bank[0x180u];
    for (uint32_t i = 0; i < bound; i++) bank[i] = (uint8_t)(i * 37u + 5u);
    const float look_in[GRADE_LOOK_FLOATS] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                              0.0f, 0.0f, 1.0f, 0.0f, 0.1f, -0.2f, 0.05f, 1.0f};
    memcpy(bank, look_in, sizeof look_in);
    memcpy(test_guest, bank, bound);
    set_grade(1.2f, 1.25f, 0.9f, 0.3f);
    uint8_t expected[0x180u];
    memcpy(expected, bank, bound);
    float look[GRADE_LOOK_FLOATS], u[3][3], shift[3];
    memcpy(look, bank, GRADE_LOOK_BYTES);
    grade_correction(1.2f, 1.25f, 0.9f, 0.3f, u, shift);
    grade_apply(look, u, shift);
    memcpy(expected, look, GRADE_LOOK_BYTES);
    uint8_t* bytes = NULL;
    uint32_t size = 0;
    test_calloc_fails = 0;
    assert(vk_grade_build_host_copy(TEST_GUEST_BASE, bound, &bytes, &size) == 1);
    assert(bytes != NULL && size == bound);
    if (bytes && size == bound) {
        assert(memcmp(bytes, expected, bound) == 0);
        assert(memcmp(bytes + GRADE_LOOK_BYTES, bank + GRADE_LOOK_BYTES, bound - GRADE_LOOK_BYTES) == 0);
    }
    free(bytes);
    assert(memcmp(test_guest, bank, bound) == 0);
}

/* Each refused call returns 0 with NULL/0, writes one log line, and leaves the bank unchanged. */
static void test_refusals(void) {
    const uint32_t bound = 0x100u;
    uint8_t bank[0x100u];
    memset(test_guest, 0, sizeof test_guest);
    for (uint32_t i = 0; i < bound; i++) bank[i] = (uint8_t)(i + 1u);
    const float identity[GRADE_LOOK_FLOATS] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                               0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    memcpy(bank, identity, sizeof identity);
    memcpy(test_guest, bank, bound);
    uint8_t* bytes = NULL;
    uint32_t size = 1u;
    test_calloc_fails = 0;

    set_grade(1.0f, 1.0f, 1.0f, 0.0f);
    test_log_calls = 0;
    assert(vk_grade_build_host_copy(TEST_GUEST_BASE, bound, &bytes, &size) == 0);
    assert(bytes == NULL && size == 0 && test_log_calls == 0);

    set_grade(1.2f, 1.25f, 0.9f, 0.3f);
    bytes = NULL;
    size = 1u;
    test_log_calls = 0;
    assert(vk_grade_build_host_copy(0, bound, &bytes, &size) == 0);
    assert(bytes == NULL && size == 0 && test_log_calls == 1);
    assert(vk_grade_build_host_copy(0, bound, NULL, NULL) == 0);

    bytes = NULL;
    size = 1u;
    test_log_calls = 0;
    assert(vk_grade_build_host_copy(TEST_GUEST_BASE, GRADE_LOOK_BYTES - 1u, &bytes, &size) == 0);
    assert(bytes == NULL && size == 0 && test_log_calls == 1);

    bytes = NULL;
    size = 1u;
    test_log_calls = 0;
    assert(vk_grade_build_host_copy(TEST_GUEST_BASE, GRADE_BANK_LIMIT + 1u, &bytes, &size) == 0);
    assert(bytes == NULL && size == 0 && test_log_calls == 1);

    put_float(0u, NAN);
    bytes = NULL;
    size = 1u;
    test_log_calls = 0;
    assert(vk_grade_build_host_copy(TEST_GUEST_BASE, bound, &bytes, &size) == 0);
    assert(bytes == NULL && size == 0 && test_log_calls == 1);
    memcpy(test_guest, bank, bound);

    test_calloc_fails = 1;
    bytes = NULL;
    size = 1u;
    test_log_calls = 0;
    assert(vk_grade_build_host_copy(TEST_GUEST_BASE, bound, &bytes, &size) == 0);
    assert(bytes == NULL && size == 0 && test_log_calls == 1);
    test_calloc_fails = 0;
    assert(memcmp(test_guest, bank, bound) == 0);
}

int main(void) {
    test_neutral();
    test_host_copy();
    test_refusals();
    puts("grade_copy: ok");
    return 0;
}
#else
int main(void) {
    puts("grade_copy: SNX_BUILD_NX is off");
    return 0;
}
#endif

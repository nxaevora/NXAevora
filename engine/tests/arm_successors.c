/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* What may follow a block (common/cpu/arm/successors.c): the target of each branch encoding and the instruction after
   the block, from the ARM architecture reference; and the file name of a path (nx/loader/module_pool.c). */
#include "common/cpu/arm/successors.h"
#include "nx/loader/module_pool.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { SUCCESSORS_MAX = 4 };

typedef struct {
    uint32_t address[SUCCESSORS_MAX];
    int thumb[SUCCESSORS_MAX];
    size_t count;
} Successors;

static int failures;

static void check(int condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

static void found(void* context, uint32_t address, int thumb) {
    Successors* successors = (Successors*)context;
    if (successors->count < SUCCESSORS_MAX) {
        successors->address[successors->count] = address;
        successors->thumb[successors->count] = thumb;
    }
    ++successors->count;
}

static void put16(unsigned char* code, size_t at, uint16_t hw) {
    code[at] = (unsigned char)(hw & 0xFF);
    code[at + 1] = (unsigned char)(hw >> 8);
}

static void put32(unsigned char* code, size_t at, uint32_t word) {
    code[at] = (unsigned char)(word & 0xFF);
    code[at + 1] = (unsigned char)((word >> 8) & 0xFF);
    code[at + 2] = (unsigned char)((word >> 16) & 0xFF);
    code[at + 3] = (unsigned char)((word >> 24) & 0xFF);
}

static void run(const char* what, uint32_t pc, const unsigned char* code, size_t units, size_t count, int thumb,
                size_t want_count, const uint32_t* want_address, const int* want_thumb) {
    Successors successors;
    memset(&successors, 0, sizeof successors);
    snx_arm_successors(SNX_ARM_PROFILE_A57, pc, code, units, count, thumb, found, &successors);
    check(successors.count == want_count, what);
    if (successors.count != want_count) return;
    for (size_t i = 0; i < want_count; ++i) {
        check(successors.address[i] == want_address[i], what);
        check(successors.thumb[i] == want_thumb[i], what);
    }
}

static void base_names(void) {
    check(strcmp(snx_module_base_name("module.ll"), "module.ll") == 0, "base name without a separator");
    check(strcmp(snx_module_base_name("dir/module.ll"), "module.ll") == 0, "base name after '/'");
    check(strcmp(snx_module_base_name("dir\\module.ll"), "module.ll") == 0, "base name after '\\\\'");
    check(strcmp(snx_module_base_name("C:\\games\\module.nso"), "module.nso") == 0, "base name of a Windows path");
    check(strcmp(snx_module_base_name("a/b\\c/module.ll"), "module.ll") == 0, "base name after both separators");
    check(strcmp(snx_module_base_name("/module.ll"), "module.ll") == 0, "base name after a leading '/'");
    check(strcmp(snx_module_base_name("dir/"), "") == 0, "base name after a trailing separator is empty");
}

int main(void) {
    const uint32_t pc = 0x1000;
    unsigned char code[8];

    base_names();

    /* A32 B: 0xEA000000 = cond AL, 101, L=0, imm24=0: target = pc + 8; no link, so no next instruction. */
    put32(code, 0, 0xEA000000u);
    {
        const uint32_t want[] = {pc + 8};
        const int thumb[] = {0};
        run("a32 b", pc, code, 1, 1, 0, 1, want, thumb);
    }
    /* A32 BNE: cond 1, L=0, imm24=2: target = pc + 8 + 8; the condition lets the next instruction run too. */
    put32(code, 0, 0x1A000002u);
    {
        const uint32_t want[] = {pc + 16, pc + 4};
        const int thumb[] = {0, 0};
        run("a32 bne", pc, code, 1, 1, 0, 2, want, thumb);
    }
    /* A32 BL: cond AL, L=1, imm24=1: target = pc + 8 + 4; a call returns to pc + 4. */
    put32(code, 0, 0xEB000001u);
    {
        const uint32_t want[] = {pc + 12, pc + 4};
        const int thumb[] = {0, 0};
        run("a32 bl", pc, code, 1, 1, 0, 2, want, thumb);
    }
    /* A32 BLX immediate: cond 1111, 101, H=0, imm24=1: target Align(pc + 8, 4) + 4 in Thumb, then pc + 4. */
    put32(code, 0, 0xFA000001u);
    {
        const uint32_t want[] = {pc + 12, pc + 4};
        const int thumb[] = {1, 0};
        run("a32 blx immediate", pc, code, 1, 1, 0, 2, want, thumb);
    }
    /* A32 BX: 0xE12FFF1E = cond AL, 00010010, SBO, Rn=14, 0001; the register's target is unknown, no fallthrough. */
    put32(code, 0, 0xE12FFF1Eu);
    {
        const uint32_t want[] = {0};
        const int thumb[] = {0};
        run("a32 bx", pc, code, 1, 1, 0, 0, want, thumb);
    }
    /* A32 BLX register: 0xE12FFF30 = cond AL, 00010010, SBO, 1111, 0011, Rm=0: a call returns to pc + 4. */
    put32(code, 0, 0xE12FFF30u);
    {
        const uint32_t want[] = {pc + 4};
        const int thumb[] = {0};
        run("a32 blx register", pc, code, 1, 1, 0, 1, want, thumb);
    }
    /* A32 BKPT: 0xE1200070 = cond 1110, 00010010, imm12, 0111 0000; no fallthrough. */
    put32(code, 0, 0xE1200070u);
    {
        const uint32_t want[] = {0};
        const int thumb[] = {0};
        run("a32 bkpt", pc, code, 1, 1, 0, 0, want, thumb);
    }

    /* Thumb B T2: 11100 imm11 = 0: target = pc + 4; unconditional, so no next instruction. */
    put16(code, 0, 0xE000u);
    {
        const uint32_t want[] = {pc + 4};
        const int thumb[] = {1};
        run("thumb b", pc, code, 1, 1, 1, 1, want, thumb);
    }
    /* Thumb Bcc T1: 1101 cond=0 (EQ), imm8=1: target = pc + 4 + 2; the next instruction is pc + 2. */
    put16(code, 0, 0xD001u);
    {
        const uint32_t want[] = {pc + 6, pc + 2};
        const int thumb[] = {1, 1};
        run("thumb bcc", pc, code, 1, 1, 1, 2, want, thumb);
    }
    /* Thumb CBZ T1: 1011 0, imm5=3, Rn=0: offset = 3 * 2; target = pc + 4 + 6, next = pc + 2. */
    put16(code, 0, 0xB118u);
    {
        const uint32_t want[] = {pc + 10, pc + 2};
        const int thumb[] = {1, 1};
        run("thumb cbz", pc, code, 1, 1, 1, 2, want, thumb);
    }
    /* Thumb CBNZ T1: 1011 1, imm5=2, Rn=0: offset = 2 * 2; target = pc + 4 + 4, next = pc + 2. */
    put16(code, 0, 0xB910u);
    {
        const uint32_t want[] = {pc + 8, pc + 2};
        const int thumb[] = {1, 1};
        run("thumb cbnz", pc, code, 1, 1, 1, 2, want, thumb);
    }
    /* Thumb BL T1: S=0, J1=J2=1 (I1=I2=0), imm11=2: target = pc + 4 + 4; a call returns to pc + 4. */
    put16(code, 0, 0xF000u);
    put16(code, 2, 0xF802u);
    {
        const uint32_t want[] = {pc + 8, pc + 4};
        const int thumb[] = {1, 1};
        run("thumb bl", pc, code, 2, 2, 1, 2, want, thumb);
    }
    /* Thumb B.W T4: S=0, J1=J2=1, imm11=3: target = pc + 4 + 6; unconditional, so no next instruction. */
    put16(code, 0, 0xF000u);
    put16(code, 2, 0xB803u);
    {
        const uint32_t want[] = {pc + 10};
        const int thumb[] = {1};
        run("thumb b.w", pc, code, 2, 2, 1, 1, want, thumb);
    }
    /* Thumb BLX T2: S=0, J1=J2=1, imm10H=1: target Align(pc + 4, 4) + 0x1000 in A32, then pc + 4. */
    put16(code, 0, 0xF001u);
    put16(code, 2, 0xE800u);
    {
        const uint32_t want[] = {pc + 0x1004, pc + 4};
        const int thumb[] = {0, 1};
        run("thumb blx immediate", pc, code, 2, 2, 1, 2, want, thumb);
    }
    /* Thumb Bcc.W T3: cond EQ, S=0, J1=J2=0, imm6=1: target = pc + 4 + 0x1000, next = pc + 4. */
    put16(code, 0, 0xF001u);
    put16(code, 2, 0x8000u);
    {
        const uint32_t want[] = {pc + 0x1004, pc + 4};
        const int thumb[] = {1, 1};
        run("thumb bcc.w", pc, code, 2, 2, 1, 2, want, thumb);
    }
    /* Thumb BX: 010001 11 0 Rm=0, bit 7 clear: the register's target is unknown, no fallthrough. */
    put16(code, 0, 0x4700u);
    {
        const uint32_t want[] = {0};
        const int thumb[] = {0};
        run("thumb bx", pc, code, 1, 1, 1, 0, want, thumb);
    }
    /* Thumb BLX register: the same encoding with bit 7 set: a call returns to pc + 2. */
    put16(code, 0, 0x4780u);
    {
        const uint32_t want[] = {pc + 2};
        const int thumb[] = {1};
        run("thumb blx register", pc, code, 1, 1, 1, 1, want, thumb);
    }
    /* Thumb BKPT: 1011 1110 imm8 = 0; no fallthrough. */
    put16(code, 0, 0xBE00u);
    {
        const uint32_t want[] = {0};
        const int thumb[] = {0};
        run("thumb bkpt", pc, code, 1, 1, 1, 0, want, thumb);
    }

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("arm_successors: ok");
    return 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* Compare emitted scalar and vector steps with the runtime helpers, including sticky FPSR flags. */
#include "llvm_steps.h"
#include <fenv.h>
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); return 1; } } while (0)

static const u32 words[] = {
    0x5ea1d820, 0x7ea1d820, 0x0ea1d820, 0x2ea1d820, 0x4ea1d820, 0x6ea1d820, /* estimates S, 2S, 4S */
    0x1e244020, 0x1e24c020, 0x1e254020, 0x1e25c020, /* FRINTN, P, M, Z */
    0x1e644020, 0x1e64c020, 0x1e654020, 0x1e65c020,
    0x1f020c20, 0x4e22cc20, 0x1f420c20, 0x4e62cc20, /* FMADD and FMLA */
    0x4e22fc20, 0x4ea2fc20, /* FRECPS and FRSQRTS */
    0xd53be020, 0xd53be040 /* CNTPCT and CNTVCT */
};
static u64 count;
static u64 ticks(void) { return ++count; }

static void put(V128* v, unsigned width, unsigned i, u64 bits) {
    if (width == 32) SNX_VSET_S(*v, i, bits);
    else SNX_VSET_D(*v, i, bits);
}

static int estimates(LlvmStep* step, CPU* c, CPU* ref) {
    /* Both edges of all 256 significand buckets at every exponent. Odd
       exponents address the first 128 square-root entries, even the next 256. */
    for (unsigned form = 0; form < 6; ++form) {
        unsigned lanes = 1u << (form / 2);
        int op = form & 1 ? SNX_FP_RSQRTE : SNX_FP_RECPE;
        for (unsigned bucket = 0; bucket < 65536; bucket += lanes) {
            for (unsigned edge = 0; edge < 2; ++edge) {
                V128 want = {0};
                c->fpsr = ref->fpsr = edge ? 0x8000000 : 0;
                for (unsigned i = 0; i < lanes; ++i) {
                    u32 x = ((bucket + i) << 15) | (edge ? 0x7fff : 0);
                    SNX_VSET_S(c->v[1], i, x);
                    SNX_VSET_S(want, i, snx_fp_unary(ref, x, 32, op));
                }
                CHECK(step[form](c) == 4);
                CHECK(!memcmp(&c->v[0], &want, sizeof(want)) && c->fpsr == ref->fpsr);
            }
        }
    }
    return 0;
}

static int edges(LlvmStep* step, CPU* c, CPU* ref) {
    static const u32 single[] = {0, 0x80000000, 1, 0x807fffff, 0x800000, 0x3f000000, 0xbfc00000, 0x40200000,
                                 0x7f7fffff, 0x7f800000, 0xff800000, 0x7fc00001, 0xff800001};
    static const u64 dbl[] = {0, 1ull << 63, 1, 0x800fffffffffffffull, 1ull << 52, 0x3fe0000000000000ull,
                              0xbff8000000000000ull, 0x4004000000000000ull, 0x7fefffffffffffffull,
                              0x7ff0000000000000ull, 0xfff0000000000000ull, 0x7ff8000000000001ull, 0xfff0000000000001ull};
    for (unsigned k = 0; k < 14; ++k) {
        unsigned width = k >= 10 ? 64 : 32, lanes = k < 6 ? 1u << (k / 2) : 1;
        for (unsigned j = 0; j < sizeof(single) / sizeof(*single); ++j) {
            V128 want = {0};
            ref->fpsr = c->fpsr = 0x10;
            for (unsigned i = 0; i < lanes; ++i) {
                u64 x = width == 64 ? dbl[j] : i ? 0x3f800000 : single[j];
                put(&c->v[1], width, i, x);
                u64 y = k < 6 ? snx_fp_unary(ref, x, 32, k & 1 ? SNX_FP_RSQRTE : SNX_FP_RECPE)
                              : snx_fp_round(ref, x, width, (k - 6) % 4, 0);
                put(&want, width, i, y);
            }
            CHECK(step[k](c) == 4);
            CHECK(!memcmp(&c->v[0], &want, sizeof(want)) && c->fpsr == ref->fpsr);
        }
    }
    return 0;
}

static int fused(LlvmStep* step, CPU* c, CPU* ref) {
    for (unsigned k = 14; k < 20; ++k) {
        unsigned width = k == 16 || k == 17 ? 64 : 32;
        unsigned lanes = k == 14 || k == 16 ? 1 : 128 / width;
        u64 one = width == 32 ? 0x3f800000 : 0x3ff0000000000000ull;
        u64 sign = 1ull << (width - 1), min = 1ull << (width == 32 ? 23 : 52);
        /* The third case has a normal addend but a tiny nonzero residual. */
        const u64 cases[][3] = {{sign | one, one, one}, {sign | min, min, one},
                                {sign | min, min + 1, one - 2}, {0, 1, 1}, {0, 0, one}, {0, one, one + 1}};
        for (unsigned j = 0; j < sizeof(cases) / sizeof(*cases); ++j) {
            V128 want = {0};
            u64 a = cases[j][0], n = cases[j][1], m = cases[j][2];
            c->fpsr = ref->fpsr = 0x10;
            for (unsigned i = 0; i < lanes; ++i) {
                put(&c->v[0], width, i, a);
                put(&c->v[1], width, i, n);
                put(&c->v[2], width, i, m);
                put(&c->v[3], width, i, a);
                u64 y = k < 18 ? snx_fp_fma(ref, a, n, m, width)
                               : snx_fp_binary(ref, n, m, width, k == 18 ? SNX_FP_RECPS : SNX_FP_RSQRTS);
                put(&want, width, i, y);
            }
            CHECK(step[k](c) == 4);
            CHECK(!memcmp(&c->v[0], &want, sizeof(want)) && c->fpsr == ref->fpsr);
        }
    }
    return 0;
}

/* FCVT S/H, FCVTL/FCVTL2 and FCVTN/FCVTN2. Poison unused inputs and
   destination lanes to catch incorrect clearing, merging or lane selection. */
static int half_case(LlvmStep* step, CPU* c, CPU* ref, unsigned from, u32 x) {
    ref->fpsr = 0;
    u64 converted = snx_fp_convert(ref, x, from, from == 16 ? 32 : 16, (c->fpcr >> 22) & 3);
    for (unsigned form = 0; form < 3; ++form) {
        unsigned first = form == 2 ? 4 : 0, lanes = form ? 4 : 1;
        V128 want = {0};
        memset(&c->v[0], 0xa5, sizeof(V128));
        memset(&c->v[1], 0xff, sizeof(V128));
        if (from == 32 && first) memset(&want, 0xa5, 8);
        c->fpsr = form == 1 ? 0x08000010 : 0x08000000;
        u32 flags = c->fpsr | ref->fpsr;
        for (unsigned i = 0; i < lanes; ++i) {
            /* Other lanes hold exactly representable, distinct values near 1. */
            int test = i == (form ? 2u : 0u);
            u32 half = 0x3c00 + i, single = 0x3f800000 + (i << 13);
            if (from == 16) {
                SNX_VSET_H(c->v[1], first + i, test ? x : half);
                SNX_VSET_S(want, i, test ? converted : single);
            } else {
                SNX_VSET_S(c->v[1], i, test ? x : single);
                SNX_VSET_H(want, first + i, test ? converted : half);
            }
        }
        CHECK(step[form](c) == 4);
        if (memcmp(&c->v[0], &want, sizeof(want)) || c->fpsr != flags) {
            fprintf(stderr, "FCVT from %u form %u input %08x FPCR %08x FPSR %08x expected %08x\n",
                    from, form, x, c->fpcr, c->fpsr, flags);
            return 1;
        }
    }
    return 0;
}

static int half_conversions(int portable) {
    static const u32 cvt[] = {0x1ee24020, 0x0e217820, 0x4e217820, 0x1e23c020, 0x0e216820, 0x4e216820};
    static const u32 edges[] = {0, 1, 0x007fffff, 0x00800000, 0x32ffffff, 0x33000000, 0x33000001, 0x33800000,
                                0x387fdfff, 0x387fe000, 0x387ff000, 0x387fffff, 0x38800000, 0x477fe000, 0x477ff000,
                                0x47800000, 0x47ffe000, 0x48000000, 0x7f7fffff, 0x7f800000, 0x7f800001, 0x7fc00001};
    static const unsigned tails[] = {0, 1, 4095, 4096, 4097, 8191};
    LlvmSteps s;
    CPU c = {0}, ref = {0};
    char error[1024];
    CHECK(!llvm_steps_begin(&s, 1, portable, error, sizeof(error)));
    for (unsigned i = 0; i < sizeof(cvt) / sizeof(*cvt); ++i) llvm_steps_add(&s, cvt[i], 0, 0);
    CHECK(!!LLVMGetNamedFunction(s.ir->mod, "llvm.x86.vcvtps2ph.128") == s.ir->features->f16c);
    if (llvm_steps_load(&s, error, sizeof(error))) {
        fprintf(stderr, "%s\n", error);
        return 1;
    }
    static const int rounding[] = {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO};
    int original = fegetround();
    for (unsigned i = 0; i < 4; ++i) {
        CHECK(!fesetround(rounding[i]));
        CHECK(!half_case(s.steps + 3, &c, &ref, 32, 0x3f801000)); /* tie, even below */
        CHECK(!half_case(s.steps + 3, &c, &ref, 32, 0xbf803000)); /* tie, even above in magnitude */
    }
    CHECK(!fesetround(original));
    for (unsigned mode = 0; mode < 64; ++mode) {
        c.fpcr = ref.fpcr = ((mode & 31) << 22) | ((mode >> 5) << 19);
        for (unsigned sign = 0; sign < 2; ++sign)
            for (unsigned i = 0; i < sizeof(edges) / sizeof(*edges); ++i)
                CHECK(!half_case(s.steps + 3, &c, &ref, 32, edges[i] | (sign << 31)));
        /* Every half encoding and both sides of every normal rounding midpoint. */
        for (unsigned h = 0; h < 65536; h += portable ? 127 : 1) {
            CHECK(!half_case(s.steps, &c, &ref, 16, h));
            unsigned mag = h & 0x7fff;
            if (mag < 0x400 || mag >= 0x7c00) continue;
            u32 base = ((h & 0x8000u) << 16) | ((mag + (112u << 10)) << 13);
            for (unsigned i = 0; i < sizeof(tails) / sizeof(*tails); ++i)
                CHECK(!half_case(s.steps + 3, &c, &ref, 32, base | tails[i]));
        }
    }
    llvm_steps_end(&s);
    return 0;
}

/* Check the IR before optimization, so the cold path cannot depend on LLVM sinking the error test. */
static int cold_error(LLVMValueRef fn, unsigned op) {
    unsigned found = 0;
    for (LLVMBasicBlockRef b = LLVMGetFirstBasicBlock(fn); b; b = LLVMGetNextBasicBlock(b)) {
        for (LLVMValueRef i = LLVMGetFirstInstruction(b); i; i = LLVMGetNextInstruction(i)) {
            LLVMOpcode code = LLVMGetInstructionOpcode(i);
            if (code != (op <= SNX_FP_SUB ? LLVMFSub : LLVMFPExt)) continue;
            CHECK(strstr(LLVMGetBasicBlockName(b), "fp_ixc"));
            ++found;
        }
    }
    CHECK(found);
    return 0;
}

static int binary_edges(void) {
    /* FADD, FSUB, FMUL, FDIV in S, D, 4S and 2D. */
    static const u32 insns[] = {
        0x1e222820, 0x1e223820, 0x1e220820, 0x1e221820, 0x1e622820, 0x1e623820, 0x1e620820, 0x1e621820,
        0x4e22d420, 0x4ea2d420, 0x6e22dc20, 0x6e22fc20, 0x4e62d420, 0x4ee2d420, 0x6e62dc20, 0x6e62fc20,
        0x7ea2d420, 0x7ee2d420, 0x2ea2d420, 0x6ea2d420, 0x6ee2d420 /* FABD S, D, 2S, 4S, 2D */
    };
    static const u64 edge[][2] = {
        {0, 0}, {1, 1}, {2, 2}, {0x007fffff, 0x000fffffffffffffull}, {0x00800000, 0x0010000000000000ull},
        {0x00800001, 0x0010000000000001ull}, {0x3f000000, 0x3fe0000000000000ull}, {0x3f800000, 0x3ff0000000000000ull},
        {0x3f800001, 0x3ff0000000000001ull}, {0x7f7fffff, 0x7fefffffffffffffull}, {0x7f800000, 0x7ff0000000000000ull},
        {0x7fc00001, 0x7ff8000000000001ull}, {0x7f800001, 0x7ff0000000000001ull}
    };
    LlvmSteps s;
    CPU c = {0}, ref = {0};
    char error[1024];
    CHECK(!llvm_steps_begin(&s, 1, 0, error, sizeof(error)));
    for (unsigned k = 0; k < sizeof(insns) / sizeof(*insns); ++k) {
        llvm_steps_add(&s, insns[k], 0, 0);
        if (k >= 16 || !(k & 4)) CHECK(!cold_error(s.fns[k], k >= 16 ? SNX_FP_SUB : k % 4));
    }
    CHECK(!llvm_steps_load(&s, error, sizeof(error)));
    for (unsigned k = 0; k < s.count; ++k) {
        unsigned op = k >= 16 ? SNX_FP_ABD : k % 4;
        unsigned d = (insns[k] >> 22) & 1, width = d ? 64 : 32;
        unsigned lanes = k < 8 || k == 16 || k == 17 ? 1 : k == 18 ? 2 : 128 / width;
        unsigned n = 2 * (sizeof(edge) / sizeof(*edge));
        u64 sign = 1ull << (width - 1);
        for (unsigned mode = 0; mode < 64; ++mode) {
            c.fpcr = ref.fpcr = ((mode & 31) << 22) | ((mode >> 5) << 19);
            for (unsigned x = 0; x < n; ++x)
                for (unsigned y = 0; y < n; ++y)
                    for (unsigned sticky = 0; sticky < 2; ++sticky) {
                        V128 want = {0};
                        c.fpsr = ref.fpsr = 0x08000000 | (sticky << 4);
                        for (unsigned i = 0; i < lanes; ++i) {
                            u64 a = i ? sign : edge[x / 2][d] | (x & 1 ? sign : 0);
                            u64 b = i ? edge[7][d] : edge[y / 2][d] | (y & 1 ? sign : 0);
                            put(&c.v[1], width, i, a);
                            put(&c.v[2], width, i, b);
                            put(&want, width, i, snx_fp_binary(&ref, a, b, width, op));
                        }
                        CHECK(s.steps[k](&c) == 4);
                        if (memcmp(&c.v[0], &want, sizeof(want)) || c.fpsr != ref.fpsr) {
                            fprintf(stderr, "%08x mode %u x %u y %u flags %x vs %x\n", insns[k], mode, x, y,
                                    c.fpsr, ref.fpsr);
                            return 1;
                        }
                    }
        }
    }
    llvm_steps_end(&s);
    return 0;
}

/* The neighbors of each power of two through the integer limits, and of a
   half-integer in every binade where it is representable. */
static int rounding_edges(void) {
    enum { AWAY, CURRENT, SIGNED_INT, UNSIGNED_INT };
    static const struct {
        u32 word;
        unsigned op, width, lanes, gpr;
    } cases[] = {
        {0x1e264020, AWAY, 32, 1, 0}, {0x1e664020, AWAY, 64, 1, 0}, {0x2e218820, AWAY, 32, 2, 0},
        {0x6e218820, AWAY, 32, 4, 0}, {0x6e618820, AWAY, 64, 2, 0},
        {0x1e27c020, CURRENT, 32, 1, 0}, {0x1e67c020, CURRENT, 64, 1, 0}, {0x2ea19820, CURRENT, 32, 2, 0},
        {0x6ea19820, CURRENT, 32, 4, 0}, {0x6ee19820, CURRENT, 64, 2, 0},
        {0x5e21c820, SIGNED_INT, 32, 1, 0}, {0x5e61c820, SIGNED_INT, 64, 1, 0},
        {0x0e21c820, SIGNED_INT, 32, 2, 0}, {0x4e21c820, SIGNED_INT, 32, 4, 0},
        {0x4e61c820, SIGNED_INT, 64, 2, 0}, {0x1e240020, SIGNED_INT, 32, 1, 32},
        {0x9e240020, SIGNED_INT, 32, 1, 64}, {0x1e640020, SIGNED_INT, 64, 1, 32},
        {0x9e640020, SIGNED_INT, 64, 1, 64},
        {0x7e21c820, UNSIGNED_INT, 32, 1, 0}, {0x7e61c820, UNSIGNED_INT, 64, 1, 0},
        {0x2e21c820, UNSIGNED_INT, 32, 2, 0}, {0x6e21c820, UNSIGNED_INT, 32, 4, 0},
        {0x6e61c820, UNSIGNED_INT, 64, 2, 0}, {0x1e250020, UNSIGNED_INT, 32, 1, 32},
        {0x9e250020, UNSIGNED_INT, 32, 1, 64}, {0x1e650020, UNSIGNED_INT, 64, 1, 32},
        {0x9e650020, UNSIGNED_INT, 64, 1, 64}
    };
    LlvmSteps s;
    CPU c = {0}, ref = {0};
    char error[1024];
    CHECK(!llvm_steps_begin(&s, 1, 0, error, sizeof(error)));
    for (unsigned k = 0; k < sizeof(cases) / sizeof(*cases); ++k) llvm_steps_add(&s, cases[k].word, 0, 0);
    CHECK(!llvm_steps_load(&s, error, sizeof(error)));
    for (unsigned k = 0; k < s.count; ++k) {
        unsigned w = cases[k].width, op = cases[k].op, gpr = cases[k].gpr;
        unsigned frac = w == 32 ? 23 : 52, bias = w == 32 ? 127 : 1023;
        u64 sign = 1ull << (w - 1), normal = 1ull << frac, inf = sign - normal;
        u64 samples[384] = {0, 1, normal - 1, normal, inf - 1, inf, inf + 1, inf + normal / 2 + 1};
        unsigned n = 8;
        for (unsigned j = 0; j <= 65; ++j) {
            u64 base = (u64)(bias - 1 + j) << frac;
            for (unsigned delta = 0; delta < 3; ++delta) {
                samples[n++] = base - 1 + delta;
                if (j && j <= frac) samples[n++] = base + (normal >> j) - 1 + delta;
            }
        }
        for (unsigned mode = 0; mode < 64; ++mode) {
            c.fpcr = ref.fpcr = ((mode & 31) << 22) | ((mode >> 5) << 19);
            for (unsigned j = 0; j < n * 2; ++j) {
                V128 want = {0};
                u64 result = 0;
                c.fpsr = ref.fpsr = 0x08000000;
                c.x[0] = ~0ull;
                memset(&c.v[0], 0xa5, sizeof(V128));
                for (unsigned i = 0; i < cases[k].lanes; ++i) {
                    u64 x = i ? (u64)(bias - 1) << frac : samples[j / 2] | (j & 1 ? sign : 0);
                    put(&c.v[1], w, i, x);
                    result = op <= CURRENT ? snx_fp_round(&ref, x, w, op == CURRENT ? mode & 3 : 4, 0)
                                           : snx_fp_to_int(&ref, x, w, gpr ? gpr : w, op == UNSIGNED_INT, 0, 4);
                    if (!gpr) put(&want, w, i, result);
                }
                CHECK(s.steps[k](&c) == 4);
                if ((gpr ? c.x[0] != result : memcmp(&c.v[0], &want, sizeof(want))) || c.fpsr != ref.fpsr) {
                    fprintf(stderr, "%08x mode %u sample %u flags %x vs %x\n", cases[k].word, mode, j,
                            c.fpsr, ref.fpsr);
                    return 1;
                }
            }
        }
    }
    llvm_steps_end(&s);
    return 0;
}

int main(void) {
    CHECK(!rounding_edges());
    CHECK(!binary_edges());
    CHECK(!half_conversions(0));
    CHECK(!half_conversions(1));
    LlvmSteps s;
    CPU c = {0}, ref = {0};
    RtAPI rt = {0};
    char error[1024];
    CHECK(!llvm_steps_begin(&s, 1, 0, error, sizeof(error)));
    for (unsigned i = 0; i < sizeof(words) / sizeof(*words); ++i) llvm_steps_add(&s, words[i], 0, 0);
    CHECK(LLVMGetNamedGlobal(s.ir->mod, "snx_rsqrte8") && LLVMGetNamedGlobal(s.ir->mod, "snx_recpe8"));
    CHECK(!LLVMGetNamedFunction(s.ir->mod, "snx_mrs"));
    LLVMValueRef clock_fn = LLVMGetNamedFunction(s.ir->mod, "snx_ticks");
    CHECK(clock_fn && LLVMGetStringAttributeAtIndex(clock_fn, LLVMAttributeFunctionIndex, "snx-noregs", 10));
    if (llvm_steps_load(&s, error, sizeof(error))) {
        fprintf(stderr, "%s\n", error);
        return 1;
    }
    count = 1ull << 48;
    for (unsigned k = 20; k < 22; ++k) {
        c.rt = NULL;
        c.x[0] = 123;
        CHECK(s.steps[k](&c) == 4 && !c.x[0]);
        c.rt = &rt;
        rt.ticks = NULL;
        CHECK(s.steps[k](&c) == 4 && !c.x[0]);
        rt.ticks = ticks;
        u64 before = count;
        CHECK(s.steps[k](&c) == 4 && c.x[0] == before + 1 && count == before + 1);
    }
    for (unsigned mode = 0; mode < 64; ++mode) {
        c.fpcr = ref.fpcr = ((mode & 31) << 22) | ((mode >> 5) << 19); /* rounding, FZ, DN, AHP, FZ16 */
        CHECK(!estimates(s.steps, &c, &ref));
        CHECK(!edges(s.steps, &c, &ref));
        CHECK(!fused(s.steps, &c, &ref));
    }
    llvm_steps_end(&s);
    return 0;
}

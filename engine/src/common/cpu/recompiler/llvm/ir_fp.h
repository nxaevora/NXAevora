/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* What ir_fpu.c (scalar) and ir_vec_fp.c (AdvSIMD) share of the floating-point emitters: FPCR and FPSR in the CPU
   structure, i1 logic, the host's FP features the fast paths need, and a few IR pieces that work on scalars and
   vectors alike. Internal to those two files. */
#ifndef SNX_RECOMPILER_LLVM_IR_FP_H
#define SNX_RECOMPILER_LLVM_IR_FP_H

#include "common/cpu/recompiler/llvm/ir_vec.h"
#include "common/cpu/aarch64/cpu.h"
#include <stddef.h>

#define FPCR_RMODE (3u << 22)
#define FPCR_FZ    (1u << 24)
#define FPSR_IXC   0x10u

static inline unsigned esz_of(unsigned width) { return width == 16 ? 1 : width == 32 ? 2 : 3; }

static inline LLVMValueRef fpcr(SnxIr* ir) { return ir_cpu_load(ir, ir->t_i32, offsetof(CPU, fpcr)); }
static inline LLVMValueRef fpsr(SnxIr* ir) { return ir_cpu_load(ir, ir->t_i32, offsetof(CPU, fpsr)); }
/* FPCR.RMode as the helpers' rounding mode (0-3) */
static inline LLVMValueRef fpcr_rmode(SnxIr* ir) {
    return LLVMBuildAnd(ir->b, LLVMBuildLShr(ir->b, fpcr(ir), ir_i32(ir, 22), ""), ir_i32(ir, 3), "");
}
/* i1: none of the FPCR bits of mask is set */
static inline LLVMValueRef fpcr_clear(SnxIr* ir, SnxU32 mask) {
    return LLVMBuildICmp(ir->b, LLVMIntEQ, LLVMBuildAnd(ir->b, fpcr(ir), ir_i32(ir, mask), ""), ir_i32(ir, 0), "");
}
static inline LLVMValueRef ixc_set(SnxIr* ir) {
    return LLVMBuildICmp(ir->b, LLVMIntNE, LLVMBuildAnd(ir->b, fpsr(ir), ir_i32(ir, FPSR_IXC), ""), ir_i32(ir, 0),
                         "");
}
static inline LLVMValueRef both(SnxIr* ir, LLVMValueRef a, LLVMValueRef b) { return LLVMBuildAnd(ir->b, a, b, ""); }
static inline LLVMValueRef either(SnxIr* ir, LLVMValueRef a, LLVMValueRef b) { return LLVMBuildOr(ir->b, a, b, ""); }

static inline int host_native(SnxIr* ir) { return ir->features->x86 || ir->features->aarch64; }
static inline int host_fma(SnxIr* ir) { return (ir->features->x86 && ir->features->fma) || ir->features->aarch64; }
/* roundss/roundsd (SSE4.1) or FRINT*: the rounding intrinsics never become libm calls */
static inline int host_round(SnxIr* ir) {
    return (ir->features->x86 && ir->features->sse42) || ir->features->aarch64;
}

/* Scalar FCVT and four-lane FCVTL/FCVTN. A conversion ignores FZ16. AHP
   changes only the top half exponent, which both guards leave to the helper. */
static inline LLVMValueRef f16c_convert(SnxIr* ir, LLVMValueRef bits, unsigned from,
                                        LLVMValueRef* ok, LLVMValueRef* inexact) {
    LLVMBuilderRef b = ir->b;
    int vector = LLVMGetTypeKind(LLVMTypeOf(bits)) == LLVMVectorTypeKind;
    LLVMTypeRef single = LLVMFloatTypeInContext(ir->ctx);
    if (from == 16) {
        LLVMTypeRef half = LLVMHalfTypeInContext(ir->ctx);
        LLVMValueRef mag = LLVMBuildAnd(b, bits, ir_vec_like(ir, bits, 0x7fff), "");
        LLVMValueRef finite = LLVMBuildICmp(b, LLVMIntULT, mag, ir_vec_like(ir, bits, 0x7c00), "");
        *ok = vector ? ir_vec_all(ir, finite) : finite;
        *inexact = NULL;
        LLVMValueRef h = LLVMBuildBitCast(b, bits, vector ? LLVMVectorType(half, 4) : half, "");
        LLVMValueRef f = LLVMBuildFPExt(b, h, vector ? LLVMVectorType(single, 4) : single, "");
        return LLVMBuildBitCast(b, f, vector ? LLVMVectorType(ir->t_i32, 4) : ir->t_i32, "");
    }

    /* Zero or 2^-14 through 65504. Test before rounding for tininess. In this
       range only the low 13 significand bits can be lost. */
    LLVMValueRef zero = LLVMConstNull(LLVMTypeOf(bits));
    LLVMValueRef mag = LLVMBuildAnd(b, bits, ir_vec_like(ir, bits, 0x7fffffff), "");
    LLVMValueRef offset = LLVMBuildSub(b, mag, ir_vec_like(ir, bits, 0x38800000), "");
    LLVMValueRef normal = LLVMBuildICmp(b, LLVMIntULE, offset, ir_vec_like(ir, bits, 0x477fe000 - 0x38800000), "");
    LLVMValueRef safe = either(ir, normal, LLVMBuildICmp(b, LLVMIntEQ, mag, zero, ""));
    LLVMValueRef lost = LLVMBuildAnd(b, bits, ir_vec_like(ir, bits, 0x1fff), "");
    LLVMValueRef changed = LLVMBuildICmp(b, LLVMIntNE, lost, zero, "");
    *ok = both(ir, fpcr_clear(ir, FPCR_RMODE), vector ? ir_vec_all(ir, safe) : safe);
    *inexact = vector ? ir_vec_any(ir, changed) : changed;

    /* fptrunc uses MXCSR. Request nearest-even explicitly with immediate 0. */
    LLVMValueRef input = vector ? bits : LLVMBuildInsertElement(b, LLVMConstNull(LLVMVectorType(ir->t_i32, 4)),
                                                               bits, ir_i32(ir, 0), "");
    LLVMValueRef args[] = {LLVMBuildBitCast(b, input, LLVMVectorType(single, 4), ""), ir_i32(ir, 0)};
    LLVMValueRef packed = ir_intrinsic(ir, "llvm.x86.vcvtps2ph.128", NULL, args, 2);
    static const unsigned low[] = {0, 1, 2, 3};
    return vector ? ir_vec_shuffle(ir, packed, packed, low, 4) : LLVMBuildExtractElement(b, packed, ir_i32(ir, 0), "");
}

/* an encoding (or a vector of them) as the helpers' u64 operand */
static inline LLVMValueRef u64_of(SnxIr* ir, LLVMValueRef bits) { return ir_cast(ir, bits, ir->t_i64, 0); }
static inline SnxU64 sign_mask(unsigned width) { return (SnxU64)1 << (width - 1); }

/* A product near an addend >= 2^(emin+f+2) has at most 2f+2 significant bits,
   so its lowest bit is at least one subnormal step. Near the smallest normal
   we require f+2 trailing zeros in the product instead. In either case a
   nonzero residual cannot round to zero and lose the underflow flag. */
static inline LLVMValueRef fma_cancel(SnxIr* ir, unsigned width, LLVMValueRef magnitude,
                                      LLVMValueRef n, LLVMValueRef m) {
    LLVMBuilderRef b = ir->b;
    unsigned f = width == 32 ? 23 : 52;
    SnxU64 normal = (SnxU64)1 << f;
    LLVMValueRef unit = ir_vec_like(ir, n, normal), floor = ir_vec_like(ir, n, normal * (f + 3));
    LLVMValueRef mask = ir_vec_like(ir, n, (1u << ((f + 3) / 2)) - 1);
    LLVMValueRef bits = LLVMBuildAnd(b, LLVMBuildOr(b, n, m, ""), mask, "");
    return either(ir, LLVMBuildICmp(b, LLVMIntUGE, magnitude, floor, ""),
                  both(ir, LLVMBuildICmp(b, LLVMIntUGE, magnitude, unit, ""),
                       LLVMBuildICmp(b, LLVMIntEQ, bits, LLVMConstNull(LLVMTypeOf(bits)), "")));
}

static inline LLVMValueRef fma3(SnxIr* ir, LLVMValueRef a, LLVMValueRef b, LLVMValueRef c) {
    LLVMValueRef args[3] = {a, b, c};
    return ir_intrinsic(ir, "llvm.fma", LLVMTypeOf(a), args, 3);
}
static inline LLVMValueRef float_ne(SnxIr* ir, LLVMValueRef a, LLVMValueRef b) {
    return LLVMBuildFCmp(ir->b, LLVMRealUNE, a, b, "");
}

#endif

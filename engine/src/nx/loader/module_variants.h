/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The AOT module's variant table: what a profile run compiled and the runtime-patched functions the build compiled
   from the shared patch table, linked into the module and described for the runtime. The runtime reads it through
   snx_variants(); it never compiles or links code. */
#ifndef SNX_NX_MODULE_VARIANTS_H
#define SNX_NX_MODULE_VARIANTS_H

#include "common/cpu/recompiler/llvm/jit_cache.h"
#include "nx/loader/module_ir.h"
#include "nx/loader/patch_variants.h"

/* One function in the variant table: its metadata and the linked object's global table of GuestFn (table, slot 0;
   the profile cache's records name a table with one slot per function). */
typedef struct {
    const char* table;
    SnxU64 start;
    size_t leader_count;
    const SnxU64* leaders;
    size_t run_count;
    const SnxVariantRun* runs;
    SnxU64 h1, h2;
} SnxModuleVariant;

/* One patched function variant compiled by patch_variants.c, with its object's data to link. */
typedef struct {
    char table[40];
    SnxU64 start;
    SnxU64* leaders;
    size_t leader_count;
    SnxVariantRun* runs;
    size_t run_count;
    SnxU64 h1, h2;
} SnxPatchCompiled;

typedef struct {
    SnxPatchCompiled* variants;
    size_t count;
    unsigned char** objects;
    size_t* object_sizes;
} SnxPatchBuild;

/* Compiles one object per patched function variant from patched copies of the main module (which must be the
   supported build). 0 on success, with build possibly empty when the program has no supported main module. */
int snx_patch_variants_compile(const SnxProgram* loaded, const SnxCodegenOptions* options, const SnxCodegen* original,
                               char opt, const struct SnxIrTuning* tuning, SnxPatchBuild* build, char* error,
                               size_t error_size);
void snx_patch_variants_free(SnxPatchBuild* build);

/* Adds the variant table and snx_variants() to the descriptor IR: built-in patched variants and the profile
   cache's functions, deduplicated by (start, h1, h2). *count is the number of functions (0 when there are none). 0,
   or -1 with the reason in error. */
int snx_module_variants_emit(SnxIr* ir, const SnxJitCache* cache, const SnxModuleVariant* patched,
                             size_t patched_count, size_t* count, char* error, size_t error_size);

#endif

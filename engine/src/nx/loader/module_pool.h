/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The code units module_llvm.c and module_arm.c compile in parallel: each backend's chunks of functions or blocks, one
   object each, compiled by a pool of threads that takes the next unit until there are none or one fails. C11 and the
   LLVM-C headers, as module_llvm.c: not for the C99 driver */
#ifndef SNX_NX_MODULE_POOL_H
#define SNX_NX_MODULE_POOL_H

#include "common/cpu/recompiler/llvm/ir.h"
#include <stddef.h>

typedef struct {
    size_t first, last; /* the backend's: functions (module_llvm.c) or blocks (module_arm.c) */
    unsigned char* object;
    size_t size;
    int reused; /* the object came from the unit cache */
} SnxModuleUnit;

typedef struct {
    SnxModuleUnit* units;
    size_t count;
    unsigned jobs; /* the most threads, the caller's among them */
    int abortable; /* stop at snx_abort_requested, with the units compiled so far in the error */
    void* context; /* the backend's, for compile and label */
    /* unit index into units[index].object (0), or the reason into error; from any thread */
    int (*compile)(void* context, size_t index, char* error, size_t error_size);
    /* the progress line's label of a unit compiled (snx_format'd), NULL for no line */
    char* (*label)(void* context, size_t index);
} SnxUnitPool;

/* compiles every unit; 0, or nonzero with the first failure's reason in error */
int snx_unit_pool_run(const SnxUnitPool* pool, char* error, size_t error_size);

/* the IR as dir/name.ll (SnxLlvmBuild.keep_ir) */
int snx_module_save_ir(SnxIr* ir, const char* dir, const char* name);

/* the file name in path, after its last '/' or '\\' (snx_link's module name) */
const char* snx_module_base_name(const char* path);

#endif

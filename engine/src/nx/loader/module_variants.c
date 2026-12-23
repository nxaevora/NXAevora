/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "nx/loader/module_variants.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static LLVMValueRef global(SnxIr* ir, LLVMTypeRef type, const char* name, LLVMValueRef value, int constant) {
    LLVMValueRef g = LLVMAddGlobal(ir->mod, type, name);
    LLVMSetLinkage(g, LLVMInternalLinkage);
    LLVMSetInitializer(g, value ? value : LLVMConstNull(type));
    LLVMSetGlobalConstant(g, constant);
    return g;
}

static LLVMValueRef const_array(SnxIr* ir, LLVMTypeRef element, LLVMValueRef* values, size_t count) {
    return global(ir, LLVMArrayType(element, (unsigned)count), "", LLVMConstArray(element, values, (unsigned)count), 1);
}

typedef struct {
    LLVMValueRef global;
    LLVMTypeRef type;
    size_t slot;
    SnxU64 start;
    size_t leader_count;
    const SnxU64* leaders;
    size_t run_count;
    const SnxVariantRun* runs;
    SnxU64 h1, h2;
} VariantItem;

typedef struct {
    const char* name;
    LLVMValueRef global;
    LLVMTypeRef type;
} VariantTable;

typedef struct {
    VariantItem* items;
    size_t count, capacity;
    VariantTable* tables;
    size_t table_count, table_capacity;
    size_t* hash;
    size_t hash_capacity;
} VariantList;

static size_t variant_slot(SnxU64 start, SnxU64 h1, SnxU64 h2, size_t capacity) {
    SnxU64 v = start * (SnxU64)0x9E3779B97F4A7C15ULL;
    v ^= h1;
    v *= (SnxU64)0xC2B2AE3D27D4EB4FULL;
    v ^= h2 + (v << 6) + (v >> 2);
    v ^= v >> 29;
    v *= (SnxU64)0xBF58476D1CE4E5B9ULL;
    v ^= v >> 32;
    return (size_t)v & (capacity - 1);
}

static LLVMValueRef variant_table(SnxIr* ir, VariantList* list, const char* name, size_t count, char* error,
                                  size_t error_size) {
    for (size_t i = 0; i < list->table_count; ++i)
        if (!strcmp(list->tables[i].name, name)) return list->tables[i].global;
    if (list->table_count == list->table_capacity) {
        size_t capacity = list->table_capacity ? list->table_capacity * 2 : 8;
        VariantTable* grown = (VariantTable*)realloc(list->tables, capacity * sizeof(*grown));
        if (!grown) {
            snprintf(error, error_size, "out of memory");
            return NULL;
        }
        list->tables = grown;
        list->table_capacity = capacity;
    }
    VariantTable* table = &list->tables[list->table_count];
    table->name = name;
    table->type = LLVMArrayType(ir->t_ptr, (unsigned)count);
    table->global = LLVMAddGlobal(ir->mod, table->type, name);
    LLVMSetGlobalConstant(table->global, 1);
    LLVMSetVisibility(table->global, LLVMHiddenVisibility);
    list->table_count++;
    return table->global;
}

static int variant_add(VariantList* list, const VariantItem* item, char* error, size_t error_size) {
    if (!list->hash_capacity) {
        list->hash_capacity = 64;
        list->hash = (size_t*)calloc(list->hash_capacity, sizeof(*list->hash));
        if (!list->hash) {
            snprintf(error, error_size, "out of memory");
            return -1;
        }
    }
    if ((list->count + 1) * 2 > list->hash_capacity) {
        size_t capacity = list->hash_capacity * 2;
        size_t* grown = (size_t*)calloc(capacity, sizeof(*grown));
        if (!grown) {
            snprintf(error, error_size, "out of memory");
            return -1;
        }
        for (size_t i = 0; i < list->count; ++i) {
            const VariantItem* at = &list->items[i];
            size_t slot = variant_slot(at->start, at->h1, at->h2, capacity);
            while (grown[slot]) slot = (slot + 1) & (capacity - 1);
            grown[slot] = i + 1;
        }
        free(list->hash);
        list->hash = grown;
        list->hash_capacity = capacity;
    }
    size_t slot = variant_slot(item->start, item->h1, item->h2, list->hash_capacity);
    while (list->hash[slot]) {
        const VariantItem* present = &list->items[list->hash[slot] - 1];
        if (present->start == item->start && present->h1 == item->h1 && present->h2 == item->h2) return 0;
        slot = (slot + 1) & (list->hash_capacity - 1);
    }
    if (list->count == list->capacity) {
        size_t capacity = list->capacity ? list->capacity * 2 : 16;
        VariantItem* grown = (VariantItem*)realloc(list->items, capacity * sizeof(*grown));
        if (!grown) {
            snprintf(error, error_size, "out of memory");
            return -1;
        }
        list->items = grown;
        list->capacity = capacity;
    }
    list->items[list->count] = *item;
    list->hash[slot] = list->count + 1;
    list->count++;
    return 0;
}

int snx_module_variants_emit(SnxIr* ir, const SnxJitCache* cache, const SnxModuleVariant* patched,
                             size_t patched_count, size_t* count, char* error, size_t error_size) {
    LLVMTypeRef run_type, function_type, variants_type;
    LLVMValueRef *functions = NULL, variants_array, variants_global, fn, slot;
    LLVMValueRef fields[8], run_fields[2], variants_fields[3], indices[2], args[2];
    VariantList list;
    size_t i, j;
    char name[64];
    if (!ir || !count || (patched_count && !patched)) {
        snprintf(error, error_size, "no IR or variant list");
        return -1;
    }
    *count = 0;
    memset(&list, 0, sizeof(list));
    /* the built-in patched variants come first: they carry every leader of the unpatched AOT function */
    for (i = 0; i < patched_count; ++i) {
        const SnxModuleVariant* function = &patched[i];
        LLVMValueRef table = variant_table(ir, &list, function->table, 1, error, error_size);
        if (!table) goto fail;
        VariantItem item = {0};
        item.global = table;
        item.type = LLVMArrayType(ir->t_ptr, 1);
        item.slot = 0;
        item.start = function->start;
        item.leader_count = function->leader_count;
        item.leaders = function->leaders;
        item.run_count = function->run_count;
        item.runs = function->runs;
        item.h1 = function->h1;
        item.h2 = function->h2;
        if (variant_add(&list, &item, error, error_size)) goto fail;
    }
    if (cache) {
        for (i = 0; i < snx_jit_cache_count(cache); ++i) {
            const SnxJitCacheRecord* record = snx_jit_cache_record(cache, i);
            if (!record || !record->function_count) continue;
            LLVMValueRef table = variant_table(ir, &list, record->name, record->function_count, error, error_size);
            if (!table) goto fail;
            for (j = 0; j < record->function_count; ++j) {
                const SnxJitCacheFunction* function = &record->functions[j];
                VariantItem item = {0};
                item.global = table;
                item.type = LLVMArrayType(ir->t_ptr, (unsigned)record->function_count);
                item.slot = j;
                item.start = function->start;
                item.leader_count = function->leader_count;
                item.leaders = function->leaders;
                item.run_count = function->run_count;
                item.runs = function->runs;
                item.h1 = function->h1;
                item.h2 = function->h2;
                if (variant_add(&list, &item, error, error_size)) goto fail;
            }
        }
    }
    if (!list.count) {
        free(list.items);
        free(list.tables);
        free(list.hash);
        return 0;
    }
    if (list.count > 0xFFFFFFFFu) {
        snprintf(error, error_size, "the variant table is too large");
        goto fail;
    }
    run_type = LLVMStructTypeInContext(ir->ctx, (LLVMTypeRef[]){ir->t_i64, ir->t_i32}, 2, 0);
    function_type = LLVMStructTypeInContext(
        ir->ctx, (LLVMTypeRef[]){ir->t_i64, ir->t_i32, ir->t_ptr, ir->t_i32, ir->t_ptr, ir->t_i64, ir->t_i64, ir->t_ptr},
        8, 0);
    variants_type = LLVMStructTypeInContext(ir->ctx, (LLVMTypeRef[]){ir->t_i32, ir->t_i32, ir->t_ptr}, 3, 0);
    functions = (LLVMValueRef*)malloc(list.count * sizeof(*functions));
    if (!functions) {
        snprintf(error, error_size, "out of memory");
        goto fail;
    }
    for (i = 0; i < list.count; ++i) {
        const VariantItem* item = &list.items[i];
        LLVMValueRef leaders = LLVMConstNull(ir->t_ptr), runs = LLVMConstNull(ir->t_ptr), wrapper;
        LLVMValueRef* values = NULL;
        if (item->leader_count) {
            values = (LLVMValueRef*)malloc(item->leader_count * sizeof(*values));
            if (!values) goto oom;
            for (size_t k = 0; k < item->leader_count; ++k) values[k] = ir_i64(ir, item->leaders[k]);
            leaders = const_array(ir, ir->t_i64, values, item->leader_count);
            free(values);
            values = NULL;
        }
        if (item->run_count) {
            values = (LLVMValueRef*)malloc(item->run_count * sizeof(*values));
            if (!values) goto oom;
            for (size_t k = 0; k < item->run_count; ++k) {
                run_fields[0] = ir_i64(ir, item->runs[k].address);
                run_fields[1] = ir_i32(ir, item->runs[k].words);
                values[k] = LLVMConstNamedStruct(run_type, run_fields, 2);
            }
            runs = const_array(ir, run_type, values, item->run_count);
            free(values);
            values = NULL;
        }
        snprintf(name, sizeof(name), "snx_variant_%lu", (unsigned long)i);
        wrapper = LLVMAddFunction(ir->mod, name, ir->t_guest);
        LLVMSetLinkage(wrapper, LLVMInternalLinkage);
        LLVMPositionBuilderAtEnd(ir->b, LLVMAppendBasicBlockInContext(ir->ctx, wrapper, "entry"));
        indices[0] = ir_i64(ir, 0);
        indices[1] = ir_i64(ir, item->slot);
        slot = LLVMConstInBoundsGEP2(item->type, item->global, indices, 2);
        fn = LLVMBuildLoad2(ir->b, ir->t_ptr, slot, "");
        args[0] = LLVMGetParam(wrapper, 0);
        args[1] = LLVMGetParam(wrapper, 1);
        fn = LLVMBuildCall2(ir->b, ir->t_guest, fn, args, 2, "");
        LLVMSetTailCallKind(fn, LLVMTailCallKindTail);
        LLVMBuildRetVoid(ir->b);
        fields[0] = ir_i64(ir, item->start);
        fields[1] = ir_i32(ir, (SnxU32)item->leader_count);
        fields[2] = leaders;
        fields[3] = ir_i32(ir, (SnxU32)item->run_count);
        fields[4] = runs;
        fields[5] = ir_i64(ir, item->h1);
        fields[6] = ir_i64(ir, item->h2);
        fields[7] = LLVMConstPointerCast(wrapper, ir->t_ptr);
        functions[i] = LLVMConstNamedStruct(function_type, fields, 8);
    }
    variants_array = const_array(ir, function_type, functions, list.count);
    variants_fields[0] = ir_i32(ir, SNX_VARIANTS_VERSION);
    variants_fields[1] = ir_i32(ir, (SnxU32)list.count);
    variants_fields[2] = variants_array;
    variants_global = global(ir, variants_type, "", LLVMConstNamedStruct(variants_type, variants_fields, 3), 1);
    free(functions);
    functions = NULL;
    fn = LLVMAddFunction(ir->mod, "snx_variants", LLVMFunctionType(ir->t_ptr, NULL, 0, 0));
    if (ir->windows) LLVMSetDLLStorageClass(fn, LLVMDLLExportStorageClass);
    ir->fn = fn;
    LLVMPositionBuilderAtEnd(ir->b, LLVMAppendBasicBlockInContext(ir->ctx, fn, "entry"));
    LLVMBuildRet(ir->b, variants_global);
    *count = list.count;
    free(list.items);
    free(list.tables);
    free(list.hash);
    return 0;
oom:
    snprintf(error, error_size, "out of memory");
fail:
    free(functions);
    free(list.items);
    free(list.tables);
    free(list.hash);
    return -1;
}

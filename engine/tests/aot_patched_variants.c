/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The AOT build emits a variant of every runtime-patched timing function from the shared patch table. The module
   loads, its snx_variants hashes match the patched guest bytes (as the runtime's variant_resolve checks them), every
   leader of the unpatched AOT function is a variant leader, and a patched function runs with the JIT absent. */
#include "common/cpu/aarch64/cpu.h"
#include "common/cpu/recompiler/codegen.h"
#include "common/cpu/recompiler/llvm/jit_cache.h"
#include "common/cpu/recompiler/variants.h"
#include "common/utilities/bits.h"
#include "common/utilities/endian.h"
#include "nx/loader/codegen_view.h"
#include "nx/loader/loader.h"
#include "nx/loader/module.h"
#include "nx/loader/module_abi.h"
#include "nx/loader/module_llvm.h"
#include "nx/loader/patch_variants.h"
#include "nx/loader/module_variants.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#define MEM_SIZE 0x6103000u /* covers the code and the pinned frame-step cell page at main+0x6100000 */
#define NOP      0xd503201fu
#define RET      0xd65f03c0u

static int failures;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) {                                                                                                    \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                                                    \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

static const struct {
    SnxU32 owner, size, head;
} functions[] = {
    {0x19843a0, 0xb18, 0xd102c3ff}, {0x1a08560, 0x4bb0, 0xd103c3ff}, {0x1a0d9dc, 0x11c, 0xd10203ff},
    {0x1a0e0ec, 0x118c, 0xa9ba6ffc}, {0x1a14f80, 0xc54, 0xd10283ff}, {0x1a173b0, 0x22a4, 0xfc180fea},
    {0x1d91df4, 0x6478, 0x6db63bef}, {0x1dc32c0, 0x26c0, 0x6db63bef}, {0x2537b28, 0x7964, 0xfc190fe8},
    {0x2549fa0, 0xef4, 0xd10303ff}, {0x25540e8, 0x2c38, 0x6db63bef},
};
#define FUNCTION_COUNT (sizeof functions / sizeof functions[0])
/* every synthetic function branches conditionally to its own +0x40: an interior leader of the AOT function */
#define LEADER_AT 0x40u
/* a direct BL in the capped-fall function to the movement function: the patched variant must call its AOT wrapper */
#define DIRECT_CALL_OWNER  0x19843a0u
#define DIRECT_CALL_AT     0x104u
#define DIRECT_CALL_TARGET 0x1a08560u
#define DIRECT_CALL_WORD   0x9402102fu /* BL 0x1a08560 from 0x19843a0 + 0x104 */

typedef struct {
    SnxU64 base;
    unsigned char* image;
    size_t size;
} Image;

static int image_read(void* user, SnxU64 address, SnxU32* word) {
    const Image* image = (const Image*)user;
    if (address < image->base) return -1;
    const SnxU64 offset = address - image->base;
    if (offset > image->size || image->size - offset < 4) return -1;
    *word = snx_ld_le32(image->image + (size_t)offset);
    return 0;
}

static void image_write(void* user, SnxU64 address, SnxU32 word) {
    Image* image = (Image*)user;
    if (address < image->base) return;
    const SnxU64 offset = address - image->base;
    if (offset > image->size || image->size - offset < 4) return;
    snx_st_le32(image->image + (size_t)offset, word);
}

static int has_leader(const SnxVariantFunction* function, SnxU64 address) {
    for (size_t i = 0; i < function->leader_count; ++i)
        if (function->leaders[i] == address) return 1;
    return 0;
}

static int runs_cover(const SnxVariantFunction* function, SnxU64 address) {
    for (size_t i = 0; i < function->run_count; ++i) {
        const SnxVariantRun* run = &function->runs[i];
        if (address >= run->address && address - run->address < (SnxU64)run->words * 4) return 1;
    }
    return 0;
}

static void* open_module(const char* path) {
#ifdef _WIN32
    return (void*)LoadLibraryA(path);
#else
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
}

static void* symbol(void* module, const char* name) {
#ifdef _WIN32
    return (void*)GetProcAddress((HMODULE)module, name);
#else
    return dlsym(module, name);
#endif
}

static void close_module(void* module) {
#ifdef _WIN32
    FreeLibrary((HMODULE)module);
#else
    dlclose(module);
#endif
}

/* the metadata body of one record with one function: no object */
static size_t dedup_body(unsigned char* body, const char* name, SnxU64 start, SnxU64 h1, SnxU64 h2) {
    size_t at = 0, name_length = strlen(name);
    snx_st_le16(body + at, (uint16_t)name_length);
    at += 2;
    memcpy(body + at, name, name_length);
    at += name_length;
    snx_st_le32(body + at, 1); /* one function */
    at += 4;
    snx_st_le64(body + at, start);
    at += 8;
    snx_st_le32(body + at, 1); /* one leader: start */
    at += 4;
    snx_st_le64(body + at, start);
    at += 8;
    snx_st_le32(body + at, 1); /* one run: start, one word */
    at += 4;
    snx_st_le64(body + at, start);
    at += 8;
    snx_st_le32(body + at, 1);
    at += 4;
    snx_st_le64(body + at, h1);
    at += 8;
    snx_st_le64(body + at, h2);
    at += 8;
    snx_st_le64(body + at, 0); /* object size */
    at += 8;
    return at;
}

static int write_dedup_record(FILE* f, const char* name, SnxU64 start, SnxU64 h1, SnxU64 h2) {
    unsigned char body[512], header[12], hash[8];
    if (strlen(name) >= 64) return -1;
    size_t at = dedup_body(body, name, start, h1, h2);
    snx_st_le32(header, SNX_JIT_RECORD_MAGIC);
    snx_st_le64(header + 4, (SnxU64)at);
    snx_st_le64(hash, snx_fnv1a(SNX_FNV_BASIS, body, at));
    if (fwrite(header, 1, 12, f) != 12 || fwrite(body, 1, at, f) != at || fwrite(hash, 1, 8, f) != 8)
        return -1;
    return 0;
}

/* a cache file with two records of one function each: their metadata only, no object */
static int write_dedup_cache(const char* path, const char* key, const char* name, SnxU64 start, SnxU64 h1, SnxU64 h2,
                             const char* extra_name, SnxU64 extra_start, SnxU64 extra_h1, SnxU64 extra_h2) {
    unsigned char length[4];
    size_t key_length = strlen(key);
    if (!key_length) return -1;
    FILE* f = fopen(path, "wb");
    if (!f) return -1;
    snx_st_le32(length, (SnxU32)key_length);
    int ok = fwrite(SNX_JIT_CACHE_MAGIC, 1, 8, f) == 8 && fwrite(length, 1, 4, f) == 4 &&
             fwrite(key, 1, key_length, f) == key_length;
    if (ok) ok = write_dedup_record(f, name, start, h1, h2) == 0;
    if (ok) ok = write_dedup_record(f, extra_name, extra_start, extra_h1, extra_h2) == 0;
    if (fclose(f)) ok = 0;
    if (!ok) remove(path);
    return ok ? 0 : -1;
}

static int occurrences(const char* text, const char* word) {
    int count = 0;
    size_t length = strlen(word);
    const char* at = text;
    while (length && (at = strstr(at, word)) != NULL) {
        count++;
        at += length;
    }
    return count;
}

static int bytes_contain(const unsigned char* data, size_t size, const char* word) {
    const size_t length = strlen(word);
    if (!length || length > size) return 0;
    for (size_t at = 0; at + length <= size; ++at)
        if (!memcmp(data + at, word, length)) return 1;
    return 0;
}

/* the emitted patched variant of the function with a direct BL calls the target through the AOT wrapper
   snx_aot_<target>, not through the indirect snx_lookup dispatch */
static void test_direct_bl(const SnxProgram* program, const SnxCodegenOptions* options, size_t expected) {
    char error[1024], symbol[40];
    SnxCodegen original;
    SnxPatchBuild patches;
    memset(&original, 0, sizeof(original));
    memset(&patches, 0, sizeof(patches));
    error[0] = 0;
    snprintf(symbol, sizeof(symbol), "snx_aot_%llx", (unsigned long long)(SNX_CODE_BASE + DIRECT_CALL_TARGET));
    if (snx_nx_codegen_analyze(&original, program, options->hints, options->hint_count, 1)) {
        CHECK(0);
        snx_codegen_free(&original);
        return;
    }
    original.direct_svc = 1;
    original.hook_direct_calls = options->hook_direct_calls;
    if (snx_patch_variants_compile(program, options, &original, '0', NULL, &patches, error, sizeof(error))) {
        if (error[0]) fprintf(stderr, "direct bl variants: %s\n", error);
        CHECK(0);
    } else {
        const SnxU64 owner_pc = SNX_CODE_BASE + DIRECT_CALL_OWNER;
        size_t checked = 0;
        CHECK(patches.count == expected);
        for (size_t i = 0; i < patches.count; ++i) {
            if (patches.variants[i].start != owner_pc) continue;
            checked++;
            CHECK(patches.objects[i] != NULL && patches.object_sizes[i] > 0);
            if (!patches.objects[i]) continue;
            CHECK(bytes_contain(patches.objects[i], patches.object_sizes[i], symbol));
            CHECK(!bytes_contain(patches.objects[i], patches.object_sizes[i], "snx_lookup"));
        }
        CHECK(checked != 0);
    }
    snx_patch_variants_free(&patches);
    snx_codegen_free(&original);
}

/* a profile cache with one record matching a built-in patched variant's (start, h1, h2) and one non-duplicate record:
   the built-in variant is kept, the duplicate cache function is skipped, and the non-duplicate cache function is emitted
   alongside the built-in variants */
static void test_dedup(const SnxVariants* variants, const char* path) {
    static const char* cache_name = "snx_test_dedup_cache";
    static const char* extra_name = "snx_test_extra_cache";
    const SnxU64 extra_start = SNX_CODE_BASE + 0x3000000UL, extra_h1 = 0x1111111111111111ULL,
                 extra_h2 = 0x2222222222222222ULL;
    char error[1024];
    char (*tables)[40];
    SnxModuleVariant* patched;
    SnxJitCache* cache;
    const SnxJitCacheRecord* record;
    SnxIr* ir;
    char* key;
    char* text;
    size_t emitted = 0;
    if (!variants || !variants->count) return;
    key = snx_jit_cache_key('0', 0, 1, 0);
    CHECK(key != NULL);
    if (!key) return;
    remove(path);
    CHECK(write_dedup_cache(path, key, cache_name, variants->functions[0].start, variants->functions[0].h1,
                            variants->functions[0].h2, extra_name, extra_start, extra_h1, extra_h2) == 0);
    cache = snx_jit_cache_open(path, key, error, sizeof(error));
    CHECK(cache != NULL);
    free(key);
    if (!cache) {
        remove(path);
        return;
    }
    CHECK(snx_jit_cache_count(cache) == 2);
    record = snx_jit_cache_record(cache, 0);
    CHECK(record != NULL && record->function_count == 1 && !strcmp(record->name, cache_name));
    if (record && record->function_count == 1) {
        const SnxJitCacheFunction* function = &record->functions[0];
        CHECK(function->start == variants->functions[0].start);
        CHECK(function->h1 == variants->functions[0].h1 && function->h2 == variants->functions[0].h2);
    }
    record = snx_jit_cache_record(cache, 1);
    CHECK(record != NULL && record->function_count == 1 && !strcmp(record->name, extra_name));
    if (record && record->function_count == 1) {
        const SnxJitCacheFunction* function = &record->functions[0];
        CHECK(function->start == extra_start);
        CHECK(function->h1 == extra_h1 && function->h2 == extra_h2);
    }
    patched = (SnxModuleVariant*)calloc(variants->count, sizeof(*patched));
    tables = (char(*)[40])calloc(variants->count, sizeof(*tables));
    CHECK(patched != NULL && tables != NULL);
    ir = patched && tables ? snx_ir_new("dedup-variants", '0', error, sizeof(error)) : NULL;
    CHECK(ir != NULL);
    if (ir && patched && tables) {
        for (size_t i = 0; i < variants->count; ++i) {
            const SnxVariantFunction* function = &variants->functions[i];
            snprintf(tables[i], sizeof(tables[i]), "snx_patch_variant_%lu", (unsigned long)i);
            patched[i].table = tables[i];
            patched[i].start = function->start;
            patched[i].leader_count = function->leader_count;
            patched[i].leaders = function->leaders;
            patched[i].run_count = function->run_count;
            patched[i].runs = function->runs;
            patched[i].h1 = function->h1;
            patched[i].h2 = function->h2;
        }
        error[0] = 0;
        CHECK(snx_module_variants_emit(ir, cache, patched, variants->count, &emitted, error, sizeof(error)) == 0);
        if (error[0]) fprintf(stderr, "dedup emit: %s\n", error);
        CHECK(emitted == variants->count + 1);
        text = snx_ir_text(ir);
        CHECK(text != NULL);
        if (text) {
            /* only the duplicate table's declaration: no variant wrapper uses it */
            CHECK(occurrences(text, "@snx_test_dedup_cache") == 1);
            /* the non-duplicate cache function is emitted alongside the built-in variants */
            CHECK(occurrences(text, "@snx_test_extra_cache") >= 2);
            /* the built-in variant table is declared and used by its wrapper */
            CHECK(occurrences(text, "@snx_patch_variant_0") >= 2);
            LLVMDisposeMessage(text);
        }
    }
    if (ir) snx_ir_free(ir);
    free(patched);
    free(tables);
    snx_jit_cache_close(cache);
    remove(path);
}

static void fill_function(unsigned char* memory, SnxU32 owner, SnxU32 size, SnxU32 head) {
    for (SnxU32 at = 0; at < size; at += 4) snx_st_le32(memory + owner + at, NOP);
    snx_st_le32(memory + owner, head);
    snx_st_le32(memory + owner + 4, 0x540001e0u); /* B.EQ +0x3c: conditional branch to owner+0x40 */
    snx_st_le32(memory + owner + size - 4, RET);
}

/* the field-waza function has an FDE, a BR jump table, a hinted target leader after the BR and a B tail call to
   the waza-object function (within 0x100000 bytes). Execution branches over them to the patch site at +0x34. */
#define FDE_OWNER      0x1dc32c0u
#define FDE_SIZE       0x26c0u
#define FDE_LEADER_AT  0x14u
#define FDE_JUMP_AT    0x2cu

static void fill_jump_table_function(unsigned char* memory) {
    fill_function(memory, FDE_OWNER, FDE_SIZE, 0x6db63befu);
    snx_st_le32(memory + FDE_OWNER + 0x08, 0x14000009u); /* B +0x24: FDE_JUMP_AT */
    snx_st_le32(memory + FDE_OWNER + 0x0c, 0xd61f0100u); /* BR X8 */
    snx_st_le32(memory + FDE_OWNER + 0x18, 0x17ff3ac7u); /* B 0x1d91df4 */
}

static void fill_guards(unsigned char* memory) {
    for (unsigned s = 0; s < SNX_PATCH_SITE_COUNT; ++s) {
        const SnxPatchSite* site = snx_patch_site((SnxPatchSiteId)s);
        if (!site) continue;
        for (unsigned k = 0; k < site->word_count; ++k)
            snx_st_le32(memory + site->owner + site->words[k].at, site->words[k].old_word);
    }
}

int main(void) {
#ifdef _WIN32
    static const char* output = "snx-test-aot-patched.dll";
#else
    static const char* output = "snx-test-aot-patched.so";
#endif
    static const char* dedup_cache = "snx-test-aot-patched-dedup.jitcache";
    remove(dedup_cache);
    unsigned char* memory = (unsigned char*)calloc(1, MEM_SIZE);
    unsigned char* patched = (unsigned char*)calloc(1, MEM_SIZE);
    CHECK(memory && patched);
    if (!memory || !patched) {
        free(memory);
        free(patched);
        return 1;
    }
    for (unsigned i = 0; i < FUNCTION_COUNT; ++i) {
        if (functions[i].owner == FDE_OWNER)
            fill_jump_table_function(memory);
        else
            fill_function(memory, functions[i].owner, functions[i].size, functions[i].head);
    }
    fill_guards(memory);
    snx_st_le32(memory + DIRECT_CALL_OWNER + DIRECT_CALL_AT, DIRECT_CALL_WORD);
    /* the pinned frame-step cell page exists in the guest memory the variants run against */
    for (SnxU32 at = 0; at < 0x40; at += 4) snx_st_le32(memory + SNX_PATCH_FRAME_STEP_OFFSET + at, 0);
    for (SnxU32 at = 0; at < 0x20; at += 4) snx_st_le32(memory + SNX_PATCH_WATER_STEP_OFFSET + at, 0);

    SnxU64* seeds = (SnxU64*)calloc(FUNCTION_COUNT, sizeof(*seeds));
    CHECK(seeds != NULL);
    if (!seeds) {
        free(memory);
        free(patched);
        return 1;
    }
    for (unsigned i = 0; i < FUNCTION_COUNT; ++i) seeds[i] = functions[i].owner;
    SnxFde fde = {FDE_OWNER, FDE_SIZE};
    SnxU64 hints[] = {SNX_CODE_BASE + FDE_OWNER + FDE_LEADER_AT};
    SnxModuleImage module_image;
    memset(&module_image, 0, sizeof(module_image));
    module_image.name = "main";
    module_image.base = SNX_CODE_BASE;
    module_image.size = MEM_SIZE;
    module_image.image = memory;
    module_image.image_size = MEM_SIZE;
    module_image.text_off = 0;
    module_image.text_size = MEM_SIZE;
    memcpy(module_image.build_id, snx_patch_main_build_id, sizeof module_image.build_id);
    module_image.functions = seeds;
    module_image.function_count = FUNCTION_COUNT;
    module_image.fde = &fde;
    module_image.fde_count = 1;
    SnxProgram program;
    memset(&program, 0, sizeof(program));
    program.modules = &module_image;
    program.module_count = 1;
    program.npdm.title_id = 0x0100000000000000ULL;
    program.npdm.stack = 0x100000;
    program.npdm.is64 = 1;

    SnxCodegenOptions options;
    memset(&options, 0, sizeof(options));
    options.title = "test";
    options.abi = SNX_ABI;
    options.quiet = 1;
    options.chunk_instrs = 1000000;
    options.hints = hints;
    options.hint_count = sizeof hints / sizeof hints[0];
    SnxLlvmBuild build;
    memset(&build, 0, sizeof(build));
    build.output = output;
    build.opt = '0';
    build.jobs = 1;
    build.quiet = 1;
    const int built = snx_build_module_llvm(&program, &options, &build);
    CHECK(built == 0);
    if (built) {
        remove(output);
        free(seeds);
        free(memory);
        free(patched);
        return 1;
    }

    char* absolute = snx_absolute(output);
    CHECK(absolute != NULL);
    void* handle = absolute ? open_module(absolute) : NULL;
    CHECK(handle != NULL);
    free(absolute);
    const SnxVariants* (*variants_fn)(void) = (const SnxVariants * (*)(void)) symbol(handle, "snx_variants");
    CHECK(variants_fn != NULL);
    const SnxVariants* variants = variants_fn ? variants_fn() : NULL;
    CHECK(variants != NULL);
    size_t table_count = 0;
    const SnxPatchVariant* table = snx_patch_variants(&table_count);
    test_direct_bl(&program, &options, table_count);
    if (variants) {
        CHECK(variants->version == SNX_VARIANTS_VERSION);
        if (variants->count != table_count)
            fprintf(stderr, "variants: %lu, table: %lu\n", (unsigned long)variants->count,
                    (unsigned long)table_count);
        CHECK(variants->count == table_count);
    }
    if (!handle || !variants || variants->count != table_count) {
        if (handle) close_module(handle);
        remove(output);
        free(seeds);
        free(memory);
        free(patched);
        return 1;
    }

    const SnxVariantFunction** matched = (const SnxVariantFunction**)calloc(table_count, sizeof(*matched));
    unsigned* matches = (unsigned*)calloc(variants->count ? variants->count : 1, sizeof(*matches));
    CHECK(matched && matches);
    Image patched_image = {SNX_CODE_BASE, patched, MEM_SIZE};
    for (size_t t = 0; t < table_count; ++t) {
        const SnxPatchVariant* variant = &table[t];
        CHECK(variant->site_count > 0);
        if (!variant->site_count) continue;
        const SnxPatchSite* first = snx_patch_site(variant->sites[0]);
        CHECK(first != NULL);
        if (!first) continue;
        const SnxU64 owner_pc = SNX_CODE_BASE + first->owner;
        memcpy(patched, memory, MEM_SIZE);
        int applied = 1;
        for (unsigned s = 0; s < variant->site_count && applied; ++s) {
            const SnxPatchSite* site = snx_patch_site(variant->sites[s]);
            CHECK(site != NULL && site->owner == first->owner && site->size == first->size);
            if (!site || snx_patch_site_apply(site, SNX_CODE_BASE, image_read, &patched_image, image_write,
                                             &patched_image))
                applied = 0;
        }
        CHECK(applied);
        if (!applied) continue;
        unsigned state_matches = 0;
        for (size_t v = 0; v < variants->count; ++v) {
            const SnxVariantFunction* function = &variants->functions[v];
            SnxU64 h1 = 0, h2 = 0;
            CHECK(snx_variant_hash(image_read, &patched_image, function->runs, function->run_count, &h1, &h2) == 0);
            if (h1 != function->h1 || h2 != function->h2) continue;
            state_matches++;
            matches[v]++;
            matched[t] = function;
            CHECK(function->start == owner_pc);
            CHECK(function->run_count > 0 && function->leader_count > 0);
            CHECK(function->h1 != 0 && function->h2 != 0);
            /* every leader of the unpatched AOT function: its head, the branch target at +0x40, the branch
               target at +0x104 for the capped-fall function, and the FDE/jump-table/tail-call leaders */
            const size_t want_leaders =
                first->owner == 0x19843a0 ? 4u : first->owner == FDE_OWNER ? 7u : 2u;
            CHECK(has_leader(function, owner_pc));
            CHECK(has_leader(function, owner_pc + LEADER_AT));
            CHECK(function->leader_count == want_leaders);
            if (first->owner == 0x19843a0) {
                CHECK(has_leader(function, owner_pc + 0x104));
                CHECK(has_leader(function, owner_pc + 0x108));
            }
            if (first->owner == FDE_OWNER) {
                CHECK(has_leader(function, owner_pc + FDE_LEADER_AT));
                CHECK(has_leader(function, owner_pc + FDE_JUMP_AT));
                CHECK(has_leader(function, owner_pc + 0x0c));
                CHECK(has_leader(function, owner_pc + 0x10));
                CHECK(has_leader(function, owner_pc + 0x1c));
            }
            /* every word the patch writes is in the hashed instructions and is the table's word */
            for (unsigned s = 0; s < variant->site_count; ++s) {
                const SnxPatchSite* site = snx_patch_site(variant->sites[s]);
                for (unsigned k = 0; site && k < site->word_count; ++k) {
                    const SnxU32 at = site->owner + site->words[k].at;
                    CHECK(runs_cover(function, SNX_CODE_BASE + at));
                    CHECK(snx_ld_le32(patched + at) ==
                          snx_patch_word_value(&site->words[k], owner_pc, SNX_CODE_BASE));
                }
            }
        }
        CHECK(state_matches == 1);
    }
    for (size_t v = 0; v < variants->count; ++v) CHECK(matches[v] == 1);

    /* a patched function runs without a JIT; its interior leader is an entry too */
    size_t field_index = SIZE_MAX;
    for (size_t t = 0; t < table_count; ++t)
        if (!strcmp(table[t].name, "arceus-field-waza")) field_index = t;
    CHECK(field_index != SIZE_MAX);
    if (field_index != SIZE_MAX && matched[field_index]) {
        const SnxVariantFunction* function = matched[field_index];
        CPU cpu;
        memset(&cpu, 0, sizeof(cpu));
        cpu.mem = memory;
        cpu.x[31] = 0x4000000; /* SP in the guest memory */
        cpu.x[30] = 0x12345678;
        cpu.x[0] = 0xabc;
        function->fn(&cpu, function->start);
        CHECK(cpu.pc == 0x12345678);
        CHECK(cpu.x[19] == 0xabc);
        memset(&cpu, 0, sizeof(cpu));
        cpu.mem = memory;
        cpu.x[31] = 0x4000000;
        cpu.x[30] = 0xabcdef;
        function->fn(&cpu, function->start + LEADER_AT);
        CHECK(cpu.pc == 0xabcdef);
    }

    test_dedup(variants, dedup_cache);

    free(matches);
    free(matched);
    close_module(handle);
    remove(output);
    free(seeds);
    free(memory);
    free(patched);
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("aot_patched_variants: ok");
    return 0;
}

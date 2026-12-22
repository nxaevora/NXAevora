/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The table of the host's NVN object records (gpu/nvn/nvn_objtab.c): records by guest address, replacement, removal with a
   new generation, growth past the first capacity, and the count of one kind. */
#include "nx/gpu/nvn/nvn_objtab.h"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            failures++;                                                      \
        }                                                                    \
    } while (0)

static void test_put_find(void) {
    NvnObjTab t = {0};
    CHECK(!nvn_objtab_find(&t, 0x1000));
    NvnObj* o = nvn_objtab_put(&t, 0x1000, NVN_OBJ_QUEUE, 24);
    CHECK(o && o->kind == NVN_OBJ_QUEUE && o->data);
    for (int i = 0; o && i < 24; i++) CHECK(((unsigned char*)o->data)[i] == 0);
    CHECK(nvn_objtab_find(&t, 0x1000) == o);
    CHECK(!nvn_objtab_find(&t, 0x1004));
    CHECK(!nvn_objtab_put(&t, 0, NVN_OBJ_QUEUE, 8)); /* 0 marks an empty slot */
    CHECK(!nvn_objtab_put(&t, 0x2000, NVN_OBJ_NONE, 8));
    nvn_objtab_free(&t);
}

static void test_replace(void) {
    NvnObjTab t = {0};
    NvnObj* a = nvn_objtab_put(&t, 0x3000, NVN_OBJ_TEXTURE_BUILDER, 16);
    CHECK(a);
    uint32_t g1 = a->generation;
    memset(a->data, 0xAB, 16);
    NvnObj* b = nvn_objtab_put(&t, 0x3000, NVN_OBJ_TEXTURE, 32); /* the address is reused by another object */
    CHECK(b && b->kind == NVN_OBJ_TEXTURE);
    CHECK(b->generation != g1);
    CHECK(((unsigned char*)b->data)[0] == 0); /* the new data is zero, not the old bytes */
    CHECK(!nvn_objtab_valid(&t, 0x3000, g1));
    CHECK(nvn_objtab_valid(&t, 0x3000, b->generation));
    CHECK(nvn_objtab_count(&t, NVN_OBJ_TEXTURE_BUILDER) == 0);
    CHECK(nvn_objtab_count(&t, NVN_OBJ_TEXTURE) == 1);
    nvn_objtab_free(&t);
}

static void test_remove(void) {
    NvnObjTab t = {0};
    NvnObj* a = nvn_objtab_put(&t, 0x4000, NVN_OBJ_SYNC, 8);
    CHECK(a);
    uint32_t g = a->generation;
    CHECK(nvn_objtab_remove(&t, 0x4000));
    CHECK(!nvn_objtab_remove(&t, 0x4000)); /* already gone */
    CHECK(!nvn_objtab_find(&t, 0x4000));
    CHECK(!nvn_objtab_valid(&t, 0x4000, g));
    NvnObj* c = nvn_objtab_put(&t, 0x4000, NVN_OBJ_SYNC, 8); /* the same address again: a new record */
    CHECK(c && c->generation != g);
    CHECK(!nvn_objtab_valid(&t, 0x4000, g));
    nvn_objtab_free(&t);
}

static void test_growth(void) {
    NvnObjTab t = {0};
    enum { N = 5000 };
    for (uint64_t i = 1; i <= N; i++) {
        NvnObj* o = nvn_objtab_put(&t, i * 0x40, NVN_OBJ_MEMORY_POOL, 8);
        CHECK(o);
        if (!o) return;
        *(uint64_t*)o->data = i;
    }
    for (uint64_t i = 1; i <= N; i++) {
        NvnObj* o = nvn_objtab_find(&t, i * 0x40);
        CHECK(o && *(uint64_t*)o->data == i);
    }
    for (uint64_t i = 1; i <= N; i += 2) CHECK(nvn_objtab_remove(&t, i * 0x40));
    for (uint64_t i = 1; i <= N; i++) CHECK((nvn_objtab_find(&t, i * 0x40) != NULL) == (i % 2 == 0));
    /* removed slots stay in the probe chains, and a rebuild drops them while the live records stay */
    for (uint64_t i = N + 1; i <= N + 3000; i++) CHECK(nvn_objtab_put(&t, i * 0x40, NVN_OBJ_SAMPLER_POOL, 8));
    for (uint64_t i = 2; i <= N; i += 2) {
        NvnObj* o = nvn_objtab_find(&t, i * 0x40);
        CHECK(o && *(uint64_t*)o->data == i);
    }
    CHECK(nvn_objtab_count(&t, NVN_OBJ_SAMPLER_POOL) == 3000);
    nvn_objtab_free(&t);
}

static void test_epoch(void) {
    NvnObjTab t = {0};
    uint32_t epoch = __atomic_load_n(&t.epoch, __ATOMIC_RELAXED);
    CHECK(epoch == 0);
    NvnObj* o = nvn_objtab_put(&t, 0x5000, NVN_OBJ_BUFFER, 8);
    CHECK(o);
    uint32_t after_put = __atomic_load_n(&t.epoch, __ATOMIC_RELAXED);
    CHECK(after_put == epoch + 1u);
    CHECK(nvn_objtab_find(&t, 0x5000) == o);
    CHECK(!nvn_objtab_find(&t, 0x6000));
    CHECK(nvn_objtab_valid(&t, 0x5000, o->generation));
    CHECK(__atomic_load_n(&t.epoch, __ATOMIC_RELAXED) == after_put); /* find and valid do not bump */
    CHECK(nvn_objtab_remove(&t, 0x5000));
    uint32_t after_remove = __atomic_load_n(&t.epoch, __ATOMIC_RELAXED);
    CHECK(after_remove == after_put + 1u);
    CHECK(!nvn_objtab_remove(&t, 0x5000)); /* a refused call changes nothing */
    CHECK(__atomic_load_n(&t.epoch, __ATOMIC_RELAXED) == after_remove);
    nvn_objtab_free(&t);
    CHECK(__atomic_load_n(&t.epoch, __ATOMIC_RELAXED) == after_remove + 1u);
}

typedef struct {
    uint32_t forgets;
    uint32_t releases;
    uint64_t addr;
    uint32_t kind;
    void* data;
} HookLog;

static void hook_forget(void* ctx, uint64_t addr, uint32_t kind, void* data) {
    HookLog* log = ctx;
    log->forgets++;
    log->addr = addr;
    log->kind = kind;
    log->data = data;
}

static void hook_release(void* ctx) {
    HookLog* log = ctx;
    log->releases++;
}

static void test_hooks(void) {
    NvnObjTab t = {0};
    HookLog log = {0};
    t.hooks = (NvnObjTabHooks){.ctx = &log, .forget = hook_forget, .release = hook_release};
    NvnObj* a = nvn_objtab_put(&t, 0x7000, NVN_OBJ_QUEUE, 8);
    CHECK(a);
    CHECK(log.forgets == 0 && log.releases == 0); /* a new record has no old index entry */
    void* old_data = a ? a->data : NULL;
    NvnObj* b = nvn_objtab_put(&t, 0x7000, NVN_OBJ_TEXTURE, 16);
    CHECK(b);
    CHECK(log.forgets == 1 && log.addr == 0x7000 && log.kind == NVN_OBJ_QUEUE && log.data == old_data);
    CHECK(!nvn_objtab_put(&t, 0, NVN_OBJ_QUEUE, 8));
    CHECK(log.forgets == 1); /* a refused put changes nothing */
    void* b_data = b ? b->data : NULL;
    CHECK(nvn_objtab_remove(&t, 0x7000));
    CHECK(log.forgets == 2 && log.addr == 0x7000 && log.kind == NVN_OBJ_TEXTURE && log.data == b_data);
    CHECK(!nvn_objtab_remove(&t, 0x7000));
    CHECK(log.forgets == 2);
    nvn_objtab_free(&t);
    CHECK(log.releases == 1);
}

int main(void) {
    test_put_find();
    test_replace();
    test_remove();
    test_growth();
    test_epoch();
    test_hooks();
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("nvn_objtab: ok\n");
    return 0;
}

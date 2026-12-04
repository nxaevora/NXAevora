/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Views of guest memory through the alias pool, with the real POSIX platform layer (memfd, userfaultfd write
   tracking): MapMemory's view and its source, code memory's owner and slave, ldr:ro's code view and shared memory are
   the same pages; the pool gives everything back; write tracking keeps working over remapped ranges. Skips (77)
   where the host has no pool. --copies runs the same calls with alias_pool=0, as Windows has them: views are
   copies, and a flush of a line written through one copies it back into the code */
#include "nx/hle/kernel/kernel_int.h"
#include "nx/hle/hle.h"
#include "nx/gpu/gpu.h"
#include "nx/runtime/clock.h"
#include "snx_settings.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <dirent.h>
#include <unistd.h>
#endif

#define MIB (1ull << 20)
static unsigned checks;

/* what a pool allocation of size bytes takes: whole plat_alias_unit() units on Windows, the page run on POSIX */
static u64 pool_rounded(u64 size) {
    u64 u = plat_alias_unit();
    return (size + u - 1) & ~(u - 1);
}

static void test_fail(const char* expr, int line) {
    fprintf(stderr, "memory_alias.c:%d: %s\n", line, expr);
    exit(1);
}
#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(expr)) test_fail(#expr, __LINE__);                                                                       \
    } while (0)

void logf_(int level, const char* fmt, ...) {
    (void)level;
    (void)fmt;
}
void fatal(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    abort();
}
void log_crash_mode(void) {}
void crash_report(void* host_pc, void* fault, int sig) {
    (void)host_pc;
    (void)fault;
    (void)sig;
}
#if defined(_WIN32)
/* the profiler is not part of this test: plat_win32.c tells it of a thread */
void plat_prof_add_thread(HANDLE h) { (void)h; }
#endif
u64 guest_ticks(void) { return 1; }
int kthread_live_count(void) { return 1; }

/* the GPU's side: the bracket must hold around every host change, and the changed ranges are noted */
static int mapping_depth;
static u64 changed_lo = ~0ull, changed_hi;
static void mapping_begin(u64 a, u64 size, int full) {
    (void)a, (void)size, (void)full;
    CHECK(mapping_depth == 0);
    mapping_depth++;
}
static void mapping_end(void) {
    CHECK(mapping_depth == 1);
    mapping_depth--;
}
void (*g_gpu_mapping_begin)(u64, u64, int) = mapping_begin;
void (*g_gpu_mapping_end)(void) = mapping_end;
void gpu_mem_changed(u64 a, u64 size) {
    CHECK(mapping_depth == 0);
    if (a < changed_lo) changed_lo = a;
    if (a + size > changed_hi) changed_hi = a + size;
}
static int changed(u64 a, u64 size) {
    int r = changed_lo <= a && a + size <= changed_hi;
    changed_lo = ~0ull;
    changed_hi = 0;
    return r;
}

/* handle 0x1234 names test_handle; references are counted */
static KObj* test_handle;
KObj* h_get_ref(u32 h, int type) {
    if (h != 0x1234 || !test_handle || test_handle->type != type) return NULL;
    kobj_ref(test_handle);
    return test_handle;
}
void kobj_ref(KObj* o) { o->refs++; }
/* the destroys of the types svc_mem.c makes, as kernel.c's kobj_destroy picks them */
void kobj_unref(KObj* o) {
    if (--o->refs) return;
    if (o->type == KO_SHMEM)
        kshmem_destroy(o);
    else if (o->type == KO_TMEM)
        tmem_destroy(o);
    else if (o->type == KO_CODEMEM)
        kcodemem_destroy(o);
}

static u32 state(u64 a) {
    MemBlock b;
    mem_query(a, &b);
    return b.state;
}
#if !defined(_WIN32)
static int count_fds(void) {
    DIR* d = opendir("/proc/self/fd");
    struct dirent* e;
    int n = 0;
    if (!d) return -1;
    while ((e = readdir(d)) != NULL) n += e->d_name[0] != '.';
    closedir(d);
    return n - 1; /* the directory's own */
}
static int count_maps(void) {
    FILE* f = fopen("/proc/self/maps", "r");
    int n = 0, c;
    if (!f) return -1;
    while ((c = fgetc(f)) != EOF) n += c == '\n';
    fclose(f);
    return n;
}

#endif
/* written-page tracking, when this kernel has it (6.7) */
static int g_ww;
static u64 g_written_lo, g_written_hi;
static void on_written(u8* p, u64 size) {
    if ((u64)(p - g_mem) < g_written_lo) g_written_lo = (u64)(p - g_mem);
    if ((u64)(p - g_mem) + size > g_written_hi) g_written_hi = (u64)(p - g_mem) + size;
}
/* 1 when a scan of [a, a + size) works and reports page at written, 0 when it works and doesn't, -1 when it fails */
static int scan_reports(u64 a, u64 size, u64 at) {
    g_written_lo = ~0ull;
    g_written_hi = 0;
    if (plat_ww_scan(GP(a), size, on_written)) return -1;
    return g_written_lo <= at && at < g_written_hi;
}
/* every range scans, and a write through it is reported (a scan first takes what remapping marked) */
static void check_tracking(u64 a, u64 size) {
    if (!g_ww) return;
    CHECK(scan_reports(a, size, a) >= 0);
    CHECK(scan_reports(a, size, a) == 0);
    GP(a)[size / 2] ^= 1;
    CHECK(scan_reports(a, size, a + size / 2) == 1);
    CHECK(scan_reports(a, size, a + size / 2) == 0);
}

static u32 info_attr_perm(u64 info, u64 a, u32* perm) {
    CHECK(svc_query(info, a) == 0);
    *perm = gr32(info + 24);
    return gr32(info + 20);
}

/* MapMemory: the view and the source are the same pages; the source is locked while mapped */
static void test_map_memory(u64 info) {
    u64 u = plat_alias_unit(), v = 2 * u, mid = u / 2;
    u64 src = HEAP_BASE, dst = STACK_BASE + u;
    u32 perm;
    gw32(src, 0xCAFE);
    CHECK(svc_map_memory(dst, src, v) == 0);
    CHECK(changed(dst, v));
    CHECK(mem_pool_used() == pool_rounded(v) && state(dst) == MS_STACK);
    CHECK(gr32(dst) == 0xCAFE);
    gw32(dst + mid, 0xBEEF);
    CHECK(gr32(src + mid) == 0xBEEF); /* seen through the source at once: no copy */
    gw32(src + 0x10, 0x5555);        /* (the guest may not, but the host can see it is one page) */
    CHECK(gr32(dst + 0x10) == 0x5555);
    CHECK(info_attr_perm(info, src, &perm) == 1 && perm == PERM_NONE);
    CHECK(svc_map_memory(dst + v, src, u) == R_BADMEMSTATE); /* locked */
    CHECK(svc_set_heap_size(0) == R_BADMEMSTATE);
    check_tracking(dst, v);
    check_tracking(src, v);
    CHECK(svc_unmap_memory(dst + u, src, v) == R_BADMEMSTATE);
    CHECK(svc_unmap_memory(dst, src, v) == 0);
    CHECK(gr32(src) == 0xCAFE && gr32(src + mid) == 0xBEEF && gr32(src + 0x10) == 0x5555);
    CHECK(state(dst) == MS_FREE && mem_pool_used() == 0);
    CHECK(info_attr_perm(info, src, &perm) == 0 && perm == PERM_RW);
    check_tracking(src, v);
    CHECK(mem_map(dst, v, MS_STACK, PERM_RW) == 0 && gr32(dst + mid) == 0); /* fresh pages again */
    CHECK(mem_unmap(dst, v) == 0);
    /* the alias region takes a view too (normal memory), and a view of that view is the same pages once more */
    CHECK(svc_map_memory(ALIAS_BASE, src, v) == 0 && state(ALIAS_BASE) == MS_NORMAL);
    CHECK(mem_unmap_physical(ALIAS_BASE, v) == MEM_BADSTATE); /* a view, not physical memory */
    CHECK(svc_map_memory(dst, ALIAS_BASE, v) == 0 && mem_pool_used() == pool_rounded(v));
    gw32(dst, 0x7777);
    CHECK(gr32(ALIAS_BASE) == 0x7777 && gr32(src) == 0x7777);
    CHECK(svc_unmap_memory(dst, ALIAS_BASE, v) == 0 && mem_pool_used() == pool_rounded(v));
    CHECK(svc_unmap_memory(ALIAS_BASE, src, v) == 0 && mem_pool_used() == 0 && gr32(src) == 0x7777);
    /* a view onto memory that isn't free fails and leaves the source as it was */
    CHECK(mem_map(dst, u, MS_STACK, PERM_RW) == 0);
    CHECK(svc_map_memory(dst, src, v) == R_BADMEMSTATE);
    CHECK(mem_pool_used() == 0 && info_attr_perm(info, src, &perm) == 0 && perm == PERM_RW && gr32(src) == 0x7777);
    CHECK(mem_unmap(dst, u) == 0);
    /* two sources in different units get their own pool units and views at the matching offsets: unmapping each
       gives its own back (a game's thread stacks failed to map in about 1 run in 3) */
    CHECK(svc_map_memory(dst, src, v) == 0 && svc_map_memory(dst + v, src + v, v) == 0);
    CHECK(mem_pool_used() == 2 * pool_rounded(v));
    CHECK(svc_unmap_memory(dst, src, v) == 0 && mem_pool_used() == pool_rounded(v));
    CHECK(svc_unmap_memory(dst + v, src + v, v) == 0 && mem_pool_used() == 0);
}
/* code memory: the owner's writes are in the slave at once */
static void test_code_memory(void) {
    u64 u = plat_alias_unit(), v = 4 * u;
    u64 src = HEAP_BASE + 0x10000, owner = 0x40000000ull, slave = 0x50000000ull;
    KObj* o = NULL;
    MemBlock b;
    gw32(src, 0x11);
    CHECK(svc_codemem_new(src, v, &o) == 0 && o);
    CHECK(mem_pool_used() == pool_rounded(v));
    CHECK(svc_codemem_control(o, 1, slave, v, PERM_RX) == 0);
    CHECK(svc_codemem_control(o, 0, owner, v, PERM_RW) == 0);
    CHECK(gr32(slave) == 0x11 && gr32(owner) == 0x11);
    gw32(owner + 0x2000, 0xD503201F); /* a JIT writes an instruction after the slave is mapped */
    CHECK(gr32(slave + 0x2000) == 0xD503201F);
    check_tracking(owner, v);
    check_tracking(slave, v);
    CHECK(svc_codemem_control(o, 2, owner, v, 0) == 0 && state(owner) == MS_FREE);
    CHECK(gr32(slave + 0x2000) == 0xD503201F);
    CHECK(svc_codemem_control(o, 0, owner + 0x10000, v, PERM_RW) == 0);
    CHECK(gr32(owner + 0x10000 + 0x2000) == 0xD503201F);
    gw32(owner + 0x10000 + 4, 0x22);
    CHECK(gr32(slave + 4) == 0x22);
    CHECK(svc_codemem_control(o, 0, owner, v, PERM_RW) == R_BADSTATE);
    kcodemem_destroy(o);
    CHECK(mem_pool_used() == 0 && state(owner + 0x10000) == MS_FREE && state(slave) == MS_FREE);
    mem_query(src, &b);
    CHECK(b.perm == PERM_RW && b.attr == 0 && b.pool == 0);
    CHECK(gr32(src + 0x2000) == 0xD503201F && gr32(src + 4) == 0x22);
    check_tracking(src, v);
}

/* ldr:ro's code view of an image and its BSS */
static void test_code_view(void) {
    MemCodeMap m = {0, HEAP_BASE + 0x20000, 0x10000, HEAP_BASE + 0x40000, 0x10000};
    MemBlock b;
    gw32(m.source, 0x4E524F30);
    CHECK(mem_map_code(&m) == 0 && m.base);
    CHECK(mem_pool_used() == pool_rounded(m.size) + pool_rounded(m.bss_size) && gr32(m.base) == 0x4E524F30);
    CHECK(mem_set_state(m.base, 0x1000, MS_ALIASCODE, PERM_RX) == 0); /* what ldr does to the text */
    gw32(m.base + 0x2000, 1);
    gw32(m.base + m.size + 0x1000, 2); /* the BSS */
    CHECK(gr32(m.source + 0x2000) == 1 && gr32(m.bss + 0x1000) == 2);
    mem_query(m.source, &b);
    CHECK(b.perm == PERM_NONE && b.attr == 1);
    check_tracking(m.base, 0x5000);
    CHECK(mem_unmap_code(&m) == 0);
    CHECK(mem_pool_used() == 0 && state(m.base) == MS_FREE);
    CHECK(gr32(m.source + 0x2000) == 1 && gr32(m.bss + 0x1000) == 2 && gr32(m.source) == 0x4E524F30);
    mem_query(m.bss, &b);
    CHECK(b.perm == PERM_RW && b.attr == 0 && b.pool == 0);
    check_tracking(m.source, 0x3000);
}
/* MapProcessMemory on a host without the pool (Windows, or alias_pool=0): the view is a copy, and a mod that
   keeps it mapped writes its hook pool through the RW bytes and flushes the line it wrote (IC IVAU). The flush must
   copy the line back into the code before the runtime compiles it, as a host with the pool gets for free */
static void test_process_memory_copies(void) {
    KObj process = {0};
    u64 src = HEAP_BASE + 0x1000, dst = STACK_BASE + 0x20000, code;
    int i;
    process.type = KO_PROCESS;
    process.refs = 1;
    test_handle = &process;
    CHECK(mem_map(src, 0x2000, MS_CODE, PERM_RX) == 0);
    memset(GP(src), 0, 0x2000); /* the module's hook pool, zeros until the mod writes it */
    CHECK(svc_map_process_memory(dst, 0x1234, src, 0x2000) == 0);
    CHECK(state(dst) == MS_SHAREDCODE && state(src) == MS_CODE);
    CHECK(gr32(dst) == 0 && gr32(src) == 0);
    gw32(dst + 0x40, 0xD65F03C0); /* a trampoline, through the writable view */
    CHECK(gr32(src + 0x40) == 0); /* the view is a copy here */
    CHECK(svc_code_line(dst + 0x40, &code) == 1 && code == src + 0x40);
    CHECK(gr32(src + 0x40) == 0xD65F03C0);
    CHECK(svc_code_line(dst + 0x40, &code) == 0); /* the snapshot has it now */
    /* a patcher flushes the code address, not the view */
    gw32(dst + 0x100, 0xD503201F);
    CHECK(svc_code_line(src + 0x100, &code) == 1 && code == src + 0x100);
    CHECK(gr32(src + 0x100) == 0xD503201F);
    /* a line the view didn't write is no change */
    for (i = 0; i < 0x2000; i += 0x40)
        if (i != 0x40 && i != 0x100) CHECK(svc_code_line(src + (u64)i, &code) == 0);
    CHECK(svc_unmap_process_memory(dst, 0x1234, src, 0x2000) == 0);
    CHECK(state(dst) == MS_FREE && gr32(src + 0x40) == 0xD65F03C0 && gr32(src + 0x100) == 0xD503201F);
    CHECK(mem_unmap(src, 0x2000) == 0);
    test_handle = NULL;
}

/* shared memory: the service's pointer and every guest mapping are the same pages */
static void test_shared_memory(void) {
    KShmem* s = kshmem_new(0x2000, "test");
    u64 a = ALIAS_BASE - 0x100000, b = ALIAS_BASE - 0x200000;
    u8* host;
    CHECK(s->pool && mem_pool_used() == pool_rounded(0x2000));
    s->o.refs = 1; /* the service's */
    test_handle = &s->o;
    host = kshmem_ptr(s);
    host[0] = 7;
    CHECK(svc_map_shm(0x1234, a, 0x2000, PERM_RW) == 0 && changed(a, 0x2000));
    CHECK(GP(a)[0] == 7 && state(a) == MS_SHARED && kshmem_ptr(s) == host);
    CHECK(s->o.refs == 2); /* the mapping's */
    GP(a)[0x1001] = 9;
    CHECK(host[0x1001] == 9);
    host[2] = 3;
    CHECK(GP(a)[2] == 3);
    /* a second mapping at once, a larger one past the object's pages */
    CHECK(svc_map_shm(0x1234, b, 0x3000, PERM_R) == 0 && state(b + 0x2000) == MS_SHARED && s->o.refs == 3);
    CHECK(GP(b)[0x1001] == 9 && GP(b)[2] == 3);
    GP(b)[5] = 5;
    CHECK(GP(a)[5] == 5 && host[5] == 5);
    check_tracking(a, 0x2000);
    check_tracking(b, 0x3000);
    CHECK(svc_unmap_shm(0x1234, a + 0x1000, 0x2000) == R_BADMEMSTATE);
    CHECK(svc_unmap_shm(0x1234, a, 0x2000) == 0 && state(a) == MS_FREE && s->o.refs == 2);
    CHECK(svc_unmap_shm(0x1234, a, 0x2000) == R_BADMEMSTATE);
    CHECK(GP(b)[5] == 5);
    CHECK(svc_unmap_shm(0x1234, b, 0x3000) == 0 && state(b + 0x2000) == MS_FREE && s->o.refs == 1);
    CHECK(svc_map_shm(0x1234, b, 0x2000, PERM_RW) == 0 && GP(b)[0x1001] == 9 && GP(b)[5] == 5);
    CHECK(svc_unmap_shm(0x1234, b, 0x2000) == 0);
    test_handle = NULL;
    kobj_unref(&s->o);
    CHECK(mem_pool_used() == 0);
}

/* a full pool: the calls fail with OutOfMemory and change nothing; shared memory falls back to a copy */
static void test_pool_full(u64 info) {
    u64 src = HEAP_BASE, dst = STACK_BASE + 0x10000, keep = g_pool_size, off;
    KObj* o = NULL;
    KShmem* s;
    u32 perm;
    u8* p;
    g_pool_size = plat_alias_unit(); /* one view unit: enough for exactly one view */
    p = mem_pool_host(plat_alias_unit(), &off);
    CHECK(p != NULL);
    CHECK(svc_map_memory(dst, src, 0x2000) == R_OUTOFMEM);
    CHECK(state(dst) == MS_FREE && info_attr_perm(info, src, &perm) == 0 && perm == PERM_RW);
    CHECK(svc_codemem_new(src, 0x2000, &o) == R_OUTOFMEM && !o);
    CHECK(info_attr_perm(info, src, &perm) == 0 && perm == PERM_RW);
    s = kshmem_new(0x2000, "copy");
    CHECK(s && !s->pool && kshmem_ptr(s) == s->host);
    kshmem_destroy(&s->o);
    mem_pool_host_free(p, off, plat_alias_unit());
    CHECK(svc_map_memory(dst, src, 0x1000) == 0 && mem_pool_used() == plat_alias_unit()); /* one whole unit */
    CHECK(svc_unmap_memory(dst, src, 0x1000) == 0 && mem_pool_used() == 0);
    g_pool_size = keep;
}
#if defined(_WIN32)
/* the /proc counters are Linux's: unit 3 has no Windows handle or map counter */
static void test_cycles(void) { printf("test_cycles skipped on Windows: no /proc counters\n"); }
#else
/* many cycles leave no descriptor, mapping or pool page behind, and tracking still works */
static void test_cycles(void) {
    u64 src = HEAP_BASE + 0x80000, dst = STACK_BASE + 0x40000;
    int fds = count_fds(), maps, i;
    CHECK(svc_map_memory(dst, src, 0x8000) == 0 && svc_unmap_memory(dst, src, 0x8000) == 0); /* settle the VMAs */
    maps = count_maps();
    for (i = 0; i < 1000; i++) {
        KShmem* s;
        gw32(src, (u32)i);
        CHECK(svc_map_memory(dst + (u64)(i & 7) * 0x10000, src, 0x8000) == 0);
        CHECK(gr32(dst + (u64)(i & 7) * 0x10000) == (u32)i);
        CHECK(svc_unmap_memory(dst + (u64)(i & 7) * 0x10000, src, 0x8000) == 0);
        s = kshmem_new(0x1000, "cycle");
        kshmem_destroy(&s->o);
    }
    CHECK(mem_pool_used() == 0 && count_fds() == fds);
    CHECK(count_maps() <= maps + 2);
    check_tracking(src, 0x8000);
    check_tracking(HEAP_BASE, 0x3000); /* the heap's own pages beside it */
}


#endif

/* a free page in a promoted unit: mapped, written, freed (it reads zero) and the source keeps the unit */
static void test_neighbour_pages(void) {
    u64 a = ALIAS_BASE + 0x2000000, b = a + 0x4000, off = ~0ull;
    CHECK(mem_map(a, 0x1000, MS_NORMAL, PERM_RW) == 0);
    gw32(a, 0x1111);
    CHECK(mem_alias_begin(a, 0x1000) == 0);
    CHECK(mem_pool_used() == pool_rounded(0x1000));
    CHECK(mem_map(b, 0x1000, MS_NORMAL, PERM_RW) == 0);
    gw32(b, 0x1234);
    CHECK(gr32(b) == 0x1234 && gr32(a) == 0x1111);
    if (plat_alias_unit() > 0x1000) CHECK(mem_pool_offset(b, &off) == 0); /* b shares the source's unit */
    CHECK(mem_unmap(b, 0x1000) == 0);
    CHECK(mem_pool_used() == pool_rounded(0x1000)); /* the source still uses the view */
    CHECK(mem_map(b, 0x1000, MS_NORMAL, PERM_RW) == 0);
    CHECK(gr32(b) == 0); /* a freed page of a view reads zero */
    CHECK(mem_unmap(b, 0x1000) == 0);
    mem_alias_end(a, 0x1000);
    CHECK(mem_pool_used() == 0 && gr32(a) == 0x1111);
    CHECK(mem_unmap(a, 0x1000) == 0);
}

/* a neighbour mapped before the view stays: page 5 of a unit keeps its marker when page 2 becomes a view */
static void test_neighbour_stays(void) {
    u64 base = HEAP_BASE + 0x180000, src = base + 0x2000, dst = STACK_BASE + 0x60000;
    CHECK(state(base) == MS_NORMAL && state(base + 0x5000) == MS_NORMAL);
    gw32(base + 0x5000, 0x5A5A5A5A);
    CHECK(svc_map_memory(dst, src, 0x1000) == 0);
    CHECK(mem_pool_used() == pool_rounded(0x1000));
    gw32(dst, 0x12345678);
    CHECK(svc_unmap_memory(dst, src, 0x1000) == 0);
    CHECK(gr32(base + 0x5000) == 0x5A5A5A5A); /* the neighbour keeps its bytes */
    CHECK(gr32(src) == 0x12345678); /* the alias write is in the source page */
    CHECK(mem_pool_used() == 0);
}

/* a view that is not whole units is a copy: a unit-aligned dst, a congruent src, a size of 0x1000 */
static void test_partial_unit_copy(void) {
    u64 unit = plat_alias_unit();
    u64 src = ALIAS_BASE + 0xA000000, dst = src + 0x100000, off;
    CHECK(mem_map(src, 0x1000, MS_NORMAL, PERM_RW) == 0);
    gw32(src, 0x11223344);
    /* a 4 KiB unit makes 0x1000 whole, so the source stays out of the pool and the view is a copy there too */
    if (unit > 0x1000) CHECK(mem_alias_begin(src, 0x1000) == 0);
    CHECK(mem_alias_map(dst, src, 0x1000, MS_NORMAL, PERM_RW) == 0);
    CHECK(mem_pool_offset(dst, &off) == -1); /* a copy, not a view */
    gw32(dst, 0x55667788);
    CHECK(gr32(src) == 0x11223344); /* no shared pages */
    CHECK(mem_alias_unmap(dst, 0x1000, src) == 0);
    CHECK(gr32(src) == 0x55667788); /* the unmap copied it back */
    if (unit > 0x1000) mem_alias_end(src, 0x1000);
    CHECK(mem_unmap(src, 0x1000) == 0);
    CHECK(mem_pool_used() == 0);
}

/* two promoted sources that share a unit (one page each on POSIX) share one view until both end */
static void test_two_sources(void) {
    u64 a = ALIAS_BASE + 0x3000000, b = a + 0x4000, used = mem_pool_used();
    u64 one = pool_rounded(0x1000), both = one * (plat_alias_unit() > 0x1000 ? 1 : 2);
    CHECK(mem_map(a, 0x1000, MS_NORMAL, PERM_RW) == 0 && mem_map(b, 0x1000, MS_NORMAL, PERM_RW) == 0);
    gw32(a, 0xAAAA);
    gw32(b, 0xBBBB);
    CHECK(mem_alias_begin(a, 0x1000) == 0);
    CHECK(mem_alias_begin(b, 0x1000) == 0);
    CHECK(mem_pool_used() == used + both);
    CHECK(gr32(a) == 0xAAAA && gr32(b) == 0xBBBB);
    mem_alias_end(a, 0x1000);
    gw32(b, 0xCCCC);
    CHECK(gr32(b) == 0xCCCC && gr32(a) == 0xAAAA);
    CHECK(mem_pool_used() == used + one); /* only the source that still holds a view keeps a run */
    mem_alias_end(b, 0x1000);
    CHECK(mem_pool_used() == used);
    CHECK(mem_unmap(a, 0x1000) == 0 && mem_unmap(b, 0x1000) == 0);
}

/* a pool range given back reads zero when handed out again, through mem_pool_host */
static void test_zero_reuse(void) {
    u64 off, off2;
    u8* p = mem_pool_host(0x1000, &off);
    CHECK(p != NULL);
    memset(p, 0xAB, 0x1000);
    mem_pool_host_free(p, off, 0x1000);
    p = mem_pool_host(0x1000, &off2);
    CHECK(p != NULL && off2 == off && p[0] == 0 && p[0xFFF] == 0);
    mem_pool_host_free(p, off2, 0x1000);
    CHECK(mem_pool_used() == 0);
}

/* the same zero flag through mem_restore_alloc: a restored span that is given back comes back zeroed */
static void test_restore_zero(void) {
    u64 off = mem_restore_alloc(0x1000), off2;
    u8 buf[16];
    u8* p;
    CHECK(off != ~0ull);
    memset(buf, 0xAB, sizeof buf);
    CHECK(mem_restore_write(off, buf, sizeof buf) == 0);
    CHECK(mem_pool_read(off, buf, sizeof buf) == 0 && buf[0] == (u8)0xAB);
    p = plat_alias_host(off, pool_rounded(0x1000));
    CHECK(p != NULL);
    mem_pool_host_free(p, off, 0x1000);
    CHECK(mem_pool_used() == 0);
    off2 = mem_restore_alloc(0x1000);
    CHECK(off2 == off);
    memset(buf, 0xCD, sizeof buf);
    CHECK(mem_pool_read(off2, buf, sizeof buf) == 0 && buf[0] == 0);
    p = plat_alias_host(off2, pool_rounded(0x1000));
    CHECK(p != NULL);
    mem_pool_host_free(p, off2, 0x1000);
    CHECK(mem_pool_used() == 0);
}

/* GPU-owned physical pages retain their normal guest state after moving into the alias pool. */
static void test_physical_pool(void)
{
    u64 a = ALIAS_BASE + 0x1000000;
    MemPoolRun runs[4];
    u32 n;
    MemBlock b;
    u64 used = mem_pool_used();
    u64 left = plat_alias_unit() > 0x1000 ? pool_rounded(0x3000) : 0x2000;

    CHECK(mem_map_physical(a, 0x4000, 1ull << 30) == 0);
    CHECK(mem_own_prepare(a, 0x3000, runs, 4, &n) == 0 && n == 1);
    CHECK(mem_pool_used() == used + pool_rounded(0x3000));
    CHECK(mem_unmap_physical(a + 0x1000, 0x1000) == 0);
    CHECK(mem_pool_used() == used + left); /* the unit stays while the other pages use it */
    mem_query(a, &b);
    CHECK(b.state == MS_NORMAL && b.pool);
    mem_query(a + 0x2000, &b);
    CHECK(b.state == MS_NORMAL && b.pool);
    CHECK(mem_unmap_physical(a, 0x4000) == 0);
    CHECK(mem_pool_used() == used && g_phys_mapped == 0);
    CHECK(mem_map_physical(a, 0x4000, 1ull << 30) == 0);
    CHECK(gr32(a) == 0 && gr32(a + 0x2000) == 0);
    CHECK(mem_unmap_physical(a, 0x4000) == 0);
}

/* a view's unmap must not zero the source's pool pages: the two share them */
static void test_view_data_stays(void) {
    u64 unit = plat_alias_unit();
    u64 src = ALIAS_BASE + 0x6000000, dst = src + 0x800000, size = unit;
    CHECK(mem_map(src, size, MS_NORMAL, PERM_RW) == 0);
    gw32(src, 0x11223344);
    CHECK(mem_alias_begin(src, size) == 0);
    CHECK(mem_alias_map(dst, src, size, MS_NORMAL, PERM_RW) == 0);
    CHECK(gr32(dst) == 0x11223344);
    gw32(dst, 0x55667788);
    CHECK(gr32(src) == 0x55667788); /* one page, seen through both */
    CHECK(mem_alias_unmap(dst, size, src) == 0);
    CHECK(gr32(src) == 0x55667788); /* the unmap did not zero the source's bytes */
    mem_alias_end(src, size);
    CHECK(gr32(src) == 0x55667788);
    CHECK(mem_unmap(src, size) == 0);
    CHECK(mem_pool_used() == 0);
}

/* a destination that is not whole units is a copy: no pool page at dst, and the bytes go back at the unmap */
static void test_view_copy(void) {
    u64 unit = plat_alias_unit();
    u64 src = ALIAS_BASE + 0x6000000, dst = src + 0x800000, size = 0x1000, off;
    CHECK(mem_map(src, size, MS_NORMAL, PERM_RW) == 0);
    gw32(src, 0x11223344);
    if (unit > 0x1000) {
        dst += 0x1000; /* inside the unit, not aligned: dst and src differ inside a unit */
        CHECK(mem_alias_begin(src, size) == 0);
        CHECK(mem_alias_map(dst, src, size, MS_NORMAL, PERM_RW) == 0);
        CHECK(mem_pool_offset(dst, &off) == -1); /* a copy, not a view */
        gw32(dst, 0x55667788);
        CHECK(gr32(src) == 0x11223344); /* the copy does not share the pages */
        CHECK(mem_alias_unmap(dst, size, src) == 0);
        CHECK(gr32(src) == 0x55667788); /* the unmap copied it back */
        mem_alias_end(src, size);
    } else {
        /* a 4 KiB unit leaves no partial range: the copy path is the one of a source that is not the pool's */
        CHECK(mem_alias_map(dst, src, size, MS_NORMAL, PERM_RW) == 0);
        CHECK(mem_pool_offset(dst, &off) == -1);
        gw32(dst, 0x55667788);
        CHECK(gr32(src) == 0x11223344);
        CHECK(mem_alias_unmap(dst, size, src) == 0);
        CHECK(gr32(src) == 0x55667788);
    }
    CHECK(mem_unmap(src, size) == 0);
    CHECK(mem_pool_used() == 0);
}

/* a copy view whose dst is the free rest of a unit that a pool view holds: the unmap still copies the bytes back */
static void test_copy_in_view_unit(void) {
    u64 unit = plat_alias_unit();
    u64 src = ALIAS_BASE + 0x9000000, dst_base = src + 0x100000, dst = dst_base + 0x1000, off;
    u8* host;
    if (unit <= 0x1000) {
        /* a page is a whole unit: it has no free rest, and test_view_copy is the nearest copy path */
        printf("test_copy_in_view_unit skipped: the unit is a page\n");
        return;
    }
    host = mem_pool_host(unit, &off);
    CHECK(host != NULL);
    CHECK(mem_map(src, 0x1000, MS_NORMAL, PERM_RW) == 0);
    gw32(src, 0x11223344);
    CHECK(mem_alias_begin(src, 0x1000) == 0); /* a source that is not whole units */
    CHECK(mem_map_pool(dst_base, off, 0x1000, MS_SHARED, PERM_RW) == 0); /* part of the unit; the rest stays free */
    CHECK(mem_alias_map(dst, src, 0x1000, MS_NORMAL, PERM_RW) == 0);
    gw32(dst, 0x55667788);
    CHECK(gr32(src) == 0x11223344); /* the copy does not share the source's pages */
    CHECK(mem_alias_unmap(dst, 0x1000, src) == 0);
    mem_alias_end(src, 0x1000);
    CHECK(gr32(src) == 0x55667788); /* the unmap copied the written bytes back */
    CHECK(mem_unmap_pool(dst_base, off, 0x1000, MS_SHARED) == 0);
    mem_pool_host_free(host, off, unit);
    CHECK(mem_unmap(src, 0x1000) == 0);
    CHECK(mem_pool_used() == 0);
}

/* a restored run that two blocks share: one unmap keeps the other's bytes and does not free it under the other */
static void test_restore_shared(void) {
    MemBlock cur[512], st[516];
    u32 n, m = 0, i, fi = 0;
    u64 unit = plat_alias_unit(), a = 0, b = 0, off, base = mem_pool_used();
    u8 first[8];
    if (!mem_restore_supported()) return;
    n = mem_blocks(cur, 512);
    CHECK(n <= 512);
    CHECK(base == 0); /* no run of another test is left for the loader to free */
    for (i = 0; i < n; i++) {
        u64 s = cur[i].addr, e = cur[i].addr + cur[i].size;
        if (cur[i].state != MS_FREE || e - s < 0x200000) continue;
        a = ((s > AS_BASE ? s : AS_BASE) + unit - 1) & ~(unit - 1);
        b = a + 0x100000;
        if (a >= s && b + unit <= e) { fi = i; break; }
    }
    CHECK(i < n);
    for (i = 0; i < n; i++) cur[i].pool = 0; /* the loader frees every run; only the one below is placed */
    CHECK(mem_restore_begin() == 0);
    off = mem_restore_alloc(unit);
    CHECK(off != ~0ull);
    memset(first, 0x5A, sizeof first);
    CHECK(mem_restore_write(off, first, sizeof first) == 0);
    for (i = 0; i < fi; i++) st[m++] = cur[i];
    {
        MemBlock f = cur[fi], *q;
        u64 end = f.addr + f.size;
        f.pool = 0;
        if (a > f.addr) { q = &st[m++]; *q = f; q->size = a - f.addr; }
        q = &st[m++]; *q = f; q->addr = a; q->size = unit;
        q->state = MS_NORMAL; q->perm = PERM_RW; q->attr = 0; q->ipc = q->dev = 0; q->pool = off + 1;
        if (b > a + unit) { q = &st[m++]; *q = f; q->addr = a + unit; q->size = b - (a + unit); }
        q = &st[m++]; *q = f; q->addr = b; q->size = unit;
        q->state = MS_NORMAL; q->perm = PERM_RW; q->attr = 0; q->ipc = q->dev = 0; q->pool = off + 1;
        if (end > b + unit) { q = &st[m++]; *q = f; q->addr = b + unit; q->size = end - (b + unit); }
    }
    for (i = fi + 1; i < n; i++) st[m++] = cur[i];
    CHECK(m <= 516);
    CHECK(mem_restore_blocks(st, m) == 0);
    mem_restore_end(0, 0);
    CHECK(gr32(a) == 0x5A5A5A5A && gr32(b) == 0x5A5A5A5A);
    CHECK(mem_unmap(a, unit) == 0);
    CHECK(gr32(b) == 0x5A5A5A5A); /* the other block still reads the run */
    CHECK(mem_pool_used() == base + unit);
    CHECK(mem_unmap(b, unit) == 0);
    if (unit > 0x1000)
        CHECK(mem_pool_used() == base); /* Windows: the last mapping frees the run */
    else
        CHECK(mem_pool_used() == base + unit); /* POSIX: the state loader keeps the run */
}

int main(int argc, char** argv) {
    int copies = argc > 1 && strcmp(argv[1], "--copies") == 0;
    /* --copies runs the Windows path on a host that has a pool (alias_pool=0) */
    if (copies) g_settings.alias_pool = 0;
    hle_init();
    u64 info = STACK_BASE, off, mapped = 0, hole = 0;
    u8* p;
    /* the address space as plat_posix.c reads it, which a host thread that cannot start logs: told on Linux, every
       host's pages whatever their size */
#if defined(__linux__) || defined(_WIN32)
    CHECK(plat_address_space(&mapped, &hole) && mapped > 0 && hole > 0);
#else
    CHECK(!plat_address_space(&mapped, &hole));
#endif
#if defined(_WIN32)
    if (plat_vm_page() != 4096) {
        printf("skipped: this host's pages are %llu bytes, and guest memory needs 4 KiB ones\n",
               (unsigned long long)plat_vm_page());
        return 77;
    }
#else
    if (sysconf(_SC_PAGESIZE) != 4096) {
        printf("skipped: this host's pages are %ld bytes, and guest memory needs 4 KiB ones\n", sysconf(_SC_PAGESIZE));
        return 77;
    }
#endif
    mem_init();
    if (copies) {
        test_process_memory_copies();
        CHECK(mapping_depth == 0);
        printf("memory alias copies: %u checks passed\n", checks);
        return 0;
    }
    p = mem_pool_host(0x1000, &off);
    if (!p) {
        printf("skipped: no alias pool on this host (views are copies)\n");
        return 77;
    }
    mem_pool_host_free(p, off, 0x1000);
#if defined(_WIN32)
    g_ww = 0; /* the write watch of a view is unit 4: a view reports nothing yet */
#else
    g_ww = plat_ww_scan(g_mem, 4096, on_written) == 0;
#endif
    if (!g_ww) printf("written-page tracking unavailable here: not checking it\n");
    g_code_memory = 55 * MIB;
    g_main_stack_size = MIB;
    CHECK(svc_set_heap_size(2 * MIB) == 0);
    CHECK(mem_map(info, 0x1000, MS_STACK, PERM_RW) == 0);
    check_tracking(HEAP_BASE, 2 * MIB);
    test_map_memory(info);
    test_code_memory();
    test_code_view();
    test_shared_memory();
    test_neighbour_pages();
    test_neighbour_stays();
    test_two_sources();
    test_view_data_stays();
    test_view_copy();
    test_partial_unit_copy();
    test_copy_in_view_unit();
    test_zero_reuse();
    test_restore_zero();
    test_pool_full(info);
    test_cycles();
    test_physical_pool();
    test_restore_shared();
    CHECK(mapping_depth == 0);
    if (g_ww) CHECK(plat_ww_scan(g_mem, AS_SIZE, on_written) == 0); /* tracking never went off */
    printf("memory alias: %u checks passed%s\n", checks, g_ww ? "" : " (no write tracking)");
    return 0;
}

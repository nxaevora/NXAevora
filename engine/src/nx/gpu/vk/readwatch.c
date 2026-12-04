/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The table of landed results whose guest pages PAGE_GUARD watches, its lock, and the line. The backend guards one
   page; the Windows part also has the vectored handler that turns a guard fault into a count and a close. */
#include "nx/gpu/vk/readwatch.h"
#include "nx/runtime/platform/log.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(SNX_READWATCH_TEST) && defined(_WIN32)
#include "nx/memory/mem.h"
#include "nx/runtime/platform/plat.h"
#include <windows.h>
#endif

#define RW_PAGE_EMPTY (~0ull)
#define RW_PAGE_TOMB (~0ull - 1)
#define READWATCH_PAGES (1u << 18) /* page records: enough for READWATCH_ENTRIES results of 32 pages */
#define READWATCH_CLOSE_MAX 256u   /* entries one fault or rewrite closes and then disarms, at most */

int g_readwatch_on;
int g_readwatch_bind = RW_OTHER;

static ReadWatchCounts g_rw_stats[RW_N];
static uint64_t g_rw_shared, g_rw_ignored;
static unsigned g_rw_open;
static unsigned g_rw_present;

typedef struct RwEntry {
    uint64_t addr; /* the guest CPU address of the result, as gmmu_run translates it once */
    uint32_t size;
    uint32_t present; /* the present number when it landed */
    uint8_t kind;
    uint8_t open;
} RwEntry;

typedef struct RwPage {
    uint64_t page; /* a guest CPU page, RW_PAGE_EMPTY or RW_PAGE_TOMB */
    uint32_t refs; /* the open entries that cover it */
    uint8_t armed;
} RwPage;

static RwEntry g_rw_entries[READWATCH_ENTRIES];
static RwPage g_rw_pages[READWATCH_PAGES];
static uint32_t g_rw_entry_hint;
static volatile int g_rw_lock;

static void rw_lock(void) {
    while (__atomic_test_and_set(&g_rw_lock, __ATOMIC_ACQUIRE)) continue;
}
static void rw_unlock(void) { __atomic_clear(&g_rw_lock, __ATOMIC_RELEASE); }

static uint32_t page_hash(uint64_t page) {
    return (uint32_t)((page * 0x9E3779B97F4A7C15ull) >> 40) & (READWATCH_PAGES - 1);
}
static RwPage* page_find(uint64_t page) {
    uint32_t i = page_hash(page);
    for (uint32_t n = 0; n < READWATCH_PAGES; n++) {
        RwPage* p = &g_rw_pages[i];
        if (p->page == page) return p;
        if (p->page == RW_PAGE_EMPTY) return NULL;
        i = (i + 1) & (READWATCH_PAGES - 1);
    }
    return NULL;
}
static RwPage* page_add(uint64_t page) {
    uint32_t i = page_hash(page), first_tomb = READWATCH_PAGES;
    for (uint32_t n = 0; n < READWATCH_PAGES; n++) {
        RwPage* p = &g_rw_pages[i];
        if (p->page == page) return p;
        if (p->page == RW_PAGE_TOMB && first_tomb == READWATCH_PAGES) first_tomb = i;
        if (p->page == RW_PAGE_EMPTY) {
            RwPage* s = first_tomb != READWATCH_PAGES ? &g_rw_pages[first_tomb] : p;
            s->page = page, s->refs = 0, s->armed = 0;
            return s;
        }
        i = (i + 1) & (READWATCH_PAGES - 1);
    }
    if (first_tomb != READWATCH_PAGES) {
        RwPage* s = &g_rw_pages[first_tomb];
        s->page = page, s->refs = 0, s->armed = 0;
        return s;
    }
    return NULL;
}
/* one fewer open entry on the page; a page the fault took keeps its guard removed, else it waits for disarm */
static void page_put(RwPage* p, int guard_gone) {
    if (p->refs) p->refs--;
    if (!p->refs) {
        if (guard_gone) p->armed = 0;
        if (!p->armed) p->page = RW_PAGE_TOMB;
    }
}
static RwEntry* entry_alloc(void) {
    for (uint32_t i = 0; i < READWATCH_ENTRIES; i++) {
        uint32_t k = (g_rw_entry_hint + i) % READWATCH_ENTRIES;
        if (!g_rw_entries[k].open) {
            g_rw_entry_hint = (k + 1) % READWATCH_ENTRIES;
            return &g_rw_entries[k];
        }
    }
    return NULL;
}
static void entry_put(RwEntry* e, uint64_t fault_page, int have_fault_page) {
    uint64_t end = e->addr + e->size;
    for (uint64_t page = e->addr >> 12, last = (end - 1) >> 12; page <= last; page++) {
        RwPage* p = page_find(page);
        if (p) page_put(p, have_fault_page && page == fault_page);
    }
    e->open = 0;
    g_rw_open--;
}
/* after the lock: remove the guard of the closed entry's pages that no open entry needs */
static void disarm_entry_pages(uint64_t addr, uint64_t size) {
    uint64_t end = addr + size;
    if (end < addr) return;
    for (uint64_t page = addr >> 12, last = (end - 1) >> 12; page <= last; page++) {
        int disarm = 0;
        rw_lock();
        RwPage* p = page_find(page);
        if (p && p->refs == 0 && p->armed) {
            p->armed = 0;
            p->page = RW_PAGE_TOMB;
            disarm = 1;
        }
        rw_unlock();
        if (disarm) readwatch_disarm_page(page);
    }
}
static void table_clear(void) {
    memset(g_rw_entries, 0, sizeof g_rw_entries);
    for (uint32_t i = 0; i < READWATCH_PAGES; i++) g_rw_pages[i].page = RW_PAGE_EMPTY;
    memset(g_rw_stats, 0, sizeof g_rw_stats);
    g_rw_shared = g_rw_ignored = 0;
    g_rw_open = 0;
    g_rw_present = 0;
    g_rw_entry_hint = 0;
}

void readwatch_bind(int kind) {
    if (g_readwatch_on && kind >= 0 && kind < RW_N) g_readwatch_bind = kind;
}
int readwatch_output_kind(void) {
    if (!g_readwatch_on) return RW_OTHER;
    int kind = g_readwatch_bind;
    g_readwatch_bind = RW_OTHER;
    return kind >= 0 && kind < RW_N ? kind : RW_OTHER;
}

void readwatch_arm(uint64_t addr, uint64_t size, unsigned kind) {
    if (!g_readwatch_on || !size || size > 0xFFFFFFFFull) return;
    if (kind >= RW_N) kind = RW_OTHER;
    uint64_t end = addr + size;
    if (end < addr) return;
    const uint64_t first = addr >> 12, last = (end - 1) >> 12;
    const uint64_t npages = last - first + 1;
    uint64_t* arm = malloc((size_t)npages * sizeof *arm);
    if (!arm) {
        LOG("perf-read: out of memory for %llu guard pages\n", (unsigned long long)npages);
        rw_lock();
        g_rw_ignored++;
        rw_unlock();
        return;
    }
    RwEntry* e;
    uint32_t narm = 0;
    rw_lock();
    e = entry_alloc();
    if (!e) {
        g_rw_ignored++;
        rw_unlock();
        free(arm);
        return;
    }
    e->addr = addr;
    e->size = (uint32_t)size;
    e->present = __atomic_load_n(&g_rw_present, __ATOMIC_RELAXED);
    e->kind = (uint8_t)kind;
    e->open = 1;
    g_rw_open++;
    for (uint64_t page = first; page <= last; page++) {
        RwPage* p = page_add(page);
        if (!p) {
            for (uint64_t q = first; q < page; q++) {
                RwPage* r = page_find(q);
                if (r) page_put(r, 0);
            }
            e->open = 0;
            g_rw_open--;
            g_rw_ignored++;
            rw_unlock();
            free(arm);
            LOG("perf-read: the page table is full, a result was not guarded\n");
            return;
        }
        if (!p->armed && p->refs == 0) arm[narm++] = page;
        p->refs++;
    }
    g_rw_stats[kind].out++;
    g_rw_stats[kind].bytes += size;
    rw_unlock();
    for (uint32_t i = 0; i < narm; i++) {
        const uint64_t page = arm[i];
        rw_lock();
        int open = e->open, claimed = 0;
        RwPage* p = page_find(page);
        if (open && p) {
            p->armed = 1; /* claimed before the backend: a fault sees the page as ours */
            claimed = 1;
        }
        rw_unlock();
        if (!claimed) continue;
        if (!readwatch_arm_page(page)) {
            rw_lock();
            if (e->open) entry_put(e, 0, 0);
            rw_unlock();
            disarm_entry_pages(e->addr, e->size);
            free(arm);
            return;
        }
        rw_lock();
        open = e->open;
        rw_unlock();
        if (!open) { /* a fault closed it while the guard was set */
            disarm_entry_pages(e->addr, e->size);
            free(arm);
            return;
        }
    }
    free(arm);
}

void readwatch_rewrite(uint64_t addr, uint64_t size) {
    if (!g_readwatch_on || !size) return;
    uint64_t end = addr + size;
    if (end < addr) return;
    struct {
        uint64_t addr, size;
    } closed[READWATCH_CLOSE_MAX];
    uint32_t n = 0;
    rw_lock();
    for (uint32_t i = 0; i < READWATCH_ENTRIES; i++) {
        RwEntry* e = &g_rw_entries[i];
        if (!e->open) continue;
        const uint64_t eend = e->addr + e->size;
        if (e->addr < end && eend > addr) {
            g_rw_stats[e->kind].rw++;
            if (n < READWATCH_CLOSE_MAX) closed[n].addr = e->addr, closed[n].size = e->size, n++;
            entry_put(e, 0, 0);
        }
    }
    rw_unlock();
    for (uint32_t i = 0; i < n; i++) disarm_entry_pages(closed[i].addr, closed[i].size);
}

void readwatch_skip(uint64_t size, unsigned kind) {
    if (!g_readwatch_on) return;
    if (kind >= RW_N) kind = RW_OTHER;
    rw_lock();
    g_rw_stats[kind].out++;
    g_rw_stats[kind].bytes += size;
    g_rw_stats[kind].frag++;
    rw_unlock();
}

void readwatch_host_access(uint64_t addr, uint64_t size) {
    if (!g_readwatch_on || !size) return;
    uint64_t end = addr + size;
    if (end < addr) return;
    const uint64_t first_page = addr >> 12;
    const uint64_t last_page = (end - 1) >> 12;
    struct {
        uint64_t addr, size;
    } closed[READWATCH_CLOSE_MAX];
    uint32_t n = 0;
    rw_lock();
    for (uint32_t i = 0; i < READWATCH_ENTRIES; i++) {
        RwEntry* e = &g_rw_entries[i];
        if (!e->open) continue;
        const uint64_t eend = e->addr + e->size;
        if (e->addr < (last_page + 1) * READWATCH_PAGE_SIZE && eend > first_page * READWATCH_PAGE_SIZE) {
            if (e->addr < end && eend > addr)
                g_rw_stats[e->kind].rt++;
            else
                g_rw_stats[e->kind].lost++;
            if (n < READWATCH_CLOSE_MAX) closed[n].addr = e->addr, closed[n].size = e->size, n++;
            entry_put(e, 0, 0);
        }
    }
    rw_unlock();
    for (uint32_t i = 0; i < n; i++) disarm_entry_pages(closed[i].addr, closed[i].size);
}

int readwatch_fault(uint64_t addr, int is_write, int runtime) {
    if (!g_readwatch_on) return 0;
    const uint64_t page = addr >> 12;
    struct {
        uint64_t addr, size;
    } closed[READWATCH_CLOSE_MAX];
    uint32_t n = 0;
    int handled;
    rw_lock();
    handled = page_find(page) != NULL;
    if (handled) {
        RwEntry* holder = NULL;
        for (uint32_t i = 0; i < READWATCH_ENTRIES && !holder; i++) {
            RwEntry* e = &g_rw_entries[i];
            if (e->open && e->addr <= addr && addr - e->addr < e->size) holder = e;
        }
        if (holder) {
            ReadWatchCounts* c = &g_rw_stats[holder->kind];
            if (runtime)
                c->rt++;
            else if (is_write)
                c->cpu_w++;
            else
                c->cpu_r++;
        } else
            g_rw_shared++;
        for (uint32_t i = 0; i < READWATCH_ENTRIES; i++) {
            RwEntry* e = &g_rw_entries[i];
            if (!e->open) continue;
            const uint64_t eend = e->addr + e->size;
            if (e->addr < (page << 12) + READWATCH_PAGE_SIZE && eend > (page << 12)) {
                if (e != holder) g_rw_stats[e->kind].lost++;
                if (n < READWATCH_CLOSE_MAX) closed[n].addr = e->addr, closed[n].size = e->size, n++;
                entry_put(e, page, 1);
            }
        }
    }
    rw_unlock();
    if (!handled) return 0;
    for (uint32_t i = 0; i < n; i++) disarm_entry_pages(closed[i].addr, closed[i].size);
    readwatch_disarm_page(page); /* the OS took this page's guard; a backend line keeps the fake equal */
    return 1;
}

static size_t line_add(char* out, size_t size, size_t used, const char* fmt, ...) {
    if (used + 1 >= size) return used;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(out + used, size - used, fmt, ap);
    va_end(ap);
    if (n < 0) return used;
    if ((size_t)n >= size - used) return size - 1;
    return used + (size_t)n;
}

size_t readwatch_line(char* out, size_t size) {
    static const char* const names[RW_N] = {"rw_xfb", "rw_draw_storage", "rw_dispatch", "rw_atlas", "rw_other"};
    if (!out || size < 1) return 0;
    out[0] = 0;
    rw_lock();
    size_t used = line_add(out, size, 0, "perf-read:");
    for (unsigned k = 0; k < RW_N; k++) {
        const ReadWatchCounts* c = &g_rw_stats[k];
        used = line_add(out, size, used,
                        " %s: out=%llu KB=%llu cpu_r=%llu cpu_w=%llu rt=%llu rw=%llu lost=%llu frag=%llu",
                        names[k], (unsigned long long)c->out, (unsigned long long)(c->bytes / 1024),
                        (unsigned long long)c->cpu_r, (unsigned long long)c->cpu_w, (unsigned long long)c->rt,
                        (unsigned long long)c->rw, (unsigned long long)c->lost, (unsigned long long)c->frag);
    }
    used = line_add(out, size, used, " shared=%llu ignored=%llu open=%u", (unsigned long long)g_rw_shared,
                    (unsigned long long)g_rw_ignored, g_rw_open);
    memset(g_rw_stats, 0, sizeof g_rw_stats);
    g_rw_shared = 0;
    g_rw_ignored = 0;
    rw_unlock();
    return used;
}

void readwatch_present(void) {
    if (!g_readwatch_on) return;
    if (__atomic_add_fetch(&g_rw_present, 1, __ATOMIC_RELAXED) % READWATCH_WINDOW) return;
    char line[READWATCH_LINE_SIZE];
    readwatch_line(line, sizeof line);
    LOG("%s\n", line);
}

void readwatch_counts(unsigned kind, ReadWatchCounts* out) {
    if (!out) return;
    if (kind >= RW_N) {
        memset(out, 0, sizeof *out);
        return;
    }
    rw_lock();
    *out = g_rw_stats[kind];
    rw_unlock();
}
void readwatch_totals(uint64_t* shared, uint64_t* ignored, unsigned* open) {
    rw_lock();
    if (shared) *shared = g_rw_shared;
    if (ignored) *ignored = g_rw_ignored;
    if (open) *open = g_rw_open;
    rw_unlock();
}
void readwatch_reset(void) {
    rw_lock();
    table_clear();
    rw_unlock();
}

#if !defined(SNX_READWATCH_TEST) && defined(_WIN32)
/* the page's host pointer: guest memory is g_mem + the guest CPU address */
static void* host_page(uint64_t page) { return (void*)(g_mem + (page << 12)); }

int readwatch_arm_page(uint64_t page) {
    MEMORY_BASIC_INFORMATION mbi;
    void* host = host_page(page);
    if (VirtualQuery(host, &mbi, sizeof mbi) != sizeof mbi) {
        LOG("perf-read: query of page %p failed, error %lu, not armed\n", host, (unsigned long)GetLastError());
        return 0;
    }
    DWORD old;
    if (!VirtualProtect(host, READWATCH_PAGE_SIZE, mbi.Protect | PAGE_GUARD, &old)) {
        LOG("perf-read: guard of page %p failed, error %lu, not armed\n", host, (unsigned long)GetLastError());
        return 0;
    }
    return 1;
}
void readwatch_disarm_page(uint64_t page) {
    MEMORY_BASIC_INFORMATION mbi;
    void* host = host_page(page);
    if (VirtualQuery(host, &mbi, sizeof mbi) != sizeof mbi) {
        LOG("perf-read: query of page %p failed, error %lu, guard kept\n", host, (unsigned long)GetLastError());
        return;
    }
    if (!(mbi.Protect & PAGE_GUARD)) return;
    DWORD old;
    if (!VirtualProtect(host, READWATCH_PAGE_SIZE, mbi.Protect & ~PAGE_GUARD, &old))
        LOG("perf-read: guard removal of page %p failed, error %lu, guard kept\n", host, (unsigned long)GetLastError());
}

static LONG CALLBACK readwatch_handler(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* r = info->ExceptionRecord;
    if (r->ExceptionCode != STATUS_GUARD_PAGE_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    const uint64_t host = (uint64_t)r->ExceptionInformation[1];
    const uint64_t mem = (uint64_t)(uintptr_t)g_mem;
    if (host < mem || host >= mem + AS_SIZE) return EXCEPTION_CONTINUE_SEARCH;
    const int is_write = r->ExceptionInformation[0] == 1;
    if (!readwatch_fault(host - mem, is_write, tls_thread == NULL)) return EXCEPTION_CONTINUE_SEARCH;
    return EXCEPTION_CONTINUE_EXECUTION;
}

void readwatch_start(int on) {
    if (!on) return;
    table_clear();
    AddVectoredExceptionHandler(1, readwatch_handler);
    g_readwatch_on = 1;
}
#elif defined(SNX_READWATCH_TEST)
#ifndef SNX_READWATCH_TEST_FAKE /* the host test supplies its own page backend */
int readwatch_arm_page(uint64_t page) {
    (void)page;
    return 1;
}
void readwatch_disarm_page(uint64_t page) { (void)page; }
#endif
void readwatch_start(int on) { g_readwatch_on = on; }
#else
int readwatch_arm_page(uint64_t page) {
    (void)page;
    return 1;
}
void readwatch_disarm_page(uint64_t page) { (void)page; }
void readwatch_start(int on) {
    if (on) LOG("perf-read: not supported on this host\n");
    g_readwatch_on = 0;
}
#endif

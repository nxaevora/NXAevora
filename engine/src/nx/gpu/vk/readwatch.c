/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The table of landed results whose guest pages PAGE_GUARD watches, its lock, and the line. The backend guards one
   page; the Windows part also has the vectored handler that counts a guard fault, closes a result, and re-guards the
   fault page after one instruction. */
#include "nx/gpu/vk/readwatch.h"
#include "nx/runtime/platform/log.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#if !defined(SNX_READWATCH_TEST)
#include "nx/runtime/platform/plat.h"
#endif
#if !defined(SNX_READWATCH_TEST) && defined(_WIN32)
#include "nx/memory/mem.h"
#include <windows.h>
#endif
#if defined(SNX_READWATCH_TEST)
uint64_t plat_ns(void);
#if defined(__GNUC__)
__attribute__((weak)) uint64_t plat_ns(void) { return 0; }
#endif
#endif

#define RW_PAGE_EMPTY (~0ull)

int g_readwatch_on;
int g_readwatch_bind = RW_OTHER;

static ReadWatchCounts g_rw_stats[RW_N];
static uint64_t g_rw_shared, g_rw_stray, g_rw_unarmed, g_rw_ignored;
static uint64_t g_rw_fault_guest, g_rw_fault_rt, g_rw_steps;
static unsigned g_rw_open;
static unsigned g_rw_present;
static uint64_t g_rw_window_start, g_rw_line_ns;
static int g_rw_window_set;
static uint32_t g_rw_page_count;
static int g_rw_refused_logged;

typedef struct RwEntry {
    uint64_t addr; /* the guest CPU address of the result, as gmmu_run translates it once */
    uint32_t size;
    uint32_t present; /* the present number when it landed */
    uint8_t kind;
    uint8_t open;
    uint8_t rt_seen; /* the runtime already added this entry's first rt */
} RwEntry;

typedef struct RwPage {
    uint64_t page; /* a guest CPU page number, RW_PAGE_EMPTY when free */
    uint16_t entries[READWATCH_PAGE_ENTRIES]; /* the indices of the open entries that cover the page */
    uint16_t refs;                            /* how many of those entries are open */
    uint16_t paused;                          /* the runtime brackets over this page now */
    uint8_t armed;
} RwPage;

static RwEntry g_rw_entries[READWATCH_ENTRIES];
static RwPage g_rw_pages[READWATCH_PAGES];
static uint32_t g_rw_entry_hint;
static volatile int g_rw_lock;

/* the pages this thread re-guards after one instruction: a fault adds them, the single step takes them */
static _Thread_local uint64_t g_step_pages[READWATCH_STEP_PAGES];
static _Thread_local unsigned g_step_count;

static void rw_lock(void) {
    while (__atomic_test_and_set(&g_rw_lock, __ATOMIC_ACQUIRE)) continue;
}
static void rw_unlock(void) { __atomic_clear(&g_rw_lock, __ATOMIC_RELEASE); }

static uint32_t page_hash(uint64_t page) {
    return (uint32_t)((page * 0x9E3779B97F4A7C15ull) >> 50) & (READWATCH_PAGES - 1);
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
    uint32_t i = page_hash(page);
    for (uint32_t n = 0; n < READWATCH_PAGES; n++) {
        RwPage* p = &g_rw_pages[i];
        if (p->page == page) return p;
        if (p->page == RW_PAGE_EMPTY) {
            p->page = page;
            p->refs = 0;
            p->paused = 0;
            p->armed = 0;
            g_rw_page_count++;
            return p;
        }
        i = (i + 1) & (READWATCH_PAGES - 1);
    }
    return NULL;
}
/* Backward-shift deletion: later entries of the probe cluster move into the hole. A full table ends the scan at
   the deleted slot. Caller holds rw_lock. */
static void page_remove_slot(uint32_t deleted) {
    uint32_t hole = deleted;
    uint32_t probe = deleted;
    for (uint32_t n = 0; n < READWATCH_PAGES; n++) {
        probe = (probe + 1) & (READWATCH_PAGES - 1);
        if (probe == deleted) break;
        RwPage* next = &g_rw_pages[probe];
        if (next->page == RW_PAGE_EMPTY) break;
        const uint32_t home = page_hash(next->page);
        int move;
        if (hole <= probe)
            move = home <= hole || home > probe;
        else
            move = home <= hole && home > probe;
        if (move) {
            g_rw_pages[hole] = g_rw_pages[probe];
            hole = probe;
        }
    }
    g_rw_pages[hole].page = RW_PAGE_EMPTY;
    g_rw_pages[hole].refs = 0;
    g_rw_pages[hole].paused = 0;
    g_rw_pages[hole].armed = 0;
    g_rw_page_count--;
}
static void page_remove(uint64_t page) {
    uint32_t i = page_hash(page);
    for (uint32_t n = 0; n < READWATCH_PAGES; n++) {
        if (g_rw_pages[i].page == page) {
            page_remove_slot(i);
            return;
        }
        if (g_rw_pages[i].page == RW_PAGE_EMPTY) return;
        i = (i + 1) & (READWATCH_PAGES - 1);
    }
}
/* Remove entry idx from the page record. The last entry removes the guard while the lock is held, then the
   record. Caller holds rw_lock. */
static void page_drop_entry(RwPage* p, uint16_t idx) {
    for (uint16_t i = 0; i < p->refs; i++) {
        if (p->entries[i] != idx) continue;
        p->entries[i] = p->entries[--p->refs];
        if (p->refs) return;
        if (p->paused) return; /* the record stays until the runtime's bracket ends */
        const uint64_t page = p->page;
        if (p->armed) {
            readwatch_disarm_page(page);
            p->armed = 0;
        }
        page_remove(page);
        return;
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
/* Close one open entry: remove it from each page record it covers; a page with no entry left loses its guard.
   Caller holds rw_lock. */
static void entry_close(RwEntry* e) {
    const uint16_t idx = (uint16_t)(e - g_rw_entries);
    const uint64_t end = e->addr + e->size;
    for (uint64_t page = e->addr >> 12, last = (end - 1) >> 12; page <= last; page++) {
        RwPage* p = page_find(page);
        if (p) page_drop_entry(p, idx);
    }
    e->open = 0;
    g_rw_open--;
}
/* Count a refused landing and say whether this refusal writes the one line of the window. Caller holds rw_lock. */
static int refuse_count(void) {
    g_rw_ignored++;
    if (g_rw_refused_logged) return 0;
    g_rw_refused_logged = 1;
    return 1;
}
/* Add a page to the thread's pending re-guard. A page past the array counts unarmed. Caller holds rw_lock. */
static void step_add(uint64_t page) {
    if (g_step_count < READWATCH_STEP_PAGES)
        g_step_pages[g_step_count++] = page;
    else
        g_rw_unarmed++;
}
static void table_clear(void) {
    memset(g_rw_entries, 0, sizeof g_rw_entries);
    for (uint32_t i = 0; i < READWATCH_PAGES; i++) g_rw_pages[i].page = RW_PAGE_EMPTY;
    memset(g_rw_stats, 0, sizeof g_rw_stats);
    g_rw_shared = g_rw_stray = g_rw_unarmed = g_rw_ignored = 0;
    g_rw_fault_guest = g_rw_fault_rt = g_rw_steps = 0;
    g_rw_open = 0;
    g_rw_present = 0;
    g_rw_window_start = g_rw_line_ns = 0;
    g_rw_window_set = 0;
    g_rw_page_count = 0;
    g_rw_entry_hint = 0;
    g_rw_refused_logged = 0;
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

int readwatch_step(void) {
    if (!g_step_count) return 0;
    int guarded = 0;
    rw_lock();
    for (unsigned i = 0; i < g_step_count; i++) {
        const uint64_t page = g_step_pages[i];
        RwPage* p = page_find(page);
        if (!p || !p->refs || p->armed || p->paused) continue;
        p->armed = 1;
        if (readwatch_arm_page(page))
            guarded = 1;
        else
            p->armed = 0;
    }
    if (guarded) g_rw_steps++;
    g_step_count = 0;
    rw_unlock();
    return 1;
}

void readwatch_arm(uint64_t addr, uint64_t size, unsigned kind) {
    if (!g_readwatch_on || !size || size > 0xFFFFFFFFull) return;
    if (kind >= RW_N) kind = RW_OTHER;
    const uint64_t end = addr + size;
    if (end < addr) return;
    const uint64_t first = addr >> 12, last = (end - 1) >> 12;
    int log_line;
    rw_lock();
    RwEntry* e = entry_alloc();
    if (!e) {
        log_line = refuse_count();
        rw_unlock();
        if (log_line) LOG("perf-read: the result table is full, a result was not guarded\n");
        return;
    }
    uint64_t new_records = 0;
    int refused = 0;
    for (uint64_t page = first; page <= last; page++) {
        RwPage* p = page_find(page);
        if (!p)
            new_records++;
        else if ((unsigned)p->refs >= READWATCH_PAGE_ENTRIES) {
            refused = 1;
            break;
        }
    }
    if (!refused && new_records > (uint64_t)(READWATCH_PAGES - g_rw_page_count)) refused = 1;
    if (refused) {
        log_line = refuse_count();
        rw_unlock();
        if (log_line) LOG("perf-read: the page table cannot hold a result, it was not guarded\n");
        return;
    }
    const uint16_t idx = (uint16_t)(e - g_rw_entries);
    e->addr = addr;
    e->size = (uint32_t)size;
    e->present = __atomic_load_n(&g_rw_present, __ATOMIC_RELAXED);
    e->kind = (uint8_t)kind;
    e->open = 1;
    e->rt_seen = 0;
    g_rw_open++;
    uint64_t failed_page = 0;
    int failed = 0;
    for (uint64_t page = first; page <= last; page++) {
        RwPage* p = page_add(page);
        if (!p) {
            failed_page = page;
            failed = 1;
            break;
        }
        const int was_armed = p->armed;
        p->entries[p->refs++] = idx;
        if (was_armed || p->paused) continue;
        p->armed = 1;
        if (readwatch_arm_page(page)) continue;
        p->refs--;
        p->armed = 0;
        if (!p->refs) page_remove(page);
        failed_page = page;
        failed = 1;
        break;
    }
    if (failed) {
        for (uint64_t page = first; page <= last; page++) {
            RwPage* p = page_find(page);
            if (p) page_drop_entry(p, idx);
        }
        e->open = 0;
        g_rw_open--;
        log_line = refuse_count();
        rw_unlock();
        if (log_line)
            LOG("perf-read: the guard of page %llu failed, a result was not guarded\n",
                (unsigned long long)failed_page);
        return;
    }
    g_rw_stats[kind].out++;
    g_rw_stats[kind].bytes += size;
    rw_unlock();
}

void readwatch_rewrite(uint64_t addr, uint64_t size) {
    if (!g_readwatch_on || !size) return;
    const uint64_t end = addr + size;
    if (end < addr) return;
    const uint64_t first = addr >> 12, last = (end - 1) >> 12;
    rw_lock();
    for (uint64_t page = first; page <= last; page++) {
        for (;;) {
            RwPage* p = page_find(page);
            if (!p) break;
            RwEntry* hit = NULL;
            for (uint16_t k = 0; k < p->refs; k++) {
                RwEntry* e = &g_rw_entries[p->entries[k]];
                const uint64_t eend = e->addr + e->size;
                if (e->open && e->addr < end && eend > addr) {
                    hit = e;
                    break;
                }
            }
            if (!hit) break;
            g_rw_stats[hit->kind].rw++;
            entry_close(hit);
        }
    }
    rw_unlock();
}

/* The runtime starts its own read or write of guest CPU memory: a page with a record loses its guard for the
   bracket, its entries stay open. Caller holds no lock. */
void readwatch_runtime_begin(uint64_t addr, uint64_t size) {
    if (!g_readwatch_on || !size) return;
    const uint64_t end = addr + size;
    if (end < addr) return;
    const uint64_t first = addr >> 12, last = (end - 1) >> 12;
    rw_lock();
    for (uint64_t page = first; page <= last; page++) {
        RwPage* p = page_find(page);
        if (!p) continue;
        if (!p->paused && p->refs && p->armed) {
            readwatch_disarm_page(page);
            p->armed = 0;
        }
        p->paused++;
    }
    rw_unlock();
}

/* The runtime's access is done: the pages that still have entries get their guard back, a page with none loses its
   record. A page with no begin is a caller fault: one line, no change. Caller holds no lock. */
void readwatch_runtime_end(uint64_t addr, uint64_t size) {
    if (!g_readwatch_on || !size) return;
    const uint64_t end = addr + size;
    if (end < addr) return;
    const uint64_t first = addr >> 12, last = (end - 1) >> 12;
    int bad = 0;
    uint64_t bad_page = 0;
    rw_lock();
    for (uint64_t page = first; page <= last; page++) {
        RwPage* p = page_find(page);
        if (!p) continue;
        if (!p->paused) {
            if (!bad) {
                bad = 1;
                bad_page = page;
            }
            continue;
        }
        p->paused--;
        if (p->paused) continue;
        if (!p->refs) {
            if (p->armed) {
                readwatch_disarm_page(page);
                p->armed = 0;
            }
            page_remove(page);
            continue;
        }
        if (p->armed) continue;
        p->armed = 1;
        if (!readwatch_arm_page(page)) p->armed = 0;
    }
    rw_unlock();
    if (bad) LOG("perf-read: runtime end of page %llu has no begin\n", (unsigned long long)bad_page);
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
    const uint64_t end = addr + size;
    if (end < addr) return;
    const uint64_t first = addr >> 12, last = (end - 1) >> 12;
    rw_lock();
    for (uint64_t page = first; page <= last; page++) {
        for (;;) {
            RwPage* p = page_find(page);
            if (!p || !p->refs) break;
            RwEntry* e = &g_rw_entries[p->entries[0]];
            const uint64_t eend = e->addr + e->size;
            if (e->addr < end && eend > addr)
                g_rw_stats[e->kind].rt++;
            else
                g_rw_stats[e->kind].lost++;
            entry_close(e);
        }
    }
    rw_unlock();
}

/* 1 when addr is a guest address; the host test has no g_mem and treats every address as guest memory */
static int guest_has(uint64_t addr) {
#if !defined(SNX_READWATCH_TEST) && defined(_WIN32)
    return addr < AS_SIZE;
#else
    (void)addr;
    return 1;
#endif
}

ReadWatchFault readwatch_fault(uint64_t addr, int is_write, int runtime) {
    if (!g_readwatch_on || !guest_has(addr)) return RW_FAULT_NOT_OURS;
    const uint64_t page = addr >> 12;
    ReadWatchFault result;
    rw_lock();
    if (runtime)
        g_rw_fault_rt++;
    else
        g_rw_fault_guest++;
    RwPage* p = page_find(page);
    if (!p) {
        g_rw_stray++;
        rw_unlock();
        return RW_FAULT_DONE;
    }
    p->armed = 0; /* the OS removed the guard of the fault page */
    RwEntry* holder = NULL;
    for (uint16_t k = 0; k < p->refs; k++) {
        RwEntry* e = &g_rw_entries[p->entries[k]];
        if (e->open && e->addr <= addr && addr - e->addr < e->size) {
            holder = e;
            break;
        }
    }
    if (!holder) {
        if (!runtime) g_rw_shared++;
        result = RW_FAULT_STEP;
    } else if (runtime) {
        if (!holder->rt_seen) {
            holder->rt_seen = 1;
            g_rw_stats[holder->kind].rt++;
        }
        result = RW_FAULT_STEP;
    } else {
        if (is_write)
            g_rw_stats[holder->kind].cpu_w++;
        else
            g_rw_stats[holder->kind].cpu_r++;
        entry_close(holder);
        RwPage* q = page_find(page);
        result = q && q->refs ? RW_FAULT_STEP : RW_FAULT_DONE;
    }
    if (result == RW_FAULT_STEP) step_add(page);
    rw_unlock();
    return result;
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

int readwatch_window_due(uint64_t now_ns) {
    if (!g_rw_window_set) {
        g_rw_window_set = 1;
        g_rw_window_start = now_ns;
        if (!g_rw_line_ns) g_rw_line_ns = now_ns;
        return 0;
    }
    if (now_ns - g_rw_window_start < READWATCH_WINDOW_NS) return 0;
    g_rw_window_start = now_ns;
    return 1;
}

size_t readwatch_line(char* out, size_t size) {
    static const char* const names[RW_N] = {"rw_xfb", "rw_draw_storage", "rw_dispatch", "rw_atlas", "rw_other"};
    if (!out || size < 1) return 0;
    out[0] = 0;
    const uint64_t now = plat_ns();
    rw_lock();
    const uint64_t window_ns = g_rw_line_ns && now > g_rw_line_ns ? now - g_rw_line_ns : 0;
    g_rw_line_ns = now;
    size_t used = line_add(out, size, 0, "perf-read:");
    for (unsigned k = 0; k < RW_N; k++) {
        const ReadWatchCounts* c = &g_rw_stats[k];
        used = line_add(out, size, used,
                        " %s: out=%llu KB=%llu cpu_r=%llu cpu_w=%llu rt=%llu rw=%llu lost=%llu frag=%llu",
                        names[k], (unsigned long long)c->out, (unsigned long long)(c->bytes / 1024),
                        (unsigned long long)c->cpu_r, (unsigned long long)c->cpu_w, (unsigned long long)c->rt,
                        (unsigned long long)c->rw, (unsigned long long)c->lost, (unsigned long long)c->frag);
    }
    used = line_add(out, size, used, " shared=%llu stray=%llu unarmed=%llu ignored=%llu open=%u",
                    (unsigned long long)g_rw_shared, (unsigned long long)g_rw_stray,
                    (unsigned long long)g_rw_unarmed, (unsigned long long)g_rw_ignored, g_rw_open);
    used = line_add(out, size, used, " faults_guest=%llu faults_rt=%llu steps=%llu window_ms=%llu",
                    (unsigned long long)g_rw_fault_guest, (unsigned long long)g_rw_fault_rt,
                    (unsigned long long)g_rw_steps, (unsigned long long)(window_ns / 1000000ull));
    memset(g_rw_stats, 0, sizeof g_rw_stats);
    g_rw_shared = g_rw_stray = g_rw_unarmed = g_rw_ignored = 0;
    g_rw_fault_guest = g_rw_fault_rt = g_rw_steps = 0;
    g_rw_refused_logged = 0;
    rw_unlock();
    return used;
}

void readwatch_present(void) {
    if (!g_readwatch_on) return;
    __atomic_add_fetch(&g_rw_present, 1, __ATOMIC_RELAXED);
    if (!readwatch_window_due(plat_ns())) return;
    char line[READWATCH_LINE_SIZE];
    readwatch_line(line, sizeof line);
    LOG("%s\n", line);
}

void readwatch_exit(void) {
    if (!g_readwatch_on) return;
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
    g_step_count = 0;
    rw_unlock();
}

#if !defined(SNX_READWATCH_TEST) && defined(_WIN32)
#define RW_TRAP_FLAG 0x100u /* the x86 trap flag: one instruction, then STATUS_SINGLE_STEP */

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
    const uint64_t mem = (uint64_t)(uintptr_t)g_mem;
    if (r->ExceptionCode == STATUS_GUARD_PAGE_VIOLATION) {
        const uint64_t host = (uint64_t)r->ExceptionInformation[1];
        if (host < mem || host >= mem + AS_SIZE) return EXCEPTION_CONTINUE_SEARCH;
        const int is_write = r->ExceptionInformation[0] == 1;
        const ReadWatchFault fault = readwatch_fault(host - mem, is_write, tls_thread == NULL);
        if (fault == RW_FAULT_NOT_OURS) return EXCEPTION_CONTINUE_SEARCH;
        if (fault == RW_FAULT_STEP) info->ContextRecord->EFlags |= RW_TRAP_FLAG;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (r->ExceptionCode == STATUS_SINGLE_STEP) {
        if (readwatch_step()) {
            info->ContextRecord->EFlags &= ~(DWORD)RW_TRAP_FLAG;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }
    return EXCEPTION_CONTINUE_SEARCH;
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

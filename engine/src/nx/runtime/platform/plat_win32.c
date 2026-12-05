/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The platform layer on Windows: threads, condition variables, the guest's address space with its write watch, file
   reads and maps, the environment and the crash handler (plat_sdl.c has the clocks, sleeping,
   libraries and path queries). Paths are UTF-8, converted to wide for the W functions (the
   manifest's UTF-8 code page makes the A functions and the CRT take UTF-8 too) */
#include "nx/runtime/platform/plat.h"
#include "nx/runtime/main.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat_unit.h"
#include <SDL3/SDL_thread.h>
#include <errno.h>
#include <io.h>
#include <psapi.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define STACK_GUARANTEE 32768 /* room for the crash report after a stack overflow */
#define GUARANTEE_MIN_THREAD ((size_t)256 << 10)

/* ================================================================ timer resolution */
/* The scheduler's default tick is 15.6 ms: asked once for 1 ms before the first timed wait (plat_sleep_ns's
   high-resolution timer needs none). winmm is loaded here so the runtime doesn't link it */
static int g_period_asked;
static void timer_period_1ms(void) {
    HMODULE winmm;
    if (__atomic_load_n(&g_period_asked, __ATOMIC_ACQUIRE) || __atomic_exchange_n(&g_period_asked, 1, __ATOMIC_ACQ_REL))
        return;
    winmm = LoadLibraryW(L"winmm.dll");
    if (winmm) {
        FARPROC f = GetProcAddress(winmm, "timeBeginPeriod");
        UINT(WINAPI * begin)(UINT);
        if (f) {
            memcpy(&begin, &f, sizeof begin);
            begin(1);
        }
    }
}

/* ================================================================ condition variables */
void pc_init(PCond* c) { InitializeConditionVariable(&c->c); }
/* the wait hook (PERF-32) times the call: a wake that finds a sleeper is a system call */
#define PC_WAKE_TIMED(call)                                                                                            \
    do {                                                                                                               \
        const PmWaitHook* h = __atomic_load_n(&g_pm_hook, __ATOMIC_ACQUIRE);                                           \
        if (!h) {                                                                                                      \
            call;                                                                                                      \
            break;                                                                                                     \
        }                                                                                                              \
        const u64 t0 = h->now();                                                                                       \
        call;                                                                                                          \
        h->note(PMW_WAKE, __builtin_return_address(0), h->now() - t0);                                                 \
    } while (0)
void pc_signal(PCond* c) { PC_WAKE_TIMED(WakeConditionVariable(&c->c)); }
void pc_broadcast(PCond* c) { PC_WAKE_TIMED(WakeAllConditionVariable(&c->c)); }
static int cond_wait(PCond* c, PMutex* m, i64 timeout_ns) {
    DWORD ms = INFINITE;
    if (timeout_ns >= 0) {
        /* whole milliseconds rounded up, in u64 so a timeout near INT64_MAX can't overflow, and kept below INFINITE
           so a long timeout neither wraps in the DWORD nor becomes a wait without end */
        u64 r = (u64)timeout_ns / 1000000u + ((u64)timeout_ns % 1000000u != 0);
        ms = r >= (u64)INFINITE ? INFINITE - 1 : (DWORD)r;
        timer_period_1ms();
    }
    if (SleepConditionVariableSRW(&c->c, &m->l, ms, 0)) return 0;
    return GetLastError() == ERROR_TIMEOUT;
}
/* the wait noted while it lasts, for a hang report (pm_waits) */
int pc_wait(PCond* c, PMutex* m, i64 timeout_ns) {
    int r;
    const PmWaitHook* h = __atomic_load_n(&g_pm_hook, __ATOMIC_ACQUIRE);
    const u64 t0 = h ? h->now() : 0;
    pm_wait_note(m, __builtin_return_address(0), 1);
    r = cond_wait(c, m, timeout_ns);
    pm_wait_note(NULL, NULL, 0);
    if (h) h->note(PMW_COND, __builtin_return_address(0), h->now() - t0);
    return r;
}

/* ================================================================ threads */
typedef struct {
    PThreadFn fn;
    void* arg;
    int guarantee;
} ThreadStart;

static DWORD WINAPI thread_start(LPVOID p) {
    ThreadStart s = *(ThreadStart*)p;
    free(p);
    if (s.guarantee) {
        ULONG g = STACK_GUARANTEE;
        SetThreadStackGuarantee(&g);
    }
    s.fn(s.arg);
    SDL_CleanupTLS(); /* SDL's per-thread state, plat_sleep_ns's waitable timer among it */
    return 0;
}

int plat_thread(PThreadFn fn, void* arg, size_t stack) {
    ThreadStart* s = malloc(sizeof *s);
    HANDLE h;
    if (!s) return -1;
    s->fn = fn;
    s->arg = arg;
    s->guarantee = stack == 0 || stack >= GUARANTEE_MIN_THREAD;
    h = CreateThread(NULL, stack, thread_start, s, stack ? STACK_SIZE_PARAM_IS_A_RESERVATION : 0, NULL);
    if (!h) {
        DWORD why = GetLastError(); /* the reason, for what the caller says */
        free(s);
        SetLastError(why);
        return -1;
    }
    if (g_settings.profiler) plat_prof_add_thread(h); /* the profiler takes its own handle */
    CloseHandle(h);
    return 0;
}
void plat_thread_exit(void) {
    SDL_CleanupTLS();
    ExitThread(0);
}
int plat_cpus(int* ids, int max) {
    (void)ids;
    (void)max;
    return 0;
}
void plat_thread_cpus(const int* ids, int n) {
    (void)ids;
    (void)n;
}
typedef LONG(WINAPI* RtlGetVersionFn)(RTL_OSVERSIONINFOW*);
void plat_system_info(char* out, size_t cap) {
    static const char key[] = "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    char os[128], release[32] = {0}, cpu[128] = {0}, *c = cpu;
    DWORD size;
    size_t n;
    MEMORYSTATUSEX m = {.dwLength = sizeof m};
    /* GetVersionEx answers what the manifest declares; ntdll's RtlGetVersion the real version */
    RTL_OSVERSIONINFOW v = {.dwOSVersionInfoSize = sizeof v};
    RtlGetVersionFn get =
        (RtlGetVersionFn)(void (*)(void))GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    if (!get || get(&v)) memset(&v, 0, sizeof v);
    size = sizeof release; /* "23H2", from Windows 10 20H2 on */
    if (RegGetValueA(HKEY_LOCAL_MACHINE, key, "DisplayVersion", RRF_RT_REG_SZ, NULL, release, &size)) release[0] = 0;
    /* Windows 11 kept the version 10.0, and its registry's ProductName still says Windows 10 */
    if (v.dwMajorVersion == 10)
        snprintf(os, sizeof os, "Windows %s%s%s (10.0.%lu)", v.dwBuildNumber >= 22000 ? "11" : "10",
                 release[0] ? " " : "", release, (unsigned long)v.dwBuildNumber);
    else
        snprintf(os, sizeof os, "Windows %lu.%lu.%lu", (unsigned long)v.dwMajorVersion, (unsigned long)v.dwMinorVersion,
                 (unsigned long)v.dwBuildNumber);
    size = sizeof cpu;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString",
                     RRF_RT_REG_SZ, NULL, cpu, &size))
        cpu[0] = 0;
    while (*c == ' ') c++; /* some CPUs pad their brand string */
    for (n = strlen(c); n && c[n - 1] == ' '; n--) c[n - 1] = 0;
    if (!GlobalMemoryStatusEx(&m)) m.ullTotalPhys = 0;
    snprintf(out, cap, "%s%s%s, %lu threads, %llu GB RAM", os, *c ? ", " : "", c,
             (unsigned long)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS),
             (unsigned long long)((m.ullTotalPhys + (512ull << 20)) >> 30));
}
void plat_yield(void) {
    const PmWaitHook* h = __atomic_load_n(&g_pm_hook, __ATOMIC_ACQUIRE); /* PERF-32 */
    const u64 t0 = h ? h->now() : 0;
    SwitchToThread();
    if (h) h->note(PMW_YIELD, __builtin_return_address(0), h->now() - t0);
}
void plat_exit_now(int code) {
    fflush(NULL);
    /* not ExitProcess: DLL detach code (the video driver's) can wait on a lock one of the stopped threads held */
    TerminateProcess(GetCurrentProcess(), (UINT)code);
    _exit(code);
}

/* ================================================================ the guest's address space */
/* The reservation carries a write watch unless SNX_NO_WW is set: without it the caches hash guest memory to find
   changes (a third of Super Mario Odyssey's GPU thread) */
static u8* g_ww_base;
static u64 g_ww_size;

/* The placeholder layout needs VirtualAlloc2 and MapViewOfFile3 (Windows 10 1803 on): the reservation is one
   placeholder, split into WIN_UNIT units at their first commit, and g_unit_table keeps one record per unit (plat_unit.h) */
#define WIN_UNIT UNIT_BYTES /* the unit of the placeholder layout */
static u64* g_unit_table;
static u64** g_unit_hash; /* the per-page pool hashes of each view unit, NULL for the other units */
static u64 g_unit_count;
static HANDLE g_alias_section; /* the pool, made and mapped in the alias pool section below */
static u8* g_alias_mirror;
static u64 g_alias_size;
static int g_placeholder; /* the placeholder layout owns the reservation */
static int g_unit_ww;      /* the placeholder units carry a write watch */
static SRWLOCK g_unit_lock = SRWLOCK_INIT;

typedef LPVOID(WINAPI* VirtualAlloc2Fn)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER*, ULONG);
typedef PVOID(WINAPI* MapViewOfFile3Fn)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG,
                                        MEM_EXTENDED_PARAMETER*, ULONG);
typedef BOOL(WINAPI* UnmapViewOfFile2Fn)(HANDLE, PVOID, ULONG);
typedef DWORD(WINAPI* DiscardVirtualMemoryFn)(PVOID, SIZE_T);
typedef BOOL(WINAPI* WaitOnAddressFn)(volatile VOID*, PVOID, SIZE_T, DWORD);
typedef VOID(WINAPI* WakeByAddressAllFn)(PVOID);
static VirtualAlloc2Fn g_virtual_alloc2;
static MapViewOfFile3Fn g_map_view_of_file3;
static UnmapViewOfFile2Fn g_unmap_view_of_file2;
static DiscardVirtualMemoryFn g_discard_virtual_memory;
static WaitOnAddressFn g_wait_on_address;
static WakeByAddressAllFn g_wake_by_address_all;
static int g_memory_apis_loaded;

/* Find a newer API by name in kernelbase.dll, then kernel32.dll, so the build needs no new import library */
static FARPROC load_module_proc(HMODULE base, HMODULE kernel, const char* name) {
    FARPROC f = base ? GetProcAddress(base, name) : NULL;
    if (!f && kernel) f = GetProcAddress(kernel, name);
    return f;
}
/* Find the newer APIs by name, so the build needs no new import library (tests/win32_placeholder_probe.c did this) */
static void load_memory_apis(void) {
    HMODULE base, kernel;
    if (g_memory_apis_loaded) return;
    g_memory_apis_loaded = 1;
    base = GetModuleHandleW(L"kernelbase.dll");
    if (!base) base = LoadLibraryW(L"kernelbase.dll");
    kernel = GetModuleHandleW(L"kernel32.dll");
    if (!kernel) kernel = LoadLibraryW(L"kernel32.dll");
    g_virtual_alloc2 = (VirtualAlloc2Fn)(void*)load_module_proc(base, kernel, "VirtualAlloc2");
    g_map_view_of_file3 = (MapViewOfFile3Fn)(void*)load_module_proc(base, kernel, "MapViewOfFile3");
    g_unmap_view_of_file2 = (UnmapViewOfFile2Fn)(void*)load_module_proc(base, kernel, "UnmapViewOfFile2");
    g_discard_virtual_memory = (DiscardVirtualMemoryFn)(void*)load_module_proc(base, kernel, "DiscardVirtualMemory");
    g_wait_on_address = (WaitOnAddressFn)(void*)load_module_proc(base, kernel, "WaitOnAddress");
    g_wake_by_address_all = (WakeByAddressAllFn)(void*)load_module_proc(base, kernel, "WakeByAddressAll");
}

u64 plat_vm_page(void) {
    u64 page = 4096; /* VirtualAlloc commits and protects 4 KiB pages on every Windows system */
    const char* forced = getenv("SNX_HOST_PAGE");
    if (forced) { /* a larger power of two only: the host's pages can't be split */
        u64 v = strtoull(forced, NULL, 0);
        if (v > page && v <= (1u << 20) && !(v & (v - 1))) page = v;
    }
    return page;
}
u64 plat_alias_unit(void) { return WIN_UNIT; }
int plat_alias_offset(const u8* p, u64* off) {
    u64 base, at, idx, rec;
    if (!g_unit_table) return -1; /* no unit table: the reservation is not a placeholder */
    if (!p || !off) return -1;
    base = (u64)(uintptr_t)g_ww_base;
    at = (u64)(uintptr_t)p;
    if (at < base || at >= base + g_ww_size) return 1;
    idx = unit_index(base, at);
    AcquireSRWLockShared(&g_unit_lock);
    rec = g_unit_table[idx];
    ReleaseSRWLockShared(&g_unit_lock);
    if (unit_state(rec) != UNIT_VIEW) return 1;
    *off = (unit_section(rec) << UNIT_PAGE_SHIFT) + (at - (base + idx * UNIT_BYTES));
    return 0;
}

/* Split one unit out of a larger placeholder, so a replace can take exactly one unit */
static int split_placeholder_unit(u8* unit) {
    MEMORY_BASIC_INFORMATION info;
    if (VirtualQuery(unit, &info, sizeof info) != sizeof info) return -1;
    if ((u8*)info.AllocationBase == unit && info.RegionSize == WIN_UNIT) return 0;
    return VirtualFree(unit, WIN_UNIT, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) ? 0 : -1;
}
/* Replace one placeholder unit with a private allocation, watched for writes unless SNX_NO_WW is set */
static void* replace_placeholder_unit(u8* unit) {
    ULONG flags = MEM_RESERVE | MEM_REPLACE_PLACEHOLDER;
    if (g_unit_ww) flags |= MEM_WRITE_WATCH;
    return g_virtual_alloc2(NULL, unit, WIN_UNIT, flags, PAGE_NOACCESS, NULL, 0);
}
/* VirtualAlloc places a reservation at its 64 KiB allocation granularity, which covers SNX_HOST_PAGE up to that */
int plat_address_space(u64* mapped, u64* largest_free) {
    SYSTEM_INFO system;
    MEMORY_BASIC_INFORMATION region;
    const u8* at;
    u64 total = 0, hole = 0;
    GetSystemInfo(&system);
    at = (const u8*)system.lpMinimumApplicationAddress;
    while (at < (const u8*)system.lpMaximumApplicationAddress &&
           VirtualQuery(at, &region, sizeof region) == sizeof region) {
        if (region.State == MEM_FREE) {
            if (region.RegionSize > hole) hole = region.RegionSize;
        } else
            total += region.RegionSize; /* reserved or committed */
        at = (const u8*)region.BaseAddress + region.RegionSize;
    }
    if (!total) return 0;
    *mapped = total;
    *largest_free = hole;
    return 1;
}
u8* plat_vm_reserve(u64 size) {
    void* p = NULL;
    u64 rounded, units, table_bytes;
    load_memory_apis();
    if (g_virtual_alloc2 && g_map_view_of_file3) {
        if (g_placeholder) {
            errno = EBUSY;
            WARN("memory: refused a second reservation: the placeholder reservation exists\n");
            return NULL;
        }
        if (size > ~0ull - (WIN_UNIT - 1)) {
            errno = ENOMEM;
            WARN("memory: refused a reservation of %llu KB: the size overflows\n", (unsigned long long)(size >> 10));
            return NULL;
        }
        rounded = (size + WIN_UNIT - 1) & ~(u64)(WIN_UNIT - 1);
        p = g_virtual_alloc2(NULL, NULL, (SIZE_T)rounded, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, NULL, 0);
        if (!p) {
            DWORD why = GetLastError();
            errno = why == ERROR_NOT_ENOUGH_MEMORY || why == ERROR_COMMITMENT_LIMIT ? ENOMEM : EINVAL;
            WARN("memory: could not reserve the placeholder of %llu KB (error %lu)\n",
                 (unsigned long long)(rounded >> 10), (unsigned long)why);
            return NULL;
        }
        units = rounded / WIN_UNIT;
        table_bytes = units * sizeof *g_unit_table;
        g_unit_table = (units > (u64)SIZE_MAX / sizeof *g_unit_table)
                           ? NULL
                           : VirtualAlloc(NULL, (SIZE_T)table_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!g_unit_table) {
            DWORD why = GetLastError();
            VirtualFree(p, 0, MEM_RELEASE);
            errno = ENOMEM;
            WARN("memory: could not allocate the unit table of %llu units (error %lu)\n",
                 (unsigned long long)units, (unsigned long)why);
            return NULL;
        }
        memset(g_unit_table, 0, (size_t)table_bytes); /* placeholder in every unit */
        g_unit_hash = (units > (u64)SIZE_MAX / sizeof *g_unit_hash)
                          ? NULL
                          : VirtualAlloc(NULL, (SIZE_T)(units * sizeof *g_unit_hash), MEM_RESERVE | MEM_COMMIT,
                                         PAGE_READWRITE);
        if (!g_unit_hash) {
            DWORD why = GetLastError();
            VirtualFree(g_unit_table, 0, MEM_RELEASE);
            VirtualFree(p, 0, MEM_RELEASE);
            errno = ENOMEM;
            WARN("memory: could not allocate the view hash table of %llu units (error %lu)\n",
                 (unsigned long long)units, (unsigned long)why);
            return NULL;
        }
        memset(g_unit_hash, 0, (size_t)(units * sizeof *g_unit_hash)); /* no view yet */
        g_unit_ww = getenv("SNX_NO_WW") == NULL;
        g_ww_base = (u8*)p;
        g_ww_size = rounded;
        g_unit_count = units;
        g_placeholder = 1;
        LOG("memory: %llu KB reserved as a placeholder in %llu units\n", (unsigned long long)(rounded >> 10),
            (unsigned long long)units);
        return (u8*)p;
    }
    if (!getenv("SNX_NO_WW")) p = VirtualAlloc(NULL, (SIZE_T)size, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_NOACCESS);
    if (p) {
        g_ww_base = (u8*)p; /* mem_init runs before any thread that scans */
        g_ww_size = size;
        return (u8*)p;
    }
    p = VirtualAlloc(NULL, (SIZE_T)size, MEM_RESERVE, PAGE_NOACCESS);
    if (!p) { /* the reason in errno, as mmap's */
        DWORD why = GetLastError();
        errno = why == ERROR_NOT_ENOUGH_MEMORY || why == ERROR_COMMITMENT_LIMIT ? ENOMEM : EINVAL;
    }
    return (u8*)p;
}

void plat_thread_cpu(u64* kernel_ns, u64* user_ns) {
    FILETIME created, exited, k, u;
    *kernel_ns = *user_ns = 0;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &k, &u)) return;
    *kernel_ns = ((u64)k.dwHighDateTime << 32 | k.dwLowDateTime) * 100; /* 100 ns units */
    *user_ns = ((u64)u.dwHighDateTime << 32 | u.dwLowDateTime) * 100;
}
u64 plat_page_faults(void) {
    PROCESS_MEMORY_COUNTERS info;
    return GetProcessMemoryInfo(GetCurrentProcess(), &info, sizeof info) ? (u64)info.PageFaultCount : 0;
}

/* A 64-bit hash of one 4 KiB pool page, so a scan can tell a guest write through a view from no write: a golden-ratio
   multiply and an xor fold per eight-byte word. Bytes restored to an earlier value are not seen, as the content
   checks accept */
#define VIEW_HASH_SEED 0x9e3779b97f4a7c15ull /* 64 bits of the golden ratio */
/* A hash that a scan always reports: view_page_hash clears bit 63, so a stored value with it set never matches a real
   page's hash. A promoted private page that was written before the scan gets this value */
#define VIEW_HASH_FORCED (1ull << 63)
static u64 view_page_hash(const u8* p) {
    u64 h = VIEW_HASH_SEED, w, i;
    for (i = 0; i < UNIT_BYTES / UNIT_PAGES; i += sizeof w) {
        memcpy(&w, p + i, sizeof w);
        h = (h ^ w) * VIEW_HASH_SEED;
        h ^= h >> 32;
    }
    return h & ~VIEW_HASH_FORCED;
}
/* the most runs that one unit's changed pages can make: every other page */
#define VIEW_RUNS_MAX ((UNIT_PAGES + 1) / 2)
typedef struct {
    u64 at, bytes;
} ViewRun;
/* Collects the pages of view unit i in [lo, hi) whose pool bytes changed since the last scan: the stored hash is
   replaced, and consecutive pages make one run. The caller holds g_unit_lock shared, so the hash table stays
   allocated, and calls cb after the release (the lock is a leaf); a second scan can race on a page, as
   GetWriteWatch's reset does. Returns the run count */
static u32 view_scan_unit(u64 i, u64 unit, u64 lo, u64 hi, ViewRun runs[VIEW_RUNS_MAX]) {
    const u64 page_bytes = UNIT_BYTES / UNIT_PAGES;
    u64* hashes = g_unit_hash[i];
    u64 section = unit_section(g_unit_table[i]);
    u64 page;
    u32 n = 0;
    if (!hashes || !g_alias_mirror) return 0;
    for (page = lo; page < hi; page += page_bytes) {
        u64 k = (page - unit) >> UNIT_PAGE_SHIFT;
        const u8* bytes = g_alias_mirror + ((section << UNIT_PAGE_SHIFT) + (page - unit));
        u64 h = view_page_hash(bytes);
        if (h == __atomic_load_n(&hashes[k], __ATOMIC_ACQUIRE)) continue;
        __atomic_store_n(&hashes[k], h, __ATOMIC_RELEASE);
        if (n && page == runs[n - 1].at + runs[n - 1].bytes) {
            runs[n - 1].bytes += page_bytes;
        } else {
            runs[n].at = page;
            runs[n].bytes = page_bytes;
            n++;
        }
    }
    return n;
}

int plat_ww_scan(u8* p, u64 size, void (*cb)(u8* p, u64 size)) {
    u64 start, end, first, last, i, k;
    if (g_placeholder && !g_unit_ww) return -1;
    if (!g_ww_base || !size) return g_ww_base ? 0 : -1;
    start = (u64)(uintptr_t)p & ~(u64)UNIT_PAGE_MASK;
    end = ((u64)(uintptr_t)p + size + UNIT_PAGE_MASK) & ~(u64)UNIT_PAGE_MASK;
    if (start < (u64)(uintptr_t)g_ww_base || end > (u64)(uintptr_t)g_ww_base + g_ww_size) return -1;
    if (!g_placeholder) {
        void* pages[1024]; /* on the stack: two threads may scan at once */
        u64 calls;
        /* each call reports and resets up to 1024 pages, so the range needs at most this many */
        calls = (end - start) / (4u << 20) + 2;
        for (i = 0; i < calls; i++) {
            ULONG_PTR n = sizeof pages / sizeof *pages;
            ULONG gran = 4096;
            if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, (void*)(uintptr_t)start, (SIZE_T)(end - start), pages, &n,
                              &gran))
                return -1;
            for (k = 0; k < n; k++) cb((u8*)pages[k], gran);
            if (n < sizeof pages / sizeof *pages) return 0;
        }
        return -1; /* pages may be left unreported: the caller compares contents */
    }
    first = (start - (u64)(uintptr_t)g_ww_base) / WIN_UNIT;
    last = (end - 1 - (u64)(uintptr_t)g_ww_base) / WIN_UNIT;
    if (last >= g_unit_count) return -1;
    for (i = first; i <= last; i++) {
        u64 unit = (u64)(uintptr_t)g_ww_base + i * WIN_UNIT;
        u64 lo, hi, state;
        void* pages[UNIT_PAGES]; /* on the stack: at most the unit's 4 KiB pages */
        ULONG_PTR n;
        ULONG gran = 4096;
        AcquireSRWLockShared(&g_unit_lock);
        state = unit_state(g_unit_table[i]);
        lo = start > unit ? start : unit;
        hi = end < unit + WIN_UNIT ? end : unit + WIN_UNIT;
        if (state == UNIT_VIEW) {
            ViewRun runs[VIEW_RUNS_MAX];
            u32 nruns = view_scan_unit(i, unit, lo, hi, runs), r;
            ReleaseSRWLockShared(&g_unit_lock);
            for (r = 0; r < nruns; r++) cb((u8*)(uintptr_t)runs[r].at, runs[r].bytes);
            continue;
        }
        if (state != UNIT_PRIVATE) {
            ReleaseSRWLockShared(&g_unit_lock);
            continue;
        }
        n = sizeof pages / sizeof *pages;
        /* one call can't cross two allocations (error 87), so it stays inside this unit */
        if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, (void*)(uintptr_t)lo, (SIZE_T)(hi - lo), pages, &n, &gran)) {
            ReleaseSRWLockShared(&g_unit_lock);
            return -1;
        }
        ReleaseSRWLockShared(&g_unit_lock);
        for (k = 0; k < n; k++) cb((u8*)pages[k], gran);
    }
    return 0;
}

/* Commit the pages of [start, end) that are inside the reservation, one unit at a time; the units keep their state */
static int commit_units(u64 start, u64 end) {
    u64 base = (u64)(uintptr_t)g_ww_base;
    u64 first = (start - base) / WIN_UNIT, last = (end - 1 - base) / WIN_UNIT;
    u64 count = last - first + 1;
    u64* old = malloc((size_t)(count * sizeof *old));
    u64 i, j, err_addr = 0, err_size = 0;
    DWORD err = 0;
    const char* stage = NULL;
    if (!old) {
        WARN("memory: could not record %llu units before a commit (out of memory)\n", (unsigned long long)count);
        return -1;
    }
    AcquireSRWLockExclusive(&g_unit_lock);
    for (i = first; i <= last; i++) {
        u64 unit = base + i * WIN_UNIT;
        u64 rec = g_unit_table[i], lo, hi, mask;
        old[i - first] = rec;
        if (unit_state(rec) == UNIT_VIEW) continue; /* a view is committed whole, and a trap on it stays */
        if (unit_state(rec) == UNIT_PLACEHOLDER) {
            if (split_placeholder_unit((u8*)(uintptr_t)unit)) {
                err = GetLastError();
                stage = "split";
                err_addr = unit;
                err_size = WIN_UNIT;
                goto rollback;
            }
            if (!replace_placeholder_unit((u8*)(uintptr_t)unit)) {
                err = GetLastError();
                stage = "replace";
                err_addr = unit;
                err_size = WIN_UNIT;
                goto rollback;
            }
            rec = unit_set_state(rec, UNIT_PRIVATE);
            __atomic_store_n(&g_unit_table[i], rec, __ATOMIC_RELEASE);
        }
        lo = start > unit ? start : unit;
        hi = end < unit + WIN_UNIT ? end : unit + WIN_UNIT;
        mask = unit_range_pages(lo - unit, hi - lo);
        if (mask && !VirtualAlloc((void*)(uintptr_t)lo, (SIZE_T)(hi - lo), MEM_COMMIT, PAGE_READWRITE)) {
            err = GetLastError();
            stage = "commit";
            err_addr = lo;
            err_size = hi - lo;
            goto rollback;
        }
        __atomic_store_n(&g_unit_table[i], unit_set_commit(g_unit_table[i], unit_commit(g_unit_table[i]) | mask),
                         __ATOMIC_RELEASE);
    }
    ReleaseSRWLockExclusive(&g_unit_lock);
    free(old);
    return 0;

rollback:
    for (j = first; j < i; j++) { /* the units that this call committed: undo only their new pages */
        u64 unit = base + j * WIN_UNIT;
        u64 lo = start > unit ? start : unit;
        u64 hi = end < unit + WIN_UNIT ? end : unit + WIN_UNIT;
        u64 mask = unit_range_pages(lo - unit, hi - lo);
        u64 newly = mask & ~unit_commit(old[j - first]);
        u64 page;
        for (page = 0; page < UNIT_PAGES; page++)
            if (newly & (1ull << page)) VirtualFree((void*)(uintptr_t)(unit + page * 4096), 4096, MEM_DECOMMIT);
        __atomic_store_n(&g_unit_table[j], unit_set_commit(g_unit_table[j], unit_commit(old[j - first])),
                         __ATOMIC_RELEASE);
    }
    ReleaseSRWLockExclusive(&g_unit_lock);
    free(old);
    WARN("memory: could not %s the unit at %p (%llu KB, error %lu)\n", stage, (void*)(uintptr_t)err_addr,
         (unsigned long long)(err_size >> 10), (unsigned long)err);
    return -1;
}

int plat_vm_commit(u8* p, u64 size) {
    u64 start, end;
    if (!g_placeholder) {
        /* MEM_COMMIT charges the whole range to the commit limit at once */
        if (VirtualAlloc(p, (SIZE_T)size, MEM_COMMIT, PAGE_READWRITE)) return 0;
        WARN("memory: could not commit %llu KB (error %lu): out of memory or page file\n",
             (unsigned long long)(size >> 10), (unsigned long)GetLastError());
        return -1;
    }
    if (!size) return 0;
    start = (u64)(uintptr_t)p & ~(u64)UNIT_PAGE_MASK;
    end = ((u64)(uintptr_t)p + size + UNIT_PAGE_MASK) & ~(u64)UNIT_PAGE_MASK;
    if (start < (u64)(uintptr_t)g_ww_base || end > (u64)(uintptr_t)g_ww_base + g_ww_size) {
        WARN("memory: refused to commit a range outside the reservation\n");
        return -1;
    }
    return commit_units(start, end);
}

void plat_vm_decommit(u8* p, u64 size) {
    u64 base, start, end, first, last, i, err_addr = 0, err_size = 0;
    int failed = 0;
    DWORD err = 0;
    if (!g_placeholder) {
        VirtualFree(p, (SIZE_T)size, MEM_DECOMMIT);
        return;
    }
    if (!size) return;
    base = (u64)(uintptr_t)g_ww_base;
    start = (u64)(uintptr_t)p & ~(u64)UNIT_PAGE_MASK;
    end = ((u64)(uintptr_t)p + size + UNIT_PAGE_MASK) & ~(u64)UNIT_PAGE_MASK;
    if (start < base || end > base + g_ww_size) {
        WARN("memory: refused to decommit a range outside the reservation\n");
        return;
    }
    first = (start - base) / WIN_UNIT;
    last = (end - 1 - base) / WIN_UNIT;
    AcquireSRWLockExclusive(&g_unit_lock);
    for (i = first; i <= last; i++) {
        u64 unit = base + i * WIN_UNIT;
        u64 rec = g_unit_table[i], lo, hi, mask;
        if (unit_state(rec) != UNIT_PRIVATE) continue; /* the unit stays private even with an empty mask */
        lo = start > unit ? start : unit;
        hi = end < unit + WIN_UNIT ? end : unit + WIN_UNIT;
        mask = unit_range_pages(lo - unit, hi - lo);
        if (!VirtualFree((void*)(uintptr_t)lo, (SIZE_T)(hi - lo), MEM_DECOMMIT)) {
            if (!failed) {
                failed = 1;
                err = GetLastError();
                err_addr = lo;
                err_size = hi - lo;
            }
            continue;
        }
        __atomic_store_n(&g_unit_table[i], unit_set_commit(rec, unit_commit(rec) & ~mask), __ATOMIC_RELEASE);
    }
    ReleaseSRWLockExclusive(&g_unit_lock);
    if (failed)
        WARN("memory: could not decommit the unit at %p (%llu KB, error %lu)\n", (void*)(uintptr_t)err_addr,
             (unsigned long long)(err_size >> 10), (unsigned long)err);
}

/* ================================================================ the alias pool */
/* One pagefile section in SEC_RESERVE pages, mapped once outside the reservation as the mirror, and into the
   reservation's placeholder units on demand. A view unit's pages have no write watch: plat_ww_scan compares them
   through the mirror, so a guest write through the view is reported */

/* [off, off + size) is inside the section, without wrapping */
static int alias_in_section(u64 off, u64 size) {
    return g_alias_mirror && off <= g_alias_size && size <= g_alias_size - off;
}
/* [off, off + size) is whole units, inside the section */
static int alias_units(u64 off, u64 size) {
    if (!size || size % UNIT_BYTES || off % UNIT_BYTES) return 0;
    return alias_in_section(off, size);
}
/* [p, p + size) is whole units inside the placeholder reservation */
static int alias_place(u8* p, u64 size) {
    u64 base, at;
    if (!g_placeholder || !g_ww_base || !size || size % UNIT_BYTES) return 0;
    base = (u64)(uintptr_t)g_ww_base;
    at = (u64)(uintptr_t)p;
    if (at < base || at > base + g_ww_size || size > base + g_ww_size - at) return 0;
    return (at - base) % UNIT_BYTES == 0;
}

int plat_alias_init(u64 size) {
    DWORD high, low, err;
    load_memory_apis();
    if (!g_placeholder) {
        WARN("memory: refused the alias pool: the placeholder reservation is not on\n");
        return -1;
    }
    if (!g_map_view_of_file3 || !g_unmap_view_of_file2 || !g_discard_virtual_memory) {
        WARN("memory: refused the alias pool: MapViewOfFile3, UnmapViewOfFile2 or DiscardVirtualMemory is missing\n");
        return -1;
    }
    if (!size || size % UNIT_BYTES) {
        WARN("memory: refused an alias pool of %llu KB: the size is not whole units of %llu KB\n",
             (unsigned long long)(size >> 10), (unsigned long long)(UNIT_BYTES >> 10));
        return -1;
    }
    high = (DWORD)(size >> 32);
    low = (DWORD)size;
    g_alias_section = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE | SEC_RESERVE, high, low, NULL);
    if (!g_alias_section) {
        err = GetLastError();
        WARN("memory: could not create the alias pool section of %llu KB (error %lu)\n",
             (unsigned long long)(size >> 10), (unsigned long)err);
        return -1;
    }
    g_alias_mirror = (u8*)g_map_view_of_file3(g_alias_section, GetCurrentProcess(), NULL, 0, (SIZE_T)size, 0,
                                              PAGE_READWRITE, NULL, 0);
    if (!g_alias_mirror) {
        err = GetLastError();
        CloseHandle(g_alias_section);
        g_alias_section = NULL;
        WARN("memory: could not map the alias pool mirror of %llu KB (error %lu)\n",
             (unsigned long long)(size >> 10), (unsigned long)err);
        return -1;
    }
    g_alias_size = size;
    LOG("memory: %llu KB alias pool ready\n", (unsigned long long)(size >> 10));
    return 0;
}
int plat_alias_map(u8* p, u64 off, u64 size) {
    u64 i, page, count, mapped = 0, base = (u64)(uintptr_t)g_ww_base;
    DWORD err = 0;
    u64 err_unit = 0;
    u64** hashes;
    if (!g_alias_section || !alias_place(p, size) || !alias_units(off, size)) {
        WARN("memory: refused a pool map of %llu KB at %p from offset %llu: not whole units in the reservation\n",
             (unsigned long long)(size >> 10), (void*)p, (unsigned long long)off);
        return -1;
    }
    count = size / UNIT_BYTES;
    /* every unit of this map becomes a view: allocate its hash table before the unit table changes, so a failed
       allocation changes nothing */
    hashes = calloc((size_t)count, sizeof *hashes);
    if (!hashes) {
        WARN("memory: could not allocate the hash tables of %llu view units (out of memory)\n",
             (unsigned long long)count);
        return -1;
    }
    for (i = 0; i < count; i++) {
        hashes[i] = malloc(UNIT_PAGES * sizeof *hashes[i]);
        if (!hashes[i]) {
            WARN("memory: could not allocate the %llu page hashes of view unit %llu (out of memory)\n",
                 (unsigned long long)UNIT_PAGES, (unsigned long long)i);
            while (i) free(hashes[--i]);
            free(hashes);
            return -1;
        }
    }
    AcquireSRWLockExclusive(&g_unit_lock);
    for (i = 0; i < count; i++) {
        u64 unit = (u64)(uintptr_t)p + i * UNIT_BYTES;
        u64 idx = unit_index(base, unit);
        u64 rec = g_unit_table[idx];
        u64 state = unit_state(rec);
        u64 dirty = 0;
        if (state == UNIT_PRIVATE) {
            /* the write watch goes with the release: take its bits now, and give the pages a hash the first scan
               reports, so a write before the promote still reaches the renderer */
            u64 commit = unit_commit(rec);
            for (page = 0; page < UNIT_PAGES; page++) {
                void* got[1];
                ULONG_PTR n = 1;
                ULONG gran = 4096;
                if (!(commit & (1ull << page))) continue;
                if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, (void*)(uintptr_t)(unit + page * 4096), 4096, got, &n,
                                  &gran)) {
                    dirty = (1ull << UNIT_PAGES) - 1;
                    WARN("memory: could not read the private unit's write watch at %p: every page is reported\n",
                         (void*)(uintptr_t)unit);
                    break;
                }
                if (n) dirty |= 1ull << page;
            }
            if (!VirtualFree((void*)(uintptr_t)unit, UNIT_BYTES, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
                err = GetLastError();
                err_unit = unit;
                goto rollback;
            }
            rec = unit_set_section(unit_set_commit(unit_set_state(rec, UNIT_PLACEHOLDER), 0), 0);
            rec = unit_set_armed(rec, 0);
            __atomic_store_n(&g_unit_table[idx], rec, __ATOMIC_RELEASE);
        } else if (state == UNIT_VIEW) {
            if (!g_unmap_view_of_file2(GetCurrentProcess(), (void*)(uintptr_t)unit, MEM_PRESERVE_PLACEHOLDER)) {
                err = GetLastError();
                err_unit = unit;
                goto rollback;
            }
            free(g_unit_hash[idx]);
            g_unit_hash[idx] = NULL;
            rec = unit_set_section(unit_set_commit(unit_set_state(rec, UNIT_PLACEHOLDER), 0), 0);
            rec = unit_set_armed(rec, 0);
            __atomic_store_n(&g_unit_table[idx], rec, __ATOMIC_RELEASE);
        } else if (split_placeholder_unit((u8*)(uintptr_t)unit)) {
            /* a replace needs a placeholder of exactly the view's size */
            err = GetLastError();
            err_unit = unit;
            goto rollback;
        }
        if (!g_map_view_of_file3(g_alias_section, GetCurrentProcess(), (void*)(uintptr_t)unit, off + i * UNIT_BYTES,
                                 UNIT_BYTES, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, NULL, 0)) {
            err = GetLastError();
            err_unit = unit;
            goto rollback;
        }
        rec = unit_set_state(rec, UNIT_VIEW);
        rec = unit_set_commit(rec, (1ull << UNIT_PAGES) - 1);
        rec = unit_set_section(rec, (off + i * UNIT_BYTES) >> UNIT_PAGE_SHIFT);
        rec = unit_set_armed(rec, 0);
        __atomic_store_n(&g_unit_table[idx], rec, __ATOMIC_RELEASE);
        mapped = i + 1;
        if (!VirtualAlloc((void*)(uintptr_t)unit, UNIT_BYTES, MEM_COMMIT, PAGE_READWRITE)) {
            err = GetLastError();
            err_unit = unit;
            goto rollback;
        }
        /* the first scan after the map reports nothing new, but a page written before the promote keeps a forced hash */
        for (page = 0; page < UNIT_PAGES; page++)
            hashes[i][page] =
                (dirty & (1ull << page))
                    ? VIEW_HASH_FORCED
                    : view_page_hash(g_alias_mirror + off + i * UNIT_BYTES + page * (UNIT_BYTES / UNIT_PAGES));
        g_unit_hash[idx] = hashes[i];
        hashes[i] = NULL;
    }
    ReleaseSRWLockExclusive(&g_unit_lock);
    free(hashes);
    return 0;

rollback:
    for (i = 0; i < mapped; i++) {
        u64 unit = (u64)(uintptr_t)p + i * UNIT_BYTES;
        u64 idx = unit_index(base, unit);
        if (unit_state(g_unit_table[idx]) == UNIT_VIEW)
            g_unmap_view_of_file2(GetCurrentProcess(), (void*)(uintptr_t)unit, MEM_PRESERVE_PLACEHOLDER);
        free(g_unit_hash[idx]);
        g_unit_hash[idx] = NULL;
        __atomic_store_n(
            &g_unit_table[idx],
            unit_set_armed(unit_set_section(unit_set_commit(unit_set_state(g_unit_table[idx], UNIT_PLACEHOLDER), 0), 0),
                           0),
            __ATOMIC_RELEASE);
    }
    ReleaseSRWLockExclusive(&g_unit_lock);
    for (i = 0; i < count; i++) free(hashes[i]);
    free(hashes);
    WARN("memory: could not map unit %llu of the alias pool (error %lu)\n",
         (unsigned long long)((err_unit - base) / UNIT_BYTES), (unsigned long)err);
    return -1;
}
int plat_alias_unmap(u8* p, u64 size) {
    u64 i, count, base = (u64)(uintptr_t)g_ww_base;
    if (!g_alias_section || !alias_place(p, size)) {
        WARN("memory: refused a pool unmap of %llu KB at %p: not whole units in the reservation\n",
             (unsigned long long)(size >> 10), (void*)p);
        return -1;
    }
    count = size / UNIT_BYTES;
    AcquireSRWLockExclusive(&g_unit_lock);
    for (i = 0; i < count; i++) {
        u64 unit = (u64)(uintptr_t)p + i * UNIT_BYTES;
        u64 idx = unit_index(base, unit);
        u64 rec = g_unit_table[idx];
        if (unit_state(rec) != UNIT_VIEW) continue;
        if (!g_unmap_view_of_file2(GetCurrentProcess(), (void*)(uintptr_t)unit, MEM_PRESERVE_PLACEHOLDER)) {
            DWORD err = GetLastError();
            ReleaseSRWLockExclusive(&g_unit_lock);
            WARN("memory: could not unmap unit %llu of the alias pool (error %lu)\n", (unsigned long long)i,
                 (unsigned long)err);
            return -1;
        }
        rec = unit_set_section(unit_set_commit(unit_set_state(rec, UNIT_PLACEHOLDER), 0), 0);
        rec = unit_set_armed(rec, 0);
        __atomic_store_n(&g_unit_table[idx], rec, __ATOMIC_RELEASE);
        free(g_unit_hash[idx]);
        g_unit_hash[idx] = NULL;
    }
    ReleaseSRWLockExclusive(&g_unit_lock);
    return 0;
}
int plat_alias_write(u64 off, const void* src, u64 size) {
    if (!size) return 0;
    if (!alias_in_section(off, size)) {
        WARN("memory: refused a pool write of %llu KB at offset %llu: outside the section\n",
             (unsigned long long)(size >> 10), (unsigned long long)off);
        return -1;
    }
    if (!VirtualAlloc(g_alias_mirror + off, (SIZE_T)size, MEM_COMMIT, PAGE_READWRITE)) {
        DWORD err = GetLastError();
        WARN("memory: could not commit %llu KB of the alias pool for a write (error %lu)\n",
             (unsigned long long)(size >> 10), (unsigned long)err);
        return -1;
    }
    memcpy(g_alias_mirror + off, src, (size_t)size);
    return 0;
}
int plat_alias_read(u64 off, void* dst, u64 size) {
    if (!size) return 0;
    if (!alias_in_section(off, size)) {
        WARN("memory: refused a pool read of %llu KB at offset %llu: outside the section\n",
             (unsigned long long)(size >> 10), (unsigned long long)off);
        return -1;
    }
    if (!VirtualAlloc(g_alias_mirror + off, (SIZE_T)size, MEM_COMMIT, PAGE_READWRITE)) {
        DWORD err = GetLastError();
        WARN("memory: could not commit %llu KB of the alias pool for a read (error %lu)\n",
             (unsigned long long)(size >> 10), (unsigned long)err);
        return -1;
    }
    memcpy(dst, g_alias_mirror + off, (size_t)size);
    return 0;
}
void plat_alias_free(u64 off, u64 size) {
    DWORD r;
    if (!size) return;
    if (!alias_in_section(off, size) || !g_discard_virtual_memory) {
        WARN("memory: refused to free %llu KB at offset %llu of the alias pool\n", (unsigned long long)(size >> 10),
             (unsigned long long)off);
        return;
    }
    r = g_discard_virtual_memory(g_alias_mirror + off, (SIZE_T)size);
    if (r != ERROR_SUCCESS)
        WARN("memory: could not free %llu KB at offset %llu of the alias pool (error %lu)\n",
             (unsigned long long)(size >> 10), (unsigned long long)off, (unsigned long)r);
}
void plat_alias_zero(u64 off, u64 size) {
    if (!size) return;
    if (!alias_in_section(off, size)) {
        WARN("memory: refused to zero %llu KB at offset %llu of the alias pool: outside the section\n",
             (unsigned long long)(size >> 10), (unsigned long long)off);
        return;
    }
    if (!VirtualAlloc(g_alias_mirror + off, (SIZE_T)size, MEM_COMMIT, PAGE_READWRITE)) {
        DWORD err = GetLastError();
        WARN("memory: could not commit %llu KB of the alias pool for zeroing (error %lu)\n",
             (unsigned long long)(size >> 10), (unsigned long)err);
        return;
    }
    memset(g_alias_mirror + off, 0, (size_t)size);
}
u8* plat_alias_host(u64 off, u64 size) {
    u8* p;
    if (!g_alias_section || !alias_units(off, size)) {
        WARN("memory: refused a host view of %llu KB at offset %llu: not whole units in the section\n",
             (unsigned long long)(size >> 10), (unsigned long long)off);
        return NULL;
    }
    p = (u8*)g_map_view_of_file3(g_alias_section, GetCurrentProcess(), NULL, off, (SIZE_T)size, 0, PAGE_READWRITE,
                                 NULL, 0);
    if (!p) {
        DWORD err = GetLastError();
        WARN("memory: could not map a host view of %llu KB at offset %llu (error %lu)\n",
             (unsigned long long)(size >> 10), (unsigned long long)off, (unsigned long)err);
        return NULL;
    }
    if (!VirtualAlloc(p, (SIZE_T)size, MEM_COMMIT, PAGE_READWRITE)) {
        DWORD err = GetLastError();
        UnmapViewOfFile(p);
        WARN("memory: could not commit a host view of %llu KB at offset %llu (error %lu)\n",
             (unsigned long long)(size >> 10), (unsigned long long)off, (unsigned long)err);
        return NULL;
    }
    return p;
}
void plat_alias_host_free(u8* p, u64 size) {
    (void)size;
    if (p) UnmapViewOfFile(p);
}
/* the whole pool, mapped once outside the reservation; NULL without a pool */
u8* plat_alias_mirror(void) { return g_alias_mirror; }
u32 plat_tid(void) { return (u32)GetCurrentThreadId(); }
/* ---- traps: an armed pool page faults on any access; one service thread answers it through fault, and a write to a
   frozen page waits in the handler for the thaw */
#define TRAP_SLOTS 64u /* faulting threads parked at once, so the handler never allocates */
#define TRAP_PAGE_BYTES (UNIT_BYTES / UNIT_PAGES)

typedef struct {
    volatile LONG state; /* 0 free, 1 queued, 2 being answered */
    volatile LONG ready; /* 1 once its fields are written: the service claims only a ready slot */
    u8* page;
    int write;
    u32 tid;
    u32 infault; /* g_infault index plus one, 0 when none */
    HANDLE done;
} TrapSlot;

static void (*g_trap_fault)(u8* p, int write, u32 tid);
static TrapSlot g_trap_slots[TRAP_SLOTS];
static volatile u32 g_infault[TRAP_SLOTS];
static HANDLE g_trap_free; /* a count for each free slot */
static HANDLE g_trap_work; /* a count for each queued fault */
static volatile LONG g_trap_stop; /* set when the service thread is asked to end: a failed trap init */
static u32 g_trap_service_tid;
static volatile LONG g_trap_on; /* plat_trap_init's service is ready: the handler does the trap part too */
static PVOID g_trap_veh;
static DWORD g_trap_veh_err;
static INIT_ONCE g_trap_veh_once = INIT_ONCE_STATIC_INIT;
static u8 *g_frz_lo, *g_frz_hi;
static volatile LONG g_frozen;
static __thread u8* t_frz_retried; /* an address a thawed write was let go again at once */
static __thread u64 t_trap_retried; /* an address a fault was let go again at once after its page became accessible */

/* the table entry a tid waits in: 0 when none is free, which one entry per slot prevents */
static u32 infault_add(u32 tid) {
    u32 i;
    if (!tid) return 0;
    for (i = 0; i < (u32)TRAP_SLOTS; i++) {
        u32 none = 0;
        if (__atomic_compare_exchange_n(&g_infault[i], &none, tid, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return i + 1;
    }
    return 0;
}
static void infault_del(u32 slot) {
    if (slot) __atomic_store_n(&g_infault[slot - 1], 0, __ATOMIC_RELEASE);
}
int plat_thread_in_fault(u32 tid) {
    u32 i;
    for (i = 0; i < (u32)TRAP_SLOTS; i++) {
        u32 v = __atomic_load_n(&g_infault[i], __ATOMIC_ACQUIRE);
        if (v && v == tid) return 1;
    }
    return 0;
}
void plat_dump_fault_thread(u32 tid) {
    WARN("ownership-fault: host context unavailable for thread %u on this platform\n", tid);
}

/* whether the armed mask of the page's unit holds its bit; the handler reads the record without g_unit_lock */
static int trap_page_armed(u8* page) {
    u64 base, at, idx, rec, mask, bit;
    if (!g_unit_table || !g_ww_base) return 0;
    base = (u64)(uintptr_t)g_ww_base;
    at = (u64)(uintptr_t)page;
    if (at < base) return 0;
    idx = unit_index(base, at);
    if (idx >= g_unit_count) return 0;
    rec = __atomic_load_n(&g_unit_table[idx], __ATOMIC_ACQUIRE);
    if (unit_state(rec) != UNIT_VIEW) return 0;
    mask = unit_armed(rec);
    if (!mask) return 0;
    bit = 1ull << ((at - (base + idx * UNIT_BYTES)) >> UNIT_PAGE_SHIFT);
    return (mask & bit) != 0;
}

/* 1 when protect allows an access of the given kind; the guard and the cache modifier bits grant no right */
static int trap_access_allowed(DWORD protect, int write) {
    switch (protect & ~(DWORD)(PAGE_GUARD | PAGE_NOCACHE | PAGE_WRITECOMBINE)) {
    case PAGE_READONLY:
    case PAGE_EXECUTE_READ:
        return !write;
    case PAGE_READWRITE:
    case PAGE_WRITECOPY:
    case PAGE_EXECUTE_READWRITE:
    case PAGE_EXECUTE_WRITECOPY:
        return 1;
    default:
        return 0;
    }
}

/* 1 when the fault at a may go on: an access in the frozen range waits for the thaw, then retries. An access outside
   the range is retried once, as the thaw of an earlier freeze may have run before this handler and a later freeze may
   have another range. A fault again at the same address after the thaw is not the freeze's */
static int freeze_retry(u64 a) {
    u8* lo = __atomic_load_n(&g_frz_lo, __ATOMIC_ACQUIRE);
    LONG one = 1;
    if (!lo) return 0;
    if ((u8*)(uintptr_t)a < lo || (u8*)(uintptr_t)a >= __atomic_load_n(&g_frz_hi, __ATOMIC_ACQUIRE)) {
        if (t_frz_retried == (u8*)(uintptr_t)a) return 0;
        t_frz_retried = (u8*)(uintptr_t)a;
        return 1;
    }
    if (!__atomic_load_n(&g_frozen, __ATOMIC_SEQ_CST)) {
        if (t_frz_retried == (u8*)(uintptr_t)a) return 0;
        t_frz_retried = (u8*)(uintptr_t)a;
        return 1;
    }
    t_frz_retried = NULL;
    while (__atomic_load_n(&g_frozen, __ATOMIC_SEQ_CST)) {
        if (!g_wait_on_address) break;
        g_wait_on_address((PVOID)&g_frozen, &one, sizeof one, INFINITE);
    }
    return 1;
}

/* the service thread: own_fault, as the POSIX trap thread calls it */
static DWORD WINAPI trap_service(LPVOID arg) {
    (void)arg;
    for (;;) {
        int i;
        WaitForSingleObject(g_trap_work, INFINITE);
        if (__atomic_load_n(&g_trap_stop, __ATOMIC_ACQUIRE)) break;
        for (;;) {
            TrapSlot* s = NULL;
            for (i = 0; i < (int)TRAP_SLOTS; i++)
                if (__atomic_load_n(&g_trap_slots[i].ready, __ATOMIC_ACQUIRE) &&
                    InterlockedCompareExchange(&g_trap_slots[i].state, 2, 1) == 1) {
                    s = &g_trap_slots[i];
                    break;
                }
            if (!s) break;
            g_trap_fault(s->page, s->write, s->tid);
            SetEvent(s->done);
        }
    }
    return 0;
}

/* The vectored handler: an access to the reservation is ours, and before plat_trap_init a frozen write. It calls no
   allocator and takes no lock; a fault of the service thread is a runtime bug and goes to the crash path. A fault on a
   page that was armed when it rose, but is accessible and disarmed by the time the handler reads the mask (a continue
   and disarm of an arm/unmap race), goes on once: the access is valid, and a real bad access still fails the check */
static LONG WINAPI trap_handler(EXCEPTION_POINTERS* e) {
    EXCEPTION_RECORD* r = e->ExceptionRecord;
    u64 a;
    u8* page;
    u32 tid, i, slot = 0;
    int write;
    TrapSlot* s = NULL;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
    if (r->ExceptionInformation[0] != 0 && r->ExceptionInformation[0] != 1) return EXCEPTION_CONTINUE_SEARCH;
    write = (int)r->ExceptionInformation[0];
    a = (u64)r->ExceptionInformation[1];
    /* before plat_trap_init the handler answers only the freeze: no trap state is read */
    if (!__atomic_load_n(&g_trap_on, __ATOMIC_ACQUIRE)) {
        if (freeze_retry(a)) return EXCEPTION_CONTINUE_EXECUTION;
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (!g_ww_base || a < (u64)(uintptr_t)g_ww_base || a >= (u64)(uintptr_t)g_ww_base + g_ww_size)
        return EXCEPTION_CONTINUE_SEARCH;
    tid = (u32)GetCurrentThreadId();
    if (tid == g_trap_service_tid) return EXCEPTION_CONTINUE_SEARCH;
    if (freeze_retry(a)) return EXCEPTION_CONTINUE_EXECUTION;
    page = (u8*)(uintptr_t)(a & ~(u64)(TRAP_PAGE_BYTES - 1));
    if (!trap_page_armed(page)) {
        MEMORY_BASIC_INFORMATION mi;
        if (t_trap_retried == a) return EXCEPTION_CONTINUE_SEARCH;
        if (VirtualQuery((void*)(uintptr_t)a, &mi, sizeof mi) != sizeof mi || mi.State != MEM_COMMIT ||
            !trap_access_allowed(mi.Protect, write))
            return EXCEPTION_CONTINUE_SEARCH;
        t_trap_retried = a;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    WaitForSingleObject(g_trap_free, INFINITE);
    for (i = 0; i < (u32)TRAP_SLOTS; i++)
        if (InterlockedCompareExchange(&g_trap_slots[i].state, 1, 0) == 0) {
            s = &g_trap_slots[i];
            slot = i + 1;
            break;
        }
    if (!slot) { /* the free count promised one slot */
        ReleaseSemaphore(g_trap_free, 1, NULL);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    s->page = page;
    s->write = write;
    s->tid = tid;
    s->infault = infault_add(tid);
    __atomic_store_n(&s->ready, 1, __ATOMIC_RELEASE);
    ReleaseSemaphore(g_trap_work, 1, NULL);
    t_trap_retried = 0;
    WaitForSingleObject(s->done, INFINITE);
    infault_del(s->infault);
    __atomic_store_n(&s->ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s->state, 0, __ATOMIC_RELEASE);
    ReleaseSemaphore(g_trap_free, 1, NULL);
    return EXCEPTION_CONTINUE_EXECUTION;
}

/* the process's one handler, added by the first of plat_freeze and plat_trap_init */
static BOOL CALLBACK trap_veh_add(PINIT_ONCE once, PVOID param, PVOID* context) {
    (void)once;
    (void)param;
    (void)context;
    g_trap_veh = AddVectoredExceptionHandler(1, trap_handler);
    g_trap_veh_err = g_trap_veh ? 0 : GetLastError();
    return TRUE;
}
/* 0 once the handler is there (added now or by the other caller), or -1 and its error */
static int trap_veh_ensure(DWORD* err) {
    (void)InitOnceExecuteOnce(&g_trap_veh_once, trap_veh_add, NULL, NULL);
    if (!g_trap_veh) {
        if (err) *err = g_trap_veh_err;
        return -1;
    }
    if (err) *err = 0;
    return 0;
}

int plat_trap_init(void (*fault)(u8* p, int write, u32 tid)) {
    DWORD tid = 0, err = 0;
    HANDLE th;
    u32 i;
    if (__atomic_load_n(&g_trap_on, __ATOMIC_ACQUIRE)) return -1;
    load_memory_apis();
    if (!fault || !g_placeholder || !g_unit_table || !g_alias_mirror) {
        WARN("memory: refused traps: no fault callback, pool or placeholder reservation\n");
        return -1;
    }
    for (i = 0; i < (u32)TRAP_SLOTS; i++) {
        g_trap_slots[i].state = 0;
        g_trap_slots[i].ready = 0;
        g_trap_slots[i].done = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (!g_trap_slots[i].done) {
            DWORD err = GetLastError();
            u32 failed = i;
            while (i) CloseHandle(g_trap_slots[--i].done);
            WARN("memory: could not create trap event %u (error %lu)\n", (unsigned)failed, (unsigned long)err);
            return -1;
        }
    }
    g_trap_free = CreateSemaphoreW(NULL, (LONG)TRAP_SLOTS, (LONG)TRAP_SLOTS, NULL);
    g_trap_work = CreateSemaphoreW(NULL, 0, (LONG)TRAP_SLOTS, NULL);
    if (!g_trap_free || !g_trap_work) {
        DWORD err = GetLastError();
        for (i = 0; i < (u32)TRAP_SLOTS; i++) CloseHandle(g_trap_slots[i].done);
        if (g_trap_free) CloseHandle(g_trap_free);
        if (g_trap_work) CloseHandle(g_trap_work);
        g_trap_free = g_trap_work = NULL;
        WARN("memory: could not create the trap semaphores (error %lu)\n", (unsigned long)err);
        return -1;
    }
    g_trap_fault = fault;
    __atomic_store_n(&g_trap_stop, 0, __ATOMIC_RELEASE);
    th = CreateThread(NULL, 0, trap_service, NULL, 0, &tid);
    if (!th) {
        DWORD err = GetLastError();
        for (i = 0; i < (u32)TRAP_SLOTS; i++) CloseHandle(g_trap_slots[i].done);
        CloseHandle(g_trap_free);
        CloseHandle(g_trap_work);
        g_trap_free = g_trap_work = NULL;
        WARN("memory: could not start the trap service thread (error %lu)\n", (unsigned long)err);
        return -1;
    }
    g_trap_service_tid = (u32)tid;
    if (trap_veh_ensure(&err)) {
        /* the service thread, its events and its semaphores go with the failed init */
        __atomic_store_n(&g_trap_stop, 1, __ATOMIC_RELEASE);
        ReleaseSemaphore(g_trap_work, 1, NULL);
        WaitForSingleObject(th, INFINITE);
        CloseHandle(th);
        for (i = 0; i < (u32)TRAP_SLOTS; i++) CloseHandle(g_trap_slots[i].done);
        CloseHandle(g_trap_free);
        CloseHandle(g_trap_work);
        g_trap_free = g_trap_work = NULL;
        g_trap_fault = NULL;
        g_trap_service_tid = 0;
        WARN("memory: could not add the trap handler (error %lu)\n", (unsigned long)err);
        return -1;
    }
    CloseHandle(th);
    __atomic_store_n(&g_trap_on, 1, __ATOMIC_RELEASE);
    LOG("memory: traps ready in %u slots\n", (unsigned)TRAP_SLOTS);
    return 0;
}

/* the unit of at, clamped to the range end */
static u64 trap_range_hi(u64 at, u64 end) {
    u64 hi = (at & ~(u64)(UNIT_BYTES - 1)) + UNIT_BYTES;
    return hi < end ? hi : end;
}
/* change the protection of [p, p+size), one unit at a time: VirtualProtect refuses a range over two placeholder
   replacements */
static int trap_protect(u8* p, u64 size, DWORD prot) {
    u64 at = (u64)(uintptr_t)p, end = at + size;
    while (at < end) {
        u64 hi = trap_range_hi(at, end);
        DWORD old;
        if (!VirtualProtect((void*)(uintptr_t)at, (SIZE_T)(hi - at), prot, &old)) {
            DWORD err = GetLastError();
            WARN("memory: could not protect %llu KB at %p (error %lu)\n", (unsigned long long)((hi - at) >> 10),
                 (void*)(uintptr_t)at, (unsigned long)err);
            return -1;
        }
        at = hi;
    }
    return 0;
}

int plat_trap_arm(u8* p, u64 size) {
    u64 base, at, end, a;
    if (!g_unit_table || !p || !size || ((uint64_t)(uintptr_t)p & (TRAP_PAGE_BYTES - 1)) ||
        (size & (TRAP_PAGE_BYTES - 1))) {
        WARN("memory: refused to arm %llu bytes at %p: not whole pages\n", (unsigned long long)size, (void*)p);
        return -1;
    }
    base = (u64)(uintptr_t)g_ww_base;
    at = (u64)(uintptr_t)p;
    end = at + size;
    if (!g_ww_base || at < base || end < at || end > base + g_ww_size) {
        WARN("memory: refused to arm %llu KB at %p: outside the reservation\n", (unsigned long long)(size >> 10),
             (void*)p);
        return -1;
    }
    AcquireSRWLockExclusive(&g_unit_lock);
    for (a = at; a < end; a += TRAP_PAGE_BYTES) {
        u64 idx = unit_index(base, a);
        if (idx >= g_unit_count || unit_state(g_unit_table[idx]) != UNIT_VIEW) {
            ReleaseSRWLockExclusive(&g_unit_lock);
            WARN("memory: refused to arm %llu KB at %p: a unit is not a pool view\n", (unsigned long long)(size >> 10),
                 (void*)p);
            return -1;
        }
    }
    /* the mask before the protection: a fault sees the page armed as soon as it is inaccessible */
    for (a = at; a < end; a += TRAP_PAGE_BYTES) {
        u64 idx = unit_index(base, a);
        u64 rec = g_unit_table[idx];
        u64 bit = 1ull << ((a - (base + idx * UNIT_BYTES)) >> UNIT_PAGE_SHIFT);
        __atomic_store_n(&g_unit_table[idx], unit_set_armed(rec, unit_armed(rec) | bit), __ATOMIC_RELEASE);
    }
    ReleaseSRWLockExclusive(&g_unit_lock);
    if (trap_protect(p, size, PAGE_NOACCESS)) {
        AcquireSRWLockExclusive(&g_unit_lock);
        for (a = at; a < end; a += TRAP_PAGE_BYTES) {
            u64 idx = unit_index(base, a);
            u64 rec = g_unit_table[idx];
            u64 bit = 1ull << ((a - (base + idx * UNIT_BYTES)) >> UNIT_PAGE_SHIFT);
            __atomic_store_n(&g_unit_table[idx], unit_set_armed(rec, unit_armed(rec) & ~bit), __ATOMIC_RELEASE);
        }
        ReleaseSRWLockExclusive(&g_unit_lock);
        return -1;
    }
    return 0;
}
int plat_trap_continue(u8* p, u64 size) {
    if (!p || !size || ((uint64_t)(uintptr_t)p & (TRAP_PAGE_BYTES - 1)) || (size & (TRAP_PAGE_BYTES - 1))) {
        WARN("memory: refused to let go %llu bytes at %p: not whole pages\n", (unsigned long long)size, (void*)p);
        return -1;
    }
    return trap_protect(p, size, PAGE_READWRITE);
}
void plat_trap_disarm(u8* p, u64 size) {
    u64 base, at, end, a;
    if (!p || !size || ((uint64_t)(uintptr_t)p & (TRAP_PAGE_BYTES - 1)) || (size & (TRAP_PAGE_BYTES - 1))) {
        WARN("memory: refused to disarm %llu bytes at %p: not whole pages\n", (unsigned long long)size, (void*)p);
        return;
    }
    if (trap_protect(p, size, PAGE_READWRITE)) return;
    if (!g_unit_table || !g_ww_base) return;
    base = (u64)(uintptr_t)g_ww_base;
    at = (u64)(uintptr_t)p;
    end = at + size;
    if (at < base || end < at || end > base + g_ww_size) return;
    AcquireSRWLockExclusive(&g_unit_lock);
    for (a = at; a < end; a += TRAP_PAGE_BYTES) {
        u64 idx = unit_index(base, a);
        u64 rec, bit;
        if (idx >= g_unit_count) continue;
        rec = g_unit_table[idx];
        if (unit_state(rec) != UNIT_VIEW) continue;
        bit = 1ull << ((a - (base + idx * UNIT_BYTES)) >> UNIT_PAGE_SHIFT);
        __atomic_store_n(&g_unit_table[idx], unit_set_armed(rec, unit_armed(rec) & ~bit), __ATOMIC_RELEASE);
    }
    ReleaseSRWLockExclusive(&g_unit_lock);
}

/* the freeze: the range is recorded and its committed, accessible pages are read only; a write waits for the thaw.
   Armed (PAGE_NOACCESS) and uncommitted pages are left as they are */
void plat_freeze(u8* p, u64 size) {
    u64 at, end;
    int said = 0;
    DWORD err;
    if (!p || !size || ((uint64_t)(uintptr_t)p & (TRAP_PAGE_BYTES - 1)) || (size & (TRAP_PAGE_BYTES - 1))) {
        WARN("memory: refused to freeze %llu bytes at %p: not whole pages\n", (unsigned long long)size, (void*)p);
        return;
    }
    load_memory_apis();
    if (trap_veh_ensure(&err)) {
        WARN("memory: refused to freeze %llu bytes at %p: no fault handler (error %lu)\n", (unsigned long long)size,
             (void*)p, (unsigned long)err);
        return;
    }
    __atomic_store_n(&g_frz_hi, p + size, __ATOMIC_RELEASE);
    __atomic_store_n(&g_frz_lo, p, __ATOMIC_RELEASE);
    __atomic_store_n(&g_frozen, 1, __ATOMIC_SEQ_CST);
    at = (u64)(uintptr_t)p;
    end = at + size;
    for (; at < end; at += TRAP_PAGE_BYTES) {
        MEMORY_BASIC_INFORMATION info;
        DWORD old;
        if (VirtualQuery((void*)(uintptr_t)at, &info, sizeof info) != sizeof info) continue;
        if (info.State != MEM_COMMIT || (info.Protect & 0xff) == PAGE_NOACCESS) continue;
        if (!VirtualProtect((void*)(uintptr_t)at, TRAP_PAGE_BYTES, PAGE_READONLY, &old) && !said) {
            said = 1;
            WARN("memory: could not freeze the page at %p (error %lu)\n", (void*)(uintptr_t)at,
                 (unsigned long)GetLastError());
        }
    }
}
void plat_thaw(void) {
    u64 at, end;
    if (g_frz_lo) {
        at = (u64)(uintptr_t)g_frz_lo;
        end = (u64)(uintptr_t)g_frz_hi;
        for (; at < end; at += TRAP_PAGE_BYTES) {
            MEMORY_BASIC_INFORMATION info;
            DWORD old;
            if (VirtualQuery((void*)(uintptr_t)at, &info, sizeof info) != sizeof info) continue;
            if (info.State != MEM_COMMIT || (info.Protect & 0xff) != PAGE_READONLY) continue;
            VirtualProtect((void*)(uintptr_t)at, TRAP_PAGE_BYTES, PAGE_READWRITE, &old);
        }
    }
    __atomic_store_n(&g_frozen, 0, __ATOMIC_SEQ_CST);
    if (g_wake_by_address_all) g_wake_by_address_all((PVOID)&g_frozen);
}

/* ================================================================ environment */
int plat_setenv(const char* name, const char* value) { return _putenv_s(name, value) ? -1 : 0; }

/* ================================================================ files */
i64 plat_pread(FILE* f, void* buf, u64 size, u64 off) {
    HANDLE h = (HANDLE)_get_osfhandle(_fileno(f));
    u64 got = 0;
    if (h == INVALID_HANDLE_VALUE || size > (u64)INT64_MAX || off > (u64)INT64_MAX - size) return -1;
    while (got < size) {
        OVERLAPPED o;
        DWORD want = size - got > (1u << 30) ? (1u << 30) : (DWORD)(size - got), n = 0;
        u64 at = off + got;
        memset(&o, 0, sizeof o);
        o.Offset = (DWORD)at;
        o.OffsetHigh = (DWORD)(at >> 32);
        if (!ReadFile(h, (u8*)buf + got, want, &n, &o)) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            return -1;
        }
        if (!n) break;
        got += n;
    }
    return (i64)got;
}

static void file_map_clear(PFileMap* m) {
    m->data = NULL;
    m->size = 0;
    m->borrowed = 0;
    m->heap = 0;
}
static int file_map(PFileMap* m, const char* path, int ask_size, u64 size) {
    wchar_t* w;
    HANDLE file, section;
    void* view;
    file_map_clear(m);
    w = snx_host_wpath(path); /* NULL for a path that isn't UTF-8 */
    if (!w) return -1;
    /* a folder doesn't open without FILE_FLAG_BACKUP_SEMANTICS, so this is a file. Others may read it, or delete or
       rename it as on POSIX */
    file = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (file == INVALID_HANDLE_VALUE) return -1;
    if (ask_size) {
        LARGE_INTEGER s;
        if (!GetFileSizeEx(file, &s) || s.QuadPart < 0) {
            CloseHandle(file);
            return -1;
        }
        size = (u64)s.QuadPart;
    }
    if (size > (u64)SIZE_MAX || size > (u64)INT64_MAX) {
        CloseHandle(file);
        return -1;
    }
    if (!size) {
        CloseHandle(file);
        return 0;
    }
    section = CreateFileMappingW(file, NULL, PAGE_READONLY, (DWORD)(size >> 32), (DWORD)size, NULL);
    view = section ? MapViewOfFile(section, FILE_MAP_READ, 0, 0, (SIZE_T)size) : NULL;
    if (section) CloseHandle(section); /* the view keeps the section and the file */
    CloseHandle(file);
    if (!view) return -1;
    m->data = (const u8*)view;
    m->size = size;
    return 0;
}
int plat_file_map(PFileMap* m, const char* path) { return file_map(m, path, 1, 0); }
int plat_file_map_sized(PFileMap* m, const char* path, u64 size) { return file_map(m, path, 0, size); }
void plat_file_unmap(PFileMap* m) {
    if (m->heap)
        free((void*)m->data);
    else if (m->data && !m->borrowed) UnmapViewOfFile(m->data);
    file_map_clear(m);
}
/* ================================================================ the crash handler */
static LONG g_crash_reporting;
static LONG g_shutdown_said;

static LONG WINAPI crash_filter(EXCEPTION_POINTERS* e) {
    EXCEPTION_RECORD* r = e->ExceptionRecord;
    void* fault = NULL;
    /* one report: it ends the process, so another crashing thread waits for that */
    if (InterlockedCompareExchange(&g_crash_reporting, 1, 0)) Sleep(INFINITE);
    log_crash_mode();
    if ((r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || r->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
        r->NumberParameters >= 2)
        fault = (void*)r->ExceptionInformation[1];
    crash_report(r->ExceptionAddress, fault, (int)r->ExceptionCode);
    return EXCEPTION_EXECUTE_HANDLER;
}

/* Failures that may never reach the filter (the CRT fails fast on a buffer overrun or heap corruption): say so in the
   log first, once */
static LONG WINAPI shutdown_note(EXCEPTION_POINTERS* e) {
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if ((code == EXCEPTION_STACK_OVERFLOW || code == 0xC0000409u || code == 0xC0000374u) &&
        !InterlockedExchange(&g_shutdown_said, 1)) {
        log_crash_mode();
        logf_(0, "*** Shutdown: exception %08lx at %p (stack/heap) ***\n", (unsigned long)code,
              e->ExceptionRecord->ExceptionAddress);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void plat_install_crash_handler(void) {
    ULONG g = STACK_GUARANTEE; /* the main thread's room for a report after a stack overflow */
    SetThreadStackGuarantee(&g);
    AddVectoredExceptionHandler(1, shutdown_note);
    SetUnhandledExceptionFilter(crash_filter);
}

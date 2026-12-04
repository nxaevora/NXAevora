/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* SNX_ARCEUS_PERF_READ: which landed GPU results the game CPU accesses before the GPU writes the same range again.
   Off by default; each hook is one branch on g_readwatch_on. The table logic is pure C, the page guard is the backend. */
#ifndef SNX_GPU_VK_READWATCH_H
#define SNX_GPU_VK_READWATCH_H
#include <stddef.h>
#include <stdint.h>

/* an output's maker, set by the caller that hands the writable result out */
enum { RW_XFB, RW_DRAW_STORAGE, RW_DISPATCH, RW_ATLAS, RW_OTHER, RW_N };

#define READWATCH_ENTRIES 8192u /* the open landed results the table holds; a landing past it counts ignored */
#define READWATCH_PAGES 16384u  /* the page records of the page table: open addressed, no tombstone */
#define READWATCH_PAGE_ENTRIES 64u /* the open entries one page record holds */
#define READWATCH_STEP_PAGES 4u    /* the pages one thread re-guards after one instruction */
#define READWATCH_WINDOW_NS 10000000000ull /* the host time between two perf-read lines: 10 s */
#define READWATCH_PAGE_SIZE 4096u
#define READWATCH_LINE_SIZE 1024u

extern int g_readwatch_on;   /* 1 with SNX_ARCEUS_PERF_READ=1 on Windows, else 0 */
extern int g_readwatch_bind; /* the kind of the output a maker makes now, RW_OTHER when none */

/* what a guard fault was: not ours, handled with no re-guard, or handled and the page re-guards after one instruction */
typedef enum ReadWatchFault {
    RW_FAULT_NOT_OURS = 0,
    RW_FAULT_DONE,
    RW_FAULT_STEP
} ReadWatchFault;

void readwatch_start(int on);        /* the switch's start: the handler, the Windows check */
void readwatch_bind(int kind);       /* a maker: the kind of the result it makes next */
int readwatch_output_kind(void);     /* buffer.c: take that kind, RW_OTHER after */
void readwatch_arm(uint64_t addr, uint64_t size, unsigned kind); /* one result landed */
void readwatch_rewrite(uint64_t addr, uint64_t size);            /* a new writable result covers the range */
void readwatch_skip(uint64_t size, unsigned kind);               /* a result the probe could not guard */
void readwatch_host_access(uint64_t addr, uint64_t size);        /* a host OS call into guest CPU memory */
void readwatch_runtime_begin(uint64_t addr, uint64_t size); /* the runtime starts reading or writing guest CPU bytes */
void readwatch_runtime_end(uint64_t addr, uint64_t size);   /* that access is done: guard the pages that stayed open */
void readwatch_present(void);        /* one present: the line after each READWATCH_WINDOW_NS of host time */
void readwatch_exit(void);           /* the last line, at the game's exit */
int readwatch_window_due(uint64_t now_ns); /* 1 when now_ns starts a new window, then that time is its start */
size_t readwatch_line(char* out, size_t size); /* the line now, then the window's counts start again */
ReadWatchFault readwatch_fault(uint64_t addr, int is_write, int runtime); /* what a guard fault was */
int readwatch_step(void); /* the Windows handler's single step: guard the thread's pending pages again, 1 if any */

/* the backend: guard or unguard one 4 KiB guest page, named by its page NUMBER (guest CPU address >> 12); arm
   returns 0 on failure (readwatch.c: Windows) */
int readwatch_arm_page(uint64_t page);
void readwatch_disarm_page(uint64_t page);

/* the window's counts of one kind, for the line and the host test */
typedef struct ReadWatchCounts {
    uint64_t out, bytes, cpu_r, cpu_w, rt, rw, lost, frag;
} ReadWatchCounts;
void readwatch_counts(unsigned kind, ReadWatchCounts* out);
void readwatch_totals(uint64_t* shared, uint64_t* ignored, unsigned* open);
void readwatch_reset(void); /* the host test: clear the table and the counts */
#endif

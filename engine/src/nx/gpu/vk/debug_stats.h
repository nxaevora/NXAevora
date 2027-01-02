/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* What the Debug window shows: the game's frame times and the per-frame costs the renderer sees, and the machine's
   load, temperature, power and memory. The frame numbers come from the present (renderer.c). The machine's come from
   a thread that polls once a second, and only while the window is open (debug_stats_hardware_demand). A value
   that the machine does not tell is -1 */
#ifndef SNX_DEBUG_STATS_H
#define SNX_DEBUG_STATS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    DEBUG_STATS_FRAMES = 120, /* the frames the graph keeps */
    DEBUG_STATS_RING = 1000   /* the frame records the lows use */
};

typedef struct {
    float frame_ms[DEBUG_STATS_FRAMES]; /* the oldest first */
    int frame_count;
    float fps, frame_last_ms, frame_max_ms; /* over the kept frames, -1 with fewer than two */
    /* the frame-time lows over the ring: the mean of the worst 1% and 0.1%, -1 with fewer than two */
    float low_1pct_ms, low_01pct_ms;
    float cpu_percent; /* the process's CPU percent of one core over the averaged frames: 100 * the CPU time and the
                          frame time summed over the records with a CPU reading, -1 when unavailable */
    float uptime_s;    /* seconds since the first present, 0 before the first */
    /* the latest frame's values, -1 with none; cpu_ms is the mean over the last AVERAGED_FRAMES because
       GetProcessTimes advances in ~15.6 ms steps on Windows, too coarse for a single frame */
    float prep_ms;         /* the time of a present up to the submit: the render thread's cost of showing a frame */
    float cpu_ms;          /* the process's CPU time, all threads, mean over the averaged frames */
    float pipeline_wait_ms; /* the draws' wait for a pipeline that was not ready */
    float texture_uploads; /* uploads from guest memory for each frame */
    /* the machine: percent, degrees C, watts, megabytes, megahertz */
    int gpu_load, gpu_temp, gpu_power;
    int vram_used_mb, vram_total_mb, vram_clock_mhz, gpu_clock_mhz;
    int cpu_load, cpu_temp, cpu_power;
    int ram_used_mb, ram_total_mb, game_ram_mb;
    int commit_used_mb, commit_total_mb; /* system page-file commit in MiB, -1 when unknown */
    /* the engine's VRAM pools (MiB) and the bytes trimmed for the budget, -1 when unknown */
    int vram_rt_count, vram_rt_mb, vram_rt_parked;
    int vram_tex_count, vram_tex_mb;
    int vram_buf_count, vram_buf_mb, vram_trimmed_mb;
    /* driver and other VRAM in MiB, -1 when unknown: NVIDIA is NVML card-wide used memory less the engine pools;
       other GPUs are the VMA device-local heap usage (vk_mem_use) less the engine pools */
    int vram_driver_other_mb;
    /* the transfers since start, -1 when unknown: the submits pending are submitted less done, clamped at 0 */
    int submits_pending_gfx, submits_pending_compute;
    int cpu_landings, rt_readbacks;
    float tex_upload_mb_s; /* the mean texture upload rate over the last 1 s window in MiB/s, -1 when unknown */
    /* the runtime counters, -1 when unknown: the pipeline and wait counters are cumulative, prewarm is a snapshot,
       and the draws and dispatches are per-frame deltas */
    int pipes_gfx, pipes_compute;
    int prewarm_made, prewarm_left;
    int pipeline_wait_hits;
    int draws_per_frame, dispatches_per_frame;
    float pipeline_wait_ms_avg; /* the mean wait for a pipeline over the last averaged frames, -1 when unknown */
    const char* commit; /* the engine commit of build_info.h, not owned */
} DebugStats;

/* the engine's VRAM pool counters for one present: the surface, buffer and trim producers' outputs */
typedef struct {
    uint32_t rt_count, rt_parked, tex_count, buf_count;
    uint64_t rt_bytes, tex_bytes, buf_bytes, trimmed_bytes;
    uint64_t heap_used_bytes; /* vk_mem_use usage of the largest device-local heap, 0 when absent */
    int has_heap_used;        /* nonzero when heap_used_bytes holds a valid sample */
} DebugStatsVramPools;

/* the engine's transfer counters for one present: the submit, compute, CPU and texture upload producers' outputs */
typedef struct {
    uint64_t gfx_submitted, gfx_done, compute_submitted, compute_done, cpu_landings, rt_readbacks;
    uint64_t tex_upload_bytes; /* vk_tex_stats' cumulative upload bytes */
} DebugStatsTransfers;

/* the engine's runtime counters for one present: the pipeline, prewarm and draw producers' outputs */
typedef struct {
    uint64_t gfx_pipes, compute_pipes;
    uint64_t prewarm_made, prewarm_left;
    uint64_t wait_hits;
    uint64_t draws, dispatches;
} DebugStatsRuntime;

/* the mean of the worst max(1, floor(n * 0.01)) and max(1, floor(n * 0.001)) of ms[0..n-1], the largest ms;
   -1 when n < 2. Pure: the array is not changed */
void debug_stats_lows(const float* ms, int n, float* low_1pct, float* low_01pct);

/* the process's CPU percent of one core over the given frame records: 100 * the CPU time summed over the records with
   a CPU reading (cpu_ms[k] >= 0) divided by the frame time summed over the same records. -1 when there are no such
   records or their frame time is not positive. Pure: the arrays are not changed */
float debug_stats_cpu_percent(const float* cpu_ms, const float* ms, int n);

/* the system commit memory in MiB from the page-file byte counters: used is total less available, total is the page
   file; each output is -1 when unknown. Null outputs are not written. Pure */
void debug_stats_commit_mb(uint64_t total_pagefile_bytes, uint64_t avail_pagefile_bytes, int* used_mb, int* total_mb);

/* bytes as whole MiB clamped to INT_MAX. Pure */
int debug_stats_bytes_to_mb(uint64_t bytes);

/* a u32 counter clamped to INT_MAX. Pure */
int debug_stats_u32_to_int(uint32_t value);

/* a u64 counter clamped to INT_MAX. Pure */
int debug_stats_u64_to_int(uint64_t value);

/* submitted less done clamped at 0 and INT_MAX. Pure */
int debug_stats_pending_count(uint64_t submitted, uint64_t done);

/* a counter's change since before, clamped at 0 and INT_MAX. Pure */
int debug_stats_counter_delta(uint64_t now, uint64_t before);

/* the texture upload rate in MiB/s from bytes over dt_ns, -1 with dt_ns 0. Pure */
float debug_stats_upload_mb_s(uint64_t bytes_delta, uint64_t dt_ns);

/* total_used_mb less the rt, tex and buf pools in MiB, clamped to 0; -1 when any input is < 0. Pure */
int debug_stats_vram_other_mb(int total_used_mb, int rt_mb, int tex_mb, int buf_mb);

/* a game's present at now_ns: prep_ns is the time from the start of showing it; the two counters are the renderer's
   totals so far (vk_pipeline_stats' wait in ms, vk_tex_stats' uploads). vram is the engine's pool counters after this
   present's trim, transfers is the engine's transfer counters and runtime is the engine's runtime counters, each NULL
   to keep the last values (all -1 before the first non-NULL one). Under vk_lock */
void debug_stats_frame(uint64_t now_ns, uint64_t prep_ns, uint64_t pipeline_wait_ms, uint64_t texture_uploads,
                       const DebugStatsVramPools* vram, const DebugStatsTransfers* transfers,
                       const DebugStatsRuntime* runtime);
void debug_stats_get(DebugStats* out); /* any thread */
/* the window is open (called at every frame it draws): poll the machine once a second. gpu_uuid is the rendering
   Vulkan device's UUID (16 bytes), which picks the NVIDIA device. NULL when the window is closed: the polling stops */
void debug_stats_hardware_demand(const uint8_t* gpu_uuid);
/* 1 while a window asks for the machine's poll (debug_stats_hardware_demand), 0 when it stopped */
int debug_stats_hardware_demanded(void);

#ifdef __cplusplus
}
#endif
#endif

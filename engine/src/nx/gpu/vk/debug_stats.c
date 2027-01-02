/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#include "nx/gpu/vk/debug_stats.h"
#include <stddef.h>
#include <limits.h>
#include <string.h>
#include "common/filesystem/host.h"
#include "common/utilities/ascii.h"
#include "common/utilities/build_info.h"
#include "common/utilities/common.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include "nx/runtime/platform/tracy.h"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
enum {
    AVERAGED_FRAMES = 60, /* the frames the per-frame costs average over */
    THREAD_STACK = 1 << 18,
    NVML_TEMPERATURE_GPU = 0,
    NVML_CLOCK_GRAPHICS = 0,
    NVML_CLOCK_MEM = 2,
    UUID_BYTES = 16,
    UUID_TEXT_MAX = 48, /* "GPU-" and 36 characters, as NVML writes it */
    MB = 1 << 20
};
static const uint64_t POLL_NS = 1000000000;  /* the machine is read once a second */
static const uint64_t UPLOAD_WINDOW_NS = 1000000000ull; /* the texture upload rate window, matches POLL_NS */

typedef struct {
    float ms, prep_ms, cpu_ms, wait_ms, uploads;
} FrameRecord;
typedef struct {
    uint64_t ns, bytes;
} UploadSample;

static PMutex g_lock = PMUTEX_INIT;
static FrameRecord g_ring[DEBUG_STATS_RING];
static int g_next, g_count;
static uint64_t g_last_ns, g_cpu_ns, g_wait_ms, g_uploads;
static uint64_t g_first_ns; /* plat_ns of the first present, under g_lock */
static int g_first_set;     /* under g_lock */
static DebugStats g_hw; /* only the machine's fields are kept here, under g_lock */
static int g_hw_init;   /* under g_lock: 1 once g_hw holds unknown_machine(), not zeros */
static struct {
    int rt_count, rt_mb, rt_parked, tex_count, tex_mb, buf_count, buf_mb, trimmed_mb;
    int heap_used_mb; /* vk_mem_use usage of the largest device-local heap, -1 when absent */
} g_vram; /* the latest engine VRAM snapshot, under g_lock */
static int g_vram_init; /* under g_lock: 1 once g_vram holds unknown_vram(), not zeros */
static struct {
    int submits_pending_gfx, submits_pending_compute, cpu_landings, rt_readbacks;
    float tex_upload_mb_s;
} g_transfers; /* the latest engine transfer snapshot, under g_lock */
static int g_transfers_init; /* under g_lock: 1 once g_transfers holds unknown_transfers(), not zeros */
static struct {
    int pipes_gfx, pipes_compute, prewarm_made, prewarm_left, pipeline_wait_hits;
    int draws_per_frame, dispatches_per_frame;
    uint64_t draws_prev, dispatches_prev;
    int have_prev; /* under g_lock: 1 once a runtime snapshot set the draw/dispatch baseline */
} g_runtime;       /* the latest engine runtime snapshot, under g_lock */
static int g_runtime_init; /* under g_lock: 1 once g_runtime holds unknown_runtime(), not zeros */
static UploadSample g_upload_ring[DEBUG_STATS_RING]; /* the texture upload samples, under g_lock */
static int g_upload_next, g_upload_count;            /* under g_lock */
/* the VRAM basis of this machine, latched once under g_lock: one basis per machine, never mixed */
enum { NVML_PENDING = 0, NVML_AVAILABLE = 1, NVML_UNAVAILABLE = 2 };
static int g_nvml_state;
static DebugStats unknown_machine(void);
static void unknown_vram(void);
static void unknown_transfers(void);
static void unknown_runtime(void);
static int g_demand;       /* the window is open: atomic */
static int g_thread_tried; /* under g_lock: the thread is started once, and a failure is not tried again */
static uint8_t g_gpu_uuid[UUID_BYTES];

void debug_stats_lows(const float* ms, int n, float* low_1pct, float* low_01pct) {
    float work[DEBUG_STATS_RING];
    double sum1 = 0, sum01 = 0;
    int k1, k01, i, j;
    if (!low_1pct || !low_01pct) return;
    *low_1pct = *low_01pct = -1;
    if (!ms || n < 2 || n > DEBUG_STATS_RING) return;
    memcpy(work, ms, (size_t)n * sizeof *work);
    k1 = n / 100 > 1 ? n / 100 : 1;
    k01 = n / 1000 > 1 ? n / 1000 : 1;
    for (i = 0; i < k1; ++i) {
        int worst = i;
        for (j = i + 1; j < n; ++j)
            if (work[j] > work[worst]) worst = j;
        float t = work[i];
        work[i] = work[worst];
        work[worst] = t;
        sum1 += work[i];
        if (i < k01) sum01 += work[i];
    }
    *low_1pct = (float)(sum1 / k1);
    *low_01pct = (float)(sum01 / k01);
}

float debug_stats_cpu_percent(const float* cpu_ms, const float* ms, int n) {
    double cpu = 0, frame = 0;
    int k, used = 0;
    if (!cpu_ms || !ms || n <= 0) return -1;
    for (k = 0; k < n; ++k) {
        if (cpu_ms[k] < 0) continue;
        cpu += cpu_ms[k];
        frame += ms[k];
        ++used;
    }
    return used && frame > 0 ? (float)(100.0 * cpu / frame) : -1;
}

void debug_stats_commit_mb(uint64_t total_pagefile_bytes, uint64_t avail_pagefile_bytes, int* used_mb, int* total_mb) {
    uint64_t used_bytes, used, total;
    if (!used_mb || !total_mb) return;
    *used_mb = *total_mb = -1;
    if (total_pagefile_bytes == 0) return;
    used_bytes = avail_pagefile_bytes <= total_pagefile_bytes ? total_pagefile_bytes - avail_pagefile_bytes : 0;
    used = used_bytes / MB;
    total = total_pagefile_bytes / MB;
    *used_mb = used > (uint64_t)INT_MAX ? INT_MAX : (int)used;
    *total_mb = total > (uint64_t)INT_MAX ? INT_MAX : (int)total;
}

int debug_stats_bytes_to_mb(uint64_t bytes) {
    uint64_t megabytes = bytes / MB;
    return megabytes > (uint64_t)INT_MAX ? INT_MAX : (int)megabytes;
}

int debug_stats_u32_to_int(uint32_t value) {
    return value > (uint32_t)INT_MAX ? INT_MAX : (int)value;
}

int debug_stats_u64_to_int(uint64_t value) {
    return value > (uint64_t)INT_MAX ? INT_MAX : (int)value;
}

int debug_stats_pending_count(uint64_t submitted, uint64_t done) {
    return submitted > done ? debug_stats_u64_to_int(submitted - done) : 0;
}

int debug_stats_counter_delta(uint64_t now, uint64_t before) {
    return now > before ? debug_stats_u64_to_int(now - before) : 0;
}

float debug_stats_upload_mb_s(uint64_t bytes_delta, uint64_t dt_ns) {
    if (dt_ns == 0) return -1.0f;
    return (float)((double)bytes_delta / (double)MB / ((double)dt_ns / 1e9));
}

int debug_stats_vram_other_mb(int total_used_mb, int rt_mb, int tex_mb, int buf_mb) {
    int64_t pools, other;
    if (total_used_mb < 0 || rt_mb < 0 || tex_mb < 0 || buf_mb < 0) return -1;
    pools = (int64_t)rt_mb + tex_mb + buf_mb;
    other = (int64_t)total_used_mb - pools;
    return other > 0 ? (int)other : 0;
}

/* the upload sample j calls back from the newest, j below g_upload_count. Under g_lock */
static const UploadSample* upload_back(int j) {
    return &g_upload_ring[(g_upload_next + DEBUG_STATS_RING - 1 - j) % DEBUG_STATS_RING];
}

/* pushes one upload sample and returns the mean rate over the newest 1 s window, -1 before a full window.
   Under g_lock */
static float upload_rate_sample(uint64_t now_ns, uint64_t bytes) {
    const UploadSample* base = NULL;
    uint64_t dt_ns, delta;
    int j;
    g_upload_ring[g_upload_next] = (UploadSample){now_ns, bytes};
    g_upload_next = (g_upload_next + 1) % DEBUG_STATS_RING;
    if (g_upload_count < DEBUG_STATS_RING) ++g_upload_count;
    for (j = 0; j < g_upload_count; ++j) {
        const UploadSample* s = upload_back(j);
        if (now_ns >= s->ns && now_ns - s->ns >= UPLOAD_WINDOW_NS) {
            base = s;
            break;
        }
    }
    if (!base && g_upload_count == DEBUG_STATS_RING) base = upload_back(DEBUG_STATS_RING - 1);
    if (!base) return -1.0f;
    dt_ns = now_ns >= base->ns ? now_ns - base->ns : 0;
    delta = bytes >= base->bytes ? bytes - base->bytes : 0;
    return debug_stats_upload_mb_s(delta, dt_ns);
}

void debug_stats_frame(uint64_t now_ns, uint64_t prep_ns, uint64_t pipeline_wait_ms, uint64_t texture_uploads,
                       const DebugStatsVramPools* vram, const DebugStatsTransfers* transfers,
                       const DebugStatsRuntime* runtime) {
    uint64_t cpu = snx_process_cpu_ns();
    pm_lock(&g_lock);
    if (vram) {
        g_vram.rt_count = debug_stats_u32_to_int(vram->rt_count);
        g_vram.rt_mb = debug_stats_bytes_to_mb(vram->rt_bytes);
        g_vram.rt_parked = debug_stats_u32_to_int(vram->rt_parked);
        g_vram.tex_count = debug_stats_u32_to_int(vram->tex_count);
        g_vram.tex_mb = debug_stats_bytes_to_mb(vram->tex_bytes);
        g_vram.buf_count = debug_stats_u32_to_int(vram->buf_count);
        g_vram.buf_mb = debug_stats_bytes_to_mb(vram->buf_bytes);
        g_vram.trimmed_mb = debug_stats_bytes_to_mb(vram->trimmed_bytes);
        g_vram.heap_used_mb = vram->has_heap_used ? debug_stats_bytes_to_mb(vram->heap_used_bytes) : -1;
        g_vram_init = 1;
    }
    if (transfers) {
        g_transfers.submits_pending_gfx = debug_stats_pending_count(transfers->gfx_submitted, transfers->gfx_done);
        g_transfers.submits_pending_compute =
            debug_stats_pending_count(transfers->compute_submitted, transfers->compute_done);
        g_transfers.cpu_landings = debug_stats_u64_to_int(transfers->cpu_landings);
        g_transfers.rt_readbacks = debug_stats_u64_to_int(transfers->rt_readbacks);
        g_transfers.tex_upload_mb_s = upload_rate_sample(now_ns, transfers->tex_upload_bytes);
        g_transfers_init = 1;
    }
    if (runtime) {
        g_runtime.pipes_gfx = debug_stats_u64_to_int(runtime->gfx_pipes);
        g_runtime.pipes_compute = debug_stats_u64_to_int(runtime->compute_pipes);
        g_runtime.prewarm_made = debug_stats_u64_to_int(runtime->prewarm_made);
        g_runtime.prewarm_left = debug_stats_u64_to_int(runtime->prewarm_left);
        g_runtime.pipeline_wait_hits = debug_stats_u64_to_int(runtime->wait_hits);
        if (g_runtime.have_prev) {
            g_runtime.draws_per_frame = debug_stats_counter_delta(runtime->draws, g_runtime.draws_prev);
            g_runtime.dispatches_per_frame = debug_stats_counter_delta(runtime->dispatches, g_runtime.dispatches_prev);
        } else {
            g_runtime.draws_per_frame = g_runtime.dispatches_per_frame = -1;
            g_runtime.have_prev = 1;
        }
        g_runtime.draws_prev = runtime->draws;
        g_runtime.dispatches_prev = runtime->dispatches;
        g_runtime_init = 1;
    }
    if (!g_first_set) {
        g_first_ns = plat_ns();
        g_first_set = 1;
    }
    if (g_last_ns) {
        FrameRecord r = {.ms = (float)(now_ns - g_last_ns) / 1e6f,
                         .prep_ms = (float)prep_ns / 1e6f,
                         .cpu_ms = cpu && g_cpu_ns ? (float)(cpu - g_cpu_ns) / 1e6f : -1,
                         .wait_ms = (float)(pipeline_wait_ms - g_wait_ms),
                         .uploads = (float)(texture_uploads - g_uploads)};
        g_ring[g_next] = r;
        g_next = (g_next + 1) % DEBUG_STATS_RING;
        if (g_count < DEBUG_STATS_RING) ++g_count;
    }
    g_last_ns = now_ns;
    g_cpu_ns = cpu;
    g_wait_ms = pipeline_wait_ms;
    g_uploads = texture_uploads;
    pm_unlock(&g_lock);
}

/* the record j frames back from the newest, j below g_count. Under g_lock */
static const FrameRecord* back(int j) { return &g_ring[(g_next + DEBUG_STATS_RING - 1 - j) % DEBUG_STATS_RING]; }

/* the latest record's field, -1 when there is no record or it had no value (< 0). Under g_lock */
static float latest(size_t offset) {
    if (g_count == 0) return -1;
    float v = *(const float*)((const char*)back(0) + offset);
    return v < 0 ? -1 : v;
}

/* the mean of the field over the last AVERAGED_FRAMES, -1 when there are none or a record had no value (< 0).
   Used for cpu_ms, whose GetProcessTimes advances in ~15.6 ms steps, and for the pipeline wait mean. Under g_lock */
static float mean(size_t offset) {
    int n = g_count < AVERAGED_FRAMES ? g_count : AVERAGED_FRAMES, j, used = 0;
    double sum = 0;
    for (j = 0; j < n; ++j) {
        float v = *(const float*)((const char*)back(j) + offset);
        if (v < 0) continue;
        sum += v;
        ++used;
    }
    return used ? (float)(sum / used) : -1;
}

void debug_stats_get(DebugStats* out) {
    float ring_ms[DEBUG_STATS_RING], low_1pct, low_01pct;
    float cpu_win[AVERAGED_FRAMES], ms_win[AVERAGED_FRAMES];
    uint64_t first;
    int j, n, graph, first_set;
    int wn = 0;
    if (!out) return;
    *out = (DebugStats){0};
    pm_lock(&g_lock);
    if (!g_hw_init) {
        g_hw = unknown_machine();
        g_hw_init = 1;
    }
    if (!g_vram_init) {
        unknown_vram();
        g_vram_init = 1;
    }
    if (!g_transfers_init) {
        unknown_transfers();
        g_transfers_init = 1;
    }
    if (!g_runtime_init) {
        unknown_runtime();
        g_runtime_init = 1;
    }
    n = g_count;
    graph = n < DEBUG_STATS_FRAMES ? n : DEBUG_STATS_FRAMES;
    out->frame_count = graph;
    for (j = 0; j < graph; ++j) out->frame_ms[graph - 1 - j] = back(j)->ms;
    out->fps = out->frame_last_ms = out->frame_max_ms = -1;
    if (graph >= 2) {
        double span = 0;
        float max = 0;
        for (j = 0; j < graph; ++j) {
            span += back(j)->ms;
            if (back(j)->ms > max) max = back(j)->ms;
        }
        out->fps = span > 0 ? (float)(graph * 1000.0 / span) : -1;
        out->frame_last_ms = back(0)->ms;
        out->frame_max_ms = max;
    }
    for (j = 0; j < n; ++j) ring_ms[j] = g_ring[j].ms;
    for (j = 0; j < (n < AVERAGED_FRAMES ? g_count : AVERAGED_FRAMES); ++j) {
        const FrameRecord* r = back(j);
        cpu_win[wn] = r->cpu_ms;
        ms_win[wn] = r->ms;
        ++wn;
    }
    out->prep_ms = latest(offsetof(FrameRecord, prep_ms));
    out->cpu_ms = mean(offsetof(FrameRecord, cpu_ms));
    out->pipeline_wait_ms = latest(offsetof(FrameRecord, wait_ms));
    out->pipeline_wait_ms_avg = mean(offsetof(FrameRecord, wait_ms));
    out->texture_uploads = latest(offsetof(FrameRecord, uploads));
    first_set = g_first_set;
    first = g_first_ns;
    out->gpu_load = g_hw.gpu_load;
    out->gpu_temp = g_hw.gpu_temp;
    out->gpu_power = g_hw.gpu_power;
    out->vram_used_mb = g_hw.vram_used_mb;
    out->vram_total_mb = g_hw.vram_total_mb;
    out->vram_clock_mhz = g_hw.vram_clock_mhz;
    out->gpu_clock_mhz = g_hw.gpu_clock_mhz;
    out->cpu_load = g_hw.cpu_load;
    out->cpu_temp = g_hw.cpu_temp;
    out->cpu_power = g_hw.cpu_power;
    out->ram_used_mb = g_hw.ram_used_mb;
    out->ram_total_mb = g_hw.ram_total_mb;
    out->game_ram_mb = g_hw.game_ram_mb;
    out->commit_used_mb = g_hw.commit_used_mb;
    out->commit_total_mb = g_hw.commit_total_mb;
    out->vram_rt_count = g_vram.rt_count;
    out->vram_rt_mb = g_vram.rt_mb;
    out->vram_rt_parked = g_vram.rt_parked;
    out->vram_tex_count = g_vram.tex_count;
    out->vram_tex_mb = g_vram.tex_mb;
    out->vram_buf_count = g_vram.buf_count;
    out->vram_buf_mb = g_vram.buf_mb;
    out->vram_trimmed_mb = g_vram.trimmed_mb;
    {
        int total_used_mb = -1;
        if (g_nvml_state == NVML_AVAILABLE) total_used_mb = g_hw.vram_used_mb;
        else if (g_nvml_state == NVML_UNAVAILABLE) total_used_mb = g_vram.heap_used_mb;
        out->vram_driver_other_mb = debug_stats_vram_other_mb(total_used_mb, g_vram.rt_mb, g_vram.tex_mb, g_vram.buf_mb);
    }
    out->submits_pending_gfx = g_transfers.submits_pending_gfx;
    out->submits_pending_compute = g_transfers.submits_pending_compute;
    out->cpu_landings = g_transfers.cpu_landings;
    out->rt_readbacks = g_transfers.rt_readbacks;
    out->tex_upload_mb_s = g_transfers.tex_upload_mb_s;
    out->pipes_gfx = g_runtime.pipes_gfx;
    out->pipes_compute = g_runtime.pipes_compute;
    out->prewarm_made = g_runtime.prewarm_made;
    out->prewarm_left = g_runtime.prewarm_left;
    out->pipeline_wait_hits = g_runtime.pipeline_wait_hits;
    out->draws_per_frame = g_runtime.draws_per_frame;
    out->dispatches_per_frame = g_runtime.dispatches_per_frame;
    pm_unlock(&g_lock);
    out->cpu_percent = debug_stats_cpu_percent(cpu_win, ms_win, wn);
    debug_stats_lows(ring_ms, n, &low_1pct, &low_01pct);
    out->low_1pct_ms = low_1pct;
    out->low_01pct_ms = low_01pct;
    out->uptime_s = first_set ? (float)((double)(plat_ns() - first) / 1e9) : 0;
    out->commit = snx_build_commit();
}

/* ---------------------------------------------------------------- NVIDIA: NVML, loaded at run time. It comes with
   the driver, so nothing of NVIDIA's is shipped or linked, and a machine without it reports the GPU as unknown.
   The types have NVML's shapes: an opaque device pointer, and int for its enum results */
typedef struct NvmlDeviceOpaque* NvmlDevice;
typedef struct {
    unsigned gpu, memory;
} NvmlUtilization;
typedef struct {
    unsigned long long total, free, used;
} NvmlMemory;
typedef struct {
    void* library;
    int initialized;
    int (*init)(void);
    int (*shutdown)(void);
    int (*count)(unsigned*);
    int (*handle)(unsigned, NvmlDevice*);
    int (*uuid)(NvmlDevice, char*, unsigned);
    int (*utilization)(NvmlDevice, NvmlUtilization*);
    int (*temperature)(NvmlDevice, int, unsigned*);
    int (*power)(NvmlDevice, unsigned*);
    int (*memory)(NvmlDevice, NvmlMemory*);
    int (*clock)(NvmlDevice, int, unsigned*);
    NvmlDevice device;
} Nvml;

static void nvml_unload(Nvml* n) {
    if (n->initialized) n->shutdown();
    if (n->library) snx_library_close(n->library);
    *n = (Nvml){0};
}

/* the symbol into the function pointer at slot, through memcpy: an object pointer and a function pointer don't alias */
static int nvml_bind(Nvml* n, void* slot, const char* symbol) {
    void* address = snx_library_symbol(n->library, symbol);
    if (!address) {
        LOG("debug: the NVIDIA management library has no %s\n", symbol);
        return 0;
    }
    memcpy(slot, &address, sizeof address);
    return 1;
}

/* the text of a Vulkan device UUID the way NVML writes its own: GPU-xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx */
static void uuid_text(const uint8_t uuid[UUID_BYTES], char* out, size_t size) {
    static const char HEX[] = "0123456789abcdef";
    size_t at = 4;
    if (size < UUID_TEXT_MAX) return;
    memcpy(out, "GPU-", 4);
    for (int i = 0; i < UUID_BYTES; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out[at++] = '-';
        out[at++] = HEX[uuid[i] >> 4];
        out[at++] = HEX[uuid[i] & 15];
    }
    out[at] = 0;
}

static int same_uuid(const char* a, const char* b) {
    for (; *a && *b; ++a, ++b)
        if (snx_to_lower(*a) != snx_to_lower(*b)) return 0;
    return *a == *b;
}

/* opens NVML and picks the device that has the rendering Vulkan device's UUID. 0 with the cause logged and nothing
   left open: the GPU then shows as unknown */
static int nvml_load(Nvml* n, const uint8_t vulkan_uuid[UUID_BYTES]) {
#ifdef _WIN32
    static const char* const NAMES[] = {"nvml.dll", "C:\\Program Files\\NVIDIA Corporation\\NVSMI\\nvml.dll"};
#else
    static const char* const NAMES[] = {"libnvidia-ml.so.1"};
#endif
    char error[160] = "", wanted[UUID_TEXT_MAX];
    unsigned count = 0;
    int result;
    for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES && !n->library; ++i)
        n->library = snx_library_open(NAMES[i], error, sizeof error);
    if (!n->library) {
        LOG("debug: no NVIDIA management library (last try: %s)\n", error);
        return 0;
    }
    if (!nvml_bind(n, &n->init, "nvmlInit_v2") || !nvml_bind(n, &n->shutdown, "nvmlShutdown") ||
        !nvml_bind(n, &n->count, "nvmlDeviceGetCount_v2") || !nvml_bind(n, &n->handle, "nvmlDeviceGetHandleByIndex_v2") ||
        !nvml_bind(n, &n->uuid, "nvmlDeviceGetUUID") || !nvml_bind(n, &n->utilization, "nvmlDeviceGetUtilizationRates") ||
        !nvml_bind(n, &n->temperature, "nvmlDeviceGetTemperature") || !nvml_bind(n, &n->power, "nvmlDeviceGetPowerUsage") ||
        !nvml_bind(n, &n->memory, "nvmlDeviceGetMemoryInfo") || !nvml_bind(n, &n->clock, "nvmlDeviceGetClockInfo")) {
        nvml_unload(n);
        return 0;
    }
    if ((result = n->init())) {
        LOG("debug: nvmlInit_v2 failed with %d\n", result);
        nvml_unload(n);
        return 0;
    }
    n->initialized = 1;
    if ((result = n->count(&count))) {
        LOG("debug: nvmlDeviceGetCount_v2 failed with %d\n", result);
        nvml_unload(n);
        return 0;
    }
    uuid_text(vulkan_uuid, wanted, sizeof wanted);
    for (unsigned i = 0; i < count; ++i) {
        NvmlDevice dev;
        char text[UUID_TEXT_MAX];
        if (n->handle(i, &dev) || n->uuid(dev, text, sizeof text)) continue;
        if (same_uuid(text, wanted)) {
            n->device = dev;
            return 1;
        }
    }
    LOG("debug: none of the %u NVML devices has the rendering GPU's UUID (%s): the GPU shows as unknown\n", count, wanted);
    nvml_unload(n);
    return 0;
}

static void nvml_poll(const Nvml* n, DebugStats* s) {
    NvmlUtilization u;
    NvmlMemory m;
    unsigned v;
    if (!n->utilization(n->device, &u)) s->gpu_load = (int)u.gpu;
    if (!n->temperature(n->device, NVML_TEMPERATURE_GPU, &v)) s->gpu_temp = (int)v;
    if (!n->power(n->device, &v)) s->gpu_power = (int)((v + 500) / 1000); /* milliwatts */
    if (!n->memory(n->device, &m)) {
        s->vram_used_mb = (int)(m.used / MB);
        s->vram_total_mb = (int)(m.total / MB);
    }
    if (!n->clock(n->device, NVML_CLOCK_MEM, &v)) s->vram_clock_mhz = (int)v;
    if (!n->clock(n->device, NVML_CLOCK_GRAPHICS, &v)) s->gpu_clock_mhz = (int)v;
}

/* ---------------------------------------------------------------- the machine's processor and memory */
#ifdef _WIN32
static uint64_t filetime(FILETIME f) { return (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime; }

static void system_poll(DebugStats* s) {
    static uint64_t idle_was, total_was;
    FILETIME idle, kernel, user;
    MEMORYSTATUSEX mem = {.dwLength = sizeof mem};
    if (GetSystemTimes(&idle, &kernel, &user)) {
        uint64_t i = filetime(idle), total = filetime(kernel) + filetime(user); /* the kernel's time holds the idle */
        if (total_was && total > total_was) s->cpu_load = (int)(100 - (i - idle_was) * 100 / (total - total_was));
        idle_was = i;
        total_was = total;
    }
    if (GlobalMemoryStatusEx(&mem)) {
        s->ram_total_mb = (int)(mem.ullTotalPhys / MB);
        s->ram_used_mb = (int)((mem.ullTotalPhys - mem.ullAvailPhys) / MB);
        debug_stats_commit_mb(mem.ullTotalPageFile, mem.ullAvailPageFile, &s->commit_used_mb, &s->commit_total_mb);
    }
}
#else
static void system_poll(DebugStats* s) { (void)s; }
#endif

static DebugStats unknown_machine(void) {
    DebugStats s = {0};
    s.gpu_load = s.gpu_temp = s.gpu_power = s.vram_used_mb = s.vram_total_mb = s.vram_clock_mhz = -1;
    s.gpu_clock_mhz = -1;
    s.cpu_load = s.cpu_temp = s.cpu_power = s.ram_used_mb = s.ram_total_mb = s.game_ram_mb = -1;
    s.commit_used_mb = s.commit_total_mb = -1;
    return s;
}

static void unknown_vram(void) {
    g_vram.rt_count = g_vram.rt_mb = g_vram.rt_parked = -1;
    g_vram.tex_count = g_vram.tex_mb = -1;
    g_vram.buf_count = g_vram.buf_mb = g_vram.trimmed_mb = -1;
    g_vram.heap_used_mb = -1;
}

static void unknown_transfers(void) {
    g_transfers.submits_pending_gfx = g_transfers.submits_pending_compute = -1;
    g_transfers.cpu_landings = g_transfers.rt_readbacks = -1;
    g_transfers.tex_upload_mb_s = -1.0f;
}

static void unknown_runtime(void) {
    g_runtime.pipes_gfx = g_runtime.pipes_compute = -1;
    g_runtime.prewarm_made = g_runtime.prewarm_left = -1;
    g_runtime.pipeline_wait_hits = -1;
    g_runtime.draws_per_frame = g_runtime.dispatches_per_frame = -1;
}

static void machine_thread(void* arg) {
    plat_thread_role(PLAT_ROLE_BG);
    Nvml nvml = {0};
    uint8_t uuid[UUID_BYTES];
    int have_nvml, polled = 0;
    (void)arg;
    SNX_THREAD_NAME("Debug stats");
    pm_lock(&g_lock);
    memcpy(uuid, g_gpu_uuid, sizeof uuid);
    pm_unlock(&g_lock);
    have_nvml = nvml_load(&nvml, uuid);
    pm_lock(&g_lock);
    g_nvml_state = have_nvml ? NVML_AVAILABLE : NVML_UNAVAILABLE;
    pm_unlock(&g_lock);
    for (;;) {
        if (__atomic_load_n(&g_demand, __ATOMIC_ACQUIRE)) {
            DebugStats s = unknown_machine();
            if (have_nvml) nvml_poll(&nvml, &s);
            system_poll(&s);
            s.game_ram_mb = (int)(snx_footprint() / MB);
            pm_lock(&g_lock);
            g_hw = s;
            pm_unlock(&g_lock);
            polled = 1;
        } else if (polled) { /* closed: the next open starts from unknown, not from the last reading */
            pm_lock(&g_lock);
            g_hw = unknown_machine();
            pm_unlock(&g_lock);
            polled = 0;
        }
        plat_sleep_ns((int64_t)POLL_NS);
    }
}

void debug_stats_hardware_demand(const uint8_t* gpu_uuid) {
    __atomic_store_n(&g_demand, gpu_uuid != NULL, __ATOMIC_RELEASE);
    if (!gpu_uuid) return;
    pm_lock(&g_lock);
    if (!g_thread_tried) {
        g_thread_tried = 1;
        g_hw = unknown_machine();
        memcpy(g_gpu_uuid, gpu_uuid, sizeof g_gpu_uuid);
        if (plat_thread(machine_thread, NULL, THREAD_STACK)) { /* 0 is a thread started */
            LOG("debug: the thread that reads the machine did not start: the hardware lines show as unknown\n");
            g_nvml_state = NVML_UNAVAILABLE;
        }
    }
    pm_unlock(&g_lock);
}

int debug_stats_hardware_demanded(void) { return __atomic_load_n(&g_demand, __ATOMIC_ACQUIRE); }

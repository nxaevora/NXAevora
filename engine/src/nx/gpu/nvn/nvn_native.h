/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#ifndef SNX_NVN_NATIVE_H
#define SNX_NVN_NATIVE_H

#include "common/cpu/aarch64/cpu.h"
#include "nx/gpu/gpu.h"
#include "nx/gpu/nvn/nvn_blend_slots.h"
#include "nx/gpu/nvn/nvn_replay.h"

/* nvn_legacy=0: the host answers the NVN functions that the game resolves, and the game's NVN library does not run
   (nvn-design.md). Init runs once the game's symbols and dispatch table are loaded, before nvn_trace_init and
   before any guest thread starts. */
void nvn_native_init(void);
/* at a clean exit: the functions that the game called and the host does not have */
void nvn_native_report(void);
/* SNX_ARCEUS_NVN_BLEND_TARGETS: a blend slot per colour target in the replay (nvn_blend_slots.h), read once at
   start */
extern int g_nvn_blend_targets;
/* 1 once nvn_native_init found nvn_legacy=0 and hooked the loader */
/* SNX_ARCEUS_PERF_REPLAY=1: the draw's bind walks stop at a table's last set flag (nvn_dirty.h), read once at start.
   2: also a draw's words go to the engine as they are written (nvn_word_sink, PERF-30). 3: also the header helpers
   act on the decoder's state without their words (NvnWordSink.direct) */
extern int g_perf_replay;
int nvn_native_active(void);
/* the host handler of an NVN function by name, or NULL when the host has none (the selftest compares it with the
   library). It does not need nvn_legacy=0. */
GuestFn nvn_native_handler(const char* name);
/* The device of the host record of a queue, for the execution test. 0 when the queue has no record. */
uint64_t nvn_native_queue_device(uint64_t queue);

/* The host records of the NVN objects: read under the object lock by the Asagiri object_find callback
   (gpu/nvn/nvn_asagiri.c). */
typedef struct {
    uint64_t device;
    NvnSyncState state;
    uint32_t syncpoint; /* the syncpoint id of the queue with the newest fence */
    uint32_t value;     /* what that queue promises to reach for the newest fence */
    uint32_t serial;    /* the newest fence of this sync */
} SyncRec;
/* The program records: the shader header stays in the game's memory, and the host copies the small control block.
   SetShadersExt validates all entries before it replaces the table. */
typedef struct {
    uint64_t header;              /* the guest address of the shader header */
    uint64_t entry_word;          /* the +0 word of the entry that named the shader */
    uint32_t code_offset;         /* h+0x708 plus the low 32 bits of entry_word, from SetShaders */
    uint32_t cb_offset;           /* h+0x700 plus the low 32 bits of entry_word, from SetShaders */
    uint8_t control[0x18];
    uint8_t has_control;
} ProgramStageRec;
typedef struct {
    uint64_t device;
    uint64_t set_ns; /* host time of the last successful program_set_shaders, 0 when not known */
    uint32_t device_generation;
    uint32_t stage_mask;
    uint32_t shader_revision; /* incremented on each successful program_set_shaders; shader_get snapshots it */
    ProgramStageRec stage[NVN_PROGRAM_STAGES];
    uint32_t compute_block[3];     /* block_x, block_y and block_z of the compute stage, else 0 */
    uint32_t compute_shared_bytes; /* shared_bytes of the compute stage, else 0 */
    uint32_t word_count;
    uint32_t words[NVN_PROGRAM_WORDS_MAX];
} ProgramRec;
/* G2 and G5: pool state stays in host records. A pool maps its storage at its GPU address from Initialize to
   Finalize (nvn_gpu_map_range), so the renderer reads the pool by GPU address. */
typedef struct {
    uint64_t device, storage, size, gpu_address;
    /* The block linear range of a normal pool: a second range over the same storage. 0 for a virtual pool. */
    uint64_t block_linear_address;
    uint32_t flags;
    /* A virtual pool owns one entry for each 64 KiB page: the CPU address that the page maps, 0 unmapped.
       A normal pool has no table (page_cpu NULL, page_count 0). */
    uint64_t* page_cpu;
    uint32_t page_count;
} MemoryPoolRec;
typedef struct {
    uint64_t memory_pool, offset;
    uint32_t count;
    uint32_t memory_pool_generation;
} DescriptorPoolRec;
/* An event holds the pool and the offset that its builder had at EventInitialize. Its value word lives in the pool. */
typedef struct { uint64_t pool, offset; } EventRec;

/* The bind state of one buffer slot. bound follows the library: a size 0 uniform or vertex bind is stored but not active.
   plural is 1 when the bind came from a plural function and keeps the library's packet form at the draw. */
typedef struct { uint64_t addr, size; uint8_t bound, plural; } NvnBindEntry;
/* The state of one state-object bind, stored by the replay from the bind state op. */
typedef struct { uint32_t w[NVN_STATE_WORDS_MAX]; uint8_t bound; } NvnBoundState;
/* The value of a bind dirty flag: the bind stored new state that the next draw has not sent yet. */
#define NVN_BIND_DIRTY 1u
/* The state behind the callbacks of a replay (nvn-design.md, 3c decision 6). The frame job owns it for one replay. */
typedef struct {
    GpuChannel* channel; /* the private channel that the methods go to, used on the GPU thread only */
    uint32_t clip_limit; /* the device word at +0x18: 0 until its source is known, then SetRenderTargets is refused */
    /* The texture binds of one frame job: written by the replay, read by the shader and pipeline stage later. The host
       struct starts zeroed at each frame job, and the table is not cleared between the command lists of one job. */
    uint64_t texture_handle[NVN_BIND_STAGE_MAX + 1u][NVN_BIND_SLOT_MAX];
    uint8_t texture_bound[NVN_BIND_STAGE_MAX + 1u][NVN_BIND_SLOT_MAX];
    uint8_t texture_plural[NVN_BIND_STAGE_MAX + 1u][NVN_BIND_SLOT_MAX];
    uint8_t texture_dirty[NVN_BIND_STAGE_MAX + 1u][NVN_BIND_SLOT_MAX];
    /* The buffer binds of one frame job, written by the replay and read by the shader and pipeline stage later. */
    NvnBindEntry uniform[NVN_BIND_STAGE_MAX + 1u][NVN_UNIFORM_SLOT_MAX];
    NvnBindEntry storage[NVN_BIND_STAGE_MAX + 1u][NVN_STORAGE_SLOT_MAX];
    NvnBindEntry vertex[NVN_VERTEX_SLOT_MAX];
    NvnBindEntry xfb[NVN_XFB_SLOT_MAX];
    uint8_t uniform_dirty[NVN_BIND_STAGE_MAX + 1u][NVN_UNIFORM_SLOT_MAX];
    uint8_t storage_dirty[NVN_BIND_STAGE_MAX + 1u][NVN_STORAGE_SLOT_MAX];
    uint8_t vertex_dirty[NVN_VERTEX_SLOT_MAX];
    /* The set flags of each dirty table above, per stage, kept by nvn_dirty.h's helpers (PERF-2) */
    uint16_t texture_dirty_n[NVN_BIND_STAGE_MAX + 1u], uniform_dirty_n[NVN_BIND_STAGE_MAX + 1u];
    uint16_t storage_dirty_n[NVN_BIND_STAGE_MAX + 1u], vertex_dirty_n;
    /* The bound state objects of one frame job, written by the replay and read by the pipeline stage later. */
    NvnBoundState state[NVN_STATE_COUNT];
    uint8_t state_dirty[NVN_STATE_COUNT];
    uint32_t dirty_groups; /* 16-bit state mask + bits 16..21 for vertex/uniform/storage/texture graphics binds */
    /* Per-job confirmations. Any replacement clears its flag until the send succeeds. */
    uint8_t texture_sent[NVN_BIND_STAGE_COMPUTE][NVN_BIND_SLOT_MAX];
    uint8_t storage_sent[NVN_BIND_STAGE_COMPUTE][NVN_STORAGE_SLOT_MAX];
    uint8_t uniform_sent[NVN_BIND_STAGE_COMPUTE][NVN_UNIFORM_SLOT_MAX];
    uint8_t vertex_sent[NVN_VERTEX_SLOT_MAX], state_sent[NVN_STATE_COUNT];
    uint8_t vattrib_sent, vstream_sent;
    uint32_t const_base_sent;
    uint16_t storage_skipped[NVN_BIND_STAGE_COMPUTE]; /* low slots skipped since the last draw */
    uint8_t storage_alias;
    /* The blend binds by colour target, unused with SNX_ARCEUS_NVN_BLEND_TARGETS=0 */
    NvnBlendSlots blend;
    /* The draws, dispatches and program binds of one frame job. The replay thread writes them without a lock. */
    uint64_t draws[NVN_DRAW_KIND_COUNT];
    NvnOpDraw last_draw;
    uint64_t dispatches;       /* sent dispatches: a refusal does not count */
    uint32_t dispatch_refusals;
    uint32_t last_dispatch[3];
    uint64_t program[NVN_PROGRAM_STAGE_COUNT]; /* 0: no program of that stage */
    /* The 18 plain words of the bound compute program, stored by the replay at BindProgram. */
    uint32_t compute_words[NVN_PROGRAM_COMPUTE_WORDS];
    uint8_t compute_valid;
    /* The bound vertex state of one frame job. The replay thread writes it without a lock, and it is not cleared
       between the command lists of one job. */
    struct { uint32_t w; uint8_t enabled; } vertex_attrib[NVN_VERTEX_ATTRIB_MAX];
    struct { uint32_t stride, divisor; uint8_t enabled; } vertex_stream[NVN_VERTEX_STREAM_MAX];
    uint8_t vertex_attrib_dirty, vertex_stream_dirty;
    uint32_t vattrib_binds, vstream_binds;
    /* The clears, copies, reports and image binds of one frame job. The replay thread writes them without a lock. */
    uint64_t gpu_ops[NVN_OP_COUNT];
    NvnOpReportCounter last_report;
    NvnOpBindImage last_bind_image;
    /* Set at the first graphics program bind of the frame job, after the region base is written once. */
    uint8_t region_base_sent;
    /* The bind methods sent at the draws of the frame job, and the binds that a builder refused. */
    uint32_t bind_methods, bind_refusals;
} NvnNativeReplayHost;
/* Fills env for the replay of host lists. The callbacks read the records of the host under its lock and write
   methods on host->channel. window_origin_flip is 1 when the device window origin mode is 1. */
void nvn_native_replay_env(NvnNativeReplayHost* host, int window_origin_flip, NvnReplayEnv* env);
/* Replays the ops of the live command list that handle names on ch, with a host state of its own (the selftest). GPU
   thread only. 0, or -1 when the handle is not a live list, or the host state cannot be allocated */
int nvn_native_selftest_replay(GpuChannel* ch, uint64_t handle, int window_origin_flip, NvnReplayStats* stats);
/* Builds the queue init stream for the selftest's private channels, with the library's queue builders on a host arena
   (the macro code and the default state that a command buffer runs on). The selftest has no device record, so the
   window origin and the depth mode come from its device. Guest thread. The caller frees *words. 1 on success */
int nvn_native_selftest_init_words(CPU* c, uint32_t window_origin, uint32_t depth_mode, uint32_t** words,
                                   uint32_t* count);

#endif

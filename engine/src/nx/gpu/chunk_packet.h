/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The replay chunk packet (issue #184, option D, unit 1a): the 3D registers and bind table a channel had at the
   chunk's first event, then the ordered events of the chunk. Pure host code: no Vulkan and no game memory. The
   switch SNX_ARCEUS_REPLAY_CHUNKS reads 0 off, 1 capture and the count cut, 2 also the check, 3 capture with
   the time cut, 4 that and the register view, 5 that and the view check. */
#ifndef SNX_CHUNK_PACKET_H
#define SNX_CHUNK_PACKET_H
#include <stddef.h>
#include <stdint.h>

/* the fixed sizes: the 3D engine's method words (gpu.h GPU_ENGINE_METHODS), a constant buffer's five stages and
   eighteen slots (gpu.h cbind), and the count cut's draws plus GPU ops */
#define CHUNK_R3D_WORDS 0x1000u
#define CHUNK_CB_STAGES 5u
#define CHUNK_CB_SLOTS 18u
#define CHUNK_MAX_ITEMS 64u
/* the first allocation of the stream's words and the headers; both double */
#define CHUNK_STREAM_WORDS_INITIAL 128u
#define CHUNK_HEADERS_INITIAL 4u
/* the tag word's bit fields, low bit first: the kind, the channel, then the method or the stage and slot, then the
   method write's register groups (GpuChannel.r3d_dirty; 0x80 is maxwell/engines.c:445's G_ACTS, the switch's own
   methods) */
#define CHUNK_TAG_KIND_SHIFT 0u
#define CHUNK_TAG_KIND_BITS 2u
#define CHUNK_TAG_CHANNEL_SHIFT (CHUNK_TAG_KIND_SHIFT + CHUNK_TAG_KIND_BITS)
#define CHUNK_TAG_CHANNEL_BITS 7u
#define CHUNK_TAG_FIELD_SHIFT (CHUNK_TAG_CHANNEL_SHIFT + CHUNK_TAG_CHANNEL_BITS)
#define CHUNK_TAG_METHOD_BITS 12u
#define CHUNK_TAG_DIRTY_SHIFT (CHUNK_TAG_FIELD_SHIFT + CHUNK_TAG_METHOD_BITS)
#define CHUNK_TAG_DIRTY_BITS 8u
#define CHUNK_TAG_STAGE_SHIFT CHUNK_TAG_FIELD_SHIFT
#define CHUNK_TAG_STAGE_BITS 3u
#define CHUNK_TAG_SLOT_SHIFT (CHUNK_TAG_STAGE_SHIFT + CHUNK_TAG_STAGE_BITS)
#define CHUNK_TAG_SLOT_BITS 5u
/* the words of each event, the tag included */
#define CHUNK_METHOD_WORDS 2u
#define CHUNK_BIND_WORDS 4u
#define CHUNK_DRAW_WORDS 10u
#define CHUNK_GPU_OP_WORDS 2u
/* the channel buffer's inline index bound, maxwell/engines.c:328 (INLINE_MAX): one draw's slice is at most this many
   words; a larger slice fails the capture */
#define CHUNK_INLINE_MAX (16u << 20)
/* the first allocation of the packet's inline index words; it doubles */
#define CHUNK_INLINE_WORDS_INITIAL 256u

/* why a chunk ended, the host submit that ran (cmd.c submit) */
enum {
    CHUNK_CUT_COUNT = 0, /* the count cut: CHUNK_MAX_ITEMS draws plus GPU ops */
    CHUNK_CUT_CAP,       /* vk_frame_check's submission, pool or set cap */
    CHUNK_CUT_READBACK,  /* vk_submit_for_readback */
    CHUNK_CUT_SWAPCHAIN, /* the present's submission */
    CHUNK_CUT_FINISH,    /* vk_finish */
    CHUNK_CUT_PRESENT,   /* vk_frame_next at the present */
    CHUNK_CUT_OTHER,     /* any other submit: release, image, compute, nvdec */
    CHUNK_CUT_TIME,      /* vk_frame_check's time cut: SUBMIT_EVERY_NS */
    CHUNK_CUT_CHANNEL,   /* a channel object was replaced: close or save-state install */
    CHUNK_CUT_N
};

/* the event kinds of the ordered stream */
enum { CHUNK_EV_METHOD = 0, CHUNK_EV_BIND, CHUNK_EV_DRAW, CHUNK_EV_GPU_OP };

typedef struct {
    uint32_t channel;
    uint32_t method; /* the 3D method index, byte offset / 4 */
    uint32_t value;
    uint32_t dirty; /* the register groups the write adds to GpuChannel.r3d_dirty */
} ChunkMethodWrite;

typedef struct {
    uint32_t channel;
    uint32_t stage;
    uint32_t slot;
    uint64_t address; /* the stored cbind value */
    uint32_t size;    /* the stored cbind_size value */
} ChunkBindWrite;

typedef struct {
    uint32_t channel;
    uint32_t indexed; /* 0 vertices, 1 an index buffer, 3 inline indices */
    uint32_t topology;
    uint32_t first;
    uint32_t count;
    uint32_t base_vertex;
    uint32_t base_instance;
    uint32_t instances;
    uint32_t inline_off; /* the first of the packet's inline index words, at indexed == 3 */
    uint32_t inline_n;   /* how many inline index words (0 when the draw has none) */
} ChunkDraw;

typedef struct {
    uint32_t channel;
    uint32_t op; /* an NVN_OP_* id (nvn/nvn_cmdlist.h) */
} ChunkGpuOp;

typedef struct {
    uint8_t kind; /* CHUNK_EV_* */
    union {
        ChunkMethodWrite method;
        ChunkBindWrite bind;
        ChunkDraw draw;
        ChunkGpuOp gpu_op;
    } u;
} ChunkEvent;

/* one channel's state at the chunk's first event of it */
typedef struct {
    uint32_t channel;
    uint32_t r3d[CHUNK_R3D_WORDS];
    uint64_t cbind[CHUNK_CB_STAGES][CHUNK_CB_SLOTS];
    uint32_t cbind_size[CHUNK_CB_STAGES][CHUNK_CB_SLOTS];
    uint32_t dirty; /* GpuChannel.r3d_dirty when the header was taken */
} ChunkChannelState;

/* what a hook passes to take the header lazily: the channel and its live state */
typedef struct {
    uint32_t channel;
    const uint32_t* r3d;
    const uint64_t* cbind;      /* CHUNK_CB_STAGES * CHUNK_CB_SLOTS */
    const uint32_t* cbind_size; /* CHUNK_CB_STAGES * CHUNK_CB_SLOTS */
    uint32_t dirty;             /* GpuChannel.r3d_dirty before the write */
} ChunkChannelRef;

typedef struct {
    int present; /* 1 when this is the first mismatch of the chunk */
    uint32_t channel;
    uint32_t method;
    uint32_t expected;
    uint32_t actual;
    uint32_t entries;
} ChunkMismatch;

/* a register view the chunk's events rebuilt, for the draw record path. One channel's state at the stream cursor */
typedef struct {
    uint32_t gen;    /* chunk_packet_generation when the view was taken */
    uint32_t channel;
    uint32_t r3d[CHUNK_R3D_WORDS];
    uint64_t cbind[CHUNK_CB_STAGES][CHUNK_CB_SLOTS];
    uint32_t cbind_size[CHUNK_CB_STAGES][CHUNK_CB_SLOTS];
    uint32_t dirty;
    uint32_t cursor; /* the stream word the view has applied up to */
    uint32_t inline_off; /* the last draw of this channel's inline words, in the packet's inline array */
    uint32_t inline_n;   /* how many words that draw has (0 when it has none) */
} ChunkView;

typedef struct {
    int present; /* 1 when this is the first mismatch of the chunk */
    uint32_t channel;
    const char* array; /* "channel", "r3d", "cbind", "cbind_size" or "dirty" */
    uint32_t index;
    uint64_t expected;
    uint64_t actual;
} ChunkViewMismatch;

/* the window's totals, for the replay-chunks line and the tests */
typedef struct {
    uint64_t chunks;
    uint64_t entries_sum, entries_max;
    uint64_t bytes_sum, bytes_max;
    uint64_t draws_sum, draws_max;
    uint64_t gpu_ops_sum, gpu_ops_max;
    uint64_t inline_words; /* inline index words copied in the window */
    uint64_t cuts[CHUNK_CUT_N];
    uint64_t mismatches;
    uint64_t view_mismatches;
    int capture_off; /* a realloc failed: the capture is off for the rest of the run */
} ChunkPacketWindow;

typedef void (*ChunkPacketLog)(const char* line);

/* the switch: 0 off, 1 capture and count cut, 2 also the check, 3 capture with the time cut, 4 that and the register
   view, 5 that and the view check. nvn_native's init reads it once */
extern int g_replay_chunks;

void chunk_packet_configure(int level);
void chunk_packet_set_logger(ChunkPacketLog log);
int chunk_packet_capture(void);
int chunk_packet_check_on(void);
int chunk_packet_count_cut_on(void);
int chunk_packet_view_on(void);
int chunk_packet_view_check_on(void);

void chunk_packet_reset(void);
void chunk_packet_release(void); /* no shutdown hook calls it: the packet lives to the end of the process */

/* the ordered events; each takes the channel's header first if this is its first event in the chunk */
int chunk_packet_method(const ChunkChannelRef* ch, uint32_t method, uint32_t value, uint32_t dirty);
int chunk_packet_bind(const ChunkChannelRef* ch, uint32_t stage, uint32_t slot, uint64_t address, uint32_t size);
int chunk_packet_draw(const ChunkChannelRef* ch, uint32_t indexed, uint32_t topology, uint32_t first, uint32_t count,
                      uint32_t base_vertex, uint32_t base_instance, uint32_t instances,
                      const uint32_t* inline_indices);
int chunk_packet_gpu_op(const ChunkChannelRef* ch, uint32_t op);

/* the count cut: draws plus GPU ops in the open chunk */
uint32_t chunk_packet_items(void);

/* the check (switch 2): the header plus the method stream against the live r3d. 1 match, 0 mismatch */
int chunk_packet_check(const ChunkChannelRef* ch, ChunkMismatch* out);

/* the view (switch 4 and 5): apply the channel's events from the cursor to the stream end. 1 when this sync took a
   new chunk's header (the generation changed), 0 for a channel switch in one chunk or a later sync of it */
uint32_t chunk_packet_generation(void);
int chunk_packet_view_sync(ChunkView* v, uint32_t channel);
/* the last draw of the view's channel: its first inline index word, or NULL when that draw has none. The pointer is
   valid only until the next append to the packet */
const uint32_t* chunk_packet_view_inline(const ChunkView* v);
/* the view check (switch 5): the view against the live state. 1 match, 0 mismatch; the first mismatch of a chunk logs */
int chunk_packet_view_check(const ChunkView* v, const ChunkChannelRef* live, ChunkViewMismatch* out);

/* the host submit: record the cause and the counts, then start the next chunk. On the GPU thread;
   a submit on another thread uses chunk_packet_defer_cut instead */
void chunk_packet_end(int cause);
void chunk_packet_defer_cut(int cause);

/* the window's totals, then the line for the replay-chunks log entry (0 when the switch is off) */
const ChunkPacketWindow* chunk_packet_window(void);
size_t chunk_packet_line(char* out, size_t size);

/* the tests' view */
uint32_t chunk_packet_header_count(void);
const ChunkChannelState* chunk_packet_header_at(uint32_t index);
uint32_t chunk_packet_event_count(void);
uint32_t chunk_packet_word_count(void);
uint32_t chunk_packet_inline_word_count(void);
int chunk_packet_event_at(uint32_t index, ChunkEvent* out); /* decode one event; 1 on success */

#endif

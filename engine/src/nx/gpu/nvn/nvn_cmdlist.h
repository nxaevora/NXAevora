/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#ifndef SNX_NVN_CMDLIST_H
#define SNX_NVN_CMDLIST_H
#include "nx/gpu/nvn/nvn_params.h"
#include "nx/gpu/nvn/nvn_side.h"
#include <stddef.h>
#include <stdint.h>

/* The host's command lists (nvn-design.md, "3c Host design decisions", decisions 3 to 5). A command buffer records
   ops into an NvnOpList. EndRecording publishes the list in an NvnListStore and gives the game a handle. The list is
   immutable after that. Submit and Call hold a reference, so a list lives until its last reference goes. The module
   has no locking: the owner serializes the calls, and a reader of a list holds a reference. */

typedef enum {
    NVN_OP_NONE = 0,
    NVN_OP_SET_TEXTURE_POOL,
    NVN_OP_SET_SAMPLER_POOL,
    NVN_OP_SET_RENDER_TARGETS,
    NVN_OP_SET_VIEWPORT,
    NVN_OP_SET_SCISSOR,
    NVN_OP_CLEAR_COLOR,
    NVN_OP_BARRIER,
    NVN_OP_CALL,
    NVN_OP_SET_STENCIL,
    NVN_OP_SET_BLEND_COLOR,
    NVN_OP_SET_ALPHA_REF,
    NVN_OP_BIND_TEXTURE,
    NVN_OP_BIND_BUFFER,
    NVN_OP_BIND_STATE,
    NVN_OP_DRAW,
    NVN_OP_DISPATCH,
    NVN_OP_BIND_PROGRAM,
    NVN_OP_SET_RASTER,
    NVN_OP_BIND_VERTEX_ATTRIB,
    NVN_OP_BIND_VERTEX_STREAM,
    NVN_OP_SET_DEPTH_RANGE,
    NVN_OP_CLEAR_DEPTH_STENCIL,
    NVN_OP_CLEAR_TEXTURE,
    NVN_OP_COPY_TEXTURE,
    NVN_OP_REPORT_COUNTER,
    NVN_OP_BIND_IMAGE,
    NVN_OP_RESET_COUNTER,
    NVN_OP_TRANSFORM_FEEDBACK,
    NVN_OP_SIGNAL_EVENT,
    NVN_OP_WAIT_EVENT,
    NVN_OP_REPORT_VALUE,
    NVN_OP_FENCE_SYNC,
    NVN_OP_WAIT_SYNC,
    NVN_OP_COPY_BUFFER,
    NVN_OP_CLEAR_BUFFER,
    NVN_OP_UPDATE_UNIFORM,
    NVN_OP_COPY_BUFFER_TEXTURE,
    NVN_OP_DOWNSAMPLE,
    NVN_OP_COUNT
} NvnOpCode;

#define NVN_OP_MAX_PAYLOAD   768u /* bytes; the largest payload is NvnOpBindProgram with the transform feedback words */
#define NVN_OP_ALIGN         8u
#define NVN_RENDER_TARGETS_MAX 8u
#define NVN_VIEWPORTS_MAX    16u /* viewports and scissors, as the engine has */
#define NVN_CALL_DEPTH_MAX   8u  /* nested CALL ops at replay */
#define NVN_BIND_STAGE_MAX   5u  /* stages 0 to 5; compute is the last valid stage */
#define NVN_BIND_STAGE_COMPUTE NVN_BIND_STAGE_MAX /* the draw sends stages below it, a dispatch sends this one */
#define NVN_BIND_SLOT_MAX    128u /* bind slots of one stage */
#define NVN_UNIFORM_SLOT_MAX 32u /* the library masks slot+3 to 5 bits, so a higher slot would alias */
#define NVN_STORAGE_SLOT_MAX NVN_BIND_SLOT_MAX
#define NVN_VERTEX_SLOT_MAX  16u
#define NVN_XFB_SLOT_MAX     4u
#define NVN_VERTEX_ATTRIB_MAX 16u /* vertex attribute state records of one bind */
#define NVN_VERTEX_STREAM_MAX 16u /* vertex stream state records of one bind */
#define NVN_REPORT_TYPE_MAX   16u /* report types 0 to 16 (16 is the timestamp report) */
#define NVN_IMAGE_BINDS_MAX   16u /* the most handles of one BindImages call */

/* a pool or a texture is named by address and generation (nvn_objtab) and read at replay */
typedef struct { uint64_t pool; uint32_t generation, reserved; } NvnOpPool;
typedef struct { uint32_t index; float x, y, width, height; } NvnOpViewport;
typedef struct { uint32_t index; int32_t x, y, width, height; } NvnOpScissor;
typedef struct { uint32_t index, mask; uint32_t color[4]; } NvnOpClearColor; /* the float bits as the game gave them */
typedef struct { uint32_t bits, reserved; } NvnOpBarrier;
typedef enum {
    NVN_STENCIL_REF = 0,
    NVN_STENCIL_VALUE_MASK,
    NVN_STENCIL_MASK
} NvnStencilKind;
/* face and value are raw: the replay masks them (face bit 0 front, bit 1 back). */
typedef struct { uint32_t which, face, value, reserved; } NvnOpStencil;
typedef struct { uint32_t color[4]; } NvnOpBlendColor; /* the float bits as the game gave them */
typedef struct { uint32_t bits, reserved; } NvnOpAlphaRef;
typedef struct { uint64_t handle; } NvnOpCall;
/* plural: 1 when the bind came from BindTextures and keeps the library's mode 5 packet form. */
typedef struct { uint32_t stage, slot; uint64_t handle; uint32_t plural; } NvnOpBindTexture;
typedef struct { uint32_t kind, stage, slot, plural; uint64_t addr, size; } NvnOpBindBuffer;
typedef struct { uint32_t kind, words; uint32_t w[NVN_STATE_WORDS_MAX]; } NvnOpBindState;
/* The raw draw arguments, as the library copies them. Unused fields are zero and a non-instanced draw has instances 1. */
typedef struct {
    uint32_t kind, mode, type, count;
    uint64_t address;
    uint32_t first, base_vertex, base_instance, instances;
} NvnOpDraw;
typedef struct { uint32_t x, y, z, reserved; } NvnOpDispatch;
/* The method words of the program are copied at record time, so the replay sends them without the object record.
   program_mask is the stage mask of the program itself. A compute program copies its 18 plain data words. */
typedef struct {
    uint64_t program;
    uint64_t set_ns; /* host time of the program's last successful SetShaders, 0 when not known */
    uint32_t stage_mask, program_mask, word_count, reserved;
    uint32_t words[NVN_PROGRAM_WORDS_MAX];
} NvnOpBindProgram;
typedef struct { uint32_t which, w[3]; } NvnOpRaster;
typedef struct { uint32_t count; uint32_t w[NVN_VERTEX_ATTRIB_MAX]; } NvnOpBindVertexAttrib;
typedef struct {
    uint32_t count;
    uint32_t stride[NVN_VERTEX_STREAM_MAX];
    uint32_t divisor[NVN_VERTEX_STREAM_MAX];
} NvnOpBindVertexStream;
typedef struct { uint32_t index, depth_mode; uint32_t near_bits, far_bits; } NvnOpDepthRange;
typedef struct {
    uint64_t texture; /* 0 for no target */
    uint32_t generation, has_view;
    NvnTextureView view; /* copied at record time, valid when has_view */
} NvnOpTarget;
typedef struct {
    uint32_t count, reserved;
    NvnOpTarget color[NVN_RENDER_TARGETS_MAX];
    NvnOpTarget depth;
} NvnOpRenderTargets;

/* A clear of the depth and the stencil buffer. depth_bits is the float bits of the depth value. */
typedef struct { uint32_t depth_bits, depth_enable, stencil, stencil_mask; } NvnOpClearDepthStencil;
typedef enum {
    NVN_CLEAR_KIND_FLOAT = 0,
    NVN_CLEAR_KIND_INT = 1,
    NVN_CLEAR_KIND_UINT = 2
} NvnClearKind;
/* One clear of a texture. region and color keep the game's words; color holds the float bits for kind 0. */
typedef struct {
    NvnOpTarget target;
    uint32_t kind, mask;
    uint32_t region[6];
    uint32_t color[4];
} NvnOpClearTexture;
/* One texture copy. Each region is the game's six words. */
typedef struct {
    NvnOpTarget dst, src;
    uint32_t flags, reserved;
    uint32_t dst_region[6];
    uint32_t src_region[6];
} NvnOpCopyTexture;
typedef struct { uint32_t type, reserved; uint64_t address; } NvnOpReportCounter;
typedef struct { uint32_t type, reserved; } NvnOpResetCounter; /* the counter type as the game gave it */
typedef struct { uint32_t kind, reserved; uint64_t address; } NvnOpTransformFeedback; /* kind: NvnXfbKind */
typedef struct {
    uint32_t stage, first, count, plural;
    uint64_t handle[NVN_IMAGE_BINDS_MAX];
} NvnOpBindImage;
/* The event and sync ops keep the generation that the record had at record time (analyst-u2-A-1.md, analyst-u2-B-1.md). */
typedef struct { uint64_t event; uint32_t generation, mode, value, location; } NvnOpSignalEvent;
typedef struct { uint64_t event; uint32_t generation, mode, value, reserved; } NvnOpWaitEvent;
typedef struct { uint32_t value, reserved; uint64_t address; } NvnOpReportValue;
/* flags: the QueueFenceSync flag word of the call; bit 0 (FLUSH_FOR_CPU) also posts the pending frame at submit. */
typedef struct { uint64_t sync; uint32_t generation, condition, flags; } NvnOpFenceSync;
typedef struct { uint64_t sync; uint32_t generation, reserved; } NvnOpWaitSync;
/* CopyBufferToBuffer and ClearBuffer: the library words are built at replay (nvn_copy_buffer_words and
   nvn_clear_buffer_words). */
typedef struct { uint64_t src, dst, size; } NvnOpCopyBuffer;
typedef struct { uint64_t dst, size; uint32_t value, reserved; } NvnOpClearBuffer;
/* UpdateUniformBuffer: the (bytes >> 2) words copied from the guest at record time. A copy over the payload limit is
   split into ops in order, each with its own offset. */
typedef struct {
    uint64_t address;
    uint32_t size256, offset, words, reserved;
    uint32_t data[];
} NvnOpUpdateUniform;
/* CopyBufferToTexture and CopyTextureToBuffer in one op: to_texture is 1 for buffer to texture. The region keeps
   the game's six words. The strides are cb+0x88 and cb+0x8C at record time; 0 is the tight stride. */
typedef struct {
    uint64_t buffer;
    NvnOpTarget target;
    uint32_t region[6];
    uint32_t flags, row_stride, image_stride, to_texture, reserved;
} NvnOpCopyBufferTexture;
/* Downsample and DownsampleTextureView; the tiled forms set tiled. The views are copied at record time. */
typedef struct {
    NvnOpTarget src, dst;
    uint32_t tiled, reserved;
} NvnOpDownsample;

/* Native value blocks: decoded values beside the legacy words. Each block starts with this header; native_version is
   NVN_NATIVE_VERSION and native_bytes is the whole block size. Fields are little-endian C scalars at 4- or 8-byte
   offsets from the block start, with the block zero padded to 8 bytes. */
#define NVN_NATIVE_VERSION 1u
#define NVN_NATIVE_HEADER_BYTES 8u
typedef struct { uint32_t native_version, native_bytes; } NvnNativeHeader;

/* BindState values follow the state kind. Only the fields of one kind are in the block, at the offsets shown. */
#define NVN_NATIVE_BLEND_TARGETS 8u
#define NVN_NATIVE_CHANNEL_MASK_TARGETS 8u
#define NVN_NATIVE_CHANNEL_MASK_CHANNELS 4u
typedef struct {
    NvnNativeHeader header;
    uint32_t kind, logic_op, alpha_test, blend_enable[NVN_NATIVE_BLEND_TARGETS], reserved;
} NvnNativeBindStateColor;
typedef struct {
    NvnNativeHeader header;
    uint32_t kind;
    uint32_t depth_test_enable, depth_write_enable, depth_func, stencil_test_enable;
    uint32_t front_func, front_fail, front_zfail, front_zpass;
    uint32_t back_func, back_fail, back_zfail, back_zpass, reserved;
} NvnNativeBindStateDepthStencil;
typedef struct {
    NvnNativeHeader header;
    uint32_t kind, target, advanced_mode, advanced_overlap, advanced_premultiplied_src, advanced_normalized_dst;
    uint32_t rgb_equation, alpha_equation, blend_func[4];
} NvnNativeBindStateBlend;
typedef struct {
    NvnNativeHeader header;
    uint32_t kind, cull_face, front_face, polygon_mode, polygon_offset_enables, reserved;
} NvnNativeBindStatePolygon;
typedef struct {
    NvnNativeHeader header;
    uint32_t kind;
    uint32_t enable, alpha_to_coverage_enable, dither, sample_locations_enable, grid_enable;
    uint32_t samples, coverage_modulation_mode, raster_samples, coverage_to_color_enable, coverage_to_color_output;
    uint32_t sample_locations[4], reserved;
} NvnNativeBindStateMultisample;
typedef struct {
    NvnNativeHeader header;
    uint32_t kind, channel_mask[NVN_NATIVE_CHANNEL_MASK_TARGETS][NVN_NATIVE_CHANNEL_MASK_CHANNELS], reserved;
} NvnNativeBindStateChannelMask;
typedef struct {
    NvnNativeHeader header;
    uint32_t kind, patches;
} NvnNativeBindStatePatchSize;
typedef struct {
    NvnNativeHeader header;
    uint32_t kind;
    float inner_levels[2];
    uint32_t reserved;
} NvnNativeBindStateInnerTessellation;
typedef struct {
    NvnNativeHeader header;
    uint32_t kind;
    float outer_levels[4];
    uint32_t reserved;
} NvnNativeBindStateOuterTessellation;
typedef struct {
    NvnNativeHeader header;
    uint32_t kind, restart_enable, restart_index, reserved;
} NvnNativeBindStatePrimitiveRestart;
typedef struct {
    NvnNativeHeader header;
    uint32_t kind, form, condition, reserved;
    uint64_t sync;
} NvnNativeBindStateRenderEnable;
typedef union {
    NvnNativeHeader header;
    NvnNativeBindStateColor color;
    NvnNativeBindStateDepthStencil depth_stencil;
    NvnNativeBindStateBlend blend;
    NvnNativeBindStatePolygon polygon;
    NvnNativeBindStateMultisample multisample;
    NvnNativeBindStateChannelMask channel_mask;
    NvnNativeBindStatePatchSize patch_size;
    NvnNativeBindStateInnerTessellation inner_tessellation;
    NvnNativeBindStateOuterTessellation outer_tessellation;
    NvnNativeBindStatePrimitiveRestart primitive_restart;
    NvnNativeBindStateRenderEnable render_enable;
} NvnNativeBindStateBlock;

/* SET_RASTER values per which kind: one selected member, padded to 8 bytes. */
typedef struct {
    NvnNativeHeader header;
    uint32_t which, depth_bounds_enabled;
    float min_depth, max_depth;
} NvnNativeRasterDepthBounds;
typedef struct {
    NvnNativeHeader header;
    uint32_t which, discard;
} NvnNativeRasterDiscard;
typedef struct {
    NvnNativeHeader header;
    uint32_t which, polygon_offset_factor;
    float polygon_offset_units, polygon_offset_clamp;
} NvnNativeRasterPolygonOffset;
typedef struct {
    NvnNativeHeader header;
    uint32_t which, depth_clamp_near;
} NvnNativeRasterDepthClamp;
typedef struct {
    NvnNativeHeader header;
    uint32_t which;
    float line_width;
} NvnNativeRasterLineWidth;
typedef struct {
    NvnNativeHeader header;
    uint32_t which;
    float point_size;
} NvnNativeRasterPointSize;
typedef union {
    NvnNativeHeader header;
    NvnNativeRasterDepthBounds depth_bounds;
    NvnNativeRasterDiscard discard;
    NvnNativeRasterPolygonOffset polygon_offset;
    NvnNativeRasterDepthClamp depth_clamp;
    NvnNativeRasterLineWidth line_width;
    NvnNativeRasterPointSize point_size;
} NvnNativeRasterBlock;

/* BIND_VERTEX_ATTRIB has count 16-byte entries after the header: one per attribute up to count. */
#define NVN_NATIVE_VERTEX_ATTRIB_BYTES 16u
typedef struct { uint32_t enabled, format_index, relative_offset, stream_index; } NvnNativeVertexAttrib;
typedef struct {
    NvnNativeHeader header;
    NvnNativeVertexAttrib attribs[NVN_VERTEX_ATTRIB_MAX];
} NvnNativeBindVertexAttrib;

/* BIND_PROGRAM: the header then stage_count 112-byte stage records. A compute record holds the 17 compute u32
   fields at record offset 8; a graphics record uses the other layout. */
#define NVN_NATIVE_PROGRAM_HEADER_BYTES 40u
#define NVN_NATIVE_PROGRAM_STAGE_BYTES 112u
#define NVN_NATIVE_PROGRAM_STAGE_KIND_GRAPHICS 0u
#define NVN_NATIVE_PROGRAM_STAGE_KIND_COMPUTE 1u
typedef struct { uint32_t buffer_index, stride, layout_id; } NvnNativeProgramXfbStream;
typedef struct {
    uint32_t stage;
    uint32_t kind;
    union {
        struct {
            uint32_t code_offset, cb_offset, header_value, header_control;
            uint32_t fragment_d8, fragment_489, fragment_65b, fragment_1d5;
            uint32_t fragment_3d0, fragment_3d1, fragment_084, fragment_3c7;
            uint32_t xfb_count;
            NvnNativeProgramXfbStream xfb[NVN_XFB_SLOT_MAX];
            uint32_t reserved;
        } graphics;
        struct {
            uint32_t code_offset, cb_offset, h6fc, h710, h70c;
            uint32_t block_x, block_y, block_z, shared_bytes;
            uint32_t local_pos, local_neg, local_crs, barriers;
            uint32_t h6f8, h778_low, h778_high, flags;
            uint32_t reserved[9];
        } compute;
    } fields;
} NvnNativeProgramStage;
typedef struct {
    NvnNativeHeader header;
    uint64_t program;
    uint32_t generation, stage_mask;
    uint64_t set_ns;
    uint32_t program_mask, stage_count;
    NvnNativeProgramStage stages[NVN_PROGRAM_STAGES];
} NvnNativeBindProgram;

/* Counters and resolved object references. A zero address and zero generation with resolved 0 mean not found. */
typedef enum {
    NVN_REPORT_QUERY_SINGLE = 0,
    NVN_REPORT_QUERY_MULTI = 1,
    NVN_REPORT_QUERY_TIMESTAMP = 2
} NvnReportQueryKind;
#define NVN_NATIVE_REPORT_TYPE_MULTI 15u
#define NVN_NATIVE_REPORT_COUNT_ONE 1u
#define NVN_NATIVE_REPORT_COUNT_MULTI 4u
#define NVN_NATIVE_REPORT_STRIDE_BYTES 4u
typedef struct {
    NvnNativeHeader header;
    uint32_t counter_type, reserved;
    uint64_t address;
    uint32_t query_kind, report_count, stride, reserved2;
} NvnNativeReportCounter;
typedef struct {
    NvnNativeHeader header;
    uint32_t counter_type, reset_word_table_index;
} NvnNativeResetCounter;
typedef struct {
    NvnNativeHeader header;
    uint64_t texture;
    uint32_t generation, resolved;
} NvnNativeBindTexture;
typedef struct {
    NvnNativeHeader header;
    uint64_t buffer;
    uint32_t generation, resolved;
} NvnNativeBindBuffer;

_Static_assert(sizeof(NvnNativeHeader) == NVN_NATIVE_HEADER_BYTES, "the native header is 8 bytes");
_Static_assert(sizeof(NvnNativeBindStateColor) == 56u, "color state native size");
_Static_assert(sizeof(NvnNativeBindStateDepthStencil) == 64u, "depth stencil state native size");
_Static_assert(sizeof(NvnNativeBindStateBlend) == 56u, "blend state native size");
_Static_assert(sizeof(NvnNativeBindStatePolygon) == 32u, "polygon state native size");
_Static_assert(sizeof(NvnNativeBindStateMultisample) == 72u, "multisample state native size");
_Static_assert(sizeof(NvnNativeBindStateChannelMask) == 144u, "channel mask state native size");
_Static_assert(sizeof(NvnNativeBindStatePatchSize) == 16u, "patch size state native size");
_Static_assert(sizeof(NvnNativeBindStateInnerTessellation) == 24u, "inner tessellation state native size");
_Static_assert(sizeof(NvnNativeBindStateOuterTessellation) == 32u, "outer tessellation state native size");
_Static_assert(sizeof(NvnNativeBindStatePrimitiveRestart) == 24u, "primitive restart state native size");
_Static_assert(sizeof(NvnNativeBindStateRenderEnable) == 32u, "render enable state native size");
_Static_assert(sizeof(NvnNativeRasterDepthBounds) == 24u, "depth bounds raster native size");
_Static_assert(sizeof(NvnNativeRasterDiscard) == 16u, "discard raster native size");
_Static_assert(sizeof(NvnNativeRasterPolygonOffset) == 24u, "polygon offset raster native size");
_Static_assert(sizeof(NvnNativeRasterDepthClamp) == 16u, "depth clamp raster native size");
_Static_assert(sizeof(NvnNativeRasterLineWidth) == 16u, "line width raster native size");
_Static_assert(sizeof(NvnNativeRasterPointSize) == 16u, "point size raster native size");
_Static_assert(sizeof(NvnNativeVertexAttrib) == NVN_NATIVE_VERTEX_ATTRIB_BYTES, "vertex attrib native entry size");
_Static_assert(offsetof(NvnNativeBindProgram, stages) == NVN_NATIVE_PROGRAM_HEADER_BYTES,
               "the program native header is 40 bytes");
_Static_assert(sizeof(NvnNativeProgramStage) == NVN_NATIVE_PROGRAM_STAGE_BYTES,
               "the program native stage record is 112 bytes");
_Static_assert(sizeof(NvnNativeReportCounter) == 40u, "report counter native size");
_Static_assert(offsetof(NvnNativeReportCounter, address) == 16u, "the report address is 8-byte aligned");
_Static_assert(sizeof(NvnNativeResetCounter) == 16u, "reset counter native size");
_Static_assert(sizeof(NvnNativeBindTexture) == 24u, "bind texture native size");
_Static_assert(sizeof(NvnNativeBindBuffer) == 24u, "bind buffer native size");

_Static_assert(sizeof(NvnOpClearDepthStencil) <= NVN_OP_MAX_PAYLOAD, "NvnOpClearDepthStencil fits an op payload");
_Static_assert(sizeof(NvnOpClearTexture) <= NVN_OP_MAX_PAYLOAD, "NvnOpClearTexture fits an op payload");
_Static_assert(sizeof(NvnOpCopyTexture) <= NVN_OP_MAX_PAYLOAD, "NvnOpCopyTexture fits an op payload");
_Static_assert(sizeof(NvnOpReportCounter) <= NVN_OP_MAX_PAYLOAD, "NvnOpReportCounter fits an op payload");
_Static_assert(sizeof(NvnOpResetCounter) <= NVN_OP_MAX_PAYLOAD, "NvnOpResetCounter fits an op payload");
_Static_assert(sizeof(NvnOpTransformFeedback) <= NVN_OP_MAX_PAYLOAD, "NvnOpTransformFeedback fits an op payload");
_Static_assert(sizeof(NvnOpBindImage) <= NVN_OP_MAX_PAYLOAD, "NvnOpBindImage fits an op payload");
_Static_assert(sizeof(NvnOpSignalEvent) <= NVN_OP_MAX_PAYLOAD, "NvnOpSignalEvent fits an op payload");
_Static_assert(sizeof(NvnOpWaitEvent) <= NVN_OP_MAX_PAYLOAD, "NvnOpWaitEvent fits an op payload");
_Static_assert(sizeof(NvnOpReportValue) <= NVN_OP_MAX_PAYLOAD, "NvnOpReportValue fits an op payload");
_Static_assert(sizeof(NvnOpFenceSync) <= NVN_OP_MAX_PAYLOAD, "NvnOpFenceSync fits an op payload");
_Static_assert(sizeof(NvnOpWaitSync) <= NVN_OP_MAX_PAYLOAD, "NvnOpWaitSync fits an op payload");
_Static_assert(sizeof(NvnOpCopyBuffer) <= NVN_OP_MAX_PAYLOAD, "NvnOpCopyBuffer fits an op payload");
_Static_assert(sizeof(NvnOpClearBuffer) <= NVN_OP_MAX_PAYLOAD, "NvnOpClearBuffer fits an op payload");
_Static_assert(sizeof(NvnOpUpdateUniform) <= NVN_OP_MAX_PAYLOAD, "NvnOpUpdateUniform fits an op payload");
_Static_assert(sizeof(NvnOpCopyBufferTexture) <= NVN_OP_MAX_PAYLOAD, "NvnOpCopyBufferTexture fits an op payload");
_Static_assert(sizeof(NvnOpDownsample) <= NVN_OP_MAX_PAYLOAD, "NvnOpDownsample fits an op payload");
_Static_assert(NVN_UPDATE_UNIFORM_PAYLOAD_MAX == NVN_OP_MAX_PAYLOAD,
               "the uniform payload limit follows the op payload limit");
_Static_assert(NVN_UPDATE_UNIFORM_HEADER_BYTES == sizeof(NvnOpUpdateUniform),
               "the uniform header size matches NvnOpUpdateUniform");
_Static_assert(4u * NVN_UPDATE_UNIFORM_DATA_WORDS <= NVN_OP_MAX_PAYLOAD - sizeof(NvnOpUpdateUniform),
               "the update data words of one op fit its payload");
_Static_assert(sizeof(NvnOpBindProgram) <= NVN_OP_MAX_PAYLOAD, "NvnOpBindProgram fits an op payload");

/* bytes: the padded raw payload size, a multiple of NVN_OP_ALIGN. The native side blocks live in list->side, not in
   this payload. */
typedef struct {
    uint32_t code;
    uint32_t bytes;
} NvnOpHeader;
_Static_assert(sizeof(NvnOpHeader) == 8u, "the op header is 8 bytes");
typedef struct {
    uint8_t* data;
    size_t used, cap;
    uint32_t ops;
    /* SNX_ARCEUS_PERF_SCAN=1 (PERF-33 part 2): the offsets of its FENCE_SYNC, WAIT_SYNC and CALL ops in list order,
       taken at each append. marks_lost: some could not be kept, so the list is walked whole */
    uint32_t* marks;
    uint32_t nmarks, marks_cap;
    int marks_lost;
    NvnNativeSide* side; /* native side records by raw-op ordinal; NULL when off or empty */
} NvnOpList;
/* the marks are taken, set once at start before any list is recorded (main.c), and read by the submit's scan */
extern int g_nvn_oplist_marks;
/* SNX_ARCEUS_PERF_NVN_UNREF: fast marks[] walk, inline_stack[32], and frame_finish lock split (default 1). */
extern int g_perf_nvn_unref;
/* SNX_ARCEUS_ASAGIRI_NATIVE: records the native side buffer (off by default, read once before any list exists). */
extern int g_nvn_asagiri_native;
/* Strict fail-closed parser for SNX_ARCEUS_PERF_NVN_UNREF: ""/"0" -> 0, NULL/"1" -> 1, invalid -> 0 (*bad = 1). */
static inline int nvn_perf_unref_parse(const char* text, int* bad) {
    if (bad) *bad = 0;
    if (!text) return 1;
    if (!*text) return 0;
    if (text[0] == '0' && text[1] == '\0') return 0;
    if (text[0] == '1' && text[1] == '\0') return 1;
    if (bad) *bad = 1;
    return 0;
}
/* Strict fail-closed parser for SNX_ARCEUS_ASAGIRI_NATIVE: NULL, "" and "0" -> 0, "1" -> 1, other -> 0 (*bad = 1). */
static inline int nvn_asagiri_native_parse(const char* text, int* bad) {
    if (bad) *bad = 0;
    if (!text) return 0;
    if (!*text) return 0;
    if (text[0] == '0' && text[1] == '\0') return 0;
    if (text[0] == '1' && text[1] == '\0') return 1;
    if (bad) *bad = 1;
    return 0;
}
/* 1 when the list's marks hold every FENCE_SYNC, WAIT_SYNC and CALL op: with the marks on and none lost */
static inline int nvn_oplist_marked(const NvnOpList* list) { return g_nvn_oplist_marks && !list->marks_lost; }

/* Appends one raw op: payload holds bytes of the legacy struct, padded with zero bytes to NVN_OP_ALIGN. 0 when bytes
   is over NVN_OP_MAX_PAYLOAD, the code is not an op code, or memory is out of. The list is unchanged then. */
int nvn_oplist_append(NvnOpList* list, NvnOpCode code, const void* payload, uint32_t bytes);
/* The op at *pos, then *pos moves to the next one. 0 at the end of the list. */
int nvn_oplist_next(const NvnOpList* list, size_t* pos, NvnOpHeader* header, const void** payload);
/* Receives one SET_TEXTURE_POOL payload or one CALL handle of nvn_oplist_walk_pool_calls, in op order. */
typedef void (*NvnOpPoolWalkFn)(void* ctx, const NvnOpPool* op);
typedef void (*NvnOpCallWalkFn)(void* ctx, uint64_t handle);
/* Walks the ops of list with an op index in [from, list->ops) in op order, with no allocation and no list store
   access. Reports each NVN_OP_SET_TEXTURE_POOL op with exactly sizeof(NvnOpPool) payload bytes to pool_fn and each
   NVN_OP_CALL op with exactly sizeof(NvnOpCall) payload bytes to call_fn, each with ctx; a NULL callback is skipped.
   0 when list is NULL or from > list->ops (nothing is reported then), else 1. from == list->ops reports nothing. */
int nvn_oplist_walk_pool_calls(const NvnOpList* list, uint32_t from, NvnOpPoolWalkFn pool_fn, NvnOpCallWalkFn call_fn,
                               void* ctx);
/* Walks the ops of list from byte offset from_byte to list->used with the same callbacks as
   nvn_oplist_walk_pool_calls. from_byte must be 0 or a saved list->used value (an op offset). 0 when list is NULL,
   from_byte is over list->used, or the bytes from from_byte do not form whole ops up to list->used; else 1. */
int nvn_oplist_walk_pool_calls_bytes(const NvnOpList* list, size_t from_byte, NvnOpPoolWalkFn pool_fn,
                                     NvnOpCallWalkFn call_fn, void* ctx);
void nvn_oplist_free(NvnOpList* list);
/* 1 for the op codes that keep a native side record. */
int nvn_opcode_has_native_side(NvnOpCode code);
/* Appends the side record of one already appended raw op when SNX_ARCEUS_ASAGIRI_NATIVE is on. 0 when the switch is
   off, the code has no side record, op_ordinal is not a stored op, or the side append fails. */
int nvn_oplist_side_append(NvnOpList* list, NvnOpCode code, uint32_t op_ordinal, const void* block,
                           uint32_t block_bytes);
/* The name of each op code, without the NVN_OP_ prefix, in enum order; NVN_OP_COUNT entries */
extern const char* const nvn_op_code_names[NVN_OP_COUNT];
/* The name of code, or "?" for a value that is not an op code */
const char* nvn_op_code_name(NvnOpCode code);

typedef struct {
    NvnOpList list;
    uint32_t generation, refs; /* refs 0: the slot is free */
} NvnListSlot;
typedef struct {
    NvnListSlot** slot; /* each slot is its own allocation, so a pointer from nvn_list_find stays valid while the list lives */
    uint32_t count, cap;
    uint32_t* free_index;
    uint32_t free_count, free_cap;
    uint32_t next_generation;
    uint32_t leaked; /* references that an out of memory stopped from going (the lists stay) */
} NvnListStore;

#define NVN_POOL_TRACK_CACHE_MIN_CAPACITY 64u /* open-addressing last-pool summaries; grows at 3/4 load, no eviction */
#define NVN_POOL_TRACK_CACHE_MAX_LOAD_NUM 3u
#define NVN_POOL_TRACK_CACHE_MAX_LOAD_DEN 4u
typedef struct {
    const NvnOpList* list;
    NvnOpPool last;
    uint32_t depth;
    uint8_t valid, seen;
} NvnPoolTrackEntry;
typedef struct {
    const NvnListStore* store;
    NvnOpPool last;
    uint64_t pool_visits; /* pool ops read by the uncached walks of this tracker */
    uint32_t depth;       /* replay depth of the list walked now: 0 for cb->open, 1 for a list called from cb->open */
    int seen;
    NvnPoolTrackEntry* cache; /* open-addressing table, power-of-two capacity, grows on demand */
    uint32_t capacity, used;
} NvnPoolTracker;
/* Prepares tracker as an empty replay-order walk in store: a SET_TEXTURE_POOL sets last and seen, a CALL follows
   its live target from depth + 1 up to NVN_CALL_DEPTH_MAX and caches the last-pool summary of each target by list
   and replay depth. 1 on success, 0 when track or store is NULL. The caller keeps store and its lists unchanged. */
int nvn_oplist_pool_track_init(NvnPoolTracker* track, const NvnListStore* store, uint32_t depth);
/* Frees the cache of track. The store and its lists are not touched. */
void nvn_oplist_pool_track_free(NvnPoolTracker* track);
/* Walks list from byte offset from_byte (0 for the whole list) with track, as nvn_oplist_pool_track_init says.
   1 on success, 0 when track, track->store or list is NULL or from_byte is not a valid op offset in list. */
int nvn_oplist_pool_track_list(NvnPoolTracker* track, const NvnOpList* list, size_t from_byte);

/* Takes the memory of *list (it is empty after) and makes the handle, with one reference. 0 when memory is out of; *list
   is unchanged then. A handle is never 0, has bit 0 clear, and names the slot and a generation. */
uint64_t nvn_list_publish(NvnListStore* store, NvnOpList* list);
/* The list of a live handle, NULL for any other value. */
const NvnOpList* nvn_list_find(const NvnListStore* store, uint64_t handle);
/* 1 and one more reference for a live handle, else 0. */
int nvn_list_ref(NvnListStore* store, uint64_t handle);
/* One reference less. The last one frees the list and gives up the references of its CALL ops. A handle that is not
   live is ignored. */
void nvn_list_unref(NvnListStore* store, uint64_t handle);
/* Copies the ops of src into dst with their raw payloads. With the native switch on, also copies each side record to
   its rebased ordinal base + src_k; a failed side record keeps its raw op and is left out. A CALL takes a new
   reference in store before the copy, so dst does not depend on src. 1 when copied whole. 0 when dst cannot take an op
   or a CALL target is gone (the ops before it stay, and *failed is the target or 0). */
int nvn_oplist_copy(NvnOpList* dst, const NvnOpList* src, NvnListStore* store, uint64_t* failed);
uint32_t nvn_list_live(const NvnListStore* store);
void nvn_list_store_free(NvnListStore* store);

/* The owner of one command buffer record: one thread at a time. A claim takes the owner from 0 to self with one
   compare-and-swap, and self 0 is never a valid thread id. A release stores 0. */
int nvn_owner_claim(uint32_t* owner, uint32_t self);
void nvn_owner_release(uint32_t* owner);

#endif

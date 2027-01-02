/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#ifndef SNX_NVN_CMDLIST_H
#define SNX_NVN_CMDLIST_H
#include "nx/gpu/nvn/nvn_objtab.h"
#include "nx/gpu/nvn/nvn_params.h"
#include "nx/gpu/nvn/nvn_side.h"
#include "nx/w26_bridge.h"
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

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

/* Synthetic Asagiri op codes above the guest NVN_OP_COUNT (designer-asagiri-unit6-3, section 4). The guest enum
   above stays unchanged. */
#define NVN_ASAGIRI_OP_EFFECT_POINT     0x100u
#define NVN_ASAGIRI_OP_BIND_TARGET_NAME 0x101u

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

/* a pool is named by address, legacy generation and native epoch (nvn_objtab) and read at replay */
typedef struct { uint64_t pool; uint32_t generation, native_epoch; } NvnOpPool;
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
#define NVN_NATIVE_ALIGN 8u
/* native_version carries NVN_NATIVE_ALIGN so every block that starts with the header is 8-byte aligned. The header
   stays 8 bytes: offsets 0 and 4, size rounded to its 8-byte alignment. */
typedef struct {
    _Alignas(NVN_NATIVE_ALIGN) uint32_t native_version;
    uint32_t native_bytes;
} NvnNativeHeader;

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
    uint32_t which;
    float polygon_offset_factor, polygon_offset_units, polygon_offset_clamp;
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
_Static_assert(_Alignof(NvnNativeHeader) == NVN_NATIVE_ALIGN, "the native header is 8-byte aligned");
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
_Static_assert(sizeof(NvnOpPool) == 16u, "texture pool op is 16 bytes");

/* bytes: the padded raw payload size, a multiple of NVN_OP_ALIGN. The native side blocks live in list->side, not in
   this payload. */
typedef struct {
    uint32_t code;
    uint32_t bytes;
} NvnOpHeader;
_Static_assert(sizeof(NvnOpHeader) == 8u, "the op header is 8 bytes");
typedef enum { NVN_SIDE_UNCHECKED, NVN_SIDE_VALID, NVN_SIDE_INVALID } NvnSideState;
typedef struct {
    uint64_t texture;
    uint32_t epoch;
} NvnAsagiriTexCheck;
typedef struct {
    uint8_t* data;
    size_t used, cap;
    uint32_t ops; /* emitted non-CALL ops */
    uint32_t* tex_bind_offsets; /* byte offsets of resolved NVN_OP_BIND_TEXTURE side blocks in data */
    uint32_t tex_bind_count, tex_bind_cap;
    uint32_t* tex_bind_epochs; /* parallel original native_epoch per offset when tex_gens_baked != 0 */
    NvnAsagiriTexCheck* tex_checks; /* deduplicated unique (texture, native_epoch) pairs when baked */
    uint32_t tex_check_count, tex_check_cap;
    NvnPinnedTexture** tex_pins; /* one retained immutable record per tex_checks[] entry when baked */
    uint32_t tex_pin_count, tex_pin_cap;
    uint64_t tex_valid_obj_epoch; /* atomic logical nvn_objtab_tex_epoch at last verification, 0 unbaked */
    uint8_t has_bind_side; /* texture or buffer side data, including unresolved records */
    uint8_t has_texture_binds; /* native epochs need validation before handing the list to Asagiri */
    uint8_t tex_bind_overflow; /* offsets could not be kept; fall back to full wire scan */
    uint8_t tex_gens_baked; /* 1 when data already holds object generations and tex_checks[] is complete */
} NvnAsagiriBuffer;
typedef enum {
    NVN_FLAT_NONE,
    NVN_FLAT_READY,
    NVN_FLAT_CHUNKS,
    NVN_FLAT_BUDGET,
    NVN_FLAT_FAILED
} NvnAsagiriFlatState;
typedef struct {
    uint64_t call_handle; /* 0 = inline slice in asagiri_flat.data[off..off+len), non-zero = NVN_OP_CALL */
    size_t off, len;
    uint32_t ops; /* emitted non-CALL ops in this inline slice */
} NvnAsagiriFlatChunk;

typedef struct {
    uint8_t* data;
    size_t used, cap;
    uint32_t ops;
    /* SNX_ARCEUS_PERF_SCAN=1 (PERF-33 part 2): the offsets of its FENCE_SYNC, WAIT_SYNC and CALL ops in list order,
       taken at each append. marks_lost: some could not be kept, so the list is walked whole */
    uint32_t* marks;
    uint32_t nmarks, marks_cap;
    int marks_lost;
    uint8_t side_state; /* validation is final once the list is published */
    NvnNativeSide* side; /* native side records by raw-op ordinal; NULL when off or empty */
    uint8_t has_call, has_texture_pool, has_sync, call_depth, asagiri_flat_state;
    NvnOpPool last_texture_pool;
    NvnAsagiriBuffer asagiri_flat; /* immutable wire bytes for a published leaf or chunked list */
    NvnAsagiriFlatChunk* asagiri_chunks;
    uint32_t asagiri_chunk_count;
} NvnOpList;
/* the marks are taken, set once at start before any list is recorded (main.c), and read by the submit's scan */
extern int g_nvn_oplist_marks;
/* SNX_ARCEUS_PERF_NVN_UNREF: fast marks[] walk, inline_stack[32], and frame_finish lock split (default 1). */
extern int g_perf_nvn_unref;
/* Read once before recording. Native needs an Asagiri build and the native NVN loader. */
extern int g_nvn_asagiri_native;
/* Async present and lazy watch default to level 2. Write-watch buffers remain opt-in. */
extern int g_nvn_asagiri_async_present, g_nvn_asagiri_lazy_watch, g_nvn_asagiri_ww_buffers;
/* Only an absent variable selects the default. Empty disables silently, malformed values fail closed. */
static inline int nvn_default_on_parse(const char* text, int* bad) {
    if (bad) *bad = 0;
    if (!text) return 1;
    if (!*text) return 0;
    if (text[0] == '0' && text[1] == '\0') return 0;
    if (text[0] == '1' && text[1] == '\0') return 1;
    if (bad) *bad = 1;
    return 0;
}
static inline int nvn_perf_unref_parse(const char* text, int* bad) {
    return nvn_default_on_parse(text, bad);
}
static inline int nvn_asagiri_native_parse(const char* text, int legacy, int* bad) {
    const int requested = nvn_default_on_parse(text, bad);
#if defined(SNX_HAVE_ASAGIRI) && SNX_HAVE_ASAGIRI
    return requested && !legacy;
#else
    (void)requested;
    (void)legacy;
    return 0;
#endif
}
static inline int nvn_call_pin_enabled(const char* text, int native, int call_one) {
    return native && call_one && nvn_default_on_parse(text, NULL);
}
static inline int nvn_asagiri_async_present_parse(const char* text, int* bad) {
    if (bad) *bad = 0;
    if (!text) return 2;
    if (!*text) return 0;
    if (text[0] >= '0' && text[0] <= '2' && !text[1]) return text[0] - '0';
    if (bad) *bad = 1;
    return 0;
}
static inline int nvn_asagiri_lazy_watch_parse(const char* text, int* bad) {
    return nvn_asagiri_async_present_parse(text, bad);
}
/* Strict fail-closed parser for SNX_ARCEUS_ASAGIRI_WW_BUFFERS: NULL, "", "0" -> 0, "1" -> 1, else *bad = 1. */
static inline int nvn_asagiri_ww_buffers_parse(const char* text, int* bad) {
    if (bad) *bad = 0;
    if (!text || !*text) return 0;
    if (text[0] == '0' && text[1] == '\0') return 0;
    if (text[0] == '1' && text[1] == '\0') return 1;
    if (bad) *bad = 1;
    return 0;
}
/* Default-ON W27-R3a/R3b/R3c/R3e/R4: sync skip, multi-pin, objs TLS, fast dispatch, deferred unref. */
extern int g_nvn_w27_sync_flag, g_nvn_w27_multi_pin, g_nvn_w27_objs_cache;
extern int g_nvn_w27_dispatch_fast, g_nvn_w27_defer_unref;
/* Strict parser for default-ON W27 switches: NULL or "1" -> 1, "0" -> 0, else *bad = 1 and fail closed to 0. */
static inline int nvn_w27_flag_parse(const char* text, int* bad) {
    if (bad) *bad = 0;
    if (!text) return 1;
    if (text[0] == '0' && !text[1]) return 0;
    if (text[0] == '1' && !text[1]) return 1;
    if (bad) *bad = 1;
    return 0;
}
/* Default-ON W28-R2/R3: striped objs TLS + lock-free BindTexture, batched CallCommands. */
extern int g_nvn_w28_objs_striped, g_nvn_w28_call_batch;
/* Strict parser for default-ON W28 switches: NULL or "1" -> 1, "0" -> 0, else *bad = 1 and fail closed to 0. */
static inline int nvn_w28_flag_parse(const char* text, int* bad) {
    if (bad) *bad = 0;
    if (!text) return 1;
    if (text[0] == '0' && !text[1]) return 0;
    if (text[0] == '1' && !text[1]) return 1;
    if (bad) *bad = 1;
    return 0;
}
/* Default-ON W29-R2/R3: command_call_one fast path and compact 64B 2048-slot buffer TLS. */
extern int g_nvn_w29_call_one_fast, g_nvn_w29_buf_tls_compact;
/* Strict parser for default-ON W29 switches: NULL or "1" -> 1, "0" -> 0, else *bad = 1 and fail closed to 0. */
static inline int nvn_w29_flag_parse(const char* text, int* bad) {
    if (bad) *bad = 0;
    if (!text) return 1;
    if (text[0] == '0' && !text[1]) return 0;
    if (text[0] == '1' && !text[1]) return 1;
    if (bad) *bad = 1;
    return 0;
}
/* 1 when the list's marks hold every FENCE_SYNC, WAIT_SYNC and CALL op: with the marks on and none lost */
static inline int nvn_oplist_marked(const NvnOpList* list) { return g_nvn_oplist_marks && !list->marks_lost; }

/* Appends one raw op: payload holds bytes of the legacy struct, padded with zero bytes to NVN_OP_ALIGN. 0 when bytes
   is over NVN_OP_MAX_PAYLOAD, the code is not an op code, or memory is out of. The list is unchanged then. */
int nvn_oplist_append(NvnOpList* list, NvnOpCode code, const void* payload, uint32_t bytes);
/* Appends count NVN_OP_CALL ops in one reservation of data and marks. 0 on invalid args or OOM. */
int nvn_oplist_append_calls_batch(NvnOpList* list, const uint64_t* handles, uint32_t count);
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

#define NVN_LIST_POOL_MAX       32u
#define NVN_LIST_POOL_MIN_BYTES 4096u
#define NVN_LIST_POOL_MAX_BYTES 262144u
typedef struct {
    uint8_t* data;
    size_t cap;
} NvnRecycledBuf;

typedef struct {
    /* Hot pin state and immutable summary fields on a dedicated 64B line, separate from GPU-read asagiri_flat/chunks. */
    uint64_t pin_state;
    uint32_t generation, refs;
    uint8_t summary_call_depth, summary_has_texture_pool, summary_has_sync, summary_pad;
    uint32_t summary_pad2;
    NvnOpPool summary_last_texture_pool;
    uint8_t pin_cacheline_pad[24];
    NvnOpList list;
} NvnListSlot;
_Static_assert(offsetof(NvnListSlot, list) == 64u, "NvnListSlot hot pin block must span 64 bytes");
typedef struct {
    int has_pool;
    NvnOpPool last_pool;
} NvnPinBatchSummary;
typedef struct {
    uint8_t call_depth;
    uint8_t has_pool;
    NvnOpPool last_pool;
} NvnPinOneSummary;
typedef struct {
    NvnListSlot** slot; /* each slot is its own allocation, so a pointer from nvn_list_find stays valid while the list lives */
    uint32_t count, cap;
    uint32_t* free_index;
    uint32_t free_count, free_cap;
    uint32_t next_generation;
    NvnListSlot** pins; /* immutable directory address until quiescent teardown */
    uint32_t leaked; /* references that an out of memory stopped from going (the lists stay) */
    NvnRecycledBuf op_pool[NVN_LIST_POOL_MAX];
    uint32_t op_pool_count;
    NvnRecycledBuf flat_pool[NVN_LIST_POOL_MAX];
    uint32_t flat_pool_count;
    NvnNativeSide* side_pool[NVN_LIST_POOL_MAX];
    uint32_t side_pool_count;
} NvnListStore;
/* Lock-free pin for one handle adding delta refs and reading cacheline-0 summary fields. */
const NvnOpList* nvn_list_try_pin_one(const NvnListStore* s, uint64_t handle, uint32_t delta,
                                      NvnPinOneSummary* out);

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

/* Prepare a finished leaf or CALL-bearing list on the recording thread before taking the list store lock. */
void nvn_oplist_preserialize(NvnOpList* list);
void nvn_oplist_preserialize_calls(NvnOpList* list);
/* Lookup callback for EndRecording texture-generation baking. Returns 1 with the object generation and a new
   NvnPinnedTexture (one ref) when the live texture matches epoch. A callback that cannot pin (the lockless TLS path)
   returns 0 so the locked bake runs instead. */
typedef int (*NvnTexGenLookupFn)(const void* ctx, uint64_t texture, uint32_t epoch, uint32_t* out_gen,
                                 NvnPinnedTexture** out_pin);
void nvn_oplist_bake_tex_gens(NvnOpList* list, NvnTexGenLookupFn lookup, const void* ctx, uint64_t tex_epoch);
/* Takes the memory of *list (it is empty after) and makes the handle, with one reference. 0 when memory is out of; *list
   is unchanged then. A handle is never 0, has bit 0 clear, and names the slot and a generation. */
/* Enable only on a private empty store. Only try_pin may bypass lists_lock. */
#define NVN_PIN_CAP 65536u
int nvn_list_enable_pin(NvnListStore* s);
const NvnOpList* nvn_list_try_pin(const NvnListStore* s, uint64_t handle);
/* Lock-free batch pin with prefetch and consecutive-duplicate coalescing. 1 when all count handles pinned and
   call_depth < NVN_CALL_DEPTH_MAX; 0 on miss or deep chain with *out_pinned handles requiring rollback. */
int nvn_list_try_pin_batch(const NvnListStore* s, const uint64_t* handles, uint32_t count,
                           uint32_t* out_pinned, NvnPinBatchSummary* out_summary);
uint64_t nvn_list_slot_state(const NvnListStore* s, const NvnListSlot* slot);
uint64_t nvn_list_publish(NvnListStore* store, NvnOpList* list);
/* Borrows a warm recycled op or flat buffer from store (caller holds lists_lock). Zeros metadata first. */
void nvn_list_borrow_open(NvnListStore* store, NvnOpList* list);
void nvn_list_borrow_flat(NvnListStore* store, NvnAsagiriBuffer* flat);
/* The list of a live handle, NULL for any other value. */
const NvnOpList* nvn_list_find(const NvnListStore* store, uint64_t handle);
/* 1 and one more reference for a live handle, else 0. Thread-safe under shared lists_lock. */
int nvn_list_ref(NvnListStore* store, uint64_t handle);
/* Looks up and references a live handle in one slot lookup, or NULL. Thread-safe under shared lists_lock. */
const NvnOpList* nvn_list_find_and_ref(NvnListStore* store, uint64_t handle);
/* One reference less. The last one frees the list and gives up the references of its CALL ops. A handle that is not
   live is ignored. */
void nvn_list_unref(NvnListStore* store, uint64_t handle);

/* A single exclusive lists_lock interval owns the batch. Only count needs initialization.
   Storage never grows. Overflow uses the original synchronous destruction path. */
enum { NVN_FREE_BATCH_MAX = 8 };
typedef struct {
    unsigned count;
    NvnOpList detached[NVN_FREE_BATCH_MAX];
} NvnFreeBatch;
_Static_assert(sizeof(NvnFreeBatch) <= 2048, "bounded list cleanup stack");
extern int g_nvn_defer_free, g_nvn_op_inline;
void nvn_list_unref_batch(NvnListStore* store, uint64_t handle, NvnFreeBatch* batch);
void nvn_free_drain(NvnFreeBatch* batch);
int nvn_oplist_copy_batch(NvnOpList* dst, const NvnOpList* src, NvnListStore* store, uint64_t* failed,
                          NvnFreeBatch* batch);
/* Copy raw ops and take a reference for each CALL. Native copies also rebase side records and roll back
   the entire copy on failure. Legacy copies keep the prefix. A missing handle is returned in *failed. */
int nvn_oplist_copy(NvnOpList* dst, const NvnOpList* src, NvnListStore* store, uint64_t* failed);
uint32_t nvn_list_live(const NvnListStore* store);
void nvn_list_store_free(NvnListStore* store);

/* The Asagiri command list serializer. Each entry is a 16-byte header then raw_bytes of the raw op payload and
   native_bytes of the native block (Asagiri's op_decode.cpp). A CALL op is replaced by the expanded ops of its target
   list. The caller holds the lock that keeps store's lists unchanged, as for the store. */
#define NVN_ASAGIRI_ENTRY_HEADER_BYTES 16u
/* Upper bound on the ops that one nvn_asagiri_serialize_list call walks, across the whole CALL tree. A list that is
   called many times is walked once per call; the budget stops a pathological chain of empty targets. The title
   screen uses about 1643 ops a frame, so 1M is far above any real input. */
#define NVN_ASAGIRI_OPS_BUDGET 1000000u
/* Asagiri entry header: code at +0, bytes (raw_bytes + native_bytes) at +4, raw_bytes at +8, native_bytes at +12. */
typedef struct {
    uint32_t code, bytes, raw_bytes, native_bytes;
} NvnAsagiriEntryHeader;
_Static_assert(sizeof(NvnAsagiriEntryHeader) == NVN_ASAGIRI_ENTRY_HEADER_BYTES, "the Asagiri entry header is 16 bytes");
typedef struct {
    uint32_t dead_calls;      /* CALL ops skipped: the handle is not a live list */
    uint32_t depth_skips;     /* CALL ops skipped: the current depth is NVN_CALL_DEPTH_MAX */
    uint32_t malformed_sides; /* lists whose side failed nvn_side_valid and were emitted without side blocks */
    uint32_t bad_calls;       /* CALL ops skipped: the payload is not an NvnOpCall */
    uint32_t budget_exhausted; /* 1 when the op budget stopped the walk; the output is partial */
} NvnAsagiriStats;
/* A fault reporter: what is "call dead", "call depth", "call size", "side malformed" or "op budget"; value is the
   handle, the op payload bytes, the side bytes or the budget. NULL log discards the reports. */
typedef void (*NvnAsagiriLogFn)(void* ctx, const char* what, uint64_t value);
typedef struct {
    const NvnListStore* store;
    NvnAsagiriStats* stats; /* optional; NULL discards the counts */
    NvnAsagiriLogFn log;    /* optional; NULL discards the reports */
    void* ctx;              /* passed to log */
} NvnAsagiriSerializer;
/* Serializes the ops of list and its side into out in the Asagiri entry format, starting at depth 0. A NVN_OP_CALL
   resolves its handle with nvn_list_find in ser->store and the target's ops (and its side) take the CALL's place,
   recursing up to depth NVN_CALL_DEPTH_MAX (a CALL at depth 0 to 7 is expanded, a CALL at depth 8 is skipped). A dead
   handle, a CALL with a payload size other than NvnOpCall and a CALL at the depth limit are skipped and reported
   through ser->log and ser->stats. A side that fails nvn_side_valid is reported and left out, as nvn_replay.c falls
   back to raw ops. The walk stops after NVN_ASAGIRI_OPS_BUDGET ops across the whole CALL tree and reports
   "op budget"; out then holds a partial list. out->used and out->ops are reset first; the allocation stays.
   1 on success, 0 on bad arguments or out of memory (out then holds a partial list and must be freed). */
int nvn_asagiri_serialize_list(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                               const NvnAsagiriSerializer* ser);
/* Minimum flat leaf byte length eligible for zero-copy CALL segment emission.
   4 KiB avoids per-list decode overhead on small leaves (Probe #45a: 512 B saved 75 us ser but added 172 us decode). */
#define NVN_ASAGIRI_ZERO_COPY_MIN_BYTES 4096u
typedef struct {
    const NvnAsagiriBuffer* pinned; /* non-NULL: zero-copy flat slice (data=pinned->data+offset, length=length) */
    uint64_t handle;                /* pinned handle (nvn_list_ref owned) when pinned != NULL */
    uint32_t scratch_idx;           /* root scratch buffer index when pinned == NULL (or root pinned index) */
    size_t offset, length;          /* byte slice inside pinned->data or scratch buffer */
} NvnAsagiriWireSeg;
typedef struct {
    const NvnAsagiriBuffer* flat;
    uint64_t handle;
    uint8_t owned_ref; /* 1 when sink acquired a list ref solely for validation */
} NvnAsagiriValidateItem;
typedef struct {
    NvnAsagiriWireSeg* items;
    NvnAsagiriWireSeg* stack_items; /* caller-owned inline backing array; never freed by sink */
    uint32_t count, cap;
    NvnListStore* pin_store;        /* non-NULL when CALL leaf/chunk pinning is allowed */
    uint32_t scratch_idx;           /* active root handle index for inline segments */
    int allow_split;                /* 1 only when !effects && !typed_binds */
    int oom;
    uint64_t root_handle;           /* active root handle for NVN_FLAT_CHUNKS pinning (0 if unpublished) */
    uint64_t snap_tex_epoch;        /* logical nvn_objtab_tex_epoch snapshot (0 disables validate tracking) */
    NvnAsagiriValidateItem* validate_items;
    NvnAsagiriValidateItem* stack_validate_items; /* caller-owned inline backing array; never freed by sink */
    uint32_t validate_count, validate_cap;
    /* Retained pinned texture records of every baked flat this submission references. Pinned records match in
       asagiri_cb_object_find by tagged generation (NVN_PIN_GEN_BIT | native epoch); untagged generations resolve
       via the live table only, never this set. asagiri_unpin_all releases it after submit returns. */
    NvnPinnedTexture** tex_pins;
    uint32_t tex_pin_count, tex_pin_cap;
} NvnAsagiriSegSink;
int nvn_asagiri_serialize_list_segs(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                    const NvnAsagiriSerializer* ser, NvnAsagiriSegSink* sink);
int nvn_asagiri_serialize_list_segs_diag(NvnAsagiriBuffer* out, const NvnOpList* list, const NvnNativeSide* side,
                                    const NvnAsagiriSerializer* ser, NvnAsagiriSegSink* sink, B26Job* b);
void nvn_asagiri_buffer_free(NvnAsagiriBuffer* buffer);
/* Pre-reserves space for need segments in sink before taking a list reference under shared lists_lock (GB1). */
static inline int nvn_asagiri_seg_reserve(NvnAsagiriSegSink* sink, uint32_t need) {
    if (!sink) return 0;
    if (need > UINT32_MAX - sink->count) {
        sink->oom = 1;
        return 0;
    }
    const uint32_t want = sink->count + need;
    if (want <= sink->cap) return 1;
    uint32_t next_cap = sink->cap ? sink->cap : 64u;
    while (next_cap < want) {
        const size_t cur = next_cap;
        if (cur > UINT32_MAX / 2u || cur > SIZE_MAX / 2u / sizeof *sink->items) {
            next_cap = want;
            break;
        }
        next_cap *= 2u;
    }
    if ((size_t)next_cap > SIZE_MAX / sizeof *sink->items) {
        sink->oom = 1;
        return 0;
    }
    NvnAsagiriWireSeg* next;
    if (sink->items == sink->stack_items) {
        next = malloc((size_t)next_cap * sizeof *next);
        if (next && sink->count) memcpy(next, sink->stack_items, (size_t)sink->count * sizeof *next);
    } else {
        next = realloc(sink->items, (size_t)next_cap * sizeof *next);
    }
    if (!next) {
        sink->oom = 1;
        return 0;
    }
    sink->items = next;
    sink->cap = next_cap;
    return 1;
}
/* Retains the pinned texture records of flat in the submission sink (one ref each, deduplicated by record pointer).
   Called for every baked flat whose wire bytes reach the submission, including the tex_epoch fast path. 0 on OOM. */
static inline int nvn_asagiri_sink_pin_flat(NvnAsagiriSegSink* sink, const NvnAsagiriBuffer* flat) {
    if (!sink || !flat || !flat->tex_pins || !flat->tex_pin_count) return 1;
    const uint32_t n = flat->tex_pin_count < flat->tex_check_count ? flat->tex_pin_count : flat->tex_check_count;
    for (uint32_t i = 0; i < n; i++) {
        NvnPinnedTexture* record = flat->tex_pins[i];
        if (!record) continue;
        int dup = 0;
        for (uint32_t j = 0; j < sink->tex_pin_count; j++)
            if (sink->tex_pins[j] == record) {
                dup = 1;
                break;
            }
        if (dup) continue;
        if (sink->tex_pin_count == sink->tex_pin_cap) {
            const uint32_t cur = sink->tex_pin_cap;
            if (cur > UINT32_MAX / 2u || (size_t)cur > SIZE_MAX / 2u / sizeof *sink->tex_pins) {
                sink->oom = 1;
                return 0;
            }
            const uint32_t next_cap = cur ? cur * 2u : 16u;
            NvnPinnedTexture** next = realloc(sink->tex_pins, (size_t)next_cap * sizeof *next);
            if (!next) {
                sink->oom = 1;
                return 0;
            }
            sink->tex_pins = next;
            sink->tex_pin_cap = next_cap;
        }
        sink->tex_pins[sink->tex_pin_count++] = nvn_pinned_texture_retain(record);
    }
    return 1;
}

/* Notes a baked flat buffer in sink->validate_items when its tex_valid_obj_epoch != sink->snap_tex_epoch, and always
   retains its pinned texture records for object_find resolution through the submission. */
B26_INLINE int nvn_asagiri_sink_note_baked(B26Job* b, NvnAsagiriSegSink* sink, const NvnAsagiriBuffer* flat, uint64_t handle,
                                              int already_pinned) {
    if (!sink || !flat || !flat->tex_gens_baked || !sink->snap_tex_epoch) return 1;
    if (!nvn_asagiri_sink_pin_flat(sink, flat)) return 0;
    if (__atomic_load_n(&flat->tex_valid_obj_epoch, __ATOMIC_ACQUIRE) == sink->snap_tex_epoch) return 1;
    for (uint32_t i = 0; i < sink->validate_count; i++) {
        if (b) ++b->c.comparisons;
        if (sink->validate_items[i].flat == flat) return 1;
    }
    if (sink->validate_count == sink->validate_cap) {
        const size_t cur_cap = sink->validate_cap;
        if (cur_cap > UINT32_MAX / 2u || cur_cap > SIZE_MAX / 2u / sizeof *sink->validate_items) {
            sink->oom = 1;
            return 0;
        }
        const uint32_t next_cap = sink->validate_cap ? sink->validate_cap * 2u : 64u;
        NvnAsagiriValidateItem* next;
        if (sink->validate_items == sink->stack_validate_items) {
            next = malloc((size_t)next_cap * sizeof *next);
            if (next && sink->validate_count)
                memcpy(next, sink->stack_validate_items, (size_t)sink->validate_count * sizeof *next);
        } else {
            next = realloc(sink->validate_items, (size_t)next_cap * sizeof *next);
        }
        if (!next) {
            sink->oom = 1;
            return 0;
        }
        sink->validate_items = next;
        sink->validate_cap = next_cap;
    }
    uint8_t owned = 0;
    if (!already_pinned && sink->pin_store && handle) {
        if (!nvn_list_ref(sink->pin_store, handle)) {
            if (b) ++b->c.ref_fail;
            return 0;
        }
        owned = 1;
    }
    sink->validate_items[sink->validate_count++] = (NvnAsagiriValidateItem){flat, handle, owned};
    return 1;
}

/* Appends a synthetic Asagiri op with an 8-byte-aligned raw payload and native_bytes 0 (designer-asagiri-unit6-3,
   section 4). EFFECT_POINT carries {name_bytes, flags = 0} then the NUL-padded UTF-8 point_name. BIND_TARGET_NAME
   carries {texture_address, texture_generation, name_bytes} then the NUL-padded UTF-8 target_name. 1 on success; 0
   on a NULL out or name, an empty name, a name too long for the payload, or out of memory (out is unchanged). */
int nvn_asagiri_emit_effect_point(NvnAsagiriBuffer* out, const char* point_name);
int nvn_asagiri_emit_bind_target_name(NvnAsagiriBuffer* out, uint64_t texture_address, uint32_t texture_generation,
                                      const char* target_name);
/* Inserts insert at offset of dst's data. 1 on success; 0 on bad arguments or out of memory (dst is unchanged). */
int asagiri_insert_at(NvnAsagiriBuffer* dst, size_t offset, const NvnAsagiriBuffer* insert);

/* The owner of one command buffer record: one thread at a time. A claim takes the owner from 0 to self with one
   compare-and-swap, and self 0 is never a valid thread id. A release stores 0. */
int nvn_owner_claim(uint32_t* owner, uint32_t self);
void nvn_owner_release(uint32_t* owner);

#endif

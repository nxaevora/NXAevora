/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* Pure native value block builders for the NVN command producers. No locks, no globals, no game memory. */
#include "nx/gpu/nvn/nvn_build.h"
#include <string.h>

/* Header of one native value block: version and the block size, header included. */
static void native_header_set(NvnNativeHeader* header, uint32_t bytes) {
    header->native_version = NVN_NATIVE_VERSION;
    header->native_bytes = bytes;
}
#define COMMAND_STATE_FACE_FRONT 1u /* the face argument of the stencil getters: low byte */
#define COMMAND_STATE_FACE_BACK 2u  /* the face argument of the stencil getters: high byte */
uint32_t bind_state_native_build(const NvnOpBindState* op, NvnNativeBindStateBlock* native) {
    if (!op || !native || op->kind >= (uint32_t)NVN_STATE_COUNT) return 0;
    memset(native, 0, sizeof *native);
    const uint32_t* w = op->w;
    switch ((NvnStateKind)op->kind) {
    case NVN_STATE_COLOR: {
        NvnNativeBindStateColor* out = &native->color;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->kind = op->kind;
        out->logic_op = nvn_color_state_get_logic_op(w[0]);
        out->alpha_test = nvn_color_state_get_alpha_test(w[0]);
        for (uint32_t i = 0; i < NVN_NATIVE_BLEND_TARGETS; i++)
            out->blend_enable[i] = nvn_color_state_get_blend_enable(w[0], i);
        return (uint32_t)sizeof *out;
    }
    case NVN_STATE_DEPTH_STENCIL: {
        NvnNativeBindStateDepthStencil* out = &native->depth_stencil;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->kind = op->kind;
        out->depth_test_enable = nvn_depth_stencil_state_get_depth_test_enable(w[0]);
        out->depth_write_enable = nvn_depth_stencil_state_get_depth_write_enable(w[0]);
        out->depth_func = nvn_depth_stencil_state_get_depth_func(w[0]);
        out->stencil_test_enable = nvn_depth_stencil_state_get_stencil_test_enable(w[0]);
        out->front_func = nvn_depth_stencil_state_get_stencil_func(w[1], COMMAND_STATE_FACE_FRONT);
        out->back_func = nvn_depth_stencil_state_get_stencil_func(w[1], COMMAND_STATE_FACE_BACK);
        uint32_t op_front[3], op_back[3];
        nvn_depth_stencil_state_get_stencil_op(w[1], COMMAND_STATE_FACE_FRONT, op_front);
        nvn_depth_stencil_state_get_stencil_op(w[1], COMMAND_STATE_FACE_BACK, op_back);
        out->front_fail = op_front[0];
        out->front_zfail = op_front[1];
        out->front_zpass = op_front[2];
        out->back_fail = op_back[0];
        out->back_zfail = op_back[1];
        out->back_zpass = op_back[2];
        return (uint32_t)sizeof *out;
    }
    case NVN_STATE_BLEND: {
        NvnNativeBindStateBlend* out = &native->blend;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->kind = op->kind;
        out->target = nvn_blend_state_get_blend_target(w[0]);
        out->advanced_mode = nvn_blend_state_get_advanced_mode(w[0]);
        out->advanced_overlap = nvn_blend_state_get_advanced_overlap(w[0]);
        out->advanced_premultiplied_src = nvn_blend_state_get_advanced_premultiplied_src(w[0]);
        out->advanced_normalized_dst = nvn_blend_state_get_advanced_normalized_dst(w[0]);
        nvn_blend_state_get_blend_equation(w[0], &out->rgb_equation, &out->alpha_equation);
        nvn_blend_state_get_blend_func(w[1], out->blend_func);
        return (uint32_t)sizeof *out;
    }
    case NVN_STATE_POLYGON: {
        NvnNativeBindStatePolygon* out = &native->polygon;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->kind = op->kind;
        out->cull_face = nvn_polygon_state_get_cull_face(w[0]);
        out->front_face = nvn_polygon_state_get_front_face(w[0]);
        out->polygon_mode = nvn_polygon_state_get_polygon_mode(w[0]);
        out->polygon_offset_enables = nvn_polygon_state_get_polygon_offset_enables(w[0]);
        return (uint32_t)sizeof *out;
    }
    case NVN_STATE_MULTISAMPLE: {
        NvnNativeBindStateMultisample* out = &native->multisample;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->kind = op->kind;
        out->enable = nvn_multisample_state_get_multisample_enable(w[0]);
        out->alpha_to_coverage_enable = nvn_multisample_state_get_alpha_to_coverage_enable(w[0]);
        out->dither = nvn_multisample_state_get_alpha_to_coverage_dither(w[0]);
        out->sample_locations_enable = nvn_multisample_state_get_sample_locations_enable(w[0]);
        out->grid_enable = nvn_multisample_state_get_sample_locations_grid_enable(w[0]);
        out->samples = nvn_multisample_state_get_samples(w[0]);
        out->coverage_modulation_mode = nvn_multisample_state_get_coverage_modulation_mode(w[0]);
        out->raster_samples = nvn_multisample_state_get_raster_samples(w[0]);
        out->coverage_to_color_enable = nvn_multisample_state_get_coverage_to_color_enable(w[0]);
        out->coverage_to_color_output = nvn_multisample_state_get_coverage_to_color_output(w[0]);
        for (uint32_t i = 0; i < 4u; i++) out->sample_locations[i] = w[1u + i];
        return (uint32_t)sizeof *out;
    }
    case NVN_STATE_CHANNEL_MASK: {
        NvnNativeBindStateChannelMask* out = &native->channel_mask;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->kind = op->kind;
        for (uint32_t target = 0; target < NVN_NATIVE_CHANNEL_MASK_TARGETS; target++) {
            uint8_t mask[NVN_NATIVE_CHANNEL_MASK_CHANNELS];
            nvn_channel_mask_state_get_channel_mask(w[0], target, mask);
            for (uint32_t channel = 0; channel < NVN_NATIVE_CHANNEL_MASK_CHANNELS; channel++)
                out->channel_mask[target][channel] = mask[channel];
        }
        return (uint32_t)sizeof *out;
    }
    case NVN_STATE_PATCH_SIZE: {
        NvnNativeBindStatePatchSize* out = &native->patch_size;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->kind = op->kind;
        out->patches = w[0];
        return (uint32_t)sizeof *out;
    }
    case NVN_STATE_INNER_TESSELLATION: {
        NvnNativeBindStateInnerTessellation* out = &native->inner_tessellation;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->kind = op->kind;
        memcpy(out->inner_levels, w, sizeof out->inner_levels);
        return (uint32_t)sizeof *out;
    }
    case NVN_STATE_OUTER_TESSELLATION: {
        NvnNativeBindStateOuterTessellation* out = &native->outer_tessellation;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->kind = op->kind;
        memcpy(out->outer_levels, w, sizeof out->outer_levels);
        return (uint32_t)sizeof *out;
    }
    case NVN_STATE_PRIMITIVE_RESTART: {
        NvnNativeBindStatePrimitiveRestart* out = &native->primitive_restart;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->kind = op->kind;
        out->restart_enable = (w[0] & 0xFFu) != 0 ? 1u : 0u;
        out->restart_index = w[1];
        return (uint32_t)sizeof *out;
    }
    case NVN_STATE_RENDER_ENABLE: {
        NvnNativeBindStateRenderEnable* out = &native->render_enable;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->kind = op->kind;
        out->form = w[0];
        out->condition = w[0] == NVN_RENDER_ENABLE_FORM_VALUE ? ((w[1] & 0xFFu) != 0 ? 1u : 0u) : w[1];
        out->sync = w[0] == NVN_RENDER_ENABLE_FORM_CONDITIONAL ? ((uint64_t)w[2] << 32) | w[3] : 0;
        return (uint32_t)sizeof *out;
    }
    default:
        return 0;
    }
}
#define COMMAND_VERTEX_ATTRIB_ENABLE_BIT 6u
uint32_t vertex_attrib_native_build(const NvnOpBindVertexAttrib* op, NvnNativeBindVertexAttrib* native) {
    if (!op || !native || op->count > NVN_VERTEX_ATTRIB_MAX) return 0;
    memset(native, 0, sizeof *native);
    const uint32_t bytes = NVN_NATIVE_HEADER_BYTES + op->count * NVN_NATIVE_VERTEX_ATTRIB_BYTES;
    native_header_set(&native->header, bytes);
    for (uint32_t i = 0; i < op->count; i++) {
        const uint32_t w = op->w[i];
        uint32_t format = 0;
        uint64_t offset = 0;
        nvn_vertex_attrib_state_get_format(w, &format, &offset);
        NvnNativeVertexAttrib* a = &native->attribs[i];
        a->enabled = (w >> COMMAND_VERTEX_ATTRIB_ENABLE_BIT) & 1u;
        a->format_index = format;
        a->relative_offset = (uint32_t)offset;
        a->stream_index = nvn_vertex_attrib_state_get_stream_index(w);
    }
    return bytes;
}
uint32_t raster_native_build(const NvnOpRaster* op, NvnNativeRasterBlock* native) {
    if (!op || !native || op->which >= (uint32_t)NVN_RASTER_KIND_COUNT) return 0;
    memset(native, 0, sizeof *native);
    switch ((NvnRasterKind)op->which) {
    case NVN_RASTER_DEPTH_BOUNDS: {
        NvnNativeRasterDepthBounds* out = &native->depth_bounds;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->which = op->which;
        out->depth_bounds_enabled = (op->w[0] & 0xFFu) != 0 ? 1u : 0u;
        memcpy(&out->min_depth, &op->w[1], sizeof out->min_depth);
        memcpy(&out->max_depth, &op->w[2], sizeof out->max_depth);
        return (uint32_t)sizeof *out;
    }
    case NVN_RASTER_DISCARD: {
        NvnNativeRasterDiscard* out = &native->discard;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->which = op->which;
        out->discard = (op->w[0] & 0xFFu) != 0 ? 1u : 0u;
        return (uint32_t)sizeof *out;
    }
    case NVN_RASTER_POLYGON_OFFSET_CLAMP: {
        NvnNativeRasterPolygonOffset* out = &native->polygon_offset;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->which = op->which;
        out->polygon_offset_factor = op->w[0];
        float units;
        memcpy(&units, &op->w[1], sizeof units);
        out->polygon_offset_units = units + units;
        memcpy(&out->polygon_offset_clamp, &op->w[2], sizeof out->polygon_offset_clamp);
        return (uint32_t)sizeof *out;
    }
    case NVN_RASTER_DEPTH_CLAMP: {
        NvnNativeRasterDepthClamp* out = &native->depth_clamp;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->which = op->which;
        out->depth_clamp_near = (op->w[0] & 0xFFu) != 0 ? 1u : 0u;
        return (uint32_t)sizeof *out;
    }
    case NVN_RASTER_LINE_WIDTH: {
        NvnNativeRasterLineWidth* out = &native->line_width;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->which = op->which;
        memcpy(&out->line_width, &op->w[0], sizeof out->line_width);
        return (uint32_t)sizeof *out;
    }
    case NVN_RASTER_POINT_SIZE: {
        NvnNativeRasterPointSize* out = &native->point_size;
        native_header_set(&out->header, (uint32_t)sizeof *out);
        out->which = op->which;
        memcpy(&out->point_size, &op->w[0], sizeof out->point_size);
        return (uint32_t)sizeof *out;
    }
    default:
        return 0;
    }
}
void program_native_build(const NvnOpBindProgram* op, uint32_t generation, NvnNativeBindProgram* native) {
    memset(native, 0, sizeof *native);
    native_header_set(&native->header, NVN_NATIVE_PROGRAM_HEADER_BYTES);
    native->program = op->program;
    native->generation = generation;
    native->stage_mask = op->stage_mask;
    native->set_ns = op->set_ns;
    native->program_mask = op->program_mask;
    if ((op->program_mask & (1u << NVN_PROGRAM_STAGE_COMPUTE)) && op->word_count == NVN_PROGRAM_COMPUTE_WORDS) {
        NvnProgramComputeIn compute;
        if (nvn_program_compute_from_words(op->words, NVN_PROGRAM_COMPUTE_WORDS, &compute)) {
            NvnNativeProgramStage* stage = &native->stages[0];
            stage->stage = NVN_PROGRAM_STAGE_COMPUTE;
            stage->kind = NVN_NATIVE_PROGRAM_STAGE_KIND_COMPUTE;
            stage->fields.compute.code_offset = compute.code_offset;
            stage->fields.compute.cb_offset = compute.cb_offset;
            stage->fields.compute.h6fc = compute.h6fc;
            stage->fields.compute.h710 = compute.h710;
            stage->fields.compute.h70c = compute.h70c;
            stage->fields.compute.block_x = compute.block_x;
            stage->fields.compute.block_y = compute.block_y;
            stage->fields.compute.block_z = compute.block_z;
            stage->fields.compute.shared_bytes = compute.shared_bytes;
            stage->fields.compute.local_pos = compute.local_pos;
            stage->fields.compute.local_neg = compute.local_neg;
            stage->fields.compute.local_crs = compute.local_crs;
            stage->fields.compute.barriers = compute.barriers;
            stage->fields.compute.h6f8 = compute.h6f8;
            stage->fields.compute.h778_low = compute.h778_low;
            stage->fields.compute.h778_high = compute.h778_high;
            stage->fields.compute.flags = compute.flags;
            native->stage_count = 1;
        }
    }
    native->header.native_bytes =
        NVN_NATIVE_PROGRAM_HEADER_BYTES + native->stage_count * NVN_NATIVE_PROGRAM_STAGE_BYTES;
}
uint32_t nvn_native_side_wanted(uint32_t native_enabled, uint32_t has_producer) {
    return native_enabled && has_producer ? 1u : 0u;
}
uint32_t nvn_native_side_ordinal(uint32_t ops_after_append) {
    return ops_after_append ? ops_after_append - 1u : 0u;
}
NvnNativeSideOutcome nvn_native_side_outcome(uint32_t block_bytes, uint32_t append_ok) {
    if (!block_bytes) return NVN_NATIVE_SIDE_OMIT_BUILDER;
    if (!append_ok) return NVN_NATIVE_SIDE_OMIT_RECORD;
    return NVN_NATIVE_SIDE_APPENDED;
}

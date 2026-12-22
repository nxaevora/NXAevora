/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* Direct host tests of the pure native builders (gpu/nvn/nvn_build.c). Expected values come from the register bit
   layouts in nvn_params.c, hard-coded. The DEPTH_STENCIL stencil fields, RASTER_DISCARD and the native side
   dispatch policy are tested below. */
#include "nx/gpu/nvn/nvn_build.h"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            failures++;                                                      \
        }                                                                    \
    } while (0)

static void check_header(const NvnNativeHeader* header, uint32_t bytes) {
    CHECK(header->native_version == 1u);
    CHECK(header->native_bytes == bytes);
}

static void init_bind_state(NvnOpBindState* op, uint32_t kind) {
    memset(op, 0, sizeof *op);
    op->kind = kind;
    op->words = 5u;
}

static void test_bind_state_color(void) {
    NvnOpBindState op;
    NvnNativeBindStateBlock native;
    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_COLOR);
    /* COLOR w[0]: logic_op bits 16..23, alpha_test bits 24..27, blend_enable bits 8..15. */
    op.w[0] = 0x0B5AA500u;
    const uint32_t want_blend[NVN_NATIVE_BLEND_TARGETS] = {1, 0, 1, 0, 0, 1, 0, 1};
    CHECK(bind_state_native_build(&op, &native) == 56u);
    check_header(&native.header, 56u);
    const NvnNativeBindStateColor* out = &native.color;
    CHECK(out->kind == 0u);
    CHECK(out->logic_op == 0x5Au);
    CHECK(out->alpha_test == 0xBu);
    for (uint32_t i = 0; i < NVN_NATIVE_BLEND_TARGETS; i++) CHECK(out->blend_enable[i] == want_blend[i]);
    CHECK(out->reserved == 0u);
}

static void test_bind_state_depth_stencil(void) {
    NvnOpBindState op;
    NvnNativeBindStateBlock native;
    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_DEPTH_STENCIL);
    /* DEPTH_STENCIL w[0]: test bit 0, write bit 1, stencil test bit 2, depth_func bits 4..7;
       w[1]: stencil func front bits 0..3, back bits 16..19; stencil op front bits 4,12,8, back bits 20,28,24. */
    op.w[0] = 0x000000A5u;
    op.w[1] = 0x87654321u;
    CHECK(bind_state_native_build(&op, &native) == 64u);
    check_header(&native.header, 64u);
    const NvnNativeBindStateDepthStencil* out = &native.depth_stencil;
    CHECK(out->kind == 1u);
    CHECK(out->depth_test_enable == 1u);
    CHECK(out->depth_write_enable == 0u);
    CHECK(out->depth_func == 0xAu);
    CHECK(out->stencil_test_enable == 1u);
    CHECK(out->front_func == 1u);
    CHECK(out->back_func == 5u);
    CHECK(out->front_fail == 2u);
    CHECK(out->front_zfail == 4u);
    CHECK(out->front_zpass == 3u);
    CHECK(out->back_fail == 6u);
    CHECK(out->back_zfail == 8u);
    CHECK(out->back_zpass == 7u);
    CHECK(out->reserved == 0u);

    /* Review vector w[0]=0x22, w[1]=0x11181118: func front/back nibbles are 8, op nibbles are all 1. */
    op.w[0] = 0x00000022u;
    op.w[1] = 0x11181118u;
    CHECK(bind_state_native_build(&op, &native) == 64u);
    check_header(&native.header, 64u);
    CHECK(out->depth_test_enable == 0u);
    CHECK(out->depth_write_enable == 1u);
    CHECK(out->depth_func == 2u);
    CHECK(out->stencil_test_enable == 0u);
    CHECK(out->front_func == 8u);
    CHECK(out->back_func == 8u);
    CHECK(out->front_fail == 1u);
    CHECK(out->front_zfail == 1u);
    CHECK(out->front_zpass == 1u);
    CHECK(out->back_fail == 1u);
    CHECK(out->back_zfail == 1u);
    CHECK(out->back_zpass == 1u);
}

static void test_bind_state_blend(void) {
    NvnOpBindState op;
    NvnNativeBindStateBlock native;
    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_BLEND);
    /* BLEND w[0]: target bits 0..2, adv mode 8..13, overlap 16..17, premult 18, normalized 19, equations 24..26/28..30. */
    /* BLEND w[1]: blend_func[i] is bits 8*i..8*i+6. */
    op.w[0] = 0x760F2A05u;
    op.w[1] = 0x81D5AAFFu;
    CHECK(bind_state_native_build(&op, &native) == 56u);
    check_header(&native.header, 56u);
    const NvnNativeBindStateBlend* out = &native.blend;
    CHECK(out->kind == 2u);
    CHECK(out->target == 5u);
    CHECK(out->advanced_mode == 0x2Au);
    CHECK(out->advanced_overlap == 3u);
    CHECK(out->advanced_premultiplied_src == 1u);
    CHECK(out->advanced_normalized_dst == 1u);
    CHECK(out->rgb_equation == 6u);
    CHECK(out->alpha_equation == 7u);
    CHECK(out->blend_func[0] == 0x7Fu);
    CHECK(out->blend_func[1] == 0x2Au);
    CHECK(out->blend_func[2] == 0x55u);
    CHECK(out->blend_func[3] == 0x01u);
}

static void test_bind_state_polygon(void) {
    NvnOpBindState op;
    NvnNativeBindStateBlock native;
    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_POLYGON);
    /* POLYGON w[0]: cull bits 0..1, front bit 2, mode bits 3..4, offset enables bits 15..18. */
    op.w[0] = 0x0005001Eu;
    CHECK(bind_state_native_build(&op, &native) == 32u);
    check_header(&native.header, 32u);
    const NvnNativeBindStatePolygon* out = &native.polygon;
    CHECK(out->kind == 3u);
    CHECK(out->cull_face == 2u);
    CHECK(out->front_face == 1u);
    CHECK(out->polygon_mode == 3u);
    CHECK(out->polygon_offset_enables == 0xAu);
    CHECK(out->reserved == 0u);
}

static void test_bind_state_multisample(void) {
    NvnOpBindState op;
    NvnNativeBindStateBlock native;
    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_MULTISAMPLE);
    /* MULTISAMPLE w[0]: enable bit 0, alpha-to-coverage bit 1, dither bit 2, locations enable bit 3, grid bit 4. */
    /* samples bits 8..12, coverage mode 13..14, raster samples 15..19, coverage enable 20, output 21..23; w[1..4] raw. */
    op.w[0] = 0x00B5D30Bu;
    op.w[1] = 0x11223344u;
    op.w[2] = 0x55667788u;
    op.w[3] = 0x99AABBCCu;
    op.w[4] = 0xDDEEFF00u;
    CHECK(bind_state_native_build(&op, &native) == 72u);
    check_header(&native.header, 72u);
    const NvnNativeBindStateMultisample* out = &native.multisample;
    CHECK(out->kind == 4u);
    CHECK(out->enable == 1u);
    CHECK(out->alpha_to_coverage_enable == 1u);
    CHECK(out->dither == 0u);
    CHECK(out->sample_locations_enable == 1u);
    CHECK(out->grid_enable == 0u);
    CHECK(out->samples == 0x13u);
    CHECK(out->coverage_modulation_mode == 2u);
    CHECK(out->raster_samples == 0x0Bu);
    CHECK(out->coverage_to_color_enable == 1u);
    CHECK(out->coverage_to_color_output == 5u);
    CHECK(out->sample_locations[0] == 0x11223344u);
    CHECK(out->sample_locations[1] == 0x55667788u);
    CHECK(out->sample_locations[2] == 0x99AABBCCu);
    CHECK(out->sample_locations[3] == 0xDDEEFF00u);
    CHECK(out->reserved == 0u);
}

static void test_bind_state_channel_mask(void) {
    NvnOpBindState op;
    NvnNativeBindStateBlock native;
    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_CHANNEL_MASK);
    /* CHANNEL_MASK w[0]: target t uses nibble t (bits 4t..4t+3); channel c is bit c of that nibble. */
    op.w[0] = 0x12345678u;
    const uint8_t want[NVN_NATIVE_CHANNEL_MASK_TARGETS][NVN_NATIVE_CHANNEL_MASK_CHANNELS] = {
        {0, 0, 0, 1}, {1, 1, 1, 0}, {0, 1, 1, 0}, {1, 0, 1, 0},
        {0, 0, 1, 0}, {1, 1, 0, 0}, {0, 1, 0, 0}, {1, 0, 0, 0},
    };
    CHECK(bind_state_native_build(&op, &native) == 144u);
    check_header(&native.header, 144u);
    const NvnNativeBindStateChannelMask* out = &native.channel_mask;
    CHECK(out->kind == 5u);
    for (uint32_t target = 0; target < NVN_NATIVE_CHANNEL_MASK_TARGETS; target++)
        for (uint32_t channel = 0; channel < NVN_NATIVE_CHANNEL_MASK_CHANNELS; channel++)
            CHECK(out->channel_mask[target][channel] == want[target][channel]);
    CHECK(out->reserved == 0u);
}

static void test_bind_state_patch_size(void) {
    NvnOpBindState op;
    NvnNativeBindStateBlock native;
    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_PATCH_SIZE);
    /* PATCH_SIZE: patches is w[0] raw. */
    op.w[0] = 0x00012345u;
    CHECK(bind_state_native_build(&op, &native) == 16u);
    check_header(&native.header, 16u);
    const NvnNativeBindStatePatchSize* out = &native.patch_size;
    CHECK(out->kind == 6u);
    CHECK(out->patches == 0x00012345u);
}

static void test_bind_state_tessellation(void) {
    NvnOpBindState op;
    NvnNativeBindStateBlock native;
    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_INNER_TESSELLATION);
    /* INNER_TESSELLATION: inner_levels[0..1] are the float bits of w[0..1]. */
    op.w[0] = 0x3FC00000u;
    op.w[1] = 0x40100000u;
    CHECK(bind_state_native_build(&op, &native) == 24u);
    check_header(&native.header, 24u);
    const NvnNativeBindStateInnerTessellation* inner = &native.inner_tessellation;
    CHECK(inner->kind == 7u);
    CHECK(inner->inner_levels[0] == 1.5f);
    CHECK(inner->inner_levels[1] == 2.25f);
    CHECK(inner->reserved == 0u);

    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_OUTER_TESSELLATION);
    /* OUTER_TESSELLATION: outer_levels[0..3] are the float bits of w[0..3]. */
    op.w[0] = 0x3F800000u;
    op.w[1] = 0x40000000u;
    op.w[2] = 0x40400000u;
    op.w[3] = 0x40800000u;
    CHECK(bind_state_native_build(&op, &native) == 32u);
    check_header(&native.header, 32u);
    const NvnNativeBindStateOuterTessellation* outer = &native.outer_tessellation;
    CHECK(outer->kind == 8u);
    CHECK(outer->outer_levels[0] == 1.0f);
    CHECK(outer->outer_levels[1] == 2.0f);
    CHECK(outer->outer_levels[2] == 3.0f);
    CHECK(outer->outer_levels[3] == 4.0f);
    CHECK(outer->reserved == 0u);
}

static void test_bind_state_primitive_restart(void) {
    NvnOpBindState op;
    NvnNativeBindStateBlock native;
    /* PRIMITIVE_RESTART: restart_enable is (w[0] & 0xFF) != 0; restart_index is w[1]. */
    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_PRIMITIVE_RESTART);
    op.w[0] = 0x00000100u;
    op.w[1] = 0xCAFEBABEu;
    CHECK(bind_state_native_build(&op, &native) == 24u);
    check_header(&native.header, 24u);
    const NvnNativeBindStatePrimitiveRestart* restart = &native.primitive_restart;
    CHECK(restart->kind == 9u);
    CHECK(restart->restart_enable == 0u);
    CHECK(restart->restart_index == 0xCAFEBABEu);
    CHECK(restart->reserved == 0u);

    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_PRIMITIVE_RESTART);
    op.w[0] = 0xFFFFFF01u;
    op.w[1] = 0x12345678u;
    CHECK(bind_state_native_build(&op, &native) == 24u);
    check_header(&native.header, 24u);
    CHECK(restart->kind == 9u);
    CHECK(restart->restart_enable == 1u);
    CHECK(restart->restart_index == 0x12345678u);
    CHECK(restart->reserved == 0u);
}

static void test_bind_state_render_enable(void) {
    NvnOpBindState op;
    NvnNativeBindStateBlock native;
    /* RENDER_ENABLE: form is w[0]; form 0 (VALUE) condition is (w[1] & 0xFF) != 0 and sync is 0. */
    /* form 1 (CONDITIONAL) condition is w[1] raw; sync is ((u64)w[2] << 32) | w[3]. */
    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_RENDER_ENABLE);
    op.w[0] = NVN_RENDER_ENABLE_FORM_VALUE;
    op.w[1] = 0x00000100u;
    op.w[2] = 0x11223344u;
    op.w[3] = 0x55667788u;
    CHECK(bind_state_native_build(&op, &native) == 32u);
    check_header(&native.header, 32u);
    const NvnNativeBindStateRenderEnable* render = &native.render_enable;
    CHECK(render->kind == 10u);
    CHECK(render->form == 0u);
    CHECK(render->condition == 0u);
    CHECK(render->sync == 0u);
    CHECK(render->reserved == 0u);

    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_RENDER_ENABLE);
    op.w[0] = NVN_RENDER_ENABLE_FORM_VALUE;
    op.w[1] = 0x00000101u;
    op.w[2] = 0x11223344u;
    op.w[3] = 0x55667788u;
    CHECK(bind_state_native_build(&op, &native) == 32u);
    check_header(&native.header, 32u);
    CHECK(render->kind == 10u);
    CHECK(render->form == 0u);
    CHECK(render->condition == 1u);
    CHECK(render->sync == 0u);

    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_RENDER_ENABLE);
    op.w[0] = NVN_RENDER_ENABLE_FORM_CONDITIONAL;
    op.w[1] = 0xCAFEBABEu;
    op.w[2] = 0x11223344u;
    op.w[3] = 0x55667788u;
    CHECK(bind_state_native_build(&op, &native) == 32u);
    check_header(&native.header, 32u);
    CHECK(render->kind == 10u);
    CHECK(render->form == 1u);
    CHECK(render->condition == 0xCAFEBABEu);
    CHECK(render->sync == 0x1122334455667788ull);
}

static void test_bind_state_refusal(void) {
    NvnOpBindState op;
    NvnNativeBindStateBlock native;
    memset(&native, 0xA5, sizeof native);
    init_bind_state(&op, NVN_STATE_COUNT);
    CHECK(bind_state_native_build(&op, &native) == 0u);
    op.kind = 0xFFFFFFFFu;
    CHECK(bind_state_native_build(&op, &native) == 0u);
    CHECK(bind_state_native_build(NULL, &native) == 0u);
    CHECK(bind_state_native_build(&op, NULL) == 0u);
}

static void test_vertex_attrib(void) {
    NvnOpBindVertexAttrib op;
    NvnNativeBindVertexAttrib native;
    memset(&op, 0, sizeof op);
    memset(&native, 0xA5, sizeof native);
    /* count 0: header only, 8 bytes; all attrib entries stay zero. */
    CHECK(vertex_attrib_native_build(&op, &native) == 8u);
    check_header(&native.header, 8u);
    const unsigned char* bytes = (const unsigned char*)&native;
    for (size_t i = NVN_NATIVE_HEADER_BYTES; i < sizeof native; i++) CHECK(bytes[i] == 0u);

    /* ATTRIB word: format bits 21..30, relative_offset bits 7..20, enabled bit 6, stream bits 0..4. */
    /* count 1: header 8 plus one 16-byte record = 24 bytes. */
    op.count = 1u;
    op.w[0] = (0x155u << 21) | (0x1ABCu << 7) | (1u << 6) | 0x13u;
    memset(&native, 0xA5, sizeof native);
    CHECK(vertex_attrib_native_build(&op, &native) == 24u);
    check_header(&native.header, 24u);
    CHECK(native.attribs[0].enabled == 1u);
    CHECK(native.attribs[0].format_index == 0x155u);
    CHECK(native.attribs[0].relative_offset == 0x1ABCu);
    CHECK(native.attribs[0].stream_index == 0x13u);
    CHECK(native.attribs[1].enabled == 0u && native.attribs[1].format_index == 0u &&
          native.attribs[1].relative_offset == 0u && native.attribs[1].stream_index == 0u);

    /* count 16: header 8 plus 16*16 bytes = 264; every record has the same hard-coded fields. */
    op.count = NVN_VERTEX_ATTRIB_MAX;
    const uint32_t word = (0x3AAu << 21) | (0x2BCDu << 7) | 0x1Eu;
    for (uint32_t i = 0; i < NVN_VERTEX_ATTRIB_MAX; i++) op.w[i] = word;
    memset(&native, 0xA5, sizeof native);
    CHECK(vertex_attrib_native_build(&op, &native) == 264u);
    check_header(&native.header, 264u);
    for (uint32_t i = 0; i < NVN_VERTEX_ATTRIB_MAX; i++) {
        CHECK(native.attribs[i].enabled == 0u);
        CHECK(native.attribs[i].format_index == 0x3AAu);
        CHECK(native.attribs[i].relative_offset == 0x2BCDu);
        CHECK(native.attribs[i].stream_index == 0x1Eu);
    }

    /* count above NVN_VERTEX_ATTRIB_MAX is refused. */
    op.count = NVN_VERTEX_ATTRIB_MAX + 1u;
    CHECK(vertex_attrib_native_build(&op, &native) == 0u);
    CHECK(vertex_attrib_native_build(NULL, &native) == 0u);
    CHECK(vertex_attrib_native_build(&op, NULL) == 0u);
}

static void test_raster(void) {
    NvnOpRaster op;
    NvnNativeRasterBlock native;

    /* DISCARD: discard is (w[0] & 0xFF) != 0, the rasterizer discard boolean as given. */
    memset(&op, 0, sizeof op);
    memset(&native, 0xA5, sizeof native);
    op.which = NVN_RASTER_DISCARD;
    op.w[0] = 0x00000100u;
    CHECK(raster_native_build(&op, &native) == 16u);
    check_header(&native.header, 16u);
    const NvnNativeRasterDiscard* discard = &native.discard;
    CHECK(discard->which == 1u);
    CHECK(discard->discard == 0u);
    memset(&native, 0xA5, sizeof native);
    op.w[0] = 0x00000101u;
    CHECK(raster_native_build(&op, &native) == 16u);
    check_header(&native.header, 16u);
    CHECK(discard->which == 1u);
    CHECK(discard->discard == 1u);

    /* DEPTH_BOUNDS: enabled is (w[0] & 0xFF) != 0; min_depth and max_depth are float bits w[1] and w[2]. */
    memset(&op, 0, sizeof op);
    memset(&native, 0xA5, sizeof native);
    op.which = NVN_RASTER_DEPTH_BOUNDS;
    op.w[0] = 0x00000101u;
    op.w[1] = 0x3E800000u;
    op.w[2] = 0x3F400000u;
    CHECK(raster_native_build(&op, &native) == 24u);
    check_header(&native.header, 24u);
    const NvnNativeRasterDepthBounds* bounds = &native.depth_bounds;
    CHECK(bounds->which == 0u);
    CHECK(bounds->depth_bounds_enabled == 1u);
    CHECK(bounds->min_depth == 0.25f);
    CHECK(bounds->max_depth == 0.75f);
    memset(&native, 0xA5, sizeof native);
    op.w[0] = 0x00000100u;
    CHECK(raster_native_build(&op, &native) == 24u);
    check_header(&native.header, 24u);
    CHECK(bounds->which == 0u);
    CHECK(bounds->depth_bounds_enabled == 0u);

    /* POLYGON_OFFSET_CLAMP: factor is w[0] raw; units is twice float w[1]; clamp is float w[2]. */
    memset(&op, 0, sizeof op);
    memset(&native, 0xA5, sizeof native);
    op.which = NVN_RASTER_POLYGON_OFFSET_CLAMP;
    op.w[0] = 0x12345678u;
    op.w[1] = 0x3FA00000u;
    op.w[2] = 0x3F000000u;
    CHECK(raster_native_build(&op, &native) == 24u);
    check_header(&native.header, 24u);
    const NvnNativeRasterPolygonOffset* offset = &native.polygon_offset;
    CHECK(offset->which == 2u);
    CHECK(offset->polygon_offset_factor == 0x12345678u);
    CHECK(offset->polygon_offset_units == 2.5f);
    CHECK(offset->polygon_offset_clamp == 0.5f);

    /* DEPTH_CLAMP: depth_clamp_near is (w[0] & 0xFF) != 0. */
    memset(&op, 0, sizeof op);
    memset(&native, 0xA5, sizeof native);
    op.which = NVN_RASTER_DEPTH_CLAMP;
    op.w[0] = 0x00000102u;
    CHECK(raster_native_build(&op, &native) == 16u);
    check_header(&native.header, 16u);
    const NvnNativeRasterDepthClamp* clamp = &native.depth_clamp;
    CHECK(clamp->which == 3u);
    CHECK(clamp->depth_clamp_near == 1u);
    memset(&native, 0xA5, sizeof native);
    op.w[0] = 0x00000100u;
    CHECK(raster_native_build(&op, &native) == 16u);
    check_header(&native.header, 16u);
    CHECK(clamp->which == 3u);
    CHECK(clamp->depth_clamp_near == 0u);

    /* LINE_WIDTH: line_width is the float bits of w[0]. */
    memset(&op, 0, sizeof op);
    memset(&native, 0xA5, sizeof native);
    op.which = NVN_RASTER_LINE_WIDTH;
    op.w[0] = 0x3FC00000u;
    CHECK(raster_native_build(&op, &native) == 16u);
    check_header(&native.header, 16u);
    const NvnNativeRasterLineWidth* line = &native.line_width;
    CHECK(line->which == 4u);
    CHECK(line->line_width == 1.5f);

    /* POINT_SIZE: point_size is the float bits of w[0]. */
    memset(&op, 0, sizeof op);
    memset(&native, 0xA5, sizeof native);
    op.which = NVN_RASTER_POINT_SIZE;
    op.w[0] = 0x40800000u;
    CHECK(raster_native_build(&op, &native) == 16u);
    check_header(&native.header, 16u);
    const NvnNativeRasterPointSize* point = &native.point_size;
    CHECK(point->which == 5u);
    CHECK(point->point_size == 4.0f);

    /* unknown which is refused */
    op.which = NVN_RASTER_KIND_COUNT;
    CHECK(raster_native_build(&op, &native) == 0u);
    op.which = 0xFFFFFFFFu;
    CHECK(raster_native_build(&op, &native) == 0u);
    CHECK(raster_native_build(NULL, &native) == 0u);
    CHECK(raster_native_build(&op, NULL) == 0u);
}

static void test_program(void) {
    NvnOpBindProgram op;
    NvnNativeBindProgram native;

    /* no stages: header is 40 bytes, stage_count is 0; program, generation, set_ns and masks are copied. */
    memset(&op, 0, sizeof op);
    memset(&native, 0xA5, sizeof native);
    op.program = 0x1122334455667788ull;
    op.set_ns = 0x0102030405060708ull;
    op.stage_mask = 0x00000003u;
    op.program_mask = 0u;
    op.word_count = 0u;
    program_native_build(&op, 0x1234u, &native);
    CHECK(native.header.native_version == 1u);
    CHECK(native.header.native_bytes == 40u);
    CHECK(native.program == 0x1122334455667788ull);
    CHECK(native.generation == 0x1234u);
    CHECK(native.stage_mask == 3u);
    CHECK(native.set_ns == 0x0102030405060708ull);
    CHECK(native.program_mask == 0u);
    CHECK(native.stage_count == 0u);
    CHECK(native.stages[0].stage == 0u && native.stages[0].kind == 0u);
    CHECK(native.stages[0].fields.compute.code_offset == 0u);

    /* compute stage: 40-byte header plus one 112-byte stage = 152 bytes; words 0..16 fill the 17 compute fields. */
    static const uint32_t words[18] = {
        0x11110000u, 0x22220001u, 0x33330002u, 0x44440003u, 0x55550004u, 0x66660005u,
        0x77770006u, 0x88880007u, 0x99990008u, 0xAAAA0009u, 0xBBBB000Au, 0xCCCC000Bu,
        0xDDDD000Cu, 0xEEEE000Du, 0xFFFF000Eu, 0x1234000Fu, 0x56780010u, 0xDEADBEEFu,
    };
    memset(&op, 0, sizeof op);
    memset(&native, 0xA5, sizeof native);
    memcpy(op.words, words, sizeof words);
    op.program = 0xA1A2A3A4A5A6A7A8ull;
    op.set_ns = 0x0102030405060708ull;
    op.stage_mask = 0x00000020u;
    op.program_mask = 0x00000020u;
    op.word_count = 18u;
    program_native_build(&op, 0xABCDu, &native);
    CHECK(native.header.native_version == 1u);
    CHECK(native.header.native_bytes == 152u);
    CHECK(native.program == 0xA1A2A3A4A5A6A7A8ull);
    CHECK(native.generation == 0xABCDu);
    CHECK(native.stage_mask == 0x20u);
    CHECK(native.set_ns == 0x0102030405060708ull);
    CHECK(native.program_mask == 0x20u);
    CHECK(native.stage_count == 1u);
    const NvnNativeProgramStage* stage = &native.stages[0];
    CHECK(stage->stage == 5u);
    CHECK(stage->kind == 1u);
    CHECK(stage->fields.compute.code_offset == 0x11110000u);
    CHECK(stage->fields.compute.cb_offset == 0x22220001u);
    CHECK(stage->fields.compute.h6fc == 0x33330002u);
    CHECK(stage->fields.compute.h710 == 0x44440003u);
    CHECK(stage->fields.compute.h70c == 0x55550004u);
    CHECK(stage->fields.compute.block_x == 0x66660005u);
    CHECK(stage->fields.compute.block_y == 0x77770006u);
    CHECK(stage->fields.compute.block_z == 0x88880007u);
    CHECK(stage->fields.compute.shared_bytes == 0x99990008u);
    CHECK(stage->fields.compute.local_pos == 0xAAAA0009u);
    CHECK(stage->fields.compute.local_neg == 0xBBBB000Au);
    CHECK(stage->fields.compute.local_crs == 0xCCCC000Bu);
    CHECK(stage->fields.compute.barriers == 0xDDDD000Cu);
    CHECK(stage->fields.compute.h6f8 == 0xEEEE000Du);
    CHECK(stage->fields.compute.h778_low == 0xFFFF000Eu);
    CHECK(stage->fields.compute.h778_high == 0x1234000Fu);
    CHECK(stage->fields.compute.flags == 0x56780010u);
    for (uint32_t i = 0; i < 9u; i++) CHECK(stage->fields.compute.reserved[i] == 0u);
    CHECK(native.stages[1].stage == 0u);

    /* wrong word_count (17, not 18): no compute stage is built, header stays 40 bytes with stage_count 0. */
    memset(&op, 0, sizeof op);
    memset(&native, 0xA5, sizeof native);
    op.program = 0x0102030405060708ull;
    op.set_ns = 0x1112131415161718ull;
    op.stage_mask = 0x00000020u;
    op.program_mask = 0x00000020u;
    op.word_count = 17u;
    for (uint32_t i = 0; i < 18u; i++) op.words[i] = 0x12345678u;
    program_native_build(&op, 0x22u, &native);
    CHECK(native.header.native_version == 1u);
    CHECK(native.header.native_bytes == 40u);
    CHECK(native.program == 0x0102030405060708ull);
    CHECK(native.generation == 0x22u);
    CHECK(native.stage_mask == 0x20u);
    CHECK(native.set_ns == 0x1112131415161718ull);
    CHECK(native.program_mask == 0x20u);
    CHECK(native.stage_count == 0u);
    CHECK(native.stages[0].stage == 0u && native.stages[0].kind == 0u);
}

static void test_native_side_policy(void) {
    /* switch off or no producer keeps the raw op only; both on asks for the side block. */
    CHECK(nvn_native_side_wanted(0u, 1u) == 0u);
    CHECK(nvn_native_side_wanted(1u, 0u) == 0u);
    CHECK(nvn_native_side_wanted(0u, 0u) == 0u);
    CHECK(nvn_native_side_wanted(1u, 1u) == 1u);
    /* the side ordinal is the raw op just appended: ops_after_append - 1; a zero count gives 0. */
    CHECK(nvn_native_side_ordinal(0u) == 0u);
    CHECK(nvn_native_side_ordinal(1u) == 0u);
    CHECK(nvn_native_side_ordinal(2u) == 1u);
    CHECK(nvn_native_side_ordinal(5u) == 4u);
    /* a builder refusal (0 bytes) omits the side even if append_ok is set; a refused record also omits it. */
    CHECK(nvn_native_side_outcome(0u, 0u) == NVN_NATIVE_SIDE_OMIT_BUILDER);
    CHECK(nvn_native_side_outcome(0u, 1u) == NVN_NATIVE_SIDE_OMIT_BUILDER);
    CHECK(nvn_native_side_outcome(16u, 0u) == NVN_NATIVE_SIDE_OMIT_RECORD);
    CHECK(nvn_native_side_outcome(16u, 1u) == NVN_NATIVE_SIDE_APPENDED);
    CHECK(nvn_native_side_outcome(64u, 1u) == NVN_NATIVE_SIDE_APPENDED);
}

int main(void) {
    test_bind_state_color();
    test_bind_state_depth_stencil();
    test_bind_state_blend();
    test_bind_state_polygon();
    test_bind_state_multisample();
    test_bind_state_channel_mask();
    test_bind_state_patch_size();
    test_bind_state_tessellation();
    test_bind_state_primitive_restart();
    test_bind_state_render_enable();
    test_bind_state_refusal();
    test_vertex_attrib();
    test_raster();
    test_program();
    test_native_side_policy();
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("nvn_build: ok\n");
    return 0;
}

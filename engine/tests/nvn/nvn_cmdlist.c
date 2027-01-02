/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The host's NVN command lists (gpu/nvn/nvn_cmdlist.c): the op list, the handles of published lists, the references that
   keep a list alive, the release of the lists that CALL ops name, and the owner of a command buffer record. */
#include "nx/gpu/nvn/nvn_cmdlist.h"
#include "nx/w25.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            failures++;                                                      \
        }                                                                    \
    } while (0)

static void test_append_next(void) {
    CHECK(sizeof(NvnOpHeader) == 8u);
    CHECK(NVN_OP_MAX_PAYLOAD == 768u);
    NvnOpList l = {0};
    NvnOpBarrier barrier = {0x1234, 0};
    NvnOpViewport viewport = {3, 1.5f, 2.5f, 640.0f, 360.0f};
    uint8_t odd[5] = {1, 2, 3, 4, 5};
    CHECK(nvn_oplist_append(&l, NVN_OP_BARRIER, &barrier, sizeof barrier));
    CHECK(nvn_oplist_append(&l, NVN_OP_SET_VIEWPORT, &viewport, sizeof viewport));
    CHECK(nvn_oplist_append(&l, NVN_OP_CALL, odd, sizeof odd)); /* padded to 8 */
    CHECK(nvn_oplist_append(&l, NVN_OP_BARRIER, NULL, 0));      /* no payload */
    CHECK(l.ops == 4 && l.side == NULL);
    CHECK(l.used == 4u * sizeof(NvnOpHeader) + 8u + 24u + 8u);

    size_t pos = 0;
    NvnOpHeader h;
    const void* p;
    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_BARRIER && h.bytes == sizeof barrier);
    CHECK(((const NvnOpBarrier*)p)->bits == 0x1234);
    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_SET_VIEWPORT && h.bytes == 24);
    CHECK(((const NvnOpViewport*)p)->index == 3 && ((const NvnOpViewport*)p)->height == 360.0f);
    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_CALL && h.bytes == 8);
    CHECK(!memcmp(p, odd, 5) && ((const uint8_t*)p)[5] == 0 && ((const uint8_t*)p)[7] == 0);
    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_BARRIER && h.bytes == 0);
    CHECK(!nvn_oplist_next(&l, &pos, &h, &p) && pos == l.used);
    nvn_oplist_free(&l);
    CHECK(!l.data && !l.used && !l.ops && !l.side);
}

static void test_append_refused(void) {
    NvnOpList l = {0};
    uint8_t big[NVN_OP_MAX_PAYLOAD + 8] = {0};
    CHECK(!nvn_oplist_append(&l, NVN_OP_NONE, big, 8));
    CHECK(!nvn_oplist_append(&l, NVN_OP_COUNT, big, 8));
    CHECK(!nvn_oplist_append(&l, NVN_OP_BARRIER, big, NVN_OP_MAX_PAYLOAD + 1));
    CHECK(!nvn_oplist_append(&l, NVN_OP_BARRIER, NULL, 8));
    CHECK(l.ops == 0 && l.used == 0);
    CHECK(nvn_oplist_append(&l, NVN_OP_BARRIER, big, NVN_OP_MAX_PAYLOAD));
    CHECK(l.ops == 1 && l.used == sizeof(NvnOpHeader) + NVN_OP_MAX_PAYLOAD);
    nvn_oplist_free(&l);
}

static void test_native_block_alignment(void) {
    CHECK(_Alignof(NvnNativeHeader) == 8u);
    CHECK(_Alignof(NvnNativeBindStateColor) == 8u);
    CHECK(_Alignof(NvnNativeBindStateDepthStencil) == 8u);
    CHECK(_Alignof(NvnNativeBindStateBlend) == 8u);
    CHECK(_Alignof(NvnNativeBindStatePolygon) == 8u);
    CHECK(_Alignof(NvnNativeBindStateMultisample) == 8u);
    CHECK(_Alignof(NvnNativeBindStateChannelMask) == 8u);
    CHECK(_Alignof(NvnNativeBindStatePatchSize) == 8u);
    CHECK(_Alignof(NvnNativeBindStateInnerTessellation) == 8u);
    CHECK(_Alignof(NvnNativeBindStateOuterTessellation) == 8u);
    CHECK(_Alignof(NvnNativeBindStatePrimitiveRestart) == 8u);
    CHECK(_Alignof(NvnNativeBindStateRenderEnable) == 8u);
    CHECK(_Alignof(NvnNativeBindStateBlock) == 8u);
    CHECK(_Alignof(NvnNativeRasterDepthBounds) == 8u);
    CHECK(_Alignof(NvnNativeRasterDiscard) == 8u);
    CHECK(_Alignof(NvnNativeRasterPolygonOffset) == 8u);
    CHECK(_Alignof(NvnNativeRasterDepthClamp) == 8u);
    CHECK(_Alignof(NvnNativeRasterLineWidth) == 8u);
    CHECK(_Alignof(NvnNativeRasterPointSize) == 8u);
    CHECK(_Alignof(NvnNativeRasterBlock) == 8u);
    CHECK(_Alignof(NvnNativeBindVertexAttrib) == 8u);
    CHECK(_Alignof(NvnNativeBindProgram) == 8u);
    CHECK(_Alignof(NvnNativeReportCounter) == 8u);
    CHECK(_Alignof(NvnNativeResetCounter) == 8u);
    CHECK(_Alignof(NvnNativeBindTexture) == 8u);
    CHECK(_Alignof(NvnNativeBindBuffer) == 8u);
    CHECK(offsetof(NvnNativeBindStateRenderEnable, sync) % 8u == 0u);
    CHECK(offsetof(NvnNativeBindProgram, program) % 8u == 0u && offsetof(NvnNativeBindProgram, set_ns) % 8u == 0u);
    CHECK(offsetof(NvnNativeReportCounter, address) % 8u == 0u);
    CHECK(offsetof(NvnNativeBindTexture, texture) % 8u == 0u && offsetof(NvnNativeBindBuffer, buffer) % 8u == 0u);
}

static void test_update_uniform_limit(void) {
    CHECK(NVN_UPDATE_UNIFORM_PAYLOAD_MAX == 768u);
    CHECK(NVN_UPDATE_UNIFORM_DATA_WORDS == 186u);
    CHECK(NVN_UPDATE_UNIFORM_HEADER_BYTES == 24u);
    NvnOpList l = {0};
    uint8_t op[NVN_UPDATE_UNIFORM_PAYLOAD_MAX] = {0};
    const uint32_t fit = (uint32_t)sizeof(NvnOpUpdateUniform) + NVN_UPDATE_UNIFORM_DATA_WORDS * 4u;
    CHECK(fit == 768u);
    CHECK(nvn_oplist_append(&l, NVN_OP_UPDATE_UNIFORM, op, fit));
    CHECK(l.ops == 1 && l.used == sizeof(NvnOpHeader) + fit);
    CHECK(!nvn_oplist_append(&l, NVN_OP_UPDATE_UNIFORM, op, fit + 4u));
    nvn_oplist_free(&l);
}

static void test_bind_texture(void) {
    NvnOpList l = {0};
    NvnOpBindTexture bind = {2, 7, 0x100000004ull, 0};
    CHECK(nvn_oplist_append(&l, NVN_OP_BIND_TEXTURE, &bind, sizeof bind));
    CHECK(l.ops == 1);
    size_t pos = 0;
    NvnOpHeader h;
    const void* p;
    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_BIND_TEXTURE && h.bytes == sizeof bind);
    CHECK(((const NvnOpBindTexture*)p)->stage == 2 && ((const NvnOpBindTexture*)p)->slot == 7);
    CHECK(((const NvnOpBindTexture*)p)->handle == 0x100000004ull);
    nvn_oplist_free(&l);
}

static void test_bind_buffer(void) {
    NvnOpList l = {0};
    NvnOpBindBuffer bind = {NVN_BIND_STORAGE, 1, 9, 0, 0x400000000ull, 0x1234};
    CHECK(nvn_oplist_append(&l, NVN_OP_BIND_BUFFER, &bind, sizeof bind));
    CHECK(l.ops == 1);
    size_t pos = 0;
    NvnOpHeader h;
    const void* p;
    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_BIND_BUFFER && h.bytes == sizeof bind);
    const NvnOpBindBuffer* got = p;
    CHECK(got->kind == NVN_BIND_STORAGE && got->stage == 1 && got->slot == 9);
    CHECK(got->addr == 0x400000000ull && got->size == 0x1234);
    nvn_oplist_free(&l);
}

static void test_bind_state(void) {
    NvnOpList l = {0};
    NvnOpBindState bind = {NVN_STATE_MULTISAMPLE, 5, {5, 0x88888888u, 0x88888888u, 0x88888888u, 0x88888888u}};
    CHECK(nvn_oplist_append(&l, NVN_OP_BIND_STATE, &bind, sizeof bind));
    CHECK(l.ops == 1);
    size_t pos = 0;
    NvnOpHeader h;
    const void* p;
    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_BIND_STATE && h.bytes == 32u);
    const NvnOpBindState* got = p;
    CHECK(got->kind == NVN_STATE_MULTISAMPLE && got->words == 5);
    CHECK(got->w[0] == 5 && got->w[1] == 0x88888888u && got->w[4] == 0x88888888u);
    nvn_oplist_free(&l);
}

static void test_draw_path_ops(void) {
    CHECK(NVN_OP_DRAW > NVN_OP_BIND_STATE && NVN_OP_SET_RASTER < NVN_OP_COUNT);
    NvnOpList l = {0};
    NvnOpDraw draw = {NVN_DRAW_ELEMENTS_INSTANCED, 4, 1, 36, 0x400001000ull, 0, 7, 2, 3};
    NvnOpDispatch dispatch = {8, 4, 2, 0};
    NvnOpBindProgram program = {.program = 0x400002000ull, .stage_mask = 0x21u, .set_ns = 0x123456789abcdef0ull};
    NvnOpRaster raster = {NVN_RASTER_LINE_WIDTH, {0x40000000u, 0, 0}};
    CHECK(nvn_oplist_append(&l, NVN_OP_DRAW, &draw, sizeof draw));
    CHECK(nvn_oplist_append(&l, NVN_OP_DISPATCH, &dispatch, sizeof dispatch));
    CHECK(nvn_oplist_append(&l, NVN_OP_BIND_PROGRAM, &program, sizeof program));
    CHECK(nvn_oplist_append(&l, NVN_OP_SET_RASTER, &raster, sizeof raster));
    CHECK(l.ops == 4);

    size_t pos = 0;
    NvnOpHeader h;
    const void* p;
    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_DRAW && h.bytes == 40u);
    const NvnOpDraw* got_draw = p;
    CHECK(got_draw->kind == NVN_DRAW_ELEMENTS_INSTANCED && got_draw->mode == 4 && got_draw->type == 1);
    CHECK(got_draw->count == 36 && got_draw->address == 0x400001000ull);
    CHECK(got_draw->first == 0 && got_draw->base_vertex == 7);
    CHECK(got_draw->base_instance == 2 && got_draw->instances == 3);

    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_DISPATCH && h.bytes == 16u);
    const NvnOpDispatch* got_dispatch = p;
    CHECK(got_dispatch->x == 8 && got_dispatch->y == 4 && got_dispatch->z == 2 && got_dispatch->reserved == 0);

    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_BIND_PROGRAM && h.bytes == 744u);
    const NvnOpBindProgram* got_program = p;
    CHECK(got_program->program == 0x400002000ull && got_program->stage_mask == 0x21u);
    CHECK(got_program->set_ns == 0x123456789abcdef0ull);
    CHECK(got_program->program_mask == 0u && got_program->word_count == 0u && got_program->words[0] == 0u);

    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_SET_RASTER && h.bytes == 16u);
    const NvnOpRaster* got_raster = p;
    CHECK(got_raster->which == NVN_RASTER_LINE_WIDTH && got_raster->w[0] == 0x40000000u && got_raster->w[2] == 0);
    CHECK(!nvn_oplist_next(&l, &pos, &h, &p));
    nvn_oplist_free(&l);
}

static void test_vertex_state_and_depth_ops(void) {
    CHECK(NVN_OP_BIND_VERTEX_ATTRIB > NVN_OP_SET_RASTER && NVN_OP_SET_DEPTH_RANGE < NVN_OP_COUNT);
    NvnOpList l = {0};
    NvnOpBindVertexAttrib attrib;
    memset(&attrib, 0, sizeof attrib);
    attrib.count = 2;
    attrib.w[0] = 0x04400040u;
    attrib.w[1] = 0x00000025u;
    NvnOpBindVertexStream stream;
    memset(&stream, 0, sizeof stream);
    stream.count = 2;
    stream.stride[0] = 0x123u;
    stream.stride[1] = 0x456u;
    stream.divisor[1] = 3;
    NvnOpDepthRange depth = {5, 1, 0x3E800000u, 0x3F000000u};
    CHECK(nvn_oplist_append(&l, NVN_OP_BIND_VERTEX_ATTRIB, &attrib, sizeof attrib));
    CHECK(nvn_oplist_append(&l, NVN_OP_BIND_VERTEX_STREAM, &stream, sizeof stream));
    CHECK(nvn_oplist_append(&l, NVN_OP_SET_DEPTH_RANGE, &depth, sizeof depth));
    CHECK(l.ops == 3);

    size_t pos = 0;
    NvnOpHeader h;
    const void* p;
    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_BIND_VERTEX_ATTRIB && h.bytes == 72u);
    const NvnOpBindVertexAttrib* got_attrib = p;
    CHECK(got_attrib->count == 2 && got_attrib->w[0] == 0x04400040u && got_attrib->w[1] == 0x00000025u);
    CHECK(got_attrib->w[2] == 0);

    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_BIND_VERTEX_STREAM && h.bytes == 136u);
    const NvnOpBindVertexStream* got_stream = p;
    CHECK(got_stream->count == 2 && got_stream->stride[0] == 0x123u && got_stream->stride[1] == 0x456u);
    CHECK(got_stream->divisor[0] == 0 && got_stream->divisor[1] == 3 && got_stream->stride[2] == 0);

    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_SET_DEPTH_RANGE && h.bytes == 16u);
    const NvnOpDepthRange* got_depth = p;
    CHECK(got_depth->index == 5 && got_depth->depth_mode == 1);
    CHECK(got_depth->near_bits == 0x3E800000u && got_depth->far_bits == 0x3F000000u);
    CHECK(!nvn_oplist_next(&l, &pos, &h, &p));
    nvn_oplist_free(&l);
}

static void test_gpu_ops(void) {
    CHECK(NVN_OP_CLEAR_DEPTH_STENCIL > NVN_OP_SET_DEPTH_RANGE);
    CHECK(NVN_OP_BIND_IMAGE < NVN_OP_COUNT);
    NvnOpList l = {0};
    NvnOpClearDepthStencil ds = {0x3F800000u, 1u, 0x2Au, 0xFFu};
    NvnOpClearTexture clear;
    memset(&clear, 0, sizeof clear);
    clear.target.texture = 0x400001000ull;
    clear.target.generation = 3;
    clear.target.has_view = 1;
    clear.target.view.base_level = 2;
    clear.target.view.base_layer = 4;
    clear.kind = NVN_CLEAR_KIND_INT;
    clear.mask = 0xFu;
    for (uint32_t i = 0; i < 6; i++) clear.region[i] = 10u + i;
    for (uint32_t i = 0; i < 4; i++) clear.color[i] = 0x100u + i;
    NvnOpCopyTexture copy;
    memset(&copy, 0, sizeof copy);
    copy.dst.texture = 0x400002000ull;
    copy.dst.generation = 4;
    copy.dst.has_view = 1;
    copy.dst.view.base_level = 1;
    copy.src.texture = 0x400003000ull;
    copy.src.generation = 5;
    copy.flags = 0x15u;
    for (uint32_t i = 0; i < 6; i++) {
        copy.dst_region[i] = 20u + i;
        copy.src_region[i] = 30u + i;
    }
    NvnOpReportCounter report = {NVN_REPORT_TYPE_MAX, 0, 0x412bbbfe0ull};
    NvnOpBindImage images;
    memset(&images, 0, sizeof images);
    images.stage = 4;
    images.first = 7;
    images.count = 2;
    images.handle[0] = 0x100000001ull;
    images.handle[1] = 0x200000002ull;
    CHECK(nvn_oplist_append(&l, NVN_OP_CLEAR_DEPTH_STENCIL, &ds, sizeof ds));
    CHECK(nvn_oplist_append(&l, NVN_OP_CLEAR_TEXTURE, &clear, sizeof clear));
    CHECK(nvn_oplist_append(&l, NVN_OP_COPY_TEXTURE, &copy, sizeof copy));
    CHECK(nvn_oplist_append(&l, NVN_OP_REPORT_COUNTER, &report, sizeof report));
    CHECK(nvn_oplist_append(&l, NVN_OP_BIND_IMAGE, &images, sizeof images));
    CHECK(l.ops == 5);

    size_t pos = 0;
    NvnOpHeader h;
    const void* p;
    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_CLEAR_DEPTH_STENCIL && h.bytes == sizeof ds);
    const NvnOpClearDepthStencil* got_ds = p;
    CHECK(got_ds->depth_bits == 0x3F800000u && got_ds->depth_enable == 1u);
    CHECK(got_ds->stencil == 0x2Au && got_ds->stencil_mask == 0xFFu);

    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_CLEAR_TEXTURE && h.bytes == sizeof clear);
    const NvnOpClearTexture* got_clear = p;
    CHECK(got_clear->target.texture == 0x400001000ull && got_clear->target.generation == 3);
    CHECK(got_clear->target.has_view == 1 && got_clear->target.view.base_level == 2);
    CHECK(got_clear->target.view.base_layer == 4 && got_clear->kind == NVN_CLEAR_KIND_INT);
    CHECK(got_clear->mask == 0xFu && got_clear->region[5] == 15u && got_clear->color[3] == 0x103u);

    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_COPY_TEXTURE && h.bytes == sizeof copy);
    const NvnOpCopyTexture* got_copy = p;
    CHECK(got_copy->dst.texture == 0x400002000ull && got_copy->dst.generation == 4);
    CHECK(got_copy->src.texture == 0x400003000ull && got_copy->src.generation == 5);
    CHECK(got_copy->flags == 0x15u && got_copy->dst_region[5] == 25u && got_copy->src_region[5] == 35u);

    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_REPORT_COUNTER && h.bytes == sizeof report);
    const NvnOpReportCounter* got_report = p;
    CHECK(got_report->type == NVN_REPORT_TYPE_MAX && got_report->address == 0x412bbbfe0ull);

    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_BIND_IMAGE && h.bytes == sizeof images);
    const NvnOpBindImage* got_images = p;
    CHECK(got_images->stage == 4 && got_images->first == 7 && got_images->count == 2);
    CHECK(got_images->handle[0] == 0x100000001ull && got_images->handle[1] == 0x200000002ull);
    CHECK(got_images->handle[2] == 0);
    CHECK(!nvn_oplist_next(&l, &pos, &h, &p));
    nvn_oplist_free(&l);
}

static void test_u2_event_and_sync_ops(void) {
    CHECK(NVN_OP_SIGNAL_EVENT < NVN_OP_COUNT && NVN_OP_WAIT_SYNC < NVN_OP_COUNT);
    NvnOpList l = {0};
    NvnOpSignalEvent signal = {0x400001000ull, 9u, NVN_EVENT_SIGNAL_WRITE, 0x1234u, 1u};
    NvnOpWaitEvent wait = {0x400001000ull, 9u, NVN_EVENT_WAIT_EQUAL, 0x1234u, 0u};
    NvnOpReportValue value = {0xABCDEF01u, 0u, 0x400002000ull};
    NvnOpFenceSync fence = {0x400003000ull, 4u, NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0u};
    NvnOpWaitSync wait_sync = {0x400003000ull, 4u, 0u};
    CHECK(nvn_oplist_append(&l, NVN_OP_SIGNAL_EVENT, &signal, sizeof signal));
    CHECK(nvn_oplist_append(&l, NVN_OP_WAIT_EVENT, &wait, sizeof wait));
    CHECK(nvn_oplist_append(&l, NVN_OP_REPORT_VALUE, &value, sizeof value));
    CHECK(nvn_oplist_append(&l, NVN_OP_FENCE_SYNC, &fence, sizeof fence));
    CHECK(nvn_oplist_append(&l, NVN_OP_WAIT_SYNC, &wait_sync, sizeof wait_sync));
    CHECK(l.ops == 5);

    size_t pos = 0;
    NvnOpHeader h;
    const void* p;
    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_SIGNAL_EVENT && h.bytes == sizeof signal);
    const NvnOpSignalEvent* got_signal = p;
    CHECK(got_signal->event == 0x400001000ull && got_signal->generation == 9u && got_signal->mode == 0u);
    CHECK(got_signal->value == 0x1234u && got_signal->location == 1u);

    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_WAIT_EVENT && h.bytes == sizeof wait);
    const NvnOpWaitEvent* got_wait = p;
    CHECK(got_wait->event == 0x400001000ull && got_wait->generation == 9u && got_wait->mode == 0u);
    CHECK(got_wait->value == 0x1234u && got_wait->reserved == 0u);

    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_REPORT_VALUE && h.bytes == sizeof value);
    const NvnOpReportValue* got_value = p;
    CHECK(got_value->value == 0xABCDEF01u && got_value->address == 0x400002000ull);

    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_FENCE_SYNC && h.bytes == sizeof fence);
    const NvnOpFenceSync* got_fence = p;
    CHECK(got_fence->sync == 0x400003000ull && got_fence->generation == 4u && got_fence->condition == 0u);

    CHECK(nvn_oplist_next(&l, &pos, &h, &p) && h.code == NVN_OP_WAIT_SYNC && h.bytes == sizeof wait_sync);
    const NvnOpWaitSync* got_wait_sync = p;
    CHECK(got_wait_sync->sync == 0x400003000ull && got_wait_sync->generation == 4u && got_wait_sync->reserved == 0u);
    CHECK(!nvn_oplist_next(&l, &pos, &h, &p));
    nvn_oplist_free(&l);
}

static void test_growth(void) {
    NvnOpList l = {0};
    for (uint32_t i = 0; i < 5000; i++) {
        NvnOpBarrier b = {i, 0};
        CHECK(nvn_oplist_append(&l, NVN_OP_BARRIER, &b, sizeof b));
    }
    size_t pos = 0;
    NvnOpHeader h;
    const void* p;
    for (uint32_t i = 0; i < 5000; i++) {
        CHECK(nvn_oplist_next(&l, &pos, &h, &p) && ((const NvnOpBarrier*)p)->bits == i);
    }
    CHECK(!nvn_oplist_next(&l, &pos, &h, &p));
    nvn_oplist_free(&l);
}

static uint64_t publish_call(NvnListStore* s, const uint64_t* targets, unsigned count) {
    NvnOpList l = {0};
    for (unsigned i = 0; i < count; i++) {
        NvnOpCall call = {targets[i]};
        CHECK(nvn_list_ref(s, targets[i]));
        CHECK(nvn_oplist_append(&l, NVN_OP_CALL, &call, sizeof call));
    }
    uint64_t handle = nvn_list_publish(s, &l);
    CHECK(handle);
    return handle;
}

static void test_handles(void) {
    NvnListStore s = {0};
    NvnOpList l = {0};
    NvnOpBarrier b = {1, 0};
    CHECK(nvn_oplist_append(&l, NVN_OP_BARRIER, &b, sizeof b));
    uint64_t h = nvn_list_publish(&s, &l);
    CHECK(h && !(h & 1) && (h >> 32) && !l.data); /* never 0, bit 0 clear, a generation, the list moved */
    const NvnOpList* found = nvn_list_find(&s, h);
    CHECK(found && found->ops == 1);
    CHECK(!nvn_list_find(&s, 0) && !nvn_list_find(&s, h | 1) && !nvn_list_find(&s, h & 0xFFFFFFFFull));
    CHECK(!nvn_list_find(&s, h + 2) && !nvn_list_find(&s, (h & 0xFFFFFFFFull) | (5ull << 32)));
    CHECK(!nvn_list_find(&s, 0xFFFFFFFE00000000ull | (h & 0xFFFFFFFFull)));
    CHECK(nvn_list_live(&s) == 1);

    CHECK(nvn_list_ref(&s, h));
    nvn_list_unref(&s, h);
    CHECK(nvn_list_find(&s, h)); /* one reference left */
    nvn_list_unref(&s, h);
    CHECK(!nvn_list_find(&s, h) && !nvn_list_ref(&s, h) && nvn_list_live(&s) == 0);
    nvn_list_unref(&s, h); /* a dead handle is ignored */

    /* the slot is used again with a new generation: the old handle stays dead */
    NvnOpList l2 = {0};
    CHECK(nvn_oplist_append(&l2, NVN_OP_BARRIER, &b, sizeof b));
    uint64_t h2 = nvn_list_publish(&s, &l2);
    CHECK(h2 && (h2 & 0xFFFFFFFFull) == (h & 0xFFFFFFFFull) && h2 != h);
    CHECK(!nvn_list_find(&s, h) && nvn_list_find(&s, h2));
    nvn_list_store_free(&s);
}

/* the store grows while a replay holds a list pointer: the pointer must stay valid (the GPU thread reads it) */
static void test_find_pointer_stable(void) {
    NvnListStore s = {0};
    NvnOpBarrier b = {1, 0};
    NvnOpList first = {0};
    CHECK(nvn_oplist_append(&first, NVN_OP_BARRIER, &b, sizeof b));
    uint64_t h = nvn_list_publish(&s, &first);
    const NvnOpList* held = nvn_list_find(&s, h);
    CHECK(held && held->ops == 1);
    for (uint32_t i = 0; i < 300; i++) { /* several growths of the slot array */
        NvnOpList l = {0};
        CHECK(nvn_oplist_append(&l, NVN_OP_BARRIER, &b, sizeof b));
        CHECK(nvn_list_publish(&s, &l));
    }
    CHECK(nvn_list_find(&s, h) == held && held->ops == 1);
    nvn_list_store_free(&s);
}

static void test_call_release(void) {
    NvnListStore s = {0};
    NvnOpList la = {0};
    NvnOpBarrier b = {7, 0};
    CHECK(nvn_oplist_append(&la, NVN_OP_BARRIER, &b, sizeof b));
    uint64_t a = nvn_list_publish(&s, &la);
    uint64_t twice[2] = {a, a};
    uint64_t c = publish_call(&s, twice, 2); /* c names a two times */
    CHECK(nvn_list_live(&s) == 2);
    nvn_list_unref(&s, a); /* the owner's reference goes: c still holds two */
    CHECK(nvn_list_find(&s, a) && nvn_list_live(&s) == 2);
    nvn_list_unref(&s, c); /* c goes and gives both references of a back */
    CHECK(!nvn_list_find(&s, a) && !nvn_list_find(&s, c) && nvn_list_live(&s) == 0 && !s.leaked);
    nvn_list_store_free(&s);
}

static void test_deep_chain(void) {
    enum { DEPTH = 20000 };
    NvnListStore s = {0};
    NvnOpList l0 = {0};
    CHECK(nvn_oplist_append(&l0, NVN_OP_BARRIER, NULL, 0));
    uint64_t top = nvn_list_publish(&s, &l0);
    for (int i = 0; i < DEPTH; i++) {
        uint64_t next = publish_call(&s, &top, 1);
        nvn_list_unref(&s, top); /* the new list holds the old one now */
        top = next;
    }
    CHECK(nvn_list_live(&s) == DEPTH + 1);
    nvn_list_unref(&s, top); /* the whole chain goes without a recursion */
    CHECK(nvn_list_live(&s) == 0 && !s.leaked);
    nvn_list_store_free(&s);
}

static void test_many_lists(void) {
    enum { N = 1000 };
    NvnListStore s = {0};
    static uint64_t handles[N];
    for (int i = 0; i < N; i++) {
        NvnOpList l = {0};
        NvnOpBarrier b = {(uint32_t)i, 0};
        CHECK(nvn_oplist_append(&l, NVN_OP_BARRIER, &b, sizeof b));
        handles[i] = nvn_list_publish(&s, &l);
        CHECK(handles[i]);
    }
    for (int i = 0; i < N; i++) {
        const NvnOpList* l = nvn_list_find(&s, handles[i]);
        size_t pos = 0;
        NvnOpHeader h;
        const void* p;
        CHECK(l && nvn_oplist_next(l, &pos, &h, &p) && ((const NvnOpBarrier*)p)->bits == (uint32_t)i);
    }
    for (int i = 0; i < N; i += 2) nvn_list_unref(&s, handles[i]);
    CHECK(nvn_list_live(&s) == N / 2);
    nvn_list_store_free(&s);
}

static void test_oplist_copy(void) {
    NvnListStore s = {0};
    NvnOpList inner = {0}, src = {0}, dst = {0};
    NvnOpBarrier barrier = {7u, 0};
    NvnOpClearColor color = {1u, 3u, {1u, 2u, 3u, 4u}};
    CHECK(nvn_oplist_append(&inner, NVN_OP_BARRIER, &barrier, sizeof barrier));
    uint64_t inner_handle = nvn_list_publish(&s, &inner);
    CHECK(inner_handle && nvn_list_live(&s) == 1);
    CHECK(nvn_oplist_append(&src, NVN_OP_CLEAR_COLOR, &color, sizeof color));
    CHECK(nvn_list_ref(&s, inner_handle)); /* as CallCommands does for the CALL it records */
    NvnOpCall call = {inner_handle};
    CHECK(nvn_oplist_append(&src, NVN_OP_CALL, &call, sizeof call));
    CHECK(nvn_oplist_append(&src, NVN_OP_BARRIER, &barrier, sizeof barrier));
    uint64_t src_handle = nvn_list_publish(&s, &src);
    CHECK(src_handle);

    uint64_t failed = 1;
    CHECK(nvn_oplist_copy(&dst, nvn_list_find(&s, src_handle), &s, &failed) && !failed);
    size_t pa = 0, pb = 0;
    NvnOpHeader ha, hb;
    const void* x;
    const void* y;
    uint32_t ops = 0;
    for (;;) {
        int a = nvn_oplist_next(nvn_list_find(&s, src_handle), &pa, &ha, &x);
        int b = nvn_oplist_next(&dst, &pb, &hb, &y);
        CHECK(a == b);
        if (!a) break;
        CHECK(ha.code == hb.code && ha.bytes == hb.bytes && !memcmp(x, y, ha.bytes));
        ops++;
    }
    CHECK(ops == 3);

    /* The copied CALL holds its own reference, so the source can go. */
    nvn_list_unref(&s, src_handle);
    CHECK(nvn_list_find(&s, inner_handle) != NULL && nvn_list_live(&s) == 1);
    uint64_t dst_handle = nvn_list_publish(&s, &dst);
    nvn_list_unref(&s, inner_handle); /* the owner's reference of the inner list */
    CHECK(nvn_list_find(&s, inner_handle) != NULL);
    nvn_list_unref(&s, dst_handle);
    CHECK(!nvn_list_find(&s, inner_handle) && nvn_list_live(&s) == 0 && !s.leaked);
    nvn_list_store_free(&s);
}

static void test_oplist_copy_atomic_rollback(void) {
    NvnListStore store = {0};
    NvnOpList child = {0}, src = {0};
    const int saved = g_nvn_asagiri_native, marks = g_nvn_oplist_marks;
    g_nvn_asagiri_native = g_nvn_oplist_marks = 1;
    NvnOpCall live = {nvn_list_publish(&store, &child)}, dead = {0x1234};
    NvnOpBindTexture bind = {0};
    NvnNativeBindTexture side = {{NVN_NATIVE_VERSION, sizeof side}, 42, 1, 1};
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(nvn_oplist_append(&src, NVN_OP_BIND_TEXTURE, &bind, sizeof bind));
        CHECK(nvn_oplist_side_append(&src, NVN_OP_BIND_TEXTURE, src.ops - 1, &side, sizeof side));
        CHECK(nvn_oplist_append(&src, NVN_OP_SET_TEXTURE_POOL, &(NvnOpPool){.pool = 42}, sizeof(NvnOpPool)));
        CHECK(nvn_oplist_append(&src, NVN_OP_CALL, i ? &dead : &live, sizeof live));
    }
    src.side_state = NVN_SIDE_VALID;
    for (int had_side = 0; had_side <= 1; ++had_side) {
        NvnOpList dst = {0};
        CHECK(nvn_oplist_append(&dst, NVN_OP_BIND_TEXTURE, &bind, sizeof bind));
        if (had_side) CHECK(nvn_oplist_side_append(&dst, NVN_OP_BIND_TEXTURE, 0, &side, sizeof side));
        const size_t used = dst.used;
        const uint32_t bytes = had_side ? dst.side->bytes : 0;
        uint64_t failed = 0;
        CHECK(!nvn_oplist_copy(&dst, &src, &store, &failed) && failed == dead.handle);
        CHECK(dst.used == used && dst.ops == 1 && !dst.nmarks && !dst.marks_lost);
        CHECK(!dst.has_call && !dst.has_texture_pool);
        CHECK(!dst.last_texture_pool.pool);
        CHECK((uint32_t)nvn_list_slot_state(&store, store.slot[0]) == 1);
        if (had_side) {
            CHECK(nvn_side_valid(dst.side) && dst.side->bytes == bytes && dst.side->records == 1);
            CHECK(dst.side->last_ordinal == 0);
        } else CHECK(!dst.side);
        nvn_oplist_free(&dst);
    }
    nvn_oplist_free(&src);
    nvn_list_unref(&store, live.handle);
    nvn_list_store_free(&store);
    g_nvn_asagiri_native = saved;
    g_nvn_oplist_marks = marks;
}

static void test_oplist_copy_side_ordinals(void) {
    NvnOpList src = {0}, dst = {0};
    NvnListStore store = {0};
    NvnOpBindTexture tex0 = {3, 11, 0x110000147ull, 0};
    NvnOpBindBuffer buf1 = {NVN_BIND_UNIFORM, 2, 5, 0, 0x400000000ull, 32};
    NvnOpBindTexture tex2 = {1, 4, 0x220000033ull, 1};
    NvnOpBarrier barrier = {0x1u, 0u};
    NvnNativeBindTexture native_tex0 = {
        {NVN_NATIVE_VERSION, (uint32_t)sizeof native_tex0}, 0x1111222233334444ull, 7u, 1u};
    NvnNativeBindBuffer native_buf1 = {
        {NVN_NATIVE_VERSION, (uint32_t)sizeof native_buf1}, 0x5555666677778888ull, 8u, 1u};
    NvnNativeBindTexture native_tex2 = {
        {NVN_NATIVE_VERSION, (uint32_t)sizeof native_tex2}, 0x9999aaaabbbbccccull, 9u, 1u};
    const int saved_native = g_nvn_asagiri_native;
    g_nvn_asagiri_native = 1;
    CHECK(nvn_oplist_append(&src, NVN_OP_BIND_TEXTURE, &tex0, sizeof tex0)); /* ordinal 0 */
    CHECK(nvn_oplist_append(&src, NVN_OP_BIND_BUFFER, &buf1, sizeof buf1));   /* ordinal 1 */
    CHECK(nvn_oplist_append(&src, NVN_OP_BARRIER, &barrier, sizeof barrier)); /* ordinal 2, no side record */
    CHECK(nvn_oplist_append(&src, NVN_OP_BIND_TEXTURE, &tex2, sizeof tex2));  /* ordinal 3 */
    CHECK(nvn_oplist_side_append(&src, NVN_OP_BIND_TEXTURE, 0u, &native_tex0, sizeof native_tex0));
    CHECK(nvn_oplist_side_append(&src, NVN_OP_BIND_BUFFER, 1u, &native_buf1, sizeof native_buf1));
    CHECK(nvn_oplist_side_append(&src, NVN_OP_BIND_TEXTURE, 3u, &native_tex2, sizeof native_tex2));
    CHECK(src.ops == 4u && src.side && src.side->records == 3u);
    CHECK(nvn_oplist_append(&dst, NVN_OP_BARRIER, &barrier, sizeof barrier)); /* ordinal 0 */
    CHECK(nvn_oplist_append(&dst, NVN_OP_BARRIER, &barrier, sizeof barrier)); /* ordinal 1 */
    CHECK(dst.ops == 2u);

    uint64_t failed = 1;
    CHECK(nvn_oplist_copy(&dst, &src, &store, &failed) && failed == 0);
    CHECK(dst.ops == 6u && dst.side && dst.side->records == 3u && nvn_side_valid(dst.side));
    const void* block = NULL;
    uint32_t block_bytes = 0;
    CHECK(!nvn_side_find(dst.side, 0u, &block, &block_bytes));
    CHECK(!nvn_side_find(dst.side, 1u, &block, &block_bytes));
    CHECK(nvn_side_find(dst.side, 2u, &block, &block_bytes) && block_bytes == sizeof native_tex0 &&
          !memcmp(block, &native_tex0, sizeof native_tex0));
    CHECK(nvn_side_find(dst.side, 3u, &block, &block_bytes) && block_bytes == sizeof native_buf1 &&
          !memcmp(block, &native_buf1, sizeof native_buf1));
    CHECK(!nvn_side_find(dst.side, 4u, &block, &block_bytes));
    CHECK(nvn_side_find(dst.side, 5u, &block, &block_bytes) && block_bytes == sizeof native_tex2 &&
          !memcmp(block, &native_tex2, sizeof native_tex2));
    CHECK(!nvn_side_find(dst.side, 6u, &block, &block_bytes));

    nvn_oplist_free(&src);
    nvn_oplist_free(&dst);
    nvn_list_store_free(&store);
    g_nvn_asagiri_native = saved_native;
}

typedef struct {
    int is_call;
    NvnOpPool pool;
    uint64_t handle;
} WalkEvent;

typedef struct {
    WalkEvent event[8];
    uint32_t count;
} WalkLog;

static void walk_on_pool(void* ctx, const NvnOpPool* op) {
    WalkLog* log = ctx;
    if (log->count < 8) {
        log->event[log->count].is_call = 0;
        log->event[log->count].pool = *op;
        log->event[log->count].handle = 0;
    }
    log->count++;
}

static void walk_on_call(void* ctx, uint64_t handle) {
    WalkLog* log = ctx;
    if (log->count < 8) {
        log->event[log->count].is_call = 1;
        log->event[log->count].pool = (NvnOpPool){0, 0, 0};
        log->event[log->count].handle = handle;
    }
    log->count++;
}

static void test_walk_pool_calls(void) {
    NvnOpList l = {0};
    NvnOpBarrier dummy = {0x77u, 0};
    NvnOpPool p1 = {0x1111222233334444ull, 7u, 0};
    NvnOpCall c1 = {0x5555666677778888ull};
    NvnOpPool p2 = {0x9999aaaabbbbccccull, 9u, 0};
    CHECK(nvn_oplist_append(&l, NVN_OP_BARRIER, &dummy, sizeof dummy));
    CHECK(nvn_oplist_append(&l, NVN_OP_SET_TEXTURE_POOL, &p1, sizeof p1));
    CHECK(nvn_oplist_append(&l, NVN_OP_CALL, &c1, sizeof c1));
    CHECK(nvn_oplist_append(&l, NVN_OP_SET_TEXTURE_POOL, &p2, sizeof p2));
    CHECK(l.ops == 4);

    WalkLog log;
    memset(&log, 0, sizeof log);
    CHECK(nvn_oplist_walk_pool_calls(&l, 0, walk_on_pool, walk_on_call, &log) == 1);
    CHECK(log.count == 3);
    CHECK(!log.event[0].is_call && log.event[0].pool.pool == p1.pool && log.event[0].pool.generation == 7u);
    CHECK(log.event[1].is_call && log.event[1].handle == c1.handle);
    CHECK(!log.event[2].is_call && log.event[2].pool.pool == p2.pool && log.event[2].pool.generation == 9u);

    memset(&log, 0, sizeof log); /* from op index 2: the call and the pool after it */
    CHECK(nvn_oplist_walk_pool_calls(&l, 2, walk_on_pool, walk_on_call, &log) == 1);
    CHECK(log.count == 2);
    CHECK(log.event[0].is_call && log.event[0].handle == c1.handle);
    CHECK(!log.event[1].is_call && log.event[1].pool.pool == p2.pool && log.event[1].pool.generation == 9u);

    memset(&log, 0, sizeof log); /* from ops: the end, no event */
    CHECK(nvn_oplist_walk_pool_calls(&l, l.ops, walk_on_pool, walk_on_call, &log) == 1);
    CHECK(log.count == 0);

    memset(&log, 0, sizeof log); /* a NULL list is refused */
    CHECK(nvn_oplist_walk_pool_calls(NULL, 0, walk_on_pool, walk_on_call, &log) == 0);
    CHECK(log.count == 0);

    memset(&log, 0, sizeof log); /* from beyond ops is refused */
    CHECK(nvn_oplist_walk_pool_calls(&l, l.ops + 1u, walk_on_pool, walk_on_call, &log) == 0);
    CHECK(log.count == 0);

    memset(&log, 0, sizeof log); /* an empty list has no event */
    NvnOpList empty = {0};
    CHECK(nvn_oplist_walk_pool_calls(&empty, 0, walk_on_pool, walk_on_call, &log) == 1);
    CHECK(log.count == 0);
    CHECK(nvn_oplist_walk_pool_calls(&l, 0, NULL, NULL, &log) == 1 && log.count == 0); /* NULL callbacks are skipped */
    CHECK(nvn_oplist_walk_pool_calls(&l, 0, walk_on_pool, NULL, &log) == 1);
    CHECK(log.count == 2 && !log.event[0].is_call && log.event[0].pool.pool == p1.pool);
    CHECK(!log.event[1].is_call && log.event[1].pool.pool == p2.pool);
    nvn_oplist_free(&l);

    /* an op whose payload size is not its struct size is skipped, with no read past it */
    NvnOpList shortlist = {0};
    uint8_t over[16] = {0};
    CHECK(nvn_oplist_append(&shortlist, NVN_OP_SET_TEXTURE_POOL, &p1, 8u)); /* shorter than NvnOpPool */
    CHECK(nvn_oplist_append(&shortlist, NVN_OP_CALL, NULL, 0));            /* shorter than NvnOpCall */
    CHECK(nvn_oplist_append(&shortlist, NVN_OP_CALL, over, sizeof over));  /* longer than NvnOpCall */
    CHECK(nvn_oplist_append(&shortlist, NVN_OP_SET_TEXTURE_POOL, &p2, sizeof p2));
    memset(&log, 0, sizeof log);
    CHECK(nvn_oplist_walk_pool_calls(&shortlist, 0, walk_on_pool, walk_on_call, &log) == 1);
    CHECK(log.count == 1 && !log.event[0].is_call && log.event[0].pool.pool == p2.pool);
    nvn_oplist_free(&shortlist);
}

static void test_walk_pool_calls_bytes(void) {
    NvnOpList l = {0};
    NvnOpBarrier dummy = {0x77u, 0};
    NvnOpPool p1 = {0x1111222233334444ull, 7u, 0};
    NvnOpCall c1 = {0x5555666677778888ull};
    NvnOpPool p2 = {0x9999aaaabbbbccccull, 9u, 0};
    CHECK(nvn_oplist_append(&l, NVN_OP_BARRIER, &dummy, sizeof dummy));
    CHECK(nvn_oplist_append(&l, NVN_OP_SET_TEXTURE_POOL, &p1, sizeof p1));
    const size_t mid = l.used;
    CHECK(nvn_oplist_append(&l, NVN_OP_CALL, &c1, sizeof c1));
    CHECK(nvn_oplist_append(&l, NVN_OP_SET_TEXTURE_POOL, &p2, sizeof p2));

    WalkLog log;
    memset(&log, 0, sizeof log);
    CHECK(nvn_oplist_walk_pool_calls_bytes(&l, mid, walk_on_pool, walk_on_call, &log) == 1);
    CHECK(log.count == 2);
    CHECK(log.event[0].is_call && log.event[0].handle == c1.handle);
    CHECK(!log.event[1].is_call && log.event[1].pool.pool == p2.pool && log.event[1].pool.generation == 9u);

    memset(&log, 0, sizeof log);
    CHECK(nvn_oplist_walk_pool_calls_bytes(&l, 0, walk_on_pool, walk_on_call, &log) == 1);
    CHECK(log.count == 3);
    CHECK(!log.event[0].is_call && log.event[0].pool.pool == p1.pool);
    CHECK(log.event[1].is_call && log.event[1].handle == c1.handle);
    CHECK(!log.event[2].is_call && log.event[2].pool.pool == p2.pool);

    memset(&log, 0, sizeof log);
    CHECK(nvn_oplist_walk_pool_calls_bytes(&l, l.used, walk_on_pool, walk_on_call, &log) == 1 && log.count == 0);
    CHECK(nvn_oplist_walk_pool_calls_bytes(&l, l.used + 1u, walk_on_pool, walk_on_call, &log) == 0 && log.count == 0);
    CHECK(nvn_oplist_walk_pool_calls_bytes(NULL, 0, walk_on_pool, walk_on_call, &log) == 0 && log.count == 0);
    CHECK(nvn_oplist_walk_pool_calls_bytes(&l, l.used - 1u, walk_on_pool, walk_on_call, &log) == 0);
    CHECK(nvn_oplist_walk_pool_calls_bytes(&l, l.used - 1u, NULL, NULL, &log) == 0); /* truncated op: NULL callbacks still validate */
    CHECK(nvn_oplist_walk_pool_calls_bytes(&l, mid, NULL, NULL, &log) == 1 && log.count == 0);
    CHECK(nvn_oplist_walk_pool_calls_bytes(&l, mid, walk_on_pool, NULL, &log) == 1);
    CHECK(log.count == 1 && !log.event[0].is_call && log.event[0].pool.pool == p2.pool);
    nvn_oplist_free(&l);
}

static void test_walk_pool_calls_after_failed_copy(void) {
    NvnListStore s = {0};
    NvnOpList dst = {0}, src_bad = {0}, src_ok = {0};
    NvnOpBarrier b = {0x55u, 0};
    NvnOpPool p1 = {0x1001ull, 1u, 0}, p2 = {0x1002ull, 2u, 0}, p3 = {0x1003ull, 3u, 0};
    NvnOpCall dead = {0x1234ull};
    CHECK(nvn_oplist_append(&dst, NVN_OP_BARRIER, &b, sizeof b));
    CHECK(nvn_oplist_append(&src_bad, NVN_OP_SET_TEXTURE_POOL, &p1, sizeof p1));
    CHECK(nvn_oplist_append(&src_bad, NVN_OP_CALL, &dead, sizeof dead));
    CHECK(nvn_oplist_append(&src_bad, NVN_OP_SET_TEXTURE_POOL, &p2, sizeof p2));
    CHECK(nvn_oplist_append(&src_ok, NVN_OP_SET_TEXTURE_POOL, &p3, sizeof p3));

    const size_t base = dst.used;
    uint64_t failed = 0;
    CHECK(!nvn_oplist_copy(&dst, &src_bad, &s, &failed) && failed == dead.handle);
    CHECK(dst.ops == 2u); /* the prefix before the dead CALL stays */

    WalkLog log;
    memset(&log, 0, sizeof log);
    CHECK(nvn_oplist_walk_pool_calls_bytes(&dst, base, walk_on_pool, walk_on_call, &log) == 1);
    CHECK(log.count == 1 && !log.event[0].is_call && log.event[0].pool.pool == p1.pool);

    const size_t base2 = dst.used;
    failed = 0;
    CHECK(nvn_oplist_copy(&dst, &src_ok, &s, &failed) && failed == 0);
    memset(&log, 0, sizeof log);
    CHECK(nvn_oplist_walk_pool_calls_bytes(&dst, base2, walk_on_pool, walk_on_call, &log) == 1);
    CHECK(log.count == 1 && !log.event[0].is_call && log.event[0].pool.pool == p3.pool);

    memset(&log, 0, sizeof log);
    CHECK(nvn_oplist_walk_pool_calls_bytes(&dst, 0, walk_on_pool, walk_on_call, &log) == 1);
    CHECK(log.count == 2 && log.event[0].pool.pool == p1.pool && log.event[1].pool.pool == p3.pool);
    nvn_oplist_free(&dst);
    nvn_oplist_free(&src_bad);
    nvn_oplist_free(&src_ok);
    nvn_list_store_free(&s);
}

static void test_pool_tracker(void) {
    NvnListStore s = {0};
    NvnOpList l0 = {0};
    NvnOpBarrier barrier = {0u, 0};
    NvnOpPool p0 = {0x1111222233334444ull, 3u, 0};
    CHECK(nvn_oplist_append(&l0, NVN_OP_BARRIER, &barrier, sizeof barrier));
    CHECK(nvn_oplist_append(&l0, NVN_OP_SET_TEXTURE_POOL, &p0, sizeof p0));
    uint64_t prev = nvn_list_publish(&s, &l0);
    CHECK(prev);
    /* L1..L7 each hold 16 CALLs to the preceding list: the target graph stores 113 ops. */
    for (int level = 1; level <= 7; level++) {
        uint64_t calls[16];
        for (unsigned k = 0; k < 16u; k++) calls[k] = prev;
        uint64_t next = publish_call(&s, calls, 16u);
        nvn_list_unref(&s, prev);
        CHECK(next);
        prev = next;
    }
    NvnPoolTracker track;
    CHECK(nvn_oplist_pool_track_init(&track, &s, 1u));
    CHECK(nvn_oplist_pool_track_list(&track, nvn_list_find(&s, prev), 0) == 1);
    CHECK(track.seen == 1 && track.last.pool == p0.pool && track.last.generation == p0.generation);
    CHECK(track.pool_visits == 1u); /* each called list is summarized once per (list, depth) */
    nvn_oplist_pool_track_free(&track);
    nvn_list_store_free(&s);
    CHECK(nvn_list_live(&s) == 0u && !s.leaked);

    /* Collision regression: many distinct targets per level, each with its own pool.
       The open-addressing cache must bound pool visits to the number of unique
       (list, depth) pairs even when targets collide in the hash. */
    {
        NvnListStore c = {0};
        enum { COLLIDE_LEVELS = 4, COLLIDE_TARGETS = 8, COLLIDE_CALLS = 4 };
        uint64_t prev_level[COLLIDE_TARGETS];
        NvnOpPool pools[COLLIDE_TARGETS];
        for (unsigned k = 0; k < COLLIDE_TARGETS; k++) {
            NvnOpList leaf = {0};
            pools[k] = (NvnOpPool){0x1000ull + k, (uint32_t)k, 0};
            CHECK(nvn_oplist_append(&leaf, NVN_OP_SET_TEXTURE_POOL, &pools[k], sizeof pools[k]));
            prev_level[k] = nvn_list_publish(&c, &leaf);
            CHECK(prev_level[k]);
        }
        for (int level = 1; level <= COLLIDE_LEVELS; level++) {
            uint64_t next_level[COLLIDE_TARGETS];
            for (unsigned k = 0; k < COLLIDE_TARGETS; k++) {
                uint64_t calls[COLLIDE_CALLS];
                for (unsigned j = 0; j < COLLIDE_CALLS; j++)
                    calls[j] = prev_level[(k + j) % COLLIDE_TARGETS];
                next_level[k] = publish_call(&c, calls, COLLIDE_CALLS);
                CHECK(next_level[k]);
            }
            for (unsigned k = 0; k < COLLIDE_TARGETS; k++) nvn_list_unref(&c, prev_level[k]);
            memcpy(prev_level, next_level, sizeof prev_level);
        }
        NvnPoolTracker tr;
        CHECK(nvn_oplist_pool_track_init(&tr, &c, 1u));
        CHECK(nvn_oplist_pool_track_list(&tr, nvn_list_find(&c, prev_level[0]), 0) == 1);
        /* Each unique (list, depth) pair is walked at most once. The graph has
           COLLIDE_TARGETS leaves at depth COLLIDE_LEVELS+1 and COLLIDE_TARGETS
           nodes at each of depths 1..COLLIDE_LEVELS. */
        const uint64_t max_visits = (uint64_t)COLLIDE_TARGETS * (COLLIDE_LEVELS + 1u);
        CHECK(tr.pool_visits <= max_visits);
        CHECK(tr.seen == 1);
        nvn_oplist_pool_track_free(&tr);
        for (unsigned k = 0; k < COLLIDE_TARGETS; k++) nvn_list_unref(&c, prev_level[k]);
        nvn_list_store_free(&c);
        CHECK(nvn_list_live(&c) == 0u && !c.leaked);
    }

    /* Replay order, dead targets, the depth cap and the no-pool case. */
    NvnListStore t = {0};
    NvnOpList target = {0}, plain = {0};
    NvnOpPool p_target = {0xAAu, 5u, 0}, p_first = {0xBBu, 6u, 0}, p_last = {0xCCu, 7u, 0};
    CHECK(nvn_oplist_append(&target, NVN_OP_SET_TEXTURE_POOL, &p_target, sizeof p_target));
    uint64_t target_handle = nvn_list_publish(&t, &target);
    CHECK(nvn_oplist_append(&plain, NVN_OP_BARRIER, &barrier, sizeof barrier));
    uint64_t plain_handle = nvn_list_publish(&t, &plain);
    NvnOpCall call_target = {target_handle}, call_plain = {plain_handle}, call_dead = {0x9999ull};

    NvnOpList root = {0};
    CHECK(nvn_oplist_append(&root, NVN_OP_SET_TEXTURE_POOL, &p_first, sizeof p_first));
    CHECK(nvn_oplist_append(&root, NVN_OP_CALL, &call_target, sizeof call_target));
    const size_t after_call = root.used;
    CHECK(nvn_oplist_append(&root, NVN_OP_SET_TEXTURE_POOL, &p_last, sizeof p_last));
    CHECK(nvn_list_ref(&t, target_handle));
    nvn_oplist_pool_track_free(&track);
    CHECK(nvn_oplist_pool_track_init(&track, &t, 0u));
    CHECK(nvn_oplist_pool_track_list(&track, &root, 0) == 1);
    CHECK(track.seen == 1 && track.last.pool == p_last.pool);
    nvn_oplist_pool_track_free(&track);
    CHECK(nvn_oplist_pool_track_init(&track, &t, 0u));
    CHECK(nvn_oplist_pool_track_list(&track, &root, after_call) == 1);
    CHECK(track.seen == 1 && track.last.pool == p_last.pool);
    CHECK(nvn_list_find(&t, target_handle) && nvn_list_find(&t, plain_handle));

    NvnOpList order = {0};
    CHECK(nvn_oplist_append(&order, NVN_OP_SET_TEXTURE_POOL, &p_first, sizeof p_first));
    CHECK(nvn_oplist_append(&order, NVN_OP_CALL, &call_target, sizeof call_target));
    CHECK(nvn_list_ref(&t, target_handle));
    nvn_oplist_pool_track_free(&track);
    CHECK(nvn_oplist_pool_track_init(&track, &t, 0u));
    CHECK(nvn_oplist_pool_track_list(&track, &order, 0) == 1);
    CHECK(track.seen == 1 && track.last.pool == p_target.pool && track.last.generation == p_target.generation);
    nvn_oplist_pool_track_free(&track);
    CHECK(nvn_oplist_pool_track_init(&track, &t, NVN_CALL_DEPTH_MAX));
    CHECK(nvn_oplist_pool_track_list(&track, &order, 0) == 1);
    CHECK(track.seen == 1 && track.last.pool == p_first.pool); /* the depth cap skips the CALL */
    nvn_oplist_pool_track_free(&track);
    CHECK(nvn_oplist_pool_track_init(&track, &t, NVN_CALL_DEPTH_MAX - 1u));
    CHECK(nvn_oplist_pool_track_list(&track, &order, 0) == 1);
    CHECK(track.seen == 1 && track.last.pool == p_target.pool);

    NvnOpList dead = {0};
    CHECK(nvn_oplist_append(&dead, NVN_OP_SET_TEXTURE_POOL, &p_first, sizeof p_first));
    CHECK(nvn_oplist_append(&dead, NVN_OP_CALL, &call_dead, sizeof call_dead));
    nvn_oplist_pool_track_free(&track);
    CHECK(nvn_oplist_pool_track_init(&track, &t, 0u));
    CHECK(nvn_oplist_pool_track_list(&track, &dead, 0) == 1);
    CHECK(track.seen == 1 && track.last.pool == p_first.pool); /* a dead target changes nothing */

    NvnOpList none = {0};
    CHECK(nvn_oplist_append(&none, NVN_OP_CALL, &call_plain, sizeof call_plain));
    CHECK(nvn_list_ref(&t, plain_handle));
    nvn_oplist_pool_track_free(&track);
    CHECK(nvn_oplist_pool_track_init(&track, &t, 0u));
    CHECK(nvn_oplist_pool_track_list(&track, &none, 0) == 1);
    CHECK(track.seen == 0); /* no pool op keeps the cache unchanged */
    CHECK(!nvn_oplist_pool_track_init(NULL, &t, 0u));
    CHECK(!nvn_oplist_pool_track_init(&track, NULL, 0u));
    CHECK(!nvn_oplist_pool_track_list(NULL, &none, 0));
    CHECK(!nvn_oplist_pool_track_list(&track, NULL, 0));
    CHECK(!nvn_oplist_pool_track_list(&track, &none, none.used + 1u)); /* from beyond used */
    nvn_oplist_pool_track_free(&track);

    nvn_list_unref(&t, target_handle);
    nvn_list_unref(&t, target_handle);
    nvn_list_unref(&t, plain_handle);
    nvn_oplist_free(&root);
    nvn_oplist_free(&order);
    nvn_oplist_free(&dead);
    nvn_oplist_free(&none);
    nvn_list_store_free(&t);
}

static void test_pool_track_preserves_native_epoch(void) {
    CHECK(sizeof(NvnOpPool) == 16u); /* layout check after the reserved -> native_epoch rename */
    NvnListStore s = {0};
    NvnOpBarrier barrier = {0u, 0};

    /* Direct SET_TEXTURE_POOL: pool, legacy generation and native_epoch survive. */
    NvnOpList direct_list = {0};
    NvnOpPool direct = {0x1111222233334444ull, 3u, 0x101u};
    CHECK(nvn_oplist_append(&direct_list, NVN_OP_BARRIER, &barrier, sizeof barrier));
    CHECK(nvn_oplist_append(&direct_list, NVN_OP_SET_TEXTURE_POOL, &direct, sizeof direct));
    uint64_t direct_handle = nvn_list_publish(&s, &direct_list);
    CHECK(direct_handle);
    NvnPoolTracker track;
    CHECK(nvn_oplist_pool_track_init(&track, &s, 0u));
    CHECK(nvn_oplist_pool_track_list(&track, nvn_list_find(&s, direct_handle), 0) == 1);
    CHECK(track.seen == 1);
    CHECK(track.last.pool == 0x1111222233334444ull && track.last.generation == 3u &&
          track.last.native_epoch == 0x101u);
    nvn_oplist_pool_track_free(&track);

    /* CALL and cached CALL: the target pool summary keeps native_epoch. */
    NvnOpPool target = {0xAAu, 5u, 0x105u};
    NvnOpList target_list = {0};
    CHECK(nvn_oplist_append(&target_list, NVN_OP_SET_TEXTURE_POOL, &target, sizeof target));
    uint64_t target_handle = nvn_list_publish(&s, &target_list);
    CHECK(target_handle);
    uint64_t target_calls[1] = {target_handle};
    uint64_t call_handle = publish_call(&s, target_calls, 1u);
    CHECK(call_handle);
    CHECK(nvn_oplist_pool_track_init(&track, &s, 0u));
    CHECK(nvn_oplist_pool_track_list(&track, nvn_list_find(&s, call_handle), 0) == 1);
    CHECK(track.seen == 1 && track.pool_visits == 1u);
    CHECK(track.last.pool == 0xAAu && track.last.generation == 5u && track.last.native_epoch == 0x105u);
    CHECK(nvn_oplist_pool_track_list(&track, nvn_list_find(&s, call_handle), 0) == 1); /* cached CALL */
    CHECK(track.seen == 1 && track.pool_visits == 1u);
    CHECK(track.last.pool == 0xAAu && track.last.generation == 5u && track.last.native_epoch == 0x105u);
    nvn_oplist_pool_track_free(&track);

    /* Last event wins in replay order: a direct pool after a CALL replaces all three fields. */
    NvnOpPool first = {0xBBu, 6u, 0x106u};
    NvnOpPool last = {0xCCu, 7u, 0x107u};
    NvnOpList root = {0};
    NvnOpCall call = {target_handle};
    CHECK(nvn_oplist_append(&root, NVN_OP_SET_TEXTURE_POOL, &first, sizeof first));
    CHECK(nvn_list_ref(&s, target_handle));
    CHECK(nvn_oplist_append(&root, NVN_OP_CALL, &call, sizeof call));
    CHECK(nvn_oplist_append(&root, NVN_OP_SET_TEXTURE_POOL, &last, sizeof last));
    CHECK(nvn_oplist_pool_track_init(&track, &s, 0u));
    CHECK(nvn_oplist_pool_track_list(&track, &root, 0) == 1);
    CHECK(track.seen == 1);
    CHECK(track.last.pool == last.pool && track.last.generation == 7u && track.last.native_epoch == 0x107u);
    nvn_oplist_pool_track_free(&track);

    /* A zero native_epoch is kept as zero and wins over an earlier non-zero value. */
    NvnOpPool zero = {0xDDu, 8u, 0u};
    NvnOpList zero_root = {0};
    CHECK(nvn_oplist_append(&zero_root, NVN_OP_SET_TEXTURE_POOL, &first, sizeof first));
    CHECK(nvn_oplist_append(&zero_root, NVN_OP_SET_TEXTURE_POOL, &zero, sizeof zero));
    CHECK(nvn_oplist_pool_track_init(&track, &s, 0u));
    CHECK(nvn_oplist_pool_track_list(&track, &zero_root, 0) == 1);
    CHECK(track.seen == 1);
    CHECK(track.last.pool == zero.pool && track.last.generation == 8u && track.last.native_epoch == 0u);
    nvn_oplist_pool_track_free(&track);

    nvn_oplist_free(&root);
    nvn_oplist_free(&zero_root);
    nvn_list_unref(&s, call_handle);
    nvn_list_unref(&s, target_handle);
    nvn_list_unref(&s, target_handle); /* the root list held one reference to the target */
    nvn_list_unref(&s, direct_handle);
    CHECK(nvn_list_live(&s) == 0u && !s.leaked);
    nvn_list_store_free(&s);
}

typedef struct {
    uint32_t count;
    const char* what[8];
    uint64_t value[8];
} SerLog;

static void ser_log(void* ctx, const char* what, uint64_t value) {
    SerLog* log = ctx;
    if (log->count < 8) {
        log->what[log->count] = what;
        log->value[log->count] = value;
    }
    log->count++;
}

static NvnAsagiriEntryHeader ser_entry(const NvnAsagiriBuffer* out, size_t at) {
    NvnAsagiriEntryHeader header;
    memcpy(&header, out->data + at, sizeof header);
    return header;
}

static void test_asagiri_serialize_call(void) {
    NvnListStore s = {0};
    NvnOpList target = {0}, root = {0};
    NvnOpBarrier b1 = {1u, 0}, b2 = {2u, 0}, b3 = {3u, 0};
    CHECK(nvn_oplist_append(&target, NVN_OP_BARRIER, &b2, sizeof b2));
    uint64_t target_handle = nvn_list_publish(&s, &target);
    CHECK(target_handle);
    CHECK(nvn_list_ref(&s, target_handle));
    NvnOpCall call = {target_handle};
    CHECK(nvn_oplist_append(&root, NVN_OP_BARRIER, &b1, sizeof b1));
    CHECK(nvn_oplist_append(&root, NVN_OP_CALL, &call, sizeof call));
    CHECK(nvn_oplist_append(&root, NVN_OP_BARRIER, &b3, sizeof b3));

    NvnAsagiriBuffer out = {0};
    NvnAsagiriStats stats = {0};
    SerLog log = {0};
    NvnAsagiriSerializer ser = {&s, &stats, ser_log, &log};
    CHECK(nvn_asagiri_serialize_list(&out, &root, root.side, &ser) == 1);
    CHECK(out.ops == 3 && stats.dead_calls == 0 && stats.depth_skips == 0 && stats.malformed_sides == 0);
    CHECK(stats.bad_calls == 0 && log.count == 0);
    size_t at = 0;
    const uint32_t bits[3] = {1u, 2u, 3u};
    for (int i = 0; i < 3; i++) {
        NvnAsagiriEntryHeader h = ser_entry(&out, at);
        CHECK(h.code == NVN_OP_BARRIER && h.raw_bytes == sizeof(NvnOpBarrier) && h.native_bytes == 0);
        CHECK(h.bytes == h.raw_bytes);
        NvnOpBarrier got;
        memcpy(&got, out.data + at + sizeof h, sizeof got);
        CHECK(got.bits == bits[i]);
        at += sizeof h + h.bytes;
    }
    CHECK(at == out.used);
    nvn_asagiri_buffer_free(&out);
    CHECK(!out.data && !out.used && !out.cap && !out.ops);
    nvn_oplist_free(&root);
    nvn_list_store_free(&s);
}

static void test_asagiri_serialize_nested_chain(void) {
    NvnListStore s = {0};
    NvnOpBarrier b10 = {0x10u, 0}, b20 = {0x20u, 0}, b25 = {0x25u, 0}, b26 = {0x26u, 0};
    NvnOpBarrier b21 = {0x21u, 0}, b22 = {0x22u, 0}, b30 = {0x30u, 0}, b40 = {0x40u, 0};
    NvnOpList c = {0};
    CHECK(nvn_oplist_append(&c, NVN_OP_BARRIER, &b21, sizeof b21));
    CHECK(nvn_oplist_append(&c, NVN_OP_BARRIER, &b22, sizeof b22));
    uint64_t hc = nvn_list_publish(&s, &c);
    NvnOpList b = {0};
    NvnOpCall call_c = {hc};
    CHECK(nvn_oplist_append(&b, NVN_OP_BARRIER, &b25, sizeof b25));
    CHECK(nvn_list_ref(&s, hc));
    CHECK(nvn_oplist_append(&b, NVN_OP_CALL, &call_c, sizeof call_c));
    CHECK(nvn_oplist_append(&b, NVN_OP_BARRIER, &b26, sizeof b26));
    uint64_t hb = nvn_list_publish(&s, &b);
    NvnOpList a = {0};
    NvnOpCall call_b = {hb};
    CHECK(nvn_oplist_append(&a, NVN_OP_BARRIER, &b20, sizeof b20));
    CHECK(nvn_list_ref(&s, hb));
    CHECK(nvn_oplist_append(&a, NVN_OP_CALL, &call_b, sizeof call_b));
    CHECK(nvn_oplist_append(&a, NVN_OP_BARRIER, &b30, sizeof b30));
    uint64_t ha = nvn_list_publish(&s, &a);
    NvnOpList root = {0};
    NvnOpCall call_a = {ha};
    CHECK(nvn_oplist_append(&root, NVN_OP_BARRIER, &b10, sizeof b10));
    CHECK(nvn_list_ref(&s, ha));
    CHECK(nvn_oplist_append(&root, NVN_OP_CALL, &call_a, sizeof call_a));
    CHECK(nvn_oplist_append(&root, NVN_OP_BARRIER, &b40, sizeof b40));

    NvnAsagiriBuffer out = {0};
    NvnAsagiriStats stats = {0};
    SerLog log = {0};
    NvnAsagiriSerializer ser = {&s, &stats, ser_log, &log};
    CHECK(nvn_asagiri_serialize_list(&out, &root, root.side, &ser) == 1);
    const uint32_t expected[8] = {0x10u, 0x20u, 0x25u, 0x21u, 0x22u, 0x26u, 0x30u, 0x40u};
    CHECK(out.ops == 8 && stats.dead_calls == 0 && stats.depth_skips == 0 && stats.bad_calls == 0);
    CHECK(log.count == 0);
    size_t at = 0;
    for (int i = 0; i < 8; i++) {
        NvnAsagiriEntryHeader h = ser_entry(&out, at);
        CHECK(h.code == NVN_OP_BARRIER && h.raw_bytes == sizeof(NvnOpBarrier) && h.native_bytes == 0);
        NvnOpBarrier got;
        memcpy(&got, out.data + at + sizeof h, sizeof got);
        CHECK(got.bits == expected[i]);
        at += sizeof h + h.bytes;
    }
    CHECK(at == out.used);
    nvn_asagiri_buffer_free(&out);
    nvn_oplist_free(&root);
    nvn_list_store_free(&s);
}

static void test_asagiri_serialize_dead_call(void) {
    NvnListStore s = {0};
    NvnOpList root = {0};
    NvnOpBarrier b1 = {0x51u, 0}, b2 = {0x52u, 0};
    NvnOpCall dead = {0xDEADBEEFull};
    CHECK(nvn_oplist_append(&root, NVN_OP_BARRIER, &b1, sizeof b1));
    CHECK(nvn_oplist_append(&root, NVN_OP_CALL, &dead, sizeof dead));
    CHECK(nvn_oplist_append(&root, NVN_OP_BARRIER, &b2, sizeof b2));

    NvnAsagiriBuffer out = {0};
    NvnAsagiriStats stats = {0};
    SerLog log = {0};
    NvnAsagiriSerializer ser = {&s, &stats, ser_log, &log};
    CHECK(nvn_asagiri_serialize_list(&out, &root, root.side, &ser) == 1);
    CHECK(out.ops == 2 && stats.dead_calls == 1 && stats.depth_skips == 0);
    CHECK(log.count == 1 && log.what[0] && !strcmp(log.what[0], "call dead") && log.value[0] == dead.handle);
    size_t at = 0;
    for (int i = 0; i < 2; i++) {
        NvnAsagiriEntryHeader h = ser_entry(&out, at);
        CHECK(h.code == NVN_OP_BARRIER && h.raw_bytes == sizeof(NvnOpBarrier) && h.native_bytes == 0);
        at += sizeof h + h.bytes;
    }
    CHECK(at == out.used);
    nvn_asagiri_buffer_free(&out);
    nvn_oplist_free(&root);
    nvn_list_store_free(&s);
}

static void test_asagiri_serialize_depth_limit(void) {
    enum { CHAIN = 10 };
    NvnListStore s = {0};
    NvnOpBarrier leaf = {0u, 0};
    NvnOpList chain[CHAIN] = {0};
    uint64_t handles[CHAIN];
    CHECK(nvn_oplist_append(&chain[CHAIN - 1], NVN_OP_BARRIER, &leaf, sizeof leaf));
    handles[CHAIN - 1] = nvn_list_publish(&s, &chain[CHAIN - 1]);
    CHECK(handles[CHAIN - 1]);
    for (int i = CHAIN - 2; i >= 0; i--) {
        NvnOpCall call = {handles[i + 1]};
        CHECK(nvn_list_ref(&s, handles[i + 1]));
        CHECK(nvn_oplist_append(&chain[i], NVN_OP_CALL, &call, sizeof call));
        handles[i] = nvn_list_publish(&s, &chain[i]);
        CHECK(handles[i]);
    }

    NvnAsagiriBuffer out = {0};
    NvnAsagiriStats stats = {0};
    SerLog log = {0};
    NvnAsagiriSerializer ser = {&s, &stats, ser_log, &log};
    CHECK(nvn_asagiri_serialize_list(&out, nvn_list_find(&s, handles[0]), NULL, &ser) == 1);
    CHECK(out.ops == 0 && out.used == 0);
    CHECK(stats.depth_skips == 1 && stats.dead_calls == 0 && stats.bad_calls == 0);
    CHECK(log.count == 1 && log.what[0] && !strcmp(log.what[0], "call depth"));
    CHECK(log.value[0] == handles[CHAIN - 1]);
    nvn_asagiri_buffer_free(&out);
    nvn_list_store_free(&s);
}

static void test_asagiri_serialize_side_blocks(void) {
    const int saved_native = g_nvn_asagiri_native;
    g_nvn_asagiri_native = 1;
    NvnListStore s = {0};
    NvnOpBindTexture root_tex = {2, 5, 0x1122334455667788ull, 0};
    NvnNativeBindTexture native_tex = {
        {NVN_NATIVE_VERSION, (uint32_t)sizeof native_tex}, 0x1111222233334444ull, 7u, 1u};
    NvnOpBindTexture target_tex = {1, 3, 0x2233445566778899ull, 1};
    NvnNativeBindTexture native_target_tex = {
        {NVN_NATIVE_VERSION, (uint32_t)sizeof native_target_tex}, 0x5555666677778888ull, 8u, 1u};
    NvnOpBarrier barrier = {0x77u, 0};
    NvnOpBindBuffer buf = {NVN_BIND_UNIFORM, 4, 9, 0, 0x400001000ull, 64};
    NvnNativeBindBuffer native_buf = {
        {NVN_NATIVE_VERSION, (uint32_t)sizeof native_buf}, 0x9999aaaabbbbccccull, 9u, 1u};

    NvnOpList target = {0};
    CHECK(nvn_oplist_append(&target, NVN_OP_BIND_TEXTURE, &target_tex, sizeof target_tex));
    CHECK(nvn_oplist_side_append(&target, NVN_OP_BIND_TEXTURE, 0u, &native_target_tex, sizeof native_target_tex));
    uint64_t target_handle = nvn_list_publish(&s, &target);
    CHECK(target_handle);
    CHECK(nvn_list_ref(&s, target_handle));

    NvnOpList root = {0};
    NvnOpCall call = {target_handle};
    CHECK(nvn_oplist_append(&root, NVN_OP_BIND_TEXTURE, &root_tex, sizeof root_tex)); /* ordinal 0 */
    CHECK(nvn_oplist_append(&root, NVN_OP_BARRIER, &barrier, sizeof barrier));        /* ordinal 1 */
    CHECK(nvn_oplist_append(&root, NVN_OP_CALL, &call, sizeof call));                 /* ordinal 2 */
    CHECK(nvn_oplist_append(&root, NVN_OP_BIND_BUFFER, &buf, sizeof buf));            /* ordinal 3 */
    CHECK(nvn_oplist_side_append(&root, NVN_OP_BIND_TEXTURE, 0u, &native_tex, sizeof native_tex));
    CHECK(nvn_oplist_side_append(&root, NVN_OP_BIND_BUFFER, 3u, &native_buf, sizeof native_buf));

    NvnAsagiriBuffer out = {0};
    NvnAsagiriStats stats = {0};
    SerLog log = {0};
    NvnAsagiriSerializer ser = {&s, &stats, ser_log, &log};
    CHECK(nvn_asagiri_serialize_list(&out, &root, root.side, &ser) == 1);
    CHECK(out.ops == 4 && stats.malformed_sides == 0 && log.count == 0);
    size_t at = 0;
    NvnAsagiriEntryHeader h = ser_entry(&out, at);
    CHECK(h.code == NVN_OP_BIND_TEXTURE && h.raw_bytes == sizeof root_tex &&
          h.native_bytes == sizeof native_tex && h.bytes == h.raw_bytes + h.native_bytes);
    CHECK(!memcmp(out.data + at + sizeof h, &root_tex, sizeof root_tex));
    CHECK(!memcmp(out.data + at + sizeof h + h.raw_bytes, &native_tex, sizeof native_tex));
    at += sizeof h + h.bytes;
    h = ser_entry(&out, at);
    CHECK(h.code == NVN_OP_BARRIER && h.raw_bytes == sizeof barrier && h.native_bytes == 0);
    at += sizeof h + h.bytes;
    h = ser_entry(&out, at);
    CHECK(h.code == NVN_OP_BIND_TEXTURE && h.raw_bytes == sizeof target_tex &&
          h.native_bytes == sizeof native_target_tex && h.bytes == h.raw_bytes + h.native_bytes);
    CHECK(!memcmp(out.data + at + sizeof h, &target_tex, sizeof target_tex));
    CHECK(!memcmp(out.data + at + sizeof h + h.raw_bytes, &native_target_tex, sizeof native_target_tex));
    at += sizeof h + h.bytes;
    h = ser_entry(&out, at);
    CHECK(h.code == NVN_OP_BIND_BUFFER && h.raw_bytes == sizeof buf &&
          h.native_bytes == sizeof native_buf && h.bytes == h.raw_bytes + h.native_bytes);
    CHECK(!memcmp(out.data + at + sizeof h, &buf, sizeof buf));
    CHECK(!memcmp(out.data + at + sizeof h + h.raw_bytes, &native_buf, sizeof native_buf));
    at += sizeof h + h.bytes;
    CHECK(at == out.used);

    /* A malformed side is reported and left out; the raw ops stay. The target side stays valid. */
    ((NvnNativeSideHeader*)root.side->data)->native_version = NVN_NATIVE_VERSION + 1u;
    memset(&stats, 0, sizeof stats);
    memset(&log, 0, sizeof log);
    CHECK(nvn_asagiri_serialize_list(&out, &root, root.side, &ser) == 1);
    CHECK(out.ops == 4 && stats.malformed_sides == 1 && stats.dead_calls == 0);
    CHECK(log.count == 1 && log.what[0] && !strcmp(log.what[0], "side malformed"));
    CHECK(log.value[0] == root.side->bytes);
    size_t at2 = 0;
    h = ser_entry(&out, at2);
    CHECK(h.code == NVN_OP_BIND_TEXTURE && h.raw_bytes == sizeof root_tex && h.native_bytes == 0);
    at2 += sizeof h + h.bytes;
    h = ser_entry(&out, at2);
    CHECK(h.code == NVN_OP_BARRIER && h.raw_bytes == sizeof barrier && h.native_bytes == 0);
    at2 += sizeof h + h.bytes;
    h = ser_entry(&out, at2);
    CHECK(h.code == NVN_OP_BIND_TEXTURE && h.raw_bytes == sizeof target_tex &&
          h.native_bytes == sizeof native_target_tex);
    at2 += sizeof h + h.bytes;
    h = ser_entry(&out, at2);
    CHECK(h.code == NVN_OP_BIND_BUFFER && h.raw_bytes == sizeof buf && h.native_bytes == 0);
    at2 += sizeof h + h.bytes;
    CHECK(at2 == out.used);

    CHECK(root.side_state == NVN_SIDE_UNCHECKED);
    const NvnOpList* published = nvn_list_find(&s, target_handle);
    CHECK(published && published->side_state == NVN_SIDE_VALID);
    for (int i = 0; i < 2; i++) {
        memset(&stats, 0, sizeof stats);
        CHECK(nvn_asagiri_serialize_list(&out, published, published->side, &ser));
        CHECK(!stats.malformed_sides && ser_entry(&out, 0).native_bytes == sizeof native_target_tex);
    }
    CHECK(nvn_asagiri_serialize_list(&out, published, root.side, &ser));
    CHECK(stats.malformed_sides == 1 && ser_entry(&out, 0).native_bytes == 0);
    const uint64_t bad_handle = nvn_list_publish(&s, &root);
    const NvnOpList* bad = nvn_list_find(&s, bad_handle);
    CHECK(bad && bad->side_state == NVN_SIDE_INVALID);
    memset(&stats, 0, sizeof stats);
    CHECK(nvn_asagiri_serialize_list(&out, bad, bad->side, &ser));
    CHECK(stats.malformed_sides == 1 && ser_entry(&out, 0).native_bytes == 0);

    /* A CALL with a payload size other than NvnOpCall is skipped and reported, with no read past it. */
    NvnOpList short_root = {0};
    CHECK(nvn_oplist_append(&short_root, NVN_OP_CALL, NULL, 0));
    memset(&stats, 0, sizeof stats);
    memset(&log, 0, sizeof log);
    CHECK(nvn_asagiri_serialize_list(&out, &short_root, NULL, &ser) == 1);
    CHECK(out.ops == 0 && out.used == 0 && stats.bad_calls == 1);
    CHECK(log.count == 1 && log.what[0] && !strcmp(log.what[0], "call size"));
    nvn_oplist_free(&short_root);

    nvn_asagiri_buffer_free(&out);
    nvn_oplist_free(&root);
    nvn_list_store_free(&s);
    g_nvn_asagiri_native = saved_native;
}

static void test_flat_lists(void) {
    const int saved = g_nvn_asagiri_native;
    g_nvn_asagiri_native = 1;
    NvnListStore store = {0};
    NvnOpList leaf = {0}, parent = {0}, empty = {0};
    NvnNativeBindTexture side = {{NVN_NATIVE_VERSION, sizeof side}, 42, 7, 1};
    NvnOpBindTexture bind = {0};
    CHECK(nvn_oplist_append(&leaf, NVN_OP_BIND_TEXTURE, &bind, sizeof bind));
    CHECK(nvn_oplist_side_append(&leaf, NVN_OP_BIND_TEXTURE, 0, &side, sizeof side));
    CHECK(nvn_oplist_append(&leaf, NVN_OP_BARRIER, NULL, 0));
    NvnAsagiriStats stats = {0};
    NvnAsagiriSerializer ser = {.store = &store, .stats = &stats};
    NvnAsagiriBuffer out = {0};
    CHECK(nvn_asagiri_serialize_list(&out, &leaf, leaf.side, &ser));
    NvnOpCall call = {nvn_list_publish(&store, &leaf)};
    const NvnOpList* published = nvn_list_find(&store, call.handle);
    CHECK(published && published->asagiri_flat_state == NVN_FLAT_READY);
    const NvnAsagiriBuffer* flat = &published->asagiri_flat;
    CHECK(flat->has_bind_side && out.has_bind_side);
    CHECK(flat->has_texture_binds && out.has_texture_binds);
    CHECK(flat->tex_bind_count == 1 && !flat->tex_bind_overflow);
    CHECK(out.tex_bind_count == 1 && !out.tex_bind_overflow && flat->tex_bind_offsets[0] == out.tex_bind_offsets[0]);
    CHECK(flat->used == out.used && flat->ops == 2 && !memcmp(flat->data, out.data, out.used));
    /* Prepend a non-CALL op before NVN_OP_CALL so spliced tex_bind_offsets must shift by base (kills M1). */
    CHECK(nvn_oplist_append(&parent, NVN_OP_BARRIER, NULL, 0));
    CHECK(nvn_oplist_append(&parent, NVN_OP_CALL, &call, sizeof call));
    CHECK(nvn_asagiri_serialize_list(&out, &parent, NULL, &ser));
    CHECK(out.has_bind_side && out.has_texture_binds && !out.tex_bind_overflow && out.tex_bind_count == 1);
    const size_t base_off = sizeof(NvnAsagiriEntryHeader);
    CHECK(out.tex_bind_offsets[0] == base_off + flat->tex_bind_offsets[0]);
    NvnNativeBindTexture spliced = {0};
    memcpy(&spliced, out.data + out.tex_bind_offsets[0], sizeof spliced);
    CHECK(spliced.texture == 42 && spliced.generation == 7 && spliced.resolved == 1);
    CHECK(out.ops == 3 && out.used == base_off + flat->used);
    /* Unresolved NVN_OP_BIND_TEXTURE (resolved == 0) must NOT set has_texture_binds or record offsets. */
    NvnOpList unres = {0};
    NvnNativeBindTexture side_unres = {{NVN_NATIVE_VERSION, sizeof side_unres}, 0, 0, 0};
    CHECK(nvn_oplist_append(&unres, NVN_OP_BIND_TEXTURE, &bind, sizeof bind));
    CHECK(nvn_oplist_side_append(&unres, NVN_OP_BIND_TEXTURE, 0, &side_unres, sizeof side_unres));
    CHECK(nvn_asagiri_serialize_list(&out, &unres, unres.side, &ser));
    CHECK(out.has_bind_side && !out.has_texture_binds && out.tex_bind_count == 0 && !out.tex_bind_overflow);
    nvn_oplist_free(&unres);
    /* Malformed BIND_TEXTURE side size must flag has_texture_binds + tex_bind_overflow for full-scan rejection. */
    NvnOpList bad_side = {0};
    NvnNativeHeader short_side = {NVN_NATIVE_VERSION, sizeof short_side};
    CHECK(nvn_oplist_append(&bad_side, NVN_OP_BIND_TEXTURE, &bind, sizeof bind));
    CHECK(nvn_oplist_side_append(&bad_side, NVN_OP_BIND_TEXTURE, 0, &short_side, sizeof short_side));
    CHECK(nvn_asagiri_serialize_list(&out, &bad_side, bad_side.side, &ser));
    CHECK(out.has_texture_binds && out.tex_bind_overflow);
    nvn_oplist_free(&bad_side);
    uint64_t failed;
    parent.has_call = 0; /* inconsistent metadata must never cause an unlocked lookup */
    nvn_oplist_preserialize(&parent);
    CHECK(parent.asagiri_flat_state == NVN_FLAT_FAILED && !parent.asagiri_flat.data);
    CHECK(nvn_oplist_copy(&leaf, published, &store, &failed));
    ((NvnNativeSideHeader*)leaf.side->data)->native_version++;
    nvn_oplist_preserialize(&leaf);
    CHECK(leaf.asagiri_flat_state == NVN_FLAT_FAILED);
    CHECK(nvn_asagiri_serialize_list(&out, &leaf, leaf.side, &ser) && stats.malformed_sides == 1);
    CHECK(!out.has_bind_side && !out.has_texture_binds);
    nvn_oplist_preserialize(&empty);
    CHECK(empty.asagiri_flat_state == NVN_FLAT_READY && !empty.asagiri_flat.used);
    NvnOpList huge = {.ops = NVN_ASAGIRI_OPS_BUDGET + 1};
    nvn_oplist_preserialize(&huge);
    CHECK(huge.asagiri_flat_state == NVN_FLAT_BUDGET && !huge.asagiri_flat.data);
    NvnOpList overflow = {.used = SIZE_MAX - 4, .ops = 1};
    nvn_oplist_preserialize(&overflow);
    CHECK(overflow.asagiri_flat_state == NVN_FLAT_FAILED && !overflow.asagiri_flat.data);
    nvn_asagiri_buffer_free(&out);
    nvn_oplist_free(&leaf);
    nvn_oplist_free(&parent);
    nvn_list_store_free(&store);
    g_nvn_asagiri_native = saved;
}

static void test_asagiri_serialize_op_budget(void) {
    const int saved = g_nvn_asagiri_native;
    g_nvn_asagiri_native = 1;
    /* A root with many CALLs to one target with many ops exceeds NVN_ASAGIRI_OPS_BUDGET.
       Target: 1100 ops. Root: 1000 CALLs. Total walk: 1000 + 1000*1100 = 1,101,000 > 1M. */
    enum { TARGET_OPS = 1100, ROOT_CALLS = 1000 };
    NvnListStore s = {0};
    NvnOpBarrier bar = {0xAAu, 0};
    NvnOpList target = {0};
    for (int i = 0; i < TARGET_OPS; i++)
        CHECK(nvn_oplist_append(&target, NVN_OP_BARRIER, &bar, sizeof bar));
    uint64_t target_handle = nvn_list_publish(&s, &target);
    CHECK(target_handle);
    NvnOpList root = {0};
    for (int i = 0; i < ROOT_CALLS; i++) {
        NvnOpCall call = {target_handle};
        CHECK(nvn_list_ref(&s, target_handle));
        CHECK(nvn_oplist_append(&root, NVN_OP_CALL, &call, sizeof call));
    }

    NvnAsagiriBuffer out = {0};
    NvnAsagiriStats stats = {0};
    SerLog log = {0};
    NvnAsagiriSerializer ser = {&s, &stats, ser_log, &log};
    CHECK(nvn_asagiri_serialize_list(&out, &root, root.side, &ser) == 1);
    CHECK(stats.budget_exhausted == 1);
    CHECK(log.count >= 1 && log.what[0] && !strcmp(log.what[0], "op budget"));
    /* The output is partial: fewer ops than the full expansion would produce. */
    CHECK(out.ops < (uint32_t)(ROOT_CALLS * TARGET_OPS));
    CHECK(out.ops == NVN_ASAGIRI_OPS_BUDGET - (NVN_ASAGIRI_OPS_BUDGET + TARGET_OPS) / (TARGET_OPS + 1));
    g_nvn_asagiri_native = saved;
    nvn_asagiri_buffer_free(&out);
    nvn_oplist_free(&root);
    nvn_list_store_free(&s);
}

static void test_asagiri_serialize_list_segs(void) {
    const int saved = g_nvn_asagiri_native;
    g_nvn_asagiri_native = 1;
    NvnListStore s = {0};
    NvnOpBarrier bar = {0x11u, 0};

    /* T1: Large flat leaf (>= 4 KiB, !has_texture_binds) splits zero-copy; inline slices stay exact across realloc. */
    NvnOpList leaf_a = {0}, leaf_b = {0};
    for (int i = 0; i < 180; i++) {
        bar.bits = (uint32_t)(0x100u + i);
        CHECK(nvn_oplist_append(&leaf_a, NVN_OP_BARRIER, &bar, sizeof bar));
        bar.bits = (uint32_t)(0x200u + i);
        CHECK(nvn_oplist_append(&leaf_b, NVN_OP_BARRIER, &bar, sizeof bar));
    }
    nvn_oplist_preserialize(&leaf_a);
    nvn_oplist_preserialize(&leaf_b);
    CHECK(leaf_a.asagiri_flat_state == NVN_FLAT_READY && leaf_a.asagiri_flat.used >= NVN_ASAGIRI_ZERO_COPY_MIN_BYTES);
    CHECK(leaf_b.asagiri_flat_state == NVN_FLAT_READY && leaf_b.asagiri_flat.used >= NVN_ASAGIRI_ZERO_COPY_MIN_BYTES);
    const uint64_t ha = nvn_list_publish(&s, &leaf_a);
    const uint64_t hb = nvn_list_publish(&s, &leaf_b);
    CHECK(ha && hb);

    /* T2 helper: tiny flat leaf (< 256 B) and texture-bind flat leaf (has_texture_binds == 1) MUST stay inlined. */
    NvnOpList leaf_tiny = {0}, leaf_tex = {0};
    bar.bits = 0x300u;
    CHECK(nvn_oplist_append(&leaf_tiny, NVN_OP_BARRIER, &bar, sizeof bar));
    nvn_oplist_preserialize(&leaf_tiny);
    CHECK(leaf_tiny.asagiri_flat_state == NVN_FLAT_READY &&
          leaf_tiny.asagiri_flat.used < NVN_ASAGIRI_ZERO_COPY_MIN_BYTES);
    const uint64_t htiny = nvn_list_publish(&s, &leaf_tiny);

    for (int i = 0; i < 70; i++) {
        NvnOpBindTexture bt = {4u, (uint32_t)(i & 15), 0x1000u + (uint64_t)i, 0u};
        NvnNativeBindTexture nb = {{NVN_NATIVE_VERSION, sizeof nb}, 0x20000u + (uint64_t)i, 7u, 1u};
        CHECK(nvn_oplist_append(&leaf_tex, NVN_OP_BIND_TEXTURE, &bt, sizeof bt));
        CHECK(nvn_oplist_side_append(&leaf_tex, NVN_OP_BIND_TEXTURE, (uint32_t)i, &nb, sizeof nb));
    }
    nvn_oplist_preserialize(&leaf_tex);
    CHECK(leaf_tex.asagiri_flat_state == NVN_FLAT_READY && leaf_tex.asagiri_flat.has_texture_binds == 1 &&
          leaf_tex.asagiri_flat.used >= NVN_ASAGIRI_ZERO_COPY_MIN_BYTES);
    const uint64_t htex = nvn_list_publish(&s, &leaf_tex);
    CHECK(htiny && htex);

    /* Nested intermediate list calling leaf_b (depth 1 -> depth 2 eligible leaf). */
    NvnOpList mid_list = {0};
    bar.bits = 0x401u;
    CHECK(nvn_oplist_append(&mid_list, NVN_OP_BARRIER, &bar, sizeof bar));
    NvnOpCall cb = {hb};
    CHECK(nvn_list_ref(&s, hb) && nvn_oplist_append(&mid_list, NVN_OP_CALL, &cb, sizeof cb));
    bar.bits = 0x402u;
    CHECK(nvn_oplist_append(&mid_list, NVN_OP_BARRIER, &bar, sizeof bar));
    const uint64_t hmid = nvn_list_publish(&s, &mid_list);
    CHECK(hmid);

    /* Root: prefix + CALL(ha) + CALL(htiny) + CALL(htex) + CALL(hmid) + large suffix (forces scratch realloc!). */
    NvnOpList root = {0};
    bar.bits = 0x501u;
    CHECK(nvn_oplist_append(&root, NVN_OP_BARRIER, &bar, sizeof bar));
    const uint64_t calls[4] = {ha, htiny, htex, hmid};
    for (int k = 0; k < 4; k++) {
        NvnOpCall c = {calls[k]};
        CHECK(nvn_list_ref(&s, calls[k]) && nvn_oplist_append(&root, NVN_OP_CALL, &c, sizeof c));
    }
    for (int i = 0; i < 128; i++) {
        bar.bits = (uint32_t)(0x600u + i);
        CHECK(nvn_oplist_append(&root, NVN_OP_BARRIER, &bar, sizeof bar));
    }

    NvnAsagiriBuffer ref = {0}, scratch = {0};
    NvnAsagiriStats ref_stats = {0}, seg_stats = {0};
    const NvnAsagiriSerializer ref_ser = {&s, &ref_stats, NULL, NULL};
    const NvnAsagiriSerializer seg_ser = {&s, &seg_stats, NULL, NULL};
    CHECK(nvn_asagiri_serialize_list(&ref, &root, root.side, &ref_ser) == 1);

    NvnAsagiriWireSeg stack_segs[16];
    NvnAsagiriSegSink sink = {.items = stack_segs, .stack_items = stack_segs, .cap = 16, .pin_store = &s,
                              .allow_split = 1};
    B26Job b = {0};
    CHECK(nvn_asagiri_serialize_list_segs_diag(&scratch, &root, root.side, &seg_ser, &sink, &b) == 1);
    CHECK(b.c.calls == 5 && b.c.small && b.c.tex_slices && b.max_depth);
    /* Expect 5 segments: inline(prefix), pinned(ha), inline(htiny+htex+mid_pre), pinned(hb), inline(mid_post+suffix). */
    CHECK(sink.count == 5u);
    CHECK(sink.items[0].pinned == NULL && sink.items[0].handle == 0 && sink.items[0].length == 24u);
    CHECK(sink.items[1].pinned == &nvn_list_find(&s, ha)->asagiri_flat && sink.items[1].handle == ha);
    CHECK(sink.items[2].pinned == NULL && sink.items[2].handle == 0 && sink.items[2].length > 0);
    CHECK(sink.items[3].pinned == &nvn_list_find(&s, hb)->asagiri_flat && sink.items[3].handle == hb);
    CHECK(sink.items[4].pinned == NULL && sink.items[4].handle == 0 && sink.items[4].length > 256u);
    CHECK(scratch.has_texture_binds == 1); /* htex stayed inlined so its texture binds are in scratch! */

    /* Concatenating all 5 segments MUST match nvn_asagiri_serialize_list() bit-for-bit! */
    size_t cat_len = 0;
    for (uint32_t k = 0; k < sink.count; k++)
        cat_len += sink.items[k].pinned ? sink.items[k].pinned->used : sink.items[k].length;
    CHECK(cat_len == ref.used);
    uint8_t* cat = malloc(cat_len);
    CHECK(cat != NULL);
    size_t pos = 0;
    for (uint32_t k = 0; k < sink.count; k++) {
        const uint8_t* src = sink.items[k].pinned ? sink.items[k].pinned->data : scratch.data + sink.items[k].offset;
        const size_t n = sink.items[k].pinned ? sink.items[k].pinned->used : sink.items[k].length;
        memcpy(cat + pos, src, n);
        pos += n;
    }
    CHECK(memcmp(cat, ref.data, ref.used) == 0);
    free(cat);
    for (uint32_t k = 0; k < sink.count; k++)
        if (sink.items[k].handle) nvn_list_unref(&s, sink.items[k].handle);
    if (sink.items != stack_segs) free(sink.items);

    /* allow_split == 0 keeps everything in 1 inline segment with zero pinned handles. */
    sink = (NvnAsagiriSegSink){.items = stack_segs, .stack_items = stack_segs, .cap = 16, .pin_store = &s};
    CHECK(nvn_asagiri_serialize_list_segs(&scratch, &root, root.side, &seg_ser, &sink) == 1);
    CHECK(sink.count == 1u && sink.items[0].pinned == NULL && sink.items[0].handle == 0 &&
          sink.items[0].length == ref.used && memcmp(scratch.data, ref.data, ref.used) == 0);

    g_nvn_asagiri_native = saved;
    nvn_asagiri_buffer_free(&ref);
    nvn_asagiri_buffer_free(&scratch);
    nvn_oplist_free(&root);
    nvn_list_store_free(&s);
}

typedef struct {
    uint64_t fail_tex;
} MockTexLookupCtx;

static int mock_tex_gen_lookup(const void* ctx, uint64_t texture, uint32_t epoch, uint32_t* out_gen,
                               NvnPinnedTexture** out_pin) {
    const MockTexLookupCtx* m = ctx;
    if (out_pin) *out_pin = NULL;
    if (!epoch || (m && m->fail_tex == texture)) return 0;
    const uint32_t gen = epoch + 1000u;
    if (out_pin) {
        NvnTexture tex = {0};
        tex.address = texture + 0x100000000ull;
        tex.builder.flags = epoch;
        NvnPinnedTexture* pin = nvn_pinned_texture_new(&tex, texture, gen, epoch);
        if (!pin) return 0;
        *out_pin = pin;
    }
    *out_gen = gen;
    return 1;
}

static void test_wave14_bake_and_chunks(void) {
    const int saved = g_nvn_asagiri_native;
    g_nvn_asagiri_native = 1;
    NvnListStore s = {0};

    /* 1. Large leaf (>=4 KiB) with resolved BIND_TEXTURE: baking allows zero-copy pinning under allow_split=1
       and records deduplicated tex_checks[] + original tex_bind_epochs[]. */
    NvnOpList leaf_tex = {0};
    NvnOpBindTexture bt = {.stage = 4, .slot = 0, .handle = 0x100};
    NvnNativeBindTexture nb = {.header = {NVN_NATIVE_VERSION, sizeof nb}, .texture = 0x9000, .generation = 7, .resolved = 1};
    for (int i = 0; i < 120; i++) {
        nb.texture = (i & 1) ? 0x9000u : 0x9040u;
        nb.generation = (i & 1) ? 7u : 9u;
        CHECK(nvn_oplist_append(&leaf_tex, NVN_OP_BIND_TEXTURE, &bt, sizeof bt));
        CHECK(nvn_oplist_side_append(&leaf_tex, NVN_OP_BIND_TEXTURE, leaf_tex.ops - 1u, &nb, sizeof nb));
    }
    nvn_oplist_preserialize(&leaf_tex);
    CHECK(leaf_tex.asagiri_flat_state == NVN_FLAT_READY && leaf_tex.asagiri_flat.used >= NVN_ASAGIRI_ZERO_COPY_MIN_BYTES);
    /* Fail-closed rollback when a texture fails lookup at EndRecording: leaves original epochs untouched. */
    MockTexLookupCtx bad_ctx = {.fail_tex = 0x9040u};
    nvn_oplist_bake_tex_gens(&leaf_tex, mock_tex_gen_lookup, &bad_ctx, 5u);
    CHECK(leaf_tex.asagiri_flat.tex_gens_baked == 0 && leaf_tex.asagiri_flat.tex_bind_epochs == NULL &&
          leaf_tex.asagiri_flat.tex_checks == NULL && leaf_tex.asagiri_flat.tex_pins == NULL &&
          leaf_tex.asagiri_flat.tex_pin_count == 0 && leaf_tex.asagiri_flat.tex_valid_obj_epoch == 0);
    {
        NvnNativeBindTexture chk;
        memcpy(&chk, leaf_tex.asagiri_flat.data + leaf_tex.asagiri_flat.tex_bind_offsets[1], sizeof chk);
        CHECK(chk.generation == 7u);
    }
    /* Now bake cleanly with valid lookup. */
    MockTexLookupCtx ok_ctx = {.fail_tex = 0};
    nvn_oplist_bake_tex_gens(&leaf_tex, mock_tex_gen_lookup, &ok_ctx, 5u);
    CHECK(leaf_tex.asagiri_flat.tex_gens_baked == 1 && leaf_tex.asagiri_flat.tex_check_count == 2u &&
          leaf_tex.asagiri_flat.tex_valid_obj_epoch == 5u);
    CHECK(leaf_tex.asagiri_flat.tex_pin_count == 2u && leaf_tex.asagiri_flat.tex_pins != NULL);
    if (leaf_tex.asagiri_flat.tex_pin_count == 2u)
        for (uint32_t i = 0; i < 2u; i++) {
            const NvnPinnedTexture* pin = leaf_tex.asagiri_flat.tex_pins[i];
            CHECK(pin && pin->addr == leaf_tex.asagiri_flat.tex_checks[i].texture &&
                  pin->native_epoch == leaf_tex.asagiri_flat.tex_checks[i].epoch &&
                  pin->generation == leaf_tex.asagiri_flat.tex_checks[i].epoch + 1000u && pin->refs == 1u);
        }
    {
        NvnNativeBindTexture chk0, chk1;
        memcpy(&chk0, leaf_tex.asagiri_flat.data + leaf_tex.asagiri_flat.tex_bind_offsets[0], sizeof chk0);
        memcpy(&chk1, leaf_tex.asagiri_flat.data + leaf_tex.asagiri_flat.tex_bind_offsets[1], sizeof chk1);
        CHECK(chk0.generation == 1009u && chk1.generation == 1007u);
    }
    const uint64_t h_leaf = nvn_list_publish(&s, &leaf_tex);
    CHECK(h_leaf);

    /* 2. CALL-bearing root with two inline chunks (first >=4 KiB with texture binds, second <4 KiB with a bind)
       plus CALL(h_leaf): build an identical un-preserialized reference first, then chunk-preserialize & bake! */
    NvnOpList root_raw = {0}, root_ch = {0};
    NvnOpBarrier bar = {.bits = 0x11u};
    for (int i = 0; i < 120; i++) {
        nb.texture = 0xA000u;
        nb.generation = 11u;
        CHECK(nvn_oplist_append(&root_raw, NVN_OP_BIND_TEXTURE, &bt, sizeof bt));
        CHECK(nvn_oplist_side_append(&root_raw, NVN_OP_BIND_TEXTURE, root_raw.ops - 1u, &nb, sizeof nb));
        CHECK(nvn_oplist_append(&root_ch, NVN_OP_BIND_TEXTURE, &bt, sizeof bt));
        CHECK(nvn_oplist_side_append(&root_ch, NVN_OP_BIND_TEXTURE, root_ch.ops - 1u, &nb, sizeof nb));
    }
    NvnOpCall call_leaf = {h_leaf};
    CHECK(nvn_list_ref(&s, h_leaf) && nvn_oplist_append(&root_raw, NVN_OP_CALL, &call_leaf, sizeof call_leaf));
    CHECK(nvn_list_ref(&s, h_leaf) && nvn_oplist_append(&root_ch, NVN_OP_CALL, &call_leaf, sizeof call_leaf));
    /* Small trailing inline chunk (<4 KiB) with its own texture bind (exercises G1 offset filtering + rebasing!). */
    nb.texture = 0xB000u;
    nb.generation = 13u;
    CHECK(nvn_oplist_append(&root_raw, NVN_OP_BARRIER, &bar, sizeof bar));
    CHECK(nvn_oplist_append(&root_raw, NVN_OP_BIND_TEXTURE, &bt, sizeof bt));
    CHECK(nvn_oplist_side_append(&root_raw, NVN_OP_BIND_TEXTURE, root_raw.ops - 1u, &nb, sizeof nb));
    CHECK(nvn_oplist_append(&root_ch, NVN_OP_BARRIER, &bar, sizeof bar));
    CHECK(nvn_oplist_append(&root_ch, NVN_OP_BIND_TEXTURE, &bt, sizeof bt));
    CHECK(nvn_oplist_side_append(&root_ch, NVN_OP_BIND_TEXTURE, root_ch.ops - 1u, &nb, sizeof nb));

    nvn_oplist_preserialize_calls(&root_ch);
    CHECK(root_ch.asagiri_flat_state == NVN_FLAT_CHUNKS && root_ch.asagiri_chunk_count == 3u);
    nvn_oplist_bake_tex_gens(&root_ch, mock_tex_gen_lookup, &ok_ctx, 5u);
    CHECK(root_ch.asagiri_flat.tex_gens_baked == 1 && root_ch.asagiri_flat.tex_check_count == 2u);
    const uint64_t h_root = nvn_list_publish(&s, &root_ch);
    CHECK(h_root);
    const NvnOpList* pub_root = nvn_list_find(&s, h_root);

    /* allow_split == 0 (effects/typed_binds): MUST restore original native_epochs (11, 7/9, 13) and match raw! (kills M5) */
    NvnAsagiriBuffer ref_out = {0}, ch_out = {0};
    NvnAsagiriStats st1 = {0}, st2 = {0};
    const NvnAsagiriSerializer ser1 = {&s, &st1, NULL, NULL};
    const NvnAsagiriSerializer ser2 = {&s, &st2, NULL, NULL};
    CHECK(nvn_asagiri_serialize_list(&ref_out, &root_raw, root_raw.side, &ser1) == 1);
    CHECK(nvn_asagiri_serialize_list(&ch_out, pub_root, pub_root->side, &ser2) == 1);
    CHECK(ch_out.used == ref_out.used && ch_out.ops == ref_out.ops &&
          memcmp(ch_out.data, ref_out.data, ref_out.used) == 0);
    CHECK(ch_out.has_texture_binds == 1 && ch_out.tex_bind_count == ref_out.tex_bind_count);
    /* Verify the trailing bind in ch_out was restored to native_epoch 13 (not baked 1013) and rebased accurately (G1)! */
    {
        const uint32_t last_off = ch_out.tex_bind_offsets[ch_out.tex_bind_count - 1u];
        CHECK(last_off == ref_out.tex_bind_offsets[ref_out.tex_bind_count - 1u]);
        NvnNativeBindTexture last_nb;
        memcpy(&last_nb, ch_out.data + last_off, sizeof last_nb);
        CHECK(last_nb.texture == 0xB000u && last_nb.generation == 13u);
    }

    /* allow_split == 1 with snap_tex_epoch == 5 (unchanged): BOTH chunk 0 (>=4 KiB) AND h_leaf (>=4 KiB) are
       zero-copy pinned, trailing small chunk is copied with baked gen 1013, and validate_count == 0! */
    NvnAsagiriBuffer seg_scratch = {0};
    NvnAsagiriWireSeg stack_segs[16];
    NvnAsagiriValidateItem stack_val[16];
    NvnAsagiriSegSink sink = {.items = stack_segs, .stack_items = stack_segs, .count = 0, .cap = 16,
                              .pin_store = &s, .scratch_idx = 0, .allow_split = 1, .oom = 0,
                              .root_handle = h_root, .snap_tex_epoch = 5u,
                              .validate_items = stack_val, .stack_validate_items = stack_val,
                              .validate_count = 0, .validate_cap = 16};
    CHECK(nvn_asagiri_serialize_list_segs(&seg_scratch, pub_root, pub_root->side, &ser2, &sink) == 1);
    CHECK(sink.count == 3u);
    CHECK(sink.items[0].pinned == &pub_root->asagiri_flat && sink.items[0].handle == h_root &&
          sink.items[0].offset == 0 && sink.items[0].length == pub_root->asagiri_chunks[0].len);
    CHECK(sink.items[1].pinned == &nvn_list_find(&s, h_leaf)->asagiri_flat && sink.items[1].handle == h_leaf);
    CHECK(sink.items[2].pinned == NULL && sink.items[2].handle == 0 && sink.items[2].length == pub_root->asagiri_chunks[2].len);
    CHECK(sink.validate_count == 0u && seg_scratch.has_texture_binds == 0);
    for (uint32_t k = 0; k < sink.count; k++)
        if (sink.items[k].handle) nvn_list_unref(&s, sink.items[k].handle);

    /* Replay 77 CHUNKS roots twice. Poison all warm storage to detect stale bytes. */
    NvnAsagiriBuffer slots[77] = {0};
    for (unsigned pass = 0; pass < 2; ++pass) {
        B26Job replay = {0};
        for (uint32_t i = 0; i < 77; ++i) {
            NvnAsagiriBuffer* slot = &slots[i];
            uint8_t* old = slot->data;
            if (pass) memset(old, 0xa5, slot->cap);
            NvnAsagiriWireSeg parts[4];
            NvnAsagiriSegSink out = {.items = parts, .stack_items = parts, .cap = 4, .pin_store = &s,
                                     .scratch_idx = i, .allow_split = 1, .root_handle = h_root, .snap_tex_epoch = 5u};
            CHECK(nvn_asagiri_serialize_list_segs_diag(slot, pub_root, pub_root->side, &ser2, &out, &replay));
            CHECK(!pass || slot->data == old);
            CHECK(out.count == 3 && !out.validate_count && !slot->has_texture_binds && !slot->tex_bind_count);
            CHECK(slot->ops == seg_scratch.ops && slot->used == seg_scratch.used);
            CHECK(!memcmp(slot->data, seg_scratch.data, seg_scratch.used));
            for (uint32_t k = 0; k < out.count; ++k) {
                CHECK(parts[k].pinned == stack_segs[k].pinned && parts[k].handle == stack_segs[k].handle);
                CHECK(parts[k].offset == stack_segs[k].offset && parts[k].length == stack_segs[k].length);
                if (parts[k].handle) nvn_list_unref(&s, parts[k].handle);
                else CHECK(parts[k].scratch_idx == i);
            }
        }
        CHECK(replay.c.calls == 77 && replay.c.growth == (pass ? 0u : 77u));
    }
    for (unsigned i = 0; i < 77; ++i) nvn_asagiri_buffer_free(&slots[i]);

    /* With snap_tex_epoch == 6 (changed): validate_items notes both unique baked flats (pub_root + leaf) ONCE! */
    sink = (NvnAsagiriSegSink){.items = stack_segs, .stack_items = stack_segs, .count = 0, .cap = 16,
                               .pin_store = &s, .scratch_idx = 0, .allow_split = 1, .oom = 0,
                               .root_handle = h_root, .snap_tex_epoch = 6u,
                               .validate_items = stack_val, .stack_validate_items = stack_val,
                               .validate_count = 0, .validate_cap = 16};
    B26Job chunk_job = {0};
    CHECK(nvn_asagiri_serialize_list_segs_diag(&seg_scratch, pub_root, pub_root->side, &ser2, &sink, &chunk_job) == 1);
    CHECK(chunk_job.c.calls == 1 && chunk_job.c.comparisons == 2);
    CHECK(sink.validate_count == 2u);
    for (uint32_t k = 0; k < sink.count; k++)
        if (sink.items[k].handle) nvn_list_unref(&s, sink.items[k].handle);
    for (uint32_t k = 0; k < sink.validate_count; k++)
        if (sink.validate_items[k].owned_ref && sink.validate_items[k].handle)
            nvn_list_unref(&s, sink.validate_items[k].handle);

    /* 3. Mid-chunk NVN_ASAGIRI_OPS_BUDGET truncation on NVN_FLAT_CHUNKS matches un-preserialized op count! */
    NvnOpList big_ch = {0};
    enum { BIG_CALLS = 1000, BIG_LEAF_OPS = 1000 };
    NvnOpList big_leaf = {0};
    for (int i = 0; i < BIG_LEAF_OPS; i++) CHECK(nvn_oplist_append(&big_leaf, NVN_OP_BARRIER, &bar, sizeof bar));
    const uint64_t h_big_leaf = nvn_list_publish(&s, &big_leaf);
    CHECK(h_big_leaf);
    NvnOpCall cbig = {h_big_leaf};
    for (int i = 0; i < BIG_CALLS; i++) {
        CHECK(nvn_list_ref(&s, h_big_leaf) && nvn_oplist_append(&big_ch, NVN_OP_CALL, &cbig, sizeof cbig));
    }
    /* Append 5 inline ops after the CALLs so budget exhausts mid-chunk or at CALL cleanly. */
    for (int i = 0; i < 5; i++) CHECK(nvn_oplist_append(&big_ch, NVN_OP_BARRIER, &bar, sizeof bar));
    NvnAsagiriBuffer b_ref = {0}, b_ch = {0};
    NvnAsagiriStats bs1 = {0}, bs2 = {0};
    const NvnAsagiriSerializer bser1 = {&s, &bs1, NULL, NULL};
    const NvnAsagiriSerializer bser2 = {&s, &bs2, NULL, NULL};
    CHECK(nvn_asagiri_serialize_list(&b_ref, &big_ch, big_ch.side, &bser1) == 1 && bs1.budget_exhausted == 1);
    nvn_oplist_preserialize_calls(&big_ch);
    CHECK(big_ch.asagiri_flat_state == NVN_FLAT_CHUNKS);
    CHECK(nvn_asagiri_serialize_list(&b_ch, &big_ch, big_ch.side, &bser2) == 1 && bs2.budget_exhausted == 1);
    CHECK(b_ch.ops == b_ref.ops && b_ch.used == b_ref.used && memcmp(b_ch.data, b_ref.data, b_ref.used) == 0);

    g_nvn_asagiri_native = saved;
    nvn_asagiri_buffer_free(&ref_out);
    nvn_asagiri_buffer_free(&ch_out);
    nvn_asagiri_buffer_free(&seg_scratch);
    nvn_asagiri_buffer_free(&b_ref);
    nvn_asagiri_buffer_free(&b_ch);
    nvn_oplist_free(&root_raw);
    nvn_oplist_free(&big_ch);
    nvn_list_store_free(&s);
}

static void test_baked_pin_release_lock_free(void) {
    const int saved_native = g_nvn_asagiri_native, saved_defer = g_nvn_defer_free;
    g_nvn_asagiri_native = 1;
    g_nvn_defer_free = 1;
    NvnListStore s = {0};
    NvnOpList list = {0};
    NvnOpBindTexture bt = {.stage = 4, .slot = 0, .handle = 0x100};
    NvnNativeBindTexture nb = {.header = {NVN_NATIVE_VERSION, sizeof nb}, .texture = 0x9100, .generation = 3, .resolved = 1};
    CHECK(nvn_oplist_append(&list, NVN_OP_BIND_TEXTURE, &bt, sizeof bt));
    CHECK(nvn_oplist_side_append(&list, NVN_OP_BIND_TEXTURE, list.ops - 1u, &nb, sizeof nb));
    nvn_oplist_preserialize(&list);
    MockTexLookupCtx ok_ctx = {0};
    nvn_oplist_bake_tex_gens(&list, mock_tex_gen_lookup, &ok_ctx, 9u);
    CHECK(list.asagiri_flat.tex_gens_baked == 1 && list.asagiri_flat.tex_pin_count == 1u &&
          list.asagiri_flat.tex_pins && list.asagiri_flat.tex_pins[0]);
    NvnPinnedTexture* pin = list.asagiri_flat.tex_pins[0];
    CHECK(pin && pin->addr == 0x9100u && pin->native_epoch == 3u && pin->generation == 1003u && pin->refs == 1u);

    /* Publish and detach through the deferred batch: nvn_free_drain -> nvn_oplist_free decrements the pin ref
       with no lock. Hold an extra ref so the decrement is observable. */
    const uint64_t h = nvn_list_publish(&s, &list);
    CHECK(h != 0 && pin->refs == 1u);
    nvn_pinned_texture_retain(pin);
    CHECK(pin->refs == 2u);
    NvnFreeBatch batch = {0};
    nvn_list_unref_batch(&s, h, &batch);
    CHECK(batch.count == 1u && pin->refs == 2u);
    nvn_free_drain(&batch);
    CHECK(pin->refs == 1u);

    /* Immediate nvn_oplist_free path (W29 command_buffer_drop_immediate) decrements the pin ref once. */
    NvnOpList open = {0};
    CHECK(nvn_oplist_append(&open, NVN_OP_BIND_TEXTURE, &bt, sizeof bt));
    CHECK(nvn_oplist_side_append(&open, NVN_OP_BIND_TEXTURE, open.ops - 1u, &nb, sizeof nb));
    nvn_oplist_preserialize(&open);
    nvn_oplist_bake_tex_gens(&open, mock_tex_gen_lookup, &ok_ctx, 9u);
    CHECK(open.asagiri_flat.tex_pin_count == 1u && open.asagiri_flat.tex_pins && open.asagiri_flat.tex_pins[0]);
    NvnPinnedTexture* pin_open = open.asagiri_flat.tex_pins[0];
    CHECK(pin_open && pin_open->refs == 1u);
    nvn_pinned_texture_retain(pin_open);
    nvn_oplist_free(&open);
    CHECK(pin_open->refs == 1u);
    CHECK(!open.asagiri_flat.tex_pins && !open.asagiri_flat.tex_pin_count);

    nvn_pinned_texture_release(pin_open);
    nvn_pinned_texture_release(pin);
    nvn_list_store_free(&s);
    g_nvn_defer_free = saved_defer;
    g_nvn_asagiri_native = saved_native;
}

typedef struct {
    NvnListStore* store;
#ifdef _WIN32
    CRITICAL_SECTION* lock;
#else
    pthread_mutex_t* lock;
#endif
    int worker_id;
} PoolStressCtx;

static void pool_lock(PoolStressCtx* ctx) {
#ifdef _WIN32
    EnterCriticalSection(ctx->lock);
#else
    pthread_mutex_lock(ctx->lock);
#endif
}
static void pool_unlock(PoolStressCtx* ctx) {
#ifdef _WIN32
    LeaveCriticalSection(ctx->lock);
#else
    pthread_mutex_unlock(ctx->lock);
#endif
}

#ifdef _WIN32
static DWORD WINAPI pool_stress_worker(LPVOID arg) {
#else
static void* pool_stress_worker(void* arg) {
#endif
    PoolStressCtx* ctx = arg;
    NvnOpList open = {0};
    const NvnOpBarrier bar = {0x55AAu, 0u};
    for (int iter = 0; iter < 40; iter++) {
        for (int k = 0; k < 300; k++) CHECK(nvn_oplist_append(&open, NVN_OP_BARRIER, &bar, sizeof bar));
        nvn_oplist_preserialize(&open);
        pool_lock(ctx);
        const uint64_t h = nvn_list_publish(ctx->store, &open);
        CHECK(h != 0);
        nvn_list_borrow_open(ctx->store, &open);
        nvn_list_borrow_flat(ctx->store, &open.asagiri_flat);
        pool_unlock(ctx);
        CHECK(open.used == 0 && open.ops == 0 && open.asagiri_flat_state == NVN_FLAT_NONE);
        CHECK(open.asagiri_flat.used == 0 && open.asagiri_flat.ops == 0 && !open.asagiri_flat.tex_gens_baked);
        pool_lock(ctx);
        nvn_list_unref(ctx->store, h);
        pool_unlock(ctx);
    }
    nvn_oplist_free(&open);
    return 0;
}

static void test_wave16_list_pool(void) {
    const int saved = g_nvn_asagiri_native;
    g_nvn_asagiri_native = 1;
    NvnListStore s = {0};
    NvnOpList open = {0};
    const NvnOpBarrier bar = {0x1234u, 0u};
    uint8_t* seen_op_ptrs[32] = {0};
    uint8_t* seen_flat_ptrs[32] = {0};
    uint32_t seen_op_n = 0, seen_flat_n = 0;
    uint32_t reused_op = 0, reused_flat = 0;
    for (int i = 0; i < 100; i++) {
        /* 300 barrier ops = 4800 B (> NVN_LIST_POOL_MIN_BYTES 4096 B, <= 256 KiB). */
        for (int k = 0; k < 300; k++) CHECK(nvn_oplist_append(&open, NVN_OP_BARRIER, &bar, sizeof bar));
        nvn_oplist_preserialize(&open);
        CHECK(open.asagiri_flat_state == NVN_FLAT_READY && open.asagiri_flat.cap >= NVN_LIST_POOL_MIN_BYTES);
        const uint64_t h = nvn_list_publish(&s, &open);
        CHECK(h != 0 && open.data == NULL && open.asagiri_flat.data == NULL);
        nvn_list_unref(&s, h);
        CHECK(s.op_pool_count >= 1u && s.flat_pool_count >= 1u);
        nvn_list_borrow_open(&s, &open);
        nvn_list_borrow_flat(&s, &open.asagiri_flat);
        /* GB2: borrowed list and flat buffer must have zeroed metadata and warm capacities. */
        CHECK(open.data != NULL && open.cap >= NVN_LIST_POOL_MIN_BYTES && open.used == 0 && open.ops == 0 &&
              !open.has_call && !open.has_texture_pool && open.nmarks == 0 &&
              open.asagiri_flat_state == NVN_FLAT_NONE);
        CHECK(open.asagiri_flat.data != NULL && open.asagiri_flat.cap >= NVN_LIST_POOL_MIN_BYTES &&
              open.asagiri_flat.used == 0 && open.asagiri_flat.ops == 0 && !open.asagiri_flat.tex_gens_baked);
        int found_op = 0, found_flat = 0;
        for (uint32_t j = 0; j < seen_op_n; j++)
            if (seen_op_ptrs[j] == open.data) found_op = 1;
        if (found_op) reused_op++;
        else if (seen_op_n < 32u) seen_op_ptrs[seen_op_n++] = open.data;
        for (uint32_t j = 0; j < seen_flat_n; j++)
            if (seen_flat_ptrs[j] == open.asagiri_flat.data) found_flat = 1;
        if (found_flat) reused_flat++;
        else if (seen_flat_n < 32u) seen_flat_ptrs[seen_flat_n++] = open.asagiri_flat.data;
    }
    CHECK(reused_op >= 90u && reused_flat >= 90u);
    nvn_oplist_free(&open);

    /* Oversized (> 256 KiB) list must NOT be pooled on unref. */
    NvnOpList big = {0};
    for (int k = 0; k < 20000; k++) CHECK(nvn_oplist_append(&big, NVN_OP_BARRIER, &bar, sizeof bar));
    CHECK(big.cap > NVN_LIST_POOL_MAX_BYTES);
    nvn_oplist_preserialize(&big);
    CHECK(big.asagiri_flat.cap > NVN_LIST_POOL_MAX_BYTES);
    const uint32_t op_before = s.op_pool_count, flat_before = s.flat_pool_count;
    const uint64_t hb = nvn_list_publish(&s, &big);
    CHECK(hb != 0);
    nvn_list_unref(&s, hb);
    CHECK(s.op_pool_count == op_before && s.flat_pool_count == flat_before);

    /* Concurrent publish/borrow/unref stress under TSan. */
#ifdef _WIN32
    CRITICAL_SECTION lock;
    InitializeCriticalSection(&lock);
    PoolStressCtx c0 = {&s, &lock, 0}, c1 = {&s, &lock, 1};
    HANDLE t0 = CreateThread(NULL, 0, pool_stress_worker, &c0, 0, NULL);
    HANDLE t1 = CreateThread(NULL, 0, pool_stress_worker, &c1, 0, NULL);
    CHECK(t0 != NULL && t1 != NULL);
    WaitForSingleObject(t0, INFINITE);
    WaitForSingleObject(t1, INFINITE);
    CloseHandle(t0);
    CloseHandle(t1);
    DeleteCriticalSection(&lock);
#else
    pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    PoolStressCtx c0 = {&s, &lock, 0}, c1 = {&s, &lock, 1};
    pthread_t t0, t1;
    CHECK(!pthread_create(&t0, NULL, pool_stress_worker, &c0));
    CHECK(!pthread_create(&t1, NULL, pool_stress_worker, &c1));
    CHECK(!pthread_join(t0, NULL) && !pthread_join(t1, NULL));
    pthread_mutex_destroy(&lock);
#endif
    nvn_list_store_free(&s);
    CHECK(s.op_pool_count == 0 && s.flat_pool_count == 0 && s.count == 0);
    g_nvn_asagiri_native = saved;
}

static void test_wave18_side_pool_and_gb2(void) {
    /* T4: NvnNativeSide pool reuse, nvn_side_reset (kills M4), GB2 empty-side publish & preserialize, >256 KiB cap. */
    const int saved = g_nvn_asagiri_native;
    g_nvn_asagiri_native = 1;
    NvnListStore s = {0};

    /* 1. Publish a list with >=512 B side buffer, then unref -> side buffer MUST enter side_pool. */
    NvnOpList l1 = {0};
    NvnOpBindTexture bt = {.stage = 4, .slot = 0, .handle = 0x100};
    NvnNativeBindTexture nb = {.header = {NVN_NATIVE_VERSION, sizeof nb}, .texture = 0x9000, .generation = 7, .resolved = 1};
    for (uint32_t i = 0; i < 20u; i++) {
        CHECK(nvn_oplist_append(&l1, NVN_OP_BIND_TEXTURE, &bt, sizeof bt));
        CHECK(nvn_oplist_side_append(&l1, NVN_OP_BIND_TEXTURE, i, &nb, sizeof nb));
    }
    const NvnNativeSide* orig_side = l1.side;
    CHECK(orig_side != NULL && orig_side->records == 20u && orig_side->cap >= 512u);
    const uint64_t h1 = nvn_list_publish(&s, &l1);
    CHECK(h1 != 0);
    nvn_list_unref(&s, h1);
    CHECK(s.side_pool_count == 1u);

    /* 2. Borrow open list -> MUST reuse exact orig_side pointer, reset to records==0 & bytes==16 (kills M4!). */
    NvnOpList l2 = {0};
    nvn_list_borrow_open(&s, &l2);
    CHECK(s.side_pool_count == 0u && l2.side == orig_side);
    CHECK(l2.side->records == 0u && l2.side->bytes == NVN_SIDE_HEADER_BYTES && l2.side->last_ordinal == 0u);

    /* 3. GB2: Append ONLY non-side ops, preserialize, and publish -> side returned to side_pool, side==NULL, VALID! */
    NvnOpBarrier bar = {.bits = 0x42u};
    CHECK(nvn_oplist_append(&l2, NVN_OP_BARRIER, &bar, sizeof bar));
    nvn_oplist_preserialize(&l2);
    CHECK(l2.asagiri_flat_state == NVN_FLAT_READY && l2.side_state == NVN_SIDE_VALID);
    const uint64_t h2 = nvn_list_publish(&s, &l2);
    CHECK(h2 != 0 && s.side_pool_count == 1u);
    const NvnOpList* pub2 = nvn_list_find(&s, h2);
    CHECK(pub2 != NULL && pub2->side == NULL && pub2->side_state == NVN_SIDE_VALID &&
          pub2->asagiri_flat_state == NVN_FLAT_READY);
    nvn_list_unref(&s, h2);

    /* 4. Borrow again and append a side record at ordinal 0 (tests GB2 side_append empty recycled side!). */
    NvnOpList l3 = {0};
    nvn_list_borrow_open(&s, &l3);
    CHECK(l3.side == orig_side);
    nb.generation = 9u;
    CHECK(nvn_oplist_append(&l3, NVN_OP_BIND_TEXTURE, &bt, sizeof bt));
    CHECK(nvn_oplist_side_append(&l3, NVN_OP_BIND_TEXTURE, 0u, &nb, sizeof nb));
    CHECK(l3.side->records == 1u && l3.side->last_ordinal == 0u);
    nvn_oplist_preserialize(&l3);
    CHECK(l3.asagiri_flat_state == NVN_FLAT_READY && l3.side_state == NVN_SIDE_VALID);
    const uint64_t h3 = nvn_list_publish(&s, &l3);
    CHECK(h3 != 0);
    const NvnOpList* pub3 = nvn_list_find(&s, h3);
    CHECK(pub3 != NULL && pub3->side == orig_side && pub3->side->records == 1u && pub3->side_state == NVN_SIDE_VALID);
    nvn_list_unref(&s, h3);
    CHECK(s.side_pool_count == 1u);

    /* 5. Oversized side (> 256 KiB) MUST be freed, NOT cached in side_pool. */
    NvnOpList lbig = {0};
    for (uint32_t i = 0; i < 9000u; i++) {
        CHECK(nvn_oplist_append(&lbig, NVN_OP_BIND_TEXTURE, &bt, sizeof bt));
        CHECK(nvn_oplist_side_append(&lbig, NVN_OP_BIND_TEXTURE, i, &nb, sizeof nb));
    }
    CHECK(lbig.side && lbig.side->cap > NVN_LIST_POOL_MAX_BYTES);
    const uint64_t hbig = nvn_list_publish(&s, &lbig);
    CHECK(hbig != 0);
    nvn_list_unref(&s, hbig);
    CHECK(s.side_pool_count == 1u); /* still only the small recycled side */

    nvn_list_store_free(&s);
    CHECK(s.side_pool_count == 0u && s.op_pool_count == 0u && s.flat_pool_count == 0u);
    g_nvn_asagiri_native = saved;
}

static void test_owner_claim(void) {
    uint32_t owner = 0;
    const uint32_t a = 11, b = 22;
    CHECK(!nvn_owner_claim(&owner, 0) && owner == 0);      /* self 0 is refused, also when free */
    CHECK(nvn_owner_claim(&owner, a) == 1 && owner == a);  /* A claims */
    CHECK(!nvn_owner_claim(&owner, b) && owner == a);      /* B does not take it from A */
    CHECK(!nvn_owner_claim(&owner, a) && owner == a);      /* the owner never nests */
    nvn_owner_release(&owner);
    CHECK(owner == 0);
    CHECK(nvn_owner_claim(&owner, b) == 1 && owner == b);  /* B claims after the release */
    nvn_owner_release(&owner);
    CHECK(owner == 0);
}

static void test_fixed_recording(void) {
    const int native = g_nvn_asagiri_native, marks = g_nvn_oplist_marks;
    for (unsigned mode = 0; mode < 4; ++mode) {
        g_nvn_asagiri_native = mode & 1;
        g_nvn_oplist_marks = (mode >> 1) & 1;
        NvnOpList l[2] = {0};
        const NvnOpCall call = {123};
        const NvnOpBindState state = {.kind = 7, .words = 2, .w = {11, 19}};
        const NvnOpPool pool = {.pool = 333};
        for (int i = 0; i < 2; ++i) {
            NvnOpList* p = &l[i];
            g_nvn_op_inline = i;
            p->cap = 128;
            p->data = malloc(p->cap);
            memset(p->data, 0xa5, p->cap);
            p->asagiri_flat_state = NVN_FLAT_READY;
            CHECK(nvn_oplist_append(p, NVN_OP_BIND_STATE, &state, sizeof state));
            CHECK(p->used == 40 && p->data[36] == 0 && p->data[37] == 0 && !p->data[38] && !p->data[39]);
            CHECK(p->asagiri_flat_state == (g_nvn_asagiri_native ? NVN_FLAT_NONE : NVN_FLAT_READY));
            CHECK(nvn_oplist_append(p, NVN_OP_CALL, &call, sizeof call));
            CHECK(p->has_call && (g_nvn_oplist_marks ? p->nmarks == 1 && p->marks[0] == 40 : p->marks_lost));
            CHECK(nvn_oplist_append(p, NVN_OP_SET_TEXTURE_POOL, &pool, sizeof pool));
            CHECK(!g_nvn_asagiri_native || (p->has_texture_pool && p->last_texture_pool.pool == 333));
            for (int j = 0; j < 50; ++j) CHECK(nvn_oplist_append(p, NVN_OP_CALL, &call, sizeof call));
            const size_t used = p->used;
            CHECK(!nvn_oplist_append(p, NVN_OP_CALL, NULL, 8) && p->used == used);
            p->used = SIZE_MAX - 8;
            CHECK(!nvn_oplist_append(p, NVN_OP_CALL, &call, sizeof call) && p->used == SIZE_MAX - 8);
            p->used = used;
        }
        CHECK(l[0].used == l[1].used && !memcmp(l[0].data, l[1].data, l[0].used));
        CHECK(l[0].ops == l[1].ops && l[0].nmarks == l[1].nmarks && l[0].marks_lost == l[1].marks_lost);
        if (l[0].nmarks) CHECK(!memcmp(l[0].marks, l[1].marks, l[0].nmarks * sizeof *l[0].marks));
        nvn_oplist_free(&l[0]);
        nvn_oplist_free(&l[1]);
    }
    g_nvn_op_inline = 0;
    g_nvn_asagiri_native = native;
    g_nvn_oplist_marks = marks;
}

static void test_w27_sync_flag_summary(void) {
    int bad = 0;
    CHECK(nvn_w27_flag_parse(NULL, &bad) == 1 && !bad);
    CHECK(nvn_w27_flag_parse("0", &bad) == 0 && !bad);
    CHECK(nvn_w27_flag_parse("1", &bad) == 1 && !bad);
    CHECK(nvn_w27_flag_parse("", &bad) == 0 && bad == 1);
    CHECK(nvn_w27_flag_parse("2", &bad) == 0 && bad == 1);
    CHECK(nvn_w27_flag_parse("01", &bad) == 0 && bad == 1);

    NvnListStore store = {0};
    NvnOpList l = {0};
    const NvnOpViewport vp = {0};
    CHECK(nvn_oplist_append(&l, NVN_OP_SET_VIEWPORT, &vp, sizeof vp));
    const uint64_t h_clean = nvn_list_publish(&store, &l);
    CHECK(h_clean && nvn_list_find(&store, h_clean)->has_sync == 0);

    const NvnOpFenceSync fs = {.sync = 0x1000, .generation = 1, .condition = 0, .flags = 1};
    CHECK(nvn_oplist_append(&l, NVN_OP_FENCE_SYNC, &fs, sizeof fs));
    const uint64_t h_fence = nvn_list_publish(&store, &l);
    CHECK(h_fence && nvn_list_find(&store, h_fence)->has_sync == 1);

    const NvnOpWaitSync ws = {.sync = 0x1000, .generation = 1};
    CHECK(nvn_oplist_append(&l, NVN_OP_WAIT_SYNC, &ws, sizeof ws));
    const uint64_t h_wait = nvn_list_publish(&store, &l);
    CHECK(h_wait && nvn_list_find(&store, h_wait)->has_sync == 1);

    /* Nested CALL of clean leaf stays has_sync == 0; CALL of sync child propagates has_sync == 1. */
    const NvnOpCall call_clean = {h_clean};
    CHECK(nvn_oplist_append(&l, NVN_OP_CALL, &call_clean, sizeof call_clean));
    const uint64_t h_parent_clean = nvn_list_publish(&store, &l);
    CHECK(h_parent_clean && nvn_list_find(&store, h_parent_clean)->has_sync == 0);

    const NvnOpCall call_fence = {h_fence};
    CHECK(nvn_oplist_append(&l, NVN_OP_CALL, &call_clean, sizeof call_clean));
    CHECK(nvn_oplist_append(&l, NVN_OP_CALL, &call_fence, sizeof call_fence));
    const uint64_t h_parent_sync = nvn_list_publish(&store, &l);
    CHECK(h_parent_sync && nvn_list_find(&store, h_parent_sync)->has_sync == 1);

    /* Deep chain of clean lists becomes conservative has_sync == 1 at NVN_CALL_DEPTH_MAX. */
    uint64_t cur = h_clean;
    for (uint32_t d = 1; d <= NVN_CALL_DEPTH_MAX; d++) {
        const NvnOpCall c = {cur};
        CHECK(nvn_oplist_append(&l, NVN_OP_CALL, &c, sizeof c));
        cur = nvn_list_publish(&store, &l);
        const NvnOpList* pl = nvn_list_find(&store, cur);
        CHECK(pl != NULL);
        if (d < NVN_CALL_DEPTH_MAX) CHECK(pl->has_sync == 0 && pl->call_depth == d);
        else CHECK(pl->has_sync == 1 && pl->call_depth == NVN_CALL_DEPTH_MAX);
    }
    const NvnOpCall over = {cur};
    CHECK(nvn_oplist_append(&l, NVN_OP_CALL, &over, sizeof over));
    const uint64_t h_over = nvn_list_publish(&store, &l);
    CHECK(h_over && nvn_list_find(&store, h_over)->has_sync == 1);

    nvn_list_store_free(&store);
}

static void test_w28_call_batch(void) {
    int bad = 0;
    CHECK(nvn_w28_flag_parse(NULL, &bad) == 1 && !bad);
    CHECK(nvn_w28_flag_parse("0", &bad) == 0 && !bad);
    CHECK(nvn_w28_flag_parse("1", &bad) == 1 && !bad);
    CHECK(nvn_w28_flag_parse("", &bad) == 0 && bad == 1);
    CHECK(nvn_w28_flag_parse("2", &bad) == 0 && bad == 1);
    CHECK(nvn_w28_flag_parse("01", &bad) == 0 && bad == 1);

    const int saved_marks = g_nvn_oplist_marks, saved_native = g_nvn_asagiri_native;
    g_nvn_oplist_marks = 1;
    g_nvn_asagiri_native = 1;
    CHECK(offsetof(NvnListSlot, list) == 64u);

    NvnListStore store = {0};
    CHECK(nvn_list_enable_pin(&store));
    NvnOpList l = {0};
    const NvnOpViewport vp = {0};
    CHECK(nvn_oplist_append(&l, NVN_OP_SET_VIEWPORT, &vp, sizeof vp));
    const uint64_t h0 = nvn_list_publish(&store, &l);
    const NvnOpPool p1 = {.pool = 0xA000, .generation = 3, .native_epoch = 7};
    CHECK(nvn_oplist_append(&l, NVN_OP_SET_TEXTURE_POOL, &p1, sizeof p1));
    const uint64_t h1 = nvn_list_publish(&store, &l);
    const NvnOpPool p2 = {.pool = 0xB000, .generation = 4, .native_epoch = 9};
    CHECK(nvn_oplist_append(&l, NVN_OP_SET_TEXTURE_POOL, &p2, sizeof p2));
    const uint64_t h2 = nvn_list_publish(&store, &l);

    NvnListSlot* s0 = store.slot[((uint32_t)h0 >> 1) - 1u];
    NvnListSlot* s1 = store.slot[((uint32_t)h1 >> 1) - 1u];
    NvnListSlot* s2 = store.slot[((uint32_t)h2 >> 1) - 1u];

    /* 1. Duplicate coalescing + last pool summary. */
    const uint64_t dup_handles[6] = {h0, h0, h0, h1, h2, h2};
    uint32_t pinned = 0;
    NvnPinBatchSummary sum = {0};
    CHECK(nvn_list_try_pin_batch(&store, dup_handles, 6, &pinned, &sum) == 1);
    CHECK(pinned == 6 && sum.has_pool && sum.last_pool.pool == 0xB000 && sum.last_pool.generation == 4);
    CHECK((uint32_t)nvn_list_slot_state(&store, s0) == 4u);
    CHECK((uint32_t)nvn_list_slot_state(&store, s1) == 2u);
    CHECK((uint32_t)nvn_list_slot_state(&store, s2) == 3u);

    /* Batch op append writes identical CALL stream + marks in one reservation. */
    NvnOpList batch_list = {0};
    CHECK(nvn_oplist_append_calls_batch(&batch_list, dup_handles, 6));
    CHECK(batch_list.ops == 6 && batch_list.has_call && batch_list.nmarks == 6 && !batch_list.marks_lost);
    size_t pos = 0;
    NvnOpHeader hdr;
    const void* payload;
    for (uint32_t i = 0; i < 6; i++) {
        CHECK(batch_list.marks[i] == pos);
        CHECK(nvn_oplist_next(&batch_list, &pos, &hdr, &payload));
        CHECK(hdr.code == NVN_OP_CALL && hdr.bytes == sizeof(NvnOpCall));
        NvnOpCall c;
        memcpy(&c, payload, sizeof c);
        CHECK(c.handle == dup_handles[i]);
    }
    CHECK(!nvn_oplist_next(&batch_list, &pos, &hdr, &payload));
    static P2Block profile;
    p2_local.block = &profile;
    p2_begin(&p2_local);
    NvnOpList profiled = {0};
    CHECK(nvn_oplist_append_calls_batch(&profiled, dup_handles, 6));
    CHECK(profile.v.operations[P2_APPEND] == 6 && profile.v.bytes == 6 * sizeof(NvnOpCall));
    CHECK(profiled.used == batch_list.used && !memcmp(profiled.data, batch_list.data, batch_list.used));
    p2_local = (P2Local){0};
    nvn_oplist_free(&profiled);
    nvn_oplist_free(&batch_list);
    for (uint32_t i = 0; i < 6; i++) nvn_list_unref(&store, dup_handles[i]);
    CHECK((uint32_t)nvn_list_slot_state(&store, s0) == 1u);
    CHECK((uint32_t)nvn_list_slot_state(&store, s1) == 1u);
    CHECK((uint32_t)nvn_list_slot_state(&store, s2) == 1u);

    /* 2. Partial miss after duplicate run reports exact pinned prefix for rollback. */
    const uint64_t bad_handles[4] = {h0, h0, 0xdeadbeef00000002ull, h1};
    CHECK(nvn_list_try_pin_batch(&store, bad_handles, 4, &pinned, &sum) == 0);
    CHECK(pinned == 2);
    CHECK((uint32_t)nvn_list_slot_state(&store, s0) == 3u);
    CHECK((uint32_t)nvn_list_slot_state(&store, s1) == 1u);
    for (uint32_t i = 0; i < pinned; i++) nvn_list_unref(&store, bad_handles[i]);
    CHECK((uint32_t)nvn_list_slot_state(&store, s0) == 1u);

    /* 3. Deep chain (call_depth >= NVN_CALL_DEPTH_MAX) on final duplicate run returns 0 with full rollback count. */
    uint64_t deep = h0;
    for (uint32_t d = 0; d < NVN_CALL_DEPTH_MAX; d++) {
        NvnOpList step = {0};
        const NvnOpCall call = {deep};
        CHECK(nvn_list_ref(&store, deep));
        CHECK(nvn_oplist_append(&step, NVN_OP_CALL, &call, sizeof call));
        const uint64_t next = nvn_list_publish(&store, &step);
        if (d > 0) nvn_list_unref(&store, deep);
        deep = next;
    }
    const uint64_t deep_handles[3] = {h1, deep, deep};
    CHECK(nvn_list_try_pin_batch(&store, deep_handles, 3, &pinned, &sum) == 0);
    CHECK(pinned == 3);
    for (uint32_t i = 0; i < pinned; i++) nvn_list_unref(&store, deep_handles[i]);
    CHECK((uint32_t)nvn_list_slot_state(&store, s1) == 1u);
    nvn_list_unref(&store, deep);

    nvn_list_unref(&store, h0);
    nvn_list_unref(&store, h1);
    nvn_list_unref(&store, h2);
    nvn_list_store_free(&store);
    g_nvn_oplist_marks = saved_marks;
    g_nvn_asagiri_native = saved_native;
}

int main(void) {
    test_fixed_recording();
    test_append_next();
    test_append_refused();
    test_native_block_alignment();
    test_update_uniform_limit();
    test_bind_texture();
    test_bind_buffer();
    test_bind_state();
    test_draw_path_ops();
    test_vertex_state_and_depth_ops();
    test_gpu_ops();
    test_u2_event_and_sync_ops();
    test_growth();
    test_handles();
    test_find_pointer_stable();
    test_call_release();
    test_oplist_copy();
    test_oplist_copy_atomic_rollback();
    test_oplist_copy_side_ordinals();
    test_walk_pool_calls();
    test_walk_pool_calls_bytes();
    test_walk_pool_calls_after_failed_copy();
    test_pool_tracker();
    test_pool_track_preserves_native_epoch();
    test_deep_chain();
    test_many_lists();
    test_asagiri_serialize_call();
    test_asagiri_serialize_nested_chain();
    test_asagiri_serialize_dead_call();
    test_asagiri_serialize_depth_limit();
    test_asagiri_serialize_side_blocks();
    test_flat_lists();
    test_asagiri_serialize_op_budget();
    test_asagiri_serialize_list_segs();
    test_wave14_bake_and_chunks();
    test_baked_pin_release_lock_free();
    test_wave16_list_pool();
    test_wave18_side_pool_and_gb2();
    test_owner_claim();
    test_w27_sync_flag_summary();
    test_w28_call_batch();
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("nvn_cmdlist: ok\n");
    return 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The replay chunk packet (gpu/chunk_packet.c): the lazy headers, the ordered stream, the check, growth, the count
   rule and the chunk end. */
#include "nx/gpu/chunk_packet.h"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                     \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

typedef struct {
    uint32_t r3d[CHUNK_R3D_WORDS];
    uint64_t cbind[CHUNK_CB_STAGES][CHUNK_CB_SLOTS];
    uint32_t cbind_size[CHUNK_CB_STAGES][CHUNK_CB_SLOTS];
} State;

static ChunkChannelRef ref_for(State* s, uint32_t channel) {
    ChunkChannelRef ref = {channel, s->r3d, &s->cbind[0][0], &s->cbind_size[0][0]};
    return ref;
}

static void test_reset_and_headers(void) {
    static State s, t;
    memset(&s, 0, sizeof s);
    memset(&t, 0, sizeof t);
    chunk_packet_configure(1);
    CHECK(chunk_packet_header_count() == 0);
    CHECK(chunk_packet_event_count() == 0);

    s.r3d[0x123] = 0xAB;
    const ChunkChannelRef a = ref_for(&s, 7);
    CHECK(chunk_packet_method(&a, 0x100, 0x55));
    CHECK(chunk_packet_header_count() == 1);
    CHECK(chunk_packet_event_count() == 1);
    const ChunkChannelState* h = chunk_packet_header_at(0);
    CHECK(h && h->channel == 7);
    CHECK(h && h->r3d[0x123] == 0xAB);
    CHECK(h && h->r3d[0x100] == 0); /* taken before the write applied */
    CHECK(chunk_packet_method(&a, 0x101, 0x66));
    CHECK(chunk_packet_header_count() == 1); /* a header is taken once */

    t.r3d[0] = 0x77;
    const ChunkChannelRef b = ref_for(&t, 8);
    CHECK(chunk_packet_method(&b, 0x200, 0x88));
    CHECK(chunk_packet_header_count() == 2);
    CHECK(chunk_packet_header_at(1) && chunk_packet_header_at(1)->channel == 8);
    CHECK(chunk_packet_header_at(1) && chunk_packet_header_at(1)->r3d[0] == 0x77);

    chunk_packet_reset();
    CHECK(chunk_packet_header_count() == 0);
    CHECK(chunk_packet_event_count() == 0);
}

static void test_stream_order(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_configure(1);
    const ChunkChannelRef a = ref_for(&s, 3);
    CHECK(chunk_packet_method(&a, 0x10, 0xA));
    CHECK(chunk_packet_bind(&a, 2, 3, 0x1122334455667788ull, 0x99));
    CHECK(chunk_packet_draw(&a, 1, 2, 3, 4, 5, 6, 7));
    CHECK(chunk_packet_gpu_op(&a, 0x42));
    CHECK(chunk_packet_event_count() == 4);

    ChunkEvent e;
    CHECK(chunk_packet_event_at(0, &e));
    CHECK(e.kind == CHUNK_EV_METHOD && e.u.method.channel == 3 && e.u.method.method == 0x10 && e.u.method.value == 0xA);
    CHECK(chunk_packet_event_at(1, &e));
    CHECK(e.kind == CHUNK_EV_BIND && e.u.bind.stage == 2 && e.u.bind.slot == 3 &&
          e.u.bind.address == 0x1122334455667788ull && e.u.bind.size == 0x99);
    CHECK(chunk_packet_event_at(2, &e));
    CHECK(e.kind == CHUNK_EV_DRAW && e.u.draw.indexed == 1 && e.u.draw.topology == 2 && e.u.draw.first == 3 &&
          e.u.draw.count == 4 && e.u.draw.base_vertex == 5 && e.u.draw.base_instance == 6 && e.u.draw.instances == 7);
    CHECK(chunk_packet_event_at(3, &e));
    CHECK(e.kind == CHUNK_EV_GPU_OP && e.u.gpu_op.channel == 3 && e.u.gpu_op.op == 0x42);
    CHECK(!chunk_packet_event_at(4, &e));
}

static void test_apply_and_check(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_configure(2);
    s.r3d[0x100] = 0x111;
    const ChunkChannelRef a = ref_for(&s, 5);
    CHECK(chunk_packet_method(&a, 0x100, 0x222));
    CHECK(chunk_packet_method(&a, 0x101, 0x333));
    CHECK(chunk_packet_method(&a, 0x101, 0x444)); /* the last write of a method wins */
    s.r3d[0x100] = 0x222;
    s.r3d[0x101] = 0x444;
    ChunkMismatch mismatch;
    CHECK(chunk_packet_check(&a, &mismatch) == 1);
    CHECK(!mismatch.present);

    s.r3d[0x101] = 0x555;
    CHECK(chunk_packet_check(&a, &mismatch) == 0);
    CHECK(mismatch.present);
    CHECK(mismatch.method == 0x101);
    CHECK(mismatch.expected == 0x444);
    CHECK(mismatch.actual == 0x555);
    CHECK(mismatch.entries == 3);
}

static void test_growth(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_configure(1);
    const ChunkChannelRef a = ref_for(&s, 1);
    for (uint32_t i = 0; i < 500; i++) CHECK(chunk_packet_method(&a, i, i + 1));
    CHECK(chunk_packet_event_count() == 500);
    CHECK(chunk_packet_header_count() == 1);
    ChunkEvent e;
    CHECK(chunk_packet_event_at(499, &e));
    CHECK(e.u.method.method == 499 && e.u.method.value == 500);
}

static void test_count_rule(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_configure(1);
    const ChunkChannelRef a = ref_for(&s, 2);
    for (uint32_t i = 0; i < 100; i++) CHECK(chunk_packet_method(&a, i, i));
    CHECK(chunk_packet_items() == 0); /* method writes do not count */
    for (uint32_t i = 0; i < CHUNK_MAX_ITEMS - 1; i++) CHECK(chunk_packet_draw(&a, 0, 0, i, 1, 0, 0, 1));
    CHECK(chunk_packet_items() == CHUNK_MAX_ITEMS - 1);
    CHECK(chunk_packet_gpu_op(&a, 1));
    CHECK(chunk_packet_items() == CHUNK_MAX_ITEMS);
}

static void test_levels(void) {
    chunk_packet_configure(3);
    CHECK(chunk_packet_capture());
    CHECK(!chunk_packet_check_on());
    CHECK(!chunk_packet_count_cut_on());

    chunk_packet_configure(1);
    CHECK(chunk_packet_count_cut_on());

    chunk_packet_configure(2);
    CHECK(chunk_packet_count_cut_on());

    chunk_packet_configure(0);
    CHECK(!chunk_packet_capture());
    CHECK(!chunk_packet_check_on());
    CHECK(!chunk_packet_count_cut_on());

    chunk_packet_configure(4);
    CHECK(!chunk_packet_capture());
    CHECK(!chunk_packet_check_on());
    CHECK(!chunk_packet_count_cut_on());
}

static void test_time_cut(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_configure(1);
    const ChunkChannelRef a = ref_for(&s, 4);
    CHECK(chunk_packet_method(&a, 1, 2));
    chunk_packet_end(CHUNK_CUT_TIME);
    CHECK(chunk_packet_window()->cuts[CHUNK_CUT_TIME] == 1);
}

/* a cut stored by another thread ends the chunk before the next event, and only once */
static void test_deferred_cut(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_configure(1);
    const ChunkChannelRef a = ref_for(&s, 5);
    CHECK(chunk_packet_method(&a, 1, 2));
    CHECK(chunk_packet_method(&a, 2, 3));
    chunk_packet_defer_cut(CHUNK_CUT_READBACK);
    CHECK(chunk_packet_method(&a, 3, 4));
    CHECK(chunk_packet_event_count() == 1);
    CHECK(chunk_packet_method(&a, 4, 5));
    CHECK(chunk_packet_event_count() == 2);
    CHECK(chunk_packet_window()->cuts[CHUNK_CUT_READBACK] == 1);
}

static void test_chunk_end(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_configure(1);
    const ChunkChannelRef a = ref_for(&s, 9);
    CHECK(chunk_packet_method(&a, 1, 2));
    CHECK(chunk_packet_method(&a, 3, 4));
    CHECK(chunk_packet_draw(&a, 0, 5, 6, 7, 8, 9, 10));
    CHECK(chunk_packet_gpu_op(&a, 11));
    CHECK(chunk_packet_event_count() == 4);
    chunk_packet_end(CHUNK_CUT_FINISH);
    CHECK(chunk_packet_event_count() == 0);
    CHECK(chunk_packet_header_count() == 0);

    const ChunkPacketWindow* w = chunk_packet_window();
    CHECK(w->chunks == 1);
    CHECK(w->cuts[CHUNK_CUT_FINISH] == 1);
    CHECK(w->entries_sum == 4);
    CHECK(w->draws_sum == 1);
    CHECK(w->gpu_ops_sum == 1);
    CHECK(w->bytes_sum ==
          sizeof(ChunkChannelState) + (2 * CHUNK_METHOD_WORDS + CHUNK_DRAW_WORDS + CHUNK_GPU_OP_WORDS) * sizeof(uint32_t));

    CHECK(chunk_packet_method(&a, 12, 13));
    CHECK(chunk_packet_header_count() == 1);
    CHECK(chunk_packet_event_count() == 1);
    CHECK(chunk_packet_window()->chunks == 1); /* the window's totals stay after the chunk end */
}

static int s_log_lines;

static void count_line(const char* line) {
    (void)line;
    s_log_lines++;
}

static void test_method_words(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_configure(1);
    const ChunkChannelRef a = ref_for(&s, 1);
    CHECK(chunk_packet_word_count() == 0);
    CHECK(chunk_packet_method(&a, 0x10, 0xA));
    CHECK(chunk_packet_word_count() == CHUNK_METHOD_WORDS);
    CHECK(chunk_packet_word_count() * sizeof(uint32_t) == 8);
    CHECK(chunk_packet_method(&a, 0x11, 0xB));
    CHECK(chunk_packet_word_count() == 2 * CHUNK_METHOD_WORDS);
    CHECK(chunk_packet_event_count() == 2);
}

static void test_field_overflow(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_set_logger(count_line);
    s_log_lines = 0;

    chunk_packet_configure(1);
    const ChunkChannelRef bad_channel = ref_for(&s, 1u << CHUNK_TAG_CHANNEL_BITS);
    CHECK(!chunk_packet_method(&bad_channel, 0x10, 1));
    CHECK(!chunk_packet_capture());
    CHECK(s_log_lines == 1);
    CHECK(chunk_packet_event_count() == 0);
    CHECK(chunk_packet_word_count() == 0);

    const ChunkChannelRef a = ref_for(&s, 0);
    chunk_packet_configure(1);
    s_log_lines = 0;
    CHECK(!chunk_packet_method(&a, 1u << CHUNK_TAG_METHOD_BITS, 1));
    CHECK(!chunk_packet_capture());
    CHECK(s_log_lines == 1);

    chunk_packet_configure(1);
    s_log_lines = 0;
    CHECK(!chunk_packet_bind(&a, 1u << CHUNK_TAG_STAGE_BITS, 0, 0, 0));
    CHECK(!chunk_packet_capture());
    CHECK(s_log_lines == 1);

    chunk_packet_configure(1);
    s_log_lines = 0;
    CHECK(!chunk_packet_bind(&a, 0, 1u << CHUNK_TAG_SLOT_BITS, 0, 0));
    CHECK(!chunk_packet_capture());
    CHECK(s_log_lines == 1);

    chunk_packet_set_logger(NULL);
}

int main(void) {
    test_reset_and_headers();
    test_stream_order();
    test_apply_and_check();
    test_growth();
    test_count_rule();
    test_levels();
    test_time_cut();
    test_deferred_cut();
    test_chunk_end();
    test_method_words();
    test_field_overflow();
    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("chunk_packet: all checks passed\n");
    return 0;
}

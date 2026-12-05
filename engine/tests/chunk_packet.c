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
    uint32_t dirty;
} State;

static ChunkChannelRef ref_for(State* s, uint32_t channel) {
    ChunkChannelRef ref = {channel, s->r3d, &s->cbind[0][0], &s->cbind_size[0][0], s->dirty};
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
    CHECK(chunk_packet_method(&a, 0x100, 0x55, 0));
    CHECK(chunk_packet_header_count() == 1);
    CHECK(chunk_packet_event_count() == 1);
    const ChunkChannelState* h = chunk_packet_header_at(0);
    CHECK(h && h->channel == 7);
    CHECK(h && h->r3d[0x123] == 0xAB);
    CHECK(h && h->r3d[0x100] == 0); /* taken before the write applied */
    CHECK(chunk_packet_method(&a, 0x101, 0x66, 0));
    CHECK(chunk_packet_header_count() == 1); /* a header is taken once */

    t.r3d[0] = 0x77;
    const ChunkChannelRef b = ref_for(&t, 8);
    CHECK(chunk_packet_method(&b, 0x200, 0x88, 0));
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
    CHECK(chunk_packet_method(&a, 0x10, 0xA, 0));
    CHECK(chunk_packet_bind(&a, 2, 3, 0x1122334455667788ull, 0x99));
    CHECK(chunk_packet_draw(&a, 1, 2, 3, 4, 5, 6, 7, NULL));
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
    CHECK(chunk_packet_method(&a, 0x100, 0x222, 0));
    CHECK(chunk_packet_method(&a, 0x101, 0x333, 0));
    CHECK(chunk_packet_method(&a, 0x101, 0x444, 0)); /* the last write of a method wins */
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
    for (uint32_t i = 0; i < 500; i++) CHECK(chunk_packet_method(&a, i, i + 1, 0));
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
    for (uint32_t i = 0; i < 100; i++) CHECK(chunk_packet_method(&a, i, i, 0));
    CHECK(chunk_packet_items() == 0); /* method writes do not count */
    for (uint32_t i = 0; i < CHUNK_MAX_ITEMS - 1; i++) CHECK(chunk_packet_draw(&a, 0, 0, i, 1, 0, 0, 1, NULL));
    CHECK(chunk_packet_items() == CHUNK_MAX_ITEMS - 1);
    CHECK(chunk_packet_gpu_op(&a, 1));
    CHECK(chunk_packet_items() == CHUNK_MAX_ITEMS);
}

static void test_levels(void) {
    chunk_packet_configure(3);
    CHECK(chunk_packet_capture());
    CHECK(!chunk_packet_check_on());
    CHECK(!chunk_packet_count_cut_on());
    CHECK(!chunk_packet_view_on());
    CHECK(!chunk_packet_view_check_on());

    chunk_packet_configure(1);
    CHECK(chunk_packet_count_cut_on());

    chunk_packet_configure(2);
    CHECK(chunk_packet_count_cut_on());

    chunk_packet_configure(0);
    CHECK(!chunk_packet_capture());
    CHECK(!chunk_packet_check_on());
    CHECK(!chunk_packet_count_cut_on());
    CHECK(!chunk_packet_view_on());
    CHECK(!chunk_packet_view_check_on());

    chunk_packet_configure(4);
    CHECK(chunk_packet_capture());
    CHECK(chunk_packet_view_on());
    CHECK(!chunk_packet_view_check_on());
    CHECK(!chunk_packet_check_on());
    CHECK(!chunk_packet_count_cut_on());

    chunk_packet_configure(5);
    CHECK(chunk_packet_capture());
    CHECK(chunk_packet_view_on());
    CHECK(chunk_packet_view_check_on());
    CHECK(!chunk_packet_check_on());
    CHECK(!chunk_packet_count_cut_on());

    chunk_packet_configure(6);
    CHECK(!chunk_packet_capture());
    CHECK(!chunk_packet_view_on());
    CHECK(!chunk_packet_view_check_on());
}

static void test_time_cut(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_configure(1);
    const ChunkChannelRef a = ref_for(&s, 4);
    CHECK(chunk_packet_method(&a, 1, 2, 0));
    chunk_packet_end(CHUNK_CUT_TIME);
    CHECK(chunk_packet_window()->cuts[CHUNK_CUT_TIME] == 1);
}

/* a cut stored by another thread ends the chunk before the next event, and only once */
static void test_deferred_cut(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_configure(1);
    const ChunkChannelRef a = ref_for(&s, 5);
    CHECK(chunk_packet_method(&a, 1, 2, 0));
    CHECK(chunk_packet_method(&a, 2, 3, 0));
    chunk_packet_defer_cut(CHUNK_CUT_READBACK);
    CHECK(chunk_packet_method(&a, 3, 4, 0));
    CHECK(chunk_packet_event_count() == 1);
    CHECK(chunk_packet_method(&a, 4, 5, 0));
    CHECK(chunk_packet_event_count() == 2);
    CHECK(chunk_packet_window()->cuts[CHUNK_CUT_READBACK] == 1);
}

static void test_chunk_end(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_configure(1);
    const ChunkChannelRef a = ref_for(&s, 9);
    CHECK(chunk_packet_method(&a, 1, 2, 0));
    CHECK(chunk_packet_method(&a, 3, 4, 0));
    CHECK(chunk_packet_draw(&a, 0, 5, 6, 7, 8, 9, 10, NULL));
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

    CHECK(chunk_packet_method(&a, 12, 13, 0));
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
    CHECK(chunk_packet_method(&a, 0x10, 0xA, 0));
    CHECK(chunk_packet_word_count() == CHUNK_METHOD_WORDS);
    CHECK(chunk_packet_word_count() * sizeof(uint32_t) == 8);
    CHECK(chunk_packet_method(&a, 0x11, 0xB, 0));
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
    CHECK(!chunk_packet_method(&bad_channel, 0x10, 1, 0));
    CHECK(!chunk_packet_capture());
    CHECK(s_log_lines == 1);
    CHECK(chunk_packet_event_count() == 0);
    CHECK(chunk_packet_word_count() == 0);

    const ChunkChannelRef a = ref_for(&s, 0);
    chunk_packet_configure(1);
    s_log_lines = 0;
    CHECK(!chunk_packet_method(&a, 1u << CHUNK_TAG_METHOD_BITS, 1, 0));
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

static void test_dirty_field(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_configure(1);
    const ChunkChannelRef a = ref_for(&s, 1);
    CHECK(chunk_packet_method(&a, 1, 1, 0));
    CHECK(chunk_packet_method(&a, 2, 2, 0x01));
    CHECK(chunk_packet_method(&a, 3, 3, 0x80));
    ChunkEvent e;
    CHECK(chunk_packet_event_at(0, &e));
    CHECK(e.u.method.dirty == 0);
    CHECK(chunk_packet_event_at(1, &e));
    CHECK(e.u.method.dirty == 0x01);
    CHECK(chunk_packet_event_at(2, &e));
    CHECK(e.u.method.dirty == 0x80);

    chunk_packet_configure(1);
    CHECK(!chunk_packet_method(&a, 4, 4, 0x100)); /* 8 bits hold the groups, not more */
    CHECK(!chunk_packet_capture());
    CHECK(chunk_packet_event_count() == 0);
}

static void test_header_dirty(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_configure(1);
    s.dirty = 0x25;
    const ChunkChannelRef a = ref_for(&s, 2);
    CHECK(chunk_packet_method(&a, 1, 1, 0x01));
    const ChunkChannelState* h = chunk_packet_header_at(0);
    CHECK(h && h->dirty == 0x25); /* the live pending bits at the header, before this write's */
}

static void test_view_sync(void) {
    static State s;
    static ChunkView v;
    memset(&s, 0, sizeof s);
    memset(&v, 0, sizeof v);
    chunk_packet_configure(4);
    s.r3d[0x10] = 0xAA;
    s.dirty = 0x40;
    const ChunkChannelRef a = ref_for(&s, 3);
    CHECK(chunk_packet_method(&a, 0x10, 0x11, 0x01));
    CHECK(chunk_packet_method(&a, 0x20, 0x22, 0x80));
    CHECK(chunk_packet_bind(&a, 1, 2, 0x123456789ABCull, 0x40));
    CHECK(chunk_packet_draw(&a, 0, 0, 0, 1, 0, 0, 1, NULL));
    chunk_packet_view_sync(&v, 3);
    CHECK(v.gen == chunk_packet_generation());
    CHECK(v.channel == 3);
    CHECK(v.r3d[0x10] == 0x11);
    CHECK(v.r3d[0x20] == 0x22);
    CHECK(v.cbind[1][2] == 0x123456789ABCull);
    CHECK(v.cbind_size[1][2] == 0x40);
    CHECK(v.dirty == (0x40 | 0x01 | 0x80));
    CHECK(v.cursor == chunk_packet_word_count());

    /* a second sync applies only the new events; a method written twice keeps the last value */
    CHECK(chunk_packet_method(&a, 0x20, 0x33, 0x02));
    chunk_packet_view_sync(&v, 3);
    CHECK(v.r3d[0x20] == 0x33);
    CHECK(v.dirty == (0x40 | 0x01 | 0x80 | 0x02));
}

static void test_view_channel(void) {
    static State s, t;
    static ChunkView v;
    memset(&s, 0, sizeof s);
    memset(&t, 0, sizeof t);
    memset(&v, 0, sizeof v);
    chunk_packet_configure(4);
    const ChunkChannelRef a = ref_for(&s, 3);
    CHECK(chunk_packet_method(&a, 0x10, 0x11, 0x01));
    t.r3d[0x30] = 0x77;
    t.dirty = 0x10;
    const ChunkChannelRef b = ref_for(&t, 5);
    CHECK(chunk_packet_method(&b, 0x30, 0x88, 0x04));
    CHECK(chunk_packet_method(&a, 0x40, 0x99, 0x08)); /* another channel's event */
    chunk_packet_view_sync(&v, 5);
    CHECK(v.channel == 5);
    CHECK(v.r3d[0x30] == 0x88);
    CHECK(v.r3d[0x40] == 0); /* the other channel's write stays out */
    CHECK(v.dirty == (0x10 | 0x04));

    chunk_packet_view_sync(&v, 3); /* back: its own header, then its events */
    CHECK(v.channel == 3);
    CHECK(v.r3d[0x10] == 0x11);
    CHECK(v.r3d[0x40] == 0x99);
    CHECK(v.dirty == (0x01 | 0x08));
}

static void test_view_generation(void) {
    static State s;
    static ChunkView v;
    memset(&s, 0, sizeof s);
    memset(&v, 0, sizeof v);
    chunk_packet_configure(4);
    const ChunkChannelRef a = ref_for(&s, 0);
    CHECK(chunk_packet_method(&a, 1, 1, 0));
    chunk_packet_view_sync(&v, 0);
    const uint32_t gen = chunk_packet_generation();
    CHECK(v.gen == gen);

    s.r3d[1] = 0x10;
    chunk_packet_end(CHUNK_CUT_FINISH); /* a new chunk: the generation moves */
    CHECK(chunk_packet_generation() != gen);
    CHECK(chunk_packet_method(&a, 2, 2, 0));
    chunk_packet_view_sync(&v, 0);
    CHECK(v.gen == chunk_packet_generation());
    CHECK(v.r3d[1] == 0x10); /* the new header */
    CHECK(v.r3d[2] == 2);
}

/* a replaced channel object gets a new header after the cut: the view is the new state, not the old header */
static void test_channel_replace(void) {
    static State s, t;
    static ChunkView v;
    memset(&s, 0, sizeof s);
    memset(&t, 0, sizeof t);
    memset(&v, 0, sizeof v);
    chunk_packet_configure(4);

    s.r3d[0x100] = 0xAAAA;
    s.cbind[1][2] = 0x1111222233334444ull;
    s.cbind_size[1][2] = 0x40;
    const ChunkChannelRef a = ref_for(&s, 6);
    CHECK(chunk_packet_method(&a, 0x10, 0x11, 0)); /* the old object's header and one event */
    chunk_packet_end(CHUNK_CUT_CHANNEL);
    CHECK(chunk_packet_window()->cuts[CHUNK_CUT_CHANNEL] == 1);
    CHECK(chunk_packet_header_count() == 0);

    t.r3d[0x100] = 0xBBBB; /* another object for the same id: other registers and binds */
    t.cbind[1][2] = 0x5555666677778888ull;
    t.cbind_size[1][2] = 0x80;
    const ChunkChannelRef b = ref_for(&t, 6);
    CHECK(chunk_packet_method(&b, 0x200, 0x33, 0));
    t.r3d[0x200] = 0x33; /* its live state after the event */
    CHECK(chunk_packet_header_count() == 1);
    CHECK(chunk_packet_header_at(0) && chunk_packet_header_at(0)->r3d[0x100] == 0xBBBB);
    CHECK(chunk_packet_header_at(0) && chunk_packet_header_at(0)->cbind[1][2] == 0x5555666677778888ull);

    chunk_packet_view_sync(&v, 6);
    CHECK(v.channel == 6);
    CHECK(v.r3d[0x100] == 0xBBBB);
    CHECK(v.r3d[0x200] == 0x33);
    CHECK(v.cbind[1][2] == 0x5555666677778888ull);
    CHECK(v.cbind_size[1][2] == 0x80);
}

static void view_from_state(ChunkView* v, const State* s, uint32_t channel) {
    memset(v, 0, sizeof *v);
    v->channel = channel;
    memcpy(v->r3d, s->r3d, sizeof v->r3d);
    memcpy(v->cbind, s->cbind, sizeof v->cbind);
    memcpy(v->cbind_size, s->cbind_size, sizeof v->cbind_size);
    v->dirty = s->dirty;
}

/* a chunk with one event, so its end folds the view mismatch count into the window */
static ChunkChannelRef view_check_begin(State* s, int level) {
    memset(s, 0, sizeof *s);
    s->r3d[0x10] = 0xAA;
    s->cbind[1][2] = 0x1234;
    s->cbind_size[1][2] = 0x40;
    s->dirty = 0x05;
    ChunkChannelRef live = ref_for(s, 3);
    chunk_packet_configure(level);
    CHECK(chunk_packet_method(&live, 0x10, 0xAA, 0));
    return live;
}

static void test_view_check(void) {
    static State s;
    static ChunkView v;
    ChunkViewMismatch m;

    /* level 5, view equals live: 1 and nothing counted */
    ChunkChannelRef live = view_check_begin(&s, 5);
    view_from_state(&v, &s, 3);
    CHECK(chunk_packet_view_check(&v, &live, &m) == 1);
    CHECK(!m.present);
    chunk_packet_end(CHUNK_CUT_FINISH);
    CHECK(chunk_packet_window()->view_mismatches == 0);

    /* one difference in each array: 0, its name, and one count */
    live = view_check_begin(&s, 5);
    view_from_state(&v, &s, 3);
    v.dirty ^= 1;
    CHECK(chunk_packet_view_check(&v, &live, &m) == 0);
    CHECK(m.present && strcmp(m.array, "dirty") == 0);
    chunk_packet_end(CHUNK_CUT_FINISH);
    CHECK(chunk_packet_window()->view_mismatches == 1);

    live = view_check_begin(&s, 5);
    view_from_state(&v, &s, 3);
    v.r3d[0x10] ^= 1;
    CHECK(chunk_packet_view_check(&v, &live, &m) == 0);
    CHECK(m.present && strcmp(m.array, "r3d") == 0);
    chunk_packet_end(CHUNK_CUT_FINISH);
    CHECK(chunk_packet_window()->view_mismatches == 1);

    live = view_check_begin(&s, 5);
    view_from_state(&v, &s, 3);
    v.cbind[1][2] ^= 1;
    CHECK(chunk_packet_view_check(&v, &live, &m) == 0);
    CHECK(m.present && strcmp(m.array, "cbind") == 0);
    chunk_packet_end(CHUNK_CUT_FINISH);
    CHECK(chunk_packet_window()->view_mismatches == 1);

    live = view_check_begin(&s, 5);
    view_from_state(&v, &s, 3);
    v.cbind_size[1][2] ^= 1;
    CHECK(chunk_packet_view_check(&v, &live, &m) == 0);
    CHECK(m.present && strcmp(m.array, "cbind_size") == 0);
    chunk_packet_end(CHUNK_CUT_FINISH);
    CHECK(chunk_packet_window()->view_mismatches == 1);

    /* level 4: the check is off, a difference still returns 1 and counts nothing */
    live = view_check_begin(&s, 4);
    view_from_state(&v, &s, 3);
    v.r3d[0x10] ^= 1;
    CHECK(chunk_packet_view_check(&v, &live, &m) == 1);
    CHECK(!m.present);
    chunk_packet_end(CHUNK_CUT_FINISH);
    CHECK(chunk_packet_window()->view_mismatches == 0);
}

static void test_inline_copy(void) {
    static State s;
    static ChunkView v;
    memset(&s, 0, sizeof s);
    memset(&v, 0, sizeof v);
    chunk_packet_configure(4);
    const uint32_t src[6] = {10, 11, 12, 13, 14, 15};
    const ChunkChannelRef a = ref_for(&s, 2);
    CHECK(chunk_packet_draw(&a, 3, 5, 2, 3, 0, 0, 1, src));
    ChunkEvent e;
    CHECK(chunk_packet_event_at(0, &e));
    CHECK(e.kind == CHUNK_EV_DRAW && e.u.draw.indexed == 3 && e.u.draw.inline_n == 3);
    CHECK(chunk_packet_inline_word_count() == 3);
    chunk_packet_view_sync(&v, 2);
    const uint32_t* p = chunk_packet_view_inline(&v);
    CHECK(p && p[0] == 12 && p[1] == 13 && p[2] == 14);
}

static void test_inline_view_last_draw(void) {
    static State s;
    static ChunkView v;
    memset(&s, 0, sizeof s);
    memset(&v, 0, sizeof v);
    chunk_packet_configure(4);
    const ChunkChannelRef a = ref_for(&s, 2);
    const uint32_t first[4] = {1, 2, 3, 4};
    const uint32_t second[4] = {5, 6, 7, 8};
    CHECK(chunk_packet_draw(&a, 3, 5, 0, 2, 0, 0, 1, first));
    chunk_packet_view_sync(&v, 2);
    const uint32_t* p = chunk_packet_view_inline(&v);
    CHECK(p && p[0] == 1 && p[1] == 2);
    CHECK(chunk_packet_draw(&a, 3, 5, 1, 2, 0, 0, 1, second));
    chunk_packet_view_sync(&v, 2);
    p = chunk_packet_view_inline(&v);
    CHECK(p && p[0] == 6 && p[1] == 7);
    CHECK(chunk_packet_inline_word_count() == 4);
    CHECK(chunk_packet_draw(&a, 1, 5, 0, 2, 0, 0, 1, NULL));
    chunk_packet_view_sync(&v, 2);
    CHECK(chunk_packet_view_inline(&v) == NULL); /* the last draw has no inline indices */
}

static void test_inline_off(void) {
    static State s;
    static ChunkView v;
    memset(&s, 0, sizeof s);
    memset(&v, 0, sizeof v);
    chunk_packet_configure(4);
    const ChunkChannelRef a = ref_for(&s, 2);
    CHECK(chunk_packet_draw(&a, 3, 5, 0, 3, 0, 0, 1, NULL));
    ChunkEvent e;
    CHECK(chunk_packet_event_at(0, &e) && e.u.draw.inline_n == 0);
    CHECK(chunk_packet_inline_word_count() == 0);
    chunk_packet_view_sync(&v, 2);
    CHECK(chunk_packet_view_inline(&v) == NULL);
}

static void test_inline_bound(void) {
    static State s;
    memset(&s, 0, sizeof s);
    chunk_packet_configure(4);
    const ChunkChannelRef a = ref_for(&s, 2);
    const uint32_t one = 7;
    CHECK(!chunk_packet_draw(&a, 3, 5, 0, CHUNK_INLINE_MAX + 1, 0, 0, 1, &one));
    CHECK(!chunk_packet_capture());
    CHECK(chunk_packet_event_count() == 0);
    CHECK(chunk_packet_word_count() == 0);
    CHECK(chunk_packet_inline_word_count() == 0);
}

static void test_new_chunk_signal(void) {
    static State s, t;
    static ChunkView v;
    memset(&s, 0, sizeof s);
    memset(&t, 0, sizeof t);
    memset(&v, 0, sizeof v);
    chunk_packet_configure(4);
    const ChunkChannelRef a = ref_for(&s, 3);
    CHECK(chunk_packet_method(&a, 1, 1, 0));
    CHECK(chunk_packet_view_sync(&v, 3) == 1); /* the first sync takes the chunk's header */
    CHECK(chunk_packet_view_sync(&v, 3) == 0); /* a later sync of the same chunk */
    const ChunkChannelRef b = ref_for(&t, 5);
    CHECK(chunk_packet_method(&b, 2, 2, 0));
    CHECK(chunk_packet_view_sync(&v, 5) == 0); /* a channel switch inside one chunk */
    chunk_packet_end(CHUNK_CUT_FINISH);
    CHECK(chunk_packet_method(&a, 3, 3, 0));
    CHECK(chunk_packet_view_sync(&v, 3) == 1); /* a new chunk after the end */
    CHECK(chunk_packet_view_sync(&v, 3) == 0);
}

static void test_inline_reset(void) {
    static State s;
    static ChunkView v;
    memset(&s, 0, sizeof s);
    memset(&v, 0, sizeof v);
    chunk_packet_configure(4);
    const ChunkChannelRef a = ref_for(&s, 4);
    const uint32_t src[4] = {1, 2, 3, 4};
    CHECK(chunk_packet_draw(&a, 3, 1, 0, 4, 0, 0, 1, src));
    CHECK(chunk_packet_inline_word_count() == 4);
    chunk_packet_end(CHUNK_CUT_FINISH);
    CHECK(chunk_packet_inline_word_count() == 0);
    CHECK(chunk_packet_window()->inline_words == 4);
    char line[1024];
    CHECK(chunk_packet_line(line, sizeof line) > 0);
    CHECK(strstr(line, "inline=4") != NULL);
    CHECK(chunk_packet_window()->inline_words == 0); /* the next window starts at 0 */
    CHECK(chunk_packet_method(&a, 1, 1, 0));
    CHECK(chunk_packet_view_sync(&v, 4) == 1);
    CHECK(chunk_packet_view_inline(&v) == NULL);
    const uint32_t src2[2] = {9, 8};
    CHECK(chunk_packet_draw(&a, 3, 1, 0, 2, 0, 0, 1, src2));
    chunk_packet_view_sync(&v, 4);
    const uint32_t* p = chunk_packet_view_inline(&v);
    CHECK(p && p[0] == 9 && p[1] == 8);
    CHECK(chunk_packet_inline_word_count() == 2); /* the new chunk's array starts at 0 */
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
    test_dirty_field();
    test_header_dirty();
    test_view_sync();
    test_view_channel();
    test_view_generation();
    test_channel_replace();
    test_view_check();
    test_inline_copy();
    test_inline_view_last_draw();
    test_inline_off();
    test_inline_bound();
    test_new_chunk_signal();
    test_inline_reset();
    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("chunk_packet: all checks passed\n");
    return 0;
}

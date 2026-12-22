/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* Native side storage of the NVN command lists (gpu/nvn/nvn_side.c and nvn_cmdlist.c): side format, ordinals,
   copy with a nonempty destination and failures, lifetime, the SNX_ARCEUS_ASAGIRI_NATIVE switch, and the descriptor
   word order. The file includes nvn_side.c, nvn_cmdlist.c and nvn_frame.c to count and fail their allocations. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned test_alloc_calls, test_double_frees;
static int test_fail_next_malloc;
static void* test_fail_realloc_ptr;
static void* test_live[8192];
static unsigned test_live_count;

static void test_live_add(void* p) {
    if (!p) return;
    if (test_live_count >= sizeof test_live / sizeof test_live[0]) {
        test_double_frees++;
        return;
    }
    test_live[test_live_count++] = p;
}
static void test_live_remove(void* p) {
    if (!p) return;
    for (unsigned i = 0; i < test_live_count; i++) {
        if (test_live[i] == p) {
            test_live[i] = test_live[--test_live_count];
            return;
        }
    }
    test_double_frees++;
}
static void* test_malloc(size_t n) {
    test_alloc_calls++;
    if (test_fail_next_malloc) {
        test_fail_next_malloc = 0;
        return NULL;
    }
    void* p = malloc(n);
    test_live_add(p);
    return p;
}
static void* test_calloc(size_t count, size_t n) {
    test_alloc_calls++;
    if (test_fail_next_malloc) {
        test_fail_next_malloc = 0;
        return NULL;
    }
    void* p = calloc(count, n);
    test_live_add(p);
    return p;
}
static void* test_realloc(void* p, size_t n) {
    test_alloc_calls++;
    if (test_fail_realloc_ptr && p == test_fail_realloc_ptr) {
        test_fail_realloc_ptr = NULL;
        return NULL;
    }
    void* q = realloc(p, n);
    if (!q) return NULL;
    if (p) test_live_remove(p);
    test_live_add(q);
    return q;
}
static void* test_watch_ptr;
static unsigned test_watch_frees;
static void test_free(void* p) {
    if (!p) return;
    if (p == test_watch_ptr) test_watch_frees++;
    test_live_remove(p);
    free(p);
}

#define malloc test_malloc
#define calloc test_calloc
#define realloc test_realloc
#define free test_free
#include "nx/gpu/nvn/nvn_side.c"
#include "nx/gpu/nvn/nvn_cmdlist.c"
#include "nx/gpu/nvn/nvn_frame.c"
#undef malloc
#undef calloc
#undef realloc
#undef free

static int failures;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            failures++;                                                      \
        }                                                                    \
    } while (0)

static void fill_block_header(void* block, uint32_t bytes) {
    NvnNativeHeader header = {NVN_NATIVE_VERSION, bytes};
    memcpy(block, &header, sizeof header);
}
static void fill_bind_texture(NvnNativeBindTexture* block) {
    memset(block, 0, sizeof *block);
    fill_block_header(block, (uint32_t)sizeof *block);
}
static void fill_bind_buffer(NvnNativeBindBuffer* block) {
    memset(block, 0, sizeof *block);
    fill_block_header(block, (uint32_t)sizeof *block);
}
static void fill_raster_discard(NvnNativeRasterDiscard* block) {
    memset(block, 0, sizeof *block);
    fill_block_header(block, (uint32_t)sizeof *block);
    block->which = NVN_RASTER_DISCARD;
    block->discard = 1u;
}

static void test_side_format(void) {
    CHECK(sizeof(NvnNativeSideHeader) == 16u);
    CHECK(sizeof(NvnSideRecordHeader) == 8u);
    CHECK(sizeof(NvnNativeHeader) == 8u);
    CHECK(sizeof(NvnOpHeader) == 8u);
    CHECK(NVN_OP_MAX_PAYLOAD == 768u);
    CHECK(NVN_UPDATE_UNIFORM_PAYLOAD_MAX == 768u);
    CHECK(NVN_UPDATE_UNIFORM_DATA_WORDS == 186u);
    CHECK(nvn_side_valid(NULL));

    NvnNativeRasterDiscard b16;
    fill_raster_discard(&b16);
    NvnNativeBindTexture b24;
    fill_bind_texture(&b24);
    NvnNativeSide* side = NULL;
    CHECK(nvn_side_append(&side, 3u, &b16, (uint32_t)sizeof b16));
    CHECK(side != NULL && side->bytes == 40u && side->records == 1u && side->last_ordinal == 3u);
    const NvnNativeSideHeader* header = (const NvnNativeSideHeader*)side->data;
    CHECK(header->native_version == NVN_NATIVE_VERSION && header->native_bytes == 40u);
    CHECK(header->record_count == 1u && header->reserved == 0u);
    CHECK(nvn_side_valid(side));
    NvnSideRecordHeader record;
    memcpy(&record, side->data + NVN_SIDE_HEADER_BYTES, sizeof record);
    CHECK(record.op_ordinal == 3u && record.record_bytes == 24u);
    CHECK((NVN_SIDE_HEADER_BYTES % NVN_SIDE_ALIGN) == 0u && (record.record_bytes % NVN_SIDE_ALIGN) == 0u);
    CHECK(!memcmp(side->data + NVN_SIDE_HEADER_BYTES + NVN_SIDE_RECORD_HEADER_BYTES, &b16, sizeof b16));

    CHECK(nvn_side_append(&side, 7u, &b24, (uint32_t)sizeof b24));
    CHECK(side->bytes == 72u && side->records == 2u && side->last_ordinal == 7u);
    header = (const NvnNativeSideHeader*)side->data;
    CHECK(header->native_bytes == 72u && header->record_count == 2u);
    memcpy(&record, side->data + 40u, sizeof record);
    CHECK(record.op_ordinal == 7u && record.record_bytes == 32u);
    CHECK((40u % NVN_SIDE_ALIGN) == 0u && (record.record_bytes % NVN_SIDE_ALIGN) == 0u);

    size_t pos = NVN_SIDE_HEADER_BYTES;
    uint32_t ordinal = 0, bytes = 0;
    const void* block = NULL;
    CHECK(nvn_side_next(side, &pos, &ordinal, &block, &bytes));
    CHECK(ordinal == 3u && bytes == sizeof b16 && block == side->data + 24u);
    CHECK(nvn_side_next(side, &pos, &ordinal, &block, &bytes));
    CHECK(ordinal == 7u && bytes == sizeof b24 && block == side->data + 48u);
    CHECK(!nvn_side_next(side, &pos, &ordinal, &block, &bytes) && pos == side->bytes);
    CHECK(nvn_side_find(side, 3u, &block, &bytes) && bytes == sizeof b16 && !memcmp(block, &b16, sizeof b16));
    CHECK(nvn_side_find(side, 7u, &block, &bytes) && bytes == sizeof b24 && !memcmp(block, &b24, sizeof b24));
    CHECK(!nvn_side_find(side, 4u, &block, &bytes));

    CHECK(!nvn_side_append(&side, 7u, &b24, (uint32_t)sizeof b24));
    CHECK(!nvn_side_append(&side, 6u, &b24, (uint32_t)sizeof b24));
    NvnNativeBindTexture bad = b24;
    bad.header.native_version = NVN_NATIVE_VERSION + 1u;
    CHECK(!nvn_side_append(&side, 8u, &bad, (uint32_t)sizeof bad));
    bad = b24;
    bad.header.native_bytes = (uint32_t)sizeof bad - 8u;
    CHECK(!nvn_side_append(&side, 8u, &bad, (uint32_t)sizeof bad));
    CHECK(!nvn_side_append(&side, 8u, &b24, 23u));
    CHECK(!nvn_side_append(&side, 8u, NULL, (uint32_t)sizeof b24));
    CHECK(!nvn_side_append(NULL, 8u, &b24, (uint32_t)sizeof b24));
    CHECK(side->bytes == 72u && side->records == 2u && nvn_side_valid(side));

    uint8_t snapshot[256];
    CHECK(side->bytes <= sizeof snapshot);
    memcpy(snapshot, side->data, side->bytes);
    NvnNativeSideHeader* mutate = (NvnNativeSideHeader*)side->data;
    mutate->native_version = NVN_NATIVE_VERSION + 1u;
    CHECK(!nvn_side_valid(side) && !nvn_side_find(side, 3u, &block, &bytes));
    CHECK(!nvn_side_append(&side, 8u, &b24, (uint32_t)sizeof b24));
    memcpy(side->data, snapshot, side->bytes);
    mutate->reserved = 1u;
    CHECK(!nvn_side_valid(side));
    memcpy(side->data, snapshot, side->bytes);
    mutate->native_bytes = 71u;
    CHECK(!nvn_side_valid(side));
    memcpy(side->data, snapshot, side->bytes);
    mutate->record_count = 3u;
    CHECK(!nvn_side_valid(side));
    memcpy(side->data, snapshot, side->bytes);
    NvnSideRecordHeader* record_mutate = (NvnSideRecordHeader*)(side->data + NVN_SIDE_HEADER_BYTES);
    record_mutate->record_bytes = 23u;
    CHECK(!nvn_side_valid(side));
    memcpy(side->data, snapshot, side->bytes);
    side->data[24u] = NVN_NATIVE_VERSION + 1u;
    CHECK(!nvn_side_valid(side));
    memcpy(side->data, snapshot, side->bytes);
    side->bytes = 80u;
    mutate->native_bytes = 80u;
    memset(side->data + 72u, 0, 8u);
    CHECK(!nvn_side_valid(side));
    memcpy(side->data, snapshot, side->bytes - 8u);
    side->bytes = 72u;
    mutate->native_bytes = 72u;
    CHECK(nvn_side_valid(side));
    CHECK(nvn_side_append(&side, 8u, &b24, (uint32_t)sizeof b24));
    CHECK(side->bytes == 104u && side->records == 3u && nvn_side_valid(side));
    nvn_side_free(side);

    for (int code = 0; code < NVN_OP_COUNT; code++) {
        const int expected = code == NVN_OP_BIND_STATE || code == NVN_OP_BIND_PROGRAM ||
                             code == NVN_OP_BIND_VERTEX_ATTRIB || code == NVN_OP_SET_RASTER ||
                             code == NVN_OP_REPORT_COUNTER || code == NVN_OP_RESET_COUNTER ||
                             code == NVN_OP_BIND_TEXTURE || code == NVN_OP_BIND_BUFFER;
        CHECK(nvn_opcode_has_native_side((NvnOpCode)code) == expected);
    }
}

static void test_side_append_sequence(void) {
    NvnNativeRasterDiscard b16;
    fill_raster_discard(&b16);
    NvnNativeBindTexture b24;
    fill_bind_texture(&b24);

    NvnNativeSide* side = NULL;
    CHECK(nvn_side_append(&side, 2u, &b16, (uint32_t)sizeof b16));
    CHECK(nvn_side_append(&side, 5u, &b24, (uint32_t)sizeof b24));
    CHECK(nvn_side_append(&side, 9u, &b16, (uint32_t)sizeof b16));
    /* Format rules: 16-byte side header, 8-byte record prefix, 8-byte alignment. */
    CHECK(side != NULL && side->bytes == 96u && side->records == 3u && side->last_ordinal == 9u);
    CHECK(nvn_side_valid(side));
    const NvnNativeSideHeader* header = (const NvnNativeSideHeader*)side->data;
    CHECK(header->native_version == NVN_NATIVE_VERSION && header->native_bytes == 96u);
    CHECK(header->record_count == 3u && header->reserved == 0u);
    NvnSideRecordHeader record;
    memcpy(&record, side->data + 16u, sizeof record);
    CHECK(record.op_ordinal == 2u && record.record_bytes == 24u);
    memcpy(&record, side->data + 40u, sizeof record);
    CHECK(record.op_ordinal == 5u && record.record_bytes == 32u);
    memcpy(&record, side->data + 72u, sizeof record);
    CHECK(record.op_ordinal == 9u && record.record_bytes == 24u);
    CHECK(!memcmp(side->data + 24u, &b16, sizeof b16));
    CHECK(!memcmp(side->data + 48u, &b24, sizeof b24));
    CHECK(!memcmp(side->data + 80u, &b16, sizeof b16));

    uint8_t snapshot[128];
    memcpy(snapshot, side->data, 96u);
    CHECK(!nvn_side_append(&side, 9u, &b24, (uint32_t)sizeof b24));
    CHECK(!nvn_side_append(&side, 7u, &b24, (uint32_t)sizeof b24));
    CHECK(side->bytes == 96u && side->records == 3u && side->last_ordinal == 9u);
    CHECK(!memcmp(side->data, snapshot, 96u));

    NvnNativeBindTexture bad = b24;
    bad.header.native_version = NVN_NATIVE_VERSION + 1u;
    CHECK(!nvn_side_append(&side, 10u, &bad, (uint32_t)sizeof bad));
    bad = b24;
    bad.header.native_bytes = 16u;
    CHECK(!nvn_side_append(&side, 10u, &bad, (uint32_t)sizeof bad));
    CHECK(!nvn_side_append(&side, 10u, &b24, (uint32_t)sizeof b24 - 1u));
    CHECK(!nvn_side_append(&side, 10u, NULL, (uint32_t)sizeof b24));
    CHECK(side->bytes == 96u && side->records == 3u && side->last_ordinal == 9u);
    CHECK(!memcmp(side->data, snapshot, 96u));

    NvnNativeSideHeader* mutate = (NvnNativeSideHeader*)side->data;
    mutate->record_count = 4u;
    CHECK(!nvn_side_append(&side, 10u, &b24, (uint32_t)sizeof b24));
    CHECK(side->bytes == 96u && side->records == 3u && side->last_ordinal == 9u);
    memcpy(side->data, snapshot, 96u);
    mutate = (NvnNativeSideHeader*)side->data;
    mutate->native_bytes = 88u;
    CHECK(!nvn_side_append(&side, 10u, &b24, (uint32_t)sizeof b24));
    CHECK(side->bytes == 96u && side->records == 3u && side->last_ordinal == 9u);
    memcpy(side->data, snapshot, 96u);
    mutate = (NvnNativeSideHeader*)side->data;
    mutate->reserved = 1u;
    CHECK(!nvn_side_append(&side, 10u, &b24, (uint32_t)sizeof b24));
    CHECK(side->bytes == 96u && side->records == 3u && side->last_ordinal == 9u);
    memcpy(side->data, snapshot, 96u);
    mutate = (NvnNativeSideHeader*)side->data;
    mutate->native_version = NVN_NATIVE_VERSION + 1u;
    CHECK(!nvn_side_append(&side, 10u, &b24, (uint32_t)sizeof b24));
    CHECK(side->bytes == 96u && side->records == 3u && side->last_ordinal == 9u);
    memcpy(side->data, snapshot, 96u);
    side->records = 4u;
    CHECK(!nvn_side_append(&side, 10u, &b24, (uint32_t)sizeof b24));
    CHECK(side->bytes == 96u && side->records == 4u && side->last_ordinal == 9u);
    side->records = 3u;
    CHECK(nvn_side_valid(side));

    CHECK(nvn_side_append(&side, 10u, &b24, (uint32_t)sizeof b24));
    CHECK(side->bytes == 128u && side->records == 4u && side->last_ordinal == 10u);
    CHECK(nvn_side_valid(side));
    header = (const NvnNativeSideHeader*)side->data;
    CHECK(header->native_bytes == 128u && header->record_count == 4u);
    memcpy(&record, side->data + 96u, sizeof record);
    CHECK(record.op_ordinal == 10u && record.record_bytes == 32u);
    CHECK(!memcmp(side->data + 104u, &b24, sizeof b24));

    const void* block = NULL;
    uint32_t bytes = 0u;
    CHECK(nvn_side_find(side, 2u, &block, &bytes) && bytes == 16u && !memcmp(block, &b16, sizeof b16));
    CHECK(nvn_side_find(side, 5u, &block, &bytes) && bytes == 24u && !memcmp(block, &b24, sizeof b24));
    CHECK(nvn_side_find(side, 9u, &block, &bytes) && bytes == 16u && !memcmp(block, &b16, sizeof b16));
    CHECK(nvn_side_find(side, 10u, &block, &bytes) && bytes == 24u && !memcmp(block, &b24, sizeof b24));
    CHECK(!nvn_side_find(side, 6u, &block, &bytes));
    nvn_side_free(side);
}

static void test_side_append_checked(void) {
    NvnNativeRasterDiscard b16;
    fill_raster_discard(&b16);
    NvnNativeBindTexture b24;
    fill_bind_texture(&b24);

    NvnNativeSide* side = NULL;
    CHECK(nvn_side_append(&side, 2u, &b16, (uint32_t)sizeof b16));
    CHECK(nvn_side_append(&side, 5u, &b24, (uint32_t)sizeof b24));
    CHECK(side != NULL && side->bytes == 72u && side->records == 2u && side->last_ordinal == 5u);
    uint8_t before[128];
    memcpy(before, side->data, 72u);

    /* The outer header stays consistent, but the first record's native block is malformed. */
    side->data[NVN_SIDE_HEADER_BYTES + NVN_SIDE_RECORD_HEADER_BYTES] = (uint8_t)(NVN_NATIVE_VERSION + 1u);
    uint8_t corrupted[72];
    memcpy(corrupted, side->data, sizeof corrupted);
    CHECK(!nvn_side_valid(side));
    CHECK(!nvn_side_append(&side, 8u, &b24, (uint32_t)sizeof b24));
    CHECK(side->bytes == 72u && side->records == 2u && side->last_ordinal == 5u);
    CHECK(!memcmp(side->data, corrupted, sizeof corrupted));
    memcpy(side->data, before, 72u);
    CHECK(nvn_side_valid(side));

    CHECK(nvn_side_append_valid(&side, 7u, &b16, (uint32_t)sizeof b16));
    CHECK(side->bytes == 96u && side->records == 3u && side->last_ordinal == 7u && nvn_side_valid(side));
    memcpy(before, side->data, 96u);
    CHECK(!nvn_side_append_valid(&side, 7u, &b16, (uint32_t)sizeof b16));
    CHECK(!nvn_side_append_valid(&side, 8u, NULL, (uint32_t)sizeof b16));
    CHECK(!nvn_side_append_valid(NULL, 8u, &b16, (uint32_t)sizeof b16));
    NvnNativeBindTexture bad = b24;
    bad.header.native_version = NVN_NATIVE_VERSION + 1u;
    CHECK(!nvn_side_append_valid(&side, 8u, &bad, (uint32_t)sizeof bad));
    CHECK(side->bytes == 96u && side->records == 3u && side->last_ordinal == 7u);
    CHECK(!memcmp(side->data, before, 96u));
    CHECK(nvn_side_append_valid(&side, 9u, &b24, (uint32_t)sizeof b24));
    CHECK(side->bytes == 128u && side->records == 4u && side->last_ordinal == 9u && nvn_side_valid(side));
    nvn_side_free(side);
}

static void test_side_alignment_and_find(void) {
    NvnNativeRasterDiscard b16;
    fill_raster_discard(&b16);
    NvnNativeBindTexture b24;
    fill_bind_texture(&b24);

    NvnNativeSide* side = NULL;
    CHECK(nvn_side_append(&side, 2u, &b16, (uint32_t)sizeof b16));
    CHECK(nvn_side_append(&side, 5u, &b24, (uint32_t)sizeof b24));
    CHECK(nvn_side_append(&side, 9u, &b16, (uint32_t)sizeof b16));
    CHECK(side != NULL && side->bytes == 96u && side->records == 3u && nvn_side_valid(side));

    size_t pos = 16u;
    uint32_t ordinal = 0u, bytes = 0u;
    const void* block = NULL;
    CHECK(nvn_side_next(side, &pos, &ordinal, &block, &bytes));
    CHECK(ordinal == 2u && bytes == 16u && pos == 40u && block == side->data + 24u);
    CHECK(!memcmp(block, &b16, sizeof b16));
    CHECK(nvn_side_next(side, &pos, &ordinal, &block, &bytes));
    CHECK(ordinal == 5u && bytes == 24u && pos == 72u && block == side->data + 48u);
    CHECK(!memcmp(block, &b24, sizeof b24));
    CHECK(nvn_side_next(side, &pos, &ordinal, &block, &bytes));
    CHECK(ordinal == 9u && bytes == 16u && pos == 96u && block == side->data + 80u);
    CHECK(!memcmp(block, &b16, sizeof b16));
    CHECK(!nvn_side_next(side, &pos, &ordinal, &block, &bytes) && pos == 96u);

    const size_t unaligned[] = {17u, 18u, 19u, 20u, 21u, 22u, 23u, 41u, 49u, 73u};
    for (size_t i = 0; i < sizeof unaligned / sizeof unaligned[0]; i++) {
        pos = unaligned[i];
        CHECK(!nvn_side_next(side, &pos, &ordinal, &block, &bytes));
        CHECK(pos == unaligned[i]);
    }

    CHECK(nvn_side_find(side, 2u, &block, &bytes) && bytes == 16u && block == side->data + 24u);
    CHECK(!memcmp(block, &b16, sizeof b16));
    CHECK(nvn_side_find(side, 5u, &block, &bytes) && bytes == 24u && block == side->data + 48u);
    CHECK(!memcmp(block, &b24, sizeof b24));
    CHECK(nvn_side_find(side, 9u, &block, &bytes) && bytes == 16u && block == side->data + 80u);
    CHECK(!memcmp(block, &b16, sizeof b16));
    CHECK(!nvn_side_find(side, 6u, &block, &bytes));
    nvn_side_free(side);

    /* An unaligned pos is refused even when the bytes there form a valid record for each offset. */
    for (uint32_t r = 1u; r < NVN_SIDE_ALIGN; r++) {
        uint8_t raw[32];
        memset(raw, 0, sizeof raw);
        fill_block_header(raw, (uint32_t)sizeof raw);
        const uint32_t trap_ordinal = 100u + r, trap_record_bytes = 16u;
        const NvnNativeHeader trap_block = {NVN_NATIVE_VERSION, trap_record_bytes - 8u};
        memcpy(raw + 8u + r, &trap_ordinal, sizeof trap_ordinal);
        memcpy(raw + 12u + r, &trap_record_bytes, sizeof trap_record_bytes);
        memcpy(raw + 16u + r, &trap_block, sizeof trap_block);
        side = NULL;
        CHECK(nvn_side_append(&side, 11u, raw, (uint32_t)sizeof raw));
        CHECK(side != NULL && side->bytes == 56u && side->records == 1u && nvn_side_valid(side));
        pos = 32u + r;
        ordinal = 0u;
        bytes = 0u;
        block = NULL;
        CHECK(!nvn_side_next(side, &pos, &ordinal, &block, &bytes) && pos == 32u + r);
        CHECK(block == NULL && ordinal == 0u && bytes == 0u);
        CHECK(nvn_side_find(side, 11u, &block, &bytes) && bytes == 32u && block == side->data + 24u);
        CHECK(!memcmp(block, raw, sizeof raw));
        nvn_side_free(side);
    }
}

static unsigned produce_calls;
static uint32_t fake_produce(void* ctx, void* block, uint32_t cap) {
    (void)ctx;
    produce_calls++;
    if (cap < NVN_NATIVE_HEADER_BYTES) return 0;
    fill_block_header(block, NVN_NATIVE_HEADER_BYTES);
    return NVN_NATIVE_HEADER_BYTES;
}

static uint32_t descriptor_writes[8], descriptor_words[8];
static unsigned descriptor_write_count, descriptor_remember_calls;
static int descriptor_remember_result, descriptor_remember_saw_all;
static void test_write_word(void* ctx, uint32_t index, uint32_t word) {
    (void)ctx;
    if (descriptor_write_count < 8u) {
        descriptor_writes[descriptor_write_count] = index;
        descriptor_words[descriptor_write_count] = word;
    }
    descriptor_write_count++;
}
static int test_remember(void* ctx) {
    (void)ctx;
    descriptor_remember_calls++;
    descriptor_remember_saw_all = descriptor_write_count == 8u;
    return descriptor_remember_result;
}

static void test_switch_and_registration(void) {
    int bad = -1;
    CHECK(nvn_asagiri_native_parse(NULL, &bad) == 0 && bad == 0);
    CHECK(nvn_asagiri_native_parse("", &bad) == 0 && bad == 0);
    CHECK(nvn_asagiri_native_parse("0", &bad) == 0 && bad == 0);
    CHECK(nvn_asagiri_native_parse("1", &bad) == 1 && bad == 0);
    CHECK(nvn_asagiri_native_parse("1", NULL) == 1);
    const char* invalid[] = {"2", "-1", "01", "10", "true", " 1", "1a"};
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
        bad = 0;
        CHECK(nvn_asagiri_native_parse(invalid[i], &bad) == 0 && bad == 1);
    }

    g_nvn_asagiri_native = 0;
    NvnOpList l = {0};
    NvnOpBarrier barrier = {0x1234u, 0u};
    NvnOpViewport viewport = {3u, 1.5f, 2.5f, 640.0f, 360.0f};
    NvnOpBindTexture bind = {2u, 7u, 0x100000004ull, 0u};
    NvnNativeBindTexture side;
    fill_bind_texture(&side);
    uint8_t expected[128] = {0};
    size_t off = 0;
    NvnOpHeader header = {NVN_OP_BARRIER, 8u};
    memcpy(expected + off, &header, sizeof header);
    off += sizeof header;
    memcpy(expected + off, &barrier, sizeof barrier);
    off += sizeof barrier;
    header = (NvnOpHeader){NVN_OP_SET_VIEWPORT, 24u};
    memcpy(expected + off, &header, sizeof header);
    off += sizeof header;
    memcpy(expected + off, &viewport, sizeof viewport);
    off += 24u;
    const uint32_t bind_padded = ((uint32_t)sizeof bind + NVN_OP_ALIGN - 1u) & ~(NVN_OP_ALIGN - 1u);
    header = (NvnOpHeader){NVN_OP_BIND_TEXTURE, bind_padded};
    memcpy(expected + off, &header, sizeof header);
    off += sizeof header;
    memcpy(expected + off, &bind, sizeof bind);
    off += bind_padded;
    CHECK(nvn_oplist_append(&l, NVN_OP_BARRIER, &barrier, (uint32_t)sizeof barrier));
    CHECK(nvn_oplist_append(&l, NVN_OP_SET_VIEWPORT, &viewport, (uint32_t)sizeof viewport));
    CHECK(nvn_oplist_append(&l, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    CHECK(l.used == off && l.side == NULL);
    CHECK(!memcmp(l.data, expected, off));
    unsigned alloc_before = test_alloc_calls;
    CHECK(!nvn_oplist_side_append(&l, NVN_OP_BIND_TEXTURE, 2u, &side, (uint32_t)sizeof side));
    CHECK(test_alloc_calls == alloc_before && l.side == NULL && !memcmp(l.data, expected, off));

    g_nvn_asagiri_native = 1;
    alloc_before = test_alloc_calls;
    CHECK(!nvn_oplist_side_append(&l, NVN_OP_BARRIER, 0u, &side, (uint32_t)sizeof side));
    CHECK(test_alloc_calls == alloc_before && l.side == NULL);
    CHECK(!nvn_oplist_side_append(&l, NVN_OP_BIND_TEXTURE, 3u, &side, (uint32_t)sizeof side));
    CHECK(l.side == NULL && nvn_oplist_side_append(&l, NVN_OP_BIND_TEXTURE, 2u, &side, (uint32_t)sizeof side));
    CHECK(l.side != NULL && nvn_side_valid(l.side) && l.side->records == 1u);
    CHECK(!memcmp(l.data, expected, off) && l.used == off);
    nvn_oplist_free(&l);
    g_nvn_asagiri_native = 0;

    uint32_t block_bytes[16];
    produce_calls = 0;
    CHECK(nvn_side_produce(fake_produce, NULL, block_bytes, (uint32_t)sizeof block_bytes) == 0);
    CHECK(produce_calls == 0);
    g_nvn_asagiri_native = 1;
    CHECK(nvn_side_produce(fake_produce, NULL, block_bytes, (uint32_t)sizeof block_bytes) == NVN_NATIVE_HEADER_BYTES);
    CHECK(produce_calls == 1);
    CHECK(nvn_side_produce(NULL, NULL, block_bytes, (uint32_t)sizeof block_bytes) == 0);
    CHECK(produce_calls == 1);
    CHECK(nvn_side_produce(fake_produce, NULL, NULL, (uint32_t)sizeof block_bytes) == 0);
    CHECK(nvn_side_produce(fake_produce, NULL, block_bytes, 0u) == 0);
    CHECK(produce_calls == 1);

    const uint32_t words[8] = {0x10u, 0x11u, 0x12u, 0x13u, 0x14u, 0x15u, 0x16u, 0x17u};
    g_nvn_asagiri_native = 0;
    descriptor_write_count = descriptor_remember_calls = 0;
    descriptor_remember_result = 0;
    CHECK(nvn_side_descriptor_register(words, 8u, test_write_word, NULL, test_remember, NULL) == 1);
    CHECK(descriptor_write_count == 8u && descriptor_remember_calls == 0u);
    for (uint32_t i = 0; i < 8u; i++) {
        CHECK(descriptor_writes[i] == i && descriptor_words[i] == words[i]);
    }
    g_nvn_asagiri_native = 1;
    descriptor_write_count = descriptor_remember_calls = 0;
    descriptor_remember_saw_all = 0;
    descriptor_remember_result = 0;
    CHECK(nvn_side_descriptor_register(words, 8u, test_write_word, NULL, test_remember, NULL) == 0);
    CHECK(descriptor_write_count == 8u && descriptor_remember_calls == 1u && descriptor_remember_saw_all);
    for (uint32_t i = 0; i < 8u; i++) CHECK(descriptor_writes[i] == i && descriptor_words[i] == words[i]);
    descriptor_write_count = descriptor_remember_calls = 0;
    descriptor_remember_result = 1;
    CHECK(nvn_side_descriptor_register(words, 8u, test_write_word, NULL, test_remember, NULL) == 1);
    CHECK(descriptor_write_count == 8u && descriptor_remember_calls == 1u);
    CHECK(nvn_side_descriptor_register(words, 8u, test_write_word, NULL, NULL, NULL) == 1);
    descriptor_write_count = 0;
    CHECK(!nvn_side_descriptor_register(NULL, 8u, test_write_word, NULL, test_remember, NULL));
    CHECK(!nvn_side_descriptor_register(words, 8u, NULL, NULL, test_remember, NULL));
    CHECK(!nvn_side_descriptor_register(words, 0u, test_write_word, NULL, test_remember, NULL));
    CHECK(descriptor_write_count == 0u);
    g_nvn_asagiri_native = 0;
}

static void test_side_copy(void) {
    g_nvn_asagiri_native = 1;
    g_nvn_oplist_marks = 1;
    NvnListStore store = {0};
    NvnOpList inner = {0};
    NvnOpBarrier bar = {1u, 0u};
    CHECK(nvn_oplist_append(&inner, NVN_OP_BARRIER, &bar, (uint32_t)sizeof bar));
    uint64_t inner_h = nvn_list_publish(&store, &inner);
    CHECK(inner_h != 0 && inner.side == NULL);

    NvnNativeBindTexture s0;
    fill_bind_texture(&s0);
    s0.texture = 0x400002000ull;
    s0.generation = 3u;
    s0.resolved = 1u;
    NvnNativeBindBuffer s2;
    fill_bind_buffer(&s2);
    s2.buffer = 0x400003000ull;
    s2.generation = 4u;
    s2.resolved = 1u;
    NvnOpBindTexture bind0 = {0u, 1u, 0x400002000ull, 0u};
    NvnOpViewport viewport = {1u, 0.0f, 0.0f, 64.0f, 64.0f};
    NvnOpBindBuffer buffer2 = {NVN_BIND_UNIFORM, 0u, 2u, 0u, 0x400003000ull, 64u};

    NvnOpList dst = {0};
    CHECK(nvn_oplist_append(&dst, NVN_OP_BIND_TEXTURE, &bind0, (uint32_t)sizeof bind0));
    CHECK(nvn_oplist_side_append(&dst, NVN_OP_BIND_TEXTURE, 0u, &s0, (uint32_t)sizeof s0));
    CHECK(nvn_oplist_append(&dst, NVN_OP_SET_VIEWPORT, &viewport, (uint32_t)sizeof viewport));
    CHECK(dst.ops == 2u && dst.side && dst.side->records == 1u);
    uint8_t dst_raw_before[256];
    uint8_t dst_side_before[256];
    CHECK(dst.used <= sizeof dst_raw_before && dst.side->bytes <= sizeof dst_side_before);
    const size_t dst_raw_len = dst.used;
    const uint32_t dst_side_len = dst.side->bytes;
    memcpy(dst_raw_before, dst.data, dst_raw_len);
    memcpy(dst_side_before, dst.side->data, dst_side_len);

    NvnOpList src = {0};
    CHECK(nvn_oplist_append(&src, NVN_OP_BIND_TEXTURE, &bind0, (uint32_t)sizeof bind0));
    CHECK(nvn_oplist_side_append(&src, NVN_OP_BIND_TEXTURE, 0u, &s0, (uint32_t)sizeof s0));
    CHECK(nvn_oplist_append(&src, NVN_OP_SET_VIEWPORT, &viewport, (uint32_t)sizeof viewport));
    CHECK(nvn_oplist_append(&src, NVN_OP_BIND_BUFFER, &buffer2, (uint32_t)sizeof buffer2));
    CHECK(nvn_oplist_side_append(&src, NVN_OP_BIND_BUFFER, 2u, &s2, (uint32_t)sizeof s2));
    CHECK(nvn_list_ref(&store, inner_h));
    NvnOpCall call = {inner_h};
    CHECK(nvn_oplist_append(&src, NVN_OP_CALL, &call, (uint32_t)sizeof call));
    CHECK(src.ops == 4u && src.side && src.side->records == 2u);
    uint64_t src_h = nvn_list_publish(&store, &src);
    CHECK(src_h != 0);
    const NvnOpList* src_list = nvn_list_find(&store, src_h);
    CHECK(src_list != NULL && src_list->side != NULL);
    uint8_t src_side_before[256];
    CHECK(src_list->side->bytes <= sizeof src_side_before);
    memcpy(src_side_before, src_list->side->data, src_list->side->bytes);

    uint64_t failed = 1;
    CHECK(nvn_oplist_copy(&dst, src_list, &store, &failed) && failed == 0);
    CHECK(dst.ops == 6u && dst.side != NULL && dst.side->records == 3u);
    CHECK(!memcmp(dst.data, dst_raw_before, dst_raw_len));
    CHECK(!memcmp(dst.side->data + NVN_SIDE_HEADER_BYTES, dst_side_before + NVN_SIDE_HEADER_BYTES,
                  dst_side_len - NVN_SIDE_HEADER_BYTES));
    size_t da = dst_raw_len, sp = 0;
    NvnOpHeader ha, hs;
    const void* xa;
    const void* xs;
    for (uint32_t k = 0; k < 4u; k++) {
        CHECK(nvn_oplist_next(&dst, &da, &ha, &xa));
        CHECK(nvn_oplist_next(src_list, &sp, &hs, &xs));
        CHECK(ha.code == hs.code && ha.bytes == hs.bytes && !memcmp(xa, xs, ha.bytes));
    }
    CHECK(da == dst.used && !nvn_oplist_next(&dst, &da, &ha, &xa));
    const void* block = NULL;
    uint32_t block_bytes = 0;
    CHECK(nvn_side_find(dst.side, 0u, &block, &block_bytes) && block_bytes == sizeof s0 &&
          !memcmp(block, &s0, sizeof s0));
    CHECK(!nvn_side_find(dst.side, 1u, &block, &block_bytes));
    CHECK(nvn_side_find(dst.side, 2u, &block, &block_bytes) && block_bytes == sizeof s0 &&
          !memcmp(block, &s0, sizeof s0));
    CHECK(!nvn_side_find(dst.side, 3u, &block, &block_bytes));
    CHECK(nvn_side_find(dst.side, 4u, &block, &block_bytes) && block_bytes == sizeof s2 &&
          !memcmp(block, &s2, sizeof s2));
    CHECK(!nvn_side_find(dst.side, 5u, &block, &block_bytes));
    CHECK(nvn_side_valid(dst.side));
    const NvnNativeSideHeader* dh = (const NvnNativeSideHeader*)dst.side->data;
    const uint32_t expected_side = 16u + (8u + (uint32_t)sizeof s0) + (8u + (uint32_t)sizeof s0) +
                                   (8u + (uint32_t)sizeof s2);
    CHECK(dh->native_version == NVN_NATIVE_VERSION && dh->native_bytes == expected_side);
    CHECK(dst.side->bytes == expected_side && dh->record_count == 3u && dst.side->records == 3u);
    CHECK(src_list->side && src_list->side->records == 2u);
    CHECK(!memcmp(src_list->side->data, src_side_before, src_list->side->bytes));

    nvn_list_unref(&store, src_h);
    CHECK(nvn_list_find(&store, src_h) == NULL && nvn_list_live(&store) == 1u);
    CHECK(nvn_side_find(dst.side, 2u, &block, &block_bytes) && !memcmp(block, &s0, sizeof s0));
    uint64_t dst_h = nvn_list_publish(&store, &dst);
    CHECK(dst_h != 0 && dst.side == NULL);
    CHECK(nvn_list_live(&store) == 2u);
    nvn_list_unref(&store, inner_h);
    CHECK(nvn_list_live(&store) == 2u);
    nvn_list_unref(&store, dst_h);
    CHECK(nvn_list_live(&store) == 0u && store.leaked == 0u);
    nvn_list_store_free(&store);

    NvnOpList src_one = {0};
    CHECK(nvn_oplist_append(&src_one, NVN_OP_BIND_TEXTURE, &bind0, (uint32_t)sizeof bind0));
    CHECK(nvn_oplist_side_append(&src_one, NVN_OP_BIND_TEXTURE, 0u, &s0, (uint32_t)sizeof s0));
    NvnOpList dst_none = {0};
    CHECK(nvn_oplist_append(&dst_none, NVN_OP_SET_VIEWPORT, &viewport, (uint32_t)sizeof viewport));
    NvnListStore s2store = {0};
    failed = 1;
    CHECK(nvn_oplist_copy(&dst_none, &src_one, &s2store, &failed) && failed == 0);
    CHECK(dst_none.ops == 2u && dst_none.side && dst_none.side->records == 1u);
    CHECK(nvn_side_find(dst_none.side, 1u, &block, &block_bytes) && block_bytes == sizeof s0 &&
          !memcmp(block, &s0, sizeof s0));
    nvn_oplist_free(&dst_none);
    nvn_oplist_free(&src_one);
    nvn_list_store_free(&s2store);

    NvnOpList dst_with = {0};
    CHECK(nvn_oplist_append(&dst_with, NVN_OP_BIND_TEXTURE, &bind0, (uint32_t)sizeof bind0));
    CHECK(nvn_oplist_side_append(&dst_with, NVN_OP_BIND_TEXTURE, 0u, &s0, (uint32_t)sizeof s0));
    NvnOpList src_plain = {0};
    CHECK(nvn_oplist_append(&src_plain, NVN_OP_BARRIER, &bar, (uint32_t)sizeof bar));
    NvnListStore sp_store = {0};
    failed = 1;
    CHECK(nvn_oplist_copy(&dst_with, &src_plain, &sp_store, &failed) && failed == 0);
    CHECK(dst_with.ops == 2u && dst_with.side && dst_with.side->records == 1u &&
          dst_with.side->bytes == 16u + 8u + (uint32_t)sizeof s0);
    CHECK(!nvn_side_find(dst_with.side, 1u, &block, &block_bytes) && nvn_side_valid(dst_with.side));
    nvn_oplist_free(&dst_with);
    nvn_oplist_free(&src_plain);
    nvn_list_store_free(&sp_store);

    g_nvn_oplist_marks = 0;
    g_nvn_asagiri_native = 0;
}

static void test_side_copy_failures(void) {
    g_nvn_asagiri_native = 1;
    NvnNativeRasterDiscard d0;
    fill_raster_discard(&d0);
    NvnNativeBindTexture t0;
    fill_bind_texture(&t0);
    NvnNativeBindBuffer b0;
    fill_bind_buffer(&b0);
    NvnOpBindTexture bind = {0u, 1u, 0x400002000ull, 0u};
    NvnOpBindBuffer buffer = {NVN_BIND_UNIFORM, 0u, 2u, 0u, 0x400003000ull, 64u};
    NvnListStore store = {0};
    uint64_t failed = 1;

    /* Side growth fails: raw ops and later valid side records stay. */
    NvnOpList dst = {0};
    CHECK(nvn_oplist_append(&dst, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    CHECK(nvn_oplist_side_append(&dst, NVN_OP_BIND_TEXTURE, 0u, &d0, (uint32_t)sizeof d0));
    NvnOpList src = {0};
    CHECK(nvn_oplist_append(&src, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    CHECK(nvn_oplist_side_append(&src, NVN_OP_BIND_TEXTURE, 0u, &t0, (uint32_t)sizeof t0));
    CHECK(nvn_oplist_append(&src, NVN_OP_BIND_BUFFER, &buffer, (uint32_t)sizeof buffer));
    CHECK(nvn_oplist_side_append(&src, NVN_OP_BIND_BUFFER, 1u, &b0, (uint32_t)sizeof b0));
    test_fail_realloc_ptr = dst.side->data;
    CHECK(nvn_oplist_copy(&dst, &src, &store, &failed) && failed == 0);
    CHECK(dst.ops == 3u && dst.side && dst.side->records == 2u && nvn_side_valid(dst.side));
    const void* block = NULL;
    uint32_t bytes = 0;
    CHECK(nvn_side_find(dst.side, 0u, &block, &bytes) && !memcmp(block, &d0, sizeof d0));
    CHECK(!nvn_side_find(dst.side, 1u, &block, &bytes));
    CHECK(nvn_side_find(dst.side, 2u, &block, &bytes) && bytes == sizeof b0 && !memcmp(block, &b0, sizeof b0));
    nvn_oplist_free(&dst);
    nvn_oplist_free(&src);

    /* First side allocation fails: all raw ops are still copied and side stays NULL. */
    dst = (NvnOpList){0};
    const NvnOpViewport small_vp = {0u, 0.0f, 0.0f, 1.0f, 1.0f};
    CHECK(nvn_oplist_append(&dst, NVN_OP_SET_VIEWPORT, &small_vp, (uint32_t)sizeof small_vp));
    src = (NvnOpList){0};
    CHECK(nvn_oplist_append(&src, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    CHECK(nvn_oplist_side_append(&src, NVN_OP_BIND_TEXTURE, 0u, &t0, (uint32_t)sizeof t0));
    test_fail_next_malloc = 1;
    CHECK(nvn_oplist_copy(&dst, &src, &store, &failed) && failed == 0);
    CHECK(dst.ops == 2u && dst.side == NULL);
    nvn_oplist_free(&dst);
    nvn_oplist_free(&src);

    /* Invalid source side: only raw ops are copied, existing destination side stays. */
    dst = (NvnOpList){0};
    CHECK(nvn_oplist_append(&dst, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    CHECK(nvn_oplist_side_append(&dst, NVN_OP_BIND_TEXTURE, 0u, &d0, (uint32_t)sizeof d0));
    src = (NvnOpList){0};
    CHECK(nvn_oplist_append(&src, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    CHECK(nvn_oplist_side_append(&src, NVN_OP_BIND_TEXTURE, 0u, &t0, (uint32_t)sizeof t0));
    ((NvnNativeSideHeader*)src.side->data)->native_version = NVN_NATIVE_VERSION + 1u;
    CHECK(nvn_oplist_copy(&dst, &src, &store, &failed) && failed == 0);
    CHECK(dst.ops == 2u && dst.side && dst.side->records == 1u && dst.side->bytes == 40u);
    CHECK(!nvn_side_find(dst.side, 1u, &block, &bytes));
    nvn_oplist_free(&dst);
    nvn_oplist_free(&src);

    /* Raw append fails on the second op: the first copied raw op and its side record stay. */
    dst = (NvnOpList){0};
    CHECK(nvn_oplist_append(&dst, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    src = (NvnOpList){0};
    CHECK(nvn_oplist_append(&src, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    CHECK(nvn_oplist_side_append(&src, NVN_OP_BIND_TEXTURE, 0u, &t0, (uint32_t)sizeof t0));
    CHECK(nvn_oplist_append(&src, NVN_OP_BIND_BUFFER, &buffer, (uint32_t)sizeof buffer));
    CHECK(nvn_oplist_side_append(&src, NVN_OP_BIND_BUFFER, 1u, &b0, (uint32_t)sizeof b0));
    const size_t first_need = sizeof(NvnOpHeader) + sizeof bind;
    dst.cap = dst.used + first_need;
    test_fail_realloc_ptr = dst.data;
    failed = 1;
    CHECK(!nvn_oplist_copy(&dst, &src, &store, &failed) && failed == 0);
    CHECK(dst.ops == 2u && dst.side && dst.side->records == 1u && nvn_side_valid(dst.side));
    CHECK(nvn_side_find(dst.side, 1u, &block, &bytes) && bytes == sizeof t0 && !memcmp(block, &t0, sizeof t0));
    CHECK(!nvn_side_find(dst.side, 2u, &block, &bytes));
    nvn_oplist_free(&dst);
    nvn_oplist_free(&src);

    /* Dead CALL target: partial raw ops and their side records stay, with no record for the CALL. */
    dst = (NvnOpList){0};
    CHECK(nvn_oplist_append(&dst, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    src = (NvnOpList){0};
    CHECK(nvn_oplist_append(&src, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    CHECK(nvn_oplist_side_append(&src, NVN_OP_BIND_TEXTURE, 0u, &t0, (uint32_t)sizeof t0));
    NvnOpCall call = {0xDEADBEEFull};
    CHECK(nvn_oplist_append(&src, NVN_OP_CALL, &call, (uint32_t)sizeof call));
    failed = 0;
    CHECK(!nvn_oplist_copy(&dst, &src, &store, &failed) && failed == 0xDEADBEEFull);
    CHECK(dst.ops == 2u && dst.side && dst.side->records == 1u && nvn_side_valid(dst.side));
    CHECK(nvn_side_find(dst.side, 1u, &block, &bytes) && !memcmp(block, &t0, sizeof t0));
    CHECK(!nvn_side_find(dst.side, 2u, &block, &bytes));
    nvn_oplist_free(&dst);
    nvn_oplist_free(&src);

    /* Switch off: copy has no side buffer or records, and keeps an existing destination side unchanged. */
    src = (NvnOpList){0};
    CHECK(nvn_oplist_append(&src, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    CHECK(nvn_oplist_side_append(&src, NVN_OP_BIND_TEXTURE, 0u, &t0, (uint32_t)sizeof t0));
    dst = (NvnOpList){0};
    CHECK(nvn_oplist_append(&dst, NVN_OP_SET_VIEWPORT, &small_vp, (uint32_t)sizeof small_vp));
    uint8_t dst_side_before[64];
    uint32_t dst_side_bytes = 0;
    g_nvn_asagiri_native = 0;
    failed = 1;
    CHECK(nvn_oplist_copy(&dst, &src, &store, &failed) && failed == 0);
    CHECK(dst.ops == 2u && dst.side == NULL);
    nvn_oplist_free(&dst);

    g_nvn_asagiri_native = 1;
    dst = (NvnOpList){0};
    CHECK(nvn_oplist_append(&dst, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    CHECK(nvn_oplist_side_append(&dst, NVN_OP_BIND_TEXTURE, 0u, &d0, (uint32_t)sizeof d0));
    dst_side_bytes = dst.side->bytes;
    CHECK(dst_side_bytes <= sizeof dst_side_before);
    memcpy(dst_side_before, dst.side->data, dst_side_bytes);
    g_nvn_asagiri_native = 0;
    failed = 1;
    CHECK(nvn_oplist_copy(&dst, &src, &store, &failed) && failed == 0);
    CHECK(dst.ops == 2u && dst.side && dst.side->records == 1u && dst.side->bytes == dst_side_bytes);
    CHECK(!memcmp(dst.side->data, dst_side_before, dst_side_bytes));
    nvn_oplist_free(&dst);
    nvn_oplist_free(&src);
    g_nvn_asagiri_native = 0;
    nvn_list_store_free(&store);
}

static void test_side_lifetime(void) {
    g_nvn_asagiri_native = 1;
    NvnNativeBindTexture block;
    fill_bind_texture(&block);
    NvnOpBindTexture bind = {0u, 1u, 0x400002000ull, 0u};

    NvnListStore store = {0};
    NvnOpList l = {0};
    CHECK(nvn_oplist_append(&l, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    CHECK(nvn_oplist_side_append(&l, NVN_OP_BIND_TEXTURE, 0u, &block, (uint32_t)sizeof block));
    NvnNativeSide* side_ptr = l.side;
    uint32_t side_bytes = side_ptr->bytes;
    uint64_t handle = nvn_list_publish(&store, &l);
    CHECK(handle != 0 && l.side == NULL && l.data == NULL && l.ops == 0u && l.used == 0u);
    const NvnOpList* published = nvn_list_find(&store, handle);
    CHECK(published && published->side == side_ptr && published->side->bytes == side_bytes);
    test_watch_ptr = side_ptr;
    test_watch_frees = 0;
    nvn_list_unref(&store, handle);
    CHECK(nvn_list_live(&store) == 0u && test_watch_frees == 1u && store.slot[0]->list.side == NULL);
    nvn_list_store_free(&store);

    /* Free counts through the hook: the side descriptor and its buffer go once. */
    l = (NvnOpList){0};
    CHECK(nvn_oplist_append(&l, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    CHECK(nvn_oplist_side_append(&l, NVN_OP_BIND_TEXTURE, 0u, &block, (uint32_t)sizeof block));
    test_watch_ptr = l.side;
    test_watch_frees = 0;
    nvn_oplist_free(&l);
    CHECK(test_watch_frees == 1u && l.side == NULL && l.data == NULL && l.ops == 0u);

    /* Store free releases a live published list and its side. */
    memset(&store, 0, sizeof store);
    l = (NvnOpList){0};
    CHECK(nvn_oplist_append(&l, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    CHECK(nvn_oplist_side_append(&l, NVN_OP_BIND_TEXTURE, 0u, &block, (uint32_t)sizeof block));
    NvnNativeSide* watched = l.side;
    test_watch_ptr = watched;
    test_watch_frees = 0;
    handle = nvn_list_publish(&store, &l);
    CHECK(handle != 0 && nvn_list_find(&store, handle)->side == watched);
    nvn_list_store_free(&store);
    CHECK(test_watch_frees == 1u && store.slot == NULL && store.count == 0u);

    /* Frame release drops the side with the last list reference. */
    memset(&store, 0, sizeof store);
    l = (NvnOpList){0};
    CHECK(nvn_oplist_append(&l, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
    CHECK(nvn_oplist_side_append(&l, NVN_OP_BIND_TEXTURE, 0u, &block, (uint32_t)sizeof block));
    watched = l.side;
    test_watch_ptr = watched;
    test_watch_frees = 0;
    handle = nvn_list_publish(&store, &l);
    CHECK(handle != 0);
    NvnPendingFrame frame = {0};
    CHECK(nvn_frame_add_lists(&frame, &store, &handle, 1u, NULL) == NVN_FRAME_ADDED);
    nvn_list_unref(&store, handle);
    CHECK(nvn_list_live(&store) == 1u && nvn_list_find(&store, handle)->side != NULL && test_watch_frees == 0u);
    nvn_frame_release(&frame, &store);
    CHECK(nvn_list_live(&store) == 0u && test_watch_frees == 1u && store.slot[0]->list.side == NULL);
    nvn_list_store_free(&store);
    test_watch_ptr = NULL;

    /* Deep CALL chain: every list and side is released once. */
    memset(&store, 0, sizeof store);
    uint64_t prev = 0;
    const uint32_t depth = 200u;
    for (uint32_t i = 0; i < depth; i++) {
        NvnOpList node = {0};
        CHECK(nvn_oplist_append(&node, NVN_OP_BIND_TEXTURE, &bind, (uint32_t)sizeof bind));
        CHECK(nvn_oplist_side_append(&node, NVN_OP_BIND_TEXTURE, 0u, &block, (uint32_t)sizeof block));
        if (prev) {
            NvnOpCall call = {prev};
            CHECK(nvn_oplist_append(&node, NVN_OP_CALL, &call, (uint32_t)sizeof call));
            CHECK(nvn_list_ref(&store, prev));
        }
        uint64_t next = nvn_list_publish(&store, &node);
        CHECK(next != 0 && node.side == NULL);
        if (prev) nvn_list_unref(&store, prev);
        prev = next;
    }
    CHECK(nvn_list_live(&store) == depth);
    nvn_list_unref(&store, prev);
    CHECK(nvn_list_live(&store) == 0u && store.leaked == 0u);
    nvn_list_store_free(&store);
    g_nvn_asagiri_native = 0;
}

int main(void) {
    CHECK(g_nvn_asagiri_native == 0);
    CHECK(test_live_count == 0u && test_double_frees == 0u);
    test_side_format();
    test_side_append_sequence();
    test_side_append_checked();
    test_side_alignment_and_find();
    test_switch_and_registration();
    test_side_copy();
    test_side_copy_failures();
    test_side_lifetime();
    CHECK(test_live_count == 0u);
    CHECK(test_double_frees == 0u);
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("nvn_side: ok\n");
    return 0;
}

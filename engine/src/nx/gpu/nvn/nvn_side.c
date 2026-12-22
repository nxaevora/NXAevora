/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#include "nx/gpu/nvn/nvn_cmdlist.h"
#include <stdlib.h>
#include <string.h>

#define SIDE_MIN_CAPACITY 64u
#define SIDE_RECORD_MIN_BYTES (NVN_SIDE_RECORD_HEADER_BYTES + NVN_NATIVE_HEADER_BYTES)

static const NvnNativeSideHeader* side_header(const NvnNativeSide* side) {
    return (const NvnNativeSideHeader*)side->data;
}

static int side_block_valid(const void* block, uint32_t block_bytes) {
    if (!block || block_bytes < NVN_NATIVE_HEADER_BYTES || block_bytes % NVN_SIDE_ALIGN != 0) return 0;
    NvnNativeHeader header;
    memcpy(&header, block, sizeof header);
    return header.native_version == NVN_NATIVE_VERSION && header.native_bytes == block_bytes;
}

static int side_header_valid(const NvnNativeSide* side) {
    if (!side || !side->data || ((uintptr_t)side->data % NVN_SIDE_ALIGN) != 0) return 0;
    const NvnNativeSideHeader* header = side_header(side);
    if (header->native_version != NVN_NATIVE_VERSION || header->reserved != 0) return 0;
    if (header->record_count == 0 || header->native_bytes < NVN_SIDE_HEADER_BYTES) return 0;
    if (header->native_bytes % NVN_SIDE_ALIGN != 0) return 0;
    if (side->bytes != header->native_bytes || side->records != header->record_count) return 0;
    if (side->cap < side->bytes) return 0;
    return 1;
}

static int side_record_at(const NvnNativeSide* side, uint32_t pos, NvnSideRecordHeader* record) {
    if (pos < NVN_SIDE_HEADER_BYTES || pos > side->bytes || pos % NVN_SIDE_ALIGN != 0 ||
        side->bytes - pos < NVN_SIDE_RECORD_HEADER_BYTES)
        return 0;
    memcpy(record, side->data + pos, sizeof *record);
    if (record->record_bytes < SIDE_RECORD_MIN_BYTES || record->record_bytes % NVN_SIDE_ALIGN != 0 ||
        record->record_bytes > side->bytes - pos)
        return 0;
    return side_block_valid(side->data + pos + NVN_SIDE_RECORD_HEADER_BYTES,
                            record->record_bytes - NVN_SIDE_RECORD_HEADER_BYTES);
}

int nvn_side_valid(const NvnNativeSide* side) {
    if (!side) return 1;
    if (!side_header_valid(side)) return 0;
    uint32_t pos = NVN_SIDE_HEADER_BYTES, count = 0, last_ordinal = 0;
    while (pos < side->bytes) {
        NvnSideRecordHeader record;
        if (!side_record_at(side, pos, &record)) return 0;
        if (count && record.op_ordinal <= last_ordinal) return 0;
        last_ordinal = record.op_ordinal;
        count++;
        pos += record.record_bytes;
    }
    return pos == side->bytes && count == side->records && last_ordinal == side->last_ordinal;
}

int nvn_side_next(const NvnNativeSide* side, size_t* pos, uint32_t* op_ordinal, const void** block,
                  uint32_t* block_bytes) {
    if (!pos || !op_ordinal || !block || !block_bytes) return 0;
    if (!side || !side_header_valid(side)) return 0;
    if (*pos < NVN_SIDE_HEADER_BYTES || *pos > side->bytes) return 0;
    NvnSideRecordHeader record;
    if (!side_record_at(side, (uint32_t)*pos, &record)) return 0;
    *op_ordinal = record.op_ordinal;
    *block = side->data + *pos + NVN_SIDE_RECORD_HEADER_BYTES;
    *block_bytes = record.record_bytes - NVN_SIDE_RECORD_HEADER_BYTES;
    *pos += record.record_bytes;
    return 1;
}

int nvn_side_find(const NvnNativeSide* side, uint32_t op_ordinal, const void** block, uint32_t* block_bytes) {
    if (!block || !block_bytes) return 0;
    if (!side || !nvn_side_valid(side)) return 0;
    size_t pos = NVN_SIDE_HEADER_BYTES;
    uint32_t ordinal, bytes;
    const void* found;
    while (nvn_side_next(side, &pos, &ordinal, &found, &bytes)) {
        if (ordinal == op_ordinal) {
            *block = found;
            *block_bytes = bytes;
            return 1;
        }
        if (ordinal > op_ordinal) break;
    }
    return 0;
}

static int side_append(NvnNativeSide** side, uint32_t op_ordinal, const void* block, uint32_t block_bytes,
                       int full_check) {
    if (!side || !side_block_valid(block, block_bytes)) return 0;
    if (block_bytes > UINT32_MAX - NVN_SIDE_RECORD_HEADER_BYTES) return 0;
    const uint32_t record_bytes = NVN_SIDE_RECORD_HEADER_BYTES + block_bytes;
    NvnNativeSide* current = *side;
    if (current) {
        const int ok = full_check ? nvn_side_valid(current) : side_header_valid(current);
        if (!ok || op_ordinal <= current->last_ordinal) return 0;
    }
    const uint32_t used = current ? current->bytes : NVN_SIDE_HEADER_BYTES;
    if (used > UINT32_MAX - record_bytes) return 0;
    const uint32_t needed = used + record_bytes;
    if (needed % NVN_SIDE_ALIGN != 0) return 0;
    NvnNativeSide* fresh = current;
    if (!fresh) {
        fresh = malloc(sizeof *fresh);
        if (!fresh) return 0;
        fresh->data = NULL;
        fresh->bytes = NVN_SIDE_HEADER_BYTES;
        fresh->cap = 0;
        fresh->records = 0;
        fresh->last_ordinal = 0;
    }
    if (needed > fresh->cap) {
        uint32_t cap = fresh->cap ? fresh->cap : SIDE_MIN_CAPACITY;
        while (cap < needed) {
            if (cap > UINT32_MAX / 2u) {
                cap = needed;
                break;
            }
            cap *= 2u;
        }
        uint8_t* data = realloc(fresh->data, cap);
        if (!data) {
            if (!current) free(fresh);
            return 0;
        }
        fresh->data = data;
        fresh->cap = cap;
    }
    NvnSideRecordHeader header = {op_ordinal, record_bytes};
    memcpy(fresh->data + fresh->bytes, &header, sizeof header);
    memcpy(fresh->data + fresh->bytes + NVN_SIDE_RECORD_HEADER_BYTES, block, block_bytes);
    fresh->bytes = needed;
    fresh->records++;
    fresh->last_ordinal = op_ordinal;
    NvnNativeSideHeader* side_header_out = (NvnNativeSideHeader*)fresh->data;
    side_header_out->native_version = NVN_NATIVE_VERSION;
    side_header_out->native_bytes = fresh->bytes;
    side_header_out->record_count = fresh->records;
    side_header_out->reserved = 0;
    *side = fresh;
    return 1;
}

int nvn_side_append(NvnNativeSide** side, uint32_t op_ordinal, const void* block, uint32_t block_bytes) {
    return side_append(side, op_ordinal, block, block_bytes, 1);
}

int nvn_side_append_valid(NvnNativeSide** side, uint32_t op_ordinal, const void* block, uint32_t block_bytes) {
    return side_append(side, op_ordinal, block, block_bytes, 0);
}

void nvn_side_free(NvnNativeSide* side) {
    if (!side) return;
    free(side->data);
    side->data = NULL;
    free(side);
}

uint32_t nvn_side_produce(NvnSideProduceFn produce, void* ctx, void* block, uint32_t cap) {
    if (!g_nvn_asagiri_native || !produce || !block || !cap) return 0;
    return produce(ctx, block, cap);
}

int nvn_side_descriptor_register(const uint32_t* words, uint32_t word_count,
                                 void (*write_word)(void* ctx, uint32_t index, uint32_t word), void* write_ctx,
                                 int (*remember)(void* ctx), void* remember_ctx) {
    if (!words || !write_word || !word_count) return 0;
    for (uint32_t i = 0; i < word_count; i++) write_word(write_ctx, i, words[i]);
    if (!g_nvn_asagiri_native || !remember) return 1;
    return remember(remember_ctx) ? 1 : 0;
}

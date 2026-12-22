/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#ifndef SNX_NVN_SIDE_H
#define SNX_NVN_SIDE_H
#include <stddef.h>
#include <stdint.h>

/* The optional native side buffer of one command list. The serialized buffer starts with a 16-byte header, then one
   record per op with a native block, with no gaps or trailing bytes. A NULL side means no records. */
#define NVN_SIDE_HEADER_BYTES 16u
#define NVN_SIDE_RECORD_HEADER_BYTES 8u
#define NVN_SIDE_ALIGN 8u

typedef struct {
    uint32_t native_version, native_bytes, record_count, reserved;
} NvnNativeSideHeader;
typedef struct {
    uint32_t op_ordinal, record_bytes;
} NvnSideRecordHeader;
typedef struct {
    uint8_t* data;         /* the side buffer allocation: header at offset 0, then the records */
    uint32_t bytes;        /* used bytes, equal to the header's native_bytes */
    uint32_t cap;
    uint32_t records;      /* equal to the header's record_count */
    uint32_t last_ordinal; /* the op_ordinal of the last record */
} NvnNativeSide;

_Static_assert(sizeof(NvnNativeSideHeader) == NVN_SIDE_HEADER_BYTES, "the side header is 16 bytes");
_Static_assert(sizeof(NvnSideRecordHeader) == NVN_SIDE_RECORD_HEADER_BYTES, "the record prefix is 8 bytes");

/* 1 when side is well formed, also for NULL (no records). Checks the version, reserved field, alignment, sizes,
   strictly increasing ordinals, native block headers, and that the records cover native_bytes with no gaps. */
int nvn_side_valid(const NvnNativeSide* side);
/* Appends one native block as the side record of op_ordinal. The side is allocated on the first record. 0 when the
   block or side is malformed, op_ordinal is not after the last record, or memory is out of. The side is unchanged
   then. */
int nvn_side_append(NvnNativeSide** side, uint32_t op_ordinal, const void* block, uint32_t block_bytes);
/* The same append without the O(n) validation of the records already in the side. The caller must ensure that *side
   is NULL or valid (nvn_side_valid(*side)). The side is unchanged on failure. */
int nvn_side_append_valid(NvnNativeSide** side, uint32_t op_ordinal, const void* block, uint32_t block_bytes);
/* Reads the record at *pos (start at NVN_SIDE_HEADER_BYTES), then moves *pos past it. 0 at the end or on a malformed
   side. */
int nvn_side_next(const NvnNativeSide* side, size_t* pos, uint32_t* op_ordinal, const void** block,
                  uint32_t* block_bytes);
/* 1 with the native block of op_ordinal, 0 when there is no such record or the side is malformed. */
int nvn_side_find(const NvnNativeSide* side, uint32_t op_ordinal, const void** block, uint32_t* block_bytes);
void nvn_side_free(NvnNativeSide* side);
/* Builds a native block only when SNX_ARCEUS_ASAGIRI_NATIVE is on. Returns the block size, or 0 when off or
   refused. */
typedef uint32_t (*NvnSideProduceFn)(void* ctx, void* block, uint32_t cap);
uint32_t nvn_side_produce(NvnSideProduceFn produce, void* ctx, void* block, uint32_t cap);
/* Writes every descriptor word first, then updates the optional native index only when the switch is on. A failed
   index update is non-fatal and returns 0; the descriptor words stay written. */
int nvn_side_descriptor_register(const uint32_t* words, uint32_t word_count,
                                 void (*write_word)(void* ctx, uint32_t index, uint32_t word), void* write_ctx,
                                 int (*remember)(void* ctx), void* remember_ctx);

#endif

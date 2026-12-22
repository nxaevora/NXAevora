/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* Pure native value block builders for the NVN command producers: bind state, vertex attrib, raster and program.
   The module has no runtime dependency, so the host tests link it with nvn_params.c alone. */
#ifndef SNX_NVN_BUILD_H
#define SNX_NVN_BUILD_H
#include "nx/gpu/nvn/nvn_cmdlist.h"
#include "nx/gpu/nvn/nvn_params.h"
#include <stdint.h>

/* Decodes one BIND_STATE into its kind-specific native block. 0 for an unknown kind. */
uint32_t bind_state_native_build(const NvnOpBindState* op, NvnNativeBindStateBlock* native);
/* Decodes one BIND_VERTEX_ATTRIB: the header then count 16-byte attribute records. */
uint32_t vertex_attrib_native_build(const NvnOpBindVertexAttrib* op, NvnNativeBindVertexAttrib* native);
/* Decodes one SET_RASTER into its which-specific native block. 0 for an unknown kind. */
uint32_t raster_native_build(const NvnOpRaster* op, NvnNativeRasterBlock* native);
/* Builds the BIND_PROGRAM native header and, for a compute program, its compute stage record. */
void program_native_build(const NvnOpBindProgram* op, uint32_t generation, NvnNativeBindProgram* native);

/* Side-record policy of the native dispatch. The raw op is kept in every case. */
typedef enum {
    NVN_NATIVE_SIDE_APPENDED = 0,
    NVN_NATIVE_SIDE_OMIT_BUILDER = 1,
    NVN_NATIVE_SIDE_OMIT_RECORD = 2
} NvnNativeSideOutcome;
/* 1 when a side block is wanted: native switch on and a producer present. */
uint32_t nvn_native_side_wanted(uint32_t native_enabled, uint32_t has_producer);
/* Ordinal of the raw op just appended to a list of ops_after_append ops; 0 for a zero count. */
uint32_t nvn_native_side_ordinal(uint32_t ops_after_append);
/* Builder refusal (0 bytes) takes precedence over the record append result. */
NvnNativeSideOutcome nvn_native_side_outcome(uint32_t block_bytes, uint32_t append_ok);

#endif

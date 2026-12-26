/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The Asagiri renderer instance (gpu/nvn/nvn_asagiri.c): created at the end of the Vulkan renderer start, destroyed by
   the renderer's shutdown callback, and the engine side of the frame submission path. */
#ifndef SNX_NVN_ASAGIRI_H
#define SNX_NVN_ASAGIRI_H
#include "common/filesystem/host.h"
#include "nx/gpu/nvn/nvn_cmdlist.h"
#include "nx/gpu/nvn/nvn_objtab.h"

/* Creates the Asagiri instance when Asagiri is built and g_nvn_asagiri_native is not 0. Returns 1 on success, when
   Asagiri is not active, during shutdown, or when asagiri_create fails (the legacy Vulkan path continues); returns 0
   when the Vulkan device or graphics queue is missing and the renderer cannot start. */
int nvn_asagiri_start(void);
/* Closes submission admission, waits for active submissions, destroys the instance when there is one, then clears it
   and the active flag. On wait timeout it logs a warning, leaks the instance and keeps admission closed. */
void nvn_asagiri_shutdown(void);
/* 1 when the Asagiri instance was created successfully, else 0. */
int nvn_asagiri_active(void);
/* Submits the frame's listed handles to Asagiri when the instance is active and not fallen back. Returns 1 when
   Asagiri accepted the submission (the caller skips the legacy replay), 0 when the caller runs the legacy replay. */
int nvn_asagiri_submit_frame(const uint64_t* handles, uint32_t count, int is_frame_last);
/* 1 when an Asagiri submission was refused or its serialization failed and the legacy path stays on, else 0. */
int nvn_asagiri_fallen_back(void);
/* The live list store of nvn_native.c and its lock: the Asagiri submission path reads them on the GPU thread. */
NvnListStore* nvn_asagiri_lists_store(void);
PMutex* nvn_asagiri_lists_lock(void);
/* The live object table of nvn_native.c and its lock: object_find reads the object records under the lock. */
NvnObjTab* nvn_asagiri_objtab(void);
PMutex* nvn_asagiri_objs_lock(void);
/* Drops the cached SPIR-V and binding layout of one program; the object removal path calls this. */
void nvn_asagiri_shader_cache_remove(uint64_t program_address);
/* Reports a new generation of one NVN object to Asagiri when it is active. Internal NVN kinds are ignored; a refusal
   logs one warning and changes nothing. */
void nvn_asagiri_object_changed(NvnObjKind nvn_kind, uint64_t address, uint32_t generation);
/* Reports the removal of one NVN object to Asagiri when it is active. A removed program drops its cached shaders
   first; internal NVN kinds are ignored; a refusal logs one warning and changes nothing. */
void nvn_asagiri_object_removed(NvnObjKind nvn_kind, uint64_t address, uint32_t generation);

#endif

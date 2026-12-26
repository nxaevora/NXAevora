<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the NXAevora contributors -->

# NVN on Vulkan

This document tells how NXAevora Engine runs the game's NVN graphics on the host. It covers the two paths, the hook that replaces the game's NVN library, the host objects, the command lists, the frame job, the replay, the fences and the shader translator. It is for contributors who change the GPU front end or the native NVN layer.

## How it works

### The two paths

| Path | Selection | What runs |
| --- | --- | --- |
| Old path | `nvn_legacy=1` | The game's own NVN library runs as guest A64 code. Its GPFIFO submissions go through `engine/src/nx/hle/services/nvdrv.c` into `gpu_submit` in `engine/src/nx/gpu/gpu.c`. The GPU thread decodes the Maxwell stream in `engine/src/nx/gpu/maxwell/` and the Vulkan renderer in `engine/src/nx/gpu/vk/` draws it. |
| Native path | `nvn_legacy=0`, the default | The host answers the NVN calls. The game's library is not run. The host records the objects and the command lists, and the GPU thread replays them into Maxwell methods. |

The setting is `nvn_legacy` in `engine/src/nx/runtime/settings.txt`: an int, 0 or 1, default 0, read at startup, with the words `Off|On`. `nvn_native_init` returns at once when it is set.

A setting named `nvn_native` does not exist in the code. Every match in `engine/src` is an identifier prefix such as `nvn_native_init`, a handler name or a comment. `engine/docs/DEPRECATIONS.md` records the removal. Use `nvn_legacy`.

### How the native path takes the calls

| Step | Function | What it does |
| --- | --- | --- |
| 1 | `nvn_native_init` | Called from `snx_main` before any guest thread runs. It finds `nvnBootstrapLoader` with `kernel_find_symbol_exact`, checks that the entry is inside the code range and aligned, checks that its dispatch slot is not empty, and puts `bootstrap_native` in the slot. It sets `active = 1` only after the hook succeeds. |
| 2 | `bootstrap_native` | Reads the requested name from the guest pointer with `nvn_guest_name_read`, answers it from the host name table through `host_lookup`, and installs a handler with `install`. For `nvnDeviceGetProcAddress` it puts `getproc_native` in that function's slot once. |
| 3 | `getproc_native` | Answers every later `nvnDeviceGetProcAddress` call from the host name table, and installs a handler for every other name. |
| 4 | `proc_table_build` | Finds the `sdk` module, compares its build id with `known_library.build_id`, reads the NVN name offset table, the name strings and the address table from the module's rodata and data, and checks their spans and the addresses. It runs at the first lookup. |
| 5 | `install` | Checks that the resolved address is inside the code range and aligned, records the name and handler in `slots`, and puts `native_call` in `g_disp[(addr-g_code_lo) / 4]`. |
| 6 | `native_call` | Runs the handler and then sets `c->pc = x30`. Without this step the caller ran its last block again. |

The device argument of `nvnDeviceGetProcAddress` is not read. The host answers from the name table, so the library lookup does not run.

When the bootstrap symbol, its code range or its dispatch slot is missing, `nvn_native_init` logs one warning and returns with the native path inactive. The game's own library then runs, exactly as with `nvn_legacy=1`. The native layer does not fake a success.

### The host objects

`NvnObjTab` in `engine/src/nx/gpu/nvn/nvn_objtab.h` keeps one record for each NVN object, keyed by the guest address. The game allocates the object memory. The host never writes it. The record holds the address, the kind, a generation and zero-filled host data. `nvn_objtab_put` makes or replaces a record and increases the generation, `nvn_objtab_remove` removes a live record, and `nvn_objtab_valid` checks a generation. The table has no lock. Its owner serializes the calls.

| Kind | Owner | End of life |
| --- | --- | --- |
| Device | `h_device_initialize` | Kept to the process end. `nvnDeviceFinalize` is not supported and logs that the records stay. |
| Queue | `h_queue_initialize` | Kept to the process end. `nvnQueueFinalize` is not supported and logs that the record stays. |
| Window | `h_window_initialize` | `h_window_finalize` removes the record. The images belong to the window. |
| Memory pool | `h_memory_pool_initialize` | `h_memory_pool_finalize` removes the record, unmaps the GPU ranges and frees the GPU address. A failed initialize removes its record. |
| Buffer | `h_buffer_initialize` | A failed initialize removes the half-made record. `h_buffer_finalize` is a no-op, so the record stays, as the library leaves the object readable. |
| Texture | `h_texture_initialize` | A failed initialize removes the half-made record. `h_texture_finalize` is a no-op, so the record stays. Imports are refused with a log line. |
| Sampler | `h_sampler_initialize` | `h_sampler_finalize` is a no-op, so the record stays. |
| Command buffer | `h_command_buffer_initialize` | `h_command_buffer_finalize` releases its owned list references and removes the record. |
| Sync | `h_sync_initialize` | `h_sync_finalize` removes the record. |
| State and builder records | Their builders and setters | Kept in the same table. The builders (`DeviceBuilderRec`, `QueueRec`, `WindowRec` and the rest) hold the values until the object is created. |

The pure layout and descriptor encoders are in `engine/src/nx/gpu/nvn/nvn_params.c`. They make the storage sizes, the alignments, the descriptor words and the buffer and texture checks without guest memory.

### Command buffers

A recording appends host ops to an `NvnOpList` in `engine/src/nx/gpu/nvn/nvn_cmdlist.h`. The op codes cover pools, render targets, viewports, scissors, clears, barriers, calls, binds, draws, dispatches, copies, counters, events, syncs and uniforms. `nvn_oplist_append` pads each payload to the alignment and refuses a payload above `NVN_OP_MAX_PAYLOAD`. `NvnOpPool` replaces `reserved` with `native_epoch` so pool ops carry the native epoch alongside the legacy generation. When Asagiri native recording is active, `NvnOpList` also carries an optional side buffer for native GPU values.

`h_command_buffer_end_recording` calls `nvn_list_publish` in `engine/src/nx/gpu/nvn/nvn_cmdlist.c`. The list moves into an `NvnListStore` slot and the call returns a handle. The handle names the slot and a generation, is never 0 and has bit 0 clear. The list is immutable after that.

The store keeps a reference count for each live list. `nvn_list_find` returns the list of a live handle, `nvn_list_ref` adds a reference, and `nvn_list_unref` removes one. The last reference frees the list and gives up the references of its CALL ops. A CALL op takes a new reference before the copy, so a copied list does not depend on its source.

A queue keeps a pending frame in `engine/src/nx/gpu/nvn/nvn_frame.h`. The frame holds one reference of each submitted list and the tokens that `nvnQueueFenceSync` named. The limits are `NVN_FRAME_LISTS_MAX` 65536 lists and `NVN_FRAME_TOKENS_MAX` 256 tokens. A frame that does not fit logs a line and does not add the new handles.

### Native recording (Asagiri)

With `SNX_ARCEUS_ASAGIRI_NATIVE=1` (default 0), command recording writes native GPU values beside the raw NVN words into an optional side buffer on `NvnOpList`. The side buffer is allocated only when Asagiri is active. `engine/src/nx/gpu/nvn/nvn_resolve.c` and `engine/src/nx/gpu/nvn/nvn_resolve.h` provide the texture index hash map, the resolve cache and the pool-VA buffer range index. `engine/src/nx/gpu/nvn/nvn_build.c` and `engine/src/nx/gpu/nvn/nvn_build.h` provide the command builders and the side policy helpers.

`NvnNativeHeader` uses 8-byte alignment (`NVN_NATIVE_ALIGN`, `_Alignas`), and `NvnNativeRasterPolygonOffset` stores its factor fields as `float` instead of `uint32_t`. When `nvn_oplist_copy` appends ops from a source list, it shifts the copied side-record ordinals by `dst->ops`.

To track object lifetimes for native recording without changing legacy `generation` semantics, `NvnObj` in `engine/src/nx/gpu/nvn/nvn_objtab.h` adds `native_epoch` (`uint32_t`) and `native_finalized` (`uint8_t`) after `generation`, and `NvnObjTab` adds `next_native_epoch` (`uint32_t`). Native epochs start at 1, and 0 never names an epoch. Three pure helpers in `engine/src/nx/gpu/nvn/nvn_objtab.c` manage this state:

- `nvn_objtab_native_reinit` assigns a fresh epoch and clears `native_finalized`.
- `nvn_objtab_native_finalize` sets `native_finalized` and is idempotent.
- `nvn_objtab_native_valid` checks the kind, that `native_finalized` is clear and that the epoch matches; epoch 0 never matches.

`nvn_objtab_put` sets a fresh non-zero `native_epoch` and skips 0 on wrap, while `nvn_objtab_remove` sets `native_finalized = 1`. `h_buffer_initialize` calls `nvn_objtab_native_reinit` and `h_buffer_finalize` calls `nvn_objtab_native_finalize`. Texture pool initialization and sampler pool initialization call `nvn_objtab_native_reinit`, and `h_texture_pool_finalize`, `h_sampler_pool_finalize` and `h_texture_finalize` call `nvn_objtab_native_finalize`. `NvnTexture` records `pool_generation` and `DescriptorPoolRec` records `memory_pool_generation`. `CommandBufferRec` tracks `texture_pool_native_epoch`; `command_pool_track` copies the cached native epoch from the pool tracker, and `command_resolve_texture` validates the tracked epoch with `nvn_objtab_native_valid`.

### The frame job and the replay

`nvnQueueSubmitCommands` adds the lists to the pending frame of the queue. `nvnQueueFlush`, `nvnQueueFinish`, `nvnQueuePresentTexture`, a fence with the flush-for-CPU flag and a submit with such a fence call `queue_post_frame`. It promises one syncpoint increment and sets the fence values. The caller then queues `frame_run` with `gpu_call`.

The GPU thread runs `frame_run`:

1. `frame_begin` starts the frame.
2. `frame_read_parts` reads the window or the texture target. A flush job skips this step.
3. `frame_replay_init` replays the queue init macro words, in the first job of a queue only.
4. `frame_set_target` binds the window or the texture target. A flush job skips this step.
5. `frame_replay_lists` calls `nvn_replay_list` for each submitted list.
6. `frame_end` ends the stream and increments the queue syncpoint.
7. `frame_show` presents a window image through `g_renderer->present_buffer`. A flush job skips this step.
8. `frame_finish` frees the image state and the list references.

`nvn_replay_list` in `engine/src/nx/gpu/nvn/nvn_replay.c` walks the ops and turns each one into Maxwell 3D methods through `NvnReplayEnv`. The module has no lock, no global state and no allocation, so a host test can run it. A bad op calls `fault` and is skipped, then the replay goes on. `nvn_native_replay_env` in `nvn_native.c` fills the environment: methods go to `maxwell3d_method` on a private channel from `gpu_channel_open`, and the lists, descriptor pools and render target textures are read from the host records. `replay_host_descriptor_pool` takes `objs_lock` shared instead of exclusive.

When `asagiri_native` is set in `NvnReplayEnv`, `nvn_replay_list` dispatches bind ops through the tri-state native callbacks `bind_texture_native` and `bind_buffer_native`. A callback returns 1 when the native record was consumed, 0 to fall back to the raw op, or a negative value to fault without raw fallback. Unconsumed side records invoke `side_fallback` with `LOG_LIMIT(REPLAY_LOG_LIMIT)` logging.

The render targets are in `engine/src/nx/gpu/nvn/nvn_rt.h`. `nvn_rt_emit` writes `COLOR_TARGET_CONTROL`, up to 8 target blocks, the disable words, the null depth words, `SURFACE_CLIP` and the sample mode. A refused request writes nothing and calls `fault` once. The same module holds the word builders for `ClearTexture`, `CopyTextureToTexture`, the buffer and texture copies and the downsample.

### Present and fences

`h_queue_present_texture` marks the image PRESENTED and posts a `NVN_FRAME_PRESENT` job. `frame_show` presents through `g_renderer->present_buffer`. `frame_finish` frees the image and the list references and signals `frame_done_cv`.

A window acquire paces outside the object lock with `present_pace`, picks a FREE image, and waits on `frame_done_cv` only while an image is PRESENTED. With no free and no presented image it fails with `no free window image` and writes `NVN_WINDOW_INVALID_INDEX`. A successful acquire signals the sync. `h_sync_wait` waits on the queue's syncpoint value with the timeout and compares across the 32-bit wrap. `h_queue_finish` waits on the same value. A cross-queue wait on a pending fence is not supported. It returns 0 with a log line.

### Threads and locks

Guest game threads run the host handlers on their guest cores through `native_call`. The GPU thread runs the frame jobs through `gpu_thread` and `gpu_call` in `engine/src/nx/gpu/gpu.c`.

| Lock | Mode | What it protects |
| --- | --- | --- |
| `objs_lock` | Exclusive | The object records and their generations, for a handler that creates, changes or removes a record. |
| `objs_lock` | Shared | The command buffer handlers, which change only their own command buffer, so several threads can record at the same time. The buffer handlers `h_buffer_map`, `h_buffer_get_address` and `h_buffer_get_size` also take it, because they read the records and write none. |
| `lists_lock` | Exclusive | The published list store. |
| `slots_lock` | Exclusive | The handler slots and the NVN name table build. |

A command buffer has an owner thread id. `command_hold` takes `objs_lock` shared, claims the command buffer with one compare-and-swap on its owner id, and falls back to the exclusive lock when another thread owns it. The record changes only under its owner.

The lock order is `objs_lock`, then `lists_lock`, then the GPU queue lock. Never take `objs_lock` with `lists_lock` or the GPU queue lock held. `frame_done_cv` wakes the image waiters.

### An unhandled function

`handler_for` looks a name up in `native_procs`. A name that is not there gets `missing_handler`. On the first call of that function, `missing_handler` either stops the game with a fatal line that names the function and the first four arguments, or logs one line and returns 0. The setting is `nvn_native_missing`: an int, 0 or 1, default 1, read at startup, with the words `Log|Stop`.

A lookup of a name that the NVN library does not have also stops the game, unless `nvn_native_missing=0`. In that case it logs the name, at most 16 names.

At a clean exit, `nvn_native_report` lists the resolved addresses, the number without a handler and the missing functions that the game called. `snx_save_before_exit` calls it.

### The shader translator

`engine/src/nx/gpu/shader/shader.h` is the translator. `shader_to_spirv` translates a Maxwell graphics program and `shader_compute_to_spirv` translates a compute program. Both return allocated SPIR-V words. The module holds `decode.c`, `shader.c`, `structure.c`, `spirv_translate.c`, `spirv_compute.c`, `corpus.c` and `shipped.c`.

The translator is shared by both NVN paths. The renderer makes pipelines from the game's shader code in `engine/src/nx/gpu/vk/`. The translated shaders and the pipelines are cached in `shader_cache/`. The runtime change `0002-global-red-add-u64` adds `RED.E.ADD.64` to the translator and declares `Int64Atomics`, so each global buffer gets a 64-bit aliased view. It also needs the device feature `shaderBufferInt64Atomics`. A device without the feature refuses the program.

### Storage result landing

A storage shader result lands in guest memory by copying its changed bytes. A byte lands when the result changed it and the guest still holds the original byte. The landing uses one of three passes, chosen once at start:

1. With AVX-512BW (`landing_masked_supported`) and a contiguous host pointer for the result, 64-byte masked stores under a byte mask (`landing_masked`).
2. Otherwise, with AVX2 and BMI1 (`landing_avx2_supported`), the AVX2 run pass in `landing_runs`.
3. Otherwise, the word compares in `landing_runs`.

The start line names the pass. It reads `perf-landing: on (level 3), storage results land` and then one of these texts:

- `with 64-byte masked stores (AVX-512BW), 32-byte run masks (AVX2) without a host pointer`, with AVX-512BW and AVX2.
- `with 64-byte masked stores (AVX-512BW)`, with AVX-512BW and without AVX2.
- `with 32-byte run masks (AVX2)`, with AVX2 and without AVX-512BW.
- `with word compares: no AVX2 on this CPU or OS`, with neither.

The AVX2 run pass compares 32 bytes at a time. It builds a 32-bit mask of the bytes that land, and it finds the runs from that mask with bit scans. It writes the same bytes in the same sequence as the word compares. A 32-byte block with no changed byte closes any open run at its start, and the pass does not read the current guest bytes of that block. The bytes after the last whole 32-byte block go to the word compares.

### Held transform feedback results

By default (`SNX_ARCEUS_XFB_HOLD` unset or `1`), a transform feedback result stays in its Vulkan buffer on the GPU when the capture provably fills its whole range (`PXF_WHOLE` in `render.c` and `perf_times.h`). Every other capture takes the ordinary path. With `SNX_ARCEUS_XFB_HOLD=0` (or any value other than `1`), the result is copied to guest memory when its frame ends. A held result is kept in a list of its own, and it has a page index of its own. Each held result is entered in that index under each guest CPU page that it covers. The index does not depend on `SNX_ARCEUS_PERF_COMPARE`. A held result is never in the index of the ordinary results, and an ordinary result is never in the index of the held results. At each submit, `vk_buf_host_barrier` copies the held results of that submit into the host-cached back ring, so a landing reads cached memory instead of the uncached output ring. A result that gets no copy still lands from the output ring.

A held result ends in one of three ways. Each way removes it from its list and its index at once:

1. It is superseded when a new whole capture of a later frame takes exactly the same guest range, with the same address and the same size. The new capture passes over the older held result in `vk_buf_copy_capture` (`g_pass_over` in `buffer.c`), and `vk_buf_writable_commit` takes the older result out with `xfb_supersede` using the frame number of the new result. An abandoned draw keeps the older result, and two results of the same frame both stay held. The old result is discarded without a landing.
2. It lands when the frame slot that holds it is recycled (`landed_recycle`). The landing copies its bytes to guest memory.
3. It lands when an access or a change needs its bytes. The landing copies its bytes to guest memory.

A superseded result never writes its own bytes to guest memory.

A held result lands for these accesses and changes:

- A guest CPU read of a guest range that the result covers, or a guest CPU write to such a range.
- A draw whose source range the held buffer cannot serve on the GPU.
- A change of the GPU address mapping. The held results in the changed GPU range land.
- A change of the guest CPU mapping. The held results on the changed pages land, as the next paragraph describes.
- A change of guest memory with no known range, such as a save state. All held results land.

A sync wait and a fence signal land no held result.

Before any result lands, each held result that was committed earlier and shares bytes with it lands first. This keeps the bytes in the order of their commit.

A change of the guest CPU mapping lands only the held results that have a page in a changed or copied CPU range. Each caller of the change in `engine/src/nx/memory/mem.c` gives the CPU ranges that it changes, rounded out to 4 KiB pages. A map or an unmap gives its own range. An alias gives its source range and its destination range. A change that no range describes lands all held results. This covers the map and unmap of the alias pool, the map and unmap of code, and the restore of a save state. The save state itself gives no range either. While the alias pool is on, every CPU mapping change gives no range.

### Counters of held results

The `perf-xfb-hold:` line is written every 600 presents. It needs held results (on by default, off with `SNX_ARCEUS_XFB_HOLD=0`) and `SNX_ARCEUS_PERF_TIMES`. Its first field, `frames`, gives the number of presents in the window. The counts are per frame, with two decimal places, except the fields `held_len`, `max_ms` and `land_us`, which the list below describes. The fields are these:

- `held`: the held results committed in the window, per frame.
- `KB`: the bytes of those held results, per frame, in units of 1024 bytes.
- `superseded` and `landed_recycle`: the held results that were superseded or that landed when their frame slot was recycled, per frame.
- `landed_need`: the held results that landed because an access or a change needed their bytes, per frame.
- `landed_order`: the held results that landed first to keep the bytes in order, per frame.
- `draw`, `read`, `write`, `map_range`, `map_cpu`, `map_full`, `syncwait` and `signal`: one pair for each reason. The first number of the pair is the calls per frame, and the second is the held results that these calls landed per frame. A `draw`, `read` or `write` call counts when it finds a held result to land. `map_range` is a change of the GPU address mapping, `map_cpu` a change of the guest CPU mapping with CPU ranges, and `map_full` a change with no range. For `syncwait` and `signal`, the calls count while a held result exists.
- `held_len`: the mean and the largest number of results in the list of held results.
- `lookups`, `visited` and `long_walks`: the lookups in the held index, the held results that the lookups visit, and the lookups of a range of more than 64 pages. Such a lookup walks the whole list of held results, not the index.
- `ms`: the time of the held landings, per frame, in milliseconds.
- `max_ms`: the time of the longest single held landing in the window, in milliseconds.
- `land_us`: the mean time of one held landing, in microseconds.

The `perf-map-sites:` line also needs `SNX_ARCEUS_PERF_TIMES`. It lists each site of a change of the mapping that had at least one call in the window. For each such site, it gives three numbers for the whole window, not per frame: the calls, the held results that these calls landed, and the milliseconds that the renderer's begin hook of the change took after it took its lock, including the landings. The site names are `map`, `unmap`, `alias_begin`, `alias_end`, `alias_map`, `alias_unmap`, `map_pool`, `unmap_pool`, `heap_set`, `map_physical`, `unmap_physical`, `map_code`, `unmap_code`, `restore_begin`, `gpu` and `save`. The `gpu` site is a change of the GPU address mapping, and the `save` site is the save state. The other names are the callers in `mem.c`.

Set `SNX_ARCEUS_XFB_LAND_TIMES=1` to log the `perf-xfb-land:` line every 600 presents. It needs held results (on by default, off with `SNX_ARCEUS_XFB_HOLD=0`), and it works with `SNX_ARCEUS_PERF_TIMES` off. It exists because `SNX_ARCEUS_PERF_TIMES` adds its own work to the time of a landing, so `max_ms` of `perf-xfb-hold:` is higher than the time in normal play. The line gives the counts for the window and the steps, in microseconds, of the longest held landing in the window:

- `frames`: the number of presents in the window.
- `landings`: the held landings in the window.
- `mean_us`: the mean time of one held landing in the window, in microseconds.
- `over_1ms`: the held landings in the window that took more than one millisecond.
- `max_ms`: the time of the longest single held landing in the window, in milliseconds.
- `kind`: the kind of that longest landing (`recycle`, `need`, `order`, or `-` when there was no landing).
- `bytes` and `pages`: the bytes and guest pages of that longest landing.
- `nested`: the nested held landings that ran inside that longest landing.
- `remove`, `invalidate`, `baseline`, `write`, `later` and `free`: the time, in microseconds, of each step of that longest landing.

### Read probe of held results

The read probe finds direct CPU reads of held transform feedback results. Because a held result does not reach guest memory while held results are on (default; off with `SNX_ARCEUS_XFB_HOLD=0`), such a read gets old bytes.

The probe is off by default. Set `SNX_ARCEUS_PERF_READ=1` or `SNX_ARCEUS_PERF_READ=2` while held results are on (default; off with `SNX_ARCEUS_XFB_HOLD=0`). It works on Windows only, and it changes no behavior of the held results. Level 2 removes the limit of 16 steps on a page, and the game can be much slower.

A range is held while its result is held. It is stale after the result was superseded. A stale range ends when a landing covers it fully, when its mapping changes or when a new hold overlaps it. A write of the game or the runtime to a part of the range does not end it. So the bytes of a stale range can be newer than the result, for example when the game uses the memory again for other data.

The probe puts a one-shot page guard on each guest page that a held or stale range covers. An access of the game inside such a range is counted, and the page then stays open until its next hold. After an access of the game to other bytes of the page, the page is guarded again, up to 16 times between two holds. The known reads of the runtime and the file and socket calls are bracketed, so that they are not taken for accesses of the game.

The probe does not see an access of the game during a runtime bracket, or an access to a page that is open.

The `perf-read:` line comes at the first present after each 10 seconds, and at the exit. Its counts cover the time since the previous line, except `watches`, `pages` and `armed`, which show the state at that line. The fields are these:

- `watches`: the open held ranges, then the stale ones.
- `pages`: the guest pages that a watch covers.
- `armed`: the pages whose guard is set.
- `asked`: the guards requested, one per page of each hold.
- `arm_failed`: the guards the system refused.
- `r` and `w`: the game's reads and writes that hit a held range, then a stale range.
- `rt`: the runtime's own accesses to a guarded page outside a bracket.
- `shared`: the game's accesses to a guarded page outside the held and stale ranges.
- `blind`: the times a guarded page was opened without a hit on a held or stale range. It is the sum of `blind_host`, `blind_step` and `blind_pool`.
- `blind_rt`: the times an access of the runtime opened a guarded page. It is the same count as `rt`.
- `os_r` and `os_w`: the file and socket calls, and the raw copies of guest memory of the runtime (sites `gmem-read` and `gmem-write`), that overlap a watch, reading or writing guest bytes.
- `stray`: faults on a guarded page with no page record.
- `unmapped`: held pages with no CPU mapping, so no guard.
- `lost`: the holds not recorded: invalid, over 8 ranges, or a full table.
- `sites_lost`: the site entries not stored, because a table is full.
- `blind_host`: the times a guarded page was opened by a host or OS call.
- `blind_step`: the times a guarded page was opened by a shared access after the 16 steps. Level 2 has no such limit, so the count stays at 0 there.
- `blind_pool`: the times a guarded page was opened because the thread already had 16 pages that waited for their next guard.
- `blind_sites_lost`: the blind site entries not stored, because a table is full.

Each site with a count gets a `perf-read-site:` line, with these fields:

- `class`: `guest`, `rt` or `os`.
- `r` or `w`: a read or a write.
- `state`: `HELD` or `STALE`, or `-` for `os`.
- `count`: the hits at the site in the window.
- `at`: the module and offset of the code address, or the call's site name for `os`. For a runtime fault, this is the first function of the program in the call stack, not the copy routine of the C library.
- `guest`: the first guest CPU address that the site hit.

Each blind event site with a count gets a `perf-read-blind:` line, with these fields:

- `cause`: `host`, `step`, `pool` or `rt`.
- `r` or `w`: a read or a write.
- `count`: the hits at the site in the window.
- `at`: the module and offset of the code address, or the call's site name for `host`.
- `guest`: the first guest CPU address that the site hit.

How to judge a run:

1. A non-zero `r` on a held range means that the game read the range of a result that had not landed. A non-zero `r` on a stale range does not prove a read of old bytes. Find the code at the site, and find who wrote the bytes last.
2. Take `(blind + blind_rt) / asked` over the full run. This blind share is the part of the requested guards that was lost. At level 1, a ratio of 1 percent or more proves nothing about the absence of reads. At level 2, a run with `blind` and `blind_rt` at 0 has no lost guard, and then `r`, `w`, `os_r` and `os_w` at 0 show that nothing that the probe can see touched held bytes in that run.
3. Zero reads is strong evidence, but not full proof, because a game read in a runtime bracket is not counted.

### Order of the transform feedback draws

This diagnostic checks which transform feedback draws could move to the front of the frame. It is off by default, and `SNX_ARCEUS_XFB_ORDER=1` enables it. It changes no draw, barrier or order.

It records one full frame of every 120 presents. A recorded frame that has a draw with transform feedback logs an `xfb-order:` line with these fields:

- `frame`: the present number of the recorded frame.
- `skinned`: the draws with transform feedback in the frame.
- `before_other`: the draws with transform feedback that come before any change of the render targets in the frame.
- `runs`: the contiguous groups of draws with transform feedback.
- `in_written`: the draws with transform feedback whose input was written earlier in the frame.
- `in_captured`: the draws with transform feedback whose input was captured by an earlier draw with transform feedback.
- `out_read`: the draws with transform feedback whose output was read earlier in the frame.
- `out_written`: the draws with transform feedback whose output was written earlier in the frame.
- `unknown`: the draws with transform feedback that have an input range that is not known.
- `unknown_writes`: the GPU write events with an unknown range, which are counted and have no effect on `movable`.
- `movable`: the draws with transform feedback that could move to the front of the frame. They do not count in `in_written`, `in_captured`, `out_read`, `out_written` or `unknown`.
- `movable_front`: the draws with transform feedback that could move to the place directly before the first draw without transform feedback. Every movable draw counts. A draw with a conflict counts too when all its inputs are known and each conflicting event is already before that place.
- `with_target`: the draws with transform feedback that have a render target or depth target.
- `landed`: the landing events (`PSK_RESULT` and target flushes) in the frame.
- `landed_bytes`: the total bytes of those landing events.
- `foreign`: the write and draw hooks from threads other than the thread that owns the recorder.
- `foreign_bytes`: the total bytes of those foreign events.
- `incomplete`: `1` when the frame exceeded 131,072 events and stayed out of the averages, or `0` otherwise.
- `lost`: the events that the recorder could not keep.
- `analyze_us`: the time in microseconds that the analysis took on the thread that draws.
- `in_src`: the counts of `in_written` draws by input source (`vertex`, `index`, `uniform`, `texture` and `storage`).
- `by`: the counts of `in_written` draws by writer source (`copy`, `dispatch`, `inline`, `clear`, `release`, `draw` and `other`).
- `frames`: the number of complete recorded frames in the running averages.
- `avg`: the 11 running averages over `frames`, in order: `skinned`, `before_other`, `runs`, `in_written`, `in_captured`, `out_read`, `out_written`, `unknown`, `movable`, `movable_front` and `with_target`.

Up to 8 draws with a conflict or an unknown input in a frame also log a detail `xfb-order:` line with `frame`, `draw` (draw index in the frame), `vs` (program hash), `reason` (`in_written`, `in_captured`, `out_read`, `out_written` or `unknown`), `gva` (guest address of the range), `len` (byte length of the range) and `earlier` (draw index of the earlier conflicting event, or `-1` when there is none).

Limits:

- What copies read and what dispatches read is not recorded.
- The video planes written by `nvdec.c` and `vic.c` are not recorded.
- A write from a thread other than the thread that draws is only counted (`foreign` and `foreign_bytes`) and not compared, so `movable` does not cover it.
- A write with an unknown range is only counted (`unknown_writes`).
- A frame with more than 131,072 events is `incomplete` and stays out of the averages.
- The analysis runs on the thread that draws, so the frame after a recorded one can be late (`analyze_us`).

### Scaled depth and stencil blits

In `vk_depth_blit_draw`, buffer barriers order the stencil dispatch and copy over the scratch range
from byte zero through the last padded row. `vk_surf_use` handles the image transitions separately.
The `vulkan_depth_blit` test reuses scratch for two blits, a transfer and a block-linear move in one command buffer.

### Coverage, diagnostics and tests

`tools/nvn_coverage.py` writes `docs/records/graphics/nvn-coverage.md`. It reads the `nvn:` and `nvn-used:` lines of a trace log, or the `sdk` module name table and `nvn-calls.md`, and the `native_procs` table. `--check` writes nothing and exits 1 when the file would change.

The checked-in coverage record has 523 functions that the game resolves. All 523 are `implemented`, 0 are `stub-log`, and 242 were called. 281 of them were never called in a recorded run (group G10 of the coverage record). `native_procs` has 522 entries. The 523rd lookup, `nvnDeviceGetProcAddress`, is served by `getproc_native`. A later change of the table can make these counts stale, so run the tool after a handler change.

The diagnostics are in `engine/src/nx/gpu/nvn/diag/`:

| File | Setting | What it logs or writes |
| --- | --- | --- |
| `nvn_trace.c` | `nvn_trace=1` | Each resolved function and the GPFIFO submissions of the queue calls. |
| `nvn_enum_trace.c` | `nvn_trace=1` | The device queries and their values. |
| `draw_record.c`, `draw_record_sig.c` | `nvn_drawrec=1` | The draw, clear, dispatch, copy and present calls to `<game>.drawrec<N>.frames.txt` and `.sigs.txt`. |
| `nvn_measure.c`, `nvn_measure_calc.c` | `nvn_measure=1` | Guest and GPU time per frame, handler times and lock waits. |

The NVN settings and their defaults are in `engine/src/nx/runtime/settings.txt`: `nvn_trace` 0, `nvn_legacy` 0, `nvn_drawrec` 0, `nvn_measure` 0, `nvn_native_missing` 1, `nvn_selftest` 0, `nvn_selftest_mutate` empty and `nvn_exectest` 0.

`SNX_ARCEUS_PERF_TEX_BIND_FAST` takes a single digit from 0 to 7 at startup. The default is 7 on Apple and 0 elsewhere.
Set it to 0 to disable all three optimizations. Empty and invalid values also select 0.
Add the values below to select a subset.

| Value | What a repeated texture binding can reuse |
| --- | --- |
| 1 | The image view for the same handle, surface, view type and numeric format. |
| 2 | The sampler when those inputs, shadow comparison, anisotropy and mip bias match. |
| 4 | A clean check for an uploaded texture in the same frame while GPU writes, CPU write tracking and the set of drawn targets stay unchanged. Pending compute work forces a recheck. |

Native NVN replay reads `SNX_ARCEUS_PERF_BIND_DEDUPE` at startup. The default is 7 on Apple and 0 elsewhere. Use a single
digit from 0 to 7 and add the values below to combine them. A repeated graphics bind can be skipped
only after the same slot was sent successfully in this frame job. A replacement clears that record
even if the next send fails. Compute and transform feedback keep their existing paths.

| Value | Binding changes |
| --- | --- |
| 1 | Reuse texture and storage binds while the driver constants address stays nonzero and unchanged. Send consecutive slots from plural storage binds together. |
| 2 | Reuse uniform and vertex buffers. Unbinding a vertex buffer forces the next bind to send. |
| 4 | Reuse state objects, vertex attributes and vertex streams. Multisample and per-target blend binds keep their existing paths. |

The storage packet offsets of consecutive hardware stages are only 16 slots apart. If a graphics
storage bind reaches slot 16 or higher, replay restores any storage binds skipped for that draw
and stops skipping storage binds for the rest of the job.

An unset switch uses the default in the table. Set a switch to one of its listed levels to override the default. Other values select 0.

| Switch | Default | What it changes |
| --- | --- | --- |
| `SNX_ARCEUS_PERF_LANDING` | 3 | Storage results land with one of three passes, chosen at start, as [Storage result landing](#storage-result-landing) describes. The only level is 3. |
| `SNX_ARCEUS_PERF_CONST_FAST` | 5 | Add 1 to skip unchanged constant writes and 4 to group graphics binds. Set 0 to disable both. |
| `SNX_ARCEUS_PERF_REPLAY` | 3 | The replay's bind walks stop at their last set flag (1), a draw's words go to the engine as they are written (2), and the header helpers set the decoder's state themselves (3). The levels are 1 to 3. |
| `SNX_ARCEUS_PERF_QUERY` | 1 | A samples-passed report leaves the pass open and its counts are copied at the submission's end. The only level is 1. |
| `SNX_ARCEUS_PERF_SAMPLE` | 1 | With write tracking, a buffer's full check takes no sampled hash. The only level is 1. |
| `SNX_ARCEUS_PERF_COMPARE` | 2 | A landing's masked pass finds its changed runs, and the pending results are kept by mapped page. The only level is 2. |
| `SNX_ARCEUS_PERF_SCAN` | 1 | A command list keeps the offsets of its fence, wait and call ops, and the submit reads them there. The only level is 1. |
| `SNX_ARCEUS_PERF_STORAGE` | 1 | The release queue walks translate the range they look for once. The only level is 1. |
| `SNX_ARCEUS_PERF_INPLACE` | 4 | Reads bind pending results in place (1), a vertex stream is looked up at its exact length (2), a read skips the reuse barrier (3), and a writable composition skips `gfx_overlay` (4). Each level adds to those below, and the levels are 1 to 4. |
| `SNX_ARCEUS_XFB_HOLD` | 1 | A transform feedback result that provably fills its whole range stays in its Vulkan buffer on the GPU when its frame ends, instead of being copied to guest memory then. It stays until a newer result replaces it, its frame is recycled and lands it, or an access needs its bytes, as [Held transform feedback results](#held-transform-feedback-results) describes. Its limit is that a direct read of a held range by the guest CPU, with no access that the renderer sees first, can get old bytes. Its counts are in the `perf-xfb-hold:` line, which [Counters of held results](#counters-of-held-results) describes. Set `SNX_ARCEUS_XFB_HOLD=0` to turn it off. |
| `SNX_ARCEUS_PERF_DRAW_FAST` | 7 | Add 1 to skip repeated draw commands, 2 to reuse render targets and 4 to reuse the highest index. Set 0 to disable all three. |
| `SNX_ARCEUS_PERF_OWN_DEFER` | 3 | Add 1 to avoid small copies inside a pass and 2 to keep small ranges in staging longer. Set 0 for the original policy. |
| `SNX_ARCEUS_PERF_SRC_FAST` | 1 | Stop after a byte range check rules out every pending graphics result. Set 0 to continue the search. |
| `SNX_ARCEUS_PERF_BARRIER_COALESCE` | 7 | Add 1 to combine repeated full barriers, 2 to skip texture data cache barriers and 4 to skip idle waits. Use 0 to keep all three. |
| `SNX_ARCEUS_PERF_COMPUTE_SUBMIT` | 0 | Deferred dispatches share the next submission. Set 1 to submit each deferred dispatch immediately. |
| `SNX_ARCEUS_PERF_DYN_UBO` | 3 | Level 1 binds cb6 with a dynamic offset. Level 2 adds cb5 and level 3 adds cb0. Set 0 for static uniform buffers. |
| `SNX_ARCEUS_PERF_OWN_ARENA` | 1 | Share one device buffer among small, stable guest ranges. Set 0 for dedicated buffers. |
| `SNX_ARCEUS_PERF_CPU_FAST` | 3 | Add 1 to reuse staged data within a frame and 2 to skip clean dynamic state. Set 0 to disable. |
| `SNX_ARCEUS_PERF_PEND_GAIN` | 3 | Add 1 to track newly covered pages and 2 to copy texture and sampler headers by word. Set 0 to disable. |
| `SNX_ARCEUS_PERF_OUT_POOL` | 1 | Reuse allocations for graphics results up to 64 KiB. Set 0 to disable. |
| `SNX_ARCEUS_PERF_NVN_UNREF` | 1 | Release command lists before locking the object table at frame completion. Set 0 to disable. |
| `SNX_ARCEUS_PERF_HOLD_WALK` | 7 | Add 1 for inline storage, 2 to skip disjoint lists and 4 to share page translations. Set 0 to disable. |

The draw filter compares push constants, vertex buffer bindings and the index buffer within one command
buffer. Ending a pass invalidates push constants because compute work can overwrite them. A draw can reuse
its targets until the channel, target registers, present, mapping, surface table or guest writes change.
Clears, blits and `SNX_DIRTY_CHECK=1` bypass target reuse. The highest index can be reused only if the
range, element width, restart settings and write tracking still match. New graphics, transform feedback or
compute results force another check. Each draw applies its own base vertex.

Copying a stable range to a dedicated buffer ends the rendering pass. With bit 0 set, a range smaller
than 256 KiB stays in staging while a pass is open. With bit 1 set, a range smaller than 4 KiB needs
eight stable checks instead of two. Large ranges keep the existing patch path.

A page can hold both a pending result and unrelated bytes. When an in-place read checks the bytes of
the candidates on its pages, the renderer searches ordinary and held transform feedback results together.
A miss releases the temporary mapping and both search lists. An alias or an incomplete mapping keeps
the conservative overlap check.

The descriptor cache keeps the buffer, the aligned 4 GiB base and the range. Each bind supplies the low
32 bits of the offset in set and binding order. A changed offset requires a new bind even when both draws
reuse the same descriptor set. The compute and temporal passes follow the same layout. If the layout
would exceed `maxDescriptorSetUniformBuffersDynamic`, the renderer logs a warning and uses static uniforms.

With both defaults, vertex and compute share set 0 with dynamic bindings for cb0, cb5, cb6 and cb9.
Compute supplies zero for the unused fourth offset. The fragment set uses cb0, cb5 and cb6.
Tessellation and geometry use static uniforms. These seven bindings fit devices that allow eight.
The renderer limits each uniform range to 64 KiB and the device limit, even when the guest declares a larger cb9.

The first eligible range allocates a 64 MiB buffer. Slots are aligned for the device and grouped by size
from 256 bytes through 64 KiB. Larger ranges and requests that cannot get a slot use dedicated buffers.
The cache retires a slot until the graphics timeline reaches its last possible submission. Loading a save
state resets the slots after the renderer goes idle and keeps the allocation for reuse.

A submission can reuse staged bytes only in the original frame with write tracking and an unchanged
mapping. GPU-owned data still needs a fresh copy after a submission. Changes to the viewport, raster
or stencil registers invalidate their own groups. A fresh command buffer sets the state again and
temporal rendering still records the viewport and scissor on every draw.

A full method barrier orders earlier writes before subsequent reads and writes. With bit 0 set, a second full
barrier can reuse that dependency outside a rendering pass if the frame command buffer has recorded nothing
since. A command on either recording path, a submission, a new command buffer or a renderer reset ends reuse.
Bits 1 and 2 rely on resource tracking for texture data cache invalidations and idle waits, even inside a pass.
A pass whose draws sample its own targets keeps all barriers, because the order inside it covers only the same
pixel. Bits 1 and 2 can change ordering. CPU releases still wait for completion. With any bit set, `perf-barrier-coalesce`
reports the average counts per frame every 600 presents. The fields `k0`, `k2` and `k4` count fragment barriers,
texture data cache invalidations and idle waits.

A deferred dispatch records pending writes. A reader that needs them submits before it waits. Submitting
immediately can shorten the wait for a command list generated by compute, at the cost of an extra submission.
Dispatches that already return results directly to the host keep their existing synchronization.

The constant buffer mask accepts decimal values from 0 to 5. Empty and invalid values select 0.
The renderer resolves pending writes and acquires GPU-owned pages before comparing bytes.
When read tracking is active it still records every watched write.

The graphics replay visits only groups with changed bindings. Adjacent texture slots from plural
bind calls can share one packet. A gap or a single-texture bind ends the run. Compute bindings
stay pending for dispatch.

A cached range that shares a page with a pending result still checks every addition. A clear range
checks for newly covered pages, including aliases and remapped pages. Held transform feedback results
count toward coverage. A replacement registers its pages before the old result retires so continuous
coverage does not look like a new write. Compute additions keep their own checks.

The renderer keeps up to 8 MiB of freed blocks in eight size classes. Reuse clears the result header.
The producer fills the page lists and original bytes before use. Larger allocations bypass the pool.
Renderer teardown releases the cached blocks.

The release walk uses recorded call positions only when the list has a complete set of marks.
Missing marks force a full scan. The first 32 pending handles fit on the stack and larger walks
use heap storage. The list lock still protects reference counts.

The lookup keeps up to 16 held results on the stack and sorts them in submission order. It can skip
a list only when its page check rules out an overlap and unmapped pages cannot hide one. Short ranges
share a page map between searches. A lost index or a long range keeps the conservative list walk.

These switches are off unless set, except `SNX_ARCEUS_PIPE_PARTS`, which is on by default:

| Switch | What it does |
| --- | --- |
| `SNX_ARCEUS_PERF_TIMES` | `1` logs a `perf-times:` line every 600 presents; `2` also records every byte as it is written. |
| `SNX_ARCEUS_PERF_PROBES` | Adds the `perf-p29:` and the other probe lines; it needs `SNX_ARCEUS_PERF_TIMES`. |
| `SNX_ARCEUS_PERF_DRAW` | `1` adds a `perf-draw:` line to the same 600 present window as `SNX_ARCEUS_PERF_TIMES`. The switch has no effect without `SNX_ARCEUS_PERF_TIMES`. The line times six steps of one draw (`step_kept`, `step_frag`, `step_bufs`, `step_xfb`, `step_pipe` and `step_record`) and the whole draw (`step_draw`). It counts the packets and bytes of `rec_push` (`packets` and `packet_KB`), the hit and miss counts of the texture, view, sampler, prefetch and input caches (`tex`, `view`, `sampler`, `prefetch` and `input`), and the kept and drawn draws (`kept` and `drawn`). With the switch off, each new site tests one int. The value `2` keeps the `perf-draw:` line and adds two lines to the same window. The `perf-draw-sub:` line gives the 25 parts of one draw, between and inside the steps, in milliseconds per frame and microseconds per draw that entered the part. The `perf-write-sub:` line splits `write_changed`, which lands a shader result in guest memory, into `compare`, `rt`, `ptr`, `land` and `mark`. It gives these parts for the release thread (`release`) and for all other threads (`elsewhere`), with the count of results per frame, the results without a change (`same`) per frame and the size in `KB` per frame. The extra clock reads of the value `2` cost time in the code that they time, so a frame rate measured with it is lower. The value `3` keeps the lines of the value `2` and adds the `perf-write-touch:` line to the same window. Its landing touch reads one byte of each 64-byte line of three streams before the landing reads them: the result's own bytes (`res`), the bytes that the shader started from (`org`) and the current guest bytes (`cur`). The touch reads occur in the landing code, so the landing times of the value `3` include them. The line gives, for the results that land on the release thread (`release`) and for those that land on other threads (`elsewhere`), the touched results per frame, the touched results with no host pointer to their guest memory (`nodst`) per frame, and for each of the three streams, the time per frame in milliseconds and the time per touched result in microseconds. |
| `SNX_ARCEUS_PERF_PIPES` | Off by default, and only `1` sets it. It logs `first-use: gfx` for each new graphics pipeline and `first-use: cs` for each new compute pipeline, with the time from the program's last `ProgramSetShaders` to its first draw or dispatch and the time to make the pipeline. The `gfx` line has `fast=` (1 when the entry had a fast link). With `has_pipe_parts`, each fast link logs `first-use: gfx-link` with the vertex input, fragment output and link times (0 for a library already there). The compute line also gives `from=worker` or `from=gpu` and the GPU thread's wait. A compute prepare job made on a pipeline worker logs `first-use: cs-job` with its ok flag and queue and make times. One line after 4096 lines says the limit is reached. |
| `SNX_ARCEUS_XFB_LAND_TIMES` | Off by default, and only `1` sets it. It logs the `perf-xfb-land:` line every 600 presents with the steps of the longest held landing in the window, and it needs held results (on by default, off with `SNX_ARCEUS_XFB_HOLD=0`), even with `SNX_ARCEUS_PERF_TIMES` off. [Counters of held results](#counters-of-held-results) describes it. |
| `SNX_ARCEUS_XFB_ORDER` | Off by default, and only `1` sets it. It records one full frame of every 120 presents and logs which transform feedback draws could move to the front of the frame, without changing any draw, barrier or order. [Order of the transform feedback draws](#order-of-the-transform-feedback-draws) describes it. |
| `SNX_ARCEUS_PERF_READ` | Off by default; `1` and `2` set it. It logs the direct CPU reads of held transform feedback results with the `perf-read:`, `perf-read-site:` and `perf-read-blind:` lines, and it needs held results (on by default, off with `SNX_ARCEUS_XFB_HOLD=0`). [Read probe of held results](#read-probe-of-held-results) describes it. |
| `SNX_ARCEUS_FRAME_LOG` | Logs the interval between the game's present posts, every 600 presents. |
| `SNX_ARCEUS_LATENCY_PROBE` | Logs a scripted press from the HID update to the presented frames. |
| `SNX_ARCEUS_PROFILE` | `1` sets the `profiler` option. |
| `SNX_ARCEUS_GPU_PROFILE` | `1` sets the `vk_gpu_profile` option. |
| `SNX_ARCEUS_VK_VALIDATION` | `1` turns on the validation layer and its synchronisation checks; `2` does the same. See [A run under the validation layer](#a-run-under-the-validation-layer). |
| `SNX_ARCEUS_PATCH_HASH` | `1` takes a buffer patched in place as changed at its next full check. |
| `SNX_ARCEUS_PIPE_PARTS` | On by default, and only `0` turns it off. With `0`, one log line says that the libraries are off. When it is on, `g_vk.has_pipe_parts` is 1 when the device has `VK_KHR_pipeline_library`, `VK_EXT_graphics_pipeline_library` with the `graphicsPipelineLibrary` feature and `graphicsPipelineLibraryFastLinking` property, and `VK_EXT_extended_dynamic_state3` with the `extendedDynamicState3DepthClampEnable` feature. When one is missing, one line names it and the three extensions stay off. With `has_pipe_parts`, every guest pipeline of `pipe_create` has dynamic depth clamp and each guest draw sets it from `k->depth_clamp`. Before play the reading thread makes the empty fragment shader library, then workers make one pre-rasterization or fragment shader library for each shipped VS or FS shader that is usable; a draw links the four libraries into a fast pipeline (`Pipe.fast`) while the complete pipeline is still made by a worker. `gpu/vk/pipe_parts.{c,h}` holds the libraries, the sub key tables and the link; the work list end and each 600-frame stats line log their counts. Measured on one machine for 8597 shaders, the preparation before play took 27.0 seconds with an empty shader cache (16.5 seconds before the libraries) and 1.2 seconds at a later start (about 0.15 seconds before). On that machine, `vk_pipelines.bin` was 153 MB (about 20 MB before). |
| `SNX_ARCEUS_ASAGIRI_NATIVE` | Off by default (`0`). Set `1` to record native GPU values into the `NvnOpList` side buffer and consume them during replay via `asagiri_native`. See [Native recording (Asagiri)](#native-recording-asagiri). |

The in-game tests are in `engine/src/nx/gpu/nvn/test/`. `nvn_selftest.c` needs `nvn_trace=1` and `nvn_legacy=1`. `nvn_exectest.c` needs `nvn_trace=1` and `nvn_legacy=0`. Both are diagnostics and draw nothing. The host tests are in `engine/tests/nvn/`: `nvn_objtab`, `nvn_cmdlist`, `nvn_frame`, `nvn_replay`, `nvn_rt`, `nvn_dirty`, `nvn_marks`, `nvn_sink`, `nvn_blend_slots`, `draw_record`, `nvn_measure`, `nvn_params`, `nvn_exectest`, `nvn_enum_trace`, `nvn_command_gap` and `nvn_control`, with the selftest parts `nvn_selftest_cmp`, `nvn_selftest_mem`, `nvn_selftest_rec`, `nvn_selftest_dec` and `nvn_selftest_regdiff`. `engine/tests/CMakeLists.txt` adds them to `ctest`.

## Current state

### Complete and used in a normal run

- The native path is the default. `nvn_legacy=0` and `nvn_native_init` hooks the loader.
- The bootstrap and proc-address lookups are answered by the host name table.
- Every resolved function gets a handler slot. All 523 names have a handler.
- The object records are made and removed by the handlers.
- Memory pools map and unmap their GPU ranges.
- Textures, samplers, buffers and pools have records and pure encoders.
- Command buffers record host ops and publish lists at `nvnCommandBufferEndRecording`.
- `nvnQueueFlush`, `nvnQueueFinish`, `nvnQueuePresentTexture` and `nvnQueueFenceSync` with the flush-for-CPU flag post frame jobs. `nvnQueueSubmitCommands` adds lists to the pending frame and posts only when one of them has that fence.
- The GPU thread replays each list into Maxwell methods.
- The frame presents the window image through the renderer.
- Fences follow the queue syncpoint. `nvnSyncWait`, `nvnQueueWaitSync` and `nvnQueueFinish` wait on it.
- The read-write `objs_lock` split is in use for the command buffer handlers and the three buffer getters.

### Present but not used or not complete

- `nvnQueueFinalize` is not supported. The record stays to the process end.
- The queue usage getters refuse with 0.
- `nvnDeviceFinalize` is not supported. The records stay.
- Imported memory pools fail with a log line.
- Texture imports fail with a log line.
- `nvnBufferFinalize`, `nvnTextureFinalize` and `nvnSamplerFinalize` are no-ops, so their records stay to the process end.
- A cross-queue wait on a pending fence is not supported. It returns 0 with a log line.
- The name table is read for one library build, the `sdk` module of update 1.1.1. Another build stops the game at the first lookup.
- `nvn_selftest`, `nvn_exectest`, `nvn_drawrec`, `nvn_measure`, `nvn_trace` and `nvn_enum_trace` are diagnostics and are off by default.
- `nvn_selftest` does not run on the native path. It needs `nvn_legacy=1`.
- The old path stays in the code as a comparison target.

The render-target clip limit is `NVN_REPLAY_CLIP_LIMIT` 0x4000. It is a provisional constant. Its source, the device word at `+0x18`, is not known. The code uses the same value for the render targets and the clears.

For the history of the NVN work, see [nvn-design.md](../../records/graphics/nvn-design.md) and [nvn-coverage.md](../../records/graphics/nvn-coverage.md).

## A run under the validation layer

The runtime option `vulkan_validation_layer` (switch `SNX_ARCEUS_VK_VALIDATION`) asks the validation layer for its
synchronisation checks. When the option is on, the game instance asks for these checks through the extension that the
layer lists for its features. The option only logs. It changes nothing else. When the option is off, nothing changes,
and no line is printed.

A run report keeps its `arceus-` lines. The validation facts are written under the prefix `arceus-validation: `, one
fact per line.

- Whether the layer is enabled, or why it is not. If the loader's list, read whole, does not contain the layer, the
  line says "not installed". An incomplete list, a failed call or a missing memory allocation means the state is not
  known.
- Whether the synchronisation checks were asked for and the instance was made with them, or which way they were not
  asked for. The list may lack the extension, the list may be incomplete, a call may have failed, or the memory for the
  list may be missing.
- Whether the message callback is ready, or was not made, together with the result.

The absence of a "not installed" warning does not prove that a callback exists. A run counts as a run under the layer
only when all three lines are present. What the layer does with the checks cannot be read from the log.

The instance also asks for the repeated-message limit to be off (`enable_message_limit`, false), as the self-test does.
This is done only if the layer lists the settings extension. That extension is then enabled, and its structure is placed
in the instance chain next to the synchronisation structure. Neither structure replaces the other. A line says whether
the setting was asked for, or which way it was not asked for: no extension, an incomplete list, a failed call, no memory,
or headers that lack the setting. "Asked" is not the same as confirmed, and the setting itself cannot be read.

Reading a list works the same way here, in the self-test, for loader layers and for layer extensions. A name that is
found in a list counts as found, even when the list is incomplete. Only a name that is not found in an incomplete list
is unresolved. For such a name, the list is asked again, up to three times in all. If the list is still incomplete
without the name, nothing is asked for, and the line says that the state is not known.

Each callback keeps its old `vulkan validation: ...` line, and the prefix is added in front of it. The rules for
printing are in `validation_lines.h`, which is host tested.

- A line is printed when the callback is the first of its rule, when it is the first with a variable name that was not
  seen before, or when it has no match with the pattern. Up to 64 no-match callbacks are printed. After that, they are
  only counted. A new rule or name is printed at its first occurrence, however late that is. Non-printable ASCII
  characters and backslashes are shown with the self-test's marks. A line is at most 1800 bytes long after the marks.
  Longer text is cut, the cut is stated, and the contents are counted. Whole and cut callbacks are counted separately.
  A no-match callback is lost only if it is not printed. The first callback of a new rule is printed even after the 64
  no-match lines.
- The rules are identified by the whole name and number. There are up to 32 rules, and names may be up to 127 characters
  long. The variable names come from the layer's pattern in the raw text, which is the word `variable` followed by a
  quoted name. There are up to 64 variable names of up to 63 characters each, taken from the first 1 MiB. These are
  pattern names. They never name images, and they do not show whose image is bound.
- Every callback is counted, in 64 bits. When the counter reaches its maximum, it stays there, and the log says so. The
  counter inherited from the message system is 32 bits. Count lines are written at 1, 2, 4, 8 and so on. Each count line
  gives the total, two printed counts, the limits that were met, and the count of each listed rule on its own line. There
  is no orderly end of the game, so the last count is within a factor of two of the true total.
- Each loss prints one `LIMIT MET, first at callback N: ...` line the first time it happens. The losses are these: a rule
  without a name; a rule name that is too long; a full rules table; a variable name that is too long; a full names table;
  an unclosed quoted name; text that was not read to the end; the first no-match callback, which is no longer printed; the
  first cut line; and a stopped counter. Count lines repeat the state.
- One lock covers the tables, the counters and the inherited counter. The lock is a word that sits beside the state, and
  it is never copied. The lines are written under the lock. A callback that arrives before the status lines is handled
  like any other callback.

From a log, the statement "only these rules, on these names" needs three status lines, no `LIMIT MET` line, and no
unprinted no-match callback. The statement "no callback arrived" needs the whole log. It covers warnings and errors only,
at the registered severities. Callback and count lines may appear anywhere in the log, including before the status lines.

By default, the layer stops a rule after ten repeats, which bounds the tables. The limit can be set or disabled outside the
program, in a settings file, in the environment or in the configurator. If the program did not ask for the limit to be off,
the limit is unknown, and the line says so. The first game run under the layer had 62 callbacks, 57 findings and 5 stop
notices.

Fixture `engine/tests/validation_lines`.

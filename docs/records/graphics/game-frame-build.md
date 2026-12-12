<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the NXAevora contributors -->

# How the game builds a frame (2026-12-12)

## Scope

This record describes how the original game builds and submits one frame. The game is Pokemon Legends Arceus 1.1.1, which runs on the engine GFLib3. The record does not describe the NXAevora Engine. The study is static. It reads the game's disassembly and the earlier traces that the NVN records cite. Nothing new was measured. Each address is an offset from the start of the game's `main` module, and it is written as `main+0x...`. The port is the NXAevora host layer that draws the game's NVN calls with Vulkan.

## The frame

The frame function is `main+0x2AC2460`. It calls WindowSetCrop at `main+0x2AC24B8`. Then it flips the list set at `main+0x2AC2940`, so the list set index toggles between 0 and 1 each frame. After that the function builds the worker task entries, submits the work, and presents the frame.

The work list is flat per object. It is not split by pass or by view. Each entry is a 16-byte pair of an owner and an index. The pair points to a 0x30-byte job entry. The main thread walks the list at `main+0x2AC25E4`. For each object it calls the frustum test at `main+0x2AC1B38`, which writes a visible flag and a camera distance into the object's data. The same body runs as a worker task at `main+0x2AC2F64`. So the split between threads is per object.

## Command lists and threads

Two worker task queues exist. Each queue gets one 0x80-byte task each frame. The main thread appends the task at `main+0x2AC2330`. The task bodies claim object indices from one atomic counter, so the counter counts objects and not fixed jobs. Culling runs in the body at `main+0x2AC2F64`, and list submission runs in the body at `main+0x2AC3038`.

The submission loop reads a list of object pointers, eight bytes each. For each object it calls `main+0x2ABD634`. That function passes the object to the area recorder at `main+0x2ABDA10`.

The recorder does not record everything each frame. It picks a cached slot from the area's slot table. It calls BeginRecording only when the slot is not ready. Otherwise it reuses the slot. The earlier trace counts 1.33 million BeginRecording calls and 4.34 million CallCommands calls. That is about 150 recordings and about 490 nested calls each frame. So most recorded lists are replayed and not recorded again. The counts are in [nvn-design.md](nvn-design.md).

## The draw path

For each object, the material function at `main+0x2AAC864` binds the state objects first, then the programs, then the mesh. The blend state binds are at `main+0x2AB8728` to `main+0x2AB8F88`. The recorder sets the texture pool, the sampler pool and the counter. Each recorded group ends with a barrier and an EndRecording call.

The program walker at `main+0x2AAA398` walks the object's list of programs and calls BindProgram for each entry. An empty list keeps the pass program. So a program is bound just before each draw, and there are fewer program binds than draws. The trace gives about 0.6 program binds a draw (GUESS, because the frame count is unknown). The walker then tails to the draw entry. Transform feedback draws go to `main+0x2AAA488`, and plain draws go to `main+0x2AAA8B0`.

The common mesh emitter at `main+0x2AAA8B0` sets the point size or the line width by primitive mode. If a state field is set, it calls DispatchCompute. The vertex or index stream comes from a ring at `main+0x2AC0470`. The emitter compares the stream with the last bound stream for that cache. When the stream is unchanged, the code jumps to the draw at `main+0x2AAAA50`, and the bind is skipped. The draw is DrawArraysInstanced at `main+0x2AAA970` or DrawElementsInstanced at `main+0x2AAAA6C`, chosen by a mode field.

The study found no sort key by program or material. The only per-object key that the culling writes is the camera distance. Draws are emitted per pass in the order of the object list.

## Per-draw data and skinning

The uniform buffer wrapper, BindUniformBuffer, runs from `main+0x2A9CD60` to `main+0x2A9CF4C`. It passes the command buffer, the stage, the index, the buffer address and the size. The address is stored in the wrapper when the buffer is made. The size is read at each bind by nvnBufferGetSize, which the trace counts at 1.06 million calls. So each draw binds its object's block by address and size. The wrapper is described in [nvn-design.md](nvn-design.md).

The trace gives these binds per draw (all GUESS, because the frame count is unknown): about 3.0 uniform buffer binds, about 2.6 texture binds, about 1.25 vertex buffer binds and about 0.6 program binds.

Earlier observations, not rechecked in this study, describe a per-object constant block of 128 bytes with two slots that alternate by frame. Each object has its own pair of blocks, and the blocks are not taken from a shared ring.

Skinning runs on the GPU, not on the CPU. The transform feedback draw entry at `main+0x2AAA488` binds up to three stream buffers. It begins transform feedback at `main+0x2AAA860` and ends it after the draw at `main+0x2AAA88C`. When a mesh flag is set, the entry uses DrawTransformFeedback instead. The capture draws write the model-space position, normal and tangent into buffers. The scene draws read those buffers as plain vertex buffers, and the object's world matrix places them. Earlier observations at the village bench count 269 capture draws and 286 skinned meshes each frame.

## Waits

The frame has two SyncWait calls. The first waits on the acquire sync at `main+0x2AC2CFC`. The second waits on the frame fence at `main+0x2AC2D1C`. The present at `main+0x2AA2D6C` arms the fence with QueueFenceSync at the end of each frame. So the wait in frame N waits for the GPU work of frame N-1, one frame back and not two. The trace counts 17838 SyncWait calls over 8919 frames, which is about two a frame, as stated in [nvn-survey.md](nvn-survey.md).

No other GPU wait occurs in a frame. The trace shows no call to nvnQueueWaitSync or nvnQueueFlush, and the game does not call nvnFinish. Counter queries use ReportCounter, which writes into memory and does not block the CPU. The resolution governor reads the stored GPU time of the frame two back. The present function at `main+0x2AA2D6C` stores that value, so the governor reads a sample and does not wait.

On the CPU, the main thread waits for the worker tasks on an event at `main+0x2AC2638`. It waits again after the submission loop at `main+0x2AC2C8C`. These waits do not touch the GPU. An earlier observation at the village bench puts the previous frame's fence wait at about 9.3 ms a frame.

## Assessment

This assessment is a judgment, not a measurement. The game's method is a normal console design. It is a deferred renderer with about 1,600 draws a frame in the village, job threads, reused recorded command buffers, and one frame fence. The game has no serial wait that a usual game does not have.

The weak point is that draws are not sorted by program or material. So there are more program and state changes than in an engine that sorts them. On the Switch these binds are cheap.

The cost falls on the port. The port replays each draw to Vulkan. The measurement in [issue 184](https://github.com/nxaevora/NXAevora/issues/184) gives about 19 us a draw. With about 1,750 draws, that gives about 33 ms a frame. The reuse of recorded command buffers saves work on the Switch. The port, however, replays the content of each called buffer every frame. The barriers of the recorded groups and the transform feedback captures are likely causes of the many Vulkan passes, about 548 a frame in the issue 184 work. Neither cause is proven. The follow-up is [issue 246](https://github.com/nxaevora/NXAevora/issues/246).

## Open points

- Whether objects are reordered by material. The study found no sort key, so this is open.
- The exact count of uniform buffer binds for each material. The per-draw counts above are GUESS values from the trace totals.
- Which barriers and transform feedback captures cause the Vulkan passes. The assessment marks them as likely only.

<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the NXAevora contributors -->

# Documents

The notes of NXAevora, by subject.

## Guides for contributors

- [engine-build.md](build/engine-build.md): how ScarletNX is built on Windows in MSYS2 CLANG64.
- [runtime-changes.md](build/runtime-changes.md): the list of the changes in the vendored ScarletNX. Kept up to date.
- [CREDITS.md](CREDITS.md): the projects and works that NXAevora uses, and their licenses.

## Specifications

These documents tell how the engine works now. They come from the code. The state of a part changes over time, so each document keeps it in a "Current state" section.

### engine

- [overview.md](dev/engine/overview.md): what NXAevora Engine is, the program flow, the commands, the settings, the folder map and the build.
- [cli.md](dev/engine/cli.md): the command line: the commands, the old flags, the `--game=PATH` checks, the exit codes and the progress stream.
- [aot-recompiler.md](dev/engine/aot-recompiler.md): the input, the stages, the output, the dispatch table, the JIT fallback and the hints.
- [nvn-vulkan.md](dev/engine/nvn-vulkan.md): the two NVN paths, the host objects, the command lists, the frame job, the replay and the shaders.
- [arceus-timing.md](dev/engine/arceus-timing.md): the elapsed-time clocks of the game and the hook groups that follow the frame step.
- [motion-vector.md](dev/engine/motion-vector.md): the base motion-vector stage: the scene and camera matrices, the camera and object vectors, the links, the scene rectangle, the projection and the GPU time.
- [temporal-anti-aliasing.md](dev/engine/temporal-anti-aliasing.md): the temporal anti-aliasing pass (`taa`), with the jitter, the resolve, the options, the views and the viewport gate.
- [ai-upscaling.md](dev/engine/ai-upscaling.md): the upscaler step (FSR, XeSS and DLSS), with the contract, the hand-over, the device needs and the self-test.
- [ambient-occlusion.md](dev/engine/ambient-occlusion.md): the ambient occlusion pass (XeGTAO), with the settings, the passes, the fog fade and the G-buffer normal.
- [foliage-light.md](dev/engine/foliage-light.md): the foliage light pass, with the settings, the pixel selection, the sun visibility, the debug views and the open points.
- [color-grading.md](dev/engine/color-grading.md): the colour grade of the game's look, with the Visuals settings, the correction, the look matrix and the open points.
- [volumetric-fog.md](dev/engine/volumetric-fog.md): the volumetric fog pass, stage 1, with the settings, the capture and the mute, the froxel passes, the debug views and the open points.
- [volumetric-light.md](dev/engine/volumetric-light.md): the volumetric light, stage 2 of the fog pass: the sun light, the haze, the shaft medium, the radial sun shafts, the debug views and the open points.
- [arceus-pass-census.md](dev/engine/arceus-pass-census.md): the read-only frame pass census and its log lines.
- [engine-menu.md](dev/engine/engine-menu.md): the design of the engine menu (the in-game UI base, the frame, the theme, the components, the motion and the migration).

The launcher specification comes later.

## Records

These files are the notes of investigations, analysis results, plans and reviews made during the development, mostly by
AI agents. They are kept as history. They are not a specification and can be out of date.

### analysis

- [jit-analysis.md](records/analysis/jit-analysis.md): why the game reached code that the AOT module lacked.
- [stutter-analysis.md](records/analysis/stutter-analysis.md): the short stops of the game. Stopped by the user.
- [crash-analysis.md](records/analysis/crash-analysis.md): the crash of 2026-10-31. The cause is not found.

### archive

- [imgui-review.md](records/archive/imgui-review.md): the review of the ImGui patches 0013 to 0019.
- [controller-keyboard-review.md](records/archive/controller-keyboard-review.md): the review of patch 0016.

### fs

- [phase7-plan.md](records/fs/phase7-plan.md): the plan of phase 7 (decrypted game files and a file layer for mods), with
  the inventory, the input layout and the PR units. In progress.

### game

- [arceus-timing.md](records/game/arceus-timing.md): the change of the game's fixed 1/30 second clocks to the elapsed
  time of the frame above 30 FPS, with Discord presence, the play set (`SNX_ARCEUS_PERF_*`) and the scene scale.

### graphics

- [nvn-plan.md](records/graphics/nvn-plan.md): the five stages of phase 6, NVN on the host drawn with Vulkan.
- [nvn-design.md](records/graphics/nvn-design.md): the design of the host NVN layer and its decisions. Active.
- [nvn-unobserved.md](records/graphics/nvn-unobserved.md): the plan for the NVN functions and values that no scene called
  (coverage, selftest, execution test, steps 4-u1 to 4-u4). Active.
- [nvn-coverage.md](records/graphics/nvn-coverage.md): one row for each NVN function the game resolves. Made by
  `tools/nvn_coverage.py`. Active.
- [nvn-calls.md](records/graphics/nvn-calls.md): the NVN functions that one run called, with the call counts.
- [nvn-survey.md](records/graphics/nvn-survey.md): the survey of stage 1, what ScarletNX had for NVN.
- [shader-analysis.md](records/graphics/shader-analysis.md): the shader programs that ScarletNX did not translate.
- [present-alpha.md](records/graphics/present-alpha.md): the HUD ghosting with Mailbox and Immediate. Fixed.
- [game-frame-build.md](records/graphics/game-frame-build.md): how the original game builds and submits one frame, and what it means for the port.
- [upscaler-selftest-runs.md](records/graphics/upscaler-selftest-runs.md): the history of the upscaler self-test's single runs.

### input

- [input-analysis.md](records/input/input-analysis.md): how the keyboard and mouse reach the game, and the native input plan.
- [camera-analysis.md](records/input/camera-analysis.md): the path of the right stick to the camera. Paused.

### ui

- [engine-ui-plan.md](records/ui/engine-ui-plan.md): phase 7.5, the move to the NXAevora Engine, the CLI and the new in-game
  UI that replaces Dear ImGui and the old UIs. Active.
- [imgui-plan.md](records/ui/imgui-plan.md): the old plan of the in-game Dear ImGui windows. Replaced by `engine-ui-plan.md`.

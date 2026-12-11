<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the NXAevora contributors -->

# NXAevora Engine overview

This document is the entry point to the NXAevora Engine specification. It tells what the engine is, how a decrypted game folder becomes a running game, where the code lives, and how to build and test it. It is for contributors who change the engine or read its code.

## How it works

### What NXAevora Engine is

NXAevora Engine is a vendored copy of ScarletNX at upstream commit `8efbf9c4`. It plays Pokemon Legends Arceus, a Nintendo Switch game, as a native program on Windows. The host code keeps the upstream Linux support. The game is recompiled ahead of time (AOT) into a shared library that the engine loads.

The copy removes three groups of upstream code:

| Area | What is removed |
| --- | --- |
| Guest drivers | The GBA, 3DS, Vita and Linux AArch64 ELF drivers, with their build options. The Switch driver and the 32-bit ARM path stay. |
| Front ends | The Android, iOS and macOS front ends, their build support and the Mach-O linker. The Windows and Linux host builds stay. |
| Dump input | hactool, extraction, keys, BKTR and the dump options. `fs_init` stops a data folder with no `exefs/`. |

The full list is in [runtime-changes.md](../../build/runtime-changes.md).

### The program flow

The build makes one program. `engine/src/multicall/main.c` holds the only `main`. It runs the Switch driver when the program name is `nxaevora-engine-switch` or the first argument is that name. Any other name falls through to the Switch driver.

`snx_switch_main` in `engine/src/nx/runtime/entry.c` runs these steps in order:

1. The setup options of `snx_setup_options`.
2. The CLI translation of `snx_command_translate`.
3. The `--mcp` mode, when the first argument is `--mcp`.
4. `snx_driver` in `engine/src/nx/runtime/driver/driver.c`.
6. `snx_main` in `engine/src/nx/runtime/main.c`, which runs one game.

The path from a decrypted folder to a running game:

1. The input is a decrypted folder with `exefs/`, `romfs/` and `control.nacp`. An encrypted dump is refused.
2. `snx_driver` finds the game. A game that is absent or not stamped runs `-r` as a child stage named `Recompilation` through `snx_run_stage`.
3. `snx_recompile_game` loads the input with `snx_load_program`, applies the mod patches with `patch_modules`, reads the hints with `read_hints`, stages the data and writes the game's `.ini` and its `romfs=`, builds and links the module with `snx_build_module_llvm` (which calls `snx_link`), deploys the runtime with `snx_deploy_runtime`, and writes the `.abi` stamp last.
4. The driver starts the game program with its folder, `recompiled/<id>/`, as the working directory. The recompile ran as a separate process.
5. `snx_main` locates the game, loads the AOT module, opens the `.ini`, sets up the file system, memory, kernel and dispatch table, and loads the hints and the guest executables.
6. `snx_main` installs the NVN native path and the NVN trace, then the Arceus layer, then the JIT. It sets up the SVCs, the services, the RomFS and the GPU, starts the window, waits for the shaders, and runs the main guest thread and the frontend loop.

The recompiler has its own document: [aot-recompiler.md](aot-recompiler.md).

### Commands

The first argument selects the command: `recompile`, `run`, `settings`, `logs` or `cache`. The old option forms stay as aliases, and `--help` prints the usage of each command. The commands, their options, the `--game=PATH` checks and the progress stream are described in [cli.md](cli.md).

### Exit codes

Each command returns one code from the table in `engine/src/common/utilities/exit_codes.h`. Code 0 is success, 2 is wrong usage, 3 is a game file that is missing or wrong, 6 is a crash of the game, and 130 is an interrupt by the user. The full table, with the meaning of each code, is in [cli.md](cli.md#exit-codes).

### The settings file

The game's settings file is `<g_confdir><g_exename>.ini`. `snx_main` opens it with `ini_open`. `g_confdir` is beside the game, or the config folder of an installed build (`engine/src/nx/runtime/main.h`).

`engine/src/nx/runtime/settings.txt` is the one schema for every setting of the runtime and the recompiler. The build reads it and generates the `Settings` struct, `g_settings` and the `IniOpt` tables. `engine/cmake/settings.cmake` runs that step. A row with scope `recompile` also enters `g_recompile_game_ini`.

A `--KEY=VALUE` argument overrides a value for one run. `ini_poll` reloads a changed file while the game runs. When the file is absent, the recompile makes it with a header and `[Display] language=1`. The runtime writes the file back at a start, at a reload and when the game's menu changes a setting, but not while the last read found a key that the store cannot keep (more than 256 keys, a key of 64 bytes or more, or a value of 2048 bytes or more). In such a run the changes stay in memory only, and the log warns once. A reload of a complete file lets the writes start again.

The CLI commands use `snx_settings_load`, `snx_settings_value` and `snx_settings_save` in `engine/src/nx/runtime/options.c`. `settings schema` prints one JSON document, `{"v":1,"settings":[...]}`, made at run time from the same tables.

The game's `.ini` holds the settings of the runtime only. The Arceus timing switches are environment variables and are not in this file. See [arceus-timing.md](arceus-timing.md).

### Folder map of `engine/src/`

| Folder | Contents |
| --- | --- |
| `common/cpu/aarch64/` | A64 CPU state and decoder, `cpu.h` and `a64_decoder.c`. |
| `common/cpu/arm/` | The 32-bit A32 and Thumb blocks, `a32.c`, `thumb_decode.c`, `exec.c` and `llvm.c`. |
| `common/cpu/recompiler/` | Function discovery and the LLVM backend, `codegen.c` and `llvm/`. |
| `common/filesystem/` | Host file and lock primitives, `host.h` and `tree.h`. |
| `common/gpu/vk/` | Vulkan helpers shared by front ends, `swapchain.h`. |
| `common/network/` | The shared network stack, `net.h`. |
| `common/platform/` | Windows resource and manifest files, `runtime.rc` and `runtime.manifest`. |
| `common/runtime/` | `RtAPI`, the table that generated code calls, `interface.h`. |
| `common/utilities/` | Cross-cutting helpers, `common.h`, `mods.h`, `patches.h`, `exit_codes.h`, `logscan.h` and `demangle.h`. |
| `nx/gpu/` | The GPU front end `gpu.h` and the back ends `maxwell/`, `vk/`, `shader/`, `texture/`, `video/` and `nvn/`. |
| `nx/hle/` | The Horizon kernel and services: `hle/`, `kernel/`, `services/` and `svc/`. |
| `nx/loader/` | Decoding and module build, `loader.h`, `module_llvm.c` and `module_variants.c`. |
| `nx/memory/` | The guest address space, `mem.h`. |
| `nx/runtime/` | Startup, CLI, settings, driver, platform layer, the Arceus layer and save states. |
| `multicall/` | The one `main` of the program. |

### The NXAevora changes by area

`docs/build/runtime-changes.md` has 178 rows. Each row is in one area, so the areas do not overlap, and the counts add up to 178:

| Area | Rows | Main items |
| --- | --- | --- |
| Arceus timing | 46 | Elapsed-time clocks, physics and navigation steps, world timers, movement, battle and script ticks, the performance switches, and the Discord presence. |
| NVN | 39 | The native NVN layer, object records, command lists, replay, fences, the selftest and the layout of the NVN files. |
| Vulkan renderer and game graphics | 30 | FXAA, SMAA, scaling, TAA and its probes, the upscalers (FSR, XeSS and DLSS), ambient occlusion, foliage light, colour grade, volumetric fog and light, and the Vulkan helpers. |
| In-game UI | 30 | The engine menu on Dear ImGui and MD3 widgets, its pages and dialogs, the crash page and the message box, the About page, the removal of the start GUI and of the old menu, and the performance overlay. |
| Input | 3 | Native mouse input and the keyboard map. |
| Recompiler and core | 10 | The 64-bit global add, the 256-key `.ini` store, the loader worker pool, and the build and helper clean-ups. |
| Removals, naming, docs and CLI | 20 | The removal of the guest drivers, the frontends and the dump input, the engine names, the CLI commands, the exit codes, and the decrypted-folder docs. |

The rows were counted by one method. Each row is a row of the table in `runtime-changes.md`, with its first cell as its key, and each key was put in one area by its prefix and its subject. The sum of the areas is 178 rows, and each key is in one area only.

### Build and test

The Windows build uses MSYS2 CLANG64. The steps and the packages are in [engine-build.md](../../build/engine-build.md). The presets are in `engine/CMakePresets.json`, and the guide uses the `default` preset. The output is `engine/build/default/` with `nxaevora-engine.exe` and `snx-shaderc.exe`.

The host tests are `add_test` entries under `engine/tests/`, run by `ctest`. `ctest` needs `APPDATA` set on Windows. The test options are `SNX_TEST_SANITIZERS`, `SNX_TEST_VULKAN`, `SNX_TEST_ARM_AOT` and `SNX_TEST_VP9_VECTORS` in `engine/tests/CMakeLists.txt`. The NVN tests are `engine/tests/nvn/`. The Arceus tests are `engine/tests/arceus_clock.c` and `engine/tests/arceus_timing.c`.

Each engine change gets a row in [runtime-changes.md](../../build/runtime-changes.md).

## Current state

- The engine is built and tested on Windows. The Linux host code stays, but no CI job builds it. The Switch driver is the only guest driver, and the 32-bit ARM path stays.
- The native NVN path is the default. The old path remains as a comparison target and is selected by `nvn_legacy=1`.
- The Arceus timing layer supports only the `main` module of build 1.1.1. Another build is refused with one log line and installs nothing.
- The input is a decrypted folder. An encrypted dump is refused.
- The recompiler has no interpreter. A guest pc that neither the AOT module nor the JIT can run ends the game.
- The in-game UI is the engine menu, made with Dear ImGui and Material Design 3 (MD3) widgets, and it is the only in-game UI. The start GUI is removed, so the engine has no start screen. The engine shows a crash page for a guest fault or a service fatal, and a message box for a Windows host exception.
- The command line is the only start path until the launcher is finished in phase 11. See [cli.md](cli.md).

## The engine documents

These are the documents of `docs/dev/engine/`, in the order of [docs/README.md](../../README.md).

- [overview.md](overview.md): what NXAevora Engine is, the program flow, the commands, the settings, the folder map and the build.
- [cli.md](cli.md): the command line: the commands, the old flags, the `--game=PATH` checks, the exit codes and the progress stream.
- [aot-recompiler.md](aot-recompiler.md): the input, the stages, the output, the dispatch table, the JIT fallback and the hints.
- [nvn-vulkan.md](nvn-vulkan.md): the two NVN paths, the host objects, the command lists, the frame job, the replay and the shaders.
- [arceus-timing.md](arceus-timing.md): the elapsed-time clocks of the game and the hook groups that follow the frame step.
- [motion-vector.md](motion-vector.md): the base motion-vector stage: the scene and camera matrices, the camera and object vectors, the links, the scene rectangle, the projection and the GPU time.
- [temporal-anti-aliasing.md](temporal-anti-aliasing.md): the temporal anti-aliasing pass (`taa`), with the jitter, the resolve, the options, the views and the viewport gate.
- [ai-upscaling.md](ai-upscaling.md): the upscaler step (FSR, XeSS and DLSS), with the contract, the hand-over, the device needs and the self-test.
- [ambient-occlusion.md](ambient-occlusion.md): the ambient occlusion pass (XeGTAO), with the settings, the passes, the fog fade and the G-buffer normal.
- [foliage-light.md](foliage-light.md): the foliage light pass, with the settings, the pixel selection, the sun visibility, the debug views and the open points.
- [color-grading.md](color-grading.md): the colour grade of the game's look, with the Visuals settings, the correction, the look matrix and the open points.
- [volumetric-fog.md](volumetric-fog.md): the volumetric fog pass, stage 1, with the settings, the capture and the mute, the froxel passes, the debug views and the open points.
- [volumetric-light.md](volumetric-light.md): the volumetric light, stage 2 of the fog pass: the sun light, the haze, the shaft medium, the radial sun shafts, the debug views and the open points.
- [arceus-pass-census.md](arceus-pass-census.md): the read-only frame pass census and its log lines.
- [engine-menu.md](engine-menu.md): the design of the engine menu (the in-game UI base, the frame, the theme, the components, the motion and the migration).

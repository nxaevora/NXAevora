<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the NXAevora contributors -->

# Credits

NXAevora is GPL-3.0-or-later. These projects and works are used in it.

| Project | Use | License |
| --- | --- | --- |
| ScarletNX | The recompiler and the Switch runtime: the Engine in `engine/` is derived from it (from upstream commit 8efbf9c4) | GPL-3.0-or-later |
| Dear ImGui (Omar Cornut and contributors) | The in-game windows, version 1.93.0, fetched at configure time by patch `0013` | MIT |
| Roboto (The Roboto Project Authors) | The Latin font of the in-game windows and the crash page (`assets/fonts`). A copy is compiled into the program (`engine/cmake/menu_fonts.cmake`), and its license file is installed to `licenses/scarletnx/Roboto` | SIL OFL 1.1 |
| Noto Sans JP (Google and the Noto project authors) | The Japanese font of the in-game windows and the crash page (`assets/fonts`). A subset of it is compiled into the program as their fallback (`engine/cmake/shared_fonts.cmake`) | SIL OFL 1.1 |
| SMAA (Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro, Diego Gutierrez) | The anti-aliasing mode SMAA: the shader port and the two lookup textures (`engine/dist/smaa`, license text in `LICENSE.txt` there) | MIT |
| Ryujinx (the Ryujinx team and contributors) | The resolution scale of texel fetches in fragment shaders: the formula of `Helper_TexelFetchScale` (the texel times the scale plus the fragment position modulo the scale) and its aspect ratio rule from `TextureBindingsManager`, in `spirv_translate.c` (`scaled_coords`) and `scale.h` (`vk_scale_same_aspect`). Thanks to the Ryujinx team for this method. | MIT |
| FidelityFX SDK API headers (Advanced Micro Devices, Inc.) | The C API headers of the FSR 3.1 adapter, from the SDK tag `v2.4.0` (commit `7539ae8`), in `engine/third_party/FidelityFX-SDK` (license text in `LICENSE.txt` there) | MIT |
| XeSS SDK headers (Intel Corporation) | The C headers of the XeSS Super Resolution adapter, from the XeSS SDK commit `de0fb9c`, in `engine/third_party/XeSS` (license text in `LICENSE.txt` there) | MIT |
| XeGTAO (Intel Corporation) | The ambient occlusion pass. The shaders `xegtao_prefilter.comp`, `xegtao_main.comp`, `xegtao_denoise.comp` and `xegtao_common.glsl`, and the constants and formulas in `ao_math.h`, come from commit `a5b1686c7ea37788eeb3576b5be47f7c03db532c`. The host code is in `ao.c`, `ao.h` and `ao_math.h` (in `engine/src/nx/gpu/vk/`). Changed: the fog fade of the lit draw, and the normal from the game's G-buffer with its 3 x 3 blur. | MIT |
| material-color-utilities (Google LLC and contributors) | The HCT color space, CAM16 and the tonal palette of the engine menu (`engine/src/nx/gpu/vk/md3/md3_palette.cpp`), ported from the TypeScript sources at commit `0f07b68759989d4e065b806229daba6ad000695d` | Apache 2.0 |
| Material Symbols (Google LLC) | The icon font of the engine menu and the crash page, subset from `variablefont/` of `google/material-design-icons` at commit `10ecc14790612ca8fd164e3f4ffe9c16fc50d5b7` by `tools/subset_icon_font.py` (`assets/fonts/MaterialSymbolsRounded-Subset.ttf`). A copy of the subset is compiled into the program (`engine/cmake/menu_fonts.cmake`), and its license file is installed to `licenses/scarletnx/MaterialSymbols` | Apache 2.0 |
| NVIDIA DLSS SDK (NVIDIA Corporation) | Used only by the optional DLSS module that the player builds (`snx_upscaler_dlss.dll`). The SDK is not in the repository | NVIDIA's own licence (the licence question of the project is open, in issue #120) |
| FidelityFX runtime DLLs (Advanced Micro Devices, Inc.) | Used only beside the program, by the FSR adapter: `amd_fidelityfx_loader_vk.dll` and `amd_fidelityfx_upscaler_vk.dll`. The player supplies them. They are not in the repository | The licence of the FidelityFX SDK release that ships them (the MIT notice in `engine/third_party/FidelityFX-SDK/README.md` covers the API headers only) |
| XeSS runtime DLL (Intel Corporation) | Used only beside the program, by the XeSS adapter: `libxess.dll`. The player supplies it. It is not in the repository | Intel's own licence, named in `engine/third_party/XeSS/README.md` |

The credits of the libraries that ScarletNX uses are in its own `docs/CREDITS.md`.

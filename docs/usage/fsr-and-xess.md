<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the NXAevora contributors -->

# FSR and XeSS

This guide shows how to turn on AMD FidelityFX Super Resolution (FSR) or Intel XeSS in NXAevora for Pokemon Legends: Arceus on Windows. It starts after the engine is built and the game is recompiled.

## What FSR and XeSS do here

FSR and XeSS are upscalers. Each one builds the picture with the library of its maker. When you choose a smaller scene with the Upscaling quality row, the game draws the scene below native size, and the upscaler builds the picture at the full size. With the value Native, the scene is drawn at native size.

FSR and XeSS are experimental. The FSR self-test failed, so the FSR path makes no quality claim. The [upscaling guide](../dev/engine/ai-upscaling.md) describes the state of each path.

## What you need

- A computer that runs Windows. FSR and XeSS run on Windows only.
- The file `amd_fidelityfx_loader_vk.dll` and the file `amd_fidelityfx_upscaler_vk.dll` for FSR.
- The file `libxess.dll` for XeSS.
- A graphics device that the libraries can use. For FSR, the device must offer the Vulkan extension `VK_KHR_compute_shader_derivatives` with its linear groups feature. For XeSS, the Vulkan driver must give Vulkan 1.3 or later. If a needed part is missing, the upscaler is not available, and the log names the part.

## Where to get the files and where to put them

You get the FSR files from the [FidelityFX SDK of AMD](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK). Use the signed files that the SDK ships. You get `libxess.dll` from the [XeSS SDK of Intel](https://github.com/intel/xess).

Copy the files into the folder that holds the game's program, beside the program file. The engine loads each library by its full path from that folder. It does not load a file of the same name from the current folder or from the search path, so a copy in another folder is not used.

## Turn them on in the engine menu

On the Graphics page of the engine menu, set these rows.

1. Set Anti-aliasing to TAA. The Upscaler row appears only when this row is TAA.
2. Set Upscaler to FSR or to XeSS.
3. Set Upscaling quality to the value that you want. The row appears only when the Upscaler row is not Off. Native keeps the scene at native size. Quality, Balanced and Performance draw the scene at a smaller size, and each of them works at every render resolution. The [engine menu design](../dev/engine/engine-menu.md#display-visuals-graphics-and-performance-pages) describes these rows.

On XeSS, Quality looks sharper than Performance, which looks blurrier.

A change to any of these rows applies at the next start of the game. Each row shows a restart mark.

An environment variable that is set wins over its row. If `SNX_ARCEUS_UPSCALER` is set in the environment, the Upscaler row does not decide. The [anti-aliasing and upscaling section of the reference](../../engine/docs/USAGE.md#anti-aliasing-and-upscaling-arceus) lists the variables.

## When a file is missing

When `amd_fidelityfx_loader_vk.dll` is not beside the program, the FSR item of the Upscaler row is grey. When `libxess.dll` is not beside the program, the XeSS item is grey. You cannot pick a grey item. The row names the missing file and its upscaler. The log tells why only when FSR or XeSS is selected and its file does not load. That log line starts with `arceus-upscaler: fsr is not available:` for FSR, or with `arceus-upscaler: xess is not available:` for XeSS.

## Legal note

NXAevora does not include or distribute the FidelityFX or XeSS runtime DLLs. You get them from AMD and Intel under their licences. The [legal section of the README](../../README.md#legal) describes the project's position.

## More details

The contract, the log lines and the limits of the FSR and XeSS adapters are in the [upscaling guide](../dev/engine/ai-upscaling.md).

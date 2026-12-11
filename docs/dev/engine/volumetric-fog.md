<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the NXAevora contributors -->

# Volumetric fog

## Purpose

The setting `volumetric_fog` turns on the volumetric fog pass of NXAevora Engine in the Vulkan renderer. The pass replaces the game's own distance fog on the lit ground with a fog volume. The volume is a grid of cells that hold a fog colour and a density, so the fog can thicken and thin with the distance, the height and a slow noise. The look target is a stylized, painterly fog with soft coloured depth, not a realistic one. The pass is NXAevora's own code, and it is not ported from another project.

This document describes stage 1 of the pass. Stage 1 captures the game's fog, rebuilds it as a volume and draws that volume over the lit picture. The changes are listed in [runtime-changes.md](../../build/runtime-changes.md).

## Settings

The settings are in the section Visuals of `engine/src/nx/runtime/settings.txt`.

| Setting | Values | Default | Effect |
| --- | --- | --- | --- |
| `volumetric_fog` | `0` Off, `1` On | `0` (Off) | Off captures nothing and runs no pass. On replaces the game's fog on the lit draws with the fog volume. |
| `volumetric_fog_debug_view` | `0` Off, `1` Replica, `2` Flat colour, `3` Density, `4` Fog only | `0` (Off) | Shows the parts of the pass in place of the scene. See the debug views below. |
| `volumetric_fog_density` | `0.0` to `2.0` | `1.35` | A value of `1` gives the same amount of fog as the game. A value of `2` gives twice as much, and `0` gives no fog. |
| `volumetric_fog_height_falloff` | `0.0` to `1.0` | `0.0` | Thins the fog above the camera height, so that the fog lies low. A value of `0` adds no extra thinning. |
| `volumetric_fog_saturation` | `0.0` to `2.0` | `1.0` | The strength of the fog colour. A value of `0` gives grey, and `1` gives the game's own colour. It changes the fog only, not the picture. |
| `volumetric_fog_temperature` | `-1.0` to `1.0` | `0.0` | The balance of the fog colour. A negative value gives more blue, and a positive value gives more red. It changes the fog only. |
| `volumetric_fog_brightness` | `0.5` to `2.0` | `1.0` | The brightness of the fog colour. It changes the fog only. |

## The capture and the mute

The pass runs at the same hook as the ambient occlusion and the foliage light, and it runs after both. The hook works as the foliage light hook does, see [foliage-light.md](foliage-light.md). The pass uses the lit draw that writes the lit scene colour and the depth, and only the four lit fragment programs of the game count as lit draws.

The capture reads the fragment constant banks of the first lit draw of the frame. It reads these values.

- Bank 3 gives the fog colour and the fog alpha (element 63), the distance and height ramps (element 64), and the sun direction, colour and intensity.
- Bank 4 gives the reference point (element 19) and the matrix M (elements 12 to 15).
- Bank 1 gives the floor that both normalisers of the fog ramps use.

Each bank must be large enough for these values. Bank 3 needs 2400 bytes, bank 4 needs 320 bytes, and bank 1 needs 36 bytes. When the capture of a frame passes, the lit draw gets a host copy of its bank 3 with the four bytes of the fog alpha set to 0. The game's own bank stays unchanged. The game multiplies its fog factor by this alpha, so the game's fog adds nothing to that draw, and the new fog takes its place. When the capture fails, the copy is not made, and the game's fog stays.

When a later lit draw of the same frame has other fog colour or ramp values, the pass logs one line for the whole run.

Stage 2 reads more values from the game. They are described in [volumetric-light.md](volumetric-light.md#the-sun-light-in-the-inject-pass).

## The froxel grid

The volume is a 3D image of 160 by 90 columns, with 64 slices in each column. Each cell holds four half-precision values. The slices start at 0.5 m from the camera. The far end of the grid is the game's fog end, clamped to a range from 50 m to 5000 m. The slice distances grow in a geometric series, so the near slices are thinner than the far ones. The pass keeps two volume images, and each frame reads the previous one as its history.

## The passes in order

The passes run in this order.

1. The inject pass (`shaders/vfog_inject.comp`) fills the volume. Each column is one invocation. For each slice, it sets the fog colour and a density. The density comes from the game's own fog factor at the two ends of the slice. The optical depth of a factor `k` is `-ln(1 - k)`, so a density of `1` gives the same amount of fog as the game. The density is then scaled by a height factor, which thins the fog above the camera, and by a noise factor. The noise factor lies between 0.7 and 1.3, and it comes from a static value noise that drifts slowly with a wind. The slice depth is jittered over 8 frames, so the history can average the cells. Each new cell is then mixed with the previous volume at the reprojected point. The history keeps 90 percent of the previous value when that point lies inside the previous volume. The stored colour also holds the sun light of stage 2, as described in [The sun light in the inject pass](volumetric-light.md#the-sun-light-in-the-inject-pass).
2. The integrate pass (`shaders/vfog_integrate.comp`) walks each column from the front to the back. Each slice stores the scatter `S` and the transmittance `T` at its centre. Then it steps to the next slice with the extinction `exp(-sigma * length)`. The scatter grows by the colour times one minus the extinction and times `T`, and `T` is then multiplied by the extinction. The result goes to a second 3D image.
3. The apply pass (`shaders/vfog_apply.frag`) draws in a fragment pass over the lit scene. It samples the integrated volume at each pixel's froxel. The blend writes `S + lit * T`, with the source factor ONE and the destination factor SRC_ALPHA. Pixels with no geometry, which have a stored depth of 0, keep the scene. After the apply, the screen-space sun shafts of stage 2 are drawn, as described in [The radial sun shafts](volumetric-light.md#the-radial-sun-shafts).

The history is dropped when the camera moves more than 4 m or turns more than 30 degrees from the previous frame. A cut of that kind starts a new volume, and it logs one line. The line is written at most once in 60 frames. The history is also dropped when `volumetric_light` changes, when `volumetric_light_debug_view` changes, and in each frame of the Sun shadow view with the light on, because that frame writes debug values into the volume. The Sun shadow frame keeps no history, so the next frame does not blend it.

## The debug views

Each debug view shows one part of the pass in place of the normal fog. The effects, the water and the menus are still drawn over the view.

- View 1, Replica, rebuilds the game's fog from the captured constants. The scatter is the fog colour times the game's fog factor `k`, and the transmittance is one minus `k`. The picture should match the picture with the setting off. It checks the capture.
- View 2, Flat colour, writes the fog colour on each ground pixel.
- View 3, Density, shows the fog volume as grey at each pixel's froxel. The grey grows with the density over a distance of 100 m. The haze and the shaft medium are removed from the grey, so the view shows the game fog only.
- View 4, Fog only, shows the fog over black, so the fog can be seen alone.

The sky, which has no geometry, keeps the scene in the views Off, Replica, Flat colour and Density. In Fog only, it is black.

The volumetric light, stage 2, is specified in [volumetric-light.md](volumetric-light.md), and its debug views replace the views above while they are on.

## The tests

The host test `engine/tests/vfog_math.c` covers the rules of `engine/src/nx/gpu/vk/vfog_math.h` that the shaders copy. The stage 1 rules include the bank sizes, the alpha mute, the fog factor, the slices, the noise, the integration, the jitter, the reprojection, the history and the tint. The stage 2 rules are described in [volumetric-light.md](volumetric-light.md#the-tests).

The shaders and the GPU passes have no host test. The check of stages 1 and 2 in a game run is the work of the user.

## Limits and open points

- The capture takes the first lit draw of each frame. Two area states that use two different lit programs can alternate, so the captured constants can change from frame to frame. The probe line of the capture shows such a change.
- The game's point lights, which are the lamps, are not captured, so they add no light to the fog. Stage 2 does not capture them either.
- The settings of the pass are read more than once for one draw. A change of a setting in the middle of a frame can skip the apply for that frame. This is a known optional item of the code review of the branch.
- Forward-drawn transparent objects, the water and the effects draw after the lit draw, so they keep the game's fog.
- The ambient occlusion fade reads the game's bank 3 from the channel, and it does not read the host copy that holds the muted alpha. The AO fade therefore follows the game's fog factor, not the new fog. The AO fade is described in [the fog fade](ambient-occlusion.md#the-fog-fade). Whether this is the wanted result, and whether it shows in a run, is not checked.
- The fog uses bank 4 element 19 as its reference point, as the game does. It is not proven that this point is the camera position. The same open point holds for the AO pass.

## Current state

- The pass is on only when `volumetric_fog` is `1`. The default is `0`, which is off.
- The default density of `1.35` gives more fog than the game's own fog.
- In user runs of the branch, the fog on and off, the density and the height sliders, the camera pans and a camera cut, the colour rows and the Fog only view were checked. The runs were made in a field scene, Obsidian Fieldlands.

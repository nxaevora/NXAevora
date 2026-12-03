<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the NXAevora contributors -->

# Foliage light

## Purpose

The setting `foliage_light` turns on the foliage light pass of NXAevora Engine in the Vulkan renderer. The pass adds a back light and a sun transmission term to the leaves and the grass. A leaf that the sun lights from behind glows along its edge, and the sun shines through it. The pass is NXAevora's own code, and it is not ported from another project.

The pass runs after the game's lit draw, and before the effects, the water, and the menus are drawn. It reads the G-buffer, the scene depth, and the sun shadow mask of the lit draw. It adds its light to the lit scene colour in one fullscreen pass, and it never reads that colour. The changes are listed in [runtime-changes.md](../../build/runtime-changes.md).

## Settings

The settings are in `engine/src/nx/runtime/settings.txt`. The pass reads them at each frame that it runs.

| Setting | Values | Default | Effect |
| --- | --- | --- | --- |
| `foliage_light` | `0` Off, `1` On | `0` (Off) | Off captures nothing and runs no pass. |
| `foliage_light_strength` | `0.0` to `2.0` | `1.0` | The scale of the back light. A strength of `0` adds no light. |
| `foliage_debug_view` | `0` Off, `1` Mask, `2` Back light, `3` Shadow, `4` Light | `0` (Off) | Shows a grey value in place of the scene. See the views below. |

## The frame and the pass

The hook sees each draw of the frame, after the AO hook. When a draw uses the game's lit fragment program, the hook captures its inputs: the albedo, the normal and the sun shadow mask surfaces, the depth, the sun direction, colour and intensity, the world matrix, and the camera point. The constant banks must be long enough for these values. Bank 1 needs 4 bytes, bank 3 needs 2400 bytes, and bank 4 needs 320 bytes.

When a later draw in a later pass uses the same colour target 0 and the same depth as the captured lit draw, the hook records the foliage pass before that draw. A frame gets at most one pass. The pass draws one triangle that covers the scene. It ends the game's open render pass, and the game's next draw sets its state again.

When a frame gets no pass, the hook writes one line with the reason, and it writes a new line only when the reason changes. The reasons are these.

- A surface is missing: the colour target 0, the depth, the albedo, the normal, or the sun shadow surface (slot `0xC`).
- A bank is missing or too short.
- The albedo or the scene colour differs in size from the depth.
- The sun direction is zero or too short, or the normal decode scale is zero or not finite.
- The scene viewport has no area, or the sun colour or intensity is not a finite value of 0 or more.
- A pipeline, a surface view, or a descriptor set could not be made.
- No later pass used the captured colour target and depth.

## The pixel selection and the sun visibility

The game's albedo target (tex 4) holds the albedo in its colour channels, and a material value in its alpha byte. The pass takes the low six bits of that byte as the material id. The leaves have the ids 13, 17, and 18. The grass has the ids 15 and 19. The pass changes no pixel with another id. A leaf has the class weight 1.0 (`FOLIAGE_LEAF_WEIGHT`), and grass has the class weight 0.7 (`FOLIAGE_GRASS_WEIGHT`). A pixel with no geometry has a depth of 0, and the pass does not change it.

The game writes its sun shadow mask (slot `0xC`) only for the pixels whose material byte has bit 1 (value 2) set. The other texels keep the values of earlier frames. The game's lit shader reads the mask only for those pixels, and it uses a sun visibility of 1.0 for the others. The pass does the same. Before this rule, old frames stayed visible on the leaves. When the mask and the depth differ in size, the pass maps the centre of each pixel to the mask texel that covers it.

The normal comes from the game's normal surface. It is decoded as in the AO pass, see [The G-buffer normal and the blur](ambient-occlusion.md#the-g-buffer-normal-and-the-blur), but without the turn to the view. The camera direction `V` is the unit vector from the pixel to the camera point. When a leaf normal `N` faces away from the camera, the pass negates it, so that a leaf lights from both sides. The tall grass card writes a constant up normal into the G-buffer. The pass therefore keeps the stored normal of grass. A turn of the grass normal gave a straight line at the horizon row.

The light uses these terms. `T` is the sun direction, the stored sun vector normalized, along which the light travels.

```
H = normalize(-T + N * 0.2)                  FOLIAGE_DISTORTION is 0.2
lobe = pow(saturate(dot(V, -H)), 6.0)        FOLIAGE_POWER is 6.0
transmission = saturate(dot(N, T))
back = lobe + 0.5 * transmission             FOLIAGE_TRANSMISSION is 0.5
light = albedo * sun colour * (intensity * strength) * visibility * back * class weight
```

The `visibility` term is the sun shadow mask for the pixels with bit 1 set, and 1.0 for the others. The pass draws no light for a pixel with no depth, a degenerate projection, a zero view direction, or a zero half vector. The sun vector must be at least `FOLIAGE_SUN_EPSILON` long, which is 1e-6.

## The stats line and the debug views

Every 300 presented frames (`FOLIAGE_STATS_PERIOD_FRAMES`), the hook writes one line that starts with `foliage: stats`. The line gives the presented frames, the lit draws, the captures, the injections, the frames with a capture and no injection, the last skip reason, the sun intensity and colour, and the strength. The counts start again after each line, and they stay at zero while the setting is off. A line about the shadow input names its slot, size, and format. The hook writes it once for each change of that surface, and at most once in each period.

The debug views replace the scene colour with a grey value. The debug pass has no blend, and it writes the colour channels only, so the alpha of the scene stays.

- View 1, Mask: a leaf pixel is white, a grass pixel is grey (0.5), and all other pixels are black.
- View 2, Back light: a leaf or grass pixel shows the back light, clamped to 0 to 1.
- View 3, Shadow: a leaf or grass pixel shows the sun visibility.
- View 4, Light: a leaf or grass pixel shows the brightness of its light, times 4 and clamped to 0 to 1.

The debug pass draws every pixel of the scene, not only the leaves and the grass. The effects, the water, and the menus are still drawn over the view.

## Limits and open points

- The pass applies no fog fade. The AO pass fades its result with the fog of the lit draw, as [the fog fade](ambient-occlusion.md#the-fog-fade) describes. The foliage light is added after the lit draw's fog, and the pass does not fade it with that fog. Whether this shows in a run is not checked.
- The camera direction uses the camera point from bank 4. The AO pass uses the same word as the reference point of its fog fade. It is not proven that this word is the camera position, as the AO spec states.
- The grass gets almost no back light, because its normal is a constant up normal.
- The host test `foliage_math` in `engine/tests/foliage_math.c` covers the masks, the material id, the class weights, the viewport check, the bank sizes, the sun vector, the injection rule, the stats period, the light check, and the debug mode. The shader and the GPU passes have no host test.

## Current state

- The pass is on only when `foliage_light` is `1`. The default is `0`, which is off.
- The default strength is `1.0`. The user accepted the look at this strength.
- In user runs in Obsidian Fieldlands on 2026-12-04, with the debug views and with the setting changed during play, the game did not crash. It ran at about 60 fps at 2560 x 1440.
- The commit that added the pass records `ctest` at 307 of 307 passed.

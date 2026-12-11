<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the NXAevora contributors -->

# Volumetric fog

## Purpose

The setting `volumetric_fog` turns on the volumetric fog pass of NXAevora Engine in the Vulkan renderer. The pass replaces the game's own distance fog on the lit ground with a fog volume. The volume is a grid of cells that hold a fog colour and a density, so the fog can thicken and thin with the distance, the height and a slow noise. The look target is a stylized, painterly fog with soft coloured depth, not a realistic one. The pass is NXAevora's own code, and it is not ported from another project.

This document describes stage 1 and stage 2. Stage 1 captures the game's fog, rebuilds it as a volume and draws that volume over the lit picture. Stage 2 adds the sun light to that volume and draws radial sun shafts over the lit picture. The setting `volumetric_light` turns stage 2 on. Its details are in [Stage 2: the volumetric light](#stage-2-the-volumetric-light). The changes are listed in [runtime-changes.md](../../build/runtime-changes.md).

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
| `volumetric_light` | `0` Off, `1` On | `0` (Off) | On adds the sun light to the fog. The haze, the shaft medium and the sun shafts need it too. It needs `volumetric_fog` on. |
| `volumetric_light_strength` | `0.0` to `2.0` | `1.0` | Scales the sun light of stage 2 in the fog, the haze, the shaft medium and the sun shafts. A value of `1` gives the sun as the game gives it, and `0` gives no sun light. |
| `volumetric_light_anisotropy` | `0.0` to `0.95` | `0.6` | How much of the light goes forward toward the camera when the camera looks at the sun. A value of `0` spreads the light evenly in all directions, and `0.95` gives the most forward light. |
| `volumetric_light_shadow` | `0` Off, `1` On | `1` (On) | The game's sun shadows cut the fog light into shafts. It needs `volumetric_light` on and the game's Shadows setting on. |
| `volumetric_light_haze` | `0.0` to `0.5` | `0.1` | The fraction of the sun light that the haze removes over 100 m. The haze lets the sun shafts show near the camera, and it hazes the scene a little. A value of `0` turns the haze off. |
| `volumetric_light_shaft_density` | `0.0` to `0.03` | `0` | The density of the shaft medium, which scatters the sun light and shows the shafts. A value of `0` turns the shaft medium off. |
| `volumetric_light_shaft_saturation` | `0.0` to `2.0` | `1.0` | The strength of the colour of the shaft light. A value of `0` gives grey, and `1` gives the sun's own colour. |
| `volumetric_light_shafts` | `0` Off, `1` On | `1` (On) | Turns the screen-space sun shafts on over the lit scene. They also need `volumetric_light` on. |
| `volumetric_light_shaft_strength` | `0.0` to `4.0` | `1.0` | The brightness of the screen-space sun shafts. |
| `volumetric_light_debug_view` | `0` Off, `1` Sun only, `2` Sun shadow, `3` Shafts | `0` (Off) | Shows the parts of the stage 2 light in place of the scene. See the debug views below. |

## The capture and the mute

The pass runs at the same hook as the ambient occlusion and the foliage light, and it runs after both. The hook works as the foliage light hook does, see [foliage-light.md](foliage-light.md). The pass uses the lit draw that writes the lit scene colour and the depth, and only the four lit fragment programs of the game count as lit draws.

The capture reads the fragment constant banks of the first lit draw of the frame. It reads these values.

- Bank 3 gives the fog colour and the fog alpha (element 63), the distance and height ramps (element 64), and the sun direction, colour and intensity.
- Bank 4 gives the reference point (element 19) and the matrix M (elements 12 to 15).
- Bank 1 gives the floor that both normalisers of the fog ramps use.

Each bank must be large enough for these values. Bank 3 needs 2400 bytes, bank 4 needs 320 bytes, and bank 1 needs 36 bytes. When the capture of a frame passes, the lit draw gets a host copy of its bank 3 with the four bytes of the fog alpha set to 0. The game's own bank stays unchanged. The game multiplies its fog factor by this alpha, so the game's fog adds nothing to that draw, and the new fog takes its place. When the capture fails, the copy is not made, and the game's fog stays.

When a later lit draw of the same frame has other fog colour or ramp values, the pass logs one line for the whole run.

Stage 2 reads more values from the game. They are described in [Stage 2: the volumetric light](#stage-2-the-volumetric-light).

## The froxel grid

The volume is a 3D image of 160 by 90 columns, with 64 slices in each column. Each cell holds four half-precision values. The slices start at 0.5 m from the camera. The far end of the grid is the game's fog end, clamped to a range from 50 m to 5000 m. The slice distances grow in a geometric series, so the near slices are thinner than the far ones. The pass keeps two volume images, and each frame reads the previous one as its history.

## The passes in order

The passes run in this order.

1. The inject pass (`shaders/vfog_inject.comp`) fills the volume. Each column is one invocation. For each slice, it sets the fog colour and a density. The density comes from the game's own fog factor at the two ends of the slice. The optical depth of a factor `k` is `-ln(1 - k)`, so a density of `1` gives the same amount of fog as the game. The density is then scaled by a height factor, which thins the fog above the camera, and by a noise factor. The noise factor lies between 0.7 and 1.3, and it comes from a static value noise that drifts slowly with a wind. The slice depth is jittered over 8 frames, so the history can average the cells. Each new cell is then mixed with the previous volume at the reprojected point. The history keeps 90 percent of the previous value when that point lies inside the previous volume. The stored colour also holds the sun light of stage 2, as described in [The sun light in the inject pass](#the-sun-light-in-the-inject-pass).
2. The integrate pass (`shaders/vfog_integrate.comp`) walks each column from the front to the back. Each slice stores the scatter `S` and the transmittance `T` at its centre. Then it steps to the next slice with the extinction `exp(-sigma * length)`. The scatter grows by the colour times one minus the extinction and times `T`, and `T` is then multiplied by the extinction. The result goes to a second 3D image.
3. The apply pass (`shaders/vfog_apply.frag`) draws in a fragment pass over the lit scene. It samples the integrated volume at each pixel's froxel. The blend writes `S + lit * T`, with the source factor ONE and the destination factor SRC_ALPHA. Pixels with no geometry, which have a stored depth of 0, keep the scene. After the apply, the screen-space sun shafts of stage 2 are drawn, as described in [The radial sun shafts](#the-radial-sun-shafts).

The history is dropped when the camera moves more than 4 m or turns more than 30 degrees from the previous frame. A cut of that kind starts a new volume, and it logs one line. The line is written at most once in 60 frames. The history is also dropped when `volumetric_light` changes, when `volumetric_light_debug_view` changes, and in each frame of the Sun shadow view with the light on, because that frame writes debug values into the volume. The Sun shadow frame keeps no history, so the next frame does not blend it.

## The debug views

Each debug view shows one part of the pass in place of the normal fog. The effects, the water and the menus are still drawn over the view.

- View 1, Replica, rebuilds the game's fog from the captured constants. The scatter is the fog colour times the game's fog factor `k`, and the transmittance is one minus `k`. The picture should match the picture with the setting off. It checks the capture.
- View 2, Flat colour, writes the fog colour on each ground pixel.
- View 3, Density, shows the fog volume as grey at each pixel's froxel. The grey grows with the density over a distance of 100 m. The haze and the shaft medium are removed from the grey, so the view shows the game fog only.
- View 4, Fog only, shows the fog over black, so the fog can be seen alone.

The sky, which has no geometry, keeps the scene in the views Off, Replica, Flat colour and Density. In Fog only, it is black.

The stage 2 views are set by `volumetric_light_debug_view`. They replace the fog debug view while they are on, as described in [The light debug views](#the-light-debug-views).

## Stage 2: the volumetric light

Stage 2 adds the sun light to the fog volume, adds a light haze and a shaft medium to it, and draws radial sun shafts over the lit scene. The setting `volumetric_light` turns stage 2 on. It needs the fog on, so with the fog off there is no light. The sun light, the haze and the shaft medium are parts of the volume that the inject pass writes. The sun shafts are a separate screen-space pass that runs after the apply.

### The sun light in the inject pass

The inject pass (`shaders/vfog_inject.comp`) adds the light of the game's sun to the stored colour of each froxel. The sun direction, colour and intensity come from the first lit draw of the frame, which the capture reads as described in [The capture and the mute](#the-capture-and-the-mute). The sun intensity is at bank 3 offset 2396, and the sun colour is at offset 2384. The sun direction is bank 3 element 73, which is offset 1168. The integrate pass then carries this light through the volume like the fog colour. It clamps the stored light to 65504, the largest half-precision value, so that the store cannot overflow.

The host sends a sun scale to the shader. The scale is `volumetric_light_strength` times the game's sun intensity. The host sends a scale of 0 when the light is off, when the strength or the intensity is 0, negative or not finite, or when the direction is zero or not finite. The fog then equals the fog without the light.

The light follows a phase function, which is a mix of two normalised Henyey-Greenstein lobes. The forward lobe has the anisotropy of `volumetric_light_anisotropy` and a weight of 0.75. The wide lobe has an anisotropy of 0.1 and a weight of 0.25. The forward lobe makes the light brightest when the camera looks at the sun. A single narrow lobe made the shafts weak and flat in a user run. The wide lobe keeps some light when the camera looks away from the sun.

The game draws its sun shadow into two cascades. Fragment bank 5 holds one world-to-clip matrix for each cascade, 64 bytes each, so the bank needs 128 bytes. Each froxel picks its cascade from the ratio of its distance from the reference point to the cascade reach. The reach is at bank 3 offset 0x650, the count at 0x65C and the three split ratios at 0x660, 0x664 and 0x668. The shader projects the froxel's point into the chosen cascade's map and reads the nearest stored depth. A point is lit when its depth is at most the bias of 0.002 past the stored depth, counted toward the sun with the sign that the host sends. Otherwise the point is shadowed. A shadowed point has a visibility of 0, and a lit point has a visibility of 1. The visibility cuts the sun term only, so the sun's in-scattered light falls off in the shadowed air.

The shadow is on only when `volumetric_light_shadow` is `1`, the game's Shadows setting is on, the light is on, the capture of the frame passes and bank 5 is read. The shadow also needs the sun medium on, that is a sun scale above 0. With a sun scale of 0, the shadow stays on only in the Sun shadow debug view. Without a shadow, the visibility is 1 in every froxel, and the sun light is not cut. The same happens to a cascade that has no map in the frame, or a map that does not match the size or the format of the captured map. A frame where a shadow map comes with two transforms, or where a third map comes, has no shadow for that frame.

### The light haze

The light haze is a constant medium that the inject pass adds to every froxel. It has an extinction that removes the fraction set by `volumetric_light_haze` of the sun light over 100 m. The extinction is `-ln(1 - haze) / 100`, with the setting clamped to 0.5 at most. The haze adds its extinction to the fog's extinction, so it also darkens the scene a little. The haze scatters the sun light too, and the shadow cuts that light in the same way as the fog. The haze is 0 while the sun medium is off, that is when the light is off or the sun scale is 0. The setting description says that the haze lets the sun shafts show near the camera.

### The shaft medium

The shaft medium is a second medium that scatters only the sun light. Its density is the setting `volumetric_light_shaft_density`, clamped to 0.03 at most. Its default is 0, so the shaft medium is off by default. It is also 0 while the sun medium is off, that is when the light is off or the sun scale is 0. Its colour is the sun colour tinted by `volumetric_light_shaft_saturation`. Its light has a shadow floor of 0.1. In full shadow, the shaft light is 10 percent of the light that the sun would give, and the shadow cuts the rest. The shaft medium also takes its own density out of the light that passes through it, because it scatters and so attenuates too. The commit message gives the reason for the medium. It gives the sun shafts more contrast.

### The radial sun shafts

The radial sun shafts are a screen-space pass. The pass reads the depth of the lit scene and the position of the sun on the screen. The pass runs after the apply, in the same command buffer. It does not run when `volumetric_light_shafts` is 0, when the light is off, when `volumetric_light_shaft_strength` is 0, when the sun scale is 0, when the sun is outside the fade range, or when no sky capture of the current frame or the previous frame is held. A failed step of the pass turns the shafts off for the run.

The compute pass (`shaders/vfog_shaft.comp`) works on a half-resolution image. Each texel takes 40 samples on the line from the texel to the sun's position on the screen. Only a sky sample counts. Geometry is not a source of light, and it only blocks the sky. Each sample weighs 0.96 times the sample before it, counted from the sun end. The sum is then multiplied by the inverse of the weight sum, so a change of the sample count does not change the brightness.

The sum is multiplied by a stylized ray pattern around the ray centre. The pattern has two octaves of value noise over the angle. The first octave has 28 cells around the circle, and the second has 56 cells at half the weight. The darkest ray keeps 0.10 of the brightest one. The rays fade with the distance from the ray centre, and the fade reaches zero at 0.8 screen heights. The distance is corrected for the aspect ratio. A core fade keeps the disc itself unlit. No light falls inside 0.03 screen heights of the ray centre, and the light is full from 0.18 screen heights.

The ray centre is the sun disc of the game's sky. The sky draw's vertex program places the disc from its vertex bank 3 at offset 0x4E0. That offset holds a world direction that points from the sun, and it follows the time of day. The host reads it at the sky draw, and a vertex bank 3 shorter than 0x4EC bytes gives no capture. The shader uses the sun's screen position of that direction, and it does not use the sun direction of the lit draws (bank 3 element 73, at offset 0x490). The commit message says that the lit draws' sun direction keeps a fixed elevation and does not match the disc at morning and evening. The ray centre is not clamped to the screen, so the rays stay centred on a sun past the edge of the screen. The sky draw can come after the shaft pass in a frame, so a capture of the previous frame is also accepted.

The shafts fade out when the sun is behind the camera, over a margin of 0.15, and when the sun is past the screen edge, over a margin of 0.6 in normalised device coordinates.

The composite (`shaders/vfog_shaft_apply.frag`) adds the shafts to the lit scene. The added value is the tint times `m * (1 - exp(-x / m))`, where `m` is 0.4 and `x` is the shaft value times the strength, the fade and the sun scale. This soft limit has a slope of 1 at 0, and it never gives more than 0.4. The commit message gives the reason. The limit keeps the HDR add before the game's tone map from washing the sky to white. The composite uses the blend of the apply: the source factor is ONE and the destination factor is SRC_ALPHA.

### The light debug views

The setting `volumetric_light_debug_view` has four values.

- Value 1, Sun only, shows the sun light over black. The fog colour is removed, and the fog is drawn as Fog only.
- Value 2, Sun shadow, shows the visibility of each froxel in red and the two-lobe phase in green. It does not mix in the history.
- Value 3, Shafts, shows the screen-space sun shafts over black.

Sun only and Sun shadow replace the fog debug view while they are on. The Shafts view needs `volumetric_light` on.

## The tests

The host test `engine/tests/vfog_math.c` covers the rules of `engine/src/nx/gpu/vk/vfog_math.h` that the shaders copy. The stage 1 rules include the bank sizes, the alpha mute, the fog factor, the slices, the noise, the integration, the jitter, the reprojection, the history and the tint. The stage 2 rules include the program hashes of the sky and the two shadow programs, the bank 5 size, the cascade index, the cascade projection and its depth sign, the shadow visibility, the sun scale, the sun medium, the light voxel, the haze, the two-lobe phase, the shaft medium, the history drop, the light debug view and the half-precision clamp of the integrate pass. Twenty-one of the tests are new in stage 2, and the rest are from stage 1.

The new host test `engine/tests/vfog_shaft_math.c` covers the rules of `engine/src/nx/gpu/vk/vfog_shaft_math.h`. These rules include the direction to the sun, its screen position, the two fades, the source mask, the ray pattern, the core fade, the soft add, the weight sum and the run gate of the passes. The host test `engine/tests/imgui_settings.c` also checks the settings rows of stage 2.

The shaders and the GPU passes have no host test. The check of stages 1 and 2 in a game run is the work of the user.

## Limits and open points

- The capture takes the first lit draw of each frame. Two area states that use two different lit programs can alternate, so the captured constants can change from frame to frame. The probe line of the capture shows such a change.
- The game's point lights, which are the lamps, are not captured, so they add no light to the fog. Stage 2 does not capture them either.
- The settings of the pass are read more than once for one draw. A change of a setting in the middle of a frame can skip the apply for that frame. This is a known optional item of the code review of the branch.
- Forward-drawn transparent objects, the water and the effects draw after the lit draw, so they keep the game's fog.
- The ambient occlusion fade reads the game's bank 3 from the channel, and it does not read the host copy that holds the muted alpha. The AO fade therefore follows the game's fog factor, not the new fog. The AO fade is described in [the fog fade](ambient-occlusion.md#the-fog-fade). Whether this is the wanted result, and whether it shows in a run, is not checked.
- The fog uses bank 4 element 19 as its reference point, as the game does. It is not proven that this point is the camera position. The same open point holds for the AO pass.
- The ray centre of the shafts follows the sky disc. Its behaviour at night and with the moon is not checked yet.
- The look of the sun light and the shafts is stylized. It is painterly, soft and coloured, and it is not realistic.

## Current state

- The pass is on only when `volumetric_fog` is `1`. The default is `0`, which is off.
- The default density of `1.35` gives more fog than the game's own fog.
- The sun light is on only when `volumetric_light` is `1`. Its default is `0`, which is off. The shafts setting defaults to `1`, but the shafts need the light on, so with the default settings there are no shafts.
- In user runs of the branch, the fog on and off, the density and the height sliders, the camera pans and a camera cut, the colour rows and the Fog only view were checked. The runs were made in a field scene, Obsidian Fieldlands.
- The commit that adds the sun light records a run in Obsidian Fieldlands without a crash. It also records that the Sun only view was brighter toward the sun than away from it.
- The commit that draws the shafts records user runs from morning to evening, which confirmed the ray centre on the sun disc and the look.
- Gemini 4 Neon reviewed the sun light patches and found the infinity case of the gate. The host tests cover NaN and infinity for the gate.
- The commit that draws the shafts records `ctest` at 311 of 311 passed.

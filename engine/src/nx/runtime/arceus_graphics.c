/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The disabled rows' lines of arceus_graphics.h: one program-wide counter for each line. */
#include "nx/runtime/arceus_graphics.h"

void arceus_graphics_note_disabled(int upscaler, int quality, int render_resolution) {
    if (upscaler == ARCEUS_UPSCALER_DLSS)
        LOG_LIMIT(1, "arceus-graphics: Upscaler %d (DLSS) is not available; it counts as Off\n", upscaler);
    if (quality == ARCEUS_UPSCALING_QUALITY_ULTRA_PERFORMANCE)
        LOG_LIMIT(1, "arceus-graphics: Upscaling quality %d (Ultra Performance) is not available; it counts as "
                     "Native\n", quality);
    if (arceus_graphics_upscaler_active(upscaler) && !getenv("SNX_ARCEUS_SCENE_SCALE") &&
        arceus_graphics_quality_scale(quality) != NULL && !arceus_graphics_quality_usable(quality, render_resolution))
        LOG_LIMIT(1, "arceus-graphics: Upscaling quality %d (%s) is not a scale the upscaler can take at %s; it "
                     "counts as Native\n",
                     quality, arceus_graphics_quality_word(quality), vk_render_word(render_resolution));
}

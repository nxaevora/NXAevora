/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The graphics rows' switches (src/nx/runtime/arceus_graphics.h). */
#include "nx/runtime/arceus_graphics.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The second translation unit's one query (arceus_graphics_unit.c). */
void arceus_graphics_unit_query(void);

/* The log is not part of this test: the disabled rows' lines go nowhere, and their count is kept. */
static int g_log_lines;
void logf_(int lvl, const char* fmt, ...) {
    (void)lvl;
    (void)fmt;
    g_log_lines++;
}

static void flag(const char* name, const char* value) {
#ifdef _WIN32
    assert(!_putenv_s(name, value));
#else
    assert(!setenv(name, value, 1));
#endif
}
static void unset_flag(const char* name) {
#ifdef _WIN32
    assert(!_putenv_s(name, ""));
#else
    assert(!unsetenv(name));
#endif
}
/* A missing value fails the check, so a wrong NULL return cannot crash the test. */
static int equals(const char* got, const char* want) {
    return got != NULL && !strcmp(got, want);
}
static void clear_switches(void) {
    unset_flag("SNX_ARCEUS_UPSCALER");
    unset_flag("SNX_ARCEUS_SCENE_SCALE");
    unset_flag("SNX_ARCEUS_FIXED_RESOLUTION");
    unset_flag("SNX_ARCEUS_TEMPORAL_RECT");
    unset_flag("SNX_ARCEUS_TEMPORAL");
    unset_flag("SNX_ARCEUS_TEMPORAL_VECTORS");
    unset_flag("SNX_ARCEUS_TEMPORAL_REJECT");
    unset_flag("SNX_ARCEUS_TEMPORAL_CLAMP");
    unset_flag("SNX_ARCEUS_TEMPORAL_BLEND");
    unset_flag("SNX_ARCEUS_TEMPORAL_NEAREST");
}

int main(void) {
    const int saved_aa = g_settings.anti_aliasing;
    const int saved_upscaler = g_settings.upscaler;
    const int saved_quality = g_settings.upscaling_quality;
    const int saved_render = g_settings.render_resolution;
    clear_switches();

    /* One line in a run from two translation units: this unit's query and arceus_graphics_unit.c's share the
       DLSS line's counter, so the run writes it once. */
    {
        g_settings.upscaler = ARCEUS_UPSCALER_DLSS;
        g_settings.upscaling_quality = ARCEUS_UPSCALING_QUALITY_NATIVE;
        g_settings.anti_aliasing = ARCEUS_ANTI_ALIASING_OFF;
        const int shared_before = g_log_lines;
        arceus_graphics("SNX_ARCEUS_UPSCALER");
        arceus_graphics_unit_query();
        assert(g_log_lines == shared_before + 1);
    }

    /* The quality rule: each render resolution with each value. Since #188 a viewport need not be whole, so Quality
       and Balanced work at 720p and 1440p too. Ultra Performance has no scale. */
    {
        static const int expected[4][5] = {
            {1, 1, 1, 1, 0}, /* 720p */
            {1, 1, 1, 1, 0}, /* 1080p */
            {1, 1, 1, 1, 0}, /* 1440p */
            {1, 1, 1, 1, 0}, /* 2160p */
        };
        for (int render = 0; render < 4; ++render)
            for (int quality = 0; quality < 5; ++quality)
                assert(arceus_graphics_quality_usable(quality, render) == expected[render][quality]);
    }

    /* The Upscaler row's names: Off and the unavailable DLSS have none */
    assert(arceus_graphics_upscaler(ARCEUS_UPSCALER_OFF) == NULL);
    assert(arceus_graphics_upscaler(ARCEUS_UPSCALER_DLSS) == NULL);
    assert(equals(arceus_graphics_upscaler(ARCEUS_UPSCALER_FSR), "fsr"));
    assert(equals(arceus_graphics_upscaler(ARCEUS_UPSCALER_XESS), "xess"));
    assert(equals(arceus_graphics_upscaler(ARCEUS_UPSCALER_SPATIAL), "spatial"));
    assert(arceus_graphics_upscaler(5) == NULL);

    /* The Upscaling quality row's scale: Native and the unavailable Ultra Performance have none */
    assert(arceus_graphics_scene_scale(ARCEUS_UPSCALING_QUALITY_NATIVE) == NULL);
    assert(equals(arceus_graphics_scene_scale(ARCEUS_UPSCALING_QUALITY_QUALITY), "2/3"));
    assert(equals(arceus_graphics_scene_scale(ARCEUS_UPSCALING_QUALITY_BALANCED), "3/5"));
    assert(equals(arceus_graphics_scene_scale(ARCEUS_UPSCALING_QUALITY_PERFORMANCE), "1/2"));
    assert(arceus_graphics_scene_scale(ARCEUS_UPSCALING_QUALITY_ULTRA_PERFORMANCE) == NULL);

    /* The TAA set with no active upscaler, and with one: REJECT alone is left out */
    assert(equals(arceus_graphics_taa("SNX_ARCEUS_TEMPORAL", 0), "taa"));
    assert(equals(arceus_graphics_taa("SNX_ARCEUS_TEMPORAL_VECTORS", 0), "object"));
    assert(equals(arceus_graphics_taa("SNX_ARCEUS_TEMPORAL_REJECT", 0), "1"));
    assert(equals(arceus_graphics_taa("SNX_ARCEUS_TEMPORAL_CLAMP", 0), "variance"));
    assert(equals(arceus_graphics_taa("SNX_ARCEUS_TEMPORAL_BLEND", 0), "adaptive"));
    assert(equals(arceus_graphics_taa("SNX_ARCEUS_TEMPORAL_NEAREST", 0), "1"));
    assert(equals(arceus_graphics_taa("SNX_ARCEUS_TEMPORAL", 1), "taa"));
    assert(equals(arceus_graphics_taa("SNX_ARCEUS_TEMPORAL_VECTORS", 1), "object"));
    assert(arceus_graphics_taa("SNX_ARCEUS_TEMPORAL_REJECT", 1) == NULL);
    assert(equals(arceus_graphics_taa("SNX_ARCEUS_TEMPORAL_CLAMP", 1), "variance"));
    assert(equals(arceus_graphics_taa("SNX_ARCEUS_TEMPORAL_BLEND", 1), "adaptive"));
    assert(equals(arceus_graphics_taa("SNX_ARCEUS_TEMPORAL_NEAREST", 1), "1"));
    assert(arceus_graphics_taa("SNX_ARCEUS_TEMPORAL_HISTORY", 0) == NULL);
    assert(arceus_graphics_taa("SNX_ARCEUS_TEMPORAL_HISTORY", 1) == NULL);
    assert(arceus_graphics_taa(NULL, 0) == NULL);
    assert(arceus_graphics_taa(NULL, 1) == NULL);

    /* FSR with Anti-aliasing Off: TAA is on, and REJECT has no value */
    g_settings.anti_aliasing = ARCEUS_ANTI_ALIASING_OFF;
    g_settings.upscaler = ARCEUS_UPSCALER_FSR;
    g_settings.upscaling_quality = ARCEUS_UPSCALING_QUALITY_NATIVE;
    assert(equals(arceus_graphics("SNX_ARCEUS_UPSCALER"), "fsr"));
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL"), "taa"));
    assert(arceus_graphics("SNX_ARCEUS_TEMPORAL_REJECT") == NULL);
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL_VECTORS"), "object"));
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL_CLAMP"), "variance"));
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL_BLEND"), "adaptive"));
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL_NEAREST"), "1"));

    /* An upscaler turns TAA on with FXAA or SMAA too */
    g_settings.anti_aliasing = ARCEUS_ANTI_ALIASING_FXAA;
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL"), "taa"));
    g_settings.anti_aliasing = ARCEUS_ANTI_ALIASING_SMAA;
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL"), "taa"));

    /* Off with TAA: REJECT is 1 and the upscaler has no value */
    g_settings.upscaler = ARCEUS_UPSCALER_OFF;
    g_settings.anti_aliasing = ARCEUS_ANTI_ALIASING_TAA;
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL_REJECT"), "1"));
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL"), "taa"));
    assert(arceus_graphics("SNX_ARCEUS_UPSCALER") == NULL);

    /* Without an upscaler, FXAA and SMAA have no temporal mode */
    g_settings.anti_aliasing = ARCEUS_ANTI_ALIASING_FXAA;
    assert(arceus_graphics("SNX_ARCEUS_TEMPORAL") == NULL);
    g_settings.anti_aliasing = ARCEUS_ANTI_ALIASING_SMAA;
    assert(arceus_graphics("SNX_ARCEUS_TEMPORAL") == NULL);

    /* Off: no scene scale and no fixed resolution value from the rows */
    g_settings.upscaler = ARCEUS_UPSCALER_OFF;
    g_settings.upscaling_quality = ARCEUS_UPSCALING_QUALITY_QUALITY;
    assert(arceus_graphics("SNX_ARCEUS_SCENE_SCALE") == NULL);
    assert(arceus_graphics("SNX_ARCEUS_FIXED_RESOLUTION") == NULL);

    /* FSR with Quality: fsr, 2/3 and the fixed resolution 1; Balanced and Performance too */
    g_settings.anti_aliasing = ARCEUS_ANTI_ALIASING_OFF;
    g_settings.upscaler = ARCEUS_UPSCALER_FSR;
    g_settings.upscaling_quality = ARCEUS_UPSCALING_QUALITY_QUALITY;
    assert(equals(arceus_graphics("SNX_ARCEUS_UPSCALER"), "fsr"));
    assert(equals(arceus_graphics("SNX_ARCEUS_SCENE_SCALE"), "2/3"));
    assert(equals(arceus_graphics("SNX_ARCEUS_FIXED_RESOLUTION"), "1"));

    /* #191: the row lookup gives the row's own values for each kind, and no value for an unknown name */
    assert(equals(arceus_graphics_row("SNX_ARCEUS_UPSCALER"), "fsr"));
    assert(equals(arceus_graphics_row("SNX_ARCEUS_SCENE_SCALE"), "2/3"));
    assert(equals(arceus_graphics_row("SNX_ARCEUS_FIXED_RESOLUTION"), "1"));
    assert(equals(arceus_graphics_row("SNX_ARCEUS_TEMPORAL"), "taa"));
    assert(arceus_graphics_row("SNX_ARCEUS_TEMPORAL_HISTORY") == NULL);
    assert(arceus_graphics_row(NULL) == NULL);

    /* #191: the override check gives 1 for a missing row or a different value, and 0 for an equal value or none */
    assert(arceus_graphics_overrides("fsr", NULL) == 1);
    assert(arceus_graphics_overrides("fsr", "fsr") == 0);
    assert(arceus_graphics_overrides("taa", "fsr") == 1);
    assert(arceus_graphics_overrides(NULL, "fsr") == 0);
    assert(arceus_graphics_overrides(NULL, NULL) == 0);
    g_settings.upscaling_quality = ARCEUS_UPSCALING_QUALITY_BALANCED;
    assert(equals(arceus_graphics("SNX_ARCEUS_SCENE_SCALE"), "3/5"));
    assert(equals(arceus_graphics("SNX_ARCEUS_FIXED_RESOLUTION"), "1"));
    g_settings.upscaling_quality = ARCEUS_UPSCALING_QUALITY_PERFORMANCE;
    assert(equals(arceus_graphics("SNX_ARCEUS_SCENE_SCALE"), "1/2"));
    assert(equals(arceus_graphics("SNX_ARCEUS_FIXED_RESOLUTION"), "1"));

    /* FSR with Native: no scene scale and no fixed resolution */
    g_settings.upscaling_quality = ARCEUS_UPSCALING_QUALITY_NATIVE;
    assert(equals(arceus_graphics("SNX_ARCEUS_UPSCALER"), "fsr"));
    assert(arceus_graphics("SNX_ARCEUS_SCENE_SCALE") == NULL);
    assert(arceus_graphics("SNX_ARCEUS_FIXED_RESOLUTION") == NULL);

    /* Since #188 a viewport need not be whole, so at 1440p Quality is a scale the upscaler takes: 2/3 with the fixed
       resolution, and no line. The other switches of an active upscaler stay, and Off writes no line. */
    g_settings.render_resolution = 2; /* 1440p */
    g_settings.upscaler = ARCEUS_UPSCALER_OFF;
    g_settings.upscaling_quality = ARCEUS_UPSCALING_QUALITY_QUALITY;
    g_settings.anti_aliasing = ARCEUS_ANTI_ALIASING_OFF;
    const int lines_before = g_log_lines;
    assert(arceus_graphics("SNX_ARCEUS_SCENE_SCALE") == NULL);
    assert(arceus_graphics("SNX_ARCEUS_FIXED_RESOLUTION") == NULL);
    assert(g_log_lines == lines_before); /* Off: the value has no effect, no line */
    g_settings.upscaler = ARCEUS_UPSCALER_FSR;
    flag("SNX_ARCEUS_SCENE_SCALE", "0.75");
    arceus_graphics("SNX_ARCEUS_TEMPORAL");
    assert(g_log_lines == lines_before); /* the environment's scale applies: no line */
    unset_flag("SNX_ARCEUS_SCENE_SCALE");
    assert(equals(arceus_graphics("SNX_ARCEUS_SCENE_SCALE"), "2/3"));
    assert(equals(arceus_graphics("SNX_ARCEUS_FIXED_RESOLUTION"), "1"));
    assert(g_log_lines == lines_before); /* taken: no line */
    assert(equals(arceus_graphics("SNX_ARCEUS_UPSCALER"), "fsr"));
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL"), "taa"));
    assert(arceus_graphics("SNX_ARCEUS_TEMPORAL_REJECT") == NULL);
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL_VECTORS"), "object"));

    /* Performance works at 1440p; at 1080p the saved Quality works again, and the setting was not rewritten */
    g_settings.upscaling_quality = ARCEUS_UPSCALING_QUALITY_PERFORMANCE;
    assert(equals(arceus_graphics("SNX_ARCEUS_SCENE_SCALE"), "1/2"));
    assert(equals(arceus_graphics("SNX_ARCEUS_FIXED_RESOLUTION"), "1"));
    g_settings.upscaling_quality = ARCEUS_UPSCALING_QUALITY_QUALITY;
    g_settings.render_resolution = 1; /* 1080p */
    assert(equals(arceus_graphics("SNX_ARCEUS_SCENE_SCALE"), "2/3"));
    assert(equals(arceus_graphics("SNX_ARCEUS_FIXED_RESOLUTION"), "1"));

    /* The environment wins over a value that the rule would refuse at 1440p, and the first override writes one line */
    g_settings.render_resolution = 2;
    flag("SNX_ARCEUS_SCENE_SCALE", "0.75");
    assert(equals(arceus_graphics("SNX_ARCEUS_SCENE_SCALE"), "0.75"));
    assert(g_log_lines == lines_before + 1);
    unset_flag("SNX_ARCEUS_SCENE_SCALE");
    g_settings.render_resolution = 1;

    /* XeSS and Spatial are active too */
    g_settings.upscaler = ARCEUS_UPSCALER_XESS;
    assert(equals(arceus_graphics("SNX_ARCEUS_UPSCALER"), "xess"));
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL"), "taa"));
    g_settings.upscaler = ARCEUS_UPSCALER_SPATIAL;
    assert(equals(arceus_graphics("SNX_ARCEUS_UPSCALER"), "spatial"));
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL"), "taa"));

    /* Only the Spatial upscaler gives the rectangle its start needs */
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL_RECT"), "1"));
    g_settings.upscaler = ARCEUS_UPSCALER_FSR;
    assert(arceus_graphics("SNX_ARCEUS_TEMPORAL_RECT") == NULL);
    g_settings.upscaler = ARCEUS_UPSCALER_XESS;
    assert(arceus_graphics("SNX_ARCEUS_TEMPORAL_RECT") == NULL);
    g_settings.upscaler = ARCEUS_UPSCALER_OFF;
    assert(arceus_graphics("SNX_ARCEUS_TEMPORAL_RECT") == NULL);
    g_settings.upscaler = ARCEUS_UPSCALER_DLSS;
    assert(arceus_graphics("SNX_ARCEUS_TEMPORAL_RECT") == NULL);

    /* A disabled INI value counts as Off or Native, and its row and value go to the log */
    g_settings.upscaler = ARCEUS_UPSCALER_DLSS;
    g_settings.upscaling_quality = ARCEUS_UPSCALING_QUALITY_ULTRA_PERFORMANCE;
    g_settings.anti_aliasing = ARCEUS_ANTI_ALIASING_OFF;
    assert(arceus_graphics("SNX_ARCEUS_UPSCALER") == NULL);
    assert(arceus_graphics("SNX_ARCEUS_TEMPORAL") == NULL);
    assert(arceus_graphics("SNX_ARCEUS_SCENE_SCALE") == NULL);
    assert(arceus_graphics("SNX_ARCEUS_FIXED_RESOLUTION") == NULL);
    assert(g_log_lines > 0);
    g_settings.upscaler = ARCEUS_UPSCALER_FSR;
    assert(arceus_graphics("SNX_ARCEUS_SCENE_SCALE") == NULL);
    assert(arceus_graphics("SNX_ARCEUS_FIXED_RESOLUTION") == NULL);

    /* The environment wins for each switch */
    g_settings.upscaler = ARCEUS_UPSCALER_FSR;
    g_settings.upscaling_quality = ARCEUS_UPSCALING_QUALITY_QUALITY;
    flag("SNX_ARCEUS_UPSCALER", "off");
    assert(equals(arceus_graphics("SNX_ARCEUS_UPSCALER"), "off"));
    unset_flag("SNX_ARCEUS_UPSCALER");
    flag("SNX_ARCEUS_SCENE_SCALE", "0.75");
    assert(equals(arceus_graphics("SNX_ARCEUS_SCENE_SCALE"), "0.75"));
    unset_flag("SNX_ARCEUS_SCENE_SCALE");
    flag("SNX_ARCEUS_FIXED_RESOLUTION", "0");
    assert(equals(arceus_graphics("SNX_ARCEUS_FIXED_RESOLUTION"), "0"));
    unset_flag("SNX_ARCEUS_FIXED_RESOLUTION");
    g_settings.upscaler = ARCEUS_UPSCALER_SPATIAL;
    flag("SNX_ARCEUS_TEMPORAL_RECT", "0");
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL_RECT"), "0"));
    unset_flag("SNX_ARCEUS_TEMPORAL_RECT");
    g_settings.upscaler = ARCEUS_UPSCALER_FSR;
    flag("SNX_ARCEUS_TEMPORAL_REJECT", "1");
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL_REJECT"), "1"));
    unset_flag("SNX_ARCEUS_TEMPORAL_REJECT");
    flag("SNX_ARCEUS_TEMPORAL", "off");
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL"), "off"));
    unset_flag("SNX_ARCEUS_TEMPORAL");
    flag("SNX_ARCEUS_TEMPORAL_CLAMP", "minmax");
    assert(equals(arceus_graphics("SNX_ARCEUS_TEMPORAL_CLAMP"), "minmax"));
    unset_flag("SNX_ARCEUS_TEMPORAL_CLAMP");

    g_settings.anti_aliasing = saved_aa;
    g_settings.upscaler = saved_upscaler;
    g_settings.upscaling_quality = saved_quality;
    g_settings.render_resolution = saved_render;
    clear_switches();
    puts("arceus_graphics: all checks passed");
    return 0;
}

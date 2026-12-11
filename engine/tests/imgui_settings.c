/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The engine menu's view of the .ini's tables (gpu/vk/imgui_settings.c), on small tables of its own: which rows show,
   the choice lists (the render resolution, the anisotropic filtering, the FPS limit), the text rows (a choice of words, a
   number of megabytes), and the saved value that a startup setting shows after a change. */
#include "nx/gpu/vk/imgui_settings.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nx/gpu/vk/scale.h"
#include "nx/runtime/ini.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/backend.h"

/* ---- the runtime the view reads, replaced by what each case needs ---- */
int g_opt_fps;
static const char* g_locked_key;
static const char* g_saved_key;
static const char* g_saved_value;
static int g_scale_limit_x100 = 400; /* vk_scale_fits: the most scale (times 100) that fits */

int options_overridden(const char* key) { return g_locked_key && !strcmp(key, g_locked_key); }
int options_restart_value(const char* key, char* out, size_t n) {
    if (!g_saved_key || strcmp(key, g_saved_key)) return 0;
    snprintf(out, n, "%s", g_saved_value);
    return 1;
}
int vk_scale_fits(float scale) { return scale * 100.0f <= (float)g_scale_limit_x100 + 0.5f; }
void backend_setting_request(const char* key, const char* value) { (void)key, (void)value; }
void backend_keybind_view(BackendKeybind v[BACKEND_KEYBIND_COUNT]) { (void)v; }
void backend_keybind_request(const char* button, const char* key) { (void)button, (void)key; }
void backend_key_capture(int on) { (void)on; }
int backend_key_captured(char* name, size_t n) { return (void)name, (void)n, 0; }
void backend_padmap_view(BackendPadMap* v) { (void)v; }
void backend_padmap_request(int control, int bit) { (void)control, (void)bit; }

/* ---- the tables ---- */
static int g_showcase, g_fullscreen = 1, g_language, g_vsync = 1, g_aniso, g_resolution = 1;
static float g_grade_saturation = 1.0f, g_grade_contrast = 1.0f, g_grade_brightness = 1.0f, g_grade_temperature;
static float g_ao_strength = 0.40f, g_foliage_light_strength = 0.80f;
static int g_foliage_light;
static int g_volumetric_fog, g_volumetric_fog_debug_view;
static float g_volumetric_fog_density = 1.35f, g_volumetric_fog_height_falloff = 0.0f;
static float g_volumetric_fog_saturation = 1.0f, g_volumetric_fog_temperature = 0.0f;
static float g_volumetric_fog_brightness = 1.0f, g_volumetric_light_strength = 1.0f;
static int g_volumetric_light, g_volumetric_light_debug_view, g_volumetric_light_shadow = 1;
static float g_volumetric_light_anisotropy = 0.6f;
static float g_volumetric_light_haze = 0.1f;
static float g_volumetric_light_shaft_density = 0.0f;
static float g_volumetric_light_shaft_saturation = 1.0f;
static int g_volumetric_light_shafts = 1;
static float g_volumetric_light_shaft_strength = 1.0f;
static char g_fps_text[16] = "game", g_heap_text[32] = "512", g_jit_text[2] = "2";
static char g_renderdoc_text[80] = "";
static int g_shadows = 1, g_scaling_filter, g_anti_aliasing;

#define NO_SET NULL
static const IniOpt DISPLAY[] = {
    {"showcase", "0", "hidden", INI_INT, 0, &g_showcase, 0, 1, NULL, "Showcase", "Off|On", 0, 0, 0, NULL},
    {"fullscreen", "1", "shown", INI_INT, 0, &g_fullscreen, 0, 1, NULL, "Fullscreen", "Off|On", 0, 0, 0, NULL},
    {"language", "1", "the game's own", INI_INT, INI_IN_GAME, &g_language, 0, 17, NULL, "Language", NULL, 0, 0, 0, NULL},
    {"gamepad_p1_device", "", "a player's", INI_INT, 0, &g_language, 0, 1, NULL, "Device", NULL, 0, 0, 0, NULL},
    {"stats", "0", "hidden", INI_INT, 0, &g_showcase, 0, 1, NULL, "Stats", "Off|On", 0, 0, 0, NULL},
    {"stats_corner", "tl", "hidden", INI_TEXT, 0, g_jit_text, 0, 0, NULL, "Stats corner", "tl=Top left|tr=Top right", 0,
     0, sizeof g_jit_text, NULL},
    {NULL, NULL, NULL, 0, 0, NULL, 0, 0, NULL, NULL, NULL, 0, 0, 0, NULL}};
static const IniOpt DEBUG[] = {
    {"log", "1", "the log", INI_INT, 0, &g_language, 0, 2, NULL, "Log level", NULL, 0, 0, 0, NULL},
    {"imgui", "1", "the windows", INI_INT, 0, &g_fullscreen, 0, 1, NULL, "Imgui", "Off|On", 0, 0, 0, NULL},
    {"legacy_menu", "0", "the old menu", INI_INT, 0, &g_fullscreen, 0, 1, NULL, "Legacy menu", "Off|On", 0, 0, 0, NULL},
    {"renderdoc", "", "the captures", INI_TEXT, INI_STARTUP, g_renderdoc_text, 0, 0, NULL, "RenderDoc captures",
     NULL, 0, 0, sizeof g_renderdoc_text, NULL},
    {NULL, NULL, NULL, 0, 0, NULL, 0, 0, NULL, NULL, NULL, 0, 0, 0, NULL}};
static const IniOpt GRAPHICS[] = {
    {"render_resolution", "1", "the size", INI_INT, INI_STARTUP, &g_resolution, 0, 3, NULL, "Render resolution",
     "720p|1080p|1440p|2160p", 0, 0, 0, "Image"},
    {"shadows", "1", "the shadow maps", INI_INT, 0, &g_shadows, 0, 1, NULL, "Shadows", "Off|On", 0, 0, 0, "Image"},
    {"anisotropy", "0", "filtering", INI_INT, INI_STARTUP, &g_aniso, 0, 16, NULL, "Anisotropic filtering", "Game's|#x", 0, 0,
     0, "Image"},
    {"scaling_filter", "0", "the filter", INI_INT, 0, &g_scaling_filter, 0, 1, NULL, "Scaling filter", "Bilinear|Bicubic", 0,
     0, 0, "Image"},
    {"anti_aliasing", "0", "the anti-aliasing", INI_INT, INI_STARTUP, &g_anti_aliasing, 0, 3, NULL, "Anti-aliasing",
     "Off|FXAA|SMAA|TAA", 0, 0, 0, "Anti-aliasing and upscaling"},
    {"vsync", "1", "sync", INI_INT, 0, &g_vsync, 0, 2, NULL, "VSync", "Off|On (FIFO)|On (Mailbox)", 0, 0, 0,
     "Presentation and video"},
    {NULL, NULL, NULL, 0, 0, NULL, 0, 0, NULL, NULL, NULL, 0, 0, 0, NULL}};
static const IniOpt VISUALS[] = {
    {"grade_saturation", "1", "the colours", INI_FLOAT, 0, &g_grade_saturation, 0.0, 2.0, NULL, "Saturation", NULL, 0, 0, 0,
     "Colour grading"},
    {"grade_contrast", "1", "the contrast", INI_FLOAT, 0, &g_grade_contrast, 0.5, 1.5, NULL, "Contrast", NULL, 0, 0, 0,
     "Colour grading"},
    {"grade_brightness", "1", "the brightness", INI_FLOAT, 0, &g_grade_brightness, 0.5, 2.0, NULL, "Brightness", NULL, 0, 0,
     0, "Colour grading"},
    {"grade_temperature", "0", "the colour balance", INI_FLOAT, 0, &g_grade_temperature, -1.0, 1.0, NULL, "Color temperature",
     NULL, 0, 0, 0, "Colour grading"},
    {"ao_strength", "0.40", "the AO strength", INI_FLOAT, 0, &g_ao_strength, 0.0, 1.0, NULL, "AO strength", NULL, 0, 0, 0,
     "Ambient occlusion"},
    {"foliage_light", "0", "the foliage light", INI_INT, 0, &g_foliage_light, 0, 1, NULL, "Foliage light", "Off|On", 0, 0, 0,
     "Subsurface scattering"},
    {"foliage_light_strength", "0.80", "the back light strength", INI_FLOAT, 0, &g_foliage_light_strength, 0.0, 2.0, NULL,
     "Foliage light strength", NULL, 0, 0, 0, "Subsurface scattering"},
    {"volumetric_fog", "0", "the volumetric fog", INI_INT, 0, &g_volumetric_fog, 0, 1, NULL, "Volumetric fog", "Off|On",
     0, 0, 0, "Volumetric fog"},
    {"volumetric_fog_debug_view", "0", "the fog debug view", INI_INT, 0, &g_volumetric_fog_debug_view, 0, 4, NULL,
     "Volumetric fog debug view", "Off|Replica|Flat colour|Density|Fog only", 0, 0, 0, "Volumetric fog"},
    {"volumetric_fog_density", "1.35", "the fog density", INI_FLOAT, 0, &g_volumetric_fog_density, 0.0, 2.0, NULL,
     "Volumetric fog density", NULL, 0, 0, 0, "Volumetric fog"},
    {"volumetric_fog_height_falloff", "0", "the fog height falloff", INI_FLOAT, 0, &g_volumetric_fog_height_falloff,
     0.0, 1.0, NULL, "Volumetric fog height falloff", NULL, 0, 0, 0, "Volumetric fog"},
    {"volumetric_fog_saturation", "1", "the fog saturation", INI_FLOAT, 0, &g_volumetric_fog_saturation, 0.0, 2.0, NULL,
     "Volumetric fog saturation", NULL, 0, 0, 0, "Volumetric fog"},
    {"volumetric_fog_temperature", "0", "the fog colour balance", INI_FLOAT, 0, &g_volumetric_fog_temperature, -1.0,
     1.0, NULL, "Volumetric fog color temperature", NULL, 0, 0, 0, "Volumetric fog"},
    {"volumetric_fog_brightness", "1", "the fog brightness", INI_FLOAT, 0, &g_volumetric_fog_brightness, 0.5, 2.0,
     NULL, "Volumetric fog brightness", NULL, 0, 0, 0, "Volumetric fog"},
    {"volumetric_light_strength", "1",
     "How strongly the sun lights the fog: 0 no light, 1 the sun as the game gives it, 2 twice as strong. It needs "
     "Volumetric light on.",
     INI_FLOAT, 0, &g_volumetric_light_strength, 0.0, 2.0, NULL, "Volumetric light strength", NULL, 0, 0, 0,
     "Volumetric fog"},
    {"volumetric_light_haze", "0.1",
     "The haze lets the sun shafts show near the camera. It also hazes the scene a little. 0 turns it off. It needs "
     "Volumetric light on.",
     INI_FLOAT, 0, &g_volumetric_light_haze, 0.0, 0.5, NULL, "Volumetric light haze", NULL, 0, 0, 0,
     "Volumetric fog"},
    {"volumetric_light_shaft_density", "0",
     "The shaft medium scatters the sun light and shows the shafts. 0 turns it off. It needs Volumetric light on.",
     INI_FLOAT, 0, &g_volumetric_light_shaft_density, 0.0, 0.03, NULL, "Volumetric light shaft density", NULL, 0, 0, 0,
     "Volumetric fog"},
    {"volumetric_light_shaft_saturation", "1",
     "How saturated the shaft light is: 0 grey, 1 the sun's own colour, 2 twice as saturated. It needs Volumetric "
     "light on.",
     INI_FLOAT, 0, &g_volumetric_light_shaft_saturation, 0.0, 2.0, NULL, "Volumetric light shaft saturation", NULL, 0,
     0, 0, "Volumetric fog"},
    {"volumetric_light_shafts", "1", "The screen-space sun shafts over the lit scene. It needs Volumetric light on.",
     INI_INT, 0, &g_volumetric_light_shafts, 0, 1, NULL, "Volumetric light shafts", "Off|On", 0, 0, 0, "Volumetric fog"},
    {"volumetric_light_shaft_strength", "1",
     "The brightness of the screen-space sun shafts. It needs Volumetric light on.", INI_FLOAT, 0,
     &g_volumetric_light_shaft_strength, 0.0, 4.0, NULL, "Volumetric light shaft strength", NULL, 0, 0, 0,
     "Volumetric fog"},
    {"volumetric_light", "0", "the volumetric light", INI_INT, 0, &g_volumetric_light, 0, 1, NULL, "Volumetric light",
     "Off|On", 0, 0, 0, "Volumetric fog"},
    {"volumetric_light_anisotropy", "0.6", "the sun light anisotropy", INI_FLOAT, 0, &g_volumetric_light_anisotropy, 0.0,
     0.95, NULL, "Volumetric light anisotropy", NULL, 0, 0, 0, "Volumetric fog"},
    {"volumetric_light_debug_view", "0", "the light debug view", INI_INT, 0, &g_volumetric_light_debug_view, 0, 3, NULL,
     "Volumetric light debug view", "Off|Sun only|Sun shadow|Shafts", 0, 0, 0, "Volumetric fog"},
    {"volumetric_light_shadow", "1",
     "The game's sun shadows cut the fog light into shafts. Needs Volumetric light on and the game's Shadows setting on.",
     INI_INT, 0, &g_volumetric_light_shadow, 0, 1, NULL, "Volumetric light shadow", "Off|On", 0, 0, 0,
     "Volumetric fog"},
    {NULL, NULL, NULL, 0, 0, NULL, 0, 0, NULL, NULL, NULL, 0, 0, 0, NULL}};
static const IniOpt PERFORMANCE[] = {
    {"fps_limit", "game", "the limit", INI_TEXT, 0, g_fps_text, 0, 0, NO_SET, "FPS limit", NULL, 0, 0, sizeof g_fps_text, NULL},
    {"heap_max_mb", "0", "the heap", INI_TEXT, INI_STARTUP, g_heap_text, 0, 0, NO_SET, "Heap limit (MB)", NULL, 0, 0,
     sizeof g_heap_text, NULL},
    {"jit_opt", "2", "the optimization", INI_TEXT, INI_STARTUP, g_jit_text, 0, 0, NO_SET, "JIT optimization",
     "0=O0|1=O1|2=O2|3=O3|s=Os|z=Oz", 0, 0, sizeof g_jit_text, NULL},
    {NULL, NULL, NULL, 0, 0, NULL, 0, 0, NULL, NULL, NULL, 0, 0, 0, NULL}};

const IniSection g_ini_sections[] = {{"Mouse", 0, {NULL}, {NULL}},
                                     {"Keyboard", 0, {NULL}, {NULL}},
                                     {"Controllers", 0, {NULL}, {NULL}},
                                     {"Display", 0, {DISPLAY}, {NULL}},
                                     {"Visuals", 0, {VISUALS}, {NULL}},
                                     {"Graphics", 0, {GRAPHICS}, {NULL}},
                                     {"Performance", 0, {PERFORMANCE}, {NULL}},
                                     {"Debug", 0, {DEBUG}, {NULL}}};
const int g_ini_sections_count = sizeof g_ini_sections / sizeof *g_ini_sections;

static void check(int ok, const char* what) {
    if (ok) return;
    fprintf(stderr, "imgui_settings: FAILED: %s\n", what);
    exit(1);
}

static int page_of(const char* name) {
    for (int p = 0; p < imgui_settings_pages(); ++p)
        if (!strcmp(imgui_settings_page_name(p), name)) return p;
    return -1;
}

static int row_of(const char* page, const char* key, ImguiSettingRow* r) {
    int p = page_of(page);
    for (int i = 0; p >= 0 && imgui_settings_row(p, i, r); ++i)
        if (!strcmp(r->key, key)) return 1;
    return 0;
}

int main(void) {
    ImguiSettingRow r;
    char value[32], label[96];
    double number;

    /* the pages and the window of each */
    check(imgui_settings_pages() == 8, "eight pages");
    for (int p = 0; p < imgui_settings_pages(); ++p)
        check(imgui_settings_page_window(p) == IMGUI_WINDOW_ENGINE_MENU, "a page of the engine menu");
    check(imgui_settings_page_window(99) == -1, "a page outside the list has no window");

    /* the pages of the engine menu, in the model's order; Debug is the last */
    {
        static const char* const model_pages[] = {"Mouse",   "Keyboard",    "Controllers", "Display",
                                                  "Visuals", "Graphics",    "Performance", "Debug"};
        const int model_max = (int)(sizeof model_pages / sizeof model_pages[0]);
        int count = 0;
        for (int p = 0; p < imgui_settings_pages(); ++p) {
            check(imgui_settings_page_window(p) == IMGUI_WINDOW_ENGINE_MENU, "an engine menu page");
            check(count < model_max && !strcmp(imgui_settings_page_name(p), model_pages[count]),
                  "a page in the model's order");
            ++count;
        }
        check(count == model_max, "the page count of the engine menu");
        check(!strcmp(imgui_settings_page_name(imgui_settings_pages() - 1), "Debug"), "Debug is the last page");
    }

    /* the rows: the game's own, a player's, and the ones with a row of their own do not show */
    check(imgui_settings_rows(page_of("Display")) == 1 && row_of("Display", "fullscreen", &r), "the Display rows");
    check(!row_of("Display", "showcase", &r) && !row_of("Display", "stats", &r) &&
              !row_of("Display", "stats_corner", &r) && !row_of("Display", "language", &r) &&
              !row_of("Display", "gamepad_p1_device", &r),
          "hidden rows");
    check(!row_of("Debug", "imgui", &r) && !row_of("Debug", "legacy_menu", &r) &&
              !row_of("Debug", "imgui_test", &r) && row_of("Debug", "log", &r),
          "imgui and legacy_menu are hidden, imgui_test is gone");
    check(imgui_settings_rows(page_of("Performance")) == 3 && !imgui_settings_row(page_of("Display"), 1, &r) &&
              !imgui_settings_row(-1, 0, &r),
          "the end of a page");

    /* a row by key finds a hidden row and refuses an unknown key */
    check(imgui_settings_row_key("stats", &r) && !strcmp(r.key, "stats") && r.type == IMGUI_SETTING_INT &&
              r.has_words,
          "the by-key read of a hidden row");
    check(imgui_settings_row_key("renderdoc", &r) && r.type == IMGUI_SETTING_TEXT && !r.has_words,
          "the by-key read of a Debug row");
    check(!imgui_settings_row_key("nothing", &r) && !imgui_settings_row_key(NULL, &r) &&
              !imgui_settings_row_key("imgui_test", &r),
          "an unknown key has no row");

    /* an int with words, an int with presets */
    check(row_of("Display", "fullscreen", &r) && r.type == IMGUI_SETTING_INT && r.has_words && r.ivalue == 1 &&
              !r.presets && !(r.flags & IMGUI_SETTING_STARTUP),
          "a choice of words");
    check(row_of("Graphics", "render_resolution", &r) && r.type == IMGUI_SETTING_INT && r.has_words && r.ivalue == 1 &&
              r.presets == 0 && (r.flags & IMGUI_SETTING_STARTUP) && !(r.flags & IMGUI_SETTING_RESTART),
          "the render resolution row");
    check(row_of("Graphics", "anisotropy", &r) && r.presets == 5 && !r.has_words, "the anisotropy row: a number with presets");

    /* the Visuals rows: the four grades, and the AO and foliage rows moved from Graphics */
    check(row_of("Visuals", "grade_saturation", &r) && r.type == IMGUI_SETTING_FLOAT && r.fvalue == 1.0f,
          "the saturation row");
    check(row_of("Visuals", "grade_contrast", &r) && r.type == IMGUI_SETTING_FLOAT && r.fvalue == 1.0f,
          "the contrast row");
    check(row_of("Visuals", "grade_brightness", &r) && r.type == IMGUI_SETTING_FLOAT && r.fvalue == 1.0f,
          "the brightness row");
    check(row_of("Visuals", "grade_temperature", &r) && r.type == IMGUI_SETTING_FLOAT && r.fvalue == 0.0f,
          "the temperature row");
    check(row_of("Visuals", "ao_strength", &r) && r.type == IMGUI_SETTING_FLOAT && r.fvalue == 0.40f,
          "the moved AO strength row");
    check(row_of("Visuals", "foliage_light_strength", &r) && r.type == IMGUI_SETTING_FLOAT && r.fvalue == 0.80f,
          "the moved foliage light strength row");
    check(row_of("Visuals", "foliage_light", &r) && r.type == IMGUI_SETTING_INT, "the moved foliage light row");
    check(row_of("Visuals", "volumetric_fog", &r) && r.type == IMGUI_SETTING_INT && r.has_words && r.ivalue == 0 &&
              r.lo == 0 && r.hi == 1,
          "the volumetric fog row");
    check(row_of("Visuals", "volumetric_fog_debug_view", &r) && r.type == IMGUI_SETTING_INT && r.has_words &&
              r.ivalue == 0 && r.lo == 0 && r.hi == 4,
          "the volumetric fog debug view row");
    check(row_of("Visuals", "volumetric_fog_density", &r) && r.type == IMGUI_SETTING_FLOAT && r.fvalue == 1.35f &&
              r.lo == 0.0 && r.hi == 2.0,
          "the volumetric fog density row");
    check(row_of("Visuals", "volumetric_fog_height_falloff", &r) && r.type == IMGUI_SETTING_FLOAT &&
              r.fvalue == 0.0f && r.lo == 0.0 && r.hi == 1.0,
          "the volumetric fog height falloff row");
    check(row_of("Visuals", "volumetric_fog_saturation", &r) && r.type == IMGUI_SETTING_FLOAT && r.fvalue == 1.0f &&
              r.lo == 0.0 && r.hi == 2.0,
          "the volumetric fog saturation row");
    check(row_of("Visuals", "volumetric_fog_temperature", &r) && r.type == IMGUI_SETTING_FLOAT && r.fvalue == 0.0f &&
              r.lo == -1.0 && r.hi == 1.0,
          "the volumetric fog temperature row");
    check(row_of("Visuals", "volumetric_fog_brightness", &r) && r.type == IMGUI_SETTING_FLOAT && r.fvalue == 1.0f &&
              r.lo == 0.5 && r.hi == 2.0,
          "the volumetric fog brightness row");
    check(row_of("Visuals", "volumetric_light_strength", &r) && r.type == IMGUI_SETTING_FLOAT && r.fvalue == 1.0f &&
              r.lo == 0.0 && r.hi == 2.0,
          "the volumetric light strength row");
    check(row_of("Visuals", "volumetric_light_haze", &r) && r.type == IMGUI_SETTING_FLOAT && r.fvalue == 0.1f &&
              r.lo == 0.0 && r.hi == 0.5 && r.group != NULL && !strcmp(r.group, "Volumetric fog"),
          "the volumetric light haze row");
    check(row_of("Visuals", "volumetric_light_shaft_density", &r) && r.type == IMGUI_SETTING_FLOAT &&
              r.fvalue == 0.0f && r.lo == 0.0 && r.hi == 0.03 && r.group != NULL &&
              !strcmp(r.group, "Volumetric fog"),
          "the volumetric light shaft density row");
    check(row_of("Visuals", "volumetric_light_shaft_saturation", &r) && r.type == IMGUI_SETTING_FLOAT &&
              r.fvalue == 1.0f && r.lo == 0.0 && r.hi == 2.0 && r.group != NULL &&
              !strcmp(r.group, "Volumetric fog"),
          "the volumetric light shaft saturation row");
    check(row_of("Visuals", "volumetric_light_shaft_density", &r) &&
              !strcmp(ini_help(VISUALS, ini_find(VISUALS, "volumetric_light_shaft_density")),
                      "The shaft medium scatters the sun light and shows the shafts. 0 turns it off. It needs "
                      "Volumetric light on."),
          "the help of the shaft density row");
    check(row_of("Visuals", "volumetric_light_shaft_saturation", &r) &&
              !strcmp(ini_help(VISUALS, ini_find(VISUALS, "volumetric_light_shaft_saturation")),
                      "How saturated the shaft light is: 0 grey, 1 the sun's own colour, 2 twice as saturated. It "
                      "needs Volumetric light on."),
          "the help of the shaft saturation row");
    check(row_of("Visuals", "volumetric_light_shafts", &r) && r.type == IMGUI_SETTING_INT && r.has_words &&
              r.ivalue == 1 && r.lo == 0 && r.hi == 1 && r.group != NULL && !strcmp(r.group, "Volumetric fog"),
          "the volumetric light shafts row");
    check(row_of("Visuals", "volumetric_light_shaft_strength", &r) && r.type == IMGUI_SETTING_FLOAT &&
              r.fvalue == 1.0f && r.lo == 0.0 && r.hi == 4.0 && r.group != NULL &&
              !strcmp(r.group, "Volumetric fog"),
          "the volumetric light shaft strength row");
    check(row_of("Visuals", "volumetric_light_shafts", &r) &&
              !strcmp(ini_help(VISUALS, ini_find(VISUALS, "volumetric_light_shafts")),
                      "The screen-space sun shafts over the lit scene. It needs Volumetric light on."),
          "the help of the shaft row");
    check(row_of("Visuals", "volumetric_light_shaft_strength", &r) &&
              !strcmp(ini_help(VISUALS, ini_find(VISUALS, "volumetric_light_shaft_strength")),
                      "The brightness of the screen-space sun shafts. It needs Volumetric light on."),
          "the help of the shaft strength row");
    check(row_of("Visuals", "volumetric_light", &r) && r.type == IMGUI_SETTING_INT && r.has_words && r.ivalue == 0 &&
              r.lo == 0 && r.hi == 1,
          "the volumetric light row");
    check(row_of("Visuals", "volumetric_light_anisotropy", &r) && r.type == IMGUI_SETTING_FLOAT && r.fvalue == 0.6f &&
              r.lo == 0.0 && r.hi == 0.95,
          "the volumetric light anisotropy row");
    check(row_of("Visuals", "volumetric_light_debug_view", &r) && r.type == IMGUI_SETTING_INT && r.has_words &&
              r.ivalue == 0 && r.lo == 0 && r.hi == 3 && r.words != NULL &&
              !strcmp(r.words, "Off|Sun only|Sun shadow|Shafts"),
          "the volumetric light debug view row");
    check(row_of("Visuals", "volumetric_light_shadow", &r) && r.type == IMGUI_SETTING_INT && r.has_words &&
              r.ivalue == 1 && r.lo == 0 && r.hi == 1,
          "the volumetric light shadow row");
    check(row_of("Visuals", "volumetric_light_shadow", &r) &&
              !strcmp(ini_help(VISUALS, ini_find(VISUALS, "volumetric_light_shadow")),
                      "The game's sun shadows cut the fog light into shafts. Needs Volumetric light on and the "
                      "game's Shadows setting on."),
          "the help of the light shadow row");
    check(row_of("Visuals", "volumetric_light_strength", &r) &&
              !strcmp(ini_help(VISUALS, ini_find(VISUALS, "volumetric_light_strength")),
                      "How strongly the sun lights the fog: 0 no light, 1 the sun as the game gives it, 2 twice as "
                      "strong. It needs Volumetric light on."),
          "the new help of the light strength row");
    check(!row_of("Graphics", "ao_strength", &r) && !row_of("Graphics", "foliage_light", &r),
          "the moved rows left the Graphics page");

    /* the group title of a row, and the groups of the Visuals and Graphics tables in order */
    check(row_of("Visuals", "grade_saturation", &r) && r.group != NULL && !strcmp(r.group, "Colour grading"),
          "the group title of a row");
    check(row_of("Display", "fullscreen", &r) && r.group == NULL, "a row with no group has a NULL title");
    /* the words of a row are the table's words */
    check(row_of("Visuals", "grade_saturation", &r) && r.words == VISUALS[0].words, "a row with no words");
    check(row_of("Display", "fullscreen", &r) && r.words != NULL && DISPLAY[1].words != NULL &&
              !strcmp(r.words, DISPLAY[1].words),
          "the words of a row are the table's words");
    {
        static const char* const visuals_groups[] = {"Colour grading", "Ambient occlusion", "Subsurface scattering",
                                                     "Volumetric fog"};
        static const char* const graphics_groups[] = {"Image", "Anti-aliasing and upscaling",
                                                      "Presentation and video"};
        for (int page = 0; page < 2; ++page) {
            const int at = page == 0 ? page_of("Visuals") : page_of("Graphics");
            const char* const* want = page == 0 ? visuals_groups : graphics_groups;
            const int want_count = page == 0 ? 4 : 3;
            const char* last = NULL;
            int got = 0;
            for (int i = 0; imgui_settings_row(at, i, &r); ++i) {
                if (r.group == NULL || (last != NULL && !strcmp(r.group, last))) continue;
                check(got < want_count && !strcmp(r.group, want[got]), "a group in the table's order");
                last = r.group;
                ++got;
            }
            check(got == want_count, "the table's groups in order");
        }
    }

    /* the render resolution's words, and the note on a choice that needs too much GPU memory */
    g_scale_limit_x100 = 150;
    static const char* const want[] = {"720p", "1080p", "1440p", "2160p - too much GPU memory"};
    for (int c = 0; c < 4; c++) {
        imgui_settings_word("render_resolution", c, value, sizeof value);
        check(!strcmp(value, want[c]), "the word and the note of each choice at a limit of 1.5");
    }
    check(imgui_settings_fits("render_resolution", 3) == 0 && imgui_settings_fits("render_resolution", 1) == 1 &&
              imgui_settings_fits("anisotropy", 16.0) == 1,
          "only the render resolution is checked");
    g_scale_limit_x100 = 400;
    check(imgui_settings_preset("anisotropy", 0, value, sizeof value, label, sizeof label, &number) &&
              !strcmp(label, "Game's") && number == 0 && !imgui_settings_preset("nothing", 0, value, sizeof value, label, sizeof label, &number),
          "other lists, and a key with none");

    /* the scale of each choice, a choice outside 0..3, and the sizes the game renders at */
    check(vk_render_scale(0) == 2.0f / 3.0f && vk_render_scale(1) == 1.0f && vk_render_scale(2) == 4.0f / 3.0f &&
              vk_render_scale(3) == 2.0f && vk_render_scale(-1) == 1.0f && vk_render_scale(4) == 1.0f,
          "the scales of the choices");
    check((unsigned)(1920 * (2.0f / 3.0f) + 0.5f) == 1280 && (unsigned)(1080 * (2.0f / 3.0f) + 0.5f) == 720 &&
              (unsigned)(1920 * vk_render_scale(3) + 0.5f) == 3840 && (unsigned)(1080 * vk_render_scale(3) + 0.5f) == 2160,
          "the 720p and 2160p sizes");

    /* scaled texel fetches keep the fragment's position only at the target's aspect ratio (scale.h) */
    check(vk_scale_same_aspect(1920, 1080, 1920, 1080) && vk_scale_same_aspect(960, 540, 1920, 1080) &&
              !vk_scale_same_aspect(1024, 1024, 1920, 1080) && !vk_scale_same_aspect(0, 1080, 1920, 1080),
          "equal and half sizes match, a different ratio and a zero size do not");

    /* a startup setting that this run changed shows the saved value and says that it waits for a start */
    g_saved_key = "render_resolution";
    g_saved_value = "3";
    check(row_of("Graphics", "render_resolution", &r) && r.ivalue == 3 && (r.flags & IMGUI_SETTING_RESTART), "a saved int");
    g_saved_value = "1";
    check(row_of("Graphics", "render_resolution", &r) && r.ivalue == 1 && !(r.flags & IMGUI_SETTING_RESTART),
          "a saved int that is the running one");
    g_saved_key = "anisotropy";
    g_saved_value = "8";
    check(row_of("Graphics", "anisotropy", &r) && r.ivalue == 8 && (r.flags & IMGUI_SETTING_RESTART), "a saved int");
    g_saved_key = "vsync"; /* not a startup setting: the running value shows */
    g_saved_value = "2";
    check(row_of("Graphics", "vsync", &r) && r.ivalue == 1 && !(r.flags & IMGUI_SETTING_RESTART), "only a startup setting is saved");
    g_saved_key = NULL;

    /* the command line holds a setting */
    g_locked_key = "vsync";
    check(row_of("Graphics", "vsync", &r) && (r.flags & IMGUI_SETTING_LOCKED) && row_of("Graphics", "anisotropy", &r) &&
              !(r.flags & IMGUI_SETTING_LOCKED),
          "a locked row");
    g_locked_key = NULL;

    /* the FPS limit: a text in the file, a number here, with presets and a custom value in 10 to 1000 */
    g_opt_fps = -1; /* the game's pace */
    check(row_of("Performance", "fps_limit", &r) && r.type == IMGUI_SETTING_INT && r.ivalue == -1 &&
              (r.flags & IMGUI_SETTING_CUSTOM) && r.lo == 10 && r.hi == 1000 && r.presets == 7,
          "the FPS limit row");
    g_opt_fps = 144;
    check(row_of("Performance", "fps_limit", &r) && r.ivalue == 144, "the running limit");
    check(imgui_settings_preset("fps_limit", 0, value, sizeof value, label, sizeof label, &number) &&
              !strcmp(value, "game") && number == -1 && !strcmp(label, "Game's pace"),
          "the game's pace preset");
    check(imgui_settings_preset("fps_limit", 6, value, sizeof value, label, sizeof label, &number) &&
              !strcmp(value, "0") && number == 0 && !strcmp(label, "Unlimited"),
          "the unlimited preset");

    /* a text that is a choice of words: value=label */
    check(row_of("Performance", "jit_opt", &r) && r.type == IMGUI_SETTING_TEXT && r.has_words && !strcmp(r.text, "2") &&
              (r.flags & IMGUI_SETTING_STARTUP) && !(r.flags & IMGUI_SETTING_RESTART),
          "the JIT optimization row");
    check(imgui_settings_text_word("jit_opt", 0, value, sizeof value, label, sizeof label) && !strcmp(value, "0") &&
              !strcmp(label, "O0"),
          "the first word");
    check(imgui_settings_text_word("jit_opt", 4, value, sizeof value, label, sizeof label) && !strcmp(value, "s") &&
              !strcmp(label, "Os"),
          "a word with a letter");
    check(imgui_settings_text_word("jit_opt", 5, value, sizeof value, label, sizeof label) && !strcmp(value, "z") &&
              !strcmp(label, "Oz") && !imgui_settings_text_word("jit_opt", 6, value, sizeof value, label, sizeof label),
          "the last word and the end");
    check(!imgui_settings_text_word("fullscreen", 0, value, sizeof value, label, sizeof label) &&
              !imgui_settings_text_word("nothing", 0, value, sizeof value, label, sizeof label),
          "an int and an unknown key have no text words");
    g_saved_key = "jit_opt";
    g_saved_value = "3";
    check(row_of("Performance", "jit_opt", &r) && !strcmp(r.text, "3") && (r.flags & IMGUI_SETTING_RESTART),
          "a saved text");
    g_saved_value = "2";
    check(row_of("Performance", "jit_opt", &r) && !strcmp(r.text, "2") && !(r.flags & IMGUI_SETTING_RESTART),
          "a saved text that is the running one");
    g_saved_key = NULL;

    /* the full value of a text row, which a row's 64 bytes cut: the row gives the field's size */
    {
        static const char* const long_value = "C:/captures/arceus/a-long-renderdoc-capture-name-over-64-bytes.rdc";
        char full[128];
        snprintf(g_renderdoc_text, sizeof g_renderdoc_text, "%s", long_value);
        check(imgui_settings_row_key("renderdoc", &r) && r.text_size == sizeof g_renderdoc_text,
              "a text row gives the size of its field");
        check(strlen(long_value) > 64 && strlen(long_value) < sizeof full, "the value is longer than 64 bytes");
        check(imgui_settings_text("renderdoc", full, sizeof full) && !strcmp(full, long_value),
              "the full value of a long text");
        strcpy(full, "x");
        check(!imgui_settings_text("renderdoc", full, 64) && full[0] == 0, "a buffer that is too small");
        strcpy(full, "x");
        check(!imgui_settings_text("log", full, sizeof full) && full[0] == 0, "an int key has no text");
        strcpy(full, "x");
        check(!imgui_settings_text("nothing", full, sizeof full) && full[0] == 0, "an unknown key has no text");
    }

    /* a text that holds a whole number of megabytes is a number */
    check(row_of("Performance", "heap_max_mb", &r) && r.type == IMGUI_SETTING_INT && r.ivalue == 512 && r.lo == 0 &&
              r.hi == 1048576 && !r.has_words,
          "the heap limit row");
    g_saved_key = "heap_max_mb";
    g_saved_value = "2048";
    check(row_of("Performance", "heap_max_mb", &r) && r.ivalue == 2048 && (r.flags & IMGUI_SETTING_RESTART),
          "a saved number in a text");
    g_saved_key = NULL;

    puts("imgui_settings: ok");
    return 0;
}

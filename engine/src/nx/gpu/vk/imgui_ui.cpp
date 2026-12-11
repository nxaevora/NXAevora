/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#include "nx/gpu/vk/engine_keyboard.h"
#include "nx/gpu/vk/imgui_ui.h"
#include "imgui.h"
#include "nx/gpu/vk/debug_stats.h"
#include "nx/gpu/vk/engine_menu.h"
#include "nx/gpu/vk/engine_menu_input.h"
#include "nx/gpu/vk/prepare_view.h"
#include "nx/gpu/vk/toast_view.h"
#include "nx/gpu/vk/vpad_view.h"
// The runtime's C headers have no extern "C" guard: a C++ unit needs the block.
extern "C" {
#include "nx/runtime/platform/stats.h"
#include "snx_settings.h"
}

void imgui_ui_reset(void) {
    EngineMenuInputReset();
    EngineKeyboardResetUi();
    engine_menu_reset();
    debug_overlay::Reset();
}

ImguiUiDraw imgui_ui_draw(ImguiFrame* f) {
    ImguiUiDraw out{};
    /* The on-screen controls and the toast are not debug windows: they draw whatever the setting imgui says. The
       controls come first, on the background draw list, so every window covers them as the old quads were covered; the
       toast is on the foreground draw list, over the menu's panel. */
    vpad_view_draw(f);
    toast_view_draw(f);
    prepare_view_draw(f);
    EngineMenuInputFrameBegin();
    const bool panel_visible = engine_menu_visible();
    /* the setting imgui switches only the debug windows: the engine menu and the keyboard dialog always draw */
    const bool debug_windows = __atomic_load_n(&g_settings.imgui, __ATOMIC_RELAXED) != 0;
    /* the menu is modal: only its panel draws while it shows, and the game's windows come back when it closes */
    if (panel_visible) {
        engine_menu_draw(f);
    } else {
        EngineKeyboardDraw(f->kb);
    }
    /* The overlays are in the same ImGui frame as the panel, after it and the keyboard dialog. They draw only while the
       panel is closed and the debug windows are on; the fade target is 0 otherwise. */
    const bool panel_closed = !engine_menu_visible();
    out.overlays = debug_overlay::Draw(f, panel_closed && debug_windows);
    out.menu_shown = panel_visible;
    /* One rule for the machine's poll: the Debug page shows OR the performance overlay is Standard or Detailed. */
    const bool debug_shown = panel_visible && engine_menu_debug_shown();
    const bool perf_detailed = debug_windows && stats_level() >= STATS_LEVEL_STANDARD;
    debug_stats_hardware_demand((debug_shown || perf_detailed) ? f->gpu_uuid : nullptr);
    return out;
}

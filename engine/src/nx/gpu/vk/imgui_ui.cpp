/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#include "nx/gpu/vk/engine_keyboard.h"
#include "nx/gpu/vk/imgui_ui.h"
#include <cfloat>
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

namespace {
constexpr float BAR_TRIGGER_PX = 24.0f; /* the cursor this close to the top of the picture shows the bar */
bool g_bar_shown;

bool menu_open_anywhere() {
    return ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
}

/* shows from the top edge. It stays while the cursor is on it or one of its menus is open, but only if it showed in the
   last frame: a popup of another window (a combo) must not bring it up, as its window would take the focus and close
   the popup */
bool bar_wanted(bool was_shown) {
    const ImGuiIO& io = ImGui::GetIO();
    bool has_mouse = io.MousePos.x > -FLT_MAX / 2 && io.MousePos.y >= 0;
    bool at_top = has_mouse && io.MousePos.y < BAR_TRIGGER_PX;
    bool on_bar = was_shown && has_mouse && io.MousePos.y < ImGui::GetFrameHeight();
    return at_top || on_bar || (was_shown && menu_open_anywhere());
}

void unavailable(const char* what) {
    ImGui::BeginDisabled();
    ImGui::MenuItem(what);
    ImGui::EndDisabled();
}

void menu_bar() {
    if (ImGui::BeginMenu("About")) {
        ImGui::TextUnformatted("NXAevora");
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Mods")) {
        unavailable("Not available yet");
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Cheats")) {
        unavailable("Not available yet");
        ImGui::EndMenu();
    }
}

} // namespace

void imgui_ui_reset(void) {
    g_bar_shown = false;
    EngineMenuInputReset();
    EngineKeyboardResetUi();
    engine_menu_reset();
    debug_overlay::Reset();
}

ImguiUiDraw imgui_ui_draw(ImguiFrame* f) {
    ImguiUiDraw out{};
    /* The on-screen controls and the toast are not debug windows: they draw whatever the setting imgui says. They come
       first, on the background draw list, so every window covers them as the old quads were covered. */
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
        bool bar_was_shown = g_bar_shown;
        g_bar_shown = false;
        if (debug_windows && bar_wanted(bar_was_shown) && ImGui::BeginMainMenuBar()) {
            g_bar_shown = true;
            menu_bar();
            ImGui::EndMainMenuBar();
        }
        EngineKeyboardDraw(f->kb);
    }
    /* The overlays are in the same ImGui frame as the panel, after it, the menu bar and the keyboard dialog. They draw
       only while the panel is closed and the debug windows are on; the fade target is 0 otherwise. */
    const bool panel_closed = !engine_menu_visible();
    out.overlays = debug_overlay::Draw(f, panel_closed && debug_windows);
    out.menu_shown = g_bar_shown || panel_visible;
    /* One rule for the machine's poll: the Debug page shows OR the performance overlay is Standard or Detailed. */
    const bool debug_shown = panel_visible && engine_menu_debug_shown();
    const bool perf_detailed = debug_windows && stats_level() >= STATS_LEVEL_STANDARD;
    debug_stats_hardware_demand((debug_shown || perf_detailed) ? f->gpu_uuid : nullptr);
    return out;
}

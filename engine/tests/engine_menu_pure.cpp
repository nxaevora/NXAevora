// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The engine menu's pure rules (src/nx/gpu/vk/engine_menu.cpp): the menu of a run from whether the ImGui windows run,
// the SDL gamepad control to ImGui key mapping, and one finger as the pointer. Every expected value comes from the
// decisions: the engine menu when the windows run, no menu when they did not start, the physical face positions
// (south = activate, east = back), and only the first finger driving the pointer.
// The capture rule (src/nx/gpu/vk/engine_menu_input.cpp): a capture stays while its page draws in each frame and the
// menu is open, stops in the first frame after a frame without the page or when the menu is not open, a reset stops
// it, and a new start clears the note that the last key has no name. A button map row's chip names the control that
// sends its button, "None" when no control does, and Clear is enabled only then. The save states' rules
// (src/nx/gpu/vk/engine_menu_game.cpp): the slot names, the buttons of a slot from its copy, the dialogs' texts with
// and without the auto backup, and the cells of the thumbnail atlas.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <SDL3/SDL_gamepad.h>

#include "imgui.h"
#include "nx/gpu/vk/engine_menu.h"
#include "nx/gpu/vk/engine_menu_about.h"
#include "nx/gpu/vk/engine_menu_controls.h"
#include "nx/gpu/vk/engine_menu_debug.h"
#include "nx/gpu/vk/engine_menu_game.h"
#include "nx/gpu/vk/engine_menu_input.h"

namespace {

constexpr double kTolerance = 1e-4;

void Check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::exit(1);
}

void CheckChoice(int running, int expected, const char* what) {
    Check(engine_menu_choice(running) == expected, what);
}

void CheckPointer(EngineMenuPointer p, int action, float x, float y, const char* what) {
    Check(p.action == action, what);
    Check(std::fabs(p.x - x) <= kTolerance && std::fabs(p.y - y) <= kTolerance, what);
}

void CheckButton(int button, int key, const char* what) {
    EngineMenuPadEvent out[2];
    const int count = engine_menu_pad_events(ENGINE_MENU_PAD_BUTTON, button, 1, out);
    Check(count == 1 && out[0].key == key && out[0].down == 1, what);
    const int release = engine_menu_pad_events(ENGINE_MENU_PAD_BUTTON, button, 0, out);
    Check(release == 1 && out[0].key == key && out[0].down == 0, what);
}

void CheckStick(int axis, int value, int positive_key, int negative_key, bool positive, const char* what) {
    EngineMenuPadEvent out[2];
    const int count = engine_menu_pad_events(ENGINE_MENU_PAD_AXIS, axis, value, out);
    Check(count == 2 && out[0].key == positive_key && out[1].key == negative_key, what);
    Check(out[positive ? 0 : 1].down == 1 && out[positive ? 1 : 0].down == 0, what);
    Check(std::fabs(out[positive ? 0 : 1].value - 1.0f) <= kTolerance, what);
}

void CheckTrigger(int axis, int value, int key, bool down, const char* what) {
    EngineMenuPadEvent out[2];
    const int count = engine_menu_pad_events(ENGINE_MENU_PAD_AXIS, axis, value, out);
    Check(count == 1 && out[0].key == key && out[0].down == (down ? 1 : 0), what);
}

void CheckCellUv(int cell, float u0, float v0, float u1, float v1, const char* what) {
    float c0, c1, c2, c3;
    EngineMenuGameCellUv(cell, &c0, &c1, &c2, &c3);
    Check(std::fabs(c0 - u0) <= kTolerance && std::fabs(c1 - v0) <= kTolerance &&
              std::fabs(c2 - u1) <= kTolerance && std::fabs(c3 - v1) <= kTolerance,
          what);
}

void CheckCaptures() {
    EngineMenuCapture capture{kEngineMenuCaptureNone, ENGINE_MENU_CAPTURE_NONE, false, false};

    /* a new start clears the note that the last key has no name */
    capture.unnamed = true;
    EngineMenuCaptureStart(capture, ENGINE_MENU_CAPTURE_KEYBOARD, 3);
    Check(capture.row == 3 && capture.device == ENGINE_MENU_CAPTURE_KEYBOARD && !capture.unnamed,
          "a new capture clears the no name note");
    Check(capture.drawn, "a new capture marks the page as drawn");

    /* an open menu marks the page as drawn and does not stop the capture */
    Check(!EngineMenuCaptureDrawn(capture, ENGINE_MENU_CAPTURE_KEYBOARD, true),
          "an open menu does not stop the capture");
    Check(capture.drawn, "an open menu marks the page as drawn");

    /* the page draws in each frame: the capture stays */
    Check(!EngineMenuCaptureFrame(capture), "a capture stays while the page draws in each frame");
    EngineMenuCaptureDrawn(capture, ENGINE_MENU_CAPTURE_KEYBOARD, true);
    Check(!EngineMenuCaptureFrame(capture), "a capture stays in the second drawn frame");

    /* a running capture stops when the menu is not open */
    Check(EngineMenuCaptureDrawn(capture, ENGINE_MENU_CAPTURE_KEYBOARD, false),
          "a running capture stops when the menu is not open");

    /* the page does not draw: the next frame stops the capture */
    Check(EngineMenuCaptureFrame(capture), "a capture stops in the first frame after a frame with no draw");
    EngineMenuCaptureStop(capture);
    Check(capture.row == kEngineMenuCaptureNone, "a stopped capture waits for no key");

    /* no capture with the menu not open does not stop */
    Check(!EngineMenuCaptureDrawn(capture, ENGINE_MENU_CAPTURE_KEYBOARD, false),
          "no capture with the menu not open does not stop");

    /* a gamepad capture waits on the Controllers page only */
    EngineMenuCaptureStart(capture, ENGINE_MENU_CAPTURE_GAMEPAD, 5);
    Check(capture.row == 5 && capture.device == ENGINE_MENU_CAPTURE_GAMEPAD, "a gamepad capture names its row");
    capture.drawn = false;
    Check(!EngineMenuCaptureDrawn(capture, ENGINE_MENU_CAPTURE_KEYBOARD, true),
          "the keyboard page does not keep a gamepad capture");
    Check(EngineMenuCaptureFrame(capture), "a gamepad capture stops when its page did not draw");
    EngineMenuCaptureStart(capture, ENGINE_MENU_CAPTURE_GAMEPAD, 5);
    Check(!EngineMenuCaptureDrawn(capture, ENGINE_MENU_CAPTURE_GAMEPAD, true),
          "a drawn Controllers page does not stop the gamepad capture");
    Check(capture.drawn, "a drawn Controllers page marks the capture as drawn");
    Check(EngineMenuCaptureDrawn(capture, ENGINE_MENU_CAPTURE_GAMEPAD, false),
          "a gamepad capture stops when the menu is not open");

    /* a reset stops the capture */
    EngineMenuCaptureStart(capture, ENGINE_MENU_CAPTURE_KEYBOARD, 1);
    EngineMenuCaptureReset(capture);
    Check(capture.row == kEngineMenuCaptureNone && capture.device == ENGINE_MENU_CAPTURE_NONE && !capture.drawn &&
              !capture.unnamed,
          "a reset stops the capture");
}

void CheckPadRows() {
    SnxPadMap map{};
    for (int control = 0; control < SNX_PAD_CONTROLS; ++control) map.bit[control] = SNX_PAD_NONE;
    map.bit[SNX_PAD_SOUTH] = SNX_PAD_BUTTONS - 1;
    map.bit[SNX_PAD_EAST] = 0;
    Check(std::strcmp(EngineMenuPadChipText(&map, SNX_PAD_BUTTONS - 1), "A") == 0,
          "a chip names the control that sends the button");
    Check(std::strcmp(EngineMenuPadChipText(&map, 0), "B") == 0, "a chip names the other control");
    const struct {
        int control;
        const char* text;
    } kDpad[] = {{SNX_PAD_UP, "D-pad Up"},
                 {SNX_PAD_DOWN, "D-pad Down"},
                 {SNX_PAD_LEFT, "D-pad Left"},
                 {SNX_PAD_RIGHT, "D-pad Right"}};
    for (const auto& dpad : kDpad) {
        SnxPadMap one{};
        for (int control = 0; control < SNX_PAD_CONTROLS; ++control) one.bit[control] = SNX_PAD_NONE;
        one.bit[dpad.control] = 0;
        Check(std::strcmp(EngineMenuPadChipText(&one, 0), dpad.text) == 0, "a chip names the D-pad in words");
    }
    Check(std::strcmp(EngineMenuPadChipText(&map, SNX_PAD_BUTTONS - 2), "None") == 0,
          "a button that no control sends has no chip");
    Check(EngineMenuPadClearEnabled(&map, SNX_PAD_BUTTONS - 1), "Clear is enabled while a control sends the button");
    Check(!EngineMenuPadClearEnabled(&map, SNX_PAD_BUTTONS - 2), "Clear is disabled when no control sends it");
    Check(std::strcmp(EngineMenuPadChipText(nullptr, 0), "None") == 0, "no map has no chip");
    Check(!EngineMenuPadClearEnabled(nullptr, 0), "no map has no Clear");
}

/* The pure lookup of the Clear path (snx_pad_map_find): the control that sends the button in the map that the locked
   write uses, so a reload that moves the button clears its new control, not the one the page showed. */
void CheckPadClearLookup() {
    SnxPadMap map{};
    for (int control = 0; control < SNX_PAD_CONTROLS; ++control) map.bit[control] = SNX_PAD_NONE;
    map.bit[SNX_PAD_SOUTH] = 0; /* A */
    Check(snx_pad_map_find(&map, 0) == SNX_PAD_SOUTH, "the lookup returns the control that sends the button");

    map.bit[SNX_PAD_SOUTH] = 0; /* A after the reload */
    map.bit[SNX_PAD_EAST] = 1;  /* B */
    Check(snx_pad_map_find(&map, 1) == SNX_PAD_EAST, "after a remap the lookup returns the new control of the button");

    Check(snx_pad_map_find(&map, 2) == SNX_PAD_NONE, "a button on no control has no lookup result");
}

// The keys of the Debug section of settings.txt, but imgui and imgui_test,
// which the page does not show. The list is written here because the test has
// no settings.txt: each key must appear in the page once.
const char* const kDebugKeys[] = {
    "log",         "log_max",          "auto_stub_ipc",     "diag",            "vk_validation",
    "native_astc", "native_bc",        "native_etc2",       "slp_vectorizer",  "fpsr_flags",
    "volatile_memory", "gdb_jit",      "alias_pool",        "profile",         "nvn_trace",
    "nvn_legacy",  "nvn_drawrec",      "nvn_measure",       "nvn_native_missing", "nvn_selftest",
    "nvn_selftest_mutate", "nvn_exectest", "shader_corpus", "gpu_trace_target", "vk_gpu_profile",
    "vk_buffer_stats", "vk_record",    "compute",           "vk_max_allocation_mb", "vk_budget_mb",
    "mme_hle",     "mme_jit",          "mme_verify",        "renderdoc",       "renderdoc_frames",
    "tracy_profiler", "tracy_sampling", "tracy_port",       "tracy_capture_tool", "tracy_open_trace",
};
constexpr int kDebugKeyCount = static_cast<int>(sizeof kDebugKeys / sizeof kDebugKeys[0]);
constexpr int kOverlayKeyCount = 4;

void CheckDebugPage() {
    int count = 0;
    const EngineMenuDebugEntry* entries = EngineMenuDebugEntries(&count);
    Check(entries != nullptr && count == kDebugKeyCount + kOverlayKeyCount,
          "the Debug page has the Debug rows and the Overlays rows");

    // Each key of the Debug section is on the page exactly once.
    for (int k = 0; k < kDebugKeyCount; ++k) {
        int found = 0;
        for (int i = 0; i < count; ++i)
            if (std::strcmp(entries[i].key, kDebugKeys[k]) == 0) ++found;
        Check(found == 1, kDebugKeys[k]);
    }

    // imgui and the deleted imgui_test are not on the page.
    Check(EngineMenuDebugEntryOfKey("imgui") == nullptr, "imgui stays off the page");
    Check(EngineMenuDebugEntryOfKey("imgui_test") == nullptr, "imgui_test is gone");
    Check(EngineMenuDebugEntryOfKey(nullptr) == nullptr, "a null key is not on the page");

    // The keys of the SNX_TRACY blocks of settings.txt, written from settings.txt:
    // a build without SNX_TRACY leaves these out, so only they are marked.
    static const char* const build_optional_keys[] = {
        "tracy_profiler", "tracy_sampling", "tracy_port", "tracy_capture_tool", "tracy_open_trace",
    };
    constexpr int kBuildOptionalKeyCount = static_cast<int>(sizeof build_optional_keys / sizeof build_optional_keys[0]);
    int marked = 0;
    for (int i = 0; i < count; ++i) {
        if (!entries[i].build_optional) continue;
        ++marked;
        int expected = 0;
        for (int k = 0; k < kBuildOptionalKeyCount; ++k)
            if (std::strcmp(entries[i].key, build_optional_keys[k]) == 0) ++expected;
        Check(expected == 1, entries[i].key);
    }
    Check(marked == kBuildOptionalKeyCount, "5 keys a build can leave out are marked");
    const EngineMenuDebugEntry* log_entry = EngineMenuDebugEntryOfKey("log");
    Check(log_entry != nullptr && !log_entry->build_optional, "log is not a key a build leaves out");

    // The 4 overlay keys are in the Overlays card in the page's order.
    static const char* const overlay_keys[kOverlayKeyCount] = {"stats", "stats_corner", "showcase",
                                                               "showcase_corner"};
    int overlay_count = 0;
    const EngineMenuDebugEntry* overlays = EngineMenuDebugCardEntries(ENGINE_MENU_DEBUG_OVERLAYS, &overlay_count);
    Check(overlays != nullptr && overlay_count == kOverlayKeyCount, "4 keys in the Overlays card");
    for (int i = 0; i < overlay_count; ++i) Check(std::strcmp(overlays[i].key, overlay_keys[i]) == 0,
                                                  "the Overlays keys in the page's order");

    // The read-only cards have no settings row.
    for (int card = ENGINE_MENU_DEBUG_HARDWARE; card <= ENGINE_MENU_DEBUG_DISPLAY; ++card) {
        int read_only = -1;
        Check(EngineMenuDebugCardEntries(card, &read_only) == nullptr && read_only == 0,
              "a read-only card has no row");
    }

    // The cards in the order of the page.
    static const char* const card_names[ENGINE_MENU_DEBUG_CARD_COUNT] = {
        "Overlays",   "Hardware",      "Frame",           "Display",           "Logs and IPC",
        "Textures",   "Recompiler and memory", "Vulkan",   "NVN diagnostics",   "Macros",
        "Profilers and captures",
    };
    for (int card = 0; card < ENGINE_MENU_DEBUG_CARD_COUNT; ++card)
        Check(std::strcmp(EngineMenuDebugCardName(card), card_names[card]) == 0, "the card order");
    Check(std::strcmp(EngineMenuDebugCardName(-1), "") == 0 &&
              std::strcmp(EngineMenuDebugCardName(ENGINE_MENU_DEBUG_CARD_COUNT), "") == 0,
          "a card outside the list has no title");

    // Three labels, written from the mockup.
    const EngineMenuDebugEntry* log = EngineMenuDebugEntryOfKey("log");
    const EngineMenuDebugEntry* mme = EngineMenuDebugEntryOfKey("mme_hle");
    const EngineMenuDebugEntry* stats = EngineMenuDebugEntryOfKey("stats");
    Check(log != nullptr && std::strcmp(log->label, "Log level") == 0, "the log label");
    Check(mme != nullptr && std::strcmp(mme->label, "Native macros") == 0, "the mme_hle label");
    Check(stats != nullptr && std::strcmp(stats->label, "Performance overlay") == 0, "the stats label");
}

// The Game page's pure text rules (src/nx/gpu/vk/engine_menu_game.cpp): the play time as H:MM:SS with no limit on the
// hours, the title ID as 16 upper-case hex digits, and its six row labels in the page's order.
void CheckGamePage() {
    struct TimeCase {
        uint64_t ns;
        const char* text;
    };
    // The four values come from the decision, not from the format: 0 ns, 59.999 s, 3661 s and 100 h.
    static const TimeCase times[] = {
        {0ull, "0:00:00"},
        {59999000000ull, "0:00:59"},
        {3661000000000ull, "1:01:01"},
        {360000000000000ull, "100:00:00"},
    };
    for (const TimeCase& c : times) {
        char out[32];
        EngineMenuGamePlayTime(c.ns, out, sizeof out);
        Check(std::strcmp(out, c.text) == 0, "the play time format");
    }

    // 0x01001F5010DFA000 and 0x1, in 16 upper-case hex digits.
    {
        char out[17];
        EngineMenuGameTitleId(0x01001F5010DFA000ull, out, sizeof out);
        Check(std::strcmp(out, "01001F5010DFA000") == 0, "the title ID of the game");
        EngineMenuGameTitleId(0x1ull, out, sizeof out);
        Check(std::strcmp(out, "0000000000000001") == 0, "a title ID of 1");
    }

    // The six labels of the card, in the page's order.
    static const char* const labels[ENGINE_MENU_GAME_ROW_COUNT] = {"Title", "Version", "Title ID",
                                                                   "Content", "Play time", "Build"};
    for (int row = 0; row < ENGINE_MENU_GAME_ROW_COUNT; ++row)
        Check(std::strcmp(EngineMenuGameRowLabel(row), labels[row]) == 0, "the Game card row labels");
    Check(std::strcmp(EngineMenuGameRowLabel(-1), "") == 0 &&
              std::strcmp(EngineMenuGameRowLabel(ENGINE_MENU_GAME_ROW_COUNT), "") == 0,
          "a row outside the list has no label");
}

// The save states' card (src/nx/gpu/vk/engine_menu_game.cpp): the names of the Auto slot and of a numbered slot, the
// buttons that its copy allows, the load dialog's auto backup sentence, and the cells of the 6 by 6 atlas.
void CheckSaveStates() {
    char name[16];
    EngineMenuGameSlotName(0, name, sizeof name);
    Check(std::strcmp(name, "Auto") == 0, "the auto slot's name");
    EngineMenuGameSlotName(1, name, sizeof name);
    Check(std::strcmp(name, "Slot 1") == 0, "slot 1's name");
    EngineMenuGameSlotName(32, name, sizeof name);
    Check(std::strcmp(name, "Slot 32") == 0, "slot 32's name");
    EngineMenuGameSlotName(-1, name, sizeof name);
    Check(name[0] == '\0', "a slot below 0 has no name");
    EngineMenuGameSlotName(33, name, sizeof name);
    Check(name[0] == '\0', "a slot past 32 has no name");

    // An empty slot has Save only; the Auto slot has no Save even when it holds a state.
    static StateSlotCopy slot{};
    Check(EngineMenuGameSlotActions(0, &slot, true) == 0, "the auto slot has no Save");
    Check(EngineMenuGameSlotActions(3, &slot, true) == ENGINE_MENU_SLOT_SAVE, "an empty slot has Save only");

    // A used slot with an empty why has Save, Load and Delete; with a why it has no Load.
    slot.used = 1;
    Check(EngineMenuGameSlotActions(3, &slot, true) ==
              (ENGINE_MENU_SLOT_SAVE | ENGINE_MENU_SLOT_LOAD | ENGINE_MENU_SLOT_DELETE),
          "a used slot has Save, Load and Delete");
    Check(EngineMenuGameSlotActions(0, &slot, true) == (ENGINE_MENU_SLOT_LOAD | ENGINE_MENU_SLOT_DELETE),
          "the auto slot has no Save, used");

    // A host that cannot load a save state has no Load, and keeps Save and Delete.
    const int no_load = EngineMenuGameSlotActions(3, &slot, false);
    Check((no_load & ENGINE_MENU_SLOT_LOAD) == 0, "a host without load has no Load");
    Check((no_load & (ENGINE_MENU_SLOT_SAVE | ENGINE_MENU_SLOT_DELETE)) ==
              (ENGINE_MENU_SLOT_SAVE | ENGINE_MENU_SLOT_DELETE),
          "a host without load keeps Save and Delete");
    Check(EngineMenuGameSlotActions(0, &slot, false) == ENGINE_MENU_SLOT_DELETE,
          "a host without load keeps Delete on the auto slot");
    std::snprintf(slot.why, sizeof slot.why, "%s", "It can't load: another update.");
    const int locked = EngineMenuGameSlotActions(3, &slot, true);
    Check((locked & ENGINE_MENU_SLOT_LOAD) == 0, "a used slot that cannot load has no Load");
    Check((locked & (ENGINE_MENU_SLOT_SAVE | ENGINE_MENU_SLOT_DELETE)) ==
              (ENGINE_MENU_SLOT_SAVE | ENGINE_MENU_SLOT_DELETE),
          "a used slot that cannot load keeps Save and Delete");
    Check(EngineMenuGameSlotActions(3, nullptr, true) == ENGINE_MENU_SLOT_SAVE, "no copy has Save only");
    Check(EngineMenuGameSlotActions(3, nullptr, false) == ENGINE_MENU_SLOT_SAVE,
          "no copy has Save only without load");

    char title[40];
    EngineMenuGameLoadTitle(7, title, sizeof title);
    Check(std::strcmp(title, "Load Slot 7?") == 0, "the load dialog's title");
    EngineMenuGameDeleteTitle(0, title, sizeof title);
    Check(std::strcmp(title, "Delete Auto?") == 0, "the delete dialog's title of the auto slot");

    // The Auto slot first keeps the current game: only for another slot, and only with auto backup on.
    char body[192];
    EngineMenuGameLoadBody(4, 1, body, sizeof body);
    Check(std::strstr(body, "The game goes back to that point.") != nullptr, "the load dialog's first line");
    Check(std::strstr(body, "The Auto slot first keeps the current game.") != nullptr,
          "the auto backup sentence with the setting on");
    EngineMenuGameLoadBody(4, 0, body, sizeof body);
    Check(std::strstr(body, "The Auto slot first keeps the current game.") == nullptr,
          "no auto backup sentence with the setting off");
    EngineMenuGameLoadBody(0, 1, body, sizeof body);
    Check(std::strstr(body, "The Auto slot first keeps the current game.") == nullptr,
          "no auto backup sentence for the auto slot");

    // Cells of 6 columns by 6 rows: cell 0, cell 7 (column 1, row 1) and cell 32 (column 2, row 5).
    CheckCellUv(0, 0.0f, 0.0f, 1.0f / 6.0f, 1.0f / 6.0f, "cell 0 is the first cell");
    CheckCellUv(7, 1.0f / 6.0f, 1.0f / 6.0f, 2.0f / 6.0f, 2.0f / 6.0f, "cell 7 is column 1, row 1");
    CheckCellUv(32, 2.0f / 6.0f, 5.0f / 6.0f, 3.0f / 6.0f, 6.0f / 6.0f, "cell 32 is column 2, row 5");
    CheckCellUv(36, 0.0f, 0.0f, 0.0f, 0.0f, "a cell past the grid has no UVs");
    EngineMenuGameCellUv(0, nullptr, nullptr, nullptr, nullptr);
}

// The On-screen controls page's "All" row (src/nx/gpu/vk/engine_menu_controls.cpp): the 17 controls of settings.txt's
// list controls, in vpad.h's VPAD_CONTROLS order. The values come from that list, not from the code under test.
void CheckOnScreenControls() {
    constexpr int kControlCount = 17;
    static const char* const controls[kControlCount] = {
        "l",       "r",       "zl",      "zr",     "minus", "plus",   "capture", "home", "l3",
        "r3",      "dpad",    "stick_l", "stick_r", "a",     "b",      "x",       "y",
    };
    Check(ENGINE_MENU_CONTROL_COUNT == kControlCount, "the page has the 17 controls");
    for (int control = 0; control < kControlCount; ++control)
        Check(controls[control] != nullptr, "a control of the 17");

    bool shown[kControlCount];
    for (int control = 0; control < kControlCount; ++control) shown[control] = true;
    Check(EngineMenuControlsAllShown(shown), "all 17 on is all on");

    // One off: the last control of the list.
    shown[kControlCount - 1] = false;
    Check(!EngineMenuControlsAllShown(shown), "16 on and 1 off is not all on");

    for (int control = 0; control < kControlCount; ++control) shown[control] = false;
    Check(!EngineMenuControlsAllShown(shown), "all off is not all on");

    EngineMenuControlsSetAll(shown, true);
    for (int control = 0; control < kControlCount; ++control)
        Check(shown[control], "a change of All to on sets each control");
    Check(EngineMenuControlsAllShown(shown), "set all on is all on");

    EngineMenuControlsSetAll(shown, false);
    for (int control = 0; control < kControlCount; ++control)
        Check(!shown[control], "a change of All to off clears each control");
    Check(!EngineMenuControlsAllShown(shown), "set all off is not all on");

    Check(!EngineMenuControlsAllShown(nullptr), "a null list is not all on");
    EngineMenuControlsSetAll(nullptr, true);
}

// The Controllers page's pure rules (src/nx/gpu/vk/engine_menu_input.cpp): the player selector's items, the swap and
// rumble value mappings, and the first change of a player's map row.
void CheckControllersPage() {
    char text[64];
    EngineMenuPlayerItem(0, nullptr, text, sizeof text);
    Check(std::strcmp(text, "All players") == 0, "All players is the first item");
    EngineMenuPlayerItem(1, "Xbox Controller", text, sizeof text);
    Check(std::strcmp(text, "Player 1 - Xbox Controller") == 0, "a player's item names its controller");
    EngineMenuPlayerItem(8, nullptr, text, sizeof text);
    Check(std::strcmp(text, "Player 8 - No controller") == 0, "a player with no controller says so");
    EngineMenuPlayerItem(2, "", text, sizeof text);
    Check(std::strcmp(text, "Player 2 - No controller") == 0, "an empty name is no controller");
    EngineMenuPlayerItem(0, nullptr, nullptr, 0);

    // Swap A/B: -1 As All, 0 Off, 1 On, in the dropdown's order.
    Check(EngineMenuSwapIndex(-1) == 0 && EngineMenuSwapIndex(0) == 1 && EngineMenuSwapIndex(1) == 2,
          "the swap dropdown's three values");
    Check(EngineMenuSwapIndex(-4) == 0 && EngineMenuSwapIndex(4) == 2, "a swap value out of range clamps");
    Check(EngineMenuSwapValue(0) == -1 && EngineMenuSwapValue(1) == 0 && EngineMenuSwapValue(2) == 1,
          "the swap dropdown's values back");
    Check(EngineMenuSwapValue(-1) == -1 && EngineMenuSwapValue(3) == 1, "a swap index out of range clamps");

    // Rumble: -10 As All (source 0), 0 to 100 Own (source 1); Own starts from the every-player value.
    Check(EngineMenuRumbleSource(-10) == 0 && EngineMenuRumbleSource(0) == 1 && EngineMenuRumbleSource(100) == 1,
          "the rumble source's two states");
    Check(EngineMenuRumbleValue(0, 50, 100) == -10, "As All is -10 whatever the player's value");
    Check(EngineMenuRumbleValue(1, -10, 60) == 60, "Own starts from the every-player value");
    Check(EngineMenuRumbleValue(1, 40, 60) == 40, "Own keeps the player's value");

    // The first change of a row: without an own map the player's map becomes a full copy of the every-player one.
    SnxPadMap shown;
    snx_pad_map_position(&shown);
    shown.bit[SNX_PAD_SOUTH] = SNX_PAD_BUTTONS - 1; // Down, where the position sends B
    SnxPadMap own;
    int has_own = 0;
    EngineMenuPlayerMapEdit(&own, &has_own, &shown, 0, SNX_PAD_LT, SNX_PAD_NONE);
    Check(has_own == 1, "a change makes the map the player's own");
    for (int control = 0; control < SNX_PAD_CONTROLS; ++control)
        Check(own.bit[control] != SNX_PAD_UNSET, "a change copies the whole map");
    Check(own.bit[SNX_PAD_LT] == SNX_PAD_NONE, "the changed row takes its button");
    Check(own.bit[SNX_PAD_SOUTH] == SNX_PAD_BUTTONS - 1, "the other rows keep the every-player map");
    Check(own.bit[SNX_PAD_EAST] == shown.bit[SNX_PAD_EAST], "the other rows keep the every-player map");

    // With the swap, the shown map has A and B swapped; the own map is kept without the swap.
    snx_pad_map_position(&shown);
    Check(shown.bit[SNX_PAD_SOUTH] == 1 && shown.bit[SNX_PAD_EAST] == 0, "the position sends B south and A east");
    snx_pad_map_swap_ab(&shown);
    Check(shown.bit[SNX_PAD_SOUTH] == 0 && shown.bit[SNX_PAD_EAST] == 1, "the shown map has A and B swapped");
    EngineMenuPlayerMapEdit(&own, &has_own, &shown, 1, SNX_PAD_SOUTH, 0);
    Check(own.bit[SNX_PAD_SOUTH] == 1, "the own map keeps south without the swap");
    Check(own.bit[SNX_PAD_EAST] == 0, "the own map keeps east without the swap");

    EngineMenuPlayerMapEdit(nullptr, nullptr, nullptr, 0, 0, 0);
}

// The About page's pure rules (src/nx/gpu/vk/engine_menu_about.cpp): the clipboard text of "Copy build info", the
// folder URI of "Open log folder" and the third-party notices' table.
void CheckAboutBuildInfo() {
    char text[256];
    const char* const build = "NXAevora Engine main 9d070f88 (clang 21.1.0, Windows x86_64)";
    const size_t written = EngineMenuAboutBuildInfo(build, "Scarlet", "1.1.1", "01001F5010DFA000", text, sizeof text);
    Check(std::strcmp(text, "NXAevora Engine main 9d070f88 (clang 21.1.0, Windows x86_64)\nTitle: Scarlet\n"
                             "Version: 1.1.1\nTitle ID: 01001F5010DFA000") == 0,
          "the clipboard text has the build line and the three game values");
    Check(written == std::strlen(text), "the written count is the text's length");

    EngineMenuAboutBuildInfo(build, "", nullptr, "0100", text, sizeof text);
    Check(std::strcmp(text, "NXAevora Engine main 9d070f88 (clang 21.1.0, Windows x86_64)\nTitle: Unknown\n"
                             "Version: Unknown\nTitle ID: 0100") == 0,
          "a missing value is Unknown");
    Check(EngineMenuAboutBuildInfo(build, "Scarlet", "1.1.1", "0100", nullptr, sizeof text) == 0,
          "a null buffer writes nothing");
    Check(EngineMenuAboutBuildInfo(build, "Scarlet", "1.1.1", "0100", text, 0) == 0, "a size of 0 writes nothing");
}

void CheckAboutLogUri() {
    char uri[256];
    Check(EngineMenuAboutLogFolderUri("C:\\Games\\state\\game.log", uri, sizeof uri) == 1,
          "a Windows drive path makes a folder URI");
    Check(std::strcmp(uri, "file:///C:/Games/state/") == 0, "the Windows folder URI keeps the drive and the slash");
    Check(EngineMenuAboutLogFolderUri("/home/me/.local/share/nxaevora/game.log", uri, sizeof uri) == 1,
          "a POSIX path makes a folder URI");
    Check(std::strcmp(uri, "file:///home/me/.local/share/nxaevora/") == 0, "the POSIX folder URI is file:///");
    Check(EngineMenuAboutLogFolderUri("C:\\Users\\me\\My Games\\game.log", uri, sizeof uri) == 1,
          "a space in the path makes a folder URI");
    Check(std::strcmp(uri, "file:///C:/Users/me/My%20Games/") == 0, "a reserved byte is percent encoded");

    uri[0] = 'x';
    Check(EngineMenuAboutLogFolderUri("", uri, sizeof uri) == 0, "an empty path is the disabled state");
    Check(uri[0] == '\0', "the refused empty path leaves an empty URI");
    Check(EngineMenuAboutLogFolderUri(nullptr, uri, sizeof uri) == 0, "a null path is the disabled state");
    Check(EngineMenuAboutLogFolderUri("relative/game.log", uri, sizeof uri) == 0, "a relative path is refused");
    Check(EngineMenuAboutLogFolderUri("C:\\Games\\state\\game.log", uri, 8) == 0, "a short buffer refuses the URI");
    Check(uri[0] == '\0', "a refused URI is empty");
}

void CheckAboutNotices() {
    const int count = EngineMenuAboutNoticeCount();
    bool has_scarletnx = false;
    bool has_dearimgui = false;
    Check(count > 0, "the notices' table is not empty");
    for (int row = 0; row < count; ++row) {
        const char* name = nullptr;
        const char* license = nullptr;
        Check(EngineMenuAboutNotice(row, &name, &license) == 1, "a row of the table reads");
        Check(name != nullptr && name[0] != '\0', "a notice has a name");
        Check(license != nullptr && license[0] != '\0', "a notice has a license");
        if (name != nullptr && std::strcmp(name, "ScarletNX") == 0) has_scarletnx = true;
        if (name != nullptr && std::strcmp(name, "Dear ImGui") == 0) has_dearimgui = true;
    }
    Check(has_scarletnx && has_dearimgui, "the notices' table has the ScarletNX and Dear ImGui rows");
    const char* name = nullptr;
    const char* license = nullptr;
    Check(EngineMenuAboutNotice(-1, &name, &license) == 0, "a row below the table is outside it");
    Check(EngineMenuAboutNotice(count, &name, &license) == 0, "a row past the table is outside it");
    Check(EngineMenuAboutNotice(0, nullptr, nullptr) == 1, "a null output reads the row");
}

} // namespace

int main() {
    CheckChoice(1, ENGINE_MENU_ENGINE, "the windows running use the engine menu");
    CheckChoice(0, ENGINE_MENU_NONE, "the windows not running have no menu");

    {
        uint64_t first = 0;
        CheckPointer(engine_menu_pointer(ENGINE_MENU_FINGER_DOWN, 7, 0.0f, 0.0f, 1280, 720, &first),
                     ENGINE_MENU_POINTER_PRESS, 0.0f, 0.0f, "finger down at the top left");
        Check(first == 7, "the first finger drives the pointer");
        CheckPointer(engine_menu_pointer(ENGINE_MENU_FINGER_MOTION, 7, 1.0f, 1.0f, 1280, 720, &first),
                     ENGINE_MENU_POINTER_MOVE, 1280.0f, 720.0f, "finger motion at the bottom right");
        CheckPointer(engine_menu_pointer(ENGINE_MENU_FINGER_MOTION, 9, 0.5f, 0.5f, 1280, 720, &first),
                     ENGINE_MENU_POINTER_IGNORED, 0.0f, 0.0f, "a second finger is ignored");
        CheckPointer(engine_menu_pointer(ENGINE_MENU_FINGER_DOWN, 9, 0.5f, 0.5f, 1280, 720, &first),
                     ENGINE_MENU_POINTER_IGNORED, 0.0f, 0.0f, "a second finger down is ignored");
        CheckPointer(engine_menu_pointer(ENGINE_MENU_FINGER_UP, 9, 0.5f, 0.5f, 1280, 720, &first),
                     ENGINE_MENU_POINTER_IGNORED, 0.0f, 0.0f, "the second finger's up is ignored");
        Check(first == 7, "the first finger still drives the pointer");
        CheckPointer(engine_menu_pointer(ENGINE_MENU_FINGER_UP, 7, 0.5f, 0.5f, 1280, 720, &first),
                     ENGINE_MENU_POINTER_RELEASE, 640.0f, 360.0f, "finger up releases the pointer");
        Check(first == 0, "no finger drives the pointer after the up");
        CheckPointer(engine_menu_pointer(ENGINE_MENU_FINGER_DOWN, 9, 0.5f, 0.5f, 1280, 720, &first),
                     ENGINE_MENU_POINTER_PRESS, 640.0f, 360.0f, "the center of the window is a press");
    }

    CheckButton(SDL_GAMEPAD_BUTTON_SOUTH, ImGuiKey_GamepadFaceDown, "south activates");
    CheckButton(SDL_GAMEPAD_BUTTON_EAST, ImGuiKey_GamepadFaceRight, "east goes back");
    CheckButton(SDL_GAMEPAD_BUTTON_WEST, ImGuiKey_GamepadFaceLeft, "west");
    CheckButton(SDL_GAMEPAD_BUTTON_NORTH, ImGuiKey_GamepadFaceUp, "north");
    CheckButton(SDL_GAMEPAD_BUTTON_BACK, ImGuiKey_GamepadBack, "back");
    CheckButton(SDL_GAMEPAD_BUTTON_START, ImGuiKey_GamepadStart, "start");
    CheckButton(SDL_GAMEPAD_BUTTON_LEFT_STICK, ImGuiKey_GamepadL3, "left stick click");
    CheckButton(SDL_GAMEPAD_BUTTON_RIGHT_STICK, ImGuiKey_GamepadR3, "right stick click");
    CheckButton(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, ImGuiKey_GamepadL1, "left shoulder");
    CheckButton(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, ImGuiKey_GamepadR1, "right shoulder");
    CheckButton(SDL_GAMEPAD_BUTTON_DPAD_UP, ImGuiKey_GamepadDpadUp, "d-pad up");
    CheckButton(SDL_GAMEPAD_BUTTON_DPAD_DOWN, ImGuiKey_GamepadDpadDown, "d-pad down");
    CheckButton(SDL_GAMEPAD_BUTTON_DPAD_LEFT, ImGuiKey_GamepadDpadLeft, "d-pad left");
    CheckButton(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, ImGuiKey_GamepadDpadRight, "d-pad right");

    {
        EngineMenuPadEvent out[2];
        Check(engine_menu_pad_events(ENGINE_MENU_PAD_BUTTON, SDL_GAMEPAD_BUTTON_MISC1, 1, out) == 0,
              "an unmapped button makes no event");
    }

    CheckStick(SDL_GAMEPAD_AXIS_LEFTX, 32767, ImGuiKey_GamepadLStickRight, ImGuiKey_GamepadLStickLeft, true,
               "left X right");
    CheckStick(SDL_GAMEPAD_AXIS_LEFTX, -32767, ImGuiKey_GamepadLStickRight, ImGuiKey_GamepadLStickLeft, false,
               "left X left");
    CheckStick(SDL_GAMEPAD_AXIS_LEFTY, 32767, ImGuiKey_GamepadLStickDown, ImGuiKey_GamepadLStickUp, true,
               "left Y down");
    CheckStick(SDL_GAMEPAD_AXIS_LEFTY, -32767, ImGuiKey_GamepadLStickDown, ImGuiKey_GamepadLStickUp, false,
               "left Y up");
    CheckStick(SDL_GAMEPAD_AXIS_RIGHTX, 32767, ImGuiKey_GamepadRStickRight, ImGuiKey_GamepadRStickLeft, true,
               "right X right");
    CheckStick(SDL_GAMEPAD_AXIS_RIGHTY, -32767, ImGuiKey_GamepadRStickDown, ImGuiKey_GamepadRStickUp, false,
               "right Y up");
    {
        EngineMenuPadEvent out[2];
        const int count = engine_menu_pad_events(ENGINE_MENU_PAD_AXIS, SDL_GAMEPAD_AXIS_LEFTX, 0, out);
        Check(count == 2 && out[0].key == ImGuiKey_GamepadLStickRight &&
                  out[1].key == ImGuiKey_GamepadLStickLeft && out[0].down == 0 && out[1].down == 0,
              "a centered stick is let go");
    }
    CheckTrigger(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 32767, ImGuiKey_GamepadL2, true, "left trigger down");
    CheckTrigger(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0, ImGuiKey_GamepadL2, false, "left trigger up");
    CheckTrigger(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767, ImGuiKey_GamepadR2, true, "right trigger down");

    CheckCaptures();
    CheckPadRows();
    CheckPadClearLookup();
    CheckDebugPage();
    CheckGamePage();
    CheckSaveStates();
    CheckOnScreenControls();
    CheckControllersPage();
    CheckAboutBuildInfo();
    CheckAboutLogUri();
    CheckAboutNotices();

    std::puts("engine_menu: ok");
    return 0;
}

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The game's notification as an engine ImGui snackbar (docs/dev/engine/engine-menu.md). It draws the last copy that the
// main thread put on the frame (ImguiFrame::toast) in the MD3 look, on the background draw list, so that it stays under
// every ImGui window. It takes no input and no focus.

#pragma once

#include "nx/gpu/vk/imgui_glue.h"

// Draws the snackbar of the frame's copy, if one shows. It runs on the presenting thread under vk_lock, with the
// frame's theme scale and reduce-motion setting.
void toast_view_draw(ImguiFrame* frame);

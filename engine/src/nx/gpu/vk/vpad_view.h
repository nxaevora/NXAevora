// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The on-screen controls as an engine ImGui page (docs/dev/engine/engine-menu.md). It draws the last copy that the main
// thread put on the frame (ImguiFrame::vpad) in the MD3 look, on the background draw list, so that it stays under every
// ImGui window. It takes no input and no focus: the touch path stays in vpad.c.

#pragma once

#include "nx/gpu/vk/imgui_glue.h"

// Draws the controls, and edit mode's grid and bar, of the frame's copy. It runs on the presenting thread under
// vk_lock, with the frame's theme scale and reduce-motion setting.
void vpad_view_draw(ImguiFrame* frame);

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The shader prepare screen as an engine ImGui page (docs/dev/engine/engine-menu.md). It draws the last state that the
// main thread put on the frame (ImguiFrame::prepare) in the MD3 look, with a fade out once the screen is hidden.

#pragma once

#include "nx/gpu/vk/imgui_glue.h"

// Draws the page first in the frame when the screen shows or its fade runs. It keeps the model of its last page, so
// the fade still has one after prepare_screen_set hid the state. It runs on the main thread (prepare refresh,
// vkr_refresh) and later on the presenting thread, both under vk_lock.
void prepare_view_draw(ImguiFrame* frame);

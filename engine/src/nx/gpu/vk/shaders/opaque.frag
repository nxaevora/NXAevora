// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The swapchain image's alpha made 1 (gpu/vk/ui.c), over post.vert's triangle: the pipeline writes only alpha, so the
// colour here is never stored
#version 450
layout(location = 0) out vec4 o;
void main() {
    o = vec4(0.0, 0.0, 0.0, 1.0);
}

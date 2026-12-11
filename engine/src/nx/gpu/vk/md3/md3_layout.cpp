// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The pure layout rules of the settings rows and page scroll (md3_layout.h).

#include "nx/gpu/vk/md3/md3_layout.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace md3 {
namespace {

// A measured size that is not finite or is negative counts as 0. A zero size
// stays valid, so the callers can pass an empty right part or text.
float NonNegative(float value) {
    if (!std::isfinite(value) || value < 0.0f) return 0.0f;
    return value;
}

} // namespace

float TextColumnWidth(const TextColumnInput& in) {
    const float row_width = NonNegative(in.row_width);
    const float padding = NonNegative(in.row_padding);
    const float icon_slot = NonNegative(in.icon_slot);
    const float right_width = NonNegative(in.right_width);
    const float gap = NonNegative(in.gap);
    const float width = row_width - 2.0f * padding - icon_slot - right_width - gap;
    return width > 0.0f ? width : 0.0f;
}

float SettingsRowHeight(const RowHeightInput& in) {
    const float text_height = NonNegative(in.text_height);
    const float padding = NonNegative(in.vertical_padding);
    const float min_height = NonNegative(in.min_height);
    const float right_height = NonNegative(in.right_height);
    float height = 2.0f * padding + text_height;
    if (min_height > height) height = min_height;
    if (right_height > height) height = right_height;
    return height;
}

float PageScrollTarget(const PageScrollInput& in) {
    const float max_scroll = NonNegative(in.max_scroll);
    const float current = std::clamp(NonNegative(in.current_scroll), 0.0f, max_scroll);
    const float view_height = NonNegative(in.view_height);
    const float row_top = NonNegative(in.row_top);
    float row_bottom = NonNegative(in.row_bottom);
    if (row_bottom < row_top) row_bottom = row_top;

    float target = current;
    if (in.first_row) {
        target = 0.0f;
    } else if (in.last_row) {
        target = max_scroll;
    } else if (view_height > 0.0f) {
        if (row_top < current) {
            target = row_top;
        } else if (row_bottom > current + view_height) {
            target = row_bottom - view_height;
        }
    }
    return std::clamp(target, 0.0f, max_scroll);
}

ContentRect ScreenRectToContent(const ScreenRectInput& in) {
    const float offset = in.current_scroll - in.page_content_top;
    return {in.screen_top + offset, in.screen_bottom + offset};
}

bool FieldEditBegin(FieldEdit& state, unsigned int id, int frame) {
    if (state.editing && state.frame < frame - 1) state.editing = false;
    if (state.leave.id != 0 && state.leave.frame < frame - 1) state.leave = FieldLeave{};
    if (state.id != id) return false;
    state.frame = frame;
    return true;
}

bool FieldEditOwnedBy(const FieldEdit& state, unsigned int id) { return state.id == id; }

bool FieldEditEditing(const FieldEdit& state, int frame) {
    return state.editing && (state.frame == frame || state.frame == frame - 1);
}

void FieldEditStart(FieldEdit& state, unsigned int id, int frame, const char* text) {
    if (state.id != id && state.editing) {
        state.leave.id = state.id;
        state.leave.frame = frame;
        std::snprintf(state.leave.text, sizeof state.leave.text, "%s", state.text);
    } else {
        state.leave = FieldLeave{};
    }
    state.id = id;
    state.frame = frame;
    state.editing = true;
    state.error = false;
    if (text != nullptr) {
        std::snprintf(state.text, sizeof state.text, "%s", text);
    } else {
        state.text[0] = '\0';
    }
}

void FieldEditEnd(FieldEdit& state, bool error) {
    state.editing = false;
    state.error = error;
}

bool FieldEditTakeLeaving(FieldEdit& state, unsigned int id, int frame, char* line, size_t size) {
    if (state.leave.id == 0 || state.leave.id != id) return false;
    if (state.leave.frame < frame - 1) {
        state.leave = FieldLeave{};
        return false;
    }
    if (line != nullptr && size > 0) std::snprintf(line, size, "%s", state.leave.text);
    state.leave = FieldLeave{};
    return true;
}

void FieldEditCancel(FieldEdit& state) {
    FieldEditEnd(state, false);
    state.leave = FieldLeave{};
}

float ProgressFraction(float fraction) {
    if (!std::isfinite(fraction) || fraction < 0.0f) return 0.0f;
    if (fraction > 1.0f) return 1.0f;
    return fraction;
}

ProgressSpan IndeterminateSpan(float seconds) {
    if (!std::isfinite(seconds) || seconds < 0.0f) seconds = 0.0f;
    const float period = kProgressPeriodSeconds;
    float phase = std::fmod(seconds, period);
    if (phase < 0.0f) phase += period;
    phase /= period;
    const float start = phase * (1.0f - kProgressSpan);
    return {start, start + kProgressSpan};
}

float PrepareFadeAlpha(int elapsed_ms, bool reduce_motion) {
    if (reduce_motion || elapsed_ms >= kPrepareFadeMs) return 0.0f;
    if (elapsed_ms <= 0) return 1.0f;
    return 1.0f - static_cast<float>(elapsed_ms) / static_cast<float>(kPrepareFadeMs);
}

float ToastAlpha(int since_start_ms, int left_ms, bool reduce_motion) {
    if (reduce_motion) return 1.0f;
    float fade_in = 1.0f;
    float fade_out = 1.0f;
    if (since_start_ms < 0) since_start_ms = 0;
    if (left_ms < 0) left_ms = 0;
    if (since_start_ms < kToastFadeInMs) fade_in = static_cast<float>(since_start_ms) / static_cast<float>(kToastFadeInMs);
    if (left_ms < kToastFadeOutMs) fade_out = static_cast<float>(left_ms) / static_cast<float>(kToastFadeOutMs);
    const float alpha = fade_in < fade_out ? fade_in : fade_out;
    if (alpha < 0.0f) return 0.0f;
    if (alpha > 1.0f) return 1.0f;
    return alpha;
}

float FollowStep(float value, float target, float dt, float tau) {
    if (!std::isfinite(value) || !std::isfinite(target)) return target;
    if (!std::isfinite(tau) || tau <= 0.0f) return target;
    if (!std::isfinite(dt) || dt <= 0.0f) return value;
    const float factor = 1.0f - std::exp(-dt / tau);
    return value + (target - value) * factor;
}

} // namespace md3

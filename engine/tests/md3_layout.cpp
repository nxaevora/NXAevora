// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The layout rules of the settings rows and page scroll (md3_layout.h). Every
// expected value comes from the decisions of the display layout brief.

#include <cmath>
#include <cstdio>
#include <cstring>

#include "nx/gpu/vk/md3/md3_layout.h"

namespace {

constexpr double kTolerance = 1e-4;

bool Near(const char* name, double actual, double expected) {
    const double diff = std::fabs(actual - expected);
    if (!(diff <= kTolerance)) { // a NaN result fails too
        std::printf("FAIL %s: got %.6f, expected %.6f (tolerance %.1e)\n", name, actual, expected,
                    kTolerance);
        return false;
    }
    return true;
}

struct ColumnCase {
    const char* name;
    md3::TextColumnInput in;
    double expected;
};

const ColumnCase kColumnCases[] = {
    // 1000 - 2 x 16 row padding - 22 icon slot - 240 right part - 16 gap = 690.
    {"text column", {1000.0f, 16.0f, 22.0f, 240.0f, 16.0f}, 690.0},
    // The right part is wider than the row: the width is 0, not negative.
    {"right wider than row", {1000.0f, 16.0f, 22.0f, 2000.0f, 16.0f}, 0.0},
    // 1000 - 0 padding - 22 icon slot - 0 right part - 16 gap = 962.
    {"no right part", {1000.0f, 0.0f, 22.0f, 0.0f, 16.0f}, 962.0},
    // A negative size counts as 0: 1000 - 32 - 22 - 0 - 16 = 930.
    {"negative right part", {1000.0f, 16.0f, 22.0f, -240.0f, 16.0f}, 930.0},
    // A negative padding counts as 0: 1000 - 0 - 22 - 240 - 16 = 722.
    {"negative padding", {1000.0f, -16.0f, 22.0f, 240.0f, 16.0f}, 722.0},
    {"zero row width", {0.0f, 16.0f, 22.0f, 240.0f, 16.0f}, 0.0},
};

struct HeightCase {
    const char* name;
    md3::RowHeightInput in;
    double expected;
};

const HeightCase kHeightCases[] = {
    // 2 x 16 padding + 32 text = 64, the two-line height is also 64.
    {"short text keeps the two-line height", {32.0f, 16.0f, 64.0f, 0.0f}, 64.0},
    // 2 x 20 padding + (16 label + 2 gap + 5 x 20 text) = 158.
    {"five lines grow the row", {118.0f, 20.0f, 64.0f, 0.0f}, 158.0},
    // A right part taller than the text and the minimum sets the height.
    {"right part taller", {32.0f, 16.0f, 64.0f, 200.0f}, 200.0},
    // 2 x 16 padding + 0 text = 32, below the one-line height of 48.
    {"no text keeps the one-line height", {0.0f, 16.0f, 48.0f, 0.0f}, 48.0},
    // A negative text height counts as 0, so the one-line height wins.
    {"negative text", {-32.0f, 16.0f, 48.0f, 0.0f}, 48.0},
};

struct ScrollCase {
    const char* name;
    md3::PageScrollInput in;
    double expected;
};

const ScrollCase kScrollCases[] = {
    // The first row goes to 0 even when the row is visible at scroll 50.
    {"first row", {100.0f, 180.0f, 100.0f, 50.0f, 500.0f, true, false}, 0.0},
    // The last row goes to the maximum.
    {"last row", {400.0f, 480.0f, 100.0f, 100.0f, 500.0f, false, true}, 500.0},
    // A middle row above the view (visible 200..300) scrolls to its top.
    {"row above view", {120.0f, 160.0f, 100.0f, 200.0f, 500.0f, false, false}, 120.0},
    // A middle row below the view (visible 100..200) puts its bottom at 340 - 100.
    {"row below view", {300.0f, 340.0f, 100.0f, 100.0f, 500.0f, false, false}, 240.0},
    // A middle row fully visible (visible 100..200) keeps the scroll.
    {"row visible", {130.0f, 180.0f, 100.0f, 100.0f, 500.0f, false, false}, 100.0},
    // 640 - 100 = 540, clamped to the maximum of 500.
    {"clamped to maximum", {600.0f, 640.0f, 100.0f, 0.0f, 500.0f, false, false}, 500.0},
    // The row starts at the view top, so the target stays at 0.
    {"clamped to zero", {0.0f, 60.0f, 100.0f, 10.0f, 500.0f, false, false}, 0.0},
    // A view height of 0 keeps the clamped current scroll.
    {"zero view height", {300.0f, 340.0f, 0.0f, 30.0f, 500.0f, false, false}, 30.0},
    // A maximum of 0 gives 0 for the last row.
    {"zero maximum", {400.0f, 480.0f, 100.0f, 0.0f, 0.0f, false, true}, 0.0},
    // A bottom above the top counts as the top: 200 is below the view of 0..100.
    {"bottom above top", {200.0f, 150.0f, 100.0f, 0.0f, 500.0f, false, false}, 100.0},
};

struct ContentCase {
    const char* name;
    md3::ScreenRectInput in;
    md3::ContentRect expected;
};

const ContentCase kContentCases[] = {
    // Inside the view at scroll 40: 300 - 100 + 40 = 240, 340 - 100 + 40 = 280.
    {"rect inside the view", {300.0f, 340.0f, 100.0f, 40.0f}, {240.0f, 280.0f}},
    // Above the view at scroll 200: 50 - 100 + 200 = 150, 90 - 100 + 200 = 190.
    {"rect above the view", {50.0f, 90.0f, 100.0f, 200.0f}, {150.0f, 190.0f}},
    // Below the view at scroll 0: 500 - 100 + 0 = 400, 540 - 100 + 0 = 440.
    {"rect below the view", {500.0f, 540.0f, 100.0f, 0.0f}, {400.0f, 440.0f}},
    // With a non-zero scroll: 300 - 80 + 60 = 280, 340 - 80 + 60 = 320.
    {"rect with a non-zero scroll", {300.0f, 340.0f, 80.0f, 60.0f}, {280.0f, 320.0f}},
};

// The fallback rect of a nav item below the view: its content bottom 640 goes
// to the view bottom at 540, and the maximum of 500 clamps it.
bool ConvertedScrollCase() {
    const md3::ContentRect rect = md3::ScreenRectToContent({660.0f, 700.0f, 100.0f, 40.0f});
    const float target =
        md3::PageScrollTarget({rect.top, rect.bottom, 100.0f, 40.0f, 500.0f, false, false});
    return Near("converted row below view", target, 500.0);
}

// The field edit state of the number and text fields. The expected values come
// from decisions 1 to 4 of the Debug page brief.
bool FieldEditCases() {
    const unsigned int field_a = 101;
    const unsigned int field_b = 102;

    {
        // Field A starts an edit, then nine other field ids draw in the same
        // frame: A still edits and keeps its line, because only the owner has
        // the state.
        md3::FieldEdit edit{};
        md3::FieldEditStart(edit, field_a, 1, "line-a");
        for (int i = 0; i < 9; ++i) {
            const unsigned int other = field_b + static_cast<unsigned int>(i);
            if (md3::FieldEditBegin(edit, other, 1)) {
                std::printf("FAIL nine fields: %u took the edit\n", other);
                return false;
            }
        }
        if (!md3::FieldEditBegin(edit, field_a, 1)) {
            std::printf("FAIL nine fields: A lost the state\n");
            return false;
        }
        if (!edit.editing || std::strcmp(edit.text, "line-a") != 0) {
            std::printf("FAIL nine fields: A lost the edit or the line\n");
            return false;
        }
    }

    {
        // A second field that starts an edit takes the state, so A is not
        // editing and its line is gone.
        md3::FieldEdit edit{};
        md3::FieldEditStart(edit, field_a, 1, "line-a");
        md3::FieldEditStart(edit, field_b, 1, "line-b");
        if (md3::FieldEditOwnedBy(edit, field_a) || !md3::FieldEditOwnedBy(edit, field_b)) {
            std::printf("FAIL second field: the state did not move\n");
            return false;
        }
        if (!edit.editing || std::strcmp(edit.text, "line-b") != 0) {
            std::printf("FAIL second field: the edit or the line did not move\n");
            return false;
        }
    }

    {
        // A field that the page did not draw in the last frame loses its edit.
        md3::FieldEdit edit{};
        md3::FieldEditStart(edit, field_a, 1, "line-a");
        md3::FieldEditBegin(edit, field_a, 2);
        if (!edit.editing) {
            std::printf("FAIL missing frame: the edit ended too early\n");
            return false;
        }
        md3::FieldEditBegin(edit, field_a, 4);
        if (edit.editing) {
            std::printf("FAIL missing frame: the edit survived a missing frame\n");
            return false;
        }
    }

    {
        // The error stays with the owner after the edit ends and goes when
        // another field starts an edit.
        md3::FieldEdit edit{};
        md3::FieldEditStart(edit, field_a, 1, "12");
        md3::FieldEditEnd(edit, true);
        if (edit.editing || !edit.error || !md3::FieldEditOwnedBy(edit, field_a)) {
            std::printf("FAIL error owner: the error did not stay with A\n");
            return false;
        }
        md3::FieldEditBegin(edit, field_a, 2);
        if (!edit.error) {
            std::printf("FAIL error owner: the error went at the next draw\n");
            return false;
        }
        md3::FieldEditStart(edit, field_b, 3, "34");
        if (edit.error || md3::FieldEditOwnedBy(edit, field_a)) {
            std::printf("FAIL error owner: the error survived a new edit\n");
            return false;
        }
    }

    return true;
}

// The leaving entry of a field that a take-over replaced (decisions 1 to 5 of
// the field edit brief).
bool FieldLeaveCases() {
    const unsigned int field_a = 201;
    const unsigned int field_b = 202;
    const unsigned int field_c = 203;
    char line[md3::kTextFieldMax];

    {
        // B takes the state in the frame of A's edit, so B owns it and A can
        // take its own line one time.
        md3::FieldEdit edit{};
        md3::FieldEditStart(edit, field_a, 1, "line-a");
        md3::FieldEditStart(edit, field_b, 1, "line-b");
        if (!md3::FieldEditOwnedBy(edit, field_b) || !edit.editing) {
            std::printf("FAIL leaving take: B does not own the state\n");
            return false;
        }
        if (!md3::FieldEditTakeLeaving(edit, field_a, 1, line, sizeof line)) {
            std::printf("FAIL leaving take: A cannot take its line\n");
            return false;
        }
        if (std::strcmp(line, "line-a") != 0) {
            std::printf("FAIL leaving take: A took '%s'\n", line);
            return false;
        }
        if (md3::FieldEditTakeLeaving(edit, field_a, 1, line, sizeof line)) {
            std::printf("FAIL leaving take: the entry survived the first take\n");
            return false;
        }
    }

    {
        // A does not edit when B starts, so there is no leaving entry for A.
        md3::FieldEdit edit{};
        md3::FieldEditStart(edit, field_a, 1, "line-a");
        md3::FieldEditEnd(edit, false);
        md3::FieldEditStart(edit, field_b, 1, "line-b");
        if (md3::FieldEditTakeLeaving(edit, field_a, 1, line, sizeof line)) {
            std::printf("FAIL leaving idle: a stale entry for A\n");
            return false;
        }
    }

    {
        // The entry is valid in the next frame and gone two frames after.
        md3::FieldEdit edit{};
        md3::FieldEditStart(edit, field_a, 1, "line-a");
        md3::FieldEditStart(edit, field_b, 1, "line-b");
        if (!md3::FieldEditTakeLeaving(edit, field_a, 2, line, sizeof line)) {
            std::printf("FAIL leaving next frame: the entry went too early\n");
            return false;
        }
        md3::FieldEditStart(edit, field_a, 1, "line-a");
        md3::FieldEditStart(edit, field_b, 1, "line-b");
        if (md3::FieldEditTakeLeaving(edit, field_a, 3, line, sizeof line)) {
            std::printf("FAIL leaving two frames: the entry survived\n");
            return false;
        }
    }

    {
        // A different id cannot take A's line, and A keeps the entry.
        md3::FieldEdit edit{};
        md3::FieldEditStart(edit, field_a, 1, "line-a");
        md3::FieldEditStart(edit, field_b, 1, "line-b");
        if (md3::FieldEditTakeLeaving(edit, field_c, 1, line, sizeof line)) {
            std::printf("FAIL leaving owner: another id took the line\n");
            return false;
        }
        if (!md3::FieldEditTakeLeaving(edit, field_a, 1, line, sizeof line)) {
            std::printf("FAIL leaving owner: A lost the entry to another id\n");
            return false;
        }
    }

    {
        // CancelTextEditing clears the leaving entry as well as the edit.
        md3::FieldEdit edit{};
        md3::FieldEditStart(edit, field_a, 1, "line-a");
        md3::FieldEditStart(edit, field_b, 1, "line-b");
        md3::FieldEditCancel(edit);
        if (edit.editing || edit.error) {
            std::printf("FAIL leaving cancel: the edit survived\n");
            return false;
        }
        if (md3::FieldEditTakeLeaving(edit, field_a, 1, line, sizeof line)) {
            std::printf("FAIL leaving cancel: the entry survived\n");
            return false;
        }
    }

    return true;
}

// The progress bar and prepare fade rules (the p75-r3a-1 brief): the
// fraction clamp, the indeterminate span and the fade alpha.
bool ProgressCases() {
    // A fraction below 0 or a NaN gives 0, above 1 gives 1, and a value inside
    // stays as it is.
    if (!Near("fraction below 0", md3::ProgressFraction(-0.5f), 0.0)) return false;
    if (!Near("fraction above 1", md3::ProgressFraction(1.5f), 1.0)) return false;
    if (!Near("fraction NaN", md3::ProgressFraction(std::nanf("")), 0.0)) return false;
    if (!Near("fraction inside", md3::ProgressFraction(0.25f), 0.25)) return false;

    // The span stays inside 0..1, start <= end, and one period later it is the
    // same.
    for (float seconds = 0.0f; seconds < md3::kProgressPeriodSeconds; seconds += 0.05f) {
        const md3::ProgressSpan span = md3::IndeterminateSpan(seconds);
        if (!(span.start >= 0.0f && span.start <= 1.0f && span.end >= 0.0f && span.end <= 1.0f &&
              span.start <= span.end)) {
            std::printf("FAIL indeterminate span at %.2f s: %.4f..%.4f\n", seconds, span.start, span.end);
            return false;
        }
        const md3::ProgressSpan later = md3::IndeterminateSpan(seconds + md3::kProgressPeriodSeconds);
        if (!Near("span one period later start", later.start, span.start) ||
            !Near("span one period later end", later.end, span.end)) {
            return false;
        }
    }

    // The span has a width above 0 and moves between two times in one period.
    const md3::ProgressSpan span_a = md3::IndeterminateSpan(0.0f);
    const md3::ProgressSpan span_b = md3::IndeterminateSpan(0.5f);
    if (!(span_a.end - span_a.start > 0.0f) || !(span_b.end - span_b.start > 0.0f)) {
        std::printf("FAIL indeterminate span has no width\n");
        return false;
    }
    if (!(std::fabs(span_a.start - span_b.start) > 0.0)) {
        std::printf("FAIL indeterminate span does not move between 0.0 s and 0.5 s\n");
        return false;
    }

    // The fade: 1 at the start, 0 at and after 300 ms, and 0 at once with
    // reduce motion on.
    if (!Near("fade start", md3::PrepareFadeAlpha(0, false), 1.0)) return false;
    if (!Near("fade mid", md3::PrepareFadeAlpha(150, false), 0.5)) return false;
    if (!Near("fade at end", md3::PrepareFadeAlpha(300, false), 0.0)) return false;
    if (!Near("fade after end", md3::PrepareFadeAlpha(400, false), 0.0)) return false;
    if (!Near("fade reduce motion", md3::PrepareFadeAlpha(0, true), 0.0)) return false;
    return true;
}

// The toast's fade (the p75-r3a-2 brief): linear in over 150 ms, linear out
// over the last 150 ms, and 1 for all of it with reduce motion on.
bool ToastCases() {
    if (!Near("toast start", md3::ToastAlpha(0, 3000, false), 0.0)) return false;
    if (!Near("toast 75 in", md3::ToastAlpha(75, 2925, false), 0.5)) return false;
    if (!Near("toast middle", md3::ToastAlpha(1500, 1500, false), 1.0)) return false;
    if (!Near("toast 75 left", md3::ToastAlpha(2925, 75, false), 0.5)) return false;
    if (!Near("toast end", md3::ToastAlpha(3000, 0, false), 0.0)) return false;
    if (!Near("toast reduce motion start", md3::ToastAlpha(0, 3000, true), 1.0)) return false;
    if (!Near("toast reduce motion end", md3::ToastAlpha(3000, 0, true), 1.0)) return false;
    return true;
}

// The bar follow (the p75-r3a-1-follow-up bar fix): one step moves
// 1 - exp(-dt / tau) of the gap, so a target that changes each frame still
// moves.
bool FollowCases() {
    if (!Near("follow one step", md3::FollowStep(0.0f, 1.0f, 0.1f, 0.1f), 0.6321205588285577)) return false;
    if (!Near("follow no time", md3::FollowStep(0.2f, 0.9f, 0.0f, 0.1f), 0.2)) return false;
    if (!Near("follow no tau", md3::FollowStep(0.2f, 0.9f, 0.1f, 0.0f), 0.9)) return false;
    float value = 0.0f;
    for (int i = 0; i < 200; ++i) value = md3::FollowStep(value, 1.0f, 0.05f, 0.1f);
    if (!(value > 0.999)) {
        std::printf("FAIL follow does not reach its target: %.6f\n", value);
        return false;
    }
    return true;
}

} // namespace

int main() {
    for (const ColumnCase& test : kColumnCases) {
        if (!Near(test.name, md3::TextColumnWidth(test.in), test.expected)) return 1;
    }
    for (const HeightCase& test : kHeightCases) {
        if (!Near(test.name, md3::SettingsRowHeight(test.in), test.expected)) return 1;
    }
    for (const ScrollCase& test : kScrollCases) {
        if (!Near(test.name, md3::PageScrollTarget(test.in), test.expected)) return 1;
    }
    for (const ContentCase& test : kContentCases) {
        const md3::ContentRect got = md3::ScreenRectToContent(test.in);
        if (!Near(test.name, got.top, test.expected.top)) return 1;
        if (!Near(test.name, got.bottom, test.expected.bottom)) return 1;
    }
    if (!ConvertedScrollCase()) return 1;
    if (!FieldEditCases()) return 1;
    if (!FieldLeaveCases()) return 1;
    if (!ProgressCases()) return 1;
    if (!ToastCases()) return 1;
    if (!FollowCases()) return 1;

    std::printf("md3_layout_test: all cases passed\n");
    return 0;
}

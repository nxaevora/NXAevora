/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "nx/runtime/platform/prepare_screen.h"
#include <stdio.h>
#include <string.h>

/* the seconds a step has left at its pace so far: spent_ms on done of total, rounded up. -1 before a second of it or
   before any of it is done */
static int64_t seconds_left(uint64_t spent_ms, uint64_t done, uint64_t total) {
    if (!done || spent_ms < 1000 || done > total) return -1;
    return (int64_t)((spent_ms * (total - done) / done + 999) / 1000);
}

/* a step as kept: its own copy of the label */
typedef struct {
    char label[SNX_PREPARE_LABEL_SIZE], detail[SNX_PREPARE_DETAIL_SIZE];
    uint32_t value, total;
    uint64_t started_ms;
    int done;
} Row;
static struct {
    char name[SNX_PREPARE_NAME_SIZE];
    Row row[SNX_PREPARE_STEPS];
    char note[SNX_PREPARE_NOTES][SNX_PREPARE_NOTE_SIZE];
    int notes;
    int rows; /* 0: not shown */
    uint64_t now_ms;
} g_prepare_screen;

void prepare_screen_set(const char* name, const SnxPrepareStep* steps, int n,
                        const char (*notes)[SNX_PREPARE_NOTE_SIZE], int nnotes, uint64_t now_ms) {
    int i, from;
    g_prepare_screen.rows = n < 0 || !steps ? 0 : n > SNX_PREPARE_STEPS ? SNX_PREPARE_STEPS : n;
    if (!g_prepare_screen.rows) return;
    g_prepare_screen.now_ms = now_ms;
    snprintf(g_prepare_screen.name, sizeof g_prepare_screen.name, "%s", name ? name : "");
    /* the newest, when there are more than the screen keeps */
    from = !notes || nnotes < 0 ? 0 : nnotes > SNX_PREPARE_NOTES ? nnotes - SNX_PREPARE_NOTES : 0;
    g_prepare_screen.notes = !notes || nnotes < 0 ? 0 : nnotes - from;
    for (i = 0; i < g_prepare_screen.notes; ++i)
        snprintf(g_prepare_screen.note[i], sizeof g_prepare_screen.note[i], "%s", notes[from + i]);
    for (i = 0; i < g_prepare_screen.rows; ++i) {
        Row* r = &g_prepare_screen.row[i];
        snprintf(r->label, sizeof r->label, "%s", steps[i].label ? steps[i].label : "");
        snprintf(r->detail, sizeof r->detail, "%s", steps[i].detail);
        r->value = steps[i].value;
        r->total = steps[i].total;
        r->started_ms = steps[i].started_ms;
        r->done = steps[i].done;
    }
}
int prepare_screen_shown(void) { return g_prepare_screen.rows > 0; }

void prepare_screen_copy(SnxPrepareCopy* out) {
    int i;
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->shown = g_prepare_screen.rows > 0;
    out->now_ms = g_prepare_screen.now_ms;
    if (!out->shown) return;
    out->count = g_prepare_screen.rows;
    snprintf(out->name, sizeof out->name, "%s", g_prepare_screen.name);
    if (g_prepare_screen.notes > 0)
        snprintf(out->note, sizeof out->note, "%s", g_prepare_screen.note[g_prepare_screen.notes - 1]);
    for (i = 0; i < out->count; ++i) {
        SnxPrepareStepCopy* d = &out->step[i];
        const Row* r = &g_prepare_screen.row[i];
        snprintf(d->label, sizeof d->label, "%s", r->label);
        snprintf(d->detail, sizeof d->detail, "%s", r->detail);
        d->value = r->value;
        d->total = r->total;
        d->started_ms = r->started_ms;
        d->done = r->done;
    }
}

void prepare_screen_model(const SnxPrepareCopy* copy, SnxPrepareModel* out) {
    int i, current = -1, active;
    const SnxPrepareStepCopy* r;
    uint64_t spent, done;
    int64_t left;
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->current = -1;
    out->fraction = -1.0f;
    if (!copy || !copy->shown || copy->count <= 0) return;
    out->count = copy->count > SNX_PREPARE_STEPS ? SNX_PREPARE_STEPS : copy->count;
    snprintf(out->name, sizeof out->name, "%s", copy->name);
    for (i = 0; i < out->count; ++i) out->step[i] = copy->step[i];
    for (i = 0; i < out->count; ++i)
        if (!copy->step[i].done) {
            current = i;
            break;
        }
    out->current = current;
    for (i = 0; i < out->count; ++i)
        out->chip[i] = copy->step[i].done ? SNX_PREPARE_CHIP_DONE
                      : i == current      ? SNX_PREPARE_CHIP_WORK
                                          : SNX_PREPARE_CHIP_WAIT;
    /* the bar and the texts show the first step not done, or the last one once every step is */
    active = current >= 0 ? current : out->count - 1;
    r = &copy->step[active];
    if (r->total) {
        float fraction = (float)r->value / (float)r->total;
        snprintf(out->count_text, sizeof out->count_text, "%u / %u", (unsigned)r->value, (unsigned)r->total);
        if (fraction < 0.0f) fraction = 0.0f;
        if (fraction > 1.0f) fraction = 1.0f;
        out->fraction = fraction;
        done = r->value < r->total ? r->value : r->total;
        spent = copy->now_ms > r->started_ms ? copy->now_ms - r->started_ms : 0;
        left = seconds_left(spent, done, r->total);
        if (left >= 0)
            snprintf(out->left_text, sizeof out->left_text, "about %u:%02u left", (unsigned)(left / 60),
                     (unsigned)(left % 60));
    }
    snprintf(out->note, sizeof out->note, "%s", copy->note);
}

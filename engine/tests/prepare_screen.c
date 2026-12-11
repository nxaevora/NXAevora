/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The prepare screen's state copy and pure model (runtime/platform/prepare_screen.c): the current step, the chips,
   the fraction, the count and time left texts, the newest note, and the copy when the screen is hidden. The expected
   values come from the decisions of the p75-r3a-1 brief, not from the code under test. */
#include "nx/runtime/platform/prepare_screen.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int near(float actual, float expected) {
    float diff = actual - expected;
    if (diff < 0.0f) diff = -diff;
    return diff < 1e-5f;
}

int main(void) {
    static char notes[2][SNX_PREPARE_NOTE_SIZE];
    SnxPrepareStep steps[3];
    SnxPrepareCopy copy;
    SnxPrepareModel model;

    /* hidden before any update */
    prepare_screen_set(NULL, NULL, 0, NULL, 0, 0);
    assert(!prepare_screen_shown());
    prepare_screen_copy(&copy);
    assert(!copy.shown);

    memset(steps, 0, sizeof steps);
    steps[0].label = "ONE";
    steps[0].value = steps[0].total = 10;
    steps[0].done = 1;
    steps[0].started_ms = 1000;
    steps[1].label = "TWO";
    steps[1].value = 5;
    steps[1].total = 20;
    steps[1].done = 0;
    steps[1].started_ms = 1000;
    steps[2].label = "THREE";
    steps[2].value = 0;
    steps[2].total = 4;
    steps[2].done = 0;
    snprintf(notes[0], sizeof notes[0], "%s", "old");
    snprintf(notes[1], sizeof notes[1], "%s", "new");
    prepare_screen_set("GAME", steps, 3, (const char (*)[SNX_PREPARE_NOTE_SIZE])notes, 2, 11000);
    assert(prepare_screen_shown());

    /* the copy: the newest note, the steps and the name, without a pointer to the state */
    prepare_screen_copy(&copy);
    assert(copy.shown && copy.count == 3 && !strcmp(copy.name, "GAME"));
    assert(!strcmp(copy.note, "new"));
    assert(!strcmp(copy.step[1].label, "TWO") && copy.step[1].value == 5 && copy.step[1].total == 20);

    prepare_screen_model(&copy, &model);
    assert(model.count == 3);
    assert(model.current == 1); /* the first step not done */
    assert(model.chip[0] == SNX_PREPARE_CHIP_DONE);
    assert(model.chip[1] == SNX_PREPARE_CHIP_WORK);
    assert(model.chip[2] == SNX_PREPARE_CHIP_WAIT);
    assert(near(model.fraction, 0.25f));
    assert(!strcmp(model.count_text, "5 / 20"));
    /* 10 s spent for 5 of 20: 15 remain at that pace, 30 s */
    assert(!strcmp(model.left_text, "about 0:30 left"));
    assert(!strcmp(model.note, "new"));

    /* all done: no current step, every chip done, the last step's full fraction */
    steps[1].done = 1;
    steps[2].done = 1;
    steps[2].value = 4;
    prepare_screen_set("GAME", steps, 3, NULL, 0, 12000);
    prepare_screen_copy(&copy);
    prepare_screen_model(&copy, &model);
    assert(model.current == -1);
    assert(model.chip[0] == SNX_PREPARE_CHIP_DONE && model.chip[1] == SNX_PREPARE_CHIP_DONE &&
           model.chip[2] == SNX_PREPARE_CHIP_DONE);
    assert(near(model.fraction, 1.0f));

    /* a total of 0: indeterminate, the count text is empty */
    steps[2].total = 0;
    steps[2].value = 0;
    prepare_screen_set("GAME", steps, 3, NULL, 0, 12000);
    prepare_screen_copy(&copy);
    prepare_screen_model(&copy, &model);
    assert(model.fraction < 0.0f);
    assert(!strcmp(model.count_text, ""));

    /* hidden again: the copy says so and the model has nothing to draw */
    prepare_screen_set(NULL, NULL, 0, NULL, 0, 0);
    assert(!prepare_screen_shown());
    prepare_screen_copy(&copy);
    assert(!copy.shown);
    prepare_screen_model(&copy, &model);
    assert(model.count == 0 && model.current == -1 && model.fraction < 0.0f);

    printf("prepare_screen_test: all cases passed\n");
    return 0;
}

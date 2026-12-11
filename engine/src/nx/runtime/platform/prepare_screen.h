/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The screen of the shaders prepared before the game starts (main.c's prepare_wait): its state, the plain copy that
   the render thread takes under ui_lock, and the pure model that the engine ImGui view draws (prepare_view.cpp). */
#ifndef SNX_PREPARE_SCREEN_H
#define SNX_PREPARE_SCREEN_H
#include <stdint.h>

#define SNX_PREPARE_NOTES      48
#define SNX_PREPARE_NOTE_SIZE  256 /* a line's bytes */
#define SNX_PREPARE_STEPS      4
#define SNX_PREPARE_NAME_SIZE  96
#define SNX_PREPARE_LABEL_SIZE 32
#define SNX_PREPARE_DETAIL_SIZE 64
#define SNX_PREPARE_TEXT_SIZE  32 /* the count and the time left texts */

typedef struct {
    const char* label; /* NULL for none */
    char detail[SNX_PREPARE_DETAIL_SIZE];
    uint32_t value, total; /* total 0: no progress to show */
    uint64_t started_ms;   /* when it began, for the time left */
    int done;
} SnxPrepareStep;

/* a step as kept for the render thread */
typedef struct {
    char label[SNX_PREPARE_LABEL_SIZE];
    char detail[SNX_PREPARE_DETAIL_SIZE];
    uint32_t value, total;
    uint64_t started_ms;
    int done;
} SnxPrepareStepCopy;

/* the screen's state at one moment, under ui_lock: the game's name, the steps, the newest note, whether it shows, and
   the time of that update */
typedef struct {
    SnxPrepareStepCopy step[SNX_PREPARE_STEPS];
    int count;
    char name[SNX_PREPARE_NAME_SIZE];
    char note[SNX_PREPARE_NOTE_SIZE];
    int shown;
    uint64_t now_ms;
} SnxPrepareCopy;

/* what each step chip shows */
enum { SNX_PREPARE_CHIP_WAIT, SNX_PREPARE_CHIP_WORK, SNX_PREPARE_CHIP_DONE };

/* the drawn page from the copy, with no ImGui: the game's name, the steps with the first one not done, each chip, the
   bar's fraction (0..1, -1 when the total is 0), the count and time left texts, and the newest note */
typedef struct {
    char name[SNX_PREPARE_NAME_SIZE];
    SnxPrepareStepCopy step[SNX_PREPARE_STEPS];
    int count;
    int current; /* the first step not done, -1 when every step is done or the copy is empty */
    int chip[SNX_PREPARE_STEPS];
    float fraction;
    char count_text[SNX_PREPARE_TEXT_SIZE];
    char left_text[SNX_PREPARE_TEXT_SIZE];
    char note[SNX_PREPARE_NOTE_SIZE];
} SnxPrepareModel;

#ifdef __cplusplus
extern "C" {
#endif

/* The screen as it is now: the game's name, a row for each of the n steps, the latest lines of the work (notes, oldest
   first: the newest SNX_PREPARE_NOTES are kept), and now_ms, a monotonic clock's. n 0 hides the screen. Under ui_lock;
   the strings are copied, NULL ones as "" */
void prepare_screen_set(const char* name, const SnxPrepareStep* steps, int n,
                        const char (*notes)[SNX_PREPARE_NOTE_SIZE], int nnotes, uint64_t now_ms);
/* whether it is up (under ui_lock) */
int prepare_screen_shown(void);
/* the state into out, for the render thread: a plain struct, no pointer to this file's state. Under ui_lock */
void prepare_screen_copy(SnxPrepareCopy* out);
/* the page from the copy: every value that the view draws, computed from the copy alone */
void prepare_screen_model(const SnxPrepareCopy* copy, SnxPrepareModel* out);

#ifdef __cplusplus
}
#endif
#endif

/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The on-screen controls (runtime/platform/vpad.c): what fingers on them press, edit mode, the .ini keys, the copy */
#include "nx/runtime/platform/vpad.h"
#include <assert.h>
#include <stdarg.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ui.c's lock, without the platform layer */
#include "nx/runtime/platform/plat.h"
void pm_lock(PMutex* m) { (void)m; }
void pm_unlock(PMutex* m) { (void)m; }

/* ui.c's warning for a picture that does not draw */
/* vpad.c's check of settings.txt's keys against its controls: a mismatch fails the test */
void fatal(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    abort();
}
/* settings.txt's Display table, which holds showcase_corner, names options.c's setter of the game's language */
void options_language_set(const IniOpt* o, const char* v) {
    (void)o;
    (void)v;
}
static char logged[256]; /* the last line logged */
void logf_(int lvl, const char* fmt, ...) {
    va_list ap;
    (void)lvl;
    va_start(ap, fmt);
    vsnprintf(logged, sizeof logged, fmt, ap);
    va_end(ap);
}

static const int safe[4] = {0, 0, 2000, 1000};
static char stored_key[64], stored_value[64];
static int stores;
static void store(const char* key, const char* value) {
    snprintf(stored_key, sizeof stored_key, "%s", key);
    snprintf(stored_value, sizeof stored_value, "%s", value);
    ++stores;
}
/* a control's middle on safe, as box() puts it */
static float mx(int c) { return (float)safe[0] + vpad_config()->at[c].x * (float)safe[2]; }
static float my(int c) { return (float)safe[1] + vpad_config()->at[c].y * (float)safe[3]; }
static u64 buttons(i32 sticks[4]) {
    u64 b;
    i32 s[4];
    vpad_state(&b, sticks ? sticks : s);
    return b;
}
static SnxVpadCopy copy;
static void snapshot(void) { vpad_copy(&copy, safe); }

int main(void) {
    SnxVpadConfig d;
    i32 st[4];
    vpad_set_store(store);
    vpad_defaults(&d);
    assert(g_settings.controls_scale == 50 && g_settings.controls_opacity == 100 && g_settings.relative_stick_center &&
           g_settings.d_pad_slide && g_settings.haptics && !g_settings.snap_to_grid);
    /* off, nothing is taken nor shown */
    assert(vpad_ini("controls", "0") && !g_settings.show_controls && !vpad_shown());
    assert(!vpad_down(1, mx(SNX_VPAD_A), my(SNX_VPAD_A), safe));
    snapshot();
    assert(!copy.shown);
    assert(vpad_ini("controls", "1") && g_settings.show_controls);

    /* the copy's box is the touch area: a tap in its middle hits that control */
    snapshot();
    assert(copy.shown);
    {
        const SnxVpadControlCopy* a = &copy.control[SNX_VPAD_A];
        const float ax = a->box[0] + a->box[2] * 0.5f, ay = a->box[1] + a->box[3] * 0.5f;
        assert(vpad_down(20, ax, ay, safe) && vpad_up(20));
        buttons(NULL); /* the tap, read once */
    }

    /* The copy box of A is the area where vpad_down hits A. A has free space on its left in the default layout,
       so a tap 0.5 pixel left of the box misses it. inside() has the left and top edges in and the right and
       bottom edges out, so the tap 0.5 pixel right of the left edge hits. A copy box moved by 1 pixel fails here. */
    {
        const SnxVpadControlCopy* a = &copy.control[SNX_VPAD_A];
        float ax = a->box[0], ay = a->box[1] + a->box[3] * 0.5f;
        assert(vpad_down(30, ax + 0.5f, ay, safe));
        snapshot();
        assert(copy.control[SNX_VPAD_A].pressed);
        assert(vpad_up(30));
        buttons(NULL); /* the tap, read once */
        snapshot();
        assert(!copy.control[SNX_VPAD_A].pressed);
        assert(!vpad_down(30, ax - 0.5f, ay, safe));
        assert(!vpad_up(30));
    }

    /* a button held by a finger, then by two; the second lift lets it go. Off the controls, a finger is the game's */
    assert(vpad_down(1, mx(SNX_VPAD_A), my(SNX_VPAD_A), safe) && buttons(NULL) == 1);
    snapshot();
    assert(copy.control[SNX_VPAD_A].pressed);
    assert(vpad_actions() == SNX_VPAD_DO_BUZZ);
    assert(vpad_down(2, mx(SNX_VPAD_A) + 5, my(SNX_VPAD_A), safe) &&
           vpad_down(3, mx(SNX_VPAD_B), my(SNX_VPAD_B), safe));
    assert(buttons(NULL) == 3);
    assert(vpad_up(1) && buttons(NULL) == 3 && vpad_up(2) && buttons(NULL) == 2 && vpad_up(3) && !buttons(NULL));
    assert(!vpad_down(4, 1000, 500, safe) && !vpad_up(4));
    /* a tap let go before the game reads the controls still reaches it, once: a button's and the D-pad's */
    assert(vpad_down(4, mx(SNX_VPAD_A), my(SNX_VPAD_A), safe) && vpad_up(4) && buttons(NULL) == 1 && !buttons(NULL));
    assert(vpad_down(4, mx(SNX_VPAD_DPAD), my(SNX_VPAD_DPAD) + 75, safe) && vpad_up(4)); /* past half its half */
    assert(buttons(NULL) == 1u << 15 && !buttons(NULL));                                 /* down */
    /* and a slide through a direction between two reads: the middle, right, the middle again */
    assert(vpad_down(4, mx(SNX_VPAD_DPAD), my(SNX_VPAD_DPAD), safe) && !buttons(NULL));
    vpad_move(4, mx(SNX_VPAD_DPAD) + 75, my(SNX_VPAD_DPAD), safe);
    vpad_move(4, mx(SNX_VPAD_DPAD), my(SNX_VPAD_DPAD), safe);
    assert(buttons(NULL) == 1u << 14 && !buttons(NULL) && vpad_up(4));
    assert(vpad_down(4, mx(SNX_VPAD_A), my(SNX_VPAD_A), safe));
    vpad_release(); /* the menu opened: what was pressed before is not the game's */
    assert(!buttons(NULL));
    /* the shoulders, the stick buttons, plus and minus: their npad bits */
    assert(vpad_down(5, mx(SNX_VPAD_ZR), my(SNX_VPAD_ZR), safe) && buttons(NULL) == 1u << 9 && vpad_up(5));
    assert(vpad_down(5, mx(SNX_VPAD_L3), my(SNX_VPAD_L3), safe) && buttons(NULL) == 1u << 4 && vpad_up(5));
    assert(vpad_down(5, mx(SNX_VPAD_MINUS), my(SNX_VPAD_MINUS), safe) && buttons(NULL) == 1u << 11 && vpad_up(5));
    /* Home and Capture are no npad buttons: the menu and a screenshot */
    vpad_actions();
    assert(vpad_down(6, mx(SNX_VPAD_HOME), my(SNX_VPAD_HOME), safe) && !buttons(NULL));
    assert(vpad_actions() == (SNX_VPAD_DO_MENU | SNX_VPAD_DO_BUZZ) && vpad_up(6));
    assert(vpad_down(6, mx(SNX_VPAD_CAPTURE), my(SNX_VPAD_CAPTURE), safe) && vpad_actions() & SNX_VPAD_DO_SHOT);
    vpad_up(6);
    /* no buzz with haptics off */
    vpad_ini("controls_haptics", "0");
    vpad_actions();
    assert(vpad_down(7, mx(SNX_VPAD_Y), my(SNX_VPAD_Y), safe) && vpad_up(7) && !vpad_actions());
    assert(buttons(NULL) == 1u << 3 && !buttons(NULL)); /* the tap, read once */
    vpad_ini("controls_haptics", "1");

    /* the D-pad: its middle holds no direction; past half its half, a direction; diagonals; a slide changes it */
    {
        float x = mx(SNX_VPAD_DPAD), y = my(SNX_VPAD_DPAD), half = 0.25f * 1000 / 2;
        assert(vpad_down(8, x, y, safe) && !buttons(NULL));
        vpad_move(8, x + half * 0.6f, y, safe);
        assert(buttons(NULL) == 1u << 14);
        vpad_move(8, x - half * 0.6f, y - half * 0.6f, safe);
        assert(buttons(NULL) == ((1u << 12) | (1u << 13)));
        vpad_ini("controls_dpad_slide", "0");
        vpad_move(8, x, y + half * 0.6f, safe);
        assert(buttons(NULL) == ((1u << 12) | (1u << 13)));
        vpad_ini("controls_dpad_slide", "1");
        vpad_move(8, x, y + half * 0.6f, safe);
        assert(buttons(NULL) == 1u << 15);
        /* the copy gives the D-pad's pressed direction */
        snapshot();
        assert(copy.control[SNX_VPAD_DPAD].shown && copy.control[SNX_VPAD_DPAD].kind == SNX_VPAD_KIND_DPAD);
        assert(copy.control[SNX_VPAD_DPAD].dpad == SNX_VPAD_DPAD_DOWN);
        assert(vpad_up(8) && !buttons(NULL));
    }

    /* a stick: its middle where the finger lands, up is positive, the edge of its ring is full; a lift centres it */
    {
        float x = mx(SNX_VPAD_STICK_L) + 30, y = my(SNX_VPAD_STICK_L) - 20, radius = 0.30f * 1000 / 2;
        assert(vpad_down(9, x, y, safe) && !buttons(st) && !st[0] && !st[1]);
        vpad_move(9, x + radius / 2, y, safe);
        buttons(st);
        assert(st[0] > 16000 && st[0] < 16700 && !st[1]);
        vpad_move(9, x, y - radius * 3, safe);
        buttons(st);
        assert(!st[0] && st[1] == 32767);
        vpad_move(9, x + radius * 1.5f, y, safe); /* past the ring's edge: no further than it */
        buttons(st);
        assert(st[0] == 32767 && !st[1]);
        vpad_move(9, x + radius * 3, y + radius * 3, safe); /* a diagonal stays on the circle */
        buttons(st);
        assert(st[0] > 23000 && st[0] < 23300 && st[1] < -23000 && st[1] > -23300);
        assert(vpad_up(9) && !buttons(st) && !st[0] && !st[1]);
        /* without a relative middle, the ring's own: a finger off it is pushed already */
        vpad_ini("controls_rel_center", "0");
        assert(vpad_down(9, mx(SNX_VPAD_STICK_R) - radius / 2, my(SNX_VPAD_STICK_R), safe));
        buttons(st);
        assert(st[2] < -16000 && st[2] > -16700 && !st[3] && !st[0]);
        vpad_up(9);
        vpad_ini("controls_rel_center", "1");
    }

    /* a hidden control is not there; release lets every finger go */
    vpad_ini("controls_x", "0.870 0.340 100 0");
    assert(!g_settings.control_shown[SNX_VPAD_X] && !vpad_down(10, mx(SNX_VPAD_X), my(SNX_VPAD_X), safe));
    snapshot();
    assert(!copy.control[SNX_VPAD_X].shown && copy.control[SNX_VPAD_Y].shown);
    vpad_ini("controls_x", "0.870 0.340 100 1");
    assert(vpad_down(10, mx(SNX_VPAD_X), my(SNX_VPAD_X), safe) && buttons(NULL) == 4);
    snapshot();
    assert(copy.control[SNX_VPAD_X].shown && copy.control[SNX_VPAD_X].pressed);
    vpad_release();
    assert(!buttons(NULL) && !vpad_up(10));

    /* opacity and scale: the copy's alpha and the size of every control; the clamp, and edit mode's minimum */
    vpad_ini("controls_opacity", "50");
    snapshot();
    assert(copy.alpha > 0.499f && copy.alpha < 0.501f);
    assert(copy.control[SNX_VPAD_A].box[2] > 109 && copy.control[SNX_VPAD_A].box[2] < 111); /* 11% of 1000 at 100% */
    vpad_ini("controls_scale", "100");
    snapshot();
    assert(copy.control[SNX_VPAD_A].box[2] > 164 && copy.control[SNX_VPAD_A].box[2] < 166);
    vpad_ini("controls_scale", "50");
    g_settings.controls_opacity = -10;
    snapshot();
    assert(copy.alpha == 0.0f);
    g_settings.controls_opacity = 150;
    snapshot();
    assert(copy.alpha == 1.0f);
    g_settings.controls_opacity = -10;
    vpad_edit(1);
    snapshot();
    assert(copy.alpha == 0.5f); /* edit mode shows at least 50 */
    vpad_edit(0);
    g_settings.controls_opacity = 100;

    /* the .ini: a place read back clamped, a broken one ignored, others not taken */
    assert(vpad_ini("controls_b", "1.5 -2 900 1") && vpad_config()->at[SNX_VPAD_B].x == 1 &&
           vpad_config()->at[SNX_VPAD_B].y == 0 && vpad_config()->at[SNX_VPAD_B].size == SNX_VPAD_SIZE_MAX);
    assert(vpad_ini("controls_b", "nonsense") && vpad_config()->at[SNX_VPAD_B].x == 1);
    assert(vpad_ini("controls_b", "nan 0.5 100 1") && vpad_config()->at[SNX_VPAD_B].x == 1); /* NaN isn't a place */
    assert(vpad_ini("controls_b", "1 0 99999999999 1") && vpad_config()->at[SNX_VPAD_B].size == SNX_VPAD_SIZE_MAX);
    assert(vpad_ini("controls_scale", "300") && g_settings.controls_scale == 100 && !vpad_ini("touch", "1") &&
           !vpad_ini("seconds", "5"));
    vpad_ini("controls_scale", "50");
    vpad_store_control(SNX_VPAD_B);
    assert(!strcmp(stored_key, "controls_b") && !strcmp(stored_value, "1.000 0.000 200"));
    /* shown in a key of its own; an older version's fourth number of the place still read */
    assert(vpad_ini("controls_b", "0.5 0.5 100") && g_settings.control_shown[SNX_VPAD_B]);
    assert(vpad_ini("controls_b_shown", "0") && !g_settings.control_shown[SNX_VPAD_B]);
    assert(vpad_ini("controls_b", "0.5 0.5 100") && !g_settings.control_shown[SNX_VPAD_B]);
    assert(vpad_ini("controls_b", "0.5 0.5 100 1") && g_settings.control_shown[SNX_VPAD_B]);
    assert(vpad_ini("controls_b", "0.5 0.5 100 x") && g_settings.control_shown[SNX_VPAD_B]); /* not a fourth */
    assert(vpad_ini("controls_b", "0.7 0.5") && vpad_config()->at[SNX_VPAD_B].x == 0.5f);   /* not a place */
    assert(vpad_ini("controls_b_shown", "0"));
    vpad_store_shown(SNX_VPAD_B);
    assert(!strcmp(stored_key, "controls_b_shown") && !strcmp(stored_value, "0"));
    assert(vpad_ini("controls_b_shown", "1") && vpad_ini("controls_b", "1 0 200"));
    vpad_store(&g_settings.haptics);
    assert(!strcmp(stored_key, "controls_haptics") && !strcmp(stored_value, "1"));
    /* the reset: every control back, its place and shown kept */
    stores = 0;
    vpad_reset_layout();
    assert(stores == 2 * SNX_VPAD_COUNT && vpad_config()->at[SNX_VPAD_B].x == d.at[SNX_VPAD_B].x &&
           vpad_config()->at[SNX_VPAD_B].size == 100);

    /* edit mode: every finger is its, a control dragged moves and is kept on its lift, on the grid when snapping */
    vpad_ini("controls", "0");
    vpad_edit(1);
    assert(vpad_shown()); /* off, edit mode still shows the pad */
    vpad_ini("controls", "1");
    assert(vpad_editing() && vpad_down(11, 1000, 500, safe) && vpad_up(11));
    stores = 0;
    {
        float x = mx(SNX_VPAD_A), y = my(SNX_VPAD_A);
        assert(vpad_down(12, x + 3, y + 2, safe) && !buttons(NULL));
        vpad_move(12, x - 197, y - 98, safe);
        assert(!stores && vpad_config()->at[SNX_VPAD_A].x > 0.8299f && vpad_config()->at[SNX_VPAD_A].x < 0.8301f);
        assert(vpad_config()->at[SNX_VPAD_A].y > 0.3699f && vpad_config()->at[SNX_VPAD_A].y < 0.3701f);
        assert(vpad_up(12) && stores == 1 && !strcmp(stored_key, "controls_a"));
        vpad_ini("controls_snap", "1");
        assert(vpad_down(12, mx(SNX_VPAD_A), my(SNX_VPAD_A), safe));
        vpad_move(12, mx(SNX_VPAD_A) + 25, my(SNX_VPAD_A) + 25, safe);
        /* the grid is a 32nd of the shorter side: 31.25 pixels */
        {
            float gx = vpad_config()->at[SNX_VPAD_A].x * 2000 / 31.25f,
                  gy = vpad_config()->at[SNX_VPAD_A].y * 1000 / 31.25f;
            assert(fabsf(gx - floorf(gx + 0.5f)) < 0.01f && fabsf(gy - floorf(gy + 0.5f)) < 0.01f);
            assert(gx > 53.5f && gx < 54.5f && gy > 12.5f && gy < 13.5f); /* the nearest line, not the one before */
        }
        vpad_up(12);
        snapshot();
        assert(copy.editing && copy.selected == SNX_VPAD_A);
        assert(copy.snap && copy.grid > 31.24f && copy.grid < 31.26f);
        assert(copy.bar[SNX_VPAD_BAR_LESS].label[0] && copy.bar[SNX_VPAD_BAR_DONE].label[0]);
        assert(copy.bar[SNX_VPAD_BAR_DONE].box[2] > 0.0f && copy.bar[SNX_VPAD_BAR_DONE].box[3] > 0.0f);
        vpad_ini("controls_snap", "0");
        /* a drag that edit mode's end cuts short (Esc, the menu) is kept too */
        stores = 0;
        assert(vpad_down(14, mx(SNX_VPAD_Y), my(SNX_VPAD_Y), safe));
        vpad_move(14, mx(SNX_VPAD_Y) - 100, my(SNX_VPAD_Y) - 50, safe);
        vpad_edit(0);
        assert(stores == 1 && !strcmp(stored_key, "controls_y"));
        vpad_edit(1);
    }
    /* the bar: + on the selected control sizes it, Done ends edit mode */
    {
        float plus_x, done_x, y;
        assert(vpad_down(13, mx(SNX_VPAD_A), my(SNX_VPAD_A), safe) && vpad_up(13));
        snapshot();
        /* the bar's labels and the items' boxes from bar() */
        assert(copy.selected == SNX_VPAD_A);
        assert(!strcmp(copy.bar[SNX_VPAD_BAR_LESS].label, "[ - ]"));
        assert(!strcmp(copy.bar[SNX_VPAD_BAR_SIZE].label, "A 100%"));
        assert(!strcmp(copy.bar[SNX_VPAD_BAR_MORE].label, "[ + ]"));
        assert(!strcmp(copy.bar[SNX_VPAD_BAR_DONE].label, "[ Done ]"));
        plus_x = copy.bar[SNX_VPAD_BAR_MORE].box[0];
        done_x = copy.bar[SNX_VPAD_BAR_DONE].box[0];
        y = copy.bar[SNX_VPAD_BAR_DONE].box[1];
        assert(done_x > plus_x);
        stores = 0;
        assert(vpad_down(14, plus_x + 2, y + 2, safe) && vpad_up(14));
        assert(vpad_config()->at[SNX_VPAD_A].size == 110 && stores == 1);
        snapshot();
        assert(!strcmp(copy.bar[SNX_VPAD_BAR_SIZE].label, "A 110%"));
        assert(vpad_down(15, done_x + 2, y + 2, safe) && !vpad_editing());
    }
    /* the copy's stick ring where the finger landed, pressed, as the old draw put it */
    {
        float x = mx(SNX_VPAD_STICK_L) + 40, y = my(SNX_VPAD_STICK_L) - 30;
        assert(vpad_down(21, x, y, safe));
        snapshot();
        {
            const SnxVpadControlCopy* s = &copy.control[SNX_VPAD_STICK_L];
            assert(s->pressed);
            assert(fabsf(s->box[0] + s->box[2] / 2 - x) < 0.01f);
            assert(fabsf(s->box[1] + s->box[3] / 2 - y) < 0.01f);
        }
        /* held, a move right of and below the landing point: the knob is the axis held, right and down positive */
        vpad_move(21, x + 40, y + 30, safe);
        snapshot();
        {
            const SnxVpadControlCopy* s = &copy.control[SNX_VPAD_STICK_L];
            assert(s->knob_x > 0.0f && s->knob_y > 0.0f);
        }
        vpad_up(21);
    }
    /* the same stick in edit mode: its box is box()'s, its knob centred and it is not pressed */
    {
        float area[4];
        snapshot();
        memcpy(area, copy.control[SNX_VPAD_STICK_L].box, sizeof area);
        vpad_edit(1);
        assert(vpad_down(22, mx(SNX_VPAD_STICK_L) + 40, my(SNX_VPAD_STICK_L) - 30, safe));
        snapshot();
        {
            const SnxVpadControlCopy* s = &copy.control[SNX_VPAD_STICK_L];
            assert(!s->pressed && s->knob_x == 0.0f && s->knob_y == 0.0f);
            assert(!memcmp(area, s->box, sizeof area));
        }
        vpad_up(22);
        vpad_edit(0);
    }
    /* the input display's copy of the showcase: the buttons and each stick, right and down positive */
    {
        static const i32 axes[4] = {16384, -8192, 0, 32767};
        static const i32 square[4] = {32767, 32767, 0, 0};
        SnxVpadShowcaseInput in;
        vpad_showcase_input(1u << 0 | 1u << 13, axes);
        vpad_showcase_state(&in);
        assert(in.buttons == (1u << 0 | 1u << 13));
        assert(fabsf(in.lx - 0.5f) < 0.001f);
        assert(fabsf(in.ly - 0.25f) < 0.001f);
        assert(fabsf(in.rx) < 0.001f);
        assert(fabsf(in.ry + 1.0f) < 0.001f);
        /* a square of keys is shortened to the ring's radius */
        vpad_showcase_input(0, square);
        vpad_showcase_state(&in);
        assert(fabsf(in.lx * in.lx + in.ly * in.ly - 1.0f) < 0.001f && in.lx > 0.0f && in.ly < 0.0f);
    }
    puts("vpad: buttons, D-pad, sticks, actions, edit mode, .ini keys, the copy and the showcase passed");
    return 0;
}

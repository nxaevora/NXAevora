// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
/* The test stop switches: the parse of their text, and the host threads that stop the engine on purpose. Off unless
   SNX_TEST_FATAL or SNX_TEST_CRASH is set. */
#ifndef SNX_TEST_STOP_H
#define SNX_TEST_STOP_H

/* A switch's text to seconds: a whole number from 1 to 600, else 0 (off) */
int test_stop_seconds(const char* text);
/* Starts the thread of SNX_TEST_FATAL and of SNX_TEST_CRASH, for each one that names 1 to 600 seconds */
void test_stop_start(void);

#endif

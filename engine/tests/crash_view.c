/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The crash page's pure builders (gpu/vk/crash_view.h): the host exception's text and the view model fill. The expected
   values come from the p75-r3b brief's decisions 2 and 9, not from the code under test. */
#include "nx/gpu/vk/crash_view.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int same(const char* what, const char* actual, const char* expected) {
    if (strcmp(actual, expected)) {
        printf("crash_view_test: %s: got [%s], wanted [%s]\n", what, actual, expected);
        return 0;
    }
    return 1;
}

int main(void) {
    char text[512];
    SnxCrashModel model;

    /* the full text for a short path (decision 9) */
    snx_crash_host_message(text, sizeof text, "access violation", "C:/state/game.log");
    if (!same("short", text,
              "The game stopped: access violation in the engine.\n\nThe log has what ran last:\nC:/state/game.log"))
        return 1;

    /* an empty path keeps the text and ends after the colon */
    snx_crash_host_message(text, sizeof text, "illegal instruction", "");
    if (!same("empty path", text,
              "The game stopped: illegal instruction in the engine.\n\nThe log has what ran last:\n"))
        return 1;

    /* a missing name and path: the text still ends with a zero and reads */
    snx_crash_host_message(text, sizeof text, NULL, NULL);
    if (!same("missing", text, "The game stopped: exception in the engine.\n\nThe log has what ran last:\n")) return 1;

    /* out == NULL and size == 0 write nothing and return 0 */
    if (snx_crash_host_message(NULL, sizeof text, "exception", "C:/state/game.log") != 0) {
        printf("crash_view_test: a null out returned bytes\n");
        return 1;
    }
    {
        char guard[8];
        size_t i;
        memset(guard, 'Q', sizeof guard);
        if (snx_crash_host_message(guard, 0, "exception", "C:/state/game.log") != 0) {
            printf("crash_view_test: size 0 returned bytes\n");
            return 1;
        }
        for (i = 0; i < sizeof guard; i++) {
            if (guard[i] != 'Q') {
                printf("crash_view_test: size 0 wrote the buffer\n");
                return 1;
            }
        }
    }

    /* a path that fills the buffer is cut, the zero is inside, and nothing past the buffer is written */
    {
        struct {
            char buf[64];
            char after;
        } guard;
        char path[400];
        size_t n;
        memset(path, 'p', sizeof path - 1);
        path[sizeof path - 1] = 0;
        guard.after = 'Z';
        n = snx_crash_host_message(guard.buf, sizeof guard.buf, "exception", path);
        if (n != sizeof guard.buf - 1) {
            printf("crash_view_test: cut length %u\n", (unsigned)n);
            return 1;
        }
        if (guard.after != 'Z') {
            printf("crash_view_test: cut wrote past the buffer\n");
            return 1;
        }
        if (guard.buf[sizeof guard.buf - 1] != 0) {
            printf("crash_view_test: cut is not terminated inside the buffer\n");
            return 1;
        }
    }

    /* the view model's fields each come from their source (decision 2) */
    snx_crash_model_fill(&model, "POKEMON", "GPU device lost", "Update the driver.", "C:/state/game.log",
                         "file:///C:/state/game.log", 1, "Path copied");
    if (!same("name", model.game_name, "POKEMON")) return 1;
    if (!same("message", model.message, "GPU device lost")) return 1;
    if (!same("hint", model.hint, "Update the driver.")) return 1;
    if (!same("log path", model.log_path, "C:/state/game.log")) return 1;
    if (!same("log url", model.log_url, "file:///C:/state/game.log")) return 1;
    if (!same("said", model.said, "Path copied")) return 1;
    if (model.log_is_link != 1) {
        printf("crash_view_test: log_is_link\n");
        return 1;
    }

    /* a missing hint gives no WHAT YOU CAN DO text, and nothing else carries over */
    snx_crash_model_fill(&model, "GAME", "It broke.", NULL, "", "", 0, NULL);
    if (!same("missing hint", model.hint, "")) return 1;
    if (!same("missing said", model.said, "")) return 1;
    if (model.log_is_link != 0) {
        printf("crash_view_test: missing log link\n");
        return 1;
    }

    /* a message longer than the field is cut at SNX_CRASH_MESSAGE - 1 bytes, with its zero inside the field */
    {
        char long_message[SNX_CRASH_MESSAGE + 40];
        memset(long_message, 'm', sizeof long_message - 1);
        long_message[sizeof long_message - 1] = 0;
        snx_crash_model_fill(&model, "GAME", long_message, NULL, "", "", 0, NULL);
        if (strlen(model.message) != SNX_CRASH_MESSAGE - 1) {
            printf("crash_view_test: cut message length %u\n", (unsigned)strlen(model.message));
            return 1;
        }
        if (model.message[SNX_CRASH_MESSAGE - 1] != 0) {
            printf("crash_view_test: cut message is not terminated inside the field\n");
            return 1;
        }
        if (model.message[SNX_CRASH_MESSAGE - 2] != 'm') {
            printf("crash_view_test: cut message lost its last byte\n");
            return 1;
        }
    }

    /* a null model is not written */
    snx_crash_model_fill(NULL, "GAME", "It broke.", NULL, "", "", 0, NULL);

    /* the UTF-8 upper case: the ASCII letters change, the other bytes do not, and a cut multi-byte character is not split */
    {
        char upper[32];
        snx_crash_upper_utf8(upper, sizeof upper, "pok\xC3\xA9mon");
        if (!same("utf8 name", upper, "POK\xC3\x89MON")) return 1;
        snx_crash_upper_utf8(upper, sizeof upper, "ASCII 123! -z");
        if (!same("utf8 ascii", upper, "ASCII 123! -Z")) return 1;
        snx_crash_upper_utf8(upper, sizeof upper, "y\xC3\xBF");
        if (!same("utf8 y diaeresis", upper, "Y\xC5\xB8")) return 1;
        /* a cut multi-byte character at the buffer end is not split */
        memset(upper, 'Q', sizeof upper);
        if (snx_crash_upper_utf8(upper, 4, "pok\xC3\xA9mon") != 3) {
            printf("crash_view_test: cut utf8 length\n");
            return 1;
        }
        if (memcmp(upper, "POK", 4) != 0) {
            printf("crash_view_test: cut utf8 split a character\n");
            return 1;
        }
        /* the whole character and the zero fit exactly in the buffer */
        if (snx_crash_upper_utf8(upper, 6, "pok\xC3\xA9mon") != 5) {
            printf("crash_view_test: exact fit length\n");
            return 1;
        }
        if (!same("utf8 exact fit", upper, "POK\xC3\x89")) return 1;
        /* only the character fits, without the zero: the copy stops before it */
        if (snx_crash_upper_utf8(upper, 5, "pok\xC3\xA9mon") != 3) {
            printf("crash_view_test: no room for zero length\n");
            return 1;
        }
        if (!same("utf8 no room for zero", upper, "POK")) return 1;
        /* U+00F7 (division sign) is not upper cased */
        snx_crash_upper_utf8(upper, sizeof upper, "\xC3\xB7");
        if (!same("utf8 division sign", upper, "\xC3\xB7")) return 1;
    }

    /* a navigation key and a modifier do not close the page; a letter does */
    if (!snx_crash_key_navigates(9)) { /* SDLK_TAB */
        printf("crash_view_test: Tab closes the page\n");
        return 1;
    }
    if (!snx_crash_key_navigates(0x400000E1)) { /* SDLK_LSHIFT */
        printf("crash_view_test: a modifier closes the page\n");
        return 1;
    }
    if (snx_crash_key_navigates('q')) {
        printf("crash_view_test: a letter does not close the page\n");
        return 1;
    }

    printf("crash_view_test: all cases passed\n");
    return 0;
}

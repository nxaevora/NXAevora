/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The UTF-16 count of a UTF-8 text and the cut that keeps it within a limit (src/nx/gpu/vk/imgui_text.c): the
   software keyboard's name limit, which the game counts in UTF-16 units. */
#include "nx/gpu/vk/imgui_text.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(int ok, const char* what) {
    if (!ok) {
        fprintf(stderr, "imgui_text: FAILED: %s\n", what);
        exit(1);
    }
}

#define A "a"
#define E_ACUTE "\xC3\xA9"         /* U+00E9, two bytes, one unit */
#define KANA "\xE3\x81\x82"        /* U+3042, three bytes, one unit */
#define EMOJI "\xF0\x9F\x98\x80"   /* U+1F600, four bytes, two units (a pair) */

int main(void) {
    const char* mixed = A E_ACUTE KANA EMOJI A;

    /* one unit for a character up to three bytes, two for a four byte one, none for the bytes inside a character */
    check(imgui_text_utf16_units("", 0) == 0, "empty");
    check(imgui_text_utf16_units(A, 1) == 1, "ascii");
    check(imgui_text_utf16_units(E_ACUTE, 2) == 1, "two bytes");
    check(imgui_text_utf16_units(KANA, 3) == 1, "three bytes");
    check(imgui_text_utf16_units(EMOJI, 4) == 2, "four bytes are a pair");
    check(imgui_text_utf16_units(mixed, strlen(mixed)) == 1 + 1 + 1 + 2 + 1, "mixed text");
    check(imgui_text_utf16_units(mixed, 3) == 2, "a count of the first bytes only");

    /* the cut ends between characters and never passes the limit */
    check(imgui_text_fit_units(mixed, strlen(mixed), 100) == strlen(mixed), "all fits");
    check(imgui_text_fit_units(mixed, strlen(mixed), 0) == 0, "no room");
    check(imgui_text_fit_units(mixed, strlen(mixed), 1) == 1, "one unit: the first character");
    check(imgui_text_fit_units(mixed, strlen(mixed), 3) == 1 + 2 + 3, "three units: three characters");
    check(imgui_text_fit_units(mixed, strlen(mixed), 4) == 1 + 2 + 3, "a pair does not fit in one unit: it is not cut");
    check(imgui_text_fit_units(mixed, strlen(mixed), 5) == 1 + 2 + 3 + 4, "the pair fits in two");
    check(imgui_text_fit_units(mixed, strlen(mixed), 6) == strlen(mixed), "the last character");

    /* a character cut by n (the text ends inside it) is left out */
    check(imgui_text_fit_units(KANA, 2, 10) == 0, "a character that the length cuts");
    check(imgui_text_fit_units(A KANA, 3, 10) == 1, "the whole characters before it stay");

    /* the password mask: one dot for each character, and it stops at the NUL of a cut sequence */
    {
        char mask[64];
        imgui_text_mask("ab" KANA EMOJI, mask, sizeof mask);
        check(strcmp(mask, "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2") == 0,
              "one dot for each character");
        imgui_text_mask(KANA A, mask, sizeof mask);
        check(strcmp(mask, "\xE2\x80\xA2\xE2\x80\xA2") == 0,
              "two dots for a multibyte character and ASCII");
        /* the bytes after the NUL must not be read: a cut sequence stops the mask */
        const char cut[] = {A[0], (char)0xE3, (char)0x81, '\0', (char)0x82, '\0'};
        imgui_text_mask(cut, mask, sizeof mask);
        check(strcmp(mask, "\xE2\x80\xA2") == 0, "the mask stops at the NUL of a cut sequence");
    }

    /* the bytes a lead byte starts: 1 for ASCII, 2 or 3 or 4 by its top bits, and 1 for a byte that starts none
       (0x80 to 0xBF, and 0xF8 to 0xFF) */
    check(imgui_text_utf8_len(0x41) == 1, "an ASCII lead starts one byte");
    check(imgui_text_utf8_len(0xC3) == 2, "a two byte lead");
    check(imgui_text_utf8_len(0xE3) == 3, "a three byte lead");
    check(imgui_text_utf8_len(0xF0) == 4, "a four byte lead");
    check(imgui_text_utf8_len(0x80) == 1, "a continuation byte starts none");
    for (unsigned lead = 0xF8; lead <= 0xFF; ++lead)
        check(imgui_text_utf8_len((unsigned char)lead) == 1, "a byte from 0xF8 to 0xFF starts none");

    /* encode: the UTF-8 bytes of one code point of each length, RFC 3629 */
    {
        char out[5];
        imgui_text_utf8_encode(0x41, out); /* U+0041 -> 41: below 0x80, the code point itself */
        check(out[0] == 'A' && out[1] == 0, "one byte");
        imgui_text_utf8_encode(0xE9, out); /* U+00E9 -> C3 A9: 0xC0 | 0xE9 >> 6 = C3, 0x80 | 0xE9 & 0x3F = A9 */
        check(out[0] == (char)0xC3 && out[1] == (char)0xA9 && out[2] == 0, "two bytes");
        /* U+3042 -> E3 81 82: 0xE0 | 0x3042 >> 12 = E3, 0x80 | (0x3042 >> 6) & 0x3F = 81, 0x80 | 0x3042 & 0x3F = 82 */
        imgui_text_utf8_encode(0x3042, out);
        check(out[0] == (char)0xE3 && out[1] == (char)0x81 && out[2] == (char)0x82 && out[3] == 0, "three bytes");
        /* U+1F600 -> F0 9F 98 80: 0x1F600 >> 18 = 0 -> F0, >> 12 & 0x3F = 0x1F -> 9F, >> 6 & 0x3F = 0x18 -> 98,
           & 0x3F = 0 -> 80 */
        imgui_text_utf8_encode(0x1F600, out);
        check(out[0] == (char)0xF0 && out[1] == (char)0x9F && out[2] == (char)0x98 && out[3] == (char)0x80 &&
                  out[4] == 0,
              "four bytes");
    }

    puts("imgui_text: ok");
    return 0;
}

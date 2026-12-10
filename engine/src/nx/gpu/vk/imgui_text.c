/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#include "nx/gpu/vk/imgui_text.h"

enum {
    UTF8_LEAD4 = 0xF0,
    UTF8_BAD = 0xF8,
    UTF8_LEAD3 = 0xE0,
    UTF8_LEAD2 = 0xC0,
    UTF8_CONT_MASK = 0xC0,
    UTF8_CONT = 0x80
};

/* The length of the complete UTF-8 character at s[i]: 1 for ASCII, 0 for a byte at or above 0x80 that is
   not a complete start before the NUL. */
static size_t utf8_char_len(const char* s, size_t i) {
    unsigned char c = (unsigned char)s[i];
    if (c < UTF8_CONT)
        return 1;
    size_t len = c >= UTF8_BAD ? 0 : c >= UTF8_LEAD4 ? 4 : c >= UTF8_LEAD3 ? 3 : c >= UTF8_LEAD2 ? 2 : 0;
    if (len == 0)
        return 0;
    for (size_t j = 1; j < len; ++j)
        if (((unsigned char)s[i + j] & UTF8_CONT_MASK) != UTF8_CONT)
            return 0;
    return len;
}

unsigned imgui_text_utf16_units(const char* s, size_t n) {
    unsigned units = 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c >= UTF8_LEAD4)
            units += 2;
        else if ((c & UTF8_CONT_MASK) != UTF8_CONT)
            units += 1;
    }
    return units;
}

size_t imgui_text_fit_units(const char* s, size_t n, unsigned max) {
    unsigned units = 0;
    size_t i = 0;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        size_t len = c >= UTF8_LEAD4 ? 4 : c >= UTF8_LEAD3 ? 3 : c >= UTF8_LEAD2 ? 2 : 1;
        unsigned add = c >= UTF8_LEAD4 ? 2 : 1;
        if (units + add > max || i + len > n) break;
        units += add;
        i += len;
    }
    return i;
}

void imgui_text_mask(const char* s, char* out, size_t size) {
    if (out == NULL || size == 0) return;
    size_t at = 0;
    for (size_t i = 0; s != NULL && s[i] != '\0';) {
        size_t len = utf8_char_len(s, i);
        if (len == 0) break; /* a sequence cut by the NUL: stop, do not step over it */
        if (at + 3 >= size) break;
        out[at++] = (char)0xE2;
        out[at++] = (char)0x80;
        out[at++] = (char)0xA2;
        i += len;
    }
    out[at] = '\0';
}

int imgui_text_utf8_len(unsigned char lead) {
    if ((lead & 0x80u) == 0) return 1;
    if ((lead & 0xE0u) == 0xC0u) return 2;
    if ((lead & 0xF0u) == 0xE0u) return 3;
    if ((lead & 0xF8u) == 0xF0u) return 4;
    return 1;
}

void imgui_text_utf8_encode(uint32_t codepoint, char out[5]) {
    if (codepoint < 0x80u) {
        out[0] = (char)codepoint;
        out[1] = 0;
    } else if (codepoint < 0x800u) {
        out[0] = (char)(0xC0u | (codepoint >> 6));
        out[1] = (char)(0x80u | (codepoint & 0x3Fu));
        out[2] = 0;
    } else if (codepoint < 0x10000u) {
        out[0] = (char)(0xE0u | (codepoint >> 12));
        out[1] = (char)(0x80u | ((codepoint >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (codepoint & 0x3Fu));
        out[3] = 0;
    } else {
        out[0] = (char)(0xF0u | (codepoint >> 18));
        out[1] = (char)(0x80u | ((codepoint >> 12) & 0x3Fu));
        out[2] = (char)(0x80u | ((codepoint >> 6) & 0x3Fu));
        out[3] = (char)(0x80u | (codepoint & 0x3Fu));
        out[4] = 0;
    }
}

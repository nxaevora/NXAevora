/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* UTF-8 text counted as the game counts it (UTF-16 units), for the software keyboard's limit. Plain C. */
#ifndef SNX_IMGUI_TEXT_H
#define SNX_IMGUI_TEXT_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* the UTF-16 units of the first n bytes of s: a four byte character is a pair */
unsigned imgui_text_utf16_units(const char* s, size_t n);
/* the longest start of the n bytes that holds at most max units, in bytes: it ends between characters */
size_t imgui_text_fit_units(const char* s, size_t n, unsigned max);
/* one dot (U+2022) for each complete character of s, cut to size bytes; a sequence cut by the NUL stops it */
void imgui_text_mask(const char* s, char* out, size_t size);
/* the bytes of the UTF-8 character a lead byte starts, 1 to 4: 1 for ASCII and for a byte that starts none */
int imgui_text_utf8_len(unsigned char lead);
/* codepoint as UTF-8 in out (1 to 4 bytes), NUL-terminated */
void imgui_text_utf8_encode(uint32_t codepoint, char out[5]);

#ifdef __cplusplus
}
#endif
#endif

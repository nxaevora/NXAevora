// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The About page of the engine menu (engine_menu_about.cpp): the clipboard text of "Copy build info", the folder URI
// of "Open log folder" and the third-party notices' table. These rules have no ImGui, so the pure test reads them.
// imgui.c owns the page's logo texture.

#pragma once

#include <stddef.h>

// The clipboard text: the build line, then the game's title, version and title ID, one per line. A NULL or empty
// value is "Unknown". Writes a zero inside the buffer and returns the bytes written; 0 for a NULL buffer or size 0.
size_t EngineMenuAboutBuildInfo(const char* build, const char* title, const char* version, const char* title_id,
                                char* out, size_t size);

// The folder of log_path as a file URI, with a trailing separator, for SDL_OpenURL: a Windows drive path with
// backslashes and a POSIX path both give "file:///..." and a UNC path "file:...". The reserved and UTF-8 bytes are
// percent encoded. Returns 1, or 0 with an empty string for a NULL, empty or relative path or one that does not fit.
int EngineMenuAboutLogFolderUri(const char* log_path, char* out, size_t size);

// The rows of the third-party notices' table: the component's name and its license, made from docs/CREDITS.md.
int EngineMenuAboutNoticeCount(void);
// The name and license of row; 0 outside the table, and a NULL pointer writes nothing.
int EngineMenuAboutNotice(int row, const char** name, const char** license);

#ifdef __cplusplus
extern "C" {
#endif
// imgui.c: the About page's logo as an ImGui texture (a descriptor set, 0 when it could not be made or its first copy
// is not recorded), and its log's absolute path (1 when the file is there).
unsigned long long imgui_about_logo_texture(void);
int imgui_about_log_path(char* out, size_t size);
#ifdef __cplusplus
}
#endif

#if defined(__cplusplus) && !defined(ENGINE_MENU_PURE_TEST)
// The content of the About page. engine_menu.cpp owns the page window and its scroll; this function draws the header
// band, the two cards, the notices' card and the two buttons.
void EngineMenuDrawAboutPage(void);
// The notices' card is closed at the start: the engine menu calls it when its context is made again.
void EngineMenuAboutReset(void);
#endif

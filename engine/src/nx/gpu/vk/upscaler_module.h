/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
#ifndef SNX_VK_UPSCALER_MODULE_H
#define SNX_VK_UPSCALER_MODULE_H
/* An upscaler's adapter that is a module of its own (upscaler.h): which names mean one and where, what a path
   to it must be, and what is read of the table it hands back before anything of it is called. Pure: no Vulkan
   header, so that it is tested on any host. The table is read here as bytes at the offsets it has on a 64 bit
   system. upscaler_module.c asserts them against the real structure. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    SNX_MODULE_OK,
    SNX_MODULE_NOT_FULL_PATH, /* the file is not named by a full path */
    SNX_MODULE_NOT_LOADED,    /* the system did not load the file */
    SNX_MODULE_NO_EXPORT,     /* the file does not export the one function */
    SNX_MODULE_NO_TABLE,      /* the function returned nothing for our version */
    SNX_MODULE_OTHER_VERSION, /* the table's version number is not ours */
    SNX_MODULE_MISSING_CALL   /* the table lacks one of the six calls it must have */
};
static inline const char* snx_module_text(int why) {
    switch (why) {
        case SNX_MODULE_OK: return "loaded";
        case SNX_MODULE_NOT_FULL_PATH: return "its file is not named by a full path";
        case SNX_MODULE_NOT_LOADED: return "the system did not load its file";
        case SNX_MODULE_NO_EXPORT: return "its file does not export the function that returns the table";
        case SNX_MODULE_NO_TABLE: return "it returned no table for this version of the contract";
        case SNX_MODULE_OTHER_VERSION: return "its table is of another version of the contract";
        default: return "its table lacks one of the calls";
    }
}

/* The name of the DLSS module in SNX_ARCEUS_UPSCALER and the Upscaler row, and its file beside the program. */
#define SNX_MODULE_DLSS_NAME "dlss"
#ifdef _WIN32
#define SNX_MODULE_DLSS_FILE "snx_upscaler_dlss.dll"
#else
#define SNX_MODULE_DLSS_FILE "snx_upscaler_dlss.so"
#endif
/* The SDK library files of the FSR and XeSS adapters beside the program; the adapters are Windows only. */
#define SNX_MODULE_FSR_FILE "amd_fidelityfx_loader_vk.dll"
#define SNX_MODULE_XESS_FILE "libxess.dll"

/* Where a name is known. fsr and xess are part of the program. dlss is a module, in the self-test and, since DL2, in
   the game. NOT_IN_GAME is kept for a name known to the self-test alone; none is so now. */
enum { SNX_MODULE_NAME_UNKNOWN, SNX_MODULE_NAME_BUILT_IN, SNX_MODULE_NAME_MODULE, SNX_MODULE_NAME_NOT_IN_GAME };
static inline int snx_module_name(const char* name, int selftest) {
    if (!name) return SNX_MODULE_NAME_UNKNOWN;
    if (!strcmp(name, "fsr") || !strcmp(name, "xess")) return SNX_MODULE_NAME_BUILT_IN;
    (void)selftest;
    if (!strcmp(name, SNX_MODULE_DLSS_NAME)) return SNX_MODULE_NAME_MODULE;
    return SNX_MODULE_NAME_UNKNOWN;
}

/* Why the path of a file beside the program was not made. */
enum {
    SNX_MODULE_PATH_OK,
    SNX_MODULE_PATH_NO_PROGRAM, /* the program's path is not known */
    SNX_MODULE_PATH_NO_FILE,    /* the file's name is not known */
    SNX_MODULE_PATH_NO_FOLDER,  /* the program's path has no separator */
    SNX_MODULE_PATH_TOO_LONG    /* the caller's buffer has no room */
};
static inline const char* snx_module_path_text(int why) {
    switch (why) {
        case SNX_MODULE_PATH_OK: return "the file is named by its full path";
        case SNX_MODULE_PATH_NO_PROGRAM: return "the program's path is not known";
        case SNX_MODULE_PATH_NO_FILE: return "the file's name is not known";
        case SNX_MODULE_PATH_NO_FOLDER: return "the program's path has no folder";
        default: return "the file's path has no room in the buffer";
    }
}
/* The full path of a named file beside the program: the program's folder, up to its last separator, then the
   file's name. path is empty on a refusal. */
static inline int snx_module_beside_path(const char* program, const char* file, char* path, size_t size) {
    if (!path || size == 0) return SNX_MODULE_PATH_TOO_LONG;
    path[0] = 0;
    if (!program || !program[0]) return SNX_MODULE_PATH_NO_PROGRAM;
    if (!file || !file[0]) return SNX_MODULE_PATH_NO_FILE;
    size_t folder = 0;
    for (size_t i = 0; program[i]; i++)
        if (program[i] == '/' || program[i] == '\\') folder = i + 1;
    if (!folder) return SNX_MODULE_PATH_NO_FOLDER;
    const size_t name = strlen(file) + 1;
    if (folder + name > size) return SNX_MODULE_PATH_TOO_LONG;
    memcpy(path, program, folder);
    memcpy(path + folder, file, name);
    return SNX_MODULE_PATH_OK;
}
/* The full path of the DLSS module's file beside the program. */
static inline int snx_module_dlss_path(const char* program, char* path, size_t size) {
    return snx_module_beside_path(program, SNX_MODULE_DLSS_FILE, path, size);
}

/* Adds text at out[at], never past size bytes, and ends the string when there is room. Returns the length that the
   text has without its end mark, counted from the start, also when the buffer is too small for it. */
static inline size_t snx_module_text_add(char* out, size_t size, size_t at, const char* text) {
    if (!text) return at;
    for (size_t i = 0; text[i]; i++, at++)
        if (out && at + 1 < size) out[at] = text[i];
    if (out && size) out[at < size ? at : size - 1] = 0;
    return at;
}
/* The reason text of the Upscaler row for the missing library files, in the order DLSS, FSR, XeSS. Returns the
   text's length, 0 when none is missing, and the length that the text needs when the buffer is too small (the text
   is cut and still ends in the buffer). */
static inline size_t snx_module_missing_text(int dlss_missing, int fsr_missing, int xess_missing, char* out,
                                             size_t size) {
    if (!dlss_missing && !fsr_missing && !xess_missing) {
        if (out && size) out[0] = 0;
        return 0;
    }
    size_t at = snx_module_text_add(out, size, 0, "needs ");
    int any = 0;
    if (dlss_missing) {
        at = snx_module_text_add(out, size, at, any ? ", " : "");
        at = snx_module_text_add(out, size, at, SNX_MODULE_DLSS_FILE " (DLSS)");
        any = 1;
    }
    if (fsr_missing) {
        at = snx_module_text_add(out, size, at, any ? ", " : "");
        at = snx_module_text_add(out, size, at, SNX_MODULE_FSR_FILE " (FSR)");
        any = 1;
    }
    if (xess_missing) {
        at = snx_module_text_add(out, size, at, any ? ", " : "");
        at = snx_module_text_add(out, size, at, SNX_MODULE_XESS_FILE " (XeSS)");
        any = 1;
    }
    return snx_module_text_add(out, size, at, " beside the program");
}

/* 1 when the path names one file fully, so that loading it searches no folder. On Windows: a drive, a colon and
   a separator, or two separators and a server's name, and no component that is . or .. after it. Elsewhere:
   it starts with a slash. A relative path, one relative to a drive, and one rooted on the current drive are not
   full. */
static inline int snx_module_full_path(const char* path, int windows) {
    size_t at;
    if (!path || !path[0]) return 0;
    if (!windows) at = path[0] == '/' ? 1 : 0;
    else if (((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) && path[1] == ':' &&
             (path[2] == '\\' || path[2] == '/'))
        at = 3;
    else if ((path[0] == '\\' || path[0] == '/') && (path[1] == '\\' || path[1] == '/') && path[2] &&
             path[2] != '\\' && path[2] != '/' && path[2] != '.' && path[2] != '?')
        at = 2;
    else
        at = 0;
    if (!at || !path[at]) return 0;
    /* no component that is . or .. and no empty one at the end: the name of a file is the last */
    for (size_t from = at;;) {
        size_t to = from;
        while (path[to] && path[to] != '/' && !(windows && path[to] == '\\')) to++;
        const size_t n = to - from;
        if ((n == 1 && path[from] == '.') || (n == 2 && path[from] == '.' && path[from + 1] == '.')) return 0;
        if (!path[to]) return n > 0;
        from = to + 1;
    }
}

/* The table, as bytes: its version number in the first four, then at 16 the first of six calls it must have, a
   pointer each, and a seventh, shutdown, that may be NULL. The number is read first and alone. A table of another
   number is read no further: what is behind its number has a meaning this build does not know. Only then are the
   six calls looked at, and none is called here. */
#define SNX_MODULE_TABLE_ABI 0
#define SNX_MODULE_TABLE_CALLS 16
#define SNX_MODULE_TABLE_CALL_COUNT 6
static inline int snx_module_table(const void* table, uint32_t abi) {
    uint32_t number;
    if (!table) return SNX_MODULE_NO_TABLE;
    memcpy(&number, (const unsigned char*)table + SNX_MODULE_TABLE_ABI, sizeof number);
    if (number != abi) return SNX_MODULE_OTHER_VERSION;
    for (int k = 0; k < SNX_MODULE_TABLE_CALL_COUNT; k++) {
        void* call;
        memcpy(&call, (const unsigned char*)table + SNX_MODULE_TABLE_CALLS + (size_t)k * sizeof call, sizeof call);
        if (!call) return SNX_MODULE_MISSING_CALL;
    }
    return SNX_MODULE_OK;
}
#endif

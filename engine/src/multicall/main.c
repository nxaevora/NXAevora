/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* nxaevora-engine's main, the program's only one: it runs the Switch driver, a library linked into it. The driver's
   name may come first (nxaevora-engine nxaevora-engine-switch ..., how the launcher runs it on Windows, which has no
   links), and is then shifted off so the driver sees it as its argv[0]. Started under any name, the driver's own (a
   link beside it on Linux) or a game's copy's, it gets argv as it is: a copy's name is the game it runs. One program
   carries LLVM, SDL and the code they share once */
#include "nx/runtime/entry.h"
#include "common/utilities/common.h"
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/* whether path's last part is the Switch driver's name, ".exe" left out on Windows */
static bool is_driver(const char* path) {
    const char* name = path;
    for (const char* c = path; *c; ++c)
        if (*c == '/' || *c == '\\') name = c + 1;
    size_t n = strlen(name);
#ifdef _WIN32
    if (n > 4 && (!strcmp(name + n - 4, ".exe") || !strcmp(name + n - 4, ".EXE"))) n -= 4;
#endif
    return n == sizeof SNX_SWITCH_DRIVER - 1 && !strncmp(name, SNX_SWITCH_DRIVER, n);
}

__attribute__((visibility("default"))) int main(int argc, char** argv);

int main(int argc, char** argv) {
    if (argc > 1 && argv[1] && is_driver(argv[1])) return snx_switch_main(argc - 1, argv + 1);
    return snx_switch_main(argc, argv);
}

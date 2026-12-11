/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The program's entry: the MCP server (--mcp) and the host driver's recompile first, and anything else is a game to
   run */
#include <stdio.h>
#include <string.h>

#include "common/utilities/common.h"
#include "common/utilities/exit_codes.h"
#include "common/utilities/progress.h"
#include "common/utilities/setup.h"
#include "nx/runtime/command.h"
#include "nx/runtime/driver/driver.h"
#include "nx/runtime/driver/mcp.h"
#include "nx/runtime/entry.h"
#include "nx/runtime/main.h"
int snx_switch_main(int argc, char** argv) {
    int result;
    char why[160];
    /* a launcher reads our progress through pipes: lines as they end, errors at once */
    setvbuf(stdout, NULL, _IOLBF, BUFSIZ);
    setvbuf(stderr, NULL, _IONBF, 0);
    /* the setup's own options, for the driver, before anything reads the rest */
    argc = snx_setup_options(argc, argv, why, sizeof why);
    if (argc < 0) {
        snx_tool_console();
        fprintf(stderr, "nxaevora-engine: %s\n", why);
        return SNX_EXIT_USAGE;
    }
    result = snx_command_translate(argc, argv, &argc, &argv);
    if (result >= 0) {
        snx_progress_finish(result);
        return result;
    }
    if (snx_progress_open_stage(argc, argv)) return SNX_EXIT_INTERNAL;
    if (argc > 1 && !strcmp(argv[1], "--mcp")) return snx_mcp(argc, argv);
    result = snx_driver(argc, argv);
    if (result >= 0) {
        snx_progress_finish(result);
        return result;
    }
    return snx_main(argc, argv);
}

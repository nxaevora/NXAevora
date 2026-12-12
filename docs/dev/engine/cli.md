<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the NXAevora contributors -->

# Command line

This document is the specification of the command line of NXAevora Engine. It tells how the first argument selects a command, what each command takes, how the old option forms still work, how a game is found from `--game=PATH`, what the exit codes mean, and how the progress stream is written. It is for contributors who change the commands and for anyone who starts the engine from a script.

## Purpose

The command line is the only start path of NXAevora Engine until the launcher is finished in phase 11 of the roadmap. The start GUI and the old menu of ScarletNX are removed, so a game is started from a terminal or a script. The external launcher will call the same commands. Until the launcher is finished, mods and cheats are set with the CLI and the settings file only. The settings `mods_off` and `cheats_off` are written with `settings set` or by editing the game's `.ini`.

The user guide of the commands is [USAGE.md](../../../engine/docs/USAGE.md). This document is the specification, and the guide keeps its own text.

## The first argument

`snx_command_translate` in `engine/src/nx/runtime/command.c` reads the first argument and does one of these things.

- The form `recompile ...` is translated to the old form `-r ...`.
- The form `run PROGRAM ...` is translated to the old form of a game. The word `run` is removed, and the program and its settings are kept.
- `settings list` is translated to `--settings`, and `settings list --scope=recompile` is translated to `--settings=recompile`. The other `settings` words run in `engine/src/nx/runtime/settings_cli.c`.
- `logs` and `cache` run their commands in `engine/src/nx/runtime/maintenance_cli.c`.
- Any other first argument, or no argument, is left as it is for the driver.

The entry point in `engine/src/nx/runtime/entry.c` calls the translation first. Then it opens the progress stage of the command, and it runs the `--mcp` mode when the first argument is `--mcp`. The driver `snx_driver` in `engine/src/nx/runtime/driver/driver.c` comes next, and the game's own start `snx_main` runs last.

`--help` prints the usage of a command to stdout and exits 0. It must come alone. With any other argument, the command prints a message that names the word and exits 2. The `run`, `settings`, `logs` and `cache` commands check this rule as well. So `run --help` prints the usage and exits 0, and `run --help extra` is exit 2 with a message that names `extra`.

## The commands

### recompile

`recompile INPUT [OPTIONS]` recompiles a game from its decrypted folder, or an NRO, and does not play it. It is the old form `-r`. Its options are these.

- `--name NAME` sets the output name. By default it is the title ID, or the name of the NPDM or the input.
- `--outdir DIR` sets the folder of the game. By default it is `recompiled/`.
- `-O LEVEL` sets the optimization: `0`, `1`, `2`, `3`, `s` or `z`. The default is `2`. It is the setting `opt`.
- `--jobs N` sets the number of parallel compiles. The default is the CPU count. It is the setting `aot_threads`.
- `--jit-cache FILE` links a `.jitcache` of a profile run into the module as runtime code.
- `--chunk N` sets the instructions of one code unit. The default is the setting `unit_instructions`.
- `--target auto|linux|win64` sets the target of the module. It works on the host only.
- `--no-build` stages the data and the `.ini` and generates no code.
- `--jit-only` generates no code, so the runtime JIT compiles all of it.
- `--runtime FILE` deploys this runtime instead of building one.
- `--hook-direct-calls` routes calls and branches between functions through dispatch.
- `--keep-ir` saves the generated code, the LLVM IR, in `<NAME>/<NAME>_build`.
- `-q` or `--quiet` suppresses the progress.
- `--progress=jsonl` writes the progress stream, as described in [The progress stream](#the-progress-stream).

`--KEY=VALUE` sets a recompile setting for the run. The settings are `opt`, `aot_threads`, `unit_cache_gb` and `llvm_pass_<pass>=0`. A game setting given as `--KEY=VALUE`, which is any setting of the game's `.ini` that is not listed here, is an unknown option for `recompile` and exit 2 (`engine/src/nx/runtime/driver/recompile.c`). The game's settings go with `run`, as [The overrides](#the-overrides) describes. `recompile --help` shows the recompile options.

### run

`run PROGRAM [OPTIONS] [-- GAME_ARGUMENTS...]` plays a game that is already recompiled, or an NRO. `PROGRAM` is the game's program. The options before `--` are these.

- `--progress=jsonl` writes the progress stream.
- `--KEY=VALUE` overrides a setting of the game's `.ini` for this run. It is described in [The overrides](#the-overrides).

Every argument after `--` is the game's own argument. The driver copies it and does not read it. A `run` with no program, or with an option where the program should be, is exit 2. The old form of the same job is the game's program with `--game=PATH` and no command.

### settings

The `settings` command has five words. Each of them works on the settings of the runtime or of the recompiler.

- `settings list [--scope=game|recompile]` prints the settings as text, with nine fields on a line. The default scope is `game`, which is the game's settings. The scope `recompile` prints the settings of the launcher and of the recompiler. It is the old form `--settings`, and with `--scope=recompile` it is `--settings=recompile`. Any other scope is exit 2.
- `settings schema` prints the settings definition as one JSON document on stdout. The document has the form `{"v":1,"settings":[...]}`. It is made at run time from the same tables as the runtime. Its rows are the rows of `engine/src/nx/runtime/settings.txt`, the in-game rows included, and each row gives its `scope`: `startup`, `in-game`, `launcher` or `recompile`. It needs no game.
- `settings get KEY --game=PATH` prints one value of the game's `.ini`, or its default. The `.ini` must exist. Without it the command is exit 3.
- `settings set KEY VALUE --game=PATH` writes one value of the game's `.ini`. A value that the settings refuse is exit 7, and the file keeps its bytes. A value with a line break, or with a blank or a tab at one of its ends, is refused too. The `.ini` is replaced as a whole, so a key that the definition does not know stays in it. A file with more keys, or a longer key or value, than the store keeps is exit 1.
- `settings check KEY VALUE` checks one value against the settings definition. It reads and writes no file and needs no game. A value that the settings refuse is exit 7, and `--game` is an error with exit 2.

A `set` while the game runs can be lost when the game saves at the same time.

### logs export

`logs export --game=PATH [--out FILE.zip]` writes one zip file with the diagnostic files of the game. The `--out` file is the zip to write. By default the zip goes to the state folder, with the name `<name>-logs-<date>_<time>.zip`.

### cache clean

`cache clean --game=PATH [--shaders] [--code] [--units]` deletes the caches of the game.

- `--shaders` deletes the shader cache, `<cache>/shader_cache`.
- `--code` deletes the code cache, `<cache>/<name>.jitcache`.
- `--units` deletes the recompile unit cache. This cache is shared by all games of the data folder, so `--units` alone deletes only that cache.

With none of the three options, the shader cache and the code cache are deleted.

## The old flags

The old option forms stay as aliases of the commands. The driver's usage names these forms.

| Old form | Meaning |
| --- | --- |
| `INPUT` | A game made already, or an NRO. With `-r`, a decrypted game folder. |
| `-r`, `--recompile` | Recompile a decrypted game folder or an NRO, without playing it. It is `recompile`. |
| `-H`, `--headless` | Run without a window or a swapchain. |
| `-f`, `--fullscreen` | Start fullscreen for this run. `--fullscreen=0` starts windowed. Without either, the game's `.ini` decides. |
| `--touch=0\|1\|2` | The game's touch screen: off, fingers, or fingers and the mouse. |
| `--controls=0\|1` | The on-screen controls: hidden or shown. |
| `--tracy` | Start the Tracy client for a GUI connection. It needs a build with `SNX_TRACY`. |
| `--tracy-capture` | Record the run with tracy-capture, from Tracy 0.14.1 on the path. It needs a build with `SNX_TRACY`. |
| `--settings`, `--settings=recompile` | List the settings. It is `settings list`. |
| `--game=PATH` | Play the game of `PATH`. It is `run`. |
| `-O LEVEL` | The optimization of the recompile. It is the same as in `recompile`. |
| `--outdir DIR` | The folder of the game of the recompile. It is the same as in `recompile`. |
| `--data DIR` | The data folder, with `recompiled/` and `work/`. |
| `-v` | The log at level 2. It is the setting `log` with the value `2`. |

The option `-r` cannot take a play option. A `--fullscreen`, `--headless`, `--tracy`, `--tracy-capture` or `-S` with `-r` is exit 2, because `-r` prepares a game and does not play it.

## The overrides

A `--KEY=VALUE` argument before `--` overrides the value of one setting for one run. The runtime records each of them as an override before it opens the game's `.ini` (`ini_override` in `engine/src/nx/runtime/main.c`). The key is the text after `--` and before the first `=`, and it has at most 63 bytes. A longer key is skipped without a message. The arguments `--game=`, `--fullscreen=` and `--progress=` are not overrides, because the runtime reads them as options.

The driver accepts a `--KEY=VALUE` argument only when its key is a setting that it knows, and when no input is named (`engine/src/nx/runtime/driver/driver.c`). Another `--` option is exit 2 with the message `unknown option`. The open question about this rule is in [Limits and open points](#limits-and-open-points).

## The game path

`--game=PATH` names the game. The settings commands `get` and `set`, and the maintenance commands `logs export` and `cache clean`, check the path in the same order (`snx_cli_game_require` in `engine/src/nx/runtime/maintenance_cli.c`).

1. The path must exist as a file or as a folder. Otherwise the command is exit 3 with the message `not there: check --game`.
2. The path must name a game's program. The runtime locates the program and its folders. A path that names no game is exit 3.
3. The path must not name an update or a DLC of a game. An update or a DLC is exit 2, and the message names the base game. The name of the program of the base game is the one to use.
4. The file of the game's settings is `<config>/<name>.ini`. The config folder is the one beside the game, or the config folder of an installed build.

The commands `settings get` and `settings set` then read the `.ini`. If the file does not exist, the command is exit 3 with the message `run recompile first, or check --game=PATH`.

## Exit codes

`engine/src/common/utilities/exit_codes.h` defines the codes. The driver, the child stages and the runtime use the same table. A child stage passes its code on unchanged to its parent.

| Code | Name | Meaning |
| --- | --- | --- |
| 0 | `SNX_EXIT_OK` | Success, a normal game end or a window close. |
| 1 | `SNX_EXIT_INTERNAL` | An internal error, a bug, out of memory, or a settings file the store cannot keep. |
| 2 | `SNX_EXIT_USAGE` | Wrong usage: an unknown option or command, or a bad argument count. |
| 3 | `SNX_EXIT_GAME_FILES` | Game files missing or wrong: the input folder, `exefs/main`, the NPDM, the RomFS, or the game's `.ini` that `settings get` and `settings set` read. |
| 4 | `SNX_EXIT_RECOMPILE` | The recompile failed: compile, link, staging or build. |
| 5 | `SNX_EXIT_START` | The start failed before the renderer ran: the settings file exists but cannot be read, or Vulkan or the renderer did not start. |
| 6 | `SNX_EXIT_CRASH` | A crash of the game: a `fatal`, a crash report or an unhandled exception. |
| 7 | `SNX_EXIT_SETTING` | A setting value was refused by `settings set` or `settings check`. |
| 8 | `SNX_EXIT_GAME_CODE` | The game ended with a nonzero code, which the log keeps. |
| 130 | `SNX_EXIT_INTERRUPT` | The command was stopped by the user with Ctrl+C. |

Two more codes are set by the driver on POSIX only. A driver stage that cannot be prepared exits 126, for a process group, a terminal or a working directory. A stage that cannot be started exits 127, because the exec failed. The driver passes both on. On Windows a start failure is exit 1. A code above 255 stays 1.

A `fatal` before the renderer runs writes to stderr and to `scarletnx-error.log` in the state folder, and it shows no dialog. After the renderer runs, a crash still shows the crash page. A usage error before the log file exists writes to stderr only.

## The progress stream

`recompile` and `run` take `--progress=jsonl` before `--`. Then stdout carries only JSON Lines, and every human line goes to stderr.

```sh
./build/nxaevora-engine run recompiled/Game/Game --progress=jsonl
```

Each line is one object with `"v":1`, `"stage"` and `"event"`, followed by the fields of the event. The events are these.

| Event | Fields |
| --- | --- |
| `start` | None |
| `progress` | `"value"` and `"total"`, for example the compiled code units |
| `done` | None |
| `error` | `"message"` with the cause, and `"code"` with the exit code |

The stages are `input`, `recompile`, `build`, `prepare` (shader preparation), `start` (window) and `run`. The stage `link` is defined in `engine/src/common/utilities/progress.h`, but the stream does not write it. The link is inside the module build, and the command path loads the game folder with `snx_load_program`, so it has no extraction step. With `--quiet` the stream has no `progress` lines.

The last line is the exit line, `{"v":1,"event":"exit","code":N}`. A game that ends with a nonzero code gives the `run` stage an error line with `"code":8` and `"game_code":N`, and then the exit line has code 8. A crash of the game writes the error line of the open stage with `"code":6`. The `run` stage is open once the game runs. The exit line with code 6 follows only under the `run` command, where the game child writes the crash error line and the driver writes the exit line. A game started from the bare `--game=PATH` form with `--progress` writes the crash error line and no exit line. A Windows exception that does not pass `crash_filter` writes no crash error line from the game, so the driver's exit line then has code 1.

A child stage that ends by itself with a nonzero code writes its own error line, so the parent writes no second one. After an interrupt of the parent (Ctrl+C), after a signal that ends the child, and after a child that does not start, the parent writes its own error line. An error after a stage has closed gets the name of that stage. A usage error that the command finds while it reads the command line gives exit 2, a message on stderr and no stream line. The stream opens after the option checks and before the first stage. The stream is written by `engine/src/common/utilities/progress.c`. On the automatic path (`nxaevora-engine GAME ...`), a bare `--progress` with no value is exit 2 with the message `--progress needs a value: --progress=jsonl`. The driver does not read the word as a second input (`engine/src/nx/runtime/driver/driver.c`).

`--progress=jsonl-stage` is internal. The driver gives it to its child stages, which write stage and error lines and no exit line.

## The tests

The host tests of the commands are in `engine/tests/`. The file `engine/tests/cli_commands.cmake` checks the command dispatch, with the old flags as aliases, `run --help` with another word, and a bad argument as exit 2. The file `engine/tests/settings_commands.cmake` checks `settings schema`, `get`, `set` and `check`, and the file `engine/tests/maintenance_commands.cmake` checks `logs export` and `cache clean`. The test `progress_stream` checks the bytes of the progress stream. The file `engine/tests/exit_codes.c` checks the table of the exit codes, and `engine/tests/driver_workflow.c` runs the driver with synthetic children.

## Limits and open points

- The driver usage says that `--game=DIR` names the folder of the recompiled game, `recompiled/<title ID>`. The check of `--game` in the code takes a program or a folder (`snx_cli_game_require`). The open question is which of the two the usage text should name.
- The rule of `--KEY=VALUE` with an input named is not checked. The driver code accepts a known setting only when no input is named, and it refuses other `--` options with exit 2. The open question is whether a setting override works with a recompile input in the same command.
- The stage `link` is defined but not written. The guide and this document say that. It is not checked whether a later version writes it.
- The three `.cmake` script files are registered as ctest tests in `engine/src/nx/CMakeLists.txt`, for example `runtime_cli_commands`, and not in `engine/tests/CMakeLists.txt`.
- The launcher calls these commands. Its own spec comes with phase 11.

## Current state

- The command line is the only start path. The start window and the old menu of ScarletNX are removed.
- The commands `recompile`, `run` and `settings list` are in every build. The commands `logs` and `cache`, and the settings words `schema`, `get`, `set` and `check`, need a build with the runtime (`SNX_WITH_RUNTIME`). A build of the host tools refuses them with exit 2.
- The program file is `nxaevora-engine`, and `nxaevora-engine.exe` on Windows.

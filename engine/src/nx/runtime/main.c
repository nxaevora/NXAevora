/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The runtime's startup: which game to run, its recompiled code, its folders and settings, the console's parts in the
   order they depend on each other, the shaders made before the game draws (prepare_wait), the game's main thread;
   then the frontend's loop at the display's rate until the run ends, saving what outlives it */
#ifdef __APPLE__
#include <pthread/qos.h>
#endif
#include "nx/w25.h"
#include "nx/gpu/maxwell/macro_instances.h"
#include "nx/gpu/vk/perf_small.h"
#include "nx/runtime/main.h"
#include "nx/runtime/arceus_clock.h"
#include "common/cpu/recompiler/llvm/gdb_jit.h"
#include "common/cpu/recompiler/llvm/ir.h"
#include "common/utilities/build_info.h"
#include "common/utilities/common.h"
#include "common/utilities/exit_codes.h"
#include "common/utilities/ini_lines.h"
#include "common/utilities/progress.h"
#include "nx/gpu/nvn/diag/draw_record.h"
#include "nx/gpu/nvn/nvn_cmdlist.h"
#include "nx/gpu/gpu.h"
#include "nx/gpu/vk/blit2d_copy.h"
#include "nx/gpu/vk/defer_clear.h"
#include "nx/gpu/vk/depth_feedback.h"
#include "nx/gpu/vk/present_fast.h"
#include "nx/gpu/vk/frame_ring.h"
#include "nx/gpu/vk/own_defer.h"
#include "nx/gpu/vk/src_fast.h"
#include "nx/gpu/vk/uma_own.h"
#include "nx/gpu/vk/blit_async.h"
#include "nx/gpu/vk/pipe_overlap.h"
#include "nx/gpu/vk/slice_begin.h"
#include "nx/gpu/vk/tex_memo_fast.h"
#include "nx/gpu/vk/buf_fast.h"
#include "nx/gpu/vk/stage_memo.h"
#include "nx/gpu/vk/capture_batch.h"
#include "nx/gpu/vk/xs_batch.h"
#include "nx/gpu/vk/atlas_fresh.h"
#include "nx/gpu/vk/submit_us.h"
#include "nx/gpu/vk/guest_read_gpu.h"
#include "nx/gpu/vk/copyable_fast.h"
#include "nx/gpu/vk/rt_sample_hash.h"
#include "nx/gpu/vk/release_page_mask.h"
#include "nx/gpu/maxwell/write_subpage.h"
#include "nx/gpu/vk/pend_bitmap.h"
#include "nx/gpu/vk/pending_pages.h"
#include "nx/gpu/maxwell/alias_skip.h"
#include "nx/gpu/vk/sample_peek.h"
#include "nx/gpu/vk/vk.h"
#include "nx/gpu/vk/barrier_coalesce.h"
#include "nx/gpu/maxwell/const_fast.h"
#include "nx/gpu/vk/perf_cpu_fast.h"
#include "nx/gpu/vk/hold_walk.h"
#include "nx/gpu/vk/pend_gain.h"
#include "nx/gpu/vk/dyn_ubo.h"
#include "nx/gpu/vk/ftz_probe_check.h"
#include "nx/gpu/vk/async_pipelines.h"
#include "nx/gpu/vk/tex_bind_fast.h"
#include "nx/gpu/nvn/bind_dedupe.h"
#include "nx/gpu/vk/rec_sync.h"
#include "nx/gpu/vk/own_publish_batch.h"
#include "nx/gpu/vk/stage_hash_skip.h"
#include "nx/gpu/maxwell/capture_counts.h"
#include "nx/gpu/vk/ww_fast.h"
#include "nx/gpu/perf_times.h"
#include "nx/gpu/frame_log.h"
#include "nx/gpu/vk/landing.h"
#include "nx/gpu/vk/readwatch.h"
#include "nx/gpu/nvn/nvn_replay_fast.h"
#include "nx/gpu/nvn/nvn_params.h"
#include "nx/gpu/nvn/nvn_native.h"
#include "nx/gpu/nvn/nvn_objtab.h"
#include "nx/gpu/nvn/diag/nvn_trace.h"
#include "nx/gpu/renderer.h"
#include "nx/gpu/vk/upscaler_selftest.h"
#include "nx/hle/filesystem/fs.h"
#include "nx/hle/hle.h"
#include "nx/hle/kernel/kernel.h"
#include "nx/hle/services/hid.h"
#include "nx/runtime/guest_jit.h"
#include "nx/hle/services/nvdrv.h"
#include "nx/hle/services/services.h"
#include "nx/hle/services/vi.h"
#include "nx/memory/mem.h"
#include "nx/memory/own.h"
#include "nx/runtime/arm.h"
#include "nx/runtime/clock.h"
#include "nx/runtime/gdbstub.h"
#include "nx/runtime/loader.h"
#include "nx/runtime/options.h"
#include "nx/runtime/pause.h"
#include "nx/runtime/state.h"
#include "nx/runtime/rtapi.h"
#include "nx/runtime/startup.h"
#include "nx/runtime/test_stop.h"
#include "nx/runtime/platform/backend.h"
#include "nx/runtime/platform/hud.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/overlay.h"
#include "nx/runtime/platform/prepare_screen.h"
#include "nx/runtime/platform/plat.h"
#include "nx/runtime/platform/tracy.h"
#include "nx/runtime/platform/ui.h"
#include "nx/runtime/platform/unattended.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define MODULE_SUFFIX "_code.dll"
#else
#define MODULE_SUFFIX "_code.so"
#endif
/* The old user data folder, named without the account's path in the log */
#ifdef _WIN32
#define SNX_OLD_USER_FOLDER_TEXT "the old user data folder (%APPDATA%\\scarletnx)"
#elif defined(__APPLE__)
#define SNX_OLD_USER_FOLDER_TEXT "the old user data folder (~/Library/Application Support/scarletnx)"
#else
#define SNX_OLD_USER_FOLDER_TEXT "the old user data folder ($XDG_DATA_HOME/scarletnx or ~/.local/share/scarletnx)"
#endif

char g_datadir[1024], g_exename[256], g_exedir[1024];
u64 g_addon;
char g_addondir[1024], g_gamename[256];
char g_confdir[1024], g_statedir[1024], g_cachedir[1024];
volatile int g_quit;
const SnxModule* g_mod;
const SnxVariants* g_variants;
GuestFn* g_disp;

/* A build that links a game's code into the runtime defines it; none does yet (src/nx/CMakeLists.txt) */
const SnxModule* snx_module_static(void) __attribute__((weak));

typedef const SnxModule* (*ModuleFn)(void);
typedef const SnxArmModule* (*ArmModuleFn)(void);
typedef const SnxVariants* (*VariantsFn)(void);

static int is_separator(char c) { return c == '/' || c == '\\'; }

/* ---- the game to run ---- */

/* a console dump, by its extension (after the last dot, past any separator), which the driver prepares: the runtime
   runs games already recompiled */
static int is_dump(const char* path) {
    static const char* const kinds[] = {"xci", "xcz", "nsp", "nsz", "nca", "nro", "nso"};
    const char* dot = strrchr(path, '.');
    size_t i, k;
    if (!dot || strchr(dot, '/') || strchr(dot, '\\')) return 0;
    for (k = 0; k < sizeof kinds / sizeof *kinds; k++) {
        for (i = 0; kinds[k][i] && dot[1 + i] && (dot[1 + i] | 0x20) == kinds[k][i]; i++) continue;
        if (!kinds[k][i] && !dot[1 + i]) return 1;
    }
    return 0;
}

/* --game=PATH, the last before a "--" */
static const char* game_option(int argc, char** argv) {
    const char* game = NULL;
    int i;
    for (i = 1; i < argc && strcmp(argv[i], "--"); i++)
        if (!strncmp(argv[i], "--game=", 7)) game = argv[i] + 7;
    return game;
}

static void refuse_dumps(int argc, char** argv, const char* game) {
    const char* dump = game && is_dump(game) ? game : NULL;
    int i;
    for (i = 1; !dump && i < argc && strcmp(argv[i], "--"); i++)
        if (argv[i][0] != '-' && is_dump(argv[i])) dump = argv[i];
    if (dump)
        fatal("%s is a file input, and --game names a game already recompiled. Use -r <folder> with exefs/, romfs/ "
              "and control.nacp to recompile the game from its decrypted folder",
              dump);
}

static void drop_suffix(char* name, const char* suffix) {
    size_t n = strlen(name), s = strlen(suffix);
    if (n > s && !strcmp(name + n - s, suffix)) name[n - s] = 0;
}

/* g_exedir and g_exename from the path of the game or of the runtime's copy named after it: a folder is the game of
   its own name in it (games/<id>/ is games/<id>/<id>), and the program's suffixes and the code module's are dropped,
   so any of them names the same game. The CLI's settings commands call it for their --game, with no game started
   (settings_cli.c) */
void snx_game_locate(const char* from) {
    char path[1024], base[256];
    size_t n, cut;
    snprintf(path, sizeof path, "%s", from);
    n = strlen(path);
    while (n > 1 && is_separator(path[n - 1])) path[--n] = 0;
    if (plat_is_dir(path)) {
        for (cut = n; cut && !is_separator(path[cut - 1]); cut--) continue;
        snprintf(base, sizeof base, "%s", path + cut);
        snprintf(path + n, sizeof path - n, "/%s", base);
        n = strlen(path);
    }
    for (cut = n; cut && !is_separator(path[cut - 1]); cut--) continue;
    snprintf(g_exename, sizeof g_exename, "%s", path + cut);
    drop_suffix(g_exename, ".exe");
    drop_suffix(g_exename, ".EXE");
    drop_suffix(g_exename, ".AppImage");
    drop_suffix(g_exename, "_code.so");
    drop_suffix(g_exename, "_code.dll");
    path[cut] = 0;
#if defined(_WIN32)
    snprintf(g_exedir, sizeof g_exedir, "%s", path);
#else
    /* a bare name is in the current folder: "./" keeps the library loader from searching its path for the module */
    snprintf(g_exedir, sizeof g_exedir, "%s", cut ? path : "./");
#endif
}

/* An AppImage runs the runtime from its mount: the copy named after the game is the AppImage file. APPIMAGE and APPDIR
   are inherited by the processes it starts, so they count only for a runtime inside that mount */
static const char* program_path(const char* argv0) {
    const char *image = getenv("APPIMAGE"), *dir = getenv("APPDIR");
    if (image && image[0] && dir && dir[0] && !strncmp(argv0, dir, strlen(dir))) return image;
    return argv0;
}

/* ---- the game's code ---- */

static const SnxModule* load_module(const char* path) {
    void *lib, *sym;
    ModuleFn get;
    ArmModuleFn get_arm;
    VariantsFn get_variants;
    const SnxArmModule* arm;
    const SnxModule* m;
    if (snx_module_static) return snx_module_static();
    if (!snx_is_file(path))
        fatal_game_files("Cannot find the recompiled code: %s. A copy of the runtime runs the game it is named after, "
                         "with that code beside it, or --game=PATH names the game (--game=recompiled/Game)",
                         path);
    lib = plat_dl_open(path);
    if (!lib) fatal_game_files("%s could not be loaded: %s", path, plat_dl_error());
    if ((sym = plat_dl_sym(lib, "snx_module")) != NULL) {
        memcpy(&get, &sym, sizeof get); /* ISO C has no conversion from an object pointer to a function's */
        m = get();
    } else if ((sym = plat_dl_sym(lib, "snx_module_arm")) != NULL) {
        memcpy(&get_arm, &sym, sizeof get_arm);
        arm = get_arm();
        /* its own version, which SNX_ABI's range leaves alone. The path in a line of its own: a fatal's text is what
           reports are grouped by */
        if (arm && arm->abi != SNX_ARM_MODULE_ABI) {
            WARN("game: its code is %s\n", path);
            fatal_game_files("The recompiled code is from another ScarletNX version (32-bit ABI %08x, where this one "
                             "runs %08x): recompile the game with this one",
                             (unsigned)arm->abi, (unsigned)SNX_ARM_MODULE_ABI);
        }
        m = arm_module(arm);
    } else
        fatal_game_files("%s is not a ScarletNX game module", path);
    if (!m) fatal_game_files("%s could not be loaded: it describes no game", path);
    if ((sym = plat_dl_sym(lib, "snx_variants")) != NULL) {
        memcpy(&get_variants, &sym, sizeof get_variants);
        g_variants = get_variants();
        if (!g_variants || g_variants->version != SNX_VARIANTS_VERSION)
            fatal_game_files("%s has a runtime variant table of another version", path);
    }
    return m;
}

/* the dispatch table: a function for each code word the recompiler compiled one for */
static uint64_t perf_hook_now(void) { return plat_ns(); } /* PERF-32's wait hook clock */
_Static_assert(PW_VKWAIT == PMW_N, "perf_times.h's wait kinds follow host.h's");
static void dispatch_init(void) {
    u64 words, i;
    g_code_lo = g_mod->code_lo;
    g_code_hi = g_mod->code_hi;
    if (g_code_hi <= g_code_lo) return;
    words = (g_code_hi - g_code_lo) / 4;
    if (words > SIZE_MAX / sizeof *g_disp) fatal("The game's code range is too large");
    g_disp = (GuestFn*)snx_alloc((size_t)words * sizeof *g_disp);
    memset(g_disp, 0, (size_t)words * sizeof *g_disp);
    for (i = 0; i < g_mod->nentries; i++) {
        u64 a = g_mod->entry_addr[i];
        if (a >= g_code_lo && a < g_code_hi && !(a & 3)) g_disp[(a - g_code_lo) / 4] = g_mod->entry_fn[i];
    }
}

/* ---- folders ---- */

/* the folder of kind for the game's files of that kind: recorded, the one the file record names, when it is there;
   else beside the game, or the XDG folder for a game of an installed build's data folder. make makes that folder, and
   keeps the files beside the game when it cannot */
static void kind_dir(char* out, size_t cap, int kind, int make, const char* what, const char* recorded,
                     const char* record) {
    char here[1024];
    size_t n = strlen(g_exedir);
    char *moved, *full;
    if (recorded && snx_is_dir(recorded)) {
        snprintf(out, cap, "%s/", recorded);
        snx_path_native(out);
        return;
    }
    snprintf(out, cap, "%s", g_exedir);
    if (n) {
        snprintf(here, sizeof here, "%.*s", (int)(n - 1), g_exedir);
        moved = snx_user_path(here, kind);
        if (moved && strcmp(moved, here)) {
            if (make && snx_mkdirs(moved))
                WARN("%s cannot be created, so the game's %s stay beside it\n", moved, what);
            else {
                snprintf(out, cap, "%s/", moved);
                snx_path_native(out);
            }
        }
        free(moved);
    }
    if (recorded) {
        full = snx_absolute(out[0] ? out : ".");
        WARN("%s names %s for the game's %s, and it is not there: they are in %s/\n", record, recorded, what,
             full ? full : out);
        free(full);
    }
}

/* the game's folders of each kind: those its driver recorded in <name>.folders beside it (snx_record_folders), which
   the environment the game runs in may not name (an AppImage's copy, without its portable home or config), else its
   environment's. make makes the folders; without it the same paths are only resolved (snx_game_folders_find) */
static void game_folders(int make) {
    static const char* const keys[] = {"config", "state", "cache"};
    char path[sizeof g_exedir + sizeof g_exename + 16], why[256], *text, *key, *value, *full;
    char* recorded[SNX_USER_CACHE + 1] = {NULL}; /* in text */
    const char* record;
    SnxIni ini;
    size_t size;
    int kind;
    snprintf(path, sizeof path, "%s%s.folders", g_exedir, g_exename);
    full = snx_absolute(path);
    record = full ? full : path;
    text = (char*)snx_read_file(path, &size);
    if (!text) snx_os_error(why, sizeof why);
    if (text) snx_ini_start(&ini, text);
    while (text && snx_ini_next(&ini, &key, &value)) {
        for (kind = SNX_USER_CONFIG; kind <= SNX_USER_CACHE && strcmp(key, keys[kind - SNX_USER_CONFIG]); ++kind)
            continue;
        if (kind <= SNX_USER_CACHE)
            recorded[kind] = value;
        else
            WARN("%s: %s=%s is none of config=, state= and cache=, the folders the game reads from it\n", record, key,
                 value);
    }
    kind_dir(g_confdir, sizeof g_confdir, SNX_USER_CONFIG, make, "settings", recorded[SNX_USER_CONFIG], record);
    kind_dir(g_statedir, sizeof g_statedir, SNX_USER_STATE, make, "log and threads.txt", recorded[SNX_USER_STATE],
             record);
    kind_dir(g_cachedir, sizeof g_cachedir, SNX_USER_CACHE, make, "caches", recorded[SNX_USER_CACHE], record);
    if (!text && snx_path_exists(path))
        WARN("cannot read %s (%s): the game's settings are in %s, its log in %s, its caches in %s\n", record, why,
             g_confdir, g_statedir, g_cachedir);
    free(text);
    free(full);
}

/* The game's folders, made: snx_main calls it before it opens the game's .ini */
void snx_game_folders(void) { game_folders(1); }

/* The same paths, resolved only, with no folder made and no "cannot be created" warning: the CLI's settings and
   maintenance commands call it after snx_game_locate, before they open the game's .ini */
void snx_game_folders_find(void) { game_folders(0); }

/* The early error file's path: beside the launcher's log (docs/USAGE.md#folders), whose Share Log sends it, for a game
   of a data folder in that folder's state folder; another folder's game beside its own log, or before it has one in its
   folder. make makes the folder first, as the backend does before a write; logs export passes 0 and only reads the
   path. NULL when no folder is known yet or make fails */
char* snx_early_error_path(int make) {
    char here[sizeof g_exedir], *moved, *folder, *path;
    size_t n = strlen(g_exedir);
    snprintf(here, sizeof here, "%.*s", (int)(n ? n - 1 : 0), g_exedir); /* without its separator */
    moved = snx_user_path(here[0] ? here : ".", SNX_USER_STATE);
    folder = moved && strcmp(moved, here[0] ? here : ".") ? snx_menu_dir(here[0] ? here : ".", SNX_USER_STATE)
             : g_statedir[0]                              ? snx_strdup(g_statedir)
             : here[0]                                    ? snx_strdup(here)
                                                          : NULL; /* nothing known yet: stderr has it */
    free(moved);
    if (!folder) folder = snx_user_dir(SNX_USER_STATE); /* no game folder: the user's state folder */
    if (!folder) return NULL;
    if (make && snx_mkdirs(folder)) {
        free(folder);
        return NULL;
    }
    path = snx_path_join(folder, SNX_ERROR_LOG);
    free(folder);
    return path;
}

/* The add-on the program at exedir named exename is (snx_addon_name: <folder>/<folder>_<the add-on's entry>, the folder
   the base game's name): SNX_ADDON_UPDATE or SNX_ADDON_DLC, its ID in *id, the base game's name in base; SNX_ADDON_NONE
   for the game's own program, base "". addon_init and the CLI's settings get and set both read a program so */
int snx_game_addon(const char* exedir, const char* exename, char* base, size_t base_size, u64* id) {
    char* dir = snx_absolute(exedir[0] ? exedir : ".");
    size_t len = dir ? strlen(dir) : 0, cut;
    u64 addon = 0, game = 0;
    int kind = SNX_ADDON_NONE;
    if (base_size) base[0] = 0;
    while (len > 1 && is_separator(dir[len - 1])) dir[--len] = 0;
    for (cut = len; cut && !is_separator(dir[cut - 1]); cut--) continue;
    if (dir && snx_addon_name(dir + cut, exename, &addon) && snx_title_parse(dir + cut, &game)) {
        kind = snx_addon_kind(game, addon);
        if (base_size) snprintf(base, base_size, "%s", dir + cut);
    }
    if (id) *id = addon;
    free(dir);
    return kind;
}

/* An update of the game whose folder it is in (snx_game_addon) runs as that game: with its settings, ini set to the
   game's .ini, and its data folder, its saves the game's (g_datadir, set by the caller from base). Its own .ini names
   only the add-on's dump, source=, and its own data folder lies over the game's, both read by fs.c. base: the game's
   name, "" for no add-on */
static void addon_init(char* ini, size_t ini_size, char* base, size_t base_size) {
    int kind = snx_game_addon(g_exedir, g_exename, base, base_size, &g_addon);
    if (kind == SNX_ADDON_NONE) return;
    if (kind != SNX_ADDON_UPDATE)
        fatal("%s is a DLC's program, which an older version made: a DLC plays with its game, checked in the "
              "game's list of updates and DLCs (addons= in its .ini). Play the DLC's dump again",
              g_exename);
    snprintf(g_addondir, sizeof g_addondir, "%s%s_data/", g_exedir, g_exename);
    snprintf(ini, ini_size, "%s%s.ini", g_confdir, base);
}

/* what the game plays with, for its window's title: its update by its version ("Update 1.2.0") and the DLCs found,
   each by its number past the base ID its control.nacp gives ("DLC 1", else its title ID), four at most and how many
   more. "" for none */
static void addons_line(char* out, size_t size) {
    const u64* ids;
    size_t count = fs_dlcs(&ids), i, n;
    u64 base = am_aoc_base_id();
    char version[16];
    out[0] = 0;
    if (g_addon) {
        am_display_version(version);
        snprintf(out, size, "Update %s", version);
    }
    for (i = 0; i < count && i < 4; i++) {
        n = strlen(out);
        if (ids[i] > base && ids[i] - base < 0x800)
            snprintf(out + n, size - n, "%sDLC %u", n ? ", " : "", (unsigned)(ids[i] - base));
        else
            snprintf(out + n, size - n, "%sDLC %016llX", n ? ", " : "", (unsigned long long)ids[i]);
    }
    n = strlen(out);
    if (count > 4) snprintf(out + n, size - n, " and %u more DLCs", (unsigned)(count - 4));
}

/* The engine menu's Game card: the values that do not change during a run. title_id 0 means that the module names no
   ID, which the page shows as unknown */
void snx_game_info(SnxGameInfo* out) {
    const char* title;
    if (!out) return;
    title = g_mod && g_mod->title && g_mod->title[0] ? g_mod->title : g_exename;
    snprintf(out->title, sizeof out->title, "%s", title);
    am_display_version(out->version);
    addons_line(out->content, sizeof out->content);
    out->title_id = g_hle.kernel.title_id;
}

/* nothing is moved: a game an older version laid out beside the others (its folder named otherwise) runs where it
   is, each start saying where its folder goes */
static void say_old_layout(void) {
    char* full;
    if (g_addon) return; /* an update, in its game's folder */
    full = snx_absolute(g_exedir[0] ? g_exedir : ".");
    size_t n = full ? strlen(full) : 0, cut;
    for (;;) { /* "games/", "games/." and "games" alike */
        while (n > 1 && is_separator(full[n - 1])) full[--n] = 0;
        if (n > 2 && full[n - 1] == '.' && is_separator(full[n - 2]))
            full[n -= 2] = 0;
        else
            break;
    }
    for (cut = n; cut && !is_separator(full[cut - 1]); cut--) continue;
    if (full && strcmp(full + cut, g_exename))
        WARN("%s/%s and its files were left by an older version: this one keeps them in %s/%s/ "
             "(docs/DEPRECATIONS.md says how to move them)\n",
             full, g_exename, full, g_exename);
    free(full);
}

/* ---- the program's metadata ---- */

static u32 rd32le(const u8* p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

/* exefs/main.npdm's MMU flags (its byte at 0x0C): the address space type, which decides the layout mem_init sizes
   its blocks in and the loader places the code at. The npdm is read through the fs, which fs_init has just brought
   up. A 64-bit program of type 1 is the console's pre-2.0 36-bit one, and mem_layout36's comment says what the
   layout has to guarantee for it: what its SDK marshals into an IPC buffer descriptor drops every address bit above
   36, and the 39-bit layout's stack and heap, above 64 GiB, came back as addresses with no memory behind them */
static void npdm_layout(void) {
    u64 size = 0;
    unsigned char* d = fs_read_file("exefs/main.npdm", &size);
    if (!d) return;
    if (size >= 0x80 && size <= 0x4000 && !memcmp(d, "META", 4)) {
        unsigned flags = d[0x0c];
        if ((flags & 1) && ((flags >> 1) & 7) == 1) {
            mem_layout36();
            LOG("npdm: a 36-bit address space: 64 GiB, the code region at a fixed 128 MiB\n");
        }
    }
    free(d);
}

/* exefs/main.npdm: the system resource size (newer SDKs set up their memory allocator only with one) and the cores
   and priorities its kernel capabilities allow, from the first ThreadInfo one (svcGetInfo 0 and 1, svcCreateThread's
   checks) */
static void read_npdm(void) {
    u64 size = 0;
    u8* d = fs_read_file("exefs/main.npdm", &size);
    u32 aci, aci_size, caps, caps_size, i;
    if (!d) return;
    if (size < 0x80 || size > 0x4000 || memcmp(d, "META", 4)) {
        WARN("npdm: exefs/main.npdm is not one, the defaults apply\n");
        free(d);
        return;
    }
    g_hle.kernel.sysres_size = rd32le(d + 0x14);
    aci = rd32le(d + 0x70);
    aci_size = rd32le(d + 0x74);
    if (aci < size && aci_size >= 0x38 && aci_size <= size - aci && !memcmp(d + aci, "ACI0", 4)) {
        caps = rd32le(d + aci + 0x30);
        caps_size = rd32le(d + aci + 0x34);
        for (i = 0; caps < aci_size && caps_size <= aci_size - caps && i + 4 <= caps_size; i += 4) {
            u32 cap = rd32le(d + aci + caps + i), lowest, highest, min_core, max_core;
            if ((cap & 0xF) != 0x7) continue; /* ThreadInfo: three ones, then a zero */
            lowest = cap >> 4 & 63;
            highest = cap >> 10 & 63;
            min_core = cap >> 16 & 255;
            max_core = cap >> 24 & 255;
            if (highest > lowest || min_core > max_core || max_core >= NCORES) {
                WARN("npdm: its thread capability %08x is not one the kernel takes, the defaults apply\n", cap);
                break;
            }
            g_hle.svcmem.core_mask = (((u64)2 << max_core) - 1) & ~(((u64)1 << min_core) - 1);
            g_hle.svcmem.prio_mask = (lowest == 63 ? ~(u64)0 : ((u64)2 << lowest) - 1) & ~(((u64)1 << highest) - 1);
            break;
        }
    }
    LOG("npdm: system resource %llu MB, cores %llx, priorities %llx\n", (unsigned long long)(g_hle.kernel.sysres_size >> 20),
        (unsigned long long)g_hle.svcmem.core_mask, (unsigned long long)g_hle.svcmem.prio_mask);
    free(d);
}

/* ---- exit ---- */

void snx_save_before_exit(void) {
    static PMutex lock = PMUTEX_INIT;
    static int saved;
    pm_lock(&lock);
    if (!saved) {
        save_hints();
        if (g_renderer && g_renderer->save) g_renderer->save(1);
        svc_core_exit();
        jit_report();
        nvn_trace_report();
        draw_record_save();
        nvn_native_report();
        saved = 1;
    }
    pm_unlock(&lock);
}

/* ---- the frontend's loop ---- */

/* this long without a new frame is worth a line and a dump; and without progress on the shader loading screen, a
   line (prepare_wait) */
#define STALL_NS ((u64)15000000000u)

_Static_assert(W_HOST == KTHREAD_MAX, "diagnostic rows");
static WDiag w_diag;
static unsigned diag_current(void) {
    const KThread* t = kthread_cur();
    if (!t) return W_HOST;
    const unsigned i = kt_ix(t) - 1u;
    /* The renderer may start after the guest thread was allocated. */
    if (i < W_HOST && !W_LOAD(w_diag.rows[i].id))
        __atomic_store_n(&w_diag.rows[i].id, t->id, __ATOMIC_RELEASE);
    return i;
}

/* Called by the actor itself. The KThread slot is pinned by the running
   thread. Never ask for an SDK name, or consult another core's owner. */
static void diag_worker_edge(unsigned edge, uint64_t stamp, uint64_t key, uint64_t group, unsigned selected) {
    P2* p = p2_active(&w_diag);
    uint64_t frame = W_LOAD(w_diag.frame);
    if (!p || (p->mode != P2_HOST && !w_cv_frame(frame) && !p2_local.block)) return;
    const KThread* t = kthread_cur();
    unsigned ix = diag_current();
    WRow* r = &w_diag.rows[ix < W_HOST ? ix : W_HOST];
    int slot = kernel_profile_cached(ix);
    int worker = slot < 0 || slot == PROF_RW_OVERFLOW ? -1 : 0;
    uint64_t id = W_LOAD(r->id), life = W_LOAD(r->life);
    if (slot >= PROF_RW0 && slot < PROF_RW_OVERFLOW) {
        uint64_t owner = __atomic_load_n(&g_host.thread.profile.worker_id[slot-PROF_RW0], __ATOMIC_ACQUIRE);
        worker = t && id && id == t->id && owner == id ? 1 : -1;
    }
    if (p->mode == P2_HOST) {
        w26_host_edge(&p->host, &w_diag, ix, worker < 0 ? -1 : slot, t ? t->id : 0,
                      t ? (unsigned)t->core : UINT32_MAX, t ? t->cpu.x[30] : 0,
                      edge, stamp, key, group, selected);
        return;
    }
    if (edge == P2_RETURN) key = group = 0;
    if (!worker && !p2_local.block) return;
    if (!stamp) stamp = w_diag.now();
    unsigned core = t ? (unsigned)t->core : UINT32_MAX;
    if (worker == 1 && w_cv_frame(frame)) {
        w_publish(&w_diag, r, (WEvent){.op=P2_SIGNAL_EVENT, .id=id, .gen=life, .start=stamp,
                  .frame=frame, .key=key, .group=group, .flags=edge, .size=selected, .granted_core=core});
    }
    p2_boundary(p, &p2_local, w_diag.now, worker, id, life, core, frame, edge, stamp, key, group, selected);
}

#define PU(x) ((unsigned long long)(x))
/* VI only. Each output group is self-delimiting. A short or interrupted
   group is unusable, as is a missing interval in a burst. */
static void diag_worker_report(P2* p) {
    LOG("w25-summary: v=1 mode=%d started=%llu closed=%llu lost=%llu unknown=%llu\n",
        p->mode, PU(W_LOAD(p->started)), PU(W_LOAD(p->closed)), PU(W_LOAD(p->lost)), PU(W_LOAD(p->unknown)));
    for (unsigned i=0; i<P2_SLOTS; ++i) {
        P2Block* b = &p->blocks[i];
        if (__atomic_load_n(&b->state, __ATOMIC_ACQUIRE) != 2) continue;
        const P2Summary* v = &b->v;
        LOG("w25-span: f=%llu id=%llu life=%llu start=%llu end=%llu from=%u to=%u core=%u last_core=%u "
            "key=%llx group=%llu selected=%u epoch=%llu calls=%u hit=%u conflict=%u probes=%u "
            "stripe=%u obj=%u lookup=%u append=%u release=%u bytes=%u detached=%u pool=%u freed=%u "
            "failed=%u retries=%u nested=%u bad=%u phase=%u calibration=%llu first=%llu last=%llu\n",
            PU(v->frame), PU(v->id), PU(v->life), PU(v->begin), PU(v->end), v->start_edge, v->end_edge,
            v->core, v->last_core, PU(v->key), PU(v->group), v->selected, PU(v->epoch), v->calls, v->hit,
            v->conflict, v->probes, v->operations[P2_STRIPE], v->operations[P2_OBJECT], v->operations[P2_LOOKUP],
            v->operations[P2_APPEND], v->operations[P2_RELEASE], v->bytes, v->detached, v->pooled, v->freed,
            v->failed, v->retries, v->nested, v->bad, v->phase, PU(v->calibration), PU(v->first), PU(v->last));
        for (unsigned j=0; j<P2_FAMILIES; ++j) {
            const P2Cost* c = &v->family[j];
            if (!c->count) continue;
            LOG("w25-cost: family=%u n=%llu samples=%llu ns=%llu native=%llu stripe=%llu obj=%llu "
                "lookup=%llu append=%llu release=%llu rest=%llu\n", j, PU(c->count), PU(c->samples),
                PU(c->elapsed), PU(c->ns[0]), PU(c->ns[1]), PU(c->ns[2]), PU(c->ns[3]), PU(c->ns[4]),
                PU(c->ns[5]), PU(c->ns[6]));
        }
        if (p->mode == P2_COUNT) {
            for (unsigned j=0; j<v->calls;) {
                char buf[64*8+1];
                unsigned n = 0, at = j;
                while (n < sizeof buf-1 && j < v->calls) {
                    uint32_t word = b->sequence[j++];
                    for (int bit=28; bit>=0; bit-=4) buf[n++] = "0123456789abcdef"[(word>>bit)&15];
                }
                buf[n] = 0;
                LOG("w25-seq: at=%u data=%s\n", at, buf);
            }
        }
        LOG("w25-end: id=%llu start=%llu calls=%u\n", PU(v->id), PU(v->begin), v->calls);
        __atomic_store_n(&b->state, 0, __ATOMIC_RELEASE);
    }
}
#undef PU

/* VI thread only, outside all kernel, watch and renderer locks. Counts and
   durations are independent interval totals, exact only across a quiet boundary. */
static void diag_report(int frames) {
    if (!w_on(&w_diag)) return;
    static const char* const names[W_SVC] = {
        "call","copy","serial","other","held","slow","core_lock","stripe","drain","pool",
        "detach","fallback","retry","land","texel","map","read",
        "handler_call","handler_state","handler_ctrl","handler_end","handler_other",
        "post","finish","submit","complete","cv"
    };
#define WU(x) ((unsigned long long)(x))
    if (w_cv_only(&w_diag)) {
        P2* p2 = p2_active(&w_diag);
        unsigned edges = 0, posts = 0;
        const int host = p2 && p2->mode == P2_HOST;
        if (p2 && !host) diag_worker_report(p2);
        /* Snapshot totals are cumulative. Completed CVs can span reports.
           Never read a producer's pending or landing record here. */
        LOG("w24: frames=%d serial=%llu ns=%llu burst=2/512 started=%llu finished=%llu "
            "overflow=%llu incomplete=%llu\n", frames, WU(W_LOAD(w_diag.frame)), WU(w_diag.now()),
            WU(W_LOAD(w_diag.cv_started)), WU(W_LOAD(w_diag.cv_finished)),
            WU(W_LOAD(w_diag.overflow)), WU(W_LOAD(w_diag.incomplete)));
        const unsigned rows = W_HOST + 1;
        for (unsigned i = 0; i < rows + (host ? W26_LANES : 0); ++i) {
            W26HostLane* lane = i >= rows ? &p2->host.lanes[i - rows] : NULL;
            WEvent e;
            for (unsigned j = 0; j < (lane ? W26_HOST_CAP : W_RING); ++j) {
                if (!(lane ? w26_host_pop(lane, &e) : w_pop(&w_diag.rows[i], &e))) break;
                if (e.op == W26_HOST_EVENT) {
                    ++edges;
                    posts += e.flags == W26_HOST_POST;
                    LOG("w26-edge: f=%llu at=%llu ns=%llu slot=%u role=%u id=%llu life=%llu core=%u "
                        "seq=%llu edge=%u key=%llx group=%llu value=%llu lr=%llx\n",
                        WU(e.frame), WU(e.finish_frame), WU(e.start), (unsigned)e.owner, e.requested_core,
                        WU(e.id), WU(e.gen), e.granted_core, WU(e.jobs), e.flags, WU(e.key),
                        WU(e.group), WU(e.size), WU(e.mutex));
                    continue;
                }
                if (e.op == P2_SIGNAL_EVENT) {
                    ++edges;
                    LOG("w25-edge: f=%llu id=%llu life=%llu core=%u ns=%llu edge=%u key=%llx group=%llu value=%llu\n",
                        WU(e.frame), WU(e.id), WU(e.gen), e.granted_core, WU(e.start), e.flags,
                        WU(e.key), WU(e.group), WU(e.size));
                    continue;
                }
                if (e.op == W_POST) {
                    if (p2) ++posts;
                    if (p2) LOG("w25-post: f=%llu ns=%llu kind=%u id=%llu life=%llu\n",
                                WU(e.frame), WU(e.size), e.flags, WU(e.id), WU(e.gen));
                    LOG("w24-post: f=%llu ns=%llu\n", WU(e.frame), WU(e.start));
                    continue;
                }
                LOG("w24-cv: id=%llu gen=%llu f=%llu end_f=%llu key=%llx mutex=%llx group=%llu "
                    "signaler=%llu prior=%llu releaser=%llu release_prior=%llu flags=%u result=%llx "
                    "enqueue=%llu signal=%llu eligible=%llu resume=%llu request=%llu locked=%llu "
                    "target=%u owner=%llu grant=%llu actual=%u core=%llu\n",
                    WU(e.id), WU(e.gen), WU(e.frame), WU(e.finish_frame), WU(e.key), WU(e.mutex), WU(e.group),
                    WU(e.waker), WU(e.prior), WU(e.releaser), WU(e.release_prior), e.flags, WU(e.result),
                    WU(e.start), WU(e.signal), WU(e.eligible), WU(e.resume), WU(e.request), WU(e.locked),
                    e.requested_core, WU(e.owner), WU(e.grant), e.granted_core, WU(e.end));
            }
        }
        if (host) {
            W26Host* h = &p2->host;
            unsigned cold = 0;
            for (unsigned i = 0; i < W_HOST; ++i) {
                unsigned peak = W_LOAD(h->cold_peak[i]);
                if (peak > cold) cold = peak;
            }
            LOG("w26-ring: cap=%u full=%llu busy=%llu main=%u job1=%u job2=%u rw0=%u rw1=%u rw2=%u "
                "other_cap=%u other_peak=%u\n", (unsigned)W26_HOST_CAP, WU(W_LOAD(h->full)), WU(W_LOAD(h->busy)),
                W_LOAD(h->lanes[PROF_MAIN].peak), W_LOAD(h->lanes[PROF_JOB1].peak), W_LOAD(h->lanes[PROF_JOB2].peak),
                W_LOAD(h->lanes[PROF_RW0].peak), W_LOAD(h->lanes[PROF_RW1].peak), W_LOAD(h->lanes[PROF_RW2].peak),
                (unsigned)W_RING, cold);
            LOG("w26-drain: edges=%u posts=%u bracket_ns=%llu id_bad=%llu clock=%llu order=%llu "
                "ambiguous=%llu gap=%llu overflow=%llu incomplete=%llu verified=0\n",
                edges, posts, WU(h->resolution), WU(W_LOAD(h->rejected[W26_H_ID])),
                WU(W_LOAD(h->rejected[W26_H_CLOCK])), WU(W_LOAD(h->rejected[W26_H_ORDER])),
                WU(W_LOAD(h->rejected[W26_H_AMBIG])), WU(W_LOAD(h->rejected[W26_H_GAP])),
                WU(W_LOAD(w_diag.overflow)), WU(W_LOAD(w_diag.incomplete)));
        } else if (p2) LOG("w25-drain: edges=%u posts=%u\n", edges, posts);
        return;
    }
    const int full = w_full(&w_diag);
    LOG("w23: frames=%d serial=%llu overflow=%llu exit=%llu restore=%llu incomplete=%llu "
        "core_lock=1/16 %s\n", frames, WU(W_LOAD(w_diag.frame)),
        WU(W_TAKE(w_diag.overflow)), WU(W_TAKE(w_diag.exits)), WU(W_TAKE(w_diag.restores)),
        WU(W_TAKE(w_diag.incomplete)), full ?
        "stripe=1/32 handler=1/32 cv_trace=1/1024 others=1/1" : "gates_only=1 held=1/1 shared=1/1");
    for (unsigned i = 0; i <= W_HOST; ++i) {
        WRow* r = &w_diag.rows[i];
        const uint64_t id = __atomic_load_n(&r->id, __ATOMIC_ACQUIRE);
        if (id || i == W_HOST) {
            for (unsigned op = 0; op < W_COUNT; ++op) {
                const uint64_t n = W_TAKE(r->count[op]), ns = W_TAKE(r->ns[op]);
                const uint64_t fast = op < 4 ? W_TAKE(r->fast[op]) : 0;
                if (!(n || ns || fast)) continue;
                if (__atomic_load_n(&r->id, __ATOMIC_ACQUIRE) != id) {
                    W_INC(w_diag.incomplete);
                    break;
                }
                LOG("w23-stat: frames=%d id=%llu op=%s svc=%d n=%llu ns=%llu fast=%llu\n",
                    frames, WU(id), op < W_SVC ? names[op] : "svc", op < W_SVC ? -1 : (int)op-W_SVC,
                    WU(n), WU(ns), WU(fast));
            }
        }
        WEvent e;
        for (unsigned j = 0; j < W_RING && w_pop(r, &e); ++j) {
            if (e.op == W_CV) {
                LOG("w23-cv: id=%llu f=%llu key=%llx gen=%llu group=%llu waker=%llu enqueue=%llu "
                    "signal=%llu resume=%llu core=%llu flags=%u result=%llx\n", WU(e.id), WU(e.frame),
                    WU(e.key), WU(e.gen), WU(e.group), WU(e.waker), WU(e.start), WU(e.signal),
                    WU(e.resume), WU(e.end), e.flags, WU(e.result));
            } else if (e.op >= W_SVC) {
                LOG("w23-svc: id=%llu f=%llu svc=%u start=%llu end=%llu\n",
                    WU(e.id), WU(e.frame), e.op-W_SVC, WU(e.start), WU(e.end));
            } else {
                LOG("w23-event: id=%llu f=%llu jobs=%llu op=%s start=%llu end=%llu size=%llu\n",
                    WU(e.id), WU(e.frame), WU(e.jobs), names[e.op], WU(e.start), WU(e.end), WU(e.size));
            }
        }
    }
#undef WU
}

static void write_threads(u64 second) {
    char path[sizeof g_statedir + 16];
    FILE* f;
    snprintf(path, sizeof path, "%sthreads.txt", g_statedir);
    f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "second %llu, frames %d\n", (unsigned long long)second, __atomic_load_n(&g_frames, __ATOMIC_RELAXED));
    tls_log_redirect = f; /* this thread's lines only: the others keep the log */
    kernel_dump_threads();
    tls_log_redirect = NULL;
    fclose(f);
}

/* the host threads blocked on a mutex or waiting on a condition variable: the caller as an offset from pm_lock and the
   mutex as one from pm_wait_base, which the runtime's symbols name (nm, addr2line). The watchdog's own report of a
   deadlock, where no thread notes what it waits for in game terms */
static void report_lock_waits(void) {
    PmWait w[64];
    int n = pm_waits(w, 64), i;
    for (i = 0; i < n; i++)
        WARN("  host thread %llu %s mutex base%+lld, called from pm_lock%+lld\n", (unsigned long long)w[i].tid,
             w[i].cond ? "waits on a condition with" : "waits for", (long long)((intptr_t)w[i].m - (intptr_t)pm_wait_base()),
             (long long)((intptr_t)w[i].at - (intptr_t)pm_lock));
}
static void frontend_loop(void) {
    const u64 period = 1000000000u / VI_REFRESH_HZ;
    u64 tick = 0, next = plat_ns(), now, changed = next, rate_at = next;
    int frames = 0, stalls = 0, rate_frames = 0;
    while (!g_quit) {
        int shown, paused;
        SNX_ZONE(z_frontend, "frontend tick");
        video_poll();
        /* the game's input and its display's vsync are guest work, which a pause holds back with the rest */
        paused = game_paused();
        if (!paused) {
            hid_update();
            vi_vsync_tick();
        }
        if (++tick % 60 == 0) ini_poll(0);
        frontend_frame();
        SNX_ZONE_END(z_frontend);
#if defined(SNX_TRACY)
        SNX_PLOT("guest memory", used_memory());
        {
            /* the io plots' bases */
            static u64 was_read, was_written, last_ns;
            u64 read = __atomic_load_n(&g_fs_bytes_read, __ATOMIC_RELAXED);
            u64 written = __atomic_load_n(&g_fs_bytes_written, __ATOMIC_RELAXED);
            u64 now_ns = plat_ns();
            double secs = last_ns ? (double)(now_ns - last_ns) / 1e9 : 0.0;
            if (secs > 0) {
                SNX_PLOT("io read MB/s", (double)(read - was_read) / 1048576.0 / secs);
                SNX_PLOT("io write MB/s", (double)(written - was_written) / 1048576.0 / secs);
            }
            was_read = read;
            was_written = written;
            last_ns = now_ns;
        }
#endif
        pause_unattended();
        state_poll();
        /* here and not on the GPU thread, where writing the pipeline cache would hold up every channel */
        if (tick % 300 == 0) {
            save_hints();
            if (g_renderer->save) g_renderer->save(0);
        }
        if (tick % 900 == 0) write_threads(tick / VI_REFRESH_HZ);
        now = plat_ns();
        shown = __atomic_load_n(&g_frames, __ATOMIC_RELAXED);
        /* the pace the game is shown at, in the log every five seconds */
        if (now - rate_at >= 5000000000u) {
            LOG("perf: %.1f frames a second over %.1f s (%d shown in all)\n",
                (double)(shown - rate_frames) * 1e9 / (double)(now - rate_at), (double)(now - rate_at) / 1e9, shown);
            diag_report(shown - rate_frames);
            rate_at = now;
            rate_frames = shown;
        }
        /* a paused game shows nothing new, and isn't stalled; nor is one that waits for the keyboard's box */
        if (shown != frames || paused || overlay_keyboard_shown()) {
            frames = shown;
            changed = now;
        } else if (now - changed >= STALL_NS && stalls < 4) {
            stalls++;
            changed = now;
            WARN("No new frame for %llu seconds (%d shown, %llu GPU submissions): the game's threads\n",
                 (unsigned long long)(STALL_NS / 1000000000u), frames, (unsigned long long)g_gpu_submits);
            kernel_dump_threads();
            gpu_report_stall();
            report_lock_waits();
        }
        /* paced at the display's rate, from a schedule: one far behind (a stop in the debugger) starts again */
        next += period;
        if (now > next + 100000000u)
            next = now;
        else if (next > now)
            plat_sleep_ns((i64)(next - now));
    }
    ini_poll(1); /* the settings the game's menu changed, even over an edit of the file */
    snx_save_before_exit();
    readwatch_exit();
    LOG("Exit.\n");
    snx_tracy_shutdown();
    if (g_renderer && g_renderer->shutdown) g_renderer->shutdown();
    snx_progress_done(SNX_PROGRESS_STAGE_RUN);
    plat_affinity_shutdown();
    plat_exit_now(SNX_EXIT_OK);
}

/* The shaders and pipelines the renderer makes before the game's first thread runs (prepare_shaders 2, the
   renderer's prepare): a screen in the launcher's loading look says how far they are, until they are made, a press
   starts the game at once (the rest is made in the background as it runs), the run quits (the window closed, Esc),
   or an unattended run's time limit passes. Then the game starts, its window black until it draws. It shows past a
   quarter second only, so a run with little to make doesn't flash it */
enum { STEP_FIND, STEP_TRANSLATE, STEP_PIPES, STEP_KINDS };
/* the next row of the screen, a step of a kind first seen at work at *began (set to now_ms the first time) */
static SnxPrepareStep* prepare_step(SnxPrepareStep* st, int* n, u64* began, u64 now_ms, const char* label, u32 value,
                                    u32 total, int done) {
    SnxPrepareStep* s = &st[(*n)++];
    *s = (SnxPrepareStep){0};
    if (!*began) *began = now_ms;
    s->label = label;
    s->value = value;
    s->total = total;
    s->started_ms = *began; /* for the theme's time left */
    s->done = done;
    return s;
}
/* the screen's rows for p into st (STEP_KINDS of SNX_PREPARE_STEPS at most): their count */
static int prepare_steps(const RendererPrepare* p, SnxPrepareStep* st, u64 began[STEP_KINDS], u64 now_ms) {
    SnxPrepareStep* s;
    int n = 0;
    if (p->files) { /* the walk that finds the programs, then their translation */
        s = prepare_step(st, &n, &began[STEP_FIND], now_ms, "Finding shaders", p->files_seen, p->files,
                         p->programs || !p->scanning);
        snprintf(s->detail, sizeof s->detail, "%s", "files checked");
    }
    if (p->programs) {
        s = prepare_step(st, &n, &began[STEP_TRANSLATE], now_ms, "Preparing shaders", p->programs_done, p->programs,
                         !p->scanning);
        snprintf(s->detail, sizeof s->detail, "(%u new)", p->shipped);
    }
    if (p->pipes) {
        /* the pipelines of earlier runs, made from the shader cache: a player knows them by that name */
        s = prepare_step(st, &n, &began[STEP_PIPES], now_ms, "Loading shader cache", p->pipes_made, p->pipes,
                         p->pipes_made >= p->pipes);
        snprintf(s->detail, sizeof s->detail, "%s", "from earlier sessions");
    }
    return n;
}
typedef char prepare_note_sizes[RENDERER_NOTE_SIZE == SNX_PREPARE_NOTE_SIZE ? 1 : -1]; /* the renderer's, handed on */
typedef char prepare_step_room[STEP_KINDS <= SNX_PREPARE_STEPS ? 1 : -1];
static void prepare_draw(const char* name, const SnxPrepareStep* st, int n, const RendererPrepare* p) {
    ui_lock();
    prepare_screen_set(name, st, n, (const char (*)[SNX_PREPARE_NOTE_SIZE])p->note, p->notes, plat_ns() / 1000000u);
    ui_unlock();
    if (g_renderer->refresh) g_renderer->refresh();
}
static void prepare_wait(const char* title) {
    RendererPrepare p;
    SnxPrepareStep st[SNX_PREPARE_STEPS];
    u64 began[STEP_KINDS] = {0}, t0 = plat_ns(), moved = t0;
    u32 was = 0;
    int shown = 0, n = 0, stalls = 0;
    char ended[96] = "", how[96];
    if (g_settings.prepare_shaders != 2 || !g_renderer->prepare) return;
    snx_progress_stage(SNX_PROGRESS_STAGE_PREPARE);
    g_renderer->prepare(&p);
    if (p.done) { /* nothing to make (shaders are recorded, or the renderer makes none) */
        unattended_start();
        snx_progress_done(SNX_PROGRESS_STAGE_PREPARE);
        return;
    }
    for (;;) {
        u64 now = plat_ns();
        u32 at;
        const char* press;
        g_renderer->prepare(&p);
        if (p.done) break;
        video_poll();
        if (g_quit) {
            snprintf(ended, sizeof ended, ", quit");
            break;
        }
        if ((press = backend_pressed()) != NULL) {
            snprintf(ended, sizeof ended, ", skipped by %s", press);
            break;
        }
        /* an unattended run's time limit, counted from here too: the game then has one of its own */
        if (g_settings.seconds > 0 && now - t0 >= (u64)g_settings.seconds * 1000000000u) {
            snprintf(ended, sizeof ended, ", cut short at the run's time limit");
            break;
        }
        /* a line after STALL_NS without progress, so that a pass that hangs leaves a trace */
        at = p.files_seen + p.programs_done + p.pipes_made;
        if (at != was) {
            was = at;
            moved = now;
        } else if (now - moved >= STALL_NS && stalls < 4) {
            stalls++;
            moved = now;
            WARN("prepare: no progress for %llu seconds (%u of %u files, %u of %u programs, %u of %u pipelines, the "
                 "shader files of earlier runs %s)\n",
                 (unsigned long long)(STALL_NS / 1000000000u), p.files_seen, p.files, p.programs_done, p.programs,
                 p.pipes_made, p.pipes, p.loaded ? "read" : "still being read");
        }
        n = prepare_steps(&p, st, began, now / 1000000u);
        if (now - t0 >= 250000000ull && n && backend_window_shown()) { /* not for a headless run */
            prepare_draw(title, st, n, &p);
            shown = 1;
        }
        plat_sleep_ns(16000000);
    }
    g_renderer->prepare(&p);
    if (shown && !g_quit) { /* the steps as they ended, then hidden: the view fades them out over the game */
        n = prepare_steps(&p, st, began, plat_ns() / 1000000u);
        plat_sleep_ns(40000000); /* refresh's pace after the loop's last picture, so this one isn't dropped */
        prepare_draw(title, st, n, &p);
        ui_lock();
        prepare_screen_set(title, NULL, 0, NULL, 0, 0);
        ui_unlock();
    }
    if (shown)
        snprintf(how, sizeof how, "shown in the engine's MD3 look");
    else
        snprintf(how, sizeof how, "%s",
                 backend_window_shown() ? "not shown, as it was quick" : "not shown, as nothing could be seen");
    LOG("prepare: %llu ms before the game %s (%u shaders translated from its files, %u of %u pipelines of earlier "
        "runs made), %s%s\n",
        (unsigned long long)((plat_ns() - t0) / 1000000u), g_quit ? "would have started" : "started", p.shipped,
        p.pipes_made, p.pipes, how, ended);
    unattended_start(); /* scripted presses and the timed exit count from the game's start */
    snx_progress_done(SNX_PROGRESS_STAGE_PREPARE);
}

/* ---- startup ---- */

/* The upscaler's self-test (gpu/vk/upscaler_selftest.c) with what little it needs of a start: the program's
   folder and the name the run goes by, taken from the command line as the start does and without opening
   anything, the folders by the runtime's own record of them, and the log as a file though no game is loaded,
   so that its lines are where a report of the run reads them. No key file, no check for dumps, no menu, no
   window, no file of the game. The process's result. */
static int upscaler_selftest(const char* adapter, int argc, char** argv) {
    const char* game = game_option(argc, argv);
    int result;
    snx_game_locate(game ? game : program_path(argv[0]));
    snx_game_folders();
    log_without_game();
    LOG("ScarletNX - upscaler self-test\n");
    LOG("build: %s\n", snx_build_info());
    result = vk_upscaler_selftest(adapter);
    fflush(NULL);
    return result;
}

/* Explicit settings, including empty and invalid strings, always reach the parser. */
static const char* apple_perf_env(const char* name, const char* fallback) {
    const char* value = getenv(name);
#ifdef __APPLE__
    if (!value) return fallback;
#else
    (void)fallback;
#endif
    return value;
}

/* Cross-platform switches use the fallback only when the variable is absent. */
static const char* default_perf_env(const char* name, const char* fallback) {
    const char* value = getenv(name);
    return value ? value : fallback;
}

int snx_main(int argc, char** argv) {
    w_diag.now = perf_hook_now;
    w_diag.current = diag_current;
    w_diag.edge = diag_worker_edge;
    w_kernel = w_gpu = w_store = &w_diag;
#if SNX_ASAGIRI_WATCH
    w_watch = &w_diag;
#endif
#ifdef __APPLE__
    (void)pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    char module[sizeof g_exedir + sizeof g_exename + 16], ini[sizeof g_confdir + sizeof g_exename + 8];
    char base[sizeof g_exename];
    const char *game, *title;
    const SnxModule* mod;
    int status, i;
    /* SNX_ARCEUS_UPSCALER_SELFTEST=<adapter>: the upscaler's self-test in place of everything else, on a path of
       its own that ends the run. It is looked at first: before the options, the check for dumps, the menu,
       the guest's address space and the game's code. Without the switch this is one look,
       and the start goes on in the order it always had. */
    {
        const char* selftest = getenv("SNX_ARCEUS_UPSCALER_SELFTEST");
        if (selftest_asked(selftest)) {
            status = upscaler_selftest(selftest, argc, argv);
            goto done;
        }
    }
    hle_init(); /* before anything, the options included, touches g_hle */
    status = snx_startup_options(argc, argv);
    if (status) goto done;
    if (argc == 2 && !strcmp(argv[1], "--settings")) {
        ini_list(g_ini_sections, g_ini_sections_count);
        status = SNX_EXIT_OK;
        goto done;
    }
    if (argc == 2 && !strcmp(argv[1], "--settings=recompile")) {
        ini_list(g_launch_sections, g_launch_sections_count);
        status = SNX_EXIT_OK;
        goto done;
    }
    if (g_opt_gdb && snx_gdb_start(g_opt_gdb_stop, SNX_GDB_PORT)) {
        status = SNX_EXIT_START;
        goto done; /* before any other thread */
    }
    if (argc == 2 && !strncmp(argv[1], "--settings=", 11)) {
        snx_tool_console();
        fprintf(stderr, "scarletnx: %s: not --settings (the game's) or --settings=recompile\n", argv[1]);
        status = SNX_EXIT_USAGE;
        goto done;
    }
    game = game_option(argc, argv);
    refuse_dumps(argc, argv, game);
    snx_game_locate(game ? game : program_path(argv[0]));
    snprintf(module, sizeof module, "%s%s%s", g_exedir, g_exename, MODULE_SUFFIX);
    /* the game's errors in its log, where a fatal's "the line before" is */
    snx_error_sink(log_error_line);
    /* the guest's address space before the game's code, which would take a share of a small one */
    mem_reserve();
    /* the start stage opens before the code loads: a fatal before the window still writes its error line */
    snx_progress_stage(SNX_PROGRESS_STAGE_START);
    /* the code before anything is written: a mistyped --game leaves no .ini and no log behind */
    mod = load_module(module);
    if (mod->abi != SNX_ABI) {
        WARN("game: its code is %s\n", module);
        fatal_game_files("The recompiled code is from another ScarletNX version (ABI %u, where this one runs %u): "
                         "recompile the game with this one",
                         (unsigned)mod->abi, (unsigned)SNX_ABI);
    }
    snx_game_folders();
    if (g_arm_mod) mem_layout32(g_arm_mod->aspace); /* before anything sizes or reads guest memory */
    if (mod->title_id) g_hle.kernel.title_id = mod->title_id;
    /* this run's settings: each --key=value before a "--" (-v is log=2); -f and --fullscreen=0|1 through startup.c's
       record of the last given, which a --fullscreen=... here would only repeat */
    for (i = 1; i < argc && strcmp(argv[i], "--"); i++) {
        const char *arg = argv[i], *eq = strchr(arg, '=');
        char key[64];
        if (!strcmp(arg, "-v")) ini_override("log", "2");
        if (strncmp(arg, "--", 2) || !eq || (size_t)(eq - arg - 2) >= sizeof key || !strncmp(arg, "--game=", 7) ||
            !strncmp(arg, "--fullscreen=", 13) || !strncmp(arg, "--progress=", 11))
            continue;
        memcpy(key, arg + 2, (size_t)(eq - arg - 2));
        key[eq - arg - 2] = 0;
        ini_override(key, eq + 1);
    }
    if (g_cli_fullscreen >= 0) ini_override("fullscreen", g_cli_fullscreen ? "1" : "0");
    snprintf(ini, sizeof ini, "%s%s.ini", g_confdir, g_exename);
    addon_init(ini, sizeof ini, base, sizeof base);
    ini_open(ini);
    snprintf(g_gamename, sizeof g_gamename, "%s", base[0] ? base : g_exename);
    snprintf(g_datadir, sizeof g_datadir, "%s%s_data/", g_exedir, g_gamename);
    hints_init();
    plat_install_crash_handler();
    clock_start();
    g_mod = mod; /* from here the log is a file, in the state folder */
    test_stop_start();
    title = mod->title && mod->title[0] ? mod->title : g_exename;
#if defined(SNX_TRACY)
    if (g_settings.tracy_profiler) g_opt_tracy_client = 1; /* the .ini's Debug section asks for the client */
#endif
    { /* SNX_ARCEUS_WSI_LOCK (gpu/vk/record.c), on unless set but not to 1: before any thread acquires or presents */
        const char* wsi_lock = getenv("SNX_ARCEUS_WSI_LOCK");
        g_vk_wsi_lock = !wsi_lock || !strcmp(wsi_lock, "1");
        if (g_vk_wsi_lock) LOG("wsi-lock: serializing swapchain acquire and present\n");
    }
    /* SNX_ARCEUS_PROFILE=1 and SNX_ARCEUS_GPU_PROFILE=1 are the profile and vk_gpu_profile options for a launcher that
       passes only SNX_ARCEUS_* variables. Before any thread starts, since each one is sampled from its start */
    {
        const char* profile = getenv("SNX_ARCEUS_PROFILE");
        const char* gpu_profile = getenv("SNX_ARCEUS_GPU_PROFILE");
        const char* times = getenv("SNX_ARCEUS_PERF_TIMES");
        if (profile && !strcmp(profile, "1")) g_settings.profiler = 1;
        if (gpu_profile && !strcmp(gpu_profile, "1")) g_settings.gpu_profile = 1;
        const char* landing = getenv("SNX_ARCEUS_PERF_LANDING");
        const char* validation = getenv("SNX_ARCEUS_VK_VALIDATION");
        const char* replay = getenv("SNX_ARCEUS_PERF_REPLAY");
        /* 1: the draw's bind walks stop early (gpu/nvn/nvn_dirty.h). 2: also the builders' words go to the replay as
           they are written (PERF-30, gpu/nvn/nvn_params.h). 3: also the header helpers act without their words */
        g_perf_replay = perf_level(replay, 1, 3); /* 3 by default, the play set's */
        if (g_perf_replay) LOG("perf-replay: on, the draw's bind walks stop at their last set flag\n");
        if (g_perf_replay >= 2)
            LOG("perf-replay: EXPERIMENT level 2, a draw's bind and draw words go to the 3D engine as they are "
                "written, decoded as before, not stored and decoded after\n");
        if (g_perf_replay >= 3)
            LOG("perf-replay: EXPERIMENT level 3, a header helper sets the decoder's state itself and a run's words "
                "take its open-run branch inline\n");
        if (validation && !strcmp(validation, "1")) g_settings.vulkan_validation_layer = 1; /* vk_validation */
        if (validation && !strcmp(validation, "2")) { /* and its synchronization checks, never saved in the settings */
            g_settings.vulkan_validation_layer = 1;
            g_vk_sync_validation = 1;
        }
        /* the frame's timing line (gpu/perf_times.h), 2 also PERF-23's record of every byte as written (it halved
           T23's frame rate) */
        g_perf_times = times && !strcmp(times, "1") ? 1 : times && !strcmp(times, "2") ? 2 : 0;
        const char* probes = getenv("SNX_ARCEUS_PERF_PROBES"); /* PERF-29's line, only with the timing line */
        g_perf_probes = g_perf_times && probes && !strcmp(probes, "1");
        const char* draw = getenv("SNX_ARCEUS_PERF_DRAW"); /* PERF-DRAW's line, only with the timing line */
        g_perf_draw = !g_perf_times || !draw ? 0
                      : !strcmp(draw, "1") ? 1
                      : !strcmp(draw, "2") ? PERF_DRAW_SUBS
                      : !strcmp(draw, "3") ? PERF_DRAW_TOUCH : 0;
        const char* hold = getenv("SNX_ARCEUS_XFB_HOLD"); /* issue #246: transform feedback results stay on the GPU */
        g_xfb_hold = perf_level(hold, 1, 1);
        if (g_xfb_hold)
            LOG("xfb-hold: on, whole transform feedback results stay on the GPU until an access needs them\n");
        else
            LOG("xfb-hold: off (SNX_ARCEUS_XFB_HOLD)\n");
        const char* land_times = getenv("SNX_ARCEUS_XFB_LAND_TIMES"); /* issue #246: the held landings' steps */
        const int land_times_on = land_times && !strcmp(land_times, "1");
        g_xfb_land_times = land_times_on && g_xfb_hold;
        if (land_times_on) {
            if (g_xfb_hold)
                LOG("perf-xfb-land: on, a line every %u presents with the steps of the longest held landing "
                    "(SNX_ARCEUS_XFB_LAND_TIMES)\n", PERF_TIMES_WINDOW);
            else
                LOG("perf-xfb-land: SNX_ARCEUS_XFB_HOLD is off, the timer stays off\n");
        }
        const char* read = getenv("SNX_ARCEUS_PERF_READ");
        const int read_level = !read ? 0 : !strcmp(read, "2") ? 2 : !strcmp(read, "1") ? 1 : 0;
        if (read_level) {
            if (g_xfb_hold) {
                readwatch_start(read_level);
                if (g_readwatch_on == 2)
                    LOG("perf-read: level 2, the page step limit is off and the game can be very slow\n");
            } else {
                LOG("perf-read: SNX_ARCEUS_XFB_HOLD is off, the probe stays off\n");
            }
        }
        if (g_perf_probes) {
            static const PmWaitHook hook = {perf_hook_now, perf_wait_note}; /* PERF-32 */
            g_perf_waits.base = g_perf_vklock.base = (uint64_t)(uintptr_t)&pm_wait_note;
            pm_wait_hook_set(&hook);
            g_landing_count = 1; /* PERF-35: the masked pass's steps by mask */
            LOG("perf-probes: on, a perf-p29 line with the hash callers, the replay's draws, the releases by kind and "
                "the page index's lookups, a perf-mem line, a perf-waits line and a perf-vklock line\n");
        }
        int fence_bad;
        g_perf_overlap = nvn_perf_overlap_parse(getenv("SNX_ARCEUS_PERF_OVERLAP"), &fence_bad);
        if (fence_bad) WARN("SNX_ARCEUS_PERF_OVERLAP expects 0 or 1, keeping off\n");
        int replay_bad;
        g_perf_replay_fast = nvn_replay_fast_parse(getenv("SNX_ARCEUS_PERF_REPLAY_FAST"), &replay_bad);
        if (replay_bad) WARN("SNX_ARCEUS_PERF_REPLAY_FAST expects 0 through 7, keeping off\n");
        const char* mi_check = getenv("SNX_ARCEUS_PERF_MACRO_INSTANCES_CHECK");
        g_macro_instances = mi_check && !strcmp(mi_check, "1") ? 2 : !!(g_perf_replay_fast & NVN_REPLAY_FAST_MACRO_INST);
        int small_bad;
        g_perf_small = vk_perf_small_mode(vk_perf_small_parse(getenv("SNX_ARCEUS_PERF_SMALL"), &small_bad), g_perf_times);
        if (small_bad) WARN("SNX_ARCEUS_PERF_SMALL expects 0 through 15, keeping off\n");
        int tex_memo_bad;
        g_perf_tex_memo_fast = vk_tex_memo_fast_parse(getenv("SNX_ARCEUS_PERF_TEX_MEMO_FAST"), &tex_memo_bad);
        if (tex_memo_bad) WARN("SNX_ARCEUS_PERF_TEX_MEMO_FAST expects 0 or 1, keeping off\n");
        int memo_bad;
        g_perf_stage_memo = vk_stage_memo_parse(getenv("SNX_ARCEUS_PERF_STAGE_MEMO"), &memo_bad);
        if (memo_bad) WARN("SNX_ARCEUS_PERF_STAGE_MEMO expects 0 through 3, keeping off\n");
        int batch_bad;
        g_perf_capture_batch = vk_xfb_batch_parse(getenv("SNX_ARCEUS_PERF_CAPTURE_BATCH"), &batch_bad);
        if (batch_bad) WARN("SNX_ARCEUS_PERF_CAPTURE_BATCH expects 0, 1 or 2, keeping off\n");
        int ftz_unfused_bad;
        g_perf_ftz_unfused_fma =
            vk_ftz_unfused_fma_parse(apple_perf_env("SNX_ARCEUS_PERF_FTZ_UNFUSED_FMA", "1"), &ftz_unfused_bad);
        if (ftz_unfused_bad) WARN("SNX_ARCEUS_PERF_FTZ_UNFUSED_FMA expects 0 or 1, keeping off\n");
        int async_bad;
        g_perf_async_pipelines =
            vk_async_pipelines_parse(apple_perf_env("SNX_ARCEUS_ASYNC_PIPELINES", "1"), &async_bad);
        if (async_bad) WARN("SNX_ARCEUS_ASYNC_PIPELINES expects 0 or 1, keeping off\n");
        int tex_bind_bad;
        g_perf_tex_bind_fast =
            vk_tex_bind_fast_parse(default_perf_env("SNX_ARCEUS_PERF_TEX_BIND_FAST", "7"), &tex_bind_bad);
        if (tex_bind_bad) WARN("SNX_ARCEUS_PERF_TEX_BIND_FAST expects 0 through 7, using 0\n");
        int dedupe_bad;
        g_perf_bind_dedupe = nvn_bind_dedupe_parse(default_perf_env("SNX_ARCEUS_PERF_BIND_DEDUPE", "7"), &dedupe_bad);
        if (dedupe_bad) WARN("SNX_ARCEUS_PERF_BIND_DEDUPE expects 0 through 7, using 0\n");
        int rec_sync_bad;
        g_perf_rec_sync = vk_rec_sync_parse(apple_perf_env("SNX_ARCEUS_PERF_REC_SYNC", "3"), &rec_sync_bad);
        if (rec_sync_bad) WARN("SNX_ARCEUS_PERF_REC_SYNC expects 0 through 3, keeping off\n");
        int own_pub_bad;
        g_perf_own_publish_batch =
            vk_own_publish_batch_parse(default_perf_env("SNX_ARCEUS_PERF_OWN_PUBLISH_BATCH", "1"), &own_pub_bad);
        if (own_pub_bad) WARN("SNX_ARCEUS_PERF_OWN_PUBLISH_BATCH expects 0 or 1, keeping off\n");
        int hash_skip_bad;
        g_perf_stage_hash_skip =
            vk_stage_hash_skip_parse(default_perf_env("SNX_ARCEUS_PERF_STAGE_HASH_SKIP", "1"), &hash_skip_bad);
        if (hash_skip_bad) WARN("SNX_ARCEUS_PERF_STAGE_HASH_SKIP expects 0 or 1, keeping off\n");
        int cc_bad;
        g_gpu_capture_counts = cc_mode_parse(getenv("SNX_ARCEUS_PERF_CAPTURE_COUNTS"), &cc_bad);
        if (cc_bad) WARN("SNX_ARCEUS_PERF_CAPTURE_COUNTS expects 0, 1 or 2, keeping off\n");
        int ww_fast_bad;
        g_perf_ww_fast = vk_ww_fast_parse(getenv("SNX_ARCEUS_PERF_WW_FAST"), &ww_fast_bad);
        if (ww_fast_bad) WARN("SNX_ARCEUS_PERF_WW_FAST expects 0 through 15, keeping off\n");
        int buf_fast_bad;
        g_perf_buf_fast = vk_buf_fast_parse(getenv("SNX_ARCEUS_PERF_BUF_FAST"), &buf_fast_bad);
        if (buf_fast_bad) WARN("SNX_ARCEUS_PERF_BUF_FAST expects 0 through 7, keeping off\n");
        int vcache_bad;
        g_perf_vcache = vk_vcache_parse(getenv("SNX_ARCEUS_PERF_VCACHE"), &vcache_bad);
        if (vcache_bad) WARN("SNX_ARCEUS_PERF_VCACHE expects 0 through 3, keeping off\n");
        int defer_clear_bad;
        g_perf_defer_clear = vk_defer_clear_parse(apple_perf_env("SNX_ARCEUS_PERF_DEFER_CLEAR", "3"), &defer_clear_bad);
        if (defer_clear_bad) WARN("SNX_ARCEUS_PERF_DEFER_CLEAR expects 0, 1, 2 or 3, keeping off\n");
        int depth_fb_bad;
        g_perf_depth_feedback = vk_depth_fb_parse(apple_perf_env("SNX_ARCEUS_PERF_DEPTH_FEEDBACK", "1"), &depth_fb_bad);
        if (depth_fb_bad) WARN("SNX_ARCEUS_PERF_DEPTH_FEEDBACK expects 0 through 2, keeping off\n");
        int present_bad;
        g_perf_present_fast = vk_present_fast_parse(apple_perf_env("SNX_ARCEUS_PERF_PRESENT_FAST", "2"), &present_bad);
        if (present_bad) WARN("SNX_ARCEUS_PERF_PRESENT_FAST expects 0 through 2, keeping off\n");
        int frames_bad = 0;
        g_vk_frames =
            vk_frames_parse(apple_perf_env("SNX_ARCEUS_PERF_FRAMES", "3"), &g_vk_recycle_prewait, &frames_bad);
        if (frames_bad) WARN("SNX_ARCEUS_PERF_FRAMES expects 0, 2 or 3, keeping 2\n");
        int blit2d_bad;
        g_perf_blit2d_copy = vk_blit2d_copy_parse(apple_perf_env("SNX_ARCEUS_PERF_BLIT2D_COPY", "2"), &blit2d_bad);
        if (blit2d_bad) WARN("SNX_ARCEUS_PERF_BLIT2D_COPY expects 0 through 2, keeping off\n");
        const char* draw_fast = getenv("SNX_ARCEUS_PERF_DRAW_FAST");
        g_perf_draw_fast = !draw_fast ? 7 :
                           *draw_fast >= '0' && *draw_fast <= '7' && !draw_fast[1] ? *draw_fast - '0' : 0;
        if (!g_perf_draw_fast && draw_fast && *draw_fast && strcmp(draw_fast, "0"))
            WARN("SNX_ARCEUS_PERF_DRAW_FAST expects 0 through 7, disabling draw shortcuts\n");
        int defer_bad;
        g_perf_own_defer = vk_own_defer_parse(getenv("SNX_ARCEUS_PERF_OWN_DEFER"), &defer_bad);
        if (defer_bad) WARN("SNX_ARCEUS_PERF_OWN_DEFER expects 0, 1, 2 or 3, using 0\n");
        int src_fast_bad;
        g_perf_src_fast = vk_src_fast_parse(getenv("SNX_ARCEUS_PERF_SRC_FAST"), &src_fast_bad);
        if (src_fast_bad) WARN("SNX_ARCEUS_PERF_SRC_FAST expects 0 or 1, using 0\n");
        int uma_own_bad;
        g_perf_uma_own = vk_uma_own_parse(apple_perf_env("SNX_ARCEUS_PERF_UMA_OWN", "2"), &uma_own_bad);
        if (uma_own_bad) WARN("SNX_ARCEUS_PERF_UMA_OWN expects 0 through 2, keeping off\n");
        int xs_batch_bad;
        g_perf_xs_batch = vk_xs_batch_parse(apple_perf_env("SNX_ARCEUS_PERF_XS_BATCH", "1"), &xs_batch_bad);
        if (xs_batch_bad) WARN("SNX_ARCEUS_PERF_XS_BATCH expects 0 or 1, keeping off\n");
        int atlas_fresh_bad;
        g_perf_atlas_fresh = vk_atlas_fresh_parse(apple_perf_env("SNX_ARCEUS_ATLAS_FRESH", "1"), &atlas_fresh_bad);
        if (atlas_fresh_bad) WARN("SNX_ARCEUS_ATLAS_FRESH expects 0 or 1, keeping off\n");
        int overlap_bad;
        g_perf_pipe_overlap = vk_pipe_overlap_parse(apple_perf_env("SNX_ARCEUS_PIPE_OVERLAP", "6"), &overlap_bad);
        if (overlap_bad) WARN("SNX_ARCEUS_PIPE_OVERLAP expects 0 to 7, keeping off\n");
        int submit_us_bad;
        g_perf_submit_ns = vk_submit_us_parse(apple_perf_env("SNX_ARCEUS_PERF_SUBMIT_US", "6000"), &submit_us_bad);
        if (submit_us_bad) WARN("SNX_ARCEUS_PERF_SUBMIT_US expects 0 or 100 through 100000, keeping 1000 us\n");
        int dynamic_vi_bad;
        g_perf_dynamic_vi = vk_dynamic_vi_parse(getenv("SNX_ARCEUS_PERF_DYNAMIC_VI"), &dynamic_vi_bad);
        if (dynamic_vi_bad) WARN("SNX_ARCEUS_PERF_DYNAMIC_VI expects 0 or 1, keeping off\n");
        int desc_recycle_bad;
        g_perf_desc_recycle = vk_desc_recycle_parse(getenv("SNX_ARCEUS_PERF_DESC_RECYCLE"), &desc_recycle_bad);
        if (desc_recycle_bad) WARN("SNX_ARCEUS_PERF_DESC_RECYCLE expects 0 or 1, keeping off\n");
        int blit_bad;
        g_perf_blit_async = vk_blit_async_parse(apple_perf_env("SNX_ARCEUS_PERF_BLIT_ASYNC", "1"), &blit_bad);
        if (blit_bad) WARN("SNX_ARCEUS_PERF_BLIT_ASYNC expects 0 or 1, keeping off\n");
        int guest_read_bad;
        g_perf_guest_read_gpu =
            vk_guest_read_gpu_parse(default_perf_env("SNX_ARCEUS_PERF_GUEST_READ_GPU", "3"), &guest_read_bad);
        if (guest_read_bad) WARN("SNX_ARCEUS_PERF_GUEST_READ_GPU expects 0 through 3, keeping off\n");
        int copyable_bad;
        g_perf_copyable_fast =
            vk_copyable_fast_parse(default_perf_env("SNX_ARCEUS_PERF_COPYABLE_FAST", "7"), &copyable_bad);
        if (copyable_bad) WARN("SNX_ARCEUS_PERF_COPYABLE_FAST expects 0 through 7, keeping off\n");
        int rt_sample_bad;
        g_perf_rt_sample_hash = vk_rt_sample_hash_parse(getenv("SNX_ARCEUS_PERF_RT_SAMPLE_HASH"), &rt_sample_bad);
        if (rt_sample_bad) WARN("SNX_ARCEUS_PERF_RT_SAMPLE_HASH expects 0 or 1, keeping off\n");
        int release_mask_bad;
        g_perf_release_mask =
            vk_release_mask_parse(default_perf_env("SNX_ARCEUS_PERF_RELEASE_MASK", "1"), &release_mask_bad);
        if (release_mask_bad) WARN("SNX_ARCEUS_PERF_RELEASE_MASK expects 0 or 1, keeping off\n");
        int subpage_bad;
        gpu_set_write_subpage(write_subpage_parse(default_perf_env("SNX_ARCEUS_PERF_WRITE_SUBPAGE", "2"), &subpage_bad));
        if (subpage_bad) WARN("SNX_ARCEUS_PERF_WRITE_SUBPAGE expects 0 through 2, keeping off\n");
        int pend_bitmap_bad;
        g_perf_pend_bitmap = vk_pend_bitmap_parse(default_perf_env("SNX_ARCEUS_PERF_PEND_BITMAP", "1"), &pend_bitmap_bad);
        if (pend_bitmap_bad) WARN("SNX_ARCEUS_PERF_PEND_BITMAP expects 0 or 1, keeping off\n");
        int alias_skip_bad;
        g_perf_alias_skip = gpu_alias_skip_parse(default_perf_env("SNX_ARCEUS_PERF_ALIAS_SKIP", "1"), &alias_skip_bad);
        if (alias_skip_bad) WARN("SNX_ARCEUS_PERF_ALIAS_SKIP expects 0 or 1, keeping off\n");
        int slice_begin_bad;
        g_perf_slice_begin = vk_slice_begin_parse(getenv("SNX_ARCEUS_PERF_SLICE_BEGIN"), &slice_begin_bad);
        if (slice_begin_bad) WARN("SNX_ARCEUS_PERF_SLICE_BEGIN expects 0 or 1, keeping off\n");
        int sample_peek_bad;
        g_perf_sample_peek = vk_sample_peek_parse(apple_perf_env("SNX_ARCEUS_PERF_SAMPLE_PEEK", "1"), &sample_peek_bad);
        if (sample_peek_bad) WARN("SNX_ARCEUS_PERF_SAMPLE_PEEK expects 0 or 1, keeping off\n");
        int barrier_bad;
        g_perf_barrier_coalesce =
            vk_barrier_coalesce_parse(apple_perf_env("SNX_ARCEUS_PERF_BARRIER_COALESCE", "15"), &barrier_bad);
        if (barrier_bad) WARN("SNX_ARCEUS_PERF_BARRIER_COALESCE expects 0 through 15, keeping all barriers\n");
        const char* compute_submit = getenv("SNX_ARCEUS_PERF_COMPUTE_SUBMIT");
        g_perf_compute_submit = compute_submit && !strcmp(compute_submit, "1");
        int const_fast_bad;
        g_perf_const_fast = gpu_const_fast_parse(getenv("SNX_ARCEUS_PERF_CONST_FAST"), &const_fast_bad);
        if (const_fast_bad) WARN("SNX_ARCEUS_PERF_CONST_FAST expects 0 through 5, using 0\n");
        const char* cpu_fast = getenv("SNX_ARCEUS_PERF_CPU_FAST");
        g_perf_cpu_fast = vk_perf_cpu_fast_parse(cpu_fast);
        if (!g_perf_cpu_fast && cpu_fast && *cpu_fast && strcmp(cpu_fast, "0"))
            WARN("SNX_ARCEUS_PERF_CPU_FAST expects 0, 1, 2 or 3, using 0\n");
        int hold_walk_bad;
        g_perf_hold_walk = vk_hold_walk_parse(getenv("SNX_ARCEUS_PERF_HOLD_WALK"), &hold_walk_bad);
        if (hold_walk_bad) WARN("SNX_ARCEUS_PERF_HOLD_WALK expects 0 through 7, using 0\n");
        const char* pend_gain = getenv("SNX_ARCEUS_PERF_PEND_GAIN");
        g_perf_pend_gain = vk_pend_gain_parse(pend_gain);
        if (!g_perf_pend_gain && pend_gain && *pend_gain && strcmp(pend_gain, "0"))
            WARN("SNX_ARCEUS_PERF_PEND_GAIN expects 0, 1, 2 or 3, using 0\n");
        const char* arena = getenv("SNX_ARCEUS_PERF_OWN_ARENA");
        g_perf_own_arena = !arena || !strcmp(arena, "1");
        if (!g_perf_own_arena && arena && *arena && strcmp(arena, "0"))
            WARN("SNX_ARCEUS_PERF_OWN_ARENA expects 0 or 1, using dedicated buffers\n");
        int dyn_bad;
        g_perf_dyn_ubo = vk_dyn_ubo_parse(getenv("SNX_ARCEUS_PERF_DYN_UBO"), &dyn_bad);
        if (dyn_bad) WARN("SNX_ARCEUS_PERF_DYN_UBO expects 0, 1, 2 or 3, using static uniforms\n");
        const char* inplace = getenv("SNX_ARCEUS_PERF_INPLACE"); /* 4 by default (gpu/perf_times.h, PERF-17) */
        g_perf_inplace = perf_level(inplace, 1, 4);
        if (g_perf_inplace) {
            LOG("perf-inplace: EXPERIMENT level %d: a read binds the newest result sharing a byte in place%s%s%s\n",
                g_perf_inplace, g_perf_inplace >= 2 ? ", a vertex stream over pending results at its exact length" : "",
                g_perf_inplace >= 3 ? ", a read skips the reuse barrier with no writable result handed out since" : "",
                g_perf_inplace >= 4 ? ", a writable composition skips gfx_overlay with no byte to copy" : "");
        } else if (inplace && *inplace && strcmp(inplace, "0"))
            LOG("perf-inplace: '%s' is not 0 to 4, off\n", inplace);
        const char* query = getenv("SNX_ARCEUS_PERF_QUERY"); /* on by default (gpu/perf_times.h, PERF-19) */
        g_perf_query = perf_level(query, 1, 1);
        if (g_perf_query)
            LOG("perf-query: EXPERIMENT on, a samples-passed report keeps the pass open and its counts are copied at "
                "the submission's end, or at half the query ring\n");
        const char* sample = getenv("SNX_ARCEUS_PERF_SAMPLE"); /* on by default (gpu/perf_times.h, PERF-24) */
        g_perf_sample = perf_level(sample, 1, 1);
        if (g_perf_sample)
            LOG("perf-sample: EXPERIMENT on, with write tracking a buffer's full check takes no sampled hash (only the "
                "check without write tracking reads one)\n");
        const char* compare = getenv("SNX_ARCEUS_PERF_COMPARE"); /* 2 by default (gpu/perf_times.h, PERF-28) */
        g_perf_compare = perf_level(compare, 2, 2); /* 1 was PERF-28 1a, not kept and removed */
        if (g_perf_compare == 2)
            LOG("perf-compare: EXPERIMENT level 2, a landing's whole-size masked pass finds its changed runs, and its "
                "walk and a binding's walk visit only the pending results on their pages\n");
        const char* scan = getenv("SNX_ARCEUS_PERF_SCAN"); /* on by default (gpu/nvn/nvn_cmdlist.h, PERF-33 part 2) */
        g_nvn_oplist_marks = perf_level(scan, 1, 1); /* before any list is recorded */
        {
            const char* nu = getenv("SNX_ARCEUS_PERF_NVN_UNREF");
            int bad = 0;
            g_perf_nvn_unref = nvn_perf_unref_parse(nu, &bad);
            if (bad)
                WARN("perf-nvn-unref: '%s' is not 0 or 1, off\n", nu ? nu : "");
            else if (g_perf_nvn_unref)
                LOG("perf-nvn-unref: on (marks walk, inline stack, frame_finish lock split)\n");
        }
        {
            int bad;
            g_nvn_defer_free = nvn_default_on_parse(getenv("SNX_ARCEUS_LISTS_DEFER_FREE"), &bad);
            if (bad) WARN("SNX_ARCEUS_LISTS_DEFER_FREE expects 0 or 1, keeping off\n");
            if (g_nvn_defer_free) LOG("nvn: deferred list destruction enabled\n");
            g_nvn_op_inline = nvn_default_on_parse(getenv("SNX_ARCEUS_OP_INLINE"), &bad);
            if (bad) WARN("SNX_ARCEUS_OP_INLINE expects 0 or 1, keeping off\n");
            if (g_nvn_op_inline) LOG("nvn: fixed-size CALL and state writes enabled\n");
            g_nvn_call_one = nvn_default_on_parse(getenv("SNX_ARCEUS_CALL_ONE"), &bad);
            if (bad) WARN("SNX_ARCEUS_CALL_ONE expects 0 or 1, keeping off\n");
            if (g_nvn_call_one) LOG("nvn: single-handle CALL recording enabled\n");
        }
        if (g_nvn_oplist_marks)
            LOG("perf-scan: EXPERIMENT on, a list's fence, wait and call ops are marked as they are appended and the "
                "submit reads them at their marks, not by walking every op\n");
        {
            const char* asagiri = getenv("SNX_ARCEUS_ASAGIRI_NATIVE");
            int bad = 0;
            g_nvn_asagiri_native = nvn_asagiri_native_parse(asagiri, g_settings.nvn_legacy, &bad);
            if (bad)
                WARN("asagiri-native: '%s' is not 0 or 1, off\n", asagiri ? asagiri : "");
            else if (g_nvn_asagiri_native)
                LOG("asagiri-native: requested native recording and presentation\n");
            const char* async_present = getenv("SNX_ARCEUS_ASAGIRI_ASYNC_PRESENT");
            bad = 0;
            g_nvn_asagiri_async_present = nvn_asagiri_async_present_parse(async_present, &bad);
            if (bad)
                WARN("asagiri-async-present: '%s' is not 0, 1 or 2, off\n", async_present ? async_present : "");
            else if (g_nvn_asagiri_async_present == 1)
                LOG("asagiri-async-present: 1 (2-slot async display copy ring)\n");
            else if (g_nvn_asagiri_async_present == 2)
                LOG("asagiri-async-present: 2 (2-slot deferred async display copy ring)\n");
            const char* lazy_watch = getenv("SNX_ARCEUS_ASAGIRI_LAZY_WATCH");
            bad = 0;
            g_nvn_asagiri_lazy_watch = nvn_asagiri_lazy_watch_parse(lazy_watch, &bad);
            if (bad)
                WARN("asagiri-lazy-watch: '%s' is not 0, 1 or 2, off\n", lazy_watch ? lazy_watch : "");
            else if (g_nvn_asagiri_lazy_watch == 1)
                LOG("asagiri-lazy-watch: 1 (lazy GPU-written range hold with write-watch sync)\n");
            else if (g_nvn_asagiri_lazy_watch == 2)
                LOG("asagiri-lazy-watch: 2 (lazy hold + skip InvalidateMappedRange eager readback)\n");
            const char* ww_bufs = getenv("SNX_ARCEUS_ASAGIRI_WW_BUFFERS");
            bad = 0;
            const int ww_req = nvn_asagiri_ww_buffers_parse(ww_bufs, &bad);
            if (bad)
                WARN("asagiri-ww-buffers: '%s' is not 0 or 1, off\n", ww_bufs ? ww_bufs : "");
            else if (ww_req) {
#if defined(_WIN32)
                g_nvn_asagiri_ww_buffers = 1;
                LOG("asagiri-ww-buffers: 1 (unified write-watch buffer dirty tracking)\n");
#else
                WARN("asagiri-ww-buffers: write-watch buffer tracking requires Windows, off\n");
#endif
            }
        }
        const char* patch_hash = getenv("SNX_ARCEUS_PATCH_HASH"); /* a fix, off by default (gpu/vk/buffer.c) */
        g_patch_hash = patch_hash && !strcmp(patch_hash, "1");
        if (g_patch_hash)
            LOG("patch-hash: EXPERIMENT on, a buffer patched in place is taken as changed at its next full check, and "
                "the checks without write tracking do not skip it\n");
        const char* frame_log = getenv("SNX_ARCEUS_FRAME_LOG"); /* log only, DAILY-LT (gpu/frame_log.h) */
        g_frame_log = frame_log && !strcmp(frame_log, "1");
        if (g_frame_log)
            LOG("frame-log: on, every interval between present posts in microseconds, lines every %u presents\n",
                FRAME_LOG_WINDOW);
        const char* latency = getenv("SNX_ARCEUS_LATENCY_PROBE"); /* log only, DAILY-LT (gpu/frame_log.h) */
        g_latency_probe = latency && !strcmp(latency, "1");
        if (g_latency_probe)
            LOG("latency-probe: on, a scripted press is stamped where HID hands it to the guest, %u presents before "
                "and %u from it get a line with a %ux%u picture difference\n",
                LAT_BEFORE, LAT_AFTER, LAT_W, LAT_H);
        /* masked stores in the landing (gpu/vk/landing.h), 3 by default, the only level left: 1 and 2 were removed */
        g_perf_landing = perf_level(landing, 3, 3);
        g_landing_masked = g_perf_landing && landing_masked_supported(); /* the CPU and OS check, once */
        g_landing_avx2 = g_perf_landing && landing_avx2_supported();
        if (landing && (!strcmp(landing, "1") || !strcmp(landing, "2")))
            LOG("perf-landing: level %s was removed (research 19:31), storage results land as with it =0\n",
                landing);
        if (g_perf_landing)
            LOG("perf-landing: on (level 3), storage results land %s\n",
                g_landing_masked && g_landing_avx2
                    ? "with 64-byte masked stores (AVX-512BW), 32-byte run masks (AVX2) without a host pointer"
                    : g_landing_masked ? "with 64-byte masked stores (AVX-512BW)"
                                       : g_landing_avx2 ? "with 32-byte run masks (AVX2)"
                                                        : "with word compares: no AVX2 on this CPU or OS");
        if (g_perf_times)
            LOG("perf-times: on, a line every %u presents (SNX_ARCEUS_PERF_TIMES)%s\n", PERF_TIMES_WINDOW,
                g_perf_times > 1 ? ", with the record of every byte as written" : "");
    }
    /* SNX_ARCEUS_NVN_BLEND_TARGETS: a blend slot per colour target in the native replay (nvn_blend_slots.h), on by
       default (it repairs the over-bright opening), 0 turns it off */
    {
        const char* targets = getenv("SNX_ARCEUS_NVN_BLEND_TARGETS");
        g_nvn_blend_targets = !(targets && !strcmp(targets, "0"));
        if (g_nvn_blend_targets && targets && *targets && strcmp(targets, "1"))
            WARN("nvn-blend-targets: SNX_ARCEUS_NVN_BLEND_TARGETS=%s is not 1 or 0, kept on\n", targets);
        if (g_nvn_blend_targets)
            LOG("nvn-blend-targets: on, the native replay keeps each colour target's blend bind and the draw sends "
                "them all in bind order, a line every 600 presents (SNX_ARCEUS_NVN_BLEND_TARGETS, 0 turns it off)\n");
    }
    /* the header the log summary reads (common/utilities/logscan.c): no folder in it, since players attach the log to
       public reports and the folder names their account */
    LOG(SNX_PROGRAM_NAME " - %s\n", title);
    LOG("build: %s\n", snx_build_info());
    {
        char sys[384];
        plat_system_info(sys, sizeof sys);
        LOG("system: %s\n", sys);
    }
    switch (snx_old_data_dir(g_exedir[0] ? g_exedir : NULL)) {
        case SNX_OLD_DATA_PORTABLE:
            LOG("data: %s is not used (no migration)\n",
                "an old " SNX_OLD_PORTABLE_DIR " folder beside the program");
            break;
        case SNX_OLD_DATA_USER:
            LOG("data: %s is not used (no migration)\n", SNX_OLD_USER_FOLDER_TEXT);
            break;
        default: break;
    }
    {
        char list[HUD_DEBUG_MAX];
        if (options_debug(INI_CHANGED_DEFAULT, list, sizeof list))
            LOG("debug: %s; shown at the top of the picture while the game runs\n", list);
    }
    /* after the header, so the client's own lines do not come before it and a capture that cannot start still leaves
       a log: it is asked for by a setting, and a run without it is better than no run */
    if (snx_tracy_init(title)) WARN("tracy: no capture this run; it goes on without one\n");
    say_old_layout();
    /* before the JIT's first load (jit_init, arm.c's blocks, the GPU's macros), and only when asked: GDB stops the
       game to read each one */
    if (g_opt_gdb && g_settings.gdb_jit_symbols) {
        snx_gdb_jit_enable();
        LOG("gdb: the code the JIT compiles is named to GDB (gdb_jit=1): it stops the game for each compile while "
            "attached\n");
    }
    if (g_addon) LOG("game: the update of the game in %s, with its settings and saves\n", base);
    snx_ir_slp_vectorizer(g_settings.slp_vectorizer); /* before the JIT's first compile too */
    snx_ir_fpsr_flags(g_settings.fpsr_flags);
    snx_ir_volatile_memory(g_settings.volatile_load_stores);

    fs_init(); /* the npdm is read through it, and mem_init's layout comes before */
    npdm_layout(); /* the address space type's layout, before mem_init sizes its blocks in it */
    mem_init();
    if (g_settings.memory_fit) { /* before the game allocates: what the process holds is the runtime's alone */
        SnxU64 available = 0, footprint = snx_footprint();
        mem_fit(snx_memory_available(&available) && footprint, available, footprint);
    }
    int aff_bad;
    int win_aff = win_affinity_parse(getenv("SNX_ARCEUS_WIN_AFFINITY"), &aff_bad);
    if (aff_bad) WARN("SNX_ARCEUS_WIN_AFFINITY expects 0, 1 or 2, keeping off\n");
    plat_affinity_init(win_aff);
    {
        int spin_bad = 0;
        const char* kspin = getenv("SNX_ARCEUS_KERNEL_SPIN");
        g_kernel_spin = kernel_spin_parse(kspin, &spin_bad);
        if (spin_bad) WARN("kernel-spin: '%s' is not 0 or an odd mask up to 31, off\n", kspin ? kspin : "");
        else if (!kspin || *kspin)
            LOG("kernel-spin: mask=%d core_wait=%d sleep=%d lock=%d addr_fast=%d\n", g_kernel_spin,
                kernel_spin_on(KSPIN_NO_CORE), kernel_spin_on(KSPIN_NO_SLEEP), kernel_spin_on(KSPIN_NO_LOCK),
                kernel_spin_on(KSPIN_NO_ADDR));
    }
    kernel_init();
    {
        int w27_bad = 0;
        const char* w27_svc = getenv("SNX_ARCEUS_W27_SVC_FAST");
        g_w27_svc_fast = w27_svc_fast_parse(w27_svc, &w27_bad);
        if (w27_bad) WARN("w27-svc-fast: '%s' is not 0 or 1, keeping off\n", w27_svc ? w27_svc : "");
        else if (w27_svc) LOG("w27-svc-fast: %s (override)\n", g_w27_svc_fast ? "on" : "off");
        const char* w27_sync = getenv("SNX_ARCEUS_W27_SYNC_FLAG");
        g_nvn_w27_sync_flag = nvn_w27_flag_parse(w27_sync, &w27_bad);
        if (w27_bad) WARN("w27-sync-flag: '%s' is not 0 or 1, keeping off\n", w27_sync ? w27_sync : "");
        else if (w27_sync) LOG("w27-sync-flag: %s (override)\n", g_nvn_w27_sync_flag ? "on" : "off");
        const char* w27_pin = getenv("SNX_ARCEUS_W27_MULTI_PIN");
        g_nvn_w27_multi_pin = nvn_w27_flag_parse(w27_pin, &w27_bad);
        if (w27_bad) WARN("w27-multi-pin: '%s' is not 0 or 1, keeping off\n", w27_pin ? w27_pin : "");
        else if (w27_pin) LOG("w27-multi-pin: %s (override)\n", g_nvn_w27_multi_pin ? "on" : "off");
        const char* w27_objs = getenv("SNX_ARCEUS_W27_OBJS_CACHE");
        g_nvn_w27_objs_cache = nvn_w27_flag_parse(w27_objs, &w27_bad);
        if (w27_bad) WARN("w27-objs-cache: '%s' is not 0 or 1, keeping off\n", w27_objs ? w27_objs : "");
        else if (w27_objs) LOG("w27-objs-cache: %s (override)\n", g_nvn_w27_objs_cache ? "on" : "off");
#if SNX_ASAGIRI_WATCH
        const char* w27_watch = getenv("SNX_ARCEUS_W27_WATCH_FAST");
        const int w27_watch_on = nvn_w27_flag_parse(w27_watch, &w27_bad);
        own_watch_w27_fast_set(w27_watch_on);
        if (w27_bad) WARN("w27-watch-fast: '%s' is not 0 or 1, keeping off\n", w27_watch ? w27_watch : "");
        else if (w27_watch) LOG("w27-watch-fast: %s (override)\n", w27_watch_on ? "on" : "off");
#endif
        const char* w27_disp = getenv("SNX_ARCEUS_W27_DISPATCH_FAST");
        g_nvn_w27_dispatch_fast = nvn_w27_flag_parse(w27_disp, &w27_bad);
        if (w27_bad) WARN("w27-dispatch-fast: '%s' is not 0 or 1, keeping off\n", w27_disp ? w27_disp : "");
        else if (w27_disp) LOG("w27-dispatch-fast: %s (override)\n", g_nvn_w27_dispatch_fast ? "on" : "off");
        const char* w27_unref = getenv("SNX_ARCEUS_W27_DEFER_UNREF");
        g_nvn_w27_defer_unref = nvn_w27_flag_parse(w27_unref, &w27_bad);
        if (w27_bad) WARN("w27-defer-unref: '%s' is not 0 or 1, keeping off\n", w27_unref ? w27_unref : "");
        else if (w27_unref) LOG("w27-defer-unref: %s (override)\n", g_nvn_w27_defer_unref ? "on" : "off");
    }
    kernel_profile_name = kernel_sdk_name;
    kernel_profile_current = kthread_cur;
    kernel_profile_reset_gpu = nvn_gt_reset_threads;
    nvn_gt_profile_register_threads(kernel_profile_tls_slot, kernel_profile_take);
    nvn_gt_register_cached(kernel_profile_cached_tls);
    nvn_gt_profile_register_svc(kernel_sync_profile_set, kernel_sync_profile_take);
    {
        int w28_bad = 0;
        const char* w28_objs = getenv("SNX_ARCEUS_W28_OBJS_STRIPED");
        g_nvn_w28_objs_striped = nvn_w28_flag_parse(w28_objs, &w28_bad);
        if (w28_bad) WARN("w28-objs-striped: '%s' is not 0 or 1, keeping off\n", w28_objs ? w28_objs : "");
        else if (w28_objs) LOG("w28-objs-striped: %s (override)\n", g_nvn_w28_objs_striped ? "on" : "off");
        const char* w28_call = getenv("SNX_ARCEUS_W28_CALL_BATCH");
        g_nvn_w28_call_batch = nvn_w28_flag_parse(w28_call, &w28_bad);
        if (w28_bad) WARN("w28-call-batch: '%s' is not 0 or 1, keeping off\n", w28_call ? w28_call : "");
        else if (w28_call) LOG("w28-call-batch: %s (override)\n", g_nvn_w28_call_batch ? "on" : "off");
#if SNX_ASAGIRI_WATCH
        const char* w28_watch = getenv("SNX_ARCEUS_W28_WATCH_SINGLE_TIER");
        const int w28_watch_on = nvn_w28_flag_parse(w28_watch, &w28_bad);
        own_watch_w28_single_tier_set(w28_watch_on);
        if (w28_bad) WARN("w28-watch-single-tier: '%s' is not 0 or 1, keeping off\n", w28_watch ? w28_watch : "");
        else if (w28_watch) LOG("w28-watch-single-tier: %s (override)\n", w28_watch_on ? "on" : "off");
        int w29_bad = 0;
        const char* w29_watch = getenv("SNX_ARCEUS_W29_WATCH_PRECISE");
        const int w29_watch_on = nvn_w29_flag_parse(w29_watch, &w29_bad);
        own_watch_w29_precise_set(w29_watch_on);
        if (w29_bad) WARN("w29-watch-precise: '%s' is not 0 or 1, keeping off\n", w29_watch ? w29_watch : "");
        else if (w29_watch) LOG("w29-watch-precise: %s (override)\n", w29_watch_on ? "on" : "off");
#endif
        int w29_call_bad = 0;
        const char* w29_call = getenv("SNX_ARCEUS_W29_CALL_ONE_FAST");
        g_nvn_w29_call_one_fast = nvn_w29_flag_parse(w29_call, &w29_call_bad);
        if (w29_call_bad) WARN("w29-call-one-fast: '%s' is not 0 or 1, keeping off\n", w29_call ? w29_call : "");
        else if (w29_call) LOG("w29-call-one-fast: %s (override)\n", g_nvn_w29_call_one_fast ? "on" : "off");
        int w29_buf_bad = 0;
        const char* w29_buf = getenv("SNX_ARCEUS_W29_BUF_TLS_COMPACT");
        g_nvn_w29_buf_tls_compact = nvn_w29_flag_parse(w29_buf, &w29_buf_bad);
        if (w29_buf_bad) WARN("w29-buf-tls-compact: '%s' is not 0 or 1, keeping off\n", w29_buf ? w29_buf : "");
        else if (w29_buf) LOG("w29-buf-tls-compact: %s (override)\n", g_nvn_w29_buf_tls_compact ? "on" : "off");
    }
    dispatch_init();
    if (g_arm_mod) arm_dispatch_init();
    load_hints();
    {
        int loaded = loader_load();
        if (loaded == SNX_LOADER_NOMEM)
            fatal("Out of host memory for the game's executables. See the .log for details.");
        if (loaded) fatal_game_files("Could not load the game executables. See the .log for details.");
    }
    kernel_load_symbols();
    nvn_native_init(); /* before the trace, which wraps the slots that the native layer fills */
    nvn_trace_init();
    draw_record_init(); /* wraps g_renderer, before the video and the GPU thread */
    arceus_clock_init();
    /* after the trace, which says whether calls must go through the slots it wraps. The JIT compiles A64: a 32-bit
       game's blocks are arm.c's, and its hints are A32 block keys the JIT must not warm-compile */
    if (!g_arm_mod) jit_init();
    if (!g_arm_mod) arceus_clock_post_jit();
    read_npdm();
    svc_core_init();
    {
        char version[16];
        am_display_version(version);
        LOG("game: %016llx, version %s\n", (unsigned long long)g_hle.kernel.title_id, version);
    }
    svc_fs_init();
    svc_hid_init();
    svc_vi_init();
    svc_pl_init();
    nv_init();
    romfs_init();
    gpu_init();
    {
        char addons[256];
        addons_line(addons, sizeof addons);
        if (addons[0]) LOG("game: played with %s\n", addons);
        video_init(title, addons);
        snx_progress_done(SNX_PROGRESS_STAGE_START);
    }
    if (g_settings.profiler) {
#if defined(_WIN32)
        plat_prof_start();
        LOG("profiler: on, profile.txt and profile-<seconds>.txt every 10 seconds, per thread\n");
#else
        LOG("the CPU profiler is Windows only, profile=1 does nothing here\n");
#endif
    }
    prepare_wait(title);
    if (!g_quit) {
        snx_progress_stage(SNX_PROGRESS_STAGE_RUN);
        kernel_run_main(mod->mods[0].base + mod->mods[0].text_off, mod->main_stack, (int)mod->main_prio,
                        (int)mod->main_core);
    }
    frontend_loop();
    status = SNX_EXIT_OK;
done:
    plat_affinity_shutdown();
    return status;
}

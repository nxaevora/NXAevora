# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
add_library(scarletnx-common STATIC
    utilities/common.c utilities/process.c utilities/font.c utilities/ini_lines.c utilities/game_ini.c utilities/pad_map.c
    utilities/progress.c
    utilities/pad_screen.c utilities/users.c utilities/logscan.c utilities/logzip.c utilities/language_tag.c utilities/mods.c utilities/patches.c utilities/cheat_list.c utilities/state_header.c
    utilities/spirv_emit.c
    cpu/aarch64/a64_decoder.c cpu/recompiler/codegen.c cpu/recompiler/variants.c runtime/cas128.c)
target_compile_definitions(scarletnx-common PRIVATE _CRT_SECURE_NO_WARNINGS
    SNX_HOST_COMPILER="${CMAKE_C_COMPILER}"
    SNX_CPU_INCLUDE="${CMAKE_CURRENT_SOURCE_DIR}/cpu/aarch64"
    SNX_SOURCE_INCLUDE="${PROJECT_SOURCE_DIR}/src")
target_compile_options(scarletnx-common PRIVATE -Wall -Wextra -Werror=missing-prototypes)
# RtAPI.cas128's compare-and-swap is cmpxchg16b with cx16, and a libatomic call without, which nothing here links
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set_source_files_properties(runtime/cas128.c PROPERTIES COMPILE_OPTIONS -mcx16)
endif()
target_link_libraries(scarletnx-common PUBLIC Threads::Threads ${CMAKE_DL_LIBS} snx_miniz)
# the menus' icons, beside the VGA font (utilities/font.c): the launcher's font and the game menu's atlas draw them
include("${PROJECT_SOURCE_DIR}/cmake/gui_icons.cmake")
target_sources(scarletnx-common PRIVATE "${snx_gui_icons_c}")
install(FILES "${PROJECT_SOURCE_DIR}/src/gui/FONT-NOTICE.txt" DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/scarletnx)
# cmake/gui_icons.cmake compiles icons.hex, and refuses a glyph missing, blank or out of its place by its icon
if(BUILD_TESTING)
    add_test(NAME gui_icons COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${PROJECT_SOURCE_DIR}"
             "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/gui-icons-test" -P "${PROJECT_SOURCE_DIR}/tests/gui_icons.cmake")
endif()
# the A64 decoder (cpu/aarch64/a64_decoder.c) tools/a64dec generates from cpu/aarch64/decode/
include("${PROJECT_SOURCE_DIR}/cmake/a64dec.cmake")
snx_a64dec(scarletnx-common)
if(WIN32)
    target_link_libraries(scarletnx-common PUBLIC advapi32)
else()
    target_link_libraries(scarletnx-common PUBLIC m)
endif()

# snx_demangle (utilities/demangle.h): C++ names through the C++ runtime's demangler, for the log summary. C, but what
# links it links the C++ runtime (LINKER_LANGUAGE CXX)
add_library(snx_demangle STATIC utilities/demangle.c)
set_target_properties(snx_demangle PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_compile_options(snx_demangle PRIVATE -pedantic-errors -Wall -Wextra -Werror -Werror=missing-prototypes)
# snx-logscan: the log summary (utilities/logscan.h) as a program, as scarletnx --scan-log, for the game reports
# workflow and the tests: only the C library and the demangler
add_executable(snx-logscan utilities/logscan_main.c utilities/logscan.c)
set_target_properties(snx-logscan PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
                                             LINKER_LANGUAGE CXX RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
target_compile_options(snx-logscan PRIVATE -pedantic-errors -Wall -Wextra -Werror -Werror=missing-prototypes)
target_link_libraries(snx-logscan PRIVATE snx_demangle)

# The setup a first start goes through (utilities/setup.h), the launcher's and the driver's: OpenSSL for the first
# user's random uid
if(TARGET OpenSSL::Crypto)
    add_library(snx_setup STATIC utilities/setup.c)
    target_compile_options(snx_setup PRIVATE -Wall -Wextra -Werror=missing-prototypes)
    target_compile_definitions(snx_setup PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(snx_setup PUBLIC scarletnx-common OpenSSL::Crypto)
endif()

# The same indexed host filesystem and shared immutable file views serve NX. No guest ABI or runtime/platform
# dependency enters this target.
add_library(scarletnx-filesystem STATIC filesystem/tree.c filesystem/host.c)
set_target_properties(scarletnx-filesystem PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON)
target_compile_definitions(scarletnx-filesystem PRIVATE _GNU_SOURCE _FILE_OFFSET_BITS=64 _CRT_SECURE_NO_WARNINGS)
target_compile_options(scarletnx-filesystem PRIVATE -Wall -Wextra -Werror=missing-prototypes)
target_link_libraries(scarletnx-filesystem PUBLIC Threads::Threads)

# The emulated network stack (network/net.h), shared by nx's bsd and sfdnsres. A library of its own so the C99 tools
# don't link Winsock. Not in a tools-only build without tests (snx_runtime_libs, cmake/dependencies.cmake)
if(snx_runtime_libs)
    add_library(scarletnx-net STATIC network/net.c network/net_icmp.c network/net_event.c network/net_dns.c
        network/net_iface.c)
    target_compile_options(scarletnx-net PRIVATE -Wall -Wextra -Werror=missing-prototypes)
    target_link_libraries(scarletnx-net PUBLIC Threads::Threads)
    if(WIN32)
        target_link_libraries(scarletnx-net PUBLIC ws2_32 iphlpapi)
    endif()
endif()

# Local wireless for nx's ldn and bsd (network/net_ldn.h): over the LAN, or through an Eden room (network/net_room.h),
# which is ENet and zstd, fetched for the runtime's build and the tests
if(TARGET snx_enet)
    add_library(scarletnx-ldn STATIC network/net_ldn.c network/net_room.c)
    target_compile_options(scarletnx-ldn PRIVATE -Wall -Wextra -Werror=missing-prototypes)
    target_link_libraries(scarletnx-ldn PUBLIC scarletnx-net PRIVATE snx_enet snx_zstd)
endif()

# What the Vulkan frontend (src/nx/gpu/vk) shares of a device: the instance, queries, the device's choice and the
# swapchain (gpu/vk/). The frontend compiles volk.c, whose functions these call
if(TARGET Vulkan::Headers AND TARGET SDL3::SDL3)
    add_library(snx_vk_common STATIC gpu/vk/vk_common.c gpu/vk/swapchain.c)
    set_target_properties(snx_vk_common PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    target_compile_options(snx_vk_common PRIVATE -pedantic-errors -Wall -Wextra -Werror=missing-prototypes
                                                 -Werror=missing-variable-declarations)
    target_compile_definitions(snx_vk_common PRIVATE VK_NO_PROTOTYPES)
    target_include_directories(snx_vk_common PUBLIC "${volk_SOURCE_DIR}")
    target_link_libraries(snx_vk_common PUBLIC Vulkan::Headers SDL3::SDL3)
endif()

# acc's user picture is a splash drawing (cmake/splash.cmake): Wimsy in Fuddles' colours compiled in as SVG text, and
# lunasvg on plutovg to draw it (utilities/picture.h). Both libraries, and SDL3, come with the NX build, not the tools
if(SNX_BUILD_NX AND NOT SNX_TOOLS_ONLY)
    include("${PROJECT_SOURCE_DIR}/cmake/splash.cmake")
    # The program's icon on the windows it opens, from the 128 PNG of dist/icons compiled in. SDL3 is either the system
    # package or the pinned static source build (cmake/dependencies.cmake)
    include("${PROJECT_SOURCE_DIR}/cmake/window_icon.cmake")
endif()
# On Windows a sanitized test needs the sanitizer runtime's DLLs on PATH. Each folder that adds tests (this one, the
# top level, src/nx) calls this for the ones it has added (the others don't mind the DLLs)
function(snx_sanitizer_path)
    if(NOT (SNX_TEST_SANITIZERS AND WIN32))
        return()
    endif()
    execute_process(COMMAND "${CMAKE_C_COMPILER}" -print-resource-dir
        OUTPUT_VARIABLE resource OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    get_property(tests DIRECTORY PROPERTY TESTS)
    if(tests)
        set_tests_properties(${tests} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${resource}/lib/windows")
    endif()
endfunction()
# this folder's tests: the user picture, the window icon and the menu's icons
if(BUILD_TESTING)
    snx_sanitizer_path()
endif()

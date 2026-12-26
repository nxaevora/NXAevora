# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
# The runtime: one object library per component, linked into scarletnx. Each component sees src/nx/ as its include
# root (#include "hle/kernel/kernel.h"), and the flags and third-party headers every component shares (snx_nx_flags).
#
#   core      startup, options, the game module, crash reports      kernel    threads, sync, memory, IPC
#   hle       the services the game talks to                         video     NVDEC and VIC (host1x)
#   gpu       the GPU front end: GPFIFO, engines, the renderer interface
#   shader    Maxwell shaders to SPIR-V
#   vk        the renderer                                            platform  the OS layer and a window backend

add_library(snx_tracy INTERFACE)
if(SNX_TRACY)
    target_compile_definitions(snx_tracy INTERFACE SNX_TRACY=1)
    target_link_libraries(snx_tracy INTERFACE Tracy::TracyClient)
endif()

add_library(snx_nx_flags INTERFACE)
target_link_libraries(snx_nx_flags INTERFACE scarletnx-common scarletnx-net scarletnx-ldn scarletnx-filesystem
                                           snx_settings snx_tracy)
# Every function and global used across files is declared once, in the header of the file that defines it, and
# everything else is static: a declaration that disagrees with the definition is then a compile error instead of a
# miscompile. Third-party sources keep their own warnings off.
target_compile_options(snx_nx_flags INTERFACE
                       $<$<COMPILE_LANGUAGE:C>:-Werror=missing-prototypes -Werror=missing-variable-declarations>)
target_compile_definitions(snx_nx_flags INTERFACE VK_NO_PROTOTYPES)
target_link_libraries(snx_nx_flags INTERFACE Vulkan::Headers)
target_include_directories(snx_nx_flags BEFORE INTERFACE "${volk_SOURCE_DIR}"
                                                "${VulkanMemoryAllocator_SOURCE_DIR}/include" "${renderdoc_app_SOURCE_DIR}")

function(snx_component name)
    add_library(snx_${name} OBJECT ${ARGN})
    target_link_libraries(snx_${name} PUBLIC snx_nx_flags)
endfunction()

snx_component(core runtime/main.c runtime/arm.c runtime/loader.c runtime/rtapi.c runtime/clock.c runtime/pause.c runtime/state.c runtime/state_slots.c runtime/state_fns.c runtime/state_file.c runtime/crash.c runtime/test_stop.c runtime/options.c
              runtime/settings_cli.c runtime/maintenance_cli.c runtime/startup.c runtime/gdbstub.c runtime/present.c runtime/guest_jit.c
              runtime/cheats.c runtime/arceus_clock.c runtime/arceus_graphics.c runtime/discord_presence.c)
target_link_libraries(snx_core PRIVATE snx_lz4 snx_zstd snx_build_info)
target_include_directories(snx_core SYSTEM PRIVATE "${SNX_LLVM_INCLUDE_DIR}") # main.c includes the LLVM IR API
target_link_libraries(snx_core PUBLIC snx_settings_runtime) # the game's .ini's tables (cmake/settings.cmake)
if(APPLE)
    # main.c's weak snx_module_static, which no build defines yet: ld64 refuses an undefined symbol, weak or not,
    # unless told it is resolved at run time
    target_link_options(snx_core INTERFACE "LINKER:-U,_snx_module_static")
endif()
snx_component(kernel hle/hle.c hle/kernel/kernel.c hle/kernel/thread.c hle/kernel/sync.c hle/svc/svc.c hle/svc/svc_mem.c hle/kernel/debug.c
              memory/mem.c memory/own.c hle/kernel/ipc.c)
# the SVC dispatch, generated from hle/svc/hos.svc
include("${PROJECT_SOURCE_DIR}/cmake/svcgen.cmake")
snx_svcgen(snx_kernel)
snx_component(hle hle/services/services.c hle/services/audren.c hle/services/audren_dsp.c hle/services/pl.c hle/services/pl_font.c hle/services/sm.c hle/services/am.c hle/services/set.c hle/services/time.c hle/services/acc.c hle/services/users.c hle/services/audio.c
              hle/services/misc.c hle/services/ldr.c hle/services/network/bsd.c hle/services/network/dns.c
              hle/services/network/nifm.c hle/services/network/ssl.c hle/services/network/ldn.c hle/services/network/room.c hle/filesystem/fs.c hle/services/hid.c hle/services/hid_motion.c hle/services/hid_touch.c hle/services/vi.c hle/services/nvdrv.c)
# the shared fonts' stand-ins (cmake/shared_fonts.cmake), which hle/services/pl.c hands out
target_sources(snx_hle PRIVATE "${PROJECT_BINARY_DIR}/generated/shared_fonts.c")
# the IPC interfaces of the services (docs/IPC.md): their dispatchers are generated, the handlers are in the services'
# files. A type is defined before the files that use it
include("${PROJECT_SOURCE_DIR}/cmake/swipc.cmake")
snx_swipc(snx_hle FNS ROOT "${CMAKE_CURRENT_SOURCE_DIR}" FILES
          hle/services/types.swipc hle/services/sm.swipc hle/services/set.swipc hle/services/acc.swipc
          hle/services/audio.swipc hle/services/ldr.swipc hle/services/pl.swipc hle/services/time.swipc
          hle/services/misc.swipc hle/services/am.swipc hle/services/hid.swipc
          hle/services/vi.swipc hle/services/nvdrv.swipc hle/services/network/bsd.swipc
          hle/services/network/dns.swipc hle/services/network/nifm.swipc hle/services/network/ssl.swipc
          hle/services/network/ldn.swipc
          hle/filesystem/fs.swipc)
snx_component(video gpu/video/host1x.c gpu/video/nvdec.c gpu/video/vp9_rebuild.cpp gpu/video/vic.c)
target_link_libraries(snx_video PRIVATE FFmpeg::avcodec)
# hwopus (hle/services/audio.c) decodes Opus with FFmpeg too; acc's user picture comes from snx_picture (src/common)
target_link_libraries(snx_hle PRIVATE FFmpeg::avcodec OpenSSL::SSL snx_picture)
snx_component(gpu gpu/gpu.c gpu/perf_times.c gpu/frame_log.c gpu/first_use.c gpu/maxwell/engines.c gpu/maxwell/mme.c gpu/maxwell/mme_hle.c gpu/maxwell/mme_jit.c gpu/maxwell/compute.c gpu/maxwell/fermi2d.c gpu/maxwell/dma.c gpu/maxwell/write_pages.c gpu/maxwell/maxwell3d.c gpu/renderer.c
              gpu/nvn/nvn_asagiri.c gpu/nvn/diag/nvn_trace.c gpu/nvn/diag/nvn_enum_trace.c gpu/nvn/nvn_native.c gpu/nvn/nvn_build.c gpu/nvn/nvn_objtab.c gpu/nvn/nvn_resolve.c gpu/nvn/nvn_cmdlist.c gpu/nvn/nvn_side.c gpu/nvn/nvn_frame.c gpu/nvn/nvn_replay.c gpu/nvn/nvn_rt.c gpu/nvn/nvn_params.c gpu/nvn/diag/nvn_measure.c gpu/nvn/diag/nvn_measure_calc.c gpu/nvn/diag/draw_record.c gpu/nvn/diag/draw_record_sig.c gpu/nvn/test/nvn_selftest.c gpu/nvn/test/nvn_selftest_obj.c gpu/nvn/test/nvn_selftest_res.c gpu/nvn/test/nvn_selftest_cmp.c gpu/nvn/test/nvn_selftest_mem.c gpu/nvn/test/nvn_selftest_rec.c gpu/nvn/test/nvn_selftest_dec.c gpu/nvn/test/nvn_selftest_regdiff.c gpu/nvn/test/nvn_selftest_cmd.c gpu/nvn/test/nvn_selftest_cbstate.c gpu/nvn/test/nvn_exectest.c gpu/shipped_pass.c)
# mme_jit.c compiles the macros mme_hle.c has no implementation for with the LLVM backend
target_link_libraries(snx_gpu PRIVATE snx_llvm)
if(SNX_ASAGIRI AND TARGET asagiri)
    target_compile_definitions(snx_gpu PRIVATE SNX_HAVE_ASAGIRI=1)
    target_link_libraries(snx_gpu PRIVATE asagiri)
endif()
include("${PROJECT_SOURCE_DIR}/cmake/ship_walk.cmake")
snx_ship_walk(gpu/shipped_pass.c)

set(platform runtime/platform/plat.c runtime/platform/plat_sdl.c runtime/platform/unattended.c
             runtime/platform/backend/sdl3.c runtime/platform/backend/imgui_sdl.c runtime/platform/backend/crash_screen.cpp
             runtime/platform/backend/keybind.c
             runtime/platform/backend/gamepad.c runtime/platform/input_mode.c runtime/platform/input_capture.c
             runtime/platform/tracy.c
             runtime/platform/hud.c runtime/platform/overlay.c runtime/platform/stats.c runtime/platform/touch.c
             runtime/platform/ui.c runtime/platform/vpad.c runtime/platform/fatal_screen.c
             runtime/platform/prepare_screen.c
             "${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp"
             "${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp")
if(WIN32)
    list(APPEND platform runtime/platform/plat_win32.c runtime/platform/profiler_win32.c runtime/platform/profile_calc.c)
else()
    list(APPEND platform runtime/platform/plat_posix.c)
endif()
if(SNX_TRACY)
    # the C++ client's connection id, which the C layer's GPU track keys its epochs on
    list(APPEND platform runtime/platform/tracy_conn.cpp)
endif()
snx_component(platform ${platform})
# The crash page's second ImGui context and its SDL3 / SDL renderer backends (runtime/platform/backend/crash_screen.cpp):
# the ImGui tree the engine menu uses, and its IMGUI_USE_WCHAR32 as the core in snx_vk is compiled
target_include_directories(snx_platform PRIVATE "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends")
target_compile_definitions(snx_platform PRIVATE IMGUI_USE_WCHAR32)
set_source_files_properties("${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp"
                            "${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp" PROPERTIES COMPILE_OPTIONS
                            "${snx_third_party_flags}")

snx_component(shader gpu/shader/shader.c gpu/shader/decode.c gpu/shader/corpus.c gpu/shader/shipped.c
                     gpu/shader/spirv_translate.c gpu/shader/spirv_compute.c gpu/shader/structure.c)
# the opcode enum and decoder, generated from gpu/shader/maxwell_opcodes.def
include("${PROJECT_SOURCE_DIR}/cmake/shaderdec.cmake")
snx_shaderdec(snx_shader)
snx_component(vk gpu/vk/landing.c gpu/vk/land_sections.c gpu/vk/renderer.c gpu/vk/device.c gpu/vk/cmd.c gpu/vk/record.c gpu/vk/format.c gpu/vk/surface.c gpu/vk/rt_group.c gpu/vk/texture.c
                 gpu/vk/buffer.c gpu/vk/writeback.c gpu/vk/pipeline.c gpu/vk/pipe_parts.c gpu/vk/pipeline_file.c gpu/vk/render.c gpu/vk/release.c gpu/vk/query.c gpu/vk/compute.c gpu/vk/cs_prepare.c
                 gpu/vk/pending_pages.c gpu/vk/readwatch.c gpu/vk/memory.c gpu/vk/renderdoc.c gpu/vk/astc.c gpu/vk/blocklinear.c gpu/vk/texconv.c gpu/vk/owned.c gpu/vk/nvdec.c gpu/vk/dma.c gpu/vk/blit.c gpu/vk/ui.c gpu/texture/blocklinear.c gpu/texture/depth.c gpu/vk/vic.c gpu/vk/vma.cpp gpu/vk/gpuprof.c
                 gpu/vk/ftz_probe.c gpu/vk/pass_guest.c gpu/vk/xfb_order.c gpu/vk/postfx.c gpu/vk/temporal.c gpu/vk/grade.c gpu/vk/ao.c gpu/vk/foliage.c gpu/vk/vfog.c gpu/vk/bls.c gpu/vk/scene_scale.c gpu/vk/upscaler.c gpu/vk/upscaler_host.c gpu/vk/upscaler_module.c gpu/vk/upscaler_selftest.c gpu/vk/imgui.c gpu/vk/imgui_glue.cpp gpu/vk/imgui_style.cpp gpu/vk/imgui_input.c gpu/vk/imgui_text.c gpu/vk/imgui_events.cpp gpu/vk/imgui_ui.cpp gpu/vk/prepare_view.cpp gpu/vk/crash_view.cpp gpu/vk/toast_view.cpp gpu/vk/vpad_view.cpp gpu/vk/imgui_settings.c gpu/vk/menu_settings.cpp gpu/vk/debug_stats.c gpu/vk/debug_overlays.cpp gpu/vk/debug_overlays_layout.cpp gpu/vk/engine_menu.cpp gpu/vk/engine_menu_about.cpp gpu/vk/engine_menu_controls.cpp gpu/vk/engine_menu_debug.cpp gpu/vk/engine_menu_game.cpp gpu/vk/engine_menu_input.cpp gpu/vk/engine_keyboard.cpp gpu/vk/menu_layout.cpp gpu/vk/menu_rows.cpp gpu/vk/menu_list.cpp gpu/vk/menu_pane.cpp gpu/vk/md3/md3_palette.cpp gpu/vk/md3/md3_layout.cpp gpu/vk/md3/md3_scale.cpp gpu/vk/md3/md3_theme.cpp gpu/vk/md3/md3_motion.cpp gpu/vk/md3/md3_widgets.cpp
                 "${volk_SOURCE_DIR}/volk.c"
                 "${imgui_SOURCE_DIR}/imgui.cpp" "${imgui_SOURCE_DIR}/imgui_draw.cpp"
                 "${imgui_SOURCE_DIR}/imgui_tables.cpp" "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
                 "${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp")
# The FSR adapter (gpu/vk/upscaler_fsr.cpp), built against the FidelityFX SDK's API headers in third_party. Windows
# only: the SDK's library, which the user supplies, exists there, and its headers use that system's keywords.
if(WIN32)
    target_sources(snx_vk PRIVATE gpu/vk/upscaler_fsr.cpp)
    set_source_files_properties(gpu/vk/upscaler_fsr.cpp PROPERTIES INCLUDE_DIRECTORIES
                                "${PROJECT_SOURCE_DIR}/third_party/FidelityFX-SDK")
    # the XeSS adapter (gpu/vk/upscaler_xess.cpp), against the XeSS SDK's MIT headers in third_party, its library
    # supplied by the user as FSR's is
    target_sources(snx_vk PRIVATE gpu/vk/upscaler_xess.cpp)
    set_source_files_properties(gpu/vk/upscaler_xess.cpp PROPERTIES INCLUDE_DIRECTORIES
                                "${PROJECT_SOURCE_DIR}/third_party/XeSS/inc")
endif()
# Dear ImGui's own files, with the Vulkan backend that loads its functions through volk (gpu/vk/imgui_glue.cpp)
target_include_directories(snx_vk PRIVATE "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends")
# ImWchar holds a whole code point: the game counts a character past U+FFFF as two UTF-16 units and must get it whole
target_compile_definitions(snx_vk PRIVATE IMGUI_USE_WCHAR32)
# the ASTC decoder's, the block linear deswizzle and swizzle's, the texture conversions', the VIC composition's and
# the render enable predicates' SPIR-V, compiled from their GLSL at build time (cmake/glsl.cmake). The VIC shader is
# built twice: for word aligned rows, and for the rest
# (gpu/video/vic_compose.glsl)
include("${PROJECT_SOURCE_DIR}/cmake/glsl.cmake")
# vk_hash (gpu/vk/cmd.c); the device setup the Vulkan frontend shares (src/common/gpu/vk)
target_link_libraries(snx_vk PUBLIC snx_xxhash snx_vk_common)
snx_glsl_spirv(snx_vk SOURCE gpu/texture/astc.comp NAME astc_spv HEADER nx/gpu/texture/astc_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/texture/blocklinear.comp NAME blocklinear_spv HEADER nx/gpu/texture/blocklinear_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/texture/texconv.comp NAME texconv_spv HEADER nx/gpu/texture/texconv_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/video/vic.comp NAME vic_spv HEADER nx/gpu/video/vic_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/video/vic.comp NAME vic_unaligned_spv HEADER nx/gpu/video/vic_spv.h
               DEFINES VIC_UNALIGNED)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/query_predicate.comp NAME query_predicate_spv
               HEADER nx/gpu/vk/query_predicate_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/ftz_probe.comp NAME ftz_probe_spv HEADER nx/gpu/vk/ftz_probe_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/post.vert NAME post_vs_spv HEADER nx/gpu/vk/post_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/depth_blit.frag NAME depth_blit_fs_spv HEADER nx/gpu/vk/post_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/stencil_blit.comp NAME stencil_blit_cs_spv HEADER nx/gpu/vk/post_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/present_blit.frag NAME present_blit_fs_spv HEADER nx/gpu/vk/post_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/fxaa.frag NAME fxaa_fs_spv HEADER nx/gpu/vk/post_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/bicubic.frag NAME bicubic_fs_spv HEADER nx/gpu/vk/post_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/opaque.frag NAME opaque_fs_spv HEADER nx/gpu/vk/post_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/temporal_motion.frag NAME temporal_motion_fs_spv
               HEADER nx/gpu/vk/temporal_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/temporal_view.frag NAME temporal_view_fs_spv
               HEADER nx/gpu/vk/temporal_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/temporal_stats.frag NAME temporal_stats_fs_spv
               HEADER nx/gpu/vk/temporal_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/temporal_resolve.frag NAME temporal_resolve_fs_spv
               HEADER nx/gpu/vk/temporal_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/temporal_object.frag NAME temporal_object_fs_spv
               HEADER nx/gpu/vk/temporal_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/temporal_sharpen.frag NAME temporal_sharpen_fs_spv
               HEADER nx/gpu/vk/temporal_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/temporal_upscaled.frag NAME temporal_upscaled_fs_spv
               HEADER nx/gpu/vk/temporal_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/temporal_motion2.frag NAME temporal_motion2_fs_spv
               HEADER nx/gpu/vk/temporal_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/temporal_spatial.frag NAME temporal_spatial_fs_spv
               HEADER nx/gpu/vk/temporal_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/temporal_skin.vert NAME temporal_skin_vs_spv
               HEADER nx/gpu/vk/temporal_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/temporal_skin.frag NAME temporal_skin_fs_spv
               HEADER nx/gpu/vk/temporal_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/xegtao_prefilter.comp NAME xegtao_prefilter_spv
               HEADER nx/gpu/vk/ao_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/xegtao_main.comp NAME xegtao_main_spv HEADER nx/gpu/vk/ao_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/xegtao_denoise.comp NAME xegtao_denoise_spv
               HEADER nx/gpu/vk/ao_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/ao_blur.comp NAME ao_blur_spv HEADER nx/gpu/vk/ao_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/ao_apply.frag NAME ao_apply_spv HEADER nx/gpu/vk/ao_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/ao_resolve.frag NAME ao_resolve_spv HEADER nx/gpu/vk/ao_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/foliage_apply.frag NAME foliage_apply_spv HEADER nx/gpu/vk/foliage.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/vfog_apply.frag NAME vfog_apply_spv HEADER nx/gpu/vk/vfog.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/vfog_inject.comp NAME vfog_inject_spv HEADER nx/gpu/vk/vfog.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/vfog_integrate.comp NAME vfog_integrate_spv
               HEADER nx/gpu/vk/vfog.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/vfog_shaft.comp NAME vfog_shaft_spv HEADER nx/gpu/vk/vfog.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/vfog_shaft_apply.frag NAME vfog_shaft_apply_spv
               HEADER nx/gpu/vk/vfog.h)
# the Better Lighting System's debug view: one build of the same fragment program for each view (bls_math.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/bls_debug.frag NAME bls_debug_material_spv HEADER nx/gpu/vk/bls.h
               DEFINES BLS_VIEW=1)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/bls_debug.frag NAME bls_debug_normal_spv HEADER nx/gpu/vk/bls.h
               DEFINES BLS_VIEW=2)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/bls_debug.frag NAME bls_debug_roughness_spv HEADER nx/gpu/vk/bls.h
               DEFINES BLS_VIEW=3)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/bls_debug.frag NAME bls_debug_metalness_spv HEADER nx/gpu/vk/bls.h
               DEFINES BLS_VIEW=4)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/bls_debug.frag NAME bls_debug_occlusion_spv HEADER nx/gpu/vk/bls.h
               DEFINES BLS_VIEW=5)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/bls_debug.frag NAME bls_debug_shadow_spv HEADER nx/gpu/vk/bls.h
               DEFINES BLS_VIEW=6)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/bls_debug.frag NAME bls_debug_terrain_spv HEADER nx/gpu/vk/bls.h
               DEFINES BLS_VIEW=7)
# the Better Lighting System's lit program, drawn when the debug view is Off (bls_math.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/bls_lit.frag NAME bls_lit_spv HEADER nx/gpu/vk/bls.h)
# the Better Lighting System's second lit program (fddd1ce8), drawn when the debug view is Off (bls_math.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/bls_lit.frag NAME bls_lit_second_spv HEADER nx/gpu/vk/bls.h
               DEFINES BLS_LIT_SECOND=1)
# the Better Lighting System's diagnostic compare pass (bls_math.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/bls_diff.comp NAME bls_diff_spv HEADER nx/gpu/vk/bls.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/smaa.frag NAME smaa_edges_fs_spv HEADER nx/gpu/vk/post_spv.h
               DEFINES SMAA_PASS_EDGES)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/smaa.frag NAME smaa_weights_fs_spv HEADER nx/gpu/vk/post_spv.h
               DEFINES SMAA_PASS_WEIGHTS)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/smaa.frag NAME smaa_blend_fs_spv HEADER nx/gpu/vk/post_spv.h
               DEFINES SMAA_PASS_BLEND)
# the engine menu's panel composite (gpu/vk/imgui.c)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/menu_composite.vert NAME menu_composite_vs_spv
               HEADER nx/gpu/vk/menu_spv.h)
snx_glsl_spirv(snx_vk SOURCE gpu/vk/shaders/menu_composite.frag NAME menu_composite_fs_spv
               HEADER nx/gpu/vk/menu_spv.h)
include("${PROJECT_SOURCE_DIR}/cmake/smaa_tables.cmake")
snx_smaa_tables(snx_vk)
set(components core kernel hle video gpu platform shader vk)
# third-party code (vma.cpp is VMA's implementation), cmake/dependencies.cmake
set_source_files_properties("${volk_SOURCE_DIR}/volk.c" gpu/vk/vma.cpp PROPERTIES COMPILE_OPTIONS
                            "${snx_third_party_flags}")
set_source_files_properties("${imgui_SOURCE_DIR}/imgui.cpp" "${imgui_SOURCE_DIR}/imgui_draw.cpp"
                            "${imgui_SOURCE_DIR}/imgui_tables.cpp" "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
                            "${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp" PROPERTIES COMPILE_OPTIONS
                            "${snx_third_party_flags}" COMPILE_DEFINITIONS IMGUI_IMPL_VULKAN_USE_VOLK)

list(TRANSFORM components PREPEND snx_)
add_library(scarletnx-nx STATIC)
set_target_properties(scarletnx-nx PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(scarletnx-nx PUBLIC snx_nx_flags ${components} snx_driver)
# The Switch driver's entry (runtime/entry.c's snx_switch_main), which scarletnx runs (src/multicall)
add_library(snx_switch_program STATIC runtime/entry.c)
target_link_libraries(snx_switch_program PUBLIC scarletnx-nx SDL3::SDL3)

# SDL3 is either the system package or the pinned static source build (cmake/dependencies.cmake)
include("${PROJECT_SOURCE_DIR}/cmake/build_info.cmake")
include("${PROJECT_SOURCE_DIR}/cmake/pad_sdl.cmake")
target_link_libraries(snx_platform PRIVATE SDL3::SDL3 snx_window_icon snx_build_info snx_pad_sdl)
# the build is part of the key of the shader files, .vkshaders and .vkshipped (gpu/vk/pipeline.c)
target_link_libraries(snx_vk PRIVATE snx_build_info FFmpeg::avutil) # vk/nvdec.c: FFmpeg's Vulkan device and pictures

if(BUILD_TESTING)
    add_executable(snx-test-shader-direct "${PROJECT_SOURCE_DIR}/tests/shader_direct.c")
    snx_test_target(snx-test-shader-direct 11)
    target_link_libraries(snx-test-shader-direct PRIVATE snx_shader)
    if(NOT WIN32)
        target_link_libraries(snx-test-shader-direct PRIVATE Threads::Threads m)
    endif()
    add_test(NAME shader_direct_structure COMMAND $<TARGET_FILE:snx-test-shader-direct> --check-only)
    add_executable(snx-test-shader-direct-regressions "${PROJECT_SOURCE_DIR}/tests/shader_direct_regressions.c")
    snx_test_target(snx-test-shader-direct-regressions 11)
    target_link_libraries(snx-test-shader-direct-regressions PRIVATE snx_shader)
    if(NOT WIN32)
        target_link_libraries(snx-test-shader-direct-regressions PRIVATE Threads::Threads m)
    endif()
    add_test(NAME shader_direct_regressions COMMAND $<TARGET_FILE:snx-test-shader-direct-regressions>)
    add_executable(snx-test-xs1-xfb-hold "${PROJECT_SOURCE_DIR}/tests/xs1_xfb_hold.c" gpu/perf_times.c)
    snx_test_target(snx-test-xs1-xfb-hold 11)
    target_link_libraries(snx-test-xs1-xfb-hold PRIVATE snx_shader)
    if(NOT WIN32)
        target_link_libraries(snx-test-xs1-xfb-hold PRIVATE Threads::Threads m)
    endif()
    add_test(NAME xs1_xfb_hold COMMAND snx-test-xs1-xfb-hold)
    add_test(NAME runtime_settings_list COMMAND "${CMAKE_COMMAND}" -DRUNTIME=$<TARGET_FILE:scarletnx>
             -P "${PROJECT_SOURCE_DIR}/tests/settings_list.cmake")
    add_test(NAME runtime_cli_commands COMMAND "${CMAKE_COMMAND}" -DRUNTIME=$<TARGET_FILE:scarletnx>
             -P "${PROJECT_SOURCE_DIR}/tests/cli_commands.cmake")
    add_test(NAME runtime_progress_commands COMMAND "${CMAKE_COMMAND}" -DRUNTIME=$<TARGET_FILE:scarletnx>
             -P "${PROJECT_SOURCE_DIR}/tests/progress_commands.cmake")
    add_test(NAME runtime_settings_commands COMMAND "${CMAKE_COMMAND}" -DRUNTIME=$<TARGET_FILE:scarletnx>
             "-DSETTINGS_TXT=${snx_settings_spec}"
             -P "${PROJECT_SOURCE_DIR}/tests/settings_commands.cmake")
    add_test(NAME runtime_maintenance_commands COMMAND "${CMAKE_COMMAND}" -DRUNTIME=$<TARGET_FILE:scarletnx>
             -P "${PROJECT_SOURCE_DIR}/tests/maintenance_commands.cmake")
    add_executable(snx-test-logzip "${PROJECT_SOURCE_DIR}/tests/logzip.c")
    snx_test_target(snx-test-logzip 11)
    target_link_libraries(snx-test-logzip PRIVATE scarletnx-common)
    add_test(NAME logzip COMMAND snx-test-logzip)
    add_test(NAME runtime_unknown_option COMMAND "${CMAKE_COMMAND}" -DRUNTIME=$<TARGET_FILE:scarletnx>
             -P "${PROJECT_SOURCE_DIR}/tests/unknown_option.cmake")
    add_test(NAME runtime_recompile_settings COMMAND "${CMAKE_COMMAND}" -DRUNTIME=$<TARGET_FILE:scarletnx>
             -P "${PROJECT_SOURCE_DIR}/tests/recompile_settings.cmake")
    if(NOT WIN32) # Windows' error box would wait for a click
        add_test(NAME runtime_game_copy COMMAND "${CMAKE_COMMAND}" -DRUNTIME=$<TARGET_FILE:scarletnx>
                 -P "${PROJECT_SOURCE_DIR}/tests/game_copy.cmake")
    endif()
    find_program(SNX_SPIRV_VAL spirv-val)
    find_program(SNX_SPIRV_DIS spirv-dis)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND) # scarletnx --mcp over stdio (runtime/driver/mcp.c)
        add_test(NAME mcp COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/mcp_test.py"
                 $<TARGET_FILE:scarletnx>)
    endif()
    if(SNX_SPIRV_VAL AND SNX_SPIRV_DIS AND Python3_Interpreter_FOUND)
        add_test(NAME shader_direct COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/shader_direct_test.py"
            --generator $<TARGET_FILE:snx-test-shader-direct> --validator "${SNX_SPIRV_VAL}"
            --disassembler "${SNX_SPIRV_DIS}"
            --regressions $<TARGET_FILE:snx-test-shader-direct-regressions>)
    else()
        message(STATUS "Skipping shader_direct: Python3, spirv-val, and spirv-dis are required")
    endif()
endif()

# Opt-in because normal unit-test runs need neither an ICD nor a GPU. All rendering uses the real runtime.
if(BUILD_TESTING AND SNX_TEST_VULKAN)
    add_executable(snx-test-vulkan "${PROJECT_SOURCE_DIR}/tests/vulkan_headless.c"
        "${PROJECT_SOURCE_DIR}/tests/spirv_emitter_fixture.c" "${PROJECT_SOURCE_DIR}/tests/support/nvdec_ref.c"
        "${PROJECT_SOURCE_DIR}/tests/support/vic_ref.c" "${PROJECT_SOURCE_DIR}/tests/support/dma_ref.c"
        "${PROJECT_SOURCE_DIR}/tests/support/fermi2d_ref.c" "${PROJECT_SOURCE_DIR}/tests/support/half.c")
    target_link_libraries(snx-test-vulkan PRIVATE snx_nx_flags ${components} snx_driver FFmpeg::avutil Threads::Threads
                                                  ${CMAKE_DL_LIBS})
    set_target_properties(snx-test-vulkan PROPERTIES LINKER_LANGUAGE CXX)
    if(WIN32)
        target_link_libraries(snx-test-vulkan PRIVATE user32)
    else()
        target_link_libraries(snx-test-vulkan PRIVATE m)
    endif()
    target_link_libraries(snx-test-vulkan PRIVATE SDL3::SDL3)
    snx_glsl_spirv(snx-test-vulkan SOURCE "${PROJECT_SOURCE_DIR}/tests/atlas_probe.comp"
                   NAME atlas_probe_spv HEADER "${PROJECT_SOURCE_DIR}/tests/atlas_probe_spv.h")
    add_test(NAME vulkan_depth_blit COMMAND snx-test-vulkan -H --vk_validation=1)
    set_tests_properties(vulkan_depth_blit PROPERTIES TIMEOUT 60
        ENVIRONMENT "SNX_TEST_DEPTH_BLIT=1;SNX_NO_WW=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1"
        FAIL_REGULAR_EXPRESSION "failed: VK_ERROR")
    add_test(NAME vulkan_headless_atlas COMMAND snx-test-vulkan -H --vk_validation=1)
    set_tests_properties(vulkan_headless_atlas PROPERTIES TIMEOUT 60 ENVIRONMENT "SNX_TEST_ATLAS_ONLY=1;SNX_NO_WW=1"
        FAIL_REGULAR_EXPRESSION "failed: VK_ERROR")
    add_test(NAME vulkan_xs1_pose COMMAND snx-test-vulkan -H --vk_validation=1)
    add_test(NAME vulkan_xs1_pose_targetless COMMAND snx-test-vulkan -H --vk_validation=1)
    add_test(NAME vulkan_xs1_batch COMMAND snx-test-vulkan -H --vk_validation=1)
    add_test(NAME vulkan_xs1_empty_controls COMMAND snx-test-vulkan -H --vk_validation=1)
    set_tests_properties(vulkan_xs1_pose vulkan_xs1_pose_targetless vulkan_xs1_batch vulkan_xs1_empty_controls
        PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77 ENVIRONMENT "SNX_ARCEUS_XFB_STORE=1"
        FAIL_REGULAR_EXPRESSION "vulkan validation:;failed: VK_ERROR")
    set_property(TEST vulkan_xs1_pose vulkan_xs1_pose_targetless APPEND PROPERTY ENVIRONMENT "SNX_TEST_XS1_POSE=1")
    set_property(TEST vulkan_xs1_empty_controls APPEND PROPERTY ENVIRONMENT "SNX_TEST_XS1_EMPTY_CONTROLS=1")
    set_property(TEST vulkan_xs1_pose_targetless APPEND PROPERTY ENVIRONMENT "SNX_TEST_XS1_NO_TARGET=1")
    set_property(TEST vulkan_xs1_batch APPEND PROPERTY ENVIRONMENT
        "SNX_TEST_XS1_POSE=1;SNX_TEST_XS1_NO_TARGET=1;SNX_ARCEUS_PERF_XS_BATCH=1")
    add_test(NAME vulkan_headless COMMAND snx-test-vulkan -H)
    set_tests_properties(vulkan_headless PROPERTIES TIMEOUT 60
        FAIL_REGULAR_EXPRESSION "vulkan validation:;failed: VK_ERROR")
    # VIC only, under the validation layer when it is installed: its job binds the same buffer as a uniform and a
    # storage buffer, which the layer checks against the buffer's usage flags (VUID-VkWriteDescriptorSet-
    # descriptorType-00330). Without the layer this is VIC's own checks again.
    add_test(NAME vulkan_headless_vic_validation COMMAND snx-test-vulkan -H --vk_validation=1)
    set_tests_properties(vulkan_headless_vic_validation PROPERTIES TIMEOUT 60
        ENVIRONMENT "SNX_TEST_VIC_ONLY=1"
        FAIL_REGULAR_EXPRESSION "vulkan validation:;failed: VK_ERROR")
    # the ASTC upload against the CPU decoder, block linear moves on the GPU against bl_offset's layout and texture
    # conversions against the CPU's, with the
    # backend's own frames, staging and allocations and the SPIR-V
    # the build makes (the file snx_glsl_spirv generated for snx_vk above). Again under a 4 MiB allocation cap, so
    # images in pieces are tested too. `snx-test-astc-vulkan --large` decodes two 512 MiB textures (minutes on lavapipe)
    # cmd.c records the frame's commands through record.c's thread, with the platform's threads and locks
    if(WIN32)
        set(snx_astc_plat runtime/platform/plat_win32.c runtime/platform/plat_sdl.c)
    else()
        set(snx_astc_plat runtime/platform/plat_posix.c runtime/platform/plat_sdl.c)
    endif()
    add_executable(snx-test-astc-vulkan "${PROJECT_SOURCE_DIR}/tests/astc_vulkan.c" "${PROJECT_SOURCE_DIR}/tests/tracy_stubs.c"
        "${PROJECT_SOURCE_DIR}/tests/support/astc.c" gpu/vk/astc.c
        gpu/vk/blocklinear.c gpu/texture/blocklinear.c gpu/vk/texconv.c "${PROJECT_SOURCE_DIR}/tests/support/etc2.c"
        "${PROJECT_SOURCE_DIR}/tests/support/bcn.c"
        gpu/vk/cmd.c gpu/vk/memory.c gpu/vk/record.c gpu/vk/vma.cpp gpu/vk/land_sections.c gpu/perf_times.c
        ${snx_astc_plat} "${volk_SOURCE_DIR}/volk.c"
        "${PROJECT_BINARY_DIR}/generated/spirv/astc_spv.c" "${PROJECT_BINARY_DIR}/generated/spirv/blocklinear_spv.c"
        "${PROJECT_BINARY_DIR}/generated/spirv/texconv_spv.c")
    target_link_libraries(snx-test-astc-vulkan PRIVATE snx_nx_flags scarletnx-filesystem snx_xxhash Threads::Threads
                                                      SDL3::SDL3 ${CMAKE_DL_LIBS})
    set_target_properties(snx-test-astc-vulkan PROPERTIES LINKER_LANGUAGE CXX)
    add_test(NAME astc_vulkan COMMAND snx-test-astc-vulkan)
    add_test(NAME astc_vulkan_pieces COMMAND snx-test-astc-vulkan --vk_max_allocation_mb=4)
    set_tests_properties(astc_vulkan_pieces PROPERTIES PASS_REGULAR_EXPRESSION "memory in pieces")
    set_tests_properties(astc_vulkan astc_vulkan_pieces PROPERTIES TIMEOUT 300)
    # XS-1's T1: a vertex program's stores under rasterizer discard, on the device's own driver (tests/vertex_store.c)
    add_executable(snx-test-vertex-store "${PROJECT_SOURCE_DIR}/tests/vertex_store.c")
    snx_glsl_spirv(snx-test-vertex-store SOURCE "${PROJECT_SOURCE_DIR}/tests/vertex_store.vert" NAME vertex_store_spv
                   HEADER vertex_store_spv.h)
    snx_glsl_spirv(snx-test-vertex-store SOURCE "${PROJECT_SOURCE_DIR}/tests/vertex_store.vert"
                   NAME vertex_store_big_spv HEADER vertex_store_spv.h DEFINES BIG)
    target_include_directories(snx-test-vertex-store PRIVATE "${PROJECT_SOURCE_DIR}/tests" "${PROJECT_SOURCE_DIR}/src")
    target_compile_options(snx-test-vertex-store PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(snx-test-vertex-store PRIVATE snx_vk_common ${CMAKE_DL_LIBS})
    add_test(NAME vulkan_vertex_store COMMAND snx-test-vertex-store)
    set_tests_properties(vulkan_vertex_store PROPERTIES TIMEOUT 60)
endif()
if(BUILD_TESTING)
    snx_sanitizer_path() # tests/CMakeLists.txt: this folder's tests
endif()

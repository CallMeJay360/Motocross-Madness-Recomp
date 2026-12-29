# motocross - ReXGlue Recompiled Project
#
# The SDK package provides rexglue_project and the rexglue_setup_* functions.

cmake_minimum_required(VERSION 3.25)
project(motocross LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if (REXSDK_DIR)
  add_subdirectory("${REXSDK_DIR}" rexglue-sdk)
else ()
  find_package(rexglue 0.15.0 REQUIRED CONFIG)
endif ()
rexglue_project(motocross OUTPUT_DIR generated/default)

# Host sources. src/main.cpp stays on the executable.
set(MOTOCROSS_HOST_SOURCES
  src/motocross_hooks.cpp
  src/aspect_ratio.cpp
  src/perf_log.cpp
  src/decal_distance.cpp
  src/game_clock.cpp
  src/gpu_wait.cpp
  src/hud_layout.cpp
  src/grass.cpp
  src/sea.cpp
  src/texture_streaming.cpp
  src/prop_distance.cpp
  src/recomp_settings.cpp
  src/recomp_settings_menu.cpp
  src/skip_intro.cpp
  src/sun_shadow.cpp
  src/window_mode.cpp
  src/main_menu.cpp
  src/achievements.cpp
  src/avatar_refresh.cpp
  src/options_page.cpp
  src/profiles.cpp
  src/profiles_menu.cpp
  src/mesh_streaming.cpp
  src/true_rate.cpp
  src/native/native_renderer.cpp
  src/native/ui_capture.cpp
  src/native/scene_capture.cpp
  src/native/gpu_state.cpp
  src/native/scene_pass.cpp
  src/native/shader_cache.cpp
  src/native/shader_translator.cpp
  src/native/shadow_filter.cpp
  src/native/reflections.cpp
  src/native/release_queue.cpp
  src/native/upload_pool.cpp
  src/native/work_timer.cpp
  src/native/motion_vectors.cpp
  src/native/parallel.cpp
  src/native/temporal_aa.cpp
  src/native/sharpen_pass.cpp
  src/native/draw_match.cpp
  src/native/resolution.cpp
  src/native/ambient_occlusion.cpp
  src/native/frame_vector.cpp
  src/native/fsr1_pass.cpp
  src/native/ground_copy.cpp
  src/native/ground_redraw.cpp
  src/native/index_memory.cpp
  src/native/fsr3_pass.cpp
  src/native/dlss_pass.cpp
  src/native/temporal_upscale.cpp
  src/native/fullscreen_pass.cpp
  src/native/hbao_plus.cpp
  src/native/graphics_settings.cpp
  src/native/resolve_bridge.cpp
  src/native/ui_pass.cpp
  src/native/title_logo.cpp
  src/native/ui_textures.cpp
  src/avatar/xam_avatar_assets.cpp
  src/avatar/lzx_frame.cpp)

# libmspack's LZX decoder (LGPL-2.1), from the SDK's thirdparty tree, for the
# avatar asset pack and the kernel's LDI* exports. Its own DLL, so that players can
# replace it, as the LGPL asks.
if (NOT REXSDK_SOURCE_DIR)
  file(TO_CMAKE_PATH "$ENV{USERPROFILE}/rexglue-sdk" REXSDK_SOURCE_DIR)
endif ()
set(MOTO_MSPACK_DIR "${REXSDK_SOURCE_DIR}/thirdparty/libmspack/libmspack/mspack")
enable_language(C)
add_library(moto_mspack SHARED ${MOTO_MSPACK_DIR}/lzxd.c)
set_target_properties(moto_mspack PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
target_include_directories(moto_mspack PUBLIC ${MOTO_MSPACK_DIR})
target_compile_options(moto_mspack PRIVATE -w)

# XenosRecomp (MIT, thirdparty/XenosRecomp): translates Xbox 360 shaders to
# HLSL for the native 3D pass. Its HLSL header (tools/xenos_recomp/
# shader_common.h) is embedded into the game as kShaderCommonHlsl.
set(MOTO_XENOS_TOOL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/tools/xenos_recomp)
add_library(moto_xenos_recomp STATIC thirdparty/XenosRecomp/shader_recompiler.cpp)
target_include_directories(moto_xenos_recomp PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/XenosRecomp
  ${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/fmt/include
  ${MOTO_XENOS_TOOL_DIR})
target_compile_definitions(moto_xenos_recomp PUBLIC FMT_HEADER_ONLY PRIVATE _CRT_SECURE_NO_WARNINGS)
target_precompile_headers(moto_xenos_recomp PRIVATE ${MOTO_XENOS_TOOL_DIR}/prelude.h)
target_compile_options(moto_xenos_recomp PRIVATE -w -fms-extensions)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${MOTO_XENOS_TOOL_DIR}/shader_common.h)
file(READ ${MOTO_XENOS_TOOL_DIR}/shader_common.h MOTO_SHADER_COMMON)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/generated/shader_common_hlsl.cpp
  "// Generated from tools/xenos_recomp/shader_common.h by CMakeLists.txt.\n"
  "extern const char kShaderCommonHlsl[];\n"
  "const char kShaderCommonHlsl[] = R\"XENOS(${MOTO_SHADER_COMMON})XENOS\";\n")

# AMD FSR1 (MIT, thirdparty/FidelityFX-FSR): its headers are embedded as HLSL
# source for src/native/fsr1_pass.cpp, which also includes them as C++.
set(MOTO_FSR_DIR ${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/FidelityFX-FSR)
file(READ ${MOTO_FSR_DIR}/ffx_a.h MOTO_FFX_A)
file(READ ${MOTO_FSR_DIR}/ffx_fsr1.h MOTO_FFX_FSR1)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/generated/fsr1_hlsl.cpp
  "// Generated from thirdparty/FidelityFX-FSR by CMakeLists.txt.\n"
  "extern const char kFfxAHlsl[];\n"
  "extern const char kFfxFsr1Hlsl[];\n"
  "const char kFfxAHlsl[] = R\"FFX(${MOTO_FFX_A})FFX\";\n"
  "const char kFfxFsr1Hlsl[] = R\"FFX(${MOTO_FFX_FSR1})FFX\";\n")

# HBAO+ (adapted from thirdparty/HBAOPlus) as text for src/native/hbao_plus.cpp.
set(MOTO_HBAO_HLSL_FILE ${CMAKE_CURRENT_SOURCE_DIR}/src/native/hbao_plus.hlsl)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${MOTO_HBAO_HLSL_FILE})
file(READ ${MOTO_HBAO_HLSL_FILE} MOTO_HBAO_HLSL)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/generated/hbao_plus_hlsl.cpp
  "// Generated from src/native/hbao_plus.hlsl by CMakeLists.txt.\n"
  "extern const char kHbaoPlusHlsl[];\n"
  "const char kHbaoPlusHlsl[] = R\"HBAO(${MOTO_HBAO_HLSL})HBAO\";\n")

# OBJECT and never STATIC, an archive drops the REX_EXPORT symbols.
add_library(motocross_common OBJECT ${MOTOCROSS_HOST_SOURCES}
  ${CMAKE_CURRENT_BINARY_DIR}/generated/shader_common_hlsl.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/generated/fsr1_hlsl.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/generated/hbao_plus_hlsl.cpp)
rexglue_setup_host_library(motocross_common)
target_link_libraries(motocross_common PUBLIC moto_mspack moto_xenos_recomp)
# src/ for includes like "native/ui_pass.h"; rex::xenos for Xbox texture layouts.
set(MOTO_DLSS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/NVIDIA-DLSS)
set(MOTO_FFX_SDK_DIR ${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/FidelityFX-SDK)
target_include_directories(motocross_common PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src ${MOTO_FSR_DIR} ${MOTO_FFX_SDK_DIR}/include
  ${MOTO_DLSS_DIR}/include)
if (WIN32)
  target_link_libraries(motocross_common PUBLIC ${MOTO_DLSS_DIR}/lib/nvsdk_ngx_d.lib)
endif ()
target_link_libraries(motocross_common PRIVATE rex::xenos)

if (WIN32)
  add_executable(motocross WIN32 src/main.cpp)
else ()
  add_executable(motocross src/main.cpp)
endif ()

rexglue_setup_target(motocross)
target_link_libraries(motocross PRIVATE motocross_common)

# DXC builds the native 3D pass's shaders at run time: Microsoft's official release
# (thirdparty/DXC/SOURCE.txt), copied next to the exe.
set(MOTO_DXC_DLL ${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/DXC/bin/dxcompiler.dll)
if (EXISTS "${MOTO_DXC_DLL}")
  add_custom_command(TARGET motocross POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${MOTO_DXC_DLL}" $<TARGET_FILE_DIR:motocross>)
else ()
  message(WARNING "${MOTO_DXC_DLL} not found: the native 3D pass needs it (see SOURCE.txt)")
endif ()

# AMD FSR 3.1 (MIT, thirdparty/FidelityFX-SDK) and NVIDIA DLSS (NVIDIA's license,
# thirdparty/NVIDIA-DLSS), loaded by src/native/fsr3_pass.cpp and dlss_pass.cpp.
if (WIN32)
  add_custom_command(TARGET motocross POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${MOTO_FFX_SDK_DIR}/bin/amd_fidelityfx_dx12.dll" "${MOTO_DLSS_DIR}/bin/nvngx_dlss.dll"
      $<TARGET_FILE_DIR:motocross>)
endif ()

# The setup window and launcher (Windows and Linux). SDL3 and Dear ImGui come from the
# ReXGlue SDK's source tree: pass -DREXSDK_DIR=<sdk> .
cmake_minimum_required(VERSION 3.22)
project(motocross_setup LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")  # no runtime DLLs to ship

if (NOT REXSDK_DIR)
  message(FATAL_ERROR "Pass -DREXSDK_DIR=<ReXGlue SDK folder>")
endif ()
set(SDL_SHARED OFF)
set(SDL_STATIC ON)
set(SDL_TEST_LIBRARY OFF)
add_subdirectory(${REXSDK_DIR}/thirdparty/sdl3 sdl3 EXCLUDE_FROM_ALL)

set(IMGUI ${REXSDK_DIR}/thirdparty/imgui)
add_executable(motocross_setup WIN32
  main.cpp install.cpp stfs.cpp steam.cpp update.cpp
  ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp
  ${IMGUI}/backends/imgui_impl_sdl3.cpp ${IMGUI}/backends/imgui_impl_sdlrenderer3.cpp)
target_include_directories(motocross_setup PRIVATE ${IMGUI} ${IMGUI}/backends
  ${REXSDK_DIR}/thirdparty/stb)
target_link_libraries(motocross_setup PRIVATE SDL3::SDL3-static)
if (WIN32)
  set_target_properties(motocross_setup PROPERTIES OUTPUT_NAME "Motocross Madness")
  target_link_libraries(motocross_setup PRIVATE advapi32 shell32)
else ()
  set_target_properties(motocross_setup PROPERTIES OUTPUT_NAME "Motocross Madness Setup")
  target_link_options(motocross_setup PRIVATE -static-libstdc++ -static-libgcc)
endif ()

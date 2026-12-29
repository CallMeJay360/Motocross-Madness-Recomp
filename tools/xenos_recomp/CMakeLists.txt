# xenos_recomp: offline tool, built on its own (not part of the game build).
#   cmake -S tools/xenos_recomp -B out/xenos_recomp -G Ninja -DCMAKE_CXX_COMPILER=clang-cl
#   cmake --build out/xenos_recomp
cmake_minimum_required(VERSION 3.20)
project(xenos_recomp CXX)

set(CMAKE_CXX_STANDARD 20)
set(THIRDPARTY ${CMAKE_CURRENT_SOURCE_DIR}/../../thirdparty)

add_executable(xenos_recomp main.cpp ${THIRDPARTY}/XenosRecomp/shader_recompiler.cpp)
target_include_directories(xenos_recomp PRIVATE ${THIRDPARTY}/XenosRecomp ${THIRDPARTY}/fmt/include)
target_compile_definitions(xenos_recomp PRIVATE FMT_HEADER_ONLY _CRT_SECURE_NO_WARNINGS)
target_precompile_headers(xenos_recomp PRIVATE prelude.h)
if (CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  target_compile_options(xenos_recomp PRIVATE -Wno-switch -Wno-unused-variable -Wno-null-arithmetic
                         -Wno-microsoft-anon-tag -fms-extensions)
endif()

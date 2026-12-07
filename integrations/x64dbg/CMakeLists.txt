# REVERSA sync plugin for x64dbg (64-bit, .dp64) and x32dbg (32-bit, .dp32). Windows + MSVC only.
#
# Separate from the main build because it needs the x64dbg plugin SDK (the pluginsdk folder of an
# x64dbg release). The plugin itself only uses REVERSA's sync protocol, so it works with any REVERSA
# build of the same protocol.
#
#   cmake -S integrations/x64dbg -B build-x64dbg -A x64   -DX64DBG_SDK=C:/x64dbg/pluginsdk
#   cmake -S integrations/x64dbg -B build-x32dbg -A Win32 -DX64DBG_SDK=C:/x64dbg/pluginsdk
#   cmake --build build-x64dbg --config Release      -> build-x64dbg/Release/reversa_sync.dp64
cmake_minimum_required(VERSION 3.21)
project(reversa_x64dbg_sync LANGUAGES CXX)

set(X64DBG_SDK "" CACHE PATH "pluginsdk folder of an x64dbg release")
if(NOT EXISTS "${X64DBG_SDK}/_plugins.h")
  message(FATAL_ERROR "Set X64DBG_SDK to the pluginsdk folder of an x64dbg release (it contains _plugins.h).")
endif()
if(NOT MSVC)
  message(FATAL_ERROR "The x64dbg SDK libraries are built for MSVC: use Visual Studio.")
endif()

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(RV_DBG x64)
  set(RV_EXT .dp64)
else()
  set(RV_DBG x32)
  set(RV_EXT .dp32)
endif()

set(RV_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
add_library(reversa_sync SHARED reversa_sync.cpp
            ${RV_ROOT}/src/sync/sync.cpp ${RV_ROOT}/src/core/json.cpp ${RV_ROOT}/src/core/text.cpp)
set_target_properties(reversa_sync PROPERTIES PREFIX "" SUFFIX ${RV_EXT} CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
                      MSVC_RUNTIME_LIBRARY "MultiThreaded")  # static runtime: one file to copy, no VC++ redistributable
target_compile_options(reversa_sync PRIVATE /utf-8 /W3 /EHsc)
target_compile_definitions(reversa_sync PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_include_directories(reversa_sync PRIVATE ${RV_ROOT}/src ${X64DBG_SDK})
target_link_libraries(reversa_sync PRIVATE ${X64DBG_SDK}/${RV_DBG}dbg.lib ${X64DBG_SDK}/${RV_DBG}bridge.lib ws2_32)

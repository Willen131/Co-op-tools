# Purpose: Build CoopTools_PhotoViewer.exe standalone or in root CMake.
# Entry: CoopTools_PhotoViewer, coop_photo_viewer_tests
# Layer: L5 ui_host
# Thread: build time only.
# Ownership: all outputs stay under the active build directory.
# License: GPL-3.0
cmake_minimum_required(VERSION 3.24)
get_filename_component(COOP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(CoopPhotoViewer VERSION 0.1.0 LANGUAGES C CXX RC)
  set(COOP_PV_STANDALONE ON)
  if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_CL_SHOWINCLUDES_PREFIX MATCHES "^娉ㄦ剰")
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
  endif()
  if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Load scripts/env_msvc.ps1 in an x64 MSVC shell")
  endif()
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_CXX_EXTENSIONS OFF)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/W4;/WX;/Gy;/utf-8>"
                      "$<$<COMPILE_LANGUAGE:CXX>:/permissive-;/Zc:__cplusplus;/EHsc>")
  add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00 WINVER=0x0A00 _MSVC_STL_HARDENING=1)
  include(CTest)
  set(_pv_saved_testing "${BUILD_TESTING}")
  set(BUILD_TESTING OFF)
  set(COOP_UI_D2D_BUILD_TESTS OFF)
  foreach(lib foundation platform_win ui_d2d plugin_sdk)
    if(NOT TARGET coop_${lib})
      add_subdirectory("${COOP_ROOT}/libs/${lib}" "${CMAKE_CURRENT_BINARY_DIR}/deps/${lib}" EXCLUDE_FROM_ALL)
    endif()
  endforeach()
  set(BUILD_TESTING "${_pv_saved_testing}")
else()
  set(COOP_PV_STANDALONE OFF)
endif()

set(COOP_STATIC_ROOT "${COOP_ROOT}/.build/static/x64-windows-static")
set(COOP_PV_HAVE_ZLIB OFF)
set(COOP_PV_HAVE_WEBP OFF)
if(EXISTS "${COOP_STATIC_ROOT}/include/zlib.h" AND EXISTS "${COOP_STATIC_ROOT}/lib/zs.lib")
  set(COOP_PV_HAVE_ZLIB ON)
endif()
if(EXISTS "${COOP_STATIC_ROOT}/include/webp/decode.h"
   AND EXISTS "${COOP_STATIC_ROOT}/include/webp/demux.h"
   AND EXISTS "${COOP_STATIC_ROOT}/lib/libwebpdecoder.lib"
   AND EXISTS "${COOP_STATIC_ROOT}/lib/libwebpdemux.lib")
  set(COOP_PV_HAVE_WEBP ON)
endif()

add_library(coop_photo_viewer_core STATIC
  src/viewer_folder.cpp
  src/decoder_common.cpp
  src/decoder_extra.cpp
  src/decoder_psd.cpp
  src/decoder_anim.cpp
  src/decoder_wic.cpp
  src/decoder_dispatch.cpp
  src/viewer_cache.cpp
  src/viewer_ipc.cpp
  src/viewer_layout.cpp
  src/viewer_renderer.cpp
  src/viewer_app.cpp
  src/viewer_file_actions.cpp
)
target_compile_features(coop_photo_viewer_core PUBLIC cxx_std_20)
target_include_directories(coop_photo_viewer_core
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src"
  PRIVATE "${COOP_ROOT}/include"
)
target_link_libraries(coop_photo_viewer_core PUBLIC
  coop::foundation
  coop::platform_win
  coop::ui_d2d
  coop_plugin_sdk
  d2d1 d3d11 dcomp dwrite dwmapi dxgi dxguid windowscodecs ole32 shell32 shlwapi user32 gdi32 uuid
)
if(COOP_PV_HAVE_ZLIB)
  target_compile_definitions(coop_photo_viewer_core PUBLIC COOP_PV_HAS_ZLIB=1)
  target_include_directories(coop_photo_viewer_core PRIVATE "${COOP_STATIC_ROOT}/include")
  target_link_libraries(coop_photo_viewer_core PUBLIC "${COOP_STATIC_ROOT}/lib/zs.lib")
endif()
if(COOP_PV_HAVE_WEBP)
  target_compile_definitions(coop_photo_viewer_core PUBLIC COOP_PV_HAS_WEBP=1)
  target_include_directories(coop_photo_viewer_core PRIVATE "${COOP_STATIC_ROOT}/include")
  target_link_libraries(coop_photo_viewer_core PUBLIC
    "${COOP_STATIC_ROOT}/lib/libwebpdemux.lib"
    "${COOP_STATIC_ROOT}/lib/libwebpdecoder.lib"
    "${COOP_STATIC_ROOT}/lib/libsharpyuv.lib"
  )
endif()

add_executable(CoopTools_PhotoViewer WIN32 src/main.cpp photo_viewer.rc)
set_property(SOURCE photo_viewer.rc APPEND PROPERTY OBJECT_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/photo_viewer.manifest" "${COOP_ROOT}/assets/brand/coop.ico")
target_include_directories(CoopTools_PhotoViewer PRIVATE "${COOP_ROOT}/assets/brand" "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(CoopTools_PhotoViewer PRIVATE coop_photo_viewer_core)
target_link_options(CoopTools_PhotoViewer PRIVATE /MANIFEST:NO /ENTRY:wWinMainCRTStartup)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
  target_compile_options(coop_photo_viewer_core PRIVATE /O2 /GL)
  target_compile_options(CoopTools_PhotoViewer PRIVATE /O2 /GL)
  target_link_options(CoopTools_PhotoViewer PRIVATE /LTCG /OPT:REF /OPT:ICF /DEBUG:NONE)
endif()

if(BUILD_TESTING)
  add_executable(coop_photo_viewer_tests tests/photo_viewer_tests.cpp)
  target_link_libraries(coop_photo_viewer_tests PRIVATE coop_photo_viewer_core)
  target_compile_definitions(coop_photo_viewer_tests PRIVATE
    COOP_PV_EXE_PATH="$<TARGET_FILE:CoopTools_PhotoViewer>"
  )
  if(COOP_PV_HAVE_ZLIB)
    target_include_directories(coop_photo_viewer_tests PRIVATE "${COOP_STATIC_ROOT}/include")
  endif()
  add_dependencies(coop_photo_viewer_tests CoopTools_PhotoViewer)
  add_test(NAME coop_photo_viewer_tests COMMAND coop_photo_viewer_tests)
  set_tests_properties(coop_photo_viewer_tests PROPERTIES TIMEOUT 60)
endif()

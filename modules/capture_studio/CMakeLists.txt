# Purpose: Capture Studio and isolated media tests
# Entry: coop_capture_studio
# Layer: L4
# Thread: Build time
# Ownership: Generated translations live under the binary tree
# License: GPL-3.0
cmake_minimum_required(VERSION 3.24)
get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(CaptureStudio LANGUAGES CXX)
  if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_CL_SHOWINCLUDES_PREFIX MATCHES "^娉ㄦ剰")
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
  endif()
  set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_EXTENSIONS OFF)
  add_compile_options(/W4 /WX /utf-8 /permissive- /Zc:__cplusplus /EHsc)
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _WIN32_WINNT=0x0A00)
  add_subdirectory("${root}/libs/plugin_sdk" sdk)
  add_subdirectory("${root}/libs/ui_d2d" d2d)
  include(CTest)
endif()

set(studio_deps "${root}/.build/static/x64-windows-static" CACHE PATH "Static FFmpeg installation")
add_library(coop_capture_studio STATIC
  src/studio.cpp
  src/studio_canvas_bg.cpp
  src/studio_selection.cpp
  src/studio_border.cpp
  src/studio_editor_layout.cpp
  src/studio_editor_input.cpp
  src/studio_editor_paint.cpp
  src/media.cpp
  src/media_safety.cpp
  src/record.cpp
  src/timeline.cpp)
target_include_directories(coop_capture_studio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" "${root}/libs/foundation/include")
target_include_directories(coop_capture_studio SYSTEM PRIVATE "${studio_deps}/include")
target_link_libraries(coop_capture_studio PUBLIC coop_plugin_sdk PRIVATE coop_ui_d2d
  d3d11 dxgi secur32 ncrypt crypt32 ws2_32 bcrypt mfuuid ole32 windowscodecs uuid strmiids imm32 winmm dwmapi user32 gdi32 shell32 advapi32)
foreach(lib avformat avcodec swscale swresample avutil vpx opus openh264 libx264 libwebp libsharpyuv)
  target_link_libraries(coop_capture_studio PRIVATE "${studio_deps}/lib/${lib}.lib")
endforeach()

file(GLOB locales CONFIGURE_DEPENDS "${root}/resources/i18n/locales/*.json")
set(strings "// Purpose: Studio translations\n// Entry: labels\n// Layer: L4\n// Thread: UI\n// Ownership: Static\n// License: GPL-3.0\n")
foreach(locale IN LISTS locales)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${locale}")
  get_filename_component(lang "${locale}" NAME_WE)
  file(READ "${locale}" json)
  string(JSON bar GET "${json}" coop toolbar)
  string(JSON rec GET "${json}" recording)
  string(APPEND strings "{L\"${lang}\"")
  foreach(key record stop close cancel done clear captureSystemAudio captureMicrophone includeCursor studioAutoZoom studioZoomMode2D studioZoomMode3D studioTheme pause resume)
    if(key MATCHES "^(capture|studio|includeCursor)")
      string(JSON label GET "${rec}" "${key}")
    else()
      string(JSON label GET "${bar}" "${key}")
    endif()
    string(APPEND strings ", LR\"text(${label})text\"")
  endforeach()
  string(APPEND strings "},\n")
endforeach()
file(CONFIGURE OUTPUT "labels.inc" CONTENT "${strings}" @ONLY)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR OR BUILD_TESTING)
  add_executable(coop_studio_record src/direct.cpp)
  target_link_libraries(coop_studio_record PRIVATE coop_capture_studio)
endif()

if(BUILD_TESTING)
  option(COOP_STUDIO_REQUIRE_PHYSICAL "Fail the live B14/B15 gate if no input desktop is available" OFF)
  foreach(test timeline export bus hidden regression)
    set(target "coop_studio_${test}")
    add_executable(${target} tests/${test}.cpp)
    target_link_libraries(${target} PRIVATE coop_capture_studio)
    set(sandbox "${CMAKE_CURRENT_BINARY_DIR}/sandbox/${test}")
    # Studio resolves portable.flag beside the executable, independent of CTest's cwd.
    set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${sandbox}")
    file(MAKE_DIRECTORY "${sandbox}")
    file(WRITE "${sandbox}/portable.flag" "")
    if(test STREQUAL "regression")
      add_test(NAME ${target} COMMAND ${target} --offline WORKING_DIRECTORY "${sandbox}")
      set(physical_mode --physical)
      if(COOP_STUDIO_REQUIRE_PHYSICAL)
        set(physical_mode --physical-required)
      endif()
      add_test(NAME ${target}_physical COMMAND ${target} ${physical_mode} WORKING_DIRECTORY "${sandbox}")
      set_tests_properties(${target}_physical PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE LABELS "physical")
      if(NOT COOP_STUDIO_REQUIRE_PHYSICAL)
        set_tests_properties(${target}_physical PROPERTIES SKIP_RETURN_CODE 77)
      endif()
    else()
      add_test(NAME ${target} COMMAND ${target} WORKING_DIRECTORY "${sandbox}")
    endif()
    set_tests_properties(${target} PROPERTIES TIMEOUT 60)
  endforeach()
  target_include_directories(coop_studio_hidden PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(coop_studio_hidden PRIVATE coop_ui_d2d)
  target_include_directories(coop_studio_regression PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(coop_studio_regression PRIVATE coop_ui_d2d dxgi mfplat mfreadwrite mfuuid)
  target_include_directories(coop_studio_export SYSTEM PRIVATE "${studio_deps}/include")
  target_link_libraries(coop_studio_bus PRIVATE dxgi)
  target_link_libraries(coop_studio_export PRIVATE dxgi)
  foreach(lib libwebpdemux libwebp libsharpyuv)
    target_link_libraries(coop_studio_export PRIVATE "${studio_deps}/lib/${lib}.lib")
  endforeach()
endif()

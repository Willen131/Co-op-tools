# Purpose: Build present_assist module (Spotlight 2.2x zoom & PPT-safe Keycast) and tests
# Entry: coop_present_assist
# Layer: L4 present_assist
# Thread: Build time only
# Ownership: Module scoped; tests isolate state under sandbox/portable.flag
# License: GPL-3.0
cmake_minimum_required(VERSION 3.24)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  project(CoopPresentAssist LANGUAGES CXX)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_CXX_EXTENSIONS OFF)
  if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_CL_SHOWINCLUDES_PREFIX MATCHES "^娉")
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
  endif()
  add_compile_options(/utf-8 /W4 /WX /EHsc /permissive- /Zc:__cplusplus)
  add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 WINVER=0x0A00)
  set(BUILD_TESTING OFF)
  add_subdirectory("../../libs/foundation" foundation)
  add_subdirectory("../../libs/platform_win" platform_win)
  add_subdirectory("../../libs/plugin_sdk" plugin_sdk)
  add_subdirectory("../../libs/ui_d2d" ui_d2d)
  set(BUILD_TESTING ON)
  enable_testing()
endif()

add_library(coop_present_assist STATIC
  src/fullscreen_zoom.cpp
  src/spotlight_core.cpp
  src/spotlight_overlay.cpp
  src/keycast_core.cpp
  src/keycast_overlay.cpp
  src/module.cpp)
target_include_directories(coop_present_assist PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(coop_present_assist PUBLIC cxx_std_20)
target_link_libraries(coop_present_assist PUBLIC coop_plugin_sdk PRIVATE
  coop::foundation coop::platform_win coop_ui_d2d
  d2d1 d3d11 dcomp dxgi dwrite dwmapi user32 gdi32 advapi32 ole32 uiautomationcore)

if(BUILD_TESTING)
  add_executable(coop_present_assist_tests tests/present_assist_tests.cpp)
  set_target_properties(coop_present_assist_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/sandbox")
  file(GENERATE OUTPUT "$<TARGET_FILE_DIR:coop_present_assist_tests>/portable.flag" CONTENT "")
  target_link_libraries(coop_present_assist_tests PRIVATE coop_present_assist coop_ui_d2d coop::platform_win)
  add_test(NAME coop_present_assist_tests COMMAND coop_present_assist_tests)
endif()

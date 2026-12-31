# Purpose: Build file_dialog module (DialogJump, FileLocksmith, RemoteMaster) and sandbox tests
# Entry: coop_file_dialog
# Layer: L4 file_dialog
# Thread: Build time only
# Ownership: Module scoped; tests isolate state under sandbox/portable.flag
# License: GPL-3.0
cmake_minimum_required(VERSION 3.24)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  project(CoopFileDialog LANGUAGES CXX)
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

add_library(coop_file_dialog STATIC
  src/dialog_policy.cpp
  src/path_memory.cpp
  src/explorer_tracker.cpp
  src/dialog_navigator.cpp
  src/dialog_ribbon.cpp
  src/file_locksmith.cpp
  src/lock_window.cpp
  src/remote_master.cpp
  src/module.cpp)
target_include_directories(coop_file_dialog PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(coop_file_dialog PUBLIC cxx_std_20)
target_link_libraries(coop_file_dialog PUBLIC coop_plugin_sdk PRIVATE
  coop::foundation coop::platform_win coop_ui_d2d
  comctl32 d2d1 dwrite dwmapi imm32 ole32 oleaut32 shell32 shlwapi uiautomationcore user32 gdi32 advapi32)

if(BUILD_TESTING)
  add_executable(coop_file_dialog_tests tests/file_dialog_tests.cpp)
  set_target_properties(coop_file_dialog_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/sandbox")
  file(GENERATE OUTPUT "$<TARGET_FILE_DIR:coop_file_dialog_tests>/portable.flag" CONTENT "")
  target_link_libraries(coop_file_dialog_tests PRIVATE coop_file_dialog coop_ui_d2d coop::foundation)
  add_test(NAME coop_file_dialog_tests COMMAND coop_file_dialog_tests)
endif()

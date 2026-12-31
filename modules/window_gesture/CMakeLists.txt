# Purpose: Build gesture library and portable regression suite
# Entry: CMakeLists.txt
# Layer: L4 window_gesture
# Thread: Build time
# Ownership: domain private unless declared in register.h
# License: GPL-3.0
cmake_minimum_required(VERSION 3.24)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  project(WindowGesture LANGUAGES C CXX RC)
  if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_CL_SHOWINCLUDES_PREFIX MATCHES "^娉ㄦ剰")
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
  endif()
  set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
  add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 WINVER=0x0A00)
  add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/W4;/WX;/permissive-;/utf-8;/EHsc;/Zc:__cplusplus>")
  include(CTest)
  foreach(lib foundation platform_win ui_d2d plugin_sdk)
    add_subdirectory("../../libs/${lib}" "${lib}")
  endforeach()
endif()
if(BUILD_TESTING)
  add_executable(window_gesture_alt_release_tests tests/alt_release.cpp)
  set_target_properties(window_gesture_alt_release_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/isolated/alt_release")
  target_compile_features(window_gesture_alt_release_tests PRIVATE cxx_std_20)
  target_link_libraries(window_gesture_alt_release_tests PRIVATE user32)
  add_custom_command(TARGET window_gesture_alt_release_tests POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E touch "$<TARGET_FILE_DIR:window_gesture_alt_release_tests>/portable.flag" VERBATIM)
  add_test(NAME window_gesture_alt_release_tests COMMAND window_gesture_alt_release_tests)
  set_tests_properties(window_gesture_alt_release_tests PROPERTIES TIMEOUT 30)
endif()
add_executable(CoopTools_KeyGuard WIN32 src/watcher.cpp keyguard.rc)
set_property(TARGET CoopTools_KeyGuard PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_include_directories(CoopTools_KeyGuard PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../../assets/brand")
set_property(SOURCE keyguard.rc PROPERTY OBJECT_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/keyguard.manifest;${CMAKE_CURRENT_SOURCE_DIR}/../../assets/brand/coop.ico")
target_link_options(CoopTools_KeyGuard PRIVATE /MANIFEST:NO /ENTRY:wmainCRTStartup)
target_compile_features(CoopTools_KeyGuard PRIVATE cxx_std_20)
target_link_libraries(CoopTools_KeyGuard PRIVATE user32)
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR AND NOT CMAKE_RUNTIME_OUTPUT_DIRECTORY)
  set_target_properties(CoopTools_KeyGuard PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/apps/coop_tools_host")
endif()
set(prefix_m07 "${CMAKE_CURRENT_SOURCE_DIR}/../../.build/static/x64-windows-static")
if(COOP_M07_LUA_SRC)
  file(GLOB lua_sources "${COOP_M07_LUA_SRC}/*.c")
  list(FILTER lua_sources EXCLUDE REGEX "/(lua|luac|onelua|ltests)\\.c$")
  add_library(m07_lua STATIC ${lua_sources})
  target_include_directories(m07_lua PUBLIC "${COOP_M07_LUA_SRC}")
else()
  find_path(M07_LUA_INCLUDE lua.h PATHS "${prefix_m07}/include" NO_DEFAULT_PATH)
  find_library(M07_LUA_LIB NAMES lua lua55 lua54 PATHS "${prefix_m07}/lib" NO_DEFAULT_PATH)
  if(NOT M07_LUA_INCLUDE OR NOT M07_LUA_LIB)
    message(STATUS "window_gesture requires static Lua, skipping until available")
    return()
  endif()
  add_library(m07_lua STATIC IMPORTED)
  set_target_properties(m07_lua PROPERTIES IMPORTED_LOCATION "${M07_LUA_LIB}" INTERFACE_INCLUDE_DIRECTORIES "${M07_LUA_INCLUDE}")
endif()
add_library(coop_window_gesture STATIC src/domain.cpp src/input.cpp src/sandbox.cpp src/windows.cpp src/effects.cpp src/guard.cpp)
add_dependencies(coop_window_gesture CoopTools_KeyGuard)
target_include_directories(coop_window_gesture PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(coop_window_gesture PUBLIC cxx_std_20)
target_link_libraries(coop_window_gesture PUBLIC coop_plugin_sdk PRIVATE platform_win coop_ui_d2d m07_lua
  dxva2 wtsapi32 shell32 ole32 uuid gdi32 advapi32)
if(BUILD_TESTING)
  # Only this test link sees the launch observation point; production uses
  # the uninstrumented object from coop_window_gesture.
  add_executable(window_gesture_tests tests.cpp src/guard.cpp)
  target_compile_definitions(window_gesture_tests PRIVATE COOP_TEST_OBSERVE_KEYGUARD)
  set(gesture_fixture_dir "${CMAKE_CURRENT_BINARY_DIR}/isolated")
  get_property(gesture_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
  if(gesture_multi_config)
    string(APPEND gesture_fixture_dir "/$<CONFIG>")
  endif()
  set_target_properties(window_gesture_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${gesture_fixture_dir}")
  add_custom_command(TARGET window_gesture_tests POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E touch "$<TARGET_FILE_DIR:window_gesture_tests>/portable.flag" VERBATIM)
  # Test relinking is not a staging dependency: the guard may have changed
  # independently, or an isolated copy may have been damaged.
  add_custom_target(window_gesture_stage_keyguard
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${gesture_fixture_dir}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:CoopTools_KeyGuard>" "${gesture_fixture_dir}"
    DEPENDS CoopTools_KeyGuard "$<TARGET_FILE:CoopTools_KeyGuard>" VERBATIM)
  add_dependencies(window_gesture_tests window_gesture_stage_keyguard)
  target_link_libraries(window_gesture_tests PRIVATE coop_window_gesture platform_win coop_ui_d2d)
  add_test(NAME window_gesture_tests COMMAND window_gesture_tests --ctest-keyguard "$<TARGET_FILE:CoopTools_KeyGuard>")
  set_tests_properties(window_gesture_tests PROPERTIES TIMEOUT 45)
endif()

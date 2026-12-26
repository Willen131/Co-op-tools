# Purpose: Build todo_sync static library and offline tests
# Entry: coop_todo_sync
# Layer: L4 todo_sync
# Thread: Build time only
# Ownership: Module scoped, portable sandbox data only
# License: GPL-3.0
cmake_minimum_required(VERSION 3.24)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  project(CoopTodoSync LANGUAGES CXX)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_CXX_EXTENSIONS OFF)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_CL_SHOWINCLUDES_PREFIX MATCHES "^娉")
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
  endif()
  add_compile_options(/utf-8 /W4 /WX /EHsc /permissive- /Zc:__cplusplus /Gy)
  add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00 _MSVC_STL_HARDENING=1)
  set(BUILD_TESTING OFF)
  add_subdirectory("../../libs/foundation" foundation)
  add_subdirectory("../../libs/platform_win" platform_win)
  add_subdirectory("../../libs/plugin_sdk" plugin_sdk)
  set(BUILD_TESTING ON)
  enable_testing()
endif()

add_library(coop_todo_sync STATIC
  src/json.cpp
  src/crypto.cpp
  src/paths.cpp
  src/shortcuts.cpp
  src/todo_store.cpp
  src/todo_ops.cpp
  src/pack_merge.cpp
  src/pack_service.cpp
  src/manual_sync.cpp
  src/module.cpp)
target_include_directories(coop_todo_sync PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(coop_todo_sync PUBLIC cxx_std_20)
target_link_libraries(coop_todo_sync PUBLIC coop_plugin_sdk PRIVATE coop::platform_win
  bcrypt crypt32 advapi32 shell32 shlwapi ole32 uuid winhttp ws2_32)

if(BUILD_TESTING)
  add_executable(coop_todo_sync_tests tests/todo_sync_tests.cpp tests/pack_tests.cpp tests/manual_sync_tests.cpp)
  target_link_libraries(coop_todo_sync_tests PRIVATE coop_todo_sync coop::platform_win bcrypt crypt32 ole32)
  set_target_properties(coop_todo_sync_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/sandbox")
  file(GENERATE OUTPUT "$<TARGET_FILE_DIR:coop_todo_sync_tests>/portable.flag" CONTENT "")
  add_test(NAME coop_todo_sync_tests COMMAND coop_todo_sync_tests)
  set_tests_properties(coop_todo_sync_tests PROPERTIES TIMEOUT 60)
endif()

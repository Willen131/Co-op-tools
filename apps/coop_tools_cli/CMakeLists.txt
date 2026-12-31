# Purpose: Build coop-tools-cli.exe and read-only MCP/policy tests
# Entry: coop-tools-cli
# Layer: L5 cli
# Thread: Build time only
# Ownership: Local sandbox execution only, zero system registration
# License: GPL-3.0
cmake_minimum_required(VERSION 3.24)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  project(CoopToolsCli LANGUAGES CXX RC)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_CXX_EXTENSIONS OFF)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_CL_SHOWINCLUDES_PREFIX MATCHES "^娉")
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
  endif()
  add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/utf-8;/W4;/WX;/EHsc;/permissive-;/Zc:__cplusplus;/Gy>")
  add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00 _MSVC_STL_HARDENING=1)
  set(BUILD_TESTING OFF)
  add_subdirectory("../../libs/foundation" foundation)
  add_subdirectory("../../libs/platform_win" platform_win)
  add_subdirectory("../../libs/plugin_sdk" plugin_sdk)
  add_subdirectory("../../modules/todo_sync" todo_sync)
  set(BUILD_TESTING ON)
  enable_testing()
endif()

add_library(coop_cli_core STATIC
  src/cli_json.cpp
  src/policy.cpp
  src/pipe_client.cpp
  src/mcp.cpp)
target_include_directories(coop_cli_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(coop_cli_core PUBLIC cxx_std_20)
target_link_libraries(coop_cli_core PUBLIC coop_todo_sync coop::platform_win PRIVATE shell32 ole32 advapi32)

add_executable(coop-tools-cli src/main.cpp cli.rc)
set_property(TARGET coop-tools-cli PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_include_directories(coop-tools-cli PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../../assets/brand")
set_property(SOURCE cli.rc PROPERTY OBJECT_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/cli.manifest;${CMAKE_CURRENT_SOURCE_DIR}/../../assets/brand/coop.ico")
target_link_options(coop-tools-cli PRIVATE /MANIFEST:NO)
target_link_libraries(coop-tools-cli PRIVATE coop_cli_core coop_todo_sync coop::platform_win shell32 ole32 advapi32)

if(BUILD_TESTING)
  add_executable(coop_cli_tests tests/cli_tests.cpp)
  target_link_libraries(coop_cli_tests PRIVATE coop_cli_core coop_todo_sync coop::platform_win shell32 ole32 advapi32)
  set_target_properties(coop_cli_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/sandbox")
  file(GENERATE OUTPUT "$<TARGET_FILE_DIR:coop_cli_tests>/portable.flag" CONTENT "")
  add_test(NAME coop_cli_tests COMMAND coop_cli_tests)
  set_tests_properties(coop_cli_tests PROPERTIES TIMEOUT 60)
  add_dependencies(coop_cli_tests coop-tools-cli)
  if(NOT Python3_EXECUTABLE AND DEFINED ENV{COOP_PYTHON})
    set(Python3_EXECUTABLE "$ENV{COOP_PYTHON}")
  endif()
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME coop_cli_manual_tests
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/manual_cli.py"
            "$<TARGET_FILE:coop-tools-cli>" "$<TARGET_FILE_DIR:coop_cli_tests>")
  set_tests_properties(coop_cli_manual_tests PROPERTIES TIMEOUT 60)
endif()

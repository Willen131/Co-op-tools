# Purpose: build the standalone ST-01 desktop supervisor
# Entry: scripts/run_isolated_soak.ps1
# Scope: x64 Windows 10/11, Release
# Thread: one build worker
# Ownership: .build/u4soak/runner
# Failure: no fallback to a shared desktop
cmake_minimum_required(VERSION 3.24)
project(desktop_runner LANGUAGES CXX)
add_executable(desktop_runner runner.cpp)
set_property(TARGET desktop_runner PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
target_compile_features(desktop_runner PRIVATE cxx_std_20)
target_compile_options(desktop_runner PRIVATE /W4 /WX /utf-8)
target_compile_definitions(desktop_runner PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_link_libraries(desktop_runner PRIVATE user32 ole32)
file(WRITE "${CMAKE_BINARY_DIR}/portable.flag" "")
enable_testing()
foreach(mode self-test test-timeout test-crash)
    add_test(NAME desktop_${mode} COMMAND desktop_runner --${mode} 20)
    set_tests_properties(desktop_${mode} PROPERTIES RUN_SERIAL TRUE)
endforeach()

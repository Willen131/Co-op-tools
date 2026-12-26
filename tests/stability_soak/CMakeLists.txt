# Purpose: link only ST-01 to integrated Release libraries
# Entry: configure in .build/u4soak/native
# Scope: no production targets
# Thread: build worker
# Ownership: ST-01
# Failure: missing libraries stop build
cmake_minimum_required(VERSION 3.24)
project(st01 LANGUAGES CXX)
get_filename_component(root "../.." ABSOLUTE)
set(tree "${root}/.build/integrated")
add_executable(st01 probe.cpp)
set_property(TARGET st01 PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
target_compile_features(st01 PRIVATE cxx_std_20)
target_compile_options(st01 PRIVATE /W4 /WX /utf-8)
target_compile_definitions(st01 PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_include_directories(st01 PRIVATE "${root}/libs/platform_win/include" "${root}/libs/foundation/include" "${root}/include")
target_link_libraries(st01 PRIVATE
    "${tree}/libs/platform_win/platform_win.lib" "${tree}/libs/foundation/foundation.lib"
    "${tree}/modules/dev_inspector/coop_dev_inspector.lib" "${tree}/libs/ui_d2d/coop_ui_d2d.lib"
    "${tree}/libs/plugin_sdk/coop_plugin_sdk.lib"
    dbghelp psapi dwmapi d2d1 dwrite dcomp dxgi d3d11 windowscodecs iphlpapi ws2_32 ole32 uuid advapi32 user32 gdi32)
file(WRITE "${CMAKE_BINARY_DIR}/portable.flag" "")
enable_testing()
add_test(NAME st01_guard COMMAND st01 guard)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
if(DEFINED ENV{U4_SOAK_CANDIDATE} AND DEFINED ENV{U4_SOAK_BASELINE})
add_test(NAME st01_offline COMMAND "${Python3_EXECUTABLE}" -B "${root}/scripts/run_chaos_soak.py" --self-test --test-build "$<TARGET_FILE_DIR:st01>")
endif()
add_test(NAME st01_gate COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_*.py")

# Purpose: build the standalone WU02 desktop supervisor
# Entry: scripts/run_ux_capture.ps1
# Scope: x64 Windows 10/11, Release
# Thread: one build worker
# Ownership: .build/wu02/native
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
add_test(NAME offline_recovery COMMAND desktop_runner --clipboard-offline)
if(NOT Python3_EXECUTABLE AND DEFINED ENV{COOP_PYTHON})
  set(Python3_EXECUTABLE "$ENV{COOP_PYTHON}")
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME offline_st19 COMMAND "${Python3_EXECUTABLE}" -B -I "${CMAKE_CURRENT_SOURCE_DIR}/test_st19.py")
add_test(NAME offline_picker_capture COMMAND "${Python3_EXECUTABLE}" -B -I "${CMAKE_CURRENT_SOURCE_DIR}/test_picker_capture.py")
add_test(NAME offline_receipts COMMAND "${Python3_EXECUTABLE}" -B -I "${CMAKE_CURRENT_SOURCE_DIR}/../stability_soak/runner/test_receipt.py")
add_test(NAME hidden_job COMMAND desktop_runner --self-test 20)
# Fixed native verifier is built in the same dedicated output, never shipped.
add_subdirectory(../physical_e2e physical)
set_target_properties(coop_physical_verifier PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
add_test(NAME offline_native_bridge COMMAND "${Python3_EXECUTABLE}" -B -I "${CMAKE_CURRENT_SOURCE_DIR}/test_native_bridge.py")
add_test(NAME offline_wu02_physical_input COMMAND "${Python3_EXECUTABLE}" -B -I "${CMAKE_CURRENT_SOURCE_DIR}/test_wu02_physical_input.py")

# Opt-in diagnostic observer, separate from every shipped PE and default gate.
add_library(wu02_ocr_host_observer SHARED EXCLUDE_FROM_ALL ocr_host_observer.cpp)
set_property(TARGET wu02_ocr_host_observer PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
target_compile_features(wu02_ocr_host_observer PRIVATE cxx_std_20)
target_compile_options(wu02_ocr_host_observer PRIVATE /W4 /WX /utf-8)
target_compile_definitions(wu02_ocr_host_observer PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_link_libraries(wu02_ocr_host_observer PRIVATE user32 dbghelp psapi)
set_target_properties(wu02_ocr_host_observer PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

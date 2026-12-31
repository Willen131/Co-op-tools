# Purpose: build C19 fixed IME input verifier outside all release and formal gate targets.
# Entry: cmake -S tests/ime_probe -B .build/wu02/ime-native -G Ninja
# Scope: explicit Stage-1-only local build, no install or packaging.
# Ownership: exact controller-loaded DLL, private desktop only.
# Thread: one build job; all physical work requires separate authorized launch.
# Failure: missing /MT or warnings block the diagnostic.
cmake_minimum_required(VERSION 3.24)
project(CoopImeProbe LANGUAGES CXX)
add_library(wu02_ime_fixed SHARED fixed_native.cpp)
set_property(TARGET wu02_ime_fixed PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
target_compile_features(wu02_ime_fixed PRIVATE cxx_std_20)
target_compile_options(wu02_ime_fixed PRIVATE /W4 /WX /utf-8)
target_compile_definitions(wu02_ime_fixed PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_link_libraries(wu02_ime_fixed PRIVATE user32)
add_executable(wu02_ime_edit WIN32 edit_control.cpp)
add_library(wu02_ime_edit_fixed SHARED fixed_native.cpp)
target_compile_definitions(wu02_ime_edit_fixed PRIVATE COOP_C33_EDIT_ONLY)
foreach(target wu02_ime_edit wu02_ime_edit_fixed)
  set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
  target_compile_features(${target} PRIVATE cxx_std_20)
  target_compile_options(${target} PRIVATE /W4 /WX /utf-8)
  target_compile_definitions(${target} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
endforeach()
target_link_libraries(wu02_ime_edit PRIVATE user32 imm32 comctl32 ole32)
target_link_libraries(wu02_ime_edit_fixed PRIVATE user32)

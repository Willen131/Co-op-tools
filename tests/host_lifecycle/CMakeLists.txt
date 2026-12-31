# Purpose: isolated product lifecycle tests
# Entry: run.ps1
# Scope: standalone Release build
# Thread: serial
# Ownership: ux-life only
# Failure: compilation warnings fail the build
cmake_minimum_required(VERSION 3.24)
project(ux_life LANGUAGES CXX)
add_executable(ux_life lifecycle.cpp)
target_compile_features(ux_life PRIVATE cxx_std_20)
target_compile_definitions(ux_life PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(ux_life PRIVATE /W4 /WX /utf-8 /EHsc)
set_property(TARGET ux_life PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
target_include_directories(ux_life SYSTEM PRIVATE "../../.build/static/x64-windows-static/include")
target_link_libraries(ux_life PRIVATE user32 gdi32 ole32 bcrypt)
enable_testing()
add_test(NAME invalid_version COMMAND ux_life ../18 tray)
add_test(NAME invalid_mode COMMAND ux_life 18 input)
set_tests_properties(invalid_version invalid_mode PROPERTIES WILL_FAIL TRUE)

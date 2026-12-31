# Purpose: build the x64 portable stress driver separately from product binaries.
# Entry: cmake -S tests/native_stress -B .build/native_stress -G Ninja
# Scope: native driver and offline argument validation.
# Thread: CMake configuration process.
# Ownership: the test tree owns all runner outputs.
# Failure: unsupported architectures or failed checks stop verification.
cmake_minimum_required(VERSION 3.24)
project(coop_native_stress LANGUAGES CXX)
if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "ST-01 requires Windows x64 MSVC")
endif()
add_executable(coop_stress_runner runner.cpp)
# Some localized MSVC environments leave Ninja's /showIncludes dependency list empty.
set_property(SOURCE runner.cpp APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/session.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/surfaces.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/workloads.hpp")
set_property(TARGET coop_stress_runner PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
target_compile_features(coop_stress_runner PRIVATE cxx_std_20)
target_compile_definitions(coop_stress_runner PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_compile_options(coop_stress_runner PRIVATE /W4 /WX /utf-8 /EHsc)
target_include_directories(coop_stress_runner SYSTEM PRIVATE "../../.build/static/x64-windows-static/include")
target_link_libraries(coop_stress_runner PRIVATE user32 gdi32 ole32 iphlpapi bcrypt)
enable_testing()
add_test(NAME stress_offline COMMAND coop_stress_runner --self-test)
add_test(NAME stress_no_implicit_run COMMAND coop_stress_runner)
add_test(NAME stress_reject_path COMMAND coop_stress_runner --run ../CoopTools.exe)
add_test(NAME stress_reject_extra COMMAND coop_stress_runner --run matrix --foreground)
set_tests_properties(stress_no_implicit_run stress_reject_path stress_reject_extra PROPERTIES WILL_FAIL TRUE)

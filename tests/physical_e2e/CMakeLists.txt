# Purpose: build the opt-in interactive release verifier separately.
# Entry: cmake -S tests/physical_e2e -B .build/physical-dev -G Ninja
# Scope: desktop fixtures only.
# Thread: single CMake configure step.
# Ownership: output belongs to the test build tree.
# Failure: unsupported targets and incomplete builds are errors.
cmake_minimum_required(VERSION 3.24)
project(physical_e2e LANGUAGES CXX)
if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Windows x64 and MSVC are required")
endif()
file(GLOB sources CONFIGURE_DEPENDS "*.cpp")
file(GLOB headers CONFIGURE_DEPENDS "*.h" "*.hpp")
set_property(SOURCE ${sources} APPEND PROPERTY OBJECT_DEPENDS "${headers}")
add_executable(coop_physical_verifier ${sources})
set_property(TARGET coop_physical_verifier PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
target_compile_features(coop_physical_verifier PRIVATE cxx_std_20)
target_compile_definitions(coop_physical_verifier PRIVATE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(coop_physical_verifier PRIVATE /W4 /utf-8 /EHsc)
target_include_directories(coop_physical_verifier SYSTEM PRIVATE "../../.build/static/x64-windows-static/include")
target_link_libraries(coop_physical_verifier PRIVATE
    user32 gdi32 advapi32 ole32 shell32 comdlg32 dwmapi bcrypt ntdll
    iphlpapi ws2_32 windowscodecs uuid oleaut32)
enable_testing()
add_test(NAME physical_offline COMMAND coop_physical_verifier --self-test)
add_test(NAME physical_require_explicit_consent COMMAND coop_physical_verifier)
add_test(NAME physical_deny_other_path COMMAND coop_physical_verifier --run ../CoopTools.exe)
add_test(NAME physical_pages_require_consent COMMAND coop_physical_verifier --run-pages)
set_tests_properties(physical_require_explicit_consent physical_deny_other_path physical_pages_require_consent
    PROPERTIES WILL_FAIL TRUE)

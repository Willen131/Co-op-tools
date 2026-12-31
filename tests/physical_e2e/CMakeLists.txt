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
list(REMOVE_ITEM sources "${CMAKE_CURRENT_SOURCE_DIR}/wu02_bridge_tests.cpp")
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
add_executable(wu02_bridge_offline_tests wu02_bridge_tests.cpp)
set_property(TARGET wu02_bridge_offline_tests PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
target_compile_features(wu02_bridge_offline_tests PRIVATE cxx_std_20)
target_compile_definitions(wu02_bridge_offline_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(wu02_bridge_offline_tests PRIVATE /W4 /utf-8 /EHsc)
add_test(NAME wu02_bridge_offline COMMAND wu02_bridge_offline_tests)
add_test(NAME wu02_bridge_requires_consent COMMAND coop_physical_verifier --wu02-bridge)
add_test(NAME wu02_bridge_deny_invalid_scope COMMAND coop_physical_verifier --wu02-bridge --dedicated-empty-test-session invalid clay-light Default 1 2 3 4 5)
set_tests_properties(wu02_bridge_requires_consent wu02_bridge_deny_invalid_scope PROPERTIES WILL_FAIL TRUE)
add_test(NAME physical_offline COMMAND coop_physical_verifier --self-test)
add_test(NAME physical_require_explicit_consent COMMAND coop_physical_verifier)
add_test(NAME physical_deny_other_path COMMAND coop_physical_verifier --run ../CoopTools.exe)
add_test(NAME physical_pages_require_consent COMMAND coop_physical_verifier --run-pages)
set_tests_properties(physical_require_explicit_consent physical_deny_other_path physical_pages_require_consent
    PROPERTIES WILL_FAIL TRUE)

# Isolated verifier tests only: never register these as live or in the integrated matrix.
add_executable(st01_scope_offline_tests "../stability_soak/st01_scope_test.cpp")
set_property(TARGET st01_scope_offline_tests PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
target_compile_features(st01_scope_offline_tests PRIVATE cxx_std_20)
target_compile_options(st01_scope_offline_tests PRIVATE /W4 /WX /utf-8 /EHsc)
target_compile_definitions(st01_scope_offline_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_link_libraries(st01_scope_offline_tests PRIVATE user32 bcrypt)
add_test(NAME st01_scope_offline COMMAND st01_scope_offline_tests)
add_test(NAME st01_bridge_offline COMMAND coop_physical_verifier --self-test-st01-bridge)
set_tests_properties(st01_bridge_offline PROPERTIES TIMEOUT 8)
add_test(NAME st01_bridge_requires_consent COMMAND coop_physical_verifier --st01-bridge)
add_test(NAME st01_bridge_deny_invalid_scope COMMAND coop_physical_verifier --st01-bridge --dedicated-empty-test-session Default 1 2 3 4 5)
set_tests_properties(st01_bridge_requires_consent st01_bridge_deny_invalid_scope PROPERTIES WILL_FAIL TRUE)

# Purpose: Register portable gate safety tests without starting product code.
# Entry: cmake -S tests/portable_startup -B .build/g22/checks -G Ninja
# Scope: Local Python runtime and inert test inputs only.
# Ownership: Standalone CTest build under g22.
# Thread: Serial desktop gate.
# Failure: Any unittest failure fails CTest.
cmake_minimum_required(VERSION 3.24)
project(portable_startup LANGUAGES NONE)
enable_testing()
find_program(PY_LAUNCHER py REQUIRED)
add_test(NAME portable_safety COMMAND "${PY_LAUNCHER}" -3 -B "${CMAKE_CURRENT_SOURCE_DIR}/test_verify.py")
set_tests_properties(portable_safety PROPERTIES RUN_SERIAL TRUE)

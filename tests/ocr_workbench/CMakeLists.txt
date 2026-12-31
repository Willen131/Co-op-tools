# Purpose: register the OCR workbench's offline guard checks.
# Entry: standalone CTest project on Windows.
# Scope: real host runs require an explicit command.
# Ownership: each run writes an exclusive directory in .build/ocr-ux.
# Thread: one Python controller.
# Failure: propagate test failures.
cmake_minimum_required(VERSION 3.24)
project(ocr_workbench NONE)
enable_testing()
get_filename_component(root "../.." ABSOLUTE)
if(NOT Python3_EXECUTABLE AND DEFINED ENV{COOP_PYTHON})
  set(Python3_EXECUTABLE "$ENV{COOP_PYTHON}")
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME ocr_guards COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/verify.py" --self-test)
set_tests_properties(ocr_guards PROPERTIES WORKING_DIRECTORY "${root}")

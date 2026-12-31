# Purpose: Register standalone Windows auxiliary-window regression tests.
# Entry: Configure with AUX_CANDIDATE and AUX_BASELINE paths relative to repo root.
# Scope: Explicit test tree only, no product targets.
# Ownership: CTest records belong in a new build under .build/g18.
# Thread: Each gate controller owns a separate desktop and Job per case.
# Failure: Propagate the Python runner's nonzero status to CTest.
cmake_minimum_required(VERSION 3.24)
project(auxiliary_windows NONE)
enable_testing()
get_filename_component(root "../.." ABSOLUTE)
if(NOT WIN32 OR NOT AUX_CANDIDATE OR NOT AUX_BASELINE)
    message(FATAL_ERROR "Windows and -DAUX_CANDIDATE=... -DAUX_BASELINE=... required")
endif()
if(NOT Python3_EXECUTABLE AND DEFINED ENV{COOP_PYTHON})
  set(Python3_EXECUTABLE "$ENV{COOP_PYTHON}")
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME search_quicklook COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/verify.py"
         "${AUX_CANDIDATE}" "${AUX_BASELINE}")
set_tests_properties(search_quicklook PROPERTIES WORKING_DIRECTORY "${root}" TIMEOUT 240)

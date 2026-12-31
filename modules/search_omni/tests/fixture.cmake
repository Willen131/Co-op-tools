# Purpose: Keep markers out of shipped binaries and other tests' executable directories
# Entry: coop_search_fixture_tests
# Layer: L4 search
# Thread: CTest
# Ownership: one private portable directory per invocation
# License: GPL-3.0
string(RANDOM LENGTH 16 run)
set(box "${CMAKE_CURRENT_BINARY_DIR}/fixture-${run}")
file(MAKE_DIRECTORY "${box}/data" "${box}/work")
file(COPY_FILE "${TEST_EXE}" "${box}/check.exe")
file(WRITE "${box}/portable.flag" "")
execute_process(COMMAND "${box}/check.exe" --portable-only WORKING_DIRECTORY "${box}/work"
  COMMAND_ERROR_IS_FATAL ANY)
file(WRITE "${box}/data/search-fixture.flag" "1")
execute_process(COMMAND "${box}/check.exe" --fixture WORKING_DIRECTORY "${box}/work"
  COMMAND_ERROR_IS_FATAL ANY)

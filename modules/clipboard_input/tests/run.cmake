# Purpose: never share test history with another execution
# Entry: CTest
# Layer: isolated domain tests
# Thread: test runner
# Ownership: unique portable test directory
# License: GPL-3.0
get_filename_component(parent "${EXE}" DIRECTORY)
string(RANDOM LENGTH 16 token)
set(box "${parent}/case-${token}")
if(EXISTS "${box}")
  message(FATAL_ERROR "sandbox already exists")
endif()
file(MAKE_DIRECTORY "${box}")
file(WRITE "${box}/portable.flag" "")
file(COPY_FILE "${EXE}" "${box}/probe.exe")
execute_process(COMMAND "${box}/probe.exe" WORKING_DIRECTORY "${box}" COMMAND_ERROR_IS_FATAL ANY)

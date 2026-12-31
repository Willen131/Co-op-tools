# Purpose: Build search providers
# Entry: coop_search_omni
# Layer: L4 search
# Thread: configure
# Ownership: scoped handles and copied request data
# License: GPL-3.0
add_library(coop_search_omni STATIC src/module.cpp src/quicklook.cpp src/engine.cpp src/ipc.cpp src/user_index.cpp src/fixed_index.cpp
  src/SearchExpression.cpp src/PinyinEngine.cpp src/mft.cpp src/content.cpp src/ifilter_worker.cpp src/launcher.cpp)
target_include_directories(coop_search_omni PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(coop_search_omni PUBLIC coop_plugin_sdk PRIVATE coop::platform_win
  coop::rust_content windowsapp shell32 ole32 winsqlite3 crypt32 oleaut32 shlwapi xmllite)
target_link_libraries(coop_search_omni PRIVATE windowscodecs gdi32 shcore)
set(search_static "${CMAKE_CURRENT_SOURCE_DIR}/../../.build/static/x64-windows-static")
if(EXISTS "${search_static}/include/zlib.h" AND EXISTS "${search_static}/lib/zs.lib")
  target_include_directories(coop_search_omni PRIVATE "${search_static}/include")
  target_link_libraries(coop_search_omni PRIVATE "${search_static}/lib/zs.lib")
  target_compile_definitions(coop_search_omni PRIVATE COOP_SEARCH_FLATE=1)
  set(search_flate ON)
endif()
if(BUILD_TESTING)
  add_executable(coop_search_bench EXCLUDE_FROM_ALL tests/searchbench.cpp)
  target_link_libraries(coop_search_bench PRIVATE coop_search_omni coop::platform_win)
  add_executable(coop_search_tests tests/tests.cpp)
  if(search_flate)
    target_compile_definitions(coop_search_tests PRIVATE COOP_SEARCH_FLATE=1)
  endif()
  target_link_libraries(coop_search_tests PRIVATE coop_search_omni coop::platform_win)
  add_executable(coop_journal_recovery tests/journal_recovery.cpp)
  target_link_libraries(coop_journal_recovery PRIVATE coop_search_omni coop::platform_win)
  add_test(NAME coop_journal_recovery COMMAND coop_journal_recovery)
  set_tests_properties(coop_journal_recovery PROPERTIES TIMEOUT 30)
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/portable.flag" "")
  add_test(NAME coop_search_tests COMMAND coop_search_tests)
  set_tests_properties(coop_search_tests PROPERTIES TIMEOUT 60)
  add_executable(coop_hu01_tests tests/hu01_tests.cpp)
  target_link_libraries(coop_hu01_tests PRIVATE coop_search_omni coop::platform_win)
  add_test(NAME coop_hu01_tests COMMAND coop_hu01_tests)
  set_tests_properties(coop_hu01_tests PROPERTIES TIMEOUT 60)
  add_executable(coop_search_fixture_tests tests/fixture_tests.cpp)
  target_link_libraries(coop_search_fixture_tests PRIVATE coop_search_omni coop::platform_win)
  add_test(NAME coop_search_fixture_tests COMMAND "${CMAKE_COMMAND}"
    "-DTEST_EXE=$<TARGET_FILE:coop_search_fixture_tests>" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixture.cmake")
  set_tests_properties(coop_search_fixture_tests PROPERTIES TIMEOUT 60)
endif()

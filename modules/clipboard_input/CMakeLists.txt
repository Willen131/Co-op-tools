# Purpose: build the clipboard and phrase domain
# Entry: coop_clipboard_input
# Layer: L4
# Thread: build time
# Ownership: the host links this static library
# License: GPL-3.0
add_library(coop_clipboard_input STATIC src/store.cpp src/native.cpp src/expander.cpp src/module.cpp src/editor.cpp
  src/transient.cpp src/observer.cpp src/summarizer.cpp src/thumb_wic.cpp)
target_include_directories(coop_clipboard_input PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(coop_clipboard_input PUBLIC coop_plugin_sdk PRIVATE coop::platform_win coop::ui_d2d
  winsqlite3 ole32 oleaut32 uuid shell32 uiautomationcore advapi32 user32 gdi32 windowscodecs)
target_compile_features(coop_clipboard_input PUBLIC cxx_std_20)
if(BUILD_TESTING)
  add_executable(coop_clipboard_restore_tests tests/restore.cpp)
  target_link_libraries(coop_clipboard_restore_tests PRIVATE coop_plugin_sdk coop::foundation ole32 user32 gdi32)
  add_test(NAME coop_clipboard_restore_tests COMMAND coop_clipboard_restore_tests)
  set_tests_properties(coop_clipboard_restore_tests PROPERTIES TIMEOUT 40)

  add_executable(coop_clipboard_input_tests tests/tests.cpp)
  target_link_libraries(coop_clipboard_input_tests PRIVATE coop_clipboard_input coop::platform_win coop::ui_d2d)
  set_target_properties(coop_clipboard_input_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/sandbox")
  add_test(NAME coop_clipboard_input_tests COMMAND "${CMAKE_COMMAND}"
    "-DEXE=$<TARGET_FILE:coop_clipboard_input_tests>" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run.cmake")
  # The expander sends input to the foreground edit and restores the system clipboard.
  set_tests_properties(coop_clipboard_input_tests PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
endif()

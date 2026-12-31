# Purpose: Build capture scroll.
# Entry: coop_capture_scroll.
# Thread: Build time.
# Ownership: CMake.
# Dependencies: Plugin SDK and Windows SDK.
# Failure: propagate errors at the module boundary.
add_library(coop_capture_scroll STATIC src/Match.cpp src/Stitch.cpp src/Scroll.cpp)
target_compile_features(coop_capture_scroll PUBLIC cxx_std_20)
target_include_directories(coop_capture_scroll PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../libs/foundation/include")
target_link_libraries(coop_capture_scroll PUBLIC coop_plugin_sdk PRIVATE coop_ui_d2d advapi32 dwmapi user32 gdi32 ole32 shell32 comctl32 comdlg32 shlwapi windowscodecs dxgi d3d11)
if(BUILD_TESTING)
  add_executable(coop_capture_scroll_tests tests/Tests.cpp)
  target_link_libraries(coop_capture_scroll_tests PRIVATE coop_capture_scroll coop_ui_d2d)
  set_target_properties(coop_capture_scroll_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/sandbox")
  add_test(NAME coop_capture_scroll_tests COMMAND coop_capture_scroll_tests)
  set_tests_properties(coop_capture_scroll_tests PROPERTIES TIMEOUT 60)
endif()

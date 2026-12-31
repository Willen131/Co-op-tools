# Purpose: Build capture pin.
# Entry: coop_capture_pin.
# Thread: Build time.
# Ownership: CMake.
# Dependencies: Plugin SDK and Windows SDK.
# Failure: propagate errors at the module boundary.
add_library(coop_capture_pin STATIC src/Image.cpp src/Pin.cpp)
target_compile_features(coop_capture_pin PUBLIC cxx_std_20)
target_include_directories(coop_capture_pin PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../libs/foundation/include")
target_link_libraries(coop_capture_pin PUBLIC coop_plugin_sdk PRIVATE coop_ui_d2d user32 gdi32 ole32 shell32 windowscodecs shlwapi msimg32 comdlg32 windowsapp)
if(BUILD_TESTING)
  add_executable(coop_capture_pin_tests tests/Tests.cpp)
  target_link_libraries(coop_capture_pin_tests PRIVATE coop_capture_pin coop_ui_d2d)
  set_target_properties(coop_capture_pin_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/sandbox")
  add_test(NAME coop_capture_pin_tests COMMAND coop_capture_pin_tests)
  set_tests_properties(coop_capture_pin_tests PROPERTIES TIMEOUT 60)
endif()

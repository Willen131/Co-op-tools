# Purpose: Compile on-demand OCR and translation
# Entry: coop_ocr_translate
# Layer: L4 ocr_translate
# Thread: Build time
# Ownership: request-scoped values and RAII resources
# License: GPL-3.0
add_library(coop_ocr_translate STATIC src/ocr.cpp src/table.cpp src/image.cpp src/paint.cpp
  src/translate.cpp src/register.cpp src/desktop.cpp src/clipboard.cpp)
target_compile_options(coop_ocr_translate PRIVATE /bigobj)
target_compile_features(coop_ocr_translate PUBLIC cxx_std_20)
target_include_directories(coop_ocr_translate PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../libs/foundation/include")
target_link_libraries(coop_ocr_translate PUBLIC coop_plugin_sdk
  PRIVATE windowsapp windowscodecs bcrypt d2d1 dwrite winhttp advapi32 shell32 gdi32 dwmapi ws2_32)
if(TARGET coop::ui_d2d)
  target_link_libraries(coop_ocr_translate PRIVATE coop::ui_d2d)
  target_compile_definitions(coop_ocr_translate PRIVATE COOP_OCR_HAS_UI_D2D=1)
endif()
if(BUILD_TESTING)
  # Explicit diagnostic target only; do not add a release CTest case here.
  add_executable(coop_ocr_race_probe EXCLUDE_FROM_ALL tests/race_probe.cpp)
  target_link_libraries(coop_ocr_race_probe PRIVATE coop_ocr_translate windowsapp gdi32 dbghelp psapi ole32)
  target_link_options(coop_ocr_race_probe PRIVATE /DEBUG:FULL /INCREMENTAL:NO)
  set_target_properties(coop_ocr_race_probe PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/sandbox")
  add_executable(coop_ocr_tests tests/test.cpp)
  add_custom_target(coop_ocr_translate_tests DEPENDS coop_ocr_tests)
  target_link_libraries(coop_ocr_tests PRIVATE coop_ocr_translate windowsapp gdi32)
  set_target_properties(coop_ocr_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/sandbox")
  add_test(NAME coop_ocr_tests COMMAND coop_ocr_tests "${CMAKE_CURRENT_SOURCE_DIR}/../../.build/ocr-models")
  # Screen capture needs an unobstructed topmost fixture. The follow-up owns the clipboard.
  set_tests_properties(coop_ocr_tests PROPERTIES TIMEOUT 240 FIXTURES_SETUP ocr_pipeline RUN_SERIAL TRUE)
  add_test(NAME coop_ocr_translate_tests COMMAND coop_ocr_tests --clipboard)
  set_tests_properties(coop_ocr_translate_tests PROPERTIES TIMEOUT 30 FIXTURES_REQUIRED ocr_pipeline RUN_SERIAL TRUE)
endif()

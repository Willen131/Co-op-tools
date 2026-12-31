# Purpose: Screenshot module and portable tests
# Entry: coop_capture_snip
# Layer: L4 capture_snip
# Thread: build
# Ownership: session-local resources
# License: GPL-3.0
cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(snip LANGUAGES CXX)
  if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_CL_SHOWINCLUDES_PREFIX MATCHES "^娉")
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
  endif()
  set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
  add_compile_options(/utf-8 /W4 /WX /permissive-)
  add_subdirectory(../../libs/plugin_sdk sdk)
  add_subdirectory(../../libs/ui_d2d ui)
  enable_testing()
  set(BUILD_TESTING ON)
endif()
find_package(OpenCV 4 CONFIG REQUIRED COMPONENTS core imgproc photo)
add_library(coop_capture_snip STATIC
  src/GlyphSource.cpp src/Refiner.cpp src/TextBackground.cpp src/TextReplaceEngine.cpp src/MarkupInpaintPipeline.cpp
  src/CaptureTrace.cpp src/CaptureQueue.cpp src/Backend.cpp src/Hdr.cpp
  src/Markup.cpp src/BeautyShell.cpp src/BeautyStore.cpp src/Effects.cpp src/FrozenGlass.cpp src/Hud.cpp src/Overlay.cpp src/WarmSurface.cpp src/Export.cpp src/Register.cpp)
target_compile_features(coop_capture_snip PUBLIC cxx_std_20)
target_include_directories(coop_capture_snip PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../libs/foundation/include")
target_link_libraries(coop_capture_snip PUBLIC coop_plugin_sdk PRIVATE coop_ui_d2d opencv_core opencv_imgproc opencv_photo
  d3d11 dxgi dwmapi gdi32 gdiplus windowsapp user32 imm32 ole32 windowscodecs advapi32)
get_filename_component(snip_static "${OpenCV_DIR}/../.." ABSOLUTE)
if(EXISTS "${snip_static}/lib/libwebpdecoder.lib" AND EXISTS "${snip_static}/include/webp/decode.h")
  target_include_directories(coop_capture_snip PRIVATE "${snip_static}/include")
  target_compile_definitions(coop_capture_snip PRIVATE COOP_SNIP_WEBP=1)
  target_link_libraries(coop_capture_snip PRIVATE "${snip_static}/lib/libwebpdecoder.lib")
endif()
if(BUILD_TESTING)
  add_executable(coop_snip_tests tests/SnipTests.cpp)
  target_link_libraries(coop_snip_tests PRIVATE coop_capture_snip coop_ui_d2d)
  set(sandbox "${CMAKE_CURRENT_BINARY_DIR}/snip-sandbox")
  file(MAKE_DIRECTORY "${sandbox}")
  file(TOUCH "${sandbox}/portable.flag")
  add_executable(coop_snip_transfer_tests tests/TransferTests.cpp)
  target_link_libraries(coop_snip_transfer_tests PRIVATE coop_capture_snip coop_ui_d2d)
  add_test(NAME coop_snip_transfer_tests COMMAND coop_snip_transfer_tests WORKING_DIRECTORY "${sandbox}")
  set_tests_properties(coop_snip_transfer_tests PROPERTIES TIMEOUT 15)
  add_executable(coop_snip_storage_tests tests/StorageTests.cpp)
  target_link_libraries(coop_snip_storage_tests PRIVATE coop_capture_snip coop_ui_d2d)
  add_test(NAME coop_snip_storage_tests COMMAND coop_snip_storage_tests WORKING_DIRECTORY "${sandbox}")
  add_executable(coop_snip_repair_tests tests/RepairTests.cpp)
  target_link_libraries(coop_snip_repair_tests PRIVATE coop_capture_snip coop_ui_d2d opencv_core opencv_imgproc)
  add_test(NAME coop_snip_repair_tests COMMAND coop_snip_repair_tests WORKING_DIRECTORY "${sandbox}")
  add_test(NAME coop_snip_tests COMMAND coop_snip_tests WORKING_DIRECTORY "${sandbox}")
endif()

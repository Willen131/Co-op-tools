# Purpose: configure platform_win.
# Entry: parent CMakeLists.txt.
# Layer: L1.
# Ownership: static library and tests.
# Thread: build time only.
# Consumers: coop::platform_win.
add_library(platform_win STATIC src/platform_win.cpp)
add_library(coop::platform_win ALIAS platform_win)
target_include_directories(platform_win PUBLIC include)
target_compile_features(platform_win PUBLIC cxx_std_20)
target_link_libraries(platform_win PUBLIC foundation dwmapi d2d1 dwrite dcomp dxgi d3d11 advapi32)
if(BUILD_TESTING)
  add_executable(platform_win_tests tests/platform_win_tests.cpp)
  target_link_libraries(platform_win_tests PRIVATE platform_win)
  add_test(NAME platform_win_tests COMMAND platform_win_tests)
  set_tests_properties(platform_win_tests PROPERTIES TIMEOUT 45)
endif()

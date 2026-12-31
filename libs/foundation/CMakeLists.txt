# Purpose: configure foundation.
# Entry: parent CMakeLists.txt.
# Layer: L0.
# Ownership: static library and tests.
# Thread: build time only.
# Consumers: coop::foundation.
add_library(foundation STATIC src/foundation.cpp)
add_library(coop::foundation ALIAS foundation)
target_include_directories(foundation PUBLIC include)
target_compile_features(foundation PUBLIC cxx_std_20)
target_link_libraries(foundation PUBLIC dbghelp psapi user32)
if(BUILD_TESTING)
  add_executable(foundation_tests tests/foundation_tests.cpp)
  target_link_libraries(foundation_tests PRIVATE foundation)
  add_test(NAME foundation_tests COMMAND foundation_tests)
  set_tests_properties(foundation_tests PROPERTIES TIMEOUT 45)
endif()

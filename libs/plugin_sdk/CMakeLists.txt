# Purpose: Native plugin API and protocol
# Entry: coop_plugin_sdk
# Layer: L3 plugin SDK
# Thread: Build time
# Ownership: CMake build directory
# License: GPL-3.0
add_library(coop_plugin_sdk STATIC CommandBus.cpp SettingsSchema.cpp KernelIpc.cpp)
add_library(coop::plugin_sdk ALIAS coop_plugin_sdk)
target_include_directories(coop_plugin_sdk PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
target_compile_features(coop_plugin_sdk PUBLIC cxx_std_20)

if(BUILD_TESTING)
  add_executable(coop_sdk_tests KernelTests.cpp)
  target_link_libraries(coop_sdk_tests PRIVATE coop_plugin_sdk)
  add_test(NAME coop_sdk_tests COMMAND coop_sdk_tests)

  find_program(RUSTC_EXE rustc REQUIRED)
  set(ipc_test "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/coop_gpui_ipc_tests${CMAKE_EXECUTABLE_SUFFIX}")
  add_custom_command(OUTPUT "${ipc_test}"
    COMMAND "${RUSTC_EXE}" --test --edition=2021 -D warnings -C target-feature=+crt-static
            "${CMAKE_CURRENT_SOURCE_DIR}/gpui_ipc.rs" -o "${ipc_test}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/gpui_ipc.rs"
    VERBATIM)
  add_custom_target(build_gpui_ipc_tests ALL DEPENDS "${ipc_test}")
  add_test(NAME coop_gpui_ipc_tests COMMAND "${ipc_test}")

  if(TARGET coop::rust_content)
    add_executable(coop_content_abi_tests ContentAbiTests.c)
    target_compile_features(coop_content_abi_tests PRIVATE c_std_17)
    target_link_libraries(coop_content_abi_tests PRIVATE coop_plugin_sdk coop::rust_content)
    add_test(NAME coop_content_abi_tests COMMAND coop_content_abi_tests)
  endif()
endif()

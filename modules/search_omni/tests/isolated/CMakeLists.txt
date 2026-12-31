# Purpose: Isolated Release test graph using prebuilt Rust ABI
# Entry: cmake -S modules/search_omni/tests/isolated -B .build/m01/check -G Ninja
# Layer: L4 search
# Thread: configure
# Ownership: scoped handles and copied request data
# License: GPL-3.0
cmake_minimum_required(VERSION 3.24)
project(SearchChecks LANGUAGES C CXX)
set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
add_compile_options(/W4 /WX /utf-8 /permissive- /EHsc /Zc:__cplusplus /Z7)
add_link_options(/DEBUG:FULL /INCREMENTAL:NO /OPT:REF)
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
  _WIN32_WINNT=0x0A00 WINVER=0x0A00 _MSVC_STL_HARDENING=1)
get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
add_library(coop::rust_content STATIC IMPORTED GLOBAL)
set_target_properties(coop::rust_content PROPERTIES IMPORTED_LOCATION "${root}/.cargo_target/release/rust_content.lib"
  INTERFACE_INCLUDE_DIRECTORIES "${root}/include"
  INTERFACE_LINK_LIBRARIES "advapi32;userenv;ws2_32;ntdll;bcrypt;synchronization")
set(BUILD_TESTING OFF)
foreach(lib IN ITEMS foundation platform_win plugin_sdk)
  add_subdirectory("${root}/libs/${lib}" "${lib}")
endforeach()
enable_testing()
set(BUILD_TESTING ON)
add_subdirectory("${root}/modules/search_omni" search)
add_subdirectory("${root}/apps/coop_tools_search_svc" svc)

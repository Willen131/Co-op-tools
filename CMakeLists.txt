# Purpose: configure Co-op Tools for x64 MSVC and Rust.
# Entry: scripts/build_release.ps1 drives the Release build in .build/integrated.
# Boundary: dependencies are added from low to high layers.
# Thread: build time only.
# Ownership: all generated files belong to the build tree.
# Dependencies: optional vcpkg features, no baseline downloads.
cmake_minimum_required(VERSION 3.24)
set(VCPKG_TARGET_TRIPLET x64-windows-static CACHE STRING "Static MSVC triplet")
if(VCPKG_MANIFEST_FEATURES AND NOT CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
  if(NOT EXISTS "${CMAKE_TOOLCHAIN_FILE}")
    message(FATAL_ERROR "Set VCPKG_ROOT before requesting manifest features")
  endif()
endif()
if(NOT DEFINED CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type")
endif()
project(CoopTools VERSION 0.1.0 LANGUAGES C CXX RC)
# VS zh-CN in a UTF-8 console can be decoded twice by CMake's compiler probe.
if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_CL_SHOWINCLUDES_PREFIX MATCHES "^娉ㄦ剰")
  set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
endif()
if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Load scripts/env_msvc.ps1 in an x64 MSVC shell")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/W4;/WX;/Gy;/utf-8>"
                    "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:/Z7;/Gw;/GF>"
                    "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:/Zc:inline>"
                    "$<$<COMPILE_LANGUAGE:CXX>:/permissive-;/Zc:__cplusplus;/EHsc>")
add_link_options("$<$<CONFIG:Release>:/DEBUG:FULL;/OPT:REF;/OPT:ICF=5;/INCREMENTAL:NO>")
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
  _WIN32_WINNT=0x0A00 WINVER=0x0A00 _MSVC_STL_HARDENING=1)
include(CTest)
option(COOP_BASE_ONLY "Only build L0 and Windows L1" OFF)
add_subdirectory("libs/foundation")
add_subdirectory("libs/platform_win")
if(COOP_BASE_ONLY)
  return()
endif()

if(EXISTS "${PROJECT_SOURCE_DIR}/crates/rust_content/Cargo.toml")
  find_program(CARGO_EXE cargo REQUIRED)
  set(rust_dir "${PROJECT_SOURCE_DIR}/.cargo_target")
  set(rust_lib "${rust_dir}/release/rust_content.lib")
  file(MAKE_DIRECTORY "${PROJECT_SOURCE_DIR}/.build/tmp")
  file(MAKE_DIRECTORY "${PROJECT_SOURCE_DIR}/.build/cargo")
  add_custom_target(build_rust_content ALL
    COMMAND "${CMAKE_COMMAND}" -E env --unset=CARGO_ENCODED_RUSTFLAGS
            "CARGO_TARGET_DIR=${rust_dir}"
            "CARGO_HOME=${PROJECT_SOURCE_DIR}/.build/cargo"
            "RUSTUP_HOME=${PROJECT_SOURCE_DIR}/.build/rustup"
            "TEMP=${PROJECT_SOURCE_DIR}/.build/tmp" "TMP=${PROJECT_SOURCE_DIR}/.build/tmp"
            "CARGO_NET_OFFLINE=true"
            "RUSTFLAGS=-C target-feature=+crt-static"
            "${CARGO_EXE}" build --release --locked -p rust_content
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" BYPRODUCTS "${rust_lib}" VERBATIM)
  add_library(rust_content STATIC IMPORTED GLOBAL)
  set_target_properties(rust_content PROPERTIES IMPORTED_LOCATION "${rust_lib}"
    INTERFACE_INCLUDE_DIRECTORIES "${PROJECT_SOURCE_DIR}/include"
    INTERFACE_LINK_LIBRARIES "advapi32;userenv;ws2_32;ntdll;bcrypt;synchronization")
  add_dependencies(rust_content build_rust_content)
  add_library(coop::rust_content ALIAS rust_content)
endif()

# In the root build, follow CTest even in trees with an old standalone option.
set(COOP_UI_D2D_BUILD_TESTS "${BUILD_TESTING}")
add_subdirectory("libs/ui_d2d")
add_subdirectory("libs/plugin_sdk")

function(coop_add_children parent)
  file(GLOB scripts LIST_DIRECTORIES false CONFIGURE_DEPENDS
       RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/${parent}/*/CMakeLists.txt")
  foreach(script IN LISTS scripts)
    get_filename_component(folder "${script}" DIRECTORY)
    add_subdirectory("${folder}")
  endforeach()
endfunction()

coop_add_children("modules")
if(BUILD_TESTING AND TARGET coop_ocr_tests AND TARGET coop_capture_pin)
  option(COOP_OCR_TEST_REAL_PIN "Exercise installed Pin module in OCR tests" ON)
  if(COOP_OCR_TEST_REAL_PIN)
    add_library(coop_ocr_pin_integration STATIC tests/ocr_workbench/ocr_pin.cpp)
    target_link_libraries(coop_ocr_pin_integration PRIVATE coop_capture_pin)
    target_compile_definitions(coop_ocr_pin_integration INTERFACE COOP_TEST_REAL_PIN=1)
    target_link_libraries(coop_ocr_tests PRIVATE coop_ocr_pin_integration)
  endif()
endif()
coop_add_children("apps")
if(EXISTS "${PROJECT_SOURCE_DIR}/ui_host/CMakeLists.txt")
  add_subdirectory("ui_host")
else()
  coop_add_children("ui_host")
endif()

# The release driver supplies a fresh source digest and session identifier.
# Only product targets receive this resource. Test doubles have matching names.
if(COOP_RELEASE_ID)
  string(LENGTH "${COOP_RELEASE_ID}" id_length)
  if(NOT id_length EQUAL 97 OR NOT COOP_RELEASE_ID MATCHES "^[0-9a-f]+-[0-9a-f]+$"
      OR NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    message(FATAL_ERROR "Invalid Release identity or configuration")
  endif()
  set(identity_rc "${CMAKE_BINARY_DIR}/release-identity.rc")
  file(CONFIGURE OUTPUT "${identity_rc}"
    CONTENT "27019 RCDATA BEGIN \"CoopTools.Release.v1=@COOP_RELEASE_ID@\" END\n" @ONLY)
  foreach(product CoopTools CoopTools_KeyGuard CoopTools_SearchService coop-tools-cli CoopTools_PhotoViewer)
    target_sources("${product}" PRIVATE "${identity_rc}")
  endforeach()
endif()

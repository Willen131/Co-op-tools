# Purpose: Build optional per-user search process
# Entry: CoopTools_SearchService
# Layer: L5 search
# Thread: configure
# Ownership: scoped handles and copied request data
# License: GPL-3.0
add_executable(CoopTools_SearchService main.cpp searchservice.rc)
set_property(TARGET CoopTools_SearchService PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_include_directories(CoopTools_SearchService PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../../assets/brand")
set_property(SOURCE searchservice.rc PROPERTY OBJECT_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/searchservice.manifest;${CMAKE_CURRENT_SOURCE_DIR}/../../assets/brand/coop.ico")
target_link_options(CoopTools_SearchService PRIVATE /MANIFEST:NO)
target_link_libraries(CoopTools_SearchService PRIVATE coop_search_omni coop::platform_win)

cmake_minimum_required(VERSION 3.24)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(coop_ui_d2d_standalone LANGUAGES CXX)
    set(COOP_UI_D2D_STANDALONE ON)
    if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_CL_SHOWINCLUDES_PREFIX MATCHES "^娉ㄦ剰")
        set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
    endif()
else()
    set(COOP_UI_D2D_STANDALONE OFF)
endif()

option(COOP_UI_D2D_BUILD_TESTS "Build coop_ui_d2d C++20 verification tests" ${COOP_UI_D2D_STANDALONE})

add_library(coop_ui_d2d STATIC
    src/ThemeTokens.cpp
    src/IconRegistry.cpp
    src/SvgPathGeometry.cpp
    src/DynamicPillLayout.cpp
    src/NoiseBrush.cpp
    src/HudAvoidanceEngine.cpp
    src/AcrylicThemeSync.cpp
    src/AcrylicBackdrop.cpp
    src/AcrylicControls.cpp
    src/HudI18n.cpp
    src/AcrylicToastHud.cpp
    src/AcrylicConfirmDialog.cpp
)
add_library(coop::ui_d2d ALIAS coop_ui_d2d)

target_compile_features(coop_ui_d2d PUBLIC cxx_std_20)
set_target_properties(coop_ui_d2d PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(coop_ui_d2d
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(coop_ui_d2d
    PUBLIC
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        UNICODE
        _UNICODE
    PRIVATE
        _MSVC_STL_HARDENING=1
)

if(MSVC)
    target_compile_options(coop_ui_d2d PRIVATE
        /W4
        /WX
        /permissive-
        /Zc:__cplusplus
        /Gy
        /utf-8
    )
endif()

target_link_libraries(coop_ui_d2d
    PUBLIC
        d2d1
        dwrite
        windowscodecs
        ole32
        user32
        comctl32
        dwmapi
        dcomp
        d3d11
        dxgi
        gdi32
        advapi32
)

if(COOP_UI_D2D_BUILD_TESTS)
    include(CTest)
    enable_testing()
    add_executable(coop_ui_d2d_tests
        tests/test_ui_d2d.cpp
    )
    target_link_libraries(coop_ui_d2d_tests PRIVATE coop::ui_d2d)
    target_compile_features(coop_ui_d2d_tests PRIVATE cxx_std_20)
    target_compile_definitions(coop_ui_d2d_tests PRIVATE
        _MSVC_STL_HARDENING=1
        COOP_ICONS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../assets/icons"
    )
    if(MSVC)
        target_compile_options(coop_ui_d2d_tests PRIVATE
            /W4 /WX /permissive- /Zc:__cplusplus /Gy /utf-8
        )
    endif()
    add_test(NAME coop_ui_d2d_tests COMMAND coop_ui_d2d_tests)

    add_executable(coop_ui_d2d_acrylic_tests
        tests/test_acrylic.cpp
    )
    target_link_libraries(coop_ui_d2d_acrylic_tests PRIVATE coop::ui_d2d)
    target_compile_features(coop_ui_d2d_acrylic_tests PRIVATE cxx_std_20)
    target_compile_definitions(coop_ui_d2d_acrylic_tests PRIVATE _MSVC_STL_HARDENING=1)
    if(MSVC)
        target_compile_options(coop_ui_d2d_acrylic_tests PRIVATE
            /W4 /WX /permissive- /Zc:__cplusplus /Gy /utf-8
        )
    endif()
    add_test(NAME coop_ui_d2d_acrylic_tests COMMAND coop_ui_d2d_acrylic_tests)
endif()

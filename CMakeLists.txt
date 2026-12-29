# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.16)

option(VITARSX_HOST_ONLY "Build host-only VitaRSX library and tests without VitaSDK" OFF)
option(VITARSX_BUILD_TESTS "Build VitaRSX host unit tests" ON)
option(VITARSX_BUILD_EXAMPLES "Build VitaRSX PS Vita end-to-end demo VPK" OFF)

if(NOT VITARSX_HOST_ONLY AND DEFINED ENV{VITASDK} AND NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "VitaSDK toolchain file")
endif()

project(VitaRSX VERSION 1.0.0 LANGUAGES C)

if(NOT VITARSX_HOST_ONLY AND NOT VITA)
    message(STATUS "VitaSDK toolchain not active; enabling VITARSX_HOST_ONLY=ON")
    set(VITARSX_HOST_ONLY ON CACHE BOOL "" FORCE)
endif()

set(VITARSX_SOURCES
    src/vrsx_fifo.c
    src/vrsx_tex.c
    src/vrsx_shader.c
    src/vrsx_vtx.c
    src/vrsx_render.c
)

add_library(VitaRSX STATIC ${VITARSX_SOURCES})
add_library(VitaRSX::VitaRSX ALIAS VitaRSX)

set_target_properties(VitaRSX PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
)

target_include_directories(VitaRSX
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(VITARSX_HOST_ONLY)
    target_compile_definitions(VitaRSX PUBLIC VITARSX_HOST_ONLY=1)
    target_compile_options(VitaRSX PRIVATE -Wall -Wextra -Werror -Wpedantic -Wno-unused-parameter)
    target_link_libraries(VitaRSX PUBLIC m)
else()
    if(NOT TARGET VitaGXM::VitaGXM)
        find_package(VitaGXM REQUIRED)
    endif()
    target_compile_options(VitaRSX PRIVATE
        -Wall -Wextra -Wno-unused-parameter
        -ffunction-sections -fdata-sections
        -mcpu=cortex-a9 -mtune=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -fomit-frame-pointer -fno-math-errno -fno-trapping-math
    )
    target_link_libraries(VitaRSX PUBLIC
        VitaGXM::VitaGXM
        m
    )
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS VitaRSX
    EXPORT VitaRSXTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/vitarsx DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT VitaRSXTargets
    FILE VitaRSXTargets.cmake
    NAMESPACE VitaRSX::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/VitaRSX
)
configure_package_config_file(
    cmake/VitaRSXConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/VitaRSXConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/VitaRSX
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/VitaRSXConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/VitaRSXConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/VitaRSXConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/VitaRSX
)
configure_file(
    cmake/vitarsx.pc.in
    "${CMAKE_CURRENT_BINARY_DIR}/vitarsx.pc"
    @ONLY
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/vitarsx.pc"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)
install(PROGRAMS tools/vrsx_decompile.py
    DESTINATION ${CMAKE_INSTALL_DATADIR}/vitarsx/tools
)

if(VITARSX_HOST_ONLY AND VITARSX_BUILD_TESTS)
    enable_testing()
    foreach(t test_vrsx_fifo test_vrsx_tex test_vrsx_shader test_vrsx_vtx test_vrsx_render)
        add_executable(${t} tests/${t}.c)
        target_link_libraries(${t} PRIVATE VitaRSX)
        target_include_directories(${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
        target_compile_options(${t} PRIVATE -Wall -Wextra -Werror -Wno-unused-parameter)
        add_test(NAME ${t} COMMAND ${t})
    endforeach()
endif()

if(NOT VITARSX_HOST_ONLY AND VITARSX_BUILD_EXAMPLES AND VITA)
    include("${VITASDK}/share/vita.cmake" REQUIRED)
    find_package(VitaCell REQUIRED)
    find_package(VitaPPC REQUIRED)

    add_executable(vitarsx_ps3_demo examples/01_ps3_stack_demo/main.c)
    target_link_libraries(vitarsx_ps3_demo PRIVATE
        VitaRSX::VitaRSX
        VitaCell::VitaCell
        VitaPPC::VitaPPC
        SceCtrl_stub
    )
    set_target_properties(vitarsx_ps3_demo PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
    target_compile_options(vitarsx_ps3_demo PRIVATE -Wall -Wextra -Wno-unused-parameter)

    vita_create_self(vitarsx_ps3_demo.self vitarsx_ps3_demo)
    vita_create_vpk(vitarsx_ps3_demo.vpk "VRSX00001" vitarsx_ps3_demo.self
        VERSION "01.00"
        NAME "VitaRSX PS3 Demo"
    )
endif()

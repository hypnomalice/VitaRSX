# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.16)

option(VITARSX_HOST_ONLY "Build host-only VitaRSX library and tests without VitaSDK" OFF)
option(VITARSX_BUILD_TESTS "Build VitaRSX host unit tests" ON)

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
    target_compile_options(VitaRSX PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)
    target_link_libraries(VitaRSX PUBLIC m)
else()
    if(NOT TARGET VitaGXM::VitaGXM)
        find_package(VitaGXM REQUIRED)
    endif()
    target_compile_options(VitaRSX PRIVATE
        -Wall -Wextra -Wno-unused-parameter
        -ffunction-sections -fdata-sections
        -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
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
        target_compile_options(${t} PRIVATE -Wall -Wextra -Wno-unused-parameter)
        add_test(NAME ${t} COMMAND ${t})
    endforeach()
endif()

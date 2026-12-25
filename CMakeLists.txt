# SPDX-License-Identifier: GPL-3.0-or-later
# OctoMX: top-level build. Owner: coordinator.
# Modules are picked up automatically when their directory contains a CMakeLists.txt, so workers
# never need to edit this file: just create src/<module>/CMakeLists.txt and tests/<module>/CMakeLists.txt.
cmake_minimum_required(VERSION 3.21)
project(OctoMX VERSION 6.16.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
list(APPEND CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network Sql Concurrent Test)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wno-unused-parameter)
endif()
# [post-1] the one version number: MX_VERSION_FULL "6.16.0" and MX_VERSION_STRING "6.16" (title bar,
# About, user agents, update check) come from project() above.
# [ver-1] The shown version: <major>.<minor>, from 6 on with at least two digits in the minor (6.0.0 ->
# "6.00", 6.1.0 -> "6.01", 6.12.0 -> "6.12"); 5.x kept its names ("5.15", "5.9"). The patch is not part
# of it (as before). The same rule: displayVersion() for versions read at run time (src/api/update_check.cpp)
# and tools/release/mxversion.py for the scripts; ctest mxversion_matches_cmake compares the two with this.
if(PROJECT_VERSION_MAJOR GREATER_EQUAL 6 AND PROJECT_VERSION_MINOR LESS 10)
    set(MX_VERSION_SHOWN "${PROJECT_VERSION_MAJOR}.0${PROJECT_VERSION_MINOR}")
else()
    set(MX_VERSION_SHOWN "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}")
endif()
add_compile_definitions(MX_VERSION_FULL="${PROJECT_VERSION}"
                        MX_VERSION_STRING="${MX_VERSION_SHOWN}")
if(WIN32)
    add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
endif()

option(MX_BUILD_TESTS "Build unit tests" ON)
# [release] deliberate fault-injection hooks (overlay/testCorruptUploads, used by
# tests/engine/corrupt_peer.sh). ON for dev builds; tools/release.sh builds with OFF so release
# binaries do not contain them. Modules add the MX_TEST_HOOKS define themselves.
option(MX_TEST_HOOKS "Compile fault-injection test hooks (never in release builds)" ON)
if(MX_BUILD_TESTS)
    enable_testing()
endif()

# Order matters: a module may only link to modules listed before it.
#   api       mxapi           contract headers (mx/types.h, mx/services.h, mx/plugin.h)
#   hash      mxhash          MD4/eD2k/AICH/SHA-1/Tiger-tree hashing (Qt Core only; usable by plugins)
#   core      mxcore          settings, database, hashing, part files, download engine, services
#   mock      mxmock          canned-data Core for --demo and UI work
#   net/*     mxnet_<name>    protocol plugins (bt, ed2k, gnutella, soulseek, ed3k, http, overlay, web)
#   ui        mxui            the classic WinMX-style look (Qt Widgets); depends on mxapi only
#   app       octomx          the executable
set(MX_MODULES api hash core mock net/bt net/ed2k net/gnutella net/soulseek net/ed3k net/http net/overlay net/web ui app)
# [ui-a] MX_UI_ONLY=ON: build only api + mock + ui + app (demo core), skipping core and the
# network plugins, so the UI can be built while those modules are in flux.
option(MX_UI_ONLY "Build only the UI with the demo core" OFF)
# Workers build concurrently and a module can be broken mid-edit. Exclude someone else's module
# (and its tests) from YOUR build tree with e.g.  -DMX_SKIP_MODULES="net/overlay;net/ed2k"
set(MX_SKIP_MODULES "" CACHE STRING "Semicolon list of src/ modules to leave out of this build tree")
foreach(mod IN LISTS MX_MODULES)
    if(MX_UI_ONLY AND NOT mod MATCHES "^(api|mock|ui|app)$")
        continue()
    endif()
    if(mod IN_LIST MX_SKIP_MODULES)
        message(STATUS "OctoMX: skipping module ${mod} (MX_SKIP_MODULES)")
    elseif(EXISTS ${CMAKE_SOURCE_DIR}/src/${mod}/CMakeLists.txt)
        add_subdirectory(src/${mod})
    endif()
endforeach()

if(MX_BUILD_TESTS)
    file(GLOB test_dirs RELATIVE ${CMAKE_SOURCE_DIR}/tests ${CMAKE_SOURCE_DIR}/tests/*)
    foreach(t IN LISTS test_dirs)
        # tests/toolchain-hello and tests/research-* are standalone projects, not part of this build
        if(EXISTS ${CMAKE_SOURCE_DIR}/tests/${t}/CMakeLists.txt
           AND NOT t MATCHES "^(toolchain-hello|research-)"
           AND (NOT MX_UI_ONLY OR t STREQUAL "ui")
           AND NOT t IN_LIST MX_SKIP_MODULES
           AND NOT "net/${t}" IN_LIST MX_SKIP_MODULES)
            add_subdirectory(tests/${t})
        endif()
    endforeach()
    # [iss-11] every test reaches only this computer: eD2k and Kad refuse other addresses and names and download
    # no list from elsewhere (mx/net_policy.h loopbackOnly). Real-network checks are separate tools, started on
    # purpose. Appended to every test of every test folder, present and future.
    function(mx_tests_loopback_only dir)
        get_property(tests DIRECTORY ${dir} PROPERTY TESTS)
        foreach(test IN LISTS tests)
            # [small-612] a test that sets it itself keeps its value (overlay_tst_rats_node_every_interface: rows about
            # every interface, run only where the loopback is the only network)
            get_property(env TEST ${test} DIRECTORY ${dir} PROPERTY ENVIRONMENT)
            if(NOT env MATCHES "MX_LOOPBACK_ONLY=")
                set_property(TEST ${test} DIRECTORY ${dir} APPEND PROPERTY ENVIRONMENT "MX_LOOPBACK_ONLY=1")
            endif()
        endforeach()
        get_property(subs DIRECTORY ${dir} PROPERTY SUBDIRECTORIES)
        foreach(sub IN LISTS subs)
            mx_tests_loopback_only(${sub})
        endforeach()
    endfunction()
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.28)   # TEST properties of another folder
        get_property(test_subdirs DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY SUBDIRECTORIES)
        foreach(sub IN LISTS test_subdirs)
            if(sub MATCHES "/tests/")
                mx_tests_loopback_only(${sub})
            endif()
        endforeach()
    else()
        message(WARNING "CMake older than 3.28: MX_LOOPBACK_ONLY is set only by the eD2k test support")
    endif()
endif()

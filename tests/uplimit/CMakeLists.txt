# SPDX-License-Identifier: GPL-3.0-or-later
# [limit-616] uploads of every network under the core's one upload limit (CoreRateLimiter), on 127.0.0.1 only.
# This folder comes after the plugins' own test folders (their test helpers are used here).
if(NOT (TARGET mxcore AND TARGET mxnet_ed2k AND TARGET mxnet_gnutella AND TARGET mxnet_soulseek AND TARGET mxnet_ed3k
        AND TARGET mxnet_overlay AND TARGET mxnet_bt AND TARGET ed2k_test_support AND TARGET gnutella_test_support))
    return()
endif()
find_package(Qt6 REQUIRED COMPONENTS Core Network Test)
find_package(LibtorrentRasterbar 2.1 CONFIG REQUIRED)

set(MX_UPLIMIT_TMP ${CMAKE_BINARY_DIR}/uplimit-test-tmp)
file(MAKE_DIRECTORY ${MX_UPLIMIT_TMP})
set(MX_UPLIMIT_TMP_NATIVE ${MX_UPLIMIT_TMP})
if(WIN32 AND CMAKE_HOST_UNIX)
    set(MX_UPLIMIT_TMP_NATIVE "Z:${MX_UPLIMIT_TMP}")   # cross build, run under wine
endif()

add_executable(tst_uplimit tst_uplimit.cpp uplimit_fixture.h fx_ed2k.cpp fx_gnut.cpp fx_slsk.cpp fx_ed3k.cpp fx_ovl.cpp fx_bt.cpp
               ../slots_timeline.h ../soulseek/fake_server.h)
target_link_libraries(tst_uplimit PRIVATE mxcore mxnet_ed2k mxnet_gnutella mxnet_soulseek mxnet_ed3k mxnet_overlay mxnet_bt mxapi
                      ed2k_test_support gnutella_test_support LibtorrentRasterbar::torrent-rasterbar Qt6::Core Qt6::Network Qt6::Test)
target_include_directories(tst_uplimit PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../bt
                           ${CMAKE_CURRENT_SOURCE_DIR}/../overlay ${CMAKE_CURRENT_SOURCE_DIR}/../../src/net/overlay)
set_source_files_properties(fx_ovl.cpp PROPERTIES COMPILE_DEFINITIONS MX_TEST_TMP="${MX_UPLIMIT_TMP_NATIVE}")
add_test(NAME uplimit COMMAND tst_uplimit)
set_tests_properties(uplimit PROPERTIES TIMEOUT 1800 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

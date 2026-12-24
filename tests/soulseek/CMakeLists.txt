# SPDX-License-Identifier: GPL-3.0-or-later
# Soulseek module tests (Qt Test). Everything runs against a server of our own on 127.0.0.1
# (fake_server.h); nothing here ever contacts the real network.
add_executable(tst_soulseek_unit tst_soulseek_unit.cpp)
target_link_libraries(tst_soulseek_unit PRIVATE mxnet_soulseek Qt6::Test)
add_test(NAME soulseek_unit COMMAND tst_soulseek_unit)
set_tests_properties(soulseek_unit PROPERTIES TIMEOUT 300)

add_executable(soulseek_server soulseek_server.cpp fake_server.h)   # to try the program by hand
target_link_libraries(soulseek_server PRIVATE mxnet_soulseek Qt6::Network)

if(TARGET gnutella_test_support)
    # settings, library and downloader stand-ins shared with the Gnutella tests
    add_executable(tst_soulseek tst_soulseek.cpp fake_server.h soulseek_node.h)
    target_link_libraries(tst_soulseek PRIVATE mxnet_soulseek gnutella_test_support Qt6::Test Qt6::Network)
    add_test(NAME soulseek_loopback COMMAND tst_soulseek)
    set_tests_properties(soulseek_loopback PROPERTIES TIMEOUT 600)

    # hostile users, hosts and parents (docs/briefs/slsk-1-review.md)
    add_executable(tst_soulseek_review tst_soulseek_review.cpp fake_server.h soulseek_node.h)
    target_link_libraries(tst_soulseek_review PRIVATE mxnet_soulseek gnutella_test_support Qt6::Test Qt6::Network)
    add_test(NAME soulseek_review COMMAND tst_soulseek_review)
    set_tests_properties(soulseek_review PROPERTIES TIMEOUT 2100)   # [i2p-2] at least 3 times what it needs on a slow machine (measured here under a full ctest: 138 s)

    # [share-gnut] names of our files, the upload queue across a lost server connection, idle slots, counts
    add_executable(tst_soulseek_share tst_soulseek_share.cpp fake_server.h soulseek_node.h)
    target_link_libraries(tst_soulseek_share PRIVATE mxnet_soulseek gnutella_test_support Qt6::Test Qt6::Network)
    if(TARGET mxcore)   # [slots-615] the core's own rate limiter for the rows of shares under one limit
        target_link_libraries(tst_soulseek_share PRIVATE mxcore)
        target_compile_definitions(tst_soulseek_share PRIVATE MX_SLOTS_CORE_LIMITER)
    endif()
    add_test(NAME soulseek_share COMMAND tst_soulseek_share)
    set_tests_properties(soulseek_share PROPERTIES TIMEOUT 300)

    # [maps-1] the map of the network on the Networks page
    add_executable(tst_soulseek_map tst_soulseek_map.cpp fake_server.h soulseek_node.h)
    target_link_libraries(tst_soulseek_map PRIVATE mxnet_soulseek gnutella_test_support Qt6::Test Qt6::Network)
    add_test(NAME soulseek_map COMMAND tst_soulseek_map)
    set_tests_properties(soulseek_map PROPERTIES TIMEOUT 300)

    if(TARGET mxcore)
        # the download engine with this network: one user's copy only, files with hashes, queues
        add_executable(tst_soulseek_engine tst_soulseek_engine.cpp fake_server.h soulseek_node.h
            ${CMAKE_SOURCE_DIR}/tests/engine/engine_fakes.h ${CMAKE_SOURCE_DIR}/tests/core/fake_plugin.h)
        target_link_libraries(tst_soulseek_engine PRIVATE mxnet_soulseek mxcore gnutella_test_support Qt6::Test Qt6::Network Qt6::Sql)
        target_include_directories(tst_soulseek_engine PRIVATE ${CMAKE_SOURCE_DIR}/tests/engine ${CMAKE_SOURCE_DIR}/tests/core)
        set(MX_SLSK_HOME ${CMAKE_BINARY_DIR}/test-home)
        file(MAKE_DIRECTORY ${MX_SLSK_HOME} ${CMAKE_BINARY_DIR}/tmp)
        add_test(NAME soulseek_engine COMMAND tst_soulseek_engine)
        # [i2p-2] at least 3 times what it needs on a slow machine (measured here under a full ctest: 206 s)
        set_tests_properties(soulseek_engine PROPERTIES TIMEOUT 3300
            ENVIRONMENT "MX_PORT_MAPPING=0;TMPDIR=${CMAKE_BINARY_DIR}/tmp;QT_QPA_PLATFORM=offscreen;HOME=${MX_SLSK_HOME};XDG_DOWNLOAD_DIR=${MX_SLSK_HOME}/Downloads;XDG_CONFIG_HOME=${MX_SLSK_HOME}/.config;XDG_DATA_HOME=${MX_SLSK_HOME}/.local/share;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root")
    endif()
endif()

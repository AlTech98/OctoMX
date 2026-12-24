# SPDX-License-Identifier: GPL-3.0-or-later
# [i2p-1] I2P: a fake SAM bridge (fake_sam.h), and a record of every outgoing connection (net_record.h,
# Linux). Nothing here touches the I2P network.
find_package(Qt6 REQUIRED COMPONENTS Core Network Test)
add_executable(tst_i2p_router tst_i2p_router.cpp fake_sam.h)
target_include_directories(tst_i2p_router PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(tst_i2p_router PRIVATE mxapi Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME i2p_router COMMAND tst_i2p_router)
set_tests_properties(i2p_router PROPERTIES TIMEOUT 200 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
# [maps-1] the map of I2P from a router's own lines
add_executable(tst_i2p_map tst_i2p_map.cpp fake_sam.h net_record.h)
set_target_properties(tst_i2p_map PROPERTIES ENABLE_EXPORTS ON)   # as tst_i2p_bt: Qt's libraries are recorded too
target_include_directories(tst_i2p_map PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(tst_i2p_map PRIVATE MX_ROUTER_SOURCE="${CMAKE_SOURCE_DIR}/src/i2p_router/main.cpp")
target_link_libraries(tst_i2p_map PRIVATE mxapi Qt6::Core Qt6::Network Qt6::Test ${CMAKE_DL_LIBS})
add_test(NAME i2p_map COMMAND tst_i2p_map)
set_tests_properties(i2p_map PROPERTIES TIMEOUT 200 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(TARGET mxnet_bt)
    find_package(LibtorrentRasterbar 2.1 CONFIG REQUIRED)
    add_executable(tst_i2p_bt tst_i2p_bt.cpp fake_sam.h net_record.h)
    set_target_properties(tst_i2p_bt PROPERTIES ENABLE_EXPORTS ON)   # Qt's libraries use the recording functions too
    target_include_directories(tst_i2p_bt PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/tests/bt)
    target_link_libraries(tst_i2p_bt PRIVATE mxnet_bt mxapi Qt6::Core Qt6::Network Qt6::Test LibtorrentRasterbar::torrent-rasterbar ${CMAKE_DL_LIBS})
    add_test(NAME i2p_bt COMMAND tst_i2p_bt)
    # [i2p-2] at least 3 times what it needs on a slow machine (measured here under a full ctest: 97 s)
    set_tests_properties(i2p_bt PROPERTIES TIMEOUT 2400 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
if(TARGET mxnet_overlay)
    set(MX_I2P_TEST_TMP ${CMAKE_BINARY_DIR}/i2p-test-tmp)
    file(MAKE_DIRECTORY ${MX_I2P_TEST_TMP})
    if(WIN32 AND CMAKE_HOST_UNIX)
        set(MX_I2P_TEST_TMP "Z:${MX_I2P_TEST_TMP}")   # cross build, run under wine
    endif()
    add_executable(tst_i2p_overlay tst_i2p_overlay.cpp fake_sam.h net_record.h)
    set_target_properties(tst_i2p_overlay PROPERTIES ENABLE_EXPORTS ON)
    target_include_directories(tst_i2p_overlay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/tests/overlay)
    target_compile_definitions(tst_i2p_overlay PRIVATE MX_TEST_TMP="${MX_I2P_TEST_TMP}")
    target_link_libraries(tst_i2p_overlay PRIVATE mxnet_overlay mxapi Qt6::Core Qt6::Network Qt6::Test ${CMAKE_DL_LIBS})
    add_test(NAME i2p_overlay COMMAND tst_i2p_overlay)
    set_tests_properties(i2p_overlay PROPERTIES TIMEOUT 300 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
if(TARGET mxcore AND TARGET mxnet_bt AND TARGET mxnet_http AND TARGET mxnet_overlay)
    add_executable(tst_i2p_privacy tst_i2p_privacy.cpp fake_sam.h net_record.h ${CMAKE_SOURCE_DIR}/tests/engine/engine_fakes.h ${CMAKE_SOURCE_DIR}/tests/core/fake_plugin.h)
    set_target_properties(tst_i2p_privacy PROPERTIES ENABLE_EXPORTS ON)
    target_include_directories(tst_i2p_privacy PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/tests/engine ${CMAKE_SOURCE_DIR}/tests/core ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(tst_i2p_privacy PRIVATE mxcore mxnet_bt mxnet_http mxnet_overlay mxapi Qt6::Core Qt6::Network Qt6::Test
                          LibtorrentRasterbar::torrent-rasterbar ${CMAKE_DL_LIBS})
    add_test(NAME i2p_privacy COMMAND tst_i2p_privacy)
    # [i2p-2] TIMEOUT was 500: the program took 180 s alone, the moves of i2p-2 add about 90 s, and a busy machine doubles it
    set_tests_properties(i2p_privacy PROPERTIES TIMEOUT 1200
        ENVIRONMENT "MX_PORT_MAPPING=0;QT_QPA_PLATFORM=offscreen;HOME=${CMAKE_BINARY_DIR}/test-home;XDG_CONFIG_HOME=${CMAKE_BINARY_DIR}/test-home/.config;XDG_DATA_HOME=${CMAKE_BINARY_DIR}/test-home/.local/share;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root")
endif()

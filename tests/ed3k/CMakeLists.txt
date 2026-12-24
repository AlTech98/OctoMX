# SPDX-License-Identifier: GPL-3.0-or-later
# ed3k module tests. The vectors are those of the ed3k specification (tests/vectors-v1.md, public domain).
add_executable(tst_ed3k_vectors tst_ed3k_vectors.cpp)
target_link_libraries(tst_ed3k_vectors PRIVATE mxnet_ed3k Qt6::Test)
add_test(NAME ed3k_vectors COMMAND tst_ed3k_vectors)
set_tests_properties(ed3k_vectors PROPERTIES TIMEOUT 300)

add_executable(tst_ed3k_transport tst_ed3k_transport.cpp)
target_link_libraries(tst_ed3k_transport PRIVATE mxnet_ed3k Qt6::Test Qt6::Network)
add_test(NAME ed3k_transport COMMAND tst_ed3k_transport)
set_tests_properties(ed3k_transport PROPERTIES TIMEOUT 300)

add_executable(tst_ed3k_network tst_ed3k_network.cpp ed3k_test_util.h)
target_link_libraries(tst_ed3k_network PRIVATE mxnet_ed3k Qt6::Test Qt6::Network)
add_test(NAME ed3k_network COMMAND tst_ed3k_network)
set_tests_properties(ed3k_network PROPERTIES TIMEOUT 300)

add_executable(tst_ed3k_router tst_ed3k_router.cpp ed3k_test_util.h)
target_link_libraries(tst_ed3k_router PRIVATE mxnet_ed3k Qt6::Test Qt6::Network)
add_test(NAME ed3k_router COMMAND tst_ed3k_router)
set_tests_properties(ed3k_router PROPERTIES TIMEOUT 900)

# [hot-603] stopped, deleted or restarted while it works (issue 54); freed memory is filled (glibc), so a use after
# free does not pass by chance
add_executable(tst_ed3k_stop tst_ed3k_stop.cpp ed3k_test_util.h)
target_link_libraries(tst_ed3k_stop PRIVATE mxnet_ed3k Qt6::Test Qt6::Network)
add_test(NAME ed3k_stop COMMAND tst_ed3k_stop)
set_tests_properties(ed3k_stop PROPERTIES TIMEOUT 300 ENVIRONMENT "MALLOC_PERTURB_=165")

# [ed3k-avail] how many sources a found file has, over every record of a search
add_executable(tst_ed3k_avail tst_ed3k_avail.cpp ed3k_test_util.h)
target_link_libraries(tst_ed3k_avail PRIVATE mxnet_ed3k Qt6::Test Qt6::Network)
add_test(NAME ed3k_avail COMMAND tst_ed3k_avail)
set_tests_properties(ed3k_avail PROPERTIES TIMEOUT 300)

add_executable(tst_ed3k_kinds tst_ed3k_kinds.cpp ed3k_test_util.h)
target_link_libraries(tst_ed3k_kinds PRIVATE mxnet_ed3k Qt6::Test Qt6::Network)
add_test(NAME ed3k_kinds COMMAND tst_ed3k_kinds)
set_tests_properties(ed3k_kinds PROPERTIES TIMEOUT 300)

add_executable(tst_ed3k_queue tst_ed3k_queue.cpp ed3k_test_util.h ed3k_fake_up.h)
# mxui: a source state shown in Italian as the Sources panel shows it (ui/kit/core_text.h)
target_link_libraries(tst_ed3k_queue PRIVATE mxnet_ed3k mxui Qt6::Test Qt6::Network)
# [rev-timers-615] the core's own rate limiter for the review rows
if(TARGET mxcore)
    target_link_libraries(tst_ed3k_queue PRIVATE mxcore)
    target_compile_definitions(tst_ed3k_queue PRIVATE MX_REV_CORE_LIMITER)
endif()
add_test(NAME ed3k_queue COMMAND tst_ed3k_queue)
set_tests_properties(ed3k_queue PROPERTIES TIMEOUT 1200)
# [audit-611] the BLAKE3 trees of files no longer shared, and what 6.10 left in roots.txt
add_executable(tst_ed3k_sweep tst_ed3k_sweep.cpp ed3k_test_util.h)
target_link_libraries(tst_ed3k_sweep PRIVATE mxnet_ed3k Qt6::Test Qt6::Network)
add_test(NAME ed3k_sweep COMMAND tst_ed3k_sweep)

if(TARGET mxcore)
    find_package(OpenSSL REQUIRED)
    # [ed3k-12] the first contact of a fresh profile: shipped list, eD2k peers, fetched lists, the defaults
    add_executable(tst_ed3k_join tst_ed3k_join.cpp ed3k_test_util.h)
    target_link_libraries(tst_ed3k_join PRIVATE mxnet_ed3k mxnet_ed2k mxcore Qt6::Test Qt6::Network OpenSSL::SSL OpenSSL::Crypto)
    add_test(NAME ed3k_join COMMAND tst_ed3k_join)
    # [small-611] publish.dat: a start stores only what ended (SimpleSettings: mxcore)
    add_executable(tst_ed3k_publish tst_ed3k_publish.cpp ed3k_test_util.h)
    target_link_libraries(tst_ed3k_publish PRIVATE mxnet_ed3k mxcore Qt6::Test Qt6::Network)
    # [ed3k-614c-t] entries of the one program by function lists (as core_library_quit_*): ed3k_publish (publish.dat,
    # the start, the pace), ed3k_publish_63 (issue 63: sleep, address, lookups side by side) and [ed3k-614d]
    # ed3k_publish_links (relays, the kept index link), each under 300 s on Linux. ed3k_publish_parts fails when a
    # function is in no list or in two
    set(mx_ed3k_publish_a restartStoresOnlyWhatEnded otherAddressStoresSources spreadOverWaitsForTurn addressChangeDuringStore
        unusableFileIsNotThere unsharedLosesItsEntry paceOfAStart spreadOfAFirstStart failedStoreSaysSo spreadEndsWithTheStart)
    set(mx_ed3k_publish_63 sleepStoresWhatEnded wakeOnARunningClock addressSettlesThenRestores backToAddressStoresNothing
        flappingStoresWithinTheHour rev2ManySmallSleeps rev2DayForwardPace rev2AddressFlaps rev2BriefFlap
        slowLookupsSideBySide rev2FailedPass rev2GapJitter)
    set(mx_ed3k_publish_links relayChangeIsNoOtherAddress keptIndexLinkHolds keptIndexLinkComesBack deadIndexNodeDials
        rev2IdleLinkNewFile rev2BothRelaysGo rev2BatchOverAfterOwnStore)
    set(mx_ed3k_publish_env "MX_PORT_MAPPING=0;QT_QPA_PLATFORM=offscreen;HOME=${CMAKE_BINARY_DIR}/test-home;XDG_CONFIG_HOME=${CMAKE_BINARY_DIR}/test-home/.config;XDG_DATA_HOME=${CMAKE_BINARY_DIR}/test-home/.local/share")
    add_test(NAME ed3k_publish COMMAND tst_ed3k_publish ${mx_ed3k_publish_a})
    set_tests_properties(ed3k_publish PROPERTIES TIMEOUT 500 ENVIRONMENT "${mx_ed3k_publish_env}")
    add_test(NAME ed3k_publish_63 COMMAND tst_ed3k_publish ${mx_ed3k_publish_63})
    set_tests_properties(ed3k_publish_63 PROPERTIES TIMEOUT 420 ENVIRONMENT "${mx_ed3k_publish_env}")
    add_test(NAME ed3k_publish_links COMMAND tst_ed3k_publish ${mx_ed3k_publish_links})
    set_tests_properties(ed3k_publish_links PROPERTIES TIMEOUT 320 ENVIRONMENT "${mx_ed3k_publish_env}")
    string(REPLACE ";" "," mx_parts_a "${mx_ed3k_publish_a}")
    string(REPLACE ";" "," mx_parts_63 "${mx_ed3k_publish_63}")
    string(REPLACE ";" "," mx_parts_links "${mx_ed3k_publish_links}")
    add_test(NAME ed3k_publish_parts COMMAND ${CMAKE_COMMAND} -DPROG=$<TARGET_FILE:tst_ed3k_publish>
        "-DPARTS=${mx_parts_a}|${mx_parts_63}|${mx_parts_links}" -P ${CMAKE_CURRENT_SOURCE_DIR}/publish_parts.cmake)
    set_tests_properties(ed3k_publish_parts PROPERTIES TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # [maps-1] the map of the Networks page (SimpleSettings: mxcore)
    add_executable(tst_ed3k_map tst_ed3k_map.cpp ed3k_test_util.h)
    target_link_libraries(tst_ed3k_map PRIVATE mxnet_ed3k mxcore Qt6::Test Qt6::Network)
    add_test(NAME ed3k_map COMMAND tst_ed3k_map)
    set_tests_properties(ed3k_map PROPERTIES TIMEOUT 300
        ENVIRONMENT "MX_PORT_MAPPING=0;QT_QPA_PLATFORM=offscreen;HOME=${CMAKE_BINARY_DIR}/test-home;XDG_CONFIG_HOME=${CMAKE_BINARY_DIR}/test-home/.config;XDG_DATA_HOME=${CMAKE_BINARY_DIR}/test-home/.local/share")
    # [net-612] issue 61: 5,000 files on a fast clock, none left waiting, also through the troubles of a store
    add_executable(tst_ed3k_publish_many tst_ed3k_publish_many.cpp ed3k_test_util.h)
    target_link_libraries(tst_ed3k_publish_many PRIVATE mxnet_ed3k mxcore Qt6::Test Qt6::Network)
    add_test(NAME ed3k_publish_many COMMAND tst_ed3k_publish_many)
    set_tests_properties(ed3k_publish_many PROPERTIES TIMEOUT 1800
        ENVIRONMENT "MX_PORT_MAPPING=0;QT_QPA_PLATFORM=offscreen;HOME=${CMAKE_BINARY_DIR}/test-home;XDG_CONFIG_HOME=${CMAKE_BINARY_DIR}/test-home/.config;XDG_DATA_HOME=${CMAKE_BINARY_DIR}/test-home/.local/share")
    set_tests_properties(ed3k_join PROPERTIES TIMEOUT 300
        ENVIRONMENT "MX_PORT_MAPPING=0;QT_QPA_PLATFORM=offscreen;HOME=${CMAKE_BINARY_DIR}/test-home;XDG_CONFIG_HOME=${CMAKE_BINARY_DIR}/test-home/.config;XDG_DATA_HOME=${CMAKE_BINARY_DIR}/test-home/.local/share;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root")
    add_executable(tst_ed3k_core tst_ed3k_core.cpp ed3k_fake_up.h ${CMAKE_SOURCE_DIR}/tests/engine/engine_fakes.h
                   ${CMAKE_SOURCE_DIR}/tests/core/fake_plugin.h)
    target_link_libraries(tst_ed3k_core PRIVATE mxnet_ed3k mxcore Qt6::Test)
    target_include_directories(tst_ed3k_core PRIVATE ${CMAKE_SOURCE_DIR}/tests/engine ${CMAKE_SOURCE_DIR}/tests/core)
    # [ed3k-avail] the sources of a download: all used, the row's count, a later source found soon, source exchange
    add_executable(tst_ed3k_sources tst_ed3k_sources.cpp ed3k_test_util.h ed3k_fake_up.h ${CMAKE_SOURCE_DIR}/tests/engine/engine_fakes.h
                   ${CMAKE_SOURCE_DIR}/tests/core/fake_plugin.h)
    target_link_libraries(tst_ed3k_sources PRIVATE mxnet_ed3k mxcore Qt6::Test Qt6::Network)
    target_include_directories(tst_ed3k_sources PRIVATE ${CMAKE_SOURCE_DIR}/tests/engine ${CMAKE_SOURCE_DIR}/tests/core)
    add_test(NAME ed3k_sources COMMAND tst_ed3k_sources)
    set_tests_properties(ed3k_sources PROPERTIES TIMEOUT 300
        ENVIRONMENT "MX_PORT_MAPPING=0;QT_QPA_PLATFORM=offscreen;HOME=${CMAKE_BINARY_DIR}/test-home;XDG_DOWNLOAD_DIR=${CMAKE_BINARY_DIR}/test-home/Downloads;XDG_CONFIG_HOME=${CMAKE_BINARY_DIR}/test-home/.config;XDG_DATA_HOME=${CMAKE_BINARY_DIR}/test-home/.local/share;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root")
    add_test(NAME ed3k_core COMMAND tst_ed3k_core)
    # 39 functions, most of them engine downloads that wait out a size trial: 330 s alone on a loaded machine
    set_tests_properties(ed3k_core PROPERTIES TIMEOUT 900
        ENVIRONMENT "MX_PORT_MAPPING=0;QT_QPA_PLATFORM=offscreen;HOME=${CMAKE_BINARY_DIR}/test-home;XDG_DOWNLOAD_DIR=${CMAKE_BINARY_DIR}/test-home/Downloads;XDG_CONFIG_HOME=${CMAKE_BINARY_DIR}/test-home/.config;XDG_DATA_HOME=${CMAKE_BINARY_DIR}/test-home/.local/share;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root")
endif()

# ed3k_probe: a light look at the public ed3k network (needs a node list file); not a test
add_executable(ed3k_probe ed3k_probe.cpp)
target_link_libraries(ed3k_probe PRIVATE mxnet_ed3k Qt6::Network)

# [ed3k-12] the check of a shipped node list (tools/release/refresh-ed3k-nodes.sh); not a test of its own
add_executable(ed3k_nodelist_check ed3k_nodelist_check.cpp)
target_link_libraries(ed3k_nodelist_check PRIVATE mxnet_ed3k Qt6::Core)

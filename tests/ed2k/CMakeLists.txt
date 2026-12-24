# SPDX-License-Identifier: GPL-3.0-or-later
# eD2k module tests (Qt Test) and the live-network probe tool. Owner: ed2k task.
find_package(ZLIB REQUIRED)

add_library(ed2k_test_support STATIC test_support.h test_support.cpp)
target_include_directories(ed2k_test_support PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(ed2k_test_support PUBLIC mxapi mxhash Qt6::Core)   # [aich-615] mxhash: AICH of test files

add_executable(tst_ed2k tst_ed2k.cpp)
target_link_libraries(tst_ed2k PRIVATE mxnet_ed2k ed2k_test_support Qt6::Test Qt6::Network ZLIB::ZLIB)
add_test(NAME ed2k_unit COMMAND tst_ed2k)
set_tests_properties(ed2k_unit PROPERTIES TIMEOUT 600)

add_executable(tst_kad tst_kad.cpp)
target_link_libraries(tst_kad PRIVATE mxnet_ed2k ed2k_test_support Qt6::Test Qt6::Network ZLIB::ZLIB)
add_test(NAME kad_unit COMMAND tst_kad)
# [flaky-1] simulatedNetwork took 294 s of QtTest's 300 s per function under a load average of 25 (17 s alone): its own
# limit, added to the environment the root CMakeLists appends to (MX_LOOPBACK_ONLY) and the netguard below
set_tests_properties(kad_unit PROPERTIES TIMEOUT 2700)
set_property(TEST kad_unit APPEND PROPERTY ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=900000")

# [maps-1] the map of the Kad tab: the path of a lookup, the zones, and that reading it sends nothing
add_executable(tst_kad_map tst_kad_map.cpp)
target_link_libraries(tst_kad_map PRIVATE mxnet_ed2k ed2k_test_support Qt6::Test Qt6::Network ZLIB::ZLIB)
add_test(NAME kad_map COMMAND tst_kad_map)
set_tests_properties(kad_map PROPERTIES TIMEOUT 120)

# [glue-3] upload queue control + bandwidth accounting over loopback (uses the core RateLimiter)
if(TARGET mxcore)
    add_executable(tst_ed2k_glue3 tst_ed2k_glue3.cpp)
    target_link_libraries(tst_ed2k_glue3 PRIVATE mxnet_ed2k mxcore ed2k_test_support Qt6::Test Qt6::Network ZLIB::ZLIB)
    add_test(NAME ed2k_glue3 COMMAND tst_ed2k_glue3)
    set_tests_properties(ed2k_glue3 PROPERTIES TIMEOUT 300)
endif()

# ed2k_probe: console tool exercising the plugin on the live eD2k network (its options are listed at the top of ed2k_probe.cpp)
add_executable(ed2k_probe ed2k_probe.cpp)
target_link_libraries(ed2k_probe PRIVATE mxnet_ed2k ed2k_test_support Qt6::Network)

# [up-1] the upload row counts the bytes of every connection of a client
add_executable(tst_ed2k_upload_rows tst_ed2k_upload_rows.cpp)
target_link_libraries(tst_ed2k_upload_rows PRIVATE mxnet_ed2k ed2k_test_support Qt6::Test Qt6::Network ZLIB::ZLIB)
add_test(NAME ed2k_upload_rows COMMAND tst_ed2k_upload_rows)
set_tests_properties(ed2k_upload_rows PROPERTIES TIMEOUT 300)

# [iss-11] what the shared files look like to an eD2k server: every file offered (LowID conventions),
# again after a reconnect, and on the server with more users when two answer
add_executable(tst_ed2k_publish tst_ed2k_publish.cpp)
target_link_libraries(tst_ed2k_publish PRIVATE mxnet_ed2k ed2k_test_support Qt6::Test Qt6::Network ZLIB::ZLIB)
add_test(NAME ed2k_publish COMMAND tst_ed2k_publish)
set_tests_properties(ed2k_publish PROPERTIES TIMEOUT 900)   # [iss-11] the back-off test waits 3.5 minutes

# [share-ed2k] what a downloader is told about our files (part files, source exchange, hashsets, the buddy's re-ask)
# and what the log keeps of an upload, on the wire with a raw client
add_executable(tst_ed2k_share tst_ed2k_share.cpp)
target_link_libraries(tst_ed2k_share PRIVATE mxnet_ed2k ed2k_test_support Qt6::Test Qt6::Network ZLIB::ZLIB)
add_test(NAME ed2k_share COMMAND tst_ed2k_share)
set_tests_properties(ed2k_share PROPERTIES TIMEOUT 300)

# [maps-1] the map of the Networks page from fake servers: results per server, the files on the server, nothing is sent
add_executable(tst_ed2k_map tst_ed2k_map.cpp)
target_link_libraries(tst_ed2k_map PRIVATE mxnet_ed2k ed2k_test_support Qt6::Test Qt6::Network ZLIB::ZLIB)
add_test(NAME ed2k_map COMMAND tst_ed2k_map)
set_tests_properties(ed2k_map PROPERTIES TIMEOUT 300)

# [iss-11] nothing of eD2k or Kad reaches outside this computer in a test: on Linux the eD2k tests run with
# netguard (LD_PRELOAD), which refuses and reports any connect, datagram or name lookup that is not loopback;
# a test that tried one ends with exit code 97. ed2k_netguard checks the guard itself.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_library(mx_netguard SHARED netguard.c)
    target_link_libraries(mx_netguard PRIVATE ${CMAKE_DL_LIBS})
    add_executable(netguard_selftest netguard_selftest.c)
    target_link_libraries(netguard_selftest PRIVATE ${CMAKE_DL_LIBS} resolv)
    add_test(NAME ed2k_netguard COMMAND netguard_selftest)
    set_tests_properties(ed2k_netguard PROPERTIES ENVIRONMENT
        "LD_PRELOAD=$<TARGET_FILE:mx_netguard>;MX_NETGUARD_LOG=${CMAKE_CURRENT_BINARY_DIR}/netguard-selftest.log")
    foreach(t ed2k_unit kad_unit kad_map ed2k_glue3 ed2k_upload_rows ed2k_publish ed2k_share ed2k_map)
        if(TEST ${t})
            set_property(TEST ${t} APPEND PROPERTY ENVIRONMENT "LD_PRELOAD=$<TARGET_FILE:mx_netguard>" "MX_NETGUARD_FAIL=1")
        endif()
    endforeach()
endif()

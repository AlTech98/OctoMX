# SPDX-License-Identifier: GPL-3.0-or-later
# Download-engine tests (Qt Test) + the mxcli headless tool. Owner: engine task.
# Test data lives under <build>/tests/engine/.../engine-test-data (never /tmp or $HOME).
set(MX_ENGINE_TEST_TMP ${CMAKE_BINARY_DIR}/tmp)
file(MAKE_DIRECTORY ${MX_ENGINE_TEST_TMP})
# [engine-4] a real core in a test must never write into the real $HOME (default incoming dir =
# <Downloads>/OctoMX): every test runs with HOME / XDG dirs inside the build tree; [ui-j] MX_OS_ROOT
# there too: it marks a test run for mx/trash.h ([del-611] whose test hook can stand for a file in use)
set(MX_TEST_HOME ${CMAKE_BINARY_DIR}/test-home)
file(MAKE_DIRECTORY ${MX_TEST_HOME})

function(mx_engine_test name)
    add_executable(${name} ${name}.cpp engine_fakes.h engine_env.h ${CMAKE_SOURCE_DIR}/tests/core/fake_plugin.h ${ARGN})
    target_link_libraries(${name} PRIVATE mxcore Qt6::Test)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/tests/core)
    string(REPLACE "tst_" "engine_" test_name ${name})
    add_test(NAME ${test_name} COMMAND ${name} ${MX_ENGINE_TEST_FUNCTIONS})   # empty: all of them
    set_tests_properties(${test_name} PROPERTIES
        ENVIRONMENT "MX_PORT_MAPPING=0;TMPDIR=${MX_ENGINE_TEST_TMP};QT_QPA_PLATFORM=offscreen;HOME=${MX_TEST_HOME};XDG_DOWNLOAD_DIR=${MX_TEST_HOME}/Downloads;XDG_CONFIG_HOME=${MX_TEST_HOME}/.config;XDG_DATA_HOME=${MX_TEST_HOME}/.local/share;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root"
        TIMEOUT 600)
endfunction()

mx_engine_test(tst_engine)
if(WIN32)
    mx_engine_test(proven_remove_win_check)   # [after2] the delete of a proven leftover through one handle (Windows)
endif()
mx_engine_test(tst_engine_torrent)
mx_engine_test(tst_engine_sources)   # [engine-4] source rows, discovery, per-download AFS/AEQ
mx_engine_test(tst_engine_order)     # [dl-1] sequential / first and last pieces first, preview
mx_engine_test(tst_engine_userstate) # [iss-3] a state chosen in the menu is reported at once, per network
mx_engine_test(tst_engine_merge)     # [merge-1] copies matched by name and size: judge, confirm, drop, waste cap
mx_engine_test(tst_engine_map)       # [ui-i] the map of the file for the Transfers bar
mx_engine_test(tst_engine_join)      # [eng-1] torrents that hold the same file: ranking, no file list, restart, row
mx_engine_test(tst_engine_folder)    # [ui-l] a folder for one download; what was uploaded of a file, counted once
mx_engine_test(tst_engine_load)      # [load-604] the tick's cost with 10,000 library seeds and 300 rows (MX_LOAD_MEASURE=1)
mx_engine_test(tst_engine_remove)    # [ui-j] removing a download: keep the file (and resume it) or delete it
mx_engine_test(tst_engine_remove_finishing)   # [api-2] removing a download in its final check or its move
mx_engine_test(tst_engine_dropask)   # [drop-612] the engine's asks to drop unwanted files (fake backend)
# [api-2] the same with the move to the incoming folder as a copy (another volume, MX_TEST_COPY_MOVE)
add_test(NAME engine_engine_remove_finishing_copy COMMAND tst_engine_remove_finishing)
set_tests_properties(engine_engine_remove_finishing_copy PROPERTIES
    ENVIRONMENT "MX_TEST_COPY_MOVE=1;MX_PORT_MAPPING=0;TMPDIR=${MX_ENGINE_TEST_TMP};QT_QPA_PLATFORM=offscreen;HOME=${MX_TEST_HOME};XDG_DOWNLOAD_DIR=${MX_TEST_HOME}/Downloads;XDG_CONFIG_HOME=${MX_TEST_HOME}/.config;XDG_DATA_HOME=${MX_TEST_HOME}/.local/share;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root"
    TIMEOUT 600)
# [own-612] a promotion's move as a copy: one that fails leaves nothing at the torrent's place and the part file as it was
add_test(NAME engine_engine_remove_promote_copy COMMAND tst_engine_remove promotionCopyCut)
set_tests_properties(engine_engine_remove_promote_copy PROPERTIES
    ENVIRONMENT "MX_TEST_COPY_MOVE=1;MX_PORT_MAPPING=0;TMPDIR=${MX_ENGINE_TEST_TMP};QT_QPA_PLATFORM=offscreen;HOME=${MX_TEST_HOME};XDG_DOWNLOAD_DIR=${MX_TEST_HOME}/Downloads;XDG_CONFIG_HOME=${MX_TEST_HOME}/.config;XDG_DATA_HOME=${MX_TEST_HOME}/.local/share;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root"
    TIMEOUT 600)
# [own2-612] the user's file comes to the place of another file of the torrent while the promotion copies (slow writes)
add_test(NAME engine_engine_remove_promote_copy_slow COMMAND tst_engine_remove promotedUsersFileDuringCopy)
set_tests_properties(engine_engine_remove_promote_copy_slow PROPERTIES
    ENVIRONMENT "MX_TEST_COPY_MOVE=1;MX_TEST_SLOW_WRITE_MS=200;MX_PORT_MAPPING=0;TMPDIR=${MX_ENGINE_TEST_TMP};QT_QPA_PLATFORM=offscreen;HOME=${MX_TEST_HOME};XDG_DOWNLOAD_DIR=${MX_TEST_HOME}/Downloads;XDG_CONFIG_HOME=${MX_TEST_HOME}/.config;XDG_DATA_HOME=${MX_TEST_HOME}/.local/share;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root"
    TIMEOUT 600)
mx_engine_test(tst_engine_netcol)    # [iss-10] issue #41: the Network column of every kind of download row
mx_engine_test(tst_engine_serve)     # [up-1] serving files still downloading, hash-set rules, close reasons
mx_engine_test(tst_set1_engine)      # [set-1] the File Transfers settings, each with its effect
set_tests_properties(engine_set1_engine PROPERTIES TIMEOUT 1800)   # [i2p-2] at least 3 times what it needs on a slow machine (measured here under a full ctest: 106 s)
mx_engine_test(tst_engine_seedlinks)  # [iss-9] a library seeded as torrents is linked with one lookup per file
mx_engine_test(tst_engine_verify)    # [ver-1] Verify File (damaged blocks only) and Restart Download
mx_engine_test(tst_engine_aich)      # [aich-616] AICH recovery of a failed eD2k part: only the bad blocks again
set_tests_properties(engine_engine_aich PROPERTIES TIMEOUT 1500)   # [aich-616] r4 about 210 s here; the MX_AICH_RED=1 run waits out its rows (500 s and more)
mx_engine_test(tst_engine_i2p)       # [i2p-1] a torrent "only over I2P": no other network hears of it
# [ver-1] a damaged finished file is not offered while it is repaired: the Library and a second
# OctoMX network node (two overlay nodes on 127.0.0.1, no discovery)
if(TARGET mxnet_overlay)
    mx_engine_test(tst_engine_verify_net ${CMAKE_SOURCE_DIR}/tests/overlay/ovl_test_support.h)
    target_link_libraries(tst_engine_verify_net PRIVATE mxnet_overlay Qt6::Network)
    target_include_directories(tst_engine_verify_net PRIVATE ${CMAKE_SOURCE_DIR}/tests/overlay ${CMAKE_SOURCE_DIR}/src/net/overlay)
    set(MX_VER_NET_TMP ${MX_ENGINE_TEST_TMP}/ver-net)
    file(MAKE_DIRECTORY ${MX_VER_NET_TMP})
    if(WIN32 AND CMAKE_HOST_UNIX)
        set(MX_VER_NET_TMP "Z:${MX_VER_NET_TMP}")   # cross build, run under wine
    endif()
    target_compile_definitions(tst_engine_verify_net PRIVATE MX_TEST_TMP="${MX_VER_NET_TMP}")
    set_property(TEST engine_engine_verify_net APPEND PROPERTY ENVIRONMENT "MX_OVERLAY_DISCOVERY=0")
endif()
mx_engine_test(tst_engine_safe)      # [safe-1] synced records, interrupted moves, the unclean-stop mark, the database copy
if(TARGET mxnet_bt)
    mx_engine_test(tst_engine_bt)
    target_link_libraries(tst_engine_bt PRIVATE mxnet_bt)
    set_tests_properties(engine_engine_bt PROPERTIES TIMEOUT 1800)   # [i2p-2] at least 3 times what it needs on a slow machine (measured here under a full ctest: 102 s)
    mx_engine_test(tst_engine_hashonce bt_node.h)   # [hash-1] a hashed file gets a torrent: not hashed again
    target_link_libraries(tst_engine_hashonce PRIVATE mxnet_bt)
    mx_engine_test(tst_engine_seedpause bt_node.h)   # [iss-5] Pause of a finished torrent (#31), Verify File of finished torrents (#29)
    find_package(LibtorrentRasterbar 2.1 CONFIG REQUIRED)   # the test makes its .torrent files (with a tracker)
    target_link_libraries(tst_engine_seedpause PRIVATE mxnet_bt Qt6::Network LibtorrentRasterbar::torrent-rasterbar)
    # [i2p-2] one run takes 600 to 700 s with 3 copies on 4 busy cores ([flaky-1]): its own limits, added to the
    # environment the root CMakeLists sets for every test (MX_LOOPBACK_ONLY)
    set_tests_properties(engine_engine_seedpause PROPERTIES TIMEOUT 1200)
    set_property(TEST engine_engine_seedpause APPEND PROPERTY ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=900000")
    # [iss-47] round 3: a torrent of the library named by the OctoMX network, downloaded over BitTorrent (a DHT of its own
    # in a network namespace of its own: tests/bt/fake_dht.h)
    if(TARGET mxnet_overlay)
        mx_engine_test(tst_engine_btlink bt_node.h ${CMAKE_SOURCE_DIR}/tests/bt/fake_dht.h ${CMAKE_SOURCE_DIR}/tests/overlay/ovl_test_support.h)
        target_link_libraries(tst_engine_btlink PRIVATE mxnet_bt mxnet_overlay Qt6::Network LibtorrentRasterbar::torrent-rasterbar)
        target_include_directories(tst_engine_btlink PRIVATE ${CMAKE_SOURCE_DIR}/tests/bt ${CMAKE_SOURCE_DIR}/tests/overlay ${CMAKE_SOURCE_DIR}/src/net/overlay)
        set(MX_BTLINK_TMP ${MX_ENGINE_TEST_TMP}/btlink)
        file(MAKE_DIRECTORY ${MX_BTLINK_TMP})
        target_compile_definitions(tst_engine_btlink PRIVATE MX_TEST_TMP="${MX_BTLINK_TMP}")
        set_property(TEST engine_engine_btlink APPEND PROPERTY ENVIRONMENT "MX_OVERLAY_DISCOVERY=0")
        set_tests_properties(engine_engine_btlink PROPERTIES TIMEOUT 900)
    endif()
    mx_engine_test(tst_engine_rename bt_node.h)   # [iss-12] Rename... of downloads (#43), with the real BitTorrent plugin
    target_link_libraries(tst_engine_rename PRIVATE mxnet_bt LibtorrentRasterbar::torrent-rasterbar)
    mx_engine_test(tst_engine_rename_review bt_node.h)   # [iss-12] the scenarios of the review of Rename...
    target_link_libraries(tst_engine_rename_review PRIVATE mxnet_bt LibtorrentRasterbar::torrent-rasterbar)
    # [eng-1] a row seeds 400 files and syncs each of them when it completes: on a busy disk a row took longer
    # than Qt's 300 s for a function (SIGABRT with no message of where it waited); the waits say where they stop
    set_tests_properties(engine_engine_rename_review PROPERTIES TIMEOUT 1800)
    set_property(TEST engine_engine_rename_review APPEND PROPERTY ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=900000")
    mx_engine_test(tst_engine_rename_review2 bt_node.h)   # [iss-12] the scenarios of the second review
    target_link_libraries(tst_engine_rename_review2 PRIVATE mxnet_bt LibtorrentRasterbar::torrent-rasterbar)
    set_tests_properties(engine_engine_rename_review2 PROPERTIES TIMEOUT 1800)   # seeds of 2000 files
    set_property(TEST engine_engine_rename_review2 APPEND PROPERTY ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=900000")   # [eng-1] as above
    mx_engine_test(tst_engine_names bt_node.h)   # [iss-12] the names of a torrent's files, decided before it writes
    target_link_libraries(tst_engine_names PRIVATE mxnet_bt LibtorrentRasterbar::torrent-rasterbar)
    set_tests_properties(engine_engine_names PROPERTIES TIMEOUT 1500)
    # two entries, each with rows of minutes (together they came near the limit on a loaded machine): the functions named
    # here in engine_engine_widen_files, every other one, also a new one, in engine_engine_widen
    set(_widen_files untickedFragmentsNotShared untickedFragmentsGo moreFilesAfterCompletion leftoversByContent beganFilesGo
        runningDrop runningDropOtherNets)
    file(READ tst_engine_widen.cpp _widen_src)
    string(REGEX REPLACE ".*private slots:(.*)\n};.*" "\\1" _widen_src "${_widen_src}")
    string(REGEX MATCHALL "void [A-Za-z0-9]+\\(\\);" _widen_all "${_widen_src}")
    list(TRANSFORM _widen_all REPLACE "void ([A-Za-z0-9]+).*" "\\1")
    foreach(f IN LISTS _widen_files)
        if(NOT f IN_LIST _widen_all)
            message(FATAL_ERROR "tst_engine_widen has no function ${f} (tests/engine/CMakeLists.txt, _widen_files)")
        endif()
    endforeach()
    set(MX_ENGINE_TEST_FUNCTIONS ${_widen_all})
    list(REMOVE_ITEM MX_ENGINE_TEST_FUNCTIONS ${_widen_files} initTestCase cleanupTestCase init cleanup)
    mx_engine_test(tst_engine_widen bt_node.h)   # [bundle-1] a request for more of a torrent widens its download
    target_link_libraries(tst_engine_widen PRIVATE mxnet_bt Qt6::Network LibtorrentRasterbar::torrent-rasterbar)   # [frag-611] Network: a tracker
    unset(MX_ENGINE_TEST_FUNCTIONS)
    get_test_property(engine_engine_widen ENVIRONMENT _widen_env)
    add_test(NAME engine_engine_widen_files COMMAND tst_engine_widen ${_widen_files})
    set_tests_properties(engine_engine_widen_files PROPERTIES ENVIRONMENT "${_widen_env}" TIMEOUT 3600)
    set_tests_properties(engine_engine_widen PROPERTIES TIMEOUT 2400)
    # [del-1] deleting a young torrent of many files: nothing left, the window not held
    mx_engine_test(tst_engine_delete bt_node.h)
    target_link_libraries(tst_engine_delete PRIVATE mxnet_bt LibtorrentRasterbar::torrent-rasterbar)
    set_tests_properties(engine_engine_delete PROPERTIES TIMEOUT 1200)
    # [del-611] a delete whose file is in use: tried again, the rest goes, never offered while it waits, the next start
    mx_engine_test(tst_engine_delete_wait bt_node.h)
    target_link_libraries(tst_engine_delete_wait PRIVATE mxnet_bt LibtorrentRasterbar::torrent-rasterbar)
    set_tests_properties(engine_engine_delete_wait PROPERTIES TIMEOUT 1200)
    # [seed-611] a finished torrent goes on without its row: the owner's case, re-adding, lost notes, auto-clear
    mx_engine_test(tst_engine_rowless bt_node.h)
    target_link_libraries(tst_engine_rowless PRIVATE mxnet_bt LibtorrentRasterbar::torrent-rasterbar)
    set_tests_properties(engine_engine_rowless PROPERTIES TIMEOUT 1800)
    # [mine-614] a torrent added again while it seeds without its row: what it seeds and shares meanwhile
    # [tests-614] three entries of a few minutes each (one of 15 minutes made a part of the macOS run late and came near its
    # limit under load): the functions named here in engine_engine_again_rule and engine_engine_again_unshare, every other
    # one, also a new one, in engine_engine_again. Each about 3 minutes here (ctest -j3 of the three: 128, 178, 198 s with
    # rev2PauseThenShare, 39 s, in _rule then), its limit 600 s
    set(_again_rule unshareRule rev2RuleDuring)
    set(_again_unshare rev2UnshareRule unshareRestart)
    file(READ tst_engine_again.cpp _again_src)
    string(REGEX MATCHALL "\n    void [A-Za-z0-9]+\\(\\)\n" _again_all "${_again_src}")
    list(TRANSFORM _again_all REPLACE "\n    void ([A-Za-z0-9]+).*" "\\1")
    foreach(f IN LISTS _again_rule _again_unshare)
        if(NOT f IN_LIST _again_all)
            message(FATAL_ERROR "tst_engine_again has no function ${f} (tests/engine/CMakeLists.txt, _again_rule / _again_unshare)")
        endif()
    endforeach()
    set(MX_ENGINE_TEST_FUNCTIONS ${_again_all})
    list(REMOVE_ITEM MX_ENGINE_TEST_FUNCTIONS ${_again_rule} ${_again_unshare} initTestCase cleanupTestCase init cleanup)
    mx_engine_test(tst_engine_again bt_node.h)
    unset(MX_ENGINE_TEST_FUNCTIONS)
    target_link_libraries(tst_engine_again PRIVATE mxnet_bt LibtorrentRasterbar::torrent-rasterbar)
    get_test_property(engine_engine_again ENVIRONMENT _again_env)
    add_test(NAME engine_engine_again_rule COMMAND tst_engine_again ${_again_rule})
    add_test(NAME engine_engine_again_unshare COMMAND tst_engine_again ${_again_unshare})
    set_tests_properties(engine_engine_again_rule engine_engine_again_unshare PROPERTIES ENVIRONMENT "${_again_env}")
    set_tests_properties(engine_engine_again engine_engine_again_rule engine_engine_again_unshare PROPERTIES TIMEOUT 600)
    mx_engine_test(tst_engine_askfiles bt_node.h)   # [ask-files] a torrent of several files waits for the choice of its files
    target_link_libraries(tst_engine_askfiles PRIVATE mxnet_bt LibtorrentRasterbar::torrent-rasterbar)
    set_tests_properties(engine_engine_askfiles PROPERTIES TIMEOUT 1800)
    mx_engine_test(tst_engine_exist bt_node.h exist_rig.h)   # [ask-612] a new torrent meets files of the same names in its folder
    target_link_libraries(tst_engine_exist PRIVATE mxnet_bt LibtorrentRasterbar::torrent-rasterbar)
    set_tests_properties(engine_engine_exist PROPERTIES TIMEOUT 1800)
    mx_engine_test(tst_engine_exist2 bt_node.h exist_rig.h)   # [ask-612] the second review: stops, fetched .torrents, own files
    target_link_libraries(tst_engine_exist2 PRIVATE mxnet_bt LibtorrentRasterbar::torrent-rasterbar Qt6::Network)
    set_tests_properties(engine_engine_exist2 PROPERTIES TIMEOUT 2400)
    mx_engine_test(tst_engine_partfile bt_node.h)   # [part-612] a row of 6.11 in the error "file too short" after the update
    target_link_libraries(tst_engine_partfile PRIVATE mxnet_bt LibtorrentRasterbar::torrent-rasterbar)
    if(TARGET mxui)   # [win-604] a torrent of folders: '/' paths in the rows, Select Files, the records, the problem report
        mx_engine_test(tst_engine_winpaths bt_node.h)
        target_link_libraries(tst_engine_winpaths PRIVATE mxnet_bt mxui Qt6::Widgets Qt6::Sql LibtorrentRasterbar::torrent-rasterbar)
        target_include_directories(tst_engine_winpaths PRIVATE ${CMAKE_SOURCE_DIR}/src)
        set_tests_properties(engine_engine_winpaths PROPERTIES TIMEOUT 600)
    endif()
    # [eng-1] twoMagnetsSameName runs 20 times: past Qt's 300 s for a function at run 16 while other builds ran
    set_property(TEST engine_engine_names APPEND PROPERTY ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=900000")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # the fallbacks of the no-replace rename, cut by a kill: fallback_shim in the children
        add_library(mx_fallback_shim SHARED fallback_shim.c)
        target_link_libraries(mx_fallback_shim PRIVATE ${CMAKE_DL_LIBS})
        add_dependencies(tst_engine_rename_review2 mx_fallback_shim)
        set_property(TEST engine_engine_rename_review2 APPEND PROPERTY ENVIRONMENT "MX_TEST_FALLBACK_SHIM=$<TARGET_FILE:mx_fallback_shim>")
        # the target appears between the check and the rename: race_shim plants it inside rename() / renameat2()
        add_library(mx_race_shim SHARED race_shim.c)
        target_link_libraries(mx_race_shim PRIVATE ${CMAKE_DL_LIBS})
        # [net-611] a move to another drive cut by a stop (taken over from the second review of 6.11): cutmove_shim
        # makes rename() into the other drive fail with EXDEV, so libtorrent copies, and stops the child in the copy
        mx_engine_test(tst_engine_cutmove bt_node.h)
        target_link_libraries(tst_engine_cutmove PRIVATE mxnet_bt LibtorrentRasterbar::torrent-rasterbar)
        add_library(mx_cutmove_shim SHARED cutmove_shim.c)
        target_link_libraries(mx_cutmove_shim PRIVATE ${CMAKE_DL_LIBS})
        add_dependencies(tst_engine_cutmove mx_cutmove_shim)
        set_tests_properties(engine_engine_cutmove PROPERTIES TIMEOUT 3600)
        set_property(TEST engine_engine_cutmove APPEND PROPERTY ENVIRONMENT "MX_TEST_MOVE_SHIM=$<TARGET_FILE:mx_cutmove_shim>;QTEST_FUNCTION_TIMEOUT=1200000")
        add_test(NAME engine_engine_rename_race COMMAND tst_engine_rename_review raceFinishedFile raceTorrentFile)
        set_tests_properties(engine_engine_rename_race PROPERTIES
            ENVIRONMENT "MX_PORT_MAPPING=0;TMPDIR=${MX_ENGINE_TEST_TMP};QT_QPA_PLATFORM=offscreen;HOME=${MX_TEST_HOME};XDG_DOWNLOAD_DIR=${MX_TEST_HOME}/Downloads;XDG_CONFIG_HOME=${MX_TEST_HOME}/.config;XDG_DATA_HOME=${MX_TEST_HOME}/.local/share;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root;LD_PRELOAD=$<TARGET_FILE:mx_race_shim>"
            TIMEOUT 600)
    endif()
    # [safe-1] closing, kills and power cuts on every store: crash_child is the program that is
    # stopped; one ctest per way of stopping and store (each fits the 900 s timeout)
    add_executable(crash_child crash_child.cpp engine_fakes.h bt_node.h ${CMAKE_SOURCE_DIR}/tests/core/fake_plugin.h)
    target_link_libraries(crash_child PRIVATE mxcore mxnet_bt Qt6::Test)
    target_include_directories(crash_child PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/tests/core)
    add_executable(tst_engine_crash tst_engine_crash.cpp engine_fakes.h engine_env.h bt_node.h ${CMAKE_SOURCE_DIR}/tests/core/fake_plugin.h)
    target_link_libraries(tst_engine_crash PRIVATE mxcore mxnet_bt Qt6::Test)
    target_include_directories(tst_engine_crash PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/tests/core)
    add_dependencies(tst_engine_crash crash_child)
    set(_crash_tests movekill throughput)
    foreach(m quit slowquit closenow term kill cut lie)
        foreach(st ed2k tth whole torrent merged)
            list(APPEND _crash_tests "${m}:${st}")
        endforeach()
    endforeach()
    foreach(t ${_crash_tests})
        string(REPLACE ":" "_" tn "engine_crash_${t}")
        add_test(NAME ${tn} COMMAND tst_engine_crash ${t})
        set_tests_properties(${tn} PROPERTIES
            ENVIRONMENT "MX_PORT_MAPPING=0;TMPDIR=${MX_ENGINE_TEST_TMP};QT_QPA_PLATFORM=offscreen;HOME=${MX_TEST_HOME};XDG_DOWNLOAD_DIR=${MX_TEST_HOME}/Downloads;XDG_CONFIG_HOME=${MX_TEST_HOME}/.config;XDG_DATA_HOME=${MX_TEST_HOME}/.local/share;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root"
            TIMEOUT 900)
    endforeach()
endif()

# ---- mxcli: the real core + every plugin that exists in this build tree, no GUI
# [eng-1] join_probe: live check that BitTorrent joins a merged eD2k / Kad / Gnutella download
add_executable(mxcli mxcli.cpp)
add_executable(join_probe join_probe.cpp)
foreach(tool mxcli join_probe)
    target_link_libraries(${tool} PRIVATE mxcore Qt6::Network)
    foreach(p bt ed2k web http gnutella overlay soulseek)
        if(TARGET mxnet_${p})
            target_link_libraries(${tool} PRIVATE mxnet_${p})
            string(TOUPPER ${p} P)
            target_compile_definitions(${tool} PRIVATE MX_HAVE_${P}=1)
        endif()
    endforeach()
endforeach()

# [iss-10] what mxcli prints holds no log mark
add_test(NAME engine_mxcli_no_marks COMMAND ${CMAKE_COMMAND} -DMXCLI=$<TARGET_FILE:mxcli> -DDIR=${CMAKE_BINARY_DIR}/tmp/mxcli-marks
         -P ${CMAKE_CURRENT_SOURCE_DIR}/mxcli_marks.cmake)
set_tests_properties(engine_mxcli_no_marks PROPERTIES TIMEOUT 120
    ENVIRONMENT "MX_PORT_MAPPING=0;MX_OVERLAY_DISCOVERY=0;LC_ALL=C.UTF-8;HOME=${MX_TEST_HOME};XDG_DOWNLOAD_DIR=${MX_TEST_HOME}/Downloads;XDG_CONFIG_HOME=${MX_TEST_HOME}/.config;XDG_DATA_HOME=${MX_TEST_HOME}/.local/share;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root")

# [eng-1] join_shots: pictures of the BitTorrent line of the Transfers row, fake swarm (not a ctest)
if(TARGET mxui)
    find_package(Qt6 REQUIRED COMPONENTS Widgets)
    add_executable(join_shots join_shots.cpp engine_fakes.h engine_env.h ${CMAKE_SOURCE_DIR}/tests/core/fake_plugin.h)
    target_link_libraries(join_shots PRIVATE mxcore mxui Qt6::Test Qt6::Widgets)
    target_include_directories(join_shots PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/tests/core ${CMAKE_SOURCE_DIR}/src)
endif()

# [bw-2] bw_slice_probe: the shared speed limit per 50 ms, measured outside the program (not a ctest)
if(TARGET mxnet_bt AND TARGET mxnet_ed2k AND TARGET mxnet_http AND TARGET ed2k_test_support)
    add_executable(bw_slice_probe bw_slice_probe.cpp)
    target_link_libraries(bw_slice_probe PRIVATE mxcore mxnet_bt mxnet_ed2k mxnet_http ed2k_test_support Qt6::Network Qt6::Test)
    target_include_directories(bw_slice_probe PRIVATE ${CMAKE_SOURCE_DIR}/src)
endif()

# SPDX-License-Identifier: GPL-3.0-or-later
# Core unit tests (Qt Test, no GUI). Owner: core task.
# Temp files go to <build>/tmp (never /tmp or $HOME).
set(MX_CORE_TEST_TMP ${CMAKE_BINARY_DIR}/tmp)
file(MAKE_DIRECTORY ${MX_CORE_TEST_TMP})
# [engine-4] a real core in a test must never write into the real $HOME (default incoming dir =
# <Downloads>/OctoMX): every test runs with HOME / XDG dirs inside the build tree
set(MX_TEST_HOME ${CMAKE_BINARY_DIR}/test-home)
file(MAKE_DIRECTORY ${MX_TEST_HOME})

function(mx_core_test name)
    if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${name}.cpp)
        return()
    endif()
    add_executable(${name} ${name}.cpp fake_plugin.h)
    target_link_libraries(${name} PRIVATE mxcore Qt6::Test)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    string(REPLACE "tst_" "core_" test_name ${name})
    add_test(NAME ${test_name} COMMAND ${name})
    set_tests_properties(${test_name} PROPERTIES
        ENVIRONMENT "MX_PORT_MAPPING=0;TMPDIR=${MX_CORE_TEST_TMP};QT_QPA_PLATFORM=offscreen;HOME=${MX_TEST_HOME};XDG_DOWNLOAD_DIR=${MX_TEST_HOME}/Downloads;XDG_CONFIG_HOME=${MX_TEST_HOME}/.config;XDG_DATA_HOME=${MX_TEST_HOME}/.local/share"
        TIMEOUT 120)
endfunction()

mx_core_test(tst_settings)
mx_core_test(tst_file_fate)       # [seed-611] deleted, changed, or only away
mx_core_test(tst_safe_tree)       # [del-611] the safe walk: no link, junction, mount or other drive entered
mx_core_test(tst_profile_clock)   # [audit-611] the clock of a profile: only forward, at most 7 days a start
mx_core_test(tst_database)
mx_core_test(tst_map_hub)          # [maps-1] the networks' maps: read while watched, the last hour of counters
mx_core_test(tst_library)
if(TEST core_library)
    # [mine-614i] the rows of files a download lets go of wait for scans, slowed readings and thousands of files: 318 s
    # on Linux, 435 s under wine, about 600 s on an Intel macOS runner
    set_tests_properties(core_library PROPERTIES TIMEOUT 1500)
endif()
if(TARGET tst_library)
    # [mine-614j] the quit while a look of a file a download let go of hangs or answers (rev2QuitLook): one process per
    # case, the process ends right after it (the look's thread runs into the exit). Not part of core_library
    foreach(tag hangs answers0 answers1 answers2 answers3 answers5 answers8 answers12 answers20 answers40)
        add_test(NAME core_library_quit_${tag} COMMAND tst_library rev2QuitLook:${tag})
        set_tests_properties(core_library_quit_${tag} PROPERTIES
            ENVIRONMENT "REV2_QUIT=1;MX_PORT_MAPPING=0;TMPDIR=${MX_CORE_TEST_TMP};QT_QPA_PLATFORM=offscreen;HOME=${MX_TEST_HOME};XDG_DOWNLOAD_DIR=${MX_TEST_HOME}/Downloads;XDG_CONFIG_HOME=${MX_TEST_HOME}/.config;XDG_DATA_HOME=${MX_TEST_HOME}/.local/share"
            TIMEOUT 60)
    endforeach()
endif()
mx_core_test(tst_folder_nets)    # [net-611] networks switched off for a folder: the rule, the views, when a choice goes
mx_core_test(tst_profile_sweep)   # [audit-611] what no longer means anything goes; a profile of 6.10 cleaned
if(TEST core_profile_sweep)
    set_tests_properties(core_profile_sweep PROPERTIES TIMEOUT 600)
endif()
mx_core_test(tst_hashing)          # [hash-1] background hashing: pause, limit, giving way, never twice
mx_core_test(tst_disk_load)        # [hash-612] hashing that adapts by itself: one controller per disk, fake disk and clock
mx_core_test(tst_search)
mx_core_test(tst_parent_files_core)   # [parent-files] the file list of any torrent
mx_core_test(tst_search_scale)   # [search-1] the merger with many results: the same rows as before, a cost per hit
mx_core_test(tst_network)
mx_core_test(tst_ratelimiter)
if(TEST core_ratelimiter)
    set_tests_properties(core_ratelimiter PROPERTIES TIMEOUT 1200)   # [i2p-2] at least 3 times what it needs on a slow machine (measured here under a full ctest: 79 s)
endif()
mx_core_test(tst_chat)
mx_core_test(tst_realcore)
mx_core_test(tst_memory_watch)  # [iss-11] the memory line, the state file, "Last stop" in the problem report
mx_core_test(tst_disk_writer)   # [freeze-611] the settings and the state record saved without the main thread waiting
mx_core_test(tst_legacy_names)   # [ren-1] legacy profiles, database, download folder, settings
mx_core_test(tst_upload_rows)    # [up-1] how an upload row ends: Complete only for the whole file
mx_core_test(tst_publish_view)   # [pubview] where each shared file is really published
if(TARGET tst_publish_view)
    set_tests_properties(core_publish_view PROPERTIES TIMEOUT 900)   # 34 s of processor time; over 120 s on a slow Intel Mac
endif()
mx_core_test(tst_set1_core)     # [set-1] the settings the core reads, each with its effect
if(TARGET tst_set1_core)
    target_link_libraries(tst_set1_core PRIVATE Qt6::Network)
    set_tests_properties(core_set1_core PROPERTIES TIMEOUT 900)   # [i2p-2] at least 3 times what it needs on a slow machine (measured here under a full ctest: 44 s)
endif()
# glue-2: schema batch + added service API + search hygiene
mx_core_test(tst_glue2)
if(TARGET tst_glue2)
    target_link_libraries(tst_glue2 PRIVATE Qt6::Network)
    # the "every literal settings key is in the schema" check scans the source tree
    target_compile_definitions(tst_glue2 PRIVATE MX_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    if(TARGET mxmock)
        target_link_libraries(tst_glue2 PRIVATE mxmock)
        target_compile_definitions(tst_glue2 PRIVATE MX_HAVE_MOCK)
    endif()
endif()
# glue-3: bandwidth accounting, library type filter / exclusion, chat networks, whois ids, queued uploads
mx_core_test(tst_glue3)
# diag-1: Connection Test (rules, masking, report text, port mapper against a fake router, manager)
mx_core_test(tst_diag)
mx_core_test(tst_mac_core)   # [mac-1] macOS firewall answers, default route, NFD names
if(TARGET tst_diag)
    target_link_libraries(tst_diag PRIVATE Qt6::Network)
endif()
# glue-3: live bandwidth probe (real core + every plugin of this build; not a ctest)
add_executable(bw_probe bw_probe.cpp)
target_link_libraries(bw_probe PRIVATE mxcore Qt6::Network)
foreach(p bt ed2k web http gnutella overlay)
    if(TARGET mxnet_${p})
        target_link_libraries(bw_probe PRIVATE mxnet_${p})
        string(TOUPPER ${p} P)
        target_compile_definitions(bw_probe PRIVATE MX_HAVE_${P}=1)
    endif()
endforeach()
# [bw-1] live speed-limit probe: limits versus measured, program and OS counters (not a ctest)
add_executable(bw_limit_probe bw_limit_probe.cpp)
target_link_libraries(bw_limit_probe PRIVATE mxcore Qt6::Network)
foreach(p bt ed2k web http gnutella overlay)
    if(TARGET mxnet_${p})
        target_link_libraries(bw_limit_probe PRIVATE mxnet_${p})
        string(TOUPPER ${p} P)
        target_compile_definitions(bw_limit_probe PRIVATE MX_HAVE_${P}=1)
    endif()
endforeach()

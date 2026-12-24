# SPDX-License-Identifier: GPL-3.0-or-later
# UI tests (Qt Test, offscreen). Owner: ui-a.
find_package(Qt6 REQUIRED COMPONENTS Test Widgets)

# [ui-j] MX_OS_ROOT: OS integration and the trash go to a folder of the build tree, never the real ones
function(mx_ui_test name)
    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE mxui mxmock mxapi Qt6::Test Qt6::Widgets)
    add_test(NAME ui_${name} COMMAND ${name})
    set_tests_properties(ui_${name} PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;LC_ALL=C.UTF-8;MX_DEMO_FROZEN=1;MX_PORT_MAPPING=0;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root"
        TIMEOUT 300)   # [i2p-2] 120 s was reached on a slow Mac Intel runner by tests that need 55 s on a normal one
endfunction()

mx_ui_test(tst_format)
mx_ui_test(tst_search_model)
mx_ui_test(tst_transfer_model)
mx_ui_test(tst_piece_bar)   # [ui-i] the download bar as a map of the file
# [small-612] a screen that holds the test's window at every scale (1500 x 420 px at 300 %): Qt's offscreen screen
# is 800 x 600, and the scales from 200 % were skipped. The file is named from the test's folder: a drive letter's
# colon would end the platform's arguments on Windows
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/piece_bar_screen.json
     "{\"synchronousWindowSystemEvents\": false, \"windowFrameMargins\": false, \"screens\": [{\"name\": \"large\", \"x\": 0, \"y\": 0, \"width\": 2000, \"height\": 1200, \"logicalDpi\": 96, \"logicalBaseDpi\": 96, \"dpr\": 1}]}\n")
set_tests_properties(ui_tst_piece_bar PROPERTIES
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen:configfile=piece_bar_screen.json;LC_ALL=C.UTF-8;MX_DEMO_FROZEN=1;MX_PORT_MAPPING=0;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root")
mx_ui_test(tst_colors)
mx_ui_test(tst_smoke)
mx_ui_test(tst_perf)
mx_ui_test(tst_mac)   # [mac-1] bundle paths, macOS package names, LaunchAgent, Launch Services seam, open events
mx_ui_test(tst_mac_release)   # [mac-1] a release with three archives: asset choice per platform, --verify-update
if(TARGET octomx)
    target_compile_definitions(tst_mac_release PRIVATE MX_OCTOMX_EXE="$<TARGET_FILE:octomx>")
    add_dependencies(tst_mac_release octomx)
endif()

# [ver-1] the scripts' version names (tools/release/mxversion.py) follow the rule CMakeLists.txt computes
# MX_VERSION_SHOWN with (tst_update checks displayVersion() of the program against it)
if(NOT CMAKE_CROSSCOMPILING)
    find_program(MX_PYTHON3 python3)
    if(MX_PYTHON3)
        add_test(NAME mxversion_matches_cmake
                 COMMAND ${MX_PYTHON3} -I ${CMAKE_SOURCE_DIR}/tools/release/mxversion.py check ${PROJECT_VERSION} ${MX_VERSION_SHOWN})
        # [small-1] the site check's version rule: only "OctoMX <older> and newer" may differ from the release
        add_test(NAME site_check_versions COMMAND ${MX_PYTHON3} -I ${CMAKE_SOURCE_DIR}/tools/site/check.py --self-test)
        set_tests_properties(site_check_versions PROPERTIES ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
    endif()
endif()
# [pkg-1c] a copy installed by a system package: its texts translated, the package file's values (manager, upgrade)
# shown as written and never interpreted (file accesses counted at Qt's file engine, as tst_iss13 does)
mx_ui_test(tst_pkg_texts)
if(TARGET tst_pkg_texts)
    set(QT_NO_PRIVATE_MODULE_WARNING ON)   # a test of the file engine, not product code
    find_package(Qt6 REQUIRED COMPONENTS CorePrivate)
    target_link_libraries(tst_pkg_texts PRIVATE Qt6::CorePrivate)
endif()

# [ui-c] Settings dialog, wizard, tray/close, OS integration, restart tests
include(${CMAKE_CURRENT_SOURCE_DIR}/ui_c_tests.cmake OPTIONAL)

# [ui-b] Shared Files / Chat / Bandwidth pages, Browse / Whois / PM / Ignored windows
include(${CMAKE_CURRENT_SOURCE_DIR}/ui_b_tests.cmake OPTIONAL)

# [ui-d] glue-2 / glue-3 wiring, settings clean-up, fonts, persistence
include(${CMAKE_CURRENT_SOURCE_DIR}/ui_d_tests.cmake OPTIONAL)

# [qa-1] QA regression tests
include(${CMAKE_CURRENT_SOURCE_DIR}/qa1_tests.cmake OPTIONAL)

# [ui-e] modern usability in the OctoMX style
include(${CMAKE_CURRENT_SOURCE_DIR}/ui_e_tests.cmake OPTIONAL)

# [qa-2] independent check of the modernised UI
include(${CMAKE_CURRENT_SOURCE_DIR}/qa2_tests.cmake OPTIONAL)

# [ui-f] honest, modern file types in Search
include(${CMAKE_CURRENT_SOURCE_DIR}/ui_f_tests.cmake OPTIONAL)

# [post-1] 4.1: close / minimise, colour theme, Check for Updates, commas for dashes
include(${CMAKE_CURRENT_SOURCE_DIR}/post1_tests.cmake OPTIONAL)

# [theme-1] 6.00: themes
include(${CMAKE_CURRENT_SOURCE_DIR}/theme1_tests.cmake OPTIONAL)

# [ui-g] 4.3: full-width columns, results filter, tool tips, translations
include(${CMAKE_CURRENT_SOURCE_DIR}/ui_g_tests.cmake OPTIONAL)

# [upd-1] 4.3: signed self-update
include(${CMAKE_CURRENT_SOURCE_DIR}/upd1_tests.cmake OPTIONAL)

# [bw-1] 4.3: speed limits one click away (Bandwidth page row, tray menu, title, schedule)
include(${CMAKE_CURRENT_SOURCE_DIR}/bw1_tests.cmake OPTIONAL)

# [safe-1] closing safely: the closing window, signals, slow disks, Close now
include(${CMAKE_CURRENT_SOURCE_DIR}/safe1_tests.cmake OPTIONAL)
include(${CMAKE_CURRENT_SOURCE_DIR}/freeze611_tests.cmake OPTIONAL)   # [freeze-611]

# [dl-1] download order flags and Preview
include(${CMAKE_CURRENT_SOURCE_DIR}/dl1_tests.cmake OPTIONAL)

# [ver-1] Verify File and Restart Download
include(${CMAKE_CURRENT_SOURCE_DIR}/ver1_tests.cmake OPTIONAL)

# [ui-h] settings registry, sounds, the settings made to work
include(${CMAKE_CURRENT_SOURCE_DIR}/ui_h_tests.cmake OPTIONAL)

# [ui-j] removing transfers and shared files, with a choice about the file
include(${CMAKE_CURRENT_SOURCE_DIR}/ui_j_tests.cmake OPTIONAL)
include(${CMAKE_CURRENT_SOURCE_DIR}/ui_k_tests.cmake OPTIONAL)
include(${CMAKE_CURRENT_SOURCE_DIR}/ui_l_tests.cmake OPTIONAL)

# [logo-1] the OctoMX application icon
include(${CMAKE_CURRENT_SOURCE_DIR}/logo1_tests.cmake OPTIONAL)

# [upd-2] legacy starter files kept across updates, a journal of an earlier version
include(${CMAKE_CURRENT_SOURCE_DIR}/upd2_tests.cmake OPTIONAL)

# [str-1] the local streaming API: its Settings page and a stream in the Transfers window
include(${CMAKE_CURRENT_SOURCE_DIR}/str1_tests.cmake OPTIONAL)

# [crash-1] crash file and problem report
include(${CMAKE_CURRENT_SOURCE_DIR}/crash1_tests.cmake OPTIONAL)

# [trk-1] Edit Trackers
include(${CMAKE_CURRENT_SOURCE_DIR}/trk1_tests.cmake OPTIONAL)

# [iss-1] issues 8 and 25
include(${CMAKE_CURRENT_SOURCE_DIR}/iss1_tests.cmake OPTIONAL)

include(${CMAKE_CURRENT_SOURCE_DIR}/iss3_tests.cmake OPTIONAL)   # [iss-3]
include(${CMAKE_CURRENT_SOURCE_DIR}/iss5_tests.cmake OPTIONAL)   # [iss-5]
include(${CMAKE_CURRENT_SOURCE_DIR}/iss10_tests.cmake OPTIONAL)   # [iss-10]
include(${CMAKE_CURRENT_SOURCE_DIR}/iss12_tests.cmake OPTIONAL)   # [iss-12]
include(${CMAKE_CURRENT_SOURCE_DIR}/iss13_tests.cmake OPTIONAL)   # [iss-13]
include(${CMAKE_CURRENT_SOURCE_DIR}/iss15_tests.cmake OPTIONAL)   # [iss-15]

# [lang-1] 6.00: OctoMX in several languages (fit detector, language choice, translation checks)
include(${CMAKE_CURRENT_SOURCE_DIR}/lang1_tests.cmake OPTIONAL)
# [lang-2a] the five other languages (es, fr, de, pt_BR, ru)
include(${CMAKE_CURRENT_SOURCE_DIR}/lang2_tests.cmake OPTIONAL)
# [bundle-1] 6.01: a request for more of a torrent widens its download; Other Files Of This Torrent...
include(${CMAKE_CURRENT_SOURCE_DIR}/bundle1_tests.cmake OPTIONAL)
include(${CMAKE_CURRENT_SOURCE_DIR}/parent_files_tests.cmake OPTIONAL)   # [parent-files]
include(${CMAKE_CURRENT_SOURCE_DIR}/askfiles_tests.cmake OPTIONAL)   # [ask-files]
# [pubview] Shared Files: where each file is published
include(${CMAKE_CURRENT_SOURCE_DIR}/pubview_tests.cmake OPTIONAL)

# [search-1] a search that brings many results, through the real core and the real Search page (fake networks)
mx_ui_test(tst_search_load)
if(TARGET tst_search_load)
    target_link_libraries(tst_search_load PRIVATE mxcore)
    target_include_directories(tst_search_load PRIVATE ${CMAKE_SOURCE_DIR}/tests/core)
    target_sources(tst_search_load PRIVATE ${CMAKE_SOURCE_DIR}/tests/core/fake_plugin.h search_load_profiler.h)
endif()
# [search-1] the Search page's list with batches of results: the same rows, order and filter as one by one
mx_ui_test(tst_search_batch)
if(TARGET tst_search_batch)
    target_link_libraries(tst_search_batch PRIVATE mxcore)
    target_include_directories(tst_search_batch PRIVATE ${CMAKE_SOURCE_DIR}/tests/core)
endif()
# [fw-ui] what OctoMX tells a user whose ports are closed: the Connection Test's summary and levels, the Networks pages
# (a real core with fake networks, the real main window)
mx_ui_test(tst_network_tabs)   # [maps-1] one tab per network
# [maps-1] what the maps are drawn with (tst_map_canvas) and one test per network's map (tst_map_<network>.cpp)
file(GLOB MX_MAP_TESTS CONFIGURE_DEPENDS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} tst_map_*.cpp)
foreach(t IN LISTS MX_MAP_TESTS)
    get_filename_component(t ${t} NAME_WE)
    mx_ui_test(${t})
endforeach()
mx_ui_test(tst_fwui)
if(TARGET tst_fwui)
    target_link_libraries(tst_fwui PRIVATE mxcore)
    target_include_directories(tst_fwui PRIVATE ${CMAKE_SOURCE_DIR}/tests/core)
    target_sources(tst_fwui PRIVATE ${CMAKE_SOURCE_DIR}/tests/core/fake_plugin.h)
endif()
# [iss-64] the Shared Files counter at a start: the stored library from the first paint (a real core and library)
mx_ui_test(tst_shared_start)
if(TARGET tst_shared_start)
    target_link_libraries(tst_shared_start PRIVATE mxcore)
endif()

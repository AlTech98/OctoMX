# SPDX-License-Identifier: GPL-3.0-or-later
# [iss-1] issue 8: the automatic interface size follows the pixel density on X11 / Wayland; the classic font
mx_ui_test(tst_iss1_scale)
# [iss-1] issue 25: the uploads list, fed by real BitTorrent sessions on 127.0.0.1 through the core's UploadTracker
if(TARGET mxnet_bt AND TARGET mxcore)
    find_package(LibtorrentRasterbar 2.1 CONFIG REQUIRED)
    mx_ui_test(tst_iss1_uploads)
    target_link_libraries(tst_iss1_uploads PRIVATE mxcore mxnet_bt Qt6::Network LibtorrentRasterbar::torrent-rasterbar)
    target_include_directories(tst_iss1_uploads PRIVATE ${CMAKE_SOURCE_DIR}/tests/bt ${CMAKE_SOURCE_DIR}/src/net/bt)
    set_tests_properties(ui_tst_iss1_uploads PROPERTIES TIMEOUT 900)   # [i2p-2] at least 3 times what it needs on a slow machine (measured here under a full ctest: 59 s)
endif()

# [iss-1] the bounded memory of the BitTorrent upload rows (header only, no session)
add_executable(tst_iss1_upmemory tst_iss1_upmemory.cpp)
target_link_libraries(tst_iss1_upmemory PRIVATE Qt6::Core Qt6::Test)
target_include_directories(tst_iss1_upmemory PRIVATE ${CMAKE_SOURCE_DIR}/src/net/bt)
add_test(NAME ui_tst_iss1_upmemory COMMAND tst_iss1_upmemory)
set_tests_properties(ui_tst_iss1_upmemory PROPERTIES TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

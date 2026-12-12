# SPDX-License-Identifier: GPL-3.0-or-later
# [iss-13] text from outside is never interpreted: rich text, resources, links, accelerators (a real core with fake
# networks, the real windows), and no bare sink in the source
mx_ui_test(tst_iss13)
if(TARGET tst_iss13)
    target_link_libraries(tst_iss13 PRIVATE mxcore)
    target_include_directories(tst_iss13 PRIVATE ${CMAKE_SOURCE_DIR}/tests/engine ${CMAKE_SOURCE_DIR}/tests/core)
    target_sources(tst_iss13 PRIVATE ${CMAKE_SOURCE_DIR}/tests/engine/engine_fakes.h ${CMAKE_SOURCE_DIR}/tests/core/fake_plugin.h)
    set(MX_ISS13_SRC ${CMAKE_SOURCE_DIR})
    if(WIN32 AND CMAKE_HOST_UNIX)
        set(MX_ISS13_SRC "Z:${CMAKE_SOURCE_DIR}")   # cross build, run under wine
    endif()
    target_compile_definitions(tst_iss13 PRIVATE MX_SOURCE_DIR="${MX_ISS13_SRC}")
    # the file-engine hook that counts every file access of the process (QAbstractFileEngineHandler)
    set(QT_NO_PRIVATE_MODULE_WARNING ON)   # a test of the file engine, not product code
    find_package(Qt6 REQUIRED COMPONENTS CorePrivate)
    target_link_libraries(tst_iss13 PRIVATE Qt6::CorePrivate)
    set_tests_properties(ui_tst_iss13 PROPERTIES TIMEOUT 300)
endif()
# [iss-13] every page of the Setup Wizard (its titles are OctoMX's own rich text)
mx_ui_test(tst_iss13_wizard)

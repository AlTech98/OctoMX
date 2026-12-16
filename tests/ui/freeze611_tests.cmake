# SPDX-License-Identifier: GPL-3.0-or-later
# [freeze-611] the quit on a slow disk: an open menu closes before anything waits, SIGTERM in a dialog's own loop
# (the real program; Linux and macOS: signals)
if(TARGET octomx AND NOT WIN32)
    add_executable(tst_quit_ui tst_quit_ui.cpp)
    target_link_libraries(tst_quit_ui PRIVATE Qt6::Test)
    target_compile_definitions(tst_quit_ui PRIVATE MX_OCTOMX_EXE="$<TARGET_FILE:octomx>")
    add_dependencies(tst_quit_ui octomx)
    add_test(NAME ui_tst_quit_ui COMMAND tst_quit_ui)
    set_tests_properties(ui_tst_quit_ui PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;LC_ALL=C.UTF-8;MX_PORT_MAPPING=0;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root"
        TIMEOUT 300)
endif()

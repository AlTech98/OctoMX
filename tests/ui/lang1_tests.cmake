# SPDX-License-Identifier: GPL-3.0-or-later
# [lang-1] OctoMX in several languages: the fit detector, the language machinery, the translation checks.

# the fit detector (tests/ui/lang_fit.cpp): every window, dialog, settings page, wizard page and menu in one
# language at one interface scale; cut, overlapping and (pseudo-language) untranslated texts
add_executable(mx_langfit lang_fit.cpp)
target_link_libraries(mx_langfit PRIVATE mxui mxmock mxapi Qt6::Widgets)
# --markup counts the file accesses at Qt's file engine (QAbstractFileEngineHandler), as tst_iss13 does
set(QT_NO_PRIVATE_MODULE_WARNING ON)   # a test of the file engine, not product code
find_package(Qt6 REQUIRED COMPONENTS CorePrivate)
target_link_libraries(mx_langfit PRIVATE Qt6::CorePrivate)

# the language machinery: shipped languages and qtbase embedded, the language list and the restart,
# --language / MX_LANGUAGE / script, English plurals, core texts and units, the fitter
mx_ui_test(tst_lang)
# the same-lists of the translations (texts that stay as in English), read by everyCoreTextTranslatesInEveryLanguage
target_compile_definitions(tst_lang PRIVATE MX_LANG_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

# [lang-1] every check of the translations in one command, the same one tools/release.sh runs
# (tools/lang/check_all.sh): the generated catalogs of the core's texts and the settings' labels current with
# the source (collect.py --check, the schema through mx_langdump), every translation complete (check_ts.py) and
# current (check_current.py: lupdate on a copy), no interface text without tr() and no tr() in a lower layer
# (check_literals.py)
# (where Qt has no lupdate, the macOS runners, the "current" part is left out and says so; tools/release.sh
# always runs it)
find_package(Python3 COMPONENTS Interpreter QUIET)
find_package(Qt6 QUIET COMPONENTS LinguistTools)
if(Python3_Interpreter_FOUND AND NOT WIN32)
    if(TARGET Qt6::lupdate)
        add_test(NAME lang_checks COMMAND ${CMAKE_SOURCE_DIR}/tools/lang/check_all.sh --root ${CMAKE_SOURCE_DIR}
                 --dump $<TARGET_FILE:mx_langdump> --lupdate $<TARGET_FILE:Qt6::lupdate>)
    else()
        add_test(NAME lang_checks COMMAND ${CMAKE_SOURCE_DIR}/tools/lang/check_all.sh --root ${CMAKE_SOURCE_DIR}
                 --dump $<TARGET_FILE:mx_langdump> --no-current)
    endif()
    set_tests_properties(lang_checks PROPERTIES TIMEOUT 600)
endif()
# the test needs the dump program, which is not built by default
add_dependencies(tst_lang mx_langdump)

# [lang-1] review 3: every formatter of the lower layers (mx/value_formats.h) through every n place, in every
# shipped language and number format; it needs the core and the plugins, so only where they are built
if(TARGET mxcore AND TARGET mxnet_ed2k AND TARGET mxnet_soulseek AND TARGET mxnet_overlay)
    mx_ui_test(tst_lang_values)
    target_link_libraries(tst_lang_values PRIVATE mxcore mxnet_ed2k mxnet_soulseek mxnet_overlay)
    target_include_directories(tst_lang_values PRIVATE ${CMAKE_SOURCE_DIR}/src/net)
    set_tests_properties(ui_tst_lang_values PROPERTIES TIMEOUT 600)
endif()

# the fit detector on Italian at three interface scales: no text cut or overlapping (--strict)
foreach(scale 100 125 150)
    add_test(NAME ui_langfit_it_${scale} COMMAND mx_langfit --lang it --scale ${scale} --strict
             --known ${CMAKE_CURRENT_SOURCE_DIR}/langfit-known.txt)
    set_tests_properties(ui_langfit_it_${scale} PROPERTIES
        ENVIRONMENT "LC_ALL=C.UTF-8;MX_DEMO_FROZEN=1;MX_PORT_MAPPING=0;MX_OVERLAY_DISCOVERY=0;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root"
        TIMEOUT 300)
endforeach()
# [small-612] the same in English, the program's own words: a text that the translations shortened can still be
# cut in English (and on the Mac, where the English is the first language seen)
foreach(scale 100 125 150)
    add_test(NAME ui_langfit_en_${scale} COMMAND mx_langfit --lang en --scale ${scale} --strict
             --known ${CMAKE_CURRENT_SOURCE_DIR}/langfit-known.txt)
    set_tests_properties(ui_langfit_en_${scale} PROPERTIES
        ENVIRONMENT "LC_ALL=C.UTF-8;MX_DEMO_FROZEN=1;MX_PORT_MAPPING=0;MX_OVERLAY_DISCOVERY=0;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root"
        TIMEOUT 300)
endforeach()
# the pseudo-language (texts 40 % longer, accents, brackets): a report, not a failure (what is left is listed
# in docs/status/lang-1.md); untranslated texts fail it
# [lang-1, iss-13] a translation is data too: every translation replaced by markup that names a picture, a link and
# a style sheet; every label of every window shows it as written, Qt touches none of the sources
add_test(NAME ui_langfit_markup COMMAND mx_langfit --lang it --scale 100 --markup)
set_tests_properties(ui_langfit_markup PROPERTIES
    ENVIRONMENT "LC_ALL=C.UTF-8;MX_DEMO_FROZEN=1;MX_PORT_MAPPING=0;MX_OVERLAY_DISCOVERY=0;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root"
    TIMEOUT 300)
add_test(NAME ui_langfit_pseudo COMMAND mx_langfit --lang pseudo --scale 100 --strict-untranslated
         --known ${CMAKE_CURRENT_SOURCE_DIR}/langfit-known.txt
         --report ${CMAKE_CURRENT_BINARY_DIR}/langfit_pseudo_100.txt)
set_tests_properties(ui_langfit_pseudo PROPERTIES
    ENVIRONMENT "LC_ALL=C.UTF-8;MX_DEMO_FROZEN=1;MX_PORT_MAPPING=0;MX_OVERLAY_DISCOVERY=0;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root"
    TIMEOUT 300)

# [lang-1] review 2: the translated screen. Every test of the build tree writes the texts it showed to
# <build>/shown-capture (mx/log_text.h MX_SHOWN_TEXT_CAPTURE: coreText() in the interface, the engine's and the
# plugins' transfer, network, notice and I2P texts); after all of them, mx_langshown puts each through the
# display path in Italian and fails on a text that still has an English word of ours that is not on
# tests/ui/lang-shown-known.txt (the program texts that stay English, with the reason)
add_executable(mx_langshown lang_shown.cpp)
target_link_libraries(mx_langshown PRIVATE mxui mxapi Qt6::Widgets)
set(MX_SHOWN_CAPTURE ${CMAKE_BINARY_DIR}/shown-capture)
# (no fixture: ctest would add the check to every partial run, tools/mac/test-parts.txt plans each test once;
# DEPENDS only orders: in a run that has it, the check comes after every other test of that run)
# [lang-1] review 3: the capture is what the screen SHOWED (coreText() records the English and the text shown, in
# the language of the run, or in an English run in Italian through the same code: MX_SHOWN_CAPTURE_LANG).
# Round 5, the owner's decision: a report, not a gate. What stayed English goes to build/<dir>/lang_shown_it.txt
# (network and engine messages may stay English for 6.00); the test fails only when the capture is empty or missing
add_test(NAME lang_shown_italian COMMAND mx_langshown --lang it --consume --report-only
         --known ${CMAKE_CURRENT_SOURCE_DIR}/lang-shown-known.txt
         --report ${CMAKE_BINARY_DIR}/lang_shown_it.txt ${MX_SHOWN_CAPTURE})
# the self-test of the screen test: six texts the round-2 build showed half in English, each must be a finding
add_test(NAME lang_shown_selftest COMMAND mx_langshown --lang it --expect-all-flagged ${CMAKE_CURRENT_SOURCE_DIR}/lang-shown-selftest.txt)
set_tests_properties(lang_shown_selftest PROPERTIES TIMEOUT 120 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;LC_ALL=C.UTF-8")
set_tests_properties(lang_shown_italian PROPERTIES TIMEOUT 600 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;LC_ALL=C.UTF-8")
function(mx_lang_shown_wire)
    set(dirs ${CMAKE_SOURCE_DIR})
    set(all)
    while(dirs)
        list(POP_FRONT dirs d)
        list(APPEND all ${d})
        get_property(sub DIRECTORY ${d} PROPERTY SUBDIRECTORIES)
        list(APPEND dirs ${sub})
    endwhile()
    set(others)
    foreach(d IN LISTS all)
        get_property(tests DIRECTORY ${d} PROPERTY TESTS)
        foreach(t IN LISTS tests)
            # ui_tst_lang feeds made-up values into every template on purpose (the fuzz): not texts the program shows
            if(NOT t STREQUAL "lang_shown_italian" AND NOT t STREQUAL "ui_tst_lang" AND NOT t STREQUAL "ui_tst_lang_values" AND NOT t STREQUAL "lang_shown_selftest" AND NOT t STREQUAL "ui_langfit_markup")
                set_property(TEST ${t} DIRECTORY ${d} APPEND PROPERTY ENVIRONMENT "MX_SHOWN_TEXT_CAPTURE=${CMAKE_BINARY_DIR}/shown-capture")
                list(APPEND others ${t})
            endif()
        endforeach()
    endforeach()
    set_property(TEST lang_shown_italian DIRECTORY ${CMAKE_SOURCE_DIR}/tests/ui APPEND PROPERTY DEPENDS ${others})
endfunction()
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.28)
    cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL mx_lang_shown_wire)
else()
    message(STATUS "OctoMX: CMake ${CMAKE_VERSION} < 3.28, the screen test (lang_shown_italian) reads only what it finds")
endif()

# [plural-1] the texts that count: each family with 0, 1, 2, 5 and 21 in English, Italian and Russian
mx_ui_test(tst_plural)

# SPDX-License-Identifier: GPL-3.0-or-later
# [lang-2a] The five other languages (es, fr, de, pt_BR, ru): registered and named, the system's language at the
# first start, Russian plural forms, Cyrillic font, accelerators and sorting, the settings search words.
mx_ui_test(tst_lang2)
target_compile_definitions(tst_lang2 PRIVATE MX_LANG_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
# [mac-1] a second application object after the first: the translation module starts again (no freed hub)
mx_ui_test(tst_second_app)

# the fit detector (lang1_tests.cmake) on the five languages at three interface scales: no text cut, overlapping
# or with an accelerator twice (--strict); the findings that are accepted are on langfit-known.txt
foreach(lang es fr de pt_BR ru)
    foreach(scale 100 125 150)
        add_test(NAME ui_langfit_${lang}_${scale} COMMAND mx_langfit --lang ${lang} --scale ${scale} --strict
                 --known ${CMAKE_CURRENT_SOURCE_DIR}/langfit-known.txt)
        set_tests_properties(ui_langfit_${lang}_${scale} PROPERTIES
            ENVIRONMENT "LC_ALL=C.UTF-8;MX_DEMO_FROZEN=1;MX_PORT_MAPPING=0;MX_OVERLAY_DISCOVERY=0;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root"
            TIMEOUT 300)
    endforeach()
endforeach()

# [mac-fit] the fit detector with the font drawn as macOS draws it (outlines without hinting at 100 % too, where
# Linux and Windows use Tahoma's 11-px bitmaps): finds on Linux the texts that fit here only by a few pixels or
# by a line that wraps, before a Mac run does. One language at 100 % (about 20 s); mx_langfit --outline runs the
# others by hand
add_test(NAME ui_langfit_es_100_outline COMMAND mx_langfit --lang es --scale 100 --strict --outline
         --known ${CMAKE_CURRENT_SOURCE_DIR}/langfit-known.txt)
set_tests_properties(ui_langfit_es_100_outline PROPERTIES
    ENVIRONMENT "LC_ALL=C.UTF-8;MX_DEMO_FROZEN=1;MX_PORT_MAPPING=0;MX_OVERLAY_DISCOVERY=0;MX_OS_ROOT=${CMAKE_BINARY_DIR}/os-root"
    TIMEOUT 300)

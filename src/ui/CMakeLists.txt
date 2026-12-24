# SPDX-License-Identifier: GPL-3.0-or-later
# mxui: everything visible: the classic WinMX look (kit/), models, pages, dialogs, main window and
# the --script driver. Links ONLY mxapi + Qt Widgets (never mxcore or a plugin). Owner: ui-a.
# Sources are globbed (re-run cmake after adding files) so follow-up UI workers can add pages
# without touching this file.
find_package(Qt6 REQUIRED COMPONENTS Widgets)

file(GLOB MXUI_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/*.h
    ${CMAKE_CURRENT_SOURCE_DIR}/kit/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/kit/*.h
    ${CMAKE_CURRENT_SOURCE_DIR}/models/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/models/*.h
    ${CMAKE_CURRENT_SOURCE_DIR}/pages/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/pages/*.h
    ${CMAKE_CURRENT_SOURCE_DIR}/pages/networks/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/pages/networks/*.h
    ${CMAKE_CURRENT_SOURCE_DIR}/pages/maps/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/pages/maps/*.h
    ${CMAKE_CURRENT_SOURCE_DIR}/dialogs/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/dialogs/*.h)

add_library(mxui STATIC ${MXUI_SOURCES})
# Includes are written as "ui/kit/xxx.h", "ui/pages/xxx.h" ...
target_include_directories(mxui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(mxui PUBLIC mxapi Qt6::Core Qt6::Gui Qt6::Widgets)
# [ui-h] alert sounds (kit/sound.cpp): PlaySound
if(WIN32)
    target_link_libraries(mxui PUBLIC winmm shlwapi ole32)   # [ui-h] + AssocQueryString (File Launching verbs); [iss-7] ole32: QueryCurrentDefault
endif()
if(UNIX AND NOT APPLE)
    # [iss-13] tray notices: does the notification daemon read the body as markup (kit/plain_text.cpp)? QtGui
    # links QtDBus on Linux already: no new library in the package
    find_package(Qt6 QUIET COMPONENTS DBus)
    if(TARGET Qt6::DBus)
        target_link_libraries(mxui PUBLIC Qt6::DBus)
        target_compile_definitions(mxui PRIVATE MX_HAVE_DBUS)
    endif()
endif()
if(APPLE)
    # [mac-1] Launch Services (os_integration_mac.cpp)
    target_link_libraries(mxui PUBLIC "-framework CoreServices" "-framework CoreFoundation")
endif()

# Bundled fonts: Wine's metric-compatible Tahoma (LGPL-2.1+), with the embedded-bitmap line
# metrics fixed to match Windows (see res/fonts/patch_tahoma.py). Sources: third_party/fonts.
set(MX_UI_FONTS ${CMAKE_CURRENT_SOURCE_DIR}/res/fonts/tahoma.ttf ${CMAKE_CURRENT_SOURCE_DIR}/res/fonts/tahomabd.ttf)
if(APPLE)
    # [mac-1] the macOS copies: advances = the 11-ppem bitmap advances (Core Text positions glyphs by
    # the advances, see patch_tahoma.py --mac-advances), under the same resource names
    set(MX_UI_FONTS ${CMAKE_CURRENT_SOURCE_DIR}/res/fonts/tahoma-mac.ttf ${CMAKE_CURRENT_SOURCE_DIR}/res/fonts/tahomabd-mac.ttf)
    set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/res/fonts/tahoma-mac.ttf PROPERTIES QT_RESOURCE_ALIAS tahoma.ttf)
    set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/res/fonts/tahomabd-mac.ttf PROPERTIES QT_RESOURCE_ALIAS tahomabd.ttf)
endif()
qt_add_resources(mxui mxui_fonts
    PREFIX "/mx/fonts"
    BASE ${CMAKE_CURRENT_SOURCE_DIR}/res/fonts
    FILES ${MX_UI_FONTS}
          ${CMAKE_CURRENT_SOURCE_DIR}/res/fonts/COPYING.LGPL-2.1)
qt_add_resources(mxui mxui_res
    PREFIX "/mx"
    BASE ${CMAKE_CURRENT_SOURCE_DIR}/res
    FILES ${CMAKE_CURRENT_SOURCE_DIR}/res/licenses.txt)

# [theme-1] themes: zlib for the theme files (kit/theme_file.cpp) and the built-in themes, kept as
# folders in res/themes (they are also the examples for theme authors) and packed into .octotheme
# files at build time (cmake -E tar --format=zip), then compiled into the program under :/mx/themes.
find_package(ZLIB REQUIRED)
target_link_libraries(mxui PRIVATE ZLIB::ZLIB)
set(MX_THEME_PACKS)
foreach(theme classic classic-light modern-dark modern-light)
    set(theme_dir ${CMAKE_CURRENT_SOURCE_DIR}/res/themes/${theme})
    file(GLOB_RECURSE theme_files CONFIGURE_DEPENDS RELATIVE ${theme_dir} ${theme_dir}/*)
    list(SORT theme_files)
    set(theme_deps)
    foreach(f ${theme_files})
        list(APPEND theme_deps ${theme_dir}/${f})
    endforeach()
    set(theme_out ${CMAKE_CURRENT_BINARY_DIR}/themes/${theme}.octotheme)
    add_custom_command(OUTPUT ${theme_out}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/themes
        COMMAND ${CMAKE_COMMAND} -E tar cf ${theme_out} --format=zip --mtime=2026-12-01 -- ${theme_files}
        WORKING_DIRECTORY ${theme_dir}
        DEPENDS ${theme_deps}
        COMMENT "Packing the built-in theme ${theme}"
        VERBATIM)
    list(APPEND MX_THEME_PACKS ${theme_out})
endforeach()
qt_add_resources(mxui mxui_themes
    PREFIX "/mx/themes"
    BASE ${CMAKE_CURRENT_BINARY_DIR}/themes
    FILES ${MX_THEME_PACKS})
# [lang-1] The languages: translations/octomx_<lang>.ts (tools/lang-update.sh keeps them current) compiled by
# lrelease and embedded as ":/i18n/octomx_<lang>.qm", with Qt's own translation of its standard dialogs and
# buttons (":/i18n/qtbase_<lang>.qm", from the Qt installation's translations folder). octomx_en.ts holds only
# the English plural forms ("%n file(s)"); it is also compiled into ":/i18n/catalog.qm", every source text
# marked as untranslated, which the pseudo-language translates (only texts the translators can see).
find_package(Qt6 REQUIRED COMPONENTS LinguistTools)
file(GLOB MX_TS CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/translations/octomx_*.ts)
set(MX_I18N_DIR ${CMAKE_CURRENT_BINARY_DIR}/i18n)
file(MAKE_DIRECTORY ${MX_I18N_DIR})
set(MX_QM)
set(MX_QT_TRANSLATIONS "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_TRANSLATIONS}")
foreach(ts IN LISTS MX_TS)
    get_filename_component(base ${ts} NAME_WE)
    string(REGEX REPLACE "^octomx_" "" lang ${base})
    add_custom_command(OUTPUT ${MX_I18N_DIR}/${base}.qm
        COMMAND Qt6::lrelease -silent ${ts} -qm ${MX_I18N_DIR}/${base}.qm
        DEPENDS ${ts} VERBATIM)
    list(APPEND MX_QM ${MX_I18N_DIR}/${base}.qm)
    if(lang STREQUAL "en")
        add_custom_command(OUTPUT ${MX_I18N_DIR}/catalog.qm
            COMMAND Qt6::lrelease -silent -markuntranslated "~~MX~~" ${ts} -qm ${MX_I18N_DIR}/catalog.qm
            DEPENDS ${ts} VERBATIM)
        list(APPEND MX_QM ${MX_I18N_DIR}/catalog.qm)
    else()
        set(qtqm "${MX_QT_TRANSLATIONS}/qtbase_${lang}.qm")
        if(NOT EXISTS "${qtqm}")
            string(REGEX REPLACE "_.*$" "" short "${lang}")
            set(qtqm "${MX_QT_TRANSLATIONS}/qtbase_${short}.qm")
        endif()
        if(EXISTS "${qtqm}")
            configure_file("${qtqm}" ${MX_I18N_DIR}/qtbase_${lang}.qm COPYONLY)
            list(APPEND MX_QM ${MX_I18N_DIR}/qtbase_${lang}.qm)
        else()
            message(WARNING "Qt's own translation for ${lang} (qtbase_${lang}.qm) is not in ${MX_QT_TRANSLATIONS}: "
                            "the standard dialogs and buttons stay English (the test ui_tst_lang fails)")
        endif()
    endif()
endforeach()
if(MX_QM)
    qt_add_resources(mxui mxui_i18n
        PREFIX "/i18n"
        BASE ${MX_I18N_DIR}
        FILES ${MX_QM})
endif()

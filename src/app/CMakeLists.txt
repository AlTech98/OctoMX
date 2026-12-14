# SPDX-License-Identifier: GPL-3.0-or-later
# octomx: the executable: command line, single instance, logging, composition (real or demo core).
# Owner: ui-a. Builds with whatever modules exist: the real core and each network plugin are used
# when their target exists (MX_HAVE_* defines); -DMX_UI_ONLY=ON gives a demo-core-only build.
find_package(Qt6 REQUIRED COMPONENTS Widgets Network)

add_executable(octomx
    main.cpp
    single_instance.h
    single_instance.cpp
    app_log.h
    app_log.cpp
)
target_link_libraries(octomx PRIVATE mxui mxmock mxapi Qt6::Widgets Qt6::Network)

# [lang-1] the texts of the settings schema for tools/lang/collect.py (tools/lang-update.sh, tools/lang/check_all.sh:
# the ctest lang_checks and tools/release.sh); not installed, built only when asked for
add_executable(mx_langdump EXCLUDE_FROM_ALL ${CMAKE_SOURCE_DIR}/tools/lang/lang_dump.cpp)
target_link_libraries(mx_langdump PRIVATE mxapi Qt6::Core)

if(NOT MX_UI_ONLY AND TARGET mxcore)
    target_link_libraries(octomx PRIVATE mxcore)
    target_compile_definitions(octomx PRIVATE MX_HAVE_CORE)
    foreach(p bt ed2k web gnutella soulseek ed3k http overlay)
        string(TOUPPER ${p} P)
        if(TARGET mxnet_${p} AND NOT "net/${p}" IN_LIST MX_SKIP_MODULES)
            target_link_libraries(octomx PRIVATE mxnet_${p})
            target_include_directories(octomx PRIVATE ${CMAKE_SOURCE_DIR}/src/net/${p})
            target_compile_definitions(octomx PRIVATE MX_HAVE_${P})
            message(STATUS "octomx: using plugin mxnet_${p}")
        endif()
    endforeach()
else()
    message(STATUS "octomx: demo core only (MX_UI_ONLY or no mxcore target)")
endif()

if(WIN32)
    set_target_properties(octomx PROPERTIES WIN32_EXECUTABLE TRUE)
    # [post-1] version info from the project version
    set(MX_RC_DIR ${CMAKE_CURRENT_SOURCE_DIR}/res)
    configure_file(res/octomx.rc ${CMAKE_CURRENT_BINARY_DIR}/octomx.rc @ONLY)
    target_sources(octomx PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/octomx.rc)
    # the resource compiler does not report the icon as a dependency: rebuild the resources when it changes
    set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/octomx.rc PROPERTIES OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/res/octomx.ico)
endif()

if(APPLE)
    # [mac-1] bin/octomx.app (OctoMX.app in the package, tools/mac/package.sh): Info.plist from the
    # project version (URL schemes, .torrent documents, local network text), icon from tools/make-icns.py
    # [pkg-1c] CFBundleLocalizations: the shipped languages (translations/octomx_<lang>.ts), the key Qt's own
    # qt_add_translations writes into a bundle's Info.plist (QtPublicAppleHelpers.cmake); the translations
    # themselves are embedded in the program (src/ui/CMakeLists.txt)
    file(GLOB _mx_ts CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/translations/octomx_*.ts)
    set(MX_BUNDLE_LOCALIZATIONS "")
    foreach(_ts IN LISTS _mx_ts)
        get_filename_component(_base ${_ts} NAME_WE)
        string(REGEX REPLACE "^octomx_" "" _lang ${_base})
        string(APPEND MX_BUNDLE_LOCALIZATIONS "\t\t<string>${_lang}</string>\n")
    endforeach()
    set_target_properties(octomx PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/res/Info.plist.in)
    target_sources(octomx PRIVATE res/octomx.icns)
    set_source_files_properties(res/octomx.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    # App Nap opt-out through the Objective-C runtime (main.cpp keepRunningInBackground)
    target_link_libraries(octomx PRIVATE "-framework Foundation" objc)
endif()

# [i2p-1] the I2P router beside the program (tools/build-i2pd.sh builds it). Without it I2P needs a
# router of the user's own.
if(WIN32)
    set(_mx_i2p win/octomx-i2p.exe)
elseif(APPLE)
    set(_mx_i2p mac/octomx-i2p)
else()
    set(_mx_i2p linux/octomx-i2p)
endif()
set(MX_I2P_DIR ${CMAKE_SOURCE_DIR}/third_party/i2pd CACHE PATH "where tools/build-i2pd.sh put the I2P router")
if(EXISTS ${MX_I2P_DIR}/${_mx_i2p})
    add_custom_command(TARGET octomx POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${MX_I2P_DIR}/${_mx_i2p} $<TARGET_FILE_DIR:octomx>)
else()
    message(STATUS "octomx: no I2P router in ${MX_I2P_DIR} (tools/build-i2pd.sh)")
endif()

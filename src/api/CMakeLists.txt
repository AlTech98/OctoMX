# SPDX-License-Identifier: GPL-3.0-or-later
# mxapi: the shared contract (types + abstract service/plugin interfaces). Owner: coordinator.
add_library(mxapi STATIC
    types.cpp
    mx/types.h
    mx/services.h
    mx/plugin.h
    # [pubview] where a shared file is really published, per network
    mx/publish_info.h
    publish_info.cpp
    # [maps-1] the maps of the Networks page
    mx/network_map.h
    network_map.cpp
    # [net-611] networks switched off for a folder of Shared Files
    mx/folder_nets.h
    folder_nets.cpp
    # settings catalogue + in-memory Settings (added by the core task)
    mx/settings_keys.h
    mx/soulseek_account.h
    settings_schema.cpp
    mx/simple_settings.h
    simple_settings.cpp
    # default implementations of added service methods (glue-2)
    services.cpp
    # connection diagnostics report model, text report, address masking (diag-1)
    mx/diagnostics.h
    diagnostics.cpp
    # [post-1] Check for Updates (latest GitHub release, version compare)
    mx/update_check.h
    update_check.cpp
    # [upd-1] signed self-update: Ed25519 + SHA-256 checks, manifest, zip reader, journalled swap,
    # download (OpenSSL libcrypto and zlib, both already linked into octomx by the network plugins)
    mx/update_install.h
    update_install.cpp
    update_keys.cpp
    mx/update_download.h
    update_download.cpp
    # [dl-1] download order bands (sequential / first and last) and preview readiness
    mx/download_order.h
    download_order.cpp
    # [safe-1] sync to the disk, copies never seen half done, the crash / power cut test seams
    mx/durable_file.h
    durable_file.cpp
    # [freeze-611] whole-file saves on a thread of their own (the main thread never waits for the disk)
    mx/disk_writer.h
    disk_writer.cpp
    # [frag-611] what makes a file this file (the origin of a file libtorrent made)
    mx/file_identity.h
    file_identity.cpp
    mx/quit_signals.h
    quit_signals.cpp
    # [crash-1] the crash file, the problem report the user sees and sends himself
    mx/crash_handler.h
    crash_handler.cpp
    # [iss-11] programs OctoMX starts get the open-file limit it was started with
    mx/child_process.h
    child_process.cpp
    mx/problem_report.h
    problem_report.cpp
    log_words.h
    # [iss-10] user text in log lines, marked for the problem report
    mx/log_text.h
    log_text.cpp
    # [lang-1] review 3: texts of ours with their values typed, from where they are made to the widget
    mx/typed_text.h
    typed_text.cpp
    # [ren-1] copies installed before 5.0: legacy profile folder, database, download folder, settings
    mx/legacy_names.h
    legacy_names.cpp
    # [ui-j] the trash / Recycle Bin (test seam under MX_OS_ROOT)
    mx/trash.h
    trash.cpp
    # [mac-1] the program folder as the user sees it (the app bundle on macOS), portable.txt
    mx/app_paths.h
    app_paths.cpp
    # [net-2] the connection policy every network follows (proxy, chosen adapter, IPv6) and the
    # relay that binds web requests to the chosen adapter
    mx/net_policy.h
    net_policy.cpp
    bind_relay.h
    bind_relay.cpp
    # [net-3] one pool of upload slots for the OctoMX network, eD2k and Gnutella (transfers/maxUploads)
    mx/upload_slots.h
    upload_slots.cpp
    # [hash-1] background work that is not felt: thread priority, a reader that spares the disk cache, and
    # the gate (pause, speed limit, giving way) of everything that reads the shared files
    mx/background.h
    background.cpp
    mx/hash_gate.h
    hash_gate.cpp
    # [hash-612] hashing that adapts by itself: one controller per disk, and what the system says of disks
    mx/disk_load.h
    disk_load.cpp
    disk_system.cpp
    # [trk-1] the trackers of a torrent as the user edits them
    mx/trackers.h
    trackers.cpp
    # [i2p-1] the I2P router (a program of its own), off by default
    mx/i2p.h
    i2p_router.cpp
    i2p_map.cpp   # [maps-1]
    # [iss-12] the names a download can be renamed to (Rename..., issue #43)
    mx/file_names.h
    file_names.cpp
    # [ed3k-12] ed3k:node and ed3k:nodes links (no downloads)
    mx/ed3k_links.h
    ed3k_links.cpp
    # [seed-611] what became of a noted file: deleted, changed, or only away (its drive)
    mx/file_fate.h
    file_fate.cpp
    # [audit-611] the clock of a profile: only forward, at most 7 days a start
    mx/profile_clock.h
    profile_clock.cpp
)
target_include_directories(mxapi PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# [iss-11] L-d the crash handler's pthread_create wrapper (Linux) is left out of sanitizer builds (their runtime
# has its own) and of statically linked programs (there is no C library to pass the call on to)
if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=" OR CMAKE_EXE_LINKER_FLAGS MATCHES "-fsanitize="
   OR CMAKE_EXE_LINKER_FLAGS MATCHES "(^| )-static(-pie)?( |$)")
    set_source_files_properties(crash_handler.cpp PROPERTIES COMPILE_DEFINITIONS MX_NO_THREAD_HOOK=1)
endif()
target_link_libraries(mxapi PUBLIC Qt6::Core Qt6::Network)
find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)
target_link_libraries(mxapi PRIVATE OpenSSL::Crypto ZLIB::ZLIB)
if(APPLE)
    # [mac-1] the package name of this build (mx::upd::platformTag): one universal app, or one architecture
    list(LENGTH CMAKE_OSX_ARCHITECTURES _mx_narch)
    if(_mx_narch GREATER 1)
        set(MX_MAC_PLATFORM_TAG macos-universal)
    elseif(CMAKE_OSX_ARCHITECTURES)
        set(MX_MAC_PLATFORM_TAG macos-${CMAKE_OSX_ARCHITECTURES})
    else()
        set(MX_MAC_PLATFORM_TAG macos-${CMAKE_SYSTEM_PROCESSOR})
    endif()
    target_compile_definitions(mxapi PRIVATE MX_MAC_PLATFORM_TAG="${MX_MAC_PLATFORM_TAG}")
endif()
if(WIN32)
    target_link_libraries(mxapi PRIVATE ws2_32 crypt32 bcrypt advapi32 user32)   # static libcrypto needs them
    # [hash-612] the disks' performance counters: pdh.dll, loaded at first use ([hash-613] not linked, so that it is
    # no import of the program: a start never loads it)
endif()
if(APPLE)
    target_link_libraries(mxapi PRIVATE "-framework IOKit" "-framework CoreFoundation")   # [hash-612] the disks' statistics
endif()
# [upd-1] tests may trust a throwaway update key (mx::upd::addTestTrustedKey); never in release
# builds (tools/release.sh: MX_TEST_HOOKS=OFF, and the verify scripts check the binary)
if(MX_TEST_HOOKS)
    target_compile_definitions(mxapi PUBLIC MX_UPDATE_TEST_HOOKS=1)
    target_compile_definitions(mxapi PUBLIC MX_FILE_IDENTITY_TEST_HOOKS=1)   # [frag-611] mx::setTestNoBirthTimes
    target_compile_definitions(mxapi PUBLIC MX_DISK_TEST_HOOKS=1)   # [hash-613] mx::DiskSystem::realForTest
endif()

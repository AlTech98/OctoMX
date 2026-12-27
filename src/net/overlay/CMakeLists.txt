# SPDX-License-Identifier: GPL-3.0-or-later
# mxnet_overlay: librats-based networks: the rats-search P2P search network (Net::Rats) and our own
# OctoMX overlay (Net::Overlay: chat, PMs, browse, whois, overlay search, direct transfer, hash links).
# Owner: overlay task. Public header: overlay_plugin.h. Everything else is private to this module.
#
# librats is vendored at third_party/src/librats and PINNED to the commit below (it interoperates
# with the live rats-search/4 network and fixes same-host mDNS). Re-run tests/overlay/rats_probe
# against the live network before every bump.
get_filename_component(_mx_root ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
set(MX_LIBRATS_DIR ${_mx_root}/third_party/src/librats CACHE PATH "librats source tree")
set(MX_LIBRATS_PIN 9eefd0a9d9b7b0ccc3c692d6e8f80224723aed49)   # 2026-11-18, HEAD on 2026-11-20

find_package(Git QUIET)
if(GIT_FOUND AND EXISTS ${MX_LIBRATS_DIR}/.git)
    execute_process(COMMAND ${GIT_EXECUTABLE} rev-parse HEAD WORKING_DIRECTORY ${MX_LIBRATS_DIR}
                    OUTPUT_VARIABLE _rats_head OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(_rats_head AND NOT _rats_head STREQUAL MX_LIBRATS_PIN)
        message(WARNING "librats checkout is at ${_rats_head}, pinned commit is ${MX_LIBRATS_PIN}")
    endif()
endif()

# librats knobs: library only (no client/tests/examples/bindings, no BitTorrent/storage).
set(RATS_BUILD_CLIENT    OFF CACHE BOOL "" FORCE)
set(RATS_BUILD_TESTS     OFF CACHE BOOL "" FORCE)
set(RATS_BUILD_EXAMPLES  OFF CACHE BOOL "" FORCE)
set(RATS_BINDINGS        OFF CACHE BOOL "" FORCE)
set(RATS_SEARCH_FEATURES OFF CACHE BOOL "" FORCE)
set(RATS_STORAGE         OFF CACHE BOOL "" FORCE)
set(RATS_SHARED_LIBRARY  OFF CACHE BOOL "" FORCE)
set(RATS_STATIC_LIBRARY  ON  CACHE BOOL "" FORCE)
set(RATS_VERSION_OVERRIDE 3.0.6)   # shallow clone has no tags; do not depend on git describe
# [ipv6-off] our changes of librats (librats-patches/*.patch) go into a copy in the build tree, made again when a patch
# changes; the checkout stays at the pin (one checkout serves every tree). one-family-dials: a node bound to an address
# of one family dials no address of the other that a peer, peers.json or peer exchange names. [net-612]
# seen-after-validation: a gossip message is marked seen once a copy of it is valid (a broken copy hid the good one)
# [maps-1] relay-carrier: which peer carries a relayed connection. topic-carrier: which peer handed over a gossip message
# (made on top of seen-after-validation: the patches are applied in the order of their names)
set(_rats_src ${MX_LIBRATS_DIR})
file(GLOB _rats_patches CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/librats-patches/*.patch)
if(_rats_patches)
    if(NOT GIT_FOUND)
        message(FATAL_ERROR "librats: git is needed to apply librats-patches")
    endif()
    set(_rats_src ${CMAKE_BINARY_DIR}/third_party/librats-patched)
    set(_rats_stamp "${MX_LIBRATS_PIN}")
    foreach(_p IN LISTS _rats_patches)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_p})
        file(SHA256 ${_p} _h)
        string(APPEND _rats_stamp " ${_h}")
    endforeach()
    unset(_was)
    if(EXISTS ${_rats_src}/.mx-patched)
        file(READ ${_rats_src}/.mx-patched _was)
    endif()
    if(NOT _was STREQUAL _rats_stamp)
        file(REMOVE_RECURSE ${_rats_src})
        file(COPY ${MX_LIBRATS_DIR}/ DESTINATION ${_rats_src} PATTERN .git EXCLUDE)
        foreach(_p IN LISTS _rats_patches)
            # outside any repository (the build tree may lie in one): the paths are the copy's
            execute_process(COMMAND ${CMAKE_COMMAND} -E env GIT_CEILING_DIRECTORIES=${CMAKE_BINARY_DIR}/third_party
                                    ${GIT_EXECUTABLE} apply ${_p}
                            WORKING_DIRECTORY ${_rats_src} RESULT_VARIABLE _r ERROR_VARIABLE _e)
            if(_r)
                message(FATAL_ERROR "librats: ${_p} does not apply: ${_e}")
            endif()
            # and every line it adds is in its file (git apply can skip a file and still end with 0)
            file(STRINGS ${_p} _lines)
            foreach(_l IN LISTS _lines)
                if(_l MATCHES "^\\+\\+\\+ b/(.*)$")
                    file(READ ${_rats_src}/${CMAKE_MATCH_1} _text)
                elseif(_l MATCHES "^\\+(.+)$")
                    string(FIND "${_text}" "${CMAKE_MATCH_1}" _at)
                    if(_at LESS 0)
                        message(FATAL_ERROR "librats: ${_p} was not applied (a line it adds is missing)")
                    endif()
                endif()
            endforeach()
        endforeach()
        file(WRITE ${_rats_src}/.mx-patched "${_rats_stamp}")
    endif()
endif()
add_subdirectory(${_rats_src} ${CMAKE_BINARY_DIR}/third_party/librats EXCLUDE_FROM_ALL)
set_target_properties(rats PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
# librats is third-party code: do not drown our build log in its warnings.
target_compile_options(rats PRIVATE -w)

find_package(OpenSSL REQUIRED)   # Ed25519 / X25519 / ChaCha20-Poly1305 for overlay identity + PMs
find_package(ZLIB REQUIRED)

set(MX_OVERLAY_SOURCES
    overlay_plugin_impl.h
    overlay_plugin.cpp
    overlay_chat.cpp
    overlay_users.cpp
    overlay_search.cpp
    overlay_transfer.h
    overlay_transfer.cpp
    overlay_probe.cpp     # [diag-1] Connection Test: diagnostics + "probe my ports"
    overlay_map.cpp       # [maps-1] the network's map
)
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/overlay_plugin.cpp)
    set(MX_OVERLAY_SOURCES)   # bootstrap: rats part only
endif()
add_library(mxnet_overlay STATIC
    overlay_plugin.h
    rats_node.h
    rats_node.cpp
    i2p_node.h
    i2p_node.cpp
    ovl_util.h
    ovl_util.cpp
    ovl_crypto.h
    ovl_crypto.cpp
    rats_search_plugin.h
    rats_search_plugin.cpp
    rats_map.cpp          # [maps-1] the map of the Rats tab
    ${MX_OVERLAY_SOURCES}
)
target_include_directories(mxnet_overlay PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
if(MX_TEST_HOOKS)   # [release] overlay/testCorruptUploads exists only in dev builds
    target_compile_definitions(mxnet_overlay PRIVATE MX_TEST_HOOKS=1)
endif()
target_link_libraries(mxnet_overlay
    PUBLIC  mxapi Qt6::Core Qt6::Network
    PRIVATE rats OpenSSL::Crypto ZLIB::ZLIB)
if(WIN32)
    target_link_libraries(mxnet_overlay PRIVATE ws2_32 crypt32 bcrypt advapi32 user32)
endif()

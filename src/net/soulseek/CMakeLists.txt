# SPDX-License-Identifier: GPL-3.0-or-later
# mxnet_soulseek: the Soulseek network on Qt Network. Public header: soulseek_plugin.h
# (mx::createSoulseekPlugin). Everything else is private (the tests include the private headers).
find_package(ZLIB REQUIRED)

add_library(mxnet_soulseek STATIC
    soulseek_plugin.h
    slsk_proto.h   slsk_proto.cpp
    slsk_link.h    slsk_link.cpp
    slsk_shares.h  slsk_shares.cpp
    slsk_source.h  slsk_source.cpp
    slsk_upload.h  slsk_upload.cpp
    slsk_trace.h
    slsk_plugin_impl.h
    slsk_plugin.cpp
    slsk_server.cpp
    slsk_peers.cpp
    slsk_search.cpp
    slsk_map.cpp
)
target_include_directories(mxnet_soulseek PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(mxnet_soulseek PUBLIC mxapi Qt6::Core Qt6::Network PRIVATE ZLIB::ZLIB)

# SPDX-License-Identifier: GPL-3.0-or-later
# mxnet_ed3k: the ed3k network (a preview: its specification is a draft) (draft specification, see ed3k_version.h)
find_package(OpenSSL REQUIRED)
add_library(mxnet_ed3k STATIC
    ed3k_version.h
    ed3k_base.h ed3k_base.cpp
    ed3k_words.h ed3k_words.cpp
    ed3k_wire.h ed3k_wire.cpp
    ed3k_zstd.h ed3k_zstd.cpp
    ed3k_tree.h ed3k_tree.cpp
    ed3k_obfs.h ed3k_obfs.cpp
    ed3k_quic.h ed3k_quic.cpp
    ed3k_node.h ed3k_node.cpp
    ed3k_kad.h ed3k_kad.cpp
    ed3k_kinds.h ed3k_kinds.cpp
    ed3k_share.h ed3k_share.cpp
    ed3k_source.h ed3k_source.cpp
    ed3k_plugin.h ed3k_plugin_impl.h ed3k_plugin.cpp
    ed3k_avail.h ed3k_avail.cpp                         # [ed3k-avail] sources of a found file over a search
    ed3k_fetch.h ed3k_fetch.cpp
    ed3k_map.cpp                                        # [maps-1] the network's map (mx/maps/ed3k_map.h)
    # [ed3k-12] the shipped node list (bootstrap.md 1 source 5), refreshed by tools/release/refresh-ed3k-nodes.sh
    ed3k.qrc
)
target_include_directories(mxnet_ed3k PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(mxnet_ed3k PUBLIC mxapi mxhash Qt6::Core Qt6::Network PRIVATE OpenSSL::SSL OpenSSL::Crypto)

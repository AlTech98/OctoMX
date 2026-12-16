// SPDX-License-Identifier: GPL-3.0-or-later
// [small-611] The path of a torrent's file as the program sees it (TorrentSnapshot, the rows' file lists). libtorrent
// knows a pad file (BEP 47) by its attribute "p" or by BitComet's name "_____padding_file_"; the program knows it by a
// ".pad" folder in its path (TorrentStore::padPath, SearchMerger::isPadFile, the Select Files window), which is the name
// libtorrent itself gives a pad file without a path. A pad file with any other path (".____padding_file/0" of older
// creators, BitComet's names) gets a ".pad" folder in front of its file name here, so that it is never listed, counted
// or offered. Its index is the torrent's, as for every file; libtorrent never writes a pad file to the disk.
#pragma once

#include <string>

#include <libtorrent/file_storage.hpp>

namespace mx::bt {

inline bool padFolderIn(const std::string &p)
{
    for (std::size_t at = p.find(".pad"); at != std::string::npos; at = p.find(".pad", at + 1)) {
        const bool before = at == 0 || p[at - 1] == '/' || p[at - 1] == '\\';
        const bool after = at + 4 < p.size() && (p[at + 4] == '/' || p[at + 4] == '\\');
        if (before && after) return true;
    }
    return false;
}

inline std::string programPath(const lt::file_storage &fs, lt::file_index_t i)
{
    std::string p = fs.file_path(i);
    if (!fs.pad_file_at(i) || padFolderIn(p)) return p;
    const std::size_t slash = p.find_last_of("/\\");
    const char sep = slash == std::string::npos ? '/' : p[slash];
    const std::size_t name = slash == std::string::npos ? 0 : slash + 1;
    return p.insert(name, std::string(".pad") + sep);
}

} // namespace mx::bt

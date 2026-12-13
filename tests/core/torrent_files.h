// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX tests: the files of a .torrent made from a folder, in a fixed order. libtorrent's list_files gives them in the
// order the file system lists the folder (a v1 torrent keeps it): ext4 and APFS list one folder in different orders, so
// "file 0" of a test torrent was a.bin on Linux and b.bin on the Mac. The files are sorted by their path ('/' and '\'
// alike) on every system. MX_TEST_TORRENT_ORDER=reversed turns the order round (a test seam: a test that passes both
// ways does not depend on the order).
#pragma once

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <libtorrent/create_torrent.hpp>

namespace mxtest {

inline std::vector<libtorrent::create_file_entry> torrentFiles(const std::string &path)
{
    std::vector<libtorrent::create_file_entry> files = libtorrent::list_files(path);
    const auto key = [](const std::string &s) {
        std::string k = s;
        std::replace(k.begin(), k.end(), '\\', '/');
        return k;
    };
    std::stable_sort(files.begin(), files.end(),
                     [&key](const libtorrent::create_file_entry &a, const libtorrent::create_file_entry &b) { return key(a.filename) < key(b.filename); });
    const char *order = std::getenv("MX_TEST_TORRENT_ORDER");
    if (order && std::strcmp(order, "reversed") == 0)
        std::reverse(files.begin(), files.end());
    return files;
}

} // namespace mxtest

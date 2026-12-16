// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine [after2]: remove a leftover file only when its content proves it is libtorrent's own, with nothing
// able to change between the last check and the delete.
//
// One function, two halves: Windows in proven_remove_win.cpp (one handle, share mode 0, delete through that handle);
// Linux and macOS in disposer.cpp (openat, O_NOFOLLOW, unlinkat). The rule itself (a 0-byte file, or a fragment whose
// ranges match the torrent's piece hashes and whose other bytes are zero) is the caller's check, run through the
// reader on the open file.
#pragma once

#include <QtCore/QString>

#include "mx/file_identity.h"

#include <functional>

namespace mx::engine {

// Reads `len` bytes at `offset` through the open file. false on an error or a short read.
using ProvenReader = std::function<bool(qint64 offset, char *buf, qint64 len)>;

// Decides from the content. `size` is taken from the open file. true: the file is libtorrent's own and may go.
// Called for a 0-byte file too, so the rule lives in one place.
using ProvenCheck = std::function<bool(const ProvenReader &read, qint64 size)>;

struct ProvenRemoveResult {
    bool removed = false;
    QString why;   // plain ASCII for the log, no paths: why it stays, or "removed"
};

// saveRoot and path absolute; path must lie below saveRoot. The file is opened once and stays when any of these
// holds: it cannot be opened alone (open elsewhere), it is a directory, a link or reparse point, it has more than one
// hard link, a folder between saveRoot and it is a reparse point, its resolved path is not below the resolved
// saveRoot, it is read-only, it has a named data stream, it is on a network drive, its path holds a colon, its size,
// times or file ID differ after the check from before, the check says no or a read fails. Otherwise it is deleted through the open file, never by its path.
// [frag-611] origin: when given, the file must be that one (volume, file id, creation time on the open handle), else it
// stays before anything of it is read. changed: set to the change time on the open handle (FILE_BASIC_INFO.ChangeTime,
// 0 when there is none, -1 on a file system without a real one: FAT, exFAT) before the check runs
ProvenRemoveResult removeIfProven(const QString &saveRoot, const QString &path, const ProvenCheck &check,
                                  const mx::FileIdentity *origin = nullptr, qint64 *changed = nullptr);

}   // namespace mx::engine

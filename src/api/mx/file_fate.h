// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX [seed-611]: what became of a file that was noted with its size, its time and the drive it was on.
// For every record that lives as long as a file does (torrents without a row, the files of private torrents, the
// origins of a torrent's files, withheld files): such a record may go when its file is deleted or changed, never when
// its drive is only away. On doubt the answer is Away (the caller keeps the record, at most as long as it decides).
//
// The drive is noted as storageRootOf() gives it: where it is mounted and, where the system tells it without special
// rights, what it IS ("E:/|guid:\\?\Volume{...}\", "/media/user/DISK|uuid:1234-ABCD"): another stick that got the same
// letter, or another disk of the same label at the same place, is not the noted drive. A network share has no
// identity here and is told by its root alone, as is an entry noted without one (before 6.11).
//
// Changed is no proof that the content changed: a file on a FAT or exFAT drive (Windows keeps local time there) shows
// a time one hour off when summer time begins or ends, with the same size. A record that keeps a file from being
// offered must not end on Changed with the size unchanged; one that only lets a file be offered may.
#pragma once

#include <QtCore/QSet>
#include <QtCore/QString>

#include <functional>

namespace mx {

enum class FileFate {
    Same,      // there, with the noted size and time
    Changed,   // there, with another size or time (see above: a time one hour off may be summer time on FAT)
    Deleted,   // not there, and the place is: the nearest folder above it can be looked into, on the noted drive,
               // which is mounted and answers
    Away,      // not there, and the place cannot be told: the drive is not mounted, another drive is at its place, it
               // answers with nothing (a network drive whose server is gone), the path goes through a link whose
               // target is not there, the nearest folder cannot be looked into (no permission), or no drive was noted
};

// The drive's side, a seam for tests. Default: QStorageInfo, the listing of the root, the volume's identity
struct FateProbe {
    enum class Root { NotMounted, Empty, Answers };
    std::function<Root(const QString &root)> root;               // the drive mounted at this root now
    std::function<QString(const QString &path)> rootOf;          // storageRootOf() of a folder that is there
    std::function<QString(const QString &root)> identity;        // the identity of the drive at this root now ("": none)
};

// the drive a path is on now: its root ("/", "/media/user/DISK", "E:/", "//server/share") and, when the system gives
// it, "|" and its identity. Empty when the system cannot tell
QString storageRootOf(const QString &path);
// the root part of a noted drive, in one spelling: '/' separators, a drive letter upper case with its slash
// ("e:" -> "E:/"); the identity part, empty when none was noted
QString normalizedRoot(const QString &noted);
QString volumeIdentityOf(const QString &noted);

// The names in a folder, read whole: false when it cannot be listed (no folder, no permission, an error while it is
// read). "Not there" is a name that a folder that could be listed does not hold; a file that is there and cannot be
// opened or read (a lock, rights, a virus scanner, an I/O error) is never "not there"
bool folderNames(const QString &dir, QSet<QString> *names);
// What reading a file gave: Read (its bytes; an empty file that opens is read, empty), Absent (its folder was listed and
// does not hold it), Unreadable (anything else: there and not opened, a size and no bytes, a folder not listed)
enum class ReadState { Read, Absent, Unreadable };
// names: the folder's listing if the caller has it (one listing for many files), else it is listed here when needed
QByteArray readWhole(const QString &path, ReadState *state, const QSet<QString> *names = nullptr, qint64 maxSize = 64LL * 1024 * 1024);

FileFate fileFate(const QString &path, qint64 size, qint64 mtimeMs, const QString &noted);
FileFate fileFate(const QString &path, qint64 size, qint64 mtimeMs, const QString &noted, const FateProbe &probe);

} // namespace mx

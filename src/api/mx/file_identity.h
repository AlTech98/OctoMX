// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX [frag-611]: what makes a file this file and no other one, as the system tells it.
//
// Used to prove the origin of a file libtorrent made (the BitTorrent worker notes it, the disposer compares it right
// before a delete): a file replaced by a rename, a new file at the same name, an inode number used again after a
// delete all differ in it. The content is not part of it (a copy over the file in place keeps it): the content rule
// checks that.
//   Linux:   st_dev, st_ino, the birth time (statx STX_BTIME; 0 where the file system has none)
//   macOS:   st_dev, st_ino, st_birthtimespec
//   Windows: the volume serial number, FILE_ID_INFO (128 bits; else the 64-bit index), the creation time
// A link (or a reparse point) is never followed and never has an identity. fromVariant() gives an unknown identity for
// one that does not prove (proves()), also one stored before that rule.
// [net-611] restrictingFromVariant() keeps a stored identity without a birth time too (ext3, some ext4, NFS, FUSE), as a
// weak one: the volume, the inode, the size and the change time. It serves only to hold a file back (withheld files:
// never listed or offered also under another name): sameFile() and proves() are false for it, so it never allows a
// delete or proves an origin; restricts() is the comparison that takes it.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <QtCore/QVariantMap>

namespace mx {

struct FileIdentity {
    bool       known = false;
    quint64    volume = 0;    // st_dev, or the volume serial number
    QByteArray id;            // the inode (8 bytes), or the Windows file id (16 bytes)
    qint64     birth = 0;     // ns since the epoch (Windows: 100 ns since 1601); 0 when the file system gives none
    qint64     size = -1;     // when it was taken (not part of the identity)
    // [frag-611] the change time when it was taken (POSIX st_ctime in ns since the epoch; Windows ChangeTime of
    // FILE_BASIC_INFO, 100 ns since 1601); 0: none. Not part of the identity. Every write and every change of the
    // file's names, times or rights moves it, and the usual tools cannot set it back (cp -p, rsync -t and touch -r set
    // the modification time only). In a noted origin: the newest change that was libtorrent's own (Worker::lookOrigin)
    qint64     changed = 0;
    // [frag-611] Windows: the file system never gives a file ID to a second file (NTFS, ReFS; as removeIfProven
    // decides): the volume and the ID are the file, the creation time is not compared (wine gives the inode's change
    // time as the creation time). Not stored: the file system of a file does not change
    bool       idsUnique = false;
    // [frag-611] the file system keeps a real change time that no program can set back: ext2/3/4, xfs, btrfs, f2fs,
    // zfs (Linux, by statfs; not tmpfs: a write through a mapping moves no time there), APFS and HFS+ (macOS), NTFS and ReFS (Windows). FAT and exFAT keep none (Linux
    // shows the modification or creation time there), network and FUSE file systems (also ntfs-3g) and ntfs3 are not
    // trusted. false: blocks libtorrent wrote never count for this file. Not stored
    bool       ctimeTrusted = false;
    // [net-611] read back by restrictingFromVariant() without a birth time: for holding a file back only (see above)
    bool       weak = false;

    bool sameFile(const FileIdentity &o) const
    {
        return known && o.known && !weak && !o.weak && volume == o.volume && id == o.id && (birth == o.birth || idsUnique || o.idsUnique);
    }
    // [net-611] `now` (the identity of a file as it is) may be the file this one was noted of, as far as holding it back
    // goes: the same volume and inode (file ID), and the same birth time where both have one. A weak identity is taken
    // by the volume and the inode alone (an inode number is used again after a delete: such a match may hold back
    // another file, never more). Never for a delete
    bool restricts(const FileIdentity &now) const
    {
        if (!known || !now.known || volume != now.volume || id != now.id) return false;
        return weak || now.weak || birth == now.birth || idsUnique || now.idsUnique || birth == 0 || now.birth == 0;
    }
    // [frag-611] enough to prove the origin of a file. POSIX: only with a birth time; a file system without one gives
    // 0, and there an inode number is used again after a delete: no origin (the file stays, as in 6.10). Windows: the
    // volume and the file ID (removeIfProven adds the creation time where IDs are used again)
    bool proves() const
    {
#if defined(_WIN32)
        return known && !weak;
#else
        return known && !weak && birth != 0;
#endif
    }
    QVariantMap toVariant() const;
    static FileIdentity fromVariant(const QVariantMap &m);
    static FileIdentity restrictingFromVariant(const QVariantMap &m);   // [net-611]
};

// the identity of the plain file at `path` (no link followed); known false when there is none. With its change time
FileIdentity fileIdentityOf(const QString &path);
#ifdef MX_FILE_IDENTITY_TEST_HOOKS
// [frag-611] tests: every file system without birth times from now on (the seam for proves())
void setTestNoBirthTimes(bool on);
// [frag-611] tests: no file system keeps a real change time from now on (the seam for ctimeTrusted)
void setTestUntrustedChangeTimes(bool on);
bool testUntrustedChangeTimes();
#endif
#if !defined(_WIN32)
// the same of an open descriptor (POSIX)
FileIdentity fileIdentityOfFd(int fd);
#endif

} // namespace mx

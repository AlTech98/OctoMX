// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: deleting a user's files [ui-j], for good [del-611].
//
// The only place where OctoMX deletes a user's file (a download's data on request, a shared file on request).
// [del-611] From 6.11 nothing goes to the trash / Recycle Bin any more (the owner's decision, after 6.10's Recycle Bin
// refused a folder of sparse files larger than its limit): every delete is for good, so it is careful:
//   * files one by one, never a folder with what is in it: a folder goes only when it is empty (removeEmptyDir);
//   * a link is removed, never followed;
//   * with an Expect, a file goes only when it is still exactly that (size, time, link or not, and [del-611] the same
//     file by its identity, mx/file_identity.h). On Windows that is
//     looked at through the one handle that deletes it, so nothing can come between; on Linux and macOS lstat() comes
//     right before unlink(), with a moment between the two;
//   * Windows: the delete is POSIX-style where the system has it (the name goes at once, also while another program
//     holds the file open with FILE_SHARE_DELETE), else the classic one (the name goes when the last handle closes);
//     a read-only file stays (as DeleteFile and Explorer treat it), on Linux and macOS it goes as with rm -f.
//
// Test seam: MX_OS_ROOT (toolchain/env.sh sets it in every development shell; tests and scripted runs set it) marks a
// test run, and only then is g_seamHeld honoured. Nothing is put into $MX_OS_ROOT/trash any more; seamDir() stays for
// the tests' checks that nothing is.
#pragma once

#include <QtCore/QString>
#include <QtCore/QStringList>

#include "mx/file_identity.h"   // [del-611]

#include <atomic>
#include <functional>

namespace mx::trash {

// true: a test run (MX_OS_ROOT is set)
bool redirected();
// $MX_OS_ROOT/trash (empty when not a test run): 6.10 moved files there, 6.11 never does
QString seamDir();

// [del-611] what a file must still be for a delete to take it
struct Expect {
    qint64 size = -1;
    qint64 mtimeMs = 0;
    bool link = false;    // a symbolic link or junction at the path: the link goes, never its target (size, time unused)
    // which file it is (mx/file_identity.h), when known: the same volume and file ID or inode, and the same birth time
    // where one was noted (Windows: not on NTFS and ReFS, whose IDs are never used again, and where wine gives the
    // change time as the creation time). Another file at the path, also of the same size and time, stays
    FileIdentity id;
};
enum class Outcome {
    Removed,
    Gone,       // nothing there
    Changed,    // not what was expected, or a folder at the path: it stays
    Failed      // could not be removed: *error says why, *again whether a later try may take it (a file in use)
};
// One file or link, for good. expect null: whatever file or link is there (never a folder). Any thread
Outcome removeFile(const QString &path, const Expect *expect, QString *error = nullptr, bool *again = nullptr);
// An empty folder, never a link to one. false: not removed; *notEmpty: because something is (still) in it; *held:
// [own2-612] because another program has it open so that it cannot go now (Windows: a listing or a current folder
// opened without FILE_SHARE_DELETE; with MX_OS_ROOT also g_seamHeld): a later try may take it
bool removeEmptyDir(const QString &dir, bool *notEmpty = nullptr, bool *held = nullptr);
// [own3-613] a name that is still there only because what it names is being deleted (Windows: a delete without POSIX
// semantics, pending until another program's handle closes; the object cannot be opened, STATUS_DELETE_PENDING).
// Elsewhere a removed name does not stay: false; also false for a file or folder that is simply there
bool deletePending(const QString &path);

struct Result {
    QStringList deleted;     // deleted for good
    QStringList failed;      // still there (could not be deleted, or refused)
    QStringList errors;      // one line per failed path
    // [del-611] the failed paths whose delete itself failed (a file in use, for example): a later try may take them.
    // Not here: a refused path (a root, a relative path, a folder) or a read-only file
    QStringList again;
    int changed = 0;         // paths not taken because they were not what was expected (they stay, not failed)
    bool ok() const { return failed.isEmpty(); }
};
// Each path deleted for good by removeFile() without expectations. A path that is gone counts as neither. Refuses "/",
// drive roots, empty or relative paths, and a folder (a folder goes only empty, by removeEmptyDir()). stop (may be
// null): once set, the paths not done yet stay and are not reported.
Result removeAll(const QStringList &paths, const std::atomic<bool> *stop = nullptr);

// [del-611] why a path is held, for a diagnosis (removeFile's error already names the file and the code): on Windows
// whether it can be opened for deletion now, with the system's error code ("Windows error 32: ..."; a folder: the
// first file below it that cannot, at most 20,000 looked at); elsewhere empty. Any thread
QString heldReason(const QString &path);

// [del-611] tests, honoured only with MX_OS_ROOT: a path for which this returns a reason is not deleted (as a file open
// without FILE_SHARE_DELETE on Windows); the reason is the error, and a later try may take it
extern std::function<QString(const QString &path)> g_seamHeld;

// Bytes of a file, or of every file below a folder (links not followed); *files = their number.
qint64 sizeOnDisk(const QString &path, int *files = nullptr);
// [del-611] what a file really takes on its drive (a sparse file: only what was written; a link: 0); the space its
// delete frees. A folder: every file below it (links not followed)
qint64 allocatedSize(const QString &path);

// [del-611] The safe walk of a folder of OctoMX's own (a stream cache, a preview, a stage of the update), for reading
// what is in it and for deleting it. QDir::removeRecursively() and QDirIterator enter a junction on Windows and empty
// what it leads to; this walk enters only a real folder on the same drive: never a symbolic link, a junction or a
// mounted folder (any reparse point that names another place), never another drive (Linux, macOS: another device or a
// bind mount). What is not entered stays, with all that is behind it, and so do the folders above it.
struct TreeEntry {
    QString rel;          // below the top, with '/' ("a/b.part")
    bool dir = false;     // a folder that the walk enters
    bool link = false;    // a symbolic link (to a file or a folder) or a junction: never followed
    bool foreign = false; // a folder that is not entered and never removed: a link to a folder, a junction, a mount
                          // point, another drive
    bool special = false; // neither a file nor a folder (a pipe, a device): never taken
    qint64 size = -1;
    qint64 mtimeMs = 0;
};
struct TreeListing {
    bool ok = false;          // false: the top is not there, is a link or a junction, or is a root
    QList<TreeEntry> entries; // every entry, folders before what is in them
    int notEntered = 0;       // folders not entered (links, junctions, mounts, other drives)
};
TreeListing listTree(const QString &top);

struct TreeOutcome {
    int removed = 0;          // files and links deleted
    int kept = 0;             // entries left: refused by accept, not entered, changed since the listing, or failed
    int dirsRemoved = 0;      // folders removed (the top too)
    bool topRemoved = false;
    bool again = false;       // a delete failed that a later try may take (a file in use)
    QStringList errors;       // removeFile()'s errors (the file and the system's code)
};
// Deletes for good, walking as listTree(): each file or link (the link, never what it leads to) for which accept says
// yes (every one when accept is empty), only while its folder still lies, links resolved, below the top; then every
// folder that is empty afterwards and that accept takes (folders too are asked, with dir set), the deepest first, and
// the top itself when removeTop is set and it is empty. readOnlyToo: a read-only file is made writable first (Windows;
// for OctoMX's own files only, as the folders of the update: removeFile() leaves a read-only file alone). Any thread
TreeOutcome removeTree(const QString &top, const std::function<bool(const TreeEntry &)> &accept = {}, bool removeTop = true,
                       bool readOnlyToo = false);

} // namespace mx::trash

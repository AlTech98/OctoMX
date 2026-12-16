// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI [ui-j]: Shared Files ▸ Delete File... / Delete Folder...: what may be deleted, and the
// question. Pure functions over a Context (the page fills it from the core), so every refusal is
// tested without a window.
//
// Never deleted (the whole selection is refused, with the reason):
//   * anything outside the shared folders, or reached through a link that leads out of them;
//   * the incoming folder itself (files in it may go), a folder that contains it; the incomplete
//     folder, anything in it or a folder that contains it;
//   * the profile folder or the program folder, anything in them or a folder that contains them;
//   * the data of a download that is still in the Transfers list and not finished, or a torrent
//     that is seeding (remove it on the Transfers page: it can delete its file too);
//   * a file being uploaded right now (cancel that upload first, or wait until it ends).
//
// [del-611] Deleted for good (nothing goes to the trash any more), file by file: a file row its file; a folder row only
// the files the list shows in it and below it (Item::shown), each only as it was when the question was made (size,
// time, link or not); then the folders below it, and it, when they are empty. Whatever else is in the folder (hidden,
// not read yet, left out by the filter, put there later) stays, and so does the folder then.
// [del-611] A folder is never entered through a link: a symbolic link, a junction or a mounted folder (Windows), or a
// mount of another drive or a bind mount below the chosen folder (Linux, macOS) stays as it is, with all that is behind
// it (a log line counts them). Right before its delete each file's folder must still lie, links resolved, below the
// chosen folder. A file the user chose by itself goes (the link itself where it is one). The library's scan is not
// changed by this: people share through junctions on purpose.
#pragma once

#include <QtCore/QList>
#include <QtCore/QStringList>

#include <functional>

#include "mx/file_identity.h"
#include "ui/dialogs/remove_dialogs.h"

namespace mx::ui::shdel {

struct Item {
    QString path;
    bool folder = false;
    QStringList shown = {}; // [del-611] a folder: the files the list shows in it and below it (only these go)
};

struct Busy {               // data a download or an upload holds right now
    QString path;           // a file or folder (empty: matched by name and size)
    QString name;           // for the message: the download's name / the uploaded file
    qint64 size = -1;       // uploads without a path: the file's size
    QString who;            // uploads: the user
    bool upload = false;
};

struct Context {
    QStringList roots;          // the shared folders (the ones added with Share Folder)
    QString incoming, incomplete, profile, program;
    QList<Busy> busy;           // unfinished downloads, seeding torrents, active uploads
};

struct Target {               // [del-611] a file that goes, as it was when it was looked at
    QString path;
    qint64 size = -1;
    qint64 mtimeMs = 0;
    bool link = false;
    mx::FileIdentity id;      // [del-611] which file it was (one put in its place with the same size and time stays)
    QString within;           // found in a chosen folder: that folder, links resolved (empty: a file chosen by itself)
};

struct Plan {
    QStringList paths;          // what was chosen (nothing below another one of them)
    QStringList roots;          // the shared roots among them: their share is removed too
    QList<Target> targets;      // [del-611] the files that go
    QStringList dirs;           // [del-611] the chosen folders and the folders below them: removed when empty after the
                                // delete took files in or below them, deepest first
    int others = 0;             // [del-611] files below the chosen folders that the list does not show: they stay
    int linked = 0;             // [del-611] folders below them that are links, junctions or mounts: not entered, they stay
    int files = 0;              // targets.size()
    qint64 bytes = 0;           // what they take on the disk
    QString refusal;            // not empty: nothing is deleted, this says why
};

Plan plan(const QList<Item> &items, const Context &ctx);
DeleteTexts texts(const QList<Item> &items, const Plan &p);

// [del-611] the delete itself: each target only when it is still as it was, then the empty folders
struct Outcome {
    QStringList deleted, failed, errors;
    int changed = 0;            // targets not taken: not what they were
    QStringList removedDirs;
};
Outcome run(const Plan &p);

// [del-611] tests, honoured only in a test run (MX_OS_ROOT): a folder for which this returns true is treated as a
// junction (wine cannot make one)
extern std::function<bool(const QString &dir)> g_seamLinkedDir;

} // namespace mx::ui::shdel

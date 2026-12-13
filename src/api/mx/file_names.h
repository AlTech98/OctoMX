// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] The names a download can be renamed to (issue #43), one set of rules for the window, the
// core and the local API.
//
// A new name is one name: never a folder or a path (rename, not move). The rules are the ones of
// Windows on every system, so a renamed file can be copied to any disk and shared with any client:
//   * repaired (the user sees the repaired name before it is used): the characters < > : " | ? * \x00-\x1f
//     become "_", leading and trailing spaces and trailing dots go, a reserved device name (CON, PRN,
//     AUX, NUL, COM1 to COM9, LPT1 to LPT9, with or without an extension) gets "_" after its base, a
//     name longer than 255 characters (or 255 bytes in UTF-8) is cut before its extension;
//   * refused: an empty name, "." or "..", a name with "/" or "\" (another folder), a name of the form
//     OctoMX or libtorrent give their own working files beside the downloads (Ours: "*.part",
//     "*.part.moving", "*.renaming", ".*.octomx-copy", "*.parts", "*.part.met", "*.!mx"), so that a
//     renamed file can never be taken for one of them.
// What depends on the disk (the folder, an existing file, a path that gets too long, a disk that does
// not tell upper and lower case apart) is checked by checkTarget().
#pragma once

#include <QtCore/QString>
#include <QtCore/QStringList>

namespace mx::names {

enum class Problem {
    None = 0,
    Empty,          // nothing left of the name
    Dots,           // "." or ".."
    Folder,         // holds "/" or "\": another folder
    Repaired,       // usable as repaired() gives it (characters, spaces, dots, reserved name, length)
    Unchanged,      // the same name as now
    Exists,         // a file or folder of that name is there already
    CaseOnly,       // only upper / lower case changes on a disk that does not tell them apart
    PathTooLong,    // the new path would be longer than the system takes
    Ours,           // the form of a working file of OctoMX or libtorrent (see above)
    Taken,          // another download uses that name in the folder (its file or folder, now or when it is done)
};

// The name as the rules above make it (trimmed, characters replaced, reserved names, length). Does not
// remove "/" or "\": a name with them is refused (problem()).
QString repaired(const QString &name);
// The first problem of the name itself (not of the disk): None, Empty, Dots, Folder, Ours or Repaired.
Problem problem(const QString &name);
// The longest name allowed (characters, and bytes in UTF-8)
constexpr int kMaxNameChars = 255;
constexpr int kMaxNameBytes = 255;
// The longest path the system takes (Windows: 259 characters; elsewhere 4095 bytes)
int maxPathLength();
int pathLength(const QString &path);   // in the unit of maxPathLength()

// Does the disk of `dir` tell "A" and "a" apart? (Linux: usually yes; Windows and macOS: usually no.)
// Decided by looking at a name that exists in dir in the other case; `sample` is such a name (an
// existing file or folder there), else the folder itself is used.
bool caseSensitiveAt(const QString &dir, const QString &sample = QString());

// Renaming `oldName` to `newName` in `dir` (newName already repaired): Unchanged, CaseOnly (only the
// case changes and the disk does not tell it apart), Exists (another file or folder of that name),
// PathTooLong (the longest of `longestInside` + the new name does not fit: for a folder, the longest
// path below it relative to the folder, else empty) or None.
Problem checkTarget(const QString &dir, const QString &oldName, const QString &newName, const QString &longestInside = QString());

// A free name in dir after the pattern "name (2).ext", "name (3).ext", ... (for the question "a file
// of that name exists"). `taken` are names that count as taken although they are not on the disk.
QString freeName(const QString &dir, const QString &name, const QStringList &taken = {});

// A plain English sentence for a problem (the core's messages; the window has its own translated ones)
QString problemText(Problem p, const QString &name);

// The key two names of one folder are compared by when "is it taken?" is asked: Unicode NFC (Linux
// keeps "e" + U+0301 and U+00E9 as two names, macOS and Windows take them for one), lower case where
// the disk does not tell case apart.
QString sameNameKey(const QString &name, bool caseSensitive);

// Rename (or move on one volume) `from` to `to` and never replace what is at `to`, atomically: Linux
// renameat2(RENAME_NOREPLACE), where the file system lacks it link() + unlink() (a file) or a new empty
// folder that the rename takes (a folder), then a placeholder created with O_EXCL; macOS
// renamex_np(RENAME_EXCL); Windows MoveFileExW without MOVEFILE_REPLACE_EXISTING. Never a copy: another
// volume is an error (OtherVolume).
enum class MoveResult { Done = 0, Exists, Denied, ReadOnly, Full, Missing, OtherVolume, Failed };
MoveResult renameNoReplace(const QString &from, const QString &to, QString *systemText = nullptr);
// "access denied (the file may be open in another program, or the folder is read-only)" and so on
QString moveResultText(MoveResult r, const QString &systemText = QString());

} // namespace mx::names

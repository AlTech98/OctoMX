// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine [del-611]: the note OctoMX writes into a folder that it makes inside a folder the user chose (a stream
// cache in <incomplete>/Streams/<id>, a preview in <incomplete>/Preview/<id>). The incomplete folder can be any folder
// (Downloads, Videos): a clean-up never goes by a name alone. It takes a folder only when its name is a download id of
// the form newDownloadId() makes AND its note says it is OctoMX's (or, for a folder of 6.10, which has no note, when what
// is in it is only what OctoMX writes there); and of it only what OctoMX wrote: of a stream cache its part file, libtorrent's
// part file and the files of its torrent (as the note names them too), of a preview the files the note names. In doubt it
// stays.
#pragma once

#include <QtCore/QHash>
#include <QtCore/QString>

#include "mx/file_identity.h"
#include "mx/trash.h"

#include <functional>

namespace mx::engine::ownnote {

// the note's file name in the folder
QString fileName();

struct Note {
    bool ok = false;     // read and of OctoMX's form
    QString kind;        // "stream cache", "kept download" or "preview"
    QString id;          // the download id the folder was made for (its name)
    QString torrent;     // a stream cache: the torrent the stream took (its info hash, hex), when known
    QHash<QString, FileIdentity> files;   // a preview: the files made in it (name -> identity; unknown until made); a
                                          // stream cache: the files of its torrent (relative paths, no identity)
};

// d + 16 lowercase hex digits, as newDownloadId() makes it
bool isDownloadId(const QString &name);
// The note of the folder: ok only for a regular file (never a link) of at most 64 KiB in OctoMX's form
Note read(const QString &dir);
// Written atomically. false: not written
bool write(const QString &dir, const Note &n);

// The folder's files that accept takes, by the safe walk (mx::trash::removeTree: no link, junction, mount or other
// drive is entered or followed), then its note when nothing else is left in it, then the folder itself. accept is never
// asked about the note
trash::TreeOutcome removeOwn(const QString &dir, const std::function<bool(const trash::TreeEntry &)> &accept);

inline QString kindStream() { return QStringLiteral("stream cache"); }
inline QString kindPreview() { return QStringLiteral("preview"); }
// a stream cache whose stream was kept as a download (Download::endStream): never cleaned as a cache any more (its
// download may complete in it); only the note and empty folders go, once nothing else is in it
inline QString kindKept() { return QStringLiteral("kept download"); }

}   // namespace mx::engine::ownnote

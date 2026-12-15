// SPDX-License-Identifier: GPL-3.0-or-later
// [share-gnut] What Gnutella did with one shared file in this session, and whether the search table (QRP)
// our ultrapeers hold has it. Small values the plugin hands out (GnutellaPlugin::fileTrace(), qrpReach());
// times are seconds since the epoch, 0 = never. Nothing here is kept across a restart.
#pragma once

#include <QtCore/QString>
#include <QtCore/QtGlobal>

namespace mx::gnut {

struct FileTrace {
    quint32 hitsSent = 0;    qint64 lastHit = 0;      // results in query hits that left on an ultrapeer link
    quint32 pushes = 0;      qint64 lastPush = 0;     // PUSH messages naming it (by index) that we dialled back
    quint32 gets = 0;        qint64 lastGet = 0;      // HTTP requests for it (by hash or by index; also THEX)
    qint64 bytesUp = 0;      qint64 lastUpload = 0;   // bytes of it written to downloaders
    quint32 qrpGeneration = 0;                         // the generation of our table it entered (QrpReach)
};

// "In the search table sent to `sentTo` of `ultrapeers` ultrapeers": a connected ultrapeer has the file
// when the last table we sent it is of the file's generation or later (a table is always sent whole, and
// a file that leaves the list leaves its trace too).
struct QrpReach {
    int sentTo = 0;
    int ultrapeers = 0;          // connected now
    qint64 firstSentAt = 0;      // the earliest and the latest of those tables (s since the epoch)
    qint64 lastSentAt = 0;
    quint32 generation = 0;      // of the table now (it grows when the table's content changes)
    quint32 fileGeneration = 0;  // the file's; 0 = not shared on Gnutella (no SHA-1, size 0, not in the list)
};

// One ultrapeer link's table: when it was sent and of which generation
struct QrpLink {
    QString ultrapeer;           // the link's id (address); for the program, not for the log
    qint64 sentAt = 0;
    quint32 generation = 0;
};

enum class FileEvent { Hit, Push, Get };

} // namespace mx::gnut

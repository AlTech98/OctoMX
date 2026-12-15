// SPDX-License-Identifier: GPL-3.0-or-later
// [share-gnut] What the program counts about sharing on Soulseek: for the log, the tests and a later view of what is
// published. Small structs a plugin can hand out; times are milliseconds since the epoch, 0 = never.
#pragma once

#include <QtCore/QtGlobal>

namespace mx::slsk {

// the share counts the server has from us (SharedFoldersFiles)
struct ShareCountsTrace {
    qint64 sentAt = 0;
    quint32 folders = 0, files = 0;
    int times = 0;                     // sent since the start
};

// one shared file
struct FileTrace {
    int searchesMatched = 0;           // searches of others it was in the answer to
    int answersDelivered = 0;          // of those, answers that went out to the user
    int answersLost = 0;               // no connection to the user: the answer did not go out
    qint64 lastMatch = 0;
    int uploadsStarted = 0;            // the downloader named the first byte: bytes went out
    int uploadsCompleted = 0;
    qint64 bytesUp = 0;
    qint64 lastUpload = 0;
};

// the searches of others we answered or not (the searches seen are counted elsewhere: incomingSearches)
struct AnswerStats {
    int matched = 0;                   // searches with files of ours in the answer
    int delivered = 0;
    int lost = 0;                      // the user could not be reached, or we were logged out first
    int busy = 0;                      // not looked at: too many answers at once or too fast
};

} // namespace mx::slsk

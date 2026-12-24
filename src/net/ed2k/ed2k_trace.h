// SPDX-License-Identifier: GPL-3.0-or-later
// [share-ed2k] point 4: what became of the steps of an eD2k upload, counted. Ed2kCore holds one UploadTrace and
// Ed2kPlugin hands it out (uploadTrace()); each step also leaves one log line, which names a file by the first 8
// characters of its hash (shortHash) and a client by nothing at all: no name, path, address or whole hash.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QDateTime>
#include <QtCore/QHash>
#include <QtCore/QString>

namespace mx::ed2k {

// requests, sessions and bytes of one file or of all; the times are the wall clock in ms since the epoch (0: never)
struct UploadCounts {
    quint64 requests = 0;        // a client asked for the file (OP_REQUESTFILENAME, OP_SETREQFILEID, OP_MULTIPACKET)
    quint64 sessions = 0;        // upload sessions started
    quint64 bytes = 0;           // payload sent
    qint64 lastRequestMs = 0;
    qint64 lastSessionMs = 0;
    qint64 lastBytesMs = 0;
};

struct UploadTrace {
    UploadCounts total;
    QHash<QByteArray, UploadCounts> perFile;   // by eD2k file hash (16 bytes)
    // the steps, each once when it happens
    quint64 callbackRequests = 0;    // the server asked us to connect to someone (OP_CALLBACKREQUESTED)
    quint64 callbackConnected = 0;   // a connection made for a callback (server, direct or Kad buddy) said hello
    quint64 callbackFailed = 0;      // ... ended before that
    quint64 handshakes = 0;          // hellos with a client that connected to us or that we called back
    quint64 fileRequests = 0;
    quint64 fileNotFound = 0;        // answered OP_FILEREQANSNOFIL (not shared, gone)
    quint64 hashsetsAnswered = 0;
    quint64 hashsetsRefused = 0;
    quint64 aichAnswered = 0;        // [aich-615] OP_AICHANSWER with the recovery data of a part
    quint64 aichRefused = 0;         // ... refused (eMule's "not available" answer, or a request of a wrong size)
    quint64 queueRanks = 0;          // a client queued, its rank told
    quint64 uploadsStarted = 0;
    quint64 uploadsEnded = 0;
    quint64 sourceAnswers = 0;       // [share-ed2k] 1b OP_ANSWERSOURCES(2) sent
    quint64 serverRejects = 0;       // OP_REJECT of the server

    static qint64 now() { return QDateTime::currentMSecsSinceEpoch(); }
    UploadCounts &file(const QByteArray &hash) { return perFile[hash]; }
    void request(const QByteArray &hash)
    {
        ++fileRequests;
        const qint64 t = now();
        for (UploadCounts *c : {&total, &file(hash)}) { ++c->requests; c->lastRequestMs = t; }
    }
    void session(const QByteArray &hash)
    {
        ++uploadsStarted;
        const qint64 t = now();
        for (UploadCounts *c : {&total, &file(hash)}) { ++c->sessions; c->lastSessionMs = t; }
    }
    void sent(const QByteArray &hash, qint64 n)
    {
        if (n <= 0) return;
        const qint64 t = now();
        for (UploadCounts *c : {&total, &file(hash)}) { c->bytes += quint64(n); c->lastBytesMs = t; }
    }
};

inline QString shortHash(const QByteArray &hash) { return QString::fromLatin1(hash.toHex().left(8)); }

} // namespace mx::ed2k

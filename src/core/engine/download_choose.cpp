// SPDX-License-Identifier: GPL-3.0-or-later
// [ask-files] OctoMX engine: the user chooses the files of a torrent of several files before any of its data comes
// (the owner: "otherwise the user starts a 100 GB transfer without knowing what's inside"). A download asked for
// with DownloadRequest::askFiles:
//   1. fetches only the torrent's file list: the backend is told to want no file of it ({-1}, which holds a magnet
//      link's files at priority 0 from the add: Worker::holdForNames, then wantedPriorities), the other networks'
//      sources, the search by hash and the search by name and size wait (askHolds());
//   2. at the list: a torrent of one file downloads at once; one of several waits (choosingFiles() 2): its torrent
//      is paused and wants nothing, the row holds no place in the queue (wantsToRun() is false), the engine tells
//      the window (TransferService::filesToChoose);
//   3. the choice (TransferService::setWantedFiles) is what it wants; it then runs as any download.
// Kept over a restart and a crash (the engine state "askFiles"; the backend keeps the empty wish with the torrent).
#include "core/engine/download.h"

#include "core/engine/torrent_store.h"
#include "core/log.h"
#include "mx/log_text.h"

namespace mx::engine {

void Download::askForFiles()
{
    m_askFiles = 1;
    m_askListSinceMs = 0;
    qCInfo(lcEngine) << m_rec.id << "fetches only the file list of its torrent: the user chooses the files first";
}

void Download::fileListArrived(int realFiles)
{
    if (m_askFiles != 1 && m_askFiles != 3) return;
    TorrentBackend *be = m_host->backend();
    if (realFiles <= 1 || m_askFiles == 3) {   // 3: every file was chosen before the list came
        // one file: there is nothing to choose, it downloads now (sources and searches start as for any download)
        m_askFiles = 0;
        qCInfo(lcEngine) << m_rec.id << "the torrent holds one file: it downloads without asking";
        noteEverWanted(m_rec.wantedFiles);   // [after2] the add named none
        if (be && m_torrent) be->setWantedFiles(m_torrentId, wantedNow());
        persist(true);
        if (m_active) {
            findSources(true);
            lookupHashLinks();
            openMoreSources();
        }
        markDirty(true);
        return;
    }
    m_askFiles = 2;
    qCInfo(lcEngine) << m_rec.id << "the file list has" << realFiles << "files: it waits for the user's choice";
    if (be && !m_torrentId.isEmpty()) {
        be->setWantedFiles(m_torrentId, {-1});   // as it was added; also for a torrent that was in the session before
        be->pauseTorrent(m_torrentId);
    }
    persist(true);
    updateStatus();
    m_host->filesToChoose(this, {});   // the engine takes it out of the queue (wantsToRun) and tells the window
}

bool Download::takeChoice(const QList<int> &idxIn)
{
    if (!m_askFiles) return false;
    // the files of the list (BundleFile::index, never a pad file): an empty choice is every file
    QList<int> all;
    for (const BundleFile &f : std::as_const(m_rec.files))
        if (f.index >= 0) all << f.index;
    QList<int> idx;
    for (int i : idxIn)
        if (i >= 0 && (all.isEmpty() || all.contains(i)) && !idx.contains(i)) idx << i;
    std::sort(idx.begin(), idx.end());
    std::sort(all.begin(), all.end());
    const bool every = idxIn.isEmpty() || (!all.isEmpty() && idx == all);
    if (!every && idx.isEmpty()) return true;   // nothing valid chosen: it keeps waiting
    const int was = m_askFiles;
    if (was == 3) return true;   // every file is chosen already: given at the list
    if (was == 1 && every && all.isEmpty()) {
        // every file, before the list: the backend's wish can only name files it knows, so it is given at the list
        // (kept as 3 over a restart: the backend holds the empty wish of the add until then)
        m_askFiles = 3;
        qCInfo(lcEngine) << m_rec.id << "files chosen before its file list came: every file, given when the list is here";
        persist(true);
        markDirty(true);
        updateStatus();
        return true;
    }
    m_askFiles = 0;
    m_rec.wantedFiles = every ? QList<int>() : idx;
    noteEverWanted(m_rec.wantedFiles);   // [after2] the add named none: without it what is unticked later was "never wanted"
    for (BundleFile &f : m_rec.files) f.wanted = every || idx.contains(f.index);
    qCInfo(lcEngine) << m_rec.id << "files chosen:" << (every ? QStringLiteral("every file") : QStringLiteral("%1 of %2").arg(idx.size()).arg(all.size()))
                     << (was == 1 ? "(before its file list came)" : "");
    TorrentBackend *be = m_host->backend();
    if (be && !m_torrentId.isEmpty() && be->torrents().contains(m_torrentId)) {
        // the backend's list is explicit (an empty one there wants nothing): every file one by one
        be->setWantedFiles(m_torrentId, every ? (all.isEmpty() ? wantedNow() : all) : idx);
    }
    persist(true);
    markDirty(true);
    updateStatus();
    m_host->finished(this);   // → rebalance: it takes its place in the queue now (a paused one stays paused)
    if (m_existStage == 1) lookExisting();   // [ask-612] the files chosen: are some of them in its folder already?
    return true;
}

void Download::holdForChoice()
{
    if (m_askFiles != 2) return;
    TorrentBackend *be = m_host->backend();
    if (!be || m_torrentId.isEmpty() || !be->torrents().contains(m_torrentId)) return;
    be->setWantedFiles(m_torrentId, {-1});
    be->pauseTorrent(m_torrentId);
}

} // namespace mx::engine

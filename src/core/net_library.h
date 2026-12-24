// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX core: [net-611] the library as one network sees it (gate G2 of docs/status/net-611.md).
//
// Every network plugin gets one of these as PluginContext::library instead of the Library itself, so that no request
// of another user (by hash, by a hash set, a read, a running download's ranges) reaches a file of a folder switched off
// for that network (mx/folder_nets.h). A copy of the same content in a folder that is on is served instead. The lists
// a network publishes are filtered too (NetworkManager::setSharedFiles, gate G1); this view is what holds also for a
// request about a file the asker knew before, and in the moment between a change and the next list.
// eD2k and Kad share one view (one Ed2kCore serves both). Thread-safe like the Library.
#pragma once

#include "core/library.h"
#include "mx/folder_nets.h"

namespace mx {

class NetLibrary : public LibraryAccess {
public:
    NetLibrary(Library *lib, Net net) : m_lib(lib), m_deny(FolderNets::bit(net)) {}
    quint32 deny() const { return m_deny; }
    Library *library() const { return m_lib; }

    QList<SharedFile> sharedFiles() const override { return m_lib->sharedFilesFor(m_deny); }
    bool findByHash(const FileHashes &h, SharedFile *out) const override { return m_lib->findByHashFor(h, out, m_deny); }
    QByteArray read(const FileHashes &h, qint64 offset, qint64 length) override { return m_lib->readFor(h, offset, length, m_deny); }
    QList<QByteArray> ed2kPartHashes(const FileHashes &h) const override { return m_lib->ed2kPartHashesFor(h, m_deny); }
    QList<QByteArray> aichPartHashes(const FileHashes &h) const override { return m_lib->aichPartHashesFor(h, m_deny); }   // [aich-615]
    bool partialRanges(const FileHashes &h, QList<QPair<qint64, qint64>> *have) const override
    {
        return m_lib->partialRangesFor(h, have, m_deny);
    }
    QList<SharedFile> partialShares() const override { return m_lib->partialSharesFor(m_deny); }
    std::shared_ptr<HashGate> hashGate() const override { return m_lib->hashGate(); }
    QStringList sharedFolderPaths() const override { return m_lib->sharedFolderPaths(); }
    bool offHere(const FileHashes &h) const override { return m_lib->offHereFor(h, m_deny); }
    bool scanComplete() const override { return m_lib->scanComplete(); }          // [audit-611]
    QList<SharedFile> awayFiles() const override { return m_lib->awayFiles(); }
    FolderNets folderNets() const override { return m_lib->folderNets(); }   // [net-611] G4
    bool heldForDownload(const QString &path) const override { return m_lib->heldForDownload(path); }   // [mine-614b]

private:
    Library *m_lib;
    quint32 m_deny;
};

} // namespace mx

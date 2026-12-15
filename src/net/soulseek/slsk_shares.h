// SPDX-License-Identifier: GPL-3.0-or-later
// Soulseek: the shared files as other users see them. A file is only ever found by the virtual path
// this list gave it ("OctoMX\<folder>\<name>"), so a request can never name a path on the disk.
// Built and searched on a worker thread, never changed afterwards: the plugin holds it as a
// shared_ptr<const ShareIndex> and replaces it as a whole.
#pragma once

#include "slsk_proto.h"

#include <QtCore/QHash>
#include <QtCore/QVector>

namespace mx::slsk {

class ShareIndex {
public:
    struct Entry { QString path; mx::SharedFile file; };   // path: the virtual one

    // Files without a known hash are left out. The paths depend on the files alone, never on their
    // order: folders of the same name get a suffix made from the folder itself (with `salt`, so it
    // tells nothing about the path on the disk).
    // [share-gnut] `roots`: the shared folders. A file under one is "OctoMX\<shared folder>\<folders below
    // it>\<name>", as other Soulseek programs name a file by its place below the folder shared, so that a
    // search for a higher folder (an artist above the album) finds it and the result shows why. Without a
    // root (none known, or the file is under none) it is "OctoMX\<its folder>\<name>" as before; that
    // older name of a file still finds it (find()) while it means one file only.
    void set(QList<mx::SharedFile> files, const QByteArray &salt = QByteArray(), const QStringList &roots = {});
    int files() const { return int(m_entries.size()); }
    int folders() const { return int(m_folders.size()); }
    // null: not shared. A folder is also known by the name it had, or will have, with or without another
    // folder of that name (the list others saw may be older), as long as that means one file only
    const Entry *find(const QString &path) const;
    const Entry *findFile(const QString &localPath) const;
    // [share-gnut] a file left out because another file has its virtual path: that path (else empty)
    QString takenPath(const QString &localPath) const { return m_taken.value(localPath); }
    // Could anything match? Looks the words up and nothing more (most searches of others end here)
    bool mayMatch(const QString &terms) const;
    // Search terms as another user typed them: all words, "-word" = not this one; nothing for terms
    // shorter than three letters in all. excluded = phrases the server does not allow in answers.
    QList<const Entry *> search(const QString &terms, int max, const QStringList &excluded) const;
    QByteArray sharesMessage() const;                      // body of SharesResponse (compressed)
    QByteArray folderMessage(quint32 token, const QString &folder) const;

private:
    using Lists = QList<const QVector<int> *>;
    bool lookUp(const QString &terms, Lists *want, Lists *without) const;

    QVector<Entry> m_entries;
    QHash<QString, int> m_byPath, m_byFile;
    QHash<QString, QVector<int>> m_words;
    QList<QPair<QString, QVector<int>>> m_folders;         // virtual folder -> its files
    QHash<QString, int> m_folderIndex;
    QHash<QString, QStringList> m_otherNames;              // of folders -> the names they have now
    QHash<QString, QString> m_taken;                       // [share-gnut] local path -> the virtual path another file has
};

} // namespace mx::slsk

// SPDX-License-Identifier: GPL-3.0-or-later
#include "slsk_shares.h"

#include <QtCore/QFileInfo>
#include <QtCore/QDir>
#include <QtCore/QCryptographicHash>

#include <algorithm>

namespace mx::slsk {

namespace {
constexpr int kMaxWanted = 12, kMaxWithout = 10;   // more words make no search better, only slower
}

void ShareIndex::set(QList<mx::SharedFile> files, const QByteArray &salt, const QStringList &rootsIn)
{
    m_entries.clear();
    m_byPath.clear();
    m_byFile.clear();
    m_words.clear();
    m_folders.clear();
    m_folderIndex.clear();
    m_otherNames.clear();
    m_taken.clear();
    files.erase(std::remove_if(files.begin(), files.end(), [](const mx::SharedFile &f) {   // the library reads by hash
        return f.path.isEmpty() || f.size <= 0 || f.hashes.isEmpty();
    }), files.end());
    std::sort(files.begin(), files.end(), [](const mx::SharedFile &a, const mx::SharedFile &b) { return a.path < b.path; });

    auto part = [](QString d) {
        d.remove(QLatin1Char('\\'));
        return d.isEmpty() ? QStringLiteral("Files") : d;
    };
    auto dirName = [&part](const QString &local) { return part(QDir(local).dirName()); };
    // [share-gnut] the deepest shared folder a local folder is in (or at)
    QStringList roots;
    for (const QString &r : rootsIn) {
        QString c = QDir::fromNativeSeparators(r);
        while (c.size() > 1 && c.endsWith(QLatin1Char('/'))) c.chop(1);
        if (!c.isEmpty()) roots << c;
    }
    std::sort(roots.begin(), roots.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
    auto virtualFolder = [&](const QString &localIn) {
        const QString local = QDir::fromNativeSeparators(localIn);
        for (const QString &r : std::as_const(roots)) {
            if (local != r && !local.startsWith(r.endsWith(QLatin1Char('/')) ? r : r + QLatin1Char('/'))) continue;
            QStringList parts{dirName(r)};
            const QString below = local.mid(r.size());
            for (const QString &x : below.split(QLatin1Char('/'), Qt::SkipEmptyParts)) parts << part(x);
            return QStringLiteral("OctoMX\\") + parts.join(QLatin1Char('\\'));
        }
        return QStringLiteral("OctoMX\\") + dirName(local);   // under no shared folder known: its own folder
    };
    // two folders of the same name ("Live" of two artists) stay two folders for the others
    QHash<QString, int> named;             // virtual name -> how many local folders want it
    QString last;
    for (const mx::SharedFile &f : std::as_const(files)) {
        const QString local = QFileInfo(f.path).path();
        if (local == last) continue;
        last = local;
        if (!m_folderIndex.contains(local)) {   // (used as a set here: a folder's files need not be neighbours)
            m_folderIndex.insert(local, 0);
            ++named[virtualFolder(local)];
        }
    }
    m_folderIndex.clear();
    QHash<QString, QString> folderOf;      // local folder -> virtual folder
    for (const mx::SharedFile &f : std::as_const(files)) {
        const QFileInfo fi(f.path);
        const QString local = fi.path();
        QString folder = folderOf.value(local);
        if (folder.isEmpty()) {
            const QString plain = virtualFolder(local);
            const QByteArray h = QCryptographicHash::hash(salt + local.toUtf8(), QCryptographicHash::Sha256).toHex();
            const QString suffix = QStringLiteral(" (%1)").arg(QString::fromLatin1(h.left(6)));
            const QString own = plain + suffix;
            const bool shared = named.value(plain) > 1;
            folder = shared ? own : plain;
            m_otherNames[shared ? plain : own] << folder;
            // [share-gnut] the name it had before folders below the shared one were part of it
            const QString older = QStringLiteral("OctoMX\\") + dirName(local);
            if (older != plain) {
                m_otherNames[older] << folder;
                m_otherNames[older + suffix] << folder;
            }
            folderOf.insert(local, folder);
        }
        QString name = f.name.isEmpty() ? fi.fileName() : f.name;
        name.replace(QLatin1Char('\\'), QLatin1Char('_')).replace(QLatin1Char('/'), QLatin1Char('_'));
        const QString path = folder + QLatin1Char('\\') + name;
        if (m_byPath.contains(path)) { m_taken.insert(f.path, path); continue; }
        const int i = int(m_entries.size());
        m_entries << Entry{path, f};
        m_byPath.insert(path, i);
        m_byFile.insert(f.path, i);
        auto fit = m_folderIndex.constFind(folder);
        if (fit == m_folderIndex.constEnd()) {
            fit = m_folderIndex.insert(folder, int(m_folders.size()));
            m_folders << qMakePair(folder, QVector<int>());
        }
        m_folders[*fit].second << i;
        // "OctoMX" is in every path: not a word to find files by; every folder below it is
        QStringList w = wordsOf(path.mid(7));
        w.removeDuplicates();
        for (const QString &x : std::as_const(w)) m_words[x] << i;
    }
}

const ShareIndex::Entry *ShareIndex::find(const QString &path) const
{
    const auto it = m_byPath.constFind(path);
    if (it != m_byPath.constEnd()) return &m_entries.at(*it);
    const qsizetype cut = path.lastIndexOf(QLatin1Char('\\'));
    if (cut <= 0) return nullptr;
    int found = -1;
    const QStringList now = m_otherNames.value(path.left(cut));
    for (const QString &folder : now) {
        const int i = m_byPath.value(folder + path.mid(cut), -1);
        if (i < 0) continue;
        if (found >= 0) return nullptr;   // two of them: which one is not known
        found = i;
    }
    return found < 0 ? nullptr : &m_entries.at(found);
}

const ShareIndex::Entry *ShareIndex::findFile(const QString &localPath) const
{
    const auto it = m_byFile.constFind(localPath);
    return it == m_byFile.constEnd() ? nullptr : &m_entries.at(*it);
}

// The file lists of the words, each looked up once. False: nothing can match.
bool ShareIndex::lookUp(const QString &terms, Lists *want, Lists *without) const
{
    if (m_entries.isEmpty() || terms.size() > 1000) return false;
    QStringList yes, no;
    for (const QString &part : terms.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts))
        (part.startsWith(QLatin1Char('-')) ? no : yes) << wordsOf(part);
    yes.removeDuplicates();
    int letters = 0;
    for (const QString &w : std::as_const(yes)) letters += int(w.size());
    if (letters < 3) return false;
    for (const QString &w : std::as_const(yes)) {
        const auto it = m_words.constFind(w);
        if (it == m_words.constEnd()) return false;
        if (want && want->size() < kMaxWanted) *want << &*it;
    }
    if (!without) return true;
    no.removeDuplicates();
    for (const QString &w : std::as_const(no)) {
        if (without->size() >= kMaxWithout) break;
        const auto it = m_words.constFind(w);   // a word no file has leaves nothing out
        if (it != m_words.constEnd()) *without << &*it;
    }
    return true;
}

bool ShareIndex::mayMatch(const QString &terms) const { return lookUp(terms, nullptr, nullptr); }

QList<const ShareIndex::Entry *> ShareIndex::search(const QString &terms, int max, const QStringList &excluded) const
{
    QList<const Entry *> out;
    Lists want, without;
    if (!lookUp(terms, &want, &without)) return out;
    std::sort(want.begin(), want.end(), [](const QVector<int> *a, const QVector<int> *b) { return a->size() < b->size(); });
    const auto in = [](const QVector<int> *l, int i) { return std::binary_search(l->constBegin(), l->constEnd(), i); };
    for (int i : *want.first()) {
        bool take = true;
        for (qsizetype k = 1; take && k < want.size(); ++k) take = in(want.at(k), i);
        for (qsizetype k = 0; take && k < without.size(); ++k) take = !in(without.at(k), i);
        if (!take) continue;
        const Entry &e = m_entries.at(i);
        for (const QString &x : excluded) if (take && !x.isEmpty()) take = !e.path.contains(x, Qt::CaseInsensitive);
        if (!take) continue;
        out << &e;
        if (out.size() >= max) break;
    }
    return out;
}

QByteArray ShareIndex::sharesMessage() const
{
    Writer w;
    w.u32(quint32(m_folders.size()));
    for (const auto &f : m_folders) {
        w.str(f.first).u32(quint32(f.second.size()));
        for (int i : f.second) writeFile(w, baseName(m_entries.at(i).path).toUtf8(), m_entries.at(i).file);
    }
    w.u32(0).u32(0);   // nothing is shared with friends only
    return deflateZ(w.d);
}

QByteArray ShareIndex::folderMessage(quint32 token, const QString &folder) const
{
    Writer w;
    w.u32(token).str(folder);
    const int at = m_folderIndex.value(folder, -1);
    w.u32(at < 0 ? 0 : 1);
    if (at >= 0) {
        const auto &f = m_folders.at(at);
        w.str(f.first).u32(quint32(f.second.size()));
        for (int i : f.second) writeFile(w, baseName(m_entries.at(i).path).toUtf8(), m_entries.at(i).file);
    }
    return deflateZ(w.d);
}

} // namespace mx::slsk

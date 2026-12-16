// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine [del-611]: see own_note.h
#include "core/engine/own_note.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QSaveFile>

namespace mx::engine::ownnote {

namespace {
constexpr qint64 kMaxNote = 64 * 1024;
const QString kMagic = QStringLiteral("OctoMX");
} // namespace

QString fileName() { return QStringLiteral(".octomx-own"); }

bool isDownloadId(const QString &name)
{
    if (name.size() != 17 || name.at(0) != QLatin1Char('d')) return false;
    for (int i = 1; i < name.size(); ++i) {
        const QChar c = name.at(i);
        if (!((c >= QLatin1Char('0') && c <= QLatin1Char('9')) || (c >= QLatin1Char('a') && c <= QLatin1Char('f')))) return false;
    }
    return true;
}

Note read(const QString &dir)
{
    Note n;
    const QString path = QDir(dir).filePath(fileName());
    const QFileInfo fi(path);
    if (fi.isSymLink() || fi.isJunction() || !fi.isFile() || fi.size() > kMaxNote) return n;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return n;
    const QJsonObject o = QJsonDocument::fromJson(f.read(kMaxNote)).object();
    if (o.value(QStringLiteral("made by")).toString() != kMagic) return n;
    n.kind = o.value(QStringLiteral("kind")).toString();
    n.id = o.value(QStringLiteral("id")).toString();
    n.torrent = o.value(QStringLiteral("torrent")).toString();
    const QJsonObject files = o.value(QStringLiteral("files")).toObject();
    for (auto it = files.begin(); it != files.end(); ++it) n.files.insert(it.key(), FileIdentity::fromVariant(it.value().toObject().toVariantMap()));
    n.ok = (n.kind == kindStream() || n.kind == kindPreview() || n.kind == kindKept()) && isDownloadId(n.id);
    return n;
}

bool write(const QString &dir, const Note &n)
{
    QJsonObject o{{QStringLiteral("made by"), kMagic}, {QStringLiteral("kind"), n.kind}, {QStringLiteral("id"), n.id}};
    if (!n.torrent.isEmpty()) o.insert(QStringLiteral("torrent"), n.torrent);
    if (!n.files.isEmpty()) {
        QJsonObject files;
        for (auto it = n.files.begin(); it != n.files.end(); ++it) files.insert(it.key(), QJsonObject::fromVariantMap(it.value().toVariant()));
        o.insert(QStringLiteral("files"), files);
    }
    QSaveFile f(QDir(dir).filePath(fileName()));
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
    return f.commit();
}

trash::TreeOutcome removeOwn(const QString &dir, const std::function<bool(const trash::TreeEntry &)> &accept)
{
    const QString note = fileName();
    trash::TreeOutcome o = trash::removeTree(dir, [&](const trash::TreeEntry &e) { return e.rel != note && (!accept || accept(e)); }, true);
    if (o.topRemoved) return o;
    const trash::TreeListing l = trash::listTree(dir);
    if (!l.ok || l.entries.size() != 1 || l.entries.first().rel != note || l.entries.first().link) return o;
    if (trash::removeFile(QDir(dir).filePath(note), nullptr) == trash::Outcome::Removed) {
        ++o.removed;
        --o.kept;
        if (trash::removeEmptyDir(dir)) {
            ++o.dirsRemoved;
            o.topRemoved = true;
        }
    }
    return o;
}

}   // namespace mx::engine::ownnote

// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/links.h"

#include <QtCore/QUrl>

namespace mx::ui {

QString ed2kLink(const QString &name, qint64 size, const FileHashes &h)
{
    if (h.ed2k.size() != 16 || size <= 0)
        return QString();
    QString n = name;
    n.replace(QLatin1Char('|'), QLatin1Char('_'));
    return QStringLiteral("ed2k://|file|%1|%2|%3|/")
        .arg(QString::fromUtf8(QUrl::toPercentEncoding(n, " ()[]-_.,'&+!")), QString::number(size),
             QString::fromLatin1(h.ed2k.toHex().toUpper()));
}

QString magnetLink(const QString &name, qint64 size, const FileHashes &h)
{
    return h.emptyButBlake3() ? QString() : h.toMagnet(name, size);   // [ed3k-1] never a magnet without xt
}

QString ed3kLink(const QString &name, qint64 size, const FileHashes &h)
{
    return h.toEd3kLink(name, size);
}

QString ed3kLinkOf(const SearchHit &h)
{
    for (const SearchSource &s : h.sources)
        if (s.uri.startsWith(QLatin1String("ed3k:file?"), Qt::CaseInsensitive))
            return s.uri;
    return ed3kLink(h.fileName, h.size, h.hashes);
}

QString magnetLinkOf(const SearchHit &h)
{
    for (const SearchSource &s : h.sources)
        if (s.uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive)
            && !s.extra.value(QStringLiteral("hint")).toBool())   // [iss-47] round 3: a torrent an OctoMX user named, not the hit's own
            return s.uri;
    return magnetLink(h.fileName, h.size, h.hashes);
}

} // namespace mx::ui

// SPDX-License-Identifier: GPL-3.0-or-later
#include "mxhash/links.h"

#include "mxhash/encoding.h"

#include <QtCore/QUrl>
#include <QtCore/QUtf8StringView>
#include <cctype>
#include <limits>

namespace mx::hash {

namespace {

QString decodeComponent(const QString &v, bool plusIsSpace)
{
    QString s = v;
    if (plusIsSpace) s.replace(QLatin1Char('+'), QLatin1Char(' '));
    return QUrl::fromPercentEncoding(s.toUtf8());
}

QString encodeComponent(const QString &v)
{
    return QString::fromLatin1(QUrl::toPercentEncoding(v));
}

QList<int> parseSelectOnly(const QString &v, bool *ok)
{
    QList<int> out;
    *ok = true;
    for (const QString &item : v.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const int dash = item.indexOf(QLatin1Char('-'));
        bool a = false, b = true;
        if (dash > 0) {
            const int from = item.left(dash).trimmed().toInt(&a);
            const int to = item.mid(dash + 1).trimmed().toInt(&b);
            if (a && b && from <= to && to - from < 100000)
                for (int i = from; i <= to; ++i) out.append(i);
            else
                *ok = false;
        } else {
            const int i = item.trimmed().toInt(&a);
            if (a) out.append(i);
            else *ok = false;
        }
    }
    return out;
}

QString formatSelectOnly(const QList<int> &so)
{
    QStringList parts;
    int i = 0;
    while (i < so.size()) {
        int j = i;
        while (j + 1 < so.size() && so.at(j + 1) == so.at(j) + 1) ++j;
        if (j > i)
            parts << QStringLiteral("%1-%2").arg(so.at(i)).arg(so.at(j));
        else
            parts << QString::number(so.at(i));
        i = j + 1;
    }
    return parts.join(QLatin1Char(','));
}

void appendExtra(QVariantMap &extras, const QString &key, const QString &value)
{
    if (!extras.contains(key)) {
        extras.insert(key, value);
        return;
    }
    QVariant cur = extras.value(key);
    QStringList l = cur.typeId() == QMetaType::QStringList ? cur.toStringList() : QStringList{cur.toString()};
    l << value;
    extras.insert(key, l);
}

bool startsWithCi(const QString &s, const char *prefix)
{
    return s.startsWith(QLatin1String(prefix), Qt::CaseInsensitive);
}

// [ed3k-1] a base32 token of ed3k (Protocol.md 13.2): RFC 4648 alphabet in either case, no padding or the
// padding of RFC 4648 (to a multiple of 8 characters), bits beyond the length 0
QByteArray ed3kBase32(const QString &t, int bytes)
{
    const int chars = (bytes * 8 + 4) / 5;
    QString v = t;
    if (v.size() > chars) {
        if (v.size() != (chars + 7) / 8 * 8 || v.mid(chars) != QString(v.size() - chars, QLatin1Char('='))) return {};
        v.truncate(chars);
    }
    if (v.size() != chars || v.contains(QLatin1Char('='))) return {};
    bool ok = false;
    const QByteArray out = fromBase32(v, &ok);
    if (!ok || out.size() != bytes) return {};
    const int spare = chars * 5 - bytes * 8;
    const QChar last = v.at(chars - 1).toLower();
    const int lv = last >= QLatin1Char('a') && last <= QLatin1Char('z') ? last.unicode() - 'a' : last.unicode() - '2' + 26;
    if (lv & ((1 << spare) - 1)) return {};
    return out;
}

// sz: decimal, no sign, no leading zero, at most 2^64 - 1 (Protocol.md 13.2). Third audit: a size of 2^63 or more
// is valid there, but no file this client can hold (sizes are signed 64-bit here): *tooLarge, and *out untouched
bool ed3kSize(const QString &t, qint64 *out, bool *tooLarge = nullptr)
{
    if (t.isEmpty() || t.size() > 20 || (t.size() > 1 && t.at(0) == QLatin1Char('0'))) return false;
    for (QChar c : t)
        if (c < QLatin1Char('0') || c > QLatin1Char('9')) return false;
    bool ok = false;
    const quint64 v = t.toULongLong(&ok);
    if (!ok) return false;
    if (v > quint64(std::numeric_limits<qint64>::max())) {
        if (tooLarge) *tooLarge = true;
        return true;
    }
    *out = qint64(v);
    return true;
}

// Handles one xt value. Returns false if it was a known kind with an undecodable hash.
bool applyXt(ParsedLink &l, const QString &xt)
{
    auto tail = [&xt](const char *prefix) { return xt.mid(int(qstrlen(prefix))); };
    QByteArray h;
    if (startsWithCi(xt, "urn:btih:")) {
        h = decodeHash(tail("urn:btih:"), 20);
        if (h.isEmpty()) return false;
        l.hashes.btih = h;
    } else if (startsWithCi(xt, "urn:btmh:")) {
        appendExtra(l.extras, QStringLiteral("btmh"), tail("urn:btmh:"));
    } else if (startsWithCi(xt, "urn:ed2khash:")) {
        h = decodeHash(tail("urn:ed2khash:"), 16);
        if (h.isEmpty()) return false;
        l.hashes.ed2k = h;
    } else if (startsWithCi(xt, "urn:ed2k:")) {
        h = decodeHash(tail("urn:ed2k:"), 16);
        if (h.isEmpty()) return false;
        l.hashes.ed2k = h;
    } else if (startsWithCi(xt, "urn:sha1:")) {
        h = decodeHash(tail("urn:sha1:"), 20);
        if (h.isEmpty()) return false;
        l.hashes.sha1 = h;
    } else if (startsWithCi(xt, "urn:bitprint:")) {
        const QStringList p = tail("urn:bitprint:").split(QLatin1Char('.'));
        if (p.size() != 2) return false;
        const QByteArray s = decodeHash(p.at(0), 20);
        const QByteArray t = decodeHash(p.at(1), 24);
        if (s.isEmpty() || t.isEmpty()) return false;
        l.hashes.sha1 = s;
        l.hashes.tth = t;
    } else if (startsWithCi(xt, "urn:tree:tiger")) {
        // urn:tree:tiger:X, urn:tree:tiger/:X, urn:tree:tiger/1024:X
        const int colon = xt.indexOf(QLatin1Char(':'), int(qstrlen("urn:tree:tiger")));
        if (colon < 0) return false;
        h = decodeHash(xt.mid(colon + 1), 24);
        if (h.isEmpty()) return false;
        l.hashes.tth = h;
    } else if (startsWithCi(xt, "urn:aich:")) {
        h = decodeHash(tail("urn:aich:"), 20);
        if (h.isEmpty()) return false;
        l.hashes.aich = h;
    } else if (startsWithCi(xt, "urn:md5:")) {
        h = decodeHash(tail("urn:md5:"), 16);
        if (h.isEmpty()) return false;
        l.hashes.md5 = h;
    } else if (startsWithCi(xt, "urn:blake3:")) {   // [ed3k-1] the form written before the ed3k:file link
        h = decodeHash(tail("urn:blake3:"), 32);
        if (h.isEmpty()) return false;
        l.hashes.blake3 = h;
    } else {
        appendExtra(l.extras, QStringLiteral("xt"), xt);
    }
    return true;
}

} // namespace

ParsedLink parseMagnet(const QString &uri)
{
    ParsedLink l;
    QString s = uri.trimmed();
    if (!startsWithCi(s, "magnet:")) {
        l.error = QStringLiteral("not a magnet link");
        return l;
    }
    s = s.mid(7);
    if (s.startsWith(QLatin1Char('?'))) s = s.mid(1);
    QStringList badXt, xs;
    for (const QString &pair : s.split(QLatin1Char('&'), Qt::SkipEmptyParts)) {
        const int eq = pair.indexOf(QLatin1Char('='));
        QString key = (eq < 0 ? pair : pair.left(eq)).toLower();
        const QString raw = eq < 0 ? QString() : pair.mid(eq + 1);
        // numbered variants: xt.1, tr.2 ...
        const int dot = key.lastIndexOf(QLatin1Char('.'));
        if (dot > 0) {
            bool num = false;
            key.mid(dot + 1).toInt(&num);
            if (num) key = key.left(dot);
        }
        if (key == QLatin1String("xt")) {
            const QString v = decodeComponent(raw, false);
            if (!applyXt(l, v)) badXt << v;
        } else if (key == QLatin1String("dn")) {
            l.name = decodeComponent(raw, true);
        } else if (key == QLatin1String("xl")) {
            bool ok = false;
            const qint64 v = decodeComponent(raw, false).toLongLong(&ok);
            if (ok && v >= 0) l.size = v;
        } else if (key == QLatin1String("tr")) {
            l.trackers << decodeComponent(raw, false);
        } else if (key == QLatin1String("ws")) {
            l.webSeeds << decodeComponent(raw, false);
        } else if (key == QLatin1String("as")) {
            l.acceptableSources << decodeComponent(raw, false);
        } else if (key == QLatin1String("xs")) {
            xs << decodeComponent(raw, false);             // [ed3k-1] read once every xt is known (below)
        } else if (key == QLatin1String("b3")) {   // [ed3k-1] read, never written: the root as in ed3k:file
            const QByteArray h = ed3kBase32(decodeComponent(raw, false), 32);
            if (!h.isEmpty()) l.hashes.blake3 = h;
            else badXt << QStringLiteral("b3=") + raw;
        } else if (key == QLatin1String("sz")) {
            qint64 v = -1;
            bool tooLarge = false;
            if (l.size < 0 && ed3kSize(decodeComponent(raw, false), &v, &tooLarge) && !tooLarge) l.size = v;
        } else if (key == QLatin1String("so")) {
            bool ok = true;
            l.selectOnly += parseSelectOnly(decodeComponent(raw, false), &ok);
        } else if (key == QLatin1String("x.pe")) {
            l.sources << decodeComponent(raw, false);
        } else {
            appendExtra(l.extras, key, decodeComponent(raw, false));
        }
    }
    // [ed3k-1] an ed3k:file link in xs names the file itself (the form written before) unless the magnet is a
    // torrent's: with xt=urn:btih it is the link of the torrent's manifest (torrent.md 7), another file, so it stays
    // an opaque exact source and never gives the file's root, size, eD2k hash or name (third audit, M2)
    // So with xt=urn:btmh, a v2 torrent's (review of 0862668, Low 4)
    const bool torrent = !l.hashes.btih.isEmpty() || l.extras.contains(QStringLiteral("btmh"));
    for (const QString &v : std::as_const(xs)) {
        const ParsedLink e = !torrent && startsWithCi(v, "ed3k:") ? parseEd3kLink(v) : ParsedLink();
        if (e.isValid() && (l.hashes.blake3.isEmpty() || l.hashes.blake3 == e.hashes.blake3)) {
            l.hashes.blake3 = e.hashes.blake3;
            if (l.size < 0) l.size = e.size;
            if (l.hashes.ed2k.isEmpty()) l.hashes.ed2k = e.hashes.ed2k;
            if (l.name.isEmpty()) l.name = e.name;
        } else {
            l.exactSources << v;
        }
    }
    if (!badXt.isEmpty())
        l.extras.insert(QStringLiteral("invalidXt"), badXt);
    if (l.hashes.isEmpty() && l.exactSources.isEmpty() && l.acceptableSources.isEmpty() && l.webSeeds.isEmpty()) {
        l.error = badXt.isEmpty() ? QStringLiteral("magnet link has no usable hash or source")
                                  : QStringLiteral("magnet link has an invalid hash: %1").arg(badXt.first());
        return l;
    }
    l.kind = ParsedLink::Magnet;
    return l;
}

ParsedLink parseEd2kLink(const QString &uri)
{
    ParsedLink l;
    QString s = uri.trimmed();
    if (!startsWithCi(s, "ed2k://")) {
        l.error = QStringLiteral("not an ed2k link");
        return l;
    }
    s = s.mid(7);
    if (!s.contains(QLatin1Char('|')))
        s.replace(QStringLiteral("%7c"), QStringLiteral("|"), Qt::CaseInsensitive);
    const QStringList p = s.split(QLatin1Char('|'));
    if (p.size() < 5 || p.at(1).compare(QLatin1String("file"), Qt::CaseInsensitive) != 0) {
        l.error = QStringLiteral("not an ed2k file link");
        return l;
    }
    l.name = decodeComponent(p.at(2), false);
    bool ok = false;
    l.size = p.at(3).toLongLong(&ok);
    if (!ok || l.size < 0) {
        l.error = QStringLiteral("invalid size in ed2k link");
        l.size = -1;
        return l;
    }
    l.hashes.ed2k = fromHex(p.at(4), &ok);
    if (!ok || l.hashes.ed2k.size() != 16) {
        l.hashes.ed2k.clear();
        l.error = QStringLiteral("invalid hash in ed2k link");
        return l;
    }
    for (int i = 5; i < p.size(); ++i) {
        const QString t = p.at(i);
        if (t.isEmpty() || t == QLatin1String("/")) continue;
        if (startsWithCi(t, "h=")) {
            const QByteArray a = decodeHash(t.mid(2), 20);
            if (!a.isEmpty()) l.hashes.aich = a;
            else appendExtra(l.extras, QStringLiteral("invalidAich"), t.mid(2));
        } else if (startsWithCi(t, "p=")) {
            l.ed2kHashsetParts = t.mid(2).split(QLatin1Char(':'), Qt::SkipEmptyParts);
        } else if (startsWithCi(t, "s=")) {
            l.webSeeds << decodeComponent(t.mid(2), false);
        } else if (startsWithCi(t, "sources,")) {
            for (const QString &src : t.mid(8).split(QLatin1Char(','), Qt::SkipEmptyParts))
                l.sources << src.trimmed();
        } else {
            appendExtra(l.extras, QStringLiteral("unknown"), t);
        }
    }
    l.kind = ParsedLink::Ed2k;
    return l;
}

ParsedLink parseEd3kLink(const QString &uri)
{
    ParsedLink l;
    const QString s = uri.trimmed();
    const auto bad = [&l](const QString &why) {
        l = ParsedLink();
        l.error = why;
        return l;
    };
    if (!s.startsWith(QLatin1String("ed3k:file?"), Qt::CaseInsensitive) || s.mid(5, 4) != QLatin1String("file"))
        return bad(QStringLiteral("not an ed3k file link"));
    // [ed3k-1] spec 334c62b, 15: a #fragment, an invalid percent escape or a value that is no UTF-8 makes it invalid
    if (s.contains(QLatin1Char('#'))) return bad(QStringLiteral("a fragment in the ed3k link"));
    bool haveB3 = false, haveSz = false, haveDn = false, haveEd2k = false, huge = false;
    for (const QString &pair : s.mid(10).split(QLatin1Char('&'), Qt::SkipEmptyParts)) {
        const int eq = pair.indexOf(QLatin1Char('='));
        const QString key = eq < 0 ? pair : pair.left(eq);
        const QString raw = eq < 0 ? QString() : pair.mid(eq + 1);
        for (int i = raw.indexOf(QLatin1Char('%')); i >= 0; i = raw.indexOf(QLatin1Char('%'), i + 1))
            if (i + 2 >= raw.size() || !isxdigit(uchar(raw[i + 1].toLatin1())) || !isxdigit(uchar(raw[i + 2].toLatin1())))
                return bad(QStringLiteral("an invalid percent escape in the ed3k link"));
        const QByteArray bytes = QByteArray::fromPercentEncoding(raw.toUtf8());
        if (!QUtf8StringView(bytes.constData(), bytes.size()).isValidUtf8())
            return bad(QStringLiteral("a value of the ed3k link is no UTF-8"));
        const QString v = QString::fromUtf8(bytes);
        if (key == QLatin1String("b3")) {
            if (haveB3) return bad(QStringLiteral("b3 given twice in the ed3k link"));
            haveB3 = true;
            l.hashes.blake3 = ed3kBase32(v, 32);
            if (l.hashes.blake3.isEmpty()) return bad(QStringLiteral("invalid b3 in the ed3k link"));
        } else if (key == QLatin1String("sz")) {
            if (haveSz) return bad(QStringLiteral("sz given twice in the ed3k link"));
            haveSz = true;
            bool tooLarge = false;
            if (!ed3kSize(v, &l.size, &tooLarge)) return bad(QStringLiteral("invalid sz in the ed3k link"));
            if (tooLarge) huge = true;
        } else if (key == QLatin1String("dn")) {
            if (haveDn) return bad(QStringLiteral("dn given twice in the ed3k link"));
            haveDn = true;
            // [ed3k-1] spec 334c62b, 15: no path separators, control characters or .. in a name used for a file
            QString n;
            for (const QChar c : v) {
                const bool cut = c == QLatin1Char('/') || c == QLatin1Char('\\') || c.category() == QChar::Other_Control;
                n += cut ? QChar(u'_') : c;
            }
            if (n == QLatin1String("..") || n == QLatin1String(".")) n = QStringLiteral("_");
            l.name = n;
        } else if (key == QLatin1String("ed2k")) {
            if (haveEd2k) return bad(QStringLiteral("ed2k given twice in the ed3k link"));
            haveEd2k = true;
            bool ok = false;
            l.hashes.ed2k = fromHex(v, &ok);
            if (!ok || v.size() != 32) return bad(QStringLiteral("invalid ed2k in the ed3k link"));
        } else if (key == QLatin1String("ws")) {
            l.webSeeds << v;
        } else if (key == QLatin1String("wh") || key == QLatin1String("hl")) {
            appendExtra(l.extras, key, v);
        }                                                       // anything else: ignored
    }
    if (!haveB3 || !haveSz) return bad(QStringLiteral("the ed3k link lacks b3 or sz"));
    // checked after every rule of 13.2, so a link invalid for another reason says that reason
    if (huge) return bad(QStringLiteral("the ed3k link is valid, but its file (2^63 bytes or more) is too large for this client"));
    // [ed3k-1] spec 334c62b, 6.5: a file of size 0 is valid only with the root of no bytes
    if (l.size == 0 && l.hashes.blake3 != QByteArray::fromHex("af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262"))
        return bad(QStringLiteral("size 0 with another root than that of no bytes"));
    l.kind = ParsedLink::Ed3k;
    return l;
}

QString formatEd3kLink(const QString &name, qint64 size, const FileHashes &h)
{
    return h.toEd3kLink(name, size);
}

bool isFileLink(const QString &text)
{
    const QString s = text.trimmed();
    return startsWithCi(s, "magnet:") || startsWithCi(s, "ed2k://") || startsWithCi(s, "ed3k:file?");
}

ParsedLink parseLink(const QString &uri)
{
    const QString s = uri.trimmed();
    if (startsWithCi(s, "magnet:")) return parseMagnet(s);
    if (startsWithCi(s, "ed2k:")) return parseEd2kLink(s);
    if (startsWithCi(s, "ed3k:")) return parseEd3kLink(s);   // [ed3k-1]
    ParsedLink l;
    l.error = QStringLiteral("unsupported link");
    return l;
}

QString formatMagnet(const ParsedLink &l)
{
    QStringList parts;
    const FileHashes &h = l.hashes;
    if (!h.btih.isEmpty()) parts << QStringLiteral("xt=urn:btih:") + toHex(h.btih);
    if (!h.ed2k.isEmpty()) parts << QStringLiteral("xt=urn:ed2k:") + toHex(h.ed2k);
    if (!h.sha1.isEmpty() && !h.tth.isEmpty())
        parts << QStringLiteral("xt=urn:bitprint:") + toBase32(h.sha1) + QLatin1Char('.') + toBase32(h.tth);
    else if (!h.sha1.isEmpty())
        parts << QStringLiteral("xt=urn:sha1:") + toBase32(h.sha1);
    else if (!h.tth.isEmpty())
        parts << QStringLiteral("xt=urn:tree:tiger:") + toBase32(h.tth);
    if (!h.aich.isEmpty()) parts << QStringLiteral("xt=urn:aich:") + toBase32(h.aich);
    if (!h.md5.isEmpty()) parts << QStringLiteral("xt=urn:md5:") + toHex(h.md5);
    // [ed3k-1] no BLAKE3 root and no ed3k:file link in xs: the ed3k:file link is the form for a plain file, xs
    // carries one only in a BitTorrent magnet with a manifest (extensions/torrent.md 7); both are still read
    if (l.size >= 0) parts << QStringLiteral("xl=%1").arg(l.size);
    if (!l.name.isEmpty()) parts << QStringLiteral("dn=") + encodeComponent(l.name);
    for (const QString &t : l.trackers) parts << QStringLiteral("tr=") + encodeComponent(t);
    for (const QString &t : l.webSeeds) parts << QStringLiteral("ws=") + encodeComponent(t);
    for (const QString &t : l.acceptableSources) parts << QStringLiteral("as=") + encodeComponent(t);
    for (const QString &t : l.exactSources) parts << QStringLiteral("xs=") + encodeComponent(t);
    if (!l.selectOnly.isEmpty()) parts << QStringLiteral("so=") + formatSelectOnly(l.selectOnly);
    else if (!h.btih.isEmpty() && h.btFileIndex >= 0) parts << QStringLiteral("so=%1").arg(h.btFileIndex);
    for (const QString &t : l.sources) parts << QStringLiteral("x.pe=") + encodeComponent(t);
    return QStringLiteral("magnet:?") + parts.join(QLatin1Char('&'));
}

QString formatEd2kLink(const QString &name, qint64 size, const mx::FileHashes &h)
{
    // Percent-encode what would break the link ('|', '%', control chars, spaces, non-ASCII as UTF-8).
    const QString enc = QString::fromLatin1(QUrl::toPercentEncoding(name, "()[]{}-_.!~*'&+,;=@$#^`"));
    QString out = QStringLiteral("ed2k://|file|") + enc + QLatin1Char('|') + QString::number(size)
                + QLatin1Char('|') + toHex(h.ed2k).toUpper() + QLatin1Char('|');
    if (!h.aich.isEmpty())
        out += QStringLiteral("h=") + toBase32(h.aich) + QLatin1Char('|');
    out += QLatin1Char('/');
    return out;
}

} // namespace mx::hash

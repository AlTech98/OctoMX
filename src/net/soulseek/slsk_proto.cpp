// SPDX-License-Identifier: GPL-3.0-or-later
#include "slsk_proto.h"
#include "mx/ui_text.h"

#include <QtCore/QRandomGenerator>
#include <QtCore/QStringDecoder>
#include <QtCore/QtEndian>

#include <zlib.h>

Q_LOGGING_CATEGORY(lcSlsk, "mx.soulseek")

namespace mx::slsk {

namespace {
constexpr qint64 kMaxSize = qint64(1) << 50;
constexpr int kMaxAttributes = 32;
constexpr int kMaxPath = 4096;
}

Writer &Writer::u32(quint32 v)
{
    char b[4];
    qToLittleEndian(v, b);
    d.append(b, 4);
    return *this;
}

Writer &Writer::u64(quint64 v)
{
    char b[8];
    qToLittleEndian(v, b);
    d.append(b, 8);
    return *this;
}

bool Reader::need(qsizetype n)
{
    if (!m_ok || n < 0 || m_d.size() - m_pos < n) m_ok = false;
    return m_ok;
}

quint8 Reader::u8()
{
    if (!need(1)) return 0;
    return quint8(m_d.at(m_pos++));
}

quint16 Reader::u16()
{
    if (!need(2)) return 0;
    const quint16 v = qFromLittleEndian<quint16>(m_d.constData() + m_pos);
    m_pos += 2;
    return v;
}

quint32 Reader::u32()
{
    if (!need(4)) return 0;
    const quint32 v = qFromLittleEndian<quint32>(m_d.constData() + m_pos);
    m_pos += 4;
    return v;
}

quint64 Reader::u64()
{
    if (!need(8)) return 0;
    const quint64 v = qFromLittleEndian<quint64>(m_d.constData() + m_pos);
    m_pos += 8;
    return v;
}

QByteArray Reader::bytes(int maxLen)
{
    const quint32 n = u32();
    if (!m_ok) return QByteArray();
    if (n > quint32(qMax(0, maxLen)) || !need(qsizetype(n))) {
        m_ok = false;
        return QByteArray();
    }
    const QByteArray r = m_d.mid(m_pos, qsizetype(n));
    m_pos += n;
    return r;
}

QString decodeText(const QByteArray &raw, bool *latin1)
{
    QStringDecoder dec(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    QString s = dec(raw);
    const bool bad = dec.hasError();
    if (bad) s = QString::fromLatin1(raw);
    if (latin1) *latin1 = bad;
    return s;
}

QString Reader::str(int maxLen, bool *latin1) { return decodeText(bytes(maxLen), latin1); }

// ---------------------------------------------------------------- frames
QByteArray frame32(quint32 code, const QByteArray &body)
{
    Writer w;
    w.u32(quint32(body.size() + 4)).u32(code);
    w.d.append(body);
    return w.d;
}

QByteArray frame8(quint8 code, const QByteArray &body)
{
    Writer w;
    w.u32(quint32(body.size() + 1)).u8(code);
    w.d.append(body);
    return w.d;
}

static void applyKey(char *p, qsizetype n, quint32 key)
{
    for (qsizetype i = 0; i < n; i += 4) {
        key = (key << 1) | (key >> 31);
        char k[4];
        qToLittleEndian(key, k);
        for (int j = 0; j < 4 && i + j < n; ++j) p[i + j] = char(p[i + j] ^ k[j]);
    }
}

QByteArray obfuscate(const QByteArray &message, quint32 key)
{
    Writer w;
    w.u32(key);
    w.d.append(message);
    applyKey(w.d.data() + 4, message.size(), key);
    return w.d;
}

QByteArray obfuscate(const QByteArray &message) { return obfuscate(message, QRandomGenerator::global()->generate()); }

QByteArray deobfuscate(const QByteArray &data)
{
    if (data.size() < 4) return QByteArray();
    const quint32 key = qFromLittleEndian<quint32>(data.constData());
    QByteArray out = data.mid(4);
    applyKey(out.data(), out.size(), key);
    return out;
}

FrameReader::Result FrameReader::next(int codeBytes, const std::function<qint64(quint32)> &limit, QByteArray *out)
{
    const int pre = m_obf ? 4 : 0;
    if (m_buf.size() < pre + 4 + codeBytes) {
        // a message shorter than its code never gets the bytes asked for above
        if (m_buf.size() >= pre + 4) {
            const QByteArray h = m_obf ? deobfuscate(m_buf.left(8)) : m_buf.left(4);
            if (Reader(h).u32() < quint32(codeBytes)) return Bad;
        }
        return More;
    }
    const QByteArray head = m_obf ? deobfuscate(m_buf.left(pre + 4 + codeBytes)) : m_buf.left(4 + codeBytes);
    Reader hr(head);
    const quint32 len = hr.u32();
    if (len < quint32(codeBytes)) return Bad;
    const quint32 code = codeBytes == 1 ? hr.u8() : hr.u32();
    if (qint64(len) > limit(code)) return Bad;
    const qint64 total = qint64(pre) + 4 + len;
    if (m_buf.size() < total) return More;
    if (m_obf) *out = deobfuscate(m_buf.left(total)).mid(4);
    else *out = m_buf.mid(4, len);
    m_buf.remove(0, total);
    return Frame;
}

// ---------------------------------------------------------------- zlib
QByteArray deflateZ(const QByteArray &raw)
{
    return qCompress(raw).mid(4);   // without Qt's own length in front: a plain zlib stream
}

bool inflateZ(const QByteArray &z, qint64 maxOut, QByteArray *out, bool partial)
{
    out->clear();
    if (z.isEmpty()) return false;
    z_stream s = {};
    if (inflateInit(&s) != Z_OK) return false;
    s.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(z.constData()));
    s.avail_in = uInt(z.size());
    QByteArray buf(partial ? qsizetype(maxOut) : 64 * 1024, Qt::Uninitialized);
    int r = Z_OK;
    while (r == Z_OK) {
        s.next_out = reinterpret_cast<Bytef *>(buf.data());
        s.avail_out = uInt(buf.size());
        r = inflate(&s, Z_NO_FLUSH);
        if (r != Z_OK && r != Z_STREAM_END) break;
        const qsizetype n = buf.size() - qsizetype(s.avail_out);
        if (out->size() + n > maxOut) { r = Z_DATA_ERROR; break; }
        out->append(buf.constData(), n);
        if (partial) { r = Z_STREAM_END; break; }
        if (r == Z_OK && n == 0 && s.avail_in == 0) break;   // cut off
    }
    inflateEnd(&s);
    if (r != Z_STREAM_END) out->clear();
    return r == Z_STREAM_END;
}

// ---------------------------------------------------------------- parsers
// The folder is joined with the name for shared lists; `folder` empty = the string is the full path.
static bool readFile(Reader &r, const QByteArray &folder, File *f)
{
    if (r.u8() == 0) return false;   // the code is always 1
    const QByteArray name = r.bytes(kMaxPath);
    const quint64 size = r.u64();
    r.bytes(64);                     // extension, not used any more
    const quint32 n = r.u32();
    if (!r.ok() || n > quint32(kMaxAttributes)) return false;
    f->path = decodeText(folder.isEmpty() ? name : folder + '\\' + name, &f->latin1);
    f->size = size > quint64(kMaxSize) ? -1 : qint64(size);
    for (quint32 i = 0; i < n; ++i) {
        const quint32 code = r.u32();
        const quint32 v = r.u32();
        if (!r.ok()) return false;
        const int iv = v > 10000000u ? -1 : int(v);
        if (code == 0) f->bitrate = iv;
        else if (code == 1) f->duration = iv;
        else if (code == 4) f->sampleRate = iv;
    }
    return r.ok();
}

bool peekSearchResponse(const QByteArray &z, QString *user, quint32 *token)
{
    QByteArray d;
    if (!inflateZ(z, 512, &d, true)) return false;
    Reader r(d);
    *user = r.str(256);
    *token = r.u32();
    return r.ok() && !user->isEmpty();
}

bool parseSearchResponse(const QByteArray &z, SearchResponse *out, int maxFiles)
{
    QByteArray d;
    if (!inflateZ(z, 2 << 20, &d)) return false;
    Reader r(d);
    out->user = r.str(256);
    out->token = r.u32();
    const quint32 n = r.u32();
    for (quint32 i = 0; i < n; ++i) {
        File f;
        if (!readFile(r, QByteArray(), &f)) return false;
        if (f.size >= 0 && !f.path.isEmpty()) out->files << f;
        if (int(i) + 1 >= maxFiles && i + 1 < n) return !out->user.isEmpty();
    }
    out->slotFree = r.u8() != 0;
    out->speed = r.u32();
    out->queue = r.u32();
    return r.ok() && !out->user.isEmpty();
}

bool parseShares(const QByteArray &z, QList<File> *out, int maxFiles, qint64 maxChars)
{
    QByteArray d;
    if (!inflateZ(z, qint64(128) << 20, &d)) return false;
    Reader r(d);
    qint64 chars = 0;
    const quint32 folders = r.u32();
    for (quint32 i = 0; i < folders; ++i) {
        const QByteArray folder = r.bytes(kMaxPath);
        const quint32 n = r.u32();
        if (!r.ok()) return false;
        for (quint32 k = 0; k < n; ++k) {
            File f;
            if (!readFile(r, folder, &f)) return false;
            chars += f.path.size();
            if (out->size() >= maxFiles || chars > maxChars) return true;   // a longer list is cut, what came is shown
            if (f.size >= 0) *out << f;
        }
    }
    return r.ok();
}

bool parseUserInfo(const QByteArray &body, UserInfo *out)
{
    Reader r(body);
    out->description = r.str(64 * 1024);
    if (r.u8()) r.bytes(16 << 20);   // the picture is not shown
    out->uploadSlots = r.u32();
    out->queue = r.u32();
    out->free = r.u8() != 0;
    return r.ok();
}

void writeFile(Writer &w, const QByteArray &name, const mx::SharedFile &f)
{
    w.u8(1).str(name).u64(quint64(qMax<qint64>(0, f.size))).str(QByteArray());
    QList<QPair<quint32, quint32>> a;
    if (f.bitrateKbps > 0) a << qMakePair(0u, quint32(f.bitrateKbps));
    if (f.durationSec > 0) a << qMakePair(1u, quint32(f.durationSec));
    if (f.sampleRateHz > 0) a << qMakePair(4u, quint32(f.sampleRateHz));
    w.u32(quint32(a.size()));
    for (const auto &p : std::as_const(a)) w.u32(p.first).u32(p.second);
}

// ---------------------------------------------------------------- helpers
QByteArray encodePath(const QString &path, bool latin1) { return latin1 ? path.toLatin1() : path.toUtf8(); }

QString baseName(const QString &path) { return path.mid(path.lastIndexOf(QLatin1Char('\\')) + 1); }

bool validUserName(const QString &name, QString *why)
{
    QString w;
    if (name.isEmpty()) w = MX_TR("The user name is empty");
    else if (name.size() > 30) w = MX_TR("The user name is longer than 30 characters");
    else if (name.startsWith(QLatin1Char(' ')) || name.endsWith(QLatin1Char(' ')))
        w = MX_TR("The user name starts or ends with a space");
    for (const QChar c : name)
        if (w.isEmpty() && (c.unicode() < 32 || c.unicode() > 126))
            w = MX_TR("The user name has characters Soulseek does not allow (letters without accents, digits and signs only)");
    if (why) *why = w;
    return w.isEmpty();
}

QStringList wordsOf(const QString &text)
{
    QStringList out;
    QString cur;
    for (const QChar c : text) {
        if (c.isLetterOrNumber()) {
            cur += c.toLower();
        } else if (!cur.isEmpty()) {
            out << cur;
            cur.clear();
        }
    }
    if (!cur.isEmpty()) out << cur;
    return out;
}

QString searchText(const QString &text)
{
    QStringList out;
    for (const QString &part : text.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        const QStringList w = wordsOf(part);
        if (w.isEmpty()) continue;
        if (part.startsWith(QLatin1Char('-')) && part.size() > 1 && part.at(1).isLetterOrNumber()) {
            for (const QString &x : w) out << QLatin1Char('-') + x;
        } else {
            out << w;
        }
    }
    return out.join(QLatin1Char(' ')).left(200);
}

QString speedText(quint32 bps)
{
    if (bps == 0) return QString();
    if (bps >= 10u << 20) return MX_TR("%1 MB/s").arg(bps >> 20);
    if (bps >= 1u << 20) return MX_TR("%1 MB/s").arg(double(bps) / (1 << 20), 0, 'f', 1);
    return MX_TR("%1 KB/s").arg(QString::number(qMax(1u, bps >> 10)));
}

QString ipText(quint32 ip)
{
    return QStringLiteral("%1.%2.%3.%4").arg(ip >> 24).arg((ip >> 16) & 255).arg((ip >> 8) & 255).arg(ip & 255);
}

} // namespace mx::slsk

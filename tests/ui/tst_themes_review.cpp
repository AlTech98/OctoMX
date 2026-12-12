// SPDX-License-Identifier: GPL-3.0-or-later
// [theme-1] The review of the themes (docs/briefs/theme-1-review.md), as tests. The reviewer's hostile
// themes are made here by the test (generators, no stored blobs), the settings scenarios S1 to S7 are
// replayed, and each guarantee of a finding is checked:
//   H1  every text of a theme is plain text on the screen (question, error box, keep box, Themes page,
//       tray menu, tool tips)
//   H2  PNG chunks are walked by our code first: text / profile / animation chunks never reach the
//       decoder, the decoding is bounded from the header, a file named many times is decoded once,
//       reading a theme within the limits takes well under a second, the list is read once (cache)
//   H3  the user's own colours and fonts are recorded (ui/themeOwn) and survive every switch, export
//       and install, --theme <file> writes no setting
//   M1  a pipe (FIFO) in a folder theme or in the themes folder never blocks; --theme classic reads no
//       installed theme
//   M2  WAV: one fmt before one data chunk, PCM, the RIFF size of the file; the sound a player gets is a
//       new file of those two only
//   M3  "system", the built-in ids and the device names of Windows are never the id of an installed theme
//   M4  the bytes shown in the install question are the bytes installed
//   M5  theme sounds are files under the profile, made exclusively, compared, deleted with the theme
//   Lows: installed themes are marked in the Theme menus, after the built-in ones; a scroll bar of the
//         range INT_MIN ... INT_MAX in a thin-scroll-bar theme
//   Windows only, when asked (under wine): PlaySound from memory, the file type in the real registry
// Round 2 (docs/briefs/theme-1-review2.md):
//   H2  the image data of a PNG is inflated by our own reader into the rows IHDR gives, the first byte
//       too many ends it (the reviewer's IDAT bombs, a theme of them as a file, a folder, in the list and
//       chosen at a start); the reader makes the pictures Qt makes (every colour type, depth, filter,
//       interlacing)
//   H3  every action of the Appearance and Themes pages in a --theme <file> run stores nothing of that
//       theme; Reset there gives the stored theme's values
//   N1  the caches keep texts, small previews and one theme at most; Classic gives the memory back
//   Lows: install never takes another theme's id and names the theme it replaces; plainText drops
//         invisible characters and piles of marks and isolates right-to-left text; stale sound files go
//         at the start; a swapped file is read again; device names of Windows are refused
#include <QtTest/QtTest>
#include <QtCore/QBuffer>
#include <QtCore/QDir>
#include <QtCore/QRandomGenerator>
#include <QtCore/QFile>
#include <QtCore/QSettings>
#include <QtCore/QTemporaryDir>
#include <QtGui/QImage>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QApplication>
#include <QtWidgets/QDialog>
#include <QtWidgets/QLabel>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QStyleOptionSlider>
#include <QtWidgets/QTreeWidget>

#include <algorithm>
#include <atomic>
#include <memory>
#include <thread>

#include <zlib.h>

#include "uib_helpers.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"
#include "ui/dialogs/settings_dialog.h"
#include "ui/dialogs/settings_themes.h"
#include "ui/kit/classic_style.h"
#include "ui/kit/colors.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/sound.h"
#include "ui/kit/theme.h"
#include "ui/kit/theme_file.h"
#include "ui/kit/theme_manager.h"
#include "ui/kit/widgets.h"
#include "ui/main_window.h"
#include "ui/os_integration.h"
#include "ui/tray.h"

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace mx;
using namespace mx::ui;
using namespace mx::ui::themes;

namespace {

// ------------------------------------------------------------------ generators (after mkhostile.py)

quint32 crc32Of(const QByteArray &d)
{
    static const auto table = [] {
        std::array<quint32, 256> t{};
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k)
                c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
            t[i] = c;
        }
        return t;
    }();
    quint32 c = 0xFFFFFFFFu;
    for (const char ch : d)
        c = table[(c ^ quint8(ch)) & 0xff] ^ (c >> 8);
    return ~c;
}

QByteArray be32(quint32 v)
{
    QByteArray b(4, '\0');
    b[0] = char(v >> 24); b[1] = char(v >> 16); b[2] = char(v >> 8); b[3] = char(v);
    return b;
}

QByteArray le32(quint32 v)
{
    QByteArray b(4, '\0');
    b[0] = char(v); b[1] = char(v >> 8); b[2] = char(v >> 16); b[3] = char(v >> 24);
    return b;
}

QByteArray le16(quint16 v)
{
    QByteArray b(2, '\0');
    b[0] = char(v); b[1] = char(v >> 8);
    return b;
}

QByteArray chunk(const char *type, const QByteArray &data)
{
    const QByteArray td = QByteArray(type, 4) + data;
    return be32(quint32(data.size())) + td + be32(crc32Of(td));
}

const QByteArray kSig("\x89PNG\r\n\x1a\n", 8);

QByteArray ihdr(quint32 w, quint32 h, int depth = 8, int ctype = 6, int interlace = 0)
{
    return chunk("IHDR", be32(w) + be32(h) + QByteArray(1, char(depth)) + QByteArray(1, char(ctype)) + QByteArray(2, '\0') +
                             QByteArray(1, char(interlace)));
}

// a zlib stream (qCompress puts the length in front)
QByteArray zlibOf(const QByteArray &d, int level = 9)
{
    return qCompress(d, level).mid(4);
}

QByteArray png(int w, int h, QColor c = QColor(50, 100, 150))
{
    QImage img(w, h, QImage::Format_ARGB32);
    img.fill(c);
    QByteArray out;
    QBuffer b(&out);
    b.open(QIODevice::WriteOnly);
    img.save(&b, "PNG");
    return out;
}

// a PNG of zeros (any size: what decoding it costs is the point), compressed row by row as
// mkhostile.py does, so that a 16-bit 4096 x 4096 picture never needs its 128 MB here
QByteArray zeroPng(int w, int h, int depth = 8, int ctype = 6, int interlace = 0)
{
    const int channels = ctype == 6 ? 4 : ctype == 2 ? 3 : ctype == 4 ? 2 : 1;
    const auto rowBytes = [&](qint64 width) { return 1 + (width * channels * depth + 7) / 8; };
    qint64 total = 0;
    if (!interlace) {
        total = qint64(h) * rowBytes(w);
    } else {   // the seven passes of Adam7
        static const int pass[7][4] = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4}, {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};
        for (const auto &p : pass) {
            const qint64 pw = (w - p[0] + p[2] - 1) / p[2], ph = (h - p[1] + p[3] - 1) / p[3];
            if (pw > 0 && ph > 0)
                total += ph * rowBytes(pw);
        }
    }
    const QByteArray block(1 << 20, '\0');
    QByteArray idat;
    z_stream z{};
    deflateInit(&z, 9);
    char out[65536];
    for (qint64 done = 0; done < total;) {
        const qint64 n = qMin<qint64>(block.size(), total - done);
        done += n;
        z.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(block.constData()));
        z.avail_in = uInt(n);
        const int flush = done < total ? Z_NO_FLUSH : Z_FINISH;
        do {
            z.next_out = reinterpret_cast<Bytef *>(out);
            z.avail_out = sizeof(out);
            deflate(&z, flush);
            idat.append(out, qsizetype(sizeof(out) - z.avail_out));
        } while (z.avail_out == 0);
    }
    deflateEnd(&z);
    const QByteArray plte = ctype == 3 ? chunk("PLTE", QByteArray(3, '\0')) : QByteArray();
    return kSig + ihdr(quint32(w), quint32(h), depth, ctype, interlace) + plte + chunk("IDAT", idat) + chunk("IEND", QByteArray());
}

// a zip of stored (not compressed) entries, as the reviewer's themes are: the PNG files are packed
// already, the archive bomb check of the zip reader is not what these tests are about
QByteArray storedZip(const QMap<QString, QByteArray> &files)
{
    QByteArray body, central;
    for (auto it = files.cbegin(); it != files.cend(); ++it) {
        const QByteArray name = it.key().toUtf8();
        const QByteArray &d = it.value();
        const quint32 crc = crc32Of(d);
        const QByteArray common = le16(0) + le16(0) + le16(0) + le16(0x21) + le32(crc) + le32(quint32(d.size())) +
                                  le32(quint32(d.size())) + le16(quint16(name.size())) + le16(0);
        central += le32(0x02014b50) + le16(0x031e) + le16(20) + common + le16(0) + le16(0) + le16(0) +
                   le32(quint32(0100644) << 16) + le32(quint32(body.size())) + name;
        body += le32(0x04034b50) + le16(20) + common + name + d;
    }
    return body + central + le32(0x06054b50) + le16(0) + le16(0) + le16(quint16(files.size())) + le16(quint16(files.size())) +
           le32(quint32(central.size())) + le32(quint32(body.size())) + le16(0);
}

// `n` compressed text chunks of `each` bytes each, in front of the image data of an 8 x 8 picture
QByteArray textBomb(const char *type, int n, int each)
{
    const QByteArray comp = zlibOf(QByteArray(each, 'A'));
    QByteArray body;
    for (int i = 0; i < n; ++i) {
        const QByteArray key = QByteArray("k") + QByteArray::number(i);
        body += chunk(type, qstrcmp(type, "zTXt") == 0 ? key + QByteArray(2, '\0') + comp
                                                       : key + QByteArray("\0\x01\0\0\0", 5) + comp);
    }
    const QByteArray base = png(8, 8);
    return base.left(33) + body + base.mid(33);
}

QByteArray wavFile(const QList<QList<quint32>> &fmts, const QList<QByteArray> &datas, const QByteArray &extra = QByteArray())
{
    QByteArray body;
    for (const auto &f : fmts) {   // format, channels, rate, bits
        const quint16 block = quint16(f[1] * f[3] / 8);
        body += "fmt " + le32(16) + le16(quint16(f[0])) + le16(quint16(f[1])) + le32(f[2]) + le32(f[2] * block) + le16(block) +
                le16(quint16(f[3]));
    }
    body += extra;
    for (const QByteArray &d : datas)
        body += "data" + le32(quint32(d.size())) + d + (d.size() & 1 ? QByteArray(1, '\0') : QByteArray());
    return "RIFF" + le32(quint32(4 + body.size())) + "WAVE" + body;
}

QByteArray manifest(const QString &extra, const QString &name = QStringLiteral("Test"))
{
    return QStringLiteral("[theme]\nformat = 1\nname = %1\n%2").arg(name, extra).toUtf8();
}

QByteArray themeZip(const QByteArray &ini, const QMap<QString, QByteArray> &files = {})
{
    QMap<QString, QByteArray> f = files;
    f.insert(QStringLiteral("theme.ini"), ini);
    return storedZip(f);
}

bool writeBytes(const QString &path, const QByteArray &d)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(d) == d.size();
}

QByteArray fileBytes(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

long rssKb()
{
#ifndef Q_OS_LINUX
    return -1;
#else
    QFile f(QStringLiteral("/proc/self/statm"));
    if (!f.open(QIODevice::ReadOnly))
        return -1;
    const QList<QByteArray> parts = f.readAll().split(' ');
    return parts.size() > 1 ? parts.at(1).toLong() * long(sysconf(_SC_PAGESIZE) / 1024) : -1;
#endif
}

// the highest RSS while `work` runs (sampled every 2 ms by a second thread; Linux only, else -1)
template <typename F>
long peakRssKbDuring(F work)
{
    if (rssKb() < 0) {
        work();
        return -1;
    }
    std::atomic<bool> done{false};
    std::atomic<long> peak{rssKb()};
    std::thread sampler([&] {
        while (!done) {
            const long r = rssKb();
            if (r > peak)
                peak = r;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    work();
    done = true;
    sampler.join();
    return peak;
}

// every label of `w` with text shows it as plain text (never rich text); `bad` gets those that do not
void checkPlainLabels(QWidget *w, QStringList *bad)
{
    for (QLabel *l : w->findChildren<QLabel *>()) {
        if (l->text().isEmpty())
            continue;
        const bool rich = l->textFormat() == Qt::RichText || l->textFormat() == Qt::MarkdownText ||
                          (l->textFormat() == Qt::AutoText && Qt::mightBeRichText(l->text()));
        if (rich || (l->textFormat() != Qt::PlainText && l->text().contains(QLatin1Char('<'))))
            *bad << l->objectName() + QStringLiteral(": ") + l->text();
    }
}

// the user's own colours and fonts and a "restart" (attach again)
void restart(SimpleSettings &s)
{
    Colors::instance()->attach(nullptr);
    Colors::instance()->attach(&s);
    QCoreApplication::processEvents();
}

const QString kHtmlName = QStringLiteral("<img src=\"/dev/zero\"><b>Bold</b>");

// ------------------------------------------------------------------ PNG writer for the differential test

// The samples of a picture as PNG stores them (`depth` bits each, `channels` a pixel), written with the
// given filter for every row (5: a different one each row), interlaced or not. Our reader and Qt's must
// make the same picture of it.
struct RawPicture {
    int w = 0, h = 0, depth = 8, ctype = 6;
    QList<QList<int>> pixels;   // [y * w + x] -> samples
    QByteArray plte, trns;
};

int channelsOfType(int ctype)
{
    return ctype == 6 ? 4 : ctype == 2 ? 3 : ctype == 4 ? 2 : 1;
}

QByteArray packRow(const RawPicture &p, const QList<int> &xs, int y)
{
    const int ch = channelsOfType(p.ctype);
    QByteArray row;
    if (p.depth < 8) {
        row.fill('\0', (qsizetype(xs.size()) * p.depth + 7) / 8);
        for (int i = 0; i < xs.size(); ++i) {
            const int bit = i * p.depth;
            row[bit >> 3] = char(quint8(row[bit >> 3]) | (p.pixels[y * p.w + xs[i]][0] << (8 - p.depth - (bit & 7))));
        }
        return row;
    }
    for (int x : xs)
        for (int c = 0; c < ch; ++c) {
            const int v = p.pixels[y * p.w + x][c];
            if (p.depth == 16)
                row += char(v >> 8);
            row += char(v & 0xff);
        }
    return row;
}

int paethOf(int a, int b, int c)
{
    const int q = a + b - c, pa = qAbs(q - a), pb = qAbs(q - b), pc = qAbs(q - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

QByteArray filterRow(const QByteArray &raw, const QByteArray &prior, int bpp, int f)
{
    QByteArray out(1, char(f));
    for (int i = 0; i < raw.size(); ++i) {
        const int x = quint8(raw[i]), a = i >= bpp ? quint8(raw[i - bpp]) : 0, b = quint8(prior[i]),
                  c = i >= bpp ? quint8(prior[i - bpp]) : 0;
        const int pred = f == 0 ? 0 : f == 1 ? a : f == 2 ? b : f == 3 ? (a + b) / 2 : paethOf(a, b, c);
        out += char((x - pred) & 0xff);
    }
    return out;
}

QByteArray encodePng(const RawPicture &p, int interlace, int filter)
{
    static const int passes[7][4] = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4}, {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};
    static const int whole[1][4] = {{0, 0, 1, 1}};
    const int bpp = qMax(1, channelsOfType(p.ctype) * p.depth / 8);
    QByteArray data;
    int rowNo = 0;
    for (int k = 0; k < (interlace ? 7 : 1); ++k) {
        const int *ps = interlace ? passes[k] : whole[0];
        QList<int> xs;
        for (int x = ps[0]; x < p.w; x += ps[2])
            xs << x;
        if (xs.isEmpty())
            continue;
        QByteArray prior;
        for (int y = ps[1]; y < p.h; y += ps[3]) {
            const QByteArray raw = packRow(p, xs, y);
            if (prior.isEmpty())
                prior.fill('\0', raw.size());
            data += filterRow(raw, prior, bpp, filter == 5 ? rowNo++ % 5 : filter);
            prior = raw;
        }
    }
    QByteArray extra;
    if (!p.plte.isEmpty())
        extra += chunk("PLTE", p.plte);
    if (!p.trns.isEmpty())
        extra += chunk("tRNS", p.trns);
    const QByteArray z = zlibOf(data);
    // the image data in three chunks (one may be empty): the stream crosses chunk borders
    const int a = int(z.size() / 3), b = int(2 * z.size() / 3);
    return kSig + ihdr(quint32(p.w), quint32(p.h), p.depth, p.ctype, interlace) + extra + chunk("IDAT", z.left(a)) +
           chunk("IDAT", QByteArray()) + chunk("IDAT", z.mid(a, b - a)) + chunk("IDAT", z.mid(b)) + chunk("IEND", QByteArray());
}

RawPicture randomPicture(QRandomGenerator &rnd, int w, int h, int depth, int ctype, bool withTrns)
{
    RawPicture p;
    p.w = w;
    p.h = h;
    p.depth = depth;
    p.ctype = ctype;
    const int ch = channelsOfType(ctype);
    const int entries = ctype == 3 ? 1 + int(rnd.bounded(1 << depth)) : 0;
    const int maxValue = ctype == 3 ? entries - 1 : (1 << depth) - 1;
    for (int i = 0; i < w * h; ++i) {
        QList<int> px;
        for (int c = 0; c < ch; ++c)
            px << int(rnd.bounded(maxValue + 1));
        p.pixels << px;
    }
    if (ctype == 3) {
        for (int i = 0; i < entries * 3; ++i)
            p.plte += char(rnd.bounded(256));
        if (withTrns)
            for (int i = 0; i < 1 + int(rnd.bounded(entries)); ++i)
                p.trns += char(rnd.bounded(256));
    } else if (withTrns && (ctype == 0 || ctype == 2)) {
        for (int c = 0; c < ch; ++c)   // the colour of the first pixel is the transparent one
            p.trns += be32(quint32(p.pixels[0][c])).mid(2);
    }
    return p;
}

// ------------------------------------------------------------------ the reviewer's IDAT bombs (mkpng2.py)

// a zlib stream of `prefix` and then `mib` MiB of zeros, made in a moment: one MiB of zeros is packed
// once after a full flush (it refers to nothing before it) and repeated; the Adler-32 at the end is the
// one of the whole data
QByteArray bombStream(const QByteArray &prefix, int mib)
{
    z_stream z{};
    deflateInit(&z, 9);
    auto pack = [&z](const QByteArray &in, int flush) {
        QByteArray out;
        char buf[65536];
        z.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(in.constData()));
        z.avail_in = uInt(in.size());
        do {
            z.next_out = reinterpret_cast<Bytef *>(buf);
            z.avail_out = sizeof(buf);
            deflate(&z, flush);
            out.append(buf, qsizetype(sizeof(buf) - z.avail_out));
        } while (z.avail_out == 0 || z.avail_in > 0);
        return out;
    };
    const QByteArray zeros(1 << 20, '\0');
    QByteArray out = pack(prefix, Z_FULL_FLUSH);
    const QByteArray block = pack(zeros, Z_FULL_FLUSH);
    QByteArray tail = pack(QByteArray(), Z_FINISH);
    deflateEnd(&z);
    tail.chop(4);
    out.reserve(out.size() + qsizetype(mib) * block.size() + tail.size() + 4);
    for (int i = 0; i < mib; ++i)
        out += block;
    out += tail;
    uLong adler = adler32(adler32(0L, Z_NULL, 0), reinterpret_cast<const Bytef *>(prefix.constData()), uInt(prefix.size()));
    const uLong zeroAdler = adler32(adler32(0L, Z_NULL, 0), reinterpret_cast<const Bytef *>(zeros.constData()), uInt(zeros.size()));
    for (int i = 0; i < mib; ++i)
        adler = adler32_combine(adler, zeroAdler, z_off_t(zeros.size()));
    return out + be32(quint32(adler));
}

QByteArray pngOfStream(int w, int h, const QList<QByteArray> &idats, int depth = 8, int ctype = 6)
{
    QByteArray out = kSig + ihdr(quint32(w), quint32(h), depth, ctype);
    for (const QByteArray &d : idats)
        out += chunk("IDAT", d);
    return out + chunk("IEND", QByteArray());
}

QList<QByteArray> split(const QByteArray &d, int each)
{
    QList<QByteArray> parts;
    for (qsizetype i = 0; i < d.size(); i += each)
        parts << d.mid(i, each);
    return parts;
}

// t1d of mktheme3.py: four 1 x 1 pictures that inflate to 7.8 GB each, 90000 random bytes after each
// stream (they keep the zip's packing ratio low), in a zip whose entries are deflated
QByteArray bombTheme(const QByteArray &stream)
{
    QRandomGenerator rnd(7);
    QMap<QString, QByteArray> files;
    for (const char *n : {"a.png", "b.png", "c.png", "d.png"}) {
        QByteArray tail(90000, '\0');
        for (char &c : tail)
            c = char(rnd.bounded(256));
        files.insert(QString::fromLatin1(n), pngOfStream(1, 1, {stream + tail}));
    }
    files.insert(QStringLiteral("theme.ini"), "[theme]\nformat = 1\nname = IDAT bomb small\nid = idat-bomb-small\npreview = a.png\n"
                                              "[pictures]\ntoolbar = b.png\nlist = c.png\n[icons]\nsearch = d.png\n");
    return zip(files);
}

} // namespace

class TstThemesReview : public QObject {
    Q_OBJECT
private:
    QTemporaryDir m_dir;
    QString path(const QString &name) const { return m_dir.filePath(name); }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        Colors::setSystemSchemeOverride(0);
        Manager::instance()->setProfileDir(path(QStringLiteral("profile")));
        // [iss-13] as main() does before any window: labels, boxes and tips are plain text unless set otherwise
        // (the theme windows use plain QLabels, the one way of the program, since iss-13)
        installPlainTextRule(qApp);
    }

    // ------------------------------------------------------------------ H2: PNG

    // first: the peak memory of the largest legal pictures (nothing else has filled the process yet)
    void pngDecodingIsBounded()
    {
        QString why;
        // h03b: a 4096 x 4096 picture named twice and a 1024 x 1024 preview: legal, decoded once
        QMap<QString, QByteArray> f;
        f.insert(QStringLiteral("pictures/a.png"), zeroPng(4096, 4096));
        f.insert(QStringLiteral("preview.png"), zeroPng(1024, 1024));
        const QByteArray h03b = themeZip(manifest(QStringLiteral("preview = preview.png\n[pictures]\ntoolbar = pictures/a.png\nlist = pictures/a.png\n")), f);
        f.clear();
        const long before = rssKb();
        ThemePtr t;
        QElapsedTimer timer;
        timer.start();
        const long peak = peakRssKbDuring([&] { t = readThemeData(h03b, QStringLiteral("h03b.octotheme"), &why); });
        const qint64 ms = timer.elapsed();
        QVERIFY2(t, qPrintable(why));
        QCOMPARE(t->pictures.value(int(Area::Toolbar)).image.size(), QSize(4096, 4096));
        // decoded once: both areas share the same pixels
        QCOMPARE(t->pictures.value(int(Area::Toolbar)).image.constBits(), t->pictures.value(int(Area::List)).image.constBits());
        qInfo("h03b (4096 x 4096 named twice + 1024 x 1024 preview): %lld ms, RSS %ld KiB -> peak %ld KiB (-1: not measured)", ms, before, peak);
        // the pictures kept (64 + 4 MiB) and two rows: nothing else is allocated by a decoding
        if (before > 0)
            QVERIFY2((peak - before) * 1024 < 68 * 1024 * 1024 + 24 * 1024 * 1024, qPrintable(QString::number(peak - before)));
        t.reset();
        // h03: two 16-bit 4096 x 4096 pictures: 128 MiB kept, the budget exactly: read, and a decoding of
        // a 16-bit picture takes no more than the picture it makes
        f.insert(QStringLiteral("pictures/a.png"), zeroPng(4096, 4096, 16, 6));
        f.insert(QStringLiteral("pictures/b.png"), f.value(QStringLiteral("pictures/a.png")));
        const QByteArray h03 = themeZip(manifest(QStringLiteral("[pictures]\ntoolbar = pictures/a.png\nlist = pictures/b.png\n")), f);
        timer.restart();
        const long before16 = rssKb();
        const long peak16 = peakRssKbDuring([&] { t = readThemeData(h03, QStringLiteral("h03.octotheme"), &why); });
        QVERIFY2(t, qPrintable(why));
        qInfo("h03 (two 16-bit 4096 x 4096): read in %lld ms, peak %ld KiB over %ld KiB", timer.elapsed(), peak16 - before16, before16);
        if (before16 > 0)
            QVERIFY2((peak16 - before16) * 1024 < limits::kDecodedBytes + 24 * 1024 * 1024, qPrintable(QString::number(peak16 - before16)));
        t.reset();
        // h03d: a third one: over the budget, refused from the header (nothing of it is inflated)
        f.insert(QStringLiteral("pictures/c.png"), f.value(QStringLiteral("pictures/a.png")));
        const QByteArray h03d = themeZip(manifest(QStringLiteral("[pictures]\ntoolbar = pictures/a.png\nlist = pictures/b.png\n"
                                                                 "newsbar = pictures/c.png\n")), f);
        f.clear();
        QVERIFY(!readThemeData(h03d, QStringLiteral("h03d.octotheme"), &why));
        QVERIFY2(why.contains(QLatin1String("when they are opened")), qPrintable(why));
        // 16-bit pictures within the budget are read (1024 x 1024 x 16 bits)
        QImage img;
        QVERIFY2(checkPng(zeroPng(1024, 1024, 16, 6), limits::kPreviewSide, &img, &why), qPrintable(why));
        QCOMPARE(img.format(), QImage::Format_ARGB32_Premultiplied);
        // h03c: one interlaced 16-bit picture at the side limit: the largest single decoding there is; what
        // the process takes is the picture made (64 MiB) and two rows
        const QByteArray h03c = zeroPng(4096, 4096, 16, 6, 1);
        bool ok = false;
        const long base = rssKb();
        const long peakC = peakRssKbDuring([&] { ok = checkPng(h03c, limits::kPictureSide, &img, &why); });
        QVERIFY2(ok, qPrintable(why));
        if (base > 0) {
            qInfo("h03c (one interlaced 16-bit 4096 x 4096): peak %ld KiB over %ld KiB", peakC - base, base);
            QVERIFY2((peakC - base) * 1024 <= 64 * 1024 * 1024 + 16 * 1024 * 1024, qPrintable(QString::number(peakC - base)));
        }
        img = QImage();
    }

    void pngChunksAreWalkedFirst()
    {
        QString why;
        QImage img;
        // h01: 900 zTXt chunks of 7.9 MB each (6.9 MB file) in the preview: stripped, never unpacked
        const QByteArray bomb = textBomb("zTXt", 900, 7900000);
        QVERIFY(bomb.size() < limits::kEntryBytes);
        QElapsedTimer timer;
        timer.start();
        QVERIFY2(checkPng(bomb, limits::kPreviewSide, &img, &why), qPrintable(why));
        QVERIFY2(timer.elapsed() < 500, qPrintable(QString::number(timer.elapsed())));
        QVERIFY(img.textKeys().isEmpty());   // decoded pictures carry no text
        QSize size;
        QVERIFY(pngSize(bomb, 64, &size, &why));
        QCOMPARE(size, QSize(8, 8));
        // the same as a theme: the list's info read and the full read
        const QString h01 = path(QStringLiteral("h01-ztxt-bomb-preview.octotheme"));
        QVERIFY(writeBytes(h01, themeZip(manifest(QStringLiteral("preview = preview.png\n"), QStringLiteral("ZTXT")),
                                         {{QStringLiteral("preview.png"), bomb}})));
        timer.restart();
        QVERIFY2(readThemeInfo(h01, &why), qPrintable(why));
        QVERIFY2(timer.elapsed() < 1000, qPrintable(QString::number(timer.elapsed())));
        // h01b iTXt, h02 iCCP (a colour profile that unpacks to 7.9 MB), eXIf, APNG: stripped
        QVERIFY(checkPng(textBomb("iTXt", 900, 7900000), limits::kPreviewSide, &img, &why));
        const QByteArray base = png(8, 8);
        for (const char *type : {"iCCP", "eXIf", "acTL", "fcTL", "fdAT", "tEXt", "gAMA", "sRGB", "pHYs", "abcd"}) {
            const QByteArray data = qstrcmp(type, "iCCP") == 0 ? QByteArray("p\0\0", 3) + zlibOf(QByteArray(7900000, '\0'))
                                                               : QByteArray(16, 'x');
            const QByteArray p = base.left(33) + chunk(type, data) + base.mid(33);
            QVERIFY2(pngSize(p, 64, &size, &why), type);
            QVERIFY2(checkPng(p, 64, &img, &why), type);
            QVERIFY2(img.textKeys().isEmpty(), type);
        }
        // refused: an unknown critical chunk, a bad checksum, the image data split,
        // no IHDR first, a bit depth that does not exist
        QVERIFY(!checkPng(base.left(33) + chunk("ABCD", "x") + base.mid(33), 64, &img, &why));
        QVERIFY2(why.contains(QLatin1String("ABCD")), qPrintable(why));
        QByteArray badCrc = base;
        badCrc[29] = char(badCrc[29] ^ 1);
        QVERIFY(!checkPng(badCrc, 64, &img, &why));
        QVERIFY(checkPng(base + "trailing", 64, &img, &why));   // round 4: bytes after IEND are never read
        {
            const QByteArray idat = zlibOf(QByteArray(8 * (1 + 8 * 4), '\0'));
            const QByteArray split = kSig + ihdr(8, 8) + chunk("IDAT", idat.left(5)) + chunk("tEXt", "a") +
                                     chunk("IDAT", idat.mid(5)) + chunk("IEND", QByteArray());
            QVERIFY(!checkPng(split, 64, &img, &why));
        }
        QVERIFY(!checkPng(kSig + chunk("IDAT", "x") + base.mid(8), 64, &img, &why));
        QVERIFY(!checkPng(kSig + ihdr(8, 8, 7, 6) + base.mid(33), 64, &img, &why));
        // h11: one bomb picture named by every icon, every area and the preview: read once, fast
        QString ini = QStringLiteral("preview = b.png\n[icons]\n");
        for (const char *n : {"networks", "sharedfiles", "chat", "search", "hotlist", "transfers", "bandwidth", "ignored",
                                 "settings", "help"})
            ini += QLatin1String(n) + QStringLiteral(" = b.png\n");
        ini += QStringLiteral("[pictures]\ntoolbar = b.png\nlist = b.png\nnewsbar = b.png\nabout = b.png\n");
        const QString h11 = path(QStringLiteral("h11-ztxt-bomb-everywhere.octotheme"));
        QVERIFY(writeBytes(h11, themeZip(manifest(ini, QStringLiteral("Many")), {{QStringLiteral("b.png"), bomb}})));
        timer.restart();
        ThemePtr t = readTheme(h11, &why);
        const qint64 ms = timer.elapsed();
        QVERIFY2(t, qPrintable(why));
        qInfo("h11 (one 6.9 MB zTXt bomb named 15 times): %lld ms", ms);
        QVERIFY2(ms < 1000, qPrintable(QString::number(ms)));
        // h09: a PNG named .md is no picture of a theme
        QVERIFY(!readThemeData(themeZip(manifest(QStringLiteral("[icons]\nsearch = a.md\n")), {{QStringLiteral("a.md"), png(16, 16)}}),
                               QStringLiteral("h09"), &why));
    }

    void maximalLegalThemeIsQuick()
    {
        // h10: every icon at its largest (85, 256 and 256 pixels): the largest set of pictures a theme can
        // name besides the four areas
        QString ini = QStringLiteral("preview = preview.png\n[icons]\n");
        QMap<QString, QByteArray> f;
        const QByteArray small = zeroPng(85, 85), large = zeroPng(256, 256);
        for (const char *n : {"networks", "sharedfiles", "chat", "search", "hotlist", "transfers", "bandwidth", "ignored",
                                 "settings", "help", "sharefolder", "unsharefolder", "refresh", "opennewsearch", "browse",
                                 "folder", "file", "information"}) {
            const QString name = QLatin1String(n);
            ini += QStringLiteral("%1 = i/%1.png\n").arg(name);
            f.insert(QStringLiteral("i/%1.png").arg(name), small);
            f.insert(QStringLiteral("i/%1@2x.png").arg(name), large);
            f.insert(QStringLiteral("i/%1@3x.png").arg(name), large);
        }
        f.insert(QStringLiteral("preview.png"), zeroPng(1024, 1024));
        ini += QStringLiteral("[pictures]\ntoolbar = p/a.png\nlist = p/b.png\n");
        f.insert(QStringLiteral("p/a.png"), zeroPng(4096, 2048));
        f.insert(QStringLiteral("p/b.png"), zeroPng(2048, 4096));
        const QByteArray z = themeZip(manifest(ini), f);
        QString why;
        QElapsedTimer timer;
        timer.start();
        ThemePtr t = readThemeData(z, QStringLiteral("h10"), &why);
        const qint64 ms = timer.elapsed();
        QVERIFY2(t, qPrintable(why));
        qInfo("a theme with every icon at its largest, a 1024 x 1024 preview and two 32 MB pictures: %lld ms", ms);
        QVERIFY2(ms < 1000, qPrintable(QString::number(ms)));
    }

    // ------------------------------------------------------------------ M2: WAV

    void wavIsRebuilt()
    {
        QString why;
        QByteArray out;
        const QByteArray samples(800, char(0x80));
        const QByteArray good = wavFile({{1, 1, 8000, 8}}, {samples});
        QVERIFY2(cleanWav(good, &out, &why), qPrintable(why));
        QCOMPARE(out, good);   // a plain file stays as it is
        // h04: the first fmt says MPEG Layer 3, the last PCM
        QVERIFY(!cleanWav(wavFile({{0x55, 1, 8000, 8}, {1, 1, 8000, 8}}, {samples}), &out, &why));
        // h05: two data chunks, the first 250 s long, the last tiny
        QVERIFY(!cleanWav(wavFile({{1, 1, 8000, 8}}, {QByteArray(2000000, char(0x80)), QByteArray(10, char(0x80))}), &out, &why));
        // data before fmt, no data, not PCM, a RIFF size that is not the file's
        QByteArray dataFirst = "RIFF" + le32(4 + 8 + 800 + 24) + "WAVE" + "data" + le32(800) + samples + "fmt " + le32(16) +
                               le16(1) + le16(1) + le32(8000) + le32(8000) + le16(1) + le16(8);
        QVERIFY(!cleanWav(dataFirst, &out, &why));
        QVERIFY(!cleanWav(wavFile({{1, 1, 8000, 8}}, {}), &out, &why));
        QVERIFY(!cleanWav(wavFile({{3, 1, 8000, 32}}, {samples}), &out, &why));
        QByteArray lying = good;
        lying.replace(4, 4, le32(quint32(good.size())));
        QVERIFY(!cleanWav(lying, &out, &why));
        QVERIFY(!cleanWav(good + "xx", &out, &why));
        // a LIST chunk (editors write one) is left out of what a player gets
        const QByteArray withList = wavFile({{1, 2, 22050, 16}}, {QByteArray(4000, '\0')}, "LIST" + le32(6) + "INFOab");
        QVERIFY2(cleanWav(withList, &out, &why), qPrintable(why));
        QVERIFY(!out.contains("LIST"));
        QCOMPARE(out.size(), 44 + 4000);
        // the sound stored in a theme is the rebuilt one
        ThemePtr t = readThemeData(themeZip(manifest(QStringLiteral("[sounds]\nmessage = s.wav\n")), {{QStringLiteral("s.wav"), withList}}),
                                   QStringLiteral("w"), &why);
        QVERIFY2(t, qPrintable(why));
        QCOMPARE(t->sounds.value(QStringLiteral("message")), out);
    }

    // ------------------------------------------------------------------ fonts: none from theme files

    void fontFilesAreNotUsed()
    {
        QString why;
        ThemePtr t = readThemeData(themeZip(manifest(QStringLiteral("[fonts]\nnormal = DejaVu Sans, 9\nfiles = fonts/f.ttf\n")),
                                            {{QStringLiteral("fonts/f.ttf"), fileBytes(QStringLiteral(":/mx/fonts/tahoma.ttf"))}}),
                                   QStringLiteral("f"), &why);
        QVERIFY2(t, qPrintable(why));
        QCOMPARE(t->fontNormal, QStringLiteral("DejaVu Sans,9"));
        bool noted = false;
        for (const QString &w : t->warnings)
            noted = noted || w.contains(QLatin1String("[fonts] files is ignored"));
        QVERIFY2(noted, qPrintable(t->warnings.join(QLatin1Char('\n'))));
    }

    // ------------------------------------------------------------------ M1: pipes and links

    void pipesNeverBlock()
    {
#ifdef Q_OS_UNIX
        QString why;
        // fifo-theme: a.png of a folder theme is a pipe
        const QString folder = path(QStringLiteral("fifo-theme"));
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(writeBytes(folder + QStringLiteral("/theme.ini"), manifest(QStringLiteral("preview = a.png\n"), QStringLiteral("Fifo"))));
        QCOMPARE(::mkfifo(QFile::encodeName(folder + QStringLiteral("/a.png")).constData(), 0600), 0);
        QElapsedTimer timer;
        timer.start();
        QVERIFY(!readTheme(folder, &why));
        QVERIFY2(why.contains(QLatin1String("not a regular file")), qPrintable(why));
        QVERIFY(!readThemeInfo(folder, &why));
        // a pipe named .octotheme, and a link to a theme file inside a folder theme
        QVERIFY(::mkfifo(QFile::encodeName(path(QStringLiteral("pipe.octotheme"))).constData(), 0600) == 0);
        QVERIFY(!readTheme(path(QStringLiteral("pipe.octotheme")), &why));
        QByteArray data;
        QVERIFY(!readRegularFile(path(QStringLiteral("pipe.octotheme")), 1000, &data, &why));
        const QString linked = path(QStringLiteral("link-theme"));
        QVERIFY(QDir().mkpath(linked));
        QVERIFY(writeBytes(linked + QStringLiteral("/theme.ini"), manifest(QString(), QStringLiteral("Link"))));
        QVERIFY(QFile::link(QStringLiteral("/etc/hostname"), linked + QStringLiteral("/x.txt")));
        QVERIFY(!readTheme(linked, &why));
        QVERIFY2(why.contains(QLatin1String("link")), qPrintable(why));
        QVERIFY2(timer.elapsed() < 1000, "a pipe made the reader wait");
        // the same in the themes folder of a profile whose chosen theme is that folder
        const QString profile = path(QStringLiteral("p-fifo"));
        Manager *m = Manager::instance();
        m->setProfileDir(profile);
        QVERIFY(QDir().mkpath(m->themesDir()));
        QVERIFY(QFile::rename(folder, m->themesDir() + QStringLiteral("/fifo")));
        QVERIFY(::mkfifo(QFile::encodeName(m->themesDir() + QStringLiteral("/pipe.octotheme")).constData(), 0600) == 0);
        SimpleSettings s;
        s.setValue(QString(keys::ui::Theme), QStringLiteral("fifo"));
        s.setValue(QString(keys::ui::ThemeApplied), QStringLiteral("classic"));
        // --theme classic: no installed theme is read at all
        const int reads = m->readCount();
        m->setStartTheme(QStringLiteral("classic"));
        timer.restart();
        Colors::instance()->attach(&s);
        QCOMPARE(m->readCount(), reads);
        QCOMPARE(m->appliedId(), QStringLiteral("classic"));
        QCOMPARE(s.s(keys::ui::Theme), QStringLiteral("classic"));
        // a start without it: the pipe theme is refused, Classic shown, nothing waits; the list as well
        s.setValue(QString(keys::ui::Theme), QStringLiteral("fifo"));
        restart(s);
        QCOMPARE(m->appliedId(), QStringLiteral("classic"));
        (void)m->available();
        QVERIFY2(timer.elapsed() < 1000, "a pipe in the themes folder made the start wait");
        Colors::instance()->attach(nullptr);
        m->setProfileDir(path(QStringLiteral("profile")));
#else
        QSKIP("pipes are a POSIX matter");
#endif
    }

    // ------------------------------------------------------------------ H2 round 2: our own PNG reader

    // every colour type, bit depth, filter and interlacing: our reader makes the picture Qt's makes
    void pngReaderMatchesQt()
    {
        QRandomGenerator rnd(511);
        struct Kind { int ctype, depth; };
        const Kind kinds[] = {{0, 1}, {0, 2}, {0, 4}, {0, 8}, {0, 16}, {2, 8}, {2, 16}, {3, 1}, {3, 2}, {3, 4}, {3, 8},
                              {4, 8}, {4, 16}, {6, 8}, {6, 16}};
        const QSize sizes[] = {{1, 1}, {3, 5}, {9, 2}, {17, 9}, {33, 40}};
        int compared = 0;
        for (const Kind &k : kinds)
            for (const QSize &sz : sizes)
                for (int interlace = 0; interlace < 2; ++interlace)
                    for (int trns = 0; trns < ((k.ctype == 4 || k.ctype == 6) ? 1 : 2); ++trns) {
                        const RawPicture raw = randomPicture(rnd, sz.width(), sz.height(), k.depth, k.ctype, trns);
                        const QByteArray file = encodePng(raw, interlace, 5);
                        const QString what = QStringLiteral("type %1, %2 bits, %3 x %4%5%6")
                                                 .arg(k.ctype).arg(k.depth).arg(sz.width()).arg(sz.height())
                                                 .arg(interlace ? QStringLiteral(", interlaced") : QString(),
                                                      trns ? QStringLiteral(", tRNS") : QString());
                        QImage ours, qt;
                        QString why;
                        QVERIFY2(checkPng(file, 64, &ours, &why), qPrintable(what + QStringLiteral(": ") + why));
                        // gray and true colour with tRNS: Qt's reader does not follow the PNG rule for 16-bit
                        // RGB (a pixel of exactly the tRNS colour gets an alpha of its own). The reference is
                        // Qt's picture without tRNS, with the pixels of exactly that colour transparent
                        const bool keyed = trns && (k.ctype == 0 || k.ctype == 2);
                        RawPicture opaque = raw;
                        opaque.trns.clear();
                        QVERIFY2(qt.loadFromData(keyed ? encodePng(opaque, interlace, 5) : file, "PNG"), qPrintable(what));
                        qt = qt.convertToFormat(QImage::Format_ARGB32_Premultiplied);
                        if (keyed)
                            for (int y = 0; y < raw.h; ++y)
                                for (int x = 0; x < raw.w; ++x)
                                    if (raw.pixels[y * raw.w + x] == raw.pixels[0])
                                        qt.setPixel(x, y, 0);
                        QCOMPARE(ours.format(), QImage::Format_ARGB32_Premultiplied);
                        QCOMPARE(ours.size(), qt.size());
                        int worst = 0;
                        for (int y = 0; y < qt.height(); ++y)
                            for (int x = 0; x < qt.width(); ++x) {
                                const QRgb a = ours.pixel(x, y), b = qt.pixel(x, y);
                                worst = std::max({worst, qAbs(qRed(a) - qRed(b)), qAbs(qGreen(a) - qGreen(b)), qAbs(qBlue(a) - qBlue(b)),
                                                  qAbs(qAlpha(a) - qAlpha(b))});
                            }
                        // 16-bit samples: Qt rounds through its 64-bit format, at most one step apart
                        QVERIFY2(worst <= (k.depth == 16 ? 1 : 0), qPrintable(what + QStringLiteral(": off by %1").arg(worst)));
                        ++compared;
                    }
        // the five filters one by one
        for (int f = 0; f < 5; ++f) {
            const RawPicture raw = randomPicture(rnd, 21, 13, 8, 6, false);
            QImage ours, qt;
            QString why;
            const QByteArray file = encodePng(raw, 0, f);
            QVERIFY2(checkPng(file, 64, &ours, &why), qPrintable(why));
            QVERIFY(qt.loadFromData(file, "PNG"));
            QCOMPARE(ours, qt.convertToFormat(QImage::Format_ARGB32_Premultiplied));
            ++compared;
        }
        qInfo("%d pictures read alike by our reader and Qt's", compared);
        // refused where Qt guesses: a palette index outside the palette (p4b), tRNS longer than the
        // palette (p4c), a filter that does not exist, a stream too short (p7)
        QImage img;
        QString why;
        RawPicture oob = randomPicture(rnd, 16, 16, 8, 3, false);
        oob.plte = QByteArray("\x10\x20\x30\x40\x50\x60", 6);
        for (auto &px : oob.pixels)
            px[0] = 255;
        QVERIFY(!checkPng(encodePng(oob, 0, 0), 64, &img, &why));
        QVERIFY2(why.contains(QLatin1String("palette")), qPrintable(why));
        RawPicture longTrns = oob;
        for (auto &px : longTrns.pixels)
            px[0] = 1;
        longTrns.trns = QByteArray(200, '\x80');
        QVERIFY(!checkPng(encodePng(longTrns, 0, 0), 64, &img, &why));
        QByteArray badFilter = zlibOf(QByteArray(1, '\x05') + QByteArray(4, '\0'));
        QVERIFY(!checkPng(pngOfStream(1, 1, {badFilter}), 64, &img, &why));
        QVERIFY(!checkPng(pngOfStream(64, 64, {zlibOf(QByteArray(10, '\0'))}), 64, &img, &why));
    }

    // the reviewer's p1 ... p9 (mkpng2.py): the image data is inflated by us into the rows IHDR gives,
    // and the first byte too many ends it. The time does not depend on what the stream would unpack to
    void imageDataIsInflatedByUs()
    {
        QString why;
        QImage img;
        QElapsedTimer timer;
        const QByteArray s1 = bombStream(QByteArray("\0\xff\0\0\xff", 5), 7900);   // 7.9 GB from 7.7 MB
        qInfo("bomb stream: %lld bytes, unpacks to 7900 MiB", qint64(s1.size()));
        const QByteArray row32 = QByteArray(1, '\0') + QByteArray(128, '\x80');
        const struct { const char *name; QByteArray file; } bombs[] = {
            {"p1 1 x 1, 7.9 GB in one IDAT", pngOfStream(1, 1, {s1})},
            {"p1b the same in 64 KB IDAT chunks", pngOfStream(1, 1, split(s1, 65536))},
            {"p1c 32 x 32, 7.9 GB", pngOfStream(32, 32, {bombStream(row32.repeated(32), 7900)})},
            {"p8 bytes after the stream end", pngOfStream(1, 1, {zlibOf(QByteArray("\0\xff\0\0\xff", 5)) + QByteArray(7 << 20, 'g')})},
            {"p9 a second stream after the first", pngOfStream(1, 1, {zlibOf(QByteArray("\0\xff\0\0\xff", 5)) + s1})},
            {"an empty IDAT after the stream, then data", pngOfStream(1, 1, {zlibOf(QByteArray("\0\xff\0\0\xff", 5)), QByteArray(), "x"})},
            {"p7 a stream too short", pngOfStream(64, 64, {zlibOf(QByteArray(10, '\0'))})},
        };
        for (const auto &b : bombs) {
            timer.restart();
            const bool ok = checkPng(b.file, limits::kPictureSide, &img, &why);
            const qint64 ms = timer.elapsed();
            qInfo("%s: refused in %lld ms (%s)", b.name, ms, qPrintable(why));
            QVERIFY2(!ok, b.name);
            QVERIFY2(ms < 100, b.name);
        }
        // the cap is computed from IHDR (Adam7: the sum of the passes) and is exact: one byte less or
        // more is refused
        QCOMPARE(pngImageDataBytes(pngOfStream(1, 1, {s1}), 64), qint64(5));
        QCOMPARE(pngImageDataBytes(zeroPng(8, 8, 1, 0, 1), 64), qint64(2 + 2 + 2 + 4 + 4 + 8 + 8));   // the seven passes
        const QByteArray exact = QByteArray(1, '\0') + QByteArray(4, '\x7f');
        QVERIFY(checkPng(pngOfStream(1, 1, {zlibOf(exact)}), 64, &img, &why));
        QVERIFY(!checkPng(pngOfStream(1, 1, {zlibOf(exact.left(4))}), 64, &img, &why));
        QVERIFY(!checkPng(pngOfStream(1, 1, {zlibOf(exact + '\0')}), 64, &img, &why));
        // honest pictures: p2 (1-bit 4096 x 4096), p3 (interlaced 16-bit 2048 x 2048), p4 (palette 1 bit
        // with 256 entries named), p5 (4000 IDAT chunks)
        timer.restart();
        QVERIFY2(checkPng(zeroPng(4096, 4096, 1, 0), limits::kPictureSide, &img, &why), qPrintable(why));
        qInfo("p2 1-bit 4096 x 4096: %lld ms", timer.elapsed());
        timer.restart();
        QVERIFY2(checkPng(zeroPng(2048, 2048, 16, 6, 1), limits::kPictureSide, &img, &why), qPrintable(why));
        qInfo("p3 interlaced 16-bit 2048 x 2048: %lld ms", timer.elapsed());
        QVERIFY(!checkPng(kSig + ihdr(16, 16, 1, 3) + chunk("PLTE", QByteArray(768, '\x10')) + chunk("IDAT", zlibOf(QByteArray(16 * 3, '\0'))) +
                              chunk("IEND", QByteArray()), 64, &img, &why));   // 256 entries for 1 bit: refused
        const QByteArray z5 = zlibOf((QByteArray(1, '\0') + QByteArray(256, '\x22')).repeated(64));
        QVERIFY2(checkPng(pngOfStream(64, 64, split(z5, qMax(1, int(z5.size() / 3990)))), 64, &img, &why), qPrintable(why));
        img = QImage();
    }

    // a theme of IDAT bombs (the reviewer's t1d, 414 KB): refused as fast as any small theme, as a file,
    // as a folder, in the list and at a start with it chosen
    void bombThemesAreQuick()
    {
        Manager *m = Manager::instance();
        QString why, id;
        const QByteArray stream = bombStream(QByteArray("\0\xff\0\0\xff", 5), 7800);
        const QByteArray theme = bombTheme(stream);
        const QString file = path(QStringLiteral("t1d-idat-bomb-small.octotheme"));
        QVERIFY(writeBytes(file, theme));
        qInfo("t1d: %lld bytes", qint64(theme.size()));
        QElapsedTimer timer;
        timer.start();
        QVERIFY(!readTheme(file, &why));
        qInfo("t1d read as a file: refused in %lld ms (%s)", timer.elapsed(), qPrintable(why));
        QVERIFY2(why.contains(QLatin1String("image data")), qPrintable(why));
        QVERIFY(timer.elapsed() < 1000);
        timer.restart();
        QVERIFY(!readThemeData(theme, file, &why));   // the install question reads the bytes once
        QVERIFY(timer.elapsed() < 1000);
        // a folder theme of the same pictures
        const QString folder = path(QStringLiteral("t1d-folder"));
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(writeBytes(folder + QStringLiteral("/theme.ini"), "[theme]\nformat = 1\nname = Bomb folder\npreview = a.png\n"
                                                                  "[pictures]\ntoolbar = b.png\n"));
        QVERIFY(writeBytes(folder + QStringLiteral("/a.png"), pngOfStream(1, 1, {stream})));
        QVERIFY(writeBytes(folder + QStringLiteral("/b.png"), pngOfStream(1, 1, {stream})));
        timer.restart();
        QVERIFY(!readTheme(folder, &why));
        qInfo("t1d as a folder: refused in %lld ms", timer.elapsed());
        QVERIFY(timer.elapsed() < 1000);
        // in the themes folder: the list, then a start with it chosen
        SimpleSettings s;
        Colors::instance()->attach(&s);
        QVERIFY(QDir().mkpath(m->themesDir()));
        QVERIFY(QFile::copy(file, m->themesDir() + QStringLiteral("/idat-bomb-small.octotheme")));
        timer.restart();
        bool listed = false;
        for (const Entry &e : m->available())
            if (e.id == QLatin1String("idat-bomb-small"))
                listed = !e.error.isEmpty();
        qInfo("the list with t1d installed: %lld ms", timer.elapsed());
        QVERIFY(listed);   // listed as damaged
        QVERIFY(timer.elapsed() < 1000);
        s.setValue(QString(keys::ui::Theme), QStringLiteral("idat-bomb-small"));
        timer.restart();
        restart(s);
        qInfo("a start with t1d chosen: %lld ms, %s shown", timer.elapsed(), qPrintable(m->appliedId()));
        QCOMPARE(m->appliedId(), QStringLiteral("classic"));
        QVERIFY(timer.elapsed() < 1000);
        s.setValue(QString(keys::ui::Theme), QStringLiteral("classic"));
        QFile::remove(m->themesDir() + QStringLiteral("/idat-bomb-small.octotheme"));
        Colors::instance()->attach(nullptr);
    }

    // ------------------------------------------------------------------ H3 round 2: a --theme <file> run

    // every action of the Appearance and Themes pages during a --theme <file> run, then a normal start:
    // what is stored is what the user chose, the user's own colours and fonts stay, nothing of the file's
    // theme is ever stored. Reset in such a run gives the stored settings the values of the stored theme
    // (the theme of ui/themeApplied); the screen keeps showing the file's theme for the run.
    void trialRunStoresNothingOfItsTheme()
    {
        Manager *m = Manager::instance();
        QString why, id;
        QStringList warn;
        const QString LB = QString(keys::colors::ListBackground), LT = QString(keys::colors::ListText),
                      CT = QString(keys::colors::ChatText), CB = QString(keys::colors::ChatBackground),
                      FN = QString(keys::ui::FontNormal);
        // the user's installed theme "mine" and the file tried
        QVERIFY(writeBytes(path(QStringLiteral("mine-r3.octotheme")),
                           themeZip(manifest(QStringLiteral("id = mine\n[colors]\nlistBackground = #224466\nlistText = #ddeeff\n"
                                                            "chatText = #334455\n[fonts]\nnormal = @system,10\n"), QStringLiteral("Mine")))));
        const QString tryFile = path(QStringLiteral("try-r3.octotheme"));
        QVERIFY(writeBytes(tryFile, themeZip(manifest(QStringLiteral("id = try\n[colors]\nlistBackground = #f1f2f3\nlistText = #e3e5e7\n"
                                                                     "chatText = #202021\nchatBackground = #fafafa\n[fonts]\nnormal = Verdana,11\n"),
                                                      QStringLiteral("Try")))));
        const QStringList tryValues = {QStringLiteral("#f1f2f3"), QStringLiteral("#e3e5e7"), QStringLiteral("#202021"),
                                       QStringLiteral("#fafafa"), QStringLiteral("Verdana,11")};
        // a profile: "mine" chosen, the chat text the user's own
        auto profile = [&](SimpleSettings &s) {
            Colors::instance()->attach(&s);
            if (!m->isInstalled(QStringLiteral("mine")))
                QVERIFY(m->install(path(QStringLiteral("mine-r3.octotheme")), &id, &warn, &why));
            QVERIFY(m->choose(QStringLiteral("mine"), &why));
            s.setValue(CT, QStringLiteral("#11aa22"));
            QCOMPARE(m->ownKeys(), QStringList{CT});
        };
        auto trial = [&](SimpleSettings &s) {
            Colors::instance()->attach(nullptr);
            m->setStartTheme(tryFile);
            Colors::instance()->attach(&s);
            QCoreApplication::processEvents();
            QVERIFY(m->isTrial());
            QCOMPARE(color(keys::colors::ListBackground), QColor(QStringLiteral("#f1f2f3")));   // the file's theme is shown
            QCOMPARE(m->storedThemeName(), QStringLiteral("Mine"));
        };
        // after the normal start: the stored settings are those of `theme` except the user's own `own`
        auto check = [&](SimpleSettings &s, const QString &theme, const QMap<QString, QString> &own, const char *action) {
            restart(s);
            QVERIFY2(!m->isTrial(), action);
            QCOMPARE(m->appliedId(), theme);
            const ThemePtr t = m->load(theme, &why);
            const ThemePtr classic = m->load(QStringLiteral("classic"), &why);
            QVERIFY(t && classic);
            QStringList ownKeys = own.keys();
            QStringList stored = m->ownKeys();
            std::sort(ownKeys.begin(), ownKeys.end());
            std::sort(stored.begin(), stored.end());
            QVERIFY2(stored == ownKeys, qPrintable(QString::fromLatin1(action) + QStringLiteral(": own ") + stored.join(QLatin1Char(' '))));
            for (const QString &k : Manager::overlayKeys()) {
                const QString v = s.s(k);
                for (const QString &bad : tryValues)
                    QVERIFY2(v.compare(bad, Qt::CaseInsensitive) != 0 || own.value(k) == v,
                             qPrintable(QString::fromLatin1(action) + QStringLiteral(": the file theme's ") + k));
                const QString want = own.contains(k) ? own.value(k) : Manager::themeValue(*t, k);
                // an unset key has the schema's default (Classic's value)
                const QString have = v.isEmpty() ? Manager::themeValue(*classic, k) : v;
                const bool same = k.startsWith(QLatin1String("colors/")) ? QColor(have) == QColor(want) : have == want;
                QVERIFY2(same, qPrintable(QStringLiteral("%1: %2 = %3, not %4").arg(QString::fromLatin1(action), k, v, want)));
            }
            Colors::instance()->attach(nullptr);
        };
        const QMap<QString, QString> ownCT = {{CT, QStringLiteral("#11aa22")}};
        // Reset To Theme (all), Reset of the colours only
        for (const bool coloursOnly : {false, true}) {
            SimpleSettings s;
            profile(s);
            trial(s);
            m->resetToTheme(coloursOnly);
            QCOMPARE(color(keys::colors::ChatText), QColor(QStringLiteral("#202021")));   // the screen: still the file's
            QCOMPARE(QColor(s.s(CT)), QColor(QStringLiteral("#334455")));                // stored: Mine's
            check(s, QStringLiteral("mine"), {}, coloursOnly ? "Reset (colours)" : "Reset To Theme");
        }
        // a page's Reset of one key (an own one and one that is not)
        {
            SimpleSettings s;
            profile(s);
            trial(s);
            QVERIFY(m->resetKey(LB));
            QVERIFY(m->resetKey(CT));
            QVERIFY(m->resetKey(FN));
            check(s, QStringLiteral("mine"), {}, "a page's Reset");
        }
        // a colour and a font set by hand during the run, then the page's Reset of the colour
        {
            SimpleSettings s;
            profile(s);
            trial(s);
            s.setValue(CB, QStringLiteral("#010101"));
            s.setValue(FN, QStringLiteral("Tahoma,9"));
            QCOMPARE(color(keys::colors::ChatBackground), QColor(QStringLiteral("#010101")));
            check(s, QStringLiteral("mine"), {{CT, QStringLiteral("#11aa22")}, {CB, QStringLiteral("#010101")}, {FN, QStringLiteral("Tahoma,9")}},
                  "a colour and a font changed");
        }
        // the presets (Load Standard Dark / Light: choose Classic / Classic Light, reset the colours)
        for (const char *preset : {"classic", "classic-light"}) {
            SimpleSettings s;
            profile(s);
            trial(s);
            QVERIFY(m->choose(QString::fromLatin1(preset), &why));
            m->resetToTheme(true);
            check(s, QString::fromLatin1(preset), {}, preset);
        }
        // install another theme (not chosen), Export Current Look: nothing stored changes
        {
            SimpleSettings s;
            profile(s);
            trial(s);
            QVERIFY(writeBytes(path(QStringLiteral("other-r3.octotheme")),
                               themeZip(manifest(QStringLiteral("id = other\n[colors]\nlistBackground = #445566\n"), QStringLiteral("Other")))));
            QVERIFY(m->install(path(QStringLiteral("other-r3.octotheme")), &id, &warn, &why));
            QVERIFY(m->exportLook(path(QStringLiteral("export-r3.octotheme")), QStringLiteral("Exported"), QString(), &why));
            QVERIFY(m->isTrial());
            check(s, QStringLiteral("mine"), ownCT, "install and export");
        }
        // choose another theme on the Themes page, and through Settings (ui/theme): the trial ends
        {
            SimpleSettings s;
            profile(s);
            trial(s);
            QVERIFY(m->choose(QStringLiteral("other"), &why));
            QVERIFY(!m->isTrial());
            check(s, QStringLiteral("other"), ownCT, "choose another theme");
        }
        {
            SimpleSettings s;
            profile(s);
            trial(s);
            s.setValue(QString(keys::ui::Theme), QStringLiteral("modern-dark"));
            QTRY_VERIFY(!m->isTrial());
            check(s, QStringLiteral("modern-dark"), ownCT, "ui/theme set in Settings");
        }
        // the 5.x bookkeeping key reset in the run (Reset Defaults of the colours): the stored theme's colours
        {
            SimpleSettings s;
            profile(s);
            trial(s);
            s.setValue(QString(keys::colors::ThemeApplied), QStringLiteral("light"));
            QCoreApplication::processEvents();
            check(s, QStringLiteral("mine"), {}, "colors/themeApplied changed");
        }
        // the Themes page says what Reset does in such a run
        {
            uib::App app;
            app.start(path(QStringLiteral("p-trial")));
            m->setProfileDir(path(QStringLiteral("p-trial")));
            QVERIFY(m->startWith(tryFile, &why));
            app.mw->openSettings(QStringLiteral("appearance/themes"));
            auto *dlg = app.mw->findChild<SettingsDialog *>();
            QVERIFY(dlg);
            auto *back = dlg->findChild<WrapLabel *>(QStringLiteral("themeWayBack"));
            QVERIFY(back);
            QVERIFY2(back->text().contains(QLatin1String("nothing of it is stored")), qPrintable(back->text()));
            dlg->close();
            QVERIFY(m->choose(QStringLiteral("classic"), &why));
            app.stop();
            m->setProfileDir(path(QStringLiteral("profile")));
        }
        QVERIFY(m->remove(QStringLiteral("other"), &why));
        QVERIFY(m->remove(QStringLiteral("mine"), &why));
    }

    // ------------------------------------------------------------------ N1: the caches

    // four installed themes of two 4096 x 4096 pictures each, every one selected in the list and read for
    // Apply, one used, back to Classic: the caches keep small previews and one theme at most, and Classic
    // gives the memory back (the reviewer's model3.cpp)
    void cachesAreBounded()
    {
        SimpleSettings s;
        Colors::instance()->attach(&s);
        Manager *m = Manager::instance();
        QString why, id;
        QStringList warn;
        QMap<QString, QByteArray> f;
        // 64 + 61 + 2.5 MiB decoded: just within the budget of one theme
        f.insert(QStringLiteral("a.png"), zeroPng(4096, 4096, 8, 2));
        f.insert(QStringLiteral("b.png"), zeroPng(4096, 3900, 8, 6));
        f.insert(QStringLiteral("p.png"), zeroPng(1024, 640));
        const long start = rssKb();
        for (int i = 0; i < 4; ++i) {
            const QString file = path(QStringLiteral("big%1.octotheme").arg(i));
            QVERIFY(writeBytes(file, themeZip(manifest(QStringLiteral("id = big%1\npreview = p.png\n[pictures]\ntoolbar = a.png\nlist = b.png\n").arg(i),
                                                       QStringLiteral("Big %1").arg(i)), f)));
            QVERIFY2(m->install(file, &id, &warn, &why), qPrintable(why));
        }
        f.clear();
        for (const Entry &e : m->available())
            if (e.id.startsWith(QLatin1String("big"))) {
                QVERIFY(e.info);
                QVERIFY(e.info->pictures.isEmpty() && e.info->icons.isEmpty());
                QVERIFY(e.info->preview.width() <= limits::kInfoPreviewWidth && e.info->preview.height() <= limits::kInfoPreviewHeight);
            }
        for (int i = 0; i < 4; ++i) {
            QVERIFY(m->info(QStringLiteral("big%1").arg(i), &why));   // selected in the list
            QVERIFY(m->load(QStringLiteral("big%1").arg(i), &why));   // read for Apply
        }
        const long listed = rssKb();
        QVERIFY(m->choose(QStringLiteral("big3"), &why));
        const long used = rssKb();
        QVERIFY(m->choose(QStringLiteral("classic"), &why));
        const long back = rssKb();
        qInfo("RSS: %ld KiB at the start, %ld after installing and selecting four big themes, %ld with one in use, "
              "%ld back in Classic", start, listed, used, back);
        if (start > 0) {
            // one theme of 2 x 64 MiB at most is kept besides the previews (32 MiB at most)
            QVERIFY2((listed - start) * 1024 < limits::kDecodedBytes + 32 * 1024 * 1024 + 32 * 1024 * 1024, qPrintable(QString::number(listed - start)));
            QVERIFY2((back - start) * 1024 < 48 * 1024 * 1024, qPrintable(QString::number(back - start)));
        }
        for (int i = 0; i < 4; ++i)
            QVERIFY(m->remove(QStringLiteral("big%1").arg(i), &why));
        Colors::instance()->attach(nullptr);
    }

    // ------------------------------------------------------------------ the Lows of round 2

    // S12: "system" is installed as system-user; a theme whose own id is system-user gets another id;
    // a newer copy of the same theme replaces it, and the question names the theme replaced
    void installNeverTakesAnotherThemesId()
    {
        SimpleSettings s;
        Colors::instance()->attach(&s);
        Manager *m = Manager::instance();
        QString why, id1, id2, id3;
        QStringList warn;
        QVERIFY(writeBytes(path(QStringLiteral("sys.octotheme")), themeZip(manifest(QStringLiteral("id = system\nauthor = One\n"), QStringLiteral("Sys One")))));
        QVERIFY(writeBytes(path(QStringLiteral("sysu.octotheme")), themeZip(manifest(QStringLiteral("id = system-user\n"), QStringLiteral("Sys Two")))));
        QVERIFY(m->install(path(QStringLiteral("sys.octotheme")), &id1, &warn, &why));
        ThemePtr replaced;
        ThemePtr two = readTheme(path(QStringLiteral("sysu.octotheme")), &why);
        QVERIFY(two);
        QCOMPARE(m->installTarget(*two, &replaced), QStringLiteral("system-user-2"));
        QVERIFY(!replaced);
        QVERIFY(m->install(path(QStringLiteral("sysu.octotheme")), &id2, &warn, &why));
        QCOMPARE(id1, QStringLiteral("system-user"));
        QCOMPARE(id2, QStringLiteral("system-user-2"));
        int n = 0;
        for (const Entry &e : m->available())
            n += e.id.startsWith(QLatin1String("system-user")) ? 1 : 0;
        QCOMPARE(n, 2);
        // a newer copy of "Sys One": replaces it, and the question can name it as installed
        QVERIFY(writeBytes(path(QStringLiteral("sys2.octotheme")), themeZip(manifest(QStringLiteral("id = system\nversion = 2\n"), QStringLiteral("Sys One New")))));
        ThemePtr newer = readTheme(path(QStringLiteral("sys2.octotheme")), &why);
        QCOMPARE(m->installTarget(*newer, &replaced), QStringLiteral("system-user"));
        QVERIFY(replaced);
        QCOMPARE(replaced->name, QStringLiteral("Sys One"));
        QCOMPARE(replaced->author, QStringLiteral("One"));
        QVERIFY(m->install(path(QStringLiteral("sys2.octotheme")), &id3, &warn, &why));
        QCOMPARE(id3, QStringLiteral("system-user"));
        // the real question names it
        bool seen = false;
        QTimer::singleShot(0, [&] {
            QTRY_VERIFY(qobject_cast<QDialog *>(QApplication::activeModalWidget()));
            auto *dlg = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QStringList texts;
            for (QLabel *l : dlg->findChildren<QLabel *>())
                texts << l->text();
            QVERIFY2(texts.join(QLatin1Char('\n')).contains(QLatin1String("replaces the installed theme Sys One New")), qPrintable(texts.join(QLatin1Char('|'))));
            seen = true;
            dlg->reject();
        });
        QWidget parent;
        QVERIFY(!askInstallTheme(&parent, path(QStringLiteral("sys.octotheme"))));
        QVERIFY(seen);
        QVERIFY(m->remove(id2, &why));
        QVERIFY(m->remove(id3, &why));
        Colors::instance()->attach(nullptr);
    }

    // the reviewer's ptext.cpp: nothing invisible, no pile of marks, a right-to-left name is isolated
    void plainTextHidesNothing()
    {
        // the text of code points (this file stays ASCII)
        auto t = [](std::initializer_list<char32_t> l) { return QString::fromUcs4(l.begin(), qsizetype(l.size())); };
        const QChar FSI(0x2068), PDI(0x2069);
        QCOMPARE(plainText(t({'A', 0x3164, 0x115F, 0x1160, 0xFFA0, 0x2800, 'B'}), 40), QStringLiteral("AB"));
        QCOMPARE(plainText(t({0x3164, 0x3164, 0x3164}), 40), QString());
        QCOMPARE(plainText(t({'e', 0x301, 0x302, 0x303, 0x304, 0x305, 'x'}), 40), t({'e', 0x301, 0x302, 'x'}));
        QCOMPARE(plainText(t({0x301, 0x301, 'a', 'b', 'c'}), 40), QStringLiteral("abc"));
        QCOMPARE(plainText(QString(5000, QChar(0x0301)).prepend(QLatin1Char('a')), 40), t({'a', 0x301, 0x301}));
        QCOMPARE(plainText(t({'a', 0xFE0F, 0x34F, 'b'}), 40), QStringLiteral("ab"));
        // overrides and embeddings go; a right-to-left text is one isolate as a whole
        QCOMPARE(plainText(t({0x202E, 'a', 'b', 'c'}), 40), QStringLiteral("abc"));
        const QString hebrew = t({0x5E9, 0x5DC, 0x5D5, 0x5DD});
        QCOMPARE(plainText(hebrew, 40), FSI + hebrew + PDI);
        QCOMPARE(plainText(plainText(hebrew, 40), 40), FSI + hebrew + PDI);   // the same again: no second isolate
        // isolates of the text itself go like every format character
        QCOMPARE(plainText(t({'a', 0x2069, 'b', 0x2068, 'c', 0x2066}), 40), QStringLiteral("abc"));
        const QString rtlLong = plainText(t({0x2068, 0x2068, 0x5D0, 0x2069}), 40);
        QCOMPARE(rtlLong, FSI + t({0x5D0}) + PDI);
        // "(installed)" stays after the name and in sight: the name is isolated, then cut
        const QString menu = QObject::tr("%1 (installed)").arg(plainText(hebrew + t({' ', 0x202E}) + hebrew, limits::kShownName));
        QVERIFY(menu.endsWith(PDI + QStringLiteral(" (installed)")));
        const QString longRtl = plainText(QString(200, QChar(0x05D0)), limits::kShownName);
        QVERIFY(longRtl.endsWith(QStringLiteral("...") + PDI));
        QCOMPARE(longRtl.size(), limits::kShownName + 2);
    }

    // stale theme sounds from an earlier run go at the start; only the sounds in use stay
    void staleSoundsGoAtTheStart()
    {
#ifdef Q_OS_WIN
        QSKIP("Windows plays theme sounds from memory");
#else
        const QString dir = path(QStringLiteral("p-sounds/theme-sounds"));
        QVERIFY(QDir().mkpath(dir));
        QVERIFY(writeBytes(dir + QStringLiteral("/message-0123456789abcdef.wav"), "old"));
        QVERIFY(writeBytes(dir + QStringLiteral("/online-fedcba9876543210.wav"), "old"));
        Manager *m = Manager::instance();
        m->setProfileDir(path(QStringLiteral("p-sounds")));
        QCOMPARE(QDir(dir).entryList(QDir::Files).size(), 0);
        // a theme with a sound: its one file; Classic again: none
        SimpleSettings s;
        Colors::instance()->attach(&s);
        QString why, id;
        QStringList warn;
        const QByteArray w = wavFile({{1, 1, 8000, 8}}, {QByteArray(800, char(0x80))});
        QVERIFY(writeBytes(path(QStringLiteral("snd2.octotheme")),
                           themeZip(manifest(QStringLiteral("id = snd2\n[sounds]\nmessage = s.wav\n"), QStringLiteral("Sound")), {{QStringLiteral("s.wav"), w}})));
        QVERIFY(m->install(path(QStringLiteral("snd2.octotheme")), &id, &warn, &why));
        QVERIFY(m->choose(id, &why));
        const QString f = sound::themeSoundFile(QStringLiteral("message"));
        QVERIFY(QFile::exists(f));
        QVERIFY(writeBytes(dir + QStringLiteral("/left-over.wav"), "old"));
        // a new start with the same theme: what it does not use goes, its own file is the same name again
        restart(s);
        QVERIFY(!QFile::exists(dir + QStringLiteral("/left-over.wav")));
        QCOMPARE(sound::themeSoundFile(QStringLiteral("message")), f);
        QCOMPARE(QDir(dir).entryList(QDir::Files), QStringList{QFileInfo(f).fileName()});
        QVERIFY(m->choose(QStringLiteral("classic"), &why));
        QCOMPARE(QDir(dir).entryList(QDir::Files).size(), 0);
        QVERIFY(m->remove(id, &why));
        Colors::instance()->attach(nullptr);
        m->setProfileDir(path(QStringLiteral("profile")));
#endif
    }

    // a theme file swapped for another of the same size and time (a rename over it) is read again
    void cacheSeesASwappedFile()
    {
        SimpleSettings s;
        Colors::instance()->attach(&s);
        Manager *m = Manager::instance();
        QString why;
        QVERIFY(QDir().mkpath(m->themesDir()));
        const QString target = m->themesDir() + QStringLiteral("/swapme.octotheme");
        const QByteArray a = themeZip(manifest(QStringLiteral("id = swapme\n"), QStringLiteral("Name AAAA")));
        const QByteArray b = themeZip(manifest(QStringLiteral("id = swapme\n"), QStringLiteral("Name BBBB")));
        QCOMPARE(a.size(), b.size());
        QVERIFY(writeBytes(target, a));
        const QDateTime when = QFileInfo(target).lastModified();
        QCOMPARE(m->info(QStringLiteral("swapme"), &why)->name, QStringLiteral("Name AAAA"));
        const QString other = path(QStringLiteral("swap-b.octotheme"));
        QVERIFY(writeBytes(other, b));
        {
            QFile f(other);
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.setFileTime(when, QFileDevice::FileModificationTime));
        }
        QVERIFY(QFile::remove(target));
        QVERIFY(QFile::rename(other, target));
        QCOMPARE(QFileInfo(target).lastModified(), when);
        QCOMPARE(m->info(QStringLiteral("swapme"), &why)->name, QStringLiteral("Name BBBB"));
        QFile::remove(target);
        Colors::instance()->attach(nullptr);
    }

    // a name inside a theme that Windows opens as a device (com1.png, nul.txt, CON) is refused before
    // anything is opened, in a zip and in a folder
    void deviceNamesAreRefused()
    {
        QString why;
        for (const char *n : {"com1.png", "COM9.png", "lpt1.wav", "nul.txt", "con", "aux.ini", "icons/prn.png", "conin$.png", "clock$.md"}) {
            QVERIFY2(!checkPath(QString::fromLatin1(n), &why), n);
        }
        for (const char *n : {"com10.png", "console.png", "icons/null.png", "comet.png"})
            QVERIFY2(checkPath(QString::fromLatin1(n), &why), n);
        QVERIFY(!readThemeData(themeZip(manifest(QStringLiteral("preview = com1.png\n")), {{QStringLiteral("com1.png"), png(8, 8)}}),
                               QStringLiteral("dev.octotheme"), &why));
        QVERIFY2(why.contains(QLatin1String("device")), qPrintable(why));
        const QString folder = path(QStringLiteral("devfolder"));
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(writeBytes(folder + QStringLiteral("/theme.ini"), manifest(QStringLiteral("preview = com1.png\n"))));
#ifndef Q_OS_WIN
        QVERIFY(writeBytes(folder + QStringLiteral("/com1.png"), png(8, 8)));   // a real file here; on Windows the device
#endif
        QVERIFY(!readTheme(folder, &why));
        QVERIFY2(why.contains(QLatin1String("device")), qPrintable(why));
        // under wine: a folder made on the Unix side with a real file com1.png in it (Windows cannot make
        // one); read as a theme, and listed in the themes folder (the cache stamps every entry)
        const QString unixMade = qEnvironmentVariable("MX_TEST_DEVICE_FOLDER");
        if (!unixMade.isEmpty()) {
            QElapsedTimer timer;
            timer.start();
            QVERIFY(!readTheme(unixMade, &why));
            qInfo("a folder theme with a file com1.png: refused in %lld ms (%s)", timer.elapsed(), qPrintable(why));
            QVERIFY2(why.contains(QLatin1String("device")), qPrintable(why));
            QVERIFY(timer.elapsed() < 1000);
        }
    }

    // ------------------------------------------------------------------ round 3 review (theme-1-review3.md)

    // a zipped folder ("My Theme/theme.ini", what Explorer and Finder make) is read; the folder's name is
    // taken away, the names below it are checked as always; anything else says where theme.ini belongs
    void zippedFolderIsRead()
    {
        QString why;
        const QByteArray ini = manifest(QStringLiteral("preview = icons/p.png\n"), QStringLiteral("Zipped Folder"));
        const QByteArray pic = png(16, 16);
        for (const QString &top : {QStringLiteral("My Theme"), QString::fromUtf8("Th\xc3\xa8me (copy)"), QStringLiteral("night-sky")}) {
            QMap<QString, QByteArray> f;
            f.insert(top + QStringLiteral("/theme.ini"), ini);
            f.insert(top + QStringLiteral("/icons/p.png"), pic);
            f.insert(top + QStringLiteral("/.DS_Store"), "junk");
            f.insert(QStringLiteral("__MACOSX/") + top + QStringLiteral("/._theme.ini"), "junk");
            ThemePtr t = readThemeData(storedZip(f), QStringLiteral("folder.octotheme"), &why);
            QVERIFY2(t, qPrintable(top + QStringLiteral(": ") + why));
            QCOMPARE(t->name, QStringLiteral("Zipped Folder"));
            QCOMPARE(t->preview.size(), QSize(16, 16));
        }
        // refused, with a message that says what is wrong
        const QList<QPair<QMap<QString, QByteArray>, const char *>> bad = {
            {{{QStringLiteral("A/theme.ini"), ini}, {QStringLiteral("B/icons/p.png"), pic}}, "theme.ini must be at the top"},
            {{{QStringLiteral("A/B/theme.ini"), ini}, {QStringLiteral("A/B/icons/p.png"), pic}}, "theme.ini must be at the top"},
            {{{QStringLiteral("readme.txt"), "x"}, {QStringLiteral("A/theme.ini"), ini}}, "theme.ini must be at the top"},
            {{{QStringLiteral("My Theme/theme.ini"), ini}, {QStringLiteral("My Theme/icons/p q.png"), pic}}, "only letters"},
            {{{QStringLiteral("My Theme/theme.ini"), ini}, {QStringLiteral("My Theme/icons/../../p.png"), pic}}, "leads out"},
            {{{QStringLiteral("My Theme/theme.ini"), ini}, {QStringLiteral("My Theme/com1.png"), pic}}, "device"},
        };
        for (const auto &b : bad) {
            QVERIFY2(!readThemeData(storedZip(b.first), QStringLiteral("bad.octotheme"), &why), b.second);
            QVERIFY2(why.contains(QLatin1String(b.second)), qPrintable(why));
        }
    }

    // what picture programs write is read: data after IEND (a chunk, bytes, a second IEND) is never
    // read, a skipped optional part with a wrong checksum is skipped; the rest of the PNG rules stay,
    // and a refusal names the file, says why in words and gives the way out
    void picturesAsProgramsWriteThem()
    {
        QString why;
        QImage img;
        const QByteArray base = png(8, 8);   // ends with the 12 bytes of IEND
        const QByteArray iend = chunk("IEND", QByteArray());
        for (const QByteArray &tail : {chunk("tEXt", QByteArray("Comment\0after", 13)), QByteArray("trailing bytes"), iend, chunk("IDAT", "x") + iend}) {
            QVERIFY2(checkPng(base + tail, 64, &img, &why), qPrintable(why));
            QCOMPARE(img.size(), QSize(8, 8));
        }
        // c05: a tEXt with a wrong checksum: skipped; a wrong checksum on a part that is used: refused
        QByteArray text = chunk("tEXt", QByteArray("Comment\0x", 9));
        text[text.size() - 1] = char(text[text.size() - 1] ^ 0xff);
        QVERIFY2(checkPng(base.left(33) + text + base.mid(33), 64, &img, &why), qPrintable(why));
        RawPicture keyed;
        keyed.w = keyed.h = 2;
        keyed.depth = 8;
        keyed.ctype = 2;
        keyed.pixels = {{1, 2, 3}, {4, 5, 6}, {1, 2, 3}, {9, 9, 9}};
        keyed.trns = QByteArray("\0\x01\0\x02\0\x03", 6);
        QByteArray good = encodePng(keyed, 0, 0);
        QVERIFY2(checkPng(good, 64, &img, &why), qPrintable(why));
        QCOMPARE(qAlpha(img.pixel(0, 0)), 0);
        QCOMPARE(qAlpha(img.pixel(1, 0)), 255);
        const qsizetype t = good.indexOf("tRNS");
        QByteArray badCrc = good;
        badCrc[t + 4 + 6] = char(badCrc[t + 4 + 6] ^ 0xff);
        QVERIFY(!checkPng(badCrc, 64, &img, &why));
        // c21 / c22: a transparent colour above what the bit depth holds
        keyed.trns = QByteArray("\x01\x01\0\x02\0\x03", 6);
        QVERIFY(!checkPng(encodePng(keyed, 0, 0), 64, &img, &why));
        QVERIFY2(why.contains(QLatin1String("transparent colour")), qPrintable(why));
        RawPicture gray4 = randomPicture(*QRandomGenerator::global(), 4, 4, 4, 0, false);
        gray4.trns = QByteArray("\0\x10", 2);
        QVERIFY(!checkPng(encodePng(gray4, 0, 0), 64, &img, &why));
        gray4.trns = QByteArray("\0\x0f", 2);
        QVERIFY2(checkPng(encodePng(gray4, 0, 0), 64, &img, &why), qPrintable(why));
        RawPicture gray16 = randomPicture(*QRandomGenerator::global(), 4, 4, 16, 0, true);
        QVERIFY2(checkPng(encodePng(gray16, 0, 0), 64, &img, &why), qPrintable(why));
        // still refused: PLTE in a gray picture, tRNS before PLTE, a part before IHDR, a truncated IEND,
        // more image data than the size needs
        const QByteArray gray = zeroPng(8, 8, 8, 0);
        QVERIFY(checkPng(gray, 64, &img, &why));
        QVERIFY(!checkPng(gray.left(33) + chunk("PLTE", QByteArray(3, '\0')) + gray.mid(33), 64, &img, &why));
        QVERIFY(!checkPng(kSig + chunk("tEXt", QByteArray("a\0b", 3)) + base.mid(8), 64, &img, &why));
        QVERIFY(!checkPng(base.left(base.size() - 2), 64, &img, &why));
        QVERIFY(!checkPng(pngOfStream(1, 1, {zlibOf(QByteArray(6, '\0'))}), 64, &img, &why));
        QVERIFY2(why.contains(QLatin1String("longer or shorter")), qPrintable(why));
        // c17: a wrong checksum at the end of the compressed data is told apart from a wrong length
        QByteArray stream = zlibOf(QByteArray(5, '\0'));
        QVERIFY2(checkPng(pngOfStream(1, 1, {stream}), 64, &img, &why), qPrintable(why));
        stream[stream.size() - 1] = char(stream[stream.size() - 1] ^ 0x01);
        QVERIFY(!checkPng(pngOfStream(1, 1, {stream}), 64, &img, &why));
        QVERIFY2(why.contains(QLatin1String("compressed image data is damaged")), qPrintable(why));
        // c12: tRNS before PLTE; tRNS between two IDATs (each against a picture that is read)
        const QByteArray idx = zlibOf(QByteArray(2, '\0'));
        const QByteArray plte = chunk("PLTE", QByteArray(3, '\x40')), trns1 = chunk("tRNS", QByteArray(1, '\0'));
        const QByteArray end = chunk("IEND", QByteArray());
        QVERIFY2(checkPng(kSig + ihdr(1, 1, 8, 3) + plte + trns1 + chunk("IDAT", idx) + end, 64, &img, &why), qPrintable(why));
        QVERIFY(!checkPng(kSig + ihdr(1, 1, 8, 3) + trns1 + plte + chunk("IDAT", idx) + end, 64, &img, &why));
        QVERIFY2(why.contains(QLatin1String("tRNS")), qPrintable(why));
        const QByteArray rgb = zlibOf(QByteArray(4, '\0')), key = chunk("tRNS", QByteArray("\0\x01\0\x01\0\x01", 6));
        QVERIFY2(checkPng(kSig + ihdr(1, 1, 8, 2) + key + chunk("IDAT", rgb.left(3)) + chunk("IDAT", rgb.mid(3)) + end, 64, &img, &why),
                 qPrintable(why));
        QVERIFY(!checkPng(kSig + ihdr(1, 1, 8, 2) + chunk("IDAT", rgb.left(3)) + key + chunk("IDAT", rgb.mid(3)) + end, 64, &img, &why));
        // in a theme: the file, the reason in words, and the way out
        QVERIFY(!readThemeData(themeZip(manifest(QStringLiteral("preview = p.png\n")), {{QStringLiteral("p.png"), encodePng(keyed, 0, 0)}}),
                               QStringLiteral("x.octotheme"), &why));
        QVERIFY2(why.contains(QLatin1String("p.png")) && why.contains(QLatin1String("transparent colour")) &&
                     why.contains(QLatin1String("Saving the picture again with any picture program")), qPrintable(why));
    }

    // Windows opens COM1 ... COM9 and LPT1 ... LPT9 also with superscript digits: never opened either
    void superscriptDeviceNames()
    {
        for (const char16_t d : {char16_t(0xb9), char16_t(0xb2), char16_t(0xb3)})
            for (const char *dev : {"COM", "lpt"}) {
                const QString n = QString::fromLatin1(dev) + QChar(d) + QStringLiteral(".png");
                QVERIFY2(isDeviceName(n), qPrintable(n));
                QString why;
                QVERIFY(!checkPath(n, &why));
            }
        QVERIFY(!isDeviceName(QStringLiteral("COM") + QChar(0x2074) + QStringLiteral(".png")));
        QVERIFY(!isDeviceName(QStringLiteral("comic.png")));
        // under wine: a folder made on the Unix side with a file COM1 with a superscript 1 (.png), read and listed in the themes
        // folder (the cache stamp walks every entry and must not open it)
        const QString unixMade = qEnvironmentVariable("MX_TEST_SUPERSCRIPT_FOLDER");
        if (!unixMade.isEmpty()) {
            QString why;
            QElapsedTimer timer;
            timer.start();
            QVERIFY(!readTheme(unixMade, &why));
            QVERIFY2(why.contains(QLatin1String("device")), qPrintable(why));
            SimpleSettings s;
            Colors::instance()->attach(&s);
            Manager *m = Manager::instance();
            const QString inThemes = m->themesDir() + QStringLiteral("/supers");
            QVERIFY(QDir().mkpath(inThemes));
            for (const QString &f : QDir(unixMade).entryList(QDir::Files))
                QVERIFY(QFile::copy(QDir(unixMade).filePath(f), inThemes + QLatin1Char('/') + f));
            bool listed = false;
            for (const Entry &e : m->available())
                listed = listed || (e.id == QLatin1String("supers") && !e.error.isEmpty());
            qInfo("a folder theme with a file COM-superscript-1.png: refused and listed as damaged in %lld ms (%s)", timer.elapsed(), qPrintable(why));
            QVERIFY(listed);
            QVERIFY(timer.elapsed() < 2000);
            QDir(inThemes).removeRecursively();
            Colors::instance()->attach(nullptr);
        }
    }

    // OctoMX ends (killed) while "Keep This Theme?" is open: the next start goes back to the theme before,
    // with a notice; a start with --theme keeps what it names
    void keepQuestionSurvivesAKill()
    {
        Manager *m = Manager::instance();
        QString why, id;
        QStringList warn;
        QVERIFY(writeBytes(path(QStringLiteral("foreign.octotheme")),
                           themeZip(manifest(QStringLiteral("id = foreign\n[colors]\nlistBackground = #123456\n"), QStringLiteral("Foreign")))));
        SimpleSettings s;
        Colors::instance()->attach(&s);
        QVERIFY(m->install(path(QStringLiteral("foreign.octotheme")), &id, &warn, &why));
        QVERIFY(m->choose(QStringLiteral("classic-light"), &why));
        QVERIFY(m->choose(id, &why));
        // the question is open: what is on disk at that moment is what a killed OctoMX leaves
        QVariantMap atKill;
        bool seen = false;
        QTimer::singleShot(0, [&] {
            QTRY_VERIFY(qobject_cast<QDialog *>(QApplication::activeModalWidget()));
            for (const QString &k : s.keys())
                atKill.insert(k, s.value(k));
            seen = true;
            qobject_cast<QDialog *>(QApplication::activeModalWidget())->accept();   // (this run keeps it)
        });
        QWidget parent;
        offerKeepTheme(&parent, QStringLiteral("classic-light"));
        QVERIFY(seen);
        QCOMPARE(atKill.value(QString(keys::ui::ThemeToConfirm)).toString(), QStringLiteral("classic-light"));
        QVERIFY(s.s(keys::ui::ThemeToConfirm).isEmpty());   // answered: nothing pending
        Colors::instance()->attach(nullptr);
        // the next start from what the kill left
        auto startFrom = [&](SimpleSettings &k, const QString &startTheme) {
            for (auto it = atKill.cbegin(); it != atKill.cend(); ++it)
                k.setValue(it.key(), it.value());
            (void)m->takeStartNotice();
            if (!startTheme.isEmpty())
                m->setStartTheme(startTheme);
            Colors::instance()->attach(&k);
            QCoreApplication::processEvents();
        };
        {
            SimpleSettings k;
            startFrom(k, QString());
            QCOMPARE(m->appliedId(), QStringLiteral("classic-light"));
            QCOMPARE(m->chosenId(), QStringLiteral("classic-light"));
            QVERIFY(k.s(keys::ui::ThemeToConfirm).isEmpty());
            const QString notice = m->takeStartNotice();
            QVERIFY2(notice.contains(QLatin1String("Foreign")), qPrintable(notice));
            Colors::instance()->attach(nullptr);
        }
        {
            SimpleSettings k;
            startFrom(k, QStringLiteral("modern-dark"));
            QCOMPARE(m->appliedId(), QStringLiteral("modern-dark"));
            QVERIFY(k.s(keys::ui::ThemeToConfirm).isEmpty());
            QVERIFY(m->takeStartNotice().isEmpty());
            Colors::instance()->attach(nullptr);
        }
        SimpleSettings c;
        Colors::instance()->attach(&c);
        QVERIFY(m->choose(QStringLiteral("classic"), &why));
        QVERIFY(m->remove(id, &why));
        Colors::instance()->attach(nullptr);
    }

    // ------------------------------------------------------------------ M3: ids

    void reservedIds()
    {
        for (const char *id : {"system", "classic", "modern-dark", "con", "nul", "aux", "prn", "com1", "lpt9", "file-x"})
            QVERIFY2(isReservedId(QString::fromLatin1(id)), id);
        for (const char *id : {"systemic", "night", "console", "com10"})
            QVERIFY2(!isReservedId(QString::fromLatin1(id)), id);
        // S3: a theme whose id is "system" installs as system-user and can be applied
        SimpleSettings s;
        Colors::instance()->attach(&s);
        Manager *m = Manager::instance();
        QString why, id;
        QStringList warn;
        const QString file = path(QStringLiteral("h07-id-system.octotheme"));
        QVERIFY(writeBytes(file, themeZip(manifest(QStringLiteral("id = system\n[chrome]\nface = #ff00ff\n"), QStringLiteral("Not System")))));
        QVERIFY2(m->install(file, &id, &warn, &why), qPrintable(why));
        QCOMPARE(id, QStringLiteral("system-user"));
        Colors::setSystemSchemeOverride(1);
        QVERIFY2(m->choose(id, &why), qPrintable(why));
        QCOMPARE(chrome::Face, QColor(0xff, 0x00, 0xff));
        Colors::setSystemSchemeOverride(0);
        // h08: the name "Con" gives the id con; h08b: id nul
        QVERIFY(writeBytes(path(QStringLiteral("h08.octotheme")), themeZip(manifest(QString(), QStringLiteral("Con")))));
        QVERIFY(m->install(path(QStringLiteral("h08.octotheme")), &id, &warn, &why));
        QCOMPARE(id, QStringLiteral("con-user"));
        QVERIFY(QFile::exists(m->themesDir() + QStringLiteral("/con-user.octotheme")));
        QVERIFY(writeBytes(path(QStringLiteral("h08b.octotheme")), themeZip(manifest(QStringLiteral("id = nul\n")))));
        QVERIFY(m->install(path(QStringLiteral("h08b.octotheme")), &id, &warn, &why));
        QCOMPARE(id, QStringLiteral("nul-user"));
        // a file put in the themes folder by hand under a reserved name is no theme of the list
        QVERIFY(QFile::copy(path(QStringLiteral("h08b.octotheme")), m->themesDir() + QStringLiteral("/system.octotheme")));
        for (const Entry &e : m->available())
            QVERIFY2(e.id != QLatin1String("system"), "system.octotheme was listed");
        QVERIFY(!m->isInstalled(QStringLiteral("system")));
        QVERIFY(m->choose(QStringLiteral("classic"), &why));
        for (const char *x : {"system-user", "con-user", "nul-user"})
            QVERIFY(m->remove(QString::fromLatin1(x), &why));
        QFile::remove(m->themesDir() + QStringLiteral("/system.octotheme"));
        Colors::instance()->attach(nullptr);
    }

    // ------------------------------------------------------------------ H3: the reviewer's scenarios

    void scenariosKeepTheUsersOwn()
    {
        Manager *m = Manager::instance();
        QString why, id;
        QStringList warn;
        const QString LB = QString(keys::colors::ListBackground), LT = QString(keys::colors::ListText);
        // S1: a white list background of the user's own in Classic (Classic Light's value), round trip
        {
            SimpleSettings s;
            Colors::instance()->attach(&s);
            s.setValue(LB, QStringLiteral("#ffffff"));
            QCOMPARE(m->customisedCount(), 1);
            QVERIFY(m->choose(QStringLiteral("classic-light"), &why));
            QVERIFY(m->choose(QStringLiteral("classic"), &why));
            QCOMPARE(QColor(s.s(LB)), QColor(Qt::white));
            QCOMPARE(m->customisedCount(), 1);
            Colors::instance()->attach(nullptr);
        }
        // S2: --theme <file> writes no setting; a normal start after it shows everything as before
        {
            SimpleSettings s;
            Colors::instance()->attach(&s);
            s.setValue(LT, QStringLiteral("#e3e5e8"));
            s.setValue(QString(keys::colors::PingGood), QStringLiteral("#010203"));
            QVERIFY(writeBytes(path(QStringLiteral("try.octotheme")),
                               themeZip(manifest(QStringLiteral("[colors]\nlistText = #e3e5e8\nlistBackground = #101010\n"), QStringLiteral("Try")))));
            const QVariantMap before = [&s] {
                QVariantMap v;
                for (const QString &k : s.keys())
                    v.insert(k, s.value(k));
                return v;
            }();
            QVERIFY2(m->startWith(path(QStringLiteral("try.octotheme")), &why), qPrintable(why));
            QCOMPARE(color(keys::colors::ListBackground), QColor(QStringLiteral("#101010")));   // shown ...
            for (const QString &k : s.keys())
                QVERIFY2(s.value(k) == before.value(k), qPrintable(k));                          // ... nothing written
            QCOMPARE(s.keys().size(), before.size());
            QCOMPARE(s.s(keys::ui::ThemeApplied), QStringLiteral("classic"));
            restart(s);
            QCOMPARE(m->appliedId(), QStringLiteral("classic"));
            QCOMPARE(QColor(s.s(LT)), QColor(QStringLiteral("#e3e5e8")));
            QCOMPARE(QColor(s.s(QString(keys::colors::PingGood))), QColor(QStringLiteral("#010203")));
            QCOMPARE(color(keys::colors::ListBackground), QColor(Qt::black));
            Colors::instance()->attach(nullptr);
        }
        // S4: the chosen installed theme cannot be read at one start, comes back at the next
        {
            SimpleSettings s;
            Colors::instance()->attach(&s);
            QVERIFY(writeBytes(path(QStringLiteral("night.octotheme")),
                               themeZip(manifest(QStringLiteral("id = night\n[colors]\nlistBackground = #101030\nlistText = #ffffff\n"), QStringLiteral("Night")))));
            QVERIFY(m->install(path(QStringLiteral("night.octotheme")), &id, &warn, &why));
            QVERIFY(m->choose(id, &why));
            s.setValue(QString(keys::colors::ChatText), QStringLiteral("#123123"));
            s.setValue(QString(keys::colors::ChatBackground), QStringLiteral("#ffffff"));
            const QString file = m->themesDir() + QStringLiteral("/night.octotheme");
            QVERIFY(QFile::rename(file, file + QStringLiteral(".away")));
            restart(s);
            QCOMPARE(m->chosenId(), QStringLiteral("night"));
            QCOMPARE(m->appliedId(), QStringLiteral("classic"));
            QVERIFY(QFile::rename(file + QStringLiteral(".away"), file));
            restart(s);
            QCOMPARE(m->appliedId(), QStringLiteral("night"));
            QCOMPARE(QColor(s.s(QString(keys::colors::ChatText))), QColor(QStringLiteral("#123123")));
            QCOMPARE(QColor(s.s(QString(keys::colors::ChatBackground))), QColor(Qt::white));
            QVERIFY(m->choose(QStringLiteral("classic"), &why));
            QVERIFY(m->remove(id, &why));
            Colors::instance()->attach(nullptr);
        }
        // S5: a font of the user's own equal to a theme's font
        {
            SimpleSettings s;
            Colors::instance()->attach(&s);
            s.setValue(QString(keys::ui::FontNormal), QStringLiteral("@system,8"));
            QVERIFY(m->choose(QStringLiteral("modern-dark"), &why));
            QVERIFY(m->choose(QStringLiteral("classic"), &why));
            QCOMPARE(s.s(keys::ui::FontNormal), QStringLiteral("@system,8"));
            Colors::instance()->attach(nullptr);
        }
        // S7: own colours and a font in Classic, Export, install the export, "Go Back" to Classic
        {
            SimpleSettings s;
            Colors::instance()->attach(&s);
            s.setValue(QString(keys::colors::ChatText), QStringLiteral("#11aa22"));
            s.setValue(QString(keys::colors::UserOnline), QStringLiteral("#33cc44"));
            s.setValue(QString(keys::ui::FontNormal), QStringLiteral("Verdana,9"));
            QCOMPARE(m->customisedCount(), 3);
            const QString file = path(QStringLiteral("mine.octotheme"));
            QVERIFY2(m->exportLook(file, QStringLiteral("Mine"), QString(), &why), qPrintable(why));
            QVERIFY(m->install(file, &id, &warn, &why));
            QVERIFY(m->choose(id, &why));
            QVERIFY(m->choose(QStringLiteral("classic"), &why));
            QCOMPARE(QColor(s.s(QString(keys::colors::ChatText))), QColor(QStringLiteral("#11aa22")));
            QCOMPARE(QColor(s.s(QString(keys::colors::UserOnline))), QColor(QStringLiteral("#33cc44")));
            QCOMPARE(s.s(keys::ui::FontNormal), QStringLiteral("Verdana,9"));
            QCOMPARE(m->customisedCount(), 3);
            QVERIFY(m->remove(id, &why));
            Colors::instance()->attach(nullptr);
        }
        // S2b: own colours, Export, try the export with --theme <file>, a normal start
        {
            SimpleSettings s;
            Colors::instance()->attach(&s);
            s.setValue(QString(keys::colors::ChatText), QStringLiteral("#11aa22"));
            s.setValue(QString(keys::ui::FontNormal), QStringLiteral("Verdana,9"));
            const QString file = path(QStringLiteral("mine2.octotheme"));
            QVERIFY(m->exportLook(file, QStringLiteral("Mine Two"), QString(), &why));
            QVERIFY(m->startWith(file, &why));
            restart(s);
            QCOMPARE(QColor(s.s(QString(keys::colors::ChatText))), QColor(QStringLiteral("#11aa22")));
            QCOMPARE(s.s(keys::ui::FontNormal), QStringLiteral("Verdana,9"));
            Colors::instance()->attach(nullptr);
        }
        // a 5.15 profile with colours of its own, through three switches and back
        {
            SimpleSettings s;
            const QVariantMap light = colorSchemePreset(true);
            for (auto it = light.cbegin(); it != light.cend(); ++it)
                s.setValue(it.key(), it.value());
            s.setValue(QString(keys::ui::ColorTheme), QStringLiteral("light"));
            s.setValue(QString(keys::colors::ThemeApplied), QStringLiteral("light"));   // 5.15 wrote it with the table
            s.setValue(QString(keys::colors::BitrateLow), QStringLiteral("#123456"));
            s.setValue(QString(keys::colors::ChatBackground), QStringLiteral("#000000"));   // = Classic's value
            Colors::instance()->attach(&s);
            QCOMPARE(m->appliedId(), QStringLiteral("classic-light"));
            QCOMPARE(m->customisedCount(), 2);
            for (const char *t : {"modern-dark", "classic", "modern-light", "classic-light"})
                QVERIFY2(m->choose(QString::fromLatin1(t), &why), t);
            QCOMPARE(QColor(s.s(QString(keys::colors::BitrateLow))), QColor(QStringLiteral("#123456")));
            QCOMPARE(QColor(s.s(QString(keys::colors::ChatBackground))), QColor(Qt::black));
            QCOMPARE(QColor(s.s(LB)), QColor(Qt::white));   // not the user's: the theme's
            // the per-item reset gives a key back to the theme
            QVERIFY(m->resetKey(QString(keys::colors::ChatBackground)));
            QCOMPARE(m->customisedCount(), 1);
            QVERIFY(m->choose(QStringLiteral("classic"), &why));
            QCOMPARE(QColor(s.s(QString(keys::colors::ChatBackground))), QColor(Qt::black));
            QVERIFY(m->choose(QStringLiteral("classic-light"), &why));
            QVERIFY(QColor(s.s(QString(keys::colors::ChatBackground))) != QColor(Qt::black));
            Colors::instance()->attach(nullptr);
        }
    }

    // ------------------------------------------------------------------ M5: sound files

    void themeSoundsStayInTheProfile()
    {
#ifdef Q_OS_WIN
        QSKIP("Windows plays theme sounds from memory");
#else
        SimpleSettings s;
        Colors::instance()->attach(&s);
        Manager *m = Manager::instance();
        QString why, id;
        QStringList warn;
        const QByteArray w = wavFile({{1, 1, 8000, 8}}, {QByteArray(800, char(0x80))});
        QVERIFY(writeBytes(path(QStringLiteral("snd.octotheme")),
                           themeZip(manifest(QStringLiteral("id = snd\n[sounds]\nmessage = s.wav\n"), QStringLiteral("Sound")),
                                    {{QStringLiteral("s.wav"), w}})));
        QVERIFY(m->install(path(QStringLiteral("snd.octotheme")), &id, &warn, &why));
        QVERIFY(m->choose(id, &why));
        const QString f = sound::themeSoundFile(QStringLiteral("message"));
        QVERIFY2(f.startsWith(path(QStringLiteral("profile/theme-sounds/"))), qPrintable(f));
        QCOMPARE(fileBytes(f), w);
        // a link put in its place is removed, not followed; the file outside stays as it was
        const QString victim = path(QStringLiteral("victim.txt"));
        QVERIFY(writeBytes(victim, "keep me"));
        QVERIFY(QFile::remove(f));
        QVERIFY(QFile::link(victim, f));
        const QString again = sound::themeSoundFile(QStringLiteral("message"));
        QCOMPARE(again, f);
        QVERIFY(!QFileInfo(again).isSymLink());
        QCOMPARE(fileBytes(victim), QByteArray("keep me"));
        QCOMPARE(fileBytes(again), w);
        // a file of the same size with other bytes is replaced
        QVERIFY(writeBytes(f, QByteArray(w.size(), 'x')));
        QCOMPARE(fileBytes(sound::themeSoundFile(QStringLiteral("message"))), w);
        // the theme goes, its files go
        QVERIFY(m->choose(QStringLiteral("classic"), &why));
        QVERIFY(!QFile::exists(f));
        QVERIFY(m->remove(id, &why));
        Colors::instance()->attach(nullptr);
#endif
    }

    // Windows: a theme sound is played from memory (PlaySound SND_MEMORY) and stopped before the theme's
    // memory goes. Only with a real platform and sounds on (run under wine: -platform windows, no
    // MX_DEMO_FROZEN); the tests of ctest keep sounds off.
    void windowsPlaysFromMemory()
    {
#ifndef Q_OS_WIN
        QSKIP("PlaySound is Windows only");
#else
        if (sound::suppressed())
            QSKIP("sounds are off in this run (offscreen or MX_DEMO_FROZEN)");
        QByteArray samples(16000, '\0');
        for (int i = 0; i < samples.size(); ++i)
            samples[i] = char(128 + ((i / 8) % 2 ? 40 : -40));
        const QByteArray w = wavFile({{1, 1, 16000, 8}}, {samples});
        QByteArray canonical;
        QString why;
        QVERIFY2(cleanWav(w, &canonical, &why), qPrintable(why));
        sound::setThemeSounds({{QStringLiteral("message"), canonical}});
        const bool started = sound::play(QStringLiteral("theme:message"));
        qInfo("PlaySound of a theme sound from memory: %s", started ? "started" : "not started (no audio device?)");
        QTest::qWait(200);
        sound::setThemeSounds({});   // stops it first: the memory it plays from goes now
        QTest::qWait(100);
        QVERIFY(!sound::play(QStringLiteral("theme:message")));   // gone with the theme
#endif
    }

    // Windows: the .octotheme file type in the real registry (HKCU\Software\Classes). Only when asked
    // (MX_TEST_REAL_REGISTRY=1, for a wine prefix of its own): the tests never write a user's registry.
    void windowsRegistersInTheRegistry()
    {
#ifndef Q_OS_WIN
        QSKIP("the registry is Windows only");
#else
        if (qEnvironmentVariable("MX_TEST_REAL_REGISTRY") != QLatin1String("1"))
            QSKIP("set MX_TEST_REAL_REGISTRY=1 in a registry of its own (a wine prefix copy)");
        OsIntegration::Options o;
        o.exePath = QStringLiteral("C:/OctoMX/octomx.exe");
        std::unique_ptr<OsIntegration> reg(OsIntegration::createRegistry(o));
        QVERIFY(reg->registerThemeFiles());
        QSettings classes(QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes"), QSettings::NativeFormat);
        QCOMPARE(classes.value(QStringLiteral(".octotheme/.")).toString(), QStringLiteral("OctoMX.octotheme"));
        const QString open = classes.value(QStringLiteral("OctoMX.octotheme/shell/open/command/.")).toString();
        qInfo("HKCU\\Software\\Classes\\OctoMX.octotheme\\shell\\open\\command = %s", qPrintable(open));
        QVERIFY(open.contains(QLatin1String("octomx.exe")) && open.contains(QLatin1String("%1")));
#endif
    }

    // ------------------------------------------------------------------ caching and the time on the UI thread

    void listIsReadOnce()
    {
        SimpleSettings s;
        Colors::instance()->attach(&s);
        Manager *m = Manager::instance();
        QString why, id;
        QStringList warn;
        QVERIFY(writeBytes(path(QStringLiteral("c.octotheme")), themeZip(manifest(QStringLiteral("id = cached\n"), QStringLiteral("Cached")))));
        QVERIFY(m->install(path(QStringLiteral("c.octotheme")), &id, &warn, &why));
        (void)m->available();
        const int reads = m->readCount();
        for (int i = 0; i < 5; ++i)
            (void)m->available();
        QVERIFY(m->choose(id, &why));   // installed just now: the bytes checked are the theme used, not read again
        QCOMPARE(m->readCount(), reads);
        QVERIFY(m->choose(QStringLiteral("classic"), &why));
        QVERIFY(m->remove(id, &why));
        Colors::instance()->attach(nullptr);
    }

    // ------------------------------------------------------------------ H1, M4 and the menus, in the windows

    void themeTextsArePlainText()
    {
        uib::App app;
        app.start(path(QStringLiteral("p-ui")));
        Manager *m = Manager::instance();
        m->setProfileDir(path(QStringLiteral("p-ui")));
        MainWindow *mw = app.mw;
        QString why;
        QStringList bad;
        // h06 / h12: HTML in the name, author and description of a theme
        const QString html = path(QStringLiteral("h06-richtext.octotheme"));
        QVERIFY(writeBytes(html, themeZip(QStringLiteral("[theme]\nformat = 1\nid = html\nname = %1\nauthor = <b>OctoMX Team</b>\n"
                                                         "description = <img src=\"//198.51.100.7/share/a.png\"><table bgcolor=red><tr><td>x</td></tr></table>\n"
                                                         "[<b>x</b>]\na = 1\n").arg(kHtmlName).toUtf8())));
        // the install question (no hook: the real dialog)
        bool seen = false;
        QTimer::singleShot(0, [&] {
            QTRY_VERIFY(qobject_cast<QDialog *>(QApplication::activeModalWidget()));
            auto *dlg = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QCOMPARE(dlg->objectName(), QStringLiteral("themeQuestion"));
            checkPlainLabels(dlg, &bad);
            QCOMPARE(dlg->findChild<QLabel *>(QStringLiteral("themeQuestionName"))->text(), kHtmlName);
            seen = true;
            dlg->reject();
        });
        QVERIFY(!askInstallTheme(mw, html));
        QVERIFY(seen);
        // h12d: a refused theme whose error quotes the markup: a plain error box
        QVERIFY(writeBytes(path(QStringLiteral("h12d.octotheme")),
                           themeZip(manifest(QStringLiteral("[colors]\nlistText = <img src=\"/dev/zero\">\n"), QStringLiteral("Err")))));
        seen = false;
        QTimer::singleShot(0, [&] {
            QTRY_VERIFY(qobject_cast<QMessageBox *>(QApplication::activeModalWidget()));
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            QCOMPARE(box->textFormat(), Qt::PlainText);
            QVERIFY(box->text().contains(QLatin1String("<img")));
            checkPlainLabels(box, &bad);
            seen = true;
            box->reject();
        });
        QVERIFY(!askInstallTheme(mw, path(QStringLiteral("h12d.octotheme"))));
        QVERIFY(seen);
        // M4: the question shows theme A, the file is replaced by theme B before the answer: A is installed
        QVERIFY(writeBytes(path(QStringLiteral("swap.octotheme")),
                           themeZip(manifest(QStringLiteral("id = swap\n[chrome]\nface = #00aa00\n"), QStringLiteral("Theme A")))));
        QString askedName;
        bool swapped = false;
        setThemeQuestionHook([&](const QString &what, const ThemeData &t, const QStringList &) {
            if (what == QLatin1String("install") && !swapped) {
                askedName = t.name;
                swapped = writeBytes(path(QStringLiteral("swap.octotheme")),
                                     themeZip(manifest(QStringLiteral("id = swap\n[chrome]\nface = #aa0000\n"), QStringLiteral("Theme B"))));
            }
            return true;
        });
        QVERIFY(askInstallTheme(mw, path(QStringLiteral("swap.octotheme"))));
        QVERIFY(swapped);
        QCOMPARE(askedName, QStringLiteral("Theme A"));
        QCOMPARE(m->applied()->name, QStringLiteral("Theme A"));
        QCOMPARE(chrome::Face, QColor(0x00, 0xaa, 0x00));
        QVERIFY(readTheme(m->themesDir() + QStringLiteral("/swap.octotheme"), &why)->name == QLatin1String("Theme A"));
        // install the HTML theme (hook: yes, keep) and one named "Classic"
        QVERIFY(askInstallTheme(mw, html));
        QVERIFY(writeBytes(path(QStringLiteral("fake.octotheme")), themeZip(manifest(QStringLiteral("id = fake\n"), QStringLiteral("Classic")))));
        QVERIFY(askInstallTheme(mw, path(QStringLiteral("fake.octotheme"))));
        setThemeQuestionHook({});
        QVERIFY(m->choose(QStringLiteral("html"), &why));
        // the Keep This Theme? box
        seen = false;
        QTimer::singleShot(0, [&] {
            QTRY_VERIFY(qobject_cast<QDialog *>(QApplication::activeModalWidget()));
            auto *dlg = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            checkPlainLabels(dlg, &bad);
            seen = true;
            dlg->accept();
        });
        offerKeepTheme(mw, QStringLiteral("classic"));
        QVERIFY(seen);
        QCOMPARE(m->appliedId(), QStringLiteral("html"));
        // the Themes page: labels plain, no tool tip carries a theme's text
        mw->openSettings(QStringLiteral("appearance/themes"));
        auto *dlg = mw->findChild<SettingsDialog *>();
        QVERIFY(dlg);
        auto *list = dlg->findChild<QTreeWidget *>(QStringLiteral("themeList"));
        QVERIFY(list);
        checkPlainLabels(dlg, &bad);
        for (int i = 0; i < list->topLevelItemCount(); ++i) {
            QTreeWidgetItem *it = list->topLevelItem(i);
            list->setCurrentItem(it);
            for (int c = 0; c < 3; ++c)
                QVERIFY2(!it->toolTip(c).contains(QLatin1Char('<')), qPrintable(it->toolTip(c)));
            checkPlainLabels(dlg, &bad);   // the about text of the selected theme
        }
        for (QWidget *w : dlg->findChildren<QWidget *>())
            QVERIFY2(!w->toolTip().contains(QLatin1String("<img")), qPrintable(w->objectName()));
        dlg->close();
        // the tray menu: the built-in themes first, the installed ones marked after a line
        TrayController *tray = TrayController::of(mw);
        QMenu *sub = nullptr;
        for (QAction *a : tray->trayMenu()->actions())
            if (a->menu() && a->text() == QLatin1String("Theme"))
                sub = a->menu();
        QVERIFY(sub);
        emit sub->aboutToShow();
        QStringList texts;
        for (QAction *a : sub->actions())
            texts << (a->isSeparator() ? QStringLiteral("-") : a->text());
        QCOMPARE(texts.mid(0, 5), QStringList({"Classic", "Classic Light", "Modern Dark", "Modern Light", "-"}));
        QVERIFY2(texts.contains(QStringLiteral("Classic (installed)")), qPrintable(texts.join(QLatin1Char('|'))));
        QVERIFY2(texts.contains(kHtmlName + QStringLiteral(" (installed)")), qPrintable(texts.join(QLatin1Char('|'))));
        QCOMPARE(texts.count(QStringLiteral("Classic")), 1);
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1Char('\n'))));
        QVERIFY(m->choose(QStringLiteral("classic"), &why));
        app.stop();
    }

    // ------------------------------------------------------------------ ClassicStyle

    void hugeScrollRange()
    {
        SimpleSettings s;
        Colors::instance()->attach(&s);
        QString why;
        // the program draws every widget with ClassicStyle (installClassicLook, on every platform: a proxy over
        // Qt's "Windows" style that answers the thin scroll bar of a theme itself); this test does not install
        // the look, so the bar gets it here. Without it the bar used the platform's style (macOS: a slider
        // 15 wide at x = -3 in a 12 wide bar, measured on the Mac run), which is not what a theme draws.
        ClassicStyle style;
        // its base is Qt's "Windows" style on every platform (also on macOS), never the platform's own
        QVERIFY(style.baseStyle());
        QCOMPARE(style.baseStyle()->name().toLower(), QStringLiteral("windows"));
        for (const char *theme : {"modern-dark", "classic"}) {
            QVERIFY(Manager::instance()->choose(QString::fromLatin1(theme), &why));
            for (const QSize size : {QSize(12, 300), QSize(6, 300), QSize(16, 40)}) {
                QScrollBar bar(Qt::Vertical);
                bar.setStyle(&style);
                bar.resize(size);
                bar.setRange(std::numeric_limits<int>::min(), std::numeric_limits<int>::max());
                bar.setPageStep(std::numeric_limits<int>::max());
                bar.setValue(0);
                QStyleOptionSlider opt;
                opt.initFrom(&bar);
                opt.orientation = Qt::Vertical;
                opt.minimum = bar.minimum();
                opt.maximum = bar.maximum();
                opt.pageStep = bar.pageStep();
                opt.sliderPosition = bar.value();
                opt.sliderValue = bar.value();
                const QRect slider = bar.style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarSlider, &bar);
                const QString what = QStringLiteral("%1, bar %2 x %3: slider %4,%5 %6x%7").arg(QString::fromLatin1(theme)).arg(size.width())
                                         .arg(size.height()).arg(slider.x()).arg(slider.y()).arg(slider.width()).arg(slider.height());
                QVERIFY2(QRect(QPoint(0, 0), bar.size()).contains(slider), qPrintable(what));
                QVERIFY2(slider.height() > 0 && slider.width() > 0, qPrintable(what));
                (void)bar.grab();
            }
        }
        QVERIFY(Manager::instance()->choose(QStringLiteral("classic"), &why));
        Colors::instance()->attach(nullptr);
    }

    void cleanupTestCase()
    {
        Colors::setSystemSchemeOverride(-1);
    }
};

QTEST_MAIN(TstThemesReview)
#include "tst_themes_review.moc"

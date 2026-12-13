// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: [theme-1] reading, checking and writing theme files, see theme_file.h.
#include "ui/kit/theme_file.h"

#include <QtCore/QBuffer>
#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QSet>
#include <QtCore/QDir>
#include <QtCore/QDirIterator>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QRegularExpression>
#include <QtCore/QSaveFile>
#include <QtCore/QStringDecoder>
#include <QtGui/QImageReader>
#include <QtGui/QImageWriter>

#include <zlib.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "ui/kit/colors.h"
#include "ui/kit/icons.h"

namespace mx::ui::themes {

namespace {

QString tr(const char *s, const char *disambiguation = nullptr, int n = -1)   // [plural-1] counted limits too
{
    return QCoreApplication::translate("mx::ui::themes", s, disambiguation, n);
}

quint16 le16(const QByteArray &d, qint64 o)
{
    return quint16(quint8(d[o])) | quint16(quint16(quint8(d[o + 1])) << 8);
}
quint32 le32(const QByteArray &d, qint64 o)
{
    return quint32(le16(d, o)) | (quint32(le16(d, o + 2)) << 16);
}
quint16 be16(const QByteArray &d, qint64 o)
{
    return quint16((quint16(quint8(d[o])) << 8) | quint8(d[o + 1]));
}
quint32 be32(const QByteArray &d, qint64 o)
{
    return (quint32(be16(d, o)) << 16) | be16(d, o + 2);
}

QString mib(qint64 bytes)
{
    return bytes >= 1024 * 1024 ? tr("%1 MB").arg(bytes / (1024 * 1024)) : tr("%1 KB").arg(qMax<qint64>(1, bytes / 1024));
}

// macOS and Windows put these into archives and folders on their own: never read, never refused
bool isJunk(const QString &path)
{
    const QString last = path.section(QLatin1Char('/'), -1);
    return path.startsWith(QLatin1String("__MACOSX/")) || last == QLatin1String(".DS_Store") ||
           last.compare(QLatin1String("Thumbs.db"), Qt::CaseInsensitive) == 0 ||
           last.compare(QLatin1String("desktop.ini"), Qt::CaseInsensitive) == 0;
}

const QStringList &allowedSuffixes()
{
    static const QStringList s = {QStringLiteral("ini"), QStringLiteral("txt"), QStringLiteral("md"), QStringLiteral("png"),
                                  QStringLiteral("ttf"), QStringLiteral("otf"), QStringLiteral("wav")};
    return s;
}

// a value or a name from the theme inside one of our sentences (refusals, notes)
QString quote(const QString &v, int maxChars = 40)
{
    return plainText(v, maxChars);
}

// ------------------------------------------------------------------------------- regular files

enum class Kind { Missing, Regular, Folder, Link, Other };

// what a path is, without following a link at its end and without opening it
Kind kindOf(const QString &path)
{
#ifdef Q_OS_WIN
    const std::wstring w = QDir::toNativeSeparators(path).toStdWString();
    const DWORD a = GetFileAttributesW(w.c_str());
    if (a == INVALID_FILE_ATTRIBUTES)
        return Kind::Missing;
    if (a & FILE_ATTRIBUTE_REPARSE_POINT)
        return Kind::Link;
    if (a & FILE_ATTRIBUTE_DEVICE)
        return Kind::Other;
    return (a & FILE_ATTRIBUTE_DIRECTORY) ? Kind::Folder : Kind::Regular;
#else
    struct stat st;
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0)
        return Kind::Missing;
    if (S_ISLNK(st.st_mode))
        return Kind::Link;
    if (S_ISDIR(st.st_mode))
        return Kind::Folder;
    return S_ISREG(st.st_mode) ? Kind::Regular : Kind::Other;
#endif
}

QString kindRefusal(Kind k)
{
    switch (k) {
    case Kind::Link: return tr("it is a link; a theme may not contain links");
    case Kind::Folder: return tr("it is a folder");
    case Kind::Other: return tr("it is not a regular file (a device, a pipe or a socket)");
    default: return tr("it cannot be read");
    }
}

// ------------------------------------------------------------------------------------- inflate

// raw deflate data -> exactly `size` bytes; false when it is broken or not that size
bool inflateExact(const char *in, qint64 inLen, qint64 size, QByteArray *out)
{
    // one byte more room than the archive says: a stream that unpacks to more than that fills it and is
    // refused; the output can never grow past size + 1 (the archive bomb stops here)
    out->resize(size + 1);
    z_stream zs{};
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK)
        return false;
    zs.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(in));
    zs.avail_in = uInt(inLen);
    zs.next_out = reinterpret_cast<Bytef *>(out->data());
    zs.avail_out = uInt(size + 1);
    const int rc = inflate(&zs, Z_FINISH);
    const bool ok = rc == Z_STREAM_END && zs.total_out == uLong(size) && zs.avail_in == 0;   // nothing after the stream
    inflateEnd(&zs);
    out->resize(size);
    return ok;
}

QByteArray deflateRaw(const QByteArray &in)
{
    z_stream zs{};
    if (deflateInit2(&zs, 9, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        return QByteArray();
    QByteArray out;
    out.resize(qsizetype(deflateBound(&zs, uLong(in.size()))) + 16);
    zs.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(in.constData()));
    zs.avail_in = uInt(in.size());
    zs.next_out = reinterpret_cast<Bytef *>(out.data());
    zs.avail_out = uInt(out.size());
    const int rc = deflate(&zs, Z_FINISH);
    out.resize(qsizetype(zs.total_out));
    deflateEnd(&zs);
    return rc == Z_STREAM_END ? out : QByteArray();
}

quint32 crcOf(const QByteArray &d)
{
    return quint32(crc32(crc32(0L, Z_NULL, 0), reinterpret_cast<const Bytef *>(d.constData()), uInt(d.size())));
}

// -------------------------------------------------------------------------------------- the INI

struct Ini {
    // section -> key -> value, both lower case
    QMap<QString, QMap<QString, QString>> sections;
    QStringList warnings;
};

bool parseIni(const QByteArray &data, Ini *ini, QString *error)
{
    if (data.size() > limits::kManifestBytes) {
        *error = tr("its theme.ini is larger than %1").arg(mib(limits::kManifestBytes));
        return false;
    }
    if (data.contains('\0')) {
        *error = tr("its theme.ini is not a text file");
        return false;
    }
    QStringDecoder dec(QStringDecoder::Utf8);
    QString text = dec.decode(data);
    if (dec.hasError()) {
        *error = tr("its theme.ini is not UTF-8 text");
        return false;
    }
    if (text.startsWith(QChar(0xFEFF)))
        text.remove(0, 1);
    const QStringList lines = text.split(QLatin1Char('\n'));
    if (lines.size() > limits::kManifestLines) {
        *error = tr("its theme.ini has more than %n line(s)", nullptr, int(limits::kManifestLines));
        return false;
    }
    static const QRegularExpression keyRe(QStringLiteral("^[a-z0-9][a-z0-9@._-]{0,47}$"));
    QString section;
    int n = 0;
    for (QString line : lines) {
        ++n;
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char(';')) || line.startsWith(QLatin1Char('#')))
            continue;
        if (line.startsWith(QLatin1Char('['))) {
            if (!line.endsWith(QLatin1Char(']')) || line.size() > 40) {
                *error = tr("line %1 of its theme.ini is not a [section]").arg(n);
                return false;
            }
            section = line.mid(1, line.size() - 2).trimmed().toLower();
            ini->sections[section];
            continue;
        }
        const qsizetype eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0) {
            *error = tr("line %1 of its theme.ini is not \"key = value\"").arg(n);
            return false;
        }
        if (section.isEmpty()) {
            *error = tr("line %1 of its theme.ini comes before the first [section]").arg(n);
            return false;
        }
        const QString key = line.left(eq).trimmed().toLower();
        QString value = line.mid(eq + 1).trimmed();
        if (!keyRe.match(key).hasMatch()) {
            *error = tr("line %1 of its theme.ini has a key that is not allowed").arg(n);
            return false;
        }
        if (value.size() > limits::kValueLength) {
            *error = tr("line %1 of its theme.ini is longer than %n character(s)", nullptr, int(limits::kValueLength)).arg(n);
            return false;
        }
        if (value.size() >= 2 && value.startsWith(QLatin1Char('"')) && value.endsWith(QLatin1Char('"')))
            value = value.mid(1, value.size() - 2);
        for (const QChar c : std::as_const(value))
            if (c.category() == QChar::Other_Control || c.category() == QChar::Other_Format) {
                *error = tr("line %1 of its theme.ini holds a control character").arg(n);
                return false;
            }
        if (ini->sections[section].contains(key))
            ini->warnings << tr("[%1] %2 is set twice; the last value is used").arg(section, key);
        ini->sections[section].insert(key, value);
    }
    return true;
}

// ------------------------------------------------------------------------------------ the files

// The files of a theme, read when they are named: an archive or a folder. A file is read (unpacked)
// once, however many times the manifest names it. A theme whose files all sit in one folder of the
// archive (someone zipped the folder itself) is read from inside that folder.
class Source {
    // [lang-1] the same context as tr() above, so that lupdate files these texts where they are looked up
    Q_DECLARE_TR_FUNCTIONS(mx::ui::themes)

public:
    virtual ~Source() = default;
    bool has(const QString &name) const { return m_names.contains(name); }
    bool read(const QString &name, QByteArray *out, QString *error)
    {
        const auto it = m_cache.constFind(name);
        if (it != m_cache.constEnd()) {
            *out = *it;
            return true;
        }
        if (!m_names.contains(name)) {
            *error = tr("it is not in the theme");
            return false;
        }
        if (!readRaw(m_prefix + name, out, error))
            return false;
        m_cache.insert(name, *out);
        return true;
    }

protected:
    void setNames(const QStringList &raw)
    {
        m_prefix.clear();
        if (!raw.contains(QString::fromLatin1(kManifest)) && !raw.isEmpty()) {
            const QString top = raw.first().section(QLatin1Char('/'), 0, 0) + QLatin1Char('/');
            bool all = raw.contains(top + QLatin1String(kManifest));
            for (const QString &n : raw)
                all = all && n.startsWith(top);
            if (all)
                m_prefix = top;
        }
        m_names.clear();
        for (const QString &n : raw)
            if (n.startsWith(m_prefix))
                m_names.insert(n.mid(m_prefix.size()));
    }
    virtual bool readRaw(const QString &name, QByteArray *out, QString *error) = 0;

private:
    QSet<QString> m_names;
    QString m_prefix;
    QHash<QString, QByteArray> m_cache;
};

struct ZipEntry {
    QString name;
    quint16 method;
    quint32 crc;
    qint64 csize, usize, local, dataStart;
};
bool indexZip(const QByteArray &zip, QList<ZipEntry> *list, QString *error);
bool extractEntry(const QByteArray &zip, const ZipEntry &e, QByteArray *out, QString *error);

class ZipSource : public Source {
public:
    explicit ZipSource(const QByteArray &zip) : m_zip(zip) {}
    bool open(QString *error)
    {
        QList<ZipEntry> list;
        if (!indexZip(m_zip, &list, error))
            return false;
        QStringList names;
        for (const ZipEntry &e : std::as_const(list)) {
            m_entries.insert(e.name, e);
            names << e.name;
        }
        setNames(names);
        return true;
    }

protected:
    bool readRaw(const QString &name, QByteArray *out, QString *error) override
    {
        return extractEntry(m_zip, m_entries.value(name), out, error);
    }

private:
    const QByteArray m_zip;
    QHash<QString, ZipEntry> m_entries;
};

// an unpacked theme folder: only regular files, within the same limits as an archive (the bytes
// counted are the bytes read)
class FolderSource : public Source {
    // [lang-1] the same context as tr() above, so that lupdate files these texts where they are looked up
    Q_DECLARE_TR_FUNCTIONS(mx::ui::themes)

public:
    explicit FolderSource(const QString &dir) : m_dir(dir) {}
    bool open(QString *error)
    {
        QStringList names;
        int count = 0;
        if (!walk(QString(), 0, &names, &count, error))
            return false;
        setNames(names);
        return true;
    }

protected:
    bool readRaw(const QString &name, QByteArray *out, QString *error) override
    {
        QString why;
        if (!readRegularFile(QDir(m_dir).filePath(name), limits::kEntryBytes, out, &why)) {
            *error = why;
            return false;
        }
        m_total += out->size();
        if (m_total > limits::kTotalBytes) {
            *error = tr("the theme's files are larger than %1 together").arg(mib(limits::kTotalBytes));
            return false;
        }
        return true;
    }

private:
    bool walk(const QString &rel, int depth, QStringList *names, int *count, QString *error)
    {
        const QDir d(rel.isEmpty() ? m_dir : QDir(m_dir).filePath(rel));
        const QStringList entries = d.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
        for (const QString &e : entries) {
            const QString r = rel.isEmpty() ? e : rel + QLatin1Char('/') + e;
            if (++*count > limits::kEntries) {
                *error = tr("it has more than %n file(s)", nullptr, int(limits::kEntries));
                return false;
            }
            const Kind k = kindOf(d.filePath(e));
            if (k == Kind::Folder) {
                if (depth + 1 > limits::kPathDepth) {
                    *error = tr("%1: it lies more than %n folder(s) deep", nullptr, int(limits::kPathDepth)).arg(quote(r, 60));
                    return false;
                }
                if (!walk(r, depth + 1, names, count, error))
                    return false;
                continue;
            }
            if (k != Kind::Regular) {
                *error = tr("%1: %2").arg(quote(r, 60), kindRefusal(k));
                return false;
            }
            if (isJunk(r))
                continue;
            QString why;
            if (!checkPath(r, &why)) {
                *error = tr("%1: %2").arg(quote(r, 60), why);
                return false;
            }
            *names << r;
        }
        return true;
    }

    QString m_dir;
    qint64 m_total = 0;
};

// Turns the files of a theme into a theme: the manifest's rules, every file it names checked by content
class Parser {
    // [lang-1] the same context as tr() above, so that lupdate files these texts where they are looked up
    Q_DECLARE_TR_FUNCTIONS(mx::ui::themes)

public:
    Parser(Source &files, ThemeData *t, QString *error) : m_files(files), m_t(t), m_error(error) {}
    bool run(bool infoOnly);

private:
    bool fail(const QString &e)
    {
        *m_error = e;
        return false;
    }
    bool file(const QString &key, const QString &path, QByteArray *out)
    {
        QString why;
        if (!checkPath(path, &why))
            return fail(tr("%1 names %2: %3").arg(key, quote(path, 60), why));
        if (!m_files.has(path))
            return fail(tr("%1 names %2, which is not in the theme").arg(key, quote(path, 60)));
        if (!m_files.read(path, out, &why))
            return fail(tr("%1 (%2): %3").arg(key, quote(path, 60), why));
        return true;
    }
    bool picture(const QString &key, const QString &path, int maxSide, QImage *out)
    {
        // a file named several times is checked and decoded once (and counted once)
        const auto it = m_images.constFind(path);
        if (it != m_images.constEnd()) {
            if (it->width() > maxSide || it->height() > maxSide)
                return fail(tr("%1 (%2): the picture is %3 x %4 pixels, more than %5 x %5")
                                .arg(key, quote(path, 60), QString::number(it->width()), QString::number(it->height()), QString::number(maxSide)));
            *out = *it;
            return true;
        }
        if (!path.endsWith(QLatin1String(".png"), Qt::CaseInsensitive))
            return fail(tr("%1 names %2: pictures must be .png files").arg(key, quote(path, 60)));
        QByteArray d;
        if (!file(key, path, &d))
            return false;
        QString why;
        QSize size;
        if (!pngSize(d, maxSide, &size, &why))
            return fail(tr("%1 (%2): %3. Saving the picture again with any picture program makes a file OctoMX reads")
                            .arg(key, quote(path, 60), why));
        // the decoded picture is all a decoding allocates (4 bytes a pixel, plus two rows)
        const qint64 keep = qint64(size.width()) * size.height() * 4;
        if (m_decoded + keep > limits::kDecodedBytes)
            return fail(tr("its pictures are larger than %1 together when they are opened").arg(mib(limits::kDecodedBytes)));
        if (!checkPng(d, maxSide, out, &why))
            return fail(tr("%1 (%2): %3. Saving the picture again with any picture program makes a file OctoMX reads")
                            .arg(key, quote(path, 60), why));
        m_decoded += keep;
        m_images.insert(path, *out);
        return true;
    }
    QColor colorValue(const QString &section, const QString &key, const QString &v, bool *ok);
    bool theme(const QMap<QString, QString> &s);
    bool colors(const QMap<QString, QString> &s);
    bool chrome(const QMap<QString, QString> &s);
    bool shape(const QMap<QString, QString> &s);
    bool fonts(const QMap<QString, QString> &s);
    bool icons(const QMap<QString, QString> &s);
    bool pictures(const QMap<QString, QString> &s);
    bool sounds(const QMap<QString, QString> &s);
    void unknown(const QString &section, const QString &key)
    {
        m_t->warnings << tr("[%1] %2 is not known to this OctoMX and is ignored").arg(quote(section), quote(key));
    }

    Source &m_files;
    ThemeData *m_t;
    QString *m_error;
    qint64 m_decoded = 0;
    QHash<QString, QImage> m_images;
};

QColor Parser::colorValue(const QString &section, const QString &key, const QString &v, bool *ok)
{
    static const QRegularExpression re(QStringLiteral("^#([0-9a-fA-F]{3}|[0-9a-fA-F]{6})$"));
    *ok = re.match(v).hasMatch();
    if (!*ok) {
        *m_error = tr("[%1] %2 = %3 is not a colour (write #rrggbb)").arg(section, quote(key), quote(v));
        return QColor();
    }
    return QColor(v);
}

bool Parser::theme(const QMap<QString, QString> &s)
{
    bool ok = true;
    const int format = s.value(QStringLiteral("format"), QStringLiteral("1")).toInt(&ok);
    if (!ok || format < 1)
        return fail(tr("[theme] format must be a whole number from 1"));
    if (format > kFormat)
        return fail(tr("it was made for a newer OctoMX (theme format %1; this OctoMX reads format %2 and older). "
                       "Update OctoMX to use it.").arg(QString::number(format), QString::number(kFormat)));
    m_t->format = format;
    m_t->name = s.value(QStringLiteral("name")).simplified();
    if (m_t->name.isEmpty())
        return fail(tr("[theme] has no name"));
    if (m_t->name.size() > 60)
        return fail(tr("[theme] name is longer than 60 characters"));
    m_t->author = s.value(QStringLiteral("author")).simplified().left(60);
    m_t->version = s.value(QStringLiteral("version")).simplified().left(20);
    m_t->description = s.value(QStringLiteral("description")).simplified().left(500);
    m_t->madeFor = s.value(QStringLiteral("made-for")).simplified().left(20);
    const QString id = s.value(QStringLiteral("id")).trimmed();
    static const QRegularExpression idRe(QStringLiteral("^[a-z0-9][a-z0-9-]{0,39}$"));
    if (!id.isEmpty() && !idRe.match(id).hasMatch())
        return fail(tr("[theme] id may hold only a ... z, 0 ... 9 and -, at most 40 characters"));
    m_t->id = id.isEmpty() ? idFromName(m_t->name) : id;
    const QString variant = s.value(QStringLiteral("variant")).trimmed().toLower();
    if (!variant.isEmpty() && variant != QLatin1String("dark") && variant != QLatin1String("light"))
        return fail(tr("[theme] variant must be dark or light"));
    m_t->variant = variant;
    for (auto it = s.constBegin(); it != s.constEnd(); ++it)
        if (!QStringList({"format", "name", "author", "version", "description", "made-for", "id", "variant", "preview"}).contains(it.key()))
            unknown(QStringLiteral("theme"), it.key());
    const QString preview = s.value(QStringLiteral("preview")).trimmed();
    if (!preview.isEmpty() && !picture(QStringLiteral("[theme] preview"), preview, limits::kPreviewSide, &m_t->preview))
        return false;
    return true;
}

bool Parser::colors(const QMap<QString, QString> &s)
{
    const QStringList known = Colors::knownKeys();
    for (auto it = s.constBegin(); it != s.constEnd(); ++it) {
        // keys are case-insensitive in the file: find the catalogue's spelling
        QString key;
        for (const QString &k : known)
            if (k.mid(7).compare(it.key(), Qt::CaseInsensitive) == 0)
                key = k;
        if (key.isEmpty()) {
            unknown(QStringLiteral("colors"), it.key());
            continue;
        }
        bool ok = false;
        const QColor c = colorValue(QStringLiteral("colors"), it.key(), it.value(), &ok);
        if (!ok)
            return false;
        m_t->colors.insert(key, c);
    }
    return true;
}

bool Parser::chrome(const QMap<QString, QString> &s)
{
    const QStringList known = chromeKeys();
    for (auto it = s.constBegin(); it != s.constEnd(); ++it) {
        QString key;
        for (const QString &k : known)
            if (k.compare(it.key(), Qt::CaseInsensitive) == 0)
                key = k;
        if (key.isEmpty()) {
            unknown(QStringLiteral("chrome"), it.key());
            continue;
        }
        bool ok = false;
        const QColor c = colorValue(QStringLiteral("chrome"), it.key(), it.value(), &ok);
        if (!ok)
            return false;
        m_t->chrome.insert(key, c);
    }
    return true;
}

bool Parser::shape(const QMap<QString, QString> &s)
{
    Shape &sh = m_t->shape;
    auto choice = [&](const char *key, const char *a, const char *b, bool *out) {
        const QString v = s.value(QLatin1String(key)).trimmed().toLower();
        if (v.isEmpty())
            return true;
        if (v != QLatin1String(a) && v != QLatin1String(b))
            return fail(tr("[shape] %1 must be %2 or %3").arg(QLatin1String(key), QLatin1String(a), QLatin1String(b)));
        *out = v == QLatin1String(b);
        return true;
    };
    auto number = [&](const char *key, int lo, int hi, int *out) {
        const QString v = s.value(QLatin1String(key)).trimmed();
        if (v.isEmpty())
            return true;
        bool ok = false;
        const int n = v.toInt(&ok);
        if (!ok || n < lo || n > hi)
            return fail(tr("[shape] %1 must be a whole number from %2 to %3").arg(QLatin1String(key), QString::number(lo), QString::number(hi)));
        *out = n;
        return true;
    };
    if (!choice("bevel", "classic", "flat", &sh.flat) || !choice("header", "classic", "flat", &sh.flatHeader) ||
        !choice("scrollbar", "classic", "thin", &sh.thinScrollBar))
        return false;
    sh.scrollBarWidth = sh.thinScrollBar ? 10 : 16;
    if (!number("border", 1, 3, &sh.border) || !number("radius", 0, 8, &sh.radius) ||
        !number("scrollbar-width", 8, 16, &sh.scrollBarWidth) || !number("row-padding", 0, 8, &sh.rowPadding))
        return false;
    for (auto it = s.constBegin(); it != s.constEnd(); ++it)
        if (!QStringList({"bevel", "header", "scrollbar", "border", "radius", "scrollbar-width", "row-padding"}).contains(it.key()))
            unknown(QStringLiteral("shape"), it.key());
    return true;
}

bool Parser::fonts(const QMap<QString, QString> &s)
{
    static const QRegularExpression famRe(QStringLiteral("^[^,;\"<>]{1,64}$"));
    for (const char *k : {"normal", "dynamic", "large"}) {
        const QString v = s.value(QLatin1String(k)).trimmed();
        if (v.isEmpty())
            continue;
        const QStringList parts = v.split(QLatin1Char(','));
        bool ok = false;
        const double pt = parts.value(1).trimmed().toDouble(&ok);
        if (parts.size() < 2 || parts.size() > 4 || !famRe.match(parts[0].trimmed()).hasMatch() || !ok || pt < 6 || pt > 24)
            return fail(tr("[fonts] %1 must be \"Family, points\" with 6 to 24 points, and optionally \", bold\"").arg(QLatin1String(k)));
        for (const QString &x : parts.mid(2))
            if (x.trimmed().compare(QLatin1String("bold"), Qt::CaseInsensitive) != 0 &&
                x.trimmed().compare(QLatin1String("italic"), Qt::CaseInsensitive) != 0)
                return fail(tr("[fonts] %1: %2 is neither bold nor italic").arg(QLatin1String(k), quote(x.trimmed(), 20)));
        QString norm = parts[0].trimmed() + QLatin1Char(',') + parts[1].trimmed();
        for (const QString &x : parts.mid(2))
            norm += QLatin1Char(',') + x.trimmed().toLower();
        (k[0] == 'n' ? m_t->fontNormal : k[0] == 'd' ? m_t->fontDynamic : m_t->fontLarge) = norm;
    }
    const QString aa = s.value(QStringLiteral("antialias")).trimmed().toLower();
    if (!aa.isEmpty()) {
        if (QStringList({"yes", "on", "true", "1"}).contains(aa))
            m_t->antialias = 1;
        else if (QStringList({"no", "off", "false", "0"}).contains(aa))
            m_t->antialias = 0;
        else
            return fail(tr("[fonts] antialias must be yes or no"));
    }
    // font files are the largest parser surface a theme could reach (TrueType programs, CFF, colour and
    // variation tables, read by FreeType / DirectWrite / CoreText): 6.00 loads none from a theme file
    if (!s.value(QStringLiteral("files")).trimmed().isEmpty())
        m_t->warnings << tr("[fonts] files is ignored: OctoMX uses no font files from themes, only fonts installed on the "
                            "computer (the families named in [fonts])");
    for (auto it = s.constBegin(); it != s.constEnd(); ++it)
        if (!QStringList({"normal", "dynamic", "large", "antialias", "files"}).contains(it.key()))
            unknown(QStringLiteral("fonts"), it.key());
    return true;
}

bool Parser::icons(const QMap<QString, QString> &s)
{
    const QStringList names = themableIconNames();
    for (auto it = s.constBegin(); it != s.constEnd(); ++it) {
        if (!names.contains(it.key())) {
            unknown(QStringLiteral("icons"), it.key());
            continue;
        }
        QList<QImage> set(3);
        if (!picture(QStringLiteral("[icons] ") + it.key(), it.value().trimmed(), limits::kIconSide / 3, &set[0]))
            return false;
        // the larger copies for 200 % and 300 % sit beside it: networks.png, networks@2x.png, networks@3x.png
        const QString base = it.value().trimmed().chopped(4);
        for (int k = 2; k <= 3; ++k) {
            const QString p = base + QStringLiteral("@%1x.png").arg(k);
            if (m_files.has(p) && !picture(QStringLiteral("[icons] ") + it.key(), p, limits::kIconSide, &set[k - 1]))
                return false;
        }
        m_t->icons.insert(it.key(), set);
    }
    return true;
}

bool Parser::pictures(const QMap<QString, QString> &s)
{
    const struct { const char *key; Area area; } areas[] = {
        {"toolbar", Area::Toolbar}, {"list", Area::List}, {"newsbar", Area::NewsBar}, {"about", Area::About}};
    QStringList known;
    for (const auto &a : areas) {
        known << QLatin1String(a.key) << QLatin1String(a.key) + QStringLiteral(".mode");
        const QString path = s.value(QLatin1String(a.key)).trimmed();
        if (path.isEmpty())
            continue;
        Picture pic;
        if (!picture(QStringLiteral("[pictures] ") + QLatin1String(a.key), path, limits::kPictureSide, &pic.image))
            return false;
        const QString mode = s.value(QLatin1String(a.key) + QStringLiteral(".mode")).trimmed().toLower();
        if (mode.isEmpty() || mode == QLatin1String("tile"))
            pic.mode = Picture::Tile;
        else if (mode == QLatin1String("stretch"))
            pic.mode = Picture::Stretch;
        else if (mode == QLatin1String("center"))
            pic.mode = Picture::Center;
        else
            return fail(tr("[pictures] %1.mode must be tile, stretch or center").arg(QLatin1String(a.key)));
        m_t->pictures.insert(int(a.area), pic);
    }
    for (auto it = s.constBegin(); it != s.constEnd(); ++it)
        if (!known.contains(it.key()))
            unknown(QStringLiteral("pictures"), it.key());
    return true;
}

bool Parser::sounds(const QMap<QString, QString> &s)
{
    for (auto it = s.constBegin(); it != s.constEnd(); ++it) {
        if (!QStringList({"message", "online", "download"}).contains(it.key())) {
            unknown(QStringLiteral("sounds"), it.key());
            continue;
        }
        QByteArray d;
        if (!file(QStringLiteral("[sounds] ") + it.key(), it.value().trimmed(), &d))
            return false;
        QString why;
        QByteArray canonical;
        if (!cleanWav(d, &canonical, &why))
            return fail(tr("[sounds] %1 (%2): %3").arg(it.key(), quote(it.value().trimmed(), 60), why));
        m_t->sounds.insert(it.key(), canonical);   // only the checked format and samples reach a player
    }
    return true;
}

bool Parser::run(bool infoOnly)
{
    const QString manifest = QString::fromLatin1(kManifest);
    if (!m_files.has(manifest))
        return fail(tr("it has no theme.ini (the manifest that names the theme)"));
    QByteArray man;
    QString why;
    if (!m_files.read(manifest, &man, &why))
        return fail(tr("its theme.ini: %1").arg(why));
    Ini ini;
    if (!parseIni(man, &ini, m_error))
        return false;
    m_t->warnings << ini.warnings;
    if (!ini.sections.contains(QStringLiteral("theme")))
        return fail(tr("its theme.ini has no [theme] section"));
    if (!theme(ini.sections.value(QStringLiteral("theme"))))
        return false;
    if (infoOnly) {
        // the list and the question show the preview at most this large (192 x 120 at 300 %): what is
        // kept of it for the list is no larger
        if (m_t->preview.width() > limits::kInfoPreviewWidth || m_t->preview.height() > limits::kInfoPreviewHeight)
            m_t->preview = m_t->preview.scaled(limits::kInfoPreviewWidth, limits::kInfoPreviewHeight, Qt::KeepAspectRatio,
                                               Qt::SmoothTransformation);
        return true;
    }
    for (auto it = ini.sections.constBegin(); it != ini.sections.constEnd(); ++it) {
        const QString &sec = it.key();
        bool ok = true;
        if (sec == QLatin1String("theme"))
            continue;
        else if (sec == QLatin1String("colors") || sec == QLatin1String("colours"))
            ok = colors(it.value());
        else if (sec == QLatin1String("chrome"))
            ok = chrome(it.value());
        else if (sec == QLatin1String("shape"))
            ok = shape(it.value());
        else if (sec == QLatin1String("fonts"))
            ok = fonts(it.value());
        else if (sec == QLatin1String("icons"))
            ok = icons(it.value());
        else if (sec == QLatin1String("pictures"))
            ok = pictures(it.value());
        else if (sec == QLatin1String("sounds"))
            ok = sounds(it.value());
        else
            m_t->warnings << tr("[%1] is not known to this OctoMX and is ignored").arg(quote(sec));
        if (!ok)
            return false;
    }
    if (m_t->variant.isEmpty())
        m_t->variant = m_t->color(QString(keys::colors::ListBackground)).lightnessF() >= 0.5 ? QStringLiteral("light") : QStringLiteral("dark");
    return true;
}

ThemePtr fromSource(Source &files, const QString &origin, QString *error, bool infoOnly)
{
    auto t = std::make_shared<ThemeData>();
    t->path = origin;
    QString why;
    Parser p(files, t.get(), &why);
    if (!p.run(infoOnly)) {
        *error = tr("The theme %1 cannot be used: %2.").arg(quote(QFileInfo(origin).fileName(), limits::kShownName), why);
        return nullptr;
    }
    if (!infoOnly)
        for (const QString &c : contrastProblems(*t))
            t->warnings << tr("Hard to read: %1").arg(c);
    return t;
}

ThemePtr fromZip(const QByteArray &data, const QString &origin, QString *error, bool infoOnly)
{
    ZipSource src(data);
    QString why;
    if (!src.open(&why)) {
        *error = tr("The theme %1 cannot be used: %2.").arg(quote(QFileInfo(origin).fileName(), limits::kShownName), why);
        return nullptr;
    }
    return fromSource(src, origin, error, infoOnly);
}

ThemePtr readAny(const QString &given, QString *error, bool infoOnly)
{
    // the path the user gave may be a link (a download folder elsewhere): it is followed here, once; inside
    // a theme nothing is followed
    QString path = given;
    if (!given.startsWith(QLatin1String(":/"))) {
        const QString canonical = QFileInfo(given).canonicalFilePath();
        if (!canonical.isEmpty())
            path = canonical;
    }
    const QString shown = quote(QFileInfo(given).fileName(), limits::kShownName);
    Kind k = path.startsWith(QLatin1String(":/")) ? Kind::Regular : kindOf(path);
    if (k == Kind::Regular && QFileInfo(path).fileName() == QLatin1String(kManifest)) {
        path = QFileInfo(path).absolutePath();
        k = kindOf(path);
    }
    if (k == Kind::Folder) {
        FolderSource src(path);
        QString why;
        if (!src.open(&why)) {
            *error = tr("The theme %1 cannot be used: %2.").arg(shown, why);
            return nullptr;
        }
        return fromSource(src, path, error, infoOnly);
    }
    QByteArray data;
    QString why;
    if (!readRegularFile(path, limits::kFileBytes, &data, &why)) {
        *error = tr("The theme %1 cannot be used: %2.").arg(shown, why);
        return nullptr;
    }
    return fromZip(data, path, error, infoOnly);
}

} // namespace

// ------------------------------------------------------------------------------------- the zip

bool isDeviceName(const QString &fileName)
{
    // COM1 ... COM9 also with the superscript digits (U+00B9, U+00B2, U+00B3): Windows opens those too
    static const QRegularExpression device(QStringLiteral("^(con|prn|aux|nul|conin\\$|conout\\$|clock\\$|(com|lpt)[0-9\\x{00B9}\\x{00B2}\\x{00B3}])$"),
                                           QRegularExpression::CaseInsensitiveOption);
    const QString base = fileName.section(QLatin1Char('.'), 0, 0).trimmed();
    return device.match(base).hasMatch();
}

bool checkPath(const QString &path, QString *error)
{
    if (path.isEmpty() || path.size() > limits::kPathLength) {
        *error = tr("the name is empty or longer than %n character(s)", nullptr, int(limits::kPathLength));
        return false;
    }
    static const QRegularExpression seg(QStringLiteral("^[A-Za-z0-9_][A-Za-z0-9._@-]*$"));
    const QStringList parts = path.split(QLatin1Char('/'));
    if (parts.size() > limits::kPathDepth + 1) {
        *error = tr("it lies more than %n folder(s) deep", nullptr, int(limits::kPathDepth));
        return false;
    }
    // devices first: the more useful reason for a name such as COM1 with a superscript 1, which the
    // letter rule refuses too
    for (const QString &p : parts)
        if (isDeviceName(p)) {
            *error = tr("%1 is the name of a device on Windows").arg(quote(p, 60));
            return false;
        }
    for (const QString &p : parts)
        if (p == QLatin1String("..") || p == QLatin1String(".") || !seg.match(p).hasMatch()) {
            *error = tr("only letters, digits, \".\", \"_\", \"-\" and \"@\" may be used in names inside a theme, "
                        "and no name may lead out of the theme");
            return false;
        }
    if (!allowedSuffixes().contains(QFileInfo(parts.last()).suffix().toLower())) {
        *error = tr("a theme may contain only pictures (.png), sounds (.wav), text (.ini, .txt, .md) and font files (.ttf, .otf, not used)");
        return false;
    }
    return true;
}

namespace {

bool indexZip(const QByteArray &zip, QList<ZipEntry> *out, QString *error)
{
    const qint64 n = zip.size();
    if (n > limits::kFileBytes) {
        *error = tr("the file is larger than %1").arg(mib(limits::kFileBytes));
        return false;
    }
    // the end-of-central-directory record: in the last 22 + 65535 bytes
    qint64 eocd = -1;
    for (qint64 o = n - 22; o >= 0 && o >= n - 22 - 65535; --o)
        if (le32(zip, o) == 0x06054b50u && o + 22 + le16(zip, o + 20) == n) {
            eocd = o;
            break;
        }
    if (n < 22 || eocd < 0) {
        *error = tr("it is not a theme file (not a zip archive, or a truncated one)");
        return false;
    }
    const quint16 disk = le16(zip, eocd + 4), cdDisk = le16(zip, eocd + 6);
    const quint16 entriesHere = le16(zip, eocd + 8), entries = le16(zip, eocd + 10);
    const quint32 cdSize = le32(zip, eocd + 12), cdOffset = le32(zip, eocd + 16);
    if (disk != 0 || cdDisk != 0 || entriesHere != entries) {
        *error = tr("it is a split archive, which themes cannot be");
        return false;
    }
    if (entries == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu) {
        *error = tr("it is a ZIP64 archive, which themes cannot be");
        return false;
    }
    if (entries > limits::kEntries) {
        *error = tr("it has more than %n file(s)", nullptr, int(limits::kEntries));
        return false;
    }
    if (qint64(cdOffset) + cdSize > eocd) {
        *error = tr("its table of contents is broken (a truncated file?)");
        return false;
    }
    QList<ZipEntry> list;
    QSet<QString> seen;
    qint64 total = 0;
    qint64 p = cdOffset;
    const qint64 cdEnd = qint64(cdOffset) + cdSize;
    for (int i = 0; i < entries; ++i) {
        if (p + 46 > cdEnd || le32(zip, p) != 0x02014b50u) {
            *error = tr("its table of contents is broken (a truncated file?)");
            return false;
        }
        const quint16 madeBy = le16(zip, p + 4), flags = le16(zip, p + 8), method = le16(zip, p + 10);
        const quint32 crc = le32(zip, p + 16), csize = le32(zip, p + 20), usize = le32(zip, p + 24);
        const quint16 nameLen = le16(zip, p + 28), extraLen = le16(zip, p + 30), commentLen = le16(zip, p + 32);
        const quint32 external = le32(zip, p + 38), local = le32(zip, p + 42);
        if (p + 46 + nameLen + extraLen + commentLen > cdEnd) {
            *error = tr("its table of contents is broken (a truncated file?)");
            return false;
        }
        const QByteArray rawName = zip.mid(p + 46, nameLen);
        p += 46 + nameLen + extraLen + commentLen;
        // no control characters anywhere; below the top folder only what checkPath allows (ASCII), checked
        // after the loop: the one top folder of a zipped folder ("My Theme/") may be named in any script
        for (const char c : rawName)
            if (uchar(c) < 0x20 || uchar(c) == 0x7f) {
                *error = tr("a file name in it holds characters that are not allowed");
                return false;
            }
        QString name = (flags & 0x0800) ? QString::fromUtf8(rawName) : QString::fromLatin1(rawName);
        if (name.contains(QLatin1Char('\\'))) {
            *error = tr("%1: \"\\\" is not allowed in names inside a theme").arg(quote(name, 60));
            return false;
        }
        const bool unixHost = (madeBy >> 8) == 3;
        const quint32 mode = external >> 16;
        if (unixHost && (mode & 0170000) == 0120000) {
            *error = tr("%1 is a link; a theme may not contain links").arg(quote(name, 60));
            return false;
        }
        if (flags & 0x0001 || flags & 0x0040) {
            *error = tr("%1 is encrypted").arg(quote(name, 60));
            return false;
        }
        const bool isDir = name.endsWith(QLatin1Char('/'));
        if (isDir) {
            name.chop(1);
            if (usize != 0) {
                *error = tr("the folder entry %1 holds data").arg(quote(name, 60));
                return false;
            }
            // folder names are checked as parts of the file paths; leading-out folders are refused here
            if (name.split(QLatin1Char('/')).contains(QLatin1String("..")) || name.startsWith(QLatin1Char('/'))) {
                *error = tr("%1 leads out of the theme").arg(quote(name, 60));
                return false;
            }
            continue;
        }
        if (isJunk(name))
            continue;
        if (name.isEmpty() || name.startsWith(QLatin1Char('/')) || name.split(QLatin1Char('/')).contains(QLatin1String(".."))) {
            *error = tr("%1 leads out of the theme").arg(quote(name, 60));
            return false;
        }
        if (seen.contains(name.toLower())) {
            *error = tr("%1 is in it twice").arg(quote(name, 60));
            return false;
        }
        seen.insert(name.toLower());
        if (method != 0 && method != 8) {
            *error = tr("%1 is packed with a method themes cannot use (only stored and deflated files)").arg(quote(name, 60));
            return false;
        }
        if (usize > limits::kEntryBytes) {
            *error = tr("%1 is larger than %2 when unpacked").arg(quote(name, 60), mib(limits::kEntryBytes));
            return false;
        }
        if (method == 0 && csize != usize) {
            *error = tr("the sizes of %1 do not match (a damaged file?)").arg(quote(name, 60));
            return false;
        }
        if (usize > limits::kRatioFrom && qint64(usize) > qint64(csize) * limits::kRatio) {
            *error = tr("%1 is packed more than %n time(s) smaller than it is, as an archive bomb is", nullptr, int(limits::kRatio)).arg(quote(name, 60));
            return false;
        }
        total += usize;
        if (total > limits::kTotalBytes) {
            *error = tr("its files are larger than %1 together when unpacked").arg(mib(limits::kTotalBytes));
            return false;
        }
        // the local header: the same name, the data inside the file and before the table of contents
        if (qint64(local) + 30 > cdOffset || le32(zip, local) != 0x04034b50u) {
            *error = tr("%1 is damaged (a truncated file?)").arg(quote(name, 60));
            return false;
        }
        const quint16 lNameLen = le16(zip, local + 26), lExtraLen = le16(zip, local + 28);
        if (zip.mid(local + 30, lNameLen) != rawName) {
            *error = tr("%1 has two different names inside the archive").arg(quote(name, 60));
            return false;
        }
        const qint64 dataStart = qint64(local) + 30 + lNameLen + lExtraLen;
        if (dataStart + csize > cdOffset) {
            *error = tr("%1 is damaged (a truncated file?)").arg(quote(name, 60));
            return false;
        }
        list << ZipEntry{name, method, crc, csize, usize, local, dataStart};
    }
    // theme.ini at the top, or every file in one top folder that holds it (what Explorer and Finder make
    // when a folder is zipped): that folder is taken away from the names, any name it has
    QString prefix;
    bool atTop = false;
    for (const ZipEntry &e : std::as_const(list))
        atTop = atTop || e.name == QLatin1String(kManifest);
    if (!atTop && !list.isEmpty()) {
        const QString top = list.first().name.section(QLatin1Char('/'), 0, 0);
        bool one = list.first().name.contains(QLatin1Char('/')) && top != QLatin1String(".");
        bool manifest = false;
        for (const ZipEntry &e : std::as_const(list)) {
            one = one && e.name.startsWith(top + QLatin1Char('/'));
            manifest = manifest || e.name == top + QLatin1Char('/') + QLatin1String(kManifest);
        }
        if (!one || !manifest) {
            *error = tr("theme.ini must be at the top of the archive or in its only folder");
            return false;
        }
        prefix = top + QLatin1Char('/');
    }
    for (ZipEntry &e : list) {
        const QString rest = e.name.mid(prefix.size());
        QString why;
        if (!checkPath(rest, &why)) {   // its letter rule takes ASCII letters, digits and ._@- only
            *error = tr("%1: %2").arg(quote(e.name, 60), why);
            return false;
        }
        e.name = rest;
    }
    // entries must not share bytes (overlapping entries are the trick of the smallest archive bombs)
    std::sort(list.begin(), list.end(), [](const ZipEntry &a, const ZipEntry &b) { return a.local < b.local; });
    for (int i = 1; i < list.size(); ++i)
        if (list[i].local < list[i - 1].dataStart + list[i - 1].csize) {
            *error = tr("%1 and %2 overlap inside the archive").arg(quote(list[i - 1].name, 60), quote(list[i].name, 60));
            return false;
        }
    *out = list;
    return true;
}

// one file of the archive: unpacked to exactly its size, its checksum compared
bool extractEntry(const QByteArray &zip, const ZipEntry &e, QByteArray *data, QString *error)
{
    if (e.method == 0) {
        *data = zip.mid(e.dataStart, e.csize);
    } else if (!inflateExact(zip.constData() + e.dataStart, e.csize, e.usize, data)) {
        *error = tr("%1 cannot be unpacked (damaged, or larger than the archive says)").arg(quote(e.name, 60));
        return false;
    }
    if (crcOf(*data) != e.crc) {
        *error = tr("%1 is damaged (its checksum does not match)").arg(quote(e.name, 60));
        return false;
    }
    return true;
}

} // namespace

bool unzip(const QByteArray &zip, QMap<QString, QByteArray> *files, QString *error, bool manifestOnly)
{
    QList<ZipEntry> list;
    if (!indexZip(zip, &list, error))
        return false;
    for (const ZipEntry &e : std::as_const(list)) {
        if (manifestOnly && e.name != QLatin1String(kManifest) && !e.name.endsWith(QLatin1String("/theme.ini")))
            continue;
        QByteArray data;
        if (!extractEntry(zip, e, &data, error))
            return false;
        files->insert(e.name, data);
    }
    return true;
}

QByteArray zip(const QMap<QString, QByteArray> &files)
{
    QByteArray out, cd;
    auto put16 = [](QByteArray &b, quint16 v) { b.append(char(v & 0xff)).append(char(v >> 8)); };
    auto put32 = [&](QByteArray &b, quint32 v) { put16(b, quint16(v & 0xffff)); put16(b, quint16(v >> 16)); };
    const QDateTime now = QDateTime::currentDateTime();
    const quint16 dosTime = quint16((now.time().hour() << 11) | (now.time().minute() << 5) | (now.time().second() / 2));
    const quint16 dosDate = quint16(((qMax(1980, now.date().year()) - 1980) << 9) | (now.date().month() << 5) | now.date().day());
    int count = 0;
    for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
        const QByteArray name = it.key().toLatin1();
        const QByteArray &data = it.value();
        QByteArray packed = deflateRaw(data);
        quint16 method = 8;
        if (packed.isEmpty() || packed.size() >= data.size()) {
            packed = data;
            method = 0;
        }
        const quint32 crc = crcOf(data);
        const quint32 local = quint32(out.size());
        put32(out, 0x04034b50u);
        put16(out, 20); put16(out, 0); put16(out, method); put16(out, dosTime); put16(out, dosDate);
        put32(out, crc); put32(out, quint32(packed.size())); put32(out, quint32(data.size()));
        put16(out, quint16(name.size())); put16(out, 0);
        out += name;
        out += packed;
        put32(cd, 0x02014b50u);
        put16(cd, 0x0314); put16(cd, 20); put16(cd, 0); put16(cd, method); put16(cd, dosTime); put16(cd, dosDate);
        put32(cd, crc); put32(cd, quint32(packed.size())); put32(cd, quint32(data.size()));
        put16(cd, quint16(name.size())); put16(cd, 0); put16(cd, 0); put16(cd, 0); put16(cd, 0);
        put32(cd, quint32(0100644) << 16); put32(cd, local);
        cd += name;
        ++count;
    }
    const quint32 cdOffset = quint32(out.size());
    out += cd;
    put32(out, 0x06054b50u);
    put16(out, 0); put16(out, 0); put16(out, quint16(count)); put16(out, quint16(count));
    put32(out, quint32(cd.size())); put32(out, cdOffset); put16(out, 0);
    return out;
}

// ------------------------------------------------------------------------------- the file checks

// PNG: OctoMX reads the pictures of a theme itself. No picture library sees a byte of the file.
//   1. the chunks are walked (walkPng): signature, lengths, CRCs, order, IHDR within the limits; only
//      IHDR, PLTE, tRNS, IDAT and IEND are used, every other chunk is skipped unread;
//   2. the image data is inflated by zlib into rows whose number and length come from IHDR (the seven
//      Adam7 passes when interlaced): the stream must end exactly after the last row, with no byte after
//      it, and inflating stops at the first byte too many. The work is bounded by the pixels, never by
//      the packed bytes (a zlib bomb ends at the first row too long);
//   3. the rows are unfiltered and written into the picture (ARGB32 premultiplied); a palette index
//      outside the palette is refused.
namespace {

struct PngWalk {
    int width = 0, height = 0, depth = 0, colorType = -1, interlace = 0;
    QByteArray palette;                       // PLTE (r g b ...)
    QByteArray trns;                          // tRNS as found
    QList<QPair<qint64, qint64>> idat;        // offset and length of every IDAT chunk's data
};

bool walkPng(const QByteArray &d, int maxSide, PngWalk *w, QString *error)
{
    static const QByteArray sig("\x89PNG\r\n\x1a\n", 8);
    if (!d.startsWith(sig)) {
        *error = tr("it is not a PNG picture");
        return false;
    }
    const qint64 n = d.size();
    qint64 p = 8;
    int chunks = 0;
    bool idatSeen = false, idatEnded = false, ended = false, plteSeen = false, trnsSeen = false;
    while (p < n && !ended) {   // whatever follows IEND is never read
        if (++chunks > limits::kPngChunks) {
            *error = tr("the picture has more than %n part(s)", nullptr, int(limits::kPngChunks));
            return false;
        }
        if (p + 12 > n) {
            *error = tr("the picture file ends too early (a truncated file?)");
            return false;
        }
        const quint32 len = be32(d, p);
        if (len > 0x7fffffffu || p + 12 + qint64(len) > n) {
            *error = tr("the picture file ends too early (a truncated file?)");
            return false;
        }
        const QByteArray type = d.mid(p + 4, 4);
        for (const char c : type)
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) {
                *error = tr("the picture holds a part without a valid name");
                return false;
            }
        const qint64 data = p + 8;
        const bool critical = type[0] >= 'A' && type[0] <= 'Z';
        // the checksum of every part that is used (an optional part that is skipped is not even read)
        if (critical || type == "tRNS") {
            const quint32 crc = quint32(crc32(crc32(0L, Z_NULL, 0), reinterpret_cast<const Bytef *>(d.constData() + p + 4), uInt(4 + len)));
            if (crc != be32(d, p + 8 + len)) {
                *error = tr("a checksum in the picture does not match (a damaged file)");
                return false;
            }
        }
        if (chunks == 1 && type != "IHDR") {
            *error = tr("the picture does not start with its header (IHDR)");
            return false;
        }
        if (type != "IDAT" && idatSeen)
            idatEnded = true;
        if (type == "IHDR") {
            if (chunks != 1 || len != 13) {
                *error = tr("the picture's header (IHDR) holds values PNG does not allow");
                return false;
            }
            const quint32 wd = be32(d, data), ht = be32(d, data + 4);
            const int depth = quint8(d[data + 8]), ct = quint8(d[data + 9]);
            const int compression = quint8(d[data + 10]), filter = quint8(d[data + 11]), interlace = quint8(d[data + 12]);
            const bool depthOk = (ct == 0 && (depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16)) ||
                                 (ct == 3 && (depth == 1 || depth == 2 || depth == 4 || depth == 8)) ||
                                 ((ct == 2 || ct == 4 || ct == 6) && (depth == 8 || depth == 16));
            if (!depthOk || compression != 0 || filter != 0 || interlace > 1 || wd == 0 || ht == 0) {
                *error = tr("the picture's header (IHDR) holds values PNG does not allow");
                return false;
            }
            if (wd > quint32(maxSide) || ht > quint32(maxSide)) {
                *error = tr("the picture is %1 x %2 pixels, more than %3 x %3").arg(QString::number(wd), QString::number(ht), QString::number(maxSide));
                return false;
            }
            w->width = int(wd);
            w->height = int(ht);
            w->depth = depth;
            w->colorType = ct;
            w->interlace = interlace;
        } else if (type == "PLTE") {
            const int ct = w->colorType;
            if (plteSeen || idatSeen || len == 0 || len % 3 || len > 768 || ct == 0 || ct == 4 ||
                (ct == 3 && int(len / 3) > (1 << w->depth))) {
                *error = tr("the picture's palette (PLTE) breaks the PNG rules (in a gray picture, after the image data, or more colours than its bit depth holds)");
                return false;
            }
            plteSeen = true;
            if (ct == 3)
                w->palette = d.mid(data, len);   // the suggested palette of a true colour picture is not used
        } else if (type == "tRNS") {
            const int ct = w->colorType;
            if (ct == 4 || ct == 6) {
                // not allowed with an alpha channel: skipped
            } else if (trnsSeen || idatSeen || !((ct == 0 && len == 2) || (ct == 2 && len == 6) ||
                                                 (ct == 3 && !w->palette.isEmpty() && qint64(len) <= w->palette.size() / 3))) {
                *error = tr("the picture's transparency (tRNS) breaks the PNG rules (the wrong length, or before the palette)");
                return false;
            } else {
                // a transparent colour must be a value the picture can hold (no high byte at 8 bits or less)
                if (ct == 0 || ct == 2) {
                    const int maxValue = (1 << w->depth) - 1;
                    for (quint32 k = 0; k < len; k += 2)
                        if (int(be16(d, data + k)) > maxValue) {
                            *error = tr("the picture's transparent colour (tRNS) is larger than its bit depth holds");
                            return false;
                        }
                }
                trnsSeen = true;
                w->trns = d.mid(data, len);
            }
        } else if (type == "IDAT") {
            if (idatEnded) {
                *error = tr("the picture's image data (IDAT) is split by other parts");
                return false;
            }
            if (w->colorType == 3 && w->palette.isEmpty()) {
                *error = tr("the picture uses a palette but has none (PLTE)");
                return false;
            }
            idatSeen = true;
            w->idat.append({data, qint64(len)});
        } else if (type == "IEND") {
            if (len != 0 || !idatSeen) {
                *error = tr("the picture has no image data (IDAT)");
                return false;
            }
            ended = true;
        } else if (critical) {
            *error = tr("the picture uses a part (%1) this OctoMX cannot read").arg(QString::fromLatin1(type));
            return false;
        }
        // every other (ancillary) chunk is skipped unread: texts, colour profiles, Exif, animation, unknown
        p += 12 + qint64(len);
    }
    if (!ended) {
        *error = tr("the picture file ends too early (a truncated file?)");
        return false;
    }
    return true;
}

int channelsOf(int colorType)
{
    return colorType == 2 ? 3 : colorType == 4 ? 2 : colorType == 6 ? 4 : 1;
}

// the Adam7 passes: x0, y0, dx, dy (one pass of the whole picture when not interlaced)
const int kAdam7[7][4] = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4}, {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};
const int kWhole[1][4] = {{0, 0, 1, 1}};

// the bytes the image data inflates to, from IHDR alone
qint64 pngRawBytes(const PngWalk &w)
{
    const int bits = channelsOf(w.colorType) * w.depth;
    qint64 total = 0;
    const int passes = w.interlace ? 7 : 1;
    for (int i = 0; i < passes; ++i) {
        const int *ps = w.interlace ? kAdam7[i] : kWhole[0];
        const qint64 pw = (w.width - ps[0] + ps[2] - 1) / ps[2], ph = (w.height - ps[1] + ps[3] - 1) / ps[3];
        if (pw > 0 && ph > 0)
            total += ph * (1 + (pw * bits + 7) / 8);
    }
    return total;
}

// feeds the IDAT chunks to zlib, one after the other, and inflates exactly what is asked for
class IdatStream {
public:
    IdatStream(const QByteArray &file, const PngWalk &w) : m_file(file), m_w(w)
    {
        m_ok = inflateInit(&m_z) == Z_OK;
    }
    ~IdatStream()
    {
        if (m_ok)
            inflateEnd(&m_z);
    }
    // exactly n bytes into dst; false when the stream ends early, is damaged or has no input left
    bool read(uchar *dst, qint64 n)
    {
        if (!m_ok || m_ended)
            return false;
        m_z.next_out = dst;
        m_z.avail_out = uInt(n);
        while (m_z.avail_out > 0) {
            if (m_z.avail_in == 0 && !nextChunk())
                return false;
            const int rc = inflate(&m_z, Z_NO_FLUSH);
            if (rc == Z_STREAM_END) {
                m_ended = true;
                return m_z.avail_out == 0;
            }
            if (rc != Z_OK) {
                m_damaged = rc == Z_DATA_ERROR || rc == Z_NEED_DICT;
                return false;
            }
        }
        return true;
    }
    // the compressed data itself is broken (a bad code or a wrong checksum), not only too short or long
    bool damaged() const { return m_damaged; }
    // after the last row: the stream ends here, no byte of picture data and no packed byte after it
    bool endsExactly()
    {
        if (!m_ok)
            return false;
        while (!m_ended) {
            uchar extra = 0;
            m_z.next_out = &extra;
            m_z.avail_out = 1;
            if (m_z.avail_in == 0 && !nextChunk())
                return false;
            const int rc = inflate(&m_z, Z_NO_FLUSH);
            if (m_z.avail_out == 0)
                return false;   // more picture data than the header says: stopped at the first byte
            if (rc == Z_STREAM_END)
                m_ended = true;
            else if (rc != Z_OK) {
                m_damaged = rc == Z_DATA_ERROR || rc == Z_NEED_DICT;
                return false;
            }
        }
        if (m_z.avail_in != 0)
            return false;
        for (qsizetype i = m_chunk + 1; i < m_w.idat.size(); ++i)
            if (m_w.idat.at(i).second != 0)
                return false;
        return true;
    }

private:
    bool nextChunk()
    {
        while (++m_chunk < m_w.idat.size()) {
            const auto &c = m_w.idat.at(m_chunk);
            if (c.second == 0)
                continue;
            m_z.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(m_file.constData() + c.first));
            m_z.avail_in = uInt(c.second);
            return true;
        }
        return false;
    }

    const QByteArray &m_file;
    const PngWalk &m_w;
    z_stream m_z{};
    qsizetype m_chunk = -1;
    bool m_ok = false;
    bool m_ended = false;
    bool m_damaged = false;
};

inline uchar paeth(int a, int b, int c)
{
    const int p = a + b - c;
    const int pa = qAbs(p - a), pb = qAbs(p - b), pc = qAbs(p - c);
    return uchar(pa <= pb && pa <= pc ? a : pb <= pc ? b : c);
}

bool unfilter(uchar *row, const uchar *prev, qint64 len, int bpp, int filter)
{
    switch (filter) {
    case 0:
        return true;
    case 1:
        for (qint64 i = bpp; i < len; ++i)
            row[i] = uchar(row[i] + row[i - bpp]);
        return true;
    case 2:
        for (qint64 i = 0; i < len; ++i)
            row[i] = uchar(row[i] + prev[i]);
        return true;
    case 3:
        for (qint64 i = 0; i < len; ++i)
            row[i] = uchar(row[i] + ((i >= bpp ? row[i - bpp] : 0) + prev[i]) / 2);
        return true;
    case 4:
        for (qint64 i = 0; i < len; ++i)
            row[i] = uchar(row[i] + paeth(i >= bpp ? row[i - bpp] : 0, prev[i], i >= bpp ? prev[i - bpp] : 0));
        return true;
    default:
        return false;
    }
}

inline int to8(int v16)
{
    return (v16 + 128 - ((v16 + 128) >> 8)) >> 8;   // round(v / 257)
}

bool decodeWalk(const QByteArray &file, const PngWalk &w, QImage *out, QString *error)
{
    QImage img(w.width, w.height, QImage::Format_ARGB32_Premultiplied);
    if (img.isNull()) {
        *error = tr("the picture cannot be read (no memory for it)");
        return false;
    }
    img.fill(Qt::transparent);
    const int ch = channelsOf(w.colorType);
    const int bits = ch * w.depth;
    const int bpp = qMax(1, bits / 8);
    const int maxValue = (1 << w.depth) - 1;
    const int entries = int(w.palette.size() / 3);
    const uchar *pal = reinterpret_cast<const uchar *>(w.palette.constData());
    const uchar *trns = reinterpret_cast<const uchar *>(w.trns.constData());
    const int trnsLen = int(w.trns.size());
    const int trnsGray = (w.colorType == 0 && trnsLen == 2) ? (trns[0] << 8 | trns[1]) : -1;
    const int trnsR = (w.colorType == 2 && trnsLen == 6) ? (trns[0] << 8 | trns[1]) : -1;
    const int trnsG = trnsR >= 0 ? (trns[2] << 8 | trns[3]) : -1;
    const int trnsB = trnsR >= 0 ? (trns[4] << 8 | trns[5]) : -1;
    const QString wrongLength = tr("the picture's image data is longer or shorter than its size needs");
    const QString broken = tr("the picture's compressed image data is damaged (a damaged file)");
    IdatStream z(file, w);
    QByteArray rowBuf, prevBuf;
    const int passes = w.interlace ? 7 : 1;
    for (int pass = 0; pass < passes; ++pass) {
        const int *ps = w.interlace ? kAdam7[pass] : kWhole[0];
        const int pw = (w.width - ps[0] + ps[2] - 1) / ps[2], ph = (w.height - ps[1] + ps[3] - 1) / ps[3];
        if (pw <= 0 || ph <= 0)
            continue;
        const qint64 len = (qint64(pw) * bits + 7) / 8;
        rowBuf.fill('\0', qsizetype(len + 1));
        prevBuf.fill('\0', qsizetype(len));
        uchar *row = reinterpret_cast<uchar *>(rowBuf.data());
        uchar *prev = reinterpret_cast<uchar *>(prevBuf.data());
        for (int j = 0; j < ph; ++j) {
            if (!z.read(row, len + 1)) {
                *error = z.damaged() ? broken : wrongLength;
                return false;
            }
            uchar *px = row + 1;
            if (!unfilter(px, prev, len, bpp, row[0])) {
                *error = tr("a row of the picture uses a filter PNG does not have");
                return false;
            }
            QRgb *line = reinterpret_cast<QRgb *>(img.scanLine(ps[1] + j * ps[3]));
            for (int i = 0; i < pw; ++i) {
                // the samples of pixel i, at their own depth
                auto sample = [&](int c) -> int {
                    if (w.depth < 8) {
                        const int bit = i * w.depth;
                        return (px[bit >> 3] >> (8 - w.depth - (bit & 7))) & maxValue;
                    }
                    if (w.depth == 8)
                        return px[i * ch + c];
                    const qint64 k = 2 * (qint64(i) * ch + c);
                    return px[k] << 8 | px[k + 1];
                };
                auto eight = [&](int v) -> int {
                    return w.depth == 16 ? to8(v) : w.depth == 8 ? v : v * 255 / maxValue;
                };
                int r, g, b, a = 255;
                switch (w.colorType) {
                case 0: {
                    const int v = sample(0);
                    r = g = b = eight(v);
                    if (v == trnsGray)
                        a = 0;
                    break;
                }
                case 2: {
                    const int vr = sample(0), vg = sample(1), vb = sample(2);
                    r = eight(vr), g = eight(vg), b = eight(vb);
                    if (vr == trnsR && vg == trnsG && vb == trnsB)
                        a = 0;
                    break;
                }
                case 3: {
                    const int idx = sample(0);
                    if (idx >= entries) {
                        *error = tr("a pixel of the picture uses a colour that is not in its palette");
                        return false;
                    }
                    r = pal[3 * idx], g = pal[3 * idx + 1], b = pal[3 * idx + 2];
                    if (idx < trnsLen)
                        a = trns[idx];
                    break;
                }
                case 4:
                    r = g = b = eight(sample(0));
                    a = eight(sample(1));
                    break;
                default:
                    r = eight(sample(0)), g = eight(sample(1)), b = eight(sample(2));
                    a = eight(sample(3));
                    break;
                }
                line[ps[0] + i * ps[2]] = qPremultiply(qRgba(r, g, b, a));
            }
            std::memcpy(prev, px, size_t(len));   // the row just read is the next one's "previous"
        }
    }
    if (!z.endsExactly()) {
        *error = z.damaged() ? broken : wrongLength;
        return false;
    }
    *out = img;
    return true;
}

} // namespace

bool pngSize(const QByteArray &data, int maxSide, QSize *size, QString *error)
{
    PngWalk w;
    if (!walkPng(data, maxSide, &w, error))
        return false;
    *size = QSize(w.width, w.height);
    return true;
}

bool checkPng(const QByteArray &data, int maxSide, QImage *out, QString *error)
{
    PngWalk w;
    if (!walkPng(data, maxSide, &w, error))
        return false;
    if (qint64(w.width) * w.height * 4 > limits::kDecodedBytes) {
        *error = tr("its pictures are larger than %1 together when they are opened").arg(mib(limits::kDecodedBytes));
        return false;
    }
    return decodeWalk(data, w, out, error);
}

qint64 pngImageDataBytes(const QByteArray &data, int maxSide)
{
    PngWalk w;
    QString why;
    return walkPng(data, maxSide, &w, &why) ? pngRawBytes(w) : -1;
}

bool cleanWav(const QByteArray &d, QByteArray *canonical, QString *error)
{
    if (d.size() > limits::kSoundBytes) {
        *error = tr("the sound is larger than %1").arg(mib(limits::kSoundBytes));
        return false;
    }
    if (d.size() < 12 || !d.startsWith("RIFF") || d.mid(8, 4) != "WAVE") {
        *error = tr("it is not a WAV sound");
        return false;
    }
    if (qint64(le32(d, 4)) + 8 != d.size()) {
        *error = tr("the sound is damaged (its size does not match the file)");
        return false;
    }
    qint64 p = 12;
    int chunks = 0;
    bool haveFmt = false, haveData = false;
    quint16 channels = 0, bits = 0, block = 0;
    quint32 rate = 0;
    qint64 dataAt = 0, dataLen = 0;
    const QString plain = tr("the sound must be plain PCM, mono or stereo, 8 or 16 bits, 8 000 to 48 000 Hz");
    while (p < d.size()) {
        if (++chunks > limits::kSoundChunks || p + 8 > d.size()) {
            *error = tr("the sound is damaged");
            return false;
        }
        const QByteArray id = d.mid(p, 4);
        const qint64 len = le32(d, p + 4);
        if (p + 8 + len > d.size()) {
            *error = tr("the sound is damaged (a truncated file?)");
            return false;
        }
        if (id == "fmt ") {
            if (haveFmt || haveData) {
                *error = tr("the sound has more than one format block, or one after its samples");
                return false;
            }
            haveFmt = true;
            if (len != 16 && !(len == 18 && le16(d, p + 24) == 0)) {
                *error = plain;
                return false;
            }
            const quint16 format = le16(d, p + 8);
            channels = le16(d, p + 10);
            rate = le32(d, p + 12);
            const quint32 byteRate = le32(d, p + 16);
            block = le16(d, p + 20);
            bits = le16(d, p + 22);
            if (format != 1 || channels < 1 || channels > 2 || (bits != 8 && bits != 16) || rate < 8000 || rate > 48000 ||
                block != channels * bits / 8 || byteRate != rate * block) {
                *error = plain;
                return false;
            }
        } else if (id == "data") {
            if (!haveFmt || haveData) {
                *error = tr("the sound has its samples before its format block, or two blocks of samples");
                return false;
            }
            haveData = true;
            dataAt = p + 8;
            dataLen = len - len % block;
        }
        // other chunks (LIST, fact ...) are left out of the sound a player gets
        p += 8 + len + (len & 1);
    }
    if (!haveFmt) {
        *error = plain;
        return false;
    }
    if (!haveData || dataLen <= 0) {
        *error = tr("the sound holds no samples");
        return false;
    }
    if (dataLen * 1000 / (qint64(rate) * block) > limits::kSoundMs) {
        *error = tr("the sound is longer than %n second(s)", nullptr, int(limits::kSoundMs / 1000));
        return false;
    }
    QByteArray out;
    auto put16 = [&out](quint16 v) { out.append(char(v & 0xff)).append(char(v >> 8)); };
    auto put32 = [&](quint32 v) { put16(quint16(v & 0xffff)); put16(quint16(v >> 16)); };
    const qint64 pad = dataLen & 1;
    out += "RIFF";
    put32(quint32(36 + dataLen + pad));
    out += "WAVEfmt ";
    put32(16);
    put16(1);
    put16(channels);
    put32(rate);
    put32(rate * block);
    put16(block);
    put16(bits);
    out += "data";
    put32(quint32(dataLen));
    out.append(d.constData() + dataAt, dataLen);
    if (pad)
        out.append('\0');
    *canonical = out;
    return true;
}

bool checkWav(const QByteArray &d, QString *error)
{
    QByteArray canonical;
    return cleanWav(d, &canonical, error);
}

bool readRegularFile(const QString &path, qint64 maxBytes, QByteArray *out, QString *error)
{
    if (path.startsWith(QLatin1String(":/"))) {   // a built-in theme, compiled into the program
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly) || f.size() > maxBytes) {
            *error = tr("it cannot be read");
            return false;
        }
        *out = f.readAll();
        return true;
    }
    const QString tooLarge = tr("the file is larger than %1").arg(mib(maxBytes));
    QByteArray buf;
    qint64 total = 0;
#ifdef Q_OS_WIN
    if (isDeviceName(QFileInfo(path).fileName())) {   // never handed to CreateFileW: it would open the device
        *error = kindRefusal(Kind::Other);
        return false;
    }
    const Kind k = kindOf(path);
    if (k != Kind::Regular) {
        *error = kindRefusal(k);
        return false;
    }
    const std::wstring w = QDir::toNativeSeparators(path).toStdWString();
    HANDLE h = CreateFileW(w.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        *error = tr("it cannot be read");
        return false;
    }
    BY_HANDLE_FILE_INFORMATION info;
    if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))) {
        CloseHandle(h);
        *error = kindRefusal(Kind::Other);
        return false;
    }
    const qint64 size = (qint64(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    if (size > maxBytes) {
        CloseHandle(h);
        *error = tooLarge;
        return false;
    }
    buf.resize(qsizetype(size + 1));
    while (total <= maxBytes) {
        if (total == buf.size())
            buf.resize(qsizetype(qMin(maxBytes + 1, total * 2 + 4096)));
        DWORD got = 0;
        if (!ReadFile(h, buf.data() + total, DWORD(buf.size() - total), &got, nullptr)) {
            CloseHandle(h);
            *error = tr("it cannot be read");
            return false;
        }
        if (got == 0)
            break;
        total += got;
    }
    CloseHandle(h);
#else
    const QByteArray name = QFile::encodeName(path);
    struct stat st;
    if (::lstat(name.constData(), &st) != 0 || !S_ISREG(st.st_mode)) {
        *error = kindRefusal(kindOf(path));
        return false;
    }
    if (st.st_size > maxBytes) {
        *error = tooLarge;
        return false;
    }
    // O_NONBLOCK: a pipe put in place after the check above does not make open() wait for a writer
    const int fd = ::open(name.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        *error = tr("it cannot be read");
        return false;
    }
    struct stat st2;
    if (::fstat(fd, &st2) != 0 || !S_ISREG(st2.st_mode) || st2.st_dev != st.st_dev || st2.st_ino != st.st_ino) {
        ::close(fd);
        *error = kindRefusal(Kind::Other);
        return false;
    }
    buf.resize(qsizetype(qMin<qint64>(maxBytes, st2.st_size) + 1));
    while (total <= maxBytes) {
        if (total == buf.size())
            buf.resize(qsizetype(qMin(maxBytes + 1, total * 2 + 4096)));
        const ssize_t got = ::read(fd, buf.data() + total, size_t(buf.size() - total));
        if (got < 0 && errno == EINTR)
            continue;
        if (got < 0) {
            ::close(fd);
            *error = tr("it cannot be read");
            return false;
        }
        if (got == 0)
            break;
        total += got;
    }
    ::close(fd);
#endif
    // the bytes read count, not the size the file system told
    if (total > maxBytes) {
        *error = tooLarge;
        return false;
    }
    buf.resize(qsizetype(total));
    *out = buf;
    return true;
}

QString plainText(const QString &text, int maxChars)
{
    // pass 1: the code points kept. Whitespace and line breaks become one space; control, format
    // (direction marks, overrides, embeddings, isolates, zero-width characters), unassigned, private use
    // characters and lone surrogates go; so do the characters that show nothing (Hangul fillers, the
    // Braille blank, variation selectors, the combining grapheme joiner); at most two combining marks
    // follow a letter
    QList<char32_t> cps;
    cps.reserve(qMin<qsizetype>(text.size(), 4 * qsizetype(maxChars) + 16));
    int marks = 0;
    bool space = false;
    const qsizetype inputCap = qsizetype(maxChars) * 8 + 64;   // enough to fill maxChars after cleaning
    for (qsizetype i = 0; i < text.size() && cps.size() < inputCap; ++i) {
        char32_t u = text.at(i).unicode();
        if (QChar::isHighSurrogate(u)) {
            if (i + 1 < text.size() && text.at(i + 1).isLowSurrogate()) {
                u = QChar::surrogateToUcs4(text.at(i), text.at(i + 1));
                ++i;
            } else {
                continue;
            }
        } else if (QChar::isLowSurrogate(u)) {
            continue;
        }
        if (u == '\n' || u == '\r' || u == '\t' || QChar::isSpace(u)) {
            space = true;
            marks = 0;
            continue;
        }
        const QChar::Category cat = QChar::category(u);
        if (cat == QChar::Other_Control || cat == QChar::Other_Format || cat == QChar::Other_NotAssigned ||
            cat == QChar::Other_PrivateUse || cat == QChar::Other_Surrogate)
            continue;
        if (u == 0x115F || u == 0x1160 || u == 0x3164 || u == 0xFFA0 || u == 0x2800 || u == 0x034F || u == 0x17B4 ||
            u == 0x17B5 || (u >= 0xFE00 && u <= 0xFE0F) || (u >= 0xE0100 && u <= 0xE01EF))
            continue;
        const bool mark = cat == QChar::Mark_NonSpacing || cat == QChar::Mark_SpacingCombining || cat == QChar::Mark_Enclosing;
        if (mark) {
            if (cps.isEmpty() || space || ++marks > 2)
                continue;   // no letter to sit on, or a pile of marks
        } else {
            marks = 0;
        }
        if (space && !cps.isEmpty())
            cps << char32_t(' ');
        space = false;
        cps << u;
    }
    // pass 2: the length cut with "..." (characters, not UTF-16 units)
    QString out;
    bool rtl = false;
    const qsizetype keep = cps.size() > maxChars ? qMax(0, maxChars - 3) : cps.size();
    for (qsizetype i = 0; i < keep; ++i) {
        const char32_t u = cps.at(i);
        const QChar::Direction d = QChar::direction(u);
        rtl = rtl || d == QChar::DirR || d == QChar::DirAL;
        out += QString::fromUcs4(&u, 1);
    }
    if (cps.size() > maxChars) {
        while (out.endsWith(QLatin1Char(' ')))
            out.chop(1);
        out += QStringLiteral("...");
    }
    // a text with right-to-left letters is one isolate (FSI ... PDI, added here, after the cleaning): it
    // cannot reorder or push away our own words beside it ("(installed)", the words of a question)
    if (rtl)
        out = QChar(0x2068) + out + QChar(0x2069);
    return out;
}

bool isReservedId(const QString &id)
{
    static const QStringList fixed = {QStringLiteral("system"), QStringLiteral("classic"), QStringLiteral("classic-light"),
                                      QStringLiteral("modern-dark"), QStringLiteral("modern-light"),
                                      // the device names of Windows ("con.octotheme" is the console there)
                                      QStringLiteral("con"), QStringLiteral("prn"), QStringLiteral("aux"), QStringLiteral("nul")};
    static const QRegularExpression device(QStringLiteral("^(com|lpt)[0-9]$"));
    const QString l = id.toLower();
    return fixed.contains(l) || device.match(l).hasMatch() || l.startsWith(QLatin1String("file-"));
}

QString installedIdFor(const QString &id)
{
    static const QRegularExpression idRe(QStringLiteral("^[a-z0-9][a-z0-9-]{0,39}$"));
    QString out = idRe.match(id).hasMatch() ? id : idFromName(id);
    if (isReservedId(out))
        out += QStringLiteral("-user");
    return out;
}

// ----------------------------------------------------------------------------------- colours

QStringList chromeKeys()
{
    static const QStringList k = {QStringLiteral("face"), QStringLiteral("button"), QStringLiteral("light"), QStringLiteral("shadow"),
                                  QStringLiteral("darkShadow"), QStringLiteral("text"), QStringLiteral("disabledText"),
                                  QStringLiteral("base"), QStringLiteral("baseText"), QStringLiteral("highlight"),
                                  QStringLiteral("highlightText"), QStringLiteral("tooltip"), QStringLiteral("tooltipText"),
                                  QStringLiteral("link"), QStringLiteral("linkVisited"), QStringLiteral("selectedTab"),
                                  QStringLiteral("border"), QStringLiteral("accent"), QStringLiteral("scrollTrack"),
                                  QStringLiteral("scrollThumb"), QStringLiteral("menu"), QStringLiteral("menuText"),
                                  QStringLiteral("findMark"), QStringLiteral("findMarkBorder")};
    return k;
}

QColor classicChrome(const QString &key)
{
    static const QHash<QString, QColor> t = {
        {QStringLiteral("face"), QColor(0xD4, 0xD0, 0xC8)},      {QStringLiteral("button"), QColor(0xD4, 0xD0, 0xC8)},
        {QStringLiteral("light"), QColor(0xFF, 0xFF, 0xFF)},     {QStringLiteral("shadow"), QColor(0x80, 0x80, 0x80)},
        {QStringLiteral("darkShadow"), QColor(0x40, 0x40, 0x40)}, {QStringLiteral("text"), QColor(0x00, 0x00, 0x00)},
        {QStringLiteral("disabledText"), QColor(0x80, 0x80, 0x80)}, {QStringLiteral("base"), QColor(0xFF, 0xFF, 0xFF)},
        {QStringLiteral("baseText"), QColor(0x00, 0x00, 0x00)},   {QStringLiteral("highlight"), QColor(0x0A, 0x24, 0x6A)},
        {QStringLiteral("highlightText"), QColor(0xFF, 0xFF, 0xFF)}, {QStringLiteral("tooltip"), QColor(0xFF, 0xFF, 0xE1)},
        {QStringLiteral("tooltipText"), QColor(0x00, 0x00, 0x00)}, {QStringLiteral("link"), QColor(0x00, 0x00, 0xFF)},
        {QStringLiteral("linkVisited"), QColor(0x80, 0x00, 0x80)}, {QStringLiteral("selectedTab"), QColor(0xFF, 0xFF, 0xFF)},
        {QStringLiteral("border"), QColor(0x80, 0x80, 0x80)},     {QStringLiteral("accent"), QColor(0x0A, 0x24, 0x6A)},
        {QStringLiteral("scrollTrack"), QColor(0xEA, 0xE8, 0xE4)}, {QStringLiteral("scrollThumb"), QColor(0xD4, 0xD0, 0xC8)},
        {QStringLiteral("menu"), QColor(0xD4, 0xD0, 0xC8)},       {QStringLiteral("menuText"), QColor(0x00, 0x00, 0x00)},
        {QStringLiteral("findMark"), QColor(0xFF, 0xF2, 0x8C)},   {QStringLiteral("findMarkBorder"), QColor(0xC0, 0x90, 0x00)}};
    return t.value(key);
}

QColor ThemeData::color(const QString &key) const
{
    const auto it = colors.constFind(key);
    return it != colors.constEnd() ? *it : Colors::specDefault(key);
}

QColor ThemeData::chromeColor(const QString &key) const
{
    const auto it = chrome.constFind(key);
    if (it != chrome.constEnd())
        return *it;
    // the keys that follow another one when a theme does not set them
    if (key == QLatin1String("button") || key == QLatin1String("menu"))
        return chromeColor(QStringLiteral("face"));
    if (key == QLatin1String("menuText"))
        return chromeColor(QStringLiteral("text"));
    if (key == QLatin1String("accent"))
        return chromeColor(QStringLiteral("highlight"));
    if (key == QLatin1String("border"))
        return chromeColor(QStringLiteral("shadow"));
    if (key == QLatin1String("scrollThumb"))
        return chromeColor(QStringLiteral("button"));
    return classicChrome(key);
}

QStringList contrastProblems(const ThemeData &t)
{
    using namespace mx::keys::colors;
    QStringList out;
    auto pair = [&](const QString &what, const QColor &fg, const QColor &bg) {
        const double c = Colors::contrast(fg, bg);
        if (c < limits::kContrastFloor)
            out << QStringLiteral("%1: %2").arg(what, QString::number(c, 'f', 1));
    };
    auto list = [&](const char *what, QLatin1StringView key) {
        pair(tr(what), t.color(QString(key)), t.color(QString(ListBackground)));
    };
    auto ch = [&](const char *k) { return t.chromeColor(QLatin1String(k)); };
    pair(tr("Window text on the window"), ch("text"), ch("face"));
    pair(tr("Button text on buttons"), ch("text"), ch("button"));
    pair(tr("Text in text fields"), ch("baseText"), ch("base"));
    pair(tr("Selected text in fields and menus"), ch("highlightText"), ch("highlight"));
    pair(tr("Menu text on menus"), ch("menuText"), ch("menu"));
    pair(tr("Tool tip text"), ch("tooltipText"), ch("tooltip"));
    pair(tr("Text of the current page button"), ch("text"), ch("selectedTab"));
    pair(tr("Column header text"), t.color(QString(ListHeaderText)), ch("face"));
    list(QT_TR_NOOP("List text on the list background"), ListText);
    pair(tr("Selected list text on the selection"), t.color(QString(ListSelectedText)), t.color(QString(ListSelectedBackground)));
    list(QT_TR_NOOP("Transfers: active"), TransferActive);
    list(QT_TR_NOOP("Transfers: complete"), TransferComplete);
    list(QT_TR_NOOP("Transfers: error"), TransferError);
    list(QT_TR_NOOP("Transfers: paused"), TransferPaused);
    list(QT_TR_NOOP("Users online"), UserOnline);
    list(QT_TR_NOOP("Bitrate below 112"), BitrateLow);
    list(QT_TR_NOOP("Bitrate 160 and above"), BitrateHigh);
    pair(tr("Chat text on the chat background"), t.color(QString(ChatText)), t.color(QString(ChatBackground)));
    pair(tr("Chat input text"), t.color(QString(ChatInputText)), t.color(QString(ChatInputBackground)));
    pair(tr("User list text"), t.color(QString(ChatUserListText)), t.color(QString(ChatUserListBackground)));
    pair(tr("Graph labels on the graph"), t.color(QString(GraphText)), t.color(QString(GraphBackground)));
    pair(tr("News bar text"), t.color(QString(NewsText)), t.color(QString(NewsBackground)));
    // a picture under text: its average colour against the text over it
    auto avg = [](const QImage &img) {
        const QImage one = img.scaled(1, 1, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_ARGB32);
        return QColor::fromRgb(one.pixel(0, 0));
    };
    if (t.pictures.contains(int(Area::NewsBar)))
        pair(tr("News bar text on its picture"), t.color(QString(NewsText)), avg(t.pictures.value(int(Area::NewsBar)).image));
    if (t.pictures.contains(int(Area::About)))
        pair(tr("Text of the About window on its picture"), ch("text"), avg(t.pictures.value(int(Area::About)).image));
    return out;
}

// ------------------------------------------------------------------------------------- reading

ThemePtr readTheme(const QString &path, QString *error)
{
    return readAny(path, error, false);
}

ThemePtr readThemeInfo(const QString &path, QString *error)
{
    return readAny(path, error, true);
}

ThemePtr readThemeData(const QByteArray &data, const QString &origin, QString *error)
{
    if (data.size() > limits::kFileBytes) {
        *error = tr("The theme %1 cannot be used: the file is larger than %2.")
                     .arg(quote(QFileInfo(origin).fileName(), limits::kShownName), mib(limits::kFileBytes));
        return nullptr;
    }
    return fromZip(data, origin, error, false);
}

QString idFromName(const QString &name)
{
    QString id;
    for (const QChar c : name.toLower()) {
        if ((c >= QLatin1Char('a') && c <= QLatin1Char('z')) || (c >= QLatin1Char('0') && c <= QLatin1Char('9')))
            id += c;
        else if (!id.isEmpty() && !id.endsWith(QLatin1Char('-')))
            id += QLatin1Char('-');
    }
    while (id.endsWith(QLatin1Char('-')))
        id.chop(1);
    return id.isEmpty() ? QStringLiteral("theme") : id.left(40);
}

// ------------------------------------------------------------------------------------- writing

QString ThemeData::manifestText() const
{
    QString s;
    auto line = [&s](const QString &k, const QString &v) {
        if (!v.isEmpty())
            s += k + QStringLiteral(" = ") + v + QLatin1Char('\n');
    };
    s += QStringLiteral("; An OctoMX theme. The keys are explained in docs/THEMES.md of OctoMX.\n[theme]\n");
    line(QStringLiteral("format"), QString::number(kFormat));
    line(QStringLiteral("id"), id);
    line(QStringLiteral("name"), name);
    line(QStringLiteral("author"), author);
    line(QStringLiteral("version"), version);
    line(QStringLiteral("description"), description);
    line(QStringLiteral("made-for"), madeFor);
    line(QStringLiteral("variant"), variant);
    if (!preview.isNull())
        line(QStringLiteral("preview"), QStringLiteral("preview.png"));
    if (!colors.isEmpty()) {
        s += QStringLiteral("\n[colors]\n");
        for (auto it = colors.constBegin(); it != colors.constEnd(); ++it)
            line(it.key().mid(7), it.value().name());
    }
    if (!chrome.isEmpty()) {
        s += QStringLiteral("\n[chrome]\n");
        for (const QString &k : chromeKeys())
            if (chrome.contains(k))
                line(k, chrome.value(k).name());
    }
    const Shape classic;
    if (shape != classic) {
        s += QStringLiteral("\n[shape]\n");
        line(QStringLiteral("bevel"), shape.flat ? QStringLiteral("flat") : QStringLiteral("classic"));
        line(QStringLiteral("border"), QString::number(shape.border));
        line(QStringLiteral("radius"), QString::number(shape.radius));
        line(QStringLiteral("header"), shape.flatHeader ? QStringLiteral("flat") : QStringLiteral("classic"));
        line(QStringLiteral("scrollbar"), shape.thinScrollBar ? QStringLiteral("thin") : QStringLiteral("classic"));
        line(QStringLiteral("scrollbar-width"), QString::number(shape.scrollBarWidth));
        line(QStringLiteral("row-padding"), QString::number(shape.rowPadding));
    }
    if (!fontNormal.isEmpty() || !fontDynamic.isEmpty() || !fontLarge.isEmpty() || antialias >= 0) {
        s += QStringLiteral("\n[fonts]\n");
        line(QStringLiteral("normal"), fontNormal);
        line(QStringLiteral("dynamic"), fontDynamic);
        line(QStringLiteral("large"), fontLarge);
        if (antialias >= 0)
            line(QStringLiteral("antialias"), antialias ? QStringLiteral("yes") : QStringLiteral("no"));
    }
    if (!icons.isEmpty()) {
        s += QStringLiteral("\n[icons]\n");
        QStringList names = icons.keys();
        names.sort();
        for (const QString &n : std::as_const(names))
            line(n, QStringLiteral("icons/%1.png").arg(n));
    }
    if (!pictures.isEmpty()) {
        s += QStringLiteral("\n[pictures]\n");
        const char *areaNames[] = {"toolbar", "list", "newsbar", "about"};
        for (int a = 0; a < 4; ++a)
            if (pictures.contains(a)) {
                line(QLatin1String(areaNames[a]), QStringLiteral("pictures/%1.png").arg(QLatin1String(areaNames[a])));
                const Picture::Mode m = pictures.value(a).mode;
                line(QLatin1String(areaNames[a]) + QStringLiteral(".mode"),
                     m == Picture::Stretch ? QStringLiteral("stretch") : m == Picture::Center ? QStringLiteral("center") : QStringLiteral("tile"));
            }
    }
    if (!sounds.isEmpty()) {
        s += QStringLiteral("\n[sounds]\n");
        for (const char *e : {"message", "online", "download"})
            if (sounds.contains(QLatin1String(e)))
                line(QLatin1String(e), QStringLiteral("sounds/%1.wav").arg(QLatin1String(e)));
    }
    return s;
}

bool writeTheme(const ThemeData &t, const QString &path, QString *error)
{
    QMap<QString, QByteArray> files;
    files.insert(QString::fromLatin1(kManifest), t.manifestText().toUtf8());
    auto png = [](const QImage &img) {
        QByteArray b;
        QBuffer buf(&b);
        buf.open(QIODevice::WriteOnly);
        img.save(&buf, "PNG");
        return b;
    };
    if (!t.preview.isNull())
        files.insert(QStringLiteral("preview.png"), png(t.preview));
    for (auto it = t.icons.constBegin(); it != t.icons.constEnd(); ++it) {
        const QList<QImage> &set = it.value();
        for (int k = 0; k < set.size(); ++k)
            if (!set[k].isNull())
                files.insert(QStringLiteral("icons/%1%2.png").arg(it.key(), k ? QStringLiteral("@%1x").arg(k + 1) : QString()), png(set[k]));
    }
    const char *areaNames[] = {"toolbar", "list", "newsbar", "about"};
    for (auto it = t.pictures.constBegin(); it != t.pictures.constEnd(); ++it)
        if (it.key() >= 0 && it.key() < 4)
            files.insert(QStringLiteral("pictures/%1.png").arg(QLatin1String(areaNames[it.key()])), png(it.value().image));
    for (auto it = t.sounds.constBegin(); it != t.sounds.constEnd(); ++it)
        files.insert(QStringLiteral("sounds/%1.wav").arg(it.key()), it.value());
    const QByteArray data = zip(files);
    if (data.size() > limits::kFileBytes) {
        *error = tr("The theme would be larger than %1.").arg(mib(limits::kFileBytes));
        return false;
    }
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size() || !f.commit()) {
        *error = tr("%1 cannot be written.").arg(QDir::toNativeSeparators(path));
        return false;
    }
    return true;
}

} // namespace mx::ui::themes

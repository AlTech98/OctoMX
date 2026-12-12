// SPDX-License-Identifier: GPL-3.0-or-later
// [theme-1] Themes: the .octotheme reader against damaged and hostile files (archive bombs, paths out
// of the theme, links, nested archives, huge pictures, files that are not what their name says, a
// newer format), the built-in themes, the 5.x migration (nothing the user changed is lost), switching
// themes (the user's own colours and fonts stay), install / remove / export, a failed apply that
// leaves the look as it was, icons and pictures of a theme, the Themes page, a theme file opened from
// outside, the file type registration, and no leaks when switching many times.
#include <QtTest/QtTest>
#include <QtCore/QBuffer>
#include <QtCore/QFile>
#include <QtCore/QTemporaryDir>
#include <QtGui/QImage>
#include <QtGui/QPainter>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QApplication>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QMenu>
#include <QtWidgets/QTreeWidget>

#include "uib_helpers.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"
#include "ui/dialogs/settings_dialog.h"
#include "ui/dialogs/settings_themes.h"
#include "ui/kit/colors.h"
#include "ui/kit/draw.h"
#include "ui/kit/icons.h"
#include "ui/kit/theme.h"
#include "ui/kit/theme_file.h"
#include "ui/kit/theme_manager.h"
#include "ui/main_window.h"
#include "ui/os_integration.h"
#include "ui/tray.h"

using namespace mx;
using namespace mx::ui;
using namespace mx::ui::themes;

namespace {

quint32 crc32Of(const QByteArray &d)
{
    quint32 c = 0xFFFFFFFFu;
    for (char ch : d) {
        c ^= quint8(ch);
        for (int k = 0; k < 8; ++k)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

QByteArray png(int w, int h, QColor c = Qt::red)
{
    QImage img(w, h, QImage::Format_ARGB32);
    img.fill(c);
    QByteArray out;
    QBuffer b(&out);
    b.open(QIODevice::WriteOnly);
    img.save(&b, "PNG");
    return out;
}

// a valid PNG whose header claims w x h (with a correct header checksum): the reader must refuse it
// from the header, before it decodes anything
QByteArray pngClaiming(quint32 w, quint32 h)
{
    QByteArray p = png(1, 1);
    // IHDR data at 16 ... 28, its CRC at 29 ... 32 (over "IHDR" + data, from 12)
    auto put = [&](int at, quint32 v) {
        p[at] = char(v >> 24); p[at + 1] = char(v >> 16); p[at + 2] = char(v >> 8); p[at + 3] = char(v);
    };
    put(16, w);
    put(20, h);
    put(29, crc32Of(p.mid(12, 17)));
    return p;
}

QByteArray wav(int rate, int ms)
{
    const int n = rate * ms / 1000;
    QByteArray d;
    QDataStream s(&d, QIODevice::WriteOnly);
    s.setByteOrder(QDataStream::LittleEndian);
    s.writeRawData("RIFF", 4);
    s << quint32(36 + n);
    s.writeRawData("WAVEfmt ", 8);
    s << quint32(16) << quint16(1) << quint16(1) << quint32(rate) << quint32(rate) << quint16(1) << quint16(8);
    s.writeRawData("data", 4);
    s << quint32(n);
    d.append(QByteArray(n, char(0x80)));
    return d;
}

QByteArray manifest(const QString &extra = QString(), const QString &name = QStringLiteral("Test Theme"))
{
    return QStringLiteral("[theme]\nformat = 1\nname = %1\nauthor = Tester\n%2").arg(name, extra).toUtf8();
}

ThemePtr readZip(const QMap<QString, QByteArray> &files, QString *why)
{
    return readThemeData(zip(files), QStringLiteral("test.octotheme"), why);
}

// offsets of the first central directory record and its local header
int centralAt(const QByteArray &z)
{
    return z.indexOf(QByteArray("PK\x01\x02", 4));
}

void put32(QByteArray &z, int at, quint32 v)
{
    z[at] = char(v); z[at + 1] = char(v >> 8); z[at + 2] = char(v >> 16); z[at + 3] = char(v >> 24);
}

void put16(QByteArray &z, int at, quint16 v)
{
    z[at] = char(v); z[at + 1] = char(v >> 8);
}

QByteArray fileBytes(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

bool writeBytes(const QString &path, const QByteArray &d)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(d) == d.size();
}

QMap<QString, QString> colourSnapshot(Settings *s)
{
    QMap<QString, QString> m;
    for (const QString &k : Manager::overlayKeys())
        m.insert(k, s->s(k));
    return m;
}

long rssKb()
{
    QFile f(QStringLiteral("/proc/self/statm"));
    if (!f.open(QIODevice::ReadOnly))
        return -1;
    const QList<QByteArray> parts = f.readAll().split(' ');
    return parts.size() > 1 ? parts.at(1).toLong() * 4 : -1;
}

} // namespace

class TstThemes : public QObject {
    Q_OBJECT
private:
    QTemporaryDir m_dir;

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        Colors::setSystemSchemeOverride(0);
        Manager::instance()->setProfileDir(m_dir.filePath(QStringLiteral("profile")));
    }

    // ------------------------------------------------------------------ the built-in themes

    void builtinThemes()
    {
        QCOMPARE(builtinIds(), QStringList({"classic", "classic-light", "modern-dark", "modern-light"}));
        for (const QString &id : builtinIds()) {
            QString why;
            ThemePtr t = Manager::instance()->load(id, &why);
            QVERIFY2(t, qPrintable(id + QStringLiteral(": ") + why));
            QVERIFY(t->builtin);
            QCOMPARE(t->id, id);
            QVERIFY2(t->warnings.isEmpty(), qPrintable(id + QStringLiteral(": ") + t->warnings.join(QLatin1Char('\n'))));
            QVERIFY(contrastProblems(*t).isEmpty());
        }
        // the packed Classic says what the Classic of the code says (and sets nothing)
        QString why;
        ThemePtr packed = readTheme(QStringLiteral(":/mx/themes/classic.octotheme"), &why);
        QVERIFY2(packed, qPrintable(why));
        ThemePtr code = Manager::instance()->load(QStringLiteral("classic"), &why);
        QCOMPARE(packed->name, code->name);
        QCOMPARE(packed->description, code->description);
        QCOMPARE(packed->version, code->version);
        QVERIFY(packed->colors.isEmpty() && packed->chrome.isEmpty() && packed->fontNormal.isEmpty());
        QVERIFY(packed->shape == Shape());
        // Classic Light = the "Light" colour theme of 5.x, every colour
        ThemePtr light = Manager::instance()->load(QStringLiteral("classic-light"), &why);
        const QVariantMap preset = colorSchemePreset(true);
        for (const QString &k : Colors::knownKeys()) {
            const QColor want = preset.contains(k) ? QColor(preset.value(k).toString()) : Colors::specDefault(k);
            QVERIFY2(light->color(k) == want, qPrintable(QStringLiteral("%1: %2, not %3").arg(k, light->color(k).name(), want.name())));
        }
        QVERIFY(light->chrome.isEmpty() && light->shape == Shape());
        ThemePtr md = Manager::instance()->load(QStringLiteral("modern-dark"), &why);
        QVERIFY(md->shape.flat && md->shape.thinScrollBar && md->shape.flatHeader && md->shape.radius > 0);
        QCOMPARE(md->antialias, 1);
        QVERIFY(md->fontNormal.startsWith(QLatin1String("@system")));
        QCOMPARE(md->variant, QStringLiteral("dark"));
        QCOMPARE(Manager::instance()->load(QStringLiteral("modern-light"), &why)->variant, QStringLiteral("light"));
    }

    // ------------------------------------------------------------------ the reader

    void readsAFullTheme()
    {
        QMap<QString, QByteArray> f;
        f.insert(QStringLiteral("theme.ini"),
                 manifest(QStringLiteral("version = 2\ndescription = All parts\nvariant = light\npreview = preview.png\n"
                                         "[colors]\nlistBackground = #ffffff\nlistText = #000000\n"
                                         "[chrome]\nface = #eeeeee\n"
                                         "[shape]\nbevel = flat\nradius = 5\nborder = 2\nheader = flat\nscrollbar = thin\nrow-padding = 3\n"
                                         "[fonts]\nnormal = @system, 9\nantialias = yes\n"
                                         "[icons]\nsearch = icons/search.png\n"
                                         "[pictures]\nnewsbar = pictures/news.png\nnewsbar.mode = stretch\n"
                                         "[sounds]\nmessage = sounds/m.wav\n")));
        f.insert(QStringLiteral("preview.png"), png(64, 40));
        f.insert(QStringLiteral("icons/search.png"), png(16, 16));
        f.insert(QStringLiteral("icons/search@2x.png"), png(32, 32));
        f.insert(QStringLiteral("pictures/news.png"), png(100, 20, QColor(250, 250, 250)));
        f.insert(QStringLiteral("sounds/m.wav"), wav(8000, 200));
        QString why;
        ThemePtr t = readZip(f, &why);
        QVERIFY2(t, qPrintable(why));
        QCOMPARE(t->name, QStringLiteral("Test Theme"));
        QCOMPARE(t->author, QStringLiteral("Tester"));
        QCOMPARE(t->color(QStringLiteral("colors/listBackground")), QColor(Qt::white));
        QCOMPARE(t->chromeColor(QStringLiteral("face")), QColor(0xee, 0xee, 0xee));
        QCOMPARE(t->chromeColor(QStringLiteral("button")), QColor(0xee, 0xee, 0xee));   // falls back to face
        QVERIFY(t->shape.flat && t->shape.radius == 5 && t->shape.border == 2 && t->shape.rowPadding == 3);
        QCOMPARE(t->antialias, 1);
        QCOMPARE(t->icons.value(QStringLiteral("search")).size(), 3);
        QVERIFY(!t->icons.value(QStringLiteral("search")).at(1).isNull());
        QVERIFY(t->pictures.value(int(Area::NewsBar)).mode == Picture::Stretch);
        QVERIFY(!t->sounds.value(QStringLiteral("message")).isEmpty());
        QCOMPARE(t->preview.size(), QSize(64, 40));
        // the same as a folder, and a zip of a folder (one common top folder)
        QMap<QString, QByteArray> nested;
        for (auto it = f.cbegin(); it != f.cend(); ++it)
            nested.insert(QStringLiteral("my-theme/") + it.key(), it.value());
        QVERIFY2(readZip(nested, &why), qPrintable(why));
        // unknown keys and sections are noted, not fatal
        f.insert(QStringLiteral("theme.ini"), manifest(QStringLiteral("[colors]\nnoSuchColour = #123456\n[future]\nx = 1\n")));
        t = readZip(f, &why);
        QVERIFY2(t, qPrintable(why));
        QVERIFY(t->warnings.size() >= 2);
    }

    void refusesBrokenManifests()
    {
        const struct { const char *ini; const char *what; } bad[] = {
            {"[colors]\nlistText = #000000\n", "theme"},                               // no [theme]
            {"[theme]\nformat = 1\n", "name"},                                         // no name
            {"[theme]\nformat = 2\nname = Future\n", "newer OctoMX"},                  // a newer format
            {"[theme]\nformat = one\nname = X\n", "format"},
            {"[theme]\nname = X\n[colors]\nlistText = red\n", "not a colour"},
            {"[theme]\nname = X\n[colors]\nlistText = #12\n", "not a colour"},
            {"[theme]\nname = X\n[shape]\nradius = 99\n", "radius"},
            {"[theme]\nname = X\n[shape]\nbevel = round\n", "bevel"},
            {"[theme]\nname = X\n[fonts]\nnormal = Tahoma, 200\n", "normal"},
            {"[theme]\nname = X\n[icons]\nsearch = icons/missing.png\n", "not in the theme"},
            {"[theme]\nname = X\nid = ../evil\n", "id"},
        };
        for (const auto &b : bad) {
            QMap<QString, QByteArray> f;
            f.insert(QStringLiteral("theme.ini"), QByteArray(b.ini));
            QString why;
            QVERIFY2(!readZip(f, &why), b.ini);
            QVERIFY2(why.contains(QLatin1String(b.what)), qPrintable(QStringLiteral("%1 -> %2").arg(QLatin1String(b.ini), why)));
        }
        // no manifest at all
        QMap<QString, QByteArray> f;
        f.insert(QStringLiteral("readme.txt"), "hello");
        QString why;
        QVERIFY(!readZip(f, &why));
        QVERIFY(why.contains(QLatin1String("theme.ini")));
        // a NUL in the manifest, a manifest too large
        f.clear();
        f.insert(QStringLiteral("theme.ini"), manifest() + QByteArray("\0x", 2));
        QVERIFY(!readZip(f, &why));
        f.insert(QStringLiteral("theme.ini"), manifest() + QByteArray(limits::kManifestBytes, ';'));
        QVERIFY(!readZip(f, &why));
    }

    void refusesHostileArchives()
    {
        QString why;
        QMap<QString, QByteArray> files;
        // not a zip, empty, truncated
        QVERIFY(!readThemeData(QByteArray(), QStringLiteral("x"), &why));
        QVERIFY(!readThemeData(QByteArray(5000, 'A'), QStringLiteral("x"), &why));
        QMap<QString, QByteArray> good;
        good.insert(QStringLiteral("theme.ini"), manifest());
        good.insert(QStringLiteral("icons/search.png"), png(16, 16));
        const QByteArray z = zip(good);
        QVERIFY2(readThemeData(z, QStringLiteral("x"), &why), qPrintable(why));
        for (int cut : {10, int(z.size()) / 2, int(z.size()) - 30, int(z.size()) - 1})
            QVERIFY2(!readThemeData(z.left(cut), QStringLiteral("x"), &why), qPrintable(QString::number(cut)));
        // a flipped byte in the compressed data: the checksum catches it
        {
            QByteArray d = z;
            d[40] = char(d[40] ^ 0x55);
            QVERIFY(!readThemeData(d, QStringLiteral("x"), &why));
        }
        // archive bomb: 8 MiB of zeros compress to a few KiB (ratio far above the limit)
        files = good;
        files.insert(QStringLiteral("readme.txt"), QByteArray(8 * 1024 * 1024, '\0'));
        QVERIFY(!readZip(files, &why));
        QVERIFY2(why.contains(QLatin1String("archive bomb")),
                 qPrintable(why));
        // a size that lies: the header says 100 bytes, the data inflates to far more
        {
            QMap<QString, QByteArray> one;
            one.insert(QStringLiteral("theme.ini"), manifest() + QByteArray(60000, ';'));
            QByteArray d = zip(one);
            const int c = centralAt(d);
            put32(d, 22, 100);          // local header: uncompressed size
            put32(d, c + 24, 100);      // central directory: uncompressed size
            QVERIFY(!readThemeData(d, QStringLiteral("x"), &why));
        }
        // paths out of the theme, absolute, Windows paths, odd names, nested archives, executables
        for (const char *name : {"../evil.png", "/etc/evil.png", "a/../../evil.png", "a\\b.png", "C:evil.png", "icons/.png",
                                 "x/./y.png", "inner.zip", "run.exe", "icons/a b.png", "a/b/c/d/e/f.png"}) {
            files = good;
            files.insert(QString::fromLatin1(name), "x");
            QVERIFY2(!readZip(files, &why), name);
            QString why2;
            QVERIFY2(!checkPath(QString::fromLatin1(name), &why2), name);
        }
        // a link (Unix mode 0120777 in the external attributes)
        {
            QByteArray d = z;
            const int c = centralAt(d);
            put32(d, c + 38, quint32(0120777) << 16);
            QVERIFY(!readThemeData(d, QStringLiteral("x"), &why));
        }
        // encrypted (general purpose flag bit 0), in both headers
        {
            QByteArray d = z;
            put16(d, 6, 1);
            put16(d, centralAt(d) + 8, 1);
            QVERIFY(!readThemeData(d, QStringLiteral("x"), &why));
        }
        // ZIP64 markers
        {
            QByteArray d = z;
            put32(d, centralAt(d) + 20, 0xFFFFFFFFu);
            QVERIFY(!readThemeData(d, QStringLiteral("x"), &why));
        }
        // an unknown compression method
        {
            QByteArray d = z;
            put16(d, 8, 12);
            put16(d, centralAt(d) + 10, 12);
            QVERIFY(!readThemeData(d, QStringLiteral("x"), &why));
        }
        // too many entries, names that differ only in case
        files = good;
        for (int i = 0; i < limits::kEntries + 5; ++i)
            files.insert(QStringLiteral("t%1.txt").arg(i), "x");
        QVERIFY(!readZip(files, &why));
        files = good;
        files.insert(QStringLiteral("icons/SEARCH.png"), png(16, 16));
        QVERIFY(!readZip(files, &why));
        // a file larger than the limit for one theme file
        QVERIFY(!readThemeData(QByteArray(limits::kFileBytes + 1, 'A'), QStringLiteral("x"), &why));
        QVERIFY(why.contains(QLatin1String("MiB")) || why.contains(QLatin1String("large")));
    }

    void refusesWrongFormats()
    {
        QString why;
        QImage img;
        // pictures: by content, never by name; sizes checked from the header before decoding
        QVERIFY(checkPng(png(16, 16), 256, &img, &why));
        QVERIFY(!checkPng(QByteArray("\xFF\xD8\xFF\xE0 not a png", 16), 256, &img, &why));      // a JPEG start
        QVERIFY(!checkPng(QByteArray("GIF89a......"), 256, &img, &why));
        QVERIFY(!checkPng(png(300, 10), 256, &img, &why));                                  // larger than allowed
        QElapsedTimer t;
        t.start();
        QVERIFY(!checkPng(pngClaiming(50000, 50000), limits::kPictureSide, &img, &why));    // 10 GB if decoded
        QVERIFY(t.elapsed() < 2000);
        QVERIFY(!checkPng(png(16, 16).left(40), 256, &img, &why));                          // truncated
        // sounds: PCM WAV only, at most 10 s
        QVERIFY2(checkWav(wav(8000, 500), &why), qPrintable(why));
        QVERIFY(!checkWav(wav(8000, 11000), &why));
        QVERIFY(!checkWav(QByteArray("ID3\x03\x00 an mp3 file"), &why));
        QByteArray w = wav(8000, 100);
        put16(w, 20, 85);   // MPEG in a WAV
        QVERIFY(!checkWav(w, &why));
        // a picture that is a text file, inside a theme: refused with a message naming it
        QMap<QString, QByteArray> f;
        f.insert(QStringLiteral("theme.ini"), manifest(QStringLiteral("[pictures]\nabout = pictures/a.png\n")));
        f.insert(QStringLiteral("pictures/a.png"), "not a picture");
        QVERIFY(!readZip(f, &why));
        QVERIFY(why.contains(QLatin1String("pictures/a.png")));
        // the pictures together may not be too large when opened
        f.clear();
        QString ini = QStringLiteral("[pictures]\n");
        int i = 0;
        for (const char *a : {"toolbar", "list", "newsbar", "about"})
            ini += QStringLiteral("%1 = pictures/p%2.png\n").arg(QLatin1String(a)).arg(i++);
        f.insert(QStringLiteral("theme.ini"), manifest(ini));
        for (int k = 0; k < 4; ++k)
            f.insert(QStringLiteral("pictures/p%1.png").arg(k), png(4096, 3000));
        QVERIFY(!readZip(f, &why));
    }

    void contrastIsReported()
    {
        QMap<QString, QByteArray> f;
        f.insert(QStringLiteral("theme.ini"), manifest(QStringLiteral("[colors]\nlistBackground = #202020\nlistText = #282828\n")));
        QString why;
        ThemePtr t = readZip(f, &why);
        QVERIFY2(t, qPrintable(why));   // still readable: the user decides
        bool found = false;
        for (const QString &w : t->warnings)
            found = found || w.contains(QLatin1String("Hard to read"));
        QVERIFY2(found, qPrintable(t->warnings.join(QLatin1Char('\n'))));
    }

    void writeReadRoundTrip()
    {
        QString why;
        ThemePtr md = Manager::instance()->load(QStringLiteral("modern-dark"), &why);
        auto copy = std::make_shared<ThemeData>(*md);
        copy->name = QStringLiteral("Round Trip");
        copy->icons.insert(QStringLiteral("search"), {QImage(16, 16, QImage::Format_ARGB32_Premultiplied), QImage(), QImage()});
        copy->icons[QStringLiteral("search")][0].fill(Qt::blue);
        const QString file = m_dir.filePath(QStringLiteral("round.octotheme"));
        QVERIFY2(writeTheme(*copy, file, &why), qPrintable(why));
        ThemePtr back = readTheme(file, &why);
        QVERIFY2(back, qPrintable(why));
        QCOMPARE(back->name, copy->name);
        QCOMPARE(back->colors, copy->colors);
        QCOMPARE(back->chrome, copy->chrome);
        QVERIFY(back->shape == copy->shape);
        QCOMPARE(back->fontNormal, copy->fontNormal);
        QCOMPARE(back->icons.value(QStringLiteral("search")).value(0).pixelColor(3, 3), QColor(Qt::blue));
    }

    // ------------------------------------------------------------------ the model and the migration

    void migrationKeepsEverything_data()
    {
        QTest::addColumn<QString>("legacy");
        QTest::addColumn<QString>("applied");
        QTest::addColumn<QString>("wantTheme");
        QTest::newRow("5.x default (dark)") << QString() << QString() << "classic";
        QTest::newRow("5.x light") << "light" << "light" << "classic-light";
        QTest::newRow("5.x system") << "system" << "dark" << "system";
    }

    void migrationKeepsEverything()
    {
        QFETCH(QString, legacy);
        QFETCH(QString, applied);
        QFETCH(QString, wantTheme);
        // a profile of 5.15: the light or dark colours, one colour and one font of the user's own
        SimpleSettings s;
        if (!applied.isEmpty()) {
            const QVariantMap preset = colorSchemePreset(applied == QLatin1String("light"));
            for (auto it = preset.cbegin(); it != preset.cend(); ++it)
                s.setValue(it.key(), it.value());
        }
        if (!legacy.isEmpty())
            s.setValue(QString(keys::ui::ColorTheme), legacy);
        s.setValue(QString(keys::colors::BitrateLow), QStringLiteral("#123456"));
        s.setValue(QString(keys::ui::FontNormal), QStringLiteral("Verdana,9"));
        const QMap<QString, QString> before = colourSnapshot(&s);
        Colors::instance()->attach(&s);
        QTest::qWait(10);
        QCOMPARE(s.s(keys::ui::Theme), wantTheme);
        QCOMPARE(colourSnapshot(&s), before);   // not one colour or font changed by the update
        QCOMPARE(color(keys::colors::BitrateLow), QColor(QStringLiteral("#123456")));
        QCOMPARE(Manager::instance()->customisedCount(), 2);
        // a second start migrates nothing again
        Colors::instance()->attach(nullptr);
        Colors::instance()->attach(&s);
        QCOMPARE(colourSnapshot(&s), before);
        QCOMPARE(s.s(keys::ui::Theme), wantTheme);
        Colors::instance()->attach(nullptr);
    }

    void newProfileIsClassic()
    {
        SimpleSettings s;
        Colors::instance()->attach(&s);
        QCOMPARE(s.s(keys::ui::Theme), QStringLiteral("classic"));
        QCOMPARE(Manager::instance()->appliedId(), QStringLiteral("classic"));
        QCOMPARE(Manager::instance()->customisedCount(), 0);
        QVERIFY(!themes::flat());
        QCOMPARE(chrome::Face, QColor(0xD4, 0xD0, 0xC8));
        // the system's light setting does not move a user who never chose "system"
        Colors::setSystemSchemeOverride(1);
        QTest::qWait(20);
        QCOMPARE(Manager::instance()->appliedId(), QStringLiteral("classic"));
        Colors::setSystemSchemeOverride(0);
        Colors::instance()->attach(nullptr);
    }

    void switchingKeepsTheUsersOwn()
    {
        SimpleSettings s;
        Colors::instance()->attach(&s);
        Manager *m = Manager::instance();
        const QMap<QString, QString> classic = colourSnapshot(&s);
        s.setValue(QString(keys::colors::PingGood), QStringLiteral("#010203"));
        QString why;
        QSignalSpy changed(m, &Manager::changed);
        QVERIFY2(m->choose(QStringLiteral("modern-dark"), &why), qPrintable(why));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(s.s(keys::ui::Theme), QStringLiteral("modern-dark"));
        QCOMPARE(color(keys::colors::ListBackground), QColor(QStringLiteral("#17181b")));
        QCOMPARE(color(keys::colors::PingGood), QColor(QStringLiteral("#010203")));   // kept
        QCOMPARE(s.s(keys::ui::FontNormal), QStringLiteral("@system,8"));
        QVERIFY(themes::flat());
        QCOMPARE(chrome::Face, QColor(QStringLiteral("#202225")));
        QCOMPARE(QApplication::palette().color(QPalette::Window), QColor(QStringLiteral("#202225")));
        QCOMPARE(Colors::instance()->theme(), ColorTheme::Dark);
        // a colour changed in Modern Dark is the user's too
        s.setValue(QString(keys::colors::ChatText), QStringLiteral("#203040"));
        QVERIFY(m->choose(QStringLiteral("modern-light"), &why));
        QCOMPARE(Colors::instance()->theme(), ColorTheme::Light);
        QCOMPARE(color(keys::colors::ChatText), QColor(QStringLiteral("#203040")));
        QCOMPARE(color(keys::colors::ListBackground), QColor(Qt::white));
        // and back to Classic: everything as before except the two colours of the user
        QVERIFY(m->choose(QStringLiteral("classic"), &why));
        QMap<QString, QString> now = colourSnapshot(&s);
        QCOMPARE(now.take(QStringLiteral("colors/pingGood")), QStringLiteral("#010203"));
        QCOMPARE(now.take(QStringLiteral("colors/chatText")), QStringLiteral("#203040"));
        QMap<QString, QString> want = classic;
        want.remove(QStringLiteral("colors/pingGood"));
        want.remove(QStringLiteral("colors/chatText"));
        QCOMPARE(now, want);
        QVERIFY(!themes::flat());
        QCOMPARE(chrome::Face, QColor(0xD4, 0xD0, 0xC8));
        QCOMPARE(m->customisedCount(), 2);
        // Reset To Theme takes them away
        m->resetToTheme();
        QCOMPARE(m->customisedCount(), 0);
        QCOMPARE(colourSnapshot(&s), classic);
        // the legacy key still works (5.x scripts, the old menus): light = Classic Light
        s.setValue(QString(keys::ui::ColorTheme), QStringLiteral("light"));
        QTRY_COMPARE(m->appliedId(), QStringLiteral("classic-light"));
        QCOMPARE(s.s(keys::ui::Theme), QStringLiteral("classic-light"));
        // "system" follows the system's setting live
        QVERIFY(m->choose(QStringLiteral("system"), &why));
        QCOMPARE(m->appliedId(), QStringLiteral("classic"));
        Colors::setSystemSchemeOverride(1);
        QTRY_COMPARE(m->appliedId(), QStringLiteral("classic-light"));
        Colors::setSystemSchemeOverride(0);
        QTRY_COMPARE(m->appliedId(), QStringLiteral("classic"));
        // an unknown id is refused and changes nothing
        QVERIFY(!m->choose(QStringLiteral("no-such-theme"), &why));
        QVERIFY(!why.isEmpty());
        QCOMPARE(m->appliedId(), QStringLiteral("classic"));
        Colors::instance()->attach(nullptr);
    }

    void installRemoveExport()
    {
        SimpleSettings s;
        Colors::instance()->attach(&s);
        Manager *m = Manager::instance();
        QString why, id;
        QStringList warnings;
        // a theme with an icon and a picture of its own (a font file in it is not used, see tst_themes_review)
        QMap<QString, QByteArray> f;
        f.insert(QStringLiteral("theme.ini"),
                 manifest(QStringLiteral("id = night\n[colors]\nlistBackground = #101030\n"
                                         "[icons]\nsearch = icons/search.png\n[pictures]\nnewsbar = pictures/n.png\n"),
                          QStringLiteral("Night")));
        f.insert(QStringLiteral("icons/search.png"), png(16, 16, QColor(0, 255, 0)));
        f.insert(QStringLiteral("pictures/n.png"), png(8, 8, QColor(20, 20, 20)));
        const QString file = m_dir.filePath(QStringLiteral("night.octotheme"));
        QVERIFY(writeBytes(file, zip(f)));
        QSignalSpy list(m, &Manager::listChanged);
        QVERIFY2(m->install(file, &id, &warnings, &why), qPrintable(why));
        QCOMPARE(id, QStringLiteral("night"));
        QVERIFY(m->isInstalled(id));
        QVERIFY(list.count() >= 1);
        QVERIFY(QFile::exists(m->themesDir() + QStringLiteral("/night.octotheme")));
        bool listed = false;
        for (const Entry &e : m->available())
            listed = listed || (e.id == id && !e.builtin && e.info && e.info->name == QLatin1String("Night"));
        QVERIFY(listed);
        // applied: its icon and picture are used
        const QImage classicIcon = iconImage(IconId::Search, 16);
        QVERIFY(m->choose(id, &why));
        QCOMPARE(iconImage(IconId::Search, 16).pixelColor(8, 8), QColor(0, 255, 0));
        QVERIFY(!picture(Area::NewsBar).isNull());
        QCOMPARE(color(keys::colors::ListBackground), QColor(QStringLiteral("#101030")));
        // export: the look with the user's own colour
        s.setValue(QString(keys::colors::ChatText), QStringLiteral("#abcdef"));
        const QString out = m_dir.filePath(QStringLiteral("export.octotheme"));
        QVERIFY2(m->exportLook(out, QStringLiteral("My Night"), QStringLiteral("Me"), &why), qPrintable(why));
        ThemePtr ex = readTheme(out, &why);
        QVERIFY2(ex, qPrintable(why));
        QCOMPARE(ex->name, QStringLiteral("My Night"));
        QCOMPARE(ex->author, QStringLiteral("Me"));
        QCOMPARE(ex->color(QStringLiteral("colors/chatText")), QColor(QStringLiteral("#abcdef")));
        QCOMPARE(ex->color(QStringLiteral("colors/listBackground")), QColor(QStringLiteral("#101030")));
        QVERIFY(ex->icons.contains(QStringLiteral("search")));
        // installing the same id again replaces it; a built-in id is never replaced
        QVERIFY(m->install(file, &id, &warnings, &why));
        QCOMPARE(id, QStringLiteral("night"));
        QMap<QString, QByteArray> fake;
        fake.insert(QStringLiteral("theme.ini"), manifest(QStringLiteral("id = classic\n"), QStringLiteral("Fake Classic")));
        QVERIFY(writeBytes(m_dir.filePath(QStringLiteral("fake.octotheme")), zip(fake)));
        QVERIFY(m->install(m_dir.filePath(QStringLiteral("fake.octotheme")), &id, &warnings, &why));
        QVERIFY(id != QLatin1String("classic"));
        QVERIFY(m->remove(id, &why));
        // a damaged file is refused at install, the themes folder stays as it was
        QVERIFY(writeBytes(m_dir.filePath(QStringLiteral("bad.octotheme")), QByteArray("PK\x03\x04 garbage", 14)));
        QVERIFY(!m->install(m_dir.filePath(QStringLiteral("bad.octotheme")), &id, &warnings, &why));
        QVERIFY(!why.isEmpty());
        // built-in themes cannot be removed
        QVERIFY(!m->remove(QStringLiteral("modern-dark"), &why));
        // removing the theme in use goes back to Classic first
        QVERIFY(m->remove(QStringLiteral("night"), &why));
        QVERIFY(!m->isInstalled(QStringLiteral("night")));
        QCOMPARE(m->appliedId(), QStringLiteral("classic"));
        QCOMPARE(iconImage(IconId::Search, 16), classicIcon);
        QVERIFY(picture(Area::NewsBar).isNull());
        Colors::instance()->attach(nullptr);
    }

    void failedApplyKeepsTheLook()
    {
        SimpleSettings s;
        Colors::instance()->attach(&s);
        Manager *m = Manager::instance();
        QString why, id;
        QStringList warnings;
        QMap<QString, QByteArray> f;
        f.insert(QStringLiteral("theme.ini"), manifest(QStringLiteral("id = fragile\n[colors]\nlistBackground = #330000\n"), QStringLiteral("Fragile")));
        QVERIFY(writeBytes(m_dir.filePath(QStringLiteral("fragile.octotheme")), zip(f)));
        QVERIFY(m->install(m_dir.filePath(QStringLiteral("fragile.octotheme")), &id, &warnings, &why));
        QVERIFY(m->choose(QStringLiteral("modern-light"), &why));
        const QMap<QString, QString> before = colourSnapshot(&s);
        // the installed file is damaged behind OctoMX's back
        QVERIFY(writeBytes(m->themesDir() + QStringLiteral("/fragile.octotheme"), QByteArray(300, 'x')));
        QVERIFY(!m->choose(id, &why));
        QVERIFY(!why.isEmpty());
        QCOMPARE(m->appliedId(), QStringLiteral("modern-light"));
        QCOMPARE(s.s(keys::ui::Theme), QStringLiteral("modern-light"));
        QCOMPARE(colourSnapshot(&s), before);
        // the list shows it as damaged, with the reason
        bool damaged = false;
        for (const Entry &e : m->available())
            damaged = damaged || (e.id == id && !e.error.isEmpty());
        QVERIFY(damaged);
        // a profile that names a theme that is gone starts in Classic
        s.setValue(QString(keys::ui::Theme), id);
        QTRY_COMPARE(m->appliedId(), QStringLiteral("classic"));
        QVERIFY(m->remove(id, &why));
        // --theme with a broken file is refused; --theme classic is the way back
        QVERIFY(!m->startWith(m_dir.filePath(QStringLiteral("bad.octotheme")), &why));
        QVERIFY(m->choose(QStringLiteral("modern-dark"), &why));
        QVERIFY(m->startWith(QStringLiteral("classic"), &why));
        QCOMPARE(m->appliedId(), QStringLiteral("classic"));
        QCOMPARE(s.s(keys::ui::Theme), QStringLiteral("classic"));
        Colors::instance()->attach(nullptr);
    }

    void noLeaksWhenSwitching()
    {
        SimpleSettings s;
        Colors::instance()->attach(&s);
        Manager *m = Manager::instance();
        QString why;
        QWidget w;
        w.resize(400, 300);
        // warm up (caches of icons and fonts fill once)
        for (int i = 0; i < 20; ++i)
            QVERIFY(m->choose(i % 2 ? QStringLiteral("modern-dark") : QStringLiteral("classic"), &why));
        const long before = rssKb();
        const int applied = m->applyCount();
        const int widgets = int(QApplication::allWidgets().size());
        for (int i = 0; i < 400; ++i) {
            QVERIFY(m->choose(i % 2 ? QStringLiteral("modern-light") : QStringLiteral("modern-dark"), &why));
            (void)iconImage(IconId::Search, 16);
            w.grab();
        }
        QVERIFY(m->choose(QStringLiteral("classic"), &why));
        const long after = rssKb();
        QCOMPARE(m->applyCount(), applied + 401);
        QCOMPARE(int(QApplication::allWidgets().size()), widgets);
        qInfo("memory after 400 theme switches: %ld KiB -> %ld KiB", before, after);
        if (before > 0)
            QVERIFY2(after - before < 20 * 1024, qPrintable(QStringLiteral("%1 -> %2 KiB").arg(before).arg(after)));
        Colors::instance()->attach(nullptr);
    }

    // ------------------------------------------------------------------ the windows

    void themesPageAndOutsideFiles()
    {
        uib::App app;
        app.start(m_dir.filePath(QStringLiteral("p-ui")));
        Manager *m = Manager::instance();
        m->setProfileDir(m_dir.filePath(QStringLiteral("p-ui")));
        MainWindow *mw = app.mw;
        mw->openSettings(QStringLiteral("appearance/themes"));
        auto *dlg = mw->findChild<SettingsDialog *>();
        QVERIFY(dlg);
        QCOMPARE(dlg->currentPageId(), QStringLiteral("appearance/themes"));
        auto *list = dlg->findChild<QTreeWidget *>(QStringLiteral("themeList"));
        QVERIFY(list);
        QCOMPARE(list->topLevelItemCount(), 4);
        QVERIFY(list->topLevelItem(0)->text(0).contains(QLatin1String("in use")));
        for (const char *n : {"themeApply", "themeInstall", "themeRemove", "themeFolder", "themeExport", "themeReset"}) {
            auto *b = dlg->findChild<QAbstractButton *>(QString::fromLatin1(n));
            QVERIFY2(b, n);
            QVERIFY2(!b->toolTip().isEmpty(), n);
        }
        QVERIFY(!dlg->findChild<QAbstractButton *>(QStringLiteral("themeRemove"))->isEnabled());   // Classic is built in
        list->setCurrentItem(list->topLevelItem(3));   // Modern Light
        dlg->findChild<QAbstractButton *>(QStringLiteral("themeApply"))->click();
        QTRY_COMPARE(m->appliedId(), QStringLiteral("modern-light"));
        QVERIFY(list->topLevelItem(3)->text(0).contains(QLatin1String("in use")));
        // the Appearance page's combo follows
        auto *combo = dlg->findChild<QComboBox *>(QStringLiteral("set_ui_theme"));
        QVERIFY(combo);
        QCOMPARE(combo->count(), 5);
        QCOMPARE(combo->currentData().toString(), QStringLiteral("modern-light"));
        QCOMPARE(combo->itemData(4).toString(), QStringLiteral("system"));
        combo->setCurrentIndex(0);
        emit combo->activated(0);
        QTRY_COMPARE(m->appliedId(), QStringLiteral("classic"));
        dlg->close();
        QTest::qWait(20);

        // the tray menu's Theme submenu
        TrayController *tray = TrayController::of(mw);
        QVERIFY(tray);
        QMenu *sub = nullptr;
        for (QAction *a : tray->trayMenu()->actions())
            if (a->menu() && a->text() == QLatin1String("Theme"))
                sub = a->menu();
        QVERIFY(sub);
        emit sub->aboutToShow();
        QStringList texts;
        for (QAction *a : sub->actions())
            if (!a->isSeparator())
                texts << a->text() + (a->isChecked() ? QStringLiteral("*") : QString());
        QCOMPARE(texts, QStringList({"Classic*", "Classic Light", "Modern Dark", "Modern Light", "Follow system"}));
        sub->actions().at(2)->trigger();
        QTRY_COMPARE(m->appliedId(), QStringLiteral("modern-dark"));

        // a theme file opened from outside: asked first, installed and applied, then "keep it?"
        QMap<QString, QByteArray> f;
        f.insert(QStringLiteral("theme.ini"), manifest(QStringLiteral("id = outside\n"), QStringLiteral("From Outside")));
        const QString file = m_dir.filePath(QStringLiteral("outside.octotheme"));
        QVERIFY(writeBytes(file, zip(f)));
        QStringList asked;
        bool answer = false, keep = true;
        setThemeQuestionHook([&](const QString &what, const ThemeData &t, const QStringList &) {
            asked << what + QLatin1Char(':') + t.name;
            return what == QLatin1String("install") ? answer : keep;
        });
        mw->addLinks({file});
        QTRY_COMPARE(asked.size(), 1);
        QCOMPARE(asked.at(0), QStringLiteral("install:From Outside"));
        QVERIFY(!m->isInstalled(QStringLiteral("outside")));   // said no: nothing happened
        QCOMPARE(m->appliedId(), QStringLiteral("modern-dark"));
        answer = true;
        keep = false;   // ... but did not keep it: back to what was there
        mw->addLinks({QUrl::fromLocalFile(file).toString()});
        QTRY_COMPARE(asked.size(), 3);
        QCOMPARE(asked.at(2), QStringLiteral("keep:From Outside"));
        QVERIFY(m->isInstalled(QStringLiteral("outside")));
        QTRY_COMPARE(m->appliedId(), QStringLiteral("modern-dark"));
        keep = true;
        QVERIFY(askInstallTheme(mw, file));
        QCOMPARE(m->appliedId(), QStringLiteral("outside"));
        setThemeQuestionHook({});
        QString why;
        QVERIFY(m->choose(QStringLiteral("classic"), &why));
        app.stop();
    }

    void registersTheFileType()
    {
        // Windows layout, in an INI file
        OsIntegration::Options o;
        o.exePath = QStringLiteral("C:/Program Files/OctoMX/octomx.exe");
        o.registryIni = m_dir.filePath(QStringLiteral("reg.ini"));
        std::unique_ptr<OsIntegration> reg(OsIntegration::createRegistry(o));
        QVERIFY(reg->registerThemeFiles());
        QSettings ini(o.registryIni, QSettings::IniFormat);
        QCOMPARE(ini.value(QStringLiteral("Classes/.octotheme/.")).toString(), QStringLiteral("OctoMX.octotheme"));
        QVERIFY(ini.value(QStringLiteral("Classes/OctoMX.octotheme/shell/open/command/.")).toString().contains(QLatin1String("%1")));
        // Linux: the MIME type and a hidden entry that opens it
        OsIntegration::Options x;
        x.exePath = QStringLiteral("/opt/octomx/bin/octomx");
        x.configHome = m_dir.filePath(QStringLiteral("xdg/config"));
        x.dataHome = m_dir.filePath(QStringLiteral("xdg/data"));
        x.runXdgTools = false;
        std::unique_ptr<OsIntegration> xdg(OsIntegration::createXdg(x));
        QVERIFY(xdg->registerThemeFiles());
        QVERIFY(fileBytes(x.dataHome + QStringLiteral("/mime/packages/octomx-theme.xml")).contains("*.octotheme"));
        QVERIFY(fileBytes(x.dataHome + QStringLiteral("/applications/octomx-theme.desktop")).contains("MimeType=application/x-octomx-theme;"));
    }

    void cleanupTestCase()
    {
        Colors::setSystemSchemeOverride(-1);
    }
};

QTEST_MAIN(TstThemes)
#include "tst_themes.moc"

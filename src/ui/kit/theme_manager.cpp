// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: [theme-1] the theme in use and the themes the user has, see theme_manager.h.
#include "ui/kit/theme_manager.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QDirIterator>
#include <QtCore/QRegularExpression>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QSaveFile>
#include <QtCore/QTimer>
#include <QtGui/QFontDatabase>
#include <QtGui/QPainter>
#include <QtGui/QPaintEvent>
#include <QtGui/QGuiApplication>
#include <QtGui/QStyleHints>
#include <QtWidgets/QApplication>
#include <QtWidgets/QStyle>
#include <QtWidgets/QToolTip>
#include <QtWidgets/QWidget>

#include "mx/log_text.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/kit/classic_style.h"
#include "ui/kit/colors.h"
#include "ui/kit/draw.h"
#include "ui/kit/scale.h"
#include "ui/kit/sound.h"
#include "ui/kit/theme.h"

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace mx::ui::themes {

namespace {

ThemePtr classicTheme()
{
    static const ThemePtr t = [] {
        auto c = std::make_shared<ThemeData>();
        c->id = classicId();
        c->name = QStringLiteral("Classic");
        c->author = QStringLiteral("OctoMX");
        c->version = QStringLiteral("1.0");
        c->madeFor = QStringLiteral("6.00");
        // the same as res/themes/classic/theme.ini (tst_themes checks it)
        c->description = QStringLiteral("The classic look: gray Windows 2000 chrome and black lists with coloured text.");
        c->variant = QStringLiteral("dark");
        c->builtin = true;
        return ThemePtr(c);
    }();
    return t;
}

ThemePtr &current()
{
    static ThemePtr t = classicTheme();
    return t;
}

int g_generation = 0;

QString schemaDefault(const QString &key)
{
    for (const SettingDef &d : settingsSchema())
        if (d.key == key)
            return d.defaultValue.toString();
    return QString();
}

bool sameValue(const QString &key, const QString &a, const QString &b)
{
    if (key.startsWith(QLatin1String("colors/")))
        return QColor(a) == QColor(b);
    return a.trimmed() == b.trimmed();
}

QString builtinPath(const QString &id)
{
    return QStringLiteral(":/mx/themes/%1.%2").arg(id, QLatin1String(kExtension));
}

} // namespace

const ThemeData &look()
{
    return *current();
}

const Shape &shape()
{
    return current()->shape;
}

const Picture &picture(Area a)
{
    static const Picture none;
    const auto it = current()->pictures.constFind(int(a));
    return it == current()->pictures.constEnd() ? none : *it;
}

int generation()
{
    return g_generation;
}

namespace {
class PictureFilter : public QObject {
public:
    PictureFilter(QWidget *w, Area a, std::function<QRect()> where) : QObject(w), m_area(a), m_where(std::move(where))
    {
        connect(Manager::instance(), &Manager::changed, w, qOverload<>(&QWidget::update));
    }
    bool eventFilter(QObject *o, QEvent *e) override
    {
        // the widget's own background is filled before the paint event, its children paint after it
        if (e->type() == QEvent::Paint) {
            const Picture &pic = picture(m_area);
            if (!pic.isNull()) {
                auto *w = static_cast<QWidget *>(o);
                QPainter p(w);
                const QRect r = m_where();
                p.setClipRect(r.intersected(static_cast<QPaintEvent *>(e)->rect()));
                draw::picture(&p, r, pic);
            }
        }
        return false;
    }

private:
    Area m_area;
    std::function<QRect()> m_where;
};
} // namespace

QImage previewOf(const ThemeData &t, const QSize &size)
{
    QImage img(size, QImage::Format_ARGB32_Premultiplied);
    if (size.isEmpty())
        return img;
    if (!t.preview.isNull()) {
        img.fill(t.chromeColor(QStringLiteral("face")));
        QPainter p(&img);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        const QImage s = t.preview.scaled(size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        p.drawImage((size.width() - s.width()) / 2, (size.height() - s.height()) / 2, s);
        return img;
    }
    // a sample window: page buttons, a list with a selected row and coloured states, the news bar
    const auto ch = [&t](const char *k) { return t.chromeColor(QLatin1String(k)); };
    const auto co = [&t](QLatin1StringView k) { return t.color(QString(k)); };
    const bool fl = t.shape.flat;
    const int W = size.width(), H = size.height();
    const double u = H / 100.0;   // the sample is drawn for 100 px high
    const int rad = fl ? qRound(t.shape.radius * u) : 0;
    img.fill(ch("face"));
    QPainter p(&img);
    auto box = [&](const QRect &r, const QColor &fill, bool sunken) {
        if (fl) {
            draw::panel(&p, r, fill, ch("border"), rad, qMax(1, qRound(t.shape.border * u * 0.7)));
            return;
        }
        p.fillRect(r, fill);
        draw::edge(&p, r, sunken ? ch("shadow") : ch("light"), sunken ? ch("light") : ch("darkShadow"));
    };
    const int m = qMax(2, qRound(4 * u));
    // the news bar and three page buttons
    const int bh = qRound(14 * u);
    box(QRect(m, m, W * 5 / 10, bh), co(keys::colors::NewsBackground), true);
    p.setPen(co(keys::colors::NewsText));
    QFont f(QStringLiteral("Sans"));
    f.setPixelSize(qMax(6, qRound(8 * u)));
    p.setFont(f);
    p.drawText(QRect(m + m, m, W * 5 / 10 - 2 * m, bh), Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("OctoMX"));
    const int bw = (W - W * 5 / 10 - 4 * m) / 3;
    for (int i = 0; i < 3; ++i)
        box(QRect(W * 5 / 10 + 2 * m + i * (bw + m / 2), m, bw - m / 2, bh), i == 1 ? ch("selectedTab") : ch("button"), false);
    // the list: a header, rows of states
    const QRect list(m, m * 2 + bh, W - 2 * m, H - m * 3 - bh);
    box(list, co(keys::colors::ListBackground), true);
    const QRect in = list.adjusted(2, 2, -2, -2);
    const int hh = qRound(11 * u);
    p.fillRect(QRect(in.left(), in.top(), in.width(), hh), ch("face"));
    p.fillRect(QRect(in.left(), in.top() + hh - 1, in.width(), 1), fl ? ch("border") : ch("shadow"));
    const QLatin1StringView rows[] = {keys::colors::TransferActive, keys::colors::ListText, keys::colors::TransferQueued,
                                      keys::colors::TransferComplete, keys::colors::TransferError, keys::colors::PartialText};
    const int rh = qMax(4, qRound(10 * u) + qRound(t.shape.rowPadding * u));
    int y = in.top() + hh + 1;
    for (int i = 0; i < 6 && y + rh <= in.bottom(); ++i, y += rh) {
        const bool sel = i == 1;
        if (sel)
            p.fillRect(QRect(in.left(), y, in.width(), rh), co(keys::colors::ListSelectedBackground));
        const QColor c = sel ? co(keys::colors::ListSelectedText) : co(rows[i]);
        // text as short bars: no font differences between systems
        const int th = qMax(2, rh * 4 / 10);
        p.fillRect(QRect(in.left() + m, y + (rh - th) / 2, in.width() * (3 + (i * 7) % 4) / 10, th), c);
        p.fillRect(QRect(in.left() + in.width() * 7 / 10, y + (rh - th) / 2, in.width() / 6, th), c);
    }
    // a scroll bar
    const int sw = qMax(3, qRound((t.shape.thinScrollBar ? 6 : 9) * u));
    const QRect sb(in.right() - sw + 1, in.top() + hh, sw, in.height() - hh);
    p.fillRect(sb, t.shape.thinScrollBar ? ch("scrollTrack") : ch("scrollTrack"));
    const QRect thumb(sb.left() + (t.shape.thinScrollBar ? 1 : 0), sb.top() + sb.height() / 6, sb.width() - (t.shape.thinScrollBar ? 2 : 0), sb.height() / 3);
    if (t.shape.thinScrollBar)
        draw::panel(&p, thumb, ch("scrollThumb"), QColor(), thumb.width() / 2, 0);
    else
        box(thumb, ch("scrollThumb"), false);
    return img;
}

void paintPictureOn(QWidget *w, Area a, std::function<QRect()> where)
{
    if (w)
        w->installEventFilter(new PictureFilter(w, a, std::move(where)));
}

QStringList builtinIds()
{
    return {QStringLiteral("classic"), QStringLiteral("classic-light"), QStringLiteral("modern-dark"), QStringLiteral("modern-light")};
}

QString resolveFamily(const QString &family)
{
    if (family.trimmed().compare(QLatin1String("@system"), Qt::CaseInsensitive) != 0)
        return family.trimmed();
    if (qobject_cast<QGuiApplication *>(QCoreApplication::instance()))
        return QFontDatabase::systemFont(QFontDatabase::GeneralFont).family();
    return QStringLiteral("Sans Serif");
}

// ------------------------------------------------------------------------------------ Manager

namespace {
// --theme <file>: the values lent to Colors / Fonts for this run (key -> value)
QHash<QString, QString> &lent()
{
    static QHash<QString, QString> l;
    return l;
}

// what makes one file different from another at the same path: the device and file number (a file
// swapped in by a rename has another), size, modification and change times (the change time cannot be set
// back by a program)
QString identityOf(const QString &path)
{
#ifdef Q_OS_WIN
    if (isDeviceName(QFileInfo(path).fileName()))
        return QStringLiteral("device");   // never opened: CreateFileW would open the device
    const std::wstring w = QDir::toNativeSeparators(path).toStdWString();
    HANDLE h = CreateFileW(w.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return QStringLiteral("-");
    BY_HANDLE_FILE_INFORMATION i{};
    const bool ok = GetFileInformationByHandle(h, &i) != 0;
    CloseHandle(h);
    if (!ok)
        return QStringLiteral("-");
    return QStringLiteral("%1.%2.%3.%4.%5.%6.%7")
        .arg(QString::number(i.dwVolumeSerialNumber), QString::number(i.nFileIndexHigh), QString::number(i.nFileIndexLow),
             QString::number(i.nFileSizeHigh), QString::number(i.nFileSizeLow),
             QString::number((quint64(i.ftLastWriteTime.dwHighDateTime) << 32) | i.ftLastWriteTime.dwLowDateTime),
             QString::number((quint64(i.ftCreationTime.dwHighDateTime) << 32) | i.ftCreationTime.dwLowDateTime));
#else
    struct stat st;
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0)
        return QStringLiteral("-");
#if defined(Q_OS_MACOS)
    const qint64 mns = qint64(st.st_mtimespec.tv_sec) * 1000000000 + st.st_mtimespec.tv_nsec;
    const qint64 cns = qint64(st.st_ctimespec.tv_sec) * 1000000000 + st.st_ctimespec.tv_nsec;
#else
    const qint64 mns = qint64(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
    const qint64 cns = qint64(st.st_ctim.tv_sec) * 1000000000 + st.st_ctim.tv_nsec;
#endif
    return QStringLiteral("%1.%2.%3.%4.%5.%6").arg(QString::number(quint64(st.st_dev)), QString::number(quint64(st.st_ino)),
                                                             QString::number(qint64(st.st_size)), QString::number(mns), QString::number(cns),
                                                             QString::number(int(st.st_mode)));
#endif
}

// the identity of a theme file, or of a theme folder and every entry in it (at most a few hundred)
QString stampOf(const QString &path)
{
    if (path.startsWith(QLatin1String(":/")))
        return QStringLiteral("builtin");
    QString s = identityOf(path);
    if (QFileInfo(path).isDir()) {
        QDirIterator it(path, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                        QDirIterator::Subdirectories);
        for (int n = 0; it.hasNext() && n < 2 * limits::kEntries; ++n) {
            const QString f = it.next();
            s += QLatin1Char('|') + f.mid(path.size()) + QLatin1Char(':') + identityOf(f);
        }
    }
    return s;
}

// the previews of the info cache together (576 x 360 x 4 bytes each at most: about 40 themes)
constexpr qint64 kInfoCacheBytes = 32 * 1024 * 1024;

qint64 picturesBytes(const ThemePtr &t)
{
    return t && !t->preview.isNull() ? qint64(t->preview.sizeInBytes()) : 0;
}

// the [theme] part of a theme read in full: no icons, pictures, sounds; the preview made small
ThemePtr infoOf(const ThemePtr &t)
{
    if (!t)
        return t;
    auto i = std::make_shared<ThemeData>();
    i->id = t->id;
    i->name = t->name;
    i->author = t->author;
    i->version = t->version;
    i->description = t->description;
    i->madeFor = t->madeFor;
    i->variant = t->variant;
    i->path = t->path;
    i->builtin = t->builtin;
    i->colors = t->colors;     // a preview drawn from the colours and the shape needs them
    i->chrome = t->chrome;
    i->shape = t->shape;
    i->fontNormal = t->fontNormal;
    i->fontDynamic = t->fontDynamic;
    i->fontLarge = t->fontLarge;
    i->antialias = t->antialias;
    i->format = t->format;
    i->warnings = t->warnings;
    i->preview = t->preview;
    if (i->preview.width() > limits::kInfoPreviewWidth || i->preview.height() > limits::kInfoPreviewHeight)
        i->preview = i->preview.scaled(limits::kInfoPreviewWidth, limits::kInfoPreviewHeight, Qt::KeepAspectRatio,
                                       Qt::SmoothTransformation);
    return i;
}

// the values a theme gives the settings, without anything else (what a --theme run keeps of the stored one)
ThemePtr valuesOf(const ThemePtr &t)
{
    auto v = std::make_shared<ThemeData>();
    v->id = t->id;
    v->name = t->name;
    v->variant = t->variant;
    v->colors = t->colors;
    v->fontNormal = t->fontNormal;
    v->fontDynamic = t->fontDynamic;
    v->fontLarge = t->fontLarge;
    return v;
}
} // namespace

QString temporaryValue(const QString &key)
{
    return lent().value(key);
}

Manager::Manager(QObject *parent) : QObject(parent) {}

Manager *Manager::instance()
{
    static Manager *m = new Manager;
    return m;
}

void Manager::setProfileDir(const QString &dir)
{
    if (dir != m_profileDir) {
        m_infoCache.clear();
        m_infoUsed.clear();
        m_fullPath.clear();
        m_full = Cached();
    }
    m_profileDir = dir;
    sound::setThemeSoundDir(dir.isEmpty() ? QString() : QDir(dir).filePath(QStringLiteral("theme-sounds")));
}

QString Manager::themesDir() const
{
    return m_profileDir.isEmpty() ? QString() : QDir(m_profileDir).filePath(QStringLiteral("themes"));
}

QStringList Manager::overlayKeys()
{
    QStringList k = Colors::knownKeys();
    k << QString(keys::ui::FontNormal) << QString(keys::ui::FontDynamic) << QString(keys::ui::FontLarge);
    return k;
}

QString Manager::themeValue(const ThemeData &t, const QString &key)
{
    if (key.startsWith(QLatin1String("colors/")))
        return t.color(key).name();
    const QString v = key == QLatin1String(keys::ui::FontNormal)    ? t.fontNormal
                      : key == QLatin1String(keys::ui::FontDynamic) ? t.fontDynamic
                      : key == QLatin1String(keys::ui::FontLarge)   ? t.fontLarge
                                                                    : QString();
    return v.isEmpty() ? schemaDefault(key) : v;
}

QString Manager::chosenId() const
{
    if (!m_settings)
        return classicId();
    const QString id = m_settings->s(QString(keys::ui::Theme)).trimmed();
    return id.isEmpty() ? classicId() : id;
}

QString Manager::appliedId() const
{
    return m_theme ? m_theme->id : classicId();
}

QString Manager::resolve(const QString &id)
{
    if (id == QLatin1String("system"))
        return Colors::systemScheme() == 1 ? QStringLiteral("classic-light") : classicId();
    return id;
}

QString Manager::installedPath(const QString &id) const
{
    // a reserved id ("system", a built-in one, a device name of Windows) is never an installed theme
    static const QRegularExpression idRe(QStringLiteral("^[a-z0-9][a-z0-9-]{0,39}(-user)?(-[0-9]{1,3})?$"));
    if (themesDir().isEmpty() || !idRe.match(id).hasMatch() || isReservedId(id))
        return QString();
    const QDir d(themesDir());
    const QString file = d.filePath(id + QLatin1Char('.') + QLatin1String(kExtension));
    if (QFileInfo(file).isFile())
        return file;
    const QString folder = d.filePath(id);
    if (QFileInfo(QDir(folder).filePath(QLatin1String(kManifest))).isFile())
        return folder;
    return QString();
}

bool Manager::isInstalled(const QString &id) const
{
    return !builtinIds().contains(id) && !installedPath(id).isEmpty();
}

namespace {
// the built-in themes' names and descriptions in the user's language (theme.ini holds the English ones)
ThemePtr translated(const ThemePtr &t)
{
    static const struct { const char *id, *name, *description; } texts[] = {
        {"classic", QT_TRANSLATE_NOOP("mx::ui::themes", "Classic"),
         QT_TRANSLATE_NOOP("mx::ui::themes", "The classic look: gray Windows 2000 chrome and black lists with coloured text.")},
        {"classic-light", QT_TRANSLATE_NOOP("mx::ui::themes", "Classic Light"),
         QT_TRANSLATE_NOOP("mx::ui::themes", "The classic chrome with white lists and dark text.")},
        {"modern-dark", QT_TRANSLATE_NOOP("mx::ui::themes", "Modern Dark"),
         QT_TRANSLATE_NOOP("mx::ui::themes", "Flat and dark: round corners, thin scroll bars, the system font with smooth edges.")},
        {"modern-light", QT_TRANSLATE_NOOP("mx::ui::themes", "Modern Light"),
         QT_TRANSLATE_NOOP("mx::ui::themes", "Flat and light: round corners, thin scroll bars, white lists, the system font with smooth edges.")},
    };
    if (!t)
        return t;
    for (const auto &x : texts) {
        if (t->id != QLatin1String(x.id) || t->name != QLatin1String(x.name))
            continue;
        const QString n = QCoreApplication::translate("mx::ui::themes", x.name);
        const QString d = QCoreApplication::translate("mx::ui::themes", x.description);
        if (n == t->name && d == t->description)
            return t;
        auto m = std::make_shared<ThemeData>(*t);
        m->name = n;
        if (t->description == QLatin1String(x.description))
            m->description = d;
        return m;
    }
    return t;
}
} // namespace

void Manager::cacheInfo(const QString &path, const QString &stamp, const ThemePtr &t, const QString &error) const
{
    m_infoCache.insert(path, Cached{stamp, infoOf(t), error});
    m_infoUsed.insert(path, ++m_infoClock);
    // the previews together stay within kInfoCacheBytes: the least recently used go
    qint64 total = 0;
    for (const auto &c : std::as_const(m_infoCache))
        total += picturesBytes(c.theme);
    while (total > kInfoCacheBytes && m_infoCache.size() > 1) {
        QString oldest;
        quint64 when = ~quint64(0);
        for (auto it = m_infoUsed.cbegin(); it != m_infoUsed.cend(); ++it)
            if (it.key() != path && it.value() < when) {
                when = it.value();
                oldest = it.key();
            }
        if (oldest.isEmpty())
            break;
        total -= picturesBytes(m_infoCache.value(oldest).theme);
        m_infoCache.remove(oldest);
        m_infoUsed.remove(oldest);
    }
}

ThemePtr Manager::readCached(const QString &path, bool infoOnly, QString *error) const
{
    const QString stamp = stampOf(path);
    if (infoOnly) {
        const auto it = m_infoCache.constFind(path);
        if (it != m_infoCache.constEnd() && it->stamp == stamp) {
            m_infoUsed.insert(path, ++m_infoClock);
            *error = it->error;
            return it->theme;
        }
    }
    if (m_fullPath == path && m_full.stamp == stamp) {
        *error = m_full.error;
        return infoOnly ? infoOf(m_full.theme) : m_full.theme;
    }
    ++m_readCount;
    QString why;
    const ThemePtr t = infoOnly ? readThemeInfo(path, &why) : readTheme(path, &why);
    cacheInfo(path, stamp, t, why);
    if (!infoOnly) {
        // one theme read in full is kept (Apply after selecting it, Use after installing it)
        m_fullPath = path;
        m_full = Cached{stamp, t, why};
    }
    *error = why;
    return infoOnly ? m_infoCache.value(path).theme : t;
}

ThemePtr Manager::load(const QString &id, QString *error) const
{
    if (id == classicId())
        return translated(classicTheme());
    ThemePtr t;
    bool builtin = false;
    if (builtinIds().contains(id)) {
        t = readCached(builtinPath(id), false, error);
        builtin = true;
    } else {
        const QString path = installedPath(id);
        if (path.isEmpty()) {
            *error = tr("The theme %1 is not installed.").arg(plainText(id, limits::kShownName));
            return nullptr;
        }
        t = readCached(path, false, error);
    }
    if (!t)
        return nullptr;
    auto m = std::make_shared<ThemeData>(*t);
    m->id = id;
    m->builtin = builtin;
    return builtin ? translated(m) : m;
}

ThemePtr Manager::info(const QString &id, QString *error) const
{
    if (id == classicId())
        return translated(classicTheme());
    const bool builtin = builtinIds().contains(id);
    const QString path = builtin ? builtinPath(id) : installedPath(id);
    if (path.isEmpty()) {
        *error = tr("The theme %1 is not installed.").arg(plainText(id, limits::kShownName));
        return nullptr;
    }
    const ThemePtr t = readCached(path, true, error);
    if (!t)
        return nullptr;
    auto m = std::make_shared<ThemeData>(*t);
    m->id = id;
    m->builtin = builtin;
    return builtin ? translated(m) : m;
}

QList<Entry> Manager::available() const
{
    QList<Entry> out;
    for (const QString &id : builtinIds()) {
        Entry e;
        e.id = id;
        e.builtin = true;
        if (id == classicId()) {
            e.info = classicTheme();
        } else if (ThemePtr t = readCached(builtinPath(id), true, &e.error)) {
            auto m = std::make_shared<ThemeData>(*t);
            m->id = id;
            m->builtin = true;
            e.info = m;
        }
        e.info = translated(e.info);
        out << e;
    }
    QList<Entry> installed;
    if (!themesDir().isEmpty()) {
        const QDir d(themesDir());
        for (const QFileInfo &fi : d.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            QString id;
            if (fi.isFile() && fi.suffix() == QLatin1String(kExtension))
                id = fi.completeBaseName();
            else if (fi.isDir() && QFileInfo(QDir(fi.filePath()).filePath(QLatin1String(kManifest))).isFile())
                id = fi.fileName();
            if (id.isEmpty() || installedPath(id) != fi.filePath())
                continue;
            Entry e;
            e.id = id;
            e.info = readCached(fi.filePath(), true, &e.error);
            installed << e;
        }
    }
    std::sort(installed.begin(), installed.end(), [](const Entry &a, const Entry &b) {
        const QString na = a.info ? a.info->name : a.id, nb = b.info ? b.info->name : b.id;
        return na.compare(nb, Qt::CaseInsensitive) < 0;
    });
    return out + installed;
}

// ------------------------------------------------------------------------------- settings model

QStringList Manager::ownKeys() const
{
    if (!m_settings)
        return {};
    QStringList own = m_settings->sl(QString(keys::ui::ThemeOwn));
    const QStringList known = overlayKeys();
    own.erase(std::remove_if(own.begin(), own.end(), [&known](const QString &k) { return !known.contains(k); }), own.end());
    own.removeDuplicates();
    return own;
}

void Manager::setOwn(const QStringList &keys)
{
    if (!m_settings)
        return;
    QStringList sorted = keys;
    sorted.removeDuplicates();
    sorted.sort();
    const bool was = m_busy;
    m_busy = true;
    m_settings->setValue(QString(keys::ui::ThemeOwn), sorted);
    m_busy = was;
}

void Manager::lendValues()
{
    lent().clear();
    if (!m_override || !m_theme)
        return;
    const QStringList own = ownKeys();
    for (const QString &k : overlayKeys())
        if (!own.contains(k))
            lent().insert(k, themeValue(*m_theme, k));
}

void Manager::migrate()
{
    if (!m_settings || !m_settings->s(QString(keys::ui::ThemeApplied)).isEmpty())
        return;
    // a profile from before 6.00 (or a new one): the colours were made for the dark or the light list
    // scheme (colors/themeApplied, "dark" when it was never written; the table nearer to the colours
    // wins, a tie goes to the one recorded), ui/colorTheme said which one the user wanted
    const auto differing = [this](const ThemePtr &base) {
        QStringList own;
        for (const QString &k : overlayKeys())
            if (!sameValue(k, m_settings->s(k), themeValue(base ? *base : *classicTheme(), k)))
                own << k;
        return own;
    };
    QString why;
    const QString applied = m_settings->s(QString(keys::colors::ThemeApplied));
    const QString recorded = applied == QLatin1String("light") ? QStringLiteral("classic-light") : classicId();
    const QString other = applied == QLatin1String("light") ? classicId() : QStringLiteral("classic-light");
    QString baseId = recorded;
    QStringList own = differing(load(recorded, &why));
    const QStringList ownOther = differing(load(other, &why));
    if (ownOther.size() < own.size()) {
        baseId = other;
        own = ownOther;
    }
    const QString legacy = m_settings->s(QString(keys::ui::ColorTheme));
    QString chosen = legacy == QLatin1String("light") ? QStringLiteral("classic-light")
                     : legacy == QLatin1String("system") ? QStringLiteral("system")
                                                         : classicId();
    // a theme named before the first start (a prepared profile, an administrator's settings file) stays
    const QString named = m_settings->s(QString(keys::ui::Theme));
    if (!named.isEmpty() && named != classicId())
        chosen = named;
    // the old rule, once (above): a value that differs from the table the colours were made for is the
    // user's own
    m_busy = true;
    setOwn(own);
    m_settings->setValue(QString(keys::ui::ThemeApplied), baseId);
    m_settings->setValue(QString(keys::ui::Theme), chosen);
    m_busy = false;
    qInfo("octomx: themes: profile set up (theme %s, colours made for %s, %d colours and fonts of your own kept)",
          qUtf8Printable(mx::userText(chosen)), qUtf8Printable(baseId), int(own.size()));
}

void Manager::attach(mx::Settings *s)
{
    static bool hinted = false;
    if (!hinted) {
        if (auto *app = qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
            hinted = true;
            connect(app->styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
                if (chosenId() == QLatin1String("system"))
                    QTimer::singleShot(0, this, &Manager::follow);
            });
        }
    }
    if (m_conn)
        disconnect(m_conn);
    m_settings = s;
    m_override = false;
    m_stored.reset();
    lent().clear();
    if (!s) {
        QString why;
        applyTheme(classicTheme(), false, &why);
        return;
    }
    connect(s, &QObject::destroyed, this, [this, s] {
        if (m_settings == s)
            m_settings = nullptr;
    });
    migrate();
    m_conn = connect(s, &mx::Settings::changed, this, [this](const QString &key, const QVariant &v) {
        if (m_busy)
            return;
        if (key == QLatin1String(keys::ui::Theme)) {
            // queued: never rewrite settings inside a changed(). In a --theme <file> run a theme chosen in
            // Settings ends the trial (the same as choosing it on the Themes page)
            QTimer::singleShot(0, this, [this] {
                QString why;
                if (!m_override)
                    follow();
                else if (chosenId() != m_trialChosen && !choose(chosenId(), &why))
                    qWarning("octomx: themes: %s", qUtf8Printable(mx::userText(why)));
            });
        } else if (key == QLatin1String(keys::colors::ThemeApplied)) {
            // the colours were reset to their defaults (the bookkeeping of 5.x went with them): the
            // defaults of a theme are its own colours
            QTimer::singleShot(0, this, [this] {
                if (m_settings && m_theme && m_settings->s(QString(keys::colors::ThemeApplied)) != storedTheme().variant)
                    resetToTheme(true);
            });
        } else if (key == QLatin1String(keys::ui::ColorTheme)) {
            // the legacy alias (5.x menus, scripts): dark / light / system choose the classic themes
            const QString t = v.toString();
            const QString id = t == QLatin1String("light") ? QStringLiteral("classic-light")
                               : t == QLatin1String("system") ? QStringLiteral("system")
                                                              : classicId();
            QTimer::singleShot(0, this, [this, id] {
                if (m_settings && chosenId() != id)
                    m_settings->setValue(QString(keys::ui::Theme), id);
            });
        } else if (overlayKeys().contains(key)) {
            // a colour or font set by the user (Settings, a script, an import): from now on the user's own
            QStringList own = ownKeys();
            if (!own.contains(key)) {
                own << key;
                setOwn(own);
            }
            if (m_override)
                lent().remove(key);
        }
    });
    const QString start = m_startTheme;
    m_startTheme.clear();
    // "Keep This Theme?" was open when OctoMX ended: the new theme was never kept, the one before comes back
    const QString back = s->s(QString(keys::ui::ThemeToConfirm)).trimmed();
    if (!back.isEmpty()) {
        m_busy = true;
        s->setValue(QString(keys::ui::ThemeToConfirm), QVariant());
        if (start.isEmpty() && back != chosenId()) {
            QString why;
            const ThemePtr was = info(chosenId(), &why);
            const QString wasName = was ? was->name : chosenId();
            s->setValue(QString(keys::ui::Theme), back);
            m_startNotice = tr("OctoMX ended before the theme %1 was kept: the theme you had before is back.")
                                .arg(plainText(wasName, limits::kShownName));
            qInfo("octomx: themes: a theme that was not kept was taken back");
        }
        s->sync();
        m_busy = false;
    }
    if (!start.isEmpty()) {
        QString why;
        if (startWith(start, &why))
            return;
        qWarning("octomx: --theme %s: %s", qUtf8Printable(mx::userText(start)), qUtf8Printable(mx::userText(why)));
    }
    follow();
}

void Manager::setToConfirm(const QString &previousId)
{
    if (!m_settings)
        return;
    m_busy = true;
    m_settings->setValue(QString(keys::ui::ThemeToConfirm), previousId.isEmpty() ? QVariant() : QVariant(previousId));
    m_settings->sync();   // on disk before the question shows: a kill during it must find it
    m_busy = false;
}

QString Manager::takeStartNotice()
{
    const QString n = m_startNotice;
    m_startNotice.clear();
    return n;
}

void Manager::follow()
{
    if (m_override)
        return;
    const QString id = resolve(chosenId());
    if (m_theme && id == m_theme->id && (!m_settings || m_settings->s(QString(keys::ui::ThemeApplied)) == id))
        return;
    QString why;
    ThemePtr t = load(id, &why);
    if (!t) {
        qWarning("octomx: themes: %s Classic is shown.", qUtf8Printable(mx::userText(why)));
        t = classicTheme();
    }
    const bool rewrite = m_settings && m_settings->s(QString(keys::ui::ThemeApplied)) != t->id;
    if (!applyTheme(t, rewrite, &why)) {
        qWarning("octomx: themes: %s", qUtf8Printable(mx::userText(why)));
        if (t != classicTheme())
            applyTheme(classicTheme(), rewrite, &why);
    }
}

bool Manager::startWith(const QString &what, QString *error)
{
    const QFileInfo fi(what);
    if (fi.exists() && (fi.isDir() || fi.suffix() == QLatin1String(kExtension) || fi.fileName() == QLatin1String(kManifest))) {
        ThemePtr t = readTheme(what, error);
        if (!t)
            return false;
        auto m = std::make_shared<ThemeData>(*t);
        m->id = QStringLiteral("file-") + t->id;   // never mistaken for an installed theme of that id
        return show(m, error);
    }
    return choose(what, error);
}

bool Manager::choose(const QString &id, QString *error)
{
    const QString resolved = resolve(id);
    ThemePtr t = load(resolved, error);
    if (!t)
        return false;
    const bool wasOverride = m_override;
    m_override = false;
    m_stored.reset();
    lent().clear();
    const QString before = chosenId();
    if (m_settings) {
        m_busy = true;
        m_settings->setValue(QString(keys::ui::Theme), id);
        m_busy = false;
    }
    const bool rewrite = m_settings && (wasOverride || m_settings->s(QString(keys::ui::ThemeApplied)) != t->id);
    if (!applyTheme(t, rewrite, error)) {
        if (m_settings) {
            m_busy = true;
            m_settings->setValue(QString(keys::ui::Theme), before);
            m_busy = false;
        }
        return false;
    }
    // the legacy alias says dark / light / system (5.x scripts and settings files read it)
    if (m_settings) {
        const QString alias = id == QLatin1String("system") ? id : (t->variant.isEmpty() ? QStringLiteral("dark") : t->variant);
        if (m_settings->s(QString(keys::ui::ColorTheme)) != alias) {
            m_busy = true;
            m_settings->setValue(QString(keys::ui::ColorTheme), alias);
            m_busy = false;
        }
    }
    return true;
}

bool Manager::show(const ThemePtr &t, QString *error)
{
    // for this run only: no setting is written, the theme's colours and fonts are lent. The theme the
    // stored settings are made for stays known (its values only): Reset writes those, never this one's
    if (!m_override) {
        ThemePtr stored = m_theme;
        if (m_settings) {
            const QString recorded = m_settings->s(QString(keys::ui::ThemeApplied)).trimmed();
            const QString id = recorded.isEmpty() ? resolve(chosenId()) : recorded;
            if (!stored || stored->id != id) {
                QString why;
                stored = load(id, &why);
            }
        }
        m_stored = valuesOf(stored ? stored : classicTheme());
        m_trialChosen = chosenId();   // another theme chosen in Settings ends the trial
    }
    m_override = true;
    const ThemePtr before = m_theme;
    m_theme = t;
    lendValues();
    m_theme = before;
    if (!applyTheme(t, false, error)) {
        m_override = false;
        m_stored.reset();
        lent().clear();
        return false;
    }
    Fonts::instance()->refresh();   // the lent fonts (the colours are read again on changed())
    return true;
}

bool Manager::applyTheme(const ThemePtr &t, bool rewrite, QString *error)
{
    Q_UNUSED(error)
    if (!t)
        return false;
    const Shape oldShape = current()->shape;
    const bool first = !m_theme;
    current() = t;
    m_theme = t;
    // the theme on the screen is held by m_theme; the one theme kept read in full goes (going back to
    // Classic gives the memory of the pictures back)
    m_fullPath.clear();
    m_full = Cached();
    ++g_generation;
    ++m_applyCount;
    for (const QString &k : chromeKeys())
        chrome::set(k, t->chromeColor(k));
    setThemeSmoothFonts(t->antialias);
    sound::setThemeSounds(t->sounds);
    // the colours and fonts of Settings > Appearance: the new theme's values, except the user's own
    if (rewrite && m_settings && !m_override) {
        const QStringList own = ownKeys();
        m_busy = true;
        Colors::instance()->setBatch(true);
        const int replaced = writeThemeValues(overlayKeys(), own);
        m_settings->setValue(QString(keys::ui::ThemeApplied), t->id);
        // the legacy keys follow (a 5.x copy started on this profile shows the matching list scheme)
        const QString variant = t->variant == QLatin1String("light") ? QStringLiteral("light") : QStringLiteral("dark");
        m_settings->setValue(QString(keys::colors::ThemeApplied), variant);
        const QString alias = chosenId() == QLatin1String("system") ? QStringLiteral("system") : variant;
        if (m_settings->s(QString(keys::ui::ColorTheme)) != alias)
            m_settings->setValue(QString(keys::ui::ColorTheme), alias);
        Colors::instance()->setBatch(false);
        m_busy = false;
        qInfo("octomx: themes: %s (%d colours and fonts from the theme, %d of your own kept)", qUtf8Printable(mx::userText(t->id)),
              replaced, int(own.size()));
    } else if (!first) {
        qInfo("octomx: themes: %s", qUtf8Printable(mx::userText(t->id)));
    }
    if (!first)
        refreshApplication(oldShape != t->shape);
    emit changed();
    return true;
}

void Manager::refreshApplication(bool styleChanged)
{
    auto *app = qobject_cast<QApplication *>(QCoreApplication::instance());
    Fonts::instance()->refresh();
    if (!app)
        return;
    // the style holds no colours of its own; a new one is made when the shape changed (metrics such as the
    // scroll bar width are asked again by every widget)
    if (styleChanged && app->style() && app->style()->objectName() == QLatin1String("mxclassic"))
        app->setStyle(new ClassicStyle);
    app->setPalette(classicPalette());
    QToolTip::setPalette(classicPalette());
    for (QWidget *w : QApplication::allWidgets())
        w->update();
}

// ------------------------------------------------------------------------- install / remove / export

QString Manager::installTarget(const ThemeData &t, ThemePtr *replaces) const
{
    // the theme's own id, "-user" added where it is reserved; when that is held by an installed theme
    // of another own id, the first free "-2", "-3" ...: only a theme of the same own id is replaced
    const QString base = installedIdFor(t.id);
    for (int n = 1; n < 1000; ++n) {
        const QString candidate = n == 1 ? base : QStringLiteral("%1-%2").arg(base.left(55), QString::number(n));
        if (isReservedId(candidate))
            continue;
        const QString file = QDir(themesDir()).filePath(candidate + QLatin1Char('.') + QLatin1String(kExtension));
        const QString folder = QDir(themesDir()).filePath(candidate);
        if (!QFileInfo::exists(file) && !QFileInfo::exists(folder)) {
            if (replaces)
                replaces->reset();
            return candidate;
        }
        if (!QFileInfo(file).isFile() || QFileInfo(folder).exists())
            continue;   // a folder theme (or something else) holds the name: never written over
        QString why;
        const ThemePtr old = readCached(file, true, &why);
        if (old && old->id == t.id) {
            if (replaces)
                *replaces = old;
            return candidate;
        }
    }
    return QString();
}

bool Manager::installData(const QByteArray &data, const ThemePtr &t, QString *id, QString *error)
{
    if (!t) {
        *error = tr("The theme cannot be installed.");
        return false;
    }
    if (themesDir().isEmpty() || !QDir().mkpath(themesDir())) {
        *error = tr("The themes folder cannot be made.");
        return false;
    }
    // the file name is ours: the theme's id where it is free, with "-user" where it is reserved, a free
    // "-2" ... where another theme holds it
    const QString newId = installTarget(*t, nullptr);
    if (newId.isEmpty()) {
        *error = tr("The themes folder holds too many themes of this name.");
        return false;
    }
    const QString target = QDir(themesDir()).filePath(newId + QLatin1Char('.') + QLatin1String(kExtension));
    QSaveFile out(target);
    if (!out.open(QIODevice::WriteOnly) || out.write(data) != data.size() || !out.commit()) {
        *error = tr("%1 cannot be written.").arg(QDir::toNativeSeparators(target));
        return false;
    }
    // the bytes written are the bytes checked: the theme as read from them is the one used (no new read)
    auto m = std::make_shared<ThemeData>(*t);
    m->path = target;
    const QString stamp = stampOf(target);
    cacheInfo(target, stamp, m, QString());
    m_fullPath = target;   // the one theme kept read in full: "Use it now" applies it without a new read
    m_full = Cached{stamp, m, QString()};
    *id = newId;
    qInfo("octomx: themes: installed %s", qUtf8Printable(mx::userText(newId)));
    emit listChanged();
    if (appliedId() == newId) {   // the theme on the screen was replaced by a newer copy: show it
        m_theme.reset();
        follow();
    }
    return true;
}

bool Manager::install(const QString &file, QString *id, QStringList *warnings, QString *error)
{
    QByteArray data;
    QString why;
    if (QFileInfo(file).isDir()) {
        *error = tr("A theme in a folder is not installed: copy the folder into the themes folder (Open Themes Folder).");
        return false;
    }
    if (!readRegularFile(file, limits::kFileBytes, &data, &why)) {
        *error = tr("The theme %1 cannot be used: %2.").arg(plainText(QFileInfo(file).fileName(), limits::kShownName), why);
        return false;
    }
    const ThemePtr t = readThemeData(data, file, error);
    if (!t)
        return false;
    if (warnings)
        *warnings = t->warnings;
    return installData(data, t, id, error);
}

bool Manager::remove(const QString &id, QString *error)
{
    if (builtinIds().contains(id)) {
        *error = tr("The built-in themes cannot be removed.");
        return false;
    }
    const QString path = installedPath(id);
    if (path.isEmpty()) {
        *error = tr("The theme %1 is not installed.").arg(plainText(id, limits::kShownName));
        return false;
    }
    if (QFileInfo(path).isDir()) {
        *error = tr("%1 is a theme folder: delete the folder yourself if you no longer need it (Open Themes Folder).")
                     .arg(QDir::toNativeSeparators(path));
        return false;
    }
    if (appliedId() == id || chosenId() == id) {
        QString why;
        if (!choose(classicId(), &why)) {
            *error = why;
            return false;
        }
    }
    if (!QFile::remove(path)) {
        *error = tr("%1 cannot be deleted.").arg(QDir::toNativeSeparators(path));
        return false;
    }
    m_infoCache.remove(path);
    m_infoUsed.remove(path);
    if (m_fullPath == path) {
        m_fullPath.clear();
        m_full = Cached();
    }
    qInfo("octomx: themes: removed %s", qUtf8Printable(mx::userText(id)));
    emit listChanged();
    return true;
}

bool Manager::exportLook(const QString &file, const QString &name, const QString &author, QString *error) const
{
    ThemeData t = m_theme ? *m_theme : *classicTheme();
    t.name = name.simplified().left(60);
    if (t.name.isEmpty())
        t.name = tr("My Look");
    t.id = idFromName(t.name);
    t.author = author.simplified().left(60);
    t.version = QStringLiteral("1.0");
    t.madeFor = QCoreApplication::applicationVersion();
    t.description = tr("Made with Export Current Look As Theme from %1.").arg(m_theme ? m_theme->name : QStringLiteral("Classic"));
    t.builtin = false;
    t.warnings.clear();
    // the colours and fonts as they are now: the theme's with the user's own on top
    t.colors.clear();
    for (const QString &k : Colors::knownKeys()) {
        const QColor c = Colors::instance()->get(k);
        if (c != Colors::specDefault(k))
            t.colors.insert(k, c);
    }
    if (m_settings) {
        auto font = [this](QLatin1StringView k) {
            const QString key(k);
            const QString lentValue = temporaryValue(key);
            const QString v = lentValue.isEmpty() ? m_settings->s(key).trimmed() : lentValue;
            return v == schemaDefault(key) ? QString() : v;
        };
        t.fontNormal = font(keys::ui::FontNormal);
        t.fontDynamic = font(keys::ui::FontDynamic);
        t.fontLarge = font(keys::ui::FontLarge);
    }
    t.chrome.clear();
    for (const QString &k : chromeKeys())
        if (m_theme && m_theme->chrome.contains(k))
            t.chrome.insert(k, m_theme->chrome.value(k));
    // a preview: the main window as it looks now
    if (qobject_cast<QApplication *>(QCoreApplication::instance())) {
        for (QWidget *w : QApplication::topLevelWidgets())
            if (w->isVisible() && w->inherits("mx::ui::MainWindow")) {
                const QImage shot = w->grab().toImage();
                t.preview = shot.width() > 480 ? shot.scaledToWidth(480, Qt::SmoothTransformation) : shot;
                break;
            }
    }
    return writeTheme(t, file, error);
}

const ThemeData &Manager::storedTheme() const
{
    if (m_override)
        return m_stored ? *m_stored : *classicTheme();
    return m_theme ? *m_theme : *classicTheme();
}

QString Manager::storedThemeName() const
{
    const ThemeData &t = storedTheme();
    if (t.id == classicId())
        return translated(classicTheme())->name;
    QString why;
    const ThemePtr i = info(t.id, &why);
    return i ? i->name : t.name;
}

int Manager::writeThemeValues(const QStringList &keysToWrite, const QStringList &own)
{
    // the values of the theme the stored settings are made for: never those of a --theme <file> run
    const ThemeData &t = storedTheme();
    int written = 0;
    for (const QString &k : keysToWrite) {
        if (own.contains(k))
            continue;
        const QString v = themeValue(t, k);
        // the schema's default where the theme's value is the default (the setting is then stored as unset)
        if (sameValue(k, v, schemaDefault(k))) {
            if (!sameValue(k, m_settings->s(k), v))
                m_settings->setValue(k, QVariant());
        } else if (!sameValue(k, m_settings->s(k), v)) {
            m_settings->setValue(k, v);
        }
        ++written;
    }
    return written;
}

bool Manager::resetKey(const QString &key)
{
    if (!overlayKeys().contains(key))
        return false;
    if (!m_settings)
        return true;
    QStringList own = ownKeys();
    own.removeAll(key);
    m_busy = true;
    setOwn(own);
    writeThemeValues({key}, own);
    m_busy = false;
    if (m_override) {
        lendValues();   // the screen keeps showing the trial theme's value
        emit changed();
    }
    return true;
}

void Manager::resetToTheme(bool coloursOnly)
{
    if (!m_settings)
        return;
    const ThemeData &t = storedTheme();
    m_busy = true;
    Colors::instance()->setBatch(true);
    QStringList own = ownKeys();
    QStringList reset;
    for (const QString &k : overlayKeys())
        if (!coloursOnly || k.startsWith(QLatin1String("colors/"))) {
            own.removeAll(k);
            reset << k;
        }
    setOwn(own);
    writeThemeValues(reset, own);
    m_settings->setValue(QString(keys::colors::ThemeApplied), t.variant == QLatin1String("light") ? QStringLiteral("light") : QStringLiteral("dark"));
    Colors::instance()->setBatch(false);
    m_busy = false;
    qInfo("octomx: themes: your own colours and fonts were reset to the theme %s", qUtf8Printable(mx::userText(t.id)));
    if (m_override) {
        lendValues();   // the screen keeps showing the trial theme
        Fonts::instance()->refresh();
        emit changed();
    }
}

} // namespace mx::ui::themes

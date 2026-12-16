// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/os_integration.h"
#include "mx/child_process.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QLibrary>
#include <QtCore/QOperatingSystemVersion>
#include <QtCore/QPointer>
#include <QtCore/QProcess>
#include <QtCore/QSaveFile>
#include <QtCore/QSettings>
#include <QtCore/QStandardPaths>
#include <QtCore/QTextStream>
#include <QtCore/QUrl>
#include <QtGui/QDesktopServices>

#include <memory>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shlwapi.h>
#include <shobjidl.h>
#endif

#include "mx/log_text.h"
#include "mx/services.h"
#include "mx/settings_keys.h"

namespace mx::ui {

using namespace mx::keys;

namespace {

const char kAppName[] = "OctoMX";
const char kDesktopId[] = "octomx.desktop";
const char kTorrentClass[] = "OctoMX.torrent";
// [ren-1] the legacy names that copies installed before 5.0 registered (identifiers kept for
// compatibility): moved to the names above at start, only where they point at this copy
const char kLegacyRunValue[] = "WinMX NG";            // the Windows Run value
const char kLegacyDesktopId[] = "winmx-ng.desktop";   // autostart and application entry (Linux)
const char kLegacyTorrentClass[] = "WinMXNG.torrent"; // HKCU\Software\Classes
const char kLegacyIconName[] = "winmx";               // hicolor/*/apps/winmx.png of the legacy menu entry
const QStringList kLegacyExeNames = {QStringLiteral("winmx.exe"), QStringLiteral("winmx")};
const QStringList kExeNames = {QStringLiteral("octomx.exe"), QStringLiteral("octomx")};

// the program file of a command line or Exec= value: the first token, quotes removed
QString firstToken(const QString &cmd)
{
    const QString c = cmd.trimmed();
    if (c.startsWith(QLatin1Char('"'))) {
        QString out;
        for (int i = 1; i < c.size(); ++i) {
            if (c[i] == QLatin1Char('\\') && i + 1 < c.size() && (c[i + 1] == QLatin1Char('"') || c[i + 1] == QLatin1Char('\\'))) {
                out += c[++i];
                continue;
            }
            if (c[i] == QLatin1Char('"'))
                break;
            out += c[i];
        }
        return out;
    }
    return c.section(QLatin1Char(' '), 0, 0);
}

// does this command start a program file of ours (old or new name) in this program's folder? The
// folder is the one of exePath, or its parent when that is the "bin" folder of a Linux package
// (whose start script sits at the top)
bool pointsHere(const QString &cmd, const QString &exePath)
{
    // (both separators on every platform: the registry layout is tested on Linux too)
    const QString prog = QString(firstToken(cmd)).replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (prog.isEmpty())
        return false;
    const QFileInfo target(prog);
    const QString name = target.fileName();
    bool ours = false;
    for (const QString &n : kLegacyExeNames + kExeNames)
        ours = ours || name.compare(n, Qt::CaseInsensitive) == 0;
    if (!ours)
        return false;
#ifdef Q_OS_WIN
    const Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    const Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
    const QString dir = QDir::cleanPath(target.absolutePath());
    const QString exeDir = QDir::cleanPath(QFileInfo(QString(exePath).replace(QLatin1Char('\\'), QLatin1Char('/'))).absolutePath());
    if (dir.compare(exeDir, cs) == 0)
        return true;
    return QFileInfo(exeDir).fileName() == QLatin1String("bin") && dir.compare(QDir::cleanPath(exeDir + QStringLiteral("/..")), cs) == 0;
}

QString readText(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly | QIODevice::Text) ? QString::fromUtf8(f.readAll()) : QString();
}

QString desktopValue(const QString &text, const QString &key)
{
    for (const QString &line : text.split(QLatin1Char('\n')))
        if (line.startsWith(key + QLatin1Char('=')))
            return line.mid(key.size() + 1).trimmed();
    return QString();
}

QString quoteArg(const QString &a)
{
    if (a.isEmpty() || a.contains(QLatin1Char(' ')) || a.contains(QLatin1Char('\t')) || a.contains(QLatin1Char('"')))
        return QLatin1Char('"') + QString(a).replace(QLatin1Char('"'), QStringLiteral("\\\"")) + QLatin1Char('"');
    return a;
}

QString assocKey(OsIntegration::Assoc a)
{
    switch (a) {
    case OsIntegration::Assoc::Magnet: return QString(misc::AssociateMagnet);
    case OsIntegration::Assoc::Ed2k: return QString(misc::AssociateEd2k);
    case OsIntegration::Assoc::Torrent: return QString(misc::AssociateTorrent);
    }
    return QString();
}

const OsIntegration::Assoc kAllAssoc[] = {OsIntegration::Assoc::Magnet, OsIntegration::Assoc::Ed2k, OsIntegration::Assoc::Torrent};

// ======================================================================================= XDG

class XdgOsIntegration : public OsIntegration {
public:
    explicit XdgOsIntegration(const Options &o, QObject *parent) : OsIntegration(parent)
    {
        options = o;
        m_redirected = !o.configHome.isEmpty() || !o.dataHome.isEmpty();
        if (options.configHome.isEmpty())
            options.configHome = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
        if (options.dataHome.isEmpty())
            options.dataHome = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
        // [iss-7] the system folders and desktop names, as xdg-mime and GLib read them
        auto envList = [](const char *var, const QString &fallback) {
            const QString v = qEnvironmentVariable(var);
            return (v.isEmpty() ? fallback : v).split(QLatin1Char(':'), Qt::SkipEmptyParts);
        };
        if (options.configDirs.isEmpty())
            options.configDirs = envList("XDG_CONFIG_DIRS", QStringLiteral("/etc/xdg"));
        if (options.dataDirs.isEmpty())
            options.dataDirs = envList("XDG_DATA_DIRS", QStringLiteral("/usr/local/share:/usr/share"));
        if (!options.desktopsSet)
            options.desktops = envList("XDG_CURRENT_DESKTOP", QString());
        for (QString &d : options.desktops)
            d = d.toLower();
    }
    QString backendName() const override { return m_redirected ? QStringLiteral("xdg (redirected)") : QStringLiteral("xdg"); }

    QString autostartFile() const { return options.configHome + QStringLiteral("/autostart/") + QLatin1String(kDesktopId); }
    QString appFile() const { return options.dataHome + QStringLiteral("/applications/") + QLatin1String(kDesktopId); }
    QString mimeappsFile() const { return options.configHome + QStringLiteral("/mimeapps.list"); }
    // [iss-7] $XDG_CONFIG_HOME/<desktop>-mimeapps.list: wins over mimeapps.list on that desktop
    QString desktopMimeappsFile(const QString &desktop) const
    {
        return options.configHome + QLatin1Char('/') + desktop + QStringLiteral("-mimeapps.list");
    }
    // the folders with desktop files, in the order of precedence
    QStringList applicationDirs() const
    {
        QStringList out{options.dataHome + QStringLiteral("/applications")};
        for (const QString &d : options.dataDirs)
            out << d + QStringLiteral("/applications");
        return out;
    }
    // the installed desktop file of an id (the first one found), empty if none
    QString findDesktopFile(const QString &id) const
    {
        for (const QString &dir : applicationDirs()) {
            const QString p = dir + QLatin1Char('/') + id;
            if (QFileInfo(p).isFile())
                return p;
            // desktop file ids: "vendor-app.desktop" may be vendor/app.desktop
            const int dash = id.indexOf(QLatin1Char('-'));
            if (dash > 0 && QFileInfo(dir + QLatin1Char('/') + id.left(dash) + QLatin1Char('/') + id.mid(dash + 1)).isFile())
                return dir + QLatin1Char('/') + id.left(dash) + QLatin1Char('/') + id.mid(dash + 1);
        }
        return QString();
    }
    // the [Default Applications] ids of a type in one list file
    static QStringList defaultsIn(const QString &file, const QString &type)
    {
        const QString text = readText(file);
        bool inDefaults = false;
        for (const QString &raw : text.split(QLatin1Char('\n'))) {
            const QString line = raw.trimmed();
            if (line.startsWith(QLatin1Char('[')))
                inDefaults = line == QLatin1String("[Default Applications]") || line == QLatin1String("[MIME Cache]");
            else if (inDefaults && line.startsWith(type + QLatin1Char('=')))
                return line.mid(type.size() + 1).split(QLatin1Char(';'), Qt::SkipEmptyParts);
        }
        return {};
    }
    // [iss-7] the desktop file id the system starts for a type: the lookup of xdg-mime (defapp_generic,
    // xdg-utils 1.2): in $XDG_CONFIG_HOME, $XDG_CONFIG_DIRS, then the applications folders of
    // $XDG_DATA_HOME and $XDG_DATA_DIRS, first <desktop>-mimeapps.list for each name of
    // $XDG_CURRENT_DESKTOP, then mimeapps.list ([Default Applications]: the first id that is
    // installed); then defaults.list and mimeinfo.cache; last a desktop file that lists the type.
    // GLib (gio, GNOME, browsers) reads the same files in the same order.
    // [pkg-1] the ids the user removed for a type ([Removed Associations] of the user's and the
    // system's lists, desktop-specific ones included): GLib never picks them from mimeinfo.cache or
    // the desktop files
    // the ids of a type in one section of a list file
    static QStringList idsIn(const QString &file, const QString &section, const QString &type)
    {
        bool in = false;
        for (const QString &raw : readText(file).split(QLatin1Char('\n'))) {
            const QString line = raw.trimmed();
            if (line.startsWith(QLatin1Char('[')))
                in = line == section;
            else if (in && line.startsWith(type + QLatin1Char('=')))
                return line.mid(type.size() + 1).split(QLatin1Char(';'), Qt::SkipEmptyParts);
        }
        return {};
    }
    QStringList removedIds(const QString &type) const
    {
        QStringList out;
        QStringList dirs{options.configHome};
        dirs << options.configDirs;
        for (const QString &dir : dirs) {
            for (const QString &d : options.desktops)
                out << idsIn(dir + QLatin1Char('/') + d + QStringLiteral("-mimeapps.list"), QStringLiteral("[Removed Associations]"), type);
            out << idsIn(dir + QStringLiteral("/mimeapps.list"), QStringLiteral("[Removed Associations]"), type);
        }
        return out;
    }
    QString effectiveId(const QString &type, QString *where = nullptr) const
    {
        auto check = [&](const QString &dir) -> QString {
            QStringList files;
            for (const QString &d : options.desktops)
                files << dir + QLatin1Char('/') + d + QStringLiteral("-mimeapps.list");
            files << dir + QStringLiteral("/mimeapps.list");
            for (const QString &f : files)
                for (const QString &id : defaultsIn(f, type))
                    if (!findDesktopFile(id).isEmpty()) {
                        if (where)
                            *where = f;
                        return id;
                    }
            return QString();
        };
        QStringList dirs{options.configHome};
        dirs << options.configDirs << applicationDirs();
        for (const QString &dir : dirs) {
            const QString id = check(dir);
            if (!id.isEmpty())
                return id;
        }
        const QString prefix = qEnvironmentVariable("XDG_MENU_PREFIX");
        const QStringList removed = removedIds(type);
        for (const QString &dir : applicationDirs())
            for (const QString &p : QStringList{prefix, QString()})
                for (const char *name : {"defaults.list", "mimeinfo.cache"}) {
                    const QString f = dir + QLatin1Char('/') + p + QLatin1String(name);
                    QStringList ids = defaultsIn(f, type);
                    if (qstrcmp(name, "mimeinfo.cache") == 0)   // [pkg-1] the user's removed associations
                        for (const QString &r : removed)
                            ids.removeAll(r);
                    if (!ids.isEmpty()) {
                        if (where)
                            *where = f;
                        return ids.first();
                    }
                }
        // last: any desktop file that lists the type (the highest InitialPreference)
        QString best;
        int pref = -1;
        for (const QString &dir : applicationDirs()) {
            const QStringList entries = QDir(dir).entryList({QStringLiteral("*.desktop")}, QDir::Files, QDir::Name);
            for (const QString &e : entries) {
                if (removed.contains(e))
                    continue;
                const QString text = readText(dir + QLatin1Char('/') + e);
                if (!desktopValue(text, QStringLiteral("MimeType")).split(QLatin1Char(';')).contains(type))
                    continue;
                const int p = desktopValue(text, QStringLiteral("InitialPreference")).toInt();
                if (p > pref) {
                    pref = p;
                    best = e;
                    if (where)
                        *where = dir + QLatin1Char('/') + e;
                }
            }
        }
        return best;
    }
    static QString mimeOf(Assoc a)
    {
        switch (a) {
        case Assoc::Magnet: return QStringLiteral("x-scheme-handler/magnet");
        case Assoc::Ed2k: return QStringLiteral("x-scheme-handler/ed2k");
        case Assoc::Torrent: return QStringLiteral("application/x-bittorrent");
        }
        return QString();
    }

    // Exec= value (desktop entry spec: quote args with spaces, escape '%')
    QString desktopExec(bool minimized, bool withUrl) const { return desktopExecFor(options.exePath, options.exeArgs, minimized, withUrl); }
    static QString desktopExecFor(const QString &exe, const QStringList &args, bool minimized, bool withUrl)
    {
        QStringList parts;
        auto q = [](QString s) {
            s.replace(QLatin1Char('%'), QStringLiteral("%%"));
            if (s.contains(QLatin1Char(' ')) || s.contains(QLatin1Char('"')) || s.contains(QLatin1Char('\\')))
                return QLatin1Char('"') + s.replace(QLatin1Char('\\'), QStringLiteral("\\\\")).replace(QLatin1Char('"'), QStringLiteral("\\\"")) + QLatin1Char('"');
            return s;
        };
        parts << q(exe);
        for (const QString &a : args)
            parts << q(a);
        if (minimized)
            parts << QStringLiteral("--minimized");
        if (withUrl)
            parts << QStringLiteral("%U");
        return parts.join(QLatin1Char(' '));
    }

    bool writeFile(const QString &path, const QString &content)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QSaveFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            setError(QStringLiteral("cannot write %1").arg(path));
            return false;
        }
        f.write(content.toUtf8());
        if (!f.commit()) {
            setError(QStringLiteral("cannot write %1").arg(path));
            return false;
        }
        return true;
    }

    bool setAutostart(bool on) override
    {
        const QString f = autostartFile();
        bool ok = true;
        if (on) {
            ok = writeFile(f, QStringLiteral("[Desktop Entry]\nType=Application\nName=%1\nComment=Start %1 hidden in the system tray\n"
                                             "Exec=%2\nTerminal=false\nX-GNOME-Autostart-enabled=true\n")
                                  .arg(QLatin1String(kAppName), desktopExec(true, false)));
        } else if (QFile::exists(f)) {
            ok = QFile::remove(f);
        }
        emit changed();
        return ok;
    }
    bool isAutostart() const override
    {
        QFile f(autostartFile());
        if (!f.open(QIODevice::ReadOnly))
            return false;
        const QString s = QString::fromUtf8(f.readAll());
        return !s.contains(QLatin1String("Hidden=true")) && !s.contains(QLatin1String("X-GNOME-Autostart-enabled=false"));
    }

    QStringList registeredTypes() const
    {
        QFile f(appFile());
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
            return {};
        for (const QString &line : QString::fromUtf8(f.readAll()).split(QLatin1Char('\n')))
            if (line.startsWith(QLatin1String("MimeType=")))
                return line.mid(9).split(QLatin1Char(';'), Qt::SkipEmptyParts);
        return {};
    }

    // the [Default Applications] value for a type in a list file (default: mimeapps.list)
    QString defaultFor(const QString &type, const QString &file = QString()) const
    {
        return defaultsIn(file.isEmpty() ? mimeappsFile() : file, type).value(0);
    }

    // set (or remove, value empty) a key in a section of a list file (default: mimeapps.list),
    // keeping everything else
    bool editMimeapps(const QString &section, const QString &type, const QString &value, const QString &file = QString())
    {
        const QString path = file.isEmpty() ? mimeappsFile() : file;
        QStringList lines;
        {
            QFile f(path);
            if (f.open(QIODevice::ReadOnly | QIODevice::Text))
                lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
        }
        while (!lines.isEmpty() && lines.last().isEmpty())
            lines.removeLast();
        int sec = -1;
        for (int i = 0; i < lines.size(); ++i)
            if (lines[i].trimmed() == section)
                sec = i;
        if (sec < 0) {
            if (value.isEmpty())
                return true;
            if (!lines.isEmpty())
                lines << QString();
            lines << section;
            sec = int(lines.size()) - 1;
        }
        int end = sec + 1;
        while (end < lines.size() && !lines[end].trimmed().startsWith(QLatin1Char('[')))
            ++end;
        int at = -1;
        for (int i = sec + 1; i < end; ++i)
            if (lines[i].trimmed().startsWith(type + QLatin1Char('=')))
                at = i;
        if (value.isEmpty()) {
            if (at >= 0)
                lines.removeAt(at);
        } else if (at >= 0) {
            lines[at] = type + QLatin1Char('=') + value;
        } else {
            int ins = end;
            while (ins > sec + 1 && lines[ins - 1].trimmed().isEmpty())
                --ins;
            lines.insert(ins, type + QLatin1Char('=') + value);
        }
        return writeFile(path, lines.join(QLatin1Char('\n')) + QLatin1Char('\n'));
    }
    // [iss-7] drop our id from a type's line in a section (e.g. [Removed Associations]); the line goes when empty
    bool dropFromSection(const QString &file, const QString &section, const QString &type, const QString &id)
    {
        const QString text = readText(file);
        if (text.isEmpty() || !text.contains(id))
            return true;
        bool in = false, changed = false;
        QStringList lines = text.split(QLatin1Char('\n'));
        for (int i = 0; i < lines.size(); ++i) {
            const QString t = lines[i].trimmed();
            if (t.startsWith(QLatin1Char('['))) {
                in = t == section;
                continue;
            }
            if (!in || !t.startsWith(type + QLatin1Char('=')))
                continue;
            QStringList ids = t.mid(type.size() + 1).split(QLatin1Char(';'), Qt::SkipEmptyParts);
            if (ids.removeAll(id) == 0)
                continue;
            changed = true;
            if (ids.isEmpty())
                lines.removeAt(i--);
            else
                lines[i] = type + QLatin1Char('=') + ids.join(QLatin1Char(';')) + QLatin1Char(';');
        }
        return !changed || writeFile(file, lines.join(QLatin1Char('\n')));
    }

    void runTool(const QString &program, const QStringList &args)
    {
        // [ui-e] a redirected backend (MX_OS_ROOT, tests, scripted runs) never starts xdg-mime /
        // update-desktop-database: desktop helpers may write to the real home whatever XDG_* says
        if (!options.runXdgTools || m_redirected || !qEnvironmentVariableIsEmpty("MX_OS_ROOT"))
            return;
        const QString exe = QStandardPaths::findExecutable(program);
        if (exe.isEmpty())
            return;
        QProcess p;
        mx::child::prepare(&p);   // [iss-11] L-a
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("XDG_CONFIG_HOME"), options.configHome);
        env.insert(QStringLiteral("XDG_DATA_HOME"), options.dataHome);
        if (m_redirected) {
            // a sandbox: no desktop-specific tools (they could write to the real home)
            env.insert(QStringLiteral("HOME"), QFileInfo(options.configHome).absolutePath());
            for (const char *v : {"XDG_CURRENT_DESKTOP", "DESKTOP_SESSION", "KDE_FULL_SESSION", "GNOME_DESKTOP_SESSION_ID", "KDE_SESSION_VERSION"})
                env.remove(QString::fromLatin1(v));
        }
        p.setProcessEnvironment(env);
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.start(exe, args);
        if (!p.waitForFinished(5000))
            p.kill();
    }

    // [iss-7] the folder of the Linux package (bin/octomx inside it, its start script ./octomx and the
    // menu entry template share/applications/octomx.desktop), empty when not run from one
    QString packageDir() const
    {
        const QString exeDir = QFileInfo(options.exePath).absolutePath();
        if (QFileInfo(exeDir).fileName() != QLatin1String("bin"))
            return QString();
        const QString pkg = QDir::cleanPath(exeDir + QStringLiteral("/.."));
        return QFileInfo::exists(pkg + QStringLiteral("/share/applications/") + QLatin1String(kDesktopId)) ? pkg : QString();
    }
    // copy the package's icons to $XDG_DATA_HOME/icons (the menu entry's Icon=octomx)
    void installIcons(const QString &pkg)
    {
        for (const char *size : {"48x48", "256x256"}) {
            const QString icons = options.dataHome + QStringLiteral("/icons/hicolor/%1/apps/").arg(QLatin1String(size));
            const QString src = pkg + QStringLiteral("/share/icons/hicolor/%1/apps/octomx.png").arg(QLatin1String(size));
            if (QFile::exists(src)) {
                QDir().mkpath(icons);
                QFile::remove(icons + QStringLiteral("octomx.png"));
                QFile::copy(src, icons + QStringLiteral("octomx.png"));
            }
        }
    }

    bool writeHandlerFile(const QStringList &types)
    {
        const QString current = readText(appFile());
        // [iss-7] the menu entry (install-desktop-entry.sh, or written here from the package): it
        // stays in the menu when no type is left, only its MimeType line goes
        const bool menuEntry = !desktopValue(current, QStringLiteral("Icon")).isEmpty();
        if (types.isEmpty() && !menuEntry) {
            if (QFile::exists(appFile()))
                QFile::remove(appFile());
            return true;
        }
        // [iss-7] from the package: the same entry as install-desktop-entry.sh writes (icon, the start
        // script that picks the platform plugin), with this program's options and the types asked for
        const QString pkg = packageDir();
        QString tmpl = !pkg.isEmpty() ? readText(pkg + QStringLiteral("/share/applications/") + QLatin1String(kDesktopId)) : QString();
        if (tmpl.isEmpty() && menuEntry)
            tmpl = current;
        if (!tmpl.isEmpty()) {
            QString exe = options.exePath;
            if (!pkg.isEmpty() && QFileInfo(pkg + QStringLiteral("/octomx")).isFile())
                exe = pkg + QStringLiteral("/octomx");
            QStringList out;
            for (const QString &line : QString(tmpl).replace(QStringLiteral("@PREFIX@"), pkg).split(QLatin1Char('\n'))) {
                if (line.startsWith(QLatin1String("Exec=")))
                    out << QStringLiteral("Exec=") + desktopExecFor(exe, options.exeArgs, false, true);
                else if (line.startsWith(QLatin1String("TryExec=")))
                    out << QStringLiteral("TryExec=") + exe;
                else if (line.startsWith(QLatin1String("MimeType=")))
                    continue;
                else
                    out << line;
            }
            while (!out.isEmpty() && out.last().isEmpty())
                out.removeLast();
            if (!types.isEmpty())
                out << QStringLiteral("MimeType=") + types.join(QLatin1Char(';')) + QLatin1Char(';');
            if (!pkg.isEmpty())
                installIcons(pkg);
            return writeFile(appFile(), out.join(QLatin1Char('\n')) + QLatin1Char('\n'));
        }
        return writeFile(appFile(), QStringLiteral("[Desktop Entry]\nType=Application\nName=%1\nGenericName=File Sharing\n"
                                                   "Comment=Download magnet:, ed2k:// links and .torrent files\nExec=%2\n"
                                                   "Terminal=false\nCategories=Network;FileTransfer;P2P;\nMimeType=%3;\n"
                                                   "NoDisplay=false\n")
                                    .arg(QLatin1String(kAppName), desktopExec(false, true), types.join(QLatin1Char(';'))));
    }

    // [ren-1] mimeapps.list: every mention of oldId (defaults, added / removed associations) becomes newId
    bool renameInMimeapps(const QString &oldId, const QString &newId)
    {
        const QString text = readText(mimeappsFile());
        if (text.isEmpty() || !text.contains(oldId))
            return true;
        QStringList lines = text.split(QLatin1Char('\n'));
        for (QString &l : lines) {
            const int eq = l.indexOf(QLatin1Char('='));
            if (eq < 0 || l.trimmed().startsWith(QLatin1Char('[')))
                continue;
            QStringList ids = l.mid(eq + 1).split(QLatin1Char(';'));
            QStringList out;
            for (const QString &id : ids) {
                const QString v = id.trimmed() == oldId ? newId : id;
                if (!v.isEmpty() && out.contains(v))
                    continue;
                out << v;
            }
            l = l.left(eq + 1) + out.join(QLatin1Char(';'));
        }
        return writeFile(mimeappsFile(), lines.join(QLatin1Char('\n')));
    }

    QStringList migrateLegacy() override
    {
        QStringList moved;
        const QString oldId = QLatin1String(kLegacyDesktopId), newId = QLatin1String(kDesktopId);
        // autostart entry
        const QString oldAuto = options.configHome + QStringLiteral("/autostart/") + oldId;
        const QString autoText = readText(oldAuto);
        if (!autoText.isEmpty() && pointsHere(desktopValue(autoText, QStringLiteral("Exec")), options.exePath)) {
            const bool on = !autoText.contains(QLatin1String("Hidden=true")) && !autoText.contains(QLatin1String("X-GNOME-Autostart-enabled=false"));
            QFile::remove(oldAuto);
            if (on)
                setAutostart(true);
            moved << QStringLiteral("legacy autostart entry -> %1").arg(newId);
        }
        // application entry (link handlers, and the menu entry of install-desktop-entry.sh)
        const QString oldApp = options.dataHome + QStringLiteral("/applications/") + oldId;
        const QString appText = readText(oldApp);
        if (!appText.isEmpty() && pointsHere(desktopValue(appText, QStringLiteral("Exec")), options.exePath)) {
            const QStringList types = desktopValue(appText, QStringLiteral("MimeType")).split(QLatin1Char(';'), Qt::SkipEmptyParts);
            const bool menuEntry = !desktopValue(appText, QStringLiteral("Icon")).isEmpty();
            QFile::remove(oldApp);
            // the package's own menu entry with the new start script and icon name, when it has one
            const QString exeDir = QFileInfo(options.exePath).absolutePath();
            const QString pkg = QFileInfo(exeDir).fileName() == QLatin1String("bin") ? QDir::cleanPath(exeDir + QStringLiteral("/..")) : QString();
            const QString tmpl = pkg.isEmpty() ? QString() : readText(pkg + QStringLiteral("/share/applications/") + newId);
            if (menuEntry && !tmpl.isEmpty()) {
                // [iss-7] with the types the legacy entry had (the template lists all three)
                QStringList lines = QString(tmpl).replace(QStringLiteral("@PREFIX@"), pkg).split(QLatin1Char('\n'));
                for (QString &l : lines)
                    if (l.startsWith(QLatin1String("MimeType=")))
                        l = types.isEmpty() ? QString() : QStringLiteral("MimeType=") + types.join(QLatin1Char(';')) + QLatin1Char(';');
                writeFile(appFile(), lines.join(QLatin1Char('\n')));
                for (const char *size : {"48x48", "256x256"}) {
                    const QString icons = options.dataHome + QStringLiteral("/icons/hicolor/%1/apps/").arg(QLatin1String(size));
                    const QString src = pkg + QStringLiteral("/share/icons/hicolor/%1/apps/octomx.png").arg(QLatin1String(size));
                    if (QFile::exists(src)) {
                        QDir().mkpath(icons);
                        QFile::remove(icons + QStringLiteral("octomx.png"));
                        QFile::copy(src, icons + QStringLiteral("octomx.png"));
                    }
                    QFile::remove(icons + QLatin1String(kLegacyIconName) + QStringLiteral(".png"));
                }
            } else {
                writeHandlerFile(types);
            }
            renameInMimeapps(oldId, newId);
            runTool(QStringLiteral("update-desktop-database"), {options.dataHome + QStringLiteral("/applications")});
            emit changed();
            moved << QStringLiteral("legacy application entry -> %1%2").arg(newId, menuEntry ? QStringLiteral(" (menu entry)") : QString());
        }
        return moved;
    }

    // [theme-1] the theme file type and a hidden entry that opens it (apart from octomx.desktop, whose
    // MimeType line follows the association settings)
    bool registerThemeFiles() override
    {
        const QString xml = QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<mime-info xmlns=\"http://www.freedesktop.org/standards/shared-mime-info\">\n"
            "  <mime-type type=\"application/x-octomx-theme\">\n"
            "    <comment>OctoMX theme</comment>\n"
            "    <sub-class-of type=\"application/zip\"/>\n"
            "    <glob pattern=\"*.octotheme\"/>\n"
            "  </mime-type>\n"
            "</mime-info>\n");
        const QString entry = QStringLiteral("[Desktop Entry]\nType=Application\nName=%1\nComment=Install an OctoMX theme\nExec=%2\n"
                                             "Icon=octomx\nTerminal=false\nNoDisplay=true\nMimeType=application/x-octomx-theme;\n")
                                  .arg(QLatin1String(kAppName), desktopExec(false, true));
        const QString xmlFile = options.dataHome + QStringLiteral("/mime/packages/octomx-theme.xml");
        const QString entryFile = options.dataHome + QStringLiteral("/applications/octomx-theme.desktop");
        bool ok = true;
        // [ver-1] the system package (tools/release/pack-deb.sh) has the type and the entry for all users:
        // no copy in the user's folders (a user's octomx-theme.desktop of the same id would hide the
        // package's); one an OctoMX wrote before (this copy, or a copy unpacked elsewhere, which writes
        // it again at its own start) is taken away, a file of the user's own making stays
        if (systemThemeFiles()) {
            bool removed = false;
            if (readText(xmlFile) == xml && QFile::remove(xmlFile)) {
                runTool(QStringLiteral("update-mime-database"), {options.dataHome + QStringLiteral("/mime")});
                removed = true;
            }
            if (readText(entryFile).startsWith(QStringLiteral("[Desktop Entry]\nType=Application\nName=%1\nComment=Install an OctoMX theme\n")
                                                   .arg(QLatin1String(kAppName))) &&
                QFile::remove(entryFile)) {
                runTool(QStringLiteral("update-desktop-database"), {options.dataHome + QStringLiteral("/applications")});
                removed = true;
            }
            if (removed)
                qInfo("octomx: OS integration: the theme file type of the system package is used (the user's copy removed)");
            return true;
        }
        if (readText(xmlFile) != xml) {
            ok = writeFile(xmlFile, xml) && ok;
            runTool(QStringLiteral("update-mime-database"), {options.dataHome + QStringLiteral("/mime")});
        }
        if (readText(entryFile) != entry) {
            ok = writeFile(entryFile, entry) && ok;
            runTool(QStringLiteral("update-desktop-database"), {options.dataHome + QStringLiteral("/applications")});
        }
        return ok;
    }
    // [ver-1] the theme file type of this copy for all users (the system package): the hidden entry
    // octomx-theme.desktop in a system applications folder starting this copy for the type, and the
    // type itself (mime/packages/octomx-theme.xml) in a system data folder
    bool systemThemeFiles() const
    {
        bool entry = false, type = false;
        for (const QString &d : options.dataDirs) {
            const QString text = readText(d + QStringLiteral("/applications/octomx-theme.desktop"));
            if (!entry && !text.isEmpty() && execIsOurs(desktopValue(text, QStringLiteral("Exec"))) &&
                desktopValue(text, QStringLiteral("MimeType")).split(QLatin1Char(';')).contains(QStringLiteral("application/x-octomx-theme")))
                entry = true;
            type = type || readText(d + QStringLiteral("/mime/packages/octomx-theme.xml")).contains(QLatin1String("application/x-octomx-theme"));
        }
        return entry && type;
    }
    // [pkg-1] the menu entry of this copy for all users (a system package): a desktop file with our id
    // in the system's applications folders whose Exec starts this copy; empty when there is none
    QString systemEntry() const
    {
        for (const QString &d : options.dataDirs) {
            const QString p = d + QStringLiteral("/applications/") + QLatin1String(kDesktopId);
            if (QFileInfo(p).isFile() && execIsOurs(desktopValue(readText(p), QStringLiteral("Exec"))))
                return p;
        }
        return QString();
    }
    bool systemEntryLists(const QString &type) const
    {
        const QString e = systemEntry();
        return !e.isEmpty() && desktopValue(readText(e), QStringLiteral("MimeType")).split(QLatin1Char(';')).contains(type);
    }

    bool setHandler(Assoc a, bool on) override
    {
        QStringList types = registeredTypes();
        const QString t = mimeOf(a);
        if (on && !types.contains(t))
            types << t;
        if (!on)
            types.removeAll(t);
        // [pkg-1] the system package's entry lists the type for everyone: no copy of it in the user's
        // folder (it would hide the package's entry), only the user's default changes below
        const bool systemWide = systemEntryLists(t) && !QFileInfo::exists(appFile());
        bool ok = systemWide ? true : writeHandlerFile(types);
        const QString ours = QLatin1String(kDesktopId);
        // [iss-7] the user's desktop-specific lists ($XDG_CONFIG_HOME/<desktop>-mimeapps.list) win
        // over mimeapps.list: a default there is changed too (only one that exists, only for this type)
        QStringList lists{mimeappsFile()};
        for (const QString &d : options.desktops)
            if (QFileInfo::exists(desktopMimeappsFile(d)))
                lists << desktopMimeappsFile(d);
        if (on) {
            for (const QString &f : lists) {
                if (f == mimeappsFile() || !defaultFor(t, f).isEmpty())
                    ok &= editMimeapps(QStringLiteral("[Default Applications]"), t, ours, f);
                ok &= dropFromSection(f, QStringLiteral("[Removed Associations]"), t, ours);
            }
            ok &= editMimeapps(QStringLiteral("[Added Associations]"), t, ours + QLatin1Char(';'));
        } else {
            for (const QString &f : lists)
                if (defaultFor(t, f) == ours)
                    ok &= editMimeapps(QStringLiteral("[Default Applications]"), t, QString(), f);
            ok &= editMimeapps(QStringLiteral("[Added Associations]"), t, QString());
            // [pkg-1] the package's entry still offers OctoMX for the type: when the system would still
            // pick it (mimeinfo.cache), the user's [Removed Associations] takes it away for this user
            if (systemEntryLists(t) && effectiveId(t) == ours && !removedIds(t).contains(ours)) {
                QStringList ids = idsIn(mimeappsFile(), QStringLiteral("[Removed Associations]"), t);
                ids << ours;
                ok &= editMimeapps(QStringLiteral("[Removed Associations]"), t, ids.join(QLatin1Char(';')) + QLatin1Char(';'));
            }
        }
        runTool(QStringLiteral("update-desktop-database"), {options.dataHome + QStringLiteral("/applications")});
        if (on)
            runTool(QStringLiteral("xdg-mime"), {QStringLiteral("default"), ours, t});
        emit changed();
        return ok;
    }
    // the Exec= of a desktop file starts this copy: this program file, the package's start script,
    // or a program file of ours (also a legacy name) in this program's folder
    bool execIsOurs(const QString &exec) const
    {
        QString prog = QDir::cleanPath(firstToken(exec));
        if (prog.isEmpty())
            return false;
        // [pkg-1] "octomx %U" (found in PATH) and links such as /usr/bin/octomx -> /opt/octomx/octomx:
        // the file they really start
        if (!QFileInfo(prog).isAbsolute()) {
            const QString found = QStandardPaths::findExecutable(prog);
            if (found.isEmpty())
                return false;
            prog = found;
        }
        const QString real = QFileInfo(prog).canonicalFilePath();
        const QString pkg = packageDir();
        for (const QString &p : {prog, real}) {
            if (p.isEmpty())
                continue;
            if (p == QDir::cleanPath(options.exePath))
                return true;
            if (!pkg.isEmpty() && (p == QDir::cleanPath(pkg + QStringLiteral("/octomx")) ||
                                   p == QFileInfo(pkg + QStringLiteral("/octomx")).canonicalFilePath()))
                return true;
        }
        return pointsHere(exec, options.exePath) || (!real.isEmpty() && pointsHere(real, options.exePath));
    }
    HandlerState handlerState(Assoc a) const override
    {
        HandlerState st;
        QString where;
        const QString id = effectiveId(mimeOf(a), &where);
        const QString file = id.isEmpty() ? QString() : findDesktopFile(id);
        const QString text = readText(file);
        st.ours = id == QLatin1String(kDesktopId) && execIsOurs(desktopValue(text, QStringLiteral("Exec")));
        st.systemWide = systemEntryLists(mimeOf(a));   // [pkg-1]
        if (!st.ours && !id.isEmpty()) {
            st.holder = desktopValue(text, QStringLiteral("Name"));
            if (st.holder.isEmpty())
                st.holder = QString(id).remove(QStringLiteral(".desktop"));
            if (id == QLatin1String(kDesktopId))
                st.holder = QStringLiteral("%1 (%2)").arg(st.holder, QFileInfo(firstToken(desktopValue(text, QStringLiteral("Exec")))).absolutePath());
        }
        return st;
    }
    void shutdownComputer() override { mx::child::startDetached(QStringLiteral("systemctl"), {QStringLiteral("poweroff")}); }

private:
    bool m_redirected = false;
};

// ================================================================================== registry

class RegistryOsIntegration : public OsIntegration {
public:
    explicit RegistryOsIntegration(const Options &o, QObject *parent) : OsIntegration(parent) { options = o; }
    QString backendName() const override
    {
        return options.registryIni.isEmpty() ? QStringLiteral("registry (HKCU)") : QStringLiteral("registry (%1)").arg(options.registryIni);
    }
    std::unique_ptr<QSettings> root() const
    {
        if (options.registryIni.isEmpty())
            return std::make_unique<QSettings>(QStringLiteral("HKEY_CURRENT_USER\\Software"), QSettings::NativeFormat);
        return std::make_unique<QSettings>(options.registryIni, QSettings::IniFormat);
    }
    static QString runValue() { return QStringLiteral("Microsoft/Windows/CurrentVersion/Run/") + QLatin1String(kAppName); }
    QString exeNative() const { return QDir::toNativeSeparators(options.exePath); }

    bool finish(QSettings &s)
    {
        s.sync();
        if (s.status() != QSettings::NoError) {
            setError(QStringLiteral("registry write failed"));
            return false;
        }
        notifyShell();
        emit changed();
        return true;
    }
    void notifyShell() const
    {
#ifdef Q_OS_WIN
        if (!options.registryIni.isEmpty())
            return;
        // SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr) so Explorer re-reads the associations
        using Fn = void(__stdcall *)(long, unsigned int, const void *, const void *);
        if (auto fn = reinterpret_cast<Fn>(QLibrary::resolve(QStringLiteral("shell32"), "SHChangeNotify")))
            fn(0x08000000L, 0x0000u, nullptr, nullptr);
#endif
    }

    bool setAutostart(bool on) override
    {
        auto s = root();
        if (on)
            s->setValue(runValue(), commandLine(true, QString()));
        else
            s->remove(runValue());
        return finish(*s);
    }
    bool isAutostart() const override
    {
        auto s = root();
        return s->value(runValue()).toString().contains(exeNative(), Qt::CaseInsensitive);
    }

    static QString classKey(Assoc a)
    {
        switch (a) {
        case Assoc::Magnet: return QStringLiteral("Classes/magnet");
        case Assoc::Ed2k: return QStringLiteral("Classes/ed2k");
        case Assoc::Torrent: return QStringLiteral("Classes/") + QLatin1String(kTorrentClass);
        }
        return QString();
    }
    // [iss-7] the scheme or extension, and our own ProgID per type (what Default apps lists)
    static QString typeName(Assoc a)
    {
        return a == Assoc::Magnet ? QStringLiteral("magnet") : a == Assoc::Ed2k ? QStringLiteral("ed2k") : QStringLiteral(".torrent");
    }
    static QString progIdOf(Assoc a)
    {
        return a == Assoc::Torrent ? QString::fromLatin1(kTorrentClass) : QLatin1String(kAppName) + QLatin1Char('.') + typeName(a);
    }
    static QString capabilities() { return QLatin1String(kAppName) + QStringLiteral("/Capabilities"); }
    static QString capabilityKey(Assoc a)
    {
        return capabilities() + (a == Assoc::Torrent ? QStringLiteral("/FileAssociations/.torrent") : QStringLiteral("/URLAssociations/") + typeName(a));
    }
    static QString registeredAppValue() { return QStringLiteral("RegisteredApplications/") + QLatin1String(kAppName); }

    // HKLM\Software (read only): the real one, or the INI file of the tests; null when there is none
    std::unique_ptr<QSettings> machine() const
    {
        if (options.registryIni.isEmpty())
            return std::make_unique<QSettings>(QStringLiteral("HKEY_LOCAL_MACHINE\\Software"), QSettings::NativeFormat);
        if (options.registryMachineIni.isEmpty())
            return nullptr;
        return std::make_unique<QSettings>(options.registryMachineIni, QSettings::IniFormat);
    }
    // a value under HKCR (HKCU\Software\Classes over HKLM\Software\Classes)
    QString classesValue(const QString &key) const
    {
        const QString k = QStringLiteral("Classes/") + QString(key).replace(QLatin1Char('\\'), QLatin1Char('/'));
        auto u = root();
        if (u->contains(k))
            return u->value(k).toString();
        auto m = machine();
        return m ? m->value(k).toString() : QString();
    }
    // the command a ProgID (or a scheme key) starts: its default verb, else "open"
    QString commandOf(const QString &progId) const
    {
        if (progId.isEmpty())
            return QString();
        QString verb = classesValue(progId + QStringLiteral("/shell/."));
        if (verb.isEmpty())
            verb = QStringLiteral("open");
        QString cmd = classesValue(progId + QStringLiteral("/shell/") + verb + QStringLiteral("/command/."));
        if (cmd.isEmpty() && verb != QLatin1String("open"))
            cmd = classesValue(progId + QStringLiteral("/shell/open/command/."));
        return cmd;
    }
    // The user's choice (Windows 8 and later): HKCU\...\Shell\Associations\UrlAssociations\<scheme>
    // or \Explorer\FileExts\<ext>, key UserChoice (and UserChoiceLatest of current Windows 11) with
    // the ProgId. It carries a hash of the user, the type and the ProgId that only Windows writes: no
    // program can make itself the default once it exists; the user changes it in Default apps.
    QString userChoice(Assoc a) const
    {
        const QString base = a == Assoc::Torrent ? QStringLiteral("Microsoft/Windows/CurrentVersion/Explorer/FileExts/.torrent/")
                                                 : QStringLiteral("Microsoft/Windows/Shell/Associations/UrlAssociations/") + typeName(a) + QLatin1Char('/');
        auto u = root();
        for (const char *k : {"UserChoiceLatest/ProgId/ProgId", "UserChoiceLatest/ProgId", "UserChoice/ProgId"}) {
            const QVariant v = u->value(base + QLatin1String(k));
            if (v.typeId() == QMetaType::QString && !v.toString().isEmpty())
                return v.toString();
        }
        return QString();
    }
#ifdef Q_OS_WIN
    // what ShellExecute uses now (IApplicationAssociationRegistration::QueryCurrentDefault, AL_EFFECTIVE)
    static QString queryCurrentDefault(Assoc a)
    {
        QString out;
        const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        // the ids of shobjidl.h, here so that no uuid library is needed
        static const GUID clsid = {0x591209c7, 0x767b, 0x42b2, {0x9f, 0xba, 0x44, 0xee, 0x46, 0x15, 0xf2, 0xc7}};
        static const GUID iid = {0x4e530b0a, 0xe611, 0x4c77, {0xa3, 0xac, 0x90, 0x31, 0xd0, 0x22, 0x28, 0x1b}};
        IApplicationAssociationRegistration *reg = nullptr;
        if (SUCCEEDED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, iid, reinterpret_cast<void **>(&reg))) && reg) {
            LPWSTR id = nullptr;
            const std::wstring q = typeName(a).toStdWString();
            if (SUCCEEDED(reg->QueryCurrentDefault(q.c_str(), a == Assoc::Torrent ? AT_FILEEXTENSION : AT_URLPROTOCOL, AL_EFFECTIVE, &id)) && id) {
                out = QString::fromWCharArray(id);
                CoTaskMemFree(id);
            }
            reg->Release();
        }
        if (SUCCEEDED(init))
            CoUninitialize();
        return out;
    }
    static QString friendlyAppName(const QString &progId)
    {
        wchar_t buf[512];
        DWORD n = 512;
        const std::wstring p = progId.toStdWString();
        if (SUCCEEDED(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_FRIENDLYAPPNAME, p.c_str(), L"open", buf, &n)) && n > 1)
            return QString::fromWCharArray(buf, int(n) - 1);
        return QString();
    }
#endif
    // the name of the program a ProgID belongs to: the application that lists it in its Capabilities
    // (RegisteredApplications), the ProgID's Application\ApplicationName, the program file's own
    // description (real Windows), else the name of the program file
    QString appNameOf(const QString &progId, const QString &cmd, Assoc a) const
    {
        const QString assoc = a == Assoc::Torrent ? QStringLiteral("FileAssociations/.torrent") : QStringLiteral("URLAssociations/") + typeName(a);
        const QString assoc2 = a == Assoc::Torrent ? assoc : QStringLiteral("UrlAssociations/") + typeName(a);
        auto u = root();
        auto m = machine();
        for (QSettings *s : {u.get(), m.get()}) {
            if (!s)
                continue;
            s->beginGroup(QStringLiteral("RegisteredApplications"));
            const QStringList apps = s->childKeys();
            QStringList paths;
            for (const QString &app : apps)
                paths << s->value(app).toString();
            s->endGroup();
            for (int i = 0; i < apps.size(); ++i) {
                QString path = QString(paths[i]).replace(QLatin1Char('\\'), QLatin1Char('/'));
                if (path.startsWith(QLatin1String("Software/"), Qt::CaseInsensitive))
                    path = path.mid(9);
                if (path.isEmpty())
                    continue;
                const QString v = s->value(path + QLatin1Char('/') + assoc, s->value(path + QLatin1Char('/') + assoc2)).toString();
                if (v.compare(progId, Qt::CaseInsensitive) != 0)
                    continue;
                const QString name = s->value(path + QStringLiteral("/ApplicationName")).toString();
                return name.isEmpty() || name.startsWith(QLatin1Char('@')) ? apps[i] : name;
            }
        }
        const QString name = classesValue(progId + QStringLiteral("/Application/ApplicationName"));
        if (!name.isEmpty() && !name.startsWith(QLatin1Char('@')))
            return name;
#ifdef Q_OS_WIN
        if (options.registryIni.isEmpty()) {
            const QString f = friendlyAppName(progId);
            if (!f.isEmpty())
                return f;
        }
#endif
        const QString exe = QString(firstToken(cmd)).replace(QLatin1Char('\\'), QLatin1Char('/'));
        return exe.isEmpty() ? progId : QFileInfo(exe).completeBaseName();
    }

    void writeProgId(QSettings &s, const QString &key, Assoc a)
    {
        if (a == Assoc::Torrent) {
            s.setValue(key + QStringLiteral("/."), QStringLiteral("BitTorrent File"));
        } else {
            s.setValue(key + QStringLiteral("/."), a == Assoc::Magnet ? QStringLiteral("URL:Magnet link") : QStringLiteral("URL:ed2k link"));
            s.setValue(key + QStringLiteral("/URL Protocol"), QString());
        }
        s.setValue(key + QStringLiteral("/DefaultIcon/."), exeNative() + QStringLiteral(",0"));
        s.setValue(key + QStringLiteral("/shell/."), QStringLiteral("open"));
        s.setValue(key + QStringLiteral("/shell/open/command/."), commandLine(false, QStringLiteral("%1")));
    }

    // [iss-7] on: our ProgID (OctoMX.magnet, OctoMX.ed2k, OctoMX.torrent) with the program's name,
    // OctoMX's Capabilities (URLAssociations, FileAssociations) under HKCU\Software\OctoMX and the
    // RegisteredApplications value, so OctoMX is listed in Settings > Apps > Default apps and in "How
    // do you want to open this?"; and the scheme key / .torrent class of HKCU\Software\Classes, what
    // Windows starts while the user has made no choice (no UserChoice). A UserChoice of another
    // program stays: handlerState() then says so and the Settings page offers Default apps.
    // off: everything of ours for the type goes; the scheme key and .torrent only where they are ours.
    // [theme-1] .octotheme -> OctoMX.octotheme (written when it is not already ours, for this program)
    bool registerThemeFiles() override
    {
        auto s = root();
        const QString pid = QStringLiteral("Classes/OctoMX.octotheme");
        const QString cmd = commandLine(false, QStringLiteral("%1"));
        if (s->value(QStringLiteral("Classes/.octotheme/.")).toString() == QLatin1String("OctoMX.octotheme") &&
            s->value(pid + QStringLiteral("/shell/open/command/.")).toString() == cmd)
            return true;
        s->setValue(QStringLiteral("Classes/.octotheme/."), QStringLiteral("OctoMX.octotheme"));
        s->setValue(QStringLiteral("Classes/.octotheme/Content Type"), QStringLiteral("application/x-octomx-theme"));
        s->setValue(pid + QStringLiteral("/."), QStringLiteral("OctoMX Theme"));
        s->setValue(pid + QStringLiteral("/DefaultIcon/."), exeNative() + QStringLiteral(",0"));
        s->setValue(pid + QStringLiteral("/shell/."), QStringLiteral("open"));
        s->setValue(pid + QStringLiteral("/shell/open/command/."), cmd);
        return finish(*s);   // also tells Explorer
    }

    bool setHandler(Assoc a, bool on) override
    {
        auto s = root();
        const QString k = classKey(a);
        const QString pid = QStringLiteral("Classes/") + progIdOf(a);
        if (on) {
            writeProgId(*s, pid, a);
            s->setValue(pid + QStringLiteral("/Application/ApplicationName"), QLatin1String(kAppName));
            s->setValue(pid + QStringLiteral("/Application/ApplicationIcon"), exeNative() + QStringLiteral(",0"));
            if (a == Assoc::Torrent) {
                s->setValue(QStringLiteral("Classes/.torrent/."), QLatin1String(kTorrentClass));
                s->setValue(QStringLiteral("Classes/.torrent/Content Type"), QStringLiteral("application/x-bittorrent"));
                s->setValue(QStringLiteral("Classes/.torrent/OpenWithProgids/") + QLatin1String(kTorrentClass), QString());
            } else {
                writeProgId(*s, k, a);
            }
            s->setValue(capabilities() + QStringLiteral("/ApplicationName"), QLatin1String(kAppName));
            s->setValue(capabilities() + QStringLiteral("/ApplicationDescription"),
                        QStringLiteral("File sharing on BitTorrent, eD2k/Kad, Gnutella and the OctoMX network: magnet: and ed2k:// links, .torrent files"));
            s->setValue(capabilities() + QStringLiteral("/ApplicationIcon"), exeNative() + QStringLiteral(",0"));
            s->setValue(capabilityKey(a), progIdOf(a));
            s->setValue(registeredAppValue(), QStringLiteral("Software\\%1\\Capabilities").arg(QLatin1String(kAppName)));
        } else {
            if (a == Assoc::Torrent) {
                if (s->value(QStringLiteral("Classes/.torrent/.")).toString() == QLatin1String(kTorrentClass)) {
                    s->remove(QStringLiteral("Classes/.torrent/."));
                    s->remove(QStringLiteral("Classes/.torrent/Content Type"));
                }
                s->remove(QStringLiteral("Classes/.torrent/OpenWithProgids/") + QLatin1String(kTorrentClass));
                s->beginGroup(QStringLiteral("Classes/.torrent/OpenWithProgids"));
                const bool noOpenWith = s->allKeys().isEmpty();
                s->endGroup();
                if (noOpenWith)
                    s->remove(QStringLiteral("Classes/.torrent/OpenWithProgids"));
                s->beginGroup(QStringLiteral("Classes/.torrent"));
                const bool empty = s->allKeys().isEmpty();
                s->endGroup();
                if (empty)
                    s->remove(QStringLiteral("Classes/.torrent"));
            } else if (s->value(k + QStringLiteral("/shell/open/command/.")).toString().contains(exeNative(), Qt::CaseInsensitive)) {
                s->remove(k);
            }
            s->remove(pid);
            s->remove(capabilityKey(a));
            bool any = false;
            for (Assoc o : kAllAssoc)
                any = any || s->contains(capabilityKey(o));
            if (!any) {
                s->remove(capabilities());
                s->remove(registeredAppValue());
                s->beginGroup(QLatin1String(kAppName));
                const bool empty = s->allKeys().isEmpty();
                s->endGroup();
                if (empty)
                    s->remove(QLatin1String(kAppName));
            }
        }
        return finish(*s);
    }
    HandlerState handlerState(Assoc a) const override
    {
        HandlerState st;
        QString pid = userChoice(a);
        const bool fromUser = !pid.isEmpty();
#ifdef Q_OS_WIN
        if (pid.isEmpty() && options.registryIni.isEmpty())
            pid = queryCurrentDefault(a);
#endif
        if (pid.isEmpty())
            pid = a == Assoc::Torrent ? classesValue(QStringLiteral(".torrent/.")) : typeName(a);
        // QueryCurrentDefault may answer with a command line (a protocol registered the old way)
        const bool isCommand = pid.contains(QLatin1Char('"')) || pid.contains(QLatin1String(".exe"), Qt::CaseInsensitive);
        const QString cmd = isCommand ? pid : commandOf(pid);
        st.ours = !cmd.isEmpty() && cmd.contains(exeNative(), Qt::CaseInsensitive);
        if (st.ours)
            return st;
        if (!cmd.isEmpty())
            st.holder = appNameOf(isCommand ? QString() : pid, cmd, a);
        // a choice of the user for a ProgID that is not ours (the scheme key itself we can write)
        st.userOnly = fromUser && pid.compare(progIdOf(a), Qt::CaseInsensitive) != 0 && pid.compare(typeName(a), Qt::CaseInsensitive) != 0;
        if (st.userOnly) {
            const bool win11 = windows11();
            const QString t = a == Assoc::Torrent ? QStringLiteral(".torrent") : typeName(a).toUpper();
            // [lang-1] review 3: shown in Settings, so translated
            // [links-1] a click on the box opens Windows Settings (systemPageUrl) after registering OctoMX
            // for the type, so the note tells to check the box; pageNote names the steps there (each row has
            // room for three lines)
            st.note = QCoreApplication::translate("OsIntegration", "Windows lets only you change this: check the box to open Windows Settings and choose OctoMX there.");
            if (win11)
                st.pageNote = QCoreApplication::translate("OsIntegration", "Opened Windows Settings: click %1 under OctoMX and choose OctoMX.").arg(t);
            else if (a == Assoc::Torrent)
                st.pageNote = QCoreApplication::translate("OsIntegration", "Opened Windows Settings: click \"Choose default apps by file type\", %1, and choose OctoMX.").arg(t);
            else
                st.pageNote = QCoreApplication::translate("OsIntegration", "Opened Windows Settings: click \"Choose default apps by protocol\", %1, and choose OctoMX.").arg(t);
        }
        return st;
    }
    bool hasSystemPage() const override
    {
#ifdef Q_OS_WIN
        return true;
#else
        return !options.registryIni.isEmpty();   // the layout tested on Linux
#endif
    }
    // Settings > Apps > Default apps; on Windows 11 the page of OctoMX itself (registeredAppUser, the
    // name under RegisteredApplications: "Windows 11, version 21H2 (with 2023-04 Cumulative Update)
    // or 22H2" and later, Microsoft's "Launch the Windows Settings app")
    // [links-1] Windows 11 or later (Options::windowsRelease in tests)
    bool windows11() const
    {
        if (options.windowsRelease)
            return options.windowsRelease >= 11;
        return QOperatingSystemVersion::current() >= QOperatingSystemVersion::Windows11;
    }
    QString systemPageUrl(Assoc) const override
    {
        if (windows11())
            return QStringLiteral("ms-settings:defaultapps?registeredAppUser=") + QLatin1String(kAppName);
        return QStringLiteral("ms-settings:defaultapps");
    }
    void shutdownComputer() override
    {
        mx::child::startDetached(QStringLiteral("shutdown"), {QStringLiteral("/s"), QStringLiteral("/t"), QStringLiteral("30")});
    }

    QStringList migrateLegacy() override
    {
        QStringList moved;
        bool autostart = false, handler[3] = {false, false, false};
        {
            auto s = root();
            const QString oldRun = QStringLiteral("Microsoft/Windows/CurrentVersion/Run/") + QLatin1String(kLegacyRunValue);
            if (s->contains(oldRun) && pointsHere(s->value(oldRun).toString(), options.exePath)) {
                s->remove(oldRun);
                autostart = true;
                moved << QStringLiteral("legacy Run value -> \"%1\"").arg(QLatin1String(kAppName));
            }
            // magnet: / ed2k: keep their key; only the command still names the legacy program file
            for (Assoc a : {Assoc::Magnet, Assoc::Ed2k}) {
                const QString cmd = s->value(classKey(a) + QStringLiteral("/shell/open/command/.")).toString();
                if (pointsHere(cmd, options.exePath) && !cmd.contains(exeNative(), Qt::CaseInsensitive)) {
                    handler[int(a)] = true;
                    moved << QStringLiteral("%1: handler command -> %2").arg(assocName(a), QFileInfo(options.exePath).fileName());
                }
            }
            const QString oldClass = QStringLiteral("Classes/") + QLatin1String(kLegacyTorrentClass);
            if (pointsHere(s->value(oldClass + QStringLiteral("/shell/open/command/.")).toString(), options.exePath)) {
                handler[int(Assoc::Torrent)] = s->value(QStringLiteral("Classes/.torrent/.")).toString() == QLatin1String(kLegacyTorrentClass);
                s->remove(oldClass);
                if (handler[int(Assoc::Torrent)])
                    s->remove(QStringLiteral("Classes/.torrent"));
                moved << QStringLiteral(".torrent: legacy class -> %1").arg(QLatin1String(kTorrentClass));
            }
            if (!moved.isEmpty())
                finish(*s);
        }
        if (autostart)
            setAutostart(true);
        for (Assoc a : kAllAssoc)
            if (handler[int(a)])
                setHandler(a, true);
        return moved;
    }
};

OsIntegration::Options withDefaults(OsIntegration::Options o)
{
    if (o.exePath.isEmpty())
        o.exePath = QCoreApplication::applicationFilePath();
    return o;
}

} // namespace

// ================================================================================= factories

OsIntegration *OsIntegration::createXdg(const Options &o, QObject *parent)
{
    return new XdgOsIntegration(withDefaults(o), parent);
}

OsIntegration *OsIntegration::createRegistry(const Options &o, QObject *parent)
{
    return new RegistryOsIntegration(withDefaults(o), parent);
}

OsIntegration *OsIntegration::createFake(QObject *parent)
{
    auto *f = new FakeOsIntegration(parent);
    f->options = withDefaults(Options());
    return f;
}

OsIntegration *OsIntegration::createNative(const Options &o, QObject *parent)
{
#ifdef Q_OS_WIN
    return createRegistry(o, parent);
#elif defined(Q_OS_MACOS)
    return createMac(o, parent);
#else
    return createXdg(o, parent);
#endif
}

OsIntegration *OsIntegration::createForApp(bool sandboxed, const QStringList &exeArgs, QObject *parent)
{
    const QString mode = qEnvironmentVariable("MX_OS_INTEGRATION").toLower();
    const QString root = qEnvironmentVariable("MX_OS_ROOT");
    if (mode == QLatin1String("off"))
        return nullptr;
    Options o;
    o.exeArgs = exeArgs;
    if (!root.isEmpty()) {
        o.configHome = QDir(root).filePath(QStringLiteral("config"));
        o.dataHome = QDir(root).filePath(QStringLiteral("data"));
#ifdef Q_OS_WIN
        if (mode != QLatin1String("native"))
            o.registryIni = QDir(root).filePath(QStringLiteral("registry.ini"));
#endif
        // [mac-1] the LaunchAgent under the root; Launch Services only when asked for (native)
        o.launchAgentsDir = QDir(root).filePath(QStringLiteral("LaunchAgents"));
#ifdef Q_OS_MACOS
        if (mode != QLatin1String("native"))
            o.launchServicesIni = QDir(root).filePath(QStringLiteral("launchservices.ini"));
#endif
        return createNative(o, parent);
    }
    if (mode == QLatin1String("fake") || (sandboxed && mode != QLatin1String("native")))
        return createFake(parent);
    return createNative(o, parent);
}

// ============================================================================== shared logic

namespace {
QPointer<OsIntegration> g_active;
OsIntegration::OpenUrlHook g_openUrlHook = nullptr;
} // namespace

OsIntegration::~OsIntegration() = default;

OsIntegration *OsIntegration::active()
{
    return g_active.data();
}

void OsIntegration::setOpenUrlHook(OpenUrlHook h)
{
    g_openUrlHook = h;
}

bool OsIntegration::openSystemPage(Assoc a)
{
    const QString url = systemPageUrl(a);
    if (url.isEmpty())
        return false;
    qInfo("octomx: OS integration: opening %s", qUtf8Printable(url));
    return g_openUrlHook ? g_openUrlHook(url) : QDesktopServices::openUrl(QUrl(url));
}

QString OsIntegration::assocName(Assoc a)
{
    switch (a) {
    case Assoc::Magnet: return QStringLiteral("magnet");
    case Assoc::Ed2k: return QStringLiteral("ed2k");
    case Assoc::Torrent: return QStringLiteral("torrent");
    }
    return QString();
}

QString OsIntegration::commandLine(bool minimized, const QString &argPlaceholder) const
{
    QStringList parts;
    parts << QLatin1Char('"') + QDir::toNativeSeparators(options.exePath) + QLatin1Char('"');
    for (const QString &a : options.exeArgs)
        parts << quoteArg(a);
    if (minimized)
        parts << QStringLiteral("--minimized");
    if (!argPlaceholder.isEmpty())
        parts << QLatin1Char('"') + argPlaceholder + QLatin1Char('"');
    return parts.join(QLatin1Char(' '));
}

void OsIntegration::attach(mx::Settings *s)
{
    m_settings = s;
    g_active = this;
    connect(s, &Settings::changed, this, [this](const QString &key, const QVariant &) { apply(key); });
    // [ren-1] legacy registrations (pre-5.0) for this copy of the program move to the current names first
    const QStringList moved = migrateLegacy();
    for (const QString &m : moved)
        qInfo("octomx: OS integration: %s (moved from a copy installed before 5.0)", qUtf8Printable(m));
    // [theme-1] OctoMX's own file type, always
    if (!registerThemeFiles())
        qInfo("octomx: OS integration: the theme file type could not be registered: %s", qUtf8Printable(mx::userText(lastError())));
    // start-up check: the autostart entry follows the setting both ways; associations are only
    // (re)claimed: never removed at start (another program may own them on purpose)
    if (s->b(misc::StartWithOs) != isAutostart())
        setAutostart(s->b(misc::StartWithOs));
    if (s->b(misc::CheckAssociations)) {
        for (Assoc a : kAllAssoc)
            if (s->b(assocKey(a)) && !isHandler(a))
                setHandler(a, true);
    }
    // [iss-7] what the system really does with each type, once in the log (problem reports)
    for (Assoc a : kAllAssoc) {
        const HandlerState st = handlerState(a);
        qInfo("octomx: OS integration: %s opens with %s%s", qUtf8Printable(assocName(a)),
              st.ours ? "OctoMX" : st.holder.isEmpty() ? "no program" : qUtf8Printable(userText(st.holder)),
              st.userOnly ? " (a choice of the user in the system settings: only the user can change it)" : "");
    }
}

void OsIntegration::apply(const QString &key)
{
    if (!m_settings)
        return;
    if (key == QLatin1String(misc::StartWithOs)) {
        setAutostart(m_settings->b(misc::StartWithOs));
        return;
    }
    for (Assoc a : kAllAssoc)
        if (key == assocKey(a))
            setHandler(a, m_settings->b(key));
}

} // namespace mx::ui

// SPDX-License-Identifier: GPL-3.0-or-later
// [ui-c] OsIntegration: fake backend driven by the settings, XDG backend under a root redirected
// below the build directory (also with xdg-mime / update-desktop-database running sandboxed), the
// registry layout over an INI file. Never touches the real HOME or registry.
// [ren-1] legacy registrations (copies installed before 5.0) that point at this copy move to the
// current names, others stay.
// [pkg-1] a system package's menu entry (/usr/share/applications/octomx.desktop, Exec through
// /usr/bin/octomx or the PATH) is read as this copy, registered for all users; the boxes change only
// the user's default, without a copy of the entry in the user's folder.
#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QSettings>
#include <QtCore/QStandardPaths>
#include <QtTest/QtTest>

#include "mock/mock_core.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/os_integration.h"

using namespace mx;
using namespace mx::ui;

namespace {
// [ren-1] the legacy names a copy installed before 5.0 registered (compatibility literals, the same as
// in src/ui/os_integration.cpp)
const QString kLegacyDesktopId = QStringLiteral("winmx-ng.desktop");
const QString kLegacyRunKey = QStringLiteral("Microsoft/Windows/CurrentVersion/Run/WinMX NG");
const QString kLegacyTorrentClass = QStringLiteral("WinMXNG.torrent");

QString readAll(const QString &p)
{
    QFile f(p);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}

QByteArray fileHash(const QString &p)
{
    QFile f(p);
    if (!f.open(QIODevice::ReadOnly))
        return "missing";
    return QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha1);
}

} // namespace

class TstOsIntegration : public QObject {
    Q_OBJECT
private:
    QString m_root;   // below the test binary (= the build tree)

    OsIntegration::Options opts(const QString &sub, bool tools) const
    {
        OsIntegration::Options o;
        o.exePath = QStringLiteral("/opt/OctoMX 5/bin/octomx");
        o.exeArgs = {QStringLiteral("--profile"), QStringLiteral("/data/my profile")};
        o.configHome = m_root + QLatin1Char('/') + sub + QStringLiteral("/config");
        o.dataHome = m_root + QLatin1Char('/') + sub + QStringLiteral("/data");
        o.runXdgTools = tools;
        o.registryIni = m_root + QLatin1Char('/') + sub + QStringLiteral("/registry.ini");
        // [iss-7] the system folders and the desktop of the lookup: inside the sandbox too
        o.configDirs = {m_root + QLatin1Char('/') + sub + QStringLiteral("/etc-xdg")};
        o.dataDirs = {m_root + QLatin1Char('/') + sub + QStringLiteral("/usr-share")};
        o.desktopsSet = true;
        o.registryMachineIni = m_root + QLatin1Char('/') + sub + QStringLiteral("/registry-machine.ini");
        return o;
    }
    static void write(const QString &path, const QByteArray &text)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(text);
    }
    static QString lastUrl;
    static bool recordUrl(const QString &url)
    {
        lastUrl = url;
        return true;
    }

private slots:
    void initTestCase()
    {
        m_root = QCoreApplication::applicationDirPath() + QStringLiteral("/tst_os_root");
        // [qa-1] the sandbox lives in the test's own build directory, never directly in $HOME (no machine path)
        QVERIFY(m_root.startsWith(QCoreApplication::applicationDirPath() + QLatin1Char('/')));
        QVERIFY(QDir::cleanPath(QCoreApplication::applicationDirPath()) != QDir::cleanPath(QDir::homePath()));
        QDir(m_root).removeRecursively();
        QVERIFY(QDir().mkpath(m_root));
    }

    void fakeFollowsSettings()
    {
        MockOptions mo;
        mo.frozen = true;
        std::unique_ptr<Core> core(createMockCoreWithOptions(QString(), mo));
        Settings *s = core->settings();
        s->setValue(keys::misc::AssociateEd2k, false);
        auto *os = static_cast<FakeOsIntegration *>(OsIntegration::createFake(this));
        os->attach(s);
        // start-up: associations claimed (checkAssociations on), autostart follows the setting (off)
        QVERIFY(os->isHandler(OsIntegration::Assoc::Magnet));
        QVERIFY(os->isHandler(OsIntegration::Assoc::Torrent));
        QVERIFY(!os->isHandler(OsIntegration::Assoc::Ed2k));
        QVERIFY(!os->isAutostart());
        s->setValue(keys::misc::StartWithOs, true);
        QVERIFY(os->isAutostart());
        s->setValue(keys::misc::AssociateEd2k, true);
        QVERIFY(os->isHandler(OsIntegration::Assoc::Ed2k));
        s->setValue(keys::misc::AssociateMagnet, false);
        QVERIFY(!os->isHandler(OsIntegration::Assoc::Magnet));
        QVERIFY(os->log.contains(QStringLiteral("autostart=1")));
        delete os;
    }

    void sandboxedAppUsesFake()
    {
        // [ui-e] MX_OS_ROOT (toolchain/env.sh) is restored afterwards, whatever happens below
        const QByteArray savedRoot = qgetenv("MX_OS_ROOT");
        struct Restore {
            QByteArray v;
            ~Restore() { v.isEmpty() ? qunsetenv("MX_OS_ROOT") : qputenv("MX_OS_ROOT", v); }
        } restore{savedRoot};
        qunsetenv("MX_OS_ROOT");
        qputenv("MX_OS_INTEGRATION", "");
        std::unique_ptr<OsIntegration> os(OsIntegration::createForApp(true, {}));
        QVERIFY(os);
        QCOMPARE(os->backendName(), QStringLiteral("fake"));
        qputenv("MX_OS_INTEGRATION", "off");
        QVERIFY(!OsIntegration::createForApp(false, {}));
        qunsetenv("MX_OS_INTEGRATION");
        qputenv("MX_OS_ROOT", QFile::encodeName(m_root + QStringLiteral("/approot")));
        std::unique_ptr<OsIntegration> os2(OsIntegration::createForApp(true, {}));
        QVERIFY(os2->backendName().contains(QStringLiteral("redirected")) || os2->backendName().contains(QStringLiteral("registry"))
                || os2->backendName() == QLatin1String("macos-test"));   // [mac-1] LaunchAgent + Launch Services seam
    }

    // [ui-e] with MX_OS_ROOT set, the app's backend writes only below the root and never runs the
    // desktop tools (a fake xdg-mime / update-desktop-database on PATH must stay untouched)
    void osRootRedirectsAndSkipsTools()
    {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        QSKIP("XDG tools are Linux only (the macOS backend under MX_OS_ROOT: tst_mac appUsesRootOnMac)");
#else
        const QString bin = m_root + QStringLiteral("/fakebin"), marker = m_root + QStringLiteral("/tool-ran");
        QVERIFY(QDir().mkpath(bin));
        QFile::remove(marker);
        for (const char *tool : {"xdg-mime", "update-desktop-database"}) {
            QFile f(bin + QLatin1Char('/') + QLatin1String(tool));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QStringLiteral("#!/bin/sh\necho \"$0 $*\" >> '%1'\n").arg(marker).toUtf8());
            f.close();
            f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        }
        const QByteArray savedPath = qgetenv("PATH"), savedRoot = qgetenv("MX_OS_ROOT");
        qputenv("PATH", QFile::encodeName(bin) + ':' + savedPath);
        qputenv("MX_OS_ROOT", QFile::encodeName(m_root + QStringLiteral("/approot2")));
        qunsetenv("MX_OS_INTEGRATION");
        {
            std::unique_ptr<OsIntegration> os(OsIntegration::createForApp(false, {}));
            QVERIFY(os);
            QVERIFY(os->backendName().contains(QStringLiteral("redirected")));
            QVERIFY(os->setHandler(OsIntegration::Assoc::Magnet, true));
            QVERIFY(os->isHandler(OsIntegration::Assoc::Magnet));
        }
        qputenv("PATH", savedPath);
        savedRoot.isEmpty() ? qunsetenv("MX_OS_ROOT") : qputenv("MX_OS_ROOT", savedRoot);
        QVERIFY2(!QFile::exists(marker), "a desktop tool was started although MX_OS_ROOT redirects the backend");
        QVERIFY(QFile::exists(m_root + QStringLiteral("/approot2/config/mimeapps.list")));
#endif
    }

    void xdgBackend()
    {
#ifdef Q_OS_WIN
        QSKIP("the XDG backend is not used on Windows");
#endif
        const OsIntegration::Options o = opts(QStringLiteral("xdg"), false);
        std::unique_ptr<OsIntegration> os(OsIntegration::createXdg(o));
        QVERIFY(!os->isAutostart());
        QVERIFY(os->setAutostart(true));
        QVERIFY(os->isAutostart());
        const QString autostart = readAll(o.configHome + QStringLiteral("/autostart/octomx.desktop"));
        QVERIFY(autostart.contains(QStringLiteral("Exec=\"/opt/OctoMX 5/bin/octomx\" --profile \"/data/my profile\" --minimized\n")));
        QVERIFY(os->setAutostart(false));
        QVERIFY(!os->isAutostart());
        QVERIFY(!QFile::exists(o.configHome + QStringLiteral("/autostart/octomx.desktop")));

        // a foreign default for .torrent and an unrelated entry must survive
        QDir().mkpath(o.configHome);
        QFile f(o.configHome + QStringLiteral("/mimeapps.list"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("[Default Applications]\ntext/plain=gedit.desktop\napplication/x-bittorrent=other.desktop\n");
        f.close();
        QVERIFY(os->setHandler(OsIntegration::Assoc::Magnet, true));
        QVERIFY(os->setHandler(OsIntegration::Assoc::Torrent, true));
        QVERIFY(os->isHandler(OsIntegration::Assoc::Magnet));
        QVERIFY(os->isHandler(OsIntegration::Assoc::Torrent));
        QVERIFY(!os->isHandler(OsIntegration::Assoc::Ed2k));
        const QString app = readAll(o.dataHome + QStringLiteral("/applications/octomx.desktop"));
        QVERIFY(app.contains(QStringLiteral("MimeType=x-scheme-handler/magnet;application/x-bittorrent;")));
        QVERIFY(app.contains(QStringLiteral("%U")));
        QString list = readAll(o.configHome + QStringLiteral("/mimeapps.list"));
        QVERIFY(list.contains(QStringLiteral("text/plain=gedit.desktop")));
        QVERIFY(list.contains(QStringLiteral("x-scheme-handler/magnet=octomx.desktop")));
        QVERIFY(list.contains(QStringLiteral("application/x-bittorrent=octomx.desktop")));
        QVERIFY(os->setHandler(OsIntegration::Assoc::Magnet, false));
        QVERIFY(!os->isHandler(OsIntegration::Assoc::Magnet));
        QVERIFY(os->isHandler(OsIntegration::Assoc::Torrent));
        list = readAll(o.configHome + QStringLiteral("/mimeapps.list"));
        QVERIFY(!list.contains(QStringLiteral("x-scheme-handler/magnet=")));
        QVERIFY(list.contains(QStringLiteral("text/plain=gedit.desktop")));
        QVERIFY(os->setHandler(OsIntegration::Assoc::Torrent, false));
        QVERIFY(!QFile::exists(o.dataHome + QStringLiteral("/applications/octomx.desktop")));
    }

    void xdgToolsStaySandboxed()
    {
#ifdef Q_OS_WIN
        QSKIP("the XDG backend is not used on Windows");
#endif
        // [ui-e] a redirected backend writes its files into the root and starts no desktop tool at all
        const QString realList = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/mimeapps.list");
        const QByteArray before = fileHash(realList);
        const OsIntegration::Options o = opts(QStringLiteral("xdgtools"), true);
        std::unique_ptr<OsIntegration> os(OsIntegration::createXdg(o));
        QVERIFY(os->setHandler(OsIntegration::Assoc::Ed2k, true));
        QVERIFY(os->isHandler(OsIntegration::Assoc::Ed2k));
        QCOMPARE(fileHash(realList), before);
        QVERIFY(!QFile::exists(o.dataHome + QStringLiteral("/applications/mimeinfo.cache")));
        QVERIFY(QFile::exists(o.dataHome + QStringLiteral("/applications/octomx.desktop")));
    }

    void registryLayout()
    {
        const OsIntegration::Options o = opts(QStringLiteral("reg"), false);
        std::unique_ptr<OsIntegration> os(OsIntegration::createRegistry(o));
        QVERIFY(os->setAutostart(true));
        QVERIFY(os->isAutostart());
        QSettings ini(o.registryIni, QSettings::IniFormat);
        const QString run = ini.value(QStringLiteral("Microsoft/Windows/CurrentVersion/Run/OctoMX")).toString();
        QCOMPARE(run, QStringLiteral("\"%1\" --profile \"/data/my profile\" --minimized").arg(QDir::toNativeSeparators(o.exePath)));
        for (auto a : {OsIntegration::Assoc::Magnet, OsIntegration::Assoc::Ed2k, OsIntegration::Assoc::Torrent})
            QVERIFY(os->setHandler(a, true));
        ini.sync();
        QCOMPARE(ini.value(QStringLiteral("Classes/magnet/URL Protocol")).toString(), QString());
        QVERIFY(ini.contains(QStringLiteral("Classes/magnet/URL Protocol")));
        QVERIFY(ini.value(QStringLiteral("Classes/ed2k/shell/open/command/.")).toString().endsWith(QStringLiteral(" \"%1\"")));
        QCOMPARE(ini.value(QStringLiteral("Classes/.torrent/.")).toString(), QStringLiteral("OctoMX.torrent"));
        QVERIFY(os->isHandler(OsIntegration::Assoc::Torrent));
        // [iss-7] our own ProgIDs and Capabilities, so that Default apps lists OctoMX
        QVERIFY(ini.value(QStringLiteral("Classes/OctoMX.magnet/shell/open/command/.")).toString().contains(QStringLiteral("octomx")));
        QVERIFY(ini.contains(QStringLiteral("Classes/OctoMX.magnet/URL Protocol")));
        QCOMPARE(ini.value(QStringLiteral("Classes/OctoMX.magnet/Application/ApplicationName")).toString(), QStringLiteral("OctoMX"));
        QCOMPARE(ini.value(QStringLiteral("RegisteredApplications/OctoMX")).toString(), QStringLiteral("Software\\OctoMX\\Capabilities"));
        QCOMPARE(ini.value(QStringLiteral("OctoMX/Capabilities/URLAssociations/magnet")).toString(), QStringLiteral("OctoMX.magnet"));
        QCOMPARE(ini.value(QStringLiteral("OctoMX/Capabilities/URLAssociations/ed2k")).toString(), QStringLiteral("OctoMX.ed2k"));
        QCOMPARE(ini.value(QStringLiteral("OctoMX/Capabilities/FileAssociations/.torrent")).toString(), QStringLiteral("OctoMX.torrent"));
        QVERIFY(!ini.value(QStringLiteral("OctoMX/Capabilities/ApplicationDescription")).toString().isEmpty());
        QVERIFY(ini.contains(QStringLiteral("Classes/.torrent/OpenWithProgids/OctoMX.torrent")));
        // a handler that belongs to another program is left alone
        ini.setValue(QStringLiteral("Classes/ed2k/shell/open/command/."), QStringLiteral("\"C:\\eMule\\emule.exe\" \"%1\""));
        ini.sync();
        QVERIFY(!os->isHandler(OsIntegration::Assoc::Ed2k));
        QVERIFY(os->setHandler(OsIntegration::Assoc::Ed2k, false));
        QSettings ini2(o.registryIni, QSettings::IniFormat);
        QVERIFY(ini2.value(QStringLiteral("Classes/ed2k/shell/open/command/.")).toString().contains(QStringLiteral("emule")));
        QVERIFY(os->setHandler(OsIntegration::Assoc::Torrent, false));
        QVERIFY(os->setAutostart(false));
        QSettings ini3(o.registryIni, QSettings::IniFormat);
        QVERIFY(!ini3.contains(QStringLiteral("Classes/.torrent/.")));
        QVERIFY(!ini3.contains(QStringLiteral("Microsoft/Windows/CurrentVersion/Run/OctoMX")));
        QVERIFY(!ini3.contains(QStringLiteral("Classes/OctoMX.torrent/shell/open/command/.")));
        QVERIFY(!ini3.contains(QStringLiteral("OctoMX/Capabilities/FileAssociations/.torrent")));
        QVERIFY(ini3.contains(QStringLiteral("RegisteredApplications/OctoMX")));   // magnet: is still ours
        QVERIFY(os->setHandler(OsIntegration::Assoc::Magnet, false));
        QSettings ini4(o.registryIni, QSettings::IniFormat);
        QVERIFY(!ini4.contains(QStringLiteral("RegisteredApplications/OctoMX")));
        QVERIFY(!ini4.contains(QStringLiteral("OctoMX/Capabilities/ApplicationName")));
        QVERIFY(!ini4.contains(QStringLiteral("Classes/magnet/shell/open/command/.")));
    }

    // [iss-7] Windows: the user chose another program in Default apps (UserChoice, which no program
    // can write): the box does not pretend, the state names the program and says what to do; the
    // scheme key alone (no UserChoice) is ours after setHandler
    void registryUserChoice()
    {
        const OsIntegration::Options o = opts(QStringLiteral("regchoice"), false);
        const QString qbt = QStringLiteral("\"C:\\Program Files\\qBittorrent\\qbittorrent.exe\" \"%1\"");
        {
            // what a qBittorrent install leaves in HKLM: its ProgIDs and Capabilities
            QSettings m(o.registryMachineIni, QSettings::IniFormat);
            m.setValue(QStringLiteral("Classes/qBittorrent.Url.Magnet/shell/open/command/."), qbt);
            m.setValue(QStringLiteral("Classes/qBittorrent.File.Torrent/shell/open/command/."), qbt);
            m.setValue(QStringLiteral("Classes/magnet/shell/open/command/."), qbt);
            m.setValue(QStringLiteral("RegisteredApplications/qBittorrent"), QStringLiteral("Software\\qBittorrent\\Capabilities"));
            m.setValue(QStringLiteral("qBittorrent/Capabilities/ApplicationName"), QStringLiteral("qBittorrent"));
            m.setValue(QStringLiteral("qBittorrent/Capabilities/UrlAssociations/magnet"), QStringLiteral("qBittorrent.Url.Magnet"));
            // and the user's choice for magnet: and .torrent
            QSettings u(o.registryIni, QSettings::IniFormat);
            u.setValue(QStringLiteral("Microsoft/Windows/Shell/Associations/UrlAssociations/magnet/UserChoice/ProgId"), QStringLiteral("qBittorrent.Url.Magnet"));
            u.setValue(QStringLiteral("Microsoft/Windows/Shell/Associations/UrlAssociations/magnet/UserChoice/Hash"), QStringLiteral("dGVzdA=="));
            u.setValue(QStringLiteral("Microsoft/Windows/CurrentVersion/Explorer/FileExts/.torrent/UserChoice/ProgId"), QStringLiteral("qBittorrent.File.Torrent"));
        }
        std::unique_ptr<OsIntegration> os(OsIntegration::createRegistry(o));
        using A = OsIntegration::Assoc;
        // before: qBittorrent has them (HKLM scheme key for ed2k? none: no program)
        QCOMPARE(os->handlerState(A::Magnet).holder, QStringLiteral("qBittorrent"));
        QVERIFY(os->handlerState(A::Magnet).userOnly);
        QVERIFY(os->handlerState(A::Ed2k).holder.isEmpty() && !os->handlerState(A::Ed2k).userOnly);
        for (A a : {A::Magnet, A::Ed2k, A::Torrent})
            QVERIFY(os->setHandler(a, true));
        // the registration is written (the old check read only this key: it said "ours")
        QSettings u(o.registryIni, QSettings::IniFormat);
        QVERIFY(u.value(QStringLiteral("Classes/magnet/shell/open/command/.")).toString().contains(QStringLiteral("octomx")));
        // but the user's choice wins: not ours, who has it, what to do
        const OsIntegration::HandlerState m = os->handlerState(A::Magnet);
        QVERIFY(!m.ours && !os->isHandler(A::Magnet));
        QCOMPARE(m.holder, QStringLiteral("qBittorrent"));
        QVERIFY(m.userOnly);
        // [links-1] the box opens Windows Settings: the note says to check it, pageNote what to do there
        QVERIFY2(m.note.contains(QStringLiteral("check the box to open Windows Settings")), qPrintable(m.note));
        QVERIFY2(m.pageNote.startsWith(QStringLiteral("Opened Windows Settings: click ")) && m.pageNote.contains(QStringLiteral("MAGNET")),
                 qPrintable(m.pageNote));
        QVERIFY(os->handlerState(A::Ed2k).pageNote.isEmpty());   // not the user's alone: no page needed
        {
            // [links-1] Windows 11: OctoMX's own page in Settings, by the name it has under HKCU's
            // RegisteredApplications (registeredAppUser; registeredAppMachine would be HKLM's)
            OsIntegration::Options o11 = o;
            o11.windowsRelease = 11;
            std::unique_ptr<OsIntegration> w11(OsIntegration::createRegistry(o11));
            QCOMPARE(w11->systemPageUrl(A::Magnet), QStringLiteral("ms-settings:defaultapps?registeredAppUser=OctoMX"));
            QSettings reg(o.registryIni, QSettings::IniFormat);
            reg.beginGroup(QStringLiteral("RegisteredApplications"));
            QCOMPARE(reg.childKeys(), QStringList{QStringLiteral("OctoMX")});
            reg.endGroup();
            const OsIntegration::HandlerState m11 = w11->handlerState(A::Magnet);
            QCOMPARE(m11.note, QStringLiteral("Windows lets only you change this: check the box to open Windows Settings and choose OctoMX there."));
            QCOMPARE(m11.pageNote, QStringLiteral("Opened Windows Settings: click MAGNET under OctoMX and choose OctoMX."));
            QVERIFY(w11->handlerState(A::Torrent).pageNote.contains(QStringLiteral(".torrent under OctoMX")));
            o11.windowsRelease = 10;
            std::unique_ptr<OsIntegration> w10(OsIntegration::createRegistry(o11));
            QCOMPARE(w10->systemPageUrl(A::Magnet), QStringLiteral("ms-settings:defaultapps"));
        }
        const OsIntegration::HandlerState t = os->handlerState(A::Torrent);
        QVERIFY(!t.ours && t.userOnly);
        QCOMPARE(t.holder, QStringLiteral("qbittorrent"));   // no Capabilities entry: the program file's name
        QVERIFY(t.pageNote.contains(QStringLiteral(".torrent")));   // [links-1] the steps in Windows Settings name it
        QVERIFY(os->isHandler(A::Ed2k));   // no choice of the user: the scheme key decides
        // the system page
        QVERIFY(os->hasSystemPage());
        QVERIFY(os->systemPageUrl(A::Magnet).startsWith(QStringLiteral("ms-settings:defaultapps")));
        OsIntegration::setOpenUrlHook(&TstOsIntegration::recordUrl);
        lastUrl.clear();
        QVERIFY(os->openSystemPage(A::Magnet));
        QCOMPARE(lastUrl, os->systemPageUrl(A::Magnet));
        OsIntegration::setOpenUrlHook(nullptr);
        // the user picks OctoMX in Default apps (Windows writes our ProgID into UserChoice)
        u.setValue(QStringLiteral("Microsoft/Windows/Shell/Associations/UrlAssociations/magnet/UserChoice/ProgId"), QStringLiteral("OctoMX.magnet"));
        u.setValue(QStringLiteral("Microsoft/Windows/CurrentVersion/Explorer/FileExts/.torrent/UserChoice/ProgId"), QStringLiteral("OctoMX.torrent"));
        u.sync();
        QVERIFY(os->isHandler(A::Magnet) && os->isHandler(A::Torrent));
        // a choice of the scheme key itself is the scheme key's command: ours
        u.setValue(QStringLiteral("Microsoft/Windows/Shell/Associations/UrlAssociations/magnet/UserChoice/ProgId"), QStringLiteral("magnet"));
        u.sync();
        QVERIFY(os->isHandler(A::Magnet));
        // the newer key of Windows 11 wins over UserChoice
        u.setValue(QStringLiteral("Microsoft/Windows/Shell/Associations/UrlAssociations/magnet/UserChoiceLatest/ProgId/ProgId"),
                   QStringLiteral("qBittorrent.Url.Magnet"));
        u.sync();
        QCOMPARE(os->handlerState(A::Magnet).holder, QStringLiteral("qBittorrent"));
        // unchecking gives back only what is ours: qBittorrent's ProgID and HKLM key stay
        QVERIFY(os->setHandler(A::Magnet, false));
        QSettings m2(o.registryMachineIni, QSettings::IniFormat);
        QCOMPARE(m2.value(QStringLiteral("Classes/magnet/shell/open/command/.")).toString(), qbt);
        u.remove(QStringLiteral("Microsoft/Windows/Shell/Associations/UrlAssociations/magnet"));
        u.sync();
        // without a choice and without our key: HKLM's scheme key, qBittorrent's program
        QCOMPARE(os->handlerState(A::Magnet).holder, QStringLiteral("qbittorrent"));
        QVERIFY(!os->handlerState(A::Magnet).userOnly);
    }

    // [links-1] "Check these associations at every start" while the user gave magnet: to another program
    // (UserChoice): each start registers OctoMX for it again (ProgID, Capabilities, RegisteredApplications:
    // what Windows Settings needs to offer OctoMX for MAGNET), changes nothing else, opens no page and asks
    // nothing; the setting stays on. With the setting off nothing is registered for the type.
    void registryStartupWithUserChoice()
    {
        const OsIntegration::Options o = opts(QStringLiteral("regstart"), false);
        const QString choice = QStringLiteral("Microsoft/Windows/Shell/Associations/UrlAssociations/magnet/UserChoice/ProgId");
        {
            QSettings u(o.registryIni, QSettings::IniFormat);
            u.setValue(choice, QStringLiteral("qBittorrent.Url.Magnet"));
            u.setValue(QStringLiteral("Classes/qBittorrent.Url.Magnet/shell/open/command/."), QStringLiteral("\"C:\\qbt\\qbittorrent.exe\" \"%1\""));
        }
        MockOptions mo;
        mo.frozen = true;
        std::unique_ptr<Core> core(createMockCoreWithOptions(QString(), mo));
        Settings *s = core->settings();
        QVERIFY(s->b(keys::misc::CheckAssociations) && s->b(keys::misc::AssociateMagnet));
        OsIntegration::setOpenUrlHook(&TstOsIntegration::recordUrl);
        lastUrl.clear();
        auto registered = [&o] {
            QSettings u(o.registryIni, QSettings::IniFormat);
            return u.value(QStringLiteral("OctoMX/Capabilities/URLAssociations/magnet")).toString() == QLatin1String("OctoMX.magnet") &&
                   u.contains(QStringLiteral("RegisteredApplications/OctoMX")) &&
                   u.contains(QStringLiteral("Classes/OctoMX.magnet/shell/open/command/."));
        };
        for (int start = 0; start < 2; ++start) {
            std::unique_ptr<OsIntegration> os(OsIntegration::createRegistry(o));
            os->attach(s);
            QVERIFY(registered());
            const OsIntegration::HandlerState st = os->handlerState(OsIntegration::Assoc::Magnet);
            QVERIFY(!st.ours && st.userOnly);
            QVERIFY(os->isHandler(OsIntegration::Assoc::Ed2k));
            QSettings u(o.registryIni, QSettings::IniFormat);
            QCOMPARE(u.value(choice).toString(), QStringLiteral("qBittorrent.Url.Magnet"));   // the user's choice is untouched
        }
        QVERIFY(lastUrl.isEmpty());   // no page at start
        QVERIFY(s->b(keys::misc::AssociateMagnet));
        // the setting off: the registration for magnet: goes (and is not made at the next start)
        s->setValue(keys::misc::AssociateMagnet, false);
        {
            std::unique_ptr<OsIntegration> os(OsIntegration::createRegistry(o));
            os->attach(s);
            QVERIFY(os->setHandler(OsIntegration::Assoc::Magnet, false));
            QVERIFY(!registered());
            std::unique_ptr<OsIntegration> again(OsIntegration::createRegistry(o));
            again->attach(s);
            QVERIFY(!registered());
        }
        OsIntegration::setOpenUrlHook(nullptr);
    }

    // [iss-7] Linux: the lookup of xdg-mime; a desktop-specific list wins over mimeapps.list (the
    // box used to read mimeapps.list only), a system default loses against the user's; checking
    // the box changes the list that decides; unchecking gives back only our own entries
    void xdgEffectiveDefault()
    {
#ifdef Q_OS_WIN
        QSKIP("the XDG backend is not used on Windows");
#endif
        OsIntegration::Options o = opts(QStringLiteral("xdgeff"), false);
        o.desktops = {QStringLiteral("GNOME")};
        const QString sys = o.dataDirs.first() + QStringLiteral("/applications/");
        write(sys + QStringLiteral("org.qbittorrent.qBittorrent.desktop"),
              "[Desktop Entry]\nType=Application\nName=qBittorrent\nExec=qbittorrent %U\n"
              "MimeType=application/x-bittorrent;x-scheme-handler/magnet;\n");
        write(sys + QStringLiteral("mimeinfo.cache"), "[MIME Cache]\nx-scheme-handler/magnet=org.qbittorrent.qBittorrent.desktop;\n");
        std::unique_ptr<OsIntegration> os(OsIntegration::createXdg(o));
        using A = OsIntegration::Assoc;
        // nothing chosen: the cache of desktop files names qBittorrent
        QCOMPARE(os->handlerState(A::Magnet).holder, QStringLiteral("qBittorrent"));
        QVERIFY(!os->handlerState(A::Magnet).userOnly);
        // a system default (/etc/xdg/gnome-mimeapps.list) loses against the user's mimeapps.list
        write(o.configDirs.first() + QStringLiteral("/gnome-mimeapps.list"),
              "[Default Applications]\nx-scheme-handler/magnet=org.qbittorrent.qBittorrent.desktop\n");
        QVERIFY(os->setHandler(A::Magnet, true));
        QVERIFY(os->isHandler(A::Magnet));
        // the user's own desktop-specific list wins over mimeapps.list
        write(o.configHome + QStringLiteral("/gnome-mimeapps.list"),
              "[Default Applications]\nx-scheme-handler/magnet=org.qbittorrent.qBittorrent.desktop\ntext/plain=gedit.desktop\n"
              "[Removed Associations]\nx-scheme-handler/magnet=octomx.desktop;\n");
        QVERIFY(readAll(o.configHome + QStringLiteral("/mimeapps.list")).contains(QStringLiteral("x-scheme-handler/magnet=octomx.desktop")));
        QVERIFY(!os->isHandler(A::Magnet));
        QCOMPARE(os->handlerState(A::Magnet).holder, QStringLiteral("qBittorrent"));
        // checking again changes that list too
        QVERIFY(os->setHandler(A::Magnet, true));
        QVERIFY(os->isHandler(A::Magnet));
        const QString gnome = readAll(o.configHome + QStringLiteral("/gnome-mimeapps.list"));
        QVERIFY(gnome.contains(QStringLiteral("x-scheme-handler/magnet=octomx.desktop\n")));
        QVERIFY(gnome.contains(QStringLiteral("text/plain=gedit.desktop")));
        QVERIFY(!gnome.contains(QStringLiteral("[Removed Associations]\nx-scheme-handler/magnet")));
        // a type the user's desktop list does not name stays out of it
        QVERIFY(os->setHandler(A::Torrent, true));
        QVERIFY(!readAll(o.configHome + QStringLiteral("/gnome-mimeapps.list")).contains(QStringLiteral("application/x-bittorrent")));
        QVERIFY(os->isHandler(A::Torrent));
        // unchecking: our entries go everywhere, the type falls back to the system's choice
        QVERIFY(os->setHandler(A::Magnet, false));
        QVERIFY(!readAll(o.configHome + QStringLiteral("/gnome-mimeapps.list")).contains(QStringLiteral("magnet=octomx")));
        QCOMPARE(os->handlerState(A::Magnet).holder, QStringLiteral("qBittorrent"));
        // our desktop file of another copy (another folder) is not "ours"
        write(o.dataHome + QStringLiteral("/applications/octomx.desktop"),
              "[Desktop Entry]\nType=Application\nName=OctoMX\nExec=/elsewhere/bin/octomx %U\nMimeType=application/x-bittorrent;\n");
        QVERIFY(!os->isHandler(A::Torrent));
        QVERIFY(os->handlerState(A::Torrent).holder.contains(QStringLiteral("/elsewhere/bin")));
        QVERIFY(!os->hasSystemPage());
    }

    // [iss-7] checking a box from the package writes the same menu entry as install-desktop-entry.sh
    // (the start script, the icon) and unchecking the last type keeps it in the menu
    void xdgPackageEntry()
    {
#ifdef Q_OS_WIN
        QSKIP("the XDG backend is not used on Windows");
#endif
        OsIntegration::Options o = opts(QStringLiteral("xdgpkg"), false);
        const QString pkg = m_root + QStringLiteral("/xdgpkg/OctoMX-5.14-linux-x86_64");
        o.exePath = pkg + QStringLiteral("/bin/octomx");
        o.exeArgs.clear();
        write(pkg + QStringLiteral("/octomx"), "#!/bin/sh\n");
        write(pkg + QStringLiteral("/share/applications/octomx.desktop"),
              "[Desktop Entry]\nType=Application\nName=OctoMX\nExec=@PREFIX@/octomx %U\nTryExec=@PREFIX@/octomx\nIcon=octomx\n"
              "MimeType=x-scheme-handler/magnet;x-scheme-handler/ed2k;application/x-bittorrent;\nStartupWMClass=octomx\n");
        write(pkg + QStringLiteral("/share/icons/hicolor/48x48/apps/octomx.png"), "icon");
        std::unique_ptr<OsIntegration> os(OsIntegration::createXdg(o));
        QVERIFY(os->setHandler(OsIntegration::Assoc::Magnet, true));
        const QString app = readAll(o.dataHome + QStringLiteral("/applications/octomx.desktop"));
        QVERIFY2(app.contains(QStringLiteral("Exec=%1/octomx %U\n").arg(pkg)), qPrintable(app));
        QVERIFY(app.contains(QStringLiteral("Icon=octomx\n")));
        QVERIFY(app.contains(QStringLiteral("StartupWMClass=octomx")));
        QVERIFY(app.contains(QStringLiteral("MimeType=x-scheme-handler/magnet;\n")));
        QVERIFY(QFile::exists(o.dataHome + QStringLiteral("/icons/hicolor/48x48/apps/octomx.png")));
        QVERIFY(os->isHandler(OsIntegration::Assoc::Magnet));
        QVERIFY(os->setHandler(OsIntegration::Assoc::Magnet, false));
        const QString after = readAll(o.dataHome + QStringLiteral("/applications/octomx.desktop"));
        QVERIFY(after.contains(QStringLiteral("Icon=octomx")));
        QVERIFY(!after.contains(QStringLiteral("MimeType=")));
        QVERIFY(!os->isHandler(OsIntegration::Assoc::Magnet));
    }

    // [pkg-1] OctoMX installed by a system package: its entry in the system's applications folder lists
    // the three types for all users (what tools/release/pack-deb.sh installs and update-desktop-database
    // puts into mimeinfo.cache)
    void xdgSystemPackage()
    {
#ifdef Q_OS_WIN
        QSKIP("the XDG backend is not used on Windows");
#endif
        OsIntegration::Options o = opts(QStringLiteral("xdgsys"), false);
        const QString base = m_root + QStringLiteral("/xdgsys");
        const QString pkg = base + QStringLiteral("/opt/octomx");
        o.exePath = pkg + QStringLiteral("/bin/octomx");
        o.exeArgs.clear();
        write(pkg + QStringLiteral("/octomx"), "#!/bin/sh\n");
        QFile::setPermissions(pkg + QStringLiteral("/octomx"), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        write(pkg + QStringLiteral("/bin/octomx"), "elf");
        write(pkg + QStringLiteral("/share/applications/octomx.desktop"),
              "[Desktop Entry]\nType=Application\nName=OctoMX\nExec=@PREFIX@/octomx %U\nIcon=octomx\n"
              "MimeType=x-scheme-handler/magnet;x-scheme-handler/ed2k;application/x-bittorrent;\n");
        // /usr/bin/octomx -> /opt/octomx/octomx, the entry starts the link
        QDir().mkpath(base + QStringLiteral("/usr-bin"));
        QVERIFY(QFile::link(pkg + QStringLiteral("/octomx"), base + QStringLiteral("/usr-bin/octomx")));
        const QString sys = o.dataDirs.first() + QStringLiteral("/applications/");
        write(sys + QStringLiteral("octomx.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=OctoMX\nExec=%1/usr-bin/octomx %U\nIcon=octomx\n"
                             "MimeType=x-scheme-handler/magnet;x-scheme-handler/ed2k;application/x-bittorrent;\n").arg(base).toUtf8());
        write(sys + QStringLiteral("org.qbittorrent.qBittorrent.desktop"),
              "[Desktop Entry]\nType=Application\nName=qBittorrent\nExec=qbittorrent %U\nMimeType=application/x-bittorrent;\n");
        write(sys + QStringLiteral("mimeinfo.cache"), "[MIME Cache]\napplication/x-bittorrent=org.qbittorrent.qBittorrent.desktop;octomx.desktop;\n"
                                                      "x-scheme-handler/ed2k=octomx.desktop;\nx-scheme-handler/magnet=octomx.desktop;\n");
        std::unique_ptr<OsIntegration> os(OsIntegration::createXdg(o));
        using A = OsIntegration::Assoc;
        // nothing chosen by the user: the system's cache names the package's entry, read as this copy
        for (A a : {A::Magnet, A::Ed2k}) {
            const OsIntegration::HandlerState st = os->handlerState(a);
            QVERIFY(st.ours);
            QVERIFY(st.systemWide);
            QVERIFY(st.holder.isEmpty());
        }
        // another program comes first for .torrent: named, OctoMX still offered to all users
        OsIntegration::HandlerState t = os->handlerState(A::Torrent);
        QVERIFY(!t.ours && t.systemWide);
        QCOMPARE(t.holder, QStringLiteral("qBittorrent"));
        // checking makes OctoMX the user's default, without a copy of the entry in the user's folder
        QVERIFY(os->setHandler(A::Torrent, true));
        QVERIFY(os->isHandler(A::Torrent));
        QVERIFY(!QFileInfo::exists(o.dataHome + QStringLiteral("/applications/octomx.desktop")));
        QVERIFY(readAll(o.configHome + QStringLiteral("/mimeapps.list")).contains(QStringLiteral("application/x-bittorrent=octomx.desktop")));
        // unchecking where the system would still pick OctoMX: the user's [Removed Associations] takes it away
        QVERIFY(os->setHandler(A::Magnet, false));
        QVERIFY(!os->isHandler(A::Magnet));
        QVERIFY(os->handlerState(A::Magnet).systemWide);
        QVERIFY(os->handlerState(A::Magnet).holder.isEmpty());   // "No program opens them now."
        QString list = readAll(o.configHome + QStringLiteral("/mimeapps.list"));
        QVERIFY2(list.contains(QStringLiteral("[Removed Associations]\nx-scheme-handler/magnet=octomx.desktop;")), qPrintable(list));
        QVERIFY(os->isHandler(A::Ed2k));   // the other types stay as they are
        // and checking again gives it back
        QVERIFY(os->setHandler(A::Magnet, true));
        QVERIFY(os->isHandler(A::Magnet));
        list = readAll(o.configHome + QStringLiteral("/mimeapps.list"));
        QVERIFY2(!list.contains(QStringLiteral("[Removed Associations]\nx-scheme-handler/magnet")), qPrintable(list));
        QVERIFY(!QFileInfo::exists(o.dataHome + QStringLiteral("/applications/octomx.desktop")));
        // the entry may name the program through the PATH ("octomx %U"), as distribution entries do
        write(sys + QStringLiteral("octomx.desktop"),
              "[Desktop Entry]\nType=Application\nName=OctoMX\nExec=octomx %U\nMimeType=x-scheme-handler/ed2k;\n");
        const QByteArray path = qgetenv("PATH");
        qputenv("PATH", (base + QStringLiteral("/usr-bin:")).toUtf8() + path);
        QVERIFY(os->isHandler(A::Ed2k));
        QVERIFY(os->handlerState(A::Ed2k).systemWide);
        QVERIFY(!os->handlerState(A::Torrent).systemWide);   // that entry no longer lists .torrent
        qputenv("PATH", path);
        // an entry of another copy in the system folder is not ours and not "registered for OctoMX"
        write(sys + QStringLiteral("octomx.desktop"),
              "[Desktop Entry]\nType=Application\nName=OctoMX\nExec=/elsewhere/octomx %U\nMimeType=x-scheme-handler/ed2k;\n");
        QVERIFY(!os->isHandler(A::Ed2k));
        QVERIFY(!os->handlerState(A::Ed2k).systemWide);
    }

    // [ver-1] the theme file type: the system package has the type and the hidden entry for all users
    // (tools/release/pack-deb.sh), so this copy writes none for the user and takes away the copies an
    // OctoMX wrote there before; a file of the user's own and the files of another copy's package stay
    void xdgSystemThemeFiles()
    {
#ifdef Q_OS_WIN
        QSKIP("the XDG backend is not used on Windows");
#endif
        OsIntegration::Options o = opts(QStringLiteral("xdgsystheme"), false);
        const QString pkg = m_root + QStringLiteral("/xdgsystheme/opt/octomx");
        o.exePath = pkg + QStringLiteral("/bin/octomx");
        o.exeArgs.clear();
        write(pkg + QStringLiteral("/octomx"), "#!/bin/sh\n");
        QFile::setPermissions(pkg + QStringLiteral("/octomx"), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        write(pkg + QStringLiteral("/bin/octomx"), "elf");
        write(pkg + QStringLiteral("/share/applications/octomx.desktop"),
              "[Desktop Entry]\nType=Application\nName=OctoMX\nExec=@PREFIX@/octomx %U\nIcon=octomx\n");
        const QString userXml = o.dataHome + QStringLiteral("/mime/packages/octomx-theme.xml");
        const QString userEntry = o.dataHome + QStringLiteral("/applications/octomx-theme.desktop");
        std::unique_ptr<OsIntegration> os(OsIntegration::createXdg(o));
        // no package: the user's own files (theme-1), as before
        QVERIFY(os->registerThemeFiles());
        QVERIFY(QFileInfo::exists(userXml));
        QVERIFY(readAll(userEntry).contains(QStringLiteral("MimeType=application/x-octomx-theme;")));
        // the package's files (tools/release/files/deb/, what pack-deb.sh installs) are the same as the
        // user's, the program folder apart: the user's copies go, nothing new is written
        const QString debFiles = QStringLiteral(MX_SOURCE_DIR "/tools/release/files/deb/");
        const QString debXml = readAll(debFiles + QStringLiteral("octomx-theme.xml"));
        const QString debEntry = readAll(debFiles + QStringLiteral("octomx-theme.desktop"));
        QCOMPARE(debXml, readAll(userXml));
        QCOMPARE(QString(debEntry).replace(QStringLiteral("Exec=/opt/octomx/octomx %U"), QStringLiteral("Exec=%1/bin/octomx %U").arg(pkg)),
                 readAll(userEntry));
        const QString sys = o.dataDirs.first();
        write(sys + QStringLiteral("/mime/packages/octomx-theme.xml"), debXml.toUtf8());
        write(sys + QStringLiteral("/applications/octomx-theme.desktop"),
              QString(debEntry).replace(QStringLiteral("/opt/octomx/octomx"), pkg + QStringLiteral("/octomx")).toUtf8());
        QVERIFY(os->registerThemeFiles());
        QVERIFY(!QFileInfo::exists(userXml));
        QVERIFY(!QFileInfo::exists(userEntry));
        QVERIFY(os->registerThemeFiles());   // and stays so at every start
        QVERIFY(!QFileInfo::exists(userEntry));
        // a user's own entry of that name (not written by OctoMX) stays as it is
        write(userEntry, "[Desktop Entry]\nType=Application\nName=My theme opener\nExec=/usr/bin/true %U\nMimeType=application/x-octomx-theme;\n");
        QVERIFY(os->registerThemeFiles());
        QVERIFY(readAll(userEntry).contains(QStringLiteral("My theme opener")));
        QFile::remove(userEntry);
        // the system entry starts another copy: not this copy's package, the user's files are written
        write(sys + QStringLiteral("/applications/octomx-theme.desktop"),
              "[Desktop Entry]\nType=Application\nName=OctoMX\nExec=/elsewhere/octomx %U\nMimeType=application/x-octomx-theme;\n");
        QVERIFY(os->registerThemeFiles());
        QVERIFY(QFileInfo::exists(userXml));
        QVERIFY(readAll(userEntry).contains(QStringLiteral("Exec=%1/bin/octomx %U").arg(pkg)));
    }

    // [iss-7] the fake backend: a type another program keeps (the UI test seam)
    void fakeBlocked()
    {
        auto *os = static_cast<FakeOsIntegration *>(OsIntegration::createFake(this));
        os->holders[0] = QStringLiteral("qBittorrent");
        os->blocked[0] = true;
        QVERIFY(os->setHandler(OsIntegration::Assoc::Magnet, true));
        QVERIFY(!os->isHandler(OsIntegration::Assoc::Magnet));
        QCOMPARE(os->handlerState(OsIntegration::Assoc::Magnet).holder, QStringLiteral("qBittorrent"));
        QVERIFY(os->handlerState(OsIntegration::Assoc::Magnet).userOnly);
        os->blocked[0] = false;
        QVERIFY(os->setHandler(OsIntegration::Assoc::Magnet, true));
        QVERIFY(os->isHandler(OsIntegration::Assoc::Magnet));
        delete os;
    }

    // [ren-1] Linux: the legacy autostart entry and application / menu entry (Exec into this
    // program's folder) become octomx.desktop; mimeapps.list follows; the icons too
    void xdgLegacyMoved()
    {
#ifdef Q_OS_WIN
        QSKIP("the XDG backend is not used on Windows");
#endif
        OsIntegration::Options o = opts(QStringLiteral("xdglegacy"), false);
        const QString pkg = m_root + QStringLiteral("/xdglegacy/OctoMX-5.0-linux-x86_64");
        o.exePath = pkg + QStringLiteral("/bin/octomx");
        o.exeArgs.clear();
        auto write = [](const QString &path, const QByteArray &text) {
            QDir().mkpath(QFileInfo(path).absolutePath());
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(text);
        };
        // what 4.5 left: its autostart entry (bin/winmx), install-desktop-entry.sh's menu entry (./winmx)
        // with its icon, and the defaults in mimeapps.list; plus the new package's own template
        const QByteArray legacyId = kLegacyDesktopId.toLatin1();
        write(o.configHome + QStringLiteral("/autostart/") + kLegacyDesktopId,
              "[Desktop Entry]\nType=Application\nName=WinMX\nExec=" + QFile::encodeName(pkg) + "/bin/winmx --minimized\n");
        write(o.dataHome + QStringLiteral("/applications/") + kLegacyDesktopId,
              "[Desktop Entry]\nType=Application\nName=WinMX\nExec=" + QFile::encodeName(pkg) +
                  "/winmx %U\nIcon=winmx\nMimeType=x-scheme-handler/magnet;application/x-bittorrent;\n");
        write(o.dataHome + QStringLiteral("/icons/hicolor/48x48/apps/winmx.png"), "old icon");
        write(o.configHome + QStringLiteral("/mimeapps.list"),
              "[Default Applications]\ntext/plain=gedit.desktop\nx-scheme-handler/magnet=" + legacyId + "\n"
              "application/x-bittorrent=" + legacyId + "\n\n[Added Associations]\nx-scheme-handler/magnet=" + legacyId + ";other.desktop;\n");
        write(pkg + QStringLiteral("/share/applications/octomx.desktop"),
              "[Desktop Entry]\nType=Application\nName=OctoMX\nExec=@PREFIX@/octomx %U\nIcon=octomx\n"
              "MimeType=x-scheme-handler/magnet;x-scheme-handler/ed2k;application/x-bittorrent;\n");
        write(pkg + QStringLiteral("/share/icons/hicolor/48x48/apps/octomx.png"), "new icon");
        std::unique_ptr<OsIntegration> os(OsIntegration::createXdg(o));
        const QStringList moved = os->migrateLegacy();
        QCOMPARE(moved.size(), 2);
        QVERIFY(!QFile::exists(o.configHome + QStringLiteral("/autostart/") + kLegacyDesktopId));
        QVERIFY(!QFile::exists(o.dataHome + QStringLiteral("/applications/") + kLegacyDesktopId));
        QVERIFY(os->isAutostart());
        QVERIFY(readAll(o.configHome + QStringLiteral("/autostart/octomx.desktop")).contains(QStringLiteral("Exec=%1/bin/octomx --minimized").arg(pkg)));
        const QString app = readAll(o.dataHome + QStringLiteral("/applications/octomx.desktop"));
        QVERIFY2(app.contains(QStringLiteral("Exec=%1/octomx %U").arg(pkg)), qPrintable(app));
        QVERIFY(app.contains(QStringLiteral("Icon=octomx\n")));
        QCOMPARE(readAll(o.dataHome + QStringLiteral("/icons/hicolor/48x48/apps/octomx.png")), QStringLiteral("new icon"));
        QVERIFY(!QFile::exists(o.dataHome + QStringLiteral("/icons/hicolor/48x48/apps/winmx.png")));
        const QString list = readAll(o.configHome + QStringLiteral("/mimeapps.list"));
        QVERIFY(!list.contains(kLegacyDesktopId));
        QVERIFY(list.contains(QStringLiteral("x-scheme-handler/magnet=octomx.desktop\n")));
        QVERIFY(list.contains(QStringLiteral("x-scheme-handler/magnet=octomx.desktop;other.desktop;")));
        QVERIFY(list.contains(QStringLiteral("text/plain=gedit.desktop")));
        QVERIFY(os->isHandler(OsIntegration::Assoc::Magnet));
        QVERIFY(os->isHandler(OsIntegration::Assoc::Torrent));
        QVERIFY(!os->isHandler(OsIntegration::Assoc::Ed2k));
        // a second start finds nothing left to move
        QVERIFY(os->migrateLegacy().isEmpty());
    }

    // [ren-1] entries of another copy of the program (another folder) are not touched
    void xdgLegacyOtherCopyStays()
    {
#ifdef Q_OS_WIN
        QSKIP("the XDG backend is not used on Windows");
#endif
        OsIntegration::Options o = opts(QStringLiteral("xdgother"), false);
        o.exePath = m_root + QStringLiteral("/xdgother/new/bin/octomx");
        const QString autoFile = o.configHome + QStringLiteral("/autostart/") + kLegacyDesktopId;
        const QString appFile = o.dataHome + QStringLiteral("/applications/") + kLegacyDesktopId;
        for (const QString &f : {autoFile, appFile}) {
            QDir().mkpath(QFileInfo(f).absolutePath());
            QFile out(f);
            QVERIFY(out.open(QIODevice::WriteOnly));
            out.write("[Desktop Entry]\nExec=/home/user/WinMX-4.5-linux-x86_64/winmx %U\nMimeType=x-scheme-handler/magnet;\n");
        }
        std::unique_ptr<OsIntegration> os(OsIntegration::createXdg(o));
        QVERIFY(os->migrateLegacy().isEmpty());
        QVERIFY(QFile::exists(autoFile) && QFile::exists(appFile));
        QVERIFY(!QFile::exists(o.dataHome + QStringLiteral("/applications/octomx.desktop")));
    }

    // [ren-1] Windows layout (INI): the legacy Run value, magnet: / ed2k: commands with winmx.exe and
    // the legacy .torrent class of this folder move; another copy's Run value stays
    void registryLegacyMoved()
    {
        OsIntegration::Options o = opts(QStringLiteral("reglegacy"), false);
        o.exePath = QStringLiteral("C:/Users/demo/OctoMX/octomx.exe");
        o.exeArgs.clear();
        {
            QSettings ini(o.registryIni, QSettings::IniFormat);
            ini.setValue(kLegacyRunKey, QStringLiteral("\"C:\\Users\\demo\\OctoMX\\winmx.exe\" --minimized"));
            ini.setValue(QStringLiteral("Microsoft/Windows/CurrentVersion/Run/Other"), QStringLiteral("\"C:\\Tools\\other.exe\""));
            ini.setValue(QStringLiteral("Classes/magnet/shell/open/command/."), QStringLiteral("\"C:\\Users\\demo\\OctoMX\\winmx.exe\" \"%1\""));
            ini.setValue(QStringLiteral("Classes/ed2k/shell/open/command/."), QStringLiteral("\"C:\\eMule\\emule.exe\" \"%1\""));
            ini.setValue(QStringLiteral("Classes/.torrent/."), kLegacyTorrentClass);
            ini.setValue(QStringLiteral("Classes/") + kLegacyTorrentClass + QStringLiteral("/shell/open/command/."), QStringLiteral("\"C:\\Users\\demo\\OctoMX\\winmx.exe\" \"%1\""));
        }
        std::unique_ptr<OsIntegration> os(OsIntegration::createRegistry(o));
        const QStringList moved = os->migrateLegacy();
        QCOMPARE(moved.size(), 3);
        QSettings ini(o.registryIni, QSettings::IniFormat);
        QVERIFY(!ini.contains(kLegacyRunKey));
        QCOMPARE(ini.value(QStringLiteral("Microsoft/Windows/CurrentVersion/Run/OctoMX")).toString(),
                 QStringLiteral("\"%1\" --minimized").arg(QDir::toNativeSeparators(o.exePath)));
        QVERIFY(ini.contains(QStringLiteral("Microsoft/Windows/CurrentVersion/Run/Other")));
        QVERIFY(ini.value(QStringLiteral("Classes/magnet/shell/open/command/.")).toString().contains(QStringLiteral("octomx.exe")));
        QVERIFY(ini.value(QStringLiteral("Classes/ed2k/shell/open/command/.")).toString().contains(QStringLiteral("emule.exe")));
        QCOMPARE(ini.value(QStringLiteral("Classes/.torrent/.")).toString(), QStringLiteral("OctoMX.torrent"));
        QVERIFY(!ini.contains(QStringLiteral("Classes/") + kLegacyTorrentClass + QStringLiteral("/shell/open/command/.")));
        QVERIFY(os->isAutostart());
        QVERIFY(os->isHandler(OsIntegration::Assoc::Magnet) && os->isHandler(OsIntegration::Assoc::Torrent));
        QVERIFY(!os->isHandler(OsIntegration::Assoc::Ed2k));
        QVERIFY(os->migrateLegacy().isEmpty());
    }

    // [ren-1] attach() moves them first: the start-up check then finds the new ones in place
    void attachMovesLegacyFirst()
    {
        OsIntegration::Options o = opts(QStringLiteral("regattach"), false);
        o.exePath = QStringLiteral("D:/Apps/OctoMX/octomx.exe");
        o.exeArgs.clear();
        {
            QSettings ini(o.registryIni, QSettings::IniFormat);
            ini.setValue(kLegacyRunKey, QStringLiteral("\"D:\\Apps\\OctoMX\\winmx.exe\" --minimized"));
        }
        MockOptions mo;
        mo.frozen = true;
        std::unique_ptr<Core> core(createMockCoreWithOptions(QString(), mo));
        core->settings()->setValue(keys::misc::StartWithOs, true);
        core->settings()->setValue(keys::misc::CheckAssociations, false);
        std::unique_ptr<OsIntegration> os(OsIntegration::createRegistry(o));
        os->attach(core->settings());
        QSettings ini(o.registryIni, QSettings::IniFormat);
        QVERIFY(!ini.contains(kLegacyRunKey));
        QVERIFY(os->isAutostart());
    }

    // The real HKCU\Software layout: only where the registry is disposable (the wine prefix of
    // toolchain/env.sh): opt in with MX_TEST_NATIVE_REGISTRY=1.
    void nativeRegistry()
    {
#ifndef Q_OS_WIN
        QSKIP("Windows only");
#else
        if (qEnvironmentVariable("MX_TEST_NATIVE_REGISTRY") != QLatin1String("1"))
            QSKIP("set MX_TEST_NATIVE_REGISTRY=1 (disposable wine prefix only)");
        OsIntegration::Options o;
        o.exePath = QStringLiteral("C:/OctoMXTest/octomx.exe");
        std::unique_ptr<OsIntegration> os(OsIntegration::createRegistry(o));
        QVERIFY(os->backendName().contains(QStringLiteral("HKCU")));
        QVERIFY(os->setAutostart(true));
        QVERIFY(os->isAutostart());
        QVERIFY(os->setHandler(OsIntegration::Assoc::Magnet, true));
        QVERIFY(os->setHandler(OsIntegration::Assoc::Torrent, true));
        QSettings hkcr(QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes"), QSettings::NativeFormat);
        QCOMPARE(hkcr.value(QStringLiteral("magnet/shell/open/command/Default")).toString(),
                 QStringLiteral("\"C:\\OctoMXTest\\octomx.exe\" \"%1\""));
        QCOMPARE(hkcr.value(QStringLiteral(".torrent/Default")).toString(), QStringLiteral("OctoMX.torrent"));
        QVERIFY(os->isHandler(OsIntegration::Assoc::Magnet));
        QVERIFY(os->setHandler(OsIntegration::Assoc::Magnet, false));
        QVERIFY(os->setHandler(OsIntegration::Assoc::Torrent, false));
        QVERIFY(os->setAutostart(false));
        QVERIFY(!os->isAutostart() && !os->isHandler(OsIntegration::Assoc::Magnet));
#endif
    }

    // [iss-7] the same in the real registry (a disposable wine prefix): another program chosen by
    // the user (UserChoice) wins over our keys; the page names it; without a choice we have it
    void nativeUserChoice()
    {
#ifndef Q_OS_WIN
        QSKIP("Windows only");
#else
        if (qEnvironmentVariable("MX_TEST_NATIVE_REGISTRY") != QLatin1String("1"))
            QSKIP("set MX_TEST_NATIVE_REGISTRY=1 (disposable wine prefix only)");
        using A = OsIntegration::Assoc;
        const QString qbt = QStringLiteral("\"C:\\Program Files\\qBittorrent\\qbittorrent.exe\" \"%1\"");
        QSettings m(QStringLiteral("HKEY_LOCAL_MACHINE\\Software"), QSettings::NativeFormat);
        m.setValue(QStringLiteral("Classes/qBittorrent.Url.Magnet/shell/open/command/Default"), qbt);
        m.setValue(QStringLiteral("Classes/qBittorrent.File.Torrent/shell/open/command/Default"), qbt);
        m.setValue(QStringLiteral("RegisteredApplications/qBittorrent"), QStringLiteral("Software\\qBittorrent\\Capabilities"));
        m.setValue(QStringLiteral("qBittorrent/Capabilities/ApplicationName"), QStringLiteral("qBittorrent"));
        m.setValue(QStringLiteral("qBittorrent/Capabilities/UrlAssociations/magnet"), QStringLiteral("qBittorrent.Url.Magnet"));
        m.setValue(QStringLiteral("qBittorrent/Capabilities/FileAssociations/.torrent"), QStringLiteral("qBittorrent.File.Torrent"));
        m.sync();
        QSettings u(QStringLiteral("HKEY_CURRENT_USER\\Software"), QSettings::NativeFormat);
        const QString uc = QStringLiteral("Microsoft/Windows/Shell/Associations/UrlAssociations/magnet/UserChoice/");
        const QString tc = QStringLiteral("Microsoft/Windows/CurrentVersion/Explorer/FileExts/.torrent/UserChoice/");
        u.setValue(uc + QStringLiteral("ProgId"), QStringLiteral("qBittorrent.Url.Magnet"));
        u.setValue(uc + QStringLiteral("Hash"), QStringLiteral("dGVzdA=="));
        u.setValue(tc + QStringLiteral("ProgId"), QStringLiteral("qBittorrent.File.Torrent"));
        u.sync();
        OsIntegration::Options o;
        o.exePath = qEnvironmentVariable("MX_TEST_NATIVE_EXE", QStringLiteral("C:/OctoMXTest/octomx.exe"));
        std::unique_ptr<OsIntegration> os(OsIntegration::createRegistry(o));
        for (A a : {A::Magnet, A::Ed2k, A::Torrent})
            QVERIFY(os->setHandler(a, true));
        for (A a : {A::Magnet, A::Torrent}) {
            const OsIntegration::HandlerState h = os->handlerState(a);
            qInfo("%s with UserChoice: ours=%d holder=%s userOnly=%d note=%s", qPrintable(OsIntegration::assocName(a)), h.ours,
                  qPrintable(h.holder), h.userOnly, qPrintable(h.note));
            QVERIFY(!h.ours);
            QCOMPARE(h.holder, QStringLiteral("qBittorrent"));
            QVERIFY(h.userOnly && !h.note.isEmpty());
        }
        QVERIFY(os->isHandler(A::Ed2k));
        QVERIFY(os->systemPageUrl(A::Magnet).startsWith(QStringLiteral("ms-settings:defaultapps")));
        // OctoMX is offered in Default apps: Capabilities and RegisteredApplications
        QCOMPARE(u.value(QStringLiteral("RegisteredApplications/OctoMX")).toString(), QStringLiteral("Software\\OctoMX\\Capabilities"));
        QCOMPARE(u.value(QStringLiteral("OctoMX/Capabilities/URLAssociations/magnet")).toString(), QStringLiteral("OctoMX.magnet"));
        QVERIFY(!u.value(QStringLiteral("OctoMX/Capabilities/ApplicationDescription")).toString().isEmpty());
        // the user's choice goes (or was never made): ours
        u.remove(QStringLiteral("Microsoft/Windows/Shell/Associations/UrlAssociations/magnet/UserChoice"));
        u.remove(QStringLiteral("Microsoft/Windows/CurrentVersion/Explorer/FileExts/.torrent/UserChoice"));
        u.sync();
        QVERIFY(os->isHandler(A::Magnet));
        QVERIFY(os->isHandler(A::Torrent));
        // MX_TEST_NATIVE_KEEP=1: leave the registration for a "start magnet:" check
        if (qEnvironmentVariable("MX_TEST_NATIVE_KEEP") == QLatin1String("1"))
            return;
        for (A a : {A::Magnet, A::Ed2k, A::Torrent})
            QVERIFY(os->setHandler(a, false));
        QVERIFY(!u.contains(QStringLiteral("RegisteredApplications/OctoMX")));
        QVERIFY(!os->isHandler(A::Magnet));
        m.remove(QStringLiteral("qBittorrent"));
        m.remove(QStringLiteral("RegisteredApplications/qBittorrent"));
        m.remove(QStringLiteral("Classes/qBittorrent.Url.Magnet"));
        m.remove(QStringLiteral("Classes/qBittorrent.File.Torrent"));
#endif
    }
};

QString TstOsIntegration::lastUrl;

QTEST_MAIN(TstOsIntegration)
#include "tst_os_integration.moc"

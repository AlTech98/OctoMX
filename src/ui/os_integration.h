// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: operating-system integration [ui-c]: start with the system, and open magnet: /
// ed2k:// links and .torrent files with OctoMX.
//
//   Windows   HKCU\Software\Microsoft\Windows\CurrentVersion\Run  "OctoMX"
//             HKCU\Software\Classes\magnet | ed2k  (URL protocol, shell\open\command)
//             HKCU\Software\Classes\.torrent -> OctoMX.torrent
//             HKCU\Software\Classes\.octotheme -> OctoMX.octotheme ([theme-1], always)
//   macOS     ~/Library/LaunchAgents/io.github.robtacconelli.octomx.plist; Launch Services for the
//             links and .torrent files declared in Info.plist ([mac-1], os_integration_mac.cpp)
//   Linux     $XDG_CONFIG_HOME/autostart/octomx.desktop
//             $XDG_DATA_HOME/applications/octomx.desktop (MimeType=...) + default handler in
//             $XDG_CONFIG_HOME/mimeapps.list (through xdg-mime when installed)
//
// Backends: the native one for the platform, a registry backend over any QSettings (an INI file in
// tests, so the Windows logic is tested on Linux too) and a fake one (tests, demo, automation).
// Tests never touch the real HOME or registry: they use the fake backend or roots under build/.
//
// attach(settings) makes the misc/startWithOs and misc/associate* settings drive the backend;
// with misc/checkAssociations the associations are (re)registered at start.
//
// [iss-7] isHandler() is the EFFECTIVE state, read from the system each time: would the system
// start this copy of OctoMX for the type? handlerState() also names the program that has it
// otherwise and says when only the user can change it (Windows: a choice made in Default apps,
// the UserChoice key, wins over every registration and no program can write it).
//   Windows  UserChoiceLatest / UserChoice ProgId, then (real Windows)
//            IApplicationAssociationRegistration::QueryCurrentDefault, then HKCR (HKCU over HKLM)
//   Linux    the lookup of xdg-mime (mimeapps.list and <desktop>-mimeapps.list in the config and
//            data folders, defaults.list, mimeinfo.cache, the desktop files; [Removed Associations] of
//            the user's lists hide an entry from mimeinfo.cache and the desktop files, as GLib does)
// [pkg-1] Linux with a system package: its menu entry (/usr/share/applications/octomx.desktop) lists
//   the types for all users. Checking a box then only makes OctoMX the user's default (mimeapps.list),
//   no copy of the entry goes into the user's folder; unchecking removes the default and, when the
//   system would still pick OctoMX through mimeinfo.cache, adds it to [Removed Associations].
//   macOS    LSCopyDefaultHandlerForURLScheme / LSCopyDefaultRoleHandlerForContentType
#pragma once

#include <QtCore/QCoreApplication>
#include <QtCore/QObject>
#include <QtCore/QStringList>

namespace mx {
class Settings;
}

namespace mx::ui {

class OsIntegration : public QObject {
    Q_OBJECT
public:
    enum class Assoc { Magnet, Ed2k, Torrent };

    struct Options {
        QString exePath;            // default: QCoreApplication::applicationFilePath()
        QStringList exeArgs;        // extra arguments, e.g. {"--profile", dir}
        // XDG backend roots (default: $XDG_CONFIG_HOME / $XDG_DATA_HOME or ~/.config, ~/.local/share)
        QString configHome;
        QString dataHome;
        bool runXdgTools = true;    // xdg-mime / update-desktop-database (env redirected to the roots)
        // [iss-7] the system folders searched for mimeapps.list, defaults.list and desktop files
        // (default: $XDG_CONFIG_DIRS or /etc/xdg, $XDG_DATA_DIRS or /usr/local/share:/usr/share) and
        // the desktop names of <desktop>-mimeapps.list (default: $XDG_CURRENT_DESKTOP, ':' separated)
        QStringList configDirs;
        QStringList dataDirs;
        QStringList desktops;
        bool desktopsSet = false;   // true: `desktops` is used even when empty
        // registry backend: an INI file instead of HKCU\Software (tests / sandboxes)
        QString registryIni;
        // [iss-7] and one instead of HKLM\Software (read only; empty with registryIni = none)
        QString registryMachineIni;
        // [links-1] tests: the Windows release whose texts and Settings address the registry backend uses
        // (10 or 11; 0 = the running system's)
        int windowsRelease = 0;
        // [mac-1] macOS backend: the LaunchAgents folder (default ~/Library/LaunchAgents) and an INI
        // file in place of Launch Services (tests / sandboxes; empty = the real Launch Services)
        QString launchAgentsDir;
        QString launchServicesIni;
    };

    // The native backend of this platform (Windows registry, macOS or XDG).
    static OsIntegration *createNative(const Options &o, QObject *parent = nullptr);
    // Registry layout over HKCU\Software (Windows) or the INI file in o.registryIni (any platform).
    static OsIntegration *createRegistry(const Options &o, QObject *parent = nullptr);
    static OsIntegration *createXdg(const Options &o, QObject *parent = nullptr);
    // [mac-1] LaunchAgent + Launch Services (any platform with o.launchServicesIni, for tests)
    static OsIntegration *createMac(const Options &o, QObject *parent = nullptr);
    static OsIntegration *createFake(QObject *parent = nullptr);
    // What main() uses: env MX_OS_INTEGRATION = native | fake | off, MX_OS_ROOT = redirect root;
    // `sandboxed` (demo / script / screenshot runs) selects the fake backend unless redirected.
    static OsIntegration *createForApp(bool sandboxed, const QStringList &exeArgs, QObject *parent = nullptr);

    // [iss-7] the effective handler of a type, as the system would choose it now
    struct HandlerState {
        bool ours = false;       // the system starts this copy of OctoMX for it
        QString holder;          // otherwise: the program that has it ("qBittorrent"); empty = none or unknown
        bool userOnly = false;   // only the user can give it to OctoMX (in the system's settings page)
        QString note;            // one line: what to do (shown under the box), may be empty
        // [links-1] with userOnly: what to do in the system's page once a click on the box opened it
        // (shown instead of `note` until the type is ours); empty = the page is not opened by the box
        QString pageNote;
        // [pkg-1] a menu entry of this copy for all users (a system package, /usr/share/applications)
        // lists the type: OctoMX is offered for it to every user, whether it opens it is each user's choice
        bool systemWide = false;
    };

    explicit OsIntegration(QObject *parent = nullptr) : QObject(parent) {}
    ~OsIntegration() override;
    virtual QString backendName() const = 0;
    virtual bool setAutostart(bool on) = 0;
    virtual bool isAutostart() const = 0;
    // on: register OctoMX for the type and take it where the system lets a program do that;
    // off: give it back, only where OctoMX has it
    virtual bool setHandler(Assoc a, bool on) = 0;
    // the effective state (handlerState(a).ours)
    bool isHandler(Assoc a) const { return handlerState(a).ours; }
    virtual HandlerState handlerState(Assoc a) const = 0;
    // [iss-7] the system's own page where the user chooses the default programs (Windows: Default apps)
    virtual bool hasSystemPage() const { return false; }
    virtual bool openSystemPage(Assoc a);
    // the URL openSystemPage() opens (tests)
    virtual QString systemPageUrl(Assoc a) const { Q_UNUSED(a); return QString(); }
    // the backend that follows the settings of the running program (the last attach()), or null
    static OsIntegration *active();
    // tests: replaces QDesktopServices::openUrl for openSystemPage()
    using OpenUrlHook = bool (*)(const QString &url);
    static void setOpenUrlHook(OpenUrlHook h);
    // [ren-1] legacy registrations that a copy installed before 5.0 made for this copy of the
    // program (the legacy Run value, .torrent class, program file in the handler commands, autostart
    // and application entries; names in os_integration.cpp) are moved to the current names;
    // registrations of other copies stay. Called by attach() first. Returns one line per moved thing.
    virtual QStringList migrateLegacy() { return {}; }
    // [theme-1] .octotheme files (OctoMX's own type, no setting: nobody else opens them) open with this
    // copy of OctoMX, which asks before installing the theme. Windows: HKCU\Software\Classes\.octotheme
    // -> OctoMX.octotheme; Linux: the MIME type application/x-octomx-theme ($XDG_DATA_HOME/mime) and
    // the hidden entry octomx-theme.desktop; macOS: declared in Info.plist. Called by attach().
    // [ver-1] Linux, installed by the .deb (both files of this copy in a system data folder): nothing is
    // written for the user, and the user's copies an OctoMX wrote are removed (they would hide the package's).
    virtual bool registerThemeFiles() { return true; }
    // "Shutdown When Xfers Stop": power the computer off (fake: records the call)
    virtual void shutdownComputer() = 0;
    QString lastError() const { return m_error; }

    // follow the settings (misc/startWithOs, misc/associateMagnet/Ed2k/Torrent, misc/checkAssociations)
    void attach(mx::Settings *s);
    // the command line the OS uses to start us ("<exe>" <args> [--minimized] ["%1"])
    QString commandLine(bool minimized, const QString &argPlaceholder) const;
    static QString assocName(Assoc a);

    Options options;

signals:
    void changed();

protected:
    void setError(const QString &e) { m_error = e; }
    QString m_error;

private:
    void apply(const QString &key);
    mx::Settings *m_settings = nullptr;
};

// The in-memory backend (tests). Records every call.
class FakeOsIntegration : public OsIntegration {
    Q_OBJECT
public:
    using OsIntegration::OsIntegration;
    QString backendName() const override { return QStringLiteral("fake"); }
    bool setAutostart(bool on) override { log << QStringLiteral("autostart=%1").arg(on); m_autostart = on; emit changed(); return true; }
    bool isAutostart() const override { return m_autostart; }
    bool setHandler(Assoc a, bool on) override
    {
        log << QStringLiteral("%1=%2").arg(assocName(a)).arg(on);
        if (!blocked[int(a)])   // [iss-7] blocked: another program keeps it whatever we write
            m_handlers[int(a)] = on;
        emit changed();
        return true;
    }
    HandlerState handlerState(Assoc a) const override
    {
        HandlerState st;
        st.ours = m_handlers[int(a)] && !blocked[int(a)];
        if (!st.ours)
            st.holder = holders[int(a)];
        st.userOnly = blocked[int(a)];
        if (st.userOnly) {
            st.note = QCoreApplication::translate("OsIntegration", "Only you can change this in the system settings.");
            if (systemPage)
                st.pageNote = QCoreApplication::translate("OsIntegration", "Opened the system settings: choose OctoMX there.");
        }
        st.systemWide = systemWide[int(a)];
        return st;
    }
    bool hasSystemPage() const override { return systemPage; }
    QString systemPageUrl(Assoc a) const override { return systemPage ? QStringLiteral("fake-settings:%1").arg(assocName(a)) : QString(); }
    void shutdownComputer() override { log << QStringLiteral("shutdown"); ++shutdowns; }
    QStringList log;
    int shutdowns = 0;
    // [iss-7] the program that has a type when we do not, and the types only the user can change
    QString holders[3];
    bool blocked[3] = {false, false, false};
    bool systemPage = false;
    bool systemWide[3] = {false, false, false};   // [pkg-1] registered for all users by a system package

private:
    bool m_autostart = false;
    bool m_handlers[3] = {false, false, false};
};

} // namespace mx::ui

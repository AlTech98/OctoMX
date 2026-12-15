// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX [ren-1]: copies installed before 5.0 keep working where they are. Everything below names what
// such a copy left on a user's computer (the legacy names), so a profile, a download folder or a
// database written by it keeps working where it is. Rule: nothing of an existing user is moved, old
// locations are honoured where they exist, a new install only ever sees the current names. (The
// literals here are compatibility literals: tools/names-allowlist.txt.)
#pragma once

#include <QtCore/QString>
#include <QtCore/QStringList>

namespace mx {
class Settings;
}

namespace mx::legacy {

// legacy names (pre-5.0), kept for compatibility
inline constexpr const char *kLegacyAppName = "WinMX";              // QStandardPaths application name
inline constexpr const char *kLegacyDatabase = "winmx.db";          // <profile>/winmx.db
inline constexpr const char *kLegacyDownloadFolder = "WinMX";       // <Downloads>/WinMX
inline constexpr const char *kLegacyUpdateUrl = "https://api.github.com/repos/robtacconelli/WinMX-NG/releases/latest";
inline constexpr const char *kLegacyUserAgentPrefix = "WinMX NG/";  // the legacy http/userAgent default
inline constexpr const char *kLegacyFontFamily = "WinMX Tahoma";    // the legacy family of the bundled font
inline constexpr const char *kLegacyNetName = "WinMX";              // the legacy netName(Net::Overlay)
// [iss-1] the default of i2p/trackers until 5.12 (issue 26): a stored copy of it follows the current default
inline constexpr const char *kLegacyI2pTrackers[] = {"http://w7tpbzncbcocrqtwwm3nezhnnsw4ozadvi2hmvzdhrqzfxfum7wa.b32.i2p/a",
                                                     "http://2rv2kch37xsn2fqdz6huyevq76njop4inumscnspklh3ufo7mkwa.b32.i2p/a"};
// [iss-2] result limits of 5.12 and older: a profile last run by such a version that holds exactly
// these values (the Settings window stores a value only when it is changed; the arrows can bring it
// back to the old default) follows the new defaults
inline constexpr int kLegacyWebMaxResults = 200;        // web/maxResults
inline constexpr int kLegacyRatsMaxResults = 500;       // rats/maxResults
inline constexpr const char *kLegacyLimitsVersion = "5.12";   // the last version with these defaults
// [small-604] issue 56: the defaults of ed2k/serverListUrl and kad/nodesDatUrl until 6.02 (plain http; the same
// host serves the same files over https now): a stored copy follows the current default
inline constexpr const char *kLegacyServerListUrl = "http://upd.emule-security.org/server.met";
inline constexpr const char *kLegacyNodesDatUrl = "http://upd.emule-security.org/nodes.dat";
// current names
inline constexpr const char *kDatabase = "octomx.db";
inline constexpr const char *kDownloadFolder = "OctoMX";

// The legacy profile folder next to the new default one: <dir of newDefault>/WinMX (same parent:
// QStandardPaths::AppDataLocation of the application name "WinMX"). Empty when newDefault is empty.
QString legacyProfileDir(const QString &newDefault);
// The default profile: newDefault, unless it has no settings.json and the legacy folder next to it
// has one; then the legacy folder, as it is, at every start (nothing is moved or copied).
QString chooseProfileDir(const QString &newDefault);
// true when dir is one of the standard (not explicitly chosen) profile folders: newDefault or the
// legacy folder next to it
bool isStandardProfileDir(const QString &dir, const QString &newDefault);

// <profile>/octomx.db, or the legacy winmx.db when that exists and octomx.db does not
// (a SQLite file is never renamed: its -wal / -journal side files would be orphaned)
QString databaseFile(const QString &profileDir);

// the default download folder in downloadsDir: the legacy <Downloads>/WinMX when that folder exists
// (an existing user's downloads stay where they are) and <Downloads>/OctoMX does not, else
// <Downloads>/OctoMX
QString defaultIncomingDir(const QString &downloadsDir);

// Stored settings that hold a legacy default follow the current one: updates/url equal to
// kLegacyUpdateUrl, an http/userAgent of the form kLegacyUserAgentPrefix + <version>, kLegacyNetName
// in search/networks, kLegacyFontFamily in ui/font*, and (internal/lastVersion empty or at most
// kLegacyLimitsVersion) web/maxResults == kLegacyWebMaxResults, rats/maxResults == kLegacyRatsMaxResults,
// ed2k/serverListUrl == kLegacyServerListUrl, kad/nodesDatUrl == kLegacyNodesDatUrl.
// Values the user chose stay. Returns the keys it changed (for the log).
QStringList migrateSettings(Settings *s);

} // namespace mx::legacy

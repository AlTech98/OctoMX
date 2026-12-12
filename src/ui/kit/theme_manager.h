// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: [theme-1] the theme in use, the list of themes, installing, removing and exporting them,
// and how a theme and the user's own colour / font changes fit together (docs/THEMES.md).
//
// The model:
//   * ui/theme names the chosen theme: a built-in one (classic, classic-light, modern-dark,
//     modern-light), an installed one (<profile>/themes/<id>.octotheme or the folder <id>/), or
//     "system": Classic or Classic Light, following the light / dark setting of the system.
//     The default is classic, today's look; nothing switches it but the user (Settings, the tray menu).
//   * A theme gives the defaults of everything. The colours and fonts of Settings > Appearance are
//     the user's on top. Ownership is recorded, not guessed from values: ui/themeOwn lists the keys the
//     user set by hand (any change of one of them that the theme manager did not make). A theme switch
//     never touches those keys; only "Reset To Theme" (resetToTheme) and the Reset Defaults buttons of a
//     page (resetKey) give them back to the theme. The chrome colours, the shape, icons, pictures and
//     sounds come from the theme only.
//   * --theme <file or folder> shows a theme for that run without writing any setting: its colours and
//     fonts are lent to Colors / Fonts (temporaryValue()) for the keys the user does not own.
//   * The update to 6.00 (migrate, once): ui/colorTheme dark / light / system becomes classic /
//     classic-light / system; the keys whose value differs from the table the 5.x colours were made for
//     (the old rule) become the user's own. Nothing on the screen changes.
//     ui/colorTheme stays an alias: writing it chooses the matching theme (old menus, scripts).
//   * The ways back: the start option --theme classic, the Theme submenu of the tray menu and of the
//     Settings button's menu, and after applying a theme from a file the question "Keep this look?"
//     that goes back by itself when nobody answers (Settings > Appearance > Themes).
#pragma once

#include <QtCore/QObject>
#include <QtCore/QStringList>

#include "ui/kit/theme_file.h"

#include <functional>

class QWidget;

namespace mx {
class Settings;
}

namespace mx::ui::themes {

// the theme on the screen now (Classic before any theme was applied); for painting code
const ThemeData &look();
const Shape &shape();
inline bool flat() { return shape().flat; }
// the picture of an area, null when the theme has none
const Picture &picture(Area a);
// counts up with every theme applied (caches of drawn icons and pictures compare it)
int generation();
// the picture of a theme for the list and the install question: its preview.png, else a small sample
// window drawn from its colours and shape (device pixels)
QImage previewOf(const ThemeData &t, const QSize &size);
// paints the theme's picture of `a` on `w` under its children, in the rectangle `where` gives (widget
// coordinates), whenever w paints; nothing when the theme has none. Repaints w when the theme changes.
void paintPictureOn(QWidget *w, Area a, std::function<QRect()> where);

// built-in theme ids, in the order of the list
QStringList builtinIds();
// --theme <file>: the theme's value of a colour / font key the user does not own (empty: none, use the
// setting). Read by Colors::get and Fonts.
QString temporaryValue(const QString &key);
inline QString classicId() { return QStringLiteral("classic"); }

struct Entry {
    QString id;
    ThemePtr info;      // name, author, description, preview (readThemeInfo); null when it cannot be read
    QString error;      // why it cannot be read
    bool builtin = false;
};

class Manager : public QObject {
    Q_OBJECT
public:
    static Manager *instance();

    // the folder that holds the profile; installed themes live in <profile>/themes
    void setProfileDir(const QString &dir);
    QString themesDir() const;
    // follow `s` (ui/theme, the alias ui/colorTheme, the system colour scheme): migrates a 5.x profile
    // once, then shows the chosen theme. nullptr = Classic, nothing stored. Called by Colors::attach.
    void attach(mx::Settings *s);
    mx::Settings *settings() const { return m_settings; }
    // --theme <id | file | folder>: this run shows that theme. An id is also chosen (ui/theme), so
    // "--theme classic" is the way back from a theme that made the program unusable; a file or a
    // folder is only shown, not installed, and no setting is written (for the person making a theme).
    // False: refused (*error).
    bool startWith(const QString &what, QString *error);
    // the same, given before attach(): then attach() shows this theme instead of the chosen one, so
    // "--theme classic" reads no installed theme at all. The refusal is logged.
    void setStartTheme(const QString &what) { m_startTheme = what; }

    // built-ins first, then the installed themes by name
    QList<Entry> available() const;
    // the chosen theme (ui/theme, maybe "system") and the one on the screen
    QString chosenId() const;
    QString appliedId() const;
    ThemePtr applied() const { return m_theme; }
    // "system" -> classic or classic-light by the system's light / dark setting; else id
    static QString resolve(const QString &id);
    // the theme of an id (built-in or installed), read in full; null with *error
    ThemePtr load(const QString &id, QString *error) const;
    // the [theme] part of an id (name, author, description, a preview at most kInfoPreviewWidth x
    // kInfoPreviewHeight): what the list and its selection show, from the info cache
    ThemePtr info(const QString &id, QString *error) const;

    // Choose and show a theme now, in every window. On a failure nothing changes (*error).
    bool choose(const QString &id, QString *error);
    // Show a theme that is not installed (a file opened from outside before installing, --theme <file>)
    bool show(const ThemePtr &t, QString *error);

    // The id a theme gets when installed, and the installed theme it replaces (null: none). The id is
    // the theme's own one ("-user" added when reserved); when an installed theme of another own id holds
    // it already (a "system" installed as system-user, then a theme whose own id is system-user), the
    // first free "-2", "-3" ... is used: only a theme of the same own id is ever replaced.
    QString installTarget(const ThemeData &t, ThemePtr *replaces) const;
    // Install a theme: `data` are the bytes of an .octotheme file that were read once and checked (`t`,
    // readThemeData of these same bytes); written to the themes folder as <installTarget>.octotheme,
    // atomically. *id = the id it got.
    bool installData(const QByteArray &data, const ThemePtr &t, QString *id, QString *error);
    // the same from a file (read once, checked, written): for tests and scripts
    bool install(const QString &file, QString *id, QStringList *warnings, QString *error);
    bool isInstalled(const QString &id) const;
    // Remove an installed theme (not a built-in one). The theme in use goes back to Classic first.
    bool remove(const QString &id, QString *error);
    // The look as it is now (the theme with the user's colours and fonts) as a new theme file
    bool exportLook(const QString &file, const QString &name, const QString &author, QString *error) const;
    // a --theme <file> run: the file's theme is shown, the stored settings stay made for storedThemeName()
    bool isTrial() const { return m_override; }
    QString storedThemeName() const;
    // the colours and fonts the user set by hand (ui/themeOwn): the keys, their count, and giving them back
    // to the theme (all, or only the colours). The values written are always those of the theme the
    // stored settings are made for (ui/themeApplied): in a --theme <file> run that is not the theme on
    // the screen, and nothing of the file's theme is ever written (the run keeps showing it)
    QStringList ownKeys() const;
    int customisedCount() const { return int(ownKeys().size()); }
    void resetToTheme(bool coloursOnly = false);
    // "Reset Defaults" of a Settings page for one key: a colour / font key gets the value of the theme in
    // use and is no longer the user's own (true); false for any other key (the caller resets it)
    bool resetKey(const QString &key);
    // the settings keys a theme gives the defaults of (every colour key and the three fonts)
    static QStringList overlayKeys();
    // the value the theme `t` gives a key of overlayKeys()
    static QString themeValue(const ThemeData &t, const QString &key);

    // "Keep This Theme?": while it is open the theme to go back to is stored (ui/themeToConfirm, written to
    // disk at once); empty = answered. A start that finds it set (OctoMX ended or was killed during the
    // question) chooses that theme again, unless --theme names one, and leaves a notice (takeStartNotice)
    void setToConfirm(const QString &previousId);
    QString takeStartNotice();
    // show the chosen theme if another one is on the screen (after ui/theme or the system changed)
    void follow();
    // tests: the number of themes applied since start, and of theme files read (the cache saves the rest)
    int applyCount() const { return m_applyCount; }
    int readCount() const { return m_readCount; }

signals:
    // a theme was applied: every window has been told (palette, style, fonts, colours, icons)
    void changed();
    // a theme was installed or removed
    void listChanged();

private:
    explicit Manager(QObject *parent = nullptr);
    void migrate();
    bool applyTheme(const ThemePtr &t, bool rewriteSettings, QString *error);
    void refreshApplication(bool styleChanged);
    QString installedPath(const QString &id) const;
    void setOwn(const QStringList &keys);
    void lendValues();   // --theme <file>: the temporary values of the keys the user does not own
    // reading with a cache by path, size, time and file identity (the list and the install-and-use flow
    // read once)
    ThemePtr readCached(const QString &path, bool infoOnly, QString *error) const;
    void cacheInfo(const QString &path, const QString &stamp, const ThemePtr &t, const QString &error) const;
    // the theme the stored colours and fonts are made for: m_theme, or in a --theme <file> run the one
    // of ui/themeApplied (its values only)
    const ThemeData &storedTheme() const;
    // THE one place that writes theme values into the settings: the keys of `keys` the user does not own
    // get storedTheme()'s values; returns how many were written
    int writeThemeValues(const QStringList &keys, const QStringList &own);

    mx::Settings *m_settings = nullptr;
    QMetaObject::Connection m_conn;
    QString m_profileDir;
    QString m_startTheme;
    ThemePtr m_theme;
    bool m_busy = false;
    bool m_override = false;   // --theme <file>: the chosen theme is not followed this run
    int m_applyCount = 0;
    mutable int m_readCount = 0;
    struct Cached {
        QString stamp;     // size and time of the file (folder: of its theme.ini and the folder)
        ThemePtr theme;
        QString error;
    };
    // path -> the [theme] part, for the list (texts and a small preview: at most kInfoCacheBytes of
    // previews together, the least recently used go first)
    mutable QHash<QString, Cached> m_infoCache;
    mutable QHash<QString, quint64> m_infoUsed;
    mutable quint64 m_infoClock = 0;
    // ONE theme read in full and not on the screen (the one just installed or read for Apply); dropped
    // whenever a theme is applied, so going back to Classic frees its pictures
    mutable QString m_fullPath;
    mutable Cached m_full;
    ThemePtr m_stored;   // --theme <file> run: storedTheme() (values only, no pictures)
    QString m_trialChosen;   // --theme <file> run: ui/theme when it began
    QString m_startNotice;   // for the main window: a theme not kept was taken back at this start
};

// The font of a theme's "@system,9" / "Family,9,bold" (the system UI font for "@system"); used by
// Fonts::parse (kit/theme.cpp)
QString resolveFamily(const QString &family);

} // namespace mx::ui::themes

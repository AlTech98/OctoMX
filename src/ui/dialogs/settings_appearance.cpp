// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: Settings ▸ Appearance and its colour sub-pages [ui-c] (UI_SPEC §7.1, §2).
// Every colour applies live: the ColorButton writes "colors/...", mx::ui::Colors emits changed()
// and every list / graph / chat view repaints.
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>
#include <QtCore/QTextStream>
#include <QtCore/QUrl>
#include <QtGui/QDesktopServices>
#include <QtGui/QMouseEvent>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QFileDialog>

#include "mx/services.h"
#include "ui/dialogs/settings_pages.h"
#include "ui/dialogs/settings_themes.h"
#include "ui/kit/colors.h"
#include "ui/kit/theme.h"
#include "ui/kit/theme_manager.h"
#include "ui/kit/widgets.h"
#include "ui/kit/scale.h"
#include "ui/kit/translation.h"
#include "ui/main_window.h"
#include "ui/restart.h"

namespace mx::ui {

using namespace mx::keys;

namespace {

// row n of a colour page: y = 9, 28, 48, 67, 87 ... (19.5-px pitch, measured)
int rowY(int n)
{
    return 9 + (n * 39) / 2;
}

struct ColorItem {
    const char *label;
    QLatin1StringView key;
};

// x/width of the column layouts measured on settings_appearance_channel_window_colors.png
struct Span { int x, w; };
const Span kFull{217, 299};
const Span kHalf[2] = {{217, 147}, {368, 148}};
const Span kQuarter[4] = {{217, 70}, {290, 74}, {367, 73}, {443, 73}};
const Span kThird[3] = {{217, 98}, {318, 98}, {419, 97}};

void caption(PageKit &k, const QString &t, int n)
{
    QString spaced;
    for (const QChar c : t)
        spaced += c + QStringLiteral(" ");
    k.label(spaced.trimmed(), 217, rowY(n) + 3, 299, Qt::AlignHCenter);
}

int g_colorSeq = 0;

ColorButton *colorAt(PageKit &k, const QString &label, QLatin1StringView key, Span s, int n)
{
    ColorButton *b = k.color(label, QString(key), s.x, rowY(n), s.w, 17);
    b->setObjectName(QStringLiteral("color_%1_%2").arg(k.page->property("mxPageId").toString().section(QLatin1Char('/'), -1), QString::number(g_colorSeq++)));
    // [ui-g] what the colour is for, and what a click does
    b->setToolTip(QObject::tr("%1. Click to choose another colour; it is used at once in every window.").arg(settingLabel(QString(key))));
    return b;
}

// a reconstructed page: up to 16 items one per row, more in two half-width columns
void listPage(SettingsDialog *d, const QString &id, const QString &label, std::initializer_list<ColorItem> items)
{
    PageKit k(d, d->addPage(id, label, QStringLiteral("appearance")));
    g_colorSeq = 0;
    const int n = int(items.size());
    int i = 0;
    for (const ColorItem &it : items) {
        if (n <= 16)
            colorAt(k, QObject::tr(it.label), it.key, kFull, i);
        else
            colorAt(k, QObject::tr(it.label), it.key, kHalf[i / ((n + 1) / 2)], i % ((n + 1) / 2));
        ++i;
    }
}

void applyScheme(SettingsDialog *d, const QVariantMap &m)
{
    for (auto it = m.constBegin(); it != m.constEnd(); ++it)
        if (it.key().startsWith(QLatin1String("colors/")))
            d->binder()->commit(it.key(), it.value());
}

QVariantMap currentScheme(mx::Settings *s)
{
    QVariantMap m;
    for (const SettingDef &def : settingsSchema())
        if (def.type == SettingType::Color)
            m.insert(def.key, s->s(def.key));
    for (const QString &k : Colors::knownKeys())
        if (!m.contains(k))
            m.insert(k, Colors::instance()->get(k).name());
    return m;
}

// colour scheme file: "[OctoMX Color Scheme]" + "colors/key=#rrggbb" lines
bool loadSchemeFile(const QString &path, QVariantMap *out)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return false;
    QTextStream ts(&f);
    while (!ts.atEnd()) {
        const QString line = ts.readLine().trimmed();
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0 || line.startsWith(QLatin1Char(';')) || line.startsWith(QLatin1Char('#')))
            continue;
        QString key = line.left(eq).trimmed();
        if (!key.startsWith(QLatin1String("colors/")))
            key.prepend(QStringLiteral("colors/"));
        const QColor c(line.mid(eq + 1).trimmed());
        if (c.isValid())
            out->insert(key, c.name());
    }
    return !out->isEmpty();
}

bool saveSchemeFile(const QString &path, const QVariantMap &m)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate))
        return false;
    QTextStream ts(&f);
    ts << "[OctoMX Color Scheme]\n";
    for (auto it = m.constBegin(); it != m.constEnd(); ++it)
        ts << it.key() << '=' << it.value().toString() << '\n';
    return true;
}

// [ui-g] a font button whose tool tip says what the font is for and which font is chosen now
class ExplainedFontButton : public FontButton {
public:
    ExplainedFontButton(const QString &text, const QString &what) : FontButton(text), m_what(what) {}
    void setBoundValue(const QVariant &v) override
    {
        FontButton::setBoundValue(v);
        const QString now = v.toString().isEmpty() ? QObject::tr("the standard Tahoma 8 pt") : v.toString();
        setToolTip(QObject::tr("%1 Click to choose another font; it is used at once.\nNow: %2").arg(m_what, now));
    }
private:
    QString m_what;
};

// [lang-1] the language takes effect at the next start: when the choice changed what will show, offer the
// restart at once (Later: the restart notice of Settings lists it when the dialog closes)
void offerLanguageRestart(SettingsDialog *d, const QString &before)
{
    mx::Settings *s = d->core()->settings();
    const QString file = s->s(misc::LanguageFile);
    const QString after = translation::nextStartLanguage(s) + QLatin1Char('|') + file;
    if (after == before)
        return;
    const QString name = !file.isEmpty() ? QFileInfo(file).fileName() : translation::languageName(translation::nextStartLanguage(s));
    if (!askRestart(d, QObject::tr("OctoMX shows its texts in %1 after a restart. Restart now?\n\n"
                                   "Your transfers continue after the restart.").arg(name)))
        return;
    d->binder()->clearRestartPending();
    MainWindow *mw = d->mainWindow();
    d->close();
    requestRestart(mw);
}

// [ui-g] Load Language From File...: only a Qt translation (.qm) is taken; anything else is refused
// with a message and the setting keeps its value (kit/translation.h loads the file when it changes)
class LanguageField : public PathField {
public:
    explicit LanguageField(const QString &text) : PathField(text, false) {}
    void setValueByUser(const QVariant &v) override
    {
        const QString path = v.toString();
        if (!path.isEmpty() && !translation::isTranslationFile(path)) {
            SettingsBinder::message(window(), QObject::tr("OctoMX"),
                                    QObject::tr("%1 is not a Qt translation file (.qm). OctoMX reads translations "
                                                "made with Qt Linguist; the language files of WinMX 3.x cannot be used.")
                                        .arg(QFileInfo(path).fileName()));
            return;
        }
        auto *d = qobject_cast<SettingsDialog *>(window());
        const QString before = d ? translation::nextStartLanguage(d->core()->settings()) + QLatin1Char('|') +
                                       d->core()->settings()->s(misc::LanguageFile)
                                 : QString();
        PathField::setValueByUser(v);
        if (d)
            offerLanguageRestart(d, before);
    }
};

class LinkText : public StaticText {
public:
    LinkText(const QString &t, const QString &url) : StaticText(t), m_url(url)
    {
        QPalette p = palette();
        p.setColor(QPalette::WindowText, chrome::Link);   // [theme-1] blue in Classic
        setPalette(p);
        setCursor(Qt::PointingHandCursor);
    }
protected:
    void mousePressEvent(QMouseEvent *) override { QDesktopServices::openUrl(QUrl(m_url)); }
private:
    QString m_url;
};

} // namespace

void buildAppearancePages(SettingsDialog *d)
{
    // ---- Appearance [obs: settings_appearance_page.png]
    {
        PageKit k(d, d->addPage(QStringLiteral("appearance"), QObject::tr("Appearance")));
        const int x = 227, w = 282;
        // [post-1] owner request: one obvious switch between the dark and the light lists (live, every
        // window); the rows below moved down by 28 px, "Search For Color Scheme Files" is one line now.
        // [theme-1] the switch chooses a theme now (Settings > Appearance > Themes has the full list)
        k.label(QObject::tr("Theme:"), x, 17, 70);
        auto *theme = k.place(new QComboBox, x + 72, 13, w - 72, 21);
        theme->setObjectName(PageKit::nameFor(QString(keys::ui::Theme)));
        theme->setToolTip(QObject::tr("The look of every window: colours, shapes, fonts and icons. Follow system uses Classic "
                                      "or Classic Light by the light or dark setting of the operating system. Colours you "
                                      "changed yourself are kept. More on the Themes page below."));
        {
            QPointer<QComboBox> pc = theme;
            auto loadThemes = [pc] {
                if (!pc)
                    return;
                QSignalBlocker block(pc);
                pc->clear();
                for (const themes::Entry &e : themes::Manager::instance()->available())
                    if (e.info)
                        pc->addItem(themeMenuName(e), e.id);   // installed themes marked, plain text
                pc->addItem(QObject::tr("Follow system"), QStringLiteral("system"));
                pc->setCurrentIndex(pc->findData(themes::Manager::instance()->chosenId()));
            };
            loadThemes();
            d->binder()->bindCustom({theme}, {QString(keys::ui::Theme)}, loadThemes);
            QObject::connect(themes::Manager::instance(), &themes::Manager::listChanged, theme, loadThemes);
            QObject::connect(themes::Manager::instance(), &themes::Manager::changed, theme, loadThemes);
            QObject::connect(theme, &QComboBox::activated, d, [d, pc, loadThemes](int i) {
                if (!pc)
                    return;
                themes::Manager *m = themes::Manager::instance();
                const QString previous = m->chosenId();
                const QString id = pc->itemData(i).toString();
                QString why;
                if (!m->choose(id, &why)) {
                    themeMessage(d, why);
                    loadThemes();
                    return;
                }
                if (m->applied() && !m->applied()->builtin)
                    offerKeepTheme(d, previous);
            });
        }
        PushButton *dark = k.button(QObject::tr("Load Standard Dark Background / Light Text Defaults"), x, 41, w, 23);
        dark->setObjectName(QStringLiteral("appearanceDark"));
        dark->setToolTip(QObject::tr("The Classic theme: black lists with light text, the classic WinMX look. Every colour "
                                     "goes back to its standard value, also the ones you changed yourself."));
        // [post-1] the two presets choose the theme and reset every colour to its defaults
        // [theme-1] the themes Classic and Classic Light
        auto preset = [d](const QString &id) {
            themes::Manager *m = themes::Manager::instance();
            QString why;
            if (!m->choose(id, &why)) {
                themeMessage(d, why);
                return;
            }
            m->resetToTheme(true);
        };
        QObject::connect(dark, &QPushButton::clicked, d, [preset] { preset(themes::classicId()); });
        PushButton *light = k.button(QObject::tr("Load Standard Light Background / Dark Text Defaults"), x, 68, w, 23);
        light->setObjectName(QStringLiteral("appearanceLight"));
        light->setToolTip(QObject::tr("The Classic Light theme: white lists with dark text. Every colour goes back to its "
                                      "standard light value, also the ones you changed yourself."));
        QObject::connect(light, &QPushButton::clicked, d, [preset] { preset(QStringLiteral("classic-light")); });
        PushButton *load = k.button(QObject::tr("Load Color Scheme From File..."), x, 96, w, 23);
        load->setObjectName(QStringLiteral("appearanceLoad"));
        load->setToolTip(QObject::tr("Read a colour scheme file (.clr) and use its colours at once in every window. "
                                     "Colours the file does not name stay as they are."));
        QObject::connect(load, &QPushButton::clicked, d, [d] {
            const QString p = PathField::browse(d->core()->settings()->s(keys::ui::ColorSchemeFile), false, d,
                                                QObject::tr("Color Schemes (*.clr *.txt);;All Files (*)"));
            if (p.isEmpty())
                return;
            QVariantMap m;
            if (!loadSchemeFile(p, &m)) {
                SettingsBinder::message(d, QObject::tr("OctoMX"), QObject::tr("%1 is not a color scheme file.").arg(QFileInfo(p).fileName()));
                return;
            }
            applyScheme(d, m);
            d->core()->settings()->setValue(keys::ui::ColorSchemeFile, p);
        });
        PushButton *save = k.button(QObject::tr("Save Current Color Scheme To File..."), x, 124, w, 23);
        save->setObjectName(QStringLiteral("appearanceSave"));
        save->setToolTip(QObject::tr("Write every current colour to a .clr file, to keep your colours or to give them "
                                     "to someone else."));
        QObject::connect(save, &QPushButton::clicked, d, [d] {
            QString p = QFileDialog::getSaveFileName(d, QObject::tr("Save Color Scheme"), d->core()->settings()->s(keys::ui::ColorSchemeFile),
                                                     QObject::tr("Color Schemes (*.clr)"));
            if (p.isEmpty())
                return;
            if (QFileInfo(p).suffix().isEmpty())
                p += QStringLiteral(".clr");
            if (saveSchemeFile(p, currentScheme(d->core()->settings())))
                d->core()->settings()->setValue(keys::ui::ColorSchemeFile, p);
            else
                SettingsBinder::message(d, QObject::tr("OctoMX"), QObject::tr("Could not write %1.").arg(p));
        });
        PushButton *find = k.button(QObject::tr("Search For Color Scheme Files"), x, 151, w, 23);
        find->setObjectName(QStringLiteral("appearanceSearch"));
        find->setToolTip(QObject::tr("Open the Search page and look for .clr colour scheme files that other users share."));
        QObject::connect(find, &QPushButton::clicked, d, [d] {
            if (d->mainWindow())
                d->mainWindow()->startSearch(QStringLiteral(".clr"));
        });
        const struct { const char *t; QLatin1StringView key; int y; const char *what; } fonts[] = {
            {QT_TRANSLATE_NOOP("QObject", "Change Normal Font..."), keys::ui::FontNormal, 178,
             QT_TRANSLATE_NOOP("QObject", "The font of buttons, labels, menus and list headers. The windows are made for Tahoma 8; to make "
                        "everything larger, texts and buttons, change \"Interface size\" on the Interface page instead.")},
            {QT_TRANSLATE_NOOP("QObject", "Change Dynamic Font..."), keys::ui::FontDynamic, 205,
             QT_TRANSLATE_NOOP("QObject", "The font of the rows in every list (search results, transfers, shared files, users).")},
            {QT_TRANSLATE_NOOP("QObject", "Change Large Font..."), keys::ui::FontLarge, 233,
             QT_TRANSLATE_NOOP("QObject", "The font of the news bar, the Networks headline and the chat room titles.")}};
        for (const auto &f : fonts) {
            auto *fb = k.place(new ExplainedFontButton(QObject::tr(f.t), QObject::tr(f.what)), x, f.y, w, 23);
            fb->setObjectName(PageKit::nameFor(QString(f.key)));
            k.b->bind(fb, QString(f.key));
        }
        // [ui-g] a Qt translation (.qm) loaded with QTranslator (kit/translation.h); the WinMX 3.x ".lng"
        // files cannot be read, so the filter offers .qm only. A file that is no translation is refused.
        // [lang-1] the file wins over the language list while it is set; both take effect at the next start
        auto *lang = k.place(new LanguageField(QObject::tr("Load Language From File...")), x, 260, w, 23);
        lang->setButtonGeometry(QRect(0, 0, 0, 0), QRect(0, 0, w, 23));
        lang->setFilter(QObject::tr("Qt Translation Files (*.qm);;All Files (*)"));
        lang->setObjectName(PageKit::nameFor(misc::LanguageFile));
        lang->setToolTip(QObject::tr("The translation file (.qm) OctoMX shows its texts in. While a file is set it is used instead "
                                     "of the language chosen below. Takes effect after a restart (OctoMX offers it)."));
        lang->button()->setToolTip(QObject::tr("Show the texts of OctoMX in a language of your own: choose a Qt translation "
                                               "file (.qm), for example one you are making. Takes effect after a restart "
                                               "(OctoMX offers it)."));
        k.b->bind(lang, misc::LanguageFile);
        // [lang-1] the language list (the row of "Reset Language To English": English is in the list)
        k.label(QObject::tr("Language:"), x, 292, 70);
        auto *choice = k.place(new QComboBox, x + 72, 288, w - 72, 21);
        choice->setObjectName(PageKit::nameFor(misc::Language));
        choice->setToolTip(QObject::tr("The language of OctoMX's windows. System language: the language of your system when "
                                       "OctoMX has it, else English. Takes effect after a restart (OctoMX offers it)."));
        auto fill = [d, choice] {
            const QSignalBlocker block(choice);
            choice->clear();
            choice->addItem(QObject::tr("System language (%1)").arg(translation::languageName(translation::systemLanguage())),
                            QStringLiteral("system"));
            for (const translation::Language &l : translation::shippedLanguages()) {
                choice->addItem(l.name, l.code);
                if (const QString st = translation::statusOf(l.code); !st.isEmpty())   // "machine translation, ..."
                    choice->setItemData(choice->count() - 1, QStringLiteral("%1: %2").arg(l.name, st), Qt::ToolTipRole);
            }
            mx::Settings *s = d->core()->settings();
            const QString file = s->s(misc::LanguageFile);
            if (!file.isEmpty()) {
                choice->addItem(QObject::tr("From file: %1").arg(QFileInfo(file).fileName()), QStringLiteral("file"));
                choice->setCurrentIndex(choice->count() - 1);
                return;
            }
            const QString v = s->s(misc::Language).trimmed();
            const int i = choice->findData(v.isEmpty() ? QStringLiteral("system") : v);
            choice->setCurrentIndex(i >= 0 ? i : 0);
        };
        fill();
        k.b->bindCustom({choice}, {QString(misc::Language), QString(misc::LanguageFile)}, fill);
        QObject::connect(choice, &QComboBox::activated, d, [d, choice](int i) {
            const QString code = choice->itemData(i).toString();
            if (code == QLatin1String("file"))
                return;
            mx::Settings *s = d->core()->settings();
            const QString before = translation::nextStartLanguage(s) + QLatin1Char('|') + s->s(misc::LanguageFile);
            d->binder()->commit(QString(misc::LanguageFile), QString());
            d->binder()->commit(QString(misc::Language), code);
            offerLanguageRestart(d, before);
        });
        // the project's own page: OctoMX has no tie to winmx.com (the 3.53 dialog linked there)
        k.label(QObject::tr("How to make or get a language file:"), 231, 316, 280);
        k.place(new LinkText(QStringLiteral("https://github.com/robtacconelli/OctoMX"),
                             QStringLiteral("https://github.com/robtacconelli/OctoMX")), 234, 330, 280, 13)
            ->setToolTip(QObject::tr("Open the OctoMX project page in your web browser: how to make a translation, "
                                     "news and the source code."));
    }
    buildThemesPage(d);   // [theme-1] Settings > Appearance > Themes (settings_themes.cpp)

    // ---- colour sub-pages (tree order of settings_appearance_subtree.png)
    listPage(d, QStringLiteral("appearance/main"), QObject::tr("Main Window"),
             {{QT_TRANSLATE_NOOP("QObject", "News Bar Background"), ckeys::NewsBackground}, {QT_TRANSLATE_NOOP("QObject", "News Bar Text"), ckeys::NewsText},
              {QT_TRANSLATE_NOOP("QObject", "News Bar Link"), ckeys::NewsLink}, {QT_TRANSLATE_NOOP("QObject", "List Header Text"), colors::ListHeaderText},
              {QT_TRANSLATE_NOOP("QObject", "List Grid Lines"), colors::ListGrid}, {QT_TRANSLATE_NOOP("QObject", "Inactive Text"), colors::InactiveText},
              // [set-1] the three "Ping" colours of the Search Window page colour the Connection Test's results
              // (the search results never used them)
              {QT_TRANSLATE_NOOP("QObject", "Connection Test: OK"), colors::PingGood}, {QT_TRANSLATE_NOOP("QObject", "Connection Test: Warning"), colors::PingMedium},
              {QT_TRANSLATE_NOOP("QObject", "Connection Test: Problem"), colors::PingBad}});
    listPage(d, QStringLiteral("appearance/wpn"), QObject::tr("OctoMX Network Window"),
             {{QT_TRANSLATE_NOOP("QObject", "Status: Ready"), colors::StatusLedOn}, {QT_TRANSLATE_NOOP("QObject", "Status: Connecting"), colors::StatusLedConnecting},
              {QT_TRANSLATE_NOOP("QObject", "Status: Failed"), colors::StatusLedError}, {QT_TRANSLATE_NOOP("QObject", "Status: Off"), colors::StatusLedOff}});
    listPage(d, QStringLiteral("appearance/other"), QObject::tr("Other Networks Window"),
             {{QT_TRANSLATE_NOOP("QObject", "Background"), colors::ListBackground}, {QT_TRANSLATE_NOOP("QObject", "Text"), colors::ListText},
              {QT_TRANSLATE_NOOP("QObject", "Selection"), colors::ListSelectedBackground}, {QT_TRANSLATE_NOOP("QObject", "Connected"), colors::ServerConnected},
              {QT_TRANSLATE_NOOP("QObject", "Connecting / Waiting"), colors::ServerConnecting}, {QT_TRANSLATE_NOOP("QObject", "Not Connected"), colors::ServerDisconnected}});
    listPage(d, QStringLiteral("appearance/servermsgs"), QObject::tr("Server Msgs"),
             {{QT_TRANSLATE_NOOP("QObject", "Background"), colors::ChatBackground}, {QT_TRANSLATE_NOOP("QObject", "Text"), colors::ChatText},
              {QT_TRANSLATE_NOOP("QObject", "Server Messages"), colors::ChatSystem}, {QT_TRANSLATE_NOOP("QObject", "Errors"), colors::ChatError},
              {QT_TRANSLATE_NOOP("QObject", "Message Of The Day"), colors::ChatMotd}, {QT_TRANSLATE_NOOP("QObject", "Timestamps"), colors::ChatTimestamp}});
    listPage(d, QStringLiteral("appearance/library"), QObject::tr("Library Window"),
             {{QT_TRANSLATE_NOOP("QObject", "Background"), colors::ListBackground}, {QT_TRANSLATE_NOOP("QObject", "Text"), colors::ListText},
              {QT_TRANSLATE_NOOP("QObject", "Selection"), colors::ListSelectedBackground}, {QT_TRANSLATE_NOOP("QObject", "Selected Text"), colors::ListSelectedText},
              {QT_TRANSLATE_NOOP("QObject", "Bitrate Below 112"), colors::BitrateLow}, {QT_TRANSLATE_NOOP("QObject", "Bitrate 112-159"), colors::BitrateMedium},
              {QT_TRANSLATE_NOOP("QObject", "Bitrate 160 And Above"), colors::BitrateHigh}, {QT_TRANSLATE_NOOP("QObject", "Partial File"), colors::PartialText},
              {QT_TRANSLATE_NOOP("QObject", "Inactive Text"), colors::InactiveText}});
    listPage(d, QStringLiteral("appearance/channellist"), QObject::tr("Channel List Window"),
             {{QT_TRANSLATE_NOOP("QObject", "Background"), colors::ListBackground}, {QT_TRANSLATE_NOOP("QObject", "Channel"), colors::ChannelName},
              {QT_TRANSLATE_NOOP("QObject", "Users"), colors::ChannelUsers}, {QT_TRANSLATE_NOOP("QObject", "Topic"), colors::ChannelTopic},
              {QT_TRANSLATE_NOOP("QObject", "Selection"), colors::ListSelectedBackground}, {QT_TRANSLATE_NOOP("QObject", "User List Text"), colors::ChatUserListText},
              {QT_TRANSLATE_NOOP("QObject", "Room Administrators (@)"), colors::ChatUserAdmin}, {QT_TRANSLATE_NOOP("QObject", "Voiced Users (+)"), colors::ChatUserVoiced}});

    // ---- Channel Window [obs: settings_appearance_channel_window_colors.png]
    {
        PageKit k(d, d->addPage(QStringLiteral("appearance/channel"), QObject::tr("Channel Window"), QStringLiteral("appearance")));
        g_colorSeq = 0;
        colorAt(k, QObject::tr("Channel Background"), colors::ChatBackground, kFull, 0);
        colorAt(k, QObject::tr("Message Text"), colors::ChatText, kHalf[0], 1);
        colorAt(k, QObject::tr("Message User Name"), colors::ChatOtherName, kHalf[1], 1);
        colorAt(k, QObject::tr("Action/Emote Text"), colors::ChatAction, kFull, 2);
        colorAt(k, QObject::tr("User Join Text"), colors::ChatJoin, kFull, 3);
        colorAt(k, QObject::tr("User Part Text"), colors::ChatPart, kFull, 4);
        colorAt(k, QObject::tr("Channel MOTD"), colors::ChatMotd, kFull, 5);
        colorAt(k, QObject::tr("Topic Change"), colors::ChatTopic, kFull, 6);
        colorAt(k, QObject::tr("Server Error"), colors::ChatError, kFull, 7);
        caption(k, QObject::tr("USER LIST"), 8);
        // [ui-h] "Server Traffic" / "Other" (OpenNap user list colours) are gone: the user list has
        // users only. Their rows show the user list colours that are used.
        colorAt(k, QObject::tr("User Names"), colors::ChatUserListText, kFull, 9);
        colorAt(k, QObject::tr("Admins (@)"), colors::ChatUserAdmin, kHalf[0], 10);
        colorAt(k, QObject::tr("Voiced (+)"), colors::ChatUserVoiced, kHalf[1], 10);
        colorAt(k, QObject::tr("Background"), colors::ChatUserListBackground, kFull, 11);
        const struct { const char *t; QLatin1StringView key; } speeds[] = {
            {QT_TRANSLATE_NOOP("QObject", "Unk"), colors::SpeedSlow}, {"14.4", colors::SpeedSlow}, {"28.8", colors::SpeedSlow}, {"33.6", colors::SpeedSlow},
            {"56K", colors::SpeedSlow}, {"64K", colors::SpeedMedium}, {"128K", colors::SpeedMedium}, {QT_TRANSLATE_NOOP("QObject", "Cable"), colors::SpeedFast},
            {"DSL", colors::SpeedFast}, {"T1", colors::SpeedFast}, {"T3+", colors::SpeedFast}};
        for (int i = 0; i < 8; ++i)
            colorAt(k, QObject::tr(speeds[i].t), speeds[i].key, kQuarter[i % 4], 12 + i / 4);   // [lang-1] Unk, Cable
        for (int i = 8; i < 11; ++i)
            colorAt(k, QObject::tr(speeds[i].t), speeds[i].key, kThird[i - 8], 14);
        caption(k, QObject::tr("INPUT BOX"), 15);
        // the last row sits 4 px higher than the 19.5-px grid (measured)
        colorAt(k, QObject::tr("Background"), colors::ChatInputBackground, kHalf[0], 16)->move(S(kHalf[0].x) - S(SettingsDialog::kPageX), S(317));
        colorAt(k, QObject::tr("Text"), colors::ChatInputText, kHalf[1], 16)->move(S(kHalf[1].x) - S(SettingsDialog::kPageX), S(317));
    }

    // ---- [ui-e] Interface: size (scale), font smoothing, size format, notifications, NG additions
    {
        PageKit k(d, d->addPage(QStringLiteral("appearance/interface"), QObject::tr("Interface"), QStringLiteral("appearance")));
        Form f(k);
        f.group(QObject::tr("Interface Size"));
        QComboBox *scale = f.combo(keys::ui::Scale, QObject::tr("Interface size:"), 110, 154);   // [small-613] 154: macOS
        for (int i = 0; i < scale->count(); ++i)
            scale->setItemText(i, scaleChoiceLabel(scale->itemData(i).toString()));
        // [qa-2] tool tips on the new controls
        scale->setToolTip(QObject::tr("How large OctoMX draws its windows, text and icons. A size too large for the screen is reduced. "
                                      "Takes effect after a restart (OctoMX asks when you close Settings)."));
        // [small-613] 154, not 150: macOS gives a combo box's text 7 px less than Linux and Windows, and "Automatic
        // (above 100 %)" needs 124 there (153 at least); the size above as wide, so that the two stay one column
        f.combo(keys::ui::SmoothFonts, QObject::tr("Smooth font edges:"), 110, 154)
            ->setToolTip(QObject::tr("Antialiased text. Automatic: on above 100 %, off at 100 % (the classic look). "
                                     "Takes effect after a restart."));
        f.text(QObject::tr("Automatic follows the display's scale setting (Windows: Settings > Display > "
                           "Scale), on Linux also the screen's pixel density. Takes effect when OctoMX is restarted."), 3);
        f.endGroup();
        f.group(QObject::tr("Lists"));
        f.check(keys::ui::ExactSizes, QObject::tr("Show exact byte counts (classic Bytes column)"))
            ->setToolTip(QObject::tr("Sizes as exact byte counts (4 388 571) instead of 4.19 MB, rates in K/s."));
        f.check(keys::ui::SearchHistoryMenu, QObject::tr("Offer recent searches in the search box"))
            ->setToolTip(QObject::tr("A drop-down arrow in the search box lists the recent searches (also Alt+Down)."));
        f.endGroup();
        f.group(QObject::tr("Notifications"));
        f.check(keys::ui::NotifyDownloadDone, QObject::tr("Notify me when a download completes"))
            ->setToolTip(QObject::tr("A balloon from the tray icon names each completed download."));
        f.endGroup();
    }

    listPage(d, QStringLiteral("appearance/search"), QObject::tr("Search Window"),
             {{QT_TRANSLATE_NOOP("QObject", "Background"), colors::ListBackground}, {QT_TRANSLATE_NOOP("QObject", "Text"), colors::ListText},
              {QT_TRANSLATE_NOOP("QObject", "Selection"), colors::ListSelectedBackground}, {QT_TRANSLATE_NOOP("QObject", "Selected Text"), colors::ListSelectedText},
              {QT_TRANSLATE_NOOP("QObject", "Low Bitrate"), colors::BitrateLow}, {QT_TRANSLATE_NOOP("QObject", "128K Bitrate"), colors::BitrateMedium},
              {QT_TRANSLATE_NOOP("QObject", "High Bitrate"), colors::BitrateHigh}, {QT_TRANSLATE_NOOP("QObject", "Slow Speed"), colors::SpeedSlow},
              {QT_TRANSLATE_NOOP("QObject", "ISDN Speed"), colors::SpeedMedium}, {QT_TRANSLATE_NOOP("QObject", "Fast Speed"), colors::SpeedFast},
              {QT_TRANSLATE_NOOP("QObject", "Partial File"), colors::PartialText}, {QT_TRANSLATE_NOOP("QObject", "Suspected Fake"), ckeys::SuspectText},
              {QT_TRANSLATE_NOOP("QObject", "Slots Free"), colors::Available}, {QT_TRANSLATE_NOOP("QObject", "1 Slot Free"), colors::SlotOne},
              {QT_TRANSLATE_NOOP("QObject", "No Slots Free"), colors::Unavailable},
              {QT_TRANSLATE_NOOP("QObject", "Incomplete Match"), colors::MatchIncomplete}, {QT_TRANSLATE_NOOP("QObject", "Can Join DL"), colors::CanJoinDownload},
              {QT_TRANSLATE_NOOP("QObject", "Downloading"), colors::CurrentlyDownloading}});
    listPage(d, QStringLiteral("appearance/hotlist"), QObject::tr("Hotlist"),
             {{QT_TRANSLATE_NOOP("QObject", "Background"), colors::ListBackground}, {QT_TRANSLATE_NOOP("QObject", "Section Headers"), colors::HotlistHeader},
              {QT_TRANSLATE_NOOP("QObject", "Temporary"), colors::HotlistTemporary}, {QT_TRANSLATE_NOOP("QObject", "Online"), colors::UserOnline},
              {QT_TRANSLATE_NOOP("QObject", "Offline"), colors::UserOffline}, {QT_TRANSLATE_NOOP("QObject", "Selection"), colors::ListSelectedBackground}});
    listPage(d, QStringLiteral("appearance/browse"), QObject::tr("Browse Window"),
             {{QT_TRANSLATE_NOOP("QObject", "Background"), colors::ListBackground}, {QT_TRANSLATE_NOOP("QObject", "Text"), colors::ListText},
              {QT_TRANSLATE_NOOP("QObject", "Selection"), colors::ListSelectedBackground}, {QT_TRANSLATE_NOOP("QObject", "Bitrate Below 112"), colors::BitrateLow},
              {QT_TRANSLATE_NOOP("QObject", "Bitrate 112-159"), colors::BitrateMedium}, {QT_TRANSLATE_NOOP("QObject", "Bitrate 160 And Above"), colors::BitrateHigh},
              {QT_TRANSLATE_NOOP("QObject", "Matches Incomplete File"), colors::MatchIncomplete},
              {QT_TRANSLATE_NOOP("QObject", "Can Join Multi-Point Download"), colors::CanJoinDownload},
              {QT_TRANSLATE_NOOP("QObject", "Currently Downloading"), colors::CurrentlyDownloading},
              {QT_TRANSLATE_NOOP("QObject", "Partial File"), colors::PartialText}});
    listPage(d, QStringLiteral("appearance/private"), QObject::tr("Private Chat Window"),
             {{QT_TRANSLATE_NOOP("QObject", "Background"), colors::ChatBackground}, {QT_TRANSLATE_NOOP("QObject", "Message Text"), colors::ChatText},
              {QT_TRANSLATE_NOOP("QObject", "My Name"), colors::ChatOwnName}, {QT_TRANSLATE_NOOP("QObject", "User Name"), colors::ChatOtherName},
              {QT_TRANSLATE_NOOP("QObject", "Action/Emote Text"), colors::ChatAction},
              {QT_TRANSLATE_NOOP("QObject", "System Messages"), colors::ChatSystem}, {QT_TRANSLATE_NOOP("QObject", "Timestamps"), colors::ChatTimestamp},
              {QT_TRANSLATE_NOOP("QObject", "Links"), colors::ChatLink}, {QT_TRANSLATE_NOOP("QObject", "Input Box Background"), colors::ChatInputBackground},
              {QT_TRANSLATE_NOOP("QObject", "Input Box Text"), colors::ChatInputText}});
    listPage(d, QStringLiteral("appearance/ignored"), QObject::tr("Ignored Users Window"),
             {{QT_TRANSLATE_NOOP("QObject", "Background"), colors::ListBackground}, {QT_TRANSLATE_NOOP("QObject", "Ignored Users"), colors::IgnoredText},
              {QT_TRANSLATE_NOOP("QObject", "Selection"), colors::ListSelectedBackground}});
    listPage(d, QStringLiteral("appearance/transfers"), QObject::tr("Transfers Window"),
             {{QT_TRANSLATE_NOOP("QObject", "Background"), colors::ListBackground}, {QT_TRANSLATE_NOOP("QObject", "Text"), colors::ListText},
              {QT_TRANSLATE_NOOP("QObject", "Transferring"), colors::TransferActive}, {QT_TRANSLATE_NOOP("QObject", "Locally Queued"), colors::TransferQueued},
              {QT_TRANSLATE_NOOP("QObject", "Complete"), colors::TransferComplete}, {QT_TRANSLATE_NOOP("QObject", "Errors / Timed Out"), colors::TransferError},
              {QT_TRANSLATE_NOOP("QObject", "Paused"), colors::TransferPaused}, {QT_TRANSLATE_NOOP("QObject", "Finding / Connecting"), colors::TransferConnecting},
              {QT_TRANSLATE_NOOP("QObject", "Negotiating"), colors::TransferNegotiating}, {QT_TRANSLATE_NOOP("QObject", "Remotely Queued"), colors::TransferRemoteQueued},
              {QT_TRANSLATE_NOOP("QObject", "Busy"), colors::TransferBusy}, {QT_TRANSLATE_NOOP("QObject", "Cancelled"), colors::TransferCancelled},
              {QT_TRANSLATE_NOOP("QObject", "Progress Bar"), colors::ProgressBar}, {QT_TRANSLATE_NOOP("QObject", "Progress Background"), colors::ProgressBackground},
              {QT_TRANSLATE_NOOP("QObject", "Parts Arriving Now"), colors::ProgressActive},
              {QT_TRANSLATE_NOOP("QObject", "Partial File"), colors::PartialText}, {QT_TRANSLATE_NOOP("QObject", "Selection"), colors::ListSelectedBackground},
              // [set-1] the network a source row names in its Speed column (listed on the Search Window page before,
              // where nothing used it)
              {QT_TRANSLATE_NOOP("QObject", "Network Name"), colors::NetworkLabel}});

    // ---- Bandwidth Window [obs: settings_appearance_bandwidth_window_colors.png]
    {
        PageKit k(d, d->addPage(QStringLiteral("appearance/bandwidth"), QObject::tr("Bandwidth Window"), QStringLiteral("appearance")));
        g_colorSeq = 0;
        k.label(QObject::tr("Incoming Graph"), kHalf[0].x, rowY(0) + 5, kHalf[0].w, Qt::AlignHCenter);
        k.label(QObject::tr("Outgoing Graph"), kHalf[1].x, rowY(0) + 5, kHalf[1].w, Qt::AlignHCenter);
        for (int col = 0; col < 2; ++col) {
            const ColorItem items[] = {
                {QT_TRANSLATE_NOOP("QObject", "Background"), colors::GraphBackground}, {QT_TRANSLATE_NOOP("QObject", "Labels"), colors::GraphText},
                {QT_TRANSLATE_NOOP("QObject", "Lines"), colors::GraphGrid}, {QT_TRANSLATE_NOOP("QObject", "Uploads"), colors::GraphUp},
                {QT_TRANSLATE_NOOP("QObject", "Downloads"), colors::GraphDown}, {QT_TRANSLATE_NOOP("QObject", "Overlay Routing"), colors::GraphOverlay},
                {QT_TRANSLATE_NOOP("QObject", "DHT/UDP Packets"), colors::GraphPackets}, {QT_TRANSLATE_NOOP("QObject", "Incoming Peers"), colors::GraphIncomingPeers},
                {QT_TRANSLATE_NOOP("QObject", "Outgoing Peers"), colors::GraphOutgoingPeers},
                {QT_TRANSLATE_NOOP("QObject", "Server Traffic"), col == 0 ? colors::GraphServerIn : colors::GraphServerOut},
                {QT_TRANSLATE_NOOP("QObject", "Other"), colors::GraphOther}};
            int n = 1;
            for (const ColorItem &it : items)
                colorAt(k, QObject::tr(it.label), it.key, kHalf[col], n++);
        }
    }
}

} // namespace mx::ui

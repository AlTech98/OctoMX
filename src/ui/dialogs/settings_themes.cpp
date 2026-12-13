// SPDX-License-Identifier: GPL-3.0-or-later
// Settings > Appearance > Themes, the install question and "Keep this theme?". [theme-1]
#include "ui/dialogs/settings_themes.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtGui/QPainter>
#include <QtWidgets/QDialog>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QTreeWidget>

#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/settings_binding.h"
#include "ui/dialogs/settings_dialog.h"
#include "ui/dialogs/settings_pages.h"
#include "ui/kit/colors.h"
#include "ui/kit/draw.h"
#include "ui/kit/fit_layout.h"
#include "ui/kit/fit_need.h"
#include "ui/kit/launcher.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/kit/theme_manager.h"
#include "ui/kit/widgets.h"

namespace mx::ui {

using themes::Manager;
using themes::ThemeData;
using themes::ThemePtr;
using themes::plainText;
namespace limits = themes::limits;

namespace {

ThemeQuestionHook &questionHook()
{
    static ThemeQuestionHook h;
    return h;
}

// a picture of a theme, drawn at its size (device pixels). A label without text, so the search of the
// Settings window reads its tool tip like the one of any other label.
class PreviewBox : public QLabel {
public:
    explicit PreviewBox(QWidget *parent = nullptr) : QLabel(parent) {}
    void setTheme(const ThemePtr &t)
    {
        m_theme = t;
        m_image = QImage();
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), chrome::Face);
        if (m_theme) {
            if (m_image.size() != draw::inset(rect(), 1).size())
                m_image = themes::previewOf(*m_theme, draw::inset(rect(), 1).size());
            p.drawImage(draw::inset(rect(), 1).topLeft(), m_image);
        } else {
            p.setPen(chrome::DisabledText);
            draw::text(&p, rect(), Qt::AlignCenter, QObject::tr("No preview"));
        }
        draw::thinSunken(&p, rect());
    }

private:
    ThemePtr m_theme;
    QImage m_image;
};

// [iss-13] the texts of a theme are cleaned by plainText() and shown the program's one plain way: a QLabel (plain by
// the program's rule), SettingsBinder::message / ask (plain boxes), literalMenuText() in a menu

QString notesText(const QStringList &all)
{
    QStringList notes;
    for (const QString &n : all)
        notes << plainText(n, 200);
    QStringList shown = notes.mid(0, 6);
    if (notes.size() > 6)
        shown << (notes.size() == 7 ? QObject::tr("... and one more note.")
                                    : QObject::tr("... and %1 more notes.").arg(notes.size() - 6));
    return shown.join(QLatin1Char('\n'));
}

// the dialog of a theme: name, author, preview, description, notes, two buttons
bool themeQuestion(QWidget *parent, const QString &title, const ThemeData &t, const QString &question,
                   const QStringList &notes, const QString &yes, const QString &no, int timeoutSeconds = 0)
{
    QDialog dlg(parent);
    dlg.setObjectName(QStringLiteral("themeQuestion"));
    dlg.setWindowTitle(literalTitle(title));   // [iss-13] OctoMX's own words (Install Theme, Keep This Theme?)
    dlg.setFixedSize(SS(420, notes.isEmpty() ? 236 : 300));
    auto *preview = new PreviewBox(&dlg);
    preview->setObjectName(QStringLiteral("themeQuestionPreview"));
    preview->setGeometry(SR(12, 12, 192, 120));
    preview->setTheme(std::make_shared<ThemeData>(t));
    auto *name = new QLabel(plainText(t.name, limits::kShownName), &dlg);
    name->setObjectName(QStringLiteral("themeQuestionName"));
    name->setFont(boldFont());
    name->setGeometry(SR(214, 12, 194, 16));
    auto *by = new QLabel(t.author.isEmpty() ? QString() : QObject::tr("by %1").arg(plainText(t.author, limits::kShownName)), &dlg);
    by->setObjectName(QStringLiteral("themeQuestionAuthor"));
    by->setGeometry(SR(214, 30, 194, 14));
    auto *desc = new QLabel(plainText(t.description), &dlg);
    desc->setObjectName(QStringLiteral("themeQuestionDescription"));
    desc->setWordWrap(true);
    desc->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    desc->setGeometry(SR(214, 48, 194, 84));
    int y = 142;
    if (!notes.isEmpty()) {
        auto *n = new QLabel(notesText(notes), &dlg);
        n->setObjectName(QStringLiteral("themeQuestionNotes"));
        n->setWordWrap(true);
        n->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        n->setGeometry(SR(12, y, 396, 60));
        y += 64;
    }
    auto *q = new QLabel(question, &dlg);
    q->setWordWrap(true);
    q->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    q->setGeometry(SR(12, y, 396, 52));
    auto *ok = new PushButton(yes, &dlg);
    ok->setObjectName(QStringLiteral("themeQuestionYes"));
    ok->setGeometry(SR(420 - 12 - 2 * 110 - 6, y + 58, 110, 23));
    auto *cancel = new PushButton(no, &dlg);
    cancel->setObjectName(QStringLiteral("themeQuestionNo"));
    cancel->setGeometry(SR(420 - 12 - 110, y + 58, 110, 23));
    QObject::connect(ok, &QPushButton::clicked, &dlg, &QDialog::accept);
    QObject::connect(cancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    QTimer countdown;
    if (timeoutSeconds > 0) {
        // the "no" answer comes by itself; the button counts down
        cancel->setDefault(true);
        auto left = std::make_shared<int>(timeoutSeconds);
        cancel->setText(QStringLiteral("%1 (%2)").arg(no, QString::number(*left)));
        QObject::connect(&countdown, &QTimer::timeout, &dlg, [&dlg, cancel, no, left] {
            if (--*left <= 0) {
                dlg.reject();
                return;
            }
            cancel->setText(QStringLiteral("%1 (%2)").arg(no, QString::number(*left)));
        });
        countdown.start(1000);
    } else {
        ok->setDefault(true);
    }
    return dlg.exec() == QDialog::Accepted;
}

// the name and author of an exported theme
bool askExportName(QWidget *parent, QString *name, QString *author)
{
    QDialog dlg(parent);
    dlg.setObjectName(QStringLiteral("themeExportName"));
    dlg.setWindowTitle(QObject::tr("Export Current Look As Theme"));
    dlg.setFixedSize(SS(320, 112));
    auto *l1 = new QLabel(QObject::tr("Theme name:"), &dlg);
    l1->setGeometry(SR(12, 15, 80, 14));
    auto *e1 = new QLineEdit(*name, &dlg);
    e1->setObjectName(QStringLiteral("themeExportNameEdit"));
    e1->setMaxLength(60);
    e1->setToolTip(QObject::tr("The name the theme shows in the list of themes."));
    e1->setGeometry(SR(96, 12, 212, 20));
    auto *l2 = new QLabel(QObject::tr("Author:"), &dlg);
    l2->setGeometry(SR(12, 43, 80, 14));
    auto *e2 = new QLineEdit(*author, &dlg);
    e2->setObjectName(QStringLiteral("themeExportAuthorEdit"));
    e2->setMaxLength(60);
    e2->setToolTip(QObject::tr("Your name or nickname, shown with the theme. May stay empty."));
    e2->setGeometry(SR(96, 40, 212, 20));
    auto *ok = new PushButton(QObject::tr("OK"), &dlg);
    ok->setDefault(true);
    ok->setGeometry(SR(144, 78, 80, 23));
    auto *cancel = new PushButton(QObject::tr("Cancel"), &dlg);
    cancel->setGeometry(SR(228, 78, 80, 23));
    QObject::connect(ok, &QPushButton::clicked, &dlg, &QDialog::accept);
    QObject::connect(cancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted || e1->text().trimmed().isEmpty())
        return false;
    *name = e1->text().trimmed();
    *author = e2->text().trimmed();
    return true;
}

} // namespace

void setThemeQuestionHook(const ThemeQuestionHook &h)
{
    questionHook() = h;
}

QString themeTitle(const ThemeData &t)
{
    const QString name = plainText(t.name, limits::kShownName);
    return t.author.isEmpty() ? name : QObject::tr("%1 by %2").arg(name, plainText(t.author, limits::kShownName));
}

QString themeMenuName(const themes::Entry &e)
{
    const QString name = plainText(e.info ? e.info->name : e.id, limits::kShownName);
    return e.builtin ? name : QObject::tr("%1 (installed)").arg(name);
}

void themeMessage(QWidget *parent, const QString &text)
{
    SettingsBinder::message(parent, QObject::tr("OctoMX"), plainText(text));
}

void offerKeepTheme(QWidget *parent, const QString &previousId)
{
    Manager *m = Manager::instance();
    const ThemePtr now = m->applied();
    if (!now || previousId == m->appliedId())
        return;
    bool keep;
    m->setToConfirm(previousId);   // stored first: if OctoMX ends during the question, the next start goes back
    if (questionHook())
        keep = questionHook()(QStringLiteral("keep"), *now, {});
    else
        keep = themeQuestion(parent, QObject::tr("Keep This Theme?"), *now,
                             QObject::tr("Keep this theme? Without an answer OctoMX goes back to the theme you had."),
                             {}, QObject::tr("Keep"), QObject::tr("Go Back"), 15);
    m->setToConfirm(QString());
    if (keep)
        return;
    QString why;
    if (!m->choose(previousId, &why))
        m->choose(themes::classicId(), &why);
}

bool askInstallTheme(QWidget *parent, const QString &file)
{
    // one read: these bytes are checked, shown and (after a yes) written
    QString why;
    QByteArray data;
    if (QFileInfo(file).isDir()) {
        themeMessage(parent, QObject::tr("A theme in a folder is not installed: copy the folder into the themes folder (Open Themes Folder)."));
        return false;
    }
    if (!themes::readRegularFile(QFileInfo(file).canonicalFilePath().isEmpty() ? file : QFileInfo(file).canonicalFilePath(),
                                 limits::kFileBytes, &data, &why)) {
        themeMessage(parent, QObject::tr("The theme %1 cannot be used: %2.").arg(plainText(QFileInfo(file).fileName(), limits::kShownName), why));
        return false;
    }
    ThemePtr t = themes::readThemeData(data, file, &why);
    if (!t) {
        themeMessage(parent, why);
        return false;
    }
    Manager *m = Manager::instance();
    ThemePtr replaced;
    m->installTarget(*t, &replaced);
    const QStringList notes = t->warnings;
    bool yes;
    if (questionHook()) {
        yes = questionHook()(QStringLiteral("install"), *t, notes);
    } else {
        // the theme that is replaced is named as it is installed (its name and author), so a theme cannot
        // pass for a newer copy of another one
        const QString q = replaced
                              ? (replaced->author.isEmpty()
                                     ? QObject::tr("It replaces the installed theme %1. Install the theme and use it now?")
                                           .arg(plainText(replaced->name, limits::kShownName))
                                     : QObject::tr("It replaces the installed theme %1 by %2. Install the theme and use it now?")
                                           .arg(plainText(replaced->name, limits::kShownName), plainText(replaced->author, limits::kShownName)))
                              : QObject::tr("Install the theme and use it now? You can go back to any other theme in "
                                            "Settings > Appearance > Themes.");
        yes = themeQuestion(parent, QObject::tr("Install Theme"), *t, q, notes, QObject::tr("Install and Use"), QObject::tr("Cancel"));
    }
    if (!yes)
        return false;
    const QString previous = m->chosenId();
    QString installed;
    if (!m->installData(data, t, &installed, &why) || !m->choose(installed, &why)) {
        themeMessage(parent, why);
        return false;
    }
    offerKeepTheme(parent, previous);
    return true;
}

// ---------------------------------------------------------------------------------- the page

void buildThemesPage(SettingsDialog *d)
{
    PageKit k(d, d->addPage(QStringLiteral("appearance/themes"), QObject::tr("Themes"), QStringLiteral("appearance")));
    Manager *m = Manager::instance();

    k.label(QObject::tr("A theme changes colours, shapes, fonts, icons and sounds."), 215, 9, 307);
    auto *list = k.place(new QTreeWidget, 215, 26, 307, 104);
    list->setObjectName(QStringLiteral("themeList"));
    list->setToolTip(QObject::tr("The built-in themes and the themes you installed. Double-click one to use it."));
    list->setColumnCount(3);
    list->setHeaderLabels({QObject::tr("Theme"), QObject::tr("Author"), QObject::tr("Kind")});
    list->setRootIsDecorated(false);
    list->setUniformRowHeights(true);
    list->setAllColumnsShowFocus(true);
    list->header()->setStretchLastSection(false);
    list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    list->header()->resizeSection(1, S(86));
    list->header()->resizeSection(2, S(66));
    list->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    list->header()->setSectionResizeMode(2, QHeaderView::Fixed);
    list->header()->setSectionsClickable(false);

    auto *preview = k.place(new PreviewBox, 215, 136, 150, 94);
    preview->setObjectName(QStringLiteral("themePreview"));
    preview->setToolTip(QObject::tr("How the selected theme looks: its own picture, or a sample drawn from its colours and shapes."));
    auto *about = k.wrap(QString(), 371, 136, 151, 94);
    about->setObjectName(QStringLiteral("themeAbout"));

    PushButton *apply = k.button(QObject::tr("Apply"), 215, 236, 74);
    apply->setObjectName(QStringLiteral("themeApply"));
    apply->setToolTip(QObject::tr("Use the selected theme now, in every window. Colours and fonts you changed yourself are kept."));
    PushButton *install = k.button(QObject::tr("Install From File..."), 293, 236, 115);
    install->setObjectName(QStringLiteral("themeInstall"));
    install->setToolTip(QObject::tr("Install a theme file (.octotheme) someone gave you. It is checked first; a file that is "
                                    "damaged or not a theme is refused."));
    PushButton *remove = k.button(QObject::tr("Remove"), 412, 236, 110);
    remove->setObjectName(QStringLiteral("themeRemove"));
    remove->setToolTip(QObject::tr("Delete the selected installed theme. Built-in themes cannot be removed."));
    PushButton *folder = k.button(QObject::tr("Open Themes Folder"), 215, 263, 135);
    folder->setObjectName(QStringLiteral("themeFolder"));
    folder->setToolTip(QObject::tr("Show the folder of the installed themes in the file manager."));
    PushButton *exportBtn = k.button(QObject::tr("Export Current Look As Theme..."), 354, 263, 168);
    exportBtn->setObjectName(QStringLiteral("themeExport"));
    exportBtn->setToolTip(QObject::tr("Save the look you see now (the theme with your own colours and fonts) as a theme file "
                                      "to keep or to give to someone else."));
    if (fit::autoFit()) {
        // [lang-2b] a translation: a longer Export takes what Open Themes Folder does not need (the fitter only
        // widens a control into free room, and the two buttons touch); English keeps the designed widths
        const int short_ = buttonNeed(exportBtn) - exportBtn->width();
        const int spare = folder->width() - buttonNeed(folder);
        if (short_ > 0 && spare > 0) {
            const int move = qMin(short_, spare);
            folder->resize(folder->width() - move, folder->height());
            exportBtn->setGeometry(exportBtn->geometry().adjusted(-move, 0, 0, 0));
        }
    }
    auto *custom = k.wrap(QString(), 215, 293, 193, 26);
    custom->setObjectName(QStringLiteral("themeCustomised"));
    PushButton *reset = k.button(QObject::tr("Reset To Theme"), 412, 293, 110);
    reset->setObjectName(QStringLiteral("themeReset"));
    reset->setToolTip(QObject::tr("Give every colour and font the value of the theme in use, also the ones you changed yourself."));
    auto *back = k.wrap(QObject::tr("If a theme makes OctoMX hard to use: tray icon menu > Theme > Classic, or start OctoMX "
                                    "with --theme classic."), 215, 322, 307, 26);
    back->setObjectName(QStringLiteral("themeWayBack"));

    QPointer<QTreeWidget> plist = list;
    auto selectedId = [plist]() -> QString {
        if (!plist || !plist->currentItem())
            return QString();
        return plist->currentItem()->data(0, Qt::UserRole).toString();
    };
    auto showSelected = [=]() {
        const QString id = selectedId();
        QString why;
        // what the list knows of it (texts and a small preview): nothing more is read until Apply
        ThemePtr t = id.isEmpty() ? ThemePtr() : m->info(id, &why);
        preview->setTheme(t);
        if (t) {
            QString text = plainText(t->description);
            if (!t->version.isEmpty())
                text += (text.isEmpty() ? QString() : QStringLiteral("\n")) + QObject::tr("Version %1").arg(plainText(t->version, 20));
            about->setText(text);
        } else {
            about->setText(plainText(why));
        }
        const bool installed = !id.isEmpty() && m->isInstalled(id);
        remove->setEnabled(installed);
        apply->setEnabled(t && id != m->appliedId());
    };
    auto showCustom = [=]() {
        const int n = m->customisedCount();
        custom->setText(n == 0   ? QObject::tr("You use the theme's own colours and fonts.")
                        : n == 1 ? QObject::tr("You changed one colour or font of this theme.")
                                 : QObject::tr("You changed %1 colours or fonts of this theme.").arg(n));
        reset->setEnabled(n > 0);
        // a --theme <file> run: what Reset does then (the stored settings belong to the chosen theme)
        if (m->isTrial()) {
            back->setText(QObject::tr("A theme file is tried in this run and nothing of it is stored. Reset gives your "
                                      "settings the values of %1.").arg(plainText(m->storedThemeName(), limits::kShownName)));
            reset->setToolTip(QObject::tr("Give every colour and font the value of the stored theme, also the ones you "
                                          "changed yourself. This run keeps showing the theme file."));
        } else {
            back->setText(QObject::tr("If a theme makes OctoMX hard to use: tray icon menu > Theme > Classic, or start "
                                      "OctoMX with --theme classic."));
            reset->setToolTip(QObject::tr("Give every colour and font the value of the theme in use, also the ones you changed yourself."));
        }
    };
    auto fill = [=]() {
        if (!plist)
            return;
        const QString keep = selectedId().isEmpty() ? m->appliedId() : selectedId();
        QSignalBlocker block(plist);
        plist->clear();
        QTreeWidgetItem *current = nullptr;
        for (const themes::Entry &e : m->available()) {
            auto *it = new QTreeWidgetItem(plist);
            it->setData(0, Qt::UserRole, e.id);
            QString name = plainText(e.info ? e.info->name : e.id, limits::kShownName);
            if (e.id == m->appliedId())
                name = QObject::tr("%1 (in use)").arg(name);
            it->setText(0, name);
            it->setText(1, e.info ? plainText(e.info->author, limits::kShownName) : QString());
            it->setText(2, e.builtin ? QObject::tr("Built in") : e.error.isEmpty() ? QObject::tr("Installed") : QObject::tr("Damaged"));
            // no tool tip with a theme's text: a damaged theme's reason is shown beside the preview when it is
            // selected
            if (e.id == keep)
                current = it;
        }
        if (!current && plist->topLevelItemCount() > 0)
            current = plist->topLevelItem(0);
        plist->setCurrentItem(current);
        showSelected();
        showCustom();
    };
    fill();
    QObject::connect(list, &QTreeWidget::currentItemChanged, list, [=] { showSelected(); });
    QObject::connect(m, &Manager::listChanged, list, [=] { fill(); });
    QObject::connect(m, &Manager::changed, list, [=] { fill(); });
    QObject::connect(d->core()->settings(), &Settings::changed, list, [=](const QString &key) {
        if (Manager::overlayKeys().contains(key))
            showCustom();
    });

    auto applySelected = [=]() {
        const QString id = selectedId();
        if (id.isEmpty() || id == m->appliedId())
            return;
        const QString previous = m->chosenId();
        QString why;
        if (!m->choose(id, &why)) {
            themeMessage(d, why);
            return;
        }
        const ThemePtr t = m->applied();
        if (t && !t->builtin)
            offerKeepTheme(d, previous);   // a theme from someone else: going back by itself if nobody answers
    };
    QObject::connect(apply, &QPushButton::clicked, d, applySelected);
    QObject::connect(list, &QTreeWidget::itemDoubleClicked, d, applySelected);

    QObject::connect(install, &QPushButton::clicked, d, [=] {
        const QString file = QFileDialog::getOpenFileName(d, QObject::tr("Install Theme"), QString(),
                                                          QObject::tr("OctoMX Themes (*.octotheme)"));
        if (!file.isEmpty())
            askInstallTheme(d, file);   // the same way in as a double-click: read once, check, ask, write
    });
    QObject::connect(remove, &QPushButton::clicked, d, [=] {
        const QString id = selectedId();
        if (id.isEmpty())
            return;
        if (SettingsBinder::ask(d, QObject::tr("Remove Theme"),
                                QObject::tr("Remove the theme %1? Its file is deleted from the themes folder.")
                                    .arg(plist && plist->currentItem() ? plist->currentItem()->text(0) : plainText(id, limits::kShownName)),
                                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        QString why;
        if (!m->remove(id, &why))
            themeMessage(d, why);
    });
    QObject::connect(folder, &QPushButton::clicked, d, [=] {
        QDir().mkpath(m->themesDir());
        QString why;
        if (!launcher::showInFolder(m->themesDir(), &why))
            themeMessage(d, QObject::tr("Could not open %1. %2").arg(QDir::toNativeSeparators(m->themesDir()), why));
    });
    QObject::connect(exportBtn, &QPushButton::clicked, d, [=] {
        QString name = m->applied() ? QObject::tr("My %1").arg(plainText(m->applied()->name, limits::kShownName)) : QObject::tr("My Theme");
        QString author;
        if (!askExportName(d, &name, &author))
            return;
        QString file = QFileDialog::getSaveFileName(d, QObject::tr("Export Current Look As Theme"),
                                                    QDir(QDir::homePath()).filePath(themes::idFromName(name) + QStringLiteral(".octotheme")),
                                                    QObject::tr("OctoMX Themes (*.octotheme)"));
        if (file.isEmpty())
            return;
        if (QFileInfo(file).suffix().isEmpty())
            file += QStringLiteral(".octotheme");
        QString why;
        if (!m->exportLook(file, name, author, &why))
            themeMessage(d, why);
    });
    QObject::connect(reset, &QPushButton::clicked, d, [=] {
        const QString q = m->isTrial()
                              ? QObject::tr("Give every colour and font the value of %1, the stored theme? The ones you changed "
                                            "yourself are lost. This run keeps showing the theme file.")
                                    .arg(plainText(m->storedThemeName(), limits::kShownName))
                              : QObject::tr("Give every colour and font the value of the theme? The ones you changed yourself are lost.");
        if (SettingsBinder::ask(d, QObject::tr("Reset To Theme"), q, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        m->resetToTheme();
    });
    // ui/theme is bound to the Theme: box of the Appearance page; this page follows the theme manager
}

} // namespace mx::ui

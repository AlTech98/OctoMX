// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] see rename_dialog.h
#include "ui/dialogs/rename_dialog.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>
#include <QtGui/QAction>
#include <QtGui/QKeySequence>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QTreeWidget>

#include <memory>

#include "mx/file_names.h"
#include "mx/log_text.h"
#include "mx/services.h"
#include "ui/dialogs/settings_binding.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/kit/core_text.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/scale.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/widgets.h"
#include "ui/main_window.h"
#include "ui/script_driver.h"

namespace mx::ui {

std::function<int(RenameDialog *)> RenameDialog::s_execHook;

RenameDialog::RenameDialog(const QList<Choice> &choices, const QString &originalName, const QString &note, QWidget *parent)
    : QDialog(parent), m_choices(choices), m_originalName(originalName)
{
    if (m_choices.isEmpty())
        m_choices << Choice();
    setObjectName(QStringLiteral("renameDialog"));
    setWindowTitle(tr("Rename"));
    const bool several = m_choices.size() > 1;
    const int top = several ? 30 : 0;
    setFixedSize(SS(400, 196 + top));
    if (several) {
        auto *wl = new QLabel(tr("Rename:"), this);
        wl->setGeometry(SR(12, 14, 70, 14));
        m_what = new QComboBox(this);
        m_what->setObjectName(QStringLiteral("renameWhat"));
        m_what->setToolTip(tr("What gets the new name: the file, or one of the folders it is in"));
        for (const Choice &c : std::as_const(m_choices))
            m_what->addItem(c.label);
        m_what->setGeometry(SR(84, 10, 304, 22));
        connect(m_what, &QComboBox::currentIndexChanged, this, [this] {
            m_edit->setText(choice().current);
            m_edit->selectAll();
            update();
        });
    }
    auto *l = new QLabel(tr("New name for \"%1\":").arg(m_choices.first().current), this);
    l->setObjectName(QStringLiteral("renameLabel"));
    l->setGeometry(SR(12, 12 + top, 376, 14));
    if (several)
        connect(m_what, &QComboBox::currentIndexChanged, l, [this, l] { l->setText(tr("New name for \"%1\":").arg(choice().current)); });
    m_edit = new QLineEdit(this);
    m_edit->setObjectName(QStringLiteral("renameEdit"));
    m_edit->setToolTip(tr("The new name, one name without a folder. The name on the disk changes too; what identifies the "
                          "download (its hashes, its sources, a torrent's info-hash) stays the same."));
    m_edit->setText(m_choices.first().current);
    m_edit->setGeometry(SR(12, 32 + top, 376, 21));
    // the name without its extension is selected (typing replaces it, the extension stays)
    const QString cur = m_choices.first().current;
    const int dot = cur.lastIndexOf(QLatin1Char('.'));
    if (dot > 0 && cur.size() - dot <= 6)
        m_edit->setSelection(0, dot);
    else
        m_edit->selectAll();
    m_hint = new QLabel(this);
    m_hint->setObjectName(QStringLiteral("renameHint"));
    m_hint->setWordWrap(true);
    m_hint->setGeometry(SR(12, 58 + top, 376, 42));
    auto *n = new QLabel(this);
    n->setObjectName(QStringLiteral("renameNote"));
    n->setWordWrap(true);
    QString noteText = note;
    if (!originalName.isEmpty())
        noteText += (noteText.isEmpty() ? QString() : QStringLiteral(" "))
                    + tr("The networks know it as \"%1\".").arg(originalName);
    n->setText(noteText);
    n->setToolTip(tr("What other users and the networks see of this download after the rename"));
    n->setGeometry(SR(12, 104 + top, 376, 56));
    auto *ok = new PushButton(tr("OK"), this);
    ok->setObjectName(QStringLiteral("renameOk"));
    ok->setToolTip(tr("Rename it now"));
    ok->setDefault(true);
    ok->setAutoDefault(true);
    ok->setGeometry(SR(232, 166 + top, 75, 23));
    connect(ok, &QPushButton::clicked, this, &QDialog::accept);
    m_ok = ok;
    auto *cancel = new PushButton(tr("Cancel"), this);
    cancel->setObjectName(QStringLiteral("renameCancel"));
    cancel->setToolTip(tr("Keep the name it has"));
    cancel->setGeometry(SR(313, 166 + top, 75, 23));
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_edit, &QLineEdit::textChanged, this, &RenameDialog::update);
    update();
}

const RenameDialog::Choice &RenameDialog::choice() const
{
    const int i = m_what ? m_what->currentIndex() : 0;
    return m_choices.at(i >= 0 && i < m_choices.size() ? i : 0);
}

QString RenameDialog::inner() const { return choice().inner; }

QString RenameDialog::newName() const { return names::repaired(m_edit->text()); }

void RenameDialog::update()
{
    const QString typed = m_edit->text();
    const QString name = names::repaired(typed);
    const Choice &c = choice();
    QString hint;
    bool ok = true;
    switch (names::problem(typed)) {
    case names::Problem::Empty:
        hint = tr("Type a name.");
        ok = false;
        break;
    case names::Problem::Dots:
        hint = tr("\".\" and \"..\" cannot be a name.");
        ok = false;
        break;
    case names::Problem::Folder:
        hint = tr("A name cannot hold \"/\" or \"\\\": Rename does not move anything to another folder.");
        ok = false;
        break;
    case names::Problem::Repaired:
        hint = tr("Not every system can store this name; it will be: %1").arg(name);
        break;
    case names::Problem::Ours:
        // its own name before a rename is always allowed (inside a torrent OctoMX knows it: it says no otherwise)
        if (c.inner.isEmpty() && !m_originalName.isEmpty() && typed == m_originalName)
            break;
        hint = c.inner.isEmpty() ? tr("OctoMX and BitTorrent give names of this form to their own working files (part files, markers): "
                                      "choose another name.")
                                 : tr("OctoMX and BitTorrent give names of this form to their own working files: only the name it had "
                                      "in the torrent can be given back.");
        ok = !c.inner.isEmpty();
        break;
    default:
        break;
    }
    if (ok && name == c.current) {
        hint = tr("This is its name now.");
        ok = false;
    }
    if (ok && !c.folder.isEmpty()) {
        switch (names::checkTarget(c.folder, c.current, name)) {
        case names::Problem::CaseOnly:
            hint = tr("Only upper and lower case change, and this disk does not tell them apart: give it another name first, "
                      "then this one.");
            ok = false;
            break;
        case names::Problem::PathTooLong:
            hint = tr("The path would be longer than the system allows; choose a shorter name.");
            ok = false;
            break;
        case names::Problem::Exists:
            hint = tr("A file or folder of this name is there already; it is never overwritten (OK offers a free name).");
            break;
        default:
            break;
        }
    }
    m_hint->setText(hint);
    m_ok->setEnabled(ok);
}

int RenameDialog::run()
{
    return s_execHook ? s_execHook(this) : exec();
}

// ------------------------------------------------------------------------------------------------ rename
namespace rename {

std::function<bool(QWidget *, const QString &, const QString &)> s_takenHook;

namespace {

// the folder that holds the download on the disk (empty: an unfinished part file, it has no name there yet)
QString folderOf(const TransferInfo &t)
{
    if (t.savePath.isEmpty())
        return QString();
    const QFileInfo fi(t.savePath);
    if (fi.fileName() != t.name && !(t.isBundle && fi.isDir()))
        return QString();
    return fi.absolutePath();
}

void message(QWidget *parent, const QString &title, const QString &text)
{
    if (s_takenHook) {   // a test drives it: no window
        qInfo("rename: %s: %s", qUtf8Printable(title), qUtf8Printable(userText(text)));   // a test reads it: the text marked as a whole
        return;
    }
    SettingsBinder::message(parent, title, text);   // [iss-13] the plain box (the text quotes names)
}

bool askTaken(QWidget *parent, const QString &name, const QString &free)
{
    if (s_takenHook)
        return s_takenHook(parent, name, free);
    QMessageBox box(QMessageBox::Question, RenameDialog::tr("Rename"),
                    RenameDialog::tr("A file or folder named \"%1\" is there already, and it is never overwritten.\n\nUse the name \"%2\" instead?")
                        .arg(name, free),
                    QMessageBox::Yes | QMessageBox::No, parent);
    box.setTextFormat(Qt::PlainText);   // [iss-13] names as written
    box.button(QMessageBox::Yes)->setText(RenameDialog::tr("Use \"%1\"").arg(literalMenuText(free)));   // [iss-13] "&" is no accelerator
    box.button(QMessageBox::Yes)->setToolTip(RenameDialog::tr("Rename it to the free name"));
    box.button(QMessageBox::No)->setText(RenameDialog::tr("Another Name..."));
    box.button(QMessageBox::No)->setToolTip(RenameDialog::tr("Back to the name, to type another one"));
    return box.exec() == QMessageBox::Yes;
}

QString noteFor(const TransferInfo &t)
{
    if (!t.hashes.btih.isEmpty())
        return RenameDialog::tr("Peers, trackers and the torrent's info-hash do not change; a magnet link copied from it keeps the torrent's own "
                  "name.");
    return RenameDialog::tr("Its sources and hashes do not change: the networks find it by its hashes, a name search by the name they know.");
}

} // namespace

QString linkName(const TransferInfo &t) { return t.originalName.isEmpty() ? t.name : t.originalName; }

bool renameDownload(QWidget *parent, Core *core, const TransferInfo &t, const QString &inner)
{
    TransferService *ts = core ? core->transfers() : nullptr;
    if (!ts)
        return false;
    QString why;
    if (!ts->canRenameDownload(t.id, &why)) {
        message(parent, RenameDialog::tr("Rename"), RenameDialog::tr("\"%1\" cannot be renamed now. %2").arg(t.name, coreText(why)));
        return false;
    }
    QList<RenameDialog::Choice> choices;
    const QString folder = folderOf(t);
    if (inner.isEmpty()) {
        choices << RenameDialog::Choice{t.name, QString(), t.name, folder};
    } else {
        // a file inside the torrent: the file, or one of the folders it is in
        const QString path = QDir::fromNativeSeparators(inner);
        const QString base = t.isBundle && QFileInfo(t.savePath).isDir() ? QFileInfo(t.savePath).absolutePath()
                                                                          : (folder.isEmpty() ? QString() : folder);
        const QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        for (int i = int(parts.size()) - 1; i >= 0; --i) {
            const QString p = QStringList(parts.mid(0, i + 1)).join(QLatin1Char('/'));
            const QString at = base.isEmpty() ? QString() : QDir(base).filePath(QStringList(parts.mid(0, i)).join(QLatin1Char('/')));
            const QString label = i == int(parts.size()) - 1 ? RenameDialog::tr("The file \"%1\"").arg(parts.at(i))
                                  : i == 0                  ? RenameDialog::tr("The folder \"%1\" (the whole download)").arg(parts.at(i))
                                                            : RenameDialog::tr("The folder \"%1\"").arg(parts.at(i));
            const bool whole = i == 0 && i != int(parts.size()) - 1 && t.isBundle;   // the top folder: the download itself
            choices << RenameDialog::Choice{label, whole ? QString() : p, parts.at(i), QDir::cleanPath(at)};
            if (base.isEmpty())
                choices.last().folder.clear();
        }
    }
    QString typed;
    int which = 0;
    for (;;) {
        RenameDialog dlg(choices, t.originalName, noteFor(t), parent);
        if (!typed.isEmpty()) {
            if (auto *what = dlg.findChild<QComboBox *>(QStringLiteral("renameWhat")))
                what->setCurrentIndex(which);
            dlg.edit()->setText(typed);
        }
        if (dlg.run() != QDialog::Accepted)
            return false;
        QString name = dlg.newName();
        const RenameDialog::Choice c = dlg.choice();
        if (!c.folder.isEmpty() && names::checkTarget(c.folder, c.current, name) == names::Problem::Exists) {
            const QString free = names::freeName(c.folder, name);
            if (!askTaken(parent, name, free)) {
                typed = name;
                const auto *what = dlg.findChild<QComboBox *>(QStringLiteral("renameWhat"));
                which = what ? what->currentIndex() : 0;
                continue;
            }
            name = free;
        }
        // a torrent answers later (TransferService::downloadRenamed): a failure then gets its message
        auto conn = std::make_shared<QMetaObject::Connection>();
        QPointer<QWidget> p(parent);
        const QString id = t.id;
        const QString shown = c.current;
        *conn = QObject::connect(ts, &TransferService::downloadRenamed, ts, [conn, p, id, shown](const QString &rid, bool ok, const QString &text) {
            if (rid != id)
                return;
            QObject::disconnect(*conn);
            if (!ok)
                message(p, RenameDialog::tr("Rename"), text.isEmpty() ? RenameDialog::tr("\"%1\" could not be renamed. Nothing was changed.").arg(shown) : coreText(text));   // [lang-1] the core's text, translated where it is shown
        });
        QString err;
        if (!ts->renameDownload(t.id, name, c.inner, &err)) {
            QObject::disconnect(*conn);
            message(parent, RenameDialog::tr("Rename"), err.isEmpty() ? RenameDialog::tr("\"%1\" could not be renamed. Nothing was changed.").arg(c.current) : coreText(err));
            return false;
        }
        return true;
    }
}

QAction *addMenuEntry(QMenu *menu, QWidget *parent, Core *core, const QList<TransferInfo> &sel, const TransferInfo &clicked)
{
    QAction *a = menu->addAction(RenameDialog::tr("Rename..."));
    a->setObjectName(QStringLiteral("actRename"));
    a->setShortcut(QKeySequence(Qt::Key_F2));
    a->setShortcutVisibleInContextMenu(true);
    QString why;
    const bool can = core && core->transfers() && core->transfers()->canRenameDownload(clicked.id, &why);
    a->setEnabled(can);
    a->setToolTip(can ? RenameDialog::tr("Give it another name, also on the disk (F2); a torrent keeps its info-hash, nothing is downloaded or "
                           "checked again")
                      : RenameDialog::tr("Cannot be renamed now: %1").arg(coreText(why)));
    a->setStatusTip(a->toolTip());
    QPointer<QWidget> p(parent);
    QObject::connect(a, &QAction::triggered, parent, [p, core, clicked] {
        if (p)
            renameDownload(p, core, core->transfers()->transfer(clicked.id));
    });
    selmenu::oneRow(a, int(sel.size()));
    return a;
}

void addToFilesDialog(QDialog *dlg, Core *core, const QString &id)
{
    auto *tree = dlg ? dlg->findChild<QTreeWidget *>(QStringLiteral("bundleTree")) : nullptr;
    if (!tree || !core || !core->transfers())
        return;
    TransferService *ts = core->transfers();
    auto *b = new PushButton(RenameDialog::tr("Rename..."), dlg);
    b->setObjectName(QStringLiteral("bundleRename"));
    b->setToolTip(RenameDialog::tr("Give the selected file, or a folder it is in, another name (also on the disk); the torrent stays the same"));
    // beside Select None (its row moved with the window's size: [ask-files])
    const QWidget *none = dlg->findChild<QWidget *>(QStringLiteral("bundleSelectNone"));
    b->setGeometry(none ? QRect(none->geometry().right() + 1 + S(5), none->y(), none->width(), none->height()) : SR(172, 294, 75, 23));
    b->show();
    auto enable = [tree, b, ts, id] {
        QString why;
        const bool can = tree->currentItem() && ts->canRenameDownload(id, &why);
        b->setEnabled(can);
        b->setToolTip(can || !tree->currentItem()
                          ? RenameDialog::tr("Give the selected file, or a folder it is in, another name (also on the disk); the torrent stays the same")
                          : RenameDialog::tr("Cannot be renamed now: %1").arg(coreText(why)));
    };
    QObject::connect(tree, &QTreeWidget::currentItemChanged, b, enable);
    enable();
    QObject::connect(b, &QPushButton::clicked, dlg, [dlg, tree, core, id] {
        QTreeWidgetItem *it = tree->currentItem();
        while (it && it->childCount() > 0)   // [ask-files] a folder row: the window of its first file (it names the folders too)
            it = it->child(0);
        if (!it)
            return;
        const TransferInfo t = core->transfers()->transfer(id);
        const int index = it->data(0, Qt::UserRole).toInt();
        for (const BundleFile &f : t.files)
            if (f.index == index) {
                renameDownload(dlg, core, t, f.path);
                break;
            }
    });
    // the list follows the names
    auto refresh = [tree, ts, id, enable](const QString &rid) {
        if (rid != id)
            return;
        const TransferInfo t = ts->transfer(id);
        if (auto *files = qobject_cast<BundleFilesDialog *>(tree->window()))   // [ask-files] a tree of folders
            files->renameFiles(t.files);
        enable();
    };
    QObject::connect(ts, &TransferService::downloadRenamed, dlg, [refresh](const QString &rid, bool, const QString &) { refresh(rid); });
    QObject::connect(ts, &TransferService::transferChanged, dlg, [refresh](const TransferInfo &t) { refresh(t.id); });
}

// the script driver's verb (tests): rename <id|last> <new name> [| <file or folder inside a torrent>]
// through the core, without the dialog; the outcome of a torrent's rename shows in its row
namespace {
bool renameVerb(MainWindow *mw, const QString &verb, const QString &rest, const QStringList &args, QString *error)
{
    if (verb != QLatin1String("rename"))
        return false;
    TransferService *ts = mw && mw->core() ? mw->core()->transfers() : nullptr;
    QString id = args.value(0);
    if (ts && id == QLatin1String("last") && !ts->downloads().isEmpty())
        id = ts->downloads().last().id;
    const QString tail = rest.section(QLatin1Char(' '), 1);
    const QString name = tail.section(QStringLiteral(" | "), 0, 0).trimmed();
    const QString inner = tail.section(QStringLiteral(" | "), 1).trimmed();
    QString err;
    if (!ts || !ts->renameDownload(id, name, inner, &err)) {
        *error = QStringLiteral("rename refused: %1").arg(err);
        return true;   // handled (the error fails the script line)
    }
    return true;
}
[[maybe_unused]] const bool s_verb = (ScriptDriver::addCommandHandler(&renameVerb), true);
} // namespace

} // namespace rename

} // namespace mx::ui

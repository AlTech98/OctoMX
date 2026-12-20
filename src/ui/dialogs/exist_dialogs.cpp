// SPDX-License-Identifier: GPL-3.0-or-later
// [ask-612] see exist_dialogs.h
#include "ui/dialogs/exist_dialogs.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtGui/QFontMetrics>
#include <QtWidgets/QLabel>
#include <QtWidgets/QStyle>

#include "ui/kit/format.h"
#include "ui/kit/icons.h"
#include "ui/kit/launcher.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/kit/widgets.h"

namespace mx::ui {

namespace {

QString q(const QString &name)
{
    return QStringLiteral("\"%1\"").arg(name);
}

// a path as shown: on one line, whole when it fits the text column, else shortened in the middle (the file name stays).
// The labels draw plain text (WrapLabel): a name from a torrent is never markup or a mnemonic
QString native(const QString &p)
{
    return fmt::elideMiddle(oneLine(QDir::toNativeSeparators(p)), QFontMetrics(normalFont()), S(360));
}

// a name from outside (a torrent's, a file's) as shown in quotes: on one line, shortened in the middle when it would not
// fit the text column (a word longer than the column is never wrapped)
QString shownName(const QString &name)
{
    return fmt::elideMiddle(oneLine(name), QFontMetrics(normalFont()), S(340));
}

// the classic message box of the remove questions (remove_dialogs.cpp): icon, blocks of text, buttons right-aligned
WrapLabel *block(QDialog *dlg, const QString &text, bool bold, const char *name)
{
    if (text.isEmpty())
        return nullptr;
    auto *l = new WrapLabel(text, dlg);
    l->setObjectName(QString::fromLatin1(name));
    if (bold)
        l->setFont(boldFont());
    return l;
}

void layoutBox(QDialog *dlg, QLabel *icon, const QList<WrapLabel *> &labels, const QList<QPushButton *> &buttons)
{
    const QFontMetrics fm(dlg->font());
    QList<int> bw;
    int rowW = 0;
    for (QPushButton *b : buttons) {
        const int w = b->isHidden() ? 0 : qMax(S(75), fm.horizontalAdvance(b->text()) + S(20));
        bw << w;
        rowW += w;
        if (w > 0 && b != buttons.first())
            rowW += S(6);
    }
    const int width = qMax(S(440), rowW + S(24));
    const int textX = S(56);
    const int textW = width - textX - S(14);
    icon->setGeometry(S(12), S(14), S(32), S(32));
    int y = S(14);
    for (WrapLabel *l : labels) {
        if (!l)
            continue;
        const int h = qMax(l->linePitch(), l->heightForWidth(textW));   // WrapLabel: plain text it draws itself
        l->setGeometry(textX, y, textW, h);
        y += h + S(8);
    }
    y = qMax(y, S(56));
    int x = width - S(12) - rowW;
    for (int i = 0; i < buttons.size(); ++i) {
        if (bw[i] == 0)
            continue;
        buttons[i]->setGeometry(x, y, bw[i], S(23));
        x += bw[i] + S(6);
    }
    y += S(23) + S(12);
    dlg->setFixedSize(width, y);
}

QLabel *iconLabel(QDialog *dlg, bool warn)
{
    auto *icon = new QLabel(dlg);
    icon->setObjectName(QStringLiteral("boxIcon"));
    icon->setPixmap(dlg->style()->standardIcon(warn ? QStyle::SP_MessageBoxWarning : QStyle::SP_MessageBoxQuestion).pixmap(S(32), S(32)));
    return icon;
}

constexpr int kListed = 5;   // files named in a list, then "and 3 more"

} // namespace

// ================================================================================= A: files in its folder

ExistTexts existTexts(const TransferInfo &t)
{
    ExistTexts r;
    QStringList files;   // paths in the folder, '/' between their parts (as libtorrent gives them on Windows too)
    for (const QString &f : t.existFiles)
        files << QDir::fromNativeSeparators(f);
    const int n = int(files.size());
    const QString folder = native(t.existFolder);
    r.title = QObject::tr("File Already There");
    if (n <= 1) {
        const QString name = n == 1 ? QFileInfo(files.first()).fileName() : t.name;
        r.what = QObject::tr("A file named %1 is already in %2.").arg(q(shownName(name)), folder);
        r.size = t.existSameSize > 0 ? QObject::tr("It has the same size as the file of the download.")
                                     : QObject::tr("It does not have the same size as the file of the download.");
    } else {
        r.what = QObject::tr("%n files of %1 are already in %2:", nullptr, n).arg(q(shownName(t.name)), folder);
        QStringList lines;
        for (int i = 0; i < n && i < kListed; ++i)
            lines << native(files.at(i));
        if (n > kListed)
            lines << QObject::tr("and %n more", nullptr, n - kListed);
        r.list = lines.join(QLatin1Char('\n'));
        if (t.existSameSize == n)
            r.size = QObject::tr("All of them have the same size as the files of the download.");
        else if (t.existSameSize == 0)
            r.size = QObject::tr("None of them has the same size as the files of the download.");
        else
            r.size = QObject::tr("%n of them have the same size as the files of the download.", nullptr, t.existSameSize);
    }
    r.wait = QObject::tr("Nothing is downloaded and nothing in the folder is changed until you choose.");
    // an example of the new name (the engine takes the first free one when it is applied)
    const QString first = n >= 1 ? files.first() : t.name;
    const QString top = first.section(QLatin1Char('/'), 0, 0);
    QString example;
    if (n > 1 || first.contains(QLatin1Char('/'))) {
        example = top + QStringLiteral(" (2)");
    } else {
        const QFileInfo fi(first);
        const QString suffix = fi.suffix();
        example = suffix.isEmpty() ? first + QStringLiteral(" (2)") : fi.completeBaseName() + QStringLiteral(" (2).") + suffix;
    }
    r.newName = n > 1 || first.contains(QLatin1Char('/'))
                    ? QObject::tr("Save under a new name: the download goes into a new folder beside it, such as %1. Your files stay as they are.")
                          .arg(q(shownName(example)))
                    : QObject::tr("Save under a new name: the download is saved beside it under a new name, such as %1. Your file stays as it is.")
                          .arg(q(shownName(example)));
    r.useMine = n <= 1 ? QObject::tr("Use my file: it is checked against the download, its good parts are kept and the rest is "
                                     "downloaded into it. If it is not the same file, it is changed.")
                       : QObject::tr("Use my files: they are checked against the download, their good parts are kept and the rest is "
                                     "downloaded into them. Files that are not the same are changed.");
    r.newButton = QObject::tr("Save under a new name");
    r.mineButton = n <= 1 ? QObject::tr("Use my file") : QObject::tr("Use my files");
    return r;
}

ExistingFilesDialog::ExistingFilesDialog(const TransferInfo &t, QWidget *parent) : QDialog(parent), m_texts(existTexts(t))
{
    setObjectName(QStringLiteral("existingFilesDialog"));
    setProperty("transferId", t.id);
    setWindowTitle(literalTitle(m_texts.title));
    setWindowIcon(appIcon());
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    QLabel *icon = iconLabel(this, false);
    QList<WrapLabel *> labels;
    labels << block(this, m_texts.what, false, "existWhat") << block(this, m_texts.list, false, "existList")
           << block(this, m_texts.size, false, "existSize") << block(this, m_texts.wait, false, "existWait")
           << block(this, m_texts.newName, false, "existNewName") << block(this, m_texts.useMine, true, "existUseMine");
    labels.removeAll(nullptr);
    m_new = new PushButton(m_texts.newButton, this);
    m_new->setObjectName(QStringLiteral("existNewNameButton"));
    m_new->setToolTip(tr("The download is saved beside the file that is there; that file is not touched."));
    m_mine = new PushButton(m_texts.mineButton, this);
    m_mine->setObjectName(QStringLiteral("existUseMineButton"));
    m_mine->setToolTip(tr("The download checks the file that is there and writes what is missing or different into it."));
    m_cancel = new PushButton(tr("Cancel"), this);
    m_cancel->setObjectName(QStringLiteral("existCancelButton"));
    m_cancel->setToolTip(tr("The download is removed from the list. Nothing in the folder is changed."));
    for (QPushButton *p : {m_new, m_mine, m_cancel})
        p->setAutoDefault(false);
    m_new->setDefault(true);
    m_new->setAutoDefault(true);
    connect(m_new, &QPushButton::clicked, this, [this] {
        m_answer = int(IfExists::NewName);
        accept();
    });
    connect(m_mine, &QPushButton::clicked, this, [this] {
        m_answer = int(IfExists::UseMine);
        accept();
    });
    connect(m_cancel, &QPushButton::clicked, this, [this] {
        m_answer = int(IfExists::Cancel);
        reject();
    });
    layoutBox(this, icon, labels, {m_new, m_mine, m_cancel});
    m_new->setFocus();
}

// ================================================================================= B: here already

std::function<int(AlreadyHereDialog *)> AlreadyHereDialog::s_execHook;
std::function<void(const QString &)> AlreadyHereDialog::s_openHook;

HereTexts hereTexts(const QList<HereFile> &files)
{
    HereTexts r;
    const int n = int(files.size());
    int torrents = 0;
    for (const HereFile &f : files)
        torrents += f.torrentRow ? 1 : 0;
    r.canAgain = torrents < n;
    r.title = QObject::tr("Already Here");
    r.question = n == 1 ? QObject::tr("You already have this file. Download it again?")
                        : QObject::tr("You already have these %n files. Download them again?", nullptr, n);
    QStringList lines;
    for (int i = 0; i < n && i < kListed; ++i)
        lines << QObject::tr("%1 in %2").arg(q(shownName(QFileInfo(files.at(i).path).fileName())), native(QFileInfo(files.at(i).path).absolutePath()));
    if (n > kListed)
        lines << QObject::tr("and %n more", nullptr, n - kListed);
    r.list = lines.join(QLatin1Char('\n'));
    if (torrents > 0)
        r.onlyOnce = n == 1 ? QObject::tr("It is a torrent in the download list: it is there once and is not downloaded again.")
                            : QObject::tr("%n of them are torrents in the download list: they are there once and are not downloaded again.",
                                          nullptr, torrents);
    r.againButton = QObject::tr("Download again");
    r.folderButton = QObject::tr("Open folder");
    return r;
}

AlreadyHereDialog::AlreadyHereDialog(const QList<HereFile> &files, QWidget *parent)
    : QDialog(parent), m_files(files), m_texts(hereTexts(files))
{
    setObjectName(QStringLiteral("alreadyHereDialog"));
    setWindowTitle(literalTitle(m_texts.title));
    setWindowIcon(appIcon());
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    QLabel *icon = iconLabel(this, false);
    QList<WrapLabel *> labels;
    labels << block(this, m_texts.question, false, "hereQuestion") << block(this, m_texts.list, false, "hereList")
           << block(this, m_texts.onlyOnce, false, "hereOnlyOnce");
    labels.removeAll(nullptr);
    m_again = new PushButton(m_texts.againButton, this);
    m_again->setObjectName(QStringLiteral("hereAgain"));
    m_again->setToolTip(tr("Download it once more; it is saved beside the file you have, which stays as it is."));
    m_again->setVisible(m_texts.canAgain);
    m_folder = new PushButton(m_texts.folderButton, this);
    m_folder->setObjectName(QStringLiteral("hereFolder"));
    m_folder->setToolTip(tr("Show the file you have in its folder. This question stays open."));
    m_cancel = new PushButton(tr("Cancel"), this);
    m_cancel->setObjectName(QStringLiteral("hereCancel"));
    m_cancel->setToolTip(tr("Do not download it."));
    for (QPushButton *p : {m_again, m_folder, m_cancel})
        p->setAutoDefault(false);
    m_cancel->setDefault(true);
    m_cancel->setAutoDefault(true);
    connect(m_again, &QPushButton::clicked, this, [this] {
        m_choice = Again;
        accept();
    });
    connect(m_folder, &QPushButton::clicked, this, [this] {
        if (m_files.isEmpty())
            return;
        const QString p = m_files.first().path;
        if (s_openHook)
            s_openHook(p);
        else
            launcher::showInFolder(p);
    });
    connect(m_cancel, &QPushButton::clicked, this, [this] {
        m_choice = Cancel;
        reject();
    });
    layoutBox(this, icon, labels, {m_again, m_folder, m_cancel});
    m_cancel->setFocus();
}

AlreadyHereDialog::Choice AlreadyHereDialog::ask()
{
    if (s_execHook) {
        m_choice = Choice(s_execHook(this));
        return m_choice;
    }
    if (exec() != QDialog::Accepted)
        m_choice = Cancel;
    return m_choice;
}

// ================================================================================= Clear Complete

std::function<int(ClearCompleteDialog *)> ClearCompleteDialog::s_execHook;

ClearTexts clearTexts(int finished, int torrents, int stopped)
{
    ClearTexts r;
    r.title = QObject::tr("Clear Complete");
    r.question = finished == 1 ? QObject::tr("Remove the finished download from the list?")
                               : QObject::tr("Remove the %n finished downloads from the list?", nullptr, finished);
    r.keep = finished == 1 ? QObject::tr("Its files stay on the disk: nothing is deleted.")
                           : QObject::tr("Their files stay on the disk: nothing is deleted.");
    // one has its own text: the counted texts serve 2 or more (tools/lang/never_zero.txt)
    if (torrents > 0 && finished == 1)
        r.torrents = QObject::tr("It is a torrent: it goes on seeding while its files are shared, and it is in the list again "
                                 "when you add it again.");
    else if (torrents == 1)
        r.torrents = QObject::tr("One of them is a torrent: it goes on seeding while its files are shared, and it is in the "
                                 "list again when you add it again.");
    else if (torrents > 1)
        r.torrents = QObject::tr("%n of them are torrents: each goes on seeding while its files are shared, and is in the "
                                 "list again when you add it again.", nullptr, torrents);
    // [mine-612] a torrent that does not seed now does not seed without its row either (bt_norow.cpp: the seed limit,
    // the user's pause and the setting hold it as before)
    if (stopped > 0 && finished == 1)
        r.stopped = QObject::tr("It is a torrent that has stopped seeding (seed limit, paused or seeding off): it stays "
                                "stopped, and it is in the list again when you add it again.");
    else if (stopped == 1)
        r.stopped = QObject::tr("One of them is a torrent that has stopped seeding (seed limit, paused or seeding off): it "
                                "stays stopped, and it is in the list again when you add it again.");
    else if (stopped > 1)
        r.stopped = QObject::tr("%n of them are torrents that have stopped seeding (seed limit, paused or seeding off): they "
                                "stay stopped, and each is in the list again when you add it again.", nullptr, stopped);
    r.clearButton = QObject::tr("Clear");
    return r;
}

ClearCompleteDialog::ClearCompleteDialog(int finished, int torrents, int stopped, QWidget *parent)
    : QDialog(parent), m_texts(clearTexts(finished, torrents, stopped))
{
    setObjectName(QStringLiteral("clearCompleteDialog"));
    setWindowTitle(literalTitle(m_texts.title));
    setWindowIcon(appIcon());
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    QLabel *icon = iconLabel(this, false);
    QList<WrapLabel *> labels;
    labels << block(this, m_texts.question, false, "clearQuestion") << block(this, m_texts.keep, false, "clearKeep")
           << block(this, m_texts.torrents, false, "clearTorrents") << block(this, m_texts.stopped, false, "clearStopped");
    labels.removeAll(nullptr);
    m_clear = new PushButton(m_texts.clearButton, this);
    m_clear->setObjectName(QStringLiteral("clearCompleteYes"));
    m_clear->setToolTip(tr("Remove the finished downloads from the list; their files stay on the disk."));
    m_cancel = new PushButton(tr("Cancel"), this);
    m_cancel->setObjectName(QStringLiteral("clearCompleteCancel"));
    m_cancel->setToolTip(tr("Leave the list as it is."));
    for (QPushButton *p : {m_clear, m_cancel})
        p->setAutoDefault(false);
    m_cancel->setDefault(true);
    m_cancel->setAutoDefault(true);
    connect(m_clear, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_cancel, &QPushButton::clicked, this, &QDialog::reject);
    layoutBox(this, icon, labels, {m_clear, m_cancel});
    m_cancel->setFocus();
}

bool ClearCompleteDialog::ask()
{
    if (s_execHook)
        return s_execHook(this) == QDialog::Accepted;
    return exec() == QDialog::Accepted;
}

} // namespace mx::ui

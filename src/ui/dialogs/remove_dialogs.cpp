// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/core_text.h"
#include "ui/dialogs/remove_dialogs.h"

#include <QtCore/QDir>
#include <QtCore/QEventLoop>
#include <QtCore/QTimer>
#include <QtCore/QFileInfo>
#include <QtGui/QFontMetrics>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QLabel>
#include <QtWidgets/QStyle>

#include "ui/kit/format.h"
#include "ui/kit/icons.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/kit/widgets.h"

namespace mx::ui {

namespace {
QString q(const QString &name)
{
    return QStringLiteral("\"%1\"").arg(name);
}

// a path as shown: whole when it fits the text column, else shortened in the middle (the file name stays)
QString native(const QString &p, bool bold = false)
{
    return fmt::elideMiddle(QDir::toNativeSeparators(p), QFontMetrics(bold ? boldFont() : normalFont()), S(340));
}

// [del-611] the files a delete would remove, as the user knows them (libtorrent's own .parts file not counted)
int fileCount(const DownloadDiskInfo &d)
{
    int n = 0;
    for (const QString &p : d.paths) {
        const QString name = QFileInfo(p).fileName();
        if (!(name.startsWith(QLatin1Char('.')) && name.endsWith(QLatin1String(".parts"))))
            ++n;
    }
    return qMax(n, d.paths.isEmpty() ? 0 : 1);
}

// one line of the multi-selection list
QString itemLine(const RemoveItem &it)
{
    const DownloadDiskInfo &d = it.disk;
    QString state;
    if (d.paths.isEmpty() && !d.kept.isEmpty())   // [own-612] on the disk, but nothing of it to delete
        state = QObject::tr("its files stay, nothing to delete");
    else if (d.paths.isEmpty())
        state = QObject::tr("nothing on the disk yet");
    else if (d.finished)
        state = QObject::tr("finished, %1").arg(fmt::size(d.bytes));
    else   // [del-611] what it takes on the disk, not a part of the whole download
        state = QObject::tr("partial, %1").arg(fmt::size(d.bytes));
    return QStringLiteral("%1   (%2)").arg(it.t.name, state);
}

// one block of text of a classic message box (none for an empty text)
struct BoxBuilder {
    QDialog *dlg;
    WrapLabel *add(const QString &text, bool bold, const char *name)
    {
        if (text.isEmpty())
            return nullptr;
        auto *l = new WrapLabel(text, dlg);
        l->setObjectName(QString::fromLatin1(name));
        if (bold)
            l->setFont(boldFont());
        return l;
    }
};

void layoutBox(QDialog *dlg, QLabel *icon, const QList<WrapLabel *> &labels, QCheckBox *box, const QList<QPushButton *> &buttons)
{
    // button widths from their texts; the dialog is as wide as the row needs (at least 420 design px)
    const QFontMetrics fm(dlg->font());
    QList<int> bw;
    int rowW = 0;
    for (QPushButton *b : buttons) {
        const int w = qMax(S(75), fm.horizontalAdvance(b->text()) + S(20));
        bw << w;
        rowW += w;
    }
    rowW += S(6) * int(qMax<qsizetype>(0, buttons.size() - 1));
    const int width = qMax(S(420), rowW + S(24));
    const int textX = S(56);
    const int textW = width - textX - S(14);
    icon->setGeometry(S(12), S(14), S(32), S(32));
    int y = S(14);
    for (WrapLabel *l : labels) {
        if (!l)
            continue;
        const int h = qMax(l->linePitch(), l->heightForWidth(textW));
        l->setGeometry(textX, y, textW, h);
        y += h + S(8);
    }
    y = qMax(y, S(56));
    if (box) {
        box->setGeometry(textX, y, textW, S(16));
        y += S(16) + S(10);
    }
    int x = width - S(12) - rowW;
    for (int i = 0; i < buttons.size(); ++i) {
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
} // namespace

// ================================================================================= downloads

RemoveTexts removeTexts(const QList<RemoveItem> &items, bool counting)
{
    RemoveTexts r;
    const int n = int(items.size());
    if (counting && n > 0) {   // [del-611] the look at the disk has not ended yet: names only, nothing to delete yet
        r.title = n == 1 ? QObject::tr("Remove Download") : QObject::tr("Remove Downloads");
        r.question = n == 1 ? QObject::tr("Remove %1 from the download list?").arg(q(items.first().t.name))
                            : QObject::tr("Remove these %n downloads from the download list?", nullptr, n);
        r.keepButton = n == 1 ? QObject::tr("Remove from the list, keep the file") : QObject::tr("Remove from the list, keep the files");
        r.deleteButton = n == 1 ? QObject::tr("Remove from the list and delete the file") : QObject::tr("Remove from the list and delete the files");
        if (n > 1) {
            QStringList lines;
            for (int i = 0; i < n && i < 6; ++i)
                lines << items.at(i).t.name;
            if (n > 6)
                lines << QObject::tr("and %n more", nullptr, int(n - 6));
            r.list = lines.join(QLatin1Char('\n'));
        }
        r.details = QObject::tr("Counting the files and their size...");
        r.canDelete = false;
        r.forGood = true;
        return r;
    }
    int finished = 0, partial = 0, files = 0, finishedTorrents = 0;
    qint64 bytes = 0;
    bool inPlace = false;
    QStringList keptFiles;
    QString keptWhy;
    for (const RemoveItem &it : items) {
        const DownloadDiskInfo &d = it.disk;
        if (!d.paths.isEmpty())
            ++(d.finished ? finished : partial);
        if (d.finished && d.torrent && !d.paths.isEmpty())
            ++finishedTorrents;   // [seed-611] its torrent goes on without the row (Engine::removeNow, keepWithoutRow)
        bytes += d.bytes;
        files += fileCount(d);
        if (!d.inPlaceFile.isEmpty())
            inPlace = true;
        for (const QString &k : d.kept)
            keptFiles << QFileInfo(k).fileName();
        if (!d.keptWhy.isEmpty())
            keptWhy = coreText(d.keptWhy);
    }
    r.bytes = bytes;
    r.canDelete = finished + partial > 0;
    r.forGood = r.canDelete;   // [del-611] every delete is for good
    if (n == 1) {
        const RemoveItem &it = items.first();
        const DownloadDiskInfo &d = it.disk;
        r.title = QObject::tr("Remove Download");
        r.question = QObject::tr("Remove %1 from the download list?").arg(q(it.t.name));
        r.keepButton = QObject::tr("Remove from the list, keep the file");
        r.deleteButton = QObject::tr("Remove from the list and delete the file");
        if (d.paths.isEmpty() && !d.kept.isEmpty()) {   // [own-612] never "nothing on the disk" when something is
            r.details = QObject::tr("The files of this download that are on the disk stay in any case, so there is nothing to delete.");
        } else if (d.paths.isEmpty()) {
            r.details = QObject::tr("Nothing of this download is on the disk yet, so there is no file to keep or delete.");
        } else if (d.finished) {
            // [del-611] the number of files and what they take on the disk; deleted permanently
            r.details = QObject::tr("The download is finished: %n file(s) taking %1 on the disk, in %2.", nullptr, fileCount(d))
                            .arg(fmt::size(d.bytes), native(d.folder));
            r.keepLine = QObject::tr("Keep the file: only the row goes, the file stays where it is.");
            if (d.torrent)   // [seed-611] the user asked "it's seeding how?": the torrent goes on without its row
                r.keepLine += QLatin1Char(' ') + QObject::tr("It keeps seeding while its files are shared.");
            r.deleteLine = QObject::tr("Delete the file: its %n file(s) (%1) are deleted permanently and cannot be brought back.", nullptr,
                                       fileCount(d))
                               .arg(fmt::size(d.bytes));
        } else {
            r.details = QObject::tr("The download is not finished: %n file(s) taking %1 on the disk, in %2.", nullptr, fileCount(d))
                            .arg(fmt::size(d.bytes), native(d.folder));
            r.keepLine = QObject::tr("Keep the file: the partial file stays on the disk. Load Incomplete, or downloading the same "
                                     "file again, continues it.");
            r.deleteLine = QObject::tr("Delete the file: its %n partial file(s) (%1) are deleted permanently and cannot be brought "
                                       "back, and OctoMX forgets the download.", nullptr, fileCount(d))
                               .arg(fmt::size(d.bytes));
        }
        if (!d.inPlaceFile.isEmpty())
            r.warning = QObject::tr("This download was resumed from a file you chose and writes into it: deleting deletes "
                                    "\"%1\" (in %2).")
                            .arg(QFileInfo(d.inPlaceFile).fileName(), native(QFileInfo(d.inPlaceFile).absolutePath(), true));
    } else {
        r.title = QObject::tr("Remove Downloads");
        r.question = QObject::tr("Remove these %n downloads from the download list?", nullptr, int(n));
        r.keepButton = QObject::tr("Remove from the list, keep the files");
        r.deleteButton = QObject::tr("Remove from the list and delete the files");
        QStringList lines;
        for (int i = 0; i < n && i < 6; ++i)
            lines << itemLine(items.at(i));
        if (n > 6)
            lines << QObject::tr("and %n more", nullptr, int(n - 6));
        r.list = lines.join(QLatin1Char('\n'));
        QStringList parts;
        if (finished)
            parts << (QObject::tr("%n finished file(s)", nullptr, finished));
        if (partial)
            parts << (QObject::tr("the partial data of %n download(s)", nullptr, partial));
        if (!r.canDelete && !keptFiles.isEmpty())   // [own-612] as for one download
            r.details = QObject::tr("The files of these downloads that are on the disk stay in any case, so there is nothing to delete.");
        else if (!r.canDelete)
            r.details = QObject::tr("Nothing of these downloads is on the disk yet, so there are no files to keep or delete.");
        else
            r.details = QObject::tr("On the disk: %1 in %2.").arg(fmt::size(bytes), parts.join(QObject::tr(" and ")));
        if (r.canDelete) {
            r.keepLine = QObject::tr("Keep the files: only the rows go. Finished files stay where they are; partial downloads can "
                                     "be continued later with Load Incomplete or by downloading them again.");
            if (finishedTorrents > 0)   // [seed-611] as for one download
                r.keepLine += QLatin1Char(' ') + QObject::tr("Finished torrents keep seeding while their files are shared.");
            r.deleteLine = QObject::tr("Delete the files: %n file(s) taking %1 are deleted permanently and cannot be brought back.",
                                       nullptr, files)
                               .arg(fmt::size(bytes));   // [del-611]
        }
        if (inPlace)
            r.warning = QObject::tr("One of them was resumed from a file you chose and writes into it: deleting deletes that file too.");
    }
    if (!keptFiles.isEmpty()) {
        QStringList shown = keptFiles.mid(0, 3);
        if (keptFiles.size() > 3)
            shown << QObject::tr("and %n more", nullptr, int(keptFiles.size() - 3));
        r.keptNote = QObject::tr("Kept in any case, because %1: %2.").arg(keptWhy.isEmpty() ? QObject::tr("this download did not create it") : keptWhy,
                                                                         shown.join(QStringLiteral(", ")));
    }
    return r;
}

std::function<int(RemoveDownloadDialog *)> RemoveDownloadDialog::s_execHook;

RemoveDownloadDialog::RemoveDownloadDialog(const QList<RemoveItem> &items, QWidget *parent, bool counting)
    : QDialog(parent), m_texts(removeTexts(items, counting)), m_counting(counting), m_count(int(items.size()))
{
    setObjectName(QStringLiteral("removeDownloadDialog"));
    setWindowIcon(appIcon());
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    m_dont = new QCheckBox(tr("Do not ask again"), this);
    m_dont->setObjectName(QStringLiteral("removeDontAsk"));
    m_dont->setToolTip(tr("Use the button you click now every time a download leaves the list, without this question. "
                          "Settings, File Transfers, \"Removing a download\" changes it back. Where files would be deleted, "
                          "you are still asked."));
    m_keep = new PushButton(m_texts.keepButton, this);
    m_keep->setObjectName(QStringLiteral("removeKeep"));
    m_keep->setToolTip(items.size() == 1 ? tr("The row leaves the Transfers list; the file, finished or partial, stays on the disk.")
                                         : tr("The rows leave the Transfers list; the files, finished or partial, stay on the disk."));
    m_delete = new PushButton(m_texts.deleteButton, this);
    m_delete->setObjectName(QStringLiteral("removeDelete"));
    m_delete->setToolTip(tr("The rows leave the list and their files are deleted permanently: they cannot be brought back."));   // [del-611]
    m_cancel = new PushButton(tr("Cancel"), this);
    m_cancel->setObjectName(QStringLiteral("removeCancel"));
    m_cancel->setToolTip(tr("Leave everything as it is: the downloads stay in the list, nothing is deleted."));
    // the question can delete files: Enter and Esc both mean Cancel
    for (QPushButton *p : {m_keep, m_delete, m_cancel})
        p->setAutoDefault(false);
    m_cancel->setDefault(true);
    m_cancel->setAutoDefault(true);
    connect(m_keep, &QPushButton::clicked, this, [this] {
        m_choice = Keep;
        accept();
    });
    connect(m_delete, &QPushButton::clicked, this, [this] {
        if (m_counting || !m_texts.canDelete)
            return;   // [del-611] never before the question says what goes
        m_choice = Delete;
        accept();
    });
    connect(m_cancel, &QPushButton::clicked, this, [this] {
        m_choice = Cancel;
        reject();
    });
    build();
    m_cancel->setFocus();
}

// [del-611] the texts as they are now: at first while counting, again when setItems() brings what is on the disk
void RemoveDownloadDialog::build()
{
    setWindowTitle(m_texts.title);
    const bool warn = m_texts.forGood || !m_texts.warning.isEmpty();
    delete m_icon;
    m_icon = iconLabel(this, warn);
    qDeleteAll(m_labels);
    m_labels.clear();
    BoxBuilder b{this};
    m_labels << b.add(m_texts.question, false, "removeQuestion") << b.add(m_texts.list, false, "removeList")
             << b.add(m_texts.details, false, "removeDetails") << b.add(m_texts.keepLine, false, "removeKeepLine")
             << b.add(m_texts.deleteLine, true, "removeDeleteLine") << b.add(m_texts.warning, true, "removeWarning")
             << b.add(m_texts.keptNote, false, "removeKeptNote");
    m_labels.removeAll(nullptr);
    m_keep->setText(m_texts.keepButton);
    m_delete->setText(m_texts.deleteButton);
    m_delete->setEnabled(!m_counting && m_texts.canDelete);
    layoutBox(this, m_icon, m_labels, m_dont, {m_keep, m_delete, m_cancel});
    if (isVisible()) {
        m_icon->show();
        for (WrapLabel *l : std::as_const(m_labels))
            l->show();
    }
}

void RemoveDownloadDialog::setItems(const QList<RemoveItem> &items)
{
    m_counting = false;
    m_count = int(items.size());
    m_texts = removeTexts(items);
    build();
    emit filled();
}

bool RemoveDownloadDialog::dontAskAgain() const
{
    return m_dont->isChecked();
}

RemoveDownloadDialog::Choice RemoveDownloadDialog::ask()
{
    if (s_execHook) {
        if (m_counting) {   // [del-611] the hook reads the texts the user reads once the dialog is filled in
            QEventLoop loop;
            connect(this, &RemoveDownloadDialog::filled, &loop, &QEventLoop::quit);
            QTimer::singleShot(60000, &loop, &QEventLoop::quit);
            loop.exec();
        }
        m_choice = Choice(s_execHook(this));
        return m_choice;
    }
    if (exec() != QDialog::Accepted)
        m_choice = Cancel;
    return m_choice;
}

// ================================================================================= shared files

std::function<int(DeleteFilesDialog *)> DeleteFilesDialog::s_execHook;

DeleteFilesDialog::DeleteFilesDialog(const DeleteTexts &t, QWidget *parent) : QDialog(parent), m_texts(t)
{
    setObjectName(QStringLiteral("deleteFilesDialog"));
    setWindowTitle(t.title);
    setWindowIcon(appIcon());
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    QLabel *icon = iconLabel(this, true);
    BoxBuilder b{this};
    QList<WrapLabel *> labels;
    labels << b.add(t.question, false, "deleteQuestion") << b.add(t.target, t.boldTarget, "deleteTarget")
           << b.add(t.details, false, "deleteDetails") << b.add(t.effect, false, "deleteEffect")
           << b.add(t.warning, true, "deleteWarning") << b.add(t.hint, false, "deleteHint");
    m_delete = new PushButton(t.button, this);
    m_delete->setObjectName(QStringLiteral("deleteConfirm"));
    m_delete->setToolTip(tr("Delete it from the disk for good and stop sharing it."));   // [del-611] always for good
    m_cancel = new PushButton(tr("Cancel"), this);
    m_cancel->setObjectName(QStringLiteral("deleteCancel"));
    m_cancel->setToolTip(tr("Delete nothing: the files stay on the disk and shared."));
    m_delete->setAutoDefault(false);
    m_cancel->setDefault(true);
    m_cancel->setAutoDefault(true);
    connect(m_delete, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_cancel, &QPushButton::clicked, this, &QDialog::reject);
    layoutBox(this, icon, labels, nullptr, {m_delete, m_cancel});
    m_cancel->setFocus();
}

bool DeleteFilesDialog::ask()
{
    if (s_execHook)
        return s_execHook(this) == QDialog::Accepted;
    return exec() == QDialog::Accepted;
}

} // namespace mx::ui

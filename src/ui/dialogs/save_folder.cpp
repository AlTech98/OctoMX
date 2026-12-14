// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/save_folder.h"

#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>
#include <QtCore/QTemporaryFile>
#include <QtCore/QTimer>
#include <QtCore/QUrlQuery>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>

#include <atomic>
#include <memory>
#include <thread>

#include "mx/services.h"
#include "ui/kit/format.h"
#include "ui/kit/free_space.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/scale.h"
#include "ui/kit/tips.h"

namespace mx::ui {

namespace {
const QString kRecent = QStringLiteral("ui/saveFolders");
constexpr int kMaxRecent = 8;
constexpr int kCheckTimeoutMs = 15000;

QString shortPath(const QString &folder, const QFont &font)
{
    return fmt::elideMiddle(QDir::toNativeSeparators(folder), QFontMetrics(font), S(360));
}
} // namespace

namespace savefolder {

std::function<QString(QWidget *)> s_chooseHook;
std::function<bool(int, const QString &)> s_boxHook;

QStringList recent(Settings *s)
{
    return s ? s->value(kRecent).toStringList() : QStringList();
}

void remember(Settings *s, const QString &folder)
{
    if (!s || folder.isEmpty())
        return;
    QStringList l = recent(s);
    l.removeAll(folder);
    l.prepend(folder);
    s->setValue(kRecent, QStringList(l.mid(0, kMaxRecent)));
}

QString choose(QWidget *parent, Settings *s)
{
    const QString dir = s_chooseHook ? s_chooseHook(parent)
                                     : QFileDialog::getExistingDirectory(parent, QObject::tr("Download To"), recent(s).value(0));
    return dir.isEmpty() ? dir : QDir::cleanPath(dir);
}

QMenu *addMenu(QMenu *menu, const QString &title, const QString &toolTip, QWidget *parent, Settings *s,
               std::function<void(const QString &)> chosen)
{
    QMenu *sub = menu->addMenu(title);
    sub->setObjectName(QStringLiteral("saveFolderMenu"));
    sub->setToolTipsVisible(true);
    sub->menuAction()->setToolTip(tips::wrapped(toolTip));
    sub->menuAction()->setStatusTip(toolTip);
    for (const QString &folder : recent(s)) {
        QAction *a = sub->addAction(literalMenuText(shortPath(folder, sub->font())), parent,
                                    [chosen, folder] { chosen(folder); });
        a->setToolTip(QObject::tr("Save it in %1").arg(QDir::toNativeSeparators(folder)));
    }
    if (!sub->isEmpty())
        sub->addSeparator();
    QAction *other = sub->addAction(QObject::tr("Choose Folder..."), parent, [chosen, s, parent] {
        const QString folder = choose(parent, s);
        if (!folder.isEmpty())
            chosen(folder);
    });
    other->setObjectName(QStringLiteral("actChooseFolder"));
    other->setToolTip(QObject::tr("Pick any folder; it is offered here the next time"));
    return sub;
}

qint64 sizeInLink(const QString &link)
{
    if (link.startsWith(QLatin1String("ed2k://|file|"), Qt::CaseInsensitive))
        return qMax<qint64>(0, link.section(QLatin1Char('|'), 3, 3).toLongLong());
    if (link.startsWith(QLatin1String("ed3k:file?"), Qt::CaseInsensitive))   // [ed3k-1]
        return qMax<qint64>(0, QUrlQuery(link.section(QLatin1Char('?'), 1)).queryItemValue(QStringLiteral("sz")).toLongLong());
    if (link.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive))
        return qMax<qint64>(0, QUrlQuery(link.section(QLatin1Char('?'), 1)).queryItemValue(QStringLiteral("xl")).toLongLong());
    return 0;
}

void startChecked(QWidget *parent, Settings *s, const QString &folder, qint64 bytes, std::function<void()> start)
{
    if (folder.isEmpty()) {
        start();
        return;
    }
    struct Result {
        std::atomic<bool> done{false};
        bool there = false, writable = false;
        qint64 free = -1;
    };
    auto result = std::make_shared<Result>();
    std::thread([result, folder] {
        result->there = QFileInfo(folder).isDir();
        if (result->there) {
            QTemporaryFile probe(folder + QStringLiteral("/.octomx-XXXXXX"));
            result->writable = probe.open() && probe.write("x") == 1 && probe.flush();
            result->free = freeBytesOf(folder);
        }
        result->done = true;
    }).detach();

    QElapsedTimer clock;
    clock.start();
    auto *timer = new QTimer(parent);   // gone with the window: nothing starts then
    timer->setInterval(10);
    QObject::connect(timer, &QTimer::timeout, parent, [=] {
        if (!result->done && clock.elapsed() < kCheckTimeoutMs)
            return;
        timer->stop();
        timer->deleteLater();
        const QString shown = QDir::toNativeSeparators(folder);
        QString problem;
        if (!result->done)
            problem = QObject::tr("The folder\n\n%1\n\ndoes not answer.").arg(shown);
        else if (!result->there)
            problem = QObject::tr("The folder\n\n%1\n\nis not there (any more).").arg(shown);
        else if (!result->writable && result->free != 0)
            problem = QObject::tr("OctoMX cannot write files in the folder\n\n%1").arg(shown);
        if (!problem.isEmpty()) {
            problem += QObject::tr("\n\nNothing was downloaded. Choose another folder.");
            if (s_boxHook)
                s_boxHook(0, problem);
            else
                QMessageBox::warning(parent, QObject::tr("OctoMX"), problem);
            return;
        }
        if (result->free >= 0 && (result->free < bytes || result->free == 0)) {
            const QString text = (bytes > 0 ? QObject::tr("The download needs %1, but the disk of\n\n%2\n\nhas only %3 free.\n\nDownload it all the same?")
                                                  .arg(fmt::size(bytes), shown, fmt::size(result->free))
                                            : QObject::tr("The disk of\n\n%1\n\nis full.\n\nDownload it all the same?").arg(shown));
            const QPointer<QWidget> guard(parent);
            const bool yes = s_boxHook ? s_boxHook(1, text)
                                       : QMessageBox::question(parent, QObject::tr("OctoMX"), text, QMessageBox::Yes | QMessageBox::No,
                                                               QMessageBox::No) == QMessageBox::Yes;
            if (!yes || !guard)
                return;
        }
        remember(s, folder);
        start();
    });
    timer->start();
}

} // namespace savefolder

// --------------------------------------------------------------------------------- SaveFolderBox

SaveFolderBox::SaveFolderBox(Settings *s, QWidget *parent) : QComboBox(parent), m_settings(s)
{
    setObjectName(QStringLiteral("saveFolderBox"));
    setToolTip(tr("Where the finished file is saved: the incoming folder of your settings, or another folder for this download only."));
    addItem(tr("Incoming folder"), QString());
    for (const QString &folder : savefolder::recent(s)) {
        addItem(shortPath(folder, font()), folder);
        setItemData(count() - 1, QDir::toNativeSeparators(folder), Qt::ToolTipRole);
    }
    addItem(tr("Choose another folder..."));
    connect(this, &QComboBox::activated, this, &SaveFolderBox::pick);
}

QString SaveFolderBox::folder() const
{
    return itemData(m_last).toString();
}

void SaveFolderBox::setFolder(const QString &folder)
{
    int i = folder.isEmpty() ? 0 : findData(folder);
    if (i < 0) {
        i = 1;
        insertItem(i, shortPath(folder, font()), folder);
        setItemData(i, QDir::toNativeSeparators(folder), Qt::ToolTipRole);
    }
    m_last = i;
    setCurrentIndex(i);
}

void SaveFolderBox::pick(int index)
{
    if (index < count() - 1) {
        m_last = index;
        return;
    }
    const QString folder = savefolder::choose(this, m_settings);
    setFolder(folder.isEmpty() ? this->folder() : folder);
}

} // namespace mx::ui

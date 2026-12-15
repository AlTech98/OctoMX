// SPDX-License-Identifier: GPL-3.0-or-later
// [parent-files] see torrent_files_window.h
#include "ui/dialogs/torrent_files_window.h"

#include <QtCore/QFileInfo>
#include <QtCore/QTimer>
#include <QtWidgets/QLabel>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QTreeWidget>
#include <QtWidgets/QTreeWidgetItemIterator>
#include <QtWidgets/QVBoxLayout>

#include "mx/services.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/kit/core_text.h"
#include "ui/kit/scale.h"
#include "ui/kit/widgets.h"

namespace mx::ui {

namespace {
QByteArray base32Decode(const QString &in)
{
    static const QByteArray alphabet("ABCDEFGHIJKLMNOPQRSTUVWXYZ234567");
    QByteArray out;
    quint64 buffer = 0;
    int bits = 0;
    for (QChar c : in.toUpper()) {
        const int v = alphabet.indexOf(char(c.toLatin1()));
        if (v < 0) return {};
        buffer = (buffer << 5) | quint64(v);
        bits += 5;
        if (bits >= 8) {
            bits -= 8;
            out.append(char((buffer >> bits) & 0xff));
        }
    }
    return out;
}

bool isHex(const QString &s)
{
    for (QChar c : s)
        if (!c.isDigit() && !(c.toLower() >= QLatin1Char('a') && c.toLower() <= QLatin1Char('f'))) return false;
    return !s.isEmpty();
}
} // namespace

bool torrentIdsOfLink(const QString &link, QByteArray *btih, QByteArray *btmh)
{
    if (!link.startsWith(QLatin1String("magnet:?"), Qt::CaseInsensitive)) return false;
    bool any = false;
    for (const QString &part : link.mid(8).split(QLatin1Char('&'), Qt::SkipEmptyParts)) {
        const int eq = part.indexOf(QLatin1Char('='));
        if (eq < 0) continue;
        const QString key = part.left(eq).toLower();
        if (key != QLatin1String("xt") && !key.startsWith(QLatin1String("xt."))) continue;
        const QString v = part.mid(eq + 1);
        if (v.startsWith(QLatin1String("urn:btih:"), Qt::CaseInsensitive)) {
            const QString h = v.mid(9);
            const QByteArray b = (h.size() == 40 && isHex(h)) ? QByteArray::fromHex(h.toLatin1()) : h.size() == 32 ? base32Decode(h) : QByteArray();
            if (b.size() == 20) {
                if (btih) *btih = b;
                any = true;
            }
        } else if (v.startsWith(QLatin1String("urn:btmh:1220"), Qt::CaseInsensitive)) {
            const QString h = v.mid(13);
            if (h.size() == 64 && isHex(h)) {
                if (btmh) *btmh = QByteArray::fromHex(h.toLatin1());
                any = true;
            }
        }
    }
    return any;
}

TorrentFilesWindow::TorrentFilesWindow(BundleFilesDialog *dlg, SearchService *search, const TorrentFilesAsk &ask,
                                       const TorrentPick &pick)
    : QObject(dlg)
    , m_dlg(dlg)
    , m_search(search)
    , m_ask(ask)
    , m_pick(pick)
    , m_name(ask.name)
{
    setObjectName(QStringLiteral("torrentFilesWindow"));
    // the place of the list while it is fetched or failed: what happens, what is asked, Try Again
    // the window's own parts are reached by their names (the class is shared with [ask-files]): the place of the
    // filter, the list and the totals
    QRect area;
    for (const char *part : {"bundleFilter", "bundleTree", "bundleTotal"})
        if (auto *w = dlg->findChild<QWidget *>(QLatin1String(part))) area = area.isNull() ? w->geometry() : area.united(w->geometry());
    m_page = new QWidget(dlg);
    m_page->setObjectName(QStringLiteral("torrentFilesFetching"));
    m_page->setGeometry(area);
    m_page->setAutoFillBackground(true);
    m_page->setBackgroundRole(QPalette::Base);
    auto *lay = new QVBoxLayout(m_page);
    lay->setContentsMargins(S(10), S(10), S(10), S(10));
    lay->setSpacing(S(8));
    m_status = new QLabel(m_page);
    m_status->setObjectName(QStringLiteral("torrentFilesStatus"));
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    m_lines = new QLabel(m_page);
    m_lines->setObjectName(QStringLiteral("torrentFilesAsked"));
    m_lines->setTextFormat(Qt::PlainText);
    m_lines->setWordWrap(true);
    m_lines->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    m_retry = new PushButton(tr("Try Again"), m_page);
    m_retry->setObjectName(QStringLiteral("torrentFilesRetry"));
    m_retry->setToolTip(tr("Ask the networks for the file list of this torrent once more."));
    m_retry->setFixedSize(SS(75, 23));
    connect(m_retry, &QPushButton::clicked, this, &TorrentFilesWindow::retry);
    lay->addWidget(m_status);
    lay->addWidget(m_lines, 1);
    lay->addWidget(m_retry, 0, Qt::AlignLeft);
    m_page->hide();
    m_clock = new QTimer(this);
    m_clock->setInterval(1000);
    connect(m_clock, &QTimer::timeout, this, [this] {
        ++m_seconds;
        if (m_state == Fetching) m_status->setText(tr("Fetching the file list... (%1 s)").arg(m_seconds));
    });
    if (m_search) {
        connect(m_search, &SearchService::torrentFilesProgress, this, [this](quint32 t, const QStringList &asked) {
            if (t != m_ticket || m_state != Fetching) return;
            m_asked = asked;
            showFetching();
        });
        connect(m_search, &SearchService::torrentFilesReady, this, [this](quint32 t, const QString &name, const QList<BundleFile> &files) {
            if (t != m_ticket || m_state != Fetching) return;
            m_ticket = 0;
            fill(name.isEmpty() ? m_ask.name : name, files);   // the torrent's own name, when the answer has it
        });
        connect(m_search, &SearchService::torrentFilesFailed, this, [this](quint32 t, const QString &reason) {
            if (t != m_ticket || m_state != Fetching) return;
            m_ticket = 0;
            showFailed(reason);
        });
    }
}

TorrentFilesWindow::~TorrentFilesWindow()
{
    if (m_ticket && m_search) m_search->cancelTorrentFiles(m_ticket);   // Cancel, or the window closed
}

void TorrentFilesWindow::start(const QList<BundleFile> &known)
{
    QList<BundleFile> files = wholeFileList(known) ? known : QList<BundleFile>();   // some of its files are no list to choose from
    if (files.isEmpty() && m_search && !m_ask.id().isEmpty()) files = m_search->knownTorrentFiles(m_ask.id());
    if (!files.isEmpty()) {
        fill(m_name, files);
        return;
    }
    fetch();
}

void TorrentFilesWindow::retry()
{
    if (m_state == Fetching) return;
    fetch();
}

void TorrentFilesWindow::fetch()
{
    m_state = Fetching;
    m_failure.clear();
    m_asked.clear();
    m_seconds = 0;
    m_ticket = m_search ? m_search->fetchTorrentFiles(m_ask) : 0;
    if (!m_ticket) {
        showFailed(tr("This program cannot fetch the file list of a torrent."));
        return;
    }
    m_clock->start();
    showFetching();
}

void TorrentFilesWindow::setPageVisible(bool on)
{
    m_page->setVisible(on);
    if (on) m_page->raise();
    for (const char *name : {"bundleSelectAll", "bundleSelectNone", "bundleFilter"})
        if (auto *b = m_dlg->findChild<QWidget *>(QLatin1String(name))) b->setEnabled(!on);
    // while it fetches the list is empty: OK stays off (an empty choice must never read as "every file")
    if (auto *ok = m_dlg->findChild<QPushButton *>(QStringLiteral("bundleOk"))) ok->setEnabled(!on && hasTicked());
}

void TorrentFilesWindow::showFetching()
{
    setIntro(tr("Fetching the file list of the torrent \"%1\"...").arg(m_name));
    m_status->setText(m_seconds > 0 ? tr("Fetching the file list... (%1 s)").arg(m_seconds) : tr("Fetching the file list..."));
    QStringList lines;
    for (const QString &l : std::as_const(m_asked)) lines << QStringLiteral("  ") + coreText(l);
    m_lines->setText(lines.isEmpty() ? QString() : tr("Asked now:") + QLatin1Char('\n') + lines.join(QLatin1Char('\n')));
    m_retry->hide();
    setPageVisible(true);
}

void TorrentFilesWindow::showFailed(const QString &reason)
{
    m_state = Failed;
    m_failure = reason;
    m_clock->stop();
    setIntro(tr("The file list of the torrent \"%1\" is not known.").arg(m_name));
    m_status->setText(tr("The file list could not be fetched."));
    m_lines->setText(coreText(reason));
    m_retry->show();
    setPageVisible(true);
}

void TorrentFilesWindow::fill(const QString &name, const QList<BundleFile> &files)
{
    m_state = Filled;
    m_clock->stop();
    m_name = name;
    m_files = files;
    QList<int> selected;
    m_note.clear();
    if (!m_pick.all) {
        int found = -1;
        for (const BundleFile &f : files)
            if (m_pick.index >= 0 && f.index == m_pick.index) found = f.index;
        if (found < 0 && m_pick.size >= 0) {   // by size and name: the same name first, else the one file of that size
            QList<int> bySize;
            for (const BundleFile &f : files) {
                if (f.size != m_pick.size) continue;
                bySize << f.index;
                if (QFileInfo(f.path).fileName().compare(m_pick.name, Qt::CaseInsensitive) == 0) found = f.index;
            }
            if (found < 0 && bySize.size() == 1) found = bySize.first();
        }
        if (found < 0 && !m_pick.name.isEmpty()) {
            for (const BundleFile &f : files)
                if (QFileInfo(f.path).fileName().compare(m_pick.name, Qt::CaseInsensitive) == 0) found = f.index;
        }
        if (found >= 0) {
            selected << found;
        } else {
            selected << -1;   // nothing ticked
            m_note = tr("The file you chose is not in this list, so nothing is ticked.");
        }
    }
    m_dlg->setFiles(files, selected);
    if (!m_note.isEmpty() || m_name != m_ask.name)   // the window's own line names the name it was opened with
        setIntro(m_note.isEmpty() ? tr("The torrent \"%1\" holds %2. Check the files you want to download:")
                                        .arg(m_name, tr("%n file(s)", nullptr, int(files.size())))
                                  : tr("The torrent \"%1\" holds %2. %3").arg(m_name, tr("%n file(s)", nullptr, int(files.size())), m_note));
    setPageVisible(false);
}

void TorrentFilesWindow::setIntro(const QString &text)
{
    if (auto *l = m_dlg->findChild<QLabel *>(QStringLiteral("bundleIntro"))) {
        l->setTextFormat(Qt::PlainText);   // the name comes from outside
        l->setText(text);
    }
}

bool TorrentFilesWindow::hasTicked() const
{
    return anyTicked(m_dlg);
}

bool TorrentFilesWindow::anyTicked(const BundleFilesDialog *dlg)
{
    auto *tree = dlg->findChild<QTreeWidget *>(QStringLiteral("bundleTree"));
    if (!tree) return false;
    for (QTreeWidgetItemIterator it(tree); *it; ++it)
        if ((*it)->checkState(0) == Qt::Checked && (*it)->data(0, Qt::UserRole).toInt() >= 0) return true;
    return false;
}

bool openTorrentFilesWindow(QWidget *parent, SearchService *search, const TorrentFilesAsk &ask, const QList<BundleFile> &known,
                            const TorrentPick &pick, const TorrentFilesOk &onOk, const std::function<bool(BundleFilesDialog *)> &hook)
{
    BundleFilesDialog dlg(ask.name, {}, {}, parent);
    auto *w = new TorrentFilesWindow(&dlg, search, ask, pick);
    w->start(known);
    const bool ok = hook ? hook(&dlg) : dlg.exec() == QDialog::Accepted;
    // nothing ticked is no choice: the window's empty list means "every file", so it never reaches the download
    if (!ok || w->state() != TorrentFilesWindow::Filled || !TorrentFilesWindow::anyTicked(&dlg)) return false;
    if (onOk) onOk(w->name(), w->files(), dlg.selectedIndexes());
    return true;
}

} // namespace mx::ui

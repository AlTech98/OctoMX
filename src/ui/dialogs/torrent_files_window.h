// SPDX-License-Identifier: GPL-3.0-or-later
// [parent-files] "Files Of This Torrent..." / "Other Files Of This Torrent...": the window "Select Files To Download"
// (BundleFilesDialog) for the torrent a row comes from, opened at once. When the torrent's file list is not known
// yet, the place of the list says "Fetching the file list..." with what is asked now (SearchService::
// fetchTorrentFiles, core/torrent_file_lists.h) and the seconds it takes, Cancel stops the fetch; the list fills in when
// it arrives, with the file the user clicked ticked (by its index in the torrent, else by its size and name; not
// found: nothing ticked and the window says so). A failure says why in plain words, with Try Again.
//
// One function for every place that shows a torrent's files: openTorrentFilesWindow().
#pragma once

#include <QtCore/QObject>
#include <QtCore/QStringList>

#include <functional>

#include "mx/types.h"

class QLabel;
class QPushButton;
class QTimer;
class QWidget;

namespace mx {
class SearchService;
}

namespace mx::ui {

class BundleFilesDialog;

// the file of the row the user clicked, to be ticked in the list
struct TorrentPick {
    int index = -1;          // its index in the torrent (-1: not known)
    QString name;            // else found by its size and name
    qint64 size = -1;
    bool all = false;        // the row is the torrent itself: every file ticked
};

// the v1 (20 bytes) and v2 (32 bytes) info hashes a magnet link names (hex or base32); false when it names none
bool torrentIdsOfLink(const QString &link, QByteArray *btih, QByteArray *btmh);

// The window for the torrent `ask` names, opened at once (modal). `known`: its file list when the caller knows it
// (else the core is asked for what it knows, then the list is fetched). onOk(name, files, ticked; ticked empty = every
// file) runs when the user presses OK. hook (tests): answers the window instead of exec(), false = Cancel; it is called
// while the window may still fetch. Returns whether OK was pressed.
using TorrentFilesOk = std::function<void(const QString &name, const QList<BundleFile> &files, const QList<int> &ticked)>;
bool openTorrentFilesWindow(QWidget *parent, SearchService *search, const TorrentFilesAsk &ask, const QList<BundleFile> &known,
                            const TorrentPick &pick, const TorrentFilesOk &onOk,
                            const std::function<bool(BundleFilesDialog *)> &hook = nullptr);

// what drives the window while it fetches (one per window; made by openTorrentFilesWindow, a child of the dialog)
class TorrentFilesWindow : public QObject {
    Q_OBJECT
public:
    enum State { Fetching, Filled, Failed };
    TorrentFilesWindow(BundleFilesDialog *dlg, SearchService *search, const TorrentFilesAsk &ask, const TorrentPick &pick);
    ~TorrentFilesWindow() override;   // a fetch that runs is cancelled
    void start(const QList<BundleFile> &known);
    State state() const { return m_state; }
    quint32 ticket() const { return m_ticket; }
    QString name() const { return m_name; }
    QList<BundleFile> files() const { return m_files; }
    QStringList asked() const { return m_asked; }
    QString failure() const { return m_failure; }
    QString note() const { return m_note; }     // the window says the clicked file is not in the list
    void retry();                               // Try Again
    static bool anyTicked(const BundleFilesDialog *dlg);   // a file of the list is ticked

private:
    void fetch();
    void fill(const QString &name, const QList<BundleFile> &files);
    void showFetching();
    void showFailed(const QString &reason);
    void setPageVisible(bool on);
    void setIntro(const QString &text);
    bool hasTicked() const;
    BundleFilesDialog *m_dlg;
    SearchService *m_search;
    TorrentFilesAsk m_ask;
    TorrentPick m_pick;
    State m_state = Fetching;
    quint32 m_ticket = 0;
    QString m_name, m_failure, m_note;
    QList<BundleFile> m_files;
    QStringList m_asked;
    QWidget *m_page = nullptr;
    QLabel *m_status = nullptr, *m_lines = nullptr;
    QPushButton *m_retry = nullptr;
    QTimer *m_clock = nullptr;
    int m_seconds = 0;
};

} // namespace mx::ui

// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/core_text.h"
#include "ui/models/transfer_model.h"

#include <algorithm>
#include <numeric>
#include <utility>

#include <QtCore/QCoreApplication>
#include <QtCore/QTimer>

#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/format.h"
#include "ui/kit/piece_bar.h"
#include "ui/kit/plain_text.h"
#include "ui/models/search_model.h"

namespace mx::ui {

namespace transfers {

QColor statusColor(const QString &text, TransferState st, bool upload)
{
    const QString s = text.toLower();
    if (s.startsWith(QLatin1String("remotely queued")))
        return color(ckeys::TransferRemoteQueued);
    if (s.startsWith(QLatin1String("busy")))
        return color(ckeys::TransferBusy);
    if (s.startsWith(QLatin1String("timed out")) || s.contains(QLatin1String("refused")) ||
        s.contains(QLatin1String("unavailable")) || s.startsWith(QLatin1String("disconnected")) ||
        s.contains(QLatin1String("reset by peer")) || s.contains(QLatin1String("firewalled")) ||
        s.startsWith(QLatin1String("file mismatch")) || s.startsWith(QLatin1String("segment error")) ||
        s.contains(QLatin1String("does not match")) || s.contains(QLatin1String("is a different file")))   // [eng-1] a copy dropped
        return color(keys::colors::TransferError);
    if (s.startsWith(QLatin1String("connected, negotiating")))
        return color(ckeys::TransferNegotiating);
    if (s.startsWith(QLatin1String("cancelled")))
        return color(ckeys::TransferCancelled);
    if (s.startsWith(QLatin1String("finding sources")) || s.startsWith(QLatin1String("waiting")) ||
        s.startsWith(QLatin1String("connecting")) || s.startsWith(QLatin1String("checking")))
        return color(ckeys::TransferWaiting);
    switch (st) {
    case TransferState::Transferring: return color(keys::colors::TransferActive);
    case TransferState::Completed:
    case TransferState::Seeding: return color(keys::colors::TransferComplete);
    case TransferState::Queued: return upload ? color(ckeys::TransferRemoteQueued) : color(keys::colors::TransferQueued);
    case TransferState::RemotelyQueued: return color(ckeys::TransferRemoteQueued);
    case TransferState::FindingSources:
    case TransferState::Connecting:
    case TransferState::Verifying: return color(ckeys::TransferWaiting);
    case TransferState::Error:
    case TransferState::TimedOut: return color(keys::colors::TransferError);
    case TransferState::Paused:
    case TransferState::Cancelled: return color(keys::colors::TransferPaused);
    }
    return color(keys::colors::ListText);
}

// [qa-1] some engines report bare peer states (BitTorrent: "Connecting", "Handshake", "Connected",
// "Waiting"); show them in the original WinMX wording of UI_SPEC 8.7 (exact matches only)
QString classicSourceStatus(const QString &raw)
{
    if (raw == QLatin1String("Connecting"))
        return QStringLiteral(QT_TRANSLATE_NOOP("CoreText", "Connecting to Remote User"));
    if (raw == QLatin1String("Handshake") || raw == QLatin1String("Connected"))
        return QStringLiteral(QT_TRANSLATE_NOOP("CoreText", "Connected, Negotiating..."));
    if (raw == QLatin1String("Waiting"))
        return QStringLiteral(QT_TRANSLATE_NOOP("CoreText", "Remotely Queued"));
    // [ui-e] a BitTorrent peer that has the whole file (engine: "Seed")
    if (raw == QLatin1String("Seed") || raw == QLatin1String("Seeding"))
        return QStringLiteral(QT_TRANSLATE_NOOP("CoreText", "Connected (complete source)"));
    return raw;
}

// [lang-1] review 3: a source's status in the language shown: typed from the engine (each value as its kind
// says), a bare peer state in the classic wording, a list as lines (each a whole text) shown with commas
QString shownSourceStatus(const ShownText &st)
{
    const QString classic = classicSourceStatus(st);
    if (classic != st)
        return coreText(classic);
    return coreTextLines(st).replace(QLatin1Char('\n'), QStringLiteral(", "));
}

// [iss-48] issue 48: a BitTorrent upload row (one peer) says how fast that peer sends to us; the uploads of the other
// networks know no such figure, their Down Speed stays the file's
static bool peerSendsKnown(const TransferInfo &t)
{
    return t.isUpload && t.peer.net == Net::BitTorrent;
}

// [ui-e] the Network column: "BT+eD2k" for a file row, "eD2k", "OctoMX, DSL", "Kad network" ... for a source
// [iss-10] issue #41: the networks of a download row. A torrent over I2P names I2P: "BT+I2P" on the open network and
// over I2P, "I2P" only over I2P (the cell of a torrent client's Networks column: Public, I2P). spelled = the full
// names for the tool tip
QStringList downloadNetworks(const TransferInfo &t, bool spelled)
{
    QStringList parts;
    auto add = [&parts](const QString &s) {
        if (!s.isEmpty() && !parts.contains(s))
            parts << s;
    };
    for (Net n : t.networks) {
        if (n == Net::BitTorrent && t.i2pMode == 2) {
            add(spelled ? QObject::tr("BitTorrent over I2P") : QStringLiteral("I2P"));
            continue;
        }
        add(spelled ? netName(n) : search::netLabel(n));
        if (n == Net::BitTorrent && t.i2pMode == 1 && t.i2pNow)
            add(spelled ? QObject::tr("BitTorrent over I2P") : QStringLiteral("I2P"));
    }
    return parts;
}

QString sourceNetworkText(const TransferSource &s)
{
    const QString net = search::netLabel(s.net);
    if (isConnectionType(s.connection) && s.connection != QLatin1String("Unknown"))
        return net.isEmpty() ? settingText(s.connection) : net + QStringLiteral(", ") + settingText(s.connection);
    if (isConnectionType(s.connection))
        return net;
    // a channel row ("DHT", "Tracker", "Search") already names where the sources come from
    if (!s.connection.isEmpty() && s.connection != net) {
        // [lang-1] review 2: a connection text of ours is translated, the peer's own shown as it is
        const QString c = s.ownConnection ? coreText(s.connection) : search::connectionText(s.connection);
        return net.isEmpty() ? c : net + QStringLiteral(" ") + c;
    }
    return net;
}

QColor sourceStatusColor(const TransferSource &s)
{
    if (s.statusText.isEmpty())
        return s.rateBps > 0 ? color(keys::colors::TransferActive) : color(keys::colors::ListText);
    if (s.statusText.startsWith(QLatin1String("Complete")))
        return color(keys::colors::TransferComplete);
    return statusColor(classicSourceStatus(s.statusText), s.rateBps > 0 ? TransferState::Transferring : TransferState::Connecting, false);
}

// the core's generic "Transferring" text adds nothing to the progress bar the original WinMX draws
bool plainTransferring(const TransferInfo &t)
{
    return t.state == TransferState::Transferring &&
           (t.statusText.isEmpty() || t.statusText.compare(QLatin1String("Transferring"), Qt::CaseInsensitive) == 0 ||
            t.statusText == transferStateText(TransferState::Transferring));
}

QString displayStatus(const TransferInfo &t)
{
    if (!t.statusText.isEmpty() && !plainTransferring(t))
        return coreText(t.statusText);   // [lang-1] the core's English text in the language shown
    switch (t.state) {
    case TransferState::Transferring: return fmt::percent(t.done, t.size);
    case TransferState::Verifying: return QObject::tr("Checking...");
    default: return coreText(transferStateText(t.state));
    }
}

bool isFinished(const TransferInfo &t)
{
    return t.state == TransferState::Completed || t.state == TransferState::Seeding || t.state == TransferState::Cancelled;
}

// [ui-i] a download row shows the bar (a map of the file when the core gives one) while it transfers,
// and also while it waits, is paused, queued or checked once it has something: the status text is
// then drawn in the bar. Errors keep their red text (it runs on over the empty cells); finished rows
// say Complete as in the original WinMX.
bool showsBar(const TransferInfo &t)
{
    if (t.isUpload || isFinished(t) || t.state == TransferState::Error || t.state == TransferState::TimedOut)
        return false;
    if (plainTransferring(t))
        return true;
    if (t.size <= 0)
        return false;
    if (t.done > 0)
        return true;
    for (char c : t.pieceMap)
        if (c == 2)
            return true;
    for (char c : t.pieceFill)
        if (c != 0)
            return true;
    return false;
}

QList<int> trafficColumns()
{
    return {DFileDown, DFileUp, DSession, DTotal, DRatio};
}

} // namespace transfers

using namespace transfers;

TransferModel::TransferModel(TransferService *svc, bool uploads, Settings *settings, QObject *parent)
    : QAbstractItemModel(parent), m_svc(svc), m_settings(settings), m_uploads(uploads), m_sortTimer(new QTimer(this))
{
    m_sortTimer->setSingleShot(true);
    m_sortTimer->setInterval(1000);
    connect(m_sortTimer, &QTimer::timeout, this, [this] {
        if (m_sortHold && m_sortHold())
            m_sortTimer->start();   // the list is in use: later
        else
            resort();
    });
    if (svc) {
        connect(svc, &TransferService::transferAdded, this, [this](const TransferInfo &t) {
            if (t.isUpload == m_uploads)
                addTransfer(t);
        });
        connect(svc, &TransferService::transferChanged, this, [this](const TransferInfo &t) {
            if (t.isUpload == m_uploads)
                updateTransfer(t);
        });
        connect(svc, &TransferService::transferRemoved, this, [this](const QString &id, bool wasUpload) {
            if (wasUpload == m_uploads)
                removeTransfer(id);
        });
    }
    if (settings)
        connect(settings, &Settings::changed, this, [this](const QString &k, const QVariant &) {
            // [ui-e] the global AFS / AEQ (shown where a download has no own value) and the size format
            if (!m_rows.isEmpty() && ((!m_uploads && (k == QLatin1String(keys::search::AutoFindSourcesMin) ||
                                                       k == QLatin1String(keys::search::AutoEnterQueue))) ||
                                      k == QLatin1String(keys::ui::ExactSizes))) {
                emit dataChanged(index(0, 0), index(int(m_rows.size()) - 1, columnCount() - 1));
                scheduleSort();   // [ui-k] the User and Network columns show something else now
            }
        });
    connect(Colors::instance(), &Colors::changed, this, [this] {
        if (!m_rows.isEmpty())
            emit dataChanged(index(0, 0), index(int(m_rows.size()) - 1, columnCount() - 1));
    });
    reload();
}

void TransferModel::reload()
{
    beginResetModel();
    m_rows = m_svc ? (m_uploads ? m_svc->uploads() : m_svc->downloads()) : QList<TransferInfo>();
    m_uids.clear();
    m_uidOfId.clear();
    m_rowOfUid.clear();
    for (int i = 0; i < m_rows.size(); ++i) {
        m_uids << m_nextUid;
        m_uidOfId.insert(m_rows[i].id, m_nextUid++);
    }
    renumber(0);
    endResetModel();
    resort();
}

// the rows from `from` on have moved
void TransferModel::renumber(int from)
{
    for (int i = from; i < m_uids.size(); ++i)
        m_rowOfUid.insert(m_uids.at(i), i);
}

void TransferModel::addTransfer(const TransferInfo &t)
{
    if (rowOfId(t.id) >= 0) {
        updateTransfer(t);
        return;
    }
    // [ui-k] at its place in a sorted list; at the end while the list is in use (it moves later)
    const bool held = m_sortColumn >= 0 && m_sortHold && m_sortHold();
    const int row = held ? int(m_rows.size()) : placeFor(t);
    beginInsertRows(QModelIndex(), row, row);
    m_rows.insert(row, t);
    m_uids.insert(row, m_nextUid);
    m_uidOfId.insert(t.id, m_nextUid++);
    renumber(row);
    endInsertRows();
    if (!inPlace(row))
        scheduleSort();
}

void TransferModel::updateTransfer(const TransferInfo &t)
{
    const int row = rowOfId(t.id);
    if (row < 0) {
        addTransfer(t);
        return;
    }
    const QModelIndex pi = index(row, 0);
    const int oldKids = childCount(m_rows[row]);
    const int newKids = childCount(t);
    if (newKids > oldKids) {
        beginInsertRows(pi, oldKids, newKids - 1);
        m_rows[row] = t;
        endInsertRows();
    } else if (newKids < oldKids) {
        beginRemoveRows(pi, newKids, oldKids - 1);
        m_rows[row] = t;
        endRemoveRows();
    } else {
        m_rows[row] = t;
    }
    emit dataChanged(index(row, 0), index(row, columnCount() - 1));
    if (newKids > 0)
        emit dataChanged(index(0, 0, pi), index(newKids - 1, columnCount() - 1, pi));
    if (!inPlace(row))
        scheduleSort();
}

void TransferModel::removeTransfer(const QString &id)
{
    const int row = rowOfId(id);
    if (row < 0)
        return;
    beginRemoveRows(QModelIndex(), row, row);
    m_rows.removeAt(row);
    m_rowOfUid.remove(m_uids.takeAt(row));
    m_uidOfId.remove(id);
    renumber(row);
    endRemoveRows();
}

// ------------------------------------------------------------------------------------ [ui-k] sorting

// the known sources of a download, also those the core does not list as rows (not connected yet); [ui-e]
// network / channel / "+ N more peers" rows are not users: sourcesTotal when the core has it
int TransferModel::userCount(const TransferInfo &t) const
{
    if (t.sourcesTotal > 0)
        return t.sourcesTotal;
    int listed = 0;
    for (const TransferSource &src : t.sources)
        if (!src.id.isEmpty() || src.user.isValid())
            ++listed;
    return listed;
}

// [iss-10] issue #41: the Network cell of a download row is never empty. A download: the networks its sources are or
// were found on (the engine), "None yet" before any is found; a finished one: the networks that offer it now (the
// engine: Download::offeredNetworks), "Not shared" when none does. Both sort after the networks.
QString TransferModel::networkText(const TransferInfo &t) const
{
    if (!m_uploads) {
        if (fmt::exactSizes())
            return QString();   // the column is "Speed" then: the speed of the users (source rows)
        const QString nets = downloadNetworks(t, false).join(QLatin1Char('+'));
        if (!nets.isEmpty())
            return nets;
        return transfers::isFinished(t) ? tr("Not shared") : tr("None yet");
    }
    const TransferSource s = t.sources.value(0);
    if (!fmt::exactSizes()) {
        Net n = t.peer.net != Net::Unknown ? t.peer.net : s.net;
        if (n == Net::Unknown && !t.networks.isEmpty())
            n = t.networks.first();   // [iss-10] the network of the upload (a seed of the library: BT)
        const QString net = search::netLabel(n);
        if (isConnectionType(s.connection) && s.connection != QLatin1String("Unknown"))
            return net.isEmpty() ? settingText(s.connection) : net + QStringLiteral(", ") + settingText(s.connection);
        if (!net.isEmpty())
            return net;
    }
    return s.connection.isEmpty() ? tr("Unknown") : s.connection;
}

SortValue TransferModel::sortValue(const TransferInfo &t, int column) const
{
    auto text = [](const QString &s) { return SortValue{!s.isEmpty(), s, 0, 0}; };
    auto number = [](bool known, qint64 a, qint64 b = 0) { return SortValue{known, QString(), a, b}; };
    const bool running = t.state == TransferState::Transferring;
    // the two models use the same column numbers (DFile = UFile ...)
    switch (column) {
    case DFile:
        return text(t.name);
    case DUser: {
        if (m_uploads)
            return text(t.peer.name.isEmpty() ? t.sources.value(0).user.name : t.peer.name);
        // what the cell says, in its order: the users, then AFS and AEQ (Never = the largest interval)
        const int afs = t.autoFindSourcesMin >= 0 || !m_settings ? t.autoFindSourcesMin : m_settings->i(keys::search::AutoFindSourcesMin);
        const int aeq = t.autoEnterQueue >= 0 || !m_settings ? t.autoEnterQueue : m_settings->i(keys::search::AutoEnterQueue);
        return number(true, userCount(t), qint64(afs > 0 ? afs : 1000000) * 1000000 + qMax(0, aeq));
    }
    case DSpeed: {
        const QString s = networkText(t);
        if (m_uploads && fmt::exactSizes())   // "Speed": slow lines first
            return number(search::connectionRank(s) >= 0, search::connectionRank(s));
        if (!m_uploads && t.networks.isEmpty())   // [iss-10] "None yet" / "Not shared": after the networks
            return SortValue{false, s, 0, 0};
        return text(s);
    }
    case DBytes:
        return number(t.size > 0, t.size, t.done);
    case DStatus: {
        // finished, then what runs (by its progress), what waits, what stands still, what failed
        int rank = 9;
        switch (t.state) {
        case TransferState::Completed:
        case TransferState::Seeding: rank = 0; break;
        case TransferState::Verifying: rank = 1; break;
        case TransferState::Transferring: rank = 2; break;
        case TransferState::Connecting: rank = 3; break;
        case TransferState::FindingSources: rank = 4; break;
        case TransferState::RemotelyQueued: rank = 5; break;
        case TransferState::Queued: rank = 6; break;
        case TransferState::Paused: rank = 7; break;
        case TransferState::TimedOut: rank = 8; break;
        case TransferState::Error: rank = 9; break;
        case TransferState::Cancelled: rank = 10; break;
        }
        return number(true, rank, t.size > 0 ? -qint64(1000.0 * double(t.done) / double(t.size)) : 0);
    }
    case DRate:
        return number(running, m_uploads ? t.rateUpBps : t.rateDownBps);
    case DTimeLeft:
        return number(running && t.etaSec >= 0, t.etaSec);
    case DFileDown: case DFileUp: case DSession: case DTotal: case DRatio: {   // [ui-l]
        if (m_uploads && column == DFileUp)   // [iss-1] this upload's own speed
            return number(running && t.rateUpBps > 0, t.rateUpBps);
        if (m_uploads && column == DFileDown && peerSendsKnown(t))   // [iss-48] what this peer sends us
            return number(t.rateDownBps > 0, t.rateDownBps);
        const auto it = m_traffic.constFind(t.id);
        if (it == m_traffic.cend())
            return {};
        switch (column) {
        case DFileDown: return number(it->rateDownBps > 0, it->rateDownBps);
        case DFileUp: return number(it->rateUpBps > 0, it->rateUpBps);
        case DSession: return number(true, it->uploadedSession);
        case DTotal: return number(true, it->uploadedTotal);
        default: return number(it->size > 0, it->size > 0 ? qRound64(1e6 * double(it->uploadedTotal) / double(it->size)) : 0);
        }
    }
    default:
        return {};
    }
}

void TransferModel::setTraffic(const QHash<QString, FileTraffic> &traffic)
{
    const QHash<QString, FileTraffic> old = std::exchange(m_traffic, traffic);
    bool moved = false;
    for (int row = 0; row < m_rows.size(); ++row) {
        const FileTraffic a = old.value(m_rows.at(row).id), b = traffic.value(m_rows.at(row).id);
        if (old.contains(m_rows.at(row).id) == traffic.contains(m_rows.at(row).id) && a.size == b.size && a.rateDownBps == b.rateDownBps
            && a.rateUpBps == b.rateUpBps && a.uploadedSession == b.uploadedSession && a.uploadedTotal == b.uploadedTotal)
            continue;
        emit dataChanged(index(row, DFileDown), index(row, DRatio));
        moved = moved || (m_sortColumn >= DFileDown && !inPlace(row));
    }
    if (moved)
        scheduleSort();
}

int TransferModel::compare(const SortValue &a, const SortValue &b, Qt::SortOrder order)
{
    if (a.known != b.known)
        return a.known ? -1 : 1;   // nothing to compare: last in both directions (as in Search)
    int c = QString::compare(a.text, b.text, Qt::CaseInsensitive);
    if (c == 0)
        c = a.a < b.a ? -1 : a.a > b.a ? 1 : a.b < b.b ? -1 : a.b > b.b ? 1 : 0;
    return order == Qt::AscendingOrder ? c : -c;
}

bool TransferModel::rowLess(int a, int b) const
{
    if (m_sortColumn >= 0) {
        const int c = compare(sortValue(m_rows.at(a), m_sortColumn), sortValue(m_rows.at(b), m_sortColumn), m_sortOrder);
        if (c != 0)
            return c < 0;
    }
    return m_uids.at(a) < m_uids.at(b);
}

bool TransferModel::inPlace(int row) const
{
    if (m_sortColumn < 0)
        return true;
    return (row == 0 || rowLess(row - 1, row)) && (row + 1 >= m_rows.size() || rowLess(row, row + 1));
}

// where a new row goes (it is the youngest: after the rows that compare equal)
int TransferModel::placeFor(const TransferInfo &t) const
{
    if (m_sortColumn < 0)
        return int(m_rows.size());
    const SortValue v = sortValue(t, m_sortColumn);
    const auto it = std::upper_bound(m_rows.cbegin(), m_rows.cend(), v, [this](const SortValue &x, const TransferInfo &row) {
        return compare(x, sortValue(row, m_sortColumn), m_sortOrder) < 0;
    });
    return int(it - m_rows.cbegin());
}

void TransferModel::setSortInterval(int ms)
{
    m_sortTimer->setInterval(ms);
}

void TransferModel::scheduleSort()
{
    if (m_sortColumn >= 0 && !m_sortTimer->isActive())
        m_sortTimer->start();
}

void TransferModel::sort(int column, Qt::SortOrder order)
{
    m_sortColumn = column >= 0 && column < columnCount() ? column : -1;
    m_sortOrder = order;
    resort();
}

void TransferModel::resort()
{
    m_sortTimer->stop();
    const int n = int(m_rows.size());
    QList<SortValue> values;
    values.reserve(n);
    for (const TransferInfo &t : std::as_const(m_rows))
        values << (m_sortColumn >= 0 ? sortValue(t, m_sortColumn) : SortValue());
    QList<int> from(n);   // from[new row] = old row
    std::iota(from.begin(), from.end(), 0);
    std::sort(from.begin(), from.end(), [&](int a, int b) {
        const int c = compare(values.at(a), values.at(b), m_sortOrder);
        return c != 0 ? c < 0 : m_uids.at(a) < m_uids.at(b);
    });
    if (std::is_sorted(from.cbegin(), from.cend()))
        return;   // nothing moves: the view need not lay itself out again
    emit layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
    QList<TransferInfo> rows;
    QList<quintptr> uids;
    QList<int> to(n);
    rows.reserve(n);
    uids.reserve(n);
    for (int i = 0; i < n; ++i) {
        rows << m_rows.at(from.at(i));
        uids << m_uids.at(from.at(i));
        to[from.at(i)] = i;
    }
    m_rows = rows;
    m_uids = uids;
    renumber(0);
    // only the file rows have new indexes: a source is addressed by its row and its parent's uid
    QModelIndexList before, after;
    for (const QModelIndex &i : persistentIndexList())
        if (i.internalId() == 0 && i.row() < n) {
            before << i;
            after << createIndex(to.at(i.row()), i.column(), quintptr(0));
        }
    changePersistentIndexList(before, after);
    emit layoutChanged({}, QAbstractItemModel::VerticalSortHint);
}

// ----------------------------------------------------------------------------------------- indexes

QModelIndex TransferModel::index(int row, int column, const QModelIndex &parent) const
{
    if (row < 0 || column < 0 || column >= columnCount())
        return {};
    if (!parent.isValid())
        return row < m_rows.size() ? createIndex(row, column, quintptr(0)) : QModelIndex();
    if (parent.internalId() != 0 || parent.row() >= m_rows.size() || row >= childCount(m_rows.at(parent.row())))
        return {};
    return createIndex(row, column, m_uids.at(parent.row()));
}

QModelIndex TransferModel::parent(const QModelIndex &child) const
{
    if (!child.isValid() || child.internalId() == 0)
        return {};
    const int row = m_rowOfUid.value(child.internalId(), -1);
    return row < 0 ? QModelIndex() : createIndex(row, 0, quintptr(0));
}

int TransferModel::rowCount(const QModelIndex &parent) const
{
    if (!parent.isValid())
        return int(m_rows.size());
    if (parent.internalId() != 0 || parent.column() != 0 || parent.row() >= m_rows.size())
        return 0;
    return childCount(m_rows.at(parent.row()));
}

bool TransferModel::hasChildren(const QModelIndex &parent) const
{
    return rowCount(parent) > 0;
}

int TransferModel::columnCount(const QModelIndex &) const
{
    return m_uploads ? int(UColumnCount) : int(DColumnCount);
}

QVariant TransferModel::headerData(int section, Qt::Orientation o, int role) const
{
    if (o != Qt::Horizontal)
        return {};
    if (role == Qt::DisplayRole) {
        switch (section) {
        case 0: return tr("File");
        case 1: return m_uploads ? tr("User") : tr("User  -  AFS  -  AEQ");
        // [ui-e] the column shows the network (and the line type a user declared), as in Search
        case 2: return fmt::exactSizes() ? tr("Speed") : tr("Network");
        case 3: return fmt::exactSizes() ? tr("Bytes") : tr("Size");
        case 4: return tr("Status");
        case 5: return fmt::exactSizes() ? tr("K/s") : tr("Rate");
        case 6: return tr("Time Left");
        case DFileDown: return tr("Down Speed");   // [ui-l]
        case DFileUp: return tr("Up Speed");
        case DSession: return tr("Uploaded (session)");
        case DTotal: return tr("Uploaded (total)");
        case DRatio: return tr("Ratio");
        default: return {};
        }
    }
    if (role == Qt::ToolTipRole) {   // [ui-l] of the header and of the entry in its menu
        switch (section) {
        case DFileDown: return m_uploads ? tr("BitTorrent: how fast this user sends to us now. Other networks: how fast this file is downloaded now, from all networks together")   // [iss-48]
                                         : tr("How fast this file is downloaded now, from all networks together");
        // [iss-1] a row of the uploads list is one upload to one user: its own speed (issue 25)
        case DFileUp: return m_uploads ? tr("How fast this upload goes now, to this user on this network")
                                       : tr("How fast this file is uploaded now, to everybody on all networks together");
        case DSession: return tr("How much of this file was uploaded since OctoMX started, on all networks together");
        case DTotal: return tr("How much of this file was uploaded until now, on all networks together (kept when OctoMX is closed)");
        case DRatio: return tr("Uploaded divided by the size of the file: 1.00 = as much was uploaded as the file is large");
        default: return {};
        }
    }
    if (role == Qt::TextAlignmentRole)
        return section >= 5 ? int(Qt::AlignRight | Qt::AlignVCenter) : int(Qt::AlignLeft | Qt::AlignVCenter);
    return {};
}

TransferInfo TransferModel::transferFor(const QModelIndex &i) const
{
    if (!i.isValid())
        return {};
    const int row = i.internalId() == 0 ? i.row() : m_rowOfUid.value(i.internalId(), -1);
    return m_rows.value(row);
}

TransferSource TransferModel::sourceFor(const QModelIndex &i) const
{
    if (!isSourceRow(i))
        return {};
    return transferFor(i).sources.value(i.row());
}

QString TransferModel::afsAeq(const TransferInfo &t) const
{
    int afs = 10, aeq = 100;
    if (m_settings) {
        afs = m_settings->i(keys::search::AutoFindSourcesMin);
        aeq = m_settings->i(keys::search::AutoEnterQueue);
    }
    // [qa-1] engine-4: the effective per-download values (-1 = not reported -> the global setting)
    if (t.autoFindSourcesMin >= 0)
        afs = t.autoFindSourcesMin;
    if (t.autoEnterQueue >= 0)
        aeq = t.autoEnterQueue;
    return QStringLiteral("%1 - %2").arg(afs > 0 ? QStringLiteral("%1m").arg(afs) : tr("Never"),
                                         aeq > 0 ? QString::number(aeq) : tr("Never"));
}

QString TransferModel::summaryText() const
{
    int n = 0, users = 0;
    qint64 bps = 0;
    for (const TransferInfo &t : m_rows) {
        if (t.state != TransferState::Transferring)
            continue;
        ++n;
        if (m_uploads) {
            ++users;
            bps += t.rateUpBps;
        } else {
            int active = 0;
            for (const TransferSource &s : t.sources)
                if (s.rateBps > 0)
                    ++active;
            users += qMax(active, t.sourcesActive);
            bps += t.rateDownBps;
        }
    }
    // [ui-e] "at 449 KB/s total" (classic with exact byte counts: "at 460 540 bytes per second total")
    // [qa-2] singular forms: "1 downloads from 1 users" (real core, one active download)
    const QString who = tr("%n user(s)", nullptr, users);
    if (m_uploads)
        return tr("%n upload(s) to %1 at %2 total", nullptr, n).arg(who, fmt::rateLong(bps));
    return tr("%n download(s) from %1 at %2 total", nullptr, n).arg(who, fmt::rateLong(bps));
}

QVariant TransferModel::data(const QModelIndex &i, int role) const
{
    if (!i.isValid())
        return {};
    const TransferInfo t = transferFor(i);
    if (t.id.isEmpty())
        return {};
    if (role == IdRole)
        return t.id;
    if (role == KindRole)
        return isSourceRow(i) ? 1 : 0;
    if (role == ClipRole)   // [iss-10] the Speed column clips as the original WinMX did; the Network column elides with "..."
        return i.column() == 2 && fmt::exactSizes();
    if (role == OverflowRole)
        return i.column() == 4;
    if (m_uploads && i.column() == DFileUp && (role == Qt::DisplayRole || role == Qt::ToolTipRole))   // [iss-1]
        return role == Qt::DisplayRole && t.state == TransferState::Transferring && t.rateUpBps > 0 ? QVariant(fmt::rate(t.rateUpBps))
                                                                                                    : QVariant();
    if (m_uploads && i.column() == DFileDown && peerSendsKnown(t) && (role == Qt::DisplayRole || role == Qt::ToolTipRole))   // [iss-48]
        return role == Qt::DisplayRole && t.rateDownBps > 0 ? QVariant(fmt::rate(t.rateDownBps)) : QVariant();
    if (i.column() >= DFileDown && !isSourceRow(i) && (role == Qt::DisplayRole || role == Qt::ToolTipRole))   // [ui-l]
        return trafficData(t, i.column(), role);
    if (m_uploads)
        return uploadData(t, i.column(), role);
    if (isSourceRow(i))
        return sourceData(t, t.sources.value(i.row()), i.column(), role);
    return fileData(t, i.column(), role);
}

QVariant TransferModel::trafficData(const TransferInfo &t, int col, int role) const
{
    const auto it = m_traffic.constFind(t.id);
    if (it == m_traffic.cend())
        return {};
    const bool tip = role == Qt::ToolTipRole;
    switch (col) {
    case DFileDown: return !tip && it->rateDownBps > 0 ? QVariant(fmt::rate(it->rateDownBps)) : QVariant();
    case DFileUp: return !tip && it->rateUpBps > 0 ? QVariant(fmt::rate(it->rateUpBps)) : QVariant();
    case DSession: return tip ? fmt::exactBytes(it->uploadedSession) : fmt::size(it->uploadedSession);
    case DTotal: return tip ? fmt::exactBytes(it->uploadedTotal) : fmt::size(it->uploadedTotal);
    default:
        if (it->size <= 0)
            return {};
        return tip ? tr("%1 uploaded of a file of %2").arg(fmt::exactBytes(it->uploadedTotal), fmt::exactBytes(it->size))
                   : QString::number(double(it->uploadedTotal) / double(it->size), 'f', 2).replace(QLatin1Char('.'), fmt::decimalPoint());
    }
}

static QVariant alignFor(int col)
{
    // (columns 2 = Speed: clipped, 4 = Status: may overflow; see roleExtra below)
    return col >= 5 ? int(Qt::AlignRight | Qt::AlignVCenter) : int(Qt::AlignLeft | Qt::AlignVCenter);
}

// [dl-1] the two order flags of a download: a small mark after the name, the details in the tool tip
static QString orderMarks(const TransferInfo &t)
{
    if (t.isUpload || transfers::isFinished(t) || (!t.sequential && !t.firstLastFirst))
        return QString();
    if (t.sequential && t.firstLastFirst)
        return QStringLiteral("  ") + QCoreApplication::translate("TransferModel", "[Seq F+L]");
    return QStringLiteral("  ") + (t.sequential ? QCoreApplication::translate("TransferModel", "[Seq]") : QCoreApplication::translate("TransferModel", "[F+L]"));
}

// [bundle-1] a download of one file of a torrent of several files names that torrent (Search says it the same way)
static QString partOfTorrent(const TransferInfo &t)
{
    qint64 size = 0;
    for (const BundleFile &f : t.torrentFiles)
        size += f.size;
    return QObject::tr("Part of the torrent: %1, %n file(s), %2", nullptr, int(t.torrentFiles.size())).arg(mx::ui::oneLine(t.torrentName), fmt::size(size));
}

static QString orderTip(const TransferInfo &t)
{
    QStringList what;
    if (t.sequential)
        what << TransferModel::tr("in sequential order");
    if (t.firstLastFirst)
        what << TransferModel::tr("first and last pieces first");
    QString tip = TransferModel::tr("Download order: %1.").arg(what.join(TransferModel::tr(", ")));
    if (!t.orderFollowedBy.isEmpty()) {
        QStringList n;
        for (Net x : t.orderFollowedBy)
            n << netName(x);
        tip += QLatin1Char(' ') + TransferModel::tr("Followed by: %1.").arg(n.join(QStringLiteral(", ")));
    } else if (!transfers::isFinished(t)) {
        tip += QLatin1Char(' ') + TransferModel::tr("No connected source can follow it yet; the file downloads normally meanwhile.");
    }
    return tip;
}

QVariant TransferModel::fileData(const TransferInfo &t, int col, int role) const
{
    const QColor statusC = statusColor(t.statusText, t.state, false);
    // file rows of downloads without a live source are drawn red ("gone red")
    QColor rowC;
    switch (t.state) {
    case TransferState::Transferring: rowC = color(keys::colors::TransferActive); break;
    case TransferState::Completed:
    case TransferState::Seeding: rowC = color(keys::colors::TransferComplete); break;
    case TransferState::Paused:
    case TransferState::Cancelled: rowC = color(keys::colors::TransferPaused); break;
    case TransferState::Queued: rowC = color(keys::colors::TransferQueued); break;
    case TransferState::Verifying: rowC = color(ckeys::TransferWaiting); break;
    default: rowC = color(keys::colors::TransferError); break;
    }
    switch (role) {
    case Qt::DisplayRole:
        switch (col) {
        case DFile: return t.name + (t.i2pMode == 2 ? QStringLiteral("  [I2P]") : t.i2pMode == 1 ? QStringLiteral("  [+I2P]") : QString()) + orderMarks(t);   // [dl-1] [Seq] / [F+L] / [Seq F+L]
        case DUser: {
            const int n = userCount(t);
            if (n > 1)
                return tr("%n user(s) - %1", nullptr, n).arg(afsAeq(t));
            if (n == 1 && t.sources.isEmpty())
                return tr("1 user - %1").arg(afsAeq(t));
            return afsAeq(t);
        }
        case DSpeed: return networkText(t);
        case DBytes: return fmt::sizeOf(t.done, t.size);
        case DStatus: return displayStatus(t);
        case DRate:
            // only transferring rows show a rate, so long status strings can run on (as in the original WinMX)
            return t.state == TransferState::Transferring ? fmt::rate(t.rateDownBps) : QString();
        case DTimeLeft: return t.state == TransferState::Transferring ? fmt::etaText(t.etaSec) : QString();
        default: return {};
        }
    case ProgressRole:
        if (col == DStatus && showsBar(t))
            return fmt::percentInt(t.done, t.size);
        return {};
    case PieceMapRole:   // [ui-i]
        return col == DStatus && showsBar(t) ? QVariant(t.pieceMap) : QVariant();
    case PieceFillRole:
        return col == DStatus && showsBar(t) ? QVariant(t.pieceFill) : QVariant();
    case BarTextColorRole:   // a status text in the bar keeps its colour; the percentage: piecebar::themeColors()
        return col == DStatus && showsBar(t) && !plainTransferring(t) ? QVariant(statusC) : QVariant();
    case Qt::ForegroundRole:
        return col == DStatus ? statusC : rowC;
    case Qt::TextAlignmentRole:
        return alignFor(col);
    case Qt::ToolTipRole:
        if (col == DFile) {
            // [ui-e] dates in the system locale
            QString tip = mx::ui::oneLine(t.savePath.isEmpty() ? t.name : t.savePath);   // [iss-13] a name: one line
            if (!t.isUpload && (t.sequential || t.firstLastFirst) && !transfers::isFinished(t))   // [dl-1]
                tip += QLatin1Char('\n') + orderTip(t);
            if (t.added.isValid())
                tip += QLatin1Char('\n') + tr("Added: %1").arg(fmt::dateTime(t.added));
            if (t.completed.isValid())
                tip += QLatin1Char('\n') + tr("Completed: %1").arg(fmt::dateTime(t.completed));
            if (!t.isUpload && !t.torrentName.isEmpty())   // [bundle-1]
                tip += QLatin1Char('\n') + partOfTorrent(t);
            return tip;
        }
        if (col == DBytes)
            return t.size > 0 ? tr("%1 of %2").arg(fmt::exactBytes(t.done), fmt::exactBytes(t.size)) : fmt::exactBytes(t.done);
        if (col == DSpeed && !fmt::exactSizes()) {   // [iss-10] issue #41: the networks spelled out, and what they mean
            const QString nets = downloadNetworks(t, true).join(QStringLiteral(", "));
            if (transfers::isFinished(t))
                return nets.isEmpty() ? tr("Not shared: no network offers this file now (it is not in Shared Files, or the networks "
                                           "that share it are off; a torrent that does not seed)")
                                      : tr("Offered now on: %1").arg(nets);
            return nets.isEmpty() ? tr("No source found yet") : tr("Sources found on: %1").arg(nets);
        }
        if (col == DStatus) {
            QString tip = t.errorText.isEmpty() ? displayStatus(t) : displayStatus(t) + QLatin1Char('\n') + mx::ui::oneLine(coreText(t.errorText));   // [iss-13] it may quote a path
            // [ui-i] what the bar shows, in numbers: "412 MB of 1.09 GB (38 %), 6 parts downloading"
            if (showsBar(t)) {
                const QString line = piecebar::tipLine(t.done, t.size, t.pieceMap);
                tip = plainTransferring(t) ? line : tip + QLatin1Char('\n') + line;
                // [bar-1] what the parts of the bar mean, where it is a map with its progress line
                if (!t.pieceMap.isEmpty() && fmt::percentInt(t.done, t.size) < 100)
                    tip += QLatin1Char('\n') + piecebar::legendLine();
            }
            if (!t.isUpload && !t.torrentName.isEmpty())   // [bundle-1] the torrent this file is part of
                tip += QLatin1Char('\n') + partOfTorrent(t);
            if (!t.diagnosis.isEmpty()) tip += QStringLiteral("\n\n") + coreTextLines(t.diagnosis);   // [diag-1] why it is slow
            if (!t.isUpload && (t.sequential || t.firstLastFirst))   // [dl-1] the download order
                tip += QStringLiteral("\n\n") + orderTip(t);
            return tip;
        }
        return {};
    default:
        return {};
    }
}

QVariant TransferModel::sourceData(const TransferInfo &t, const TransferSource &s, int col, int role) const
{
    Q_UNUSED(t);
    switch (role) {
    case Qt::DisplayRole:
        switch (col) {
        case DUser: return s.user.name.isEmpty() ? (s.user.id.isEmpty() ? netName(s.net) : s.user.id) : s.ownName ? coreText(s.user.name) : s.user.name;
        case DSpeed:
            if (fmt::exactSizes())
                return s.connection.isEmpty() ? QString() : s.ownConnection ? coreText(s.connection) : search::connectionText(s.connection);
            return sourceNetworkText(s);
        case DBytes: return s.bytes > 0 ? fmt::size(s.bytes) : QString();
        case DStatus:
            if (!s.statusText.isEmpty())   // [lang-1] a list comes as lines, each a whole text
                return shownSourceStatus(s.statusText);
            return s.rateBps > 0 ? tr("Transferring") : QString();
        case DRate:
        case DFileDown: return s.rateBps > 0 ? fmt::rate(s.rateBps) : QString();
        default: return {};
        }
    case Qt::ForegroundRole:
        if (col == DSpeed) {
            if (!fmt::exactSizes() && !isConnectionType(s.connection))
                return color(keys::colors::NetworkLabel);
            return search::speedColor(search::connectionRank(s.connection) < 0 ? search::kBroadbandRank : search::connectionRank(s.connection));
        }
        return sourceStatusColor(s);
    case Qt::TextAlignmentRole:
        return alignFor(col);
    case Qt::ToolTipRole:
        if (col == DUser)
            return s.client.isEmpty() ? netName(s.net) : QStringLiteral("%1 (%2)").arg(netName(s.net), mx::ui::oneLine(s.client));
        if (col == DStatus)   // [ui-e] the full text of a status the column cuts off
            return s.statusText.isEmpty() ? QVariant()
                                          : QVariant(shownSourceStatus(s.statusText));
        if (col == DBytes && s.bytes > 0)
            return fmt::exactBytes(s.bytes);
        return {};
    default:
        return {};
    }
}

QVariant TransferModel::uploadData(const TransferInfo &t, int col, int role) const
{
    const TransferSource s = t.sources.value(0);
    const QString conn = s.connection;
    const QColor c = statusColor(t.statusText, t.state, true);
    switch (role) {
    case Qt::DisplayRole:
        switch (col) {
        case UFile: return t.name;
        case UUser: return t.peer.name.isEmpty() ? s.user.name : t.peer.name;
        case USpeed: return networkText(t);
        case UBytes: return fmt::sizeOf(t.done, t.size);
        case UStatus: return displayStatus(t);
        case URate: return t.state == TransferState::Transferring ? fmt::rate(t.rateUpBps) : QString();
        case UTimeLeft: return t.state == TransferState::Transferring ? fmt::etaText(t.etaSec) : QString();
        default: return {};
        }
    case ProgressRole:
        if (col == UStatus && plainTransferring(t))
            return fmt::percentInt(t.done, t.size);
        return {};
    case Qt::ForegroundRole:
        if (col == USpeed)
            return search::speedColor(search::connectionRank(conn) < 0 ? search::kBroadbandRank : search::connectionRank(conn));
        return c;
    case Qt::TextAlignmentRole:
        return alignFor(col);
    case Qt::ToolTipRole:
        if (col == UBytes)
            return tr("%1 of %2").arg(fmt::exactBytes(t.done), fmt::exactBytes(t.size));
        if (col == UStatus)
            return displayStatus(t);
        return {};
    default:
        return {};
    }
}

} // namespace mx::ui

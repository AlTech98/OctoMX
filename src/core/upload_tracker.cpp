// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/upload_tracker.h"
#include "core/library.h"

#include "mx/settings_keys.h"

namespace mx {

UploadTracker::UploadTracker(Settings *settings, QObject *parent)
    : QObject(parent)
    , m_settings(settings)
{
    m_flush.setInterval(500);
    connect(&m_flush, &QTimer::timeout, this, [this] {
        bool any = false;
        for (const QString &id : std::as_const(m_order)) {
            Item &it = m_items[id];
            if (!it.dirty) continue;
            it.dirty = false;
            any = true;
            emit uploadChanged(it.info);
        }
        if (!any) m_flush.stop();
    });
    m_clock.start();
    m_clear.setSingleShot(true);
    connect(&m_clear, &QTimer::timeout, this, &UploadTracker::clearDue);
    if (m_settings)
        connect(m_settings, &Settings::changed, this, [this](const QString &key, const QVariant &) {
            if (key == keys::transfers::AutoClearUploads || key == keys::transfers::ClearCompleteUploadsSec
                || key == keys::transfers::ClearIncompleteUploads || key == keys::transfers::ClearIncompleteUploadsSec)
                scheduleClear();
        });
}

QString UploadTracker::makeId(NetworkPlugin *p, const QString &pluginId)
{
    return QStringLiteral("up:") + netShortName(p->net()) + QLatin1Char(':') + pluginId;
}

void UploadTracker::attach(NetworkPlugin *plugin)
{
    if (!plugin) return;
    connect(plugin, &NetworkPlugin::uploadChanged, this, [this, plugin](const TransferInfo &t) { onChanged(plugin, t); });
    connect(plugin, &NetworkPlugin::uploadFinished, this, [this, plugin](const QString &id) { onFinished(plugin, id); });
}

void UploadTracker::countBytes(NetworkPlugin *p, const QString &id, const TransferInfo &t)
{
    if (p->net() == Net::BitTorrent || t.hashes.isEmpty()) return;
    const bool ended = t.state == TransferState::Completed || isIncompleteEnd(t.state);
    qint64 &counted = m_counted[id];
    // fewer bytes than before: a running upload began again from 0, a closed one corrects itself
    const qint64 more = t.done < counted && !ended ? t.done : t.done - counted;
    counted = t.done;
    if (more != 0) emit bytesSent(t.hashes, more);
}

void UploadTracker::onChanged(NetworkPlugin *p, const TransferInfo &t)
{
    const QString id = makeId(p, t.id);
    countBytes(p, id, t);
    TransferInfo info = t;
    info.id = id;
    info.isUpload = true;
    if (info.networks.isEmpty()) info.networks << p->net();
    if (info.peer.net == Net::Unknown && !info.peer.id.isEmpty()) info.peer.net = p->net();
    if (info.statusText.isEmpty()) info.statusText = transferStateTyped(info.state);
    if (!info.added.isValid()) info.added = QDateTime::currentDateTime();
    auto it = m_items.find(id);
    if (it == m_items.end()) {
        Item item;
        item.info = info;
        item.plugin = p;
        item.pluginId = t.id;
        m_items.insert(id, item);
        m_order << id;
        emit uploadAdded(info);
        return;
    }
    if (it->finished) return;
    info.added = it->info.added;
    if (info.priority == 0) info.priority = it->info.priority;   // [glue-2] set via setPriority()
    it->info = info;
    it->dirty = true;
    if (!m_flush.isActive()) m_flush.start();
}

void UploadTracker::onFinished(NetworkPlugin *p, const QString &pluginId)
{
    const QString id = makeId(p, pluginId);
    m_counted.remove(id);
    auto it = m_items.find(id);
    if (it == m_items.end() || it->finished) return;
    if (it->info.done == 0 && it->info.state != TransferState::Error) {
        // [glue-3] a client that only waited in our queue (left, purged, cancelled): no row
        // [core-5] the same for any upload that ended without sending a byte ("Complete 0 of ...")
        remove(id);
        return;
    }
    it->finished = true;
    it->dirty = false;
    it->endedMs = m_clock.elapsed();
    TransferInfo &info = it->info;
    info.rateUpBps = 0;
    info.rateDownBps = 0;
    info.etaSec = -1;
    if (info.state != TransferState::Error && info.state != TransferState::Cancelled
        && info.state != TransferState::TimedOut) {
        // [up-1] "Complete" only for an upload that sent the whole file. Any other end is the
        // classic "Finished" (the downloader got what it asked for: one range of a multi-source
        // download, a request of a Gnutella / eD2k client), or the plugin's own last word when its
        // final report already said how it ended ("Finished", "Cancelled by remote ...").
        const bool whole = info.size > 0 && info.done >= info.size;
        const bool pluginFinal = info.state == TransferState::Completed && !info.statusText.isEmpty()
                                 && info.statusText != transferStateText(TransferState::Completed);
        info.state = TransferState::Completed;
        if (whole) info.statusText = transferStateTyped(TransferState::Completed);
        else if (!pluginFinal) info.statusText = finishedUploadText();
    }
    info.completed = QDateTime::currentDateTime();
    if (m_library && info.done > 0) m_library->recordUpload(info.hashes, info.done);
    emit uploadChanged(info);
    scheduleClear();
}

qint64 UploadTracker::clearDueMs(const Item &item) const
{
    if (!item.finished || !m_settings) return -1;
    const bool incomplete = isIncompleteEnd(item.info.state);
    if (!m_settings->b(incomplete ? keys::transfers::ClearIncompleteUploads : keys::transfers::AutoClearUploads)) return -1;
    const int sec = m_settings->i(incomplete ? keys::transfers::ClearIncompleteUploadsSec : keys::transfers::ClearCompleteUploadsSec);
    return item.endedMs + qint64(qMax(0, sec)) * 1000;
}

void UploadTracker::scheduleClear()
{
    qint64 next = -1;
    for (const Item &item : std::as_const(m_items)) {
        const qint64 due = clearDueMs(item);
        if (due >= 0 && (next < 0 || due < next)) next = due;
    }
    if (next < 0) m_clear.stop();
    else m_clear.start(int(qBound(qint64(0), next - m_clock.elapsed(), qint64(3600 * 1000))));
}

void UploadTracker::clearDue()
{
    const qint64 now = m_clock.elapsed();
    const QStringList ids = m_order;
    for (const QString &id : ids) {
        const auto it = m_items.constFind(id);
        if (it == m_items.constEnd()) continue;
        const qint64 due = clearDueMs(*it);
        if (due >= 0 && due <= now) remove(id);
    }
    scheduleClear();
}

void UploadTracker::remove(const QString &id)
{
    if (!m_items.remove(id)) return;
    m_order.removeAll(id);
    emit uploadRemoved(id);
}

QList<TransferInfo> UploadTracker::uploads() const
{
    QList<TransferInfo> out;
    out.reserve(m_order.size());
    for (const QString &id : m_order) {   // [iss-6] one copy of each (value() copied the whole item first)
        const auto it = m_items.constFind(id);
        if (it != m_items.constEnd()) out << it->info;
    }
    return out;
}

int UploadTracker::inContactCount() const
{
    int n = 0;
    for (const Item &item : m_items) {
        const TransferState s = item.info.state;
        if (s == TransferState::Transferring || s == TransferState::Queued || s == TransferState::Connecting) ++n;
    }
    return n;
}

bool UploadTracker::upload(const QString &id, TransferInfo *out) const
{
    auto it = m_items.constFind(id);
    if (it == m_items.constEnd()) return false;
    if (out) *out = it->info;
    return true;
}

void UploadTracker::cancelUpload(const QString &id)
{
    auto it = m_items.find(id);
    if (it == m_items.end()) return;
    if (!it->finished && it->plugin) it->plugin->cancelUpload(it->pluginId);
    remove(id);
}

bool UploadTracker::startNow(const QString &id)
{
    auto it = m_items.find(id);
    if (it == m_items.end() || it->finished || !it->plugin) return false;
    return it->plugin->startUploadNow(it->pluginId);
}

bool UploadTracker::setPriority(const QString &id, int priority)
{
    auto it = m_items.find(id);
    if (it == m_items.end() || it->finished || !it->plugin) return false;
    const int p = qBound(-1, priority, 1);
    if (!it->plugin->setUploadPriority(it->pluginId, p)) return false;
    it->info.priority = p;
    // [iss-3] the user's choice is shown at once (the Bandwidth Priority mark of the next menu), not at the next flush
    it->dirty = false;
    emit uploadChanged(it->info);
    return true;
}

void UploadTracker::clearUpload(const QString &id)
{
    cancelUpload(id);
}

void UploadTracker::clearFinished()
{
    const QStringList ids = m_order;
    for (const QString &id : ids)
        if (m_items.value(id).finished) remove(id);
}

int UploadTracker::activeCount() const
{
    int n = 0;
    for (const Item &i : m_items)
        if (!i.finished) ++n;
    return n;
}

} // namespace mx

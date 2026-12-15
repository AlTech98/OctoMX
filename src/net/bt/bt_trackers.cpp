// SPDX-License-Identifier: GPL-3.0-or-later
// [trk-1] The trackers of a torrent: what the user sees and changes (Transfers, Edit Trackers...).
#include "bt_plugin_impl.h"
#include "bt_i2p.h"

#include <QtCore/QFileInfo>
#include <QtCore/QUrl>

#include <libtorrent/announce_entry.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/magnet_uri.hpp>
#include <libtorrent/torrent_info.hpp>

#include <algorithm>

namespace mx {
namespace bt {

namespace {
std::shared_ptr<lt::add_torrent_params> paramsOf(const QString &magnetOrFile)
{
    auto atp = std::make_shared<lt::add_torrent_params>();
    lt::error_code ec;
    if (magnetOrFile.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive)) {
        lt::parse_magnet_uri(magnetOrFile.toStdString(), *atp, ec);
    } else {
        const QByteArray bytes = QFileInfo(magnetOrFile).isFile() ? readFile(magnetOrFile) : QByteArray();
        if (!bytes.isEmpty())
            *atp = lt::load_torrent_buffer(lt::span<char const>(bytes.constData(), bytes.size()), ec, lt::load_torrent_limits{});
    }
    if (ec)
        *atp = lt::add_torrent_params();
    return atp;
}

Tracker trackerOf(const lt::announce_entry &ae)
{
    Tracker r;
    r.url = QString::fromStdString(ae.url);
    r.tier = ae.tier;
    QString warning;
    for (const lt::announce_endpoint &ep : ae.endpoints) {
        for (const lt::announce_infohash &ih : ep.info_hashes) {
            // one way to the tracker that works is enough (IPv6 is often the one that does not)
            Tracker::State s = Tracker::Unknown;
            if (ih.start_sent && ih.fails == 0 && !ih.last_error) s = Tracker::Working;
            else if (ih.updating) s = Tracker::Waiting;
            else if (ih.fails > 0 || ih.last_error) s = Tracker::Failed;
            const QString said = QString::fromStdString(ih.message.empty() && ih.last_error ? ih.last_error.message() : ih.message);
            const bool better = r.state == Tracker::Unknown || (s != Tracker::Unknown && s != Tracker::Failed && r.state != Tracker::Working);
            if (better && s != Tracker::Unknown) {
                r.state = s;
                r.message = said;
            }
            r.seeds = qMax(r.seeds, ih.scrape_complete);
            r.peers = qMax(r.peers, ih.scrape_incomplete);
        }
    }
    return r;
}
} // namespace

QList<Tracker> trackersOf(const lt::add_torrent_params &atp)
{
    QList<Tracker> out;
    for (std::size_t i = 0; i < atp.trackers.size(); ++i)
        out << Tracker{QString::fromStdString(atp.trackers[i]), i < atp.tracker_tiers.size() ? atp.tracker_tiers[i] : 0};
    return out;
}

void addExtraTrackers(lt::add_torrent_params &atp, const QStringList &extra)
{
    int tier = 0;
    for (int t : atp.tracker_tiers)
        tier = qMax(tier, t + 1);
    for (const QString &tr : extra) {
        const std::string s = tr.trimmed().toStdString();
        if (s.empty() || std::find(atp.trackers.begin(), atp.trackers.end(), s) != atp.trackers.end())
            continue;
        atp.tracker_tiers.resize(atp.trackers.size(), 0);
        atp.trackers.push_back(s);
        atp.tracker_tiers.push_back(tier);
    }
}

void applyTrackerEdit(lt::add_torrent_params &atp, const TrackerEdit &edit)
{
    if (edit.isEmpty())
        return;
    const QList<Tracker> list = edit.apply(trackersOf(atp));
    atp.trackers.clear();
    atp.tracker_tiers.clear();
    for (const Tracker &t : list) {
        atp.trackers.push_back(t.url.toStdString());
        atp.tracker_tiers.push_back(t.tier);
    }
}

// ------------------------------------------------------------------------------------------------ worker
void Worker::requestTrackers(const QString &id)
{
    Torrent *t = find(id);
    if (!t || !t->inSession) {   // [rare-604] not with the torrent's own waiting operations: they go when it leaves
        m_trackersAsked.insert(id);
        return;
    }
    TorrentTrackers r;
    for (const lt::announce_entry &ae : t->h.trackers())
        r.list << trackerOf(ae);
    if (!t->trackersBefore)
        t->trackersBefore = trackersOf(*paramsOf(t->rec.uri.isEmpty() ? torrentsDir(m_dataDir) + QLatin1Char('/') + id + QStringLiteral(".torrent") : t->rec.uri));
    r.original = *t->trackersBefore;
    r.removed = t->rec.trackers.removed;
    r.isPrivate = t->ti && t->ti->priv();
    post([sink = m_sink, id, r] { sink->wTrackers(id, r); });
}

void Worker::editTrackers(const QString &id, const TrackerEdit &edit)
{
    Torrent *t = find(id);
    if (defer(t, [this, id, edit] { editTrackers(id, edit); }) || !t || !t->inSession)
        return;
    const std::vector<lt::announce_entry> before = t->h.trackers();
    QList<Tracker> now;
    for (const lt::announce_entry &ae : before)
        now << Tracker{QString::fromStdString(ae.url), ae.tier};
    QList<Tracker> list = edit.apply(now);
    if (m_cfg.i2pOnly)   // [i2p-1] the hidden session knows only trackers inside I2P, also those the user adds
        list.erase(std::remove_if(list.begin(), list.end(), [](const Tracker &x) { return !isI2pTracker(x.url.toStdString()); }), list.end());
    std::vector<lt::announce_entry> entries, added;
    std::size_t kept = 0;
    for (const Tracker &x : list) {
        lt::announce_entry ae(x.url.toStdString());
        ae.tier = std::uint8_t(qBound(0, x.tier, 255));
        const auto old = std::find_if(before.begin(), before.end(), [&ae](const lt::announce_entry &b) { return b.url == ae.url; });
        if (old == before.end()) added.push_back(ae);
        else if (old->tier == ae.tier) ++kept;
        entries.push_back(std::move(ae));
    }
    // replacing the list asks every tracker again, also those that stay: not when some are only added
    if (kept == before.size()) {
        for (const lt::announce_entry &ae : added)
            t->h.add_tracker(ae);
    } else {
        t->h.replace_trackers(entries);
    }
    qCInfo(lcBt) << "trackers of" << id.left(8) << "changed by the user:" << before.size() << "before," << entries.size() << "now";
    t->rec.trackers = edit;
    persistRecord(*t);
    t->trk.clear();
    t->trackerRows.clear();   // told with the next status
    t->resumeDirty = true;
    requestTrackers(id);
}

// [iss-4] bt/autoTrackers. Only once the info dictionary is known (a magnet link: when its metadata came), because a private
// torrent must never get them: they would learn of it, and its tracker may ban the user.
void Worker::applyAutoTrackers(Torrent &t)
{
    if (m_cfg.autoTrackers.isEmpty() || m_cfg.i2pOnly || !t.inSession || t.removing || !t.ti || t.ti->priv())
        return;
    // a tier after the last one it has: its own trackers keep their order and are asked as before (a list that grows later
    // gets the tier after that; which of its trackers came from an earlier list is not known after a restart)
    QSet<QString> have;
    int tier = 0;
    for (const lt::announce_entry &ae : t.h.trackers()) {
        have.insert(trackerKey(QString::fromStdString(ae.url)));
        tier = qMax(tier, int(ae.tier) + 1);
    }
    int added = 0;
    for (const QString &u : m_cfg.autoTrackers) {
        const QString key = trackerKey(u);
        if (have.contains(key) || !t.rec.trackers.allows(u))   // the same tracker written otherwise; one the user removed
            continue;
        lt::announce_entry ae(u.toStdString());
        ae.tier = std::uint8_t(qMin(tier, 255));
        t.h.add_tracker(ae);
        have.insert(key);
        ++added;
    }
    if (added == 0)
        return;
    qCInfo(lcBt) << "torrent" << t.id.left(8) << "got" << added << "of the trackers added to every torrent";
    t.trackerRows.clear();   // told with the next status
    t.resumeDirty = true;
}

void Worker::applyAutoTrackersToAll(const QStringList &old)
{
    if (m_cfg.autoTrackers == old)
        return;
    for (auto &kv : m_t)
        applyAutoTrackers(kv.second);
}

// ------------------------------------------------------------------------------------------------ facade
TorrentTrackers BtPlugin::trackersIn(const QString &uri) const
{
    TorrentTrackers r;
    const QUrl url(uri);
    const auto atp = paramsOf(url.isLocalFile() ? url.toLocalFile() : uri);
    r.original = trackersSorted(trackersOf(*atp));
    r.isPrivate = atp->ti && atp->ti->priv();
    if (!atp->ti)
        addExtraTrackers(*atp, m_cfg.extraTrackers);
    QList<Tracker> everywhere;
    if (!r.isPrivate)
        for (const QString &u : m_userTrackers)
            everywhere << Tracker{u};
    if (atp->ti && !r.isPrivate)   // [iss-4] a magnet link gets them when its metadata shows that it is not private
        for (const QString &u : m_cfg.autoTrackers)
            everywhere << Tracker{u};
    r.list = trackersAdded(trackersOf(*atp), everywhere);
    return r;
}

void BtPlugin::wTrackers(const QString &id, const TorrentTrackers &trackers)
{
    emit m_events->torrentTrackers(id, trackers);
}

} // namespace bt
} // namespace mx

// SPDX-License-Identifier: GPL-3.0-or-later
// [limit-616] BitTorrent: a seeder with the core's limiter (its torrents seeded from files of this computer), each
// downloader a session of its own that knows only the seeder
#include "uplimit_fixture.h"

#include "bt_test_util.h"
#include "bt_worker.h"
#include "core/rate_limiter.h"

#include <vector>

using namespace bttest;

namespace uplimit {
namespace {

class Leecher : public Down {
public:
    std::unique_ptr<mx::CoreRateLimiter> slow;   // [limit-616] r2b a slow downloader: its own download limit
    std::unique_ptr<Node> n;
    QString id, seeder;
    qint64 got() override   // what came from the seeder (not from the other downloaders), as its last report says (once a second)
    {
        qint64 k = 0;
        for (const mx::TransferSource &s : n->snap(id).sources) k += s.user.address == seeder ? s.bytes : 0;
        return k;
    }
};

class BtSide : public Side {
public:
    explicit BtSide(int torrents) : m_torrents(torrents) {}
    ~BtSide() override
    {
        downs.clear();
        seeder.reset();
    }
    const char *name() const override { return "BitTorrent"; }
    mx::Settings *settings() override { return &seeder->settings; }
    bool start(mx::RateLimiter *lim, const QString &d, int) override
    {
        dir = d;
        seeder = std::make_unique<Node>(dir + QStringLiteral("/seed"), /*limitLan*/ true);
        seeder->limiter = lim;
        seeder->create();
        if (!seeder->start()) return false;
        for (int i = 0; i < m_torrents; ++i) {
            const QString src = dir + QStringLiteral("/share/octomx-limit-%1.bin").arg(i);
            makeFile(src, 48 * 1024 * 1024, 7 + i);
            QString err;
            if (!seeder->be->seedLocalFile(src, &err)) return false;
            if (!QTest::qWaitFor([&] { return seeder->seeded.contains(src); }, 60000)) return false;
            ids << seeder->seeded.value(src);
            if (!QTest::qWaitFor([&] { return seeder->snap(ids.last()).state == mx::TransferState::Seeding; }, 20000)) return false;
        }
        return true;
    }
    Down *add(const DownOpts &o) override
    {
        if (o.exempt || o.torrent >= ids.size()) return nullptr;   // not here
        auto l = std::make_unique<Leecher>();
        l->id = ids[o.torrent];
        l->seeder = seeder->endpoint();
        l->n = std::make_unique<Node>(dir + QStringLiteral("/leech%1").arg(downs.size()), /*limitLan*/ true);
        if (o.slowBps > 0) {   // [limit-616] r2b a peer that cannot take more: libtorrent's download limit of its session
            l->slow = std::make_unique<mx::CoreRateLimiter>(nullptr);
            l->slow->setLimitLan(true);
            l->slow->setLimits(int(o.slowBps), 0);
            l->n->limiter = l->slow.get();
        }
        l->n->create();
        if (!l->n->start()) return nullptr;
        QString err;
        if (l->n->be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&dn=x").arg(l->id), {}, dir + QStringLiteral("/leech%1-dl").arg(downs.size()),
                                 false, {}, &err) != l->id)
            return nullptr;
        l->n->ctl->addPeer(l->id, seeder->endpoint());
        if (!QTest::qWaitFor([&] { return l->n->metadata.contains(l->id); }, 20000)) return nullptr;
        l->n->be->resumeTorrent(l->id);
        l->n->ctl->addPeer(l->id, seeder->endpoint());
        downs.push_back(std::move(l));
        return downs.back().get();
    }

    std::unique_ptr<Node> seeder;
    QStringList ids;
    QString dir;
    std::vector<std::unique_ptr<Leecher>> downs;

private:
    int m_torrents;
};

} // namespace

std::unique_ptr<Side> makeBt(int torrents) { return std::make_unique<BtSide>(torrents); }
int btUploadFlows(int withRequests, int unchoked) { return mx::bt::Worker::uploadFlows(withRequests, unchoked); }

} // namespace uplimit

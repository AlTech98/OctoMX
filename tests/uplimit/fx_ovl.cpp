// SPDX-License-Identifier: GPL-3.0-or-later
// [limit-616] the OctoMX network (overlay): one instance uploads, others download from it through the plugin's
// own download source, as the engine does
#include "uplimit_fixture.h"

#include "ovl_test_support.h"

#include <vector>

using namespace ovltest;

namespace uplimit {
namespace {

class OvlDown : public QObject, public Down {
public:
    std::unique_ptr<Instance> me;
    mx::RangeSource *src = nullptr;
    qint64 size = 0, next = 0, received = 0;
    int pending = 0;
    ~OvlDown() override
    {
        if (src) {
            src->close();
            delete src;
        }
    }
    qint64 got() override { return received; }
    void pump()
    {
        if (src->state() != mx::RangeSource::Ready && src->state() != mx::RangeSource::Busy) return;
        while (pending < src->maxPendingRequests()) {
            if (next >= size) next = 0;   // round and round
            const qint64 len = qMin(src->preferredRequestSize(), size - next);
            ++pending;
            const qint64 off = next;
            next += len;
            src->request(off, len);
        }
    }
};

class OvlSide : public Side {
public:
    ~OvlSide() override
    {
        downs.clear();
        up.reset();
    }
    const char *name() const override { return "OctoMX network"; }
    mx::Settings *settings() override { return &up->settings; }
    bool start(mx::RateLimiter *lim, const QString &, int nSlots) override
    {
        up = std::make_unique<Instance>(QStringLiteral("Bob"));
        mx::PluginContext ctx;
        ctx.settings = &up->settings;
        ctx.library = &up->library;
        ctx.limiter = lim;
        ctx.profileDir = up->profile;
        ctx.dataDir = up->profile + QStringLiteral("/overlay");
        ctx.screenName = QStringLiteral("Bob");
        up->plugin->init(ctx);
        up->settings.setValue(QString(mx::keys::transfers::MaxUploads), nSlots);
        mx::ovl::OverlayPlugin::TestOptions o;
        o.dht = o.mdns = o.reconnect = o.pex = false;
        o.listenPort = 0;
        up->plugin->setTestOptions(o);
        up->start();
        file = up->library.addGenerated(up->profile, QStringLiteral("big-64MB.bin"), 64LL * 1024 * 1024, 4242);
        up->setShared();
        return up->plugin->listenPort() != 0;
    }
    Down *add(const DownOpts &o) override
    {
        if (o.exempt || o.slowBps) return nullptr;   // not here
        auto d = std::make_unique<OvlDown>();
        d->me = std::make_unique<Instance>(QStringLiteral("Dl%1").arg(downs.size()));
        mx::ovl::OverlayPlugin::TestOptions to;
        to.dht = to.mdns = to.reconnect = to.pex = false;
        to.listenPort = 0;
        d->me->plugin->setTestOptions(to);
        d->me->start();
        if (!link(*up, *d->me)) return nullptr;
        mx::FileHashes h;
        h.sha1 = file.hashes.sha1;
        mx::SearchSource s;
        s.net = mx::Net::Overlay;
        s.user = up->me();
        s.extra.insert(QStringLiteral("node"), up->plugin->nodeId());
        d->size = file.size;
        d->src = d->me->plugin->openSource(QStringLiteral("dl-limit-%1").arg(downs.size()), h, file.size, s);
        if (!d->src) return nullptr;
        OvlDown *x = d.get();
        QObject::connect(d->src, &mx::RangeSource::data, x, [x](qint64, const QByteArray &b) { x->received += b.size(); });
        QObject::connect(d->src, &mx::RangeSource::requestFinished, x, [x](qint64, qint64, bool, const QString &) { --x->pending; x->pump(); });
        QObject::connect(d->src, &mx::RangeSource::stateChanged, x, [x] { x->pump(); });
        d->src->open();
        downs.push_back(std::move(d));
        return x;
    }

    std::unique_ptr<Instance> up;
    mx::SharedFile file;
    std::vector<std::unique_ptr<OvlDown>> downs;
};

} // namespace

std::unique_ptr<Side> makeOverlay() { return std::make_unique<OvlSide>(); }

} // namespace uplimit

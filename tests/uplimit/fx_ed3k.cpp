// SPDX-License-Identifier: GPL-3.0-or-later
// [limit-616] ed3k: the plugin as uploader, a downloader spoken to frame by frame over its own node (as RawDown of
// tests/ed3k/tst_ed3k_queue.cpp), keeping 16 blocks asked
#include "uplimit_fixture.h"

#include "../ed3k/ed3k_test_util.h"

#include <QtCore/QFile>
#include <QtCore/QTimer>

#include <vector>

namespace uplimit {
namespace {

class QuicDown : public QObject, public uplimit::Down {
public:
    std::unique_ptr<Node> n;
    QPointer<QuicConn> c;
    QPointer<QuicStream> q;
    FrameReader r;
    qint64 received = 0, blockLeft = 0, fileSize = 0;
    int rank = -1, asked = 0, whole = 0;
    qint64 got() override { return received; }
    bool connectTo(Node *up)
    {
        Node::Options o;
        o.network = kNet;
        n = std::make_unique<Node>(Identity::generate(), o);
        auto *s = new QUdpSocket;
        if (!s->bind(QHostAddress::LocalHost, 0)) return false;
        n->start(s);
        const auto over = std::make_shared<bool>(false);
        n->reach(PeerAddr{up->id(), up->adopted(), {}}, [this, over](QuicConn *x) { c = x; *over = true; });
        (void)QTest::qWaitFor([over] { return *over; }, 30000);
        return bool(c);
    }
    void open(const QByteArray &root, qint64 size)
    {
        fileSize = size;
        q = c->openStream();
        QObject::connect(q, &QuicStream::readyRead, this, [this] { take(); });
        FileRequestMsg m;
        m.root = root;
        q->write(frame(Msg::FileRequest, m.encode()));
    }
    void take()
    {
        r.feed(q->readAll());
        for (;;) {
            if (blockLeft > 0) {
                const QByteArray raw = r.takeRaw(blockLeft);
                received += raw.size();
                blockLeft -= raw.size();
                if (blockLeft > 0) return;
                ++whole;
            }
            int t = 0;
            QByteArray body;
            if (r.next(&t, &body) != FrameReader::Frame) break;
            if (t == int(Msg::Block)) {
                BlockMsg b;
                if (b.parse(body)) blockLeft = qint64(b.size);
            } else if (t == int(Msg::FileStatus)) {
                FileStatusMsg f;
                if (f.parse(body) && f.rank) rank = int(*f.rank);
            }
        }
        feed();
    }
    void feed()
    {
        if (rank != 0) return;
        const int blocks = int(fileSize / kBlock);
        BlockRequestMsg m;
        while (asked - whole < 16) {
            m.offset << quint64(asked % blocks) * quint64(kBlock);
            m.length << quint64(kBlock);
            ++asked;
        }
        if (!m.offset.isEmpty()) q->write(frame(Msg::BlockRequest, m.encode()));
    }
};

class Ed3kSide : public uplimit::Side {
public:
    ~Ed3kSide() override
    {
        downs.clear();
        a.reset();
    }
    const char *name() const override { return "ed3k"; }
    mx::Settings *settings() override { return nullptr; }
    bool start(mx::RateLimiter *lim, const QString &, int) override
    {
        a = std::make_unique<User>();
        a->limiter = lim;
        a->make();
        constexpr int kBlocks = 160;   // 40 MiB
        const QByteArray content = randomBytes(kBlocks * int(kBlock));
        size = content.size();
        a->p->setSharedFiles({a->lib.add("debian-test.iso", content)});
        a->p->start();
        root = mx::hash::Blake3::hash(content);
        return QTest::qWaitFor([&] { return QFile::exists(a->dir.filePath("ed3k/trees/" + root.toHex())); }, 20000);
    }
    uplimit::Down *add(const uplimit::DownOpts &o) override
    {
        if (o.exempt || o.slowBps) return nullptr;   // not here
        auto x = std::make_unique<QuicDown>();
        if (!x->connectTo(a->p->node())) return nullptr;
        x->open(root, size);
        if (!QTest::qWaitFor([&] { return x->rank == 0; }, 10000)) return nullptr;
        x->feed();
        downs.push_back(std::move(x));
        return downs.back().get();
    }
    std::unique_ptr<User> a;
    QByteArray root;
    qint64 size = 0;
    std::vector<std::unique_ptr<QuicDown>> downs;
};

} // namespace

std::unique_ptr<Side> makeEd3k() { return std::make_unique<Ed3kSide>(); }

} // namespace uplimit

// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k tests: an uploader written here frame by frame, which answers as a test tells it. Only generated data.
#pragma once

#include <QtNetwork/QUdpSocket>
#include <QtTest/QtTest>

#include "ed3k_plugin_impl.h"
#include "ed3k_tree.h"
#include "mxhash/blake3.h"

namespace mx::ed3k::test {

// One zstd frame of the 5.3 profile (no magic number) of RLE blocks: `n` times the byte `c`
QByteArray rleFrame(char c, qint64 n, bool dictionary = false)
{
    QByteArray f;
    f += char(dictionary ? 0xA1 : 0xA0);               // single segment, 4 bytes of content size, maybe a dictionary ID
    if (dictionary) f += char(7);
    for (int i = 0; i < 4; ++i) f += char(n >> (8 * i));
    for (qint64 at = 0; at < n;) {
        const qint64 k = qMin<qint64>(128 * 1024, n - at);
        at += k;
        const quint32 h = (at == n ? 1 : 0) | 1 << 1 | quint32(k) << 3;
        f += char(h);
        f += char(h >> 8);
        f += char(h >> 16);
        f += c;
    }
    return f;
}

// An uploader that answers as a test tells it: queues, sends away, offers slots, holds blocks back.
struct FakeUp {
    std::unique_ptr<Node> n;
    QByteArray content, root;
    HashTree tree;
    int corrupt = -1;                                  // this block goes out damaged
    bool compress = false;                             // blocks of one repeated byte go out as zstd (12.3)
    int wrongPlain = -1, dictionary = -1;              // this block's frame decodes to another length / names a dictionary
    QList<bool> raws;                                  // BlockRequest.raw of every request
    QList<qint64> asked;                               // the blocks asked, in order
    QList<qint64> askedAt;                             // and when each request came (Node::now())
    QList<quint64> badBlocks;                          // offsets of the BadBlock frames received
    bool hold = false;                                 // blocks wait for release()
    QByteArray have;                                   // a partial source: its `have` (4 MiB a bit); empty: all
    bool takeIdle = false;                             // 12.5: a slot with no range asked for 30 s is taken back
    qint64 trickleBlock = -1;                          // this block goes out slowly: its bytes over trickleSecs
    int trickleSecs = 0;                               // (Node::second() each), by the clock: what is due is sent
                                                       // however late the timer of a busy machine fires
    QList<quint64> hashFirsts;                         // HashRequest.first of every request
    QList<quint32> hashCounts;                         // and its count
    qint64 hashMissingFrom = -1;                       // values from this block on not held: NOT_FOUND
    int hashBusy = 0;                                  // so many HashRequests get BUSY (after hashDelay ms with
    quint32 hashRetry = 0;                             // hashMode 3), with this retry_after
    bool trickling = false;                            // blocks asked meanwhile wait for its end
    QList<std::function<void()>> afterTrickle;
    int slotsTaken = 0;
    QList<std::function<void()>> held;
    // the answer to the first FileRequest of a stream; unset: a slot
    std::function<void(Exchange *x, const FileRequestMsg &m)> first;
    QList<FileRequestMsg> requests;                    // every FileRequest, of every stream
    QList<qint64> requestAt;
    QList<QPointer<Exchange>> streams;
    QList<int> errors;                                 // codes of Error frames received
    QPointer<QuicConn> conn;
    int hashRequests = 0;
    int hashMode = 0;                                  // HashRequest: 0 answered, 1 never answered, 2 NOT_FOUND,
                                                       // 3 answered after hashDelay ms, 4 likewise with a wrong value
    int hashDelay = 0;
    QTimer pinger;                                     // FileStatus now and then, while blocks are held back
    explicit FakeUp(const QByteArray &data, const QString &network = QStringLiteral("octomx test")) : content(data)
    {
        Node::Options o;
        o.network = network;
        o.agent = "fake uploader";
        n = std::make_unique<Node>(Identity::generate(), o);
        auto *s = new QUdpSocket;
        if (!s->bind(QHostAddress::LocalHost, 0)) qFatal("no port");
        n->start(s);
        QByteArray values;
        for (qint64 i = 0; i < blockCount(data.size()); ++i)
            values += mx::hash::Blake3::subtreeCv(QByteArrayView(data).sliced(i * kBlock, blockLength(data.size(), i)), quint64(i * (kBlock / 1024)));
        tree = HashTree(values);
        root = mx::hash::Blake3::hash(data);
        n->onFileRequest = [this](Exchange *x, QuicConn *c, const QByteArray &body) {
            conn = c;
            streams << x;
            FileRequestMsg m;
            m.parse(body);
            seen(m);
            serve(x);
            if (first) first(x, m);
            else grant(x, true);
        };
    }
    void seen(const FileRequestMsg &m)
    {
        requests << m;
        requestAt << Node::now();
    }
    PeerAddr addr() const
    {
        PeerAddr a;
        a.id = n->id();
        a.ep = n->adopted();
        return a;
    }
    SearchSource source() const
    {
        SearchSource s;
        s.net = Net::Ed3k;
        s.uri = peerUri(addr());
        return s;
    }
    void status(Exchange *x, bool full, quint32 rank, quint32 recheck)
    {
        FileStatusMsg s;
        if (full) {
            s.size = quint64(content.size());
            s.have = have;
            s.name = "debian-test.iso";
        }
        s.rank = rank;
        s.recheck = recheck;
        x->send(Msg::FileStatus, s.encode());
    }
    void grant(Exchange *x, bool full)
    {
        status(x, full, 0, 0);
        if (!takeIdle) return;
        const QPointer<Exchange> px(x);
        QTimer::singleShot(int(30 * Node::second()), px, [this, px, before = asked.size()] {
            if (!px || !px->stream() || asked.size() != before) return;
            ++slotsTaken;
            status(px, false, 1, 0);
        });
    }
    void sendBlock(const QPointer<Exchange> &x, qint64 b)
    {
        if (!x || !x->stream()) return;
        if (trickling) {
            afterTrickle << [this, x, b] { sendBlock(x, b); };
            return;
        }
        QByteArray d = content.mid(b * kBlock, blockLength(content.size(), b));
        if (b == corrupt) d[7] = char(d[7] ^ 1);
        BlockMsg m;
        m.offset = quint64(b * kBlock);
        if (compress) {
            m.plain = quint32(d.size());
            if (b == wrongPlain) d.chop(1);
            d = rleFrame(d[0], d.size(), b == dictionary);
        }
        m.size = quint32(d.size());
        x->send(Msg::Block, m.encode());
        if (b == trickleBlock && trickleSecs > 0) {
            auto *t = new QTimer(x.data());
            const qint64 span = qMax<qint64>(1, trickleSecs * Node::second());
            auto at = std::make_shared<qint64>(0);
            auto since = std::make_shared<QElapsedTimer>();
            since->start();
            x->holdFrames(true);                       // no frame inside the payload (12.3)
            trickling = true;
            QObject::connect(t, &QTimer::timeout, t, [this, t, x, d, span, at, since] {
                if (!x || !x->stream()) return t->stop();
                const qint64 due = qMin<qint64>(d.size(), d.size() * qMin(since->elapsed(), span) / span);
                if (due > *at) x->stream()->write(d.mid(*at, due - *at));
                *at = qMax(*at, due);
                if (*at >= d.size()) {
                    t->stop();
                    x->holdFrames(false);
                    trickling = false;
                    const auto next = std::exchange(afterTrickle, {});
                    for (const auto &f : next) f();
                }
            });
            t->start(int(qMax<qint64>(1, Node::second() / 10)));
            return;
        }
        x->stream()->write(d);
    }
    void release()
    {
        const auto h = held;
        held.clear();
        for (const auto &f : h) f();
    }
    // the frames after the first FileRequest; `answerFirst`: a stream opened here, the first FileRequest is answered
    void serve(Exchange *x, bool answerFirst = false)
    {
        const QPointer<Exchange> px(x);
        auto pending = std::make_shared<bool>(answerFirst);
        QObject::connect(x->stream(), &QuicStream::readyRead, x, [this, px, pending] {
            if (!px || !px->stream()) return;
            px->reader.feed(px->stream()->readAll());
            int type = 0;
            QByteArray body;
            while (px && px->reader.next(&type, &body) == FrameReader::Frame) {
                if (type == int(Msg::FileRequest)) {
                    FileRequestMsg m;
                    m.parse(body);
                    seen(m);
                    if (*pending) {
                        *pending = false;
                        grant(px, true);
                    }
                } else if (type == int(Msg::BlockRequest)) {
                    BlockRequestMsg m;
                    m.parse(body);
                    raws << m.raw;
                    for (quint64 off : std::as_const(m.offset)) {
                        const qint64 b = qint64(off) / kBlock;
                        asked << b;
                        askedAt << Node::now();
                        if (hold) held << [this, px, b] { sendBlock(px, b); };
                        else sendBlock(px, b);
                    }
                } else if (type == int(Msg::HashRequest)) {
                    HashRequestMsg m;
                    m.parse(body);
                    ++hashRequests;
                    hashFirsts << m.first;
                    hashCounts << m.count;
                    if (hashBusy > 0) {
                        --hashBusy;
                        ErrorMsg e;
                        e.code = Err::Busy;
                        e.retryAfter = hashRetry;
                        QTimer::singleShot(hashMode == 3 ? hashDelay : 0, px, [px, b = e.encode()] { if (px) px->send(Msg::Error, b); });
                        continue;
                    }
                    if (hashMode == 1) continue;
                    if (hashMode == 2 || (hashMissingFrom >= 0 && qint64(m.first + m.count) > hashMissingFrom)) {
                        ErrorMsg e;
                        e.code = Err::NotFound;
                        px->send(Msg::Error, e.encode());       // does not close the stream
                        continue;
                    }
                    HashAnswerMsg a;
                    a.cvs = tree.values(qint64(m.first), m.count);
                    a.proof = tree.proof(qint64(m.first), m.count);
                    if (hashMode == 4) a.cvs[5] = char(a.cvs[5] ^ 1);
                    if (hashMode >= 3) {
                        QTimer::singleShot(hashDelay, px, [px, b = a.encode()] { if (px) px->send(Msg::HashAnswer, b); });
                        continue;
                    }
                    px->send(Msg::HashAnswer, a.encode());
                } else if (type == int(Msg::BadBlock)) {
                    BlockMsg m;
                    if (m.parse(body)) badBlocks << m.offset;
                } else if (type == int(Msg::Error)) {
                    ErrorMsg e;
                    e.parse(body);
                    errors << int(e.code);
                }
            }
        });
    }
    // 12.5: a free slot for the downloader at the other end of `conn`
    Exchange *offer()
    {
        QuicStream *q = conn ? conn->openStream() : nullptr;
        if (!q) return nullptr;
        auto *x = new Exchange(q, q);
        PbWriter w;
        w.bytes(1, root);
        x->send(Msg::SlotOffer, w.out);
        streams << x;
        serve(x, true);
        return x;
    }
};

} // namespace mx::ed3k::test

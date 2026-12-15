// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-47] round 3, the sharing audit's R2.6 step 1: a node that seeds many shared files as torrents keeps answering
// the other nodes of the DHT. libtorrent counts every packet it sends against one budget (dht_upload_rate_limit, 8,000
// bytes a second by default) and drops the queries of other nodes while that budget is spent; its own announces are
// never held back. With 1,200 library seeds each announced every 15 minutes, its own traffic alone could spend it.
//
// The DHT here is a real one in kind: the program's libtorrent session against 512 small DHT nodes of this test, each
// on an address of its own /24 and knowing only part of the others (up to 8 per distance, as a Kademlia routing table
// does), so that an announce walks towards its target over several hops as on the internet. Another node asks the
// program's node one get_peers a second from each of 10 addresses (libtorrent blocks an address that sends more than
// 5 a second). Nothing of this leaves the machine: the test runs itself again in a network namespace of its own
// (unshare -rn) where every address is on its loopback; where such a namespace cannot be made, it is skipped and says
// so. (libtorrent binds a socket to the device of its address: on a dummy interface its packets to the DHT nodes went
// out of that device and were lost.) The DHT and the namespace: fake_dht.h
#include <QtTest/QtTest>

#include "bt_test_util.h"
#include "bt_plugin_impl.h"   // torrentTrace(), dhtCounts()
#include "fake_dht.h"

using namespace bttest;
using namespace dhttest;
using namespace mx;

namespace {

constexpr char kOwnAddr[] = "10.99.0.1";   // the program's node

QString askerAddr(int i) { return QStringLiteral("10.99.0.%1").arg(2 + i); }

// the other node: one get_peers a second from each of its addresses; counts what is answered
class Asker : public QObject {
public:
    qint64 sent = 0, answered = 0, answeredBytes = 0;
    bool start(const QHostAddress &target, quint16 port, int addrs)
    {
        m_target = target;
        m_port = port;
        m_id = randomId();
        for (int i = 0; i < addrs; ++i) {
            auto *s = new QUdpSocket(this);
            if (!s->bind(QHostAddress(askerAddr(i)), 0)) return false;
            connect(s, &QUdpSocket::readyRead, this, [this, s] {
                while (s->hasPendingDatagrams()) {
                    const QByteArray b = s->receiveDatagram().data();
                    lt::error_code ec;
                    const lt::bdecode_node m = lt::bdecode(lt::span<char const>(b.constData(), b.size()), ec);
                    if (!ec && m.type() == lt::bdecode_node::dict_t && m.dict_find_string_value("y") == "r") {
                        ++answered;
                        answeredBytes += b.size();
                    }
                }
            });
            m_socks << s;
        }
        connect(&m_timer, &QTimer::timeout, this, [this] { ask(); });
        m_timer.start(1000 / qMax(1, int(m_socks.size())));
        return true;
    }
    void stop() { m_timer.stop(); }

private:
    void ask()
    {
        QUdpSocket *s = m_socks[int(m_next++ % m_socks.size())];
        lt::entry e(lt::entry::dictionary_t);
        const quint16 tid = quint16(sent);
        e["t"] = std::string{char(tid >> 8), char(tid)};
        e["y"] = "q";
        e["q"] = "get_peers";
        e["a"]["id"] = m_id.toStdString();
        e["a"]["info_hash"] = randomId().toStdString();
        s->writeDatagram(encode(e), m_target, m_port);
        ++sent;
    }
    QList<QUdpSocket *> m_socks;
    QTimer m_timer;
    QHostAddress m_target;
    quint16 m_port = 0;
    QByteArray m_id;
    quint64 m_next = 0;
};

QList<SharedFile> makeLibrary(const QString &dir, int n)
{
    QDir().mkpath(dir);
    const QByteArray salt = QByteArray::number(QRandomGenerator::global()->generate64(), 16);
    QList<SharedFile> out;
    for (int i = 0; i < n; ++i) {
        const QString path = QStringLiteral("%1/file%2.bin").arg(dir).arg(i, 5, 10, QLatin1Char('0'));
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return {};
        f.write(QByteArray(4000, char(i & 0xff)) + QByteArray::number(i) + salt);
        f.close();
        SharedFile s;
        s.path = path;
        s.name = QFileInfo(path).fileName();
        s.size = QFileInfo(path).size();
        out << s;
    }
    return out;
}


} // namespace

class TstBtDht : public QObject {
    Q_OBJECT
private slots:
    void librarySeedsLeaveRoomForAnswers();
};

void TstBtDht::librarySeedsLeaveRoomForAnswers()
{
    if (!inNamespace()) {
        QString skip;
        int rc = -1;
        if (!runInNamespace("librarySeedsLeaveRoomForAnswers", &skip, &rc)) QSKIP(qPrintable(skip));
        QVERIFY2(rc == 0, "the run in its own network namespace failed (its lines above)");
        return;
    }
    const int n = qEnvironmentVariableIntValue("MX_BT_DHT_SEEDS") > 0 ? qEnvironmentVariableIntValue("MX_BT_DHT_SEEDS") : 1200;
    const int windowS = qEnvironmentVariableIntValue("MX_BT_DHT_WINDOW") > 0 ? qEnvironmentVariableIntValue("MX_BT_DHT_WINDOW") : 60;
    FakeDht dht;
    QVERIFY2(dht.start(512), "the DHT nodes could not bind their addresses");
    const QString root = freshDir(QStringLiteral("dht-budget"));
    const QList<SharedFile> lib = makeLibrary(root + QStringLiteral("/lib"), n);
    QCOMPARE(int(lib.size()), n);
    const QString mine = root + QStringLiteral("/dl/mine.bin");
    makeFile(mine, 300000, 11);

    Node a(root + QStringLiteral("/a"));
    a.settings.setValue(QString(keys::bt::SeedLibrary), true);
    a.create();
    a.settings.setValue(QString(keys::connection::BindInterface), QString::fromLatin1(kOwnAddr));
    a.settings.setValue(QString(keys::bt::Dht), true);
    a.settings.setValue(QString(keys::bt::DhtBootstrapNodes), dht.bootstrap(8));
    QVERIFY(a.start());
    auto *bt = dynamic_cast<bt::BtPlugin *>(a.plugin.get());
    QVERIFY(bt);
    const bool found = QTest::qWaitFor([&] { return a.plugin->status().peers >= 8; }, 60000);
    qInfo("the DHT nodes were asked: %lld ping, %lld find_node, %lld get_peers; the program knows %d nodes",
          static_cast<long long>(dht.pings), static_cast<long long>(dht.findNodes), static_cast<long long>(dht.getPeers), a.plugin->status().peers);
    QVERIFY2(found, "the program's DHT found no nodes");
    a.plugin->setSharedFiles(lib);
    QVERIFY(QTest::qWaitFor([&] { return a.seeded.size() >= n; }, 240000));
    qInfo("%d library seeds added; the DHT knows %d nodes", n, a.plugin->status().peers);

    Asker other;
    QVERIFY(other.start(QHostAddress(QString::fromLatin1(kOwnAddr)), quint16(a.plugin->status().listenPort), 10));
    QTest::qWait(5000);   // the first answers settle

    // the user's own torrent, added while the library seeds take their turns: announced at once
    QString err;
    const QString own = a.be->addTorrent(QString(), makeTorrent(mine, 0), root + QStringLiteral("/dl"), false, {}, &err);
    QVERIFY2(!own.isEmpty(), qPrintable(err));
    const qint64 ownAddedMs = dht.clock.elapsed();
    const QByteArray ownKey = QByteArray::fromHex(own.toLatin1());

    const DhtCounts c0 = bt->dhtCounts();
    const qint64 sent0 = other.sent, answered0 = other.answered, ann0 = dht.announcePeers, gp0 = dht.getPeers;
    const qint64 answeredBytes0 = other.answeredBytes;
    const QHash<QByteArray, int> times0 = dht.announcedTimes;
    QElapsedTimer w;
    w.start();
    while (w.elapsed() < windowS * 1000)
        QTest::qWait(200);
    const qint64 ownMs = dht.firstAnnounce.contains(ownKey) ? dht.firstAnnounce.value(ownKey) - ownAddedMs : -1;
    QTest::qWait(1500);   // answers on their way
    other.stop();
    QTest::qWait(1500);
    const DhtCounts c1 = bt->dhtCounts();
    const double secs = w.elapsed() / 1000.0;
    const qint64 sent = other.sent - sent0, answered = other.answered - answered0;
    int libAnnounced = 0;   // library seeds announced in the window
    for (auto it = dht.announcedTimes.constBegin(); it != dht.announcedTimes.constEnd(); ++it)
        if (it.value() > times0.value(it.key())) ++libAnnounced;
    if (dht.announcedTimes.value(ownKey) > times0.value(ownKey)) --libAnnounced;
    const double outBps = (c1.bytesOut - c0.bytesOut) / secs;
    const double ownOut = double(c1.bytesOut - c0.bytesOut) - double(other.answeredBytes - answeredBytes0);   // without the answers
    const qint64 dropped = c1.queriesDropped - c0.queriesDropped, msgIn = c1.messagesIn - c0.messagesIn;
    qInfo("%d library seeds, %.0f s: %d of them announced (%.1f a minute), %lld get_peers and %lld announce_peer sent, "
          "DHT out %.0f B/s, of it %.0f B/s its own queries (%.0f B an announce), send budget %d B/s",
          n, secs, libAnnounced, libAnnounced * 60.0 / secs, static_cast<long long>(dht.getPeers - gp0),
          static_cast<long long>(dht.announcePeers - ann0), outBps, ownOut / secs, libAnnounced > 0 ? ownOut / libAnnounced : 0.0,
          c1.sendBudgetBps);
    qInfo("the other node: %lld of %lld get_peers answered (%.1f %% unanswered); libtorrent dropped %lld of %lld DHT messages in",
          static_cast<long long>(answered), static_cast<long long>(sent), sent > 0 ? 100.0 * (sent - answered) / sent : 0.0,
          static_cast<long long>(dropped), static_cast<long long>(msgIn));
    qInfo("the user's own torrent: its first announce_peer came %lld ms after it was added", static_cast<long long>(ownMs));

    QVERIFY(sent >= windowS * 9);
    // the defect: other nodes' queries left without an answer while the library is announced
    QVERIFY2(answered >= sent * 99 / 100, qPrintable(QStringLiteral("%1 of %2 answered").arg(answered).arg(sent)));
    QVERIFY2(dropped <= sent / 100, qPrintable(QString::number(dropped)));
    // the user's own torrent is never behind the library
    QVERIFY2(ownMs >= 0 && ownMs < 10000, qPrintable(QString::number(ownMs)));
    // the library takes turns: at most 30 announces a minute (one every 2 s; 1 more for where the window falls)
    QVERIFY2(libAnnounced <= int(secs / 2) + 1, qPrintable(QString::number(libAnnounced)));
    QCOMPARE(c1.librarySeeds, n);
    QVERIFY2(c1.sendBudgetBps >= 8000 + 30 * 8000 / 60, qPrintable(QString::number(c1.sendBudgetBps)));
    // each seed's trace says when it was announced last and when its next turn comes
    int due = 0, last = 0;
    for (const QString &id : std::as_const(a.seeded)) {
        const TorrentTrace tr = bt->torrentTrace(id);
        due += tr.libDueMs > 0;
        last += tr.libAnnouncedMs > 0 && tr.libDueMs > tr.libAnnouncedMs;
    }
    qInfo("traces: %d seeds with their next turn, %d announced with it", due, last);
    QCOMPARE(due, n);
    QVERIFY2(last >= libAnnounced, qPrintable(QStringLiteral("%1 %2").arg(last).arg(libAnnounced)));
}

QTEST_GUILESS_MAIN(TstBtDht)
#include "tst_bt_dht.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-47] round 3: a DHT of this test's own (512 small nodes) and the network namespace a test runs itself in to use
// it: tst_bt_dht (the send budget of library seeds) and tests/engine tst_engine_btlink (a torrent found on the OctoMX
// network). Nothing of it leaves the machine: every address is on the loopback of a namespace made by unshare -rn.
#pragma once

#include <QtCore/QCoreApplication>
#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QProcess>
#include <QtCore/QRandomGenerator>
#include <QtCore/QSet>
#include <QtCore/QStandardPaths>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QNetworkDatagram>
#include <QtNetwork/QUdpSocket>

#include <libtorrent/bdecode.hpp>
#include <libtorrent/bencode.hpp>
#include <libtorrent/entry.hpp>

#include <algorithm>
#include <cstdio>
#include <random>

namespace dhttest {

// the shell that makes the namespace: the program's address and the 10 asking addresses beside it, the DHT nodes'
// 10.100.0.0/15 local as a whole (each node binds one address of it)
inline const char *kNetnsScript =
    "ip link set lo up && for i in 1 2 3 4 5 6 7 8 9 10 11; do ip addr add 10.99.0.$i/32 dev lo || exit 1; done "
    "&& ip route add local 10.100.0.0/15 dev lo && exec \"$0\" \"$@\"";


inline QByteArray randomId()
{
    QByteArray b(20, '\0');
    for (char &c : b) c = char(QRandomGenerator::global()->generate());
    return b;
}

inline int prefixLen(const QByteArray &a, const QByteArray &b)
{
    for (int i = 0; i < 20; ++i) {
        const quint8 x = quint8(a[i]) ^ quint8(b[i]);
        if (x) return i * 8 + qCountLeadingZeroBits(x);
    }
    return 160;
}

inline bool closer(const QByteArray &a, const QByteArray &b, const QByteArray &target)   // a nearer target than b
{
    for (int i = 0; i < 20; ++i) {
        const quint8 x = quint8(a[i]) ^ quint8(target[i]), y = quint8(b[i]) ^ quint8(target[i]);
        if (x != y) return x < y;
    }
    return false;
}

inline std::string compact(const QHostAddress &a, quint16 port)
{
    const quint32 ip = a.toIPv4Address();
    const char b[6] = {char(ip >> 24), char(ip >> 16), char(ip >> 8), char(ip), char(port >> 8), char(port)};
    return std::string(b, 6);
}

inline QByteArray encode(const lt::entry &e)
{
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), e);
    return QByteArray(out.data(), int(out.size()));
}

// 512 DHT nodes that answer ping, find_node, get_peers (with the peers announced to them) and announce_peer
class FakeDht : public QObject {
public:
    struct N {
        QByteArray id;
        QHostAddress addr;
        QUdpSocket *s = nullptr;
        std::vector<int> known;
    };
    std::vector<N> nodes;
    QHash<QByteArray, QSet<QPair<quint32, quint16>>> peers;   // info hash -> who announced it
    QHash<QByteArray, int> announcedTimes;                    // info hash -> announce_peer messages
    QHash<QByteArray, qint64> firstAnnounce;                  // info hash -> clock.elapsed() of its first announce_peer
    QElapsedTimer clock;
    qint64 getPeers = 0, announcePeers = 0, findNodes = 0, pings = 0, raw = 0, bad = 0;

    bool start(int n)
    {
        clock.start();
        for (int i = 0; i < n; ++i) {
            N x;
            x.id = randomId();
            x.addr = QHostAddress(QStringLiteral("10.%1.%2.1").arg(100 + i / 256).arg(i % 256));
            x.s = new QUdpSocket(this);
            if (!x.s->bind(x.addr, 6881)) return false;
            connect(x.s, &QUdpSocket::readyRead, this, [this, i] { read(i); });
            nodes.push_back(x);
        }
        std::mt19937 rng(7);
        for (int i = 0; i < n; ++i) {
            std::vector<int> order(n);
            for (int j = 0; j < n; ++j) order[size_t(j)] = j;
            std::shuffle(order.begin(), order.end(), rng);
            int per[161] = {};
            for (int j : order) {
                if (j == i) continue;
                const int b = prefixLen(nodes[size_t(i)].id, nodes[size_t(j)].id);
                if (per[b] < 8) { ++per[b]; nodes[size_t(i)].known.push_back(j); }
            }
        }
        return true;
    }
    QStringList bootstrap(int n) const
    {
        QStringList out;
        for (int i = 0; i < n && i < int(nodes.size()); ++i) out << QStringLiteral("%1:6881").arg(nodes[size_t(i)].addr.toString());
        return out;
    }

private:
    std::string closest(int i, const QByteArray &target) const
    {
        std::vector<int> k = nodes[size_t(i)].known;
        std::sort(k.begin(), k.end(), [&](int a, int b) { return closer(nodes[size_t(a)].id, nodes[size_t(b)].id, target); });
        std::string out;
        for (size_t j = 0; j < k.size() && j < 8; ++j)
            out += nodes[size_t(k[j])].id.toStdString() + compact(nodes[size_t(k[j])].addr, 6881);
        return out;
    }
    void read(int i)
    {
        N &me = nodes[size_t(i)];
        while (me.s->hasPendingDatagrams()) {
            const QNetworkDatagram d = me.s->receiveDatagram();
            const QByteArray buf = d.data();
            ++raw;
            lt::error_code ec;
            const lt::bdecode_node m = lt::bdecode(lt::span<char const>(buf.constData(), buf.size()), ec);
            if (ec || m.type() != lt::bdecode_node::dict_t || m.dict_find_string_value("y") != "q") { ++bad; continue; }
            const std::string q(m.dict_find_string_value("q"));
            const lt::bdecode_node a = m.dict_find_dict("a");
            lt::entry e(lt::entry::dictionary_t);
            e["t"] = std::string(m.dict_find_string_value("t"));
            e["y"] = "r";
            lt::entry &r = e["r"];
            r["id"] = me.id.toStdString();
            if (q == "ping") {
                ++pings;
            } else if (q == "find_node") {
                ++findNodes;
                const auto t = a.dict_find_string_value("target");
                r["nodes"] = closest(i, QByteArray(t.data(), int(t.size())));
            } else if (q == "get_peers") {
                ++getPeers;
                const auto ih = a.dict_find_string_value("info_hash");
                const QByteArray key(ih.data(), int(ih.size()));
                r["nodes"] = closest(i, key);
                r["token"] = "tk";
                const auto it = peers.constFind(key);
                if (it != peers.constEnd() && !it->isEmpty()) {
                    lt::entry::list_type vals;
                    for (const auto &p : *it) vals.emplace_back(compact(QHostAddress(p.first), p.second));
                    r["values"] = vals;
                }
            } else if (q == "announce_peer") {
                ++announcePeers;
                const auto ih = a.dict_find_string_value("info_hash");
                const QByteArray key(ih.data(), int(ih.size()));
                const quint16 port = a.dict_find_int_value("implied_port", 0) ? d.senderPort() : quint16(a.dict_find_int_value("port", 0));
                peers[key].insert({d.senderAddress().toIPv4Address(), port});
                ++announcedTimes[key];
                if (!firstAnnounce.contains(key)) firstAnnounce.insert(key, clock.elapsed());
            } else {
                continue;
            }
            me.s->writeDatagram(encode(e), d.senderAddress(), quint16(d.senderPort()));
        }
    }
};

// runs this function again in a network namespace of its own; false: skipped (why in *skip)
inline bool runInNamespace(const char *function, QString *skip, int *rc)
{
    const QString unshare = QStandardPaths::findExecutable(QStringLiteral("unshare"));
    if (unshare.isEmpty()) { *skip = QStringLiteral("no unshare on this system"); return false; }
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("MX_BT_DHT_NETNS"), QStringLiteral("1"));
    p.setProcessEnvironment(env);
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(unshare, {QStringLiteral("-rn"), QStringLiteral("sh"), QStringLiteral("-c"), QLatin1String(kNetnsScript),
                      QCoreApplication::applicationFilePath(), QLatin1String(function), QStringLiteral("-maxwarnings"), QStringLiteral("0")});
    if (!p.waitForStarted(10000)) { *skip = QStringLiteral("unshare did not start"); return false; }
    QByteArray all;
    while (!p.waitForFinished(1000)) {
        const QByteArray b = p.readAll();
        all += b;
        fputs(b.constData(), stdout);
        fflush(stdout);
        if (p.state() == QProcess::NotRunning) break;
    }
    const QByteArray rest = p.readAll();
    all += rest;
    fputs(rest.constData(), stdout);
    if (!all.contains("Start testing of") && (all.contains("unshare:") || all.contains("Operation not permitted") || all.contains("RTNETLINK"))) {
        *skip = QStringLiteral("a network namespace cannot be made here: ") + QString::fromLocal8Bit(all.trimmed().left(300));
        return false;
    }
    *rc = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
    return true;
}

inline bool inNamespace() { return qEnvironmentVariableIntValue("MX_BT_DHT_NETNS") == 1; }

} // namespace dhttest

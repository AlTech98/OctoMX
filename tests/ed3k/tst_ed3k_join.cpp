// SPDX-License-Identifier: GPL-3.0-or-later
// [ed3k-12] the first contact of a fresh profile (ed3k bootstrap.md 1): the node list that comes with OctoMX, eD2k
// peers whose user hash is derived from an ed3k node ID (Protocol.md 14), node lists fetched from a source the user
// accepted, and the defaults of 6.02. All on this computer, in a named test network; the HTTPS server is a local one
// with a certificate made here. Only generated data.
#include "ed3k_fake_up.h"
#include "ed3k_fetch.h"
#include "ed3k_words.h"
#include "ed3k_test_util.h"
#include "ed2k_plugin.h"

#include "core/download_request.h"
#include "core/json_settings.h"
#include "core/network_manager.h"
#include "mx/ed3k_links.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"
#include "mxhash/blake3.h"

#include <QtNetwork/QSslKey>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QSslSocket>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {

quint16 freeUdpPort()                                         // [small-611]
{
    QUdpSocket s;
    return s.bind(QHostAddress::LocalHost, 0) ? s.localPort() : 0;
}

// a node list file (bootstrap.md 2) of the test network, naming `nodes`, signed by `id`; of the public network
// (network empty) without the network field, as the built-in list
QByteArray nodeList(const QList<Contact> &nodes, const std::shared_ptr<Identity> &id, qint64 created,
                    const QString &network = kNet)
{
    PbWriter b, f, g;
    b.num(1, quint64(created));
    b.bytes(2, packContacts(nodes, false));
    if (!netIdOf(network).isEmpty()) b.bytes(5, H("ed3k v1 nodes net", netIdOf(network), 16));
    g.num(1, 1);
    g.bytes(2, id->sign("ed3k v1 nodes" + b.out));
    f.bytes(1, b.out);
    f.bytes(2, id->publicKey());
    f.alwaysBytes(3, g.out);
    return "ed3knod\1" + f.out;
}

std::unique_ptr<Node> testNode(bool router, bool index = false)
{
    Node::Options o;
    o.network = kNet;
    o.router = router;
    o.indexNode = index;
    o.storeNeedsContacts = 1;
    auto n = std::make_unique<Node>(Identity::generate(), o);
    auto *s = new QUdpSocket;
    if (!s->bind(QHostAddress::LocalHost, 0)) qFatal("no port");
    n->start(s);
    return n;
}

Contact contactOf(const Node &n) { return {n.id(), n.adopted()}; }

// a certificate for "localhost", made here, trusted by the fetch as its own authority
struct TestCert {
    QSslCertificate cert;                                  // for the client side (NodeListFetch::s_caForTests)
    EVP_PKEY *pkey = nullptr;                              // for the server side (OpenSSL)
    X509 *x = nullptr;
    TestCert(const TestCert &) = delete;
    TestCert &operator=(const TestCert &) = delete;
    ~TestCert()
    {
        X509_free(x);
        EVP_PKEY_free(pkey);
    }
    TestCert()
    {
        pkey = EVP_RSA_gen(2048);
        x = X509_new();
        X509_set_version(x, 2);
        ASN1_INTEGER_set(X509_get_serialNumber(x), 7);
        X509_gmtime_adj(X509_getm_notBefore(x), -86400L);
        X509_gmtime_adj(X509_getm_notAfter(x), 86400L);
        X509_set_pubkey(x, pkey);
        X509_NAME *n = X509_get_subject_name(x);
        X509_NAME_add_entry_by_txt(n, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char *>("localhost"), -1, -1, 0);
        X509_set_issuer_name(x, n);
        X509V3_CTX ctx;
        X509V3_set_ctx_nodb(&ctx);
        X509V3_set_ctx(&ctx, x, x, nullptr, nullptr, 0);
        static const char *const exts[][2] = {{"subjectAltName", "DNS:localhost"}, {"basicConstraints", "critical,CA:TRUE"}};
        for (const auto &e : exts) {
            X509_EXTENSION *ext = X509V3_EXT_conf(nullptr, &ctx, e[0], e[1]);
            X509_add_ext(x, ext, -1);
            X509_EXTENSION_free(ext);
        }
        X509_sign(x, pkey, EVP_sha256());
        BIO *b = BIO_new(BIO_s_mem());
        PEM_write_bio_X509(b, x);
        char *p = nullptr;
        long len = BIO_get_mem_data(b, &p);
        cert = QSslCertificate(QByteArray(p, int(len)));
        BIO_free(b);
    }
};

// a TCP server that counts every connection it accepts, TLS or not
struct CountingTcpServer : QTcpServer {
    int accepted = 0;
    void incomingConnection(qintptr handle) override
    {
        ++accepted;
        QTcpServer::incomingConnection(handle);
    }
};

// An HTTPS server on this computer: answers every request with `status`, `body` and, for a redirect, `location`.
// [ed3k-12] Mac round 3: its TLS is OpenSSL's (memory BIOs over a QTcpSocket), not Qt's TLS backend: Qt's native
// backends (Secure Transport, Schannel) did not take a key given from memory in server mode ("network error 6" on
// macOS, "Failed to load certificate chain" under wine). The client is the program's own fetch with the platform's
// backend, so these tests prove the fetch on each platform where the probe of initTestCase passes
struct HttpsServer {
    CountingTcpServer s;
    SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
    int handshakes = 0, requests = 0, status = 200;        // handshakes: connections whose TLS handshake began
    QByteArray body, location, lastRequest;
    HttpsServer(const HttpsServer &) = delete;
    HttpsServer &operator=(const HttpsServer &) = delete;
    ~HttpsServer()
    {
        s.close();
        for (QTcpSocket *t : s.findChildren<QTcpSocket *>()) delete t;   // their SSL objects go with them
        SSL_CTX_free(ctx);
    }
    explicit HttpsServer(const TestCert &c)
    {
        if (!ctx || SSL_CTX_use_certificate(ctx, c.x) != 1 || SSL_CTX_use_PrivateKey(ctx, c.pkey) != 1) qFatal("no TLS server");
        QObject::connect(&s, &QTcpServer::pendingConnectionAvailable, &s, [this] {
            while (QTcpSocket *t = s.nextPendingConnection()) serve(t);
        });
        if (!s.listen(QHostAddress::LocalHost, 0)) qFatal("no port");
    }
    void serve(QTcpSocket *t)
    {
        struct Tls : QObject {
            SSL *ssl = nullptr;
            BIO *in = BIO_new(BIO_s_mem()), *out = BIO_new(BIO_s_mem());
            QByteArray buf;
            bool started = false, answered = false;
            ~Tls() override { SSL_free(ssl); }                  // frees the two BIOs too
        };
        auto *tls = new Tls;
        tls->setParent(t);
        tls->ssl = SSL_new(ctx);
        SSL_set_bio(tls->ssl, tls->in, tls->out);
        SSL_set_accept_state(tls->ssl);
        const auto flush = [t, tls] {
            char b[16384];
            int n;
            while ((n = BIO_read(tls->out, b, int(sizeof b))) > 0) t->write(b, n);
        };
        QObject::connect(t, &QIODevice::readyRead, t, [this, t, tls, flush] {
            const QByteArray d = t->readAll();
            if (!tls->started) {
                tls->started = true;
                ++handshakes;
            }
            BIO_write(tls->in, d.constData(), int(d.size()));
            char b[16384];
            int n;
            while ((n = SSL_read(tls->ssl, b, int(sizeof b))) > 0) tls->buf.append(b, n);   // drives the handshake
            flush();
            if (tls->answered || !tls->buf.contains("\r\n\r\n")) return;
            tls->answered = true;
            ++requests;
            lastRequest = tls->buf;
            QByteArray r = "HTTP/1.1 " + QByteArray::number(status) + (status == 200 ? " OK" : " Moved") + "\r\n";
            if (!location.isEmpty()) r += "Location: " + location + "\r\n";
            r += "Content-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            if (SSL_write(tls->ssl, r.constData(), int(r.size())) != int(r.size())) qWarning("test server: TLS write failed");
            SSL_shutdown(tls->ssl);
            flush();
            t->disconnectFromHost();
        });
        QObject::connect(t, &QAbstractSocket::disconnected, t, &QObject::deleteLater);
    }
    QString url(const QString &host = QStringLiteral("localhost")) const
    {
        return QStringLiteral("https://%1:%2/nodes.ed3knod").arg(host).arg(s.serverPort());
    }
};

} // namespace

// shared files on the disk, with the library's gate (mx/hash_gate.h)
class DiskLibrary : public LibraryAccess {
public:
    QList<SharedFile> files;
    std::shared_ptr<HashGate> gate = std::make_shared<HashGate>();
    SharedFile add(const QString &path, qint64 size, quint32 seed)
    {
        QFile out(path);
        if (!out.open(QIODevice::WriteOnly)) return {};
        QCryptographicHash sha1(QCryptographicHash::Sha1);
        QRandomGenerator g(seed);
        QByteArray chunk(1 << 20, Qt::Uninitialized);
        for (qint64 at = 0; at < size; at += chunk.size()) {
            const qsizetype n = qsizetype(qMin<qint64>(chunk.size(), size - at));
            g.fillRange(reinterpret_cast<quint32 *>(chunk.data()), chunk.size() / 4);
            out.write(chunk.constData(), n);
            sha1.addData(QByteArrayView(chunk).first(n));
        }
        out.close();
        SharedFile f;
        f.path = path;
        f.name = QFileInfo(path).fileName();
        f.size = size;
        f.hashed = true;
        f.hashes.sha1 = sha1.result();
        files << f;
        return f;
    }
    QList<SharedFile> sharedFiles() const override { return files; }
    bool findByHash(const FileHashes &h, SharedFile *out) const override
    {
        for (const SharedFile &f : files)
            if (f.hashes.sha1 == h.sha1) return (*out = f, true);
        return false;
    }
    QByteArray read(const FileHashes &, qint64, qint64) override { return {}; }
    QList<QByteArray> ed2kPartHashes(const FileHashes &) const override { return {}; }
    std::shared_ptr<HashGate> hashGate() const override { return gate; }
};

// why the fetch cannot be tested here (empty: it can); set by initTestCase's probe
QString s_noTls;

class TstEd3kJoin : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        NodeListFetch::s_loopbackForTests = true;
        QVERIFY(QSslSocket::supportsSsl());
        // [ed3k-12] Mac round 3: can this platform's TLS backend, configured as the fetch is in the tests (its default
        // configuration and the test's authority), finish a handshake with the test's server? If not, every row that
        // needs the server is skipped with the reason, instead of passing by accident
        TestCert cert;
        HttpsServer web(cert);
        QSslSocket probe;
        QSslConfiguration c = QSslConfiguration::defaultConfiguration();
        c.addCaCertificates({cert.cert});
        probe.setSslConfiguration(c);
        probe.connectToHostEncrypted(QStringLiteral("localhost"), web.s.serverPort());
        const bool ok = QTest::qWaitFor([&] { return probe.isEncrypted() || probe.state() == QAbstractSocket::UnconnectedState; }, 15000)
                        && probe.isEncrypted();
        const QString backend = QSslSocket::activeBackend();
        if (qEnvironmentVariableIsSet("ED3K_TEST_TLS_PROBE_FAIL"))   // the test's own seam: the skips below, proven
            s_noTls = QStringLiteral("the TLS backend %1 cannot serve the test's certificate: forced by ED3K_TEST_TLS_PROBE_FAIL: "
                                     "the fetch is not tested here").arg(backend);
        else if (!ok)
            s_noTls = QStringLiteral("the TLS backend %1 cannot serve the test's certificate: %2 (%3): the fetch is not tested here")
                          .arg(backend, probe.errorString(), QString::number(int(probe.error())));
        qInfo("TLS backend %s, %s: %s", qPrintable(backend), qPrintable(QSslSocket::sslLibraryVersionString()),
              s_noTls.isEmpty() ? "the handshake with the test's server works" : qPrintable(s_noTls));
        probe.abort();
    }
    void init() { Ed3kPlugin::s_shippedForTests.clear(); }

    // 6.02 turns ed3k on by default: a profile of 6.00 or 6.01 (no ed3k key: those versions had none) gets it on, a
    // value the user stored is kept, and the port follows the eD2k TCP port's number
    void defaultOnAfterTheUpdate()
    {
        struct Case {
            const char *name;
            const char *file;
            bool enabled;
            int port;
        };
        const Case cases[] = {
            {"6.00", "{\n    \"ed2k/tcpPort\": 4662,\n    \"gnutella/enabled\": true,\n    \"bt/listenPort\": 6881\n}\n", true, 0},
            {"6.01", "{\n    \"bt/maxActiveSeeds\": 50,\n    \"bt/maxUploads\": 40,\n    \"ed2k/tcpPort\": 4711\n}\n", true, 0},
            {"off by the user", "{\n    \"ed3k/enabled\": false,\n    \"ed3k/port\": 4680\n}\n", false, 4680},
        };
        QTemporaryDir dir;
        for (const Case &c : cases) {
            const QString path = dir.filePath(QString::fromLatin1(c.name).replace(QLatin1Char(' '), QLatin1Char('-')) + ".json");
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(c.file);
            f.close();
            JsonSettings s(path);
            QVERIFY2(s.load(), c.name);
            QCOMPARE(s.b(keys::ed3k::Enabled), c.enabled);
            QCOMPARE(s.i(keys::ed3k::Port), c.port);
            QVERIFY(s.b(keys::ed3k::SeedFromEd2k));
            QVERIFY(s.b(keys::ed3k::Router));
            QVERIFY(!s.b(keys::ed3k::IndexNode));
            QVERIFY(s.sl(keys::ed3k::NodeSources).isEmpty());
            s.setValue(QStringLiteral("bt/listenPort"), 6882);   // a later save keeps the user's choice, adds nothing
            s.sync();
            QFile g(path);
            QVERIFY(g.open(QIODevice::ReadOnly));
            const QJsonObject o = QJsonDocument::fromJson(g.readAll()).object();
            QCOMPARE(o.contains(QStringLiteral("ed3k/enabled")), !c.enabled);
        }
    }

    // review 2, Low 2: ed3k's UDP number is never one another enabled network of the profile is set to use for UDP,
    // whichever starts first: then 4680, then any. A default profile: eD2k and Kad on UDP 4672, ed3k on 4662
    void portAvoidsOtherNetworks_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<int>("port");
        QTest::newRow("default profile") << "{}" << 4662;
        QTest::newRow("eD2k UDP = its TCP") << "{\"ed2k/udpPort\": 4662}" << 4680;
        QTest::newRow("Kad UDP") << "{\"kad/udpPort\": 4662}" << 4680;
        QTest::newRow("eD2k and Kad off") << "{\"ed2k/udpPort\": 4662, \"ed2k/enabled\": false, \"kad/enabled\": false}" << 4662;
        QTest::newRow("BitTorrent") << "{\"bt/listenPort\": 4662}" << 4680;
        QTest::newRow("BitTorrent, random ports") << "{\"bt/listenPort\": 4662, \"connection/randomizePorts\": true}" << 4662;
        QTest::newRow("Gnutella") << "{\"gnutella/port\": 4662}" << 4680;
        QTest::newRow("Gnutella off") << "{\"gnutella/port\": 4662, \"gnutella/enabled\": false}" << 4662;
        QTest::newRow("OctoMX network") << "{\"connection/tcpPort\": 4662, \"overlay/enabled\": true}" << 4680;
        QTest::newRow("Rats") << "{\"rats/listenPort\": 4662, \"rats/enabled\": true}" << 4680;
        QTest::newRow("Rats DHT") << "{\"rats/dhtPort\": 4662, \"rats/enabled\": true}" << 4680;
        QTest::newRow("4680 taken too") << "{\"ed2k/udpPort\": 4662, \"gnutella/port\": 4680}" << 0;
        QTest::newRow("ed3k port set, taken") << "{\"ed3k/port\": 5000, \"gnutella/port\": 5000}" << 4680;
        QTest::newRow("ed3k port set") << "{\"ed3k/port\": 5000}" << 5000;
        QTest::newRow("eD2k TCP moved") << "{\"ed2k/tcpPort\": 4711}" << 4711;
    }
    void portAvoidsOtherNetworks()
    {
        QFETCH(QString, file);
        QFETCH(int, port);
        QTemporaryDir dir;
        const QString path = dir.filePath("settings.json");
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(file.toUtf8());
        f.close();
        JsonSettings s(path);
        QVERIFY(s.load());
        PluginContext c;
        c.settings = &s;
        c.profileDir = dir.path();
        c.dataDir = dir.filePath("ed3k");
        Ed3kPlugin p(nullptr, kNet);
        p.init(c);
        QCOMPARE(p.portWanted(), port);
        if (QTest::currentDataTag() == QLatin1String("default profile")) {
            QVERIFY(p.udpOfOthers().contains(4672));         // eD2k and Kad: one socket
            QVERIFY(!p.udpOfOthers().contains(4662));
        }
    }

    // bootstrap.md 1 source 5: a fresh profile finds the network through the list that comes with the program, with
    // no action of the user; the list is checked (another network's, a changed byte: not used) but not for its age
    void shippedListFindsTheNetwork()
    {
        auto index = testNode(false, true);
        auto router = testNode(true);
        const auto signer = Identity::generate();
        const qint64 old = QDateTime::currentSecsSinceEpoch() - 400 * 86400;   // well past the 30 days of a fetched one
        Ed3kPlugin::s_shippedForTests = nodeList({contactOf(*index), contactOf(*router)}, signer, old);
        User u;
        u.p->start();
        QVERIFY(u.p->node());
        QTRY_VERIFY_WITH_TIMEOUT(u.p->node()->kad()->shippedUsed(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(u.p->node()->connectionTo(index->id()) && u.p->node()->connectionTo(router->id()), 15000);
        QTRY_COMPARE_WITH_TIMEOUT(u.p->status().state, ConnState::Connected, 15000);
        // the same list fetched from a source: refused for its age (30 days), and a list of another key
        QCOMPARE(u.p->node()->kad()->importFetched(Ed3kPlugin::s_shippedForTests, signer->publicKey(), 30), -1);
        const QByteArray fresh = nodeList({contactOf(*router)}, signer, QDateTime::currentSecsSinceEpoch());
        QCOMPARE(u.p->node()->kad()->importFetched(fresh, Identity::generate()->publicKey(), 30), -1);
        QCOMPARE(u.p->node()->kad()->importFetched(fresh, signer->publicKey(), 30), 1);
    }

    void shippedListChecked()
    {
        auto router = testNode(true);
        const auto signer = Identity::generate();
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        QByteArray changed = nodeList({contactOf(*router)}, signer, now);
        changed[changed.size() - 3] = char(changed[changed.size() - 3] ^ 1);
        for (const QByteArray &bad : {nodeList({contactOf(*router)}, signer, now, QStringLiteral("another network")), changed,
                                      nodeList({contactOf(*router)}, signer, now + 7200)}) {
            Ed3kPlugin::s_shippedForTests = bad;
            User u;
            u.p->start();
            QTRY_VERIFY_WITH_TIMEOUT(u.p->node()->kad()->shippedUsed(), 10000);
            QTest::qWait(3000);
            QVERIFY(!u.p->node()->connectionTo(router->id()));
            QCOMPARE(u.p->node()->kad()->seedDials(), 0);
        }
        // the real one, built into the program: a list of the public network, so none of a test network
        Ed3kPlugin::s_shippedForTests.clear();
        const QByteArray real = Ed3kPlugin::shippedList();
        QVERIFY(real.startsWith("ed3knod\1"));
        QList<Contact> l;
        QVERIFY(Kad::readNodeList(real, QString(), &l));
        QVERIFY(!l.isEmpty());
        // signed by the pinned key (review 2, Low 3); a list of the same nodes signed by another key is refused
        QList<Contact> pinned, other;
        QVERIFY(Kad::readNodeList(real, QString(), &pinned, QByteArray::fromHex(kShippedListKeyHex)));
        const QByteArray resigned = nodeList(l, Identity::generate(), QDateTime::currentSecsSinceEpoch(), QString());
        QVERIFY(Kad::readNodeList(resigned, QString(), &other));   // good in itself: refused only for its key
        other.clear();
        QVERIFY(!Kad::readNodeList(resigned, QString(), &other, QByteArray::fromHex(kShippedListKeyHex)));
        QVERIFY(!Kad::readNodeList(real, kNet, &l));
    }

    // review 2 leftover: the pin also when the program runs. On the public network the built-in list is used only when
    // the pinned key signed it: the same nodes signed by another key give no candidate. The node is never started (no
    // socket: nothing is sent to the list's public addresses). A test network keeps its own list's key
    // (shippedListFindsTheNetwork)
    void shippedListPinnedAtRunTime()
    {
        const QByteArray real = Ed3kPlugin::shippedList();
        QList<Contact> l;
        QVERIFY(Kad::readNodeList(real, QString(), &l));
        const QByteArray other = nodeList(l, Identity::generate(), QDateTime::currentSecsSinceEpoch(), QString());
        QVERIFY(Kad::readNodeList(other, QString(), &l));       // a good list in itself, by its own key
        Node::Options o;                                       // the public network
        Node n(Identity::generate(), o);
        QVERIFY(!n.named());
        n.kad()->setShippedList(other);
        QCOMPARE(n.kad()->useShippedForTests(), 0);
        QCOMPARE(n.kad()->seedsForTests(), 0);
        n.kad()->setShippedList(real);
        const int taken = n.kad()->useShippedForTests();
        QVERIFY(taken > 0);
        QCOMPARE(n.kad()->seedsForTests(), taken);
    }

    // a rejoin (4.1) takes the shipped list again: its nodes are candidates once the table is empty
    void rejoinTakesTheShippedListAgain()
    {
        auto router = testNode(true);
        Ed3kPlugin::s_shippedForTests = nodeList({contactOf(*router)}, Identity::generate(), QDateTime::currentSecsSinceEpoch());
        User u;
        u.p->start();
        Kad *k = u.p->node()->kad();
        QTRY_VERIFY_WITH_TIMEOUT(k->contacts() == 1, 15000);
        QVERIFY(k->indexNodes().isEmpty());
        k->maintainForTests();                                 // seen linked once
        // the table empties and no candidate is left (no event between: the next maintenance is this one)
        k->removeForTests(router->id());
        while (k->seedsForTests()) k->removeSeed(k->seedListForTests().value(0).id);
        k->maintainForTests();                                 // empty: a rejoin in 5 min, the shipped list a candidate again
        QCOMPARE(k->seedsForTests(), 1);
        QVERIFY(k->nextFirstContactInForTests() > 4 * 60 * 1000);
    }

    // bootstrap.md 1 source 4, Protocol.md 14.2: an eD2k peer whose user hash is derived from a node ID is dialled
    // over ed3k at its eD2k TCP port's number (the hook eD2k calls), proves the ID and, a ROUTER, enters the table.
    // eMuleQt's limits: one a second, each address once in 10 min, only while the table holds < 10; a hash that is
    // not derived is no node; ed3k/seedFromEd2k off: none
    void ed2kPeerDialled()
    {
        auto router = testNode(true);
        SimpleSettings settings;
        User u;
        PluginContext c;
        c.library = &u.lib;
        c.profileDir = u.dir.path();
        c.dataDir = u.dir.filePath("ed3k-s");
        c.settings = &settings;
        settings.setValue(keys::ed3k::Port, 0);
        settings.setValue(keys::ed2k::TcpPort, 0);              // a free port for this test
        u.p = std::make_unique<Ed3kPlugin>(nullptr, kNet);
        u.p->init(c);
        u.p->start();
        QVERIFY(u.p->node());
        const QHostAddress lo(QHostAddress::LocalHost);
        const quint16 port = router->adopted().port;
        QByteArray other = ed2kUserHash(router->id());
        other[0] = char(other[0] ^ 1);                          // an ordinary eMule hash: no ed3k node
        ed3kjoin::offer(other, lo, port);
        QCOMPARE(u.p->ed2kDials(), 0);
        settings.setValue(keys::ed3k::SeedFromEd2k, false);
        ed3kjoin::offer(ed2kUserHash(router->id()), lo, port);
        QCOMPARE(u.p->ed2kDials(), 0);
        settings.setValue(keys::ed3k::SeedFromEd2k, true);
        ed3kjoin::offer(ed2kUserHash(router->id()), lo, port);
        QCOMPARE(u.p->ed2kDials(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(u.p->node()->kad()->contacts() == 1, 10000);
        QVERIFY(u.p->node()->connectionTo(router->id()));
        // the same address again within 10 min, and another within the second: not dialled
        auto second = testNode(true);
        ed3kjoin::offer(ed2kUserHash(router->id()), lo, port);
        ed3kjoin::offer(ed2kUserHash(second->id()), lo, second->adopted().port);
        QCOMPARE(u.p->ed2kDials(), 1);
        QTest::qWait(1100);
        ed3kjoin::offer(ed2kUserHash(second->id()), lo, second->adopted().port);
        QCOMPARE(u.p->ed2kDials(), 2);
        QTRY_VERIFY_WITH_TIMEOUT(u.p->node()->kad()->contacts() == 2, 10000);
        // review 2, Low 7: the same address past the second, still within its 10 min: not dialled (the rule alone)
        QTest::qWait(1100);
        ed3kjoin::offer(ed2kUserHash(router->id()), lo, port);
        QCOMPARE(u.p->ed2kDials(), 2);
        // a hash that names another node at that port: the handshake fails (WRONG_PEER), nothing enters
        auto third = testNode(true);
        QTest::qWait(1100);
        ed3kjoin::offer(ed2kUserHash(router->id()), lo, third->adopted().port);
        QCOMPARE(u.p->ed2kDials(), 3);
        QTest::qWait(2000);
        QCOMPARE(u.p->node()->kad()->contacts(), 2);
        // review 2, Low 7: with 10 contacts in the table, a new address past the second is not dialled (the rule alone)
        for (int i = 0; u.p->node()->kad()->contacts() < 10 && i < 100; ++i)
            u.p->node()->kad()->insertForTests({randomBytes(16), Endpoint::parse(QString("198.18.%1.1:4662").arg(i))});
        QCOMPARE(u.p->node()->kad()->contacts(), 10);
        auto fourth = testNode(true);
        QTest::qWait(1100);
        ed3kjoin::offer(ed2kUserHash(fourth->id()), lo, fourth->adopted().port);
        QCOMPARE(u.p->ed2kDials(), 3);
        u.p->stop();
        ed3kjoin::offer(ed2kUserHash(third->id()), lo, third->adopted().port);   // stopped: no receiver
        QCOMPARE(u.p->ed2kDials(), 3);
    }

    // a peer that is no ROUTER is asked like a LAN peer (its routing ID flipped): the nodes it names are dialled
    void ed2kLeafAskedForNodes()
    {
        auto router = testNode(true);
        auto leaf = testNode(false);
        leaf->kad()->insertForTests(contactOf(*router));
        User u;
        u.p->start();
        ed3kjoin::offer(ed2kUserHash(leaf->id()), QHostAddress(QHostAddress::LocalHost), leaf->adopted().port);
        QCOMPARE(u.p->ed2kDials(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(u.p->node()->kad()->ed2kAsked(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(u.p->node()->connectionTo(router->id()), 15000);
        QTRY_COMPARE_WITH_TIMEOUT(u.p->node()->kad()->contacts(), 1, 10000);
    }

    // bootstrap.md 3: the fetch of a source the user accepted, end to end: the plugin asks once the shipped list was
    // used and the table still holds < 10, fetches over HTTPS, checks the source's key, and dials what it got
    void fetchFromAcceptedSource()
    {
        if (!s_noTls.isEmpty()) QSKIP(qPrintable(s_noTls));
        TestCert cert;
        NodeListFetch::s_caForTests = {cert.cert};
        HttpsServer web(cert);
        auto router = testNode(true);
        const auto signer = Identity::generate();
        web.body = nodeList({contactOf(*router)}, signer, QDateTime::currentSecsSinceEpoch());
        SimpleSettings settings;
        settings.setValue(keys::ed3k::NodeSources, QStringList{formatEd3kNodesLink(web.url(), signer->publicKey())});
        User u;
        PluginContext c;
        c.library = &u.lib;
        c.profileDir = u.dir.path();
        c.dataDir = u.dir.filePath("ed3k-f");
        c.settings = &settings;
        u.p = std::make_unique<Ed3kPlugin>(nullptr, kNet);
        u.p->init(c);
        u.p->start();
        QTRY_COMPARE_WITH_TIMEOUT(web.requests, 1, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(u.p->node()->connectionTo(router->id()), 15000);
        QCOMPARE(u.p->node()->kad()->fetchesForTests(), 1);
        // what went out: GET of the path, the program's user agent, no cookie, no referrer
        QVERIFY2(web.lastRequest.startsWith("GET /nodes.ed3knod HTTP/1.1\r\n"), web.lastRequest.constData());
        QVERIFY(web.lastRequest.contains("\r\nUser-Agent: OctoMX/" MX_VERSION_STRING "\r\n"));
        QVERIFY(!web.lastRequest.toLower().contains("\r\ncookie:"));
        QVERIFY(!web.lastRequest.toLower().contains("\r\nreferer:"));
        qInfo("the request, whole (for the release notes): %s", web.lastRequest.constData());
        // at most once per 6 h
        u.p->node()->kad()->maintainForTests();
        QCOMPARE(u.p->node()->kad()->fetchesForTests(), 1);
        NodeListFetch::s_caForTests.clear();
    }

    // review 2, Low 7: a fetched list is used up to 30 days after it was made (bootstrap.md 2), end to end
    void fetchedListAge()
    {
        if (!s_noTls.isEmpty()) QSKIP(qPrintable(s_noTls));
        TestCert cert;
        NodeListFetch::s_caForTests = {cert.cert};
        const auto signer = Identity::generate();
        for (const int days : {31, 29}) {
            HttpsServer web(cert);
            auto router = testNode(true);
            web.body = nodeList({contactOf(*router)}, signer, QDateTime::currentSecsSinceEpoch() - qint64(days) * 86400);
            SimpleSettings settings;
            settings.setValue(keys::ed3k::NodeSources, QStringList{formatEd3kNodesLink(web.url(), signer->publicKey())});
            User u;
            PluginContext c;
            c.library = &u.lib;
            c.profileDir = u.dir.path();
            c.dataDir = u.dir.filePath("ed3k-a");
            c.settings = &settings;
            u.p = std::make_unique<Ed3kPlugin>(nullptr, kNet);
            u.p->init(c);
            u.p->start();
            QTRY_COMPARE_WITH_TIMEOUT(web.requests, 1, 15000);
            if (days > 30) {
                QTest::qWait(3000);
                QVERIFY(!u.p->node()->connectionTo(router->id()));
                QCOMPARE(u.p->node()->kad()->seedDials(), 0);
            } else {
                QTRY_VERIFY_WITH_TIMEOUT(u.p->node()->connectionTo(router->id()), 15000);
            }
        }
        NodeListFetch::s_caForTests.clear();
    }

    // every refusal of the fetch, each against a server that counts what reaches it
    void fetchRefusals_data()
    {
        QTest::addColumn<QString>("what");
        QTest::newRow("http") << "http";
        QTest::newRow("redirect to another host") << "redirect";
        QTest::newRow("redirect to http on the same host") << "redirect-http";
        // review 2, Low 7: the same server and port, so that the host check alone refuses (and for "redirect-http",
        // the same host and port, the https check alone): checked by the connections the server saw
        QTest::newRow("redirect to another name, same port") << "redirect-name";
        QTest::newRow("too large") << "large";
        QTest::newRow("wrong key") << "key";
        QTest::newRow("I2P only for torrents") << "i2p";
        QTest::newRow("OctoMX network over I2P only") << "i2p-overlay";
        QTest::newRow("proxy set and unreachable") << "proxy";
        QTest::newRow("adapter missing") << "adapter";
    }
    void fetchRefusals()
    {
        QFETCH(QString, what);
        // the rows refused before a request leaves need no server; the others need its answer
        const bool served = what.startsWith("redirect") || what == "large" || what == "key";
        if (served && !s_noTls.isEmpty()) QSKIP(qPrintable(s_noTls));
        TestCert cert;
        NodeListFetch::s_caForTests = {cert.cert};
        HttpsServer web(cert), other(cert);
        const auto signer = Identity::generate();
        auto router = testNode(true);
        const QByteArray good = nodeList({contactOf(*router)}, signer, QDateTime::currentSecsSinceEpoch());
        web.body = good;
        other.body = good;
        SimpleSettings settings;
        QString url = web.url();
        QByteArray key = signer->publicKey();
        if (what == "http") url.replace("https://", "http://");
        if (what == "redirect") {
            web.status = 302;
            web.location = other.url(QStringLiteral("127.0.0.1")).toUtf8();
        }
        if (what == "redirect-http") {
            web.status = 302;
            web.location = web.url().replace("https://", "http://").toUtf8();
        }
        if (what == "redirect-name") {
            web.status = 302;
            web.location = web.url(QStringLiteral("127.0.0.1")).toUtf8();
        }
        if (what == "large") web.body = good + QByteArray(33 * 1024, 'x');
        if (what == "key") key = Identity::generate()->publicKey();
        if (what == "i2p") settings.setValue(keys::i2p::TorrentMode, QStringLiteral("only"));
        if (what == "i2p-overlay") settings.setValue(keys::i2p::OverlayMode, QStringLiteral("only"));
        QTcpServer closed;
        if (what == "proxy") {
            QVERIFY(closed.listen(QHostAddress::LocalHost, 0));
            const quint16 p = closed.serverPort();
            closed.close();                                    // nobody there: the proxy cannot be reached
            settings.setValue(keys::connection::ProxyType, QStringLiteral("socks5"));
            settings.setValue(keys::connection::ProxyHost, QStringLiteral("127.0.0.1"));
            settings.setValue(keys::connection::ProxyPort, int(p));
        }
        if (what == "adapter") settings.setValue(keys::connection::BindInterface, QStringLiteral("no-such-adapter-here"));
        const QString link = formatEd3kNodesLink(url, key);
        QList<NodeListFetch::Source> src = NodeListFetch::sources({link});
        if (what == "http") {
            QVERIFY(!parseEd3kNodesLink(link));               // not an ed3k:nodes link at all
            QVERIFY(src.isEmpty());
            src = {{url, key}};                               // and the fetch itself refuses it too
        }
        QCOMPARE(src.size(), 1);
        NodeListFetch f(&settings, QStringLiteral("OctoMX/" MX_VERSION_STRING));
        QObject::connect(&f, &NodeListFetch::log, &f, [](const QString &l) { qInfo("%s", qPrintable(l)); });
        int used = -1, accepted = 0;
        QObject::connect(&f, &NodeListFetch::finished, &f, [&](int n) { used = n; });
        const int sent = NodeListFetch::s_requestsForTests;
        f.run(src, [&](const QByteArray &body, const NodeListFetch::Source &from) {
            QList<Contact> l;
            const bool ok = Kad::readNodeList(body, kNet, &l, from.key);
            accepted += ok;
            return ok;
        });
        QTRY_VERIFY_WITH_TIMEOUT(used >= 0, 35000);
        QCOMPARE(used, 0);
        QCOMPARE(accepted, 0);
        QCOMPARE(other.handshakes, 0);                         // never another host
        if (what == "http" || what == "i2p" || what == "i2p-overlay" || what == "adapter") {
            QCOMPARE(NodeListFetch::s_requestsForTests, sent);  // nothing went out
            QCOMPARE(web.handshakes, 0);
        }
        if (what == "proxy") {
            QCOMPARE(NodeListFetch::s_requestsForTests, sent + 1);   // to the proxy, which is not there
            QCOMPARE(web.handshakes, 0);                       // and not around it
        }
        if (served) QCOMPARE(web.requests, 1);                 // refused for what was served, not for a failed connection
        if (what.startsWith("redirect-")) {                    // not followed: no second connection to the server
            QCOMPARE(web.requests, 1);
            QCOMPARE(web.handshakes, 1);
            QCOMPARE(web.s.accepted, 1);                       // nor a connection that is not TLS
        }
        NodeListFetch::s_caForTests.clear();
    }

    // Protocol.md 14.1 / 14.2 inbound, for a new profile only: eD2k takes the user hash derived from the profile's
    // ed3k node ID (the identity the ed3k plugin then uses); an existing hash is kept; ed3k off: a random one
    void newProfileDerivesItsUserHash()
    {
        const auto ed2kHash = [](const QString &profile, SimpleSettings &s) {
            const QList<NetworkPlugin *> ps = createEd2kPlugins();
            PluginContext c;
            c.settings = &s;
            c.profileDir = profile;
            c.dataDir = QDir(profile).filePath("ed2k");
            ps.first()->init(c);
            const QByteArray h = QByteArray::fromHex(s.s(keys::ed2k::UserHash).toLatin1());
            qDeleteAll(ps);
            return h;
        };
        QTemporaryDir fresh, kept, off;
        SimpleSettings s1, s2, s3;
        const QByteArray h = ed2kHash(fresh.path(), s1);
        QCOMPARE(h.size(), 16);
        const QByteArray obf = nodeIdFromUserHash(h);
        QCOMPARE(obf.size(), 12);
        // the ed3k plugin of that profile has this node ID: an eD2k user who sees the hash dials the right node
        auto p = std::make_unique<Ed3kPlugin>(nullptr, kNet);
        PluginContext c;
        c.profileDir = fresh.path();
        c.dataDir = QDir(fresh.path()).filePath("ed3k");
        p->init(c);
        p->start();
        QVERIFY(p->node());
        QCOMPARE(p->node()->id().left(12), obf);
        QCOMPARE(ed2kHash(fresh.path(), s1), h);             // the next start: the same
        // a profile that has a hash keeps it (the credits other users keep for it)
        QDir().mkpath(QDir(kept.path()).filePath("ed2k"));
        QFile f(QDir(kept.path()).filePath("ed2k/userhash.dat"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        const QByteArray old = QByteArray::fromHex("00112233445566778899aabbccddeeff");
        f.write(old);
        f.close();
        QCOMPARE(ed2kHash(kept.path(), s2), old);
        // ed3k off when the profile is made: a random hash, as before
        s3.setValue(keys::ed3k::Enabled, false);
        const QByteArray r = ed2kHash(off.path(), s3);
        QCOMPARE(r.size(), 16);
        QVERIFY(!QFile::exists(QDir(off.path()).filePath("ed3k/identity.key")));
    }

    // the local API and a program without a window take no ed3k:node or ed3k:nodes link (only the window asks)
    void apiRefusesNodeLinks()
    {
        for (const QString &l : {QStringLiteral("ed3k:nodes?url=https%3A%2F%2Fexample.org%2Fn&key=") + QString(52, QLatin1Char('a')),
                                 QStringLiteral("ed3k:node?id=00112233445566778899aabbccddeeff&ep=192.0.2.1:4662")}) {
            DownloadRequest r;
            r.uri = l;
            QString why;
            QVERIFY(!resolveDownloadRequest(r, &why));
            QCOMPARE(why, QStringLiteral("ed3k node links are not downloads: paste them into the OctoMX window"));
        }
    }

    // bootstrap.md 3 "Adding a source": the grammar of an ed3k:nodes link
    // [ed3k-12] with ed3k on by default every shared file is read once for its BLAKE3 root: after the library
    // has read its own (a "last" job), at the user's pause, one file at a time, never again after a restart, and
    // the root is the file's BLAKE3 hash
    void libraryHashedGently()
    {
        QTemporaryDir dir;
        DiskLibrary lib;
        const qint64 sizes[] = {1, kBlock, kBlock + 1, 3 * kBlock - 7, 5 * kBlock};
        for (int i = 0; i < 5; ++i) QVERIFY(lib.add(dir.filePath(QStringLiteral("generated-%1.bin").arg(i)), sizes[i], 7 + i).size);
        lib.gate->setBulkJobs(3);                                // the library still reads its own files
        ShareIndex::s_reads = 0;
        auto share = std::make_unique<ShareIndex>(&lib, dir.filePath(QStringLiteral("ed3k")));
        share->setFiles(lib.files);
        QTest::qWait(800);
        QCOMPARE(ShareIndex::s_reads.load(), 0);
        QCOMPARE(share->files().size(), 0);
        lib.gate->setBulkJobs(0);
        QTRY_COMPARE(share->files().size(), 5);
        for (const SharedRoot &r : share->files()) {
            QFile f(r.file.path);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(r.root, hash::Blake3::hash(f.readAll()));
        }
        // paused by the user: nothing is read until the pause ends
        share.reset();
        QFile::remove(dir.filePath(QStringLiteral("ed3k/roots.txt")));
        lib.gate->setPaused(true);
        ShareIndex::s_reads = 0;
        share = std::make_unique<ShareIndex>(&lib, dir.filePath(QStringLiteral("ed3k")));
        share->setFiles(lib.files);
        QTest::qWait(800);
        QCOMPARE(ShareIndex::s_reads.load(), 0);
        lib.gate->setPaused(false);
        QTRY_COMPARE(share->files().size(), 5);
        // a restart reads nothing again; a program that ends in the middle keeps what it had
        share.reset();
        ShareIndex::s_reads = 0;
        share = std::make_unique<ShareIndex>(&lib, dir.filePath(QStringLiteral("ed3k")));
        share->setFiles(lib.files);
        QCOMPARE(share->files().size(), 5);
        QCOMPARE(share->waiting(), 0);
        QCOMPARE(ShareIndex::s_reads.load(), 0);
        // a file that changes while it is read is not taken
        share.reset();
        QFile::remove(dir.filePath(QStringLiteral("ed3k/roots.txt")));
        lib.gate->setLimit(256 * 1024);                          // a block a second: time to change the file
        share = std::make_unique<ShareIndex>(&lib, dir.filePath(QStringLiteral("ed3k")));
        share->setFiles({lib.files.at(4)});
        QTRY_VERIFY(ShareIndex::s_reads.load() > 0);
        {
            QFile f(lib.files.at(4).path);
            QVERIFY(f.open(QIODevice::ReadWrite));
            f.seek(4 * kBlock);
            f.write("changed");
            f.close();
            f.setFileTime(QDateTime::currentDateTime().addSecs(5), QFileDevice::FileModificationTime);
        }
        QTRY_COMPARE_WITH_TIMEOUT(share->waiting(), 0, 15000);
        QCOMPARE(share->files().size(), 0);
        lib.gate->setLimit(0);
    }

    // review 2, Medium 1: a file unshared while the first-start pass reads it (the folder unshared, or its torrent
    // now only over I2P, which takes its files out of the shared files) is not read to its end and not taken; the
    // list is given again as the plugin does at every change of the library. A file shared again is read again
    void libraryUnsharedMidRead()
    {
        QTemporaryDir dir;
        DiskLibrary lib;
        const qint64 size = 32 * kBlock;                         // 8 MiB, 32 blocks
        for (int i = 0; i < 3; ++i) QVERIFY(lib.add(dir.filePath(QStringLiteral("generated-%1.bin").arg(i)), size, 31 + i).size);
        const SharedFile first = lib.files.first();
        lib.gate->setLimit(2 * 1024 * 1024);                     // 4 s for a file: time to unshare it
        ShareIndex::s_reads = 0;
        auto share = std::make_unique<ShareIndex>(&lib, dir.filePath(QStringLiteral("ed3k")));
        share->setFiles(lib.files);
        QTRY_VERIFY(ShareIndex::s_reads.load() > 0);
        lib.files.removeFirst();
        const int atUnshare = ShareIndex::s_reads.load();
        share->setFiles(lib.files);
        lib.gate->setLimit(0);
        QTRY_COMPARE_WITH_TIMEOUT(share->waiting(), 0, 20000);
        QTest::qWait(300);
        QCOMPARE(share->files().size(), 2);
        for (const SharedRoot &r : share->files()) QVERIFY(r.file.path != first.path);
        // the read of the first file ended at once: the two others' blocks, and at most two of its own after
        QVERIFY2(ShareIndex::s_reads.load() <= atUnshare + 2 + 2 * 32, qPrintable(QString("%1 %2").arg(atUnshare).arg(ShareIndex::s_reads.load())));
        // shared again: read again, and taken
        lib.files.prepend(first);
        share->setFiles(lib.files);
        QTRY_COMPARE_WITH_TIMEOUT(share->files().size(), 3, 20000);
        // the read ended, its result not yet taken (it waits for this thread), when the file leaves the list: dropped
        share.reset();
        QFile::remove(dir.filePath(QStringLiteral("ed3k/roots.txt")));
        ShareIndex::s_reads = 0;
        share = std::make_unique<ShareIndex>(&lib, dir.filePath(QStringLiteral("ed3k")));
        share->setFiles({first});
        QElapsedTimer waited;
        waited.start();
        while (ShareIndex::s_reads.load() < 32 && waited.elapsed() < 20000) QThread::msleep(1);   // no event handled
        QCOMPARE(ShareIndex::s_reads.load(), 32);
        QThread::msleep(200);                                    // its result is on its way to this thread
        share->setFiles({});
        QTRY_COMPARE_WITH_TIMEOUT(share->waiting(), 0, 20000);
        QTest::qWait(300);
        QCOMPARE(share->files().size(), 0);
        // the library no longer has the file when its read ends, and the list was not given again yet: not taken
        share.reset();
        QFile::remove(dir.filePath(QStringLiteral("ed3k/roots.txt")));
        lib.gate->setLimit(2 * 1024 * 1024);
        ShareIndex::s_reads = 0;
        share = std::make_unique<ShareIndex>(&lib, dir.filePath(QStringLiteral("ed3k")));
        share->setFiles({first});
        QTRY_VERIFY(ShareIndex::s_reads.load() > 0);
        const QList<SharedFile> all = lib.files;
        lib.files.removeFirst();
        lib.gate->setLimit(0);
        QTRY_COMPARE_WITH_TIMEOUT(share->waiting(), 0, 20000);
        QTest::qWait(300);
        QCOMPARE(share->files().size(), 0);
        lib.files = all;
        // unshared while its read waits for the library: not taken when the wait ends
        share.reset();
        QFile::remove(dir.filePath(QStringLiteral("ed3k/roots.txt")));
        lib.gate->setPaused(true);
        share = std::make_unique<ShareIndex>(&lib, dir.filePath(QStringLiteral("ed3k")));
        share->setFiles(lib.files);
        QTest::qWait(300);
        lib.files.removeFirst();
        share->setFiles(lib.files);
        lib.gate->setPaused(false);
        QTRY_COMPARE_WITH_TIMEOUT(share->waiting(), 0, 20000);
        QTest::qWait(300);
        QCOMPARE(share->files().size(), 2);
        for (const SharedRoot &r : share->files()) QVERIFY(r.file.path != first.path);
        // review 2 leftover: a library that serves a file only through read() (no file at its path, findByHash() does
        // not know it): the file gone from the library after its last block and before the result is taken: not
        // taken; still there: taken
        share.reset();
        for (const bool gone : {true, false}) {
            QTemporaryDir own;
            FakeLibrary only;
            const SharedFile f = only.add(QStringLiteral("generated-read-only.bin"), randomBytes(int(4 * kBlock)));
            ShareIndex::s_reads = 0;
            auto s = std::make_unique<ShareIndex>(&only, own.filePath(QStringLiteral("ed3k")));
            s->setFiles({f});
            QElapsedTimer t;
            t.start();
            while (ShareIndex::s_reads.load() < 4 && t.elapsed() < 20000) QThread::msleep(1);   // no event handled
            QCOMPARE(ShareIndex::s_reads.load(), 4);
            QThread::msleep(200);                                // the read is over, its result on its way here
            if (gone) only.data.remove(f.hashes.sha1);
            QTRY_COMPARE_WITH_TIMEOUT(s->waiting(), 0, 20000);
            QTest::qWait(300);
            QCOMPARE(s->files().size(), gone ? 0 : 1);
        }
    }

    // review 2, Low 6: a line of roots.txt whose root is not 64 hex digits is skipped (counted in one debug line) and
    // the file read again; a good line is taken as before
    void rootsLineChecked()
    {
        QTemporaryDir dir;
        DiskLibrary lib;
        const SharedFile good = lib.add(dir.filePath("generated-good.bin"), 1000, 3);
        const SharedFile bad = lib.add(dir.filePath("generated-bad.bin"), 2000, 4);
        QFile g(good.path), b(bad.path);
        QVERIFY(g.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly));
        const QByteArray goodRoot = hash::Blake3::hash(g.readAll()), badRoot = hash::Blake3::hash(b.readAll());
        QVERIFY(QDir().mkpath(dir.filePath("ed3k")));
        QFile r(dir.filePath("ed3k/roots.txt"));
        QVERIFY(r.open(QIODevice::WriteOnly));
        QByteArray damaged = badRoot.toHex();
        damaged[10] = 'z';
        damaged[11] = 'z';
        r.write("1000-" + good.hashes.sha1.toHex() + ' ' + goodRoot.toHex() + '\n');
        r.write("2000-" + bad.hashes.sha1.toHex() + ' ' + damaged + '\n');
        r.write("2000-" + bad.hashes.sha1.toHex() + " 0123\n");
        r.close();
        QTest::ignoreMessage(QtDebugMsg, "ed3k: 2 lines of roots.txt skipped (not a size, a hash and a root)");
        ShareIndex share(&lib, dir.filePath("ed3k"));
        share.setFiles(lib.files);
        QVERIFY(share.find(goodRoot));                           // taken from roots.txt
        QCOMPARE(share.waiting(), 1);                            // the other one read again
        QTRY_VERIFY(share.find(badRoot));
        QCOMPARE(share.files().size(), 2);
    }

    // review 2, Medium 2: "Only over I2P" for new torrents, for the OctoMX network, or both keeps ed3k off: not
    // started (no socket: its port stays free; not one datagram), with the reason on the Networks page; switched at
    // run time it stops, and starts again when the choice is taken back
    void offWhileOnlyOverI2p_data()
    {
        QTest::addColumn<bool>("torrents");
        QTest::addColumn<bool>("overlay");
        QTest::newRow("new torrents") << true << false;
        QTest::newRow("OctoMX network") << false << true;
        QTest::newRow("both") << true << true;
    }
    void offWhileOnlyOverI2p()
    {
        QFETCH(bool, torrents);
        QFETCH(bool, overlay);
        quint16 port = 0;
        {
            QUdpSocket probe;                                    // a port free now
            QVERIFY(probe.bind(QHostAddress::LocalHost, 0));
            port = probe.localPort();
        }
        const auto portFree = [port] {
            QUdpSocket t;
            return t.bind(QHostAddress::LocalHost, port);
        };
        int sent = 0;
        QuicEndpoint::s_sentForTests = [&sent](const QuicEndpoint *, const Endpoint &, qint64) { ++sent; };
        const auto only = [&](SimpleSettings &s, bool on) {
            s.setValue(keys::i2p::TorrentMode, on && torrents ? QStringLiteral("only") : QStringLiteral("normal"));
            s.setValue(keys::i2p::OverlayMode, on && overlay ? QStringLiteral("only") : QStringLiteral("off"));
        };
        const QString why = QStringLiteral("Off while \"Only over I2P\" is chosen");
        FakeLibrary lib;
        lib.add("generated-shared.bin", randomBytes(3000));
        for (const bool atStart : {true, false}) {
            QTemporaryDir dir;
            SimpleSettings s;
            s.setValue(keys::enabledKey(Net::Ed3k), true);
            s.setValue(keys::ed3k::Port, port);
            only(s, atStart);
            NetworkManager nm(&s, {new Ed3kPlugin(nullptr, kNet)});
            nm.initPlugins(dir.path(), &lib, nullptr);
            nm.startNetworks(true);
            if (!atStart) {                                      // running, then switched
                QTRY_VERIFY_WITH_TIMEOUT(nm.isRunning(Net::Ed3k), 5000);
                QVERIFY(!portFree());
                only(s, true);
                sent = 0;
            }
            QTRY_VERIFY_WITH_TIMEOUT(!nm.isRunning(Net::Ed3k), 5000);
            const int at = sent;
            QTest::qWait(1500);
            QVERIFY(!nm.isRunning(Net::Ed3k));
            QVERIFY(portFree());
            QCOMPARE(sent, at);
            if (atStart) QCOMPARE(sent, 0);
            QVERIFY2(nm.status(Net::Ed3k).statusText.contains(why), qPrintable(nm.status(Net::Ed3k).statusText));
            // taken back: ed3k starts again
            only(s, false);
            QTRY_VERIFY_WITH_TIMEOUT(nm.isRunning(Net::Ed3k), 5000);
            QVERIFY(!portFree());
            nm.stopAll();
        }
        // the plugin itself, started without the manager (as the reviewer did): no node, no socket
        QTemporaryDir dir;
        SimpleSettings s;
        s.setValue(keys::ed3k::Port, port);
        only(s, true);
        PluginContext c;
        c.library = &lib;
        c.profileDir = dir.path();
        c.dataDir = dir.filePath("ed3k");
        c.settings = &s;
        Ed3kPlugin p(nullptr, kNet);
        p.init(c);
        p.start();
        QVERIFY(!p.node());
        QVERIFY(portFree());
        QVERIFY(p.status().statusText.contains(why));
        QuicEndpoint::s_sentForTests = nullptr;
    }

    // [ed3k-12] not a test: the speed of the first start's hashing over a generated library, for the release notes.
    // MX_ED3K_MEASURE=<MiB in all>,<files> (Linux: the files are dropped from the disk cache before the read)
    void libraryHashSpeed()
    {
        const QStringList m = qEnvironmentVariable("MX_ED3K_MEASURE").split(QLatin1Char(','));
        if (m.size() != 2) QSKIP("a measurement: MX_ED3K_MEASURE=<MiB>,<files>");
        const qint64 total = m[0].toLongLong() << 20;
        const int count = m[1].toInt();
        QTemporaryDir dir(QDir::current().filePath(QStringLiteral("ed3k-measure-XXXXXX")));
        DiskLibrary lib;
        for (int i = 0; i < count; ++i)
            QVERIFY(lib.add(dir.filePath(QStringLiteral("generated-%1.bin").arg(i)), total / count + i * 4099, 100 + i).size);
        for (const SharedFile &f : std::as_const(lib.files)) {
            QFile x(f.path);
            QVERIFY(x.open(QIODevice::ReadOnly));
#ifdef Q_OS_LINUX
            ::fdatasync(x.handle());
            ::posix_fadvise(x.handle(), 0, 0, POSIX_FADV_DONTNEED);
#endif
        }
        qint64 bytes = 0;
        for (const SharedFile &f : std::as_const(lib.files)) bytes += f.size;
        for (const char *load : {"none", "downloads"}) {
            QFile::remove(dir.filePath(QStringLiteral("ed3k/roots.txt")));
            lib.gate->setLoad(qstrcmp(load, "none") ? HashGate::Load::Downloads : HashGate::Load::None);
            QElapsedTimer t;
            t.start();
            ShareIndex share(&lib, dir.filePath(QStringLiteral("ed3k")));
            share.setFiles(lib.files);
            QTRY_COMPARE_WITH_TIMEOUT(share.files().size(), qsizetype(count), 3600 * 1000);
            const double s = t.nsecsElapsed() / 1e9;
            qInfo("load %s: %d files, %.1f MiB in %.2f s: %.1f MiB/s", load, count, bytes / 1048576.0, s, bytes / 1048576.0 / s);
        }
    }

    // [ed3k-12] not a test: what a library of generated files sends when it is published (bytes, datagrams and
    // the nodes they go to) in a closed network of routers. MX_ED3K_PUBLISH=<files>,<routers>
    void publishLoad()
    {
        const QStringList m = qEnvironmentVariable("MX_ED3K_PUBLISH").split(QLatin1Char(','));
        if (m.size() != 2) QSKIP("a measurement: MX_ED3K_PUBLISH=<files>,<routers>");
        const int files = m[0].toInt(), routers = m[1].toInt();
        std::vector<std::unique_ptr<Node>> rs;
        for (int i = 0; i < routers; ++i) {
            Node::Options o;
            o.network = kNet;
            o.agent = "router";
            o.router = true;
            o.storeNeedsContacts = 1;
            rs.push_back(std::make_unique<Node>(Identity::generate(), o));
            auto *sock = new QUdpSocket;
            QVERIFY(sock->bind(QHostAddress::LocalHost, 0));
            rs.back()->start(sock);
        }
        for (int i = 1; i < routers; ++i) {                     // the routers know each other
            rs[i]->kad()->insertForTests({rs[0]->id(), rs[0]->adopted()});
            rs[0]->kad()->insertForTests({rs[i]->id(), rs[i]->adopted()});
        }
        for (int round = 0; round < 3; ++round)
            for (auto &r : rs) r->kad()->maintainForTests();
        QTest::qWait(3000);
        // names as a music and video library has them: 5 to 9 words, some shared by many files
        static const char *const common[] = {"live", "remastered", "2019", "2021", "album", "official", "video", "1080p",
                                             "episode", "season", "mix", "edit", "radio", "version", "acoustic", "demo"};
        SimpleSettings settings;                               // [small-611] one port over the restarts below
        settings.setValue(keys::ed3k::Port, int(freeUdpPort()));
        settings.setValue(keys::ed3k::Router, false);
        settings.setValue(keys::ed3k::SeedFromEd2k, false);
        User a;
        a.settings = &settings;
        a.make();
        QList<SharedFile> list;
        QRandomGenerator g(42);
        for (int i = 0; i < files; ++i) {
            QStringList w;
            const int n = 5 + int(g.bounded(5));
            for (int k = 0; k < n; ++k)
                w << (g.bounded(3) == 0 ? QString::fromLatin1(common[g.bounded(16)])
                                        : QStringLiteral("w%1").arg(g.bounded(files * 2), 5, 36, QLatin1Char('x')));
            list << a.lib.add(w.join(QLatin1Char(' ')) + QStringLiteral(".mp3"), QByteArray::number(i).repeated(40));
        }
        qint64 bytes = 0, datagrams = 0;
        QSet<QString> to;
        QuicEndpoint::s_sentForTests = [&](const QuicEndpoint *e, const Endpoint &ep, qint64 n) {
            if (!a.p || !a.p->node() || e != a.p->node()->quic()) return;   // (none while it is replaced)
            bytes += n;
            ++datagrams;
            to.insert(ep.toString());
        };
        a.p->setSharedFiles(list);
        a.p->start();
        a.p->addServer(nodeLink({rs[0]->id(), rs[0]->adopted()}), {});
        QElapsedTimer t;
        t.start();
        QTimer progress;
        QObject::connect(&progress, &QTimer::timeout, [&] {
            qInfo("%.0f s: %d read, %d sources out, %d keyword records due, %lld bytes, %d nodes, %d contacts", t.nsecsElapsed() / 1e9,
                  a.p->share() ? int(a.p->share()->files().size()) : -1, a.p->publisher() ? a.p->publisher()->published() : -1,
                  a.p->publisher() ? a.p->publisher()->keywordsDue() : -1, bytes, int(to.size()),
                  a.p->node() ? a.p->node()->kad()->contacts() : -1);
        });
        progress.start(10000);
        QTRY_VERIFY_WITH_TIMEOUT(a.p->share() && a.p->share()->files().size() == files, 600000);
        const auto *pub = a.p->publisher();
        QTRY_VERIFY_WITH_TIMEOUT(pub->published() == files, 3600000);
        const double sourcesAt = t.nsecsElapsed() / 1e9;
        const qint64 sourceBytes = bytes, sourceDatagrams = datagrams;
        QTRY_VERIFY_WITH_TIMEOUT(pub->keywordsDue() == 0, 3600000);
        const double s = t.nsecsElapsed() / 1e9;
        int words = 0;
        for (const SharedFile &f : std::as_const(list)) words += int(publishKeywords(f.name).size());
        qInfo("%d files (%d keyword entries, %d distinct keywords) to %d routers: sources %.0f s, %lld bytes in %lld datagrams; "
              "all %.0f s, %lld bytes in %lld datagrams, %d nodes; %d lookups (%d of sources), at most %d at a time", files,
              words, pub->keywordCount(), routers, sourcesAt, sourceBytes, sourceDatagrams, s, bytes, datagrams, int(to.size()),
              pub->lookupsForTests(), pub->sourceLookupsForTests(), pub->mostRunningForTests());
        // [small-611] the same user started again (publish.dat, the same port): at once, and 20 h later (the sources
        // ended, the keywords are held until 24 h); measured until nothing more begins for 20 s
        const auto again = [&](qint64 shift, const char *what) {
            a.p.reset();
            Publisher::s_clockShift = shift;
            bytes = datagrams = 0;
            to.clear();
            a.make();
            a.p->setSharedFiles(list);
            a.p->start();
            a.p->addServer(nodeLink({rs[0]->id(), rs[0]->adopted()}), {});
            t.restart();
            QTRY_VERIFY_WITH_TIMEOUT(a.p->share() && a.p->share()->files().size() == files, 600000);
            const auto *p = a.p->publisher();
            QTRY_VERIFY_WITH_TIMEOUT(p->published() == files && p->keywordsDue() == 0, 3600000);
            int was = -1;
            QElapsedTimer still;
            QTRY_VERIFY_WITH_TIMEOUT((p->lookupsForTests() != was ? (was = p->lookupsForTests(), still.restart(), false)
                                                                   : still.elapsed() >= 20000) && p->runningForTests() == 0,
                                     3600000);
            qInfo("%s: %d lookups (%d of sources) in %.0f s, %lld bytes in %lld datagrams, %d nodes", what, p->lookupsForTests(),
                  p->sourceLookupsForTests(), t.nsecsElapsed() / 1e9 - 20, bytes, datagrams, int(to.size()));
        };
        again(0, "started again at once");
        again(20 * 3600, "started again 20 h later");
        Publisher::s_clockShift = 0;
        QuicEndpoint::s_sentForTests = nullptr;
    }

    void nodesLinkGrammar()
    {
        const QByteArray key(32, char(0x5a));
        const QString good = formatEd3kNodesLink(QStringLiteral("https://nodes.example/a%20b?x=1&y=2"), key);
        QString url;
        QByteArray k;
        QVERIFY(parseEd3kNodesLink(good, &url, &k));
        QCOMPARE(url, QStringLiteral("https://nodes.example/a%20b?x=1&y=2"));
        QCOMPARE(k, key);
        QVERIFY(good.section(QLatin1String("key="), 1) == good.section(QLatin1String("key="), 1).toLower());
        QVERIFY(!good.contains(QLatin1Char('=') + QString(QLatin1Char('='))));
        const QString b32 = good.section(QLatin1String("key="), 1);
        const QString u = QStringLiteral("https%3A%2F%2Fnodes.example%2F");
        QVERIFY(!parseEd3kNodesLink(QStringLiteral("ed3k:nodes?url=") + u));                                   // no key
        QVERIFY(!parseEd3kNodesLink(QStringLiteral("ed3k:nodes?key=") + b32));                                 // no url
        QVERIFY(!parseEd3kNodesLink(QStringLiteral("ed3k:nodes?url=%1&url=%1&key=%2").arg(u, b32)));          // url twice
        QVERIFY(!parseEd3kNodesLink(QStringLiteral("ed3k:nodes?url=%1&key=%2&key=%2").arg(u, b32)));          // key twice
        QVERIFY(!parseEd3kNodesLink(QStringLiteral("ed3k:nodes?url=%1&key=%2").arg(u, b32.left(51))));        // 31 bytes
        QVERIFY(!parseEd3kNodesLink(QStringLiteral("ed3k:nodes?url=%1&key=%2").arg(QStringLiteral("http%3A%2F%2Fnodes.example%2F"), b32)));
        QVERIFY(!parseEd3kNodesLink(QStringLiteral("ed3k:nodes?url=%1&key=%2").arg(QStringLiteral("%2Fnodes"), b32)));   // not absolute
        QVERIFY(parseEd3kNodesLink(QStringLiteral("ed3k:nodes?url=%1&key=%2").arg(u, b32.toUpper())));        // either case
        QVERIFY(isEd3kNodeLink(QStringLiteral("ed3k:node?id=00112233445566778899aabbccddeeff&ep=192.0.2.1:4662")));
        QVERIFY(!isEd3kNodeLink(QStringLiteral("ed3k:node?id=00112233445566778899aabbccddeeff")));
        QVERIFY(!isEd3kNodeLink(QStringLiteral("ed3k:node?id=0011&ep=192.0.2.1:4662")));
    }
};

QTEST_GUILESS_MAIN(TstEd3kJoin)
#include "tst_ed3k_join.moc"

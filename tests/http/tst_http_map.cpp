// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The web servers the HTTP plugin reports for the tab "Http" of the Networks page (src/net/http/http_map.cpp):
// connections of the most allowed over several downloads, who holds a download back, errors, redirects, and that nothing
// of a link but its host is in a row. Reading the list sends nothing.
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>
#include <memory>

#include "http_plugin.h"
#include "http_util.h"
#include "mx/maps/http_map.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"
#include "test_server.h"

using namespace mx;
using mxtest::TestServer;

class TstHttpMap : public QObject {
    Q_OBJECT
    std::unique_ptr<TestServer> srv;
    std::unique_ptr<SimpleSettings> settings;
    std::unique_ptr<NetworkPlugin> plugin;

    QString url(const QByteArray &rest) const { return QString::fromLatin1(srv->base() + rest); }
    QString id() const { return QStringLiteral("127.0.0.1:%1").arg(srv->port()); }
    std::unique_ptr<RangeSource> open(const QString &u, qint64 size)
    {
        SearchSource ss;
        ss.net = Net::Http;
        ss.uri = u;
        std::unique_ptr<RangeSource> s(plugin->openSource(QStringLiteral("dl"), {}, size, ss));
        if (s) s->open();
        return s;
    }
    static bool settled(RangeSource *s) { return s->state() == RangeSource::Ready || s->state() == RangeSource::Failed; }
    ServerEntry row(const QString &id) const
    {
        for (const ServerEntry &e : plugin->servers())
            if (e.id == id) return e;
        return {};
    }
    static QString words(const ServerEntry &e) { return httpmap::stateLine(e.description); }

private slots:
    void init()
    {
        srv = std::make_unique<TestServer>();
        settings = std::make_unique<SimpleSettings>();
        settings->setValue(QLatin1String(httpkeys::RetryBaseMs), 300);
        settings->setValue(QLatin1String(httpkeys::MaxRetries), 1);
        plugin.reset(createHttpPlugin());
        PluginContext ctx;
        ctx.settings = settings.get();
        plugin->init(ctx);
        plugin->start();
    }
    void cleanup()
    {
        plugin.reset();
        settings.reset();
        srv.reset();
    }

    void nothingUsedYet() { QVERIFY(plugin->servers().isEmpty()); }

    void twoDownloadsShareTheLimit()
    {
        settings->setValue(keys::http::MaxConnectionsPerServer, 2);
        auto a = open(url("/f/a.bin?size=1000000&rate=200000"), 1000000);
        auto b = open(url("/f/b.bin?size=1000000&rate=200000"), 1000000);
        QTRY_VERIFY_WITH_TIMEOUT(settled(a.get()) && settled(b.get()), 5000);
        QCOMPARE(plugin->servers().size(), 1);      // one server, two downloads
        QCOMPARE(row(id()).state, ConnState::Connected);
        QCOMPARE(words(row(id())), QStringLiteral("Ready"));
        for (RangeSource *s : {a.get(), b.get()}) {
            s->request(0, 400000);
            s->request(400000, 400000);
        }
        const ServerEntry e = row(id());
        const httpmap::Use u = httpmap::useOf(e);
        QCOMPARE(u.used, 2);
        QCOMPARE(u.allowed, 2);
        QCOMPARE(u.errors, 0);
        QCOMPARE(words(e), QStringLiteral("Transferring, 2 requests wait for your own limit"));
        b->close();
        QCOMPARE(words(row(id())), QStringLiteral("Transferring"));
        a.reset();
        b.reset();
        QCOMPARE(httpmap::useOf(row(id())).used, 0);    // the row stays for the session
        QCOMPARE(row(id()).state, ConnState::Disconnected);
        QCOMPARE(words(row(id())), QStringLiteral("Not used now"));
    }

    void theServerAllowsNoMore()
    {
        auto s = open(url("/f/cap.bin?size=4000000&maxconn=1&rate=200000"), 4000000);
        QTRY_VERIFY_WITH_TIMEOUT(settled(s.get()), 5000);
        s->request(0, 500000);
        s->request(500000, 500000);
        QTRY_COMPARE_WITH_TIMEOUT(words(row(id())), QStringLiteral("Transferring, the server allows no more connections"), 5000);
        QCOMPARE(httpmap::useOf(row(id())).used, 1);
    }

    void busy()
    {
        auto s = open(url("/f/busy.bin?size=1000&busy=1&retryafter=20"), 1000);
        QTRY_COMPARE_WITH_TIMEOUT(s->state(), RangeSource::Queued, 5000);
        QCOMPARE(row(id()).state, ConnState::Connecting);
        QVERIFY2(words(row(id())).startsWith(QLatin1String("Server busy, retry in ")), qPrintable(words(row(id()))));
        QCOMPARE(httpmap::useOf(row(id())).errors, 0);      // asked to wait: no error
    }

    void errorsOfSeveralDownloads()
    {
        auto a = open(url("/status/404"), 100);
        QTRY_COMPARE_WITH_TIMEOUT(a->state(), RangeSource::Failed, 5000);
        QCOMPARE(httpmap::useOf(row(id())).errors, 1);
        QCOMPARE(row(id()).state, ConnState::Error);
        QCOMPARE(words(row(id())), QStringLiteral("File not found (HTTP 404)"));
        a.reset();
        auto b = open(url("/status/502"), 100);     // asked, asked again, given up
        QTRY_VERIFY_WITH_TIMEOUT(words(row(id())).endsWith(QLatin1String(", trying again")), 5000);
        QCOMPARE(row(id()).state, ConnState::Connecting);
        QTRY_COMPARE_WITH_TIMEOUT(b->state(), RangeSource::Failed, 5000);
        QCOMPARE(httpmap::useOf(row(id())).errors, 3);
        // a request that works: the errors stay counted, the reason goes
        auto c = open(url("/f/ok.bin?size=1000"), 1000);
        QTRY_COMPARE_WITH_TIMEOUT(c->state(), RangeSource::Ready, 5000);
        QSignalSpy done(c.get(), &RangeSource::requestFinished);
        c->request(0, 1000);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 5000);
        c.reset();
        QCOMPARE(httpmap::useOf(row(id())).errors, 3);
        QCOMPARE(words(row(id())), QStringLiteral("Not used now"));
    }

    void onlyTheHostOfALink()
    {
        const QString port = QString::number(srv->port());
        auto check = [this] {
            for (const ServerEntry &e : plugin->servers())
                for (const QString &t : {e.id, e.name, e.address, QString(e.description)})
                    for (const char *bad : {"anna", "secret", "token", "s3cr3t", "?", "@", "/"})
                        QVERIFY2(!t.contains(QLatin1String(bad)), qPrintable(t));
        };
        // sent on from one host to another
        auto a = open(QStringLiteral("http://anna:secret@localhost:%1/redir/1/f/x.bin?size=1000&token=s3cr3t").arg(port), 1000);
        QTRY_COMPARE_WITH_TIMEOUT(a->state(), RangeSource::Ready, 5000);
        QCOMPARE(plugin->servers().size(), 2);
        QCOMPARE(row(id()).name, id());
        QCOMPARE(words(row(id())), QStringLiteral("Ready"));
        QCOMPARE(words(row(QStringLiteral("localhost:") + port)), QStringLiteral("Passed on to another server"));
        check();
        // the reasons of a redirect name its whole target: the row does not
        auto b = open(url("/abs?to=ftp://anna:secret@127.0.0.1/x?token=s3cr3t"), 1000);
        QTRY_COMPARE_WITH_TIMEOUT(b->state(), RangeSource::Failed, 5000);
        QVERIFY2(b->stateText().contains(QLatin1String("redirect")), qPrintable(b->stateText()));
        b.reset();
        a.reset();
        QCOMPARE(words(row(id())), QStringLiteral("Redirect not followed"));
        check();
    }

    void readingSendsNothing()
    {
        auto s = open(url("/f/r.bin?size=100000"), 100000);
        QTRY_COMPARE_WITH_TIMEOUT(s->state(), RangeSource::Ready, 5000);
        const int before = int(srv->log().size());
        QVERIFY(before > 0);
        for (int i = 0; i < 200; ++i) QCOMPARE(plugin->servers().size(), 1);
        QTest::qWait(700);      // longer than a tick of the source
        QCOMPARE(int(srv->log().size()), before);
    }

    void toldOnceASecondAtMost()
    {
        QSignalSpy told(plugin.get(), &NetworkPlugin::serversChanged);
        auto s = open(url("/f/many.bin?size=1000000&rate=4000000"), 1000000);
        QTRY_COMPARE_WITH_TIMEOUT(s->state(), RangeSource::Ready, 5000);
        QElapsedTimer t;
        t.start();
        int next = 0;
        auto more = [&] { if (next < 1000000 && t.elapsed() < 2500) { s->request(next, 10000); next += 10000; } };
        connect(s.get(), &RangeSource::requestFinished, this, more, Qt::QueuedConnection);
        more();
        QTest::qWait(2500);
        QVERIFY2(next > 100000, qPrintable(QString::number(next)));
        QVERIFY2(told.size() >= 1 && told.size() <= 5, qPrintable(QString::number(told.size())));
        // nothing happens: nothing is told
        QTest::qWait(1100);
        told.clear();
        QTest::qWait(1500);
        QCOMPARE(told.size(), 0);
    }
};

QTEST_GUILESS_MAIN(TstHttpMap)
#include "tst_http_map.moc"

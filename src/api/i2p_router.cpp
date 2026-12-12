// SPDX-License-Identifier: GPL-3.0-or-later
// [i2p-1] OctoMX: see mx/i2p.h
#include "mx/i2p.h"
#include "mx/child_process.h"

#include "mx/log_text.h"
#include "mx/net_policy.h"
#include "mx/services.h"
#include "mx/settings_keys.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QDirIterator>
#include <QtCore/QFileInfo>
#include <QtCore/QLoggingCategory>
#include <QtCore/QProcess>
#include <QtCore/QRandomGenerator>
#include <QtCore/QSaveFile>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QTcpSocket>

namespace mx {

Q_LOGGING_CATEGORY(lcI2p, "mx.i2p")

namespace {
constexpr int kEnoughRouters = 60;   // known from an earlier run: no list is fetched

// the servers that give a new router its first list of others (i2pd's own list); the list is signed
const char *const kListServers[] = {
    "https://reseed2.i2p.net/", "https://reseed.diva.exchange/", "https://reseed-fr.i2pd.xyz/", "https://reseed.onion.im/",
    "https://i2pseed.creativecowpat.net:8443/", "https://reseed-pl.i2pd.xyz/", "https://www2.mk16.de/", "https://i2p.novg.net/",
    "https://reseed.stormycloud.org/", "https://reseed.sahil.world/", "https://reseed2.i2pgit.org/",
};

int knownRouters(const QString &dir)
{
    int n = 0;
    for (QDirIterator it(dir + QStringLiteral("/netDb"), {QStringLiteral("*.dat")}, QDir::Files, QDirIterator::Subdirectories); it.hasNext(); it.next())
        ++n;
    return n;
}
} // namespace

I2pMode i2pModeFrom(const QString &text)
{
    if (text == QLatin1String("also")) return I2pMode::Also;
    if (text == QLatin1String("only")) return I2pMode::Only;
    return I2pMode::Off;
}

I2pTunnels I2pTunnels::fromSettings(const Settings *s)
{
    I2pTunnels t;
    if (!s) return t;
    t.inLength = qBound(0, s->i(keys::i2p::InboundLength), MaxLength);
    t.outLength = qBound(0, s->i(keys::i2p::OutboundLength), MaxLength);
    t.inQuantity = qBound(int(MinQuantity), s->i(keys::i2p::InboundQuantity), int(MaxQuantity));
    t.outQuantity = qBound(int(MinQuantity), s->i(keys::i2p::OutboundQuantity), int(MaxQuantity));
    return t;
}

QByteArray I2pTunnels::samOptions() const
{
    return "inbound.length=" + QByteArray::number(inLength) + " outbound.length=" + QByteArray::number(outLength)
           + " inbound.quantity=" + QByteArray::number(inQuantity) + " outbound.quantity=" + QByteArray::number(outQuantity);
}

I2p::I2p(Settings *settings, const QString &profileDir, QObject *parent)
    : QObject(parent), m_settings(settings), m_profile(profileDir), m_program(programPath())
{
    m_soon.setSingleShot(true);
    m_soon.setInterval(200);
    connect(&m_soon, &QTimer::timeout, this, &I2p::update);
    // [iss-10] issue #38: the sessions (BitTorrent, the OctoMX network) open again with other tunnels
    m_tunnelsSoon.setSingleShot(true);
    m_tunnelsSoon.setInterval(1500);
    connect(&m_tunnelsSoon, &QTimer::timeout, this, [this] {
        const I2pTunnels t = I2pTunnels::fromSettings(m_settings);
        if (t == m_tunnels) return;
        m_tunnels = t;
        qCInfo(lcI2p).noquote() << "tunnels of our destinations now:" << QString::fromLatin1(t.samOptions());
        emit changed();
    });
    m_tunnels = I2pTunnels::fromSettings(settings);
    m_retry.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, [this] {
        m_running.clear();
        update();
    });
    if (settings) {
        connect(settings, &Settings::changed, this, [this](const QString &key, const QVariant &) {
            if (key == keys::i2p::PassTraffic || key == keys::i2p::PassKBps) sendPassLimits();
            else if (key == keys::i2p::InboundLength || key == keys::i2p::OutboundLength || key == keys::i2p::InboundQuantity
                     || key == keys::i2p::OutboundQuantity) {
                m_tunnelsSoon.start();   // [iss-10] one change for the steps of a spin box
            }
            else if (key == keys::i2p::Enabled || key == keys::i2p::OwnRouter || key.startsWith(QLatin1String("connection/"))) m_soon.start();
        });
    }
}

I2p::~I2p()
{
    endRouter();
}

void I2p::endRouter(int graceMs)
{
    stopRouter();
    for (QProcess *p : findChildren<QProcess *>()) {   // told to end, mostly a moment ago
        p->disconnect();
        if (p->state() != QProcess::NotRunning && !p->waitForFinished(graceMs)) {
            p->kill();
            p->waitForFinished(2000);
        }
        delete p;
    }
}

QString I2p::programPath()
{
#ifdef Q_OS_WIN
    const QString name = QStringLiteral("octomx-i2p.exe");
#else
    const QString name = QStringLiteral("octomx-i2p");
#endif
    return QCoreApplication::applicationDirPath() + QLatin1Char('/') + name;
}

qint64 I2p::routerPid() const { return m_process ? m_process->processId() : 0; }

QString I2p::waitingText() const
{
    if (m_status.state == I2pStatus::Off) return QStringLiteral("Waiting for I2P (it is off)");
    return QStringLiteral("Waiting for I2P");
}

void I2p::setStatus(I2pStatus::State s, const QString &text, const QString &logText)
{
    // [iss-10] text is shown as it is; logText (the values in it marked) is what the log gets, when there are values
    if (m_status.state == s && m_status.text == text) return;
    if (m_status.state != s) qCInfo(lcI2p).noquote() << (logText.isEmpty() ? text : logText);
    m_status.state = s;
    m_status.text = text;
    shownText(text, "i2p status");
    emit changed();
}

void I2p::setActive(bool on)
{
    if (m_active == on) return;
    m_active = on;
    if (on && !m_settings->b(keys::i2p::Enabled)) return;
    update();
}

void I2p::update()
{
    if (!m_active || !m_settings->b(keys::i2p::Enabled)) {
        stopRouter();
        setStatus(I2pStatus::Off, QStringLiteral("Off"));
        return;
    }
    if (netpolicy::Monitor *m = netpolicy::Monitor::instance())
        connect(m, &netpolicy::Monitor::changed, &m_soon, qOverload<>(&QTimer::start), Qt::UniqueConnection);
    const QString own = m_settings->s(keys::i2p::OwnRouter).trimmed();
    const netpolicy::Policy policy = netpolicy::fromSettings(m_settings);
    const netpolicy::Adapter adapter = netpolicy::resolveAdapter(policy.bind);
    const QString config = own.isEmpty() ? policy.fingerprint() + adapter.fingerprint() : QStringLiteral("own ") + own;
    if (config == m_running) return;
    stopRouter();
    m_running = config;
    if (!own.isEmpty()) {
        setStatus(I2pStatus::Starting, QStringLiteral("Connecting to your I2P router"));
        probeOwnRouter();
        return;
    }
    const netpolicy::Verdict v = netpolicy::verdict(Net::Unknown, m_settings);
    if (!v.allowed) {
        m_running.clear();
        m_retry.start(5000);
        setStatus(I2pStatus::Error, v.reason, v.logReason);
        return;
    }
    if (policy.bindWanted() && adapter.v4().isNull()) {
        const Sentence t = Sentence(QStringLiteral("The network adapter \"%1\" has no IPv4 address")).user(policy.bind);
        setStatus(I2pStatus::Error, t.shown(), t.logged());
        return;
    }
    if (policy.proxy.kind == netpolicy::Proxy::Socks5 && !policy.proxy.user.isEmpty()) {
        setStatus(I2pStatus::Error, QStringLiteral("The I2P router cannot use a SOCKS5 proxy with a password"));
        return;
    }
    if (!QFileInfo(m_program).isExecutable()) {
        setStatus(I2pStatus::Error, QStringLiteral("The I2P router (%1) is missing").arg(QFileInfo(m_program).fileName()));
        return;
    }
    startRouter();
}

// ------------------------------------------------------------------------------------ the router of OctoMX
void I2p::startRouter()
{
    QDir().mkpath(dataDir());
    setStatus(I2pStatus::Starting, QStringLiteral("Starting"));
    if (!m_args.isEmpty() || knownRouters(dataDir()) >= kEnoughRouters) return launch();
    setStatus(I2pStatus::Starting, QStringLiteral("Fetching the list of I2P routers"));
    QStringList servers;
    for (const char *s : kListServers) servers.insert(QRandomGenerator::global()->bounded(int(servers.size()) + 1), QString::fromLatin1(s));
    fetchRouterList(servers);
}

void I2p::fetchRouterList(QStringList servers)
{
    if (servers.isEmpty()) {
        setStatus(I2pStatus::Error, QStringLiteral("No list of I2P routers could be fetched, trying again in a minute"));
        m_retry.start(60000);
        return;
    }
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    netpolicy::applyTo(m_nam, m_settings);   // the proxy / the adapter the user chose
    QNetworkRequest req(QUrl(servers.takeFirst() + QStringLiteral("i2pseeds.su3")));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Wget/1.11.4"));   // what every router sends
    req.setTransferTimeout(20000);
    QNetworkReply *reply = m_nam->get(req);
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 got, qint64) { if (got > 16 * 1024 * 1024) reply->abort(); });
    connect(reply, &QNetworkReply::finished, this, [this, reply, servers, config = m_running] {
        reply->deleteLater();
        if (config.isEmpty() || config != m_running || m_process) return;   // stopped or changed meanwhile
        const QByteArray list = reply->error() == QNetworkReply::NoError ? reply->readAll() : QByteArray();
        QSaveFile f(dataDir() + QStringLiteral("/routers.su3"));
        if (!list.startsWith("I2Psu3") || !f.open(QIODevice::WriteOnly) || f.write(list) != list.size() || !f.commit())
            return fetchRouterList(servers);
        launch();
    });
}

QStringList I2p::routerOptions() const
{
    const netpolicy::Policy policy = netpolicy::fromSettings(m_settings);
    // the working directory is the data folder: its name may hold letters the router could not open on Windows
    QStringList o{QStringLiteral("datadir=."), QStringLiteral("reseed.file=routers.su3"), QStringLiteral("limits.transittunnels=200")};
    if (policy.bindWanted()) {
        o << QStringLiteral("address4=") + netpolicy::resolveAdapter(policy.bind).v4().toString();
    }
    if (policy.proxy.active()) {   // UDP cannot go through it, as in the other networks
        QUrl u;
        u.setScheme(policy.proxy.kind == netpolicy::Proxy::Http ? QStringLiteral("http") : QStringLiteral("socks"));
        u.setHost(policy.proxy.host);
        u.setPort(policy.proxy.port);
        u.setUserName(policy.proxy.user);
        u.setPassword(policy.proxy.password);
        o << QStringLiteral("ssu2.enabled=false") << QStringLiteral("ntcp2.proxy=") + u.toString(QUrl::FullyEncoded);
    }
    if (!m_settings->b(keys::i2p::PassTraffic)) o << QStringLiteral("notransit");
    o << QStringLiteral("bandwidth=%1").arg(m_settings->i(keys::i2p::PassKBps));
    return o;
}

void I2p::launch()
{

    m_process = new QProcess(this);
    QProcess *p = m_process;
    mx::child::prepare(p);   // [iss-11] L-a the router starts with the open-file limit OctoMX was started with
    p->setProgram(m_program);
    p->setArguments(m_args);
    p->setWorkingDirectory(dataDir());
    p->setStandardErrorFile(QProcess::nullDevice());
    connect(p, &QProcess::readyReadStandardOutput, this, &I2p::readRouter);
    auto ended = [this, p] {
        if (p != m_process) return;
        m_process = nullptr;
        p->deleteLater();
        m_port = 0;
        m_running = QStringLiteral("failed");
        const int wait = qMin(300, 5 << qMin(m_failures++, 6));
        setStatus(I2pStatus::Error, (m_status.state == I2pStatus::Error ? m_status.text : QStringLiteral("The I2P router ended, it is started again")));
        m_retry.start(wait * 1000);
    };
    connect(p, &QProcess::finished, this, ended);
    connect(p, &QProcess::errorOccurred, this, [this, p, ended](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart || p != m_process) return;
        setStatus(I2pStatus::Error, QStringLiteral("The I2P router could not be started: %1").arg(p->errorString()));
        ended();
    });
    m_noTunnels.invalidate();
    p->start();
    p->write(routerOptions().join(QLatin1Char('\n')).toUtf8() + "\n\n");
    qCInfo(lcI2p) << "router started";
}

void I2p::sendPassLimits()
{
    if (!m_process) return;
    m_process->write(m_settings->b(keys::i2p::PassTraffic) ? "transit on\n" : "transit off\n");
    m_process->write("bandwidth " + QByteArray::number(m_settings->i(keys::i2p::PassKBps)) + "\n");
}

void I2p::readRouter()
{
    while (m_process && m_process->canReadLine()) {
        const QString line = QString::fromUtf8(m_process->readLine()).trimmed();
        if (line.startsWith(QLatin1String("sam "))) {
            m_host = QStringLiteral("127.0.0.1");
            m_port = line.mid(4).toUShort();
            setStatus(I2pStatus::Starting, QStringLiteral("Connecting to the I2P network"));
        } else if (line.startsWith(QLatin1String("error "))) {
            // the router's own words; an exception of i2pd can name a path of the profile: marked in the log
            const Sentence t = Sentence(QStringLiteral("I2P: %1")).user(line.mid(6));
            setStatus(I2pStatus::Error, t.shown(), t.logged());
        } else if (line.startsWith(QLatin1String("state ")) && m_port) {
            QHash<QString, QString> v;
            for (const QString &f : line.mid(6).split(QLatin1Char(' '))) v.insert(f.section(QLatin1Char('='), 0, 0), f.section(QLatin1Char('='), 1));
            const bool tunnels = v.value(QStringLiteral("in")).toInt() > 0 && v.value(QStringLiteral("out")).toInt() > 0;
            if (tunnels) {
                m_noTunnels.invalidate();
                m_failures = 0;
            } else if (!m_noTunnels.isValid()) {
                m_noTunnels.start();
            }
            if (v.value(QStringLiteral("clock")) == QLatin1String("wrong"))
                setStatus(I2pStatus::Error, QStringLiteral("I2P needs the right time: the clock of this computer is off"));
            else if (tunnels || (ready() && m_noTunnels.elapsed() < 120000))
                setStatus(I2pStatus::Ready, QStringLiteral("Ready"));
            else
                setStatus(I2pStatus::Starting, QStringLiteral("Connecting to the I2P network"));
        }
    }
}

// The router ends when its stdin does. A crash of OctoMX closes it too.
void I2p::stopRouter()
{
    m_retry.stop();
    m_running.clear();
    m_port = 0;
    if (m_probe) {
        m_probe->abort();
        m_probe->deleteLater();
        m_probe = nullptr;
    }
    QProcess *p = m_process;
    m_process = nullptr;
    if (!p) return;
    p->disconnect(this);
    p->closeWriteChannel();
    connect(p, &QProcess::finished, p, &QObject::deleteLater);
    QTimer::singleShot(12000, p, [p] { p->kill(); });
    qCInfo(lcI2p) << "router stopped";
}

// ------------------------------------------------------------------------------------ a router of the user
void I2p::probeOwnRouter()
{
    const QString own = m_settings->s(keys::i2p::OwnRouter).trimmed();
    QUrl u(QStringLiteral("sam://") + own);
    const QString host = u.host();
    const quint16 port = quint16(u.port(7656));
    if (host.isEmpty()) {
        setStatus(I2pStatus::Error, QStringLiteral("The address of your I2P router is not valid"));
        return;
    }
    if (!m_probe) {
        m_probe = new QTcpSocket(this);
        m_probe->setProxy(QNetworkProxy::NoProxy);
        connect(m_probe, &QTcpSocket::connected, this, [this] { m_probe->write("HELLO VERSION MIN=3.0 MAX=3.3\n"); });
        connect(m_probe, &QTcpSocket::readyRead, this, [this] {
            const bool ok = m_probe->readAll().contains("RESULT=OK");
            m_host = m_probe->peerName();
            m_port = ok ? m_probe->peerPort() : 0;
            m_probe->abort();
            setStatus(ok ? I2pStatus::Ready : I2pStatus::Error, ok ? QStringLiteral("Ready (your own router)") : QStringLiteral("Your I2P router refused the connection (SAM bridge)"));
            QTimer::singleShot(ok ? 30000 : 5000, m_probe, [this] { probeOwnRouter(); });
        });
        connect(m_probe, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
            m_port = 0;
            setStatus(I2pStatus::Error, QStringLiteral("Your I2P router does not answer (is its SAM bridge on?)"));
            QTimer::singleShot(5000, m_probe, [this] { probeOwnRouter(); });
        });
    }
    if (m_probe->state() == QAbstractSocket::UnconnectedState) m_probe->connectToHost(host, port);
}

} // namespace mx

// SPDX-License-Identifier: GPL-3.0-or-later
// Soulseek: settings, log in / out, listeners, status, diagnostics, private messages.
#include "slsk_plugin_impl.h"
#include "slsk_source.h"
#include "slsk_upload.h"

#include "mx/net_policy.h"
#include "mx/settings_keys.h"
#include "mx/soulseek_account.h"
#include "mx/ui_text.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QRandomGenerator>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>

namespace mx {
mx::NetworkPlugin *createSoulseekPlugin(QObject *parent) { return new mx::slsk::SoulseekPlugin(parent); }
}

namespace mx::slsk {

namespace {
// 160 to 176 are other programs; 177 is for programs without a number of their own, with a minor
// version of their choice ("Major Versions" in the protocol documentation)
constexpr quint32 kMajorVersion = 177;
constexpr quint32 kMinorVersion = 511;
constexpr int kLoginTimeoutMs = 30000;
constexpr int kMaxRetryMs = 30 * 60 * 1000;
}

// ---------------------------------------------------------------- SearchPace
double SearchPace::tokens(qint64 now) const
{
    if (m_tokens < 0) return burst;
    return qMin<double>(burst, m_tokens + double(now - m_at) / double(qMax<qint64>(1, everyMs)));
}

bool SearchPace::take(qint64 now)
{
    const double t = tokens(now);
    if (t < 1) return false;
    m_tokens = t - 1;
    m_at = now;
    return true;
}

qint64 SearchPace::waitMs(qint64 now) const
{
    const double t = tokens(now);
    return t >= 1 ? 0 : qint64((1 - t) * double(everyMs)) + 1;
}

// ---------------------------------------------------------------- life
SoulseekPlugin::SoulseekPlugin(QObject *parent) : NetworkPlugin(parent)
{
    m_clock.start();
    m_retry.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, [this] { login(); });
    m_loginTimer.setSingleShot(true);
    connect(&m_loginTimer, &QTimer::timeout, this, [this] { retryLater(MX_TT("the server did not answer")); });
    m_tick.setInterval(1000);
    connect(&m_tick, &QTimer::timeout, this, &SoulseekPlugin::tick);
    m_flush.setSingleShot(true);
    m_flush.setInterval(300);
    connect(&m_flush, &QTimer::timeout, this, &SoulseekPlugin::flushHits);
    m_pump.setSingleShot(true);
    connect(&m_pump, &QTimer::timeout, this, [this] { pumpPierces(); });
    m_work.setMaxThreadCount(1);
    checkPace.burst = 30;
    checkPace.everyMs = 200;
    m_replyPace.burst = 50;
    m_replyPace.everyMs = 100;
    m_answerPace.burst = 20;
    m_answerPace.everyMs = 200;
    m_uploads = new UploadQueue(this);
}

SoulseekPlugin::~SoulseekPlugin()
{
    *m_alive = false;
    m_work.clear();
    if (m_started) stop();
    const auto src = m_sources;
    m_sources.clear();
    for (SlskSource *s : src) s->pluginGone();
    delete m_uploads;
    m_uploads = nullptr;
    m_work.waitForDone();
}

QString SoulseekPlugin::setting(const QString &key) const { return m_ctx.settings ? m_ctx.settings->s(key) : QString(); }

void SoulseekPlugin::log(const QString &t) { emit logMessage(t); }   // the core writes it to the log

void SoulseekPlugin::init(const mx::PluginContext &ctx)
{
    m_ctx = ctx;
    if (m_ctx.uploadSlots) connect(m_ctx.uploadSlots, &mx::UploadSlots::slotsFreed, m_uploads, &UploadQueue::promote);
    if (!m_ctx.settings) return;
    connect(m_ctx.settings, &mx::Settings::changed, this, [this](const QString &key, const QVariant &) {
        if (!m_started) return;
        if (key == QString(keys::soulseek::UserName) || key == QString(keys::soulseek::Password) || key == QString(keys::soulseek::Server)) {
            // never a login with a half typed account or server: a new name would be made an account, and any
            // server gets the password. The user presses Log In
            if (m_login != NeedsAccount && !accountConfirmed()) logout(NeedsAccount, mx::TypedText());
            else if (m_login == NeedsAccount) emitStatus();
        } else if (key == QString(keys::soulseek::Port) || key == QString(keys::soulseek::Obfuscation)) {
            QTimer::singleShot(0, this, [this] {
                if (m_started && m_sock) { listen(); sendPorts(); }
            });
        }
    });
}

void SoulseekPlugin::start()
{
    if (m_started) return;
    m_started = true;
    m_failures = 0;
    m_tick.start();
    login();
}

void SoulseekPlugin::stop()
{
    if (!m_started) return;
    m_started = false;
    m_tick.stop();
    const auto searches = m_searches;
    for (const auto &s : searches) if (!s->done) emit searchDone(s->q.id);
    logout(LoggedOut, mx::TypedText());
}

void SoulseekPlugin::connectServer(const QString &)
{
    if (!m_started || m_login == LoggedIn || m_login == LoggingIn || m_login == Connecting) return;
    m_failures = 0;
    login();
}

void SoulseekPlugin::disconnectServer(const QString &)
{
    if (m_started) logout(LoggedOut, MX_TT("Logged out"));
}

// ---------------------------------------------------------------- login
bool SoulseekPlugin::listen()
{
    delete m_listen;
    delete m_listenObf;
    m_listen = m_listenObf = nullptr;
    m_port = m_obfPort = 0;
    m_listenError.clear();
    bool may = true;
    QString why;
    const QHostAddress on = mx::netpolicy::listenAddress(m_ctx.settings, &may, &why);
    if (!may || (m_ctx.settings && mx::netpolicy::fromSettings(m_ctx.settings).proxy.active())) {
        m_listenError = why.isEmpty() ? MX_TT("a proxy is set") : mx::TypedText::either(why);   // a text of netpolicy
        return false;   // we can still connect to the others, also when they ask for it
    }
    auto open = [&](bool obf, int from) {
        auto *s = new QTcpServer(this);
        connect(s, &QTcpServer::newConnection, this, [this, s, obf] { onIncoming(s, obf); });
        mx::netpolicy::keepAccepting(s, QStringLiteral("TCP listener"), [this](const QString &t) { log(t); });   // [iss-11] #37
        bool ok = false;
        for (int i = 0; i < 10 && !ok; ++i) ok = from == 0 ? s->listen(on, 0) : from + i < 65536 && s->listen(on, quint16(from + i));
        if (!ok) ok = s->listen(on, 0);
        if (!ok) {
            m_listenError = mx::TypedText::either(s->errorString());
            delete s;
            s = nullptr;
        }
        return s;
    };
    const int want = m_ctx.settings ? m_ctx.settings->i(keys::soulseek::Port) : 0;
    m_listen = open(false, want);
    m_port = m_listen ? m_listen->serverPort() : 0;
    if (m_port && m_ctx.settings && m_ctx.settings->b(keys::soulseek::Obfuscation)) {
        m_listenObf = open(true, want == 0 || m_port >= 65535 ? 0 : m_port + 1);
        m_obfPort = m_listenObf ? m_listenObf->serverPort() : 0;
    }
    return m_port != 0;
}

QTcpSocket *SoulseekPlugin::newSocket(QString *why)
{
    auto *s = new QTcpSocket;
    if (mx::netpolicy::prepareTcp(s, m_ctx.settings, why)) return s;
    delete s;
    return nullptr;
}

bool SoulseekPlugin::accountConfirmed() const
{
    const QString user = setting(keys::soulseek::UserName), pass = setting(keys::soulseek::Password);
    return !user.isEmpty() && !pass.isEmpty()
           && setting(keys::soulseek::Confirmed) == mx::soulseekAccountMark(user, pass, setting(keys::soulseek::Server));
}

void SoulseekPlugin::login()
{
    if (!m_started) return;
    m_retry.stop();
    logout(LoggedOut, mx::TypedText(), true);
    const QString user = setting(keys::soulseek::UserName), pass = setting(keys::soulseek::Password);
    if (!accountConfirmed()) {   // whoever starts us: the user's Log In decides about the account
        m_uploads->wentOffline();   // [share-gnut] no login follows by itself
        m_login = NeedsAccount;
        m_stateText.clear();
        emitStatus();
        return;
    }
    m_user = user;
    m_pass = pass;
    QString why;
    if (!validUserName(user, &why)) {
        logout(Refused, mx::TypedText::either(why));   // one of the whole texts of validUserName()
        return;
    }
    m_server = setting(keys::soulseek::Server).trimmed();
    if (m_server.isEmpty()) m_server = QStringLiteral("server.slsknet.org:2242");
    const int colon = int(m_server.lastIndexOf(QLatin1Char(':')));
    const QString host = colon > 0 ? m_server.left(colon) : m_server;
    const int port = colon > 0 ? m_server.mid(colon + 1).toInt() : 2242;
    if (host.isEmpty() || port < 1 || port > 65535) {
        logout(Refused, MX_TT("The server address \"%1\" is not valid").user(m_server));
        return;
    }
    m_sock = newSocket(&why);
    if (!m_sock) {
        retryLater(mx::TypedText::either(why));   // a text of netpolicy or of the system
        return;
    }
    m_sock->setParent(this);
    listen();
    buildShares();   // ready by the time others can ask
    m_login = Connecting;
    m_stateText.clear();
    QTcpSocket *s = m_sock;
    connect(s, &QTcpSocket::connected, this, [this, s] {
        s->setSocketOption(QAbstractSocket::KeepAliveOption, 1);
        m_login = LoggingIn;
        const QByteArray u = m_user.toLatin1(), p = m_pass.toUtf8();
        Writer w;
        w.str(u).str(p).u32(kMajorVersion);
        w.str(QCryptographicHash::hash(u + p, QCryptographicHash::Md5).toHex()).u32(kMinorVersion);
        sendServer(srv::Login, w.d);
        emitStatus();
    });
    connect(s, &QTcpSocket::readyRead, this, &SoulseekPlugin::onServerReadyRead);
    connect(s, &QTcpSocket::disconnected, this, [this, s] {
        // the last words may come together with the end ("somebody else logged in with your name"): they
        // decide whether we come back
        if (s->bytesAvailable() > 0) onServerReadyRead();
        if (m_sock != s) return;
        // closed before the answer to a login: the server shuts out this address or account for a while
        if (m_login == LoggingIn) retryLater(MX_TT("the server closed the connection without an answer"), 5 * 60 * 1000);
        else if (m_login == LoggedIn) retryLater(MX_TT("the connection to the server was lost"));
    });
    connect(s, &QTcpSocket::errorOccurred, this, [this, s](QAbstractSocket::SocketError) {
        if (m_login == Connecting) retryLater(mx::TypedText::either(s->errorString()));
    });
    m_loginTimer.start(kLoginTimeoutMs);
    s->connectToHost(host, quint16(port));
    emitStatus();
}

// Ends the server connection and everything that depends on it.
void SoulseekPlugin::logout(LoginState next, const mx::TypedText &text, bool reconnect)
{
    const LoginState was = m_login;
    m_loginTimer.stop();
    m_retry.stop();
    if (m_sock) {
        m_sock->disconnect(this);
        if (m_sock->state() == QAbstractSocket::ConnectedState) m_sock->disconnectFromHost();
        else m_sock->abort();
        m_sock->deleteLater();
        m_sock = nullptr;
    }
    m_in = FrameReader();
    m_login = next;
    m_stateText = text;
    m_wantSearches = false;
    m_parent = nullptr;
    m_candidates.clear();
    m_checks.clear();
    m_held.clear();
    m_hosts.clear();
    m_lanRefused.clear();
    m_hidden = false;
    m_toldLevel = -1;
    m_toldRoot.clear();
    m_toldAt = -100000;
    m_countsLogged[0] = m_countsLogged[1] = 0xffffffffu;   // [share-gnut] said again after the next login
    m_pierces.clear();
    // [share-gnut] before the waits end: an upload being asked or dialled goes back to its place, not one try down.
    // A lost server connection does not end the uploads: their file connections are the users' own, and the
    // queue is the order in which they asked (before, every row ended with "Not logged in to Soulseek")
    if (m_started && (reconnect || next == WaitingRetry)) {
        const QPair<int, int> kept = m_uploads->serverLost();
        if (kept.first + kept.second > 0 && was == LoggedIn)
            log(QStringLiteral("server connection lost: %1 uploads go on, %2 queued keep their places")
                    .arg(QString::number(kept.first), QString::number(kept.second)));
    } else {
        m_uploads->wentOffline();
    }
    const auto waits = m_waits.values();
    for (Wait *w : waits)
        if (m_waits.key(w, 0) != 0) finishWait(w, nullptr, MX_TR("not logged in to Soulseek"));
    const auto links = m_links;
    for (PeerLink *l : links) l->close();
    m_links.clear();
    m_peers.clear();
    m_addr.clear();
    m_answering = 0;
    for (const auto &s : std::as_const(m_searches)) mapSearchEnded(s.get());   // [maps-1]
    m_mapFromServerAt = -1;
    m_searches.clear();
    const auto src = m_sources;
    for (SlskSource *s : src) s->wentOffline();
    const auto br = m_browses;
    m_browses.clear();
    for (const Browse &b : br) emit browseFailed(b.id, b.user, MX_TR("Not logged in to Soulseek"));
    const QStringList who = m_whois.keys();
    for (const QString &u : who) finishWhois(u, MX_TR("Not logged in to Soulseek"));
    if (next != Connecting && next != WaitingRetry) {
        delete m_listen;
        delete m_listenObf;
        m_listen = m_listenObf = nullptr;
        m_port = m_obfPort = 0;
        m_pass.clear();
    }
    for (const QString &u : std::as_const(m_hotlist)) {
        mx::UserRef r;
        r.net = net();
        r.id = r.name = u;
        emit m_chat.userPresence(r, false, -1, QString());
    }
    emitStatus();
}

void SoulseekPlugin::retryLater(const mx::TypedText &whyTyped, int baseMs)
{
    const QString why = whyTyped.english();   // texts of ours or a socket error: no value of someone else
    const int base = qMax(baseMs > 0 ? qMin(baseMs, timing.reconnectBaseMs * 20) : 0, timing.reconnectBaseMs);
    qint64 ms = qMin<qint64>(kMaxRetryMs, qint64(base) << qMin(m_failures, 8));
    ms += QRandomGenerator::global()->bounded(int(ms / 5) + 1);   // not everybody at once after a server restart
    ++m_failures;
    log(QStringLiteral("not connected: %1, trying again in %2 seconds").arg(why, QString::number((ms + 999) / 1000)));
    logout(WaitingRetry, MX_TT("Trying again soon: %1").arg(whyTyped));
    if (m_started) m_retry.start(int(ms));
}

void SoulseekPlugin::sendServer(quint32 code, const QByteArray &body)
{
    if (!m_sock || (m_login != LoggedIn && code != srv::Login)) return;
    const QByteArray f = frame32(code, body);
    m_sock->write(f);
    account(true, f.size());
}

void SoulseekPlugin::account(bool up, qint64 wire, bool transfer)
{
    if (!m_ctx.limiter || wire <= 0) return;
    const auto d = up ? mx::RateLimiter::Up : mx::RateLimiter::Down;
    if (transfer) m_ctx.limiter->accountTraffic(d, net(), wire, 0);
    else m_ctx.limiter->accountExempt(d, net(), wire, 0);   // servers and searches are never slowed down
}

// ---------------------------------------------------------------- status
mx::NetworkStatus SoulseekPlugin::status() const
{
    mx::NetworkStatus st;
    st.net = net();
    st.listenPort = m_port;
    switch (m_login) {
    case NeedsAccount:
        st.state = mx::ConnState::Disabled;
        st.statusText = setting(keys::soulseek::UserName).isEmpty() || setting(keys::soulseek::Password).isEmpty()
                            ? MX_TT("Needs a user name and a password (Settings, Soulseek)")
                            : MX_TT("Press Log In (Settings, Soulseek) to use the new user name and password");
        break;
    case LoggedOut:
        st.state = mx::ConnState::Disconnected;
        st.statusText = m_stateText.isEmpty() ? MX_TT("Not connected") : m_stateText;
        break;
    case WaitingRetry:
        st.state = mx::ConnState::Connecting;
        st.statusText = m_stateText;
        break;
    case Connecting:
        st.state = mx::ConnState::Connecting;
        st.statusText = MX_TT("Connecting to the server...");
        break;
    case LoggingIn:
        st.state = mx::ConnState::Connecting;
        st.statusText = MX_TT("Logging in...");
        break;
    case LoggedIn:
        st.state = mx::ConnState::Connected;
        st.statusText = MX_TT("Logged in");   // without the name: it also goes into the Connection Test report
        st.peers = 1;
        st.primaryLinks = 1;
        st.firewalled = m_port == 0 || m_hidden;
        if (m_ownIp) st.externalAddress = ipText(m_ownIp);
        break;
    case Refused:
    case Kicked:
        st.state = mx::ConnState::Error;
        st.statusText = m_stateText;
        break;
    }
    return st;
}

void SoulseekPlugin::emitStatus()
{
    const mx::NetworkStatus st = status();
    if (st.state == m_last.state && st.statusText == m_last.statusText && st.listenPort == m_last.listenPort
        && st.firewalled == m_last.firewalled && st.externalAddress == m_last.externalAddress)
        return;
    m_last = st;
    emit statusChanged(st);
    emit serversChanged();
}

QList<mx::ServerEntry> SoulseekPlugin::servers() const
{
    if (m_login == NeedsAccount || (!m_started && m_server.isEmpty())) return {};
    mx::ServerEntry e;
    e.net = net();
    e.id = e.address = m_server.isEmpty() ? setting(keys::soulseek::Server) : m_server;
    e.name = MX_TR("Soulseek server");
    e.state = m_started ? status().state : mx::ConnState::Disconnected;
    e.description = status().statusText;
    e.ownName = e.ownDescription = true;   // [lang-1]
    e.isStatic = true;
    return {e};
}

mx::UserRef SoulseekPlugin::localUser() const
{
    mx::UserRef u;
    if (m_login != LoggedIn) return u;
    u.net = net();
    u.id = u.name = m_user;
    return u;
}

// ---------------------------------------------------------------- diagnostics
// [iss-11] estimates: a peer link with its buffers ~64 KB, a known address ~100 bytes, a search ~2 KB
QList<mx::MemoryUse> SoulseekPlugin::memoryUse() const
{
    return {{QStringLiteral("Soulseek peer links"), qint64(m_links.size()), qint64(m_links.size()) * 64 * 1024},
            {QStringLiteral("Soulseek addresses known"), qint64(m_addr.size()), qint64(m_addr.size()) * 100},
            {QStringLiteral("Soulseek searches"), qint64(m_searches.size()), qint64(m_searches.size()) * 2048}};
}

mx::PluginDiagnostics SoulseekPlugin::diagnostics() const
{
    mx::PluginDiagnostics d;
    d.valid = true;
    if (m_login == NeedsAccount || m_login == LoggedOut) return d;
    auto bind = [&](quint16 port, int want, const QString &purpose) {
        mx::PortBinding b;
        b.proto = QStringLiteral("TCP");
        b.port = port ? port : want;
        b.ok = port != 0;
        b.error = port ? mx::TypedText() : m_listenError;
        b.purpose = purpose;
        d.bindings << b;
    };
    const int want = m_ctx.settings ? m_ctx.settings->i(keys::soulseek::Port) : 2234;
    bind(m_port, want, MX_TR("Soulseek users"));
    if (m_obfPort) bind(m_obfPort, want + 1, MX_TR("Soulseek users (obfuscated)"));
    if (m_hidden) {
        d.tcpIn = mx::Reach::No;
        d.tcpEvidence = MX_TT("a router or container shows its own address for everybody who connects");
    } else if (m_lastIncoming >= 0) {
        d.tcpIn = mx::Reach::Yes;
        d.tcpEvidence = MX_TT("%1 from other users came in").arg(mx::typedNoun(m_incomingCount, MX_TR("connection")));
    }
    if (m_ownIp) {
        d.externalAddress = ipText(m_ownIp);
        d.externalSeenBy = MX_TT("Soulseek server");
    }
    const QString host = m_server.section(QLatin1Char(':'), 0, 0);
    if (!host.isEmpty() && QHostAddress(host).isNull()) d.hosts << host;
    d.connectAttempts = m_dialled;
    d.connectOk = m_dialledOk;
    if (m_lastIncoming >= 0 && m_clock.elapsed() - m_lastIncoming < 15 * 60 * 1000) d.incomingConnections = m_incomingCount;
    return d;
}

void SoulseekPlugin::recheckConnectivity()
{
    if (m_login == WaitingRetry) login();
}

void SoulseekPlugin::portMappingChanged(const mx::PortMapping &m)
{
    if (m.proto != QLatin1String("TCP")) return;
    if (m.result == mx::PortMapping::Mapped && m.externalPort > 0) m_mapped.insert(m.internalPort, m.externalPort);
    else m_mapped.remove(m.internalPort);
    if (m.internalPort == m_port || m.internalPort == m_obfPort) sendPorts();
}

// ---------------------------------------------------------------- users
void SoulseekPlugin::setHotlist(const QList<mx::UserRef> &users)
{
    QSet<QString> now;
    for (const mx::UserRef &u : users) if (u.net == net() && !u.id.isEmpty()) now.insert(u.id);
    for (const QString &u : std::as_const(m_hotlist)) if (!now.contains(u)) sendServer(srv::UnwatchUser, Writer().str(u).d);
    for (const QString &u : std::as_const(now)) if (!m_hotlist.contains(u)) sendServer(srv::WatchUser, Writer().str(u).d);
    m_hotlist = now;
}

void SoulseekPlugin::setIgnored(const QList<mx::UserRef> &users)
{
    m_ignored.clear();
    for (const mx::UserRef &u : users)
        if (u.net == net() || u.net == mx::Net::Unknown) m_ignored.insert(u.id.isEmpty() ? u.name : u.id);
    m_uploads->dropRefused();
}

void SoulseekPlugin::sendPrivateMessage(const mx::UserRef &to, const QString &text)
{
    if (!loggedIn()) {
        mx::ChatMessage m;
        m.kind = mx::ChatKind::Error;
        m.from = to;
        m.time = QDateTime::currentDateTime();
        m.text = MX_TR("The message was not sent: not logged in to Soulseek.");
        emit m_chat.messageReceived(m);
        return;
    }
    // one line per message there
    for (const QString &line : text.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
        sendServer(srv::MessageUser, Writer().str(to.id).str(line.left(2000)).d);
}

// ---------------------------------------------------------------- uploads
void SoulseekPlugin::setSharedFiles(const QList<mx::SharedFile> &files)
{
    // [net-611] files that left (unshared, or their folder switched off for Soulseek): until the new list is built, the
    // old one is not used. Searches are not answered, a browse and the requests of others wait as at login (onPeerMessage
    // holds them while the list is not ready), and their running uploads end now
    QSet<QString> now;
    now.reserve(files.size());
    for (const mx::SharedFile &f : files) now.insert(f.path);
    m_goneNow.clear();
    for (const mx::SharedFile &f : std::as_const(m_shared))
        if (!now.contains(f.path)) m_goneNow.insert(f.path);
    if (!m_goneNow.isEmpty()) {
        m_sharesReady = false;
        m_sharesMessage.clear();
    }
    m_shared = files;
    m_sharedRoots = m_ctx.library ? m_ctx.library->sharedFolderPaths() : QStringList();   // [share-gnut]
    m_sharesDirty = true;
    if (m_login == LoggedIn || m_login == LoggingIn || m_login == Connecting) buildShares();   // else the next login does it
    if (!m_goneNow.isEmpty() && m_uploads) m_uploads->dropRefused();
}

void SoulseekPlugin::cancelUpload(const QString &id) { m_uploads->cancel(id); }
bool SoulseekPlugin::startUploadNow(const QString &id) { return m_uploads->startNow(id); }
bool SoulseekPlugin::setUploadPriority(const QString &id, int p) { return m_uploads->setPriority(id, p); }

// ---------------------------------------------------------------- once a second
void SoulseekPlugin::tick()
{
    const qint64 now = m_clock.elapsed();
    if (m_login != LoggedIn) {
        if (m_started) m_uploads->tick();   // [share-gnut] uploads kept while the server is away go on and are watched
        return;
    }
    if (now - m_lastPing > 5 * 60 * 1000) {
        m_lastPing = now;
        sendServer(srv::ServerPing);
    }
    const auto waits = m_waits.values();
    for (Wait *w : waits) if (m_waits.key(w, 0) != 0) checkWait(w);
    const auto links = m_links;
    for (PeerLink *l : links) {
        if (l->isClosed()) continue;
        if (l == m_parent) {
            if (l->idleMs() > timing.parentMs) l->close();   // (its end makes us look for another one)
            continue;
        }
        if (m_candidates.contains(l)) {
            if (now - m_candidates.value(l).at > timing.candidateMs) l->close();
            continue;
        }
        const bool busy = l->pendingBytes() > 0 || [&] { for (const Browse &b : m_browses) if (b.user.id == l->user()) return true; return false; }();
        // (idle: neither side sends, or does not read what waits for it)
        if (l->idleMs() > (l->pendingBytes() > 0 ? 30000 : busy ? 120000 : l->brief ? 8000 : 45000)) l->close();
    }
    // a login that held counts as one; before that the pauses between the tries go on growing (two programs
    // with the same name would push each other out for ever)
    if (m_failures > 0 && now - m_loggedInAt > timing.steadyMs) m_failures = 0;
    m_parentSearches = 0;
    if (m_wantSearches) tellBranch();
    for (auto it = m_checks.begin(); it != m_checks.end();) {
        if (now - it->at < 15000) { ++it; continue; }
        const Check c = *it;   // the server did not answer
        it = m_checks.erase(it);
        if (c.link) c.link->drop();
    }
    for (auto it = m_hosts.begin(); it != m_hosts.end();)
        it = now - it->seen > 60000 && it->liarUntil <= now ? m_hosts.erase(it) : std::next(it);
    pumpPierces();
    sendDueSearches();
    for (int i = int(m_browses.size()) - 1; i >= 0; --i)
        if (now - m_browses.at(i).at > 10 * 60 * 1000) {
            const Browse b = m_browses.takeAt(i);
            emit browseFailed(b.id, b.user, MX_TR("The user did not answer"));
        }
    const QStringList who = m_whois.keys();
    for (const QString &u : who) if (now - m_whois.value(u).at > 20000) finishWhois(u, m_whois.value(u).stats ? QString() : MX_TR("The user did not answer"));
    if (now - m_answerLoggedAt >= 60000) logAnswerSummary();   // [share-gnut]
    if (m_answeredSearches > 0) {
        emit incomingSearches(m_answeredSearches);
        m_answeredSearches = 0;
    }
    m_uploads->tick();
    const auto src = m_sources;
    for (SlskSource *s : src) s->tick();
}

} // namespace mx::slsk

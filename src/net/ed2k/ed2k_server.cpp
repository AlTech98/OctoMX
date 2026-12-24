// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed2k_server.h"
#include "mx/disk_writer.h"
#include "ed2k_core.h"
#include "ed2k_io.h"
#include "ed2k_opcodes.h"
#include "ed2k_tags.h"
#include "mx/log_text.h"
#include "mx/ui_text.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QRandomGenerator>
#include <QtCore/QRegularExpression>
#include <QtCore/QSaveFile>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <algorithm>
#include <limits>

namespace mx::ed2k {

// [small-604] #56 over https (the same file the same host served over http until 6.02: same bytes, checked 2026-12-15,
// 19 servers); emuling.gitlab.io (9 servers) only when that fails
static const char *const kDefaultServerListUrl =
    "https://upd.emule-security.org/server.met https://emuling.gitlab.io/server.met";

// ================================================================ ServerConnection
ServerConnection::ServerConnection(Ed2kCore *core, const ServerInfo &info, bool obfuscated, QObject *parent)
    : QObject(parent), m_core(core), m_info(info), m_obfuscated(obfuscated)
{
    m_loginTimeout.setSingleShot(true);
    m_loginTimeout.setInterval(45000);
    connect(&m_loginTimeout, &QTimer::timeout, this, [this] { close(MX_TR("login timeout")); });
    m_keepAlive.setInterval(60000);
    connect(&m_keepAlive, &QTimer::timeout, this, [this] {
        // eMule-style keep-alive: an empty OP_OFFERFILES after 15 min of silence
        if (m_state == Connected && m_lastSend.isValid() && m_lastSend.elapsed() > 15 * 60 * 1000) {
            Writer w; w.u32(0);
            send(OP_OFFERFILES, w.data());
        }
    });
}

ServerConnection::~ServerConnection()
{
    if (m_conn) m_conn->disconnect(this);
}

void ServerConnection::start()
{
    m_conn = new Ed2kConnection(this);
    m_conn->setMeter(m_core->ctx().limiter);   // [glue-3] server traffic in the bandwidth graph
    m_conn->setPolicySettings(m_core->ctx().settings);   // [net-2] proxy / adapter
    m_conn->setIdleTimeoutMs(0);
    m_conn->setConnectTimeoutMs(20000);
    m_conn->setMaxPacket(4 * 1024 * 1024);
    connect(m_conn, &Ed2kConnection::connected, this, &ServerConnection::onConnected);
    connect(m_conn, &Ed2kConnection::packetReceived, this, &ServerConnection::onPacket);
    connect(m_conn, &Ed2kConnection::closed, this, [this](const QString &why) {
        if (m_state == Closed) return;
        m_state = Closed;
        m_loginTimeout.stop();
        m_keepAlive.stop();
        emit closed(why);
    });
    const quint16 port = (m_obfuscated && m_info.obfuscationTcpPort) ? m_info.obfuscationTcpPort : m_info.port;
    if (m_obfuscated) m_conn->useServerObfuscation();
    m_state = Connecting;
    m_loginTimeout.start();
    if (m_info.ip == 0 && !m_info.dynHost.isEmpty()) m_conn->connectToHost(m_info.dynHost, port);
    else m_conn->connectTo(m_info.ip, port);
}

void ServerConnection::close(const QString &reason)
{
    if (m_state == Closed) return;
    if (m_conn) m_conn->close(reason);   // emits closed() → our handler
    else { m_state = Closed; emit closed(reason); }
}

void ServerConnection::send(quint8 opcode, const QByteArray &payload, bool allowPack)
{
    if (!m_conn || m_state == Closed) return;
    const bool pack = allowPack && (m_tcpFlags & SRV_TCPFLG_COMPRESSION);
    m_conn->sendPacket(PROT_EDONKEY, opcode, payload, pack);
    m_lastSend.restart();
    m_lastOpcode = opcode;
}

void ServerConnection::onConnected()
{
    m_state = LoggingIn;
    m_tcpConnected = true;
    Writer w;
    w.hash16(m_core->userHash()).u32(0).u16(m_core->tcpPort());
    quint32 flags = SRVCAP_ZLIB | SRVCAP_NEWTAGS | SRVCAP_LARGEFILES | SRVCAP_UNICODE;
    if (m_core->cryptSupported()) flags |= SRVCAP_SUPPORTCRYPT;
    if (m_core->cryptRequested()) flags |= SRVCAP_REQUESTCRYPT;
    if (m_core->cryptRequired()) flags |= SRVCAP_REQUIRECRYPT;
    TagList tags;
    tags << Tag::makeStr(CT_NAME, m_core->nick())
         << Tag::makeInt(CT_VERSION, EDONKEYVERSION)
         << Tag::makeInt(CT_SERVER_FLAGS, flags)
         << Tag::makeInt(CT_EMULE_VERSION, m_core->emuleVersionTag());
    writeTagList(w, tags, false);
    send(OP_LOGINREQUEST, w.data());
}

void ServerConnection::onPacket(const Packet &p)
{
    Reader r(p.payload);
    switch (p.opcode) {
    case OP_SERVERMESSAGE: {
        const QString msg = r.str16();
        if (r.ok()) {
            for (const QString &line : msg.split(QRegularExpression(QStringLiteral("[\r\n]+")), Qt::SkipEmptyParts))
                emit serverMessage(line.trimmed().left(500));
        }
        break;
    }
    case OP_IDCHANGE: {
        const quint32 id = r.u32();
        if (!r.ok()) { close(MX_TR("bad OP_IDCHANGE")); return; }
        if (r.remaining() >= 4) m_tcpFlags = r.u32();
        if (r.remaining() >= 12) {
            r.u32();   // aux port
            const quint32 rip = r.u32();
            const quint32 obfPort = r.u32();
            if (!isLowId(rip)) m_reportedIp = rip;
            if (obfPort && obfPort < 65536) m_info.obfuscationTcpPort = quint16(obfPort);
        }
        if (!isLowId(id)) m_reportedIp = id;
        if (id == 0) { close(MX_TR("server refused the login (ID 0)")); return; }
        m_clientId = id;
        const bool first = (m_state != Connected);
        m_state = Connected;
        m_loginTimeout.stop();
        m_keepAlive.start();
        if (first) m_loginClock.start();
        emit loggedIn();
        break;
    }
    case OP_SERVERSTATUS: {
        const quint32 users = r.u32();
        const quint32 files = r.u32();
        if (r.ok()) { m_info.users = users; m_info.files = files; emit statusUpdated(users, files); }
        break;
    }
    case OP_SERVERIDENT: {
        r.hash16(); r.u32(); r.u16();
        TagList tags;
        if (!readTagList(r, &tags, 64)) break;
        QString name, desc;
        if (const Tag *t = findTag(tags, quint8(ST_SERVERNAME))) if (t->isStr()) name = t->str.left(256);
        if (const Tag *t = findTag(tags, quint8(ST_DESCRIPTION))) if (t->isStr()) desc = t->str.left(512);
        if (!name.isEmpty()) m_info.name = name;
        if (!desc.isEmpty()) m_info.description = desc;
        emit identUpdated(name, desc);
        break;
    }
    case OP_SEARCHRESULT: {
        QList<SearchResultEntry> res;
        bool more = false;
        if (parseSearchResults(p.payload, &res, &more)) emit searchResults(res, more);
        else emit searchResults({}, false);
        break;
    }
    case OP_FOUNDSOURCES:
    case OP_FOUNDSOURCES_OBFU: {
        const QByteArray hash = r.hash16();
        const quint8 count = r.u8();
        QList<PeerDescriptor> list;
        for (int i = 0; i < count && r.ok(); ++i) {
            PeerDescriptor d;
            const quint32 id = r.u32();
            d.port = r.u16();
            if (p.opcode == OP_FOUNDSOURCES_OBFU) {
                d.cryptOptions = r.u8();
                if (d.cryptOptions & 0x80) d.userHash = r.hash16();
                d.cryptOptions &= 0x7F;
            }
            if (!r.ok()) break;
            if (isLowId(id)) { d.lowId = id; d.serverIp = m_info.ip; d.serverPort = m_info.port; }
            else d.ip = id;
            d.fileHash = hash;
            if (d.isValid()) list.append(d);
        }
        if (hash.size() == 16) emit sourcesFound(hash, list);
        break;
    }
    case OP_CALLBACKREQUESTED: {
        const quint32 ip = r.u32();
        const quint16 port = r.u16();
        quint8 crypt = 0;
        QByteArray uh;
        if (r.remaining() >= 17) { crypt = r.u8(); uh = r.hash16(); }
        if (r.ok() && ip && port) emit callbackRequested(ip, port, crypt, uh);
        break;
    }
    case OP_CALLBACK_FAIL: emit callbackFailed(); break;
    case OP_REJECT: emit rejected(); break;
    case OP_SERVERLIST: {
        const quint8 n = r.u8();
        QList<ServerInfo> list;
        for (int i = 0; i < n && r.ok(); ++i) {
            ServerInfo s;
            s.ip = r.u32();
            s.port = r.u16();
            if (r.ok() && s.port && isRoutableIp(s.ip)) list.append(s);
        }
        if (!list.isEmpty()) emit serverListReceived(list);
        break;
    }
    case OP_USERS_LIST:
    case OP_DISCONNECT:
    default:
        break;
    }
}

void ServerConnection::sendSearch(const QByteArray &payload) { send(OP_SEARCHREQUEST, payload); }
void ServerConnection::sendQueryMore() { send(OP_QUERY_MORE_RESULT, QByteArray()); }

void ServerConnection::sendGetSources(const QByteArray &hash, qint64 size)
{
    Writer w;
    w.hash16(hash);
    if (size > 0xFFFFFFFFLL) {
        if (!(m_tcpFlags & SRV_TCPFLG_LARGEFILES)) return;
        w.u32(0).u64(quint64(size));
    } else {
        w.u32(quint32(size));
    }
    const bool obfu = m_core->cryptSupported() && (m_tcpFlags & SRV_TCPFLG_TCPOBFUSCATION);
    send(obfu ? OP_GETSOURCES_OBFU : OP_GETSOURCES, w.data());
}

void ServerConnection::sendCallbackRequest(quint32 lowId)
{
    Writer w; w.u32(lowId);
    send(OP_CALLBACKREQUEST, w.data());
}

void ServerConnection::sendOfferFiles(const QList<mx::SharedFile> &files, bool complete)
{
    sendOfferFiles(files, QList<bool>(files.size(), complete));
}

void ServerConnection::sendOfferFiles(const QList<mx::SharedFile> &files, const QList<bool> &completeList)
{
    const bool newTags = m_tcpFlags & SRV_TCPFLG_NEWTAGS;
    const bool intTypes = m_tcpFlags & SRV_TCPFLG_TYPETAGINTEGER;
    Writer w;
    w.u32(quint32(files.size()));
    for (qsizetype i = 0; i < files.size(); ++i) {
        const mx::SharedFile &f = files[i];
        const bool complete = completeList.value(i, true);
        w.hash16(f.hashes.ed2k);
        if (m_tcpFlags & SRV_TCPFLG_COMPRESSION) {
            w.u32(complete ? FILE_COMPLETE_ID : FILE_INCOMPLETE_ID).u16(complete ? FILE_COMPLETE_PORT : FILE_INCOMPLETE_PORT);
        } else if (!lowId()) {
            w.u32(m_clientId).u16(m_core->tcpPort());
        } else {
            w.u32(0).u16(0);
        }
        TagList tags;
        tags << Tag::makeStr(FT_FILENAME, f.name);
        if (f.size > 0xFFFFFFFFLL) {
            Tag lo; lo.type = TAGTYPE_UINT32; lo.id = FT_FILESIZE; lo.num = quint64(f.size) & 0xFFFFFFFFull;
            tags << lo << Tag::makeInt(FT_FILESIZE_HI, quint64(f.size) >> 32);
        } else {
            tags << Tag::makeInt(FT_FILESIZE, quint64(f.size));
        }
        const mx::MediaType mt = f.type != mx::MediaType::Any ? f.type : mx::mediaTypeForFileName(f.name);
        const QString ts = ed2kTypeForMedia(mt);
        if (!ts.isEmpty()) {
            if (intTypes) {
                int id = 0;
                switch (mt) {
                case mx::MediaType::Audio: id = 1; break;
                case mx::MediaType::Video: id = 2; break;
                case mx::MediaType::Image: id = 3; break;
                case mx::MediaType::Software: case mx::MediaType::Archive: id = 4; break;
                case mx::MediaType::Document: id = 5; break;
                default: break;
                }
                if (id) tags << Tag::makeInt(FT_FILETYPE, quint64(id));
            } else {
                tags << Tag::makeStr(FT_FILETYPE, ts);
            }
        }
        writeTagList(w, tags, newTags);
    }
    send(OP_OFFERFILES, w.data(), true);
}

// ================================================================ ServerManager
ServerManager::ServerManager(Ed2kCore *core) : QObject(core), m_core(core)
{
    m_clock.start();
    m_tick.setInterval(500);
    connect(&m_tick, &QTimer::timeout, this, &ServerManager::tick);
}

ServerManager::~ServerManager() = default;

static QList<ServerInfo> seedServers()
{
    static const struct { const char *addr; const char *name; } seeds[] = {
        {"176.123.5.89:4725", "eMule Sunrise"},
        {"85.17.116.222:6082", "ed2k-rust"},
        {"91.208.162.87:4232", "!! Sharing-Devils No.4 !!"},
        {"85.121.5.137:4232", "!! Sharing-Devils No.2 !!"},
        {"91.208.162.182:4232", "MO-Server"},
        {"213.141.198.207:4232", "Mazinga Server"},
        {"77.42.68.79:4232", "Nordic-Server"},
        {"212.95.35.240:4232", "eMule-Cosmic"},
        {"176.125.242.230:5555", "emule-qt.org - eNode"},
        {"146.19.248.158:4325", "!! Sharing-Devils No.1 !!"},
    };
    QList<ServerInfo> out;
    for (const auto &s : seeds) {
        const QString a = QString::fromLatin1(s.addr);
        const int c = int(a.indexOf(QLatin1Char(':')));
        ServerInfo i;
        i.ip = ipFromString(a.left(c));
        i.port = quint16(a.mid(c + 1).toUInt());
        i.name = QString::fromLatin1(s.name);
        out.append(i);
    }
    return out;
}

void ServerManager::load()
{
    QFile f(QDir(m_core->dataDir()).filePath(QStringLiteral("server.met")));
    QList<ServerInfo> list;
    QByteArray asked;   // [freeze-611] a list saved a moment ago that the writer has not written yet
    const bool pending = diskwriter::pending(f.fileName(), &asked);
    if (pending || f.open(QIODevice::ReadOnly)) {
        QString err;
        if (!parseServerMet(pending ? asked : f.read(16 * 1024 * 1024), &list, &err))
            emit log(QStringLiteral("server.met unreadable (%1), using built-in list").arg(err));
    }
    m_servers.clear();
    m_chosenId.clear();
    for (const ServerInfo &s : std::as_const(list)) if (s.chosen) m_chosenId = s.id();   // [share-ed2k] issue 55
    mergeServers(list, true);
    if (m_servers.isEmpty()) mergeServers(seedServers(), true);
    if (indexOf(m_chosenId) < 0) m_chosenId.clear();
    emit changed();
}

void ServerManager::save(bool waitForDisk)
{
    for (ServerInfo &s : m_servers) s.chosen = !m_chosenId.isEmpty() && s.id() == m_chosenId;   // [share-ed2k] issue 55
    // [freeze-611] written by the writer's thread (folders made, synced, put in place): on a busy disk its sync held
    // the window (measured); load() reads it only at the start
    const QString path = QDir(m_core->dataDir()).filePath(QStringLiteral("server.met"));
    diskwriter::replace(path, writeServerMet(m_servers));
    if (waitForDisk) diskwriter::flush(path);   // [freeze-611] the user's choice of a server (issue 55): kept as before
    m_dirty = false;
    m_lastSaveMs = m_clock.elapsed();
}

void ServerManager::start()
{
    if (m_running) return;
    m_running = true;
    m_manualDisconnect = false;
    m_nextAutoConnectMs = 0;
    for (ServerInfo &s : m_servers) { s.nextRetryMs = 0; s.pingedThisSession = false; s.udpPingTries = 0; }
    m_tick.start();
    const bool autoUpdate = m_core->cfg().b(QStringLiteral("ed2k/autoUpdateServerList"), true);
    if (autoUpdate || m_servers.size() < 3) {
        // the configured list first, then our known-good fallbacks
        QStringList urls = m_core->cfg().str(QStringLiteral("ed2k/serverListUrl"), QString())
                               .split(QRegularExpression(QStringLiteral("[\\s;,]+")), Qt::SkipEmptyParts);
        for (const QString &u : QString::fromLatin1(kDefaultServerListUrl).split(QLatin1Char(' ')))
            if (!urls.contains(u)) urls << u;
        fetchServerList(urls.join(QLatin1Char(' ')));
    }
    tick();
}

void ServerManager::stop()
{
    m_running = false;
    m_tick.stop();
    for (auto &a : m_attempts) if (a) { a->disconnect(this); a->close(QStringLiteral("stopping")); a->deleteLater(); }
    m_attempts.clear();
    if (m_current) { m_current->disconnect(this); m_current->close(QStringLiteral("stopping")); m_current->deleteLater(); }
    m_current = nullptr;
    const QList<quint32> ids = m_searches.keys();
    m_searches.clear();
    m_tcpQueue.clear();
    m_tcpActive = m_udpActive = 0;
    for (quint32 id : ids) { m_recorder.done(id); emit searchDone(id); }   // [maps-1]
    m_srcQueue.clear();
    m_udpSrcQueue.clear();
    m_offered.clear();
    save();
    emit connectedChanged();
    emit changed();
}

ServerConnection *ServerManager::current() const
{
    return (m_current && m_current->state() == ServerConnection::Connected) ? m_current.data() : nullptr;
}

// [iss-11] #42: why a try failed, for the list row and the status line
// [iss-11] #42 why a try failed: shown in the row (the server's message as it is), logged with that message marked
// (iss-10: the text of others is marked only in the log). `lower`: starting with a small letter, inside a sentence
// [lang-1] review 3: typed, a whole text for each place it goes (the start of the row, or inside a sentence); the
// reason is a text of ours or the socket's (translated only when it is one of ours as a whole)
mx::TypedText ServerManager::failureText(const ServerConnection *c, const QString &reason, bool lower) const
{
    const QString msg = refusalMessage(c);
    if (reason == QLatin1String("login timeout"))
        return lower ? MX_TT("no answer to the login within 45 s") : MX_TT("No answer to the login within 45 s");
    if (!msg.isEmpty())
        return (lower ? MX_TT("refused the login: \"%1\"") : MX_TT("Refused the login: \"%1\"")).user(msg);
    if (c->wasTcpConnected())
        return (lower ? MX_TT("closed the connection before the login (%1)") : MX_TT("Closed the connection before the login (%1)")).maybe(reason);
    return (lower ? MX_TT("not reachable (%1)") : MX_TT("Not reachable (%1)")).maybe(reason);
}

QString ServerManager::refusalMessage(const ServerConnection *c) const
{
    const auto it = m_lastServerMessage.constFind(c->id());
    if (it == m_lastServerMessage.cend() || it->greeting || m_clock.elapsed() - it->ms > 5000) return QString();
    // [iss-13] the server's own words, shown in its row and the status line: on one line (a tab, a vertical tab, a
    // Unicode line or paragraph separator or another control character is a space; the lines are split already)
    QString t = it->text;
    for (QChar &ch : t)
        if (ch.category() == QChar::Other_Control || ch == QChar::LineSeparator || ch == QChar::ParagraphSeparator) ch = QLatin1Char(' ');
    return t;
}

// [iss-11] M1 the wait after the n-th login in a row that the server closed within 30 s: 1, 2, 4, 8, 16, 30 minutes
qint64 ServerManager::fastDropBackoffMs(quint32 n)
{
    if (n == 0) return 0;
    return qMin<qint64>(30LL * 60 * 1000, 60000LL << qMin<quint32>(n - 1, 5));
}

mx::TypedText ServerManager::statusText() const
{
    // [lang-1] review 3: typed; the note on the user's choice is a typed text of ours, placed by the templates below
    const mx::TypedText note = !m_manualNote.isEmpty() && m_clock.elapsed() < m_manualNoteUntilMs ? m_manualNote : mx::TypedText();
    if (ServerConnection *c = current()) {
        const QString name = c->info().name.isEmpty() ? c->id() : c->info().name;
        if (note.isEmpty())
            return (c->lowId() ? MX_TT("Connected to %1 (LowID)") : MX_TT("Connected to %1 (HighID)")).user(name);
        return (c->lowId() ? MX_TT("Connected to %1 (LowID); %2") : MX_TT("Connected to %1 (HighID); %2")).user(name).arg(note);
    }
    if (!m_manualId.isEmpty()) {
        const int i = indexOf(m_manualId);
        return MX_TT("Connecting to %1...").user(i >= 0 && !m_servers[i].name.isEmpty() ? m_servers[i].name : m_manualId);   // review 3: classic
    }
    if (!m_attempts.isEmpty())
        // [lang-3] the servers are counted in the sentence: after "to" German and Russian decline the noun ("mit 3 Servern")
        return note.isEmpty() ? /*: Networks, the eD2k status while it connects. %n: the servers it tries at once */ MX_TN("Connecting to %n server...", "Connecting to %n servers...", m_attempts.size())
                              : /*: Networks, the eD2k status while it connects. %n: the servers it tries at once; %1: a note (why the last server failed) */ MX_TN("Connecting to %n server...; %1", "Connecting to %n servers...; %1", m_attempts.size()).arg(note);
    if (note.isEmpty()) return m_running ? MX_TT("Not connected") : MX_TT("Offline");
    return (m_running ? MX_TT("Not connected; %1") : MX_TT("Offline; %1")).arg(note);
}

int ServerManager::indexOf(const QString &id) const
{
    for (int i = 0; i < m_servers.size(); ++i) if (m_servers[i].id() == id) return i;
    return -1;
}
int ServerManager::indexOfIp(quint32 ip, quint16 port) const
{
    for (int i = 0; i < m_servers.size(); ++i)
        if (m_servers[i].ip == ip && (port == 0 || m_servers[i].port == port)) return i;
    return -1;
}

QList<mx::ServerEntry> ServerManager::entries() const
{
    QList<mx::ServerEntry> out;
    for (const ServerInfo &s : m_servers) {
        mx::ServerEntry e;
        e.net = mx::Net::ED2K;
        e.id = s.id();
        e.name = s.name.isEmpty() ? s.address() : s.name;
        e.address = s.address();
        e.state = mx::ConnState::Disconnected;
        if (m_current && m_current->id() == e.id)
            e.state = m_current->state() == ServerConnection::Connected ? mx::ConnState::Connected : mx::ConnState::Connecting;
        for (const auto &a : m_attempts) if (a && a->id() == e.id) e.state = mx::ConnState::Connecting;
        e.users = s.users ? qint64(s.users) : -1;
        e.files = s.files ? qint64(s.files) : -1;
        e.pingMs = s.ping ? int(s.ping) : -1;
        e.description = mx::TypedText::outside(s.description);   // the server's own words
        if (isKnownBadServer(s)) {   // [lang-1] the server's own description in a place of a text of ours
            e.description = MX_TT("[suspected fake] %1").user(s.description);
            e.ownDescription = true;
        }
        if (e.state == mx::ConnState::Disconnected && !s.lastError.isEmpty()) {   // [iss-11] #42: the last try's outcome
            e.state = mx::ConnState::Error;
            e.description = s.lastError;
            e.ownDescription = true;   // [lang-1] a text of ours (the server's message in its own place)
        }
        e.isStatic = s.isStatic;
        out.append(e);
    }
    return out;
}

void ServerManager::mergeServers(const QList<ServerInfo> &list, bool trusted)
{
    int added = 0;
    for (const ServerInfo &n : list) {
        if (!n.isStatic && isKnownBadServer(n)) continue;
        if (n.port == 0) continue;
        int i = n.ip ? indexOfIp(n.ip, n.port) : indexOf(n.id());
        if (i >= 0) {
            ServerInfo &o = m_servers[i];
            if (!n.name.isEmpty() && (trusted || o.name.isEmpty())) o.name = n.name;
            if (!n.description.isEmpty() && (trusted || o.description.isEmpty())) o.description = n.description;
            if (n.users) o.users = n.users;
            if (n.files) o.files = n.files;
            if (n.maxUsers) o.maxUsers = n.maxUsers;
            if (n.softFiles) o.softFiles = n.softFiles;
            if (n.hardFiles) o.hardFiles = n.hardFiles;
            if (n.udpFlags) o.udpFlags = n.udpFlags;
            if (n.obfuscationTcpPort) o.obfuscationTcpPort = n.obfuscationTcpPort;
            if (n.obfuscationUdpPort) o.obfuscationUdpPort = n.obfuscationUdpPort;
            o.isStatic = o.isStatic || n.isStatic;
            o.failCount = qMin(o.failCount, n.failCount);
            continue;
        }
        if (m_servers.size() >= 500) break;
        m_servers.append(n);
        ++added;
    }
    if (added) m_dirty = true;
}

void ServerManager::fetchServerList(const QString &urls)
{
    if (m_fetching) return;
    QStringList list = urls.split(QRegularExpression(QStringLiteral("[\\s;,]+")), Qt::SkipEmptyParts);
    if (list.isEmpty()) return;
    m_fetching = true;
    auto tryNext = std::make_shared<std::function<void(QStringList)>>();
    *tryNext = [this, tryNext](QStringList remaining) {
        if (remaining.isEmpty()) { m_fetching = false; return; }
        const QString url = remaining.takeFirst();
        QNetworkRequest req{QUrl(url)};
        req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("OctoMX/" MX_VERSION_STRING));
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        req.setTransferTimeout(30000);
        QNetworkReply *reply = m_core->getList(req);   // [iss-11] tests: only from this computer
        if (!reply) { (*tryNext)(remaining); return; }
        connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 got, qint64) {
            if (got > 4 * 1024 * 1024) reply->abort();
        });
        connect(reply, &QNetworkReply::finished, this, [this, reply, url, remaining, tryNext] {
            reply->deleteLater();
            QList<ServerInfo> list;
            QString err;
            const QByteArray body = reply->readAll();
            if (reply->error() == QNetworkReply::NoError && parseServerMetDownload(body, &list, &err) && !list.isEmpty()) {
                const int before = int(m_servers.size());
                const bool trusted = url.contains(QLatin1String("emule-security.org"));
                mergeServers(list, trusted);
                emit log(QStringLiteral("server list %1: %2 servers (%3 new)").arg(userText(url), QString::number(list.size()), QString::number(m_servers.size() - before)));
                save();
                emit changed();
                m_fetching = false;
                return;
            }
            emit log(QStringLiteral("server list %1 failed: %2").arg(userText(url), reply->error() != QNetworkReply::NoError ? reply->errorString() : err));
            (*tryNext)(remaining);
        });
    };
    (*tryNext)(list);
}

void ServerManager::addServer(const QString &address, const QString &name, bool isStatic)
{
    QString a = address.trimmed();
    if (a.startsWith(QLatin1String("ed2k://|server|"), Qt::CaseInsensitive)) {
        const QStringList p = a.split(QLatin1Char('|'));
        if (p.size() >= 4) a = p[2] + QLatin1Char(':') + p[3];
    }
    const int c = int(a.lastIndexOf(QLatin1Char(':')));
    if (c <= 0) return;
    bool ok = false;
    const uint port = a.mid(c + 1).toUInt(&ok);
    if (!ok || port == 0 || port > 65535) return;
    ServerInfo s;
    bool isIp = false;
    s.ip = ipFromString(a.left(c), &isIp);
    if (!isIp) { s.ip = 0; s.dynHost = a.left(c); }
    s.port = quint16(port);
    s.name = name;
    s.isStatic = isStatic;
    const int existing = indexOf(s.id());
    if (existing >= 0) { m_servers[existing].isStatic = true; if (!name.isEmpty()) m_servers[existing].name = name; }
    else m_servers.append(s);
    save();
    emit changed();
}

void ServerManager::removeServer(const QString &id)
{
    const int i = indexOf(id);
    if (i < 0) return;
    if (m_current && m_current->id() == id) disconnectServer(id);
    if (id == m_chosenId) m_chosenId.clear();   // [share-ed2k] issue 55
    m_servers.removeAt(i);
    save();
    emit changed();
}

void ServerManager::connectServer(const QString &id)
{
    const int i = indexOf(id);
    if (i < 0) return;
    m_manualDisconnect = false;
    if (m_current && m_current->id() == id) return;
    if (m_current) { ServerConnection *c = m_current; m_current = nullptr; c->disconnect(this); c->close(MX_TR("switching server")); c->deleteLater(); emit connectedChanged(); }
    for (auto &a : m_attempts) if (a) { a->disconnect(this); a->close(MX_TR("switching server")); a->deleteLater(); }
    m_attempts.clear();
    if (!m_running) { m_running = true; m_tick.start(); }
    m_attemptRank.clear();   // [iss-11] the user's choice stays
    // [iss-11] #42: the chosen server is tried (obfuscated, then plain as eMule), its outcome is shown in
    // its row and the status line, and only then OctoMX falls back to the automatic choice, saying so
    m_manualId = id;
    m_manualNote.clear();
    m_servers[i].obfFailed = false;
    m_servers[i].lastError.clear();
    tryConnect(i, true);
    emit changed();
}

void ServerManager::chooseServer(const QString &id)
{
    if (indexOf(id) < 0) return;
    if (m_chosenId != id) {
        m_chosenId = id;
        save(true);   // now and on the disk before this returns: a crash at close (issue 54) would skip a later save
    }
    connectServer(id);
}

void ServerManager::reconnectCurrent()
{
    if (!m_current) return;
    const QString id = m_current->id();
    log(QStringLiteral("reconnecting to %1 for a new client ID").arg(m_current->info().name.isEmpty() ? userText(id) : userText(m_current->info().name)));
    disconnectServer(id);
    connectServer(id);
}

void ServerManager::disconnectServer(const QString &id)
{
    bool any = false;
    if (m_current && (id.isEmpty() || m_current->id() == id)) {
        ServerConnection *c = m_current;
        m_current = nullptr;
        c->disconnect(this);
        c->close(MX_TR("disconnected by user"));
        c->deleteLater();
        any = true;
    }
    for (int k = int(m_attempts.size()) - 1; k >= 0; --k) {
        auto a = m_attempts[k];
        if (a && (id.isEmpty() || a->id() == id)) { a->disconnect(this); a->close(QStringLiteral("cancelled")); a->deleteLater(); m_attempts.removeAt(k); any = true; }
    }
    // [iss-11] M3 the user's choice ends with Disconnect (and a cancelled try): no "Connecting to X..." any more
    if (id.isEmpty() || id == m_manualId) { m_manualId.clear(); m_manualNote.clear(); }
    if (any) {
        m_manualDisconnect = true;
        m_offered.clear();
        emit connectedChanged();
        emit changed();
    }
}

QList<int> ServerManager::connectOrder() const
{
    const qint64 now = m_clock.elapsed();
    const bool staticOnly = m_core->cfg().b(QStringLiteral("ed2k/staticServersOnly"), false);
    QList<int> idx;
    for (int i = 0; i < m_servers.size(); ++i) {
        const ServerInfo &s = m_servers[i];
        if (isKnownBadServer(s) && !s.isStatic) continue;
        if (s.nextRetryMs > now) continue;
        if (staticOnly && !s.isStatic) continue;
        // [enc-1] "Only allow obfuscated connections": servers without an obfuscation port (or whose
        // obfuscated login failed) would be a plain connection, as eMule we skip them
        if (m_core->cryptRequired() && (s.obfuscationTcpPort == 0 || s.obfFailed)) continue;
        idx.append(i);
    }
    std::stable_sort(idx.begin(), idx.end(), [this](int a, int b) {
        const ServerInfo &x = m_servers[a], &y = m_servers[b];
        // [share-ed2k] issue 55 the server the user chose by hand comes first, also after a restart
        const bool cx = !m_chosenId.isEmpty() && x.id() == m_chosenId, cy = !m_chosenId.isEmpty() && y.id() == m_chosenId;
        if (cx != cy) return cx;
        auto pref = [](const ServerInfo &s) { return s.preference == 1 ? 2 : (s.preference == 2 ? 0 : 1); };
        if (pref(x) != pref(y)) return pref(x) > pref(y);
        if (x.isStatic != y.isStatic) return x.isStatic;
        const int tx = serverTrustScore(x), ty = serverTrustScore(y);
        if (tx != ty) return tx > ty;
        if ((x.failCount > 2) != (y.failCount > 2)) return x.failCount <= 2;
        // prefer big but not absurd servers (fakes report huge user counts)
        return x.users > y.users;
    });
    return idx;
}

void ServerManager::tryConnect(int i, bool manual)
{
    ServerInfo &s = m_servers[i];
    s.lastConnectAttemptMs = m_clock.elapsed();
    const bool obf = m_core->cryptSupported() && s.obfuscationTcpPort != 0 && !s.obfFailed;
    auto *c = new ServerConnection(m_core, s, obf, this);
    m_attempts.append(c);
    connect(c, &ServerConnection::loggedIn, this, [this, c] {
        if (auto it = m_lastServerMessage.find(c->id()); it != m_lastServerMessage.end()) it->greeting = true;   // [iss-11] L4
        onLoggedIn(c);
    });
    connect(c, &ServerConnection::closed, this, [this, c](const QString &why) { onClosed(c, why); });
    m_lastServerMessage.remove(s.id());
    connect(c, &ServerConnection::serverMessage, this, [this, c](const QString &m) {
        m_lastServerMessage.insert(c->id(), ServerMessage{m.left(200), m_clock.elapsed(), false});   // [iss-11] why it refused us, if it did
        emit log(QStringLiteral("[%1] %2").arg(c->info().name.isEmpty() ? userText(c->id()) : userText(c->info().name), userText(m)));
        emit serverMessage(c->id(), m);   // [glue-2] NetworkPlugin::serverMessage
    });
    connect(c, &ServerConnection::statusUpdated, this, [this, c](quint32 users, quint32 files) {
        if (auto it = m_lastServerMessage.find(c->id()); it != m_lastServerMessage.end()) it->greeting = true;   // [iss-11] L4
        const int k = indexOf(c->id());
        if (k >= 0) { m_servers[k].users = users; m_servers[k].files = files; m_dirty = true; }
        emit changed();
    });
    connect(c, &ServerConnection::identUpdated, this, [this, c](const QString &name, const QString &desc) {
        const int k = indexOf(c->id());
        if (k >= 0) {
            if (!name.isEmpty() && !m_servers[k].isStatic) m_servers[k].name = name;
            if (!desc.isEmpty()) m_servers[k].description = desc;
            m_dirty = true;
        }
        emit changed();
    });
    connect(c, &ServerConnection::searchResults, this, &ServerManager::onSearchResults);
    connect(c, &ServerConnection::sourcesFound, this, [this](const QByteArray &h, const QList<PeerDescriptor> &l) {
        emit sourcesFound(h, l, QStringLiteral("server"));
    });
    // [iss-11] N1 a callback is asked for only by the server we are logged in to, and only while we have a LowID
    connect(c, &ServerConnection::callbackRequested, this, [this, c](quint32 ip, quint16 port, quint8 crypt, const QByteArray &uh) {
        if (c != current() || !c->lowId()) return;
        ++m_callbackRequests;
        ++m_core->trace().callbackRequests;   // [share-ed2k] 4
        emit log(QStringLiteral("callback request received from the server (%1 this session)").arg(QString::number(m_callbackRequests)));
        emit callbackRequested(ip, port, crypt, uh);
    });
    // [share-ed2k] 4 OP_REJECT: the server refused what we sent last (eMule logs it); it was not looked at
    connect(c, &ServerConnection::rejected, this, [this, c] {
        ++m_core->trace().serverRejects;
        emit log(QStringLiteral("the server rejected our last request (opcode 0x%1)").arg(QString::number(c->lastSentOpcode(), 16)));
    });
    connect(c, &ServerConnection::serverListReceived, this, [this](const QList<ServerInfo> &l) {
        // announced servers are added untrusted (never outrank the trusted ones), fakes filtered
        if (!m_core->cfg().b(QStringLiteral("ed2k/addServersFromServer"), true)) return;
        const int before = int(m_servers.size());
        mergeServers(l, false);
        if (m_servers.size() != before) { emit log(QStringLiteral("%1 server(s) added from server list").arg(m_servers.size() - before)); emit changed(); }
    });
    emit log(QStringLiteral("connecting to %1 (%2)%3%4").arg(s.name.isEmpty() ? userText(s.id()) : userText(s.name), userText(s.id()),
              obf ? QStringLiteral(" obfuscated") : QString(), manual ? QStringLiteral(" [manual]") : QString()));
    c->start();
    emit changed();
}

void ServerManager::onLoggedIn(ServerConnection *c)
{
    // [iss-11] the servers tried side by side are ranked (connectOrder: the user's preference, static,
    // trusted, then the most users). A small server answers a login at once, a big one takes seconds
    // (it tests whether it can reach us): the first to answer is used, but one that ranks higher and
    // still logs in replaces it. The shared files are then offered where most users search; eMule's
    // automatic search asks the server only when it is a big one, and that server only knows the files
    // offered to it.
    c->setProperty("mxLoginTcpPort", uint(m_core->tcpPort()));   // [share-ed2k] point 6 the port the server checked
    const int rank = m_attemptRank.value(c->id(), -1);
    const auto ranksBetter = [this](int r) { return r >= 0 && m_currentRank >= 0 && r < m_currentRank; };
    if (m_current && m_current != c) {
        if (m_current->state() == ServerConnection::Connected) {
            if (!ranksBetter(rank)) {
                m_attempts.removeAll(c);
                c->disconnect(this);
                c->close(MX_TR("already connected elsewhere"));
                c->deleteLater();
                return;
            }
            ServerConnection *old = m_current;
            m_current = nullptr;
            if (m_tcpActive) finishTcpSearch(m_tcpActive);
            old->disconnect(this);
            old->close(MX_TR("a server with more users accepted the login"));
            old->deleteLater();
            emit log(QStringLiteral("leaving %1 for %2: more users search there").arg(userText(old->info().name.isEmpty() ? old->id() : old->info().name),
                                                                                     userText(c->info().name.isEmpty() ? c->id() : c->info().name)));
        }
    }
    const bool fresh = (m_current != c);
    m_current = c;
    m_currentRank = rank;
    m_attempts.removeAll(c);
    for (int i = int(m_attempts.size()) - 1; i >= 0; --i) {
        ServerConnection *a = m_attempts[i];
        if (a && ranksBetter(m_attemptRank.value(a->id(), -1))) continue;   // may still log in and replace this one
        if (a) { a->disconnect(this); a->close(MX_TR("connected to another server")); a->deleteLater(); }
        m_attempts.removeAt(i);
    }
    if (c->id() == m_manualId) {   // [iss-11] the user's choice logged in
        m_manualId.clear();
        m_manualNote.clear();
    }
    const int k = indexOf(c->id());
    if (k >= 0) {
        m_servers[k].failCount = 0;
        m_servers[k].nextRetryMs = 0;
        m_servers[k].lastError.clear();
        if (c->info().obfuscationTcpPort) m_servers[k].obfuscationTcpPort = c->info().obfuscationTcpPort;
        m_dirty = true;
    }
    m_consecutiveFailures = 0;
    if (fresh) {
        m_offered.clear();
        m_lastOfferMs = 0;
        m_loginAtMs = QDateTime::currentMSecsSinceEpoch();   // [maps-1]
        m_capLogged = false;
        emit log(QStringLiteral("connected to %1, %2 (ID %3)%4").arg(c->info().name.isEmpty() ? userText(c->id()) : userText(c->info().name),
                  c->lowId() ? QStringLiteral("LowID") : QStringLiteral("HighID")).arg(userText(QString::number(c->clientId())), c->obfuscated() ? QStringLiteral(", obfuscated") : QString()));
    }
    emit connectedChanged();
    emit changed();
    pumpSearch();
}

void ServerManager::onClosed(ServerConnection *c, const QString &reason)
{
    const bool wasCurrent = (m_current == c);
    const bool wasLoggedIn = c->connectedForMs() > 0;
    m_attempts.removeAll(c);
    const int k = indexOf(c->id());
    const QString name = c->info().name.isEmpty() ? c->id() : c->info().name;
    if (wasCurrent) {
        m_current = nullptr;
        m_offered.clear();
        emit log(QStringLiteral("disconnected from %1: %2").arg(userText(name), reason));
        if (m_tcpActive) finishTcpSearch(m_tcpActive);
        m_nextAutoConnectMs = m_clock.elapsed() + 10000;
        // [iss-11] #42: a server that closes the connection within 30 s of accepting the login (full, a limit
        // per address, a ban) counts as a failed try: it waits (30 s doubling, at most 30 min) and the
        // next servers are tried, instead of logging in to it again every 10 s
        // M1 (review): counted in fastDrops, which a login does not clear (failCount is cleared by every login and
        // by a UDP answer): the waits are 1, 2, 4, 8, 16, 30 minutes, 30 from then on
        if (k >= 0 && c->connectedForMs() >= 30000) m_servers[k].fastDrops = 0;
        if (k >= 0 && c->connectedForMs() < 30000) {
            ServerInfo &s = m_servers[k];
            ++s.fastDrops;
            s.nextRetryMs = m_clock.elapsed() + fastDropBackoffMs(s.fastDrops);
            // the row's text, typed: the server's message in it is a value of someone else
            const qint64 secs = qMax<qint64>(0, c->connectedForMs() / 1000);
            if (const QString why = refusalMessage(c); !why.isEmpty())
                s.lastError = MX_TT("Closed the connection %1 s after the login (\"%2\")").num(secs).user(why);
            else s.lastError = MX_TT("Closed the connection %1 s after the login").num(secs);
            m_dirty = true;
            emit log(QStringLiteral("%1 closed the connection %2 s after the login; trying other servers first")
                         .arg(userText(name), QString::number(c->connectedForMs() / 1000)));
        }
        if (!m_core->cfg().b(QStringLiteral("ed2k/reconnect"), true)) m_manualDisconnect = true;
        emit connectedChanged();
    } else if (k >= 0 && !wasLoggedIn) {
        ServerInfo &s = m_servers[k];
        s.lastError = failureText(c, reason, false);
        if (c->id() == m_manualId) {   // [iss-11] #42: the user's choice
            if (c->obfuscated() && !m_core->cryptRequired()) {
                s.obfFailed = true;
                emit log(QStringLiteral("%1: %2 with obfuscation; trying without").arg(userText(name), failureText(c, reason, true).logged()));
                c->deleteLater();
                tryConnect(k, true);
                emit changed();
                return;
            }
            m_manualId.clear();
            const mx::TypedText note = MX_TT("could not connect to %1: %2").user(name).arg(failureText(c, reason, true));
            m_manualNote = note;   // the status line
            m_manualNoteUntilMs = m_clock.elapsed() + 5 * 60 * 1000;
            emit log(QStringLiteral("%1; connecting to another server").arg(note.logged()));
        }
        if (c->obfuscated() && !s.obfFailed) {
            s.obfFailed = true;           // retry this server without obfuscation soon
            s.nextRetryMs = m_clock.elapsed() + 2000;
        } else {
            ++s.failCount;
            const qint64 backoff = qMin<qint64>(30LL * 60 * 1000, 30000LL << qMin<quint32>(s.failCount, 6));
            s.nextRetryMs = m_clock.elapsed() + backoff;
        }
        m_dirty = true;
        emit log(QStringLiteral("server %1 failed: %2").arg(s.name.isEmpty() ? userText(s.id()) : userText(s.name), reason));
        if (m_attempts.isEmpty() && !m_current) {
            ++m_consecutiveFailures;
            m_nextAutoConnectMs = m_clock.elapsed() + (m_consecutiveFailures < 6 ? 1000 : 30000);
        }
    }
    c->deleteLater();
    emit changed();
}

void ServerManager::autoConnect()
{
    if (!m_running || m_manualDisconnect || m_current || !m_attempts.isEmpty()) return;
    if (!m_core->cfg().b(QStringLiteral("ed2k/autoConnect"), true)) return;
    if (m_clock.elapsed() < m_nextAutoConnectMs) return;
    QList<int> order = connectOrder();
    if (order.isEmpty()) {
        // everything is backing off: retry the servers that could not be reached after 30 s (the internet may be
        // back), as eMule goes through its list again. [iss-11] M1: never a server that accepted the login and
        // dropped it: its wait (1 minute doubling to 30) runs to the end
        m_nextAutoConnectMs = m_clock.elapsed() + 30000;
        for (ServerInfo &s : m_servers)
            if (!s.fastDrops) s.nextRetryMs = qMin(s.nextRetryMs, m_clock.elapsed() + 30000);
        return;
    }
    const int parallel = qBound(1, m_core->cfg().i(QStringLiteral("ed2k/parallelServerConnects"), 2), 4);
    m_attemptRank.clear();
    for (int k = 0; k < order.size() && k < parallel; ++k) {
        m_attemptRank.insert(m_servers[order[k]].id(), k);
        tryConnect(order[k], false);
    }
}

void ServerManager::tick()
{
    if (!m_running) return;
    autoConnect();
    pumpSearch();
    pumpUdpSearch();
    pumpSources();
    pumpUdpSources();
    pumpOffers();
    refreshOfferPlan();   // [share-ed2k] round 2
    pumpUdpPings();
    if (m_dirty && m_clock.elapsed() - m_lastSaveMs > 60000) save();
}

// ---------------------------------------------------------------- search
void ServerManager::search(const mx::SearchQuery &q)
{
    SearchEncodeOptions opt;
    ServerConnection *c = current();
    opt.largeFiles = !c || (c->tcpFlags() & SRV_TCPFLG_LARGEFILES);
    QString err;
    ServerSearch s;
    s.queryId = q.id;
    s.payload = encodeSearchRequest(q, opt, &err);
    s.maxResults = q.maxResults > 0 ? q.maxResults : 2000;
    s.createdMs = m_clock.elapsed();
    if (s.payload.isEmpty()) {
        emit log(QStringLiteral("search \"%1\": %2").arg(userText(q.text), err));
        QMetaObject::invokeMethod(this, [this, id = q.id] { emit searchDone(id); }, Qt::QueuedConnection);
        return;
    }
    // UDP global search on other servers that answered our pings (best first)
    QStringList udpIds;   // [maps-1]
    const bool udp = m_core->cfg().b(QStringLiteral("ed2k/udpSearch"), true);
    if (udp) {
        QList<int> order = connectOrder();
        int n = 0;
        for (int i : order) {
            const ServerInfo &sv = m_servers[i];
            if (c && sv.ip == c->info().ip && sv.port == c->info().port) continue;
            if (!sv.ping || !sv.ip) continue;
            s.udpTargets.append({sv.ip, sv.port});
            udpIds << sv.id();
            if (++n >= 12) break;
        }
    }
    s.udpDone = s.udpTargets.isEmpty();
    m_searches.insert(s.queryId, s);
    m_recorder.begin(q.id, q.text2.isEmpty() ? q.text : q.text + QLatin1Char(' ') + q.text2, udpIds, q.background);   // [maps-1]
    m_tcpQueue.append(s.queryId);
    m_udpActive = s.queryId;
    pumpSearch();
}

void ServerManager::cancelSearch(quint32 qid)
{
    if (!m_searches.contains(qid)) return;
    m_searches.remove(qid);
    m_recorder.done(qid);   // [maps-1]
    m_tcpQueue.removeAll(qid);
    if (m_tcpActive == qid) m_tcpActive = 0;   // results of the running TCP search are dropped
    if (m_udpActive == qid) m_udpActive = 0;
}

// [search-1] the search's list is full: no "more results" request, no UDP request to a further server and no TCP
// request that has not gone out yet; the answers on their way still arrive
void ServerManager::searchFull(quint32 qid)
{
    auto it = m_searches.find(qid);
    if (it == m_searches.end()) return;
    it->full = true;
    it->udpTargets.clear();   // pumpUdpSearch() ends the UDP part 6 s after the last request
    if (!it->tcpSent && m_tcpQueue.removeAll(qid)) {
        it->tcpDone = true;
        QMetaObject::invokeMethod(this, [this, qid] { maybeFinishSearch(qid); }, Qt::QueuedConnection);
    }
}

void ServerManager::pumpSearch()
{
    const qint64 now = m_clock.elapsed();
    // timeout of the running TCP search
    if (m_tcpActive) {
        auto it = m_searches.find(m_tcpActive);
        if (it == m_searches.end()) m_tcpActive = 0;
        else if (now - it->tcpSentMs > 40000) finishTcpSearch(m_tcpActive);
    }
    if (m_tcpActive) return;
    while (!m_tcpQueue.isEmpty()) {
        const quint32 qid = m_tcpQueue.first();
        auto it = m_searches.find(qid);
        if (it == m_searches.end()) { m_tcpQueue.removeFirst(); continue; }
        ServerConnection *c = current();
        if (!c) {
            // wait up to 30 s for a server, then give up on the TCP part
            if (now - it->createdMs > 30000 || (!m_running)) { m_tcpQueue.removeFirst(); it->tcpDone = true; maybeFinishSearch(qid); continue; }
            return;
        }
        m_tcpQueue.removeFirst();
        it->tcpSent = true;
        it->tcpSentMs = now;
        m_tcpActive = qid;
        c->sendSearch(it->payload);
        m_recorder.asked(qid, c->id(), true);   // [maps-1]
        return;
    }
}

void ServerManager::pumpUdpSearch()
{
    const qint64 now = m_clock.elapsed();
    for (auto it = m_searches.begin(); it != m_searches.end(); ++it) {
        ServerSearch &s = it.value();
        if (s.udpDone) continue;
        if (!s.udpTargets.isEmpty()) {
            if (now - s.lastUdpMs < 1000) continue;
            const auto t = s.udpTargets.takeFirst();
            const int i = indexOfIp(t.first, t.second);
            if (i >= 0) {
                sendUdp(m_servers[i], OP_GLOBSEARCHREQ, s.payload);
                m_recorder.asked(it.key(), m_servers[i].id(), false);   // [maps-1]
            }
            s.lastUdpMs = now;
        } else if (now - s.lastUdpMs > 6000) {
            s.udpDone = true;
            const quint32 qid = it.key();
            QMetaObject::invokeMethod(this, [this, qid] { maybeFinishSearch(qid); }, Qt::QueuedConnection);
        }
    }
}

void ServerManager::emitHits(ServerSearch &s, const QList<SearchResultEntry> &r, const QString &server, bool tcp)
{
    QList<mx::SearchHit> hits;
    for (const SearchResultEntry &e : r) {
        if (s.results >= s.maxResults) {
            if (!s.seen.contains(e.hash) && !s.cutSent) {   // [iss-2] the search's limit refused results
                s.cutSent = true;
                mx::SearchCut c;
                c.net = mx::Net::ED2K;
                c.source = QStringLiteral("eD2k servers");
                c.reason = mx::SearchCut::OurLimit;
                c.limit = s.maxResults;
                c.delivered = s.results;
                emit searchCut(s.queryId, c);
            }
            break;
        }
        if (s.seen.contains(e.hash)) continue;
        s.seen.insert(e.hash);
        hits.append(toSearchHit(e, s.queryId));
        ++s.results;
    }
    m_recorder.answered(s.queryId, server, tcp, int(r.size()), int(hits.size()));   // [maps-1]
    if (!hits.isEmpty()) emit searchHits(s.queryId, hits);
}

void ServerManager::onSearchResults(const QList<SearchResultEntry> &r, bool more)
{
    if (sender() != m_current.data()) return;
    if (!m_tcpActive) return;
    auto it = m_searches.find(m_tcpActive);
    if (it == m_searches.end()) { m_tcpActive = 0; return; }
    const QString from = m_current->id();   // [maps-1]
    emitHits(*it, r, from, true);
    ServerConnection *c = current();
    if (more && c && !it->full && it->results < it->maxResults && it->moreRequests < 5) {   // [search-1] full
        ++it->moreRequests;
        it->tcpSentMs = m_clock.elapsed();
        c->sendQueryMore();
        return;
    }
    if (more) m_recorder.more(it->queryId, from);   // [maps-1]
    if (more && !it->cutSent) {
        // [iss-2] the server still has more after the pages we ask for (or after our limit)
        it->cutSent = true;
        mx::SearchCut cut;
        cut.net = mx::Net::ED2K;
        cut.source = QStringLiteral("eD2k servers");
        cut.reason = it->results >= it->maxResults ? mx::SearchCut::OurLimit : mx::SearchCut::SourceTotal;
        cut.limit = it->results >= it->maxResults ? it->maxResults : -1;
        cut.delivered = it->results;
        emit searchCut(it->queryId, cut);
    }
    finishTcpSearch(m_tcpActive);
}

void ServerManager::finishTcpSearch(quint32 qid)
{
    if (m_tcpActive == qid) m_tcpActive = 0;
    auto it = m_searches.find(qid);
    if (it != m_searches.end()) it->tcpDone = true;
    maybeFinishSearch(qid);
    QMetaObject::invokeMethod(this, [this] { pumpSearch(); }, Qt::QueuedConnection);
}

void ServerManager::maybeFinishSearch(quint32 qid)
{
    auto it = m_searches.find(qid);
    if (it == m_searches.end()) return;
    if (!it->tcpDone || !it->udpDone) return;
    m_searches.erase(it);
    m_recorder.done(qid);   // [maps-1]
    if (m_udpActive == qid) m_udpActive = 0;
    emit searchDone(qid);
}

// ---------------------------------------------------------------- sources
void ServerManager::requestSources(const QByteArray &hash, qint64 size, bool urgent)
{
    if (hash.size() != 16 || size <= 0) return;
    for (const SrcReq &q : m_srcQueue) if (q.hash == hash) return;
    const qint64 now = m_clock.elapsed();
    auto it = m_srcLastAsked.find(hash);
    if (!urgent && it != m_srcLastAsked.end() && now - it.value() < SERVERREASKTIME_MS) return;
    m_srcQueue.enqueue({hash, size});
    // UDP: ask a few other servers as well
    if (m_core->cfg().b(QStringLiteral("ed2k/udpSources"), true)) {
        ServerConnection *c = current();
        int n = 0;
        for (int i : connectOrder()) {
            const ServerInfo &s = m_servers[i];
            if (!s.ping || !s.ip) continue;
            if (c && s.ip == c->info().ip) continue;
            if (size > 0xFFFFFFFFLL && !(s.udpFlags & SRV_UDPFLG_LARGEFILES)) continue;
            m_udpSrcQueue.enqueue({s.ip, s.port, s.udpFlags, hash, size});
            if (++n >= 8) break;
        }
    }
}

void ServerManager::pumpSources()
{
    ServerConnection *c = current();
    if (!c || m_srcQueue.isEmpty()) return;
    const qint64 now = m_clock.elapsed();
    if (c->connectedForMs() < 3000 || now - m_lastSrcSentMs < 1500) return;
    const SrcReq q = m_srcQueue.dequeue();
    c->sendGetSources(q.hash, q.size);
    m_srcLastAsked.insert(q.hash, now);
    m_lastSrcSentMs = now;
}

void ServerManager::pumpUdpSources()
{
    if (m_udpSrcQueue.isEmpty()) return;
    const qint64 now = m_clock.elapsed();
    if (now - m_lastUdpSrcMs < 700) return;
    const UdpSrcReq q = m_udpSrcQueue.dequeue();
    const int i = indexOfIp(q.ip, q.port);
    if (i < 0) return;
    Writer w;
    w.hash16(q.hash);
    if (q.udpFlags & SRV_UDPFLG_EXT_GETSOURCES2) {
        if (q.size > 0xFFFFFFFFLL) w.u32(0).u64(quint64(q.size)); else w.u32(quint32(q.size));
        sendUdp(m_servers[i], OP_GLOBGETSOURCES2, w.data());
    } else {
        sendUdp(m_servers[i], OP_GLOBGETSOURCES, w.data());
    }
    m_lastUdpSrcMs = now;
}

bool ServerManager::requestCallback(quint32 lowId, quint32 serverIp, quint16 serverPort)
{
    ServerConnection *c = current();
    if (!c || c->lowId()) return false;
    if (serverIp && (c->info().ip != serverIp || (serverPort && c->info().port != serverPort))) return false;
    c->sendCallbackRequest(lowId);
    return true;
}

// ---------------------------------------------------------------- publishing
void ServerManager::publishFiles(const QList<mx::SharedFile> &files)
{
    m_shared.clear();
    m_overNetworkLimit = 0;   // [maps-1]
    QSet<QByteArray> present;
    for (const mx::SharedFile &f : files) {
        if (f.hashes.ed2k.size() == 16 && f.size > MAX_FILE_SIZE) ++m_overNetworkLimit;
        if (f.hashes.ed2k.size() != 16 || f.size <= 0 || f.size > MAX_FILE_SIZE) continue;
        if (present.contains(f.hashes.ed2k)) continue;
        present.insert(f.hashes.ed2k);
        m_shared.append(f);
    }
    ++m_listGen;   // [share-ed2k] round 2
    // [share-ed2k] a file still downloading is in the other list (setPartialFiles) and counts as present here
    for (const mx::SharedFile &f : std::as_const(m_partial)) present.insert(f.hashes.ed2k);
    // [net-3] a file offered to the server is no longer shared: the protocol has no "remove", so the
    // whole list is offered again. Asked for it anyway, we answer "no such file".
    // [share-ed2k] (eMule does not do this: it removes the file from its own list only, SharedFileList.cpp RemoveFile;
    // a server keeps what each OP_OFFERFILES brought, as eMule sends 200 more each minute)
    bool removed = false;
    for (auto it = m_offered.cbegin(); it != m_offered.cend(); ++it)
        if (!present.contains(it.key())) { removed = true; break; }
    if (removed) {
        m_offered.clear();
        m_lastOfferMs = 0;
        emit log(QStringLiteral("a shared file was removed: offering the list again"));
        ServerConnection *c = current();
        if (m_shared.isEmpty() && m_partial.isEmpty() && c && c->connectedForMs() >= 2000) c->sendOfferFiles({}, true);   // nothing shared any more
    }
    pumpOffers();
}

void ServerManager::setPartialFiles(const QList<mx::SharedFile> &files)
{
    QSet<QByteArray> complete;
    for (const mx::SharedFile &f : std::as_const(m_shared)) complete.insert(f.hashes.ed2k);
    m_partial.clear();
    QSet<QByteArray> present;
    for (const mx::SharedFile &f : files) {
        if (f.hashes.ed2k.size() != 16 || f.size <= 0 || f.size > MAX_FILE_SIZE) continue;
        if (complete.contains(f.hashes.ed2k) || present.contains(f.hashes.ed2k)) continue;
        present.insert(f.hashes.ed2k);
        m_partial.append(f);
    }
    // [share-ed2k] 1a a download that left the list (cancelled, or no longer served) is forgotten: not offered again,
    // also not after a new login; the server cannot be told (no "remove"), and asked for it we answer "no such file".
    // eMule the same (RemoveFile on cancel, nothing to the server). One that completed is in the complete list.
    for (auto it = m_offered.begin(); it != m_offered.end();)
        if (!it->complete && !present.contains(it.key()) && !complete.contains(it.key())) it = m_offered.erase(it); else ++it;
    ++m_listGen;
    pumpOffers();
}

int ServerManager::fileCap() const
{
    ServerConnection *c = current();
    if (!c) return 0;
    ServerInfo info = c->info();
    const int i = indexOfIp(info.ip, info.port);   // the limits may have come later, by UDP (OP_GLOBSERVSTATRES)
    if (i >= 0) {
        if (m_servers[i].softFiles) info.softFiles = m_servers[i].softFiles;
        if (m_servers[i].hardFiles) info.hardFiles = m_servers[i].hardFiles;
    }
    // [share-ed2k] B5 the soft limit is what the server indexes of one user, the hard limit the most it lets one user
    // offer (above it the user is dropped): the lower of the two that are known
    quint32 cap = 0;
    for (quint32 v : {info.softFiles, info.hardFiles})
        if (v && (!cap || v < cap)) cap = v;
    return int(qMin<quint32>(cap, quint32(std::numeric_limits<int>::max())));
}

QList<ServerManager::OfferCandidate> ServerManager::offerCandidates(const ServerConnection *c) const
{
    // [share-ed2k] B5 a stable order, so the same files are offered at every login when not all fit: files still
    // downloading first (others are downloading them now and find few sources), then the complete ones most asked for,
    // then the newest, then by hash
    const bool large = c && (c->tcpFlags() & SRV_TCPFLG_LARGEFILES);
    QSet<QByteArray> complete;
    for (const mx::SharedFile &f : m_shared) complete.insert(f.hashes.ed2k);
    QList<OfferCandidate> out;
    for (const mx::SharedFile &f : m_partial)   // (completed meanwhile: in the complete list already)
        if ((large || f.size <= OLD_MAX_FILE_SIZE) && !complete.contains(f.hashes.ed2k)) out.append(OfferCandidate{f, false});
    const qsizetype partials = out.size();
    for (const mx::SharedFile &f : m_shared)
        if (large || f.size <= OLD_MAX_FILE_SIZE) out.append(OfferCandidate{f, true});
    auto order = [](const OfferCandidate &a, const OfferCandidate &b) {
        if (a.file.requests != b.file.requests) return a.file.requests > b.file.requests;
        if (a.file.mtime != b.file.mtime) return a.file.mtime > b.file.mtime;
        return a.file.hashes.ed2k < b.file.hashes.ed2k;
    };
    std::sort(out.begin(), out.begin() + partials, order);
    std::sort(out.begin() + partials, out.end(), order);
    return out;
}

int ServerManager::offerableCount() const
{
    return int(offerCandidates(current()).size());
}

int ServerManager::offeredCount(const QHash<QByteArray, int> &copies) const
{
    if (!current()) return 0;
    int n = 0;
    for (auto it = m_offered.cbegin(); it != m_offered.cend(); ++it) n += qMax(1, copies.value(it.key()));
    return n;
}

int ServerManager::offerableCount(const QHash<QByteArray, int> &copies) const
{
    int n = 0;
    for (const OfferCandidate &o : offerCandidates(current())) n += o.complete ? qMax(1, copies.value(o.file.hashes.ed2k)) : 1;
    return n;
}

void ServerManager::pumpOffers()
{
    ServerConnection *c = current();
    if (!c || c->connectedForMs() < 2000) return;
    const qint64 now = m_clock.elapsed();
    // [iss-11] L2 as eMule (SharedFileList::Process, SendListToServer): one packet a minute (ED2KREPUBLISHTIME),
    // of at most 200 files, fewer when the server's soft limit is lower. [share-ed2k] B5 and in all no more than the
    // server's limit (fileCap): above its hard limit a server drops the user. 1,300 files: 7 minutes.
    if (m_lastOfferMs && now - m_lastOfferMs < s_offerEveryMs) return;
    const int cap = fileCap();
    const int perPacket = cap ? qMin(cap, 200) : 200;
    const bool marks = c->tcpFlags() & SRV_TCPFLG_COMPRESSION;   // only then can a server tell complete from incomplete
    QList<mx::SharedFile> batch;
    QList<bool> complete;
    int fresh = 0;
    const QList<OfferCandidate> all = offerCandidates(c);
    for (const OfferCandidate &o : all) {
        if (batch.size() >= perPacket) break;
        auto it = m_offered.constFind(o.file.hashes.ed2k);
        if (it != m_offered.cend()) {
            // [share-ed2k] 1a completed since it was offered: again, as complete (eMule RepublishFile). A server
            // without the marks saw the same ID and port: nothing to tell it.
            if (it->complete || !o.complete) continue;
            if (!marks) { m_offered[o.file.hashes.ed2k].complete = true; continue; }
        } else {
            if (cap && int(m_offered.size()) + fresh >= cap) continue;
            ++fresh;
        }
        batch.append(o.file);
        complete.append(o.complete);
    }
    if (cap && int(all.size()) > cap && int(m_offered.size()) + fresh >= cap && !m_capLogged) {
        m_capLogged = true;
        emit log(QStringLiteral("the server takes at most %1 files of one user: %2 of %3 are offered")
                     .arg(QString::number(cap), QString::number(cap), QString::number(all.size())));
    }
    if (batch.isEmpty()) return;
    c->sendOfferFiles(batch, complete);
    int partial = 0;
    const qint64 at = QDateTime::currentMSecsSinceEpoch();
    for (qsizetype i = 0; i < batch.size(); ++i) {
        Offered &o = m_offered[batch[i].hashes.ed2k];
        if (!o.atMs) o.atMs = at;   // [share-ed2k] round 2 a re-offer as complete keeps the first time
        o.complete = complete[i];
        partial += complete[i] ? 0 : 1;
    }
    m_lastOfferMs = now;
    m_lastOfferAtMs = at;   // [maps-1]
    emit log(QStringLiteral("offered %1 file(s) to %2 (%3 total, %4 still downloading)").arg(QString::number(batch.size()),
                  c->info().name.isEmpty() ? userText(c->id()) : userText(c->info().name), QString::number(m_offered.size()),
                  QString::number(partial)));
}

// [share-ed2k] round 2 the queue of files still to offer on this login, in the order pumpOffers sends them: the
// first `cap` minus those offered get a place, the rest are beyond the server's limit. Made again only when the
// lists, the offers, the server, its ID, its limit or its flags changed (a sort of the shared files)
void ServerManager::refreshOfferPlan()
{
    ServerConnection *c = current();
    PlanKey key;
    key.c = c;
    key.lists = m_listGen;
    key.offered = m_offered.size();
    if (c) {
        key.clientId = c->clientId();
        key.cap = fileCap();
        key.flags = c->tcpFlags();
    }
    if (key == m_planKey) return;
    m_planKey = key;
    m_queuePos.clear();
    m_planWaiting = m_planOver = m_planTooLarge = 0;   // [maps-1]
    if (!c) return;
    int k = 0;
    for (const OfferCandidate &o : offerCandidates(c)) {
        const QByteArray &h = o.file.hashes.ed2k;
        if (m_offered.contains(h) || m_queuePos.contains(h)) continue;
        const bool over = key.cap && int(m_offered.size()) + k >= key.cap;
        m_queuePos.insert(h, over ? -1 : k);
        if (!over) ++k;
    }
    // [maps-1]
    m_planWaiting = k;
    m_planOver = int(m_queuePos.size()) - k;
    if (!(key.flags & SRV_TCPFLG_LARGEFILES))
        for (const QList<mx::SharedFile> *l : {&m_shared, &m_partial})
            for (const mx::SharedFile &f : *l) m_planTooLarge += f.size > OLD_MAX_FILE_SIZE ? 1 : 0;
}

ServerManager::OfferState ServerManager::offerState(const QByteArray &ed2kHash)
{
    refreshOfferPlan();   // [win-604] made at once when it is out of date (a no-op when nothing changed)
    OfferState s;
    ServerConnection *c = current();
    if (!c) return s;
    if (auto it = m_offered.constFind(ed2kHash); it != m_offered.cend()) {
        s.kind = OfferState::Offered;
        s.offeredAtMs = it->atMs;
        return s;
    }
    if (m_planKey.c != c) return s;   // not made for this server yet
    const auto q = m_queuePos.constFind(ed2kHash);
    if (q == m_queuePos.cend()) return s;
    if (*q < 0) {
        s.kind = OfferState::OverCap;
        s.cap = m_planKey.cap;
        return s;
    }
    // the next packet: a minute after the last one, or 2 s after the login; then one packet a minute
    s.kind = OfferState::Queued;
    const qint64 now = m_clock.elapsed();
    const qint64 next = m_lastOfferMs ? m_lastOfferMs + s_offerEveryMs - now : 2000 - c->connectedForMs();
    const int perPacket = m_planKey.cap ? qMin(m_planKey.cap, 200) : 200;
    s.dueMs = QDateTime::currentMSecsSinceEpoch() + qMax<qint64>(0, next) + qint64(*q / perPacket) * s_offerEveryMs;
    return s;
}

// ---------------------------------------------------------------- UDP
void ServerManager::sendUdp(const ServerInfo &s, quint8 opcode, const QByteArray &payload)
{
    if (!s.ip) return;
    QByteArray d;
    d.append(char(PROT_EDONKEY)).append(char(opcode)).append(payload);
    m_core->sendUdp(s.ip, quint16(s.port + 4), d);
}

void ServerManager::pumpUdpPings()
{
    if (!m_core->cfg().b(QStringLiteral("ed2k/udpPing"), true)) return;
    const qint64 now = m_clock.elapsed();
    if (now - m_lastPingMs < 800 || m_servers.isEmpty()) return;
    m_lastPingMs = now;
    // time out outstanding pings
    for (ServerInfo &s : m_servers) {
        if (s.udpChallenge && now - s.udpPingSentMs > 15000) {
            s.udpChallenge = 0;
            if (s.udpPingTries >= 2) { s.pingedThisSession = true; s.ping = 0; }
        }
    }
    const qint64 epoch = QDateTime::currentSecsSinceEpoch();
    for (int n = 0; n < m_servers.size(); ++n) {
        m_pingCursor = (m_pingCursor + 1) % int(m_servers.size());
        ServerInfo &s = m_servers[m_pingCursor];
        // [net-3] a server on the own network (ed2k/allowLan) is pinged too, as it is dialled
        const bool lanServer = s.ip && !isRoutableIp(s.ip) && m_core->allowLan() && s.port;
        if (!s.ip || s.udpChallenge || (isKnownBadServer(s) && !lanServer)) continue;
        const bool due = !s.pingedThisSession || (epoch - qint64(s.lastPingTime) > 4 * 3600);
        if (!due) continue;
        s.udpChallenge = 0x55AA0000u | quint32(QRandomGenerator::global()->bounded(0x10000));
        s.udpPingSentMs = now;
        ++s.udpPingTries;
        Writer w; w.u32(s.udpChallenge);
        sendUdp(s, OP_GLOBSERVSTATREQ, w.data());
        return;
    }
}

void ServerManager::handleUdp(quint32 ip, quint16 port, const QByteArray &d)
{
    if (d.size() < 2 || quint8(d[0]) != PROT_EDONKEY) return;
    const int idx = indexOfIp(ip, quint16(port - 4));
    const int idxAny = idx >= 0 ? idx : indexOfIp(ip);
    if (idxAny < 0) return;   // only answers from servers we know
    Reader r(d);
    r.skip(2);
    const quint8 op = quint8(d[1]);
    switch (op) {
    case OP_GLOBSERVSTATRES: {
        ServerInfo &s = m_servers[idxAny];
        const quint32 ch = r.u32();
        if (!r.ok() || ch != s.udpChallenge || !s.udpChallenge) return;
        s.udpChallenge = 0;
        s.udpPingTries = 0;
        s.pingedThisSession = true;
        s.ping = quint32(qMax<qint64>(1, m_clock.elapsed() - s.udpPingSentMs));
        s.lastPingTime = quint32(QDateTime::currentSecsSinceEpoch());
        s.users = r.u32();
        s.files = r.u32();
        if (r.remaining() >= 4) s.maxUsers = r.u32();
        if (r.remaining() >= 8) { s.softFiles = r.u32(); s.hardFiles = r.u32(); }
        if (r.remaining() >= 4) s.udpFlags = r.u32();
        if (r.remaining() >= 4) s.lowIdUsers = r.u32();
        if (r.remaining() >= 8) { s.obfuscationUdpPort = r.u16(); s.obfuscationTcpPort = r.u16(); s.udpKey = r.u32(); }
        s.failCount = 0;
        m_dirty = true;
        emit changed();
        break;
    }
    case OP_GLOBSEARCHRES: {
        // one or more concatenated <E3 99 entry> records
        QList<SearchResultEntry> list;
        for (;;) {
            SearchResultEntry e;
            if (!parseSearchResultEntry(r, &e)) break;
            if (e.size > 0) list.append(e);
            if (r.remaining() >= 2 && quint8(*r.cur()) == PROT_EDONKEY && quint8(*(r.cur() + 1)) == OP_GLOBSEARCHRES) r.skip(2);
            else break;
        }
        if (m_udpActive) {
            auto it = m_searches.find(m_udpActive);
            if (it != m_searches.end()) emitHits(*it, list, m_servers[idxAny].id(), false);
        }
        break;
    }
    case OP_GLOBFOUNDSOURCES: {
        const ServerInfo &s = m_servers[idxAny];
        for (;;) {
            const QByteArray hash = r.hash16();
            const quint8 count = r.u8();
            QList<PeerDescriptor> list;
            for (int i = 0; i < count && r.ok(); ++i) {
                PeerDescriptor p;
                const quint32 id = r.u32();
                p.port = r.u16();
                if (!r.ok()) break;
                if (isLowId(id)) { p.lowId = id; p.serverIp = s.ip; p.serverPort = s.port; } else p.ip = id;
                p.fileHash = hash;
                if (p.isValid()) list.append(p);
            }
            if (!r.ok()) break;
            if (!list.isEmpty()) emit sourcesFound(hash, list, QStringLiteral("udp server"));
            if (r.remaining() >= 2 && quint8(*r.cur()) == PROT_EDONKEY && quint8(*(r.cur() + 1)) == OP_GLOBFOUNDSOURCES) r.skip(2);
            else break;
        }
        break;
    }
    default:
        break;
    }
}

} // namespace mx::ed2k

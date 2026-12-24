// SPDX-License-Identifier: GPL-3.0-or-later
// Soulseek: the server connection and its messages; the distributed search network as a leaf: one
// parent sends us the searches of others, we never take children (and tell the server so).
#include "slsk_plugin_impl.h"
#include "slsk_source.h"
#include "slsk_upload.h"

#include "mx/settings_keys.h"
#include "mx/ui_text.h"

#include <QtNetwork/QHostAddress>
#include <QtNetwork/QTcpSocket>

namespace mx::slsk {

namespace {
constexpr qint64 kServerLimit = 32 << 20;   // the room list and the list of donors are long
constexpr qint64 kDistribLimit = 16 * 1024;
}

void SoulseekPlugin::onServerReadyRead()
{
    const QPointer<SoulseekPlugin> self(this);
    QTcpSocket *s = m_sock;
    if (!s) return;
    const QByteArray d = s->readAll();
    account(false, d.size());
    m_in.feed(d);
    while (self && m_sock == s) {
        QByteArray m;
        // before the login only its answer is expected
        const FrameReader::Result r =
            m_in.next(4, [this](quint32) { return m_login == LoggedIn ? kServerLimit : qint64(256 * 1024); }, &m);
        if (r == FrameReader::More) return;
        if (r == FrameReader::Bad) return retryLater(MX_TT("the server sent something that is not Soulseek"));
        Reader rd(m);
        const quint32 code = rd.u32();
        onServerMessage(code, m.mid(4));
    }
}

void SoulseekPlugin::onLoginReply(const QByteArray &d)
{
    Reader r(d);
    const bool ok = r.u8() != 0;
    const QString text = r.str(64 * 1024);
    if (!r.ok()) return retryLater(MX_TT("the server's answer to the login was not understood"));
    if (!ok) {
        // only words of our own get into the state and the log: the server could answer with anything, also
        // with what it was just sent
        if (text == QLatin1String("SVRFULL")) return retryLater(MX_TT("the server is full"), 60000);
        mx::TypedText whyTyped = MX_TT("The server refused the login");
        if (text == QLatin1String("INVALIDPASS"))
            whyTyped = MX_TT("Wrong password: this user name belongs to somebody already");
        else if (text == QLatin1String("INVALIDUSERNAME")) whyTyped = MX_TT("The server does not accept this user name");
        else if (text == QLatin1String("EMPTYPASSWORD")) whyTyped = MX_TT("The password is empty");
        else if (text == QLatin1String("INVALIDVERSION")) whyTyped = MX_TT("The server does not accept this program version any more");
        else if (text == QLatin1String("SVRPRIVATE")) whyTyped = MX_TT("The server takes no new user names now");
        const QString why = whyTyped.english();
        log(QStringLiteral("login refused: %1").arg(why));
        return logout(Refused, whyTyped);   // not tried again until the user does
    }
    m_ownIp = r.u32();
    m_loginTimer.stop();
    m_login = LoggedIn;
    m_stateText.clear();
    m_lastPing = m_loggedInAt = m_clock.elapsed();
    m_mapLoginAt = QDateTime::currentMSecsSinceEpoch();   // [maps-1]
    log(QStringLiteral("logged in, listening on port %1").arg(m_port));
    if (!text.trimmed().isEmpty()) emit serverMessage(m_server, text.trimmed());
    sendPorts();
    sendServer(srv::SetStatus, Writer().u32(2).d);
    sendServer(srv::AcceptChildren, Writer().u8(0).d);
    sendShareCounts();
    for (const QString &u : std::as_const(m_hotlist)) sendServer(srv::WatchUser, Writer().str(u).d);
    buildShares();
    emitStatus();
    m_uploads->cameOnline();
    const auto src = m_sources;
    for (SlskSource *s : src) s->cameOnline();
    sendDueSearches();
}

void SoulseekPlugin::sendPorts()
{
    const int port = m_hidden ? 0 : m_mapped.value(m_port, m_port), obf = m_mapped.value(m_obfPort, m_obfPort);
    Writer w;
    w.u32(quint32(port));
    if (m_obfPort && !m_hidden) w.u32(1).u32(quint32(obf));
    sendServer(srv::SetWaitPort, w.d);
}

void SoulseekPlugin::sendShareCounts()
{
    if (m_login != LoggedIn) return;
    if (!m_sharesReady) return;   // told when the list is there
    sendServer(srv::SharedFoldersFiles, Writer().u32(quint32(m_shares->folders())).u32(quint32(m_shares->files())).d);
    // [share-gnut] what the server has from us, and when; said when it changes
    m_countsTrace.sentAt = QDateTime::currentMSecsSinceEpoch();
    m_countsTrace.folders = quint32(m_shares->folders());
    m_countsTrace.files = quint32(m_shares->files());
    ++m_countsTrace.times;
    if (m_countsLogged[0] != m_countsTrace.folders || m_countsLogged[1] != m_countsTrace.files) {
        m_countsLogged[0] = m_countsTrace.folders;
        m_countsLogged[1] = m_countsTrace.files;
        log(QStringLiteral("share counts sent to the server: %1 folders, %2 files")
                .arg(QString::number(m_countsTrace.folders), QString::number(m_countsTrace.files)));
    }
    const bool want = m_shares->files() > 0;   // nothing shared: the searches of others are no use here
    if (want != m_wantSearches) searchWanted(want);
}

void SoulseekPlugin::searchWanted(bool on)
{
    m_wantSearches = on;
    if (on) {
        dropParent(true);
    } else {
        dropParent(false);
        sendServer(srv::HaveNoParent, Writer().u8(0).d);
    }
}

void SoulseekPlugin::dropParent(bool askAgain)
{
    const QPointer<PeerLink> p = m_parent;
    m_parent = nullptr;
    const auto cands = m_candidates.keys();
    m_candidates.clear();
    if (p) p->close();
    for (PeerLink *l : cands) l->close();
    if (!askAgain) return;
    sendServer(srv::HaveNoParent, Writer().u8(1).d);
    m_level = 0;
    m_root = m_user;
    tellBranch();
}

// Only what changed, and not more often than every five seconds: a parent can say something else in every
// message (tick() tells the last word)
void SoulseekPlugin::tellBranch()
{
    const qint64 now = m_clock.elapsed();
    if ((m_level == m_toldLevel && m_root == m_toldRoot) || now - m_toldAt < 5000) return;
    m_toldAt = now;
    if (m_root != m_toldRoot) sendServer(srv::BranchRoot, Writer().str(m_root).d);
    if (m_level != m_toldLevel) sendServer(srv::BranchLevel, Writer().u32(quint32(m_level)).d);
    m_toldRoot = m_root;
    m_toldLevel = m_level;
}

void SoulseekPlugin::tryParents(const QByteArray &d)
{
    if (!m_wantSearches || m_parent) return;
    Reader r(d);
    const quint32 n = qMin(r.u32(), 10u);
    for (quint32 i = 0; i < n && m_candidates.size() < 10; ++i) {
        const QString user = r.str(256);
        const quint32 ip = r.u32(), port = r.u32();
        if (!r.ok()) return;
        if (user.isEmpty() || user == m_user || ip == 0 || port == 0 || port > 65535) continue;
        bool known = false;
        for (PeerLink *l : std::as_const(m_links)) if (l->type() == 'D' && l->user() == user) known = true;
        if (known) continue;
        QTcpSocket *s = newSocket(nullptr);
        if (!s) return;
        auto *l = new PeerLink(s, true, false, this);
        l->sendInitOnConnect(frame8(1, Writer().str(m_user).str(QStringLiteral("D")).u32(0).d), user, 'D');
        l->setLimit([](quint32) { return kDistribLimit; });
        addLink(l);
        m_candidates.insert(l, Candidate{-1, QString(), m_clock.elapsed()});
        connect(l, &PeerLink::message, this, [this, l](quint32 code, const QByteArray &m) { onParentMessage(l, code, m); });
        s->connectToHost(QHostAddress(ip), quint16(port));
    }
}

void SoulseekPlugin::onParentMessage(PeerLink *l, quint32 code, const QByteArray &d)
{
    Reader r(d);
    if (code == dist::Embedded) {   // older programs pass the server's wrapping on
        const quint8 inner = r.u8();
        if (!r.ok() || inner != dist::Search) return;
        return onParentMessage(l, inner, d.mid(1));
    }
    const bool cand = m_candidates.contains(l);
    if (code == dist::BranchLevel) {
        const qint32 level = qint32(r.u32());
        if (!r.ok() || level < 0 || level > 100000) return;
        if (cand) {
            m_candidates[l].level = level;
            if (level == 0) m_candidates[l].root = l->user();
        } else if (l == m_parent) {
            m_level = level + 1;
            tellBranch();
        }
    } else if (code == dist::BranchRoot) {
        const QString root = r.str(256);
        if (!r.ok() || root.isEmpty()) return;
        if (cand) {
            m_candidates[l].root = root;
        } else if (l == m_parent) {
            m_root = root;
            tellBranch();
        }
    } else if (code == dist::Search) {
        if (cand) {   // the first that sends a search and told its place is our parent
            const Candidate c = m_candidates.value(l);
            if (c.level < 0 || c.root.isEmpty() || m_parent) return;
            m_candidates.remove(l);
            const auto others = m_candidates.keys();
            m_candidates.clear();
            m_parent = l;
            for (PeerLink *o : others) o->close();
            sendServer(srv::HaveNoParent, Writer().u8(0).d);
            m_root = c.root;
            m_level = c.level + 1;
            m_toldAt = -100000;   // a new place: at once
            tellBranch();
            qCInfo(lcSlsk) << "searches of other users come in now, level" << m_level;
        }
        if (l != m_parent) return;
        if (++m_parentSearches > 5000) return l->close();   // in one second: no parent does that
        if (r.u32() != 49) return;
        const QString user = r.str(256);
        const quint32 token = r.u32();
        const QString terms = r.str(4096);
        if (r.ok()) answerSearch(user, token, terms);
    }
}

void SoulseekPlugin::onServerMessage(quint32 code, const QByteArray &d)
{
    if (m_login == LoggingIn) {
        if (code == srv::Login) onLoginReply(d);
        return;
    }
    if (m_login != LoggedIn) return;
    Reader r(d);
    switch (code) {
    case srv::GetPeerAddress: onAddress(d); break;
    case srv::ConnectToPeer: onConnectRequest(d); break;
    case srv::CantConnectToPeer: onPierceFailed(r.u32()); break;
    case srv::PossibleParents: tryParents(d); break;
    case srv::ResetDistributed: if (m_wantSearches) dropParent(true); break;
    case srv::EmbeddedMessage:   // no parent was found for us: the server sends the searches itself
        if (r.u8() == dist::Search && !m_parent) {
            if (r.u32() != 49) break;
            const QString user = r.str(256);
            const quint32 token = r.u32();
            const QString terms = r.str(4096);
            if (r.ok()) answerSearch(user, token, terms);
        }
        break;
    case srv::FileSearch: {
        const QString user = r.str(256);
        const quint32 token = r.u32();
        const QString terms = r.str(4096);
        if (r.ok()) answerSearch(user, token, terms);
        break;
    }
    case srv::ExcludedSearchPhrases: {
        m_excluded.clear();
        const quint32 n = qMin(r.u32(), 500u);
        for (quint32 i = 0; i < n && r.ok(); ++i) {
            const QString p = r.str(1024);
            if (r.ok() && !p.isEmpty()) m_excluded << p;
        }
        break;
    }
    case srv::WishlistInterval: {
        const quint32 s = r.u32();
        if (r.ok()) m_wishlistMs = qint64(qBound(60u, s, 86400u)) * 1000;
        break;
    }
    case srv::Relogged:
        // the same name logged in somewhere else: that one wins, no fight about it
        log(QStringLiteral("logged out: the same name logged in somewhere else"));
        logout(Kicked, MX_TT("Logged out: your name logged in somewhere else. Press Log In to use it here"));
        break;
    case srv::AdminMessage: {
        const QString t = r.str(64 * 1024);
        if (r.ok() && !t.trimmed().isEmpty()) emit serverMessage(m_server, t.trimmed());
        break;
    }
    case srv::MessageUser: {
        const quint32 id = r.u32();
        const quint32 when = r.u32();
        const QString user = r.str(256);
        const QString text = r.str(64 * 1024);
        if (!r.ok()) break;
        sendServer(srv::MessageAcked, Writer().u32(id).d);   // else it comes again and again
        mx::ChatMessage m;
        m.kind = mx::ChatKind::Private;
        m.from.net = net();
        m.from.id = m.from.name = user;
        m.text = text;
        m.time = when ? QDateTime::fromSecsSinceEpoch(when) : QDateTime::currentDateTime();
        emit m_chat.messageReceived(m);
        break;
    }
    case srv::WatchUser:
    case srv::GetUserStatus: {
        const QString user = r.str(256);
        bool exists = true;
        if (code == srv::WatchUser) exists = r.u8() != 0;
        const quint32 st = exists ? r.u32() : 0;
        if (!r.ok()) break;
        int files = -1;
        if (code == srv::WatchUser && exists) {
            r.u32(); r.u32(); r.u32();
            const quint32 f = r.u32();
            if (r.ok()) files = int(qMin(f, 100000000u));
        }
        if (st == 0) m_addr.remove(user);
        if (m_hotlist.contains(user)) {
            mx::UserRef u;
            u.net = net();
            u.id = u.name = user;
            emit m_chat.userPresence(u, st != 0, files, QString());
        }
        const auto src = m_sources;
        for (SlskSource *s : src) if (s->user() == user) s->userStatus(st != 0);
        break;
    }
    case srv::GetUserStats: {
        const QString user = r.str(256);
        const quint32 speed = r.u32();
        r.u32(); r.u32();
        const quint32 files = r.u32();
        if (!r.ok() || !m_whois.contains(user)) break;
        Whois &w = m_whois[user];
        w.stats = true;
        w.info.insert(QStringLiteral("files"), int(qMin(files, 100000000u)));
        if (speed) w.info.insert(QStringLiteral("connection"), speedText(speed));
        if (w.details) finishWhois(user, QString());
        break;
    }
    default: break;
    }
}

} // namespace mx::slsk

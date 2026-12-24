// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed3k_plugin_impl.h"

#include <limits>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QSaveFile>
#include <QtCore/QUrl>
#include <QtCore/QUrlQuery>
#include <QtNetwork/QUdpSocket>

#include "ed3k_version.h"
#include "ed3k_words.h"
#include "mx/diagnostics.h"
#include "mxhash/links.h"
#include "mx/net_policy.h"
#include "mx/ed3k_links.h"
#include "mx/log_text.h"
#include "mx/settings_keys.h"

static void initEd3kResources()
{
    Q_INIT_RESOURCE(ed3k);   // the shipped node list (a static library: initialised by hand)
}

namespace mx {
NetworkPlugin *createEd3kPlugin(QObject *parent, const QString &testNetwork) { return new ed3k::Ed3kPlugin(parent, testNetwork); }
}

namespace mx::ed3k {

namespace {
constexpr qint64 kMin = 60 * 1000;
qint64 lookMinute() { return 60 * Node::second(); }   // [ed3k-avail] the waits between source lookups (tests: shorter)
}

Contact parseNodeLink(const QString &text)
{
    Contact c;
    const QString t = text.trimmed();
    const int q = int(t.indexOf(QLatin1Char('?')));
    if (q < 0 || t.left(q).compare(QLatin1String("ed3k:node"), Qt::CaseInsensitive) != 0 || !t.left(q).endsWith(QLatin1String(":node")))
        return c;
    const QUrlQuery u(t.mid(q + 1));
    const QStringList ids = u.allQueryItemValues(QStringLiteral("id")), eps = u.allQueryItemValues(QStringLiteral("ep"), QUrl::FullyDecoded);
    const QByteArray id = QByteArray::fromHex(ids.value(0).toLatin1());
    if (ids.size() != 1 || ids[0].size() != 32 || id.size() != 16 || id.toHex() != ids[0].toLower().toLatin1() || eps.size() > 2) return c;
    bool v4 = false, v6 = false;
    for (const QString &e : eps) {
        const Endpoint ep = Endpoint::parse(e);
        if (!ep.isValid() || (ep.v4() ? std::exchange(v4, true) : std::exchange(v6, true))) return {};   // two of one family: invalid
        if (ep.v4()) c.ep = ep;                                // the only family this client uses
    }
    if (c.ep.isValid()) c.id = id;
    return c;
}

QString nodeLink(const Contact &c)
{
    return QStringLiteral("ed3k:node?id=%1&ep=%2").arg(QString::fromLatin1(c.id.toHex()), c.ep.toString());
}

QString peerUri(const PeerAddr &p)
{
    QString s = QStringLiteral("ed3k:peer?id=") + QString::fromLatin1(p.id.toHex());
    if (p.ep.isValid()) s += QStringLiteral("&ep=") + p.ep.toString();
    for (const Contact &r : p.relays) s += QStringLiteral("&relay=%1@%2").arg(QString::fromLatin1(r.id.toHex()), r.ep.toString());
    return s;
}

PeerAddr parsePeerUri(const QString &uri, bool named)
{
    PeerAddr p;
    if (!uri.startsWith(QLatin1String("ed3k:peer?"))) return p;
    const QUrlQuery u(uri.mid(10));
    p.id = QByteArray::fromHex(u.queryItemValue(QStringLiteral("id")).toLatin1());
    const Endpoint e = Endpoint::parse(u.queryItemValue(QStringLiteral("ep")));
    if (acceptable(e, named)) p.ep = e;
    const auto relays = u.allQueryItemValues(QStringLiteral("relay"));
    for (const QString &r : relays) {
        const Contact c{QByteArray::fromHex(r.section(QLatin1Char('@'), 0, 0).toLatin1()), Endpoint::parse(r.section(QLatin1Char('@'), 1))};
        if (p.relays.size() < 2 && c.id.size() == 16 && acceptable(c.ep, named)) p.relays << c;
    }
    return p;
}

Ed3kPlugin::Ed3kPlugin(QObject *parent, const QString &network) : m_network(network)
{
    setParent(parent);
    m_hub = std::make_unique<SourceHub>(QString());            // init() gives it its file
    connect(&m_timer, &QTimer::timeout, this, &Ed3kPlugin::tick);
}

Ed3kPlugin::~Ed3kPlugin() { stop(); }

void Ed3kPlugin::init(const PluginContext &ctx)
{
    m_ctx = ctx;
    if (m_ctx.dataDir.isEmpty()) m_ctx.dataDir = QDir(ctx.profileDir).filePath(QStringLiteral("ed3k"));
    m_hub = std::make_unique<SourceHub>(m_ctx.dataDir);
    // 12.5: a slot offer for a file a download still wants is taken, also when the engine let its source go
    // or after a restart: the download is told of the uploader, and the source it opens takes the offer
    m_hub->wantedBy = [this](const QByteArray &root) {
        for (auto it = m_wanted.cbegin(); it != m_wanted.cend(); ++it)
            if (it->root == root) return it.key();
        return QString();
    };
    m_hub->ownAddr = [this] { return m_node ? m_node->ownAddr() : PeerAddr(); };
    connect(m_hub.get(), &SourceHub::offerWaits, this, [this](const QString &downloadId, const PeerAddr &p) {
        if (!m_started || !m_wanted.contains(downloadId)) return;
        SearchSource s;
        s.net = Net::Ed3k;
        s.user.net = Net::Ed3k;
        s.user.id = QString::fromLatin1(p.id.toHex());
        s.user.name = s.user.id.left(12);
        s.user.address = p.ep.toString();
        s.uri = peerUri(p);
        s.connection = QStringLiteral("ed3k");
        emit sourcesFound(downloadId, {s});
    });
    if (!ctx.settings) return;
    connect(ctx.settings, &Settings::changed, this, [this](const QString &key, const QVariant &) {
        if (key == keys::ed3k::Nodes) {
            if (m_started) {
                m_node->kad()->forgetKept();
                useNodesSetting();
            }
            emit serversChanged();                             // [maps-1] its row is there at once
        } else if (key == keys::ed3k::NodeSources && m_started) {   // [ed3k-12]
            m_node->kad()->setFetchAllowed(!NodeListFetch::sources(m_ctx.settings->sl(keys::ed3k::NodeSources)).isEmpty());
        } else if ((key == keys::ed3k::Port || key == keys::ed2k::TcpPort || key == keys::ed3k::IndexNode || key == keys::ed3k::Router
                    || key == keys::ed3k::DeclineKinds || key.endsWith(QLatin1String("/enabled")) || key.endsWith(QLatin1String("port"), Qt::CaseInsensitive)
                    || key == keys::connection::RandomizePorts)
                   && m_started) {
            QTimer::singleShot(0, this, [this] {               // several at once: one restart
                if (!m_started || (portWanted() == m_wantedPort
                                   && m_ctx.settings->b(keys::ed3k::IndexNode) == m_node->options().indexNode
                                   && m_ctx.settings->b(keys::ed3k::Router) == m_node->options().router
                                   && declinedKinds() == m_node->options().declineKinds))
                    return;
                stop();
                start();
            });
        }
    });
}

// The key is the node's identity and stays the same for good; made at the first start.
std::shared_ptr<Identity> Ed3kPlugin::loadIdentity() { return identityIn(m_ctx.dataDir); }

// [ed3k-12] Protocol.md 14.2 for a new profile: eD2k asks for the user hash derived from this profile's node ID
// (mx/ed3k_links.h); the identity is made then if it is not there yet, where the plugin will find it
[[maybe_unused]] static const bool kUserHashProvider = (ed3kjoin::setUserHashProvider([](const QString &profileDir) {
    const auto id = Ed3kPlugin::identityIn(QDir(profileDir).filePath(QStringLiteral("ed3k")));
    return id ? ed2kUserHash(id->nodeId()) : QByteArray();
}), true);

std::shared_ptr<Identity> Ed3kPlugin::identityIn(const QString &dataDir)
{
    QDir().mkpath(dataDir);
    const QString path = QDir(dataDir).filePath(QStringLiteral("identity.key"));
    QFile f(path);
    if (f.open(QIODevice::ReadOnly))
        if (auto id = Identity::fromSeed(f.readAll())) return id;
    f.close();
    auto id = Identity::generate();
    QSaveFile out(path);
    if (id && out.open(QIODevice::WriteOnly)) {
        out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        out.write(id->seed());
        out.commit();
    }
    return id;
}

void Ed3kPlugin::start()
{
    if (m_started) return;
    m_error.clear();
    if (m_ctx.settings) {
        const netpolicy::Verdict v = netpolicy::verdict(Net::Ed3k, m_ctx.settings);
        if (!v.allowed) {
            m_error = v.reason;
            emit logMessage(v.logReason);
            emit statusChanged(status());
            return;
        }
    }
    auto *s = new QUdpSocket;
    const int wanted = m_wantedPort = portWanted();
    QString why;
    bool bound = false;
    // [ed3k-12] the port wanted (Protocol.md 14.1: by default the number of the eD2k TCP port), else the one ed3k had
    // before 6.02, else any
    if (!m_network.isEmpty())                                   // a test network stays on this computer
        bound = s->bind(QHostAddress::LocalHost, quint16(wanted)) || (wanted && s->bind(QHostAddress::LocalHost, 0));
    else
        bound = netpolicy::bindUdp(s, m_ctx.settings, quint16(wanted), &why)
                || (wanted != 4680 && !udpOfOthers().contains(4680) && netpolicy::bindUdp(s, m_ctx.settings, 4680, &why))
                || netpolicy::bindUdp(s, m_ctx.settings, 0, &why);
    if (bound && wanted && s->localPort() != wanted)
        emit logMessage(QStringLiteral("ed3k: UDP port %1 is taken, port %2 is used").arg(QString::number(wanted), QString::number(s->localPort())));
    if (bound && s->localAddress().protocol() != QAbstractSocket::IPv4Protocol) {     // IPv4 only (see QuicEndpoint)
        bound = false;
        why = MX_TR("ed3k needs an IPv4 address");
    }
    if (!m_identity) m_identity = loadIdentity();
    if (!bound || !m_identity) {
        m_error = bound ? MX_TT("no identity key") : why.isEmpty() ? TypedText::outside(s->errorString()) : TypedText::either(why);
        delete s;
        emit statusChanged(status());
        return;
    }
    m_port = s->localPort();
    Node::Options o;
    o.network = m_network;
    o.agent = (m_ctx.clientName + QLatin1Char(' ') + m_ctx.clientVersion).trimmed();
    o.indexNode = m_ctx.settings && m_ctx.settings->b(keys::ed3k::IndexNode);
    o.router = m_ctx.settings && m_ctx.settings->b(keys::ed3k::Router);    // without settings (tests): a leaf
    o.declineKinds = declinedKinds();
    if (!m_network.isEmpty()) o.storeNeedsContacts = 1;
    if (!m_share) {
        m_share = std::make_unique<ShareIndex>(m_ctx.library, m_ctx.dataDir, m_ctx.profileClock);
    }
    m_node = std::make_unique<Node>(m_identity, o);
    m_node->quic()->traffic = [this](qint64 down, qint64 up) { m_wireDown += down; m_wireUp += up; };
    m_node->quic()->stray = [](const QByteArray &d) { consumeProbeDatagram(d); };    // the Connection Test's port check
    m_node->kad()->load(QDir(m_ctx.dataDir).filePath(QStringLiteral("contacts.dat")));
    // what a router answers others in a minute follows the user's upload limit (bytes/s; 0 = none)
    m_node->kad()->upLimit = [l = m_ctx.limiter] { return l ? l->limitBps(RateLimiter::Up) : 0; };
    connect(m_node->kad(), &Kad::changed, this, [this] { emit serversChanged(); });
    m_publish = std::make_unique<Publisher>(m_node.get(), m_share.get());
    m_publish->setStateFile(QDir(m_ctx.dataDir).filePath(QStringLiteral("publish.dat")));   // [small-611]
    m_uploads = std::make_unique<Uploads>(m_node.get(), m_share.get(), m_ctx);
    m_node->onFileRequest = [this](Exchange *x, QuicConn *c, const QByteArray &b) { m_uploads->accept(x, c, b); };
    m_node->onSlotOffer = [this](Exchange *x, QuicConn *c, const QByteArray &b) { m_hub->slotOffer(x, c, b); };
    connect(m_uploads.get(), &Uploads::changed, this, &NetworkPlugin::uploadChanged);
    connect(m_uploads.get(), &Uploads::finished, this, &NetworkPlugin::uploadFinished);
    connect(m_uploads.get(), &Uploads::fileBytes, this, [this](qint64 n) { m_fileUp += n; });
    m_node->start(s);
    m_publish->start();
    useNodesSetting();
    loadBad();
    if (QFile f(QDir(m_ctx.dataDir).filePath(QStringLiteral("nodes.ed3knod"))); f.open(QIODevice::ReadOnly))
        m_node->kad()->importNodeList(f.read(64 * 1024));
    // [ed3k-12] bootstrap.md 1 sources 4 to 6: the shipped list, eD2k peers that run ed3k too, fetched lists
    m_node->kad()->setShippedList(shippedList());
    m_node->kad()->setFetchAllowed(m_ctx.settings && !NodeListFetch::sources(m_ctx.settings->sl(keys::ed3k::NodeSources)).isEmpty());
    connect(m_node->kad(), &Kad::fetchNodeLists, this, &Ed3kPlugin::fetchNodeLists);
    ed3kjoin::setReceiver(this, [this](const QByteArray &uh, const QHostAddress &ip, quint16 port) { offerEd2kPeer(uh, ip, port); });
    m_started = true;
    m_timer.start(1000);
    m_share->setFiles(m_files);
    emit statusChanged(status());
}

int Ed3kPlugin::portWanted() const
{
    const int p = m_ctx.settings ? m_ctx.settings->i(keys::ed3k::Port) : 0;
    if (!m_ctx.settings) return p;
    const int first = p > 0 ? p : qBound(0, m_ctx.settings->i(keys::ed2k::TcpPort), 65535);   // Protocol.md 14.1
    // review 2, Low 2: never a number another enabled network is set to use for UDP, whichever binds first; then
    // the number ed3k had before 6.02, then any
    const QSet<int> others = udpOfOthers();
    if (!others.contains(first)) return first;
    return others.contains(4680) ? 0 : 4680;
}

QSet<int> Ed3kPlugin::udpOfOthers() const
{
    QSet<int> out;
    const Settings *s = m_ctx.settings;
    if (!s) return out;
    const auto on = [s](Net n) { return s->b(keys::enabledKey(n)); };
    const bool random = s->b(keys::connection::RandomizePorts);
    if (on(Net::ED2K) || on(Net::Kad)) out << s->i(keys::ed2k::UdpPort) << s->i(keys::kad::UdpPort);   // one socket
    if (on(Net::BitTorrent) && !random) out << s->i(keys::bt::ListenPort);                            // DHT and uTP
    if (on(Net::Gnutella)) out << s->i(keys::gnutella::Port);
    if (on(Net::Overlay) && !random) out << s->i(keys::connection::TcpPort);                         // librats over UDP
    if (on(Net::Rats)) out << s->i(keys::rats::ListenPort) << s->i(keys::rats::DhtPort);
    out.remove(0);                                                                                    // 0: a random port
    return out;
}

QByteArray Ed3kPlugin::shippedList()
{
    if (!s_shippedForTests.isEmpty()) return s_shippedForTests;
    initEd3kResources();
    QFile f(QStringLiteral(":/mx/ed3k/nodes.ed3knod"));
    return f.open(QIODevice::ReadOnly) ? f.read(64 * 1024) : QByteArray();
}

void Ed3kPlugin::offerEd2kPeer(const QByteArray &userHash, const QHostAddress &ip, quint16 tcpPort)
{
    // bootstrap.md 1 source 4 with eMuleQt's limits: while the table holds < 10 contacts, one a second, each address
    // once in 10 min
    if (!m_started || (m_ctx.settings && !m_ctx.settings->b(keys::ed3k::SeedFromEd2k))) return;
    const QByteArray obf = nodeIdFromUserHash(userHash);
    if (obf.isEmpty() || m_node->kad()->contacts() >= 10) return;
    const Endpoint ep = Endpoint::from(ip, tcpPort);
    if (!ep.v4() || !acceptable(ep, m_node->named()) || ep == m_node->adopted()) return;
    const qint64 t = Node::now();
    if (m_lastEd2kDial >= 0 && t - m_lastEd2kDial < 1000) return;
    m_ed2kTried.removeIf([t](const auto &it) { return t - it.value() >= 10 * kMin; });
    if (m_ed2kTried.contains(ep.wire()) || !m_node->mayDial(ep, {})) return;
    m_ed2kTried.insert(ep.wire(), t);
    m_lastEd2kDial = t;
    ++m_ed2kDials;
    m_node->kad()->dialEd2kPeer(obf, ep);
}

void Ed3kPlugin::fetchNodeLists()
{
    if (!m_started || !m_ctx.settings) return;
    const QList<NodeListFetch::Source> src = NodeListFetch::sources(m_ctx.settings->sl(keys::ed3k::NodeSources));
    if (src.isEmpty()) return;
    if (!m_fetch) {
        m_fetch = new NodeListFetch(m_ctx.settings, QStringLiteral("OctoMX/" MX_VERSION_STRING), this);
        connect(m_fetch, &NodeListFetch::log, this, [this](const QString &l) { emit logMessage(l); });
    }
    const QPointer<Ed3kPlugin> self(this);
    m_fetch->run(src, [self](const QByteArray &body, const NodeListFetch::Source &from) {
        // bootstrap.md 2: signed by the source's key, the other checks, at most 30 days old
        return self && self->m_started && self->m_node->kad()->importFetched(body, from.key, 30) >= 0;
    });
}

void Ed3kPlugin::useNodesSetting()
{
    const QStringList nodes = m_ctx.settings ? m_ctx.settings->sl(keys::ed3k::Nodes) : QStringList();
    for (const QString &n : nodes) {
        const Contact c = parseNodeLink(n);
        if (!c.id.isEmpty())
            m_node->kad()->addSeed(c, true);
        else if (!n.trimmed().isEmpty())
            emit logMessage(QStringLiteral("ed3k: not a node link: %1").arg(userText(n.left(100))));
    }
}

void Ed3kPlugin::stop()
{
    if (!m_started) return;
    m_started = false;
    ed3kjoin::clearReceiver(this);
    m_timer.stop();
    const auto searches = m_searches.keys();
    m_searches.clear();
    for (quint32 id : searches) emit searchDone(id);
    for (Wanted &w : m_wanted) w.running = false;
    m_uploads->stopAll();
    // [hot-603] issue 54: the node ends first, while what its callbacks reach still exists; once shutdown() returned
    // none of its lookups or requests calls back (ed3k_node.h), so the publisher and the uploads may go
    m_node->shutdown();
    m_node->onFileRequest = {};
    m_node->onSlotOffer = {};
    m_uploads.reset();
    m_publish.reset();
    m_node.reset();
    m_port = 0;
    emit statusChanged(status());
}

NetworkStatus Ed3kPlugin::status() const
{
    NetworkStatus s;
    s.net = Net::Ed3k;
    if (!m_started) {
        s.state = m_error.isEmpty() ? ConnState::Disconnected : ConnState::Error;
        s.statusText = m_error.isEmpty() ? MX_TT("Not connected") : m_error.toTyped();
        return s;
    }
    const int nodes = m_node->kad()->contacts(), index = int(m_node->kad()->indexNodes().size());
    s.state = nodes + index > 0 ? ConnState::Connected : ConnState::Connecting;
    s.statusText = nodes + index > 0 ? MX_TT("Connected (%1, %2)").arg(typedNoun(nodes, MX_TR("node"))).arg(typedNoun(index, MX_TR("index node")))
                                     : MX_TT("Looking for nodes...");
    s.peers = nodes + index;
    s.primaryLinks = nodes + index > 0 ? 1 : 0;
    s.firewalled = m_node->nat() == Node::NatCone || m_node->nat() == Node::NatSymmetric;
    s.listenPort = m_port;
    const Endpoint own = m_node->ownEndpoint();
    if (own.isValid()) s.externalAddress = own.address().toString();
    return s;
}

// ---------------------------------------------------------------- nodes
QList<ServerEntry> Ed3kPlugin::servers() const
{
    QList<ServerEntry> l;
    const QList<Contact> kept = addedNodes();
    for (const Contact &c : kept) {
        ServerEntry e;
        e.net = Net::Ed3k;
        e.id = QString::fromLatin1(c.id.toHex());
        e.address = c.ep.toString();
        QuicConn *conn = m_node ? m_node->connectionTo(c.id) : nullptr;
        const Node::Session *s = conn ? m_node->session(conn) : nullptr;
        e.name = s && !s->hello.agent.isEmpty() ? s->hello.agent : e.id.left(12);
        e.state = conn ? ConnState::Connected : ConnState::Disconnected;
        e.isStatic = true;
        l << e;
    }
    return l;
}

QList<Contact> Ed3kPlugin::addedNodes() const
{
    if (m_node) return m_node->kad()->keptSeeds();
    QList<Contact> l;
    const QStringList nodes = m_ctx.settings ? m_ctx.settings->sl(keys::ed3k::Nodes) : QStringList();
    for (const QString &n : nodes)
        if (const Contact c = parseNodeLink(n); !c.id.isEmpty() && !l.contains(c)) l << c;
    return l;
}

// [maps-1] a node the user adds or removes is kept in the setting ed3k/nodes, as one added by Add Link... (and as the
// other networks keep theirs): it is there after a restart, and while the network is off. The change of the setting
// brings it to the node and tells of the row (init())
void Ed3kPlugin::addServer(const QString &address, const QString &)
{
    const Contact c = parseNodeLink(address);
    if (c.id.isEmpty()) {
        emit logMessage(QStringLiteral("ed3k: not a node link: %1").arg(userText(address.left(100))));
        return;
    }
    if (m_ctx.settings) {
        QStringList nodes = m_ctx.settings->sl(keys::ed3k::Nodes);
        nodes.removeIf([&c](const QString &n) { return parseNodeLink(n).id == c.id; });   // it moved
        nodes << nodeLink(c);
        m_ctx.settings->setValue(keys::ed3k::Nodes, nodes);
        return;
    }
    if (m_node) m_node->kad()->addSeed(c, true);
    emit serversChanged();
}

void Ed3kPlugin::removeServer(const QString &id)
{
    const QByteArray node = QByteArray::fromHex(id.toLatin1());
    if (m_node) m_node->kad()->removeSeed(node);
    if (m_ctx.settings) {
        QStringList nodes = m_ctx.settings->sl(keys::ed3k::Nodes);
        if (nodes.removeIf([&node](const QString &n) { return parseNodeLink(n).id == node; }) > 0)
            m_ctx.settings->setValue(keys::ed3k::Nodes, nodes);
    }
    emit serversChanged();
}

// A node list the user opened (a .ed3knod file): kept, so a start that knows nobody can use it again.
int Ed3kPlugin::importServers(const QByteArray &data)
{
    QList<Contact> l;
    if (!Kad::readNodeList(data, m_network, &l)) return -1;
    QDir().mkpath(m_ctx.dataDir);
    QSaveFile f(QDir(m_ctx.dataDir).filePath(QStringLiteral("nodes.ed3knod")));
    if (f.open(QIODevice::WriteOnly)) {
        f.write(data);
        f.commit();
    }
    return m_node ? m_node->kad()->importNodeList(data) : int(l.size());
}

// ---------------------------------------------------------------- search
void Ed3kPlugin::search(const SearchQuery &q)
{
    QStringList rest;
    const QString word = searchKeyword(q.text + QLatin1Char(' ') + q.text2, &rest);
    if (!m_started || word.isEmpty()) {
        QTimer::singleShot(0, this, [this, id = q.id] { emit searchDone(id); });
        return;
    }
    Search s;
    s.q = q;
    s.avail = Availability(m_publisherBound);
    m_searches.insert(q.id, s);
    KadRequestMsg op;
    op.kind = int(Kind::Keyword);
    op.target = keywordTarget(word);
    op.search.emplace();
    op.search->all = rest.mid(0, 20);
    op.search->minSize = quint64(qMax<qint64>(0, q.minSize));
    op.search->maxSize = quint64(qMax<qint64>(0, q.maxSize));
    const QStringList exts = queryExtensions(q);
    if (exts.size() <= 40)
        for (const QString &e : exts) op.search->exts << normaliseName(e);
    const quint32 id = q.id;
    m_node->kad()->lookup(op, [this, id, op](const KadAnswerMsg &a, QuicConn *from) { answerPage(id, op, a, from, 0); },
                          [this, id](const Kad::Result &) { finishSearch(id, Node::now() + 20000); });
}

// further pages and levels of the last answers may still be on their way: done when they are, 20 s at most
void Ed3kPlugin::finishSearch(quint32 id, qint64 latest)
{
    const auto s = m_searches.constFind(id);
    if (s == m_searches.constEnd()) return;
    if (s->pages > 0 && Node::now() < latest) {
        QTimer::singleShot(200, this, [this, id, latest] { finishSearch(id, latest); });
        return;
    }
    // [ed3k-avail] what the counting saw: numbers only
    emit logMessage(QStringLiteral("ed3k: search %1 done: %2 valid records, %3 files shown, %4 publishers, %5 records of a "
                                   "publisher counted already, %6 over the bound")
                        .arg(QString::number(id), QString::number(s->records), QString::number(s->hits),
                             QString::number(s->avail.publishers()), QString::number(s->avail.duplicates()),
                             QString::number(s->avail.over())));
    m_lastAvail = s->avail;
    m_lastAvailId = id;
    m_searches.remove(id);
    emit searchDone(id);
}

void Ed3kPlugin::answerPage(quint32 id, const KadRequestMsg &op, const KadAnswerMsg &a, QuicConn *from, int page)
{
    const auto s = m_searches.find(id);
    if (s == m_searches.end()) return;
    addHits(id, op, a, from ? from->peerId() : QByteArray());
    if (s->hits >= s->q.maxResults || s->full || !from) return;   // [search-1] full: no next page, no level below
    // an index node with `spill` holds more under this word one level down (11, keyword-load.md 4): asked
    // there too, up to level 15; Kad has level 0 only
    const Node::Session *ses = m_node->session(from);
    if (page == 0 && a.spill && op.level < 15 && ses && (ses->hello.caps & CapIndex)) {
        QStringList rest;
        const QString word = searchKeyword(s->q.text + QLatin1Char(' ') + s->q.text2, &rest);
        KadRequestMsg down = op;
        down.want = 0;
        down.level = op.level + 1;
        down.target = keywordTarget(word, int(down.level));
        down.search->offset = 0;
        ++s->pages;
        const QPointer<QuicConn> c(from);
        m_node->request(from, Msg::KadRequest, down.encode(), 5000, [this, id, down, c](int type, const QByteArray &b) {
            const auto s = m_searches.find(id);
            if (s != m_searches.end()) --s->pages;
            KadAnswerMsg x;
            if (type == int(Msg::KadAnswer) && x.parse(b) && x.responsible) answerPage(id, down, x, c, 0);
        });
    }
    if (!a.more || a.files.isEmpty() || page >= 4) return;
    KadRequestMsg next = op;
    next.want = 0;
    next.search->offset = op.search->offset + quint32(a.files.size());
    ++s->pages;
    const QPointer<QuicConn> c(from);
    m_node->request(from, Msg::KadRequest, next.encode(), 5000, [this, id, next, c, page](int type, const QByteArray &b) {
        const auto s = m_searches.find(id);
        if (s != m_searches.end()) --s->pages;
        KadAnswerMsg a;
        if (type == int(Msg::KadAnswer) && a.parse(b) && a.responsible) answerPage(id, next, a, c, page + 1);
    });
}

// [ed3k-avail] Every valid record of every answer counts for its file: one source per publisher (the record's key),
// a publisher's record from another node or page once, the record's own counts and the nodes' `sites` as
// Availability says (ed3k_avail.h). The first record that passes the search's filters makes the row; when
// later records raise the file's count the row is sent again, the same link with the new counts, and the search
// merges it into its row (SearchMerger: same hash, same link: the numbers are replaced). Name and media fields
// stay those of the first record.
void Ed3kPlugin::addHits(quint32 id, const KadRequestMsg &op, const KadAnswerMsg &a, const QByteArray &node)
{
    const auto s = m_searches.find(id);
    if (s == m_searches.end()) return;
    QList<SearchHit> hits;
    QSet<QByteArray> raised;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const auto counted = [](SearchSource &src, const Availability::Count &c) {
        src.seeds = c.complete;
        src.peers = c.complete + c.partial;
    };
    for (int i = 0; i < a.files.size() && i < 100; ++i) {
        const SignedMsg &r = a.files[i];
        RecordMsg rec;
        if (r.key >= quint32(a.keys.size()) || !keywordRecordValid(r, op.target, int(op.level), a.keys[r.key], now, false, &rec))
            continue;
        const FileInfo &f = *rec.file;
        // a size of 2^63 or more is valid in a record (third audit) but no file this client can hold: not shown
        if (f.size == 0 || f.size > quint64(std::numeric_limits<qint64>::max())) continue;
        ++s->records;
        const quint32 sites = i < a.sites.size() ? quint32(qMin<quint64>(a.sites[i], 255)) : 0;
        if (s->avail.add(f.root, a.keys[r.key], rec.expires, r.body, f.sources, f.partial, node, sites) == Availability::Took::Over)
            continue;
        const auto shown = s->shown.find(f.root);
        if (shown != s->shown.end()) {
            raised.insert(f.root);
            continue;
        }
        if (s->hits >= s->q.maxResults || s->seen.contains(f.root)) continue;
        SearchHit h;
        h.queryId = id;
        h.fileName = f.name.section(QLatin1Char('/'), -1).section(QLatin1Char('\\'), -1);
        h.size = qint64(f.size);
        h.type = mediaTypeForFileName(h.fileName);
        h.durationSec = f.duration > 0 && f.duration < 10000000 ? int(f.duration) : -1;
        h.bitrateKbps = f.bitrate > 0 && f.bitrate < 10000000 ? int(f.bitrate) : -1;
        // the eD2k hash in the record is only its publisher's claim: it is no part of the identity
        h.hashes.blake3 = f.root;
        h.key = QStringLiteral("blake3:") + QString::fromLatin1(f.root.toHex());
        if (h.fileName.isEmpty() || !hitMatchesFileType(s->q, h)) continue;
        SearchSource src;
        src.net = Net::Ed3k;
        src.uri = hash::formatEd3kLink(h.fileName, h.size, h.hashes);         // the link of 13.2
        src.connection = QStringLiteral("ed3k");
        if (!f.artist.isEmpty()) src.extra.insert(QStringLiteral("artist"), f.artist);
        if (!f.album.isEmpty()) src.extra.insert(QStringLiteral("album"), f.album);
        if (!f.title.isEmpty()) src.extra.insert(QStringLiteral("title"), f.title);
        if (!f.codec.isEmpty()) src.extra.insert(QStringLiteral("codec"), f.codec);
        const Availability::Count c = s->avail.of(f.root);
        counted(src, c);
        h.sources << src;
        s->seen.insert(f.root);
        s->shown.insert(f.root, Shown{h, c});
        ++s->hits;
        hits << h;
    }
    for (const QByteArray &root : std::as_const(raised)) {
        Shown &x = s->shown[root];
        const Availability::Count c = s->avail.of(root);
        if (c == x.count) continue;
        x.count = c;
        counted(x.hit.sources[0], c);
        hits << x.hit;
    }
    if (!hits.isEmpty()) emit searchHits(id, hits);
}

void Ed3kPlugin::cancelSearch(quint32 id) { if (m_searches.remove(id)) emit searchDone(id); }
// [search-1] the search's list is full: no further page or level of an index node is asked (answerPage). The keyword
// lookup itself walks to its end (it has no handle to stop it by); its answers add sources to the rows there are
void Ed3kPlugin::searchFull(quint32 id)
{
    const auto s = m_searches.find(id);
    if (s != m_searches.end()) s->full = true;
}

// ---------------------------------------------------------------- sources
void Ed3kPlugin::findSources(const QString &downloadId, const FileHashes &h, qint64, const QString &name)
{
    if (h.blake3.size() != 32) return;
    const bool fresh = !m_wanted.contains(downloadId);
    Wanted &w = m_wanted[downloadId];
    if (fresh || w.root != h.blake3) {                         // started or resumed, or another root: from the start
        w.gap = lookMinute();
        w.next = 0;
    } else {
        w.next = qMin(w.next, w.last + lookMinute());          // asked again by the engine: now, not twice in a minute
    }
    w.root = h.blake3;
    w.name = name;                                             // [maps-1]
    if (m_hub) m_hub->allowRoot(h.blake3);                    // resumed: its uploaders' offers are wanted again
    if (m_started && w.next <= Node::now()) lookForSources(downloadId);
}

void Ed3kPlugin::stopFindSources(const QString &downloadId) { m_wanted.remove(downloadId); }

SearchSource Ed3kPlugin::sourceOf(const PeerAddr &p)
{
    SearchSource s;
    s.net = Net::Ed3k;
    s.user.net = Net::Ed3k;
    s.user.id = QString::fromLatin1(p.id.toHex());
    s.user.name = s.user.id.left(12);
    s.user.address = p.ep.toString();
    s.uri = peerUri(p);
    s.connection = QStringLiteral("ed3k");
    return s;
}

// [ed3k-avail] The lookups of a download's sources: at its start (and resume) and after 1, 3, 7 and 15 minutes, then
// every 15 minutes; the engine's own asks (Auto Find Sources, Find Sources Now) at once, but never two lookups within a
// minute. A source that starts sharing during a download is found within minutes, not only by the lookup of the 15th:
// in the first quarter hour 5 lookups instead of 2, after it as before. Each lookup asks the file's closest nodes once
// (10.3); eMuleQt looks again at most once a minute too (its m_researchGapMs)
void Ed3kPlugin::lookForSources(const QString &downloadId)
{
    Wanted &w = m_wanted[downloadId];
    if (w.running) return;
    w.running = true;
    w.last = Node::now();
    if (w.gap <= 0) w.gap = lookMinute();
    w.next = w.last + w.gap;
    w.gap = qMin(2 * w.gap, 15 * lookMinute());
    const QByteArray root = w.root;
    KadRequestMsg op;
    op.kind = int(Kind::Source);
    op.target = fileTarget(root);
    op.search.emplace();
    m_node->kad()->lookup(op, [this, downloadId](const KadAnswerMsg &a, QuicConn *) {
        QList<SearchSource> l;
        for (const PeerRec &r : a.sources) {
            const PeerAddr p = PeerAddr::from(r, m_node->named());
            if (!p.usable() || p.id == m_node->id() || l.size() >= 100) continue;
            l << sourceOf(p);
        }
        if (!l.isEmpty() && m_wanted.contains(downloadId)) emit sourcesFound(downloadId, l);
    }, [this, downloadId](const Kad::Result &r) {
        const auto w = m_wanted.find(downloadId);
        if (w == m_wanted.end()) return;
        w->running = false;
        if (!r.anyResponsible) w->next = qMin(w->next, Node::now() + lookMinute());   // nobody could answer: soon again
    });
}

// the last 32 files, at most 262,144 values together (some 25 MiB), a final block kept for the engine counted as
// values of its bytes; the newest is always kept
void Ed3kPlugin::keepValues(const std::shared_ptr<FileValues> &f)
{
    if (f) {
        m_keptValues.removeAll(f);
        m_keptValues.prepend(f);
    }
    qint64 values = 0;
    for (qsizetype i = 0; i < m_keptValues.size(); ++i) {
        values += m_keptValues[i]->cv.size() + m_keptValues[i]->lastBlock.size() / 32;
        if (i > 0 && (i >= 32 || values > 262144)) {
            m_keptValues.resize(i);
            break;
        }
    }
}

// 10.3 "Declining": a whole kind only by the operator's choice; the shipped default stores every kind of version 1
QSet<int> Ed3kPlugin::declinedKinds() const
{
    QSet<int> s;
    if (!m_ctx.settings) return s;
    for (const QString &k : m_ctx.settings->sl(keys::ed3k::DeclineKinds)) {
        bool ok = false;
        const int n = k.trimmed().toInt(&ok);
        if (ok && n >= 1 && n <= 18) s.insert(n);
    }
    return s;
}

RangeSource *Ed3kPlugin::openSource(const QString &downloadId, const FileHashes &h, qint64 size, const SearchSource &src)
{
    if (!m_started || src.net != Net::Ed3k || h.blake3.size() != 32 || size <= 0) return nullptr;
    const PeerAddr p = parsePeerUri(src.uri, m_node->named());
    if (!p.usable() || p.id.size() != 16 || p.id == m_node->id()) return nullptr;
    const QByteArray key = h.blake3 + QByteArray::number(size);
    std::shared_ptr<FileValues> f = m_values.value(key).lock();
    if (!f) {
        f = std::make_shared<FileValues>();
        f->root = h.blake3;
        f->size = size;
        // a resumed download: what of it is verified on disk (the library serves it from there)
        if (LibraryAccess *lib = m_ctx.library)
            f->fromDisk = [lib, h](qint64 offset, qint64 length) {
                QList<QPair<qint64, qint64>> have;
                if (!lib->partialRanges(h, &have)) return QByteArray();
                for (const auto &r : std::as_const(have))
                    if (offset >= r.first && offset + length <= r.second) {
                        const QByteArray d = lib->read(h, offset, length);
                        return d.size() == length ? d : QByteArray();
                    }
                return QByteArray();
            };
        m_values.insert(key, f);
    }
    keepValues(f);
    auto *s = new Ed3kSource(m_node.get(), m_hub.get(), m_ctx.limiter, f, p, src);
    connect(s, &Ed3kSource::fileBytes, this, [this](qint64 n) { m_fileDown += n; });
    connect(s, &Ed3kSource::badBlock, this, &Ed3kPlugin::badBlock);
    // [ed3k-avail] source exchange (12.1): the peers an uploader names become sources of the download that asked
    connect(s, &Ed3kSource::sourcesNamed, this, [this, downloadId](const QList<PeerAddr> &peers) {
        if (!m_wanted.contains(downloadId)) return;
        QList<SearchSource> l;
        for (const PeerAddr &p : peers) l << sourceOf(p);
        emit sourcesFound(downloadId, l);
    });
    connect(s, &Ed3kSource::ed2kHashSeen, this, [this, downloadId](const QByteArray &ed2k) {
        FileHashes more;                                       // a hint: the engine checks it before it trusts it
        more.ed2k = ed2k;
        emit hashesLearned(downloadId, more);
    });
    return s;
}

// One bad block is a disk or memory fault, two in a day a node that should not serve: banned for a day,
// and for 30 days when it starts again within 30 days after that (12.3).
void Ed3kPlugin::badBlock(const QByteArray &node)
{
    constexpr qint64 day = 24 * 3600;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    Offence &o = m_bad[node];
    qint64 ban = 0;
    if (o.bannedUntil && now - o.bannedUntil < 30 * day) ban = 30 * day;
    else if (o.block && now - o.block < day) ban = day;
    o.block = now;
    if (ban) o.bannedUntil = now + ban;
    saveBad();
    if (!ban || !m_node) return;
    if (QuicConn *c = m_node->connectionTo(node))
        if (!(m_node->named() && isPrivate(c->remote()))) m_node->quic()->blockHost(c->remote(), 60 * kMin);
    QTimer::singleShot(500, m_node.get(), [n = m_node.get(), node, ban] { n->ban(node, ban); });   // it is told first
}

void Ed3kPlugin::loadBad()
{
    QFile f(QDir(m_ctx.dataDir).filePath(QStringLiteral("bad-nodes.txt")));
    if (!f.open(QIODevice::ReadOnly)) return;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    while (!f.atEnd()) {
        const QList<QByteArray> w = f.readLine(200).trimmed().split(' ');
        const QByteArray id = QByteArray::fromHex(w.value(0));
        if (w.size() != 3 || id.size() != 16) continue;
        const Offence o{w[1].toLongLong(), w[2].toLongLong()};
        if (now - qMax(o.block, o.bannedUntil) > 30 * 24 * 3600) continue;      // forgotten by now
        m_bad.insert(id, o);
        if (o.bannedUntil > now) m_node->ban(id, o.bannedUntil - now);
    }
}

void Ed3kPlugin::saveBad() const
{
    QSaveFile f(QDir(m_ctx.dataDir).filePath(QStringLiteral("bad-nodes.txt")));
    if (!f.open(QIODevice::WriteOnly)) return;
    for (auto it = m_bad.cbegin(); it != m_bad.cend(); ++it)
        f.write(it.key().toHex() + ' ' + QByteArray::number(it->block) + ' ' + QByteArray::number(it->bannedUntil) + '\n');
    f.commit();
}

// ---------------------------------------------------------------- sharing
void Ed3kPlugin::setSharedFiles(const QList<SharedFile> &files)
{
    m_files = files;
    if (m_started) m_share->setFiles(files);                   // hashed only while the network is on
}

// [pubview] ed3k: the BLAKE3 tree read or waiting, then the file's source record ([small-611] also one the last run
// stored that is still held and names our address now: publish.dat)
PublishInfo Ed3kPlugin::publishInfo(const SharedFile &f) const
{
    if (!m_started || !m_share || !m_publish || !m_node)
        return PublishInfo::make(Net::Ed3k, PublishState::Off, PublishReason::NotConnected);
    const QByteArray root = m_share->rootOf(f);
    if (root.isEmpty())
        return PublishInfo::make(Net::Ed3k, m_share->waitsForTree(f) ? PublishState::Waiting : PublishState::NotKnown,
                                 m_share->waitsForTree(f) ? PublishReason::Ed3kTreeNotDone : PublishReason::None);
    const Publisher::SourceRecord r = m_publish->sourceRecord(root);
    if (!r.known) return PublishInfo::make(Net::Ed3k, PublishState::NotKnown);
    const qint64 wall = Publisher::unixNow();
    const auto at = [](qint64 sec) { return QDateTime::fromSecsSinceEpoch(sec); };
    const auto dueAt = [&]() { return at(wall + qMax<qint64>(0, r.due - Node::now()) / 1000); };
    if (r.stored) {
        PublishInfo i = PublishInfo::make(Net::Ed3k, PublishState::Confirmed);
        i.since = at(r.storedAt);
        i.expires = at(r.storedAt + Publisher::kSourceLifeSec);
        return i;
    }
    if (!m_node->sourceReachable())   // only keyword records go out: found by name, no source to connect to
        return PublishInfo::make(Net::Ed3k, PublishState::NotPossible, PublishReason::Ed3kNotReachable);
    // [ed3k-614b] issue 63: "spread over 4 hours" only until its deadline in the spread; past it the file waits for a
    // free lookup like any other (before, a file whose first store had not begun still said so after 10 hours)
    PublishInfo i = PublishInfo::make(Net::Ed3k, PublishState::Waiting,
                                      r.spread && r.due > Node::now() ? PublishReason::Ed3kFirstStores
                                      : r.failed ? PublishReason::Ed3kStoreFailed   // [net-612] not "its turn": it failed
                                                 : PublishReason::Ed3kStoreQueue);
    i.due = dueAt();
    return i;
}

void Ed3kPlugin::cancelUpload(const QString &id) { if (m_uploads) m_uploads->cancel(id); }

// ---------------------------------------------------------------- diagnostics
PluginDiagnostics Ed3kPlugin::diagnostics() const
{
    PluginDiagnostics d;
    d.valid = true;
    if (!m_started) return d;
    PortBinding b;
    b.proto = QStringLiteral("UDP");
    b.port = m_port;
    b.ok = true;
    b.purpose = MX_TR("ed3k (QUIC)");
    d.bindings << b;
    const Node::Nat n = m_node->nat();
    if (n == Node::NatOpen) {
        d.udpIn = Reach::Yes;
        d.udpEvidence = MX_TT("ed3k nodes reached this port without being asked to");
    } else {
        d.udpEvidence = n == Node::NatUnknown ? MX_TT("not enough ed3k nodes have reported yet")
                                              : MX_TT("not confirmed from outside yet; for now through %1").arg(typedNoun(m_node->relays().size(), MX_TR("relay")));
    }
    const Endpoint own = m_node->adopted();
    if (own.isValid()) {
        d.externalAddress = own.address().toString();
        d.externalSeenBy = MX_TT("ed3k nodes");
        d.externalUdpPort = own.port;
    }
    d.dhtNodes = m_node->kad()->contacts();
    d.incomingConnections = m_node->incomingCount();
    // [ed3k-12] why the row says "Looking for nodes...": the Connection Test tells, nothing else does (no notice)
    const int known = m_node->kad()->contacts() + int(m_node->kad()->indexNodes().size());
    if (known > 0)
        d.items << DiagItem{QStringLiteral("ed3k.nodes"), MX_TT("Nodes"), DiagLevel::Ok, typedNoun(known, MX_TR("node")),
                            MX_TT("in touch with the ed3k network"), ShownText()};
    else
        d.items << DiagItem{QStringLiteral("ed3k.nodes"), MX_TT("Nodes"), DiagLevel::Limited, MX_TT("None yet"),
                            MX_TT("%1 tried").arg(typedNoun(m_node->kad()->seedDials(), MX_TR("node"))),
                            MX_TT("ed3k starts from a list of nodes built into OctoMX, from eD2k users who also run ed3k and from "
                                  "the node links in Settings > ed3k. None of them has answered yet: the list may be out of date, "
                                  "or this network may block UDP. ed3k keeps trying; the other networks are not affected.")};
    d.items << DiagItem{QStringLiteral("ed3k.version"), MX_TT("Specification"), DiagLevel::Ok,
                        MX_TT("draft %1, wire version %2").user(QLatin1String(version::draft)).num(version::wire),
                        TypedText::outside(QLatin1String(version::specCommit)),
                        MX_TT("ed3k is a preview: a later draft may need a newer OctoMX.")};
    return d;
}

void Ed3kPlugin::recheckConnectivity() { if (m_node) m_node->recheckReachability(); }

void Ed3kPlugin::portMappingChanged(const PortMapping &m)
{
    if (m_node && m.proto == QLatin1String("UDP") && m.internalPort == m_port)
        m_node->setMappedPort(m.result == PortMapping::Mapped ? quint16(m.externalPort) : 0);
}

void Ed3kPlugin::tick()
{
    if (m_ctx.limiter) {
        // everything but file data: searches and discovery, never slowed down nor charged
        const qint64 down = m_wireDown - m_fileDown, up = m_wireUp - m_fileUp;
        if (down > 0) m_ctx.limiter->accountExempt(RateLimiter::Down, Net::Ed3k, down, 0);
        if (up > 0) m_ctx.limiter->accountExempt(RateLimiter::Up, Net::Ed3k, up, 0);
        m_wireDown = m_wireUp = 0;
        m_fileDown = qMax<qint64>(0, -down);                   // file bytes are counted when they are taken
        m_fileUp = qMax<qint64>(0, -up);
    }
    const auto wanted = m_wanted.keys();
    for (const QString &id : wanted)
        if (!m_wanted[id].running && m_wanted[id].next <= Node::now()) lookForSources(id);
    keepValues(nullptr);                                       // values grow while a download runs
    m_values.removeIf([](const auto &it) { return it.value().expired(); });
    const NetworkStatus s = status();
    if (s.statusText != m_lastText) {
        m_lastText = s.statusText;
        emit statusChanged(s);
    }
}

} // namespace mx::ed3k

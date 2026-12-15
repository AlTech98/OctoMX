// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k_probe: a light look at the public ed3k network. It reads a node list file, connects to a few of
// its nodes, runs one search and prints counts, never an address. It shares nothing.
// With "get" it also fetches the first two blocks (512 KB) of the most widely held result into memory,
// checks them against the file's root and drops them: only for words like "big buck bunny".
//   ed3k_probe <nodes.ed3knod> [search words] [seconds] [get | avail]
// [ed3k-avail] With "avail" it fetches nothing: it pages the search's answers as the plugin does (up to 5 pages a
// node), counts every valid record per file and publisher as the plugin does (Availability), prints the
// distribution of the counts, then looks up the sources of a few files (the most widely held ones and some
// with one publisher) and says per file what the source records were: per responsible node, distinct nodes,
// with a direct IPv4 address, with relays only, IPv6 only, usable for this client, and how many answered a
// handshake (Hello only: no file request, no tree, no block). Never a name or an address.
#include <QtCore/QCoreApplication>
#include <QtCore/QFile>
#include <QtCore/QTextStream>
#include <QtCore/QTimer>
#include <QtNetwork/QUdpSocket>

#include "ed3k_avail.h"
#include "ed3k_plugin_impl.h"
#include "ed3k_words.h"

using namespace mx;
using namespace mx::ed3k;

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    const QStringList a = app.arguments();
    QFile f(a.value(1));
    if (a.size() < 2 || !f.open(QIODevice::ReadOnly)) {
        out << "usage: ed3k_probe <node list file> [search words] [seconds]\n";
        return 2;
    }
    const QString words = a.value(2, QStringLiteral("ubuntu"));
    const int seconds = qBound(5, a.value(3, QStringLiteral("60")).toInt(), 300);
    Node::Options o;
    o.agent = QStringLiteral("OctoMX probe");
    Node n(Identity::generate(), o);
    auto *s = new QUdpSocket;
    if (!s->bind(QHostAddress::AnyIPv4, 0)) return 3;
    int hellos = 0;
    QMap<QString, int> agents, caps;
    QObject::connect(&n, &Node::sessionReady, &n, [&](QuicConn *c) {
        const HelloMsg h = n.session(c)->hello;
        ++hellos;
        ++agents[h.agent.left(40)];
        ++caps[QStringLiteral("caps 0x%1 nat %2").arg(h.caps, 0, 16).arg(h.nat)];
    });
    n.start(s);
    out << "nodes taken from the list: " << n.kad()->importNodeList(f.readAll()) << Qt::endl;
    const bool get = a.value(4) == QLatin1String("get");
    const bool avail = a.value(4) == QLatin1String("avail");
    // [ed3k-avail] the counting, as the plugin does it
    Availability counts;
    QHash<QByteArray, quint32> firstOwn;                   // the first record's own `sources` (what 6.02 showed)
    QHash<QByteArray, int> zeroZero;
    int pagesAsked = 0, moreSeen = 0, sitesSeen = 0;
    std::function<void(const KadAnswerMsg &, QuicConn *, const KadRequestMsg &, int)> takeAnswer;
    QHash<QByteArray, FileInfo> found;
    std::vector<std::unique_ptr<Ed3kSource>> sources;
    qint64 got = 0;
    int files = 0, valid = 0, responsible = 0;
    // the most widely held file first, the next one when nobody has it now
    std::function<void()> tryNext = [&] {
        FileInfo best;
        for (const FileInfo &x : std::as_const(found))
            if (best.root.isEmpty() || x.sources > best.sources) best = x;
        if (best.root.isEmpty()) return;
        found.remove(best.root);
        out << "fetching 512 KB of \"" << best.name.left(80) << "\", " << best.size << " bytes" << Qt::endl;
        auto values = std::make_shared<FileValues>();
        static SourceHub hub{QString()};                   // nothing kept on disk
        values->root = best.root;
        values->size = qint64(best.size);
        KadRequestMsg op;
        op.kind = int(Kind::Source);
        op.target = fileTarget(best.root);
        op.search.emplace();
        n.kad()->lookup(op, [&, values](const KadAnswerMsg &m, QuicConn *) {
            for (const PeerRec &r : m.sources) {
                const PeerAddr p = PeerAddr::from(r, false);
                bool known = !p.usable() || p.id == n.id() || sources.size() >= 6;
                for (const auto &x : sources) known = known || x->descriptor().user.id == QString::fromLatin1(p.id.toHex());
                if (known) continue;
                SearchSource d;
                d.user.id = QString::fromLatin1(p.id.toHex());
                auto *src = new Ed3kSource(&n, &hub, nullptr, values, p, d);
                sources.emplace_back(src);
                QObject::connect(src, &RangeSource::data, src, [&](qint64, const QByteArray &b) { got += b.size(); });
                QObject::connect(src, &RangeSource::stateChanged, src, [&, src, values] {
                    out << "  a source: " << src->stateText() << (src->clientName().isEmpty() ? QString() : ", " + src->clientName()) << Qt::endl;
                    if (src->state() == RangeSource::Ready && got == 0) src->request(0, qMin<qint64>(2 * kBlock, values->size));
                });
                src->open();
            }
        }, [&](const Kad::Result &) {
            out << "sources found: " << sources.size() << Qt::endl;
            if (sources.empty()) tryNext();
        });
    };
    // [ed3k-avail] the counts, then the source lookups of a few files
    struct Looked { int answers = 0, records = 0, more = 0; QSet<QByteArray> ids, direct, relayOnly, v6Only, none, usable, reached, tried; };
    QMap<QByteArray, Looked> looked;
    QList<QByteArray> pick;                                // the files whose sources are looked up
    QMap<QByteArray, QList<int>> perNode;                  // source records of each responsible answer
    std::function<void()> report = [&] {
        QMap<int, int> now, before;
        int fromOne = 0;
        for (auto it = found.cbegin(); it != found.cend(); ++it) {
            const Availability::Count c = counts.of(it.key());
            ++now[qMin(c.complete + c.partial, 10)];
            ++before[int(qMin<quint32>(firstOwn.value(it.key()), 10))];
            fromOne += c.publishers == 1;
        }
        out << "files " << found.size() << ", publishers " << counts.publishers() << ", records of a publisher counted already "
            << counts.duplicates() << ", over the bound " << counts.over() << ", pages asked after the first " << pagesAsked
            << ", answers with more " << moreSeen << ", records with sites " << sitesSeen << ", files with a 0/0 record "
            << zeroZero.size() << ", files of one publisher " << fromOne << Qt::endl;
        out << "sources per row now (10 = 10 or more):";
        for (auto it = now.cbegin(); it != now.cend(); ++it) out << " " << it.key() << ":" << it.value();
        out << Qt::endl << "sources per row as 6.02 showed them (the first record's own count):";
        for (auto it = before.cbegin(); it != before.cend(); ++it) out << " " << it.key() << ":" << it.value();
        out << Qt::endl;
        // the most widely held 5, and 3 of one publisher
        QList<QByteArray> roots = found.keys();
        std::sort(roots.begin(), roots.end(), [&](const QByteArray &x, const QByteArray &y) {
            const auto cx = counts.of(x), cy = counts.of(y);
            return cx.complete + cx.partial > cy.complete + cy.partial;
        });
        pick = roots.mid(0, 5);
        for (qsizetype i = roots.size() - 1; i >= 0 && pick.size() < 8; --i)
            if (counts.of(roots[i]).publishers == 1 && !pick.contains(roots[i])) pick << roots[i];
        for (const QByteArray &root : std::as_const(pick)) {
            KadRequestMsg sop;
            sop.kind = int(Kind::Source);
            sop.target = fileTarget(root);
            sop.search.emplace();
            looked[root];
            n.kad()->lookup(sop, [&, root](const KadAnswerMsg &m, QuicConn *) {
                Looked &l = looked[root];
                ++l.answers;
                l.more += m.more;
                perNode[root] << int(m.sources.size());
                for (const PeerRec &r : m.sources) {
                    ++l.records;
                    l.ids.insert(r.id);
                    const PeerAddr p = PeerAddr::from(r, false);
                    if (!r.ep4.isEmpty()) l.direct.insert(r.id);
                    else if (!r.relays4.isEmpty()) l.relayOnly.insert(r.id);
                    else if (!r.ep6.isEmpty() || !r.relays6.isEmpty()) l.v6Only.insert(r.id);
                    else l.none.insert(r.id);
                    if (!p.usable() || p.id == n.id() || l.tried.contains(p.id)) continue;
                    l.usable.insert(p.id);
                    l.tried.insert(p.id);
                    n.reach(p, [&, root, id = p.id](QuicConn *c) { if (c) looked[root].reached.insert(id); }, 25000);
                }
            }, [](const Kad::Result &) {});
        }
        QTimer::singleShot(40000, &n, [&] {
            int i = 0;
            for (const QByteArray &root : std::as_const(pick)) {
                const Looked &l = looked[root];
                const auto c = counts.of(root);
                out << "file " << ++i << ": counted " << c.complete << "+" << c.partial << " (" << c.publishers << " publishers)"
                    << "; source lookup: " << l.answers << " responsible answers, " << l.records << " records, " << l.ids.size()
                    << " distinct nodes: " << l.direct.size() << " direct IPv4, " << l.relayOnly.size() << " relays only, "
                    << l.v6Only.size() << " IPv6 only, " << l.none.size() << " neither; usable here " << l.usable.size()
                    << ", answered a handshake " << l.reached.size() << ", answers with more " << l.more << "; records per answer:";
                for (int k : perNode.value(root)) out << " " << k;
                out << Qt::endl;
            }
        });
    };
    QTimer::singleShot(qMin(25, seconds / 2) * 1000, &n, [&] {
        QStringList rest;
        KadRequestMsg op;
        op.kind = int(Kind::Keyword);
        op.target = keywordTarget(searchKeyword(words, &rest));
        op.search.emplace();
        op.search->all = rest;
        takeAnswer = [&](const KadAnswerMsg &m, QuicConn *from, const KadRequestMsg &asked, int page) {
            ++responsible;
            for (int i = 0; i < m.files.size(); ++i) {
                const SignedMsg &r = m.files[i];
                ++files;
                RecordMsg rec;
                if (r.key >= quint32(m.keys.size())
                    || !keywordRecordValid(r, asked.target, 0, m.keys[r.key], QDateTime::currentSecsSinceEpoch(), false, &rec))
                    continue;
                ++valid;
                const FileInfo &fi = *rec.file;
                if (!found.contains(fi.root)) firstOwn.insert(fi.root, fi.sources);
                found.insert(fi.root, fi);
                if (fi.sources == 0 && fi.partial == 0) ++zeroZero[fi.root];
                const quint32 sites = i < m.sites.size() ? quint32(qMin<quint64>(m.sites[i], 255)) : 0;
                sitesSeen += sites > 0;
                counts.add(fi.root, m.keys[r.key], rec.expires, r.body, fi.sources, fi.partial, from ? from->peerId() : QByteArray(), sites);
            }
            moreSeen += m.more;
            if (!avail || !from || !m.more || m.files.isEmpty() || page >= 4) return;
            KadRequestMsg next = asked;
            next.want = 0;
            next.search->offset = asked.search->offset + quint32(m.files.size());
            ++pagesAsked;
            const QPointer<QuicConn> c(from);
            n.request(from, Msg::KadRequest, next.encode(), 5000, [&, next, c, page](int type, const QByteArray &b) {
                KadAnswerMsg x;
                if (type == int(Msg::KadAnswer) && x.parse(b) && x.responsible) takeAnswer(x, c, next, page + 1);
            });
        };
        n.kad()->lookup(op, [&, op](const KadAnswerMsg &m, QuicConn *from) { takeAnswer(m, from, op, 0); },
                        [&, words](const Kad::Result &r) {
            out << "search \"" << words << "\": closest nodes " << r.closest.size() << ", responsible answers " << responsible
                << ", records " << files << ", valid " << valid << ", files " << found.size() << Qt::endl;
            if (get) tryNext();
            if (avail) QTimer::singleShot(8000, &n, [&] { report(); });      // the last pages
        });
    });
    QTimer::singleShot(seconds * 1000, &app, &QCoreApplication::quit);
    app.exec();
    if (get) out << "verified bytes fetched: " << got << Qt::endl;
    sources.clear();
    out << "nodes that said hello: " << hellos << ", routers in the table: " << n.kad()->contacts() << ", relays: " << n.relays().size()
        << ", own class: " << int(n.nat()) << ", own address known: " << (n.adopted().isValid() ? "yes" : "no") << Qt::endl;
    for (auto it = agents.cbegin(); it != agents.cend(); ++it) out << "  " << it.value() << " x " << it.key() << Qt::endl;
    for (auto it = caps.cbegin(); it != caps.cend(); ++it) out << "  " << it.value() << " x " << it.key() << Qt::endl;
    n.shutdown();
    return 0;
}

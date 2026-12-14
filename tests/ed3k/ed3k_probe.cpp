// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k_probe: a light look at the public ed3k network. It reads a node list file, connects to a few of
// its nodes, runs one search and prints counts, never an address. It shares nothing.
// With "get" it also fetches the first two blocks (512 KB) of the most widely held result into memory,
// checks them against the file's root and drops them: only for words like "big buck bunny".
//   ed3k_probe <nodes.ed3knod> [search words] [seconds] [get]
#include <QtCore/QCoreApplication>
#include <QtCore/QFile>
#include <QtCore/QTextStream>
#include <QtCore/QTimer>
#include <QtNetwork/QUdpSocket>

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
    QTimer::singleShot(qMin(25, seconds / 2) * 1000, &n, [&] {
        QStringList rest;
        KadRequestMsg op;
        op.kind = int(Kind::Keyword);
        op.target = keywordTarget(searchKeyword(words, &rest));
        op.search.emplace();
        op.search->all = rest;
        n.kad()->lookup(op, [&, target = op.target](const KadAnswerMsg &m, QuicConn *) {
            ++responsible;
            for (const SignedMsg &r : m.files) {
                ++files;
                RecordMsg rec;
                if (r.key >= quint32(m.keys.size())
                    || !keywordRecordValid(r, target, 0, m.keys[r.key], QDateTime::currentSecsSinceEpoch(), false, &rec))
                    continue;
                ++valid;
                found.insert(rec.file->root, *rec.file);
            }
        }, [&, words](const Kad::Result &r) {
            out << "search \"" << words << "\": closest nodes " << r.closest.size() << ", responsible answers " << responsible
                << ", records " << files << ", valid " << valid << ", files " << found.size() << Qt::endl;
            if (get) tryNext();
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

// SPDX-License-Identifier: GPL-3.0-or-later
// [ed3k-12] ed3k_nodelist_check <file>: is it a node list the program uses as its shipped list (ed3k bootstrap.md 2:
// signed by the key in the file, of the public network, created at most 1 h ahead, usable entries)? And is that key the
// one the built-in list is signed with (kShippedListKeyHex, ed3k_kad.h; review 2, Low 3)? The same reader
// as the program (Kad::readNodeList). Prints what it found; exit 0 when the program would use it, 1 when not.
// Used by tools/release/refresh-ed3k-nodes.sh before a release.
#include "ed3k_base.h"
#include "ed3k_kad.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QTimeZone>
#include <cstdio>

using namespace mx::ed3k;

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc != 2) {
        std::fprintf(stderr, "usage: ed3k_nodelist_check <nodes.ed3knod>\n");
        return 2;
    }
    QFile f(QString::fromLocal8Bit(argv[1]));
    if (!f.open(QIODevice::ReadOnly)) {
        std::fprintf(stderr, "cannot read %s\n", argv[1]);
        return 2;
    }
    const QByteArray data = f.read(64 * 1024);
    QList<Contact> nodes;
    qint64 created = 0;
    if (!Kad::readNodeList(data, QString(), &nodes, QByteArray(), &created)) {
        std::printf("NOT a node list of the public ed3k network this program can use (size %lld bytes)\n", qlonglong(data.size()));
        return 1;
    }
    if (QList<Contact> again; !Kad::readNodeList(data, QString(), &again, QByteArray::fromHex(kShippedListKeyHex))) {
        std::printf("NOT signed by the key of the built-in list (%s, ed3k_kad.h kShippedListKeyHex)\n", kShippedListKeyHex);
        return 1;
    }
    int usable = 0, global = 0;
    for (const Contact &c : std::as_const(nodes)) {
        usable += acceptable(c.ep, false);
        global += isGlobalUnicast(c.ep);
    }
    std::printf("node list: %lld bytes, created %s UTC (%lld days ago), %lld IPv4 entries, %d usable\n", qlonglong(data.size()),
                qPrintable(QDateTime::fromSecsSinceEpoch(created, QTimeZone::UTC).toString(Qt::ISODate)),
                qlonglong((QDateTime::currentSecsSinceEpoch() - created) / 86400), qlonglong(nodes.size()), usable);
    if (!usable) {
        std::printf("NOT usable: no entry the program would dial\n");
        return 1;
    }
    (void)global;
    return 0;
}

// SPDX-License-Identifier: GPL-3.0-or-later
// [pubview] the words for where a shared file is published (publish_texts.h)
#include "ui/publish_texts.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QLocale>
#include <QtCore/QStringList>

#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/core_text.h"
#include "ui/kit/format.h"

namespace mx::ui {

QString PublishTexts::mark(PublishState s)
{
    switch (s) {
    case PublishState::Confirmed: return QString(QChar(0x2713));   // check mark
    case PublishState::Sent:
    case PublishState::InOurList: return QString(QChar(0x25CF));   // full dot
    case PublishState::Waiting: return QString(QChar(0x25CB));     // open dot
    case PublishState::Off:
    case PublishState::NotPossible: return QString(QChar(0x00D7)); // cross
    case PublishState::NotKnown: break;
    }
    return QStringLiteral("?");
}

QString PublishTexts::partlyMark() { return QString(QChar(0x25D0)); }   // half dot

QColor PublishTexts::markColor(PublishState s)
{
    switch (s) {
    case PublishState::Confirmed: return color(keys::colors::PingGood);
    case PublishState::Sent:
    case PublishState::InOurList: return color(keys::colors::ListText);
    case PublishState::Waiting: return color(keys::colors::PingMedium);
    case PublishState::Off:
    case PublishState::NotPossible: return color(keys::colors::PingBad);
    case PublishState::NotKnown: break;
    }
    return color(ckeys::ListInactive);
}

int PublishTexts::weight(PublishState s)
{
    switch (s) {
    case PublishState::Confirmed: return 3;
    case PublishState::Sent:
    case PublishState::InOurList: return 2;
    case PublishState::Waiting: return 1;
    default: break;
    }
    return 0;
}

bool PublishTexts::networkWide(const PublishInfo &i)
{
    return i.reason == PublishReason::NetworkOff || i.reason == PublishReason::NotConnected
           || i.reason == PublishReason::NetworkBlocked || i.reason == PublishReason::I2pOnly;
}

QString PublishTexts::when(const QDateTime &t)
{
    if (!t.isValid())
        return QString();
    const QDateTime local = t.toLocalTime();
    if (local.date() == QDate::currentDate())
        return QLocale::system().toString(local.time(), QLocale::ShortFormat);
    return fmt::dateTime(t);
}

QString PublishTexts::notConnectedWord()
{
    //: Where Is This Shared? window, State column: the network is switched on but not connected (no server, no
    //: ultrapeer, not logged in). "Off" is the word for a network switched off.
    return tr("Not connected");
}

QString PublishTexts::stateWord(const PublishInfo &i)
{
    if (i.state == PublishState::Off
        && (i.reason == PublishReason::NotConnected || i.reason == PublishReason::GnutNoUltrapeer
            || i.reason == PublishReason::SlskNotLoggedIn))
        return notConnectedWord();
    return stateWord(i.state);
}

QString PublishTexts::stateWord(PublishState s)
{
    switch (s) {
    //: Where Is This Shared? window, State column: other nodes of the network acknowledged the file (Kad, ed3k
    //: stores, a tracker's reply). The only state that may be called "published".
    case PublishState::Confirmed: return tr("Confirmed");
    //: State column: we gave the file to a server that confirms nothing (the eD2k server's list). Not "published".
    case PublishState::Sent: return tr("Sent");
    //: State column: the file is in the list we answer searches from (Gnutella, OctoMX, Soulseek); nobody
    //: confirmed anything.
    case PublishState::InOurList: return tr("In your list");
    //: State column: it will be done (being hashed, its turn in a queue).
    case PublishState::Waiting: return tr("Waiting");
    //: State column: the network, or this kind of sharing, is switched off (in Settings or by the connection
    //: settings). A network that is on but not connected has its own word, "Not connected".
    case PublishState::Off: return tr("Off");
    //: State column: a rule of the network or of the program keeps this file from it (the reason is beside it).
    case PublishState::NotPossible: return tr("Not possible");
    case PublishState::NotKnown: break;
    }
    //: State column: the network cannot tell (no record kept of it).
    return tr("Not known");
}

namespace {

QString noPushProxy()   // [pubview] part 3: InOurList with it (the Gnutella worker)
{
    //: Published tool tip, Gnutella: the port is closed and no push proxy is known; others still reach the user by a
    //: request sent back along the path of a search answer, so the file IS offered (do not say "not offered")
    return PublishTexts::tr("your port is closed and no push proxy is known: others reach you only along the path of a "
                            "search answer");
}

// a torrent's peers, after the announce ("seeding, announced to the DHT; 4 peers connected")
QString withPeers(const QString &s, const PublishInfo &i)
{
    const int peers = i.args.value(0).toInt();
    if (i.args.isEmpty() || peers <= 0)
        return s;
    //: Shared Files, Published tool tip, BitTorrent: the peers connected now to the file's torrent
    const QString connected = PublishTexts::tr("%n peer(s) connected", nullptr, peers);
    //: Shared Files, Published tool tip: a state and the peers of its torrent, for example "seeding, announced to
    //: the DHT; 4 peers connected". %1: the state, %2: "4 peers connected".
    return PublishTexts::tr("%1; %2").arg(s, connected);
}

} // namespace

QString PublishTexts::detail(const PublishInfo &i, bool withSince)
{
    QString s;
    const bool librarySeed = i.reason == PublishReason::BtLibrarySeed;
    const bool keptTorrent = i.reason == PublishReason::BtKeptTorrent;   // [seed-611]
    switch (i.state) {
    case PublishState::Confirmed:
        if (i.net == Net::Kad && i.confirmedBy > 0)
            //: Published tool tip, Kad: so many Kad nodes stored the file as a source (%n: the nodes)
            s = tr("stored on %n node(s)", nullptr, i.confirmedBy);
        else if (i.net == Net::Kad)
            //: Published tool tip, Kad: Kad nodes stored the file as a source in this session (no count kept)
            s = tr("stored as a source by other nodes");
        else if (i.net == Net::Ed3k)
            //: Published tool tip, ed3k: the nodes responsible for the file stored its source record
            s = tr("source stored");
        else if (i.net == Net::BitTorrent && keptTorrent)   // [seed-611]
            s = withPeers(
                //: Published tool tip, BitTorrent: the file goes on being seeded with the torrent it was downloaded
                //: with, after the user removed that torrent's row from Transfers; %1 trackers of %2 answered its
                //: announce
                tr("seeding with the torrent it came from (its row was removed from Transfers), announced to %1 of %2 trackers")
                    .arg(i.confirmedBy).arg(qMax(i.confirmedBy, i.outOf)),
                i);
        else if (i.net == Net::BitTorrent)
            s = withPeers(librarySeed
                              //: Published tool tip, BitTorrent: a shared file seeded as its own torrent, which only
                              //: OctoMX users know of; %1 trackers of %2 answered its announce
                              ? tr("seeded as a torrent only OctoMX users know, announced to %1 of %2 trackers")
                                    .arg(i.confirmedBy).arg(qMax(i.confirmedBy, i.outOf))
                              //: Published tool tip, BitTorrent: the user's own torrent seeds; %1 trackers of %2
                              //: answered its announce
                              : tr("seeding, announced to %1 of %2 trackers").arg(i.confirmedBy).arg(qMax(i.confirmedBy, i.outOf)),
                          i);
        else if (i.confirmedBy > 0)
            //: Published tool tip, any other network: so many nodes acknowledged the file
            s = tr("confirmed by %n node(s)", nullptr, i.confirmedBy);
        else
            //: Published tool tip, any other network: other nodes acknowledged the file (no count kept)
            s = tr("confirmed by other nodes");
        if (i.reason == PublishReason::KadViaBuddy)
            //: Published tool tip, Kad: the store names the buddy (our port is closed). %1: "stored on 9 nodes"
            s = tr("%1, through your buddy").arg(s);
        break;
    case PublishState::Sent:
        if (i.net == Net::ED2K)
            s = i.where.isEmpty()
                    //: Published tool tip, eD2k: the file is in the list of files sent to the server (it confirms
                    //: nothing)
                    ? tr("in the list sent to the server")
                    //: Published tool tip, eD2k: %1 is the server's name
                    : tr("in the list sent to %1").arg(i.where);
        else if (i.net == Net::BitTorrent && keptTorrent)   // [seed-611]
            s = withPeers(
                //: Published tool tip, BitTorrent: seeded with the torrent it was downloaded with, whose row the user
                //: removed from Transfers; announced to the DHT (the replies are not counted)
                tr("seeding with the torrent it came from (its row was removed from Transfers), announced to the DHT"), i);
        else if (i.net == Net::BitTorrent)
            s = withPeers(librarySeed
                              //: Published tool tip, BitTorrent: a shared file seeded as its own torrent, announced
                              //: to the DHT; the program does not count the DHT's replies
                              ? tr("seeded as a torrent only OctoMX users know, announced to the DHT")
                              //: Published tool tip, BitTorrent: the user's torrent seeds and is announced to the DHT
                              //: (the replies are not counted)
                              : tr("seeding, announced to the DHT"),
                          i);
        else
            //: Published tool tip, any other network: we sent it, nobody confirmed it
            s = tr("sent, not confirmed by anyone");
        break;
    case PublishState::InOurList:
        if (i.net == Net::BitTorrent && keptTorrent)   // [seed-611]
            s = withPeers(
                //: Published tool tip, BitTorrent: seeded with the torrent it was downloaded with, whose row the user
                //: removed from Transfers; no announce answered yet that the program counts
                tr("seeding with the torrent it came from (its row was removed from Transfers), no announce answered yet"), i);
        else if (i.net == Net::BitTorrent)
            s = withPeers(librarySeed
                              //: Published tool tip, BitTorrent: seeded as its own torrent, no announce answered
                              //: yet that the program counts
                              ? tr("seeded as a torrent only OctoMX users know, no announce answered yet")
                              //: Published tool tip, BitTorrent: the user's torrent seeds, no announce answered yet
                              : tr("seeding, no announce answered yet"),
                          i);
        else if (i.net == Net::Gnutella && i.reason == PublishReason::GnutNoPushProxy)
            //: Published tool tip, Gnutella: the file is in the list searches are answered from, and something
            //: limits who can download it. %1: "your port is closed and no push proxy is known: ..." (its own text)
            s = tr("in your share list; %1").arg(noPushProxy());
        else if (i.net == Net::Gnutella && i.outOf > 0)
            //: Published tool tip, Gnutella: the table of our files' words (QRP) went to %1 of the %2 ultrapeers
            //: we are connected to
            s = tr("in the search table sent to %1 of %2 ultrapeers").arg(QString::number(qMax(0, i.confirmedBy)), QString::number(i.outOf));
        else if (i.net == Net::Overlay)
            //: Published tool tip, OctoMX network: the file is in the list searches are answered from
            s = tr("in your list: answers searches");
        else if (!i.where.isEmpty())
            //: Published tool tip, Soulseek: in our share list under this virtual path (%1, the folder and file)
            s = tr("in your share list as %1").arg(i.where);
        else
            //: Published tool tip, Gnutella, Soulseek and others: in the list searches and browsing are answered
            //: from; nobody confirmed anything
            s = tr("in your share list");
        break;
    case PublishState::Waiting:
    case PublishState::Off:
    case PublishState::NotPossible:
        switch (i.reason) {
        //: Published tool tip: the network is switched off in Settings
        case PublishReason::NetworkOff: s = tr("off in Settings"); break;
        //: Published tool tip: the network is on and not connected
        case PublishReason::NotConnected: s = tr("not connected"); break;
        //: Published tool tip: the connection rules (proxy, adapter, "Only over I2P") keep the network from running
        case PublishReason::NetworkBlocked: s = tr("kept from running by the connection settings"); break;
        //: Published tool tip: the library has not read the file for its hashes yet
        case PublishReason::NotHashed: s = tr("waiting for its hashes"); break;
        //: Published tool tip: eD2k and Kad need the file's ed2k hash, it has none
        case PublishReason::NoEd2kHash: s = tr("not offered: it has no ed2k hash"); break;
        //: Published tool tip: an empty file (0 bytes) or one without a name is not offered
        case PublishReason::EmptyFile: s = tr("not offered: the file is empty"); break;
        //: Published tool tip: "Only over I2P" is chosen for this network, which then shares nothing
        case PublishReason::I2pOnly: s = tr("shares nothing while \"Only over I2P\" is chosen"); break;
        //: Published tool tip: a download still writes the file
        case PublishReason::Downloading: s = tr("not offered: a download still writes it"); break;
        //: Published tool tip: the shared folder of the file is not available (a disk not connected)
        case PublishReason::FolderNotAvailable: s = tr("not offered: the folder is not available"); break;
        case PublishReason::FolderNetOff:   // [net-611]
            //: Published tool tip: the network is switched off for this folder (or the folder %1 above it) in Shared
            //: Files; %1 is a folder path
            if (const QString other = i.args.value(1).toString(); !other.isEmpty())
                //: Published tool tip: this copy's folder is switched off for the network, another copy of the same
                //: file lies in a folder that is on and is offered (%1: the folder that was switched off, %2: the
                //: other copy's path)
                s = tr("not offered from here (switched off for the folder %1); the same file is offered from %2")
                        .arg(QDir::toNativeSeparators(i.args.value(0).toString()), QDir::toNativeSeparators(other));
            else
                s = tr("not offered: switched off for the folder %1").arg(QDir::toNativeSeparators(i.args.value(0).toString()));
            break;
        case PublishReason::Ed2kOfferQueue:
            s = i.where.isEmpty()
                    //: Published tool tip, eD2k: the list goes to the server in parts, one a minute
                    ? tr("waiting for its turn in the list sent to the server")
                    //: Published tool tip, eD2k: %1 is the server's name; the list goes in parts, one a minute
                    : tr("waiting for its turn in the list sent to %1").arg(i.where);
            break;
        case PublishReason::Ed2kTooLarge:
            //: Published tool tip, eD2k: %1 is the largest size eD2k takes ("256 GB")
            s = tr("not offered: larger than eD2k allows (%1)").arg(fmt::size(i.args.value(0).toLongLong()));
            break;
        case PublishReason::Ed2kNoLargeFiles:
            //: Published tool tip, eD2k: %1 is the server's name; it takes no files over 4 GB
            s = tr("not offered: over 4 GB, and %1 takes no files that large").arg(i.args.value(0).toString());
            break;
        case PublishReason::Ed2kOverServerLimit:
            //: Published tool tip, eD2k: the server keeps at most %n files of one user
            s = tr("not offered: beyond the server's limit of %n file(s)", nullptr, i.args.value(0).toInt());
            break;
        //: Published tool tip, Kad: "Publish shared files" is off in the Kad settings
        case PublishReason::KadPublishingOff: s = tr("not published: publishing is off in Settings"); break;
        //: Published tool tip, Kad: the lookup of the node's own ID comes before the first store
        case PublishReason::KadSelfLookup: s = tr("waiting for the lookup of your own Kad ID"); break;
        //: Published tool tip, Kad: the port is closed and no buddy (a node that relays for us) was found yet
        case PublishReason::KadFirewalledNoBuddy: s = tr("not published: your port is closed and no buddy was found yet"); break;
        //: Published tool tip, Kad: the buddy went away; the stores are made again with the next one
        case PublishReason::KadBuddyLost: s = tr("waiting: the buddy was lost, stored again with the next one"); break;
        //: Published tool tip, Kad: the stores are paced; this file's turn comes
        case PublishReason::KadPublishQueue: s = tr("waiting for its turn to be stored"); break;
        //: Published tool tip, BitTorrent: the user paused the seeding of this finished torrent
        case PublishReason::BtSeedingPaused: s = tr("not seeding: its seeding is paused"); break;
        //: Published tool tip, BitTorrent: shared files are not offered as torrents (a setting)
        case PublishReason::BtLibrarySeedingOff: s = tr("not offered: shared files are not seeded as torrents (Settings)"); break;
        //: Published tool tip, BitTorrent: the file is being read to make its torrent
        case PublishReason::BtHashingForTorrent: s = tr("being read for its torrent"); break;
        //: Published tool tip, BitTorrent: a download's torrent has the same file and offers it
        case PublishReason::BtDuplicateOfDownload: s = tr("offered by the torrent of your download of the same file"); break;
        //: Published tool tip, BitTorrent: its torrent is missing from the BitTorrent session
        case PublishReason::BtNotInSession: s = tr("not seeding: its torrent is not in the BitTorrent session"); break;
        case PublishReason::BtNotSeeding:
            //: Published tool tip, BitTorrent: %1 is why, in the program's words ("the seed limit was reached")
            s = tr("not seeding: %1").arg(coreText(i.args.value(0).toString()));   // the plugin's English words
            break;
        //: Published tool tip, BitTorrent: the torrent is paused
        case PublishReason::BtTorrentPaused: s = tr("not seeding: its torrent is paused"); break;
        //: Published tool tip, BitTorrent: waits for a free place among the torrents that run at a time
        case PublishReason::BtQueued: s = tr("queued for seeding"); break;
        //: Published tool tip, BitTorrent: no tracker answered and the DHT knows no nodes yet
        case PublishReason::BtNoDhtNodes: s = tr("waiting: no tracker answered and the DHT has no nodes yet"); break;
        case PublishReason::BtOtherFileUnshared:   // [seed-611]
            //: Published tool tip, BitTorrent: this file is shared, but another file of the same torrent (%1, its
            //: name) left the shared files (unshared, a folder or type rule, or its folder is not there now), and a
            //: torrent is seeded with all of its shared files or not at all
            s = tr("not seeding: its torrent also holds \"%1\", which is no longer shared, and a torrent is seeded with all "
                   "of its shared files or not at all. Share \"%1\" again and this file is seeded too.")
                    .arg(i.args.value(0).toString());
            break;
        case PublishReason::BtOtherFileFolderOff:   // [net-611] G4
            //: Published tool tip, BitTorrent: this file is shared, but another file of the same torrent (%1, its name)
            //: lies in a folder whose BitTorrent is switched off in Shared Files, and a torrent is seeded with all of its
            //: files or not at all
            s = tr("not seeding: its torrent also holds \"%1\", which is in a folder switched off for BitTorrent, and a "
                   "torrent is seeded with all of its files or not at all.")
                    .arg(i.args.value(0).toString());
            break;
        case PublishReason::BtEndedWithRow:   // [seed-611]
            if (i.args.value(1).toBool())
                //: Published tool tip, BitTorrent: the user removed the row of this file's torrent from Transfers; the
                //: torrent did not go on seeding without its row because another file of it (%1, its name) lies in a
                //: folder whose BitTorrent is switched off in Shared Files
                s = tr("not seeding: its torrent ended when its row was removed from Transfers, because it also holds "
                       "\"%1\", which is in a folder switched off for BitTorrent. A torrent goes on without its row only "
                       "while all of its files are shared.")
                        .arg(i.args.value(0).toString());
            else
                //: Published tool tip, BitTorrent: the user removed the row of this file's torrent from Transfers; the
                //: torrent did not go on seeding without its row because another file of it (%1, its name) is not
                //: shared (another folder, a type or name that is not shared)
                s = tr("not seeding: its torrent ended when its row was removed from Transfers, because it also holds "
                       "\"%1\", which is not shared. A torrent goes on without its row only while all of its files are "
                       "shared.")
                        .arg(i.args.value(0).toString());
            break;
        //: Published tool tip, Gnutella: not connected to an ultrapeer (they hold the search tables)
        case PublishReason::GnutNoUltrapeer: s = tr("not connected to an ultrapeer"); break;
        case PublishReason::GnutNoPushProxy: s = noPushProxy(); break;   // its words: noPushProxy()
        //: Published tool tip, Gnutella: the table of the words of the shared files (QRP) with this file has not gone to
        //: an ultrapeer yet, so searches through the ultrapeers do not reach it yet
        case PublishReason::GnutTableNotSent: s = tr("waiting: the search table with this file is not sent to an ultrapeer yet"); break;
        //: Published tool tip, Soulseek: not logged in to the server
        case PublishReason::SlskNotLoggedIn: s = tr("not logged in"); break;
        case PublishReason::SlskSameVirtualPath:
            //: Published tool tip, Soulseek: %1 is the path another shared file already has in the share list
            s = tr("not offered: another file has the same path %1").arg(i.args.value(0).toString());
            break;
        case PublishReason::OverlayOverLimit:
            //: Published tool tip, OctoMX network: it answers searches from at most %n files
            s = tr("not offered: beyond the %n file(s) the OctoMX network answers from", nullptr, i.args.value(0).toInt());
            break;
        //: Published tool tip, ed3k: the file is read once more for its BLAKE3 tree before it is published
        case PublishReason::Ed3kTreeNotDone: s = tr("waiting for its BLAKE3 tree to be read"); break;
        //: Published tool tip, ed3k: the node is not reachable from outside: others find the file by its name only
        case PublishReason::Ed3kNotReachable: s = tr("listed by name only: your node is not reachable"); break;
        //: Published tool tip, ed3k: after a start the first stores are spread over 4 hours
        case PublishReason::Ed3kFirstStores: s = tr("waiting: the first stores after a start are spread over 4 hours"); break;
        //: Published tool tip, ed3k: its source record is stored (again) at the time given after it
        case PublishReason::Ed3kStoreQueue: s = tr("waiting for its turn to be stored"); break;
        //: Published tool tip, ed3k: the last try to store its source record failed (no node took it); it is tried
        //: again at the time given after it
        case PublishReason::Ed3kStoreFailed: s = tr("waiting: the last try to store it failed"); break;
        default:
            if (i.state == PublishState::Waiting)
                //: Published tool tip: it will be done (no reason known)
                s = tr("waiting");
            else if (i.state == PublishState::Off)
                //: Published tool tip: the network is off (no reason known)
                s = tr("off");
            else
                //: Published tool tip: not offered on this network (no reason known)
                s = tr("not offered");
        }
        break;
    case PublishState::NotKnown:
        //: Published tool tip: the network cannot tell whether the file is published (it keeps no record)
        s = tr("not known");
        break;
    }
    if (withSince && i.since.isValid() && (i.state == PublishState::Confirmed || i.state == PublishState::Sent))
        //: Published tool tip: a state and when it began, %1 "stored on 9 nodes", %2 the time ("14:02")
        s = tr("%1 at %2").arg(s, when(i.since));
    if (i.expires.isValid() && (i.state == PublishState::Confirmed || i.state == PublishState::Sent))
        //: Published tool tip: until when the network keeps it, %1 "stored on 9 nodes at 14:02", %2 "19:02"
        s = tr("%1, until %2").arg(s, when(i.expires));
    if (i.due.isValid() && i.state == PublishState::Waiting)
        //: Published tool tip: when a waiting file's turn comes, %1 "waiting for its turn", %2 "14:02"
        s = tr("%1 (due at %2)").arg(s, when(i.due));
    return s;
}

QString PublishTexts::line(const PublishInfo &i)
{
    //: Published tool tip, one line per network: %1 the network's name ("Kad"), %2 what is known
    return tr("%1: %2").arg(netName(i.net), detail(i));
}

QString PublishTexts::evidence(const PublishEvidence &e)
{
    QStringList parts;
    if (e.requests > 0)
        //: Published tool tip, what other users did: %n requests for the file
        parts << tr("asked for %n time(s)", nullptr, int(qMin<qint64>(e.requests, 1000000000)));
    if (e.lastRequest.isValid())
        //: Published tool tip: %1 is a time span ("12 min")
        parts << tr("last asked for %1 ago").arg(fmt::etaText(int(qMax<qint64>(0, e.lastRequest.secsTo(QDateTime::currentDateTimeUtc())))));
    if (e.uploadsStarted > 0)
        //: Published tool tip: uploads of the file that started
        parts << tr("%n upload(s)", nullptr, int(qMin<qint64>(e.uploadsStarted, 1000000000)));
    if (e.bytesUploaded > 0)
        //: Published tool tip: %1 is an amount ("1.2 GB")
        parts << tr("%1 uploaded").arg(fmt::size(e.bytesUploaded));
    return parts.join(QStringLiteral("; "));
}

QString PublishTexts::fileTip(const QList<PublishInfo> &l)
{
    if (l.isEmpty())
        //: Published tool tip when no network serves files or the program cannot tell
        return tr("Where this file is published is not known.");
    QStringList lines;
    for (const PublishInfo &i : l) {
        lines << line(i);
        if (const QString ev = evidence(i.evidence); !ev.isEmpty())
            //: Published tool tip, below a network's line: %1 the network, %2 what other users did
            lines << tr("    %1: %2").arg(netName(i.net), ev);
    }
    return lines.join(QLatin1Char('\n'));
}

QString PublishTexts::counts(const PublishTotals &t)
{
    QStringList parts;
    for (int s = kPublishStates - 1; s >= 0; --s) {
        const int n = t.byState[s];
        if (n <= 0)
            continue;
        switch (PublishState(s)) {
        //: Shared Files, a folder's tool tip: %n files confirmed by the network's nodes
        case PublishState::Confirmed: parts << tr("%n confirmed", nullptr, n); break;
        //: a folder's tool tip: %n files sent to a server that confirms nothing
        case PublishState::Sent: parts << tr("%n sent", nullptr, n); break;
        //: a folder's tool tip: %n files in the list searches are answered from
        case PublishState::InOurList: parts << tr("%n in your list", nullptr, n); break;
        //: a folder's tool tip: %n files waiting
        case PublishState::Waiting: parts << tr("%n waiting", nullptr, n); break;
        //: a folder's tool tip: %n files not offered because the network is off or not connected
        case PublishState::Off: parts << tr("%n off", nullptr, n); break;
        //: a folder's tool tip: %n files a rule keeps from the network
        case PublishState::NotPossible: parts << tr("%n not possible", nullptr, n); break;
        //: a folder's tool tip: %n files whose state the network cannot tell
        case PublishState::NotKnown: parts << tr("%n not known", nullptr, n); break;
        }
    }
    //: a folder's tool tip: %1 the counts ("3 confirmed, 37 waiting"), %n all files of the folder
    return tr("%1 (of %n file(s))", nullptr, t.files).arg(parts.join(QStringLiteral(", ")));
}

QString PublishTexts::folderTip(const QList<PublishTotals> &l)
{
    if (l.isEmpty())
        //: Shared Files, a folder's Published tool tip while its files are counted (it takes a moment)
        return tr("Counting the files of this folder...");
    if (l.first().files <= 0)
        //: a folder's Published tool tip: no shared file is in it or below it
        return tr("No shared files in this folder or below it.");
    //: a folder's Published tool tip, the first line; the lines per network follow
    QStringList lines{tr("This folder and its sub folders:")};
    for (const PublishTotals &t : l)
        //: a folder's tool tip, one line per network: %1 the network ("Kad"), %2 the counts
        lines << tr("%1: %2").arg(netName(t.net), counts(t));
    return lines.join(QLatin1Char('\n'));
}

QString PublishTexts::columnTitle()
{
    //: Shared Files, the header of the column that shows per network whether a file is published
    return tr("Published");
}

QString PublishTexts::columnTip()
{
    //: Shared Files, the tool tip of the Published column's header. A network's short name alone means other users
    //: can find the file there; a mark follows it only where something is still to happen or not possible; a grey
    //: name without a mark: the file's hashes are still being made. Keep the marks and the short names (Gnut, MX,
    //: Slsk) as they are.
    return tr("Per network whether other users can find the file there: a name alone, they can; %1 waiting; %2 not there; "
              "? not known; %3 a folder partly; a grey name, hashing (Gnut: Gnutella, MX: OctoMX network, Slsk: "
              "Soulseek). Point at a row for the words.")
        .arg(mark(PublishState::Waiting), mark(PublishState::NotPossible), partlyMark());
}

} // namespace mx::ui

// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX API: [pubview] where a shared file is really published, per network, and why not.
//
// Each network plugin says for one shared file what it knows (NetworkPlugin::publishInfo, plugin.h); the core adds
// what is common to every network (off, not connected, not hashed yet) and gives the list of every network for one
// file, and the totals per network and state for a folder (LibraryService::publishInfo / folderPublishInfo,
// services.h). The rule of the whole view: a state is only as strong as what the network confirmed. NotKnown is
// the answer whenever the plugin cannot tell; never a guess.
//
// The engine makes no texts here: a state, a reason code and its values. The interface makes the words (and
// translates them); a new reason needs its text in src/ui (publish_texts.cpp) and a row in its tests.
#pragma once

#include <QtCore/QDateTime>
#include <QtCore/QList>
#include <QtCore/QString>
#include <QtCore/QVariantList>

#include "mx/types.h"

namespace mx {

// From weakest to strongest; the order is the order of the "Published" column's sort.
enum class PublishState : quint8 {
    NotKnown = 0,   // the plugin cannot tell (no counter, no record): shown as "not known"
    NotPossible,    // a rule of the network or of our state excludes this file (reason says which)
    Off,            // the network is off, or on and not connected (reason: NetworkOff, NotConnected...)
    Waiting,        // it will be done: hashing, its turn in a paced queue, a lookup first (reason, `due`)
    InOurList,      // we hold it and answer when asked (Gnutella, OctoMX, Soulseek): nobody confirmed anything
    Sent,           // given to a server that confirms nothing (the eD2k server's list, Soulseek's counts)
    Confirmed,      // other nodes acknowledged it (Kad / ed3k stores, a BitTorrent announce that got a reply)
};
constexpr int kPublishStates = 7;

// Why a file is Waiting, Off or NotPossible on a network (or, for a state that needs it, its kind: a Kad store via
// a buddy). Values the text needs are in PublishInfo::args, in the order the comment names them. Append new codes
// at the end of their group; the numbers are not saved anywhere, the names are what tests and the local API use
// (publishReasonName, publish_info.cpp).
enum class PublishReason : quint16 {
    None = 0,
    // ---- common (the core fills them before it asks the plugin)
    NetworkOff = 1,         // switched off in Settings
    NotConnected,           // on, not connected (no server, no nodes yet)
    NetworkBlocked,         // on, kept from running by the connection rules (proxy, adapter, I2P only); args: none
    NotHashed,              // the library has not hashed it yet
    NoEd2kHash,             // eD2k, Kad: no ed2k hash
    EmptyFile,              // size 0 or no name
    I2pOnly,                // the network shares nothing while "Only over I2P" is chosen for it
    Downloading,            // a download still writes it (shared once complete)
    FolderNotAvailable,     // Off: its shared folder is not available (a disk not mounted). Reserved: the library's
                            // state for it is still to come, nothing sets this code yet
    FolderNetOff,           // [net-611] Off: the network is switched off for its folder (Shared Files); args: the folder it
                            // was chosen for, then (when there is one) the path of a copy of the same content in a folder
                            // that is on, which is offered instead (user data)
    // ---- eD2k
    Ed2kOfferQueue = 100,   // Waiting: its turn in the paced offer to the server
    Ed2kTooLarge,           // NotPossible: over the eD2k limit; args: the limit in bytes
    Ed2kNoLargeFiles,       // NotPossible: over 4 GB, the server has no large-file support; args: server name
    Ed2kOverServerLimit,    // NotPossible: beyond the server's file limit; args: the limit (files)
    // ---- Kad
    KadPublishingOff = 200, // Off: kad/publish is off
    KadSelfLookup,          // Waiting: the lookup of our own ID comes first
    KadFirewalledNoBuddy,   // NotPossible: firewalled and no buddy found yet
    KadBuddyLost,           // Waiting: the buddy was lost, its stores were dropped
    KadPublishQueue,        // Waiting: its turn (due = when)
    KadViaBuddy,            // Confirmed: the store names our buddy; args: the buddy (user data)
    // ---- BitTorrent
    BtSeedingPaused = 300,  // NotPossible: seeding paused by the user
    BtLibrarySeedingOff,    // Off: seeding of shared files is off
    BtHashingForTorrent,    // Waiting: being hashed for its torrent
    BtDuplicateOfDownload,  // NotPossible: a download's torrent has the same file
    BtNotInSession,         // NotPossible: its torrent is missing from the session
    BtLibrarySeed,          // the state is about a torrent only OctoMX users know (a library seed); args: peers now
    BtOwnTorrent,           // the state is about a torrent the user added (its file is shared); args: peers now
    BtNotSeeding,           // NotPossible: the torrent does not seed; args: why, in the plugin's words (translated)
    BtTorrentPaused,        // NotPossible: the torrent is paused
    BtQueued,               // Waiting: queued for an active slot
    BtNoDhtNodes,           // Waiting: no tracker answered and the DHT has no nodes yet
    BtKeptTorrent,          // [seed-611] the state is about the torrent the file came from, its row removed from Transfers;
                            // args: peers now
    BtOtherFileUnshared,    // [seed-611] NotPossible: another file of its torrent left the shared list, the torrent does
                            // not seed; args: that file's name
    BtOtherFileFolderOff,   // [net-611] G4 NotPossible: another file of its torrent lies in a folder switched off for
                            // BitTorrent, the torrent does not seed; args: that file's name
    BtEndedWithRow,         // [seed-611] NotPossible: its torrent ended when its row was removed from Transfers, as another
                            // file of it was not shared; args: that file's name, true when that file lies in a folder
                            // switched off for BitTorrent
    // ---- Gnutella
    GnutNoUltrapeer = 400,  // Off: not connected to an ultrapeer
    GnutNoPushProxy,        // InOurList with it (Gnutella worker): firewalled, no push proxy; a PUSH along a hit's path
                            // still reaches us
    GnutTableNotSent,       // [share-gnut] Waiting: in our list, the search table that holds it has gone to no ultrapeer yet
    // ---- Soulseek
    SlskNotLoggedIn = 500,  // Off
    SlskSameVirtualPath,    // NotPossible: another file has the same virtual path; args: the path (user data)
    // ---- OctoMX
    OverlayOverLimit = 600, // NotPossible: beyond the most files the OctoMX network answers from; args: the limit
    // ---- ed3k
    Ed3kTreeNotDone = 700,  // Waiting: its BLAKE3 tree is not read yet
    Ed3kNotReachable,       // the source record is withheld: not reachable and no relay (listed by name only)
    Ed3kFirstStores,        // Waiting: the first stores after a start are spread over 4 hours (due = when)
    Ed3kStoreQueue,         // Waiting: its source record is stored (again) at `due`
    Ed3kStoreFailed,        // [net-612] Waiting: the last try to store its source record failed; tried again at `due`
};

// What other users did with this file on this network. -1 / an invalid time: the plugin does not count it (yet).
struct PublishEvidence {
    qint64 requests = -1;         // searches answered / requests received for this file
    qint64 uploadsStarted = -1;
    qint64 bytesUploaded = -1;
    QDateTime lastRequest;
    QDateTime lastUpload;
    bool any() const { return requests > 0 || uploadsStarted > 0 || bytesUploaded > 0; }
};

// One network's answer for one shared file.
struct PublishInfo {
    Net net = Net::Unknown;
    PublishState state = PublishState::NotKnown;
    PublishReason reason = PublishReason::None;
    QVariantList args;            // the reason's values (see PublishReason)
    QDateTime since;              // when the state began (invalid: not known)
    QDateTime due;                // Waiting: when it is due (invalid: not known)
    QDateTime expires;            // Sent / Confirmed: until when the network keeps it (invalid: no such time / not known)
    int confirmedBy = -1;         // how many nodes / trackers / ultrapeers acknowledged or hold it (-1: not counted)
    int outOf = -1;               // of how many it was sent to (-1: not counted): "3 of 3 ultrapeers"
    QString where;                // the server's name, the virtual path: user data, shown as it is (empty: none)
    PublishEvidence evidence;

    static PublishInfo make(Net n, PublishState s, PublishReason r = PublishReason::None)
    {
        PublishInfo i;
        i.net = n;
        i.state = s;
        i.reason = r;
        return i;
    }
};

// One network over the files of a folder (and below it): how many files are in each state.
struct PublishTotals {
    Net net = Net::Unknown;
    int files = 0;
    int byState[kPublishStates] = {};
    int notHashed = 0;            // [pubview] of the Waiting files, those that wait for their hashes (reason notHashed)
    int count(PublishState s) const { return byState[int(s)]; }
};

// Stable names for tests, the local API and the log ("confirmed", "kad.firewalledNoBuddy")
QString publishStateName(PublishState s);
QString publishReasonName(PublishReason r);
bool publishStateFromName(const QString &name, PublishState *out);

} // namespace mx

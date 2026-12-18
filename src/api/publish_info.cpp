// SPDX-License-Identifier: GPL-3.0-or-later
// [pubview] the stable names of the publish states and reasons (mx/publish_info.h)
#include "mx/publish_info.h"

namespace mx {

QString publishStateName(PublishState s)
{
    switch (s) {
    case PublishState::NotKnown: return QStringLiteral("notKnown");
    case PublishState::NotPossible: return QStringLiteral("notPossible");
    case PublishState::Off: return QStringLiteral("off");
    case PublishState::Waiting: return QStringLiteral("waiting");
    case PublishState::InOurList: return QStringLiteral("inOurList");
    case PublishState::Sent: return QStringLiteral("sent");
    case PublishState::Confirmed: return QStringLiteral("confirmed");
    }
    return QStringLiteral("notKnown");
}

bool publishStateFromName(const QString &name, PublishState *out)
{
    for (int i = 0; i < kPublishStates; ++i)
        if (publishStateName(PublishState(i)) == name) {
            if (out)
                *out = PublishState(i);
            return true;
        }
    return false;
}

QString publishReasonName(PublishReason r)
{
    switch (r) {
    case PublishReason::None: return QString();
    case PublishReason::NetworkOff: return QStringLiteral("networkOff");
    case PublishReason::NotConnected: return QStringLiteral("notConnected");
    case PublishReason::NetworkBlocked: return QStringLiteral("networkBlocked");
    case PublishReason::NotHashed: return QStringLiteral("notHashed");
    case PublishReason::NoEd2kHash: return QStringLiteral("noEd2kHash");
    case PublishReason::EmptyFile: return QStringLiteral("emptyFile");
    case PublishReason::I2pOnly: return QStringLiteral("i2pOnly");
    case PublishReason::Downloading: return QStringLiteral("downloading");
    case PublishReason::FolderNotAvailable: return QStringLiteral("folderNotAvailable");
    case PublishReason::FolderNetOff: return QStringLiteral("folderNetworkOff");
    case PublishReason::Ed2kOfferQueue: return QStringLiteral("ed2k.offerQueue");
    case PublishReason::Ed2kTooLarge: return QStringLiteral("ed2k.tooLarge");
    case PublishReason::Ed2kNoLargeFiles: return QStringLiteral("ed2k.noLargeFiles");
    case PublishReason::Ed2kOverServerLimit: return QStringLiteral("ed2k.overServerLimit");
    case PublishReason::KadPublishingOff: return QStringLiteral("kad.publishingOff");
    case PublishReason::KadSelfLookup: return QStringLiteral("kad.selfLookup");
    case PublishReason::KadFirewalledNoBuddy: return QStringLiteral("kad.firewalledNoBuddy");
    case PublishReason::KadBuddyLost: return QStringLiteral("kad.buddyLost");
    case PublishReason::KadPublishQueue: return QStringLiteral("kad.publishQueue");
    case PublishReason::KadViaBuddy: return QStringLiteral("kad.viaBuddy");
    case PublishReason::BtSeedingPaused: return QStringLiteral("bt.seedingPaused");
    case PublishReason::BtLibrarySeedingOff: return QStringLiteral("bt.librarySeedingOff");
    case PublishReason::BtHashingForTorrent: return QStringLiteral("bt.hashingForTorrent");
    case PublishReason::BtDuplicateOfDownload: return QStringLiteral("bt.duplicateOfDownload");
    case PublishReason::BtNotInSession: return QStringLiteral("bt.notInSession");
    case PublishReason::BtLibrarySeed: return QStringLiteral("bt.librarySeed");
    case PublishReason::BtOwnTorrent: return QStringLiteral("bt.ownTorrent");
    case PublishReason::BtNotSeeding: return QStringLiteral("bt.notSeeding");
    case PublishReason::BtTorrentPaused: return QStringLiteral("bt.torrentPaused");
    case PublishReason::BtQueued: return QStringLiteral("bt.queued");
    case PublishReason::BtNoDhtNodes: return QStringLiteral("bt.noDhtNodes");
    case PublishReason::BtKeptTorrent: return QStringLiteral("bt.keptTorrent");               // [seed-611]
    case PublishReason::BtOtherFileUnshared: return QStringLiteral("bt.otherFileUnshared");   // [seed-611]
    case PublishReason::BtOtherFileFolderOff: return QStringLiteral("bt.otherFileFolderOff");   // [net-611] G4
    case PublishReason::BtEndedWithRow: return QStringLiteral("bt.endedWithRow");             // [seed-611] step 2
    case PublishReason::GnutNoUltrapeer: return QStringLiteral("gnutella.noUltrapeer");
    case PublishReason::GnutNoPushProxy: return QStringLiteral("gnutella.noPushProxy");
    case PublishReason::GnutTableNotSent: return QStringLiteral("gnutella.tableNotSent");
    case PublishReason::SlskNotLoggedIn: return QStringLiteral("soulseek.notLoggedIn");
    case PublishReason::SlskSameVirtualPath: return QStringLiteral("soulseek.sameVirtualPath");
    case PublishReason::OverlayOverLimit: return QStringLiteral("overlay.overLimit");
    case PublishReason::Ed3kTreeNotDone: return QStringLiteral("ed3k.treeNotDone");
    case PublishReason::Ed3kNotReachable: return QStringLiteral("ed3k.notReachable");
    case PublishReason::Ed3kFirstStores: return QStringLiteral("ed3k.firstStores");
    case PublishReason::Ed3kStoreQueue: return QStringLiteral("ed3k.storeQueue");
    case PublishReason::Ed3kStoreFailed: return QStringLiteral("ed3k.storeFailed");   // [net-612]
    }
    return QStringLiteral("reason%1").arg(int(r));
}

} // namespace mx

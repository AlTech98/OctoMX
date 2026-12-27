// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of the OctoMX network (docs/designs/network-maps/octomx.md): what `kind`, `state`, `extra`, the figures
// and the counters mean. Shared by the plugin (src/net/overlay/overlay_map.cpp), the demo core and the view.
//
// A linked user is a node with the id of the link (ServerEntry::id); a user known through others has the id "user:<user id>";
// a room "room:<room id>". MapNode::place is the start of the user id in every case, so a dot keeps its angle when a link
// comes or goes (the picture puts one with a `via` beside that user). `since` is the link's age, `heard` the last byte of the link, or the last sign of life through others.
//
// `via` is the id of a link of this computer. Of a relayed link: the link of the user who carries it, a fact. Of a user known
// through others: the link their presence came through (kViaHeard). That is only the last step of its way: how many users
// are in between, and who is linked to whom, is not known. Empty: not known.
#pragma once

#include <QtCore/QString>

namespace mx::octomxmap {

enum Kind {
    User = 0,          // state Linked or Known
    Connecting = 1,    // a link whose signed hello has not come: nobody knows yet who it is
    Room = 2,          // a chat room; size = users in it. No row of the list
};
enum State {
    Linked = 0,        // a link to this computer
    Known = 1,         // online, known through others
    Waiting = 2,       // Kind::Connecting
    Joined = 3,        // Kind::Room
    NotJoined = 4,
};

// MapNode::extra. What the user says about themself: files (MapNode::size), program, line, online
inline constexpr const char *kUser = "user";           // user id (64 hex), for the entries of a user's menu
inline constexpr const char *kProgram = "program";
inline constexpr const char *kLine = "line";           // connection type
inline constexpr const char *kOnline = "online";       // online since, ms since 1970; missing = not told
inline constexpr const char *kHotlist = "hotlist";     // true, else missing
inline constexpr const char *kIgnored = "ignored";     // true, else missing
inline constexpr const char *kViaHeard = "viaheard";   // state Known with a `via`: when it last brought a sign of life, ms
inline constexpr const char *kTopic = "topic";         // of a room

// NetworkMap::figures; none of them while the network does not run
inline constexpr const char *kYou = "you";             // the own name here (hidden over I2P: that identity's)
inline constexpr const char *kFiles = "files";         // files this computer offers here
inline constexpr const char *kHidden = "hidden";       // true: runs only over I2P

// Signed messages of the pub-sub topics (PROTOCOL.md section 3). Received: each message once, although several
// neighbours bring it; this includes rooms this computer only passes on. Sent: own ones, not what is passed on.
enum Messages { Presence = 0, RoomList, Rooms, Searches, Relayed, HashLinks, MessageKinds };

// MapCounter::name. The hidden identity counts under names of its own: its map shows nothing of the open one's hour
inline QString counterName(int messages, bool sent, bool hidden)
{
    static const char *const names[MessageKinds] = {"presence", "roomlist", "rooms", "searches", "relayed", "hashlinks"};
    if (messages < 0 || messages >= MessageKinds)
        return QString();
    return QLatin1String(hidden ? "hidden_" : "") + QLatin1String(names[messages]) + QLatin1String(sent ? "_out" : "_in");
}
// the hidden identity neither searches nor tells of files
inline bool speaksOf(int messages, bool hidden) { return !hidden || (messages != Searches && messages != HashLinks); }

} // namespace mx::octomxmap

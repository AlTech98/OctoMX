// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] What the map of Soulseek is made of (docs/designs/network-maps/soulseek.md): what `kind` and `state` of
// mx/network_map.h mean here, and the key names. Shared by the plugin, the demo core and the view.
//
// Nodes: the server (its id is ServerEntry::id), the connections to users, and the top of our branch of the search tree
// when it is not our parent (only its name is known).
// Runs: the user's last searches. `started`: when the server got it. A step is one user who answered: `node` is the name
// (no node of the map: most connections of an answer end soon), `answered` the time, `results` the files that fit.
//   MapRun::answered      users whose answer was read
//   MapRun::results       files that fit
//   MapRun::stepsLeftOut  answers that are not among the steps: the list of results was full, or more than kMapMaxSteps
// Speed and queue are what the other program says, not a measurement.
#pragma once

#include <QtCore/QLatin1String>

namespace mx::slskmap {

enum Kind {
    Server = 1,
    Parent,            // the connection that brings the searches of others
    BranchTop,         // known by name only
    Connection
};

// MapNode::state of the server
enum ServerState { NotLoggedIn = 0, LoggedIn = 1 };

// MapNode::state of a connection: what it is for
enum Purpose {
    Opening = 1,       // not connected yet, or it has not said yet who it is
    Searches,          // the parent
    Candidate,         // a possible parent
    FileStarting,      // a file connection before the file
    FileIn,            // brings a file
    FileOut,           // takes a file
    AnsweredYou,       // the last thing it brought was an answer to a search of the user
    YourAnswer,        // made for an answer of ours to a search
    AboutFiles,        // messages with a user files are exchanged with
    Messages
};

// MapStep::state: the queue of the user who answered
enum Queue { FreeSlot = 1, ShortQueue, LongQueue };
inline constexpr int kLongQueue = 20;                 // this many waiting are a long queue

// where the searches of others come from now
enum Source {
    NotAsked = 0,      // nothing is shared (or not logged in): they are of no use here
    Nobody,            // asked for, none came yet
    FromParent,
    FromServer         // no parent: the server sends them itself
};

using K = QLatin1StringView;
namespace extra {                                     // MapNode::extra; what is not there is false or not known
inline constexpr K ThroughServer{"throughServer"};    // bool: the server passed the wish for this connection on
inline constexpr K Obfuscated{"obfuscated"};          // bool
inline constexpr K Claimed{"claimed"};                // bool: the name is what the other side says, not checked
inline constexpr K File{"file"};                      // QString: FileIn and FileOut
inline constexpr K Level{"level"};                    // int: of the parent, or what a candidate says
}
namespace answer {                                    // MapStep::extra
inline constexpr K Speed{"speed"};                    // qint64, bytes per second; 0 = not told
inline constexpr K Waiting{"waiting"};                // int
}
namespace figure {
inline constexpr K UserName{"userName"};              // ours, while logged in
inline constexpr K SearchSource{"searchSource"};      // enum Source
inline constexpr K Level{"level"};                    // int: our level in the tree; only with a parent
inline constexpr K Folders{"folders"};                // int: what the server was told we share; not there: nothing yet
inline constexpr K Files{"files"};
inline constexpr K Reached{"reached"};                // bool: a user connected to our port since the start
inline constexpr K NothingFits{"nothingFits"};        // QVariantMap: MapRun::id -> users whose answer had no fitting file
}
namespace counter {
inline constexpr K Passed{"passed"};                  // searches of others that came in
inline constexpr K Matched{"matched"};                // of them, those with files of ours in the answer
}

} // namespace mx::slskmap

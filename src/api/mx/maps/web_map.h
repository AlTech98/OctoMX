// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] What the map of the web search indexes means (docs/designs/network-maps/web.md): the states, the reasons and
// the key names of `extra` and `figures`. Shared by the plugin (src/net/web/web_map.cpp), the demo core and the view.
//
// A node is one index; its id is ServerEntry::id, `heard` its last good answer, `answerMs` how long the last answer took
// (the whole answer, no ping; -1 while it fails). A run is one search of the user; it has a step for every index there
// is, also for those that were not asked. In a step:
//   heardOf    the search gave the query to the index (OctoMX pauses between two requests to one index)
//   asked      the request left; 0 = not yet, or not asked at all
//   answered   the first answer with rows was read; an index that found nothing: its end
//   results    its results that fit the search, each counted once
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <QtCore/QVariant>

#include "mx/network_map.h"
#include "mx/typed_text.h"

namespace mx::webmap {

enum Kind { Index = 0 };                       // MapNode::kind; MapRun::kind is 0: a search of the user

enum State {                                   // MapNode::state
    NotChecked = 0,                            // on, no answer yet
    Answers,
    Fails,                                     // its last request failed: it waits, a probe asks it again
    Off,                                       // switched off by the user or by its definition
};

enum StepState {                               // MapStep::state
    Waiting = 0,                               // no end yet
    Found,
    Nothing,                                   // it answered, nothing fits the search
    Failed,
    NotAsked,                                  // extra Reason says why
    Stopped,                                   // the search or the index was stopped before the end
    OutOfTime,                                 // the search ended without it
};

enum NoReason { None = 0, SwitchedOff, WaitsAfterFailure, WrongKind };   // why an index was not asked

// the kind of a failure: the values of mx::web::FailKind (web_map.cpp checks it)
enum Fail { NoFailure = 0, Unreachable, Protected, Refused, SlowDown, Broken };

// The last day: 48 fields of 30 minutes. Fields begin at the full half hours since 1970, so all indexes have the same.
inline constexpr int kFields = 48;
inline constexpr qint64 kFieldMs = 30 * 60 * 1000;
inline qint64 fieldOf(qint64 ms) { return ms / kFieldMs; }

// MapNode::extra
inline constexpr QLatin1StringView Answered{"answered"};     // QByteArray, kFields numbers (0 to 255), the oldest first
inline constexpr QLatin1StringView FailedCount{"failed"};    // the same
inline constexpr QLatin1StringView LastCount{"lastCount"};   // int: rows of its last answer; -1 = none yet
inline constexpr QLatin1StringView NextTry{"nextTry"};       // qint64, ms since 1970: not asked before; a step has it too
inline constexpr QLatin1StringView Failures{"failures"};     // int: failures in a row
inline constexpr QLatin1StringView Why{"why"};               // Reason: the last failure; a step has it too
inline constexpr QLatin1StringView FailureKind{"failKind"};  // int, Fail; a step has it too

// MapStep::extra
inline constexpr QLatin1StringView Name{"name"};             // the index may be gone when the run is looked at
inline constexpr QLatin1StringView Ended{"ended"};           // qint64: when it was done, failed or was stopped
inline constexpr QLatin1StringView NotAskedFor{"reason"};    // int, NoReason
inline constexpr QLatin1StringView OnlyHere{"onlyHere"};     // int: results no other index had
inline constexpr QLatin1StringView NoHash{"noHash"};         // int: of those, how many have no hash to compare
inline constexpr QLatin1StringView More{"more"};             // bool: the index had more than the search took

// NetworkMap::figures
inline constexpr QLatin1StringView DayFrom{"dayFrom"};         // qint64: where the first of the kFields fields begins
inline constexpr QLatin1StringView CountsSince{"countsSince"}; // qint64: nothing was counted before (OctoMX started)

// A text of the program with its values in a QVariant. QVariant compares it by the English: a map in which nothing
// changed has to be equal to the one before.
struct Reason {
    TypedText text;
    friend bool operator==(const Reason &a, const Reason &b) { return a.text.english() == b.text.english(); }
};
inline QVariant reason(const TypedText &t) { return QVariant::fromValue(Reason{t}); }
inline TypedText reasonOf(const QVariantMap &extra) { return extra.value(Why).value<Reason>().text; }

} // namespace mx::webmap

Q_DECLARE_METATYPE(mx::webmap::Reason)

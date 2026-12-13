// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: [lang-1] texts the user sees that a lower layer (core, engine, networks, the API library) builds.
//
// Such a text stays English where it is made: the local API (docs/API.md), mxcli, the log and the problem
// report show it as it is, so reports from every user can be read. The interface translates it where it
// shows it (mx::ui::coreText(), src/ui/kit/core_text.h), from its English wording:
//
//   st.statusText = MX_TR("Connecting... (%1 known)").arg(mx::countNoun(n, MX_TR("host")));
//
// MX_TR is QStringLiteral for the compiler. tools/lang-update.sh collects every MX_TR text of src/api,
// src/core, src/net and src/mock into src/ui/kit/core_texts_gen.h for the translators; %1 ... %9 mark the
// places of the values. A value is translated only when the .arg(...) that fills it visibly holds a text of
// ours: MX_TR(...), countNoun(...), or programText(x) around a variable that holds one; every other value
// (names, paths, addresses, words of another program or user) is shown exactly as it is (the collector
// reads the .arg calls: tools/lang/collect.py). Rules for a text made with MX_TR:
//   - one whole sentence or label with places for the values, never pieced together from parts;
//   - a value that is a number stays a number (no "1 file" / "files" by hand: countNoun(n, MX_TR("file")));
//   - the literal itself, not a variable (the collector reads the source).
// Names of networks, programs and protocols stay as they are in every language.
#pragma once

#include <QtCore/QString>

#define MX_TR(text) QStringLiteral(text)

namespace mx {
// marks a value that is itself one of our MX_TR texts (held in a variable): .arg(programText(state))
inline const QString &programText(const QString &text) { return text; }
// [lang-1] review 3: a value of someone else (a name, a path, an address, a message of a server or a peer, a
// protocol's own word), shown exactly as it is: .arg(outsideText(name)). collect.py fails on a value it cannot
// classify, so every place shown as it is is one somebody decided
inline const QString &outsideText(const QString &value) { return value; }
// a value that is one of our texts or something else (an error from the system or the other side): shown
// translated only when it is exactly one of ours, never in parts: .arg(maybeProgramText(why))
inline const QString &maybeProgramText(const QString &text) { return text; }
} // namespace mx

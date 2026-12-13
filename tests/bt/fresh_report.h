// SPDX-License-Identifier: GPL-3.0-or-later
// [flaky-1] A BitTorrent node's snapshot as it is now, not as it was.
//
// The plugin's worker reports the torrents (their snapshots) and the session (statusChanged) once a second
// each. A busy disk holds it in synced writes for seconds ([safe-1]; strace on a busy machine: up to 2 s per
// sync, several in a row), and a snapshot read meanwhile is seconds old: a test that reads a counter twice
// measured a second without a report, or the bytes of several seconds in one. reported(node) waits for three
// reports of the session from now on: the worker is not held, and it reported the torrents after now as well.
// For any node with a `plugin` (std::unique_ptr<NetworkPlugin>): tests/engine/bt_node.h, tests/bt/bt_test_util.h.
#pragma once

#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include "mx/plugin.h"

namespace freshreport {

template <typename Node> bool reported(Node &n, int ms = 60000)
{
    QSignalSpy beats(n.plugin.get(), &mx::NetworkPlugin::statusChanged);
    return QTest::qWaitFor([&] { return beats.size() >= 3; }, ms);
}

} // namespace freshreport

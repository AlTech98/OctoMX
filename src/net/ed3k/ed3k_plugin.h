// SPDX-License-Identifier: GPL-3.0-or-later
// Public entry point of the ed3k module (mxnet_ed3k): the experimental ed3k network (issue 1). Built
// against a draft specification, see ed3k_version.h.
#pragma once

#include "mx/plugin.h"

namespace mx {
// The ed3k network plugin (net() == Net::Ed3k). testNetwork: the name of a network of its own for tests
// on one computer (empty = the public network).
mx::NetworkPlugin *createEd3kPlugin(QObject *parent = nullptr, const QString &testNetwork = QString());
}

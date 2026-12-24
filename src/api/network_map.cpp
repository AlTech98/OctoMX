// SPDX-License-Identifier: GPL-3.0-or-later
#include "mx/network_map.h"

namespace mx {

QString mapText(const QString &outside)
{
    QString out;
    for (const QChar c : outside) {
        if (out.size() >= kMapTextMax)
            break;
        const QChar::Category k = c.category();
        if (k == QChar::Other_Control || k == QChar::Other_Format || k == QChar::Separator_Line || k == QChar::Separator_Paragraph)
            continue;
        out += c;
    }
    if (!out.isEmpty() && out.back().isHighSurrogate())
        out.chop(1);
    return out.trimmed();
}

bool operator==(const MapNode &a, const MapNode &b)
{
    return a.id == b.id && a.kind == b.kind && a.state == b.state && a.heard == b.heard && a.name == b.name
        && a.address == b.address && a.via == b.via && a.transport == b.transport && a.inbound == b.inbound
        && a.since == b.since && a.answerMs == b.answerMs && a.size == b.size && a.place == b.place && a.extra == b.extra;
}

bool operator==(const MapStep &a, const MapStep &b)
{
    return a.node == b.node && a.from == b.from && a.state == b.state && a.heardOf == b.heardOf && a.asked == b.asked
        && a.answered == b.answered && a.results == b.results && a.place == b.place && a.extra == b.extra;
}

bool operator==(const MapRun &a, const MapRun &b)
{
    return a.id == b.id && a.kind == b.kind && a.subject == b.subject && a.target == b.target && a.started == b.started
        && a.ended == b.ended && a.asked == b.asked && a.answered == b.answered && a.results == b.results
        && a.stepsLeftOut == b.stepsLeftOut && a.steps == b.steps;
}

bool operator==(const NetworkMap &a, const NetworkMap &b)
{
    return a.net == b.net && a.nodesLeftOut == b.nodesLeftOut && a.nodes == b.nodes && a.runs == b.runs && a.figures == b.figures;
}

} // namespace mx

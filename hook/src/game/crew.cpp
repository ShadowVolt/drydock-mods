// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): how the client knows who is at a console.
#include "crew.h"

#include "calls.h"

#include <QHash>
#include <QList>
#include <QSet>

namespace ship {

namespace {
const DaPerson* s_player = nullptr;
}

void setPlayer(const DaPerson* player)
{
    s_player = player;
}

const DaPerson* player()
{
    return s_player;
}

Crew::Crew(const Binding& game)
{
    take(game, m_occupied, names::kVisiblyOccupied);
    take(game, m_people, names::kListSubatoms);
    take(game, m_station, names::kStationSysId);
    take(game, m_isAi, names::kIsAiControlled);
    take(game, m_cast, names::kDynamicCast);
    take(game, m_atomType, names::kAtomType);
    take(game, m_personType, names::kPersonType);
}

uint16_t Crew::stationOf(const DaPerson* person) const
{
    return person && m_station ? uint16_t(m_station(person) >> 32) : uint16_t(0);
}

void Crew::whoIsAt(const DaSc* ship, QVector<OsmStation>* stations) const
{
    for (OsmStation& s : *stations)
        s.who = OSM_NOBODY;
    if (stations->isEmpty() || !m_occupied)
        return;
    QSet<quint16> occupied;
    m_occupied(ship, s_player, &occupied);
    if (occupied.isEmpty())
        return;

    // Players among them. DaAtomList is a QList of pointers (atom/entities/base/daatomlist.h:32).
    QHash<quint16, uint32_t> players;
    if (m_people && m_station && m_isAi && m_cast && m_atomType && m_personType) {
        QList<void*> aboard;
        m_people(ship, &aboard);
        for (const void* atom : qAsConst(aboard)) {
            const void* person = atom ? m_cast(atom, m_atomType, m_personType, -1) : nullptr;
            if (!person)
                continue;
            const bool isThis = person == static_cast<const void*>(s_player);
            if (!isThis && m_isAi(person))
                continue;
            const quint16 part = stationOf(static_cast<const DaPerson*>(person));
            if (part && players.value(part) != OSM_THIS_PLAYER)
                players.insert(part, isThis ? OSM_THIS_PLAYER : OSM_OTHER_PLAYER);
        }
    }
    for (OsmStation& s : *stations)
        if (occupied.contains(quint16(s.part)))
            s.who = players.value(quint16(s.part), OSM_CREW);
}

} // namespace ship

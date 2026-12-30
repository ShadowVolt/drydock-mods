// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): how the client knows who is at a console.
//
// Who sits or stands at each station of a ship. Every client gets the pose and the station of each person near (atom/entities/actors/dacreature.cpp:457-473). The game asks it the same way to draw empty
// consoles: DaAtom::ListVisiblyOccupiedConsoles (atom/entities/base/daatom.cpp:8467), which leaves out people whom nobody may see.
#pragma once

#include "osm.h"

#include <QVector>

#include <cstdint>

class Binding;
class DaPerson; // the game's: a player's character
class DaSc;

namespace ship {

// The player of this client, whom the game draws the picture for: RenderLast's `sceneAtom` (atom/entities/vehicles/dasc.cpp:9610). The plugin sets it before each ship is drawn, and to null after: it is good
// only while the game is in that call. On the drawing thread.
void setPlayer(const DaPerson* player);
const DaPerson* player();

class Crew
{
public:
    explicit Crew(const Binding& game);

    // Fills in `who` for those who are at a station of the ship; the player of this client is OSM_THIS_PLAYER, another player's character OSM_OTHER_PLAYER, all others OSM_CREW. On the drawing thread.
    void whoIsAt(const DaSc* ship, QVector<OsmStation>* stations) const;

    // The part of the station that this person is at, 0 for none (DaCreature::StationSysId).
    uint16_t stationOf(const DaPerson* person) const;

private:
    void (*m_occupied)(const void* ship, const void* player, void* parts) = nullptr;
    void (*m_people)(const void* ship, void* atoms) = nullptr;
    uint64_t (*m_station)(const void* person) = nullptr; // AuSysId: the system in the low half, the part in the two bytes behind it
    bool (*m_isAi)(const void* person) = nullptr;
    void* (*m_cast)(const void* object, const void* from, const void* to, ptrdiff_t hint) = nullptr;
    const void *m_atomType = nullptr, *m_personType = nullptr;
};

} // namespace ship

// SPDX-License-Identifier: MIT
// One line in mods.log when something changes on the way from the game to a drawn NPC, so that an empty ship or city tells why.
#pragma once

#include "osm.h"

#include <QString>
#include <QStringList>

namespace mods {

class Loader;

// What is known of one place.
struct RouteState
{
    uint32_t place = 0;    // the world's atom id or the ship's handle; 0: none
    bool isShip = false;
    QString what;          // the world in words, or the ship's name
    uint32_t rooms = 0, berths = 0; // of a ship
    uint32_t npcs = 0;     // in the mods' last batches
    uint32_t drawn = 0;    // of them in the last picture
};

QString routeLine(const RouteState& s);

// Says when a state is worth a line: it is another one than the last written, and it has stood for three seconds. NPCs who were there or
// in the picture once count as there, so looking away writes nothing.
class RouteChange
{
public:
    static constexpr double kStandsSec = 3.0;
    bool step(const RouteState& s, double now);

private:
    struct Key
    {
        uint32_t place = 0;
        bool isShip = false, hasRooms = false, hasBerths = false, hadNpcs = false, wasDrawn = false;
        bool operator==(const Key& o) const
        {
            return place == o.place && isShip == o.isShip && hasRooms == o.hasRooms && hasBerths == o.hasBerths && hadNpcs == o.hadNpcs && wasDrawn == o.wasDrawn;
        }
    };
    Key m_now, m_written;
    double m_since = 0.0;
};

class RouteLog
{
public:
    // `world`: the atom id of the world the player is on, `ship`: the ship they are aboard; 0 for none.
    QStringList look(Loader& loader, uint32_t world, OsmShip ship, double now);

private:
    RouteChange m_world, m_ship;
};

} // namespace mods

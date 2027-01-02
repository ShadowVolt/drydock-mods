// SPDX-License-Identifier: MIT
#include "route_log.h"

#include "loader.h"

namespace mods {

QString routeLine(const RouteState& s)
{
    const auto count = [](uint32_t n, const char* one, const char* many) {
        return QStringLiteral("%1 %2").arg(n).arg(QLatin1String(n == 1 ? one : many));
    };
    if (!s.place)
        return s.isShip ? QStringLiteral("no longer aboard a ship") : QStringLiteral("no longer on a world");
    QString line = s.isShip ? QStringLiteral("aboard %1: %2, %3").arg(s.what.isEmpty() ? QStringLiteral("a ship") : s.what, count(s.rooms, "room", "rooms"), count(s.berths, "berth", "berths"))
                            : QStringLiteral("world found: %1").arg(s.what.isEmpty() ? QStringLiteral("nothing read on it") : s.what);
    if (s.npcs)
        return line + QStringLiteral(", %1, %2 drawn").arg(count(s.npcs, "NPC", "NPCs")).arg(s.drawn);
    if (s.isShip && !s.rooms)
        return line + QStringLiteral("; no NPCs: no rooms read on this ship");
    if (s.isShip && !s.berths)
        return line + QStringLiteral("; no NPCs: no berths on this ship");
    return line + QStringLiteral("; no NPCs: the mods sent none");
}

bool RouteChange::step(const RouteState& s, double now)
{
    Key key;
    key.place = s.place;
    key.isShip = s.isShip;
    key.hasRooms = s.rooms != 0;
    key.hasBerths = s.berths != 0;
    const bool samePlace = key.place == m_now.place;
    key.hadNpcs = s.npcs != 0 || (samePlace && m_now.hadNpcs);
    key.wasDrawn = s.drawn != 0 || (samePlace && m_now.wasDrawn);
    if (!(key == m_now)) {
        m_now = key;
        m_since = now;
    }
    if (m_now == m_written || now - m_since < kStandsSec)
        return false;
    m_written = m_now;
    return true;
}

QStringList RouteLog::look(Loader& loader, uint32_t world, OsmShip ship, double now)
{
    QStringList lines;
    if (!loader.drawsActors())
        return lines;

    RouteState w;
    w.place = world;
    if (world) {
        w.what = loader.worldNav()->summary();
        w.npcs = loader.submittedTo(OSM_FRAME_WORLD, 0u);
        w.drawn = loader.actors()->drawnLast(OSM_FRAME_WORLD, 0u);
    }
    if (m_world.step(w, now))
        lines << routeLine(w);

    RouteState s;
    s.isShip = true;
    s.place = ship;
    if (ship) {
        OsmShipState state = {};
        if (loader.ships() && loader.ships()->state(ship, &state))
            s.what = QString::fromUtf8(state.name);
        s.rooms = loader.worldNav()->shipWalkRooms(ship, nullptr, 0, 0);
        QVector<OsmWalkSpot> spots(int(loader.worldNav()->shipWalkSpots(ship, nullptr, 0, 0)));
        loader.worldNav()->shipWalkSpots(ship, spots.data(), sizeof(OsmWalkSpot), uint32_t(spots.size()));
        for (const OsmWalkSpot& spot : qAsConst(spots))
            s.berths += (spot.spot_kind == OSM_SPOT_BERTH) ? 1u : 0u;
        s.npcs = loader.submittedTo(OSM_FRAME_SHIP, ship);
        s.drawn = loader.actors()->drawnLast(OSM_FRAME_SHIP, ship);
    }
    if (m_ship.step(s, now))
        lines << routeLine(s);
    return lines;
}

} // namespace mods

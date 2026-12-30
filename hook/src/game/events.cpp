// SPDX-License-Identifier: MIT
#include "events.h"

#include <QHash>
#include <QSet>
#include <QString>

#include <algorithm>
#include <cmath>

namespace ship {

namespace {

constexpr float kLow = 0.25f;    // a shield side is low under this
constexpr float kDrains = 0.02f; // a shield side that loses no more than this wasn't hit
constexpr float kFuelLow = 0.20f;
constexpr float kPowerLow = 0.20f;
constexpr float kLifeSupportLow = 0.20f;
constexpr float kRoomAirLost = 0.1f;
constexpr float kHullThresholds[4] = {0.75f, 0.50f, 0.25f, 0.10f};
constexpr float kSystemThresholds[3] = {0.50f, 0.25f, 0.0f};

quint64 keyOf(const OsmSystem& s)
{
    return quint64(s.kind) << 32 | s.part;
}

float distance(const OsmContact& c)
{
    return float(std::sqrt(double(c.at[0]) * double(c.at[0]) + double(c.at[1]) * double(c.at[1]) + double(c.at[2]) * double(c.at[2])));
}

} // namespace

QVector<OsmEvent> eventsBetween(const ShipCopy& before, const ShipCopy& after)
{
    QVector<OsmEvent> out;
    const auto add = [&out](uint32_t kind, float value) -> OsmEvent& {
        OsmEvent e = {};
        e.size = sizeof e;
        e.kind = kind;
        e.value = value;
        out.append(e);
        return out.last();
    };
    const OsmShipState &a = before.state, &b = after.state;
    const uint32_t known = a.has & b.has;

    if ((known & OSM_HAS_ALERT) && a.alert != b.alert)
        add(OSM_EVENT_ALERT, float(b.alert));

    // Previous remaining hit points for each system in `after`; -1 when absent before.
    QVector<float> was(after.systems.size(), -1.f);
    QHash<quint64, float> others;
    bool systemFell = false;
    for (int i = 0; i < after.systems.size(); ++i) {
        const OsmSystem& s = after.systems[i];
        if (i < before.systems.size() && keyOf(before.systems[i]) == keyOf(s)) {
            was[i] = before.systems[i].left;
        } else {
            if (others.isEmpty())
                for (const OsmSystem& o : before.systems)
                    others.insert(keyOf(o), o.left);
            was[i] = others.value(keyOf(s), -1.f);
        }
        systemFell = systemFell || (was[i] >= 0.f && s.left < was[i]);
    }

    const bool shields = (known & OSM_HAS_SHIELDS) && (known & OSM_HAS_ON) && (a.on & b.on & OSM_SHIELDS);
    const float lost = (known & OSM_HAS_STRUCTURE) ? a.structure - b.structure : 0.f;
    uint32_t side = 0;
    float most = kDrains;
    for (uint32_t i = 0; shields && i < 6; ++i)
        if (a.shields[i] - b.shields[i] > most) {
            most = a.shields[i] - b.shields[i];
            side = i + 1;
        }

    const bool hasImpact = !after.impacts.isEmpty();
    const bool hitOccurred = (lost > 0 || systemFell || side || hasImpact);
    if (hitOccurred) {
        OsmEvent& hit = add(OSM_EVENT_HIT, lost > 0 ? lost : 0.f);
        hit.side = side;
        if (hasImpact) {
            const Impact& imp = after.impacts.last();
            hit.at[0] = imp.at[0];
            hit.at[1] = imp.at[1];
            hit.at[2] = imp.at[2];
            hit.flags |= OSM_HIT_HAS_AT;
            if (imp.shield)
                hit.flags |= OSM_HIT_SHIELD;
            hit.severity = std::min(std::max(imp.severity, 0.f), 1.f);
        } else {
            const float sev = lost > 0 ? lost : (side ? most : 0.f);
            hit.severity = std::min(std::max(sev, 0.f), 1.f);
        }
    }

    for (uint32_t i = 0; shields && i < 6; ++i)
        if (a.shields[i] >= kLow && b.shields[i] < kLow && b.shields[i] > 0)
            add(OSM_EVENT_SIDE_LOW, b.shields[i]).side = i + 1;
    for (uint32_t i = 0; shields && i < 6; ++i)
        if (a.shields[i] > 0 && !(b.shields[i] > 0))
            add(OSM_EVENT_SIDE_DOWN, 0).side = i + 1;

    for (const bool gone : {false, true})
        for (int i = 0; i < after.systems.size(); ++i) {
            const OsmSystem& s = after.systems[i];
            if (!(was[i] >= 0.f && s.left < was[i]) || (s.left > 0) == gone)
                continue;
            OsmEvent& e = add(gone ? OSM_EVENT_SYSTEM_LOST : OSM_EVENT_SYSTEM_DAMAGED, gone ? 0.f : s.left);
            e.system = s.kind;
            e.part = s.part;
        }

    if (before.source && before.source == after.source) {
        const auto news = [&add](const QVector<OsmContact>& in, const QVector<OsmContact>& notIn, uint32_t kind) {
            QHash<uint32_t, bool> there;
            there.reserve(notIn.size());
            for (const OsmContact& c : notIn)
                there.insert(c.id, true);
            for (const OsmContact& c : in)
                if (!there.contains(c.id))
                    add(kind, distance(c)).contact = c.id;
        };
        news(after.contacts, before.contacts, OSM_EVENT_CONTACT_NEW);
        news(before.contacts, after.contacts, OSM_EVENT_CONTACT_GONE);
    }

    if (known & OSM_HAS_ON) {
        const uint32_t came = b.on & ~a.on, went = a.on & ~b.on;
        if (came & OSM_LANDED)
            add(OSM_EVENT_LANDED, 0);
        if (went & OSM_LANDED)
            add(OSM_EVENT_TOOK_OFF, 0);
        if (came & OSM_FTL)
            add(OSM_EVENT_FTL_ON, 0);
        if (went & OSM_FTL)
            add(OSM_EVENT_FTL_OFF, 0);
    }

    // API 1.1 threshold & warning events.
    // A7: Filter strictly to enemy missiles, preferring OSM_COMES_AT_US over non-incoming ones.
    if ((known & OSM_HAS_WEAPONS) && b.incoming_missiles > a.incoming_missiles) {
        OsmEvent& e = add(OSM_EVENT_MISSILE_INCOMING, float(b.incoming_missiles));
        float bestDist = 1e30f;
        bool bestComing = false;
        for (const OsmContact& c : after.contacts) {
            if (c.kind != OSM_CONTACT_MISSILE || c.stance != OSM_ENEMY)
                continue;
            const bool coming = (c.flags & OSM_COMES_AT_US) != 0;
            const float d = distance(c);
            if ((coming && !bestComing) || (coming == bestComing && d < bestDist)) {
                bestComing = coming;
                bestDist = d;
                e.contact = c.id;
            }
        }
    }

    if (known & OSM_HAS_STRUCTURE) {
        for (float th : kHullThresholds) {
            if (a.structure > th && b.structure <= th)
                add(OSM_EVENT_HULL_THRESHOLD, th * 100.f);
        }
    }

    for (int i = 0; i < after.systems.size(); ++i) {
        const OsmSystem& s = after.systems[i];
        if (was[i] < 0.f || !(s.left < was[i]))
            continue;
        for (float th : kSystemThresholds) {
            const bool crossed = (th == 0.f) ? (was[i] > 0.f && s.left <= 0.f) : (was[i] > th && s.left <= th);
            if (crossed) {
                OsmEvent& e = add(OSM_EVENT_SYSTEM_THRESHOLD, th * 100.f);
                e.system = s.kind;
                e.part = s.part;
            }
        }
    }

    if ((known & OSM_HAS_CAPACITOR) && a.capacitor >= kPowerLow && b.capacitor < kPowerLow)
        add(OSM_EVENT_POWER_LOW, b.capacitor);
    if ((known & OSM_HAS_FUEL) && a.fuel >= kFuelLow && b.fuel < kFuelLow)
        add(OSM_EVENT_FUEL_LOW, b.fuel);

    for (int i = 0; i < after.systems.size(); ++i) {
        const OsmSystem& s = after.systems[i];
        if (s.kind == OSM_SYSTEM_LIFE_SUPPORT && was[i] >= kLifeSupportLow && s.left < kLifeSupportLow) {
            OsmEvent& e = add(OSM_EVENT_LIFE_SUPPORT_LOW, s.left);
            e.system = s.kind;
            e.part = s.part;
        }
    }

    // API 1.2 combat & ship-state events (19-26).
    const bool afterSeated = after.aboard && std::any_of(after.stations.cbegin(), after.stations.cend(), [](const OsmStation& st) {
        return st.who == OSM_THIS_PLAYER;
    });

    if (after.aboard && afterSeated) {
        int beforeBayFiring = 0, afterBayFiring = 0;
        int beforeTurretFiring = 0, afterTurretFiring = 0;
        for (const OsmWeapon& w : before.weapons) {
            if (w.state != OSM_WEAPON_FIRING)
                continue;
            if (w.kind == OSM_WEAPON_BAY) ++beforeBayFiring;
            else if (w.kind == OSM_WEAPON_TURRET) ++beforeTurretFiring;
        }
        for (const OsmWeapon& w : after.weapons) {
            if (w.state != OSM_WEAPON_FIRING)
                continue;
            if (w.kind == OSM_WEAPON_BAY) ++afterBayFiring;
            else if (w.kind == OSM_WEAPON_TURRET) ++afterTurretFiring;
        }

        int beforeBayShots = 0, afterBayShots = 0;
        int beforeTurretShots = 0, afterTurretShots = 0;
        for (const ShotEntry& se : before.shots) {
            if (se.shot.by == OSM_SHOT_BAY) ++beforeBayShots;
            else if (se.shot.by == OSM_SHOT_TURRET) ++beforeTurretShots;
        }
        for (const ShotEntry& se : after.shots) {
            if (se.shot.by == OSM_SHOT_BAY) ++afterBayShots;
            else if (se.shot.by == OSM_SHOT_TURRET) ++afterTurretShots;
        }

        const bool bayReadyDropped = (known & OSM_HAS_WEAPONS) && b.bays_ready < a.bays_ready;
        if (afterBayFiring > beforeBayFiring || afterBayShots > beforeBayShots || bayReadyDropped) {
            float val = float(afterBayFiring > beforeBayFiring ? (afterBayFiring - beforeBayFiring)
                : (afterBayShots > beforeBayShots ? (afterBayShots - beforeBayShots) : int(a.bays_ready - b.bays_ready)));
            add(OSM_EVENT_WEAPONS_FIRED, val);
        }

        const bool turretReadyDropped = (known & OSM_HAS_WEAPONS) && b.turrets_ready < a.turrets_ready;
        if (afterTurretFiring > beforeTurretFiring || afterTurretShots > beforeTurretShots || turretReadyDropped) {
            float val = float(afterTurretFiring > beforeTurretFiring ? (afterTurretFiring - beforeTurretFiring)
                : (afterTurretShots > beforeTurretShots ? (afterTurretShots - beforeTurretShots) : int(a.turrets_ready - b.turrets_ready)));
            add(OSM_EVENT_TURRETS_FIRED, val);
        }
    }

    if (after.aboard) {
        QSet<uint32_t> beforeAtShipIds;
        int beforeAtShipCount = 0;
        for (const ShotEntry& se : before.shots) {
            if (se.shot.by == OSM_SHOT_AT_SHIP) {
                ++beforeAtShipCount;
                if (se.shot.id != 0)
                    beforeAtShipIds.insert(se.shot.id);
            }
        }
        int afterAtShipCount = 0;
        bool newShotAtShip = false;
        for (const ShotEntry& se : after.shots) {
            if (se.shot.by == OSM_SHOT_AT_SHIP) {
                ++afterAtShipCount;
                if (se.shot.id != 0 && !beforeAtShipIds.contains(se.shot.id))
                    newShotAtShip = true;
            }
        }
        if (afterAtShipCount > beforeAtShipCount)
            newShotAtShip = true;
        if (newShotAtShip || hitOccurred)
            add(OSM_EVENT_UNDER_FIRE, lost > 0.f ? lost : 0.f);

        bool airLost = false;
        float airVal = 0.f;
        if (!before.rooms.isEmpty() && !after.rooms.isEmpty()) {
            QHash<QString, float> prevAir;
            prevAir.reserve(before.rooms.size());
            for (const OsmRoom& r : before.rooms)
                prevAir.insert(QString::fromUtf8(r.name), r.air);
            for (const OsmRoom& r : after.rooms) {
                const auto it = prevAir.constFind(QString::fromUtf8(r.name));
                if (it != prevAir.constEnd() && it.value() > kRoomAirLost && r.air <= kRoomAirLost) {
                    airLost = true;
                    airVal = r.air;
                    break;
                }
            }
        }
        if ((known & OSM_HAS_ON) && (a.on & OSM_LIFE_SUPPORT) && !(b.on & OSM_LIFE_SUPPORT)) {
            airLost = true;
            airVal = 0.f;
        }
        if (airLost)
            add(OSM_EVENT_AIR_LOST, airVal);

        if ((known & OSM_HAS_ON) && (a.on & OSM_POWER_PLANT) && !(b.on & OSM_POWER_PLANT))
            add(OSM_EVENT_POWER_LOST, 0.f);

        if ((known & OSM_HAS_FIRE) && a.burning == 0 && b.burning > 0)
            add(OSM_EVENT_FIRE, float(b.burning));

        if (known & OSM_HAS_ON) {
            const uint32_t came = b.on & ~a.on, went = a.on & ~b.on;
            if (came & OSM_SHIELDS)
                add(OSM_EVENT_SHIELDS_UP, 1.f);
            if (went & OSM_SHIELDS)
                add(OSM_EVENT_SHIELDS_OFF, 0.f);
        }
    }

    return out;
}

} // namespace ship

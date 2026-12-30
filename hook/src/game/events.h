// SPDX-License-Identifier: MIT
// What happened to a ship between two copies of its data (API 1.2).
// Rules and order: api/manifest.md, Events; tests: cases/events.json.
#pragma once

#include "osm.h"

#include <QVector>

#include <cstdint>

namespace ship {

struct Impact
{
    float at[3] = {};
    bool shield = false;
    float severity = 0.f;
    double tmStart = 0.0;
    uint32_t index = 0;
};

struct ShotEntry
{
    OsmShot shot = {};
    uint32_t attackerId = 0; // 0 = unknown; used to mask from[] when attacker is not a non-hiding contact
};

// A ship's data at one moment, as the mods get it.
struct ShipCopy
{
    OsmShipState state = {};
    QVector<OsmSystem> systems;   // all it has, always in one order
    QVector<OsmStation> stations; // the same
    QVector<OsmContact> contacts; // the nearest first
    QVector<Impact> impacts;      // new combat impacts (AuEffect) in this copy
    QVector<OsmRoom> rooms;       // API 1.2 (cap 128)
    QVector<OsmNeed> repairNeeds; // API 1.2 (cap 128)
    QVector<ShotEntry> shots;     // API 1.2 (cap 256)
    QVector<OsmWeapon> weapons;   // API 1.2 (cap 128)
    uint32_t source = 0;          // as osm_contacts_source
    bool aboard = false;
    double at = 0; // seconds, by the clock that Ships::beginFrame is given
};

// `size` is set in each.
QVector<OsmEvent> eventsBetween(const ShipCopy& before, const ShipCopy& after);

} // namespace ship

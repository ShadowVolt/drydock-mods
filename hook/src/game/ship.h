// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): which functions and
// places tell a ship's state.
//
// The ships in view, as copies. The game's objects are touched only inside drawn(), on the drawing thread, while the game itself
// draws that ship; everything else reads the last copy, on any thread. A handle stands for the ship's atom id, never for a pointer.
#pragma once

#include "contacts.h"
#include "crew.h"
#include "design.h"
#include "events.h"
#include "osm.h"

#include <QHash>
#include <QMutex>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <memory>

class Binding;
class DaSc;

namespace ship {

// What of a ship can't be told in this client, by the names of the functions and places that are missing: for the log. Empty when all is there.
QStringList missing(const Binding& game);

// D2 anti-cheat: mask shot origin (from[0..2] = to[0..2]) whenever the attacker is not
// currently present as a non-hiding contact in the ship's latest contacts.
void maskShotFromIfHidden(OsmShot* shot, bool attackerVisibleNonHiding);

// API 1.3 pure helpers:
// True only when resting on the ground, nearly stationary (< 1.8 ft/s), inside an atmosphere,
// AND not inside a parent spacecraft (bay-docked ships in space are NOT OSM_LANDED).
bool isShipLanded(bool onGround, double speedFps, bool inAtmosphere, bool inSpacecraft);

struct ShipFlagInputs
{
    uint32_t shipStructure = 0; // SC_Hull=0, SC_Starship=1, SC_Spaceship=2, SC_Station=4
    bool isPrivate = false;
    bool isPirate = false;
    bool hasBar = false;
    bool hasPantry = false;
    bool hasGravLs = false;
    bool onGround = false;
    bool inSpacecraft = false;
    bool directlyAboard = false;
};
uint32_t resolveShipFlags(const ShipFlagInputs& in);

struct ShipEvent
{
    OsmShip ship;
    OsmEvent event;
};

class Ships
{
public:
    // Finds the functions of names.h. A field whose function or place (Binding::at) isn't there stays unknown.
    explicit Ships(const Binding& game);
    ~Ships();

    // The handle for a ship, a new one for one that isn't known yet. Any thread; it reads the ship's id alone. 0 for null.
    OsmShip handle(const DaSc* ship);
    // Read-only lookup: returns existing handle or 0 without inserting.
    OsmShip findHandle(const DaSc* ship) const;

    // Before the ships of a picture: `now` in seconds, evenly. Forgets those not drawn for limits::kForgetAfter, and answers their handles, which are never given again.
    QVector<OsmShip> beginFrame(double now);
    // The game draws this ship now. Takes a copy when limits::kCopyEvery has passed since its last one, and adds the events between the two.
    // `contacts`: whether anybody asks for them, as the scan costs time.
    // `design`: of this ship, for the places of its systems and stations.
    OsmShip drawn(const DaSc* ship, const Design& design, double now, bool contacts);
    // Those that came up since they were taken last.
    QVector<ShipEvent> takeEvents();

    // The last copy. Any thread. For a handle that isn't known: false, an empty list, 0.
    bool state(OsmShip ship, OsmShipState* out) const; // `size` is set, and what isn't known is 0
    QVector<OsmSystem> systems(OsmShip ship) const;
    QVector<OsmStation> stations(OsmShip ship) const;
    QVector<OsmContact> contacts(OsmShip ship, uint32_t* source) const;
    bool aboard(OsmShip ship) const;
    // A10: true iff latest snapshot for `ship` exists and aboard == true.
    bool shipAboard(OsmShip ship) const;

    // D1 privacy toggle: scrubs unnamed system names in place, ftl_dest, and star/planet contacts.
    void setHideUnnamedSystems(bool hide);
    bool hideUnnamedSystems() const;

    // API 1.2 data calls (stride-safe, capped).
    uint32_t rooms(OsmShip ship, OsmRoom* out, uint32_t stride, uint32_t most) const;
    uint32_t repairNeeds(OsmShip ship, OsmNeed* out, uint32_t stride, uint32_t most) const;
    uint32_t shots(OsmShip ship, OsmShot* out, uint32_t stride, uint32_t most) const;
    uint32_t weapons(OsmShip ship, OsmWeapon* out, uint32_t stride, uint32_t most) const;
    bool where(OsmWhere* out) const;

    // Test helpers: install a synthetic snapshot or explicit player location without a live game object.
    void setSnapshotForTest(OsmShip ship, const ShipCopy& copy);
    void setWhereForTest(const OsmWhere& where);

private:
    struct Calls; // the game's functions
    struct Work;  // what is kept of a ship from copy to copy; the drawing thread's alone
    struct Known
    {
        uint32_t atom = 0;
        double drawnAt = 0;
        bool copied = false;
        ShipCopy copy;
        std::shared_ptr<Work> work;
    };
    OsmShip handleLocked(uint32_t atom);
    ShipCopy copyOf(const DaSc* ship, const Design& design, double now, bool contacts, Work* work, uint32_t* parentAtomOut) const;

    const Binding& m_game;
    const std::unique_ptr<const Calls> m_calls;
    const Crew m_crew;
    std::atomic<bool> m_hideUnnamedSystems{false};
    // Held only to look something up or put it down, never while the game or a mod is called.
    mutable QMutex m_lock;
    QHash<OsmShip, Known> m_ships;
    QHash<uint32_t, OsmShip> m_byAtom;
    QVector<ShipEvent> m_events;
    OsmWhere m_where = {};
    bool m_hasExplicitWhere = false;
    OsmShip m_last = 0;
    double m_now = 0;
};

// OsmSystem.kind of the game's SYSTEM (global/world/dbcommodity.h:1084-1104), which counts from 0 in the same order.
constexpr uint32_t systemKind(int system) { return uint32_t(system) + 1; }

} // namespace ship

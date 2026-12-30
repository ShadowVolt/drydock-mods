// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): how a sensor station scans.
//
// The contacts of a ship. For the player who sits at its sensor station: that station's own list. Otherwise the client's own scan
// of what is around the ship, as DpStationSensor::Rx does it (atom/parts/dpstationsensor.cpp:297-323), and only while the sensors
// work. The game's rules for ranges and cloaks are in that scan, and nothing is added to what it answers: a cloaked ship is not in it
// from afar and an "Unidentified Contact" from near by (atom/entities/vehicles/dasc.cpp:10277-10308).
//
// Three things here keep a display from telling more than the game's own sensor station would:
//  - The scan is made for the empire of the player, not of the ship. The game hides a cloaked ship by the empire that asks, so the scan of an enemy's ship would name that enemy's
//    cloaked friends.
//  - A ship that hides on the ground with everything off is in the scan's answer, but the station never shows it (atom/systems/ausensorblip.cpp:483-486). It is left out.
//  - The station's own list has an id and a place for each contact, no names. Those come from the scan, never from the ship itself.
#pragma once

#include "crew.h"
#include "osm.h"

#include <QHash>
#include <QString>
#include <QVector>

class Binding;
class DaSc;

namespace ship {

// OsmContact.kind of a blip's Type() (atom/systems/ausensorblip.h:28-75), and `shieldsUp` and `hides` where the type says it.
uint32_t contactKind(int blipType, bool* shieldsUp, bool* hides);

// A8: Restrict OSM_HIDES cloaked/unidentified ships strictly to source == 1 (sensor station list).
// Drops any contact flagged OSM_HIDES when source != 1.
void filterHiddenContacts(QVector<OsmContact>* contacts, uint32_t source);

// API 1.2: Returns true when a missile at `at` (ship frame, ft) moving at `velocity_fps` (ship frame, ft/s)
// is approaching the ship (dot(-at, vel) > 0) with closest-approach distance < maxMissFt.
bool missileComesAtShip(const float at[3], const float velocity_fps[3], float maxMissFt = 250.0f);

// API 1.2: Sets OSM_IS_OURS and OSM_COMES_AT_US flags on missile contacts.
void classifyMissileContact(OsmContact* contact, float maxMissFt = 250.0f);

// D1 privacy: Scrubs star/planet contact names with scrubUnnamedSystem when enabled.
void scrubContactName(OsmContact* contact, bool hideUnnamedSystems);

// One a ship. On the drawing thread.
class Contacts
{
public:
    explicit Contacts(const Binding& game);

    // In the ship's frame, the nearest first, limits::kContacts at the most, without the ship itself. `source` as osm_contacts_source. It scans anew each time, unless the scans take long:
    // then less often, so that they never take more than a fiftieth of the time, and the list stays as it was meanwhile. `stations`: the ship's own.
    // When `hideUnnamedSystems` is true, star/planet names are scrubbed with scrubUnnamedSystem.
    QVector<OsmContact> of(const DaSc* ship, const Crew& crew, const QVector<OsmStation>& stations, double now, uint32_t* source, bool hideUnnamedSystems = false);

private:
    struct Blip;
    struct Named
    {
        int type = 0;
        QString seen; // a ship's name as it was scanned, for `line` to go by
        QString name, line;
        double at = 0;
    };
    QVector<OsmContact> scan(const DaSc* ship, const Crew& crew, const QVector<OsmStation>& stations, double now, uint32_t* source, bool hideUnnamedSystems);
    QVector<Blip> read(const void* list, bool hideUnnamedSystems = false) const;
    void nameThem(QVector<Blip>* blips, const void* environment, double now, uint32_t source, bool hideUnnamedSystems = false);

    const Binding& m_game;
    // The game's functions and entries; m_canScan is off when one is missing.
    bool (*m_sensorsWork)(const void* ship) = nullptr;
    const void* (*m_environment)(const void* atom) = nullptr;
    void (*m_transform)(void* matrix, const void* atom) = nullptr; // a returned object: its place comes first
    quint32 (*m_empire)(const void* atom) = nullptr;
    int (*m_domain)(const void* atom, quint32* world) = nullptr;
    float (*m_range)(const void* ship) = nullptr;
    const void* (*m_find)(const void* atom, const quint32* id) = nullptr;
    void (*m_copyList)(void* to, const void* from) = nullptr;
    void (*m_destroyList)(void* list) = nullptr;
    void* (*m_cast)(const void* object, const void* from, const void* to, ptrdiff_t hint) = nullptr;
    const void *m_stationType = nullptr, *m_sensorStationType = nullptr;
    int m_scanEntry = -1, m_nameEntry = -1;
    int m_blipType = -1, m_blipStance = -1, m_blipLockedOn = -1, m_blipFar = -1, m_blipName = -1, m_blipLines = -1;
    bool m_canScan = false;

    QHash<quint32, Named> m_names; // by contact id
    QVector<OsmContact> m_last;
    uint32_t m_lastSource = 0;
    double m_next = 0; // when to scan again
};

} // namespace ship

// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): the kinds of parts, and which system each belongs to.
//
// What the hook reads of a ship's design: the faces that ask for a display, the stations, and the parts that say where a system sits. A design can be a file of 60 MB
// with thousands of parts, so it is gone through once, and of each part only its type and its group name are read then (Offsets::partGroup). A station, a turret, a launcher and a
// service panel is asked for the box round it (AuScPart::ModelExtents), and only a part with a tag is packed (AuScPart::Pack) for its face. The hull is another matter: hull.h.
#pragma once

#include "faces.h"
#include "osm.h"
#include "tags.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QVector>

#include <cstdint>

class Binding;
class DaSc; // the game's: a ship

namespace ship {

// A part that belongs to a system.
struct SystemPart
{
    uint16_t part = 0;
    int type = 0; // AuScPart::PART_TYPE (data/designs/auscparts.h:1327-1420)
    float middle[3] = {}; // of the box round it in all its states, feet, in the ship's frame
    uint16_t of = 0; // for the service panel of a weapon bay or an FTL drive: the station that it is tied to, by whose id the game knows the bay or drive; else 0
};

// OsmSystem.kind that a part of this type stands for, 0 for none: what AuScPart::SightedSystem answers (data/designs/auscparts.cpp:15213-21315), but for its SYS_Hull, which every
// plain part has, and a berth's life support, which is no system of the ship. A landing system is one too, though the game says hull of it: the system goes by that part's id
// (data/designs/auscreport.cpp:5870-5873).
uint32_t systemOfType(int type);
// OsmStation.kind of a part of this type, 0 for what is no station. A console and a station of the same work are one kind.
uint32_t stationOfType(int type);

// Where a system sits. The part that its id names: a console, turret, launcher or landing system, and for a transporter and a surgery unit their station. For a weapon bay and an FTL drive the panel that is tied to the part its id
// names. Without one, the part of the kind with the lowest id. Null where there is none, as for hull, fuel and hold. Drydock has the same rule (preview/mod_ship.rs, place_of).
const SystemPart* placeOf(const QVector<SystemPart>& parts, uint32_t kind, uint32_t part);

struct PartGeometry
{
    uint16_t part = 0;
    QVector<float> positions;
    QVector<float> normals;
    QVector<float> uvs;
    QVector<uint32_t> indices;
    QVector<uint8_t> triTexIndices;
};

struct Design
{
    uint32_t id = 0;
    int parts = 0;                  // how many: with the id, what a design is known by
    QVector<Face> faces;            // by part id; Loader picks the nearest limits::kDisplaysAShip
    QVector<RefusedFace> refused;   // by part id
    QVector<SystemPart> systems;    // by part id
    QVector<OsmStation> stations;   // by part id; `who` is OSM_NOBODY
    QVector<OsmTaggedPart> taggedParts; // by part id (any #osd/#osm token)
    QHash<uint16_t, PartGeometry> partGeoms; // extracted geometry for #osm1-anim parts
};

// What reading a design calls.
struct DesignCalls
{
    const void* (*lock)(const void* ship) = nullptr; // null when the client doesn't have the design; it is unlocked then too
    void (*unlock)(const void* ship) = nullptr;
    uint32_t (*id)(const void* ship) = nullptr;
    const void* (*parts)(const void* design) = nullptr; // QHash<quint16, AuScPart*>
    QByteArray (*pack)(const void* part) = nullptr;
    int group = 0;                                // Offsets::partGroup
    int type = -1, extents = -1, system = -1;     // entries in a part's table of functions; -1 for one that isn't found
    explicit DesignCalls(const Binding& game);
};

// A ship's design, held for reading, and always let go of again (dasc.cpp:1389-1425).
class HeldDesign
{
public:
    HeldDesign(const DesignCalls& calls, const DaSc* ship);
    ~HeldDesign();
    HeldDesign(const HeldDesign&) = delete;
    HeldDesign& operator=(const HeldDesign&) = delete;
    // The list of its parts; null when the client doesn't have the design yet, or the list can't be one.
    const QHash<quint16, const void*>* parts() const { return m_parts; }

private:
    const DesignCalls& m_calls;
    const DaSc* const m_ship;
    const QHash<quint16, const void*>* m_parts = nullptr;
};

Design readDesign(const DesignCalls& game, const DaSc* ship, const Kinds& kinds);

// The same, once a design. On the drawing thread.
class DesignBook
{
public:
    DesignBook(const Binding& game, const Kinds& kinds);

    // `fresh` is true when it was read just now: the time to log what was refused. The answer holds until the next call. While the client doesn't have the ship's design yet, it is one with 0 parts. A ship is
    // asked for its design's id each time, and whether its parts are the same every two seconds: a design in a studio changes under one id.
    const Design& of(const DaSc* ship, bool* fresh);

private:
    struct Ship
    {
        uint64_t key = 0; // into m_read
        uint32_t design = 0;
        qint64 lookAgain = 0;
    };
    const Binding& m_game;
    const DesignCalls m_calls;
    const Kinds m_kinds;
    QHash<uint32_t, Ship> m_ships; // by atom id
    QHash<uint64_t, Design> m_read; // by design id and number of parts
    QElapsedTimer m_clock;
    Design m_none;
};

} // namespace ship

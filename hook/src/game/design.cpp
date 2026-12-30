// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): the kinds of parts, and which system each belongs to.
#include "design.h"

#include "../mods/display_packs.h"
#include "calls.h"
#include "modlimits.h"

#include <algorithm>
#include <cmath>

namespace ship {

namespace {

// AuScPart::PART_TYPE (data/designs/auscparts.h:1327-1420), those that are told apart here.
enum PartType {
    PanelFtlDrive = 13, PanelLifeSupport, PanelManeuverDrive, PanelPowerPlant, PanelSensor, PanelShield, PanelWeapon,
    StationCommand, StationEngineer, StationFireControl, StationHelm, StationMedic, StationNavigator, StationPowerRelay, StationSensor, StationShield, StationTransporter,
    ConsoleCommand, ConsoleEngineer, ConsoleFireControl, ConsoleHelm, ConsoleMedic, ConsoleNavigator, ConsolePowerRelay, ConsoleSensor, ConsoleShield, ConsoleTransporter,
    SpaceVehicleParkingSpot = 44, SpaceVehicleLauncher = 45, Turret = 57, SpaceVehicleLandingSystem = 62, PanelCapacitor = 75, RocketParkingSpot = 78
};
static_assert(StationCommand == 20 && ConsoleCommand == 30 && ConsoleTransporter == 39, "as the game counts them");

constexpr qint64 kLookAgainMs = 2000, kLookSoonMs = 250; // for a design that is there, and for one that hasn't come
constexpr int kMostKept = 500;
constexpr int kMostRefused = 200; // of one ship: nobody reads more of them
constexpr double kFar = 1e6;      // feet: no part of a ship is there

bool middleOf(const DesignCalls& game, const void* part, float out[3])
{
    Point low, high;
    if (game.extents < 0 || !entryOf<bool (*)(const void*, Point*, Point*)>(part, game.extents)(part, &low, &high))
        return false;
    const double middle[3] = {(low.x + high.x) / 2, (low.y + high.y) / 2, (low.z + high.z) / 2};
    for (int i = 0; i < 3; ++i) {
        if (!(std::fabs(middle[i]) < kFar))
            return false;
        out[i] = float(middle[i]);
    }
    return true;
}

} // namespace

uint32_t systemOfType(int type)
{
    if (type >= StationCommand && type <= ConsoleTransporter)
        return OSM_SYSTEM_CONSOLE;
    switch (type) {
    case PanelFtlDrive:
        return OSM_SYSTEM_FTL;
    case PanelLifeSupport:
        return OSM_SYSTEM_LIFE_SUPPORT;
    case PanelManeuverDrive:
        return OSM_SYSTEM_DRIVE;
    case PanelPowerPlant:
        return OSM_SYSTEM_POWER_PLANT;
    case PanelSensor:
        return OSM_SYSTEM_SENSORS;
    case PanelShield:
        return OSM_SYSTEM_SHIELDS;
    case PanelWeapon:
        return OSM_SYSTEM_WEAPON;
    case PanelCapacitor:
        return OSM_SYSTEM_CAPACITOR;
    case Turret:
        return OSM_SYSTEM_TURRET;
    case SpaceVehicleLauncher:
        return OSM_SYSTEM_VEHICLE_LAUNCH;
    case SpaceVehicleParkingSpot:
    case RocketParkingSpot:
    case SpaceVehicleLandingSystem:
        return OSM_SYSTEM_VEHICLE_LANDING;
    default:
        return 0;
    }
}

uint32_t stationOfType(int type)
{
    switch (type) {
    case StationCommand:
    case ConsoleCommand:
        return OSM_STATION_COMMAND;
    case StationEngineer:
    case ConsoleEngineer:
        return OSM_STATION_ENGINEER;
    case StationFireControl:
    case ConsoleFireControl:
        return OSM_STATION_FIRE_CONTROL;
    case StationHelm:
    case ConsoleHelm:
        return OSM_STATION_HELM;
    case StationMedic:
    case ConsoleMedic:
        return OSM_STATION_SURGERY;
    case StationNavigator:
    case ConsoleNavigator:
        return OSM_STATION_NAVIGATION;
    case StationPowerRelay:
    case ConsolePowerRelay:
        return OSM_STATION_POWER_RELAY;
    case StationSensor:
    case ConsoleSensor:
        return OSM_STATION_SENSORS;
    case StationShield:
    case ConsoleShield:
        return OSM_STATION_SHIELDS;
    case StationTransporter:
    case ConsoleTransporter:
        return OSM_STATION_TRANSPORTER;
    case Turret:
        return OSM_STATION_TURRET;
    default:
        return 0;
    }
}

const SystemPart* placeOf(const QVector<SystemPart>& parts, uint32_t kind, uint32_t part)
{
    // BIT_HIDE Mesh parts tagged #osm1-x-sys-<key> are stored with type = -int(kind); lowest part ID wins over auto-inferred coords.
    const SystemPart* marker = nullptr;
    for (const SystemPart& p : parts) {
        if (p.type == -int(kind) && (!marker || p.part < marker->part))
            marker = &p;
    }
    if (marker)
        return marker;

    const bool atPanels = kind == OSM_SYSTEM_FTL || kind == OSM_SYSTEM_WEAPON;
    const SystemPart* lowest = nullptr;
    for (const SystemPart& p : parts) {
        const bool isKind = systemOfType(p.type) == kind;
        if (part && (atPanels ? isKind && p.of == part : p.part == part))
            return &p;
        if (isKind && (!lowest || p.part < lowest->part))
            lowest = &p;
    }
    return lowest;
}

DesignCalls::DesignCalls(const Binding& game)
{
    take(game, lock, game::kLockDesign);
    take(game, unlock, game::kUnlockDesign);
    take(game, id, game::kDesignId);
    take(game, parts, game::kDesignParts);
    take(game, pack, game::kPartPack);
    group = game.at().partGroup;
    type = game.slotOf(names::kMeshTable, names::kMeshType);
    extents = game.slotOf(names::kMeshTable, names::kMeshExtents);
    system = game.slotOf(names::kMeshTable, names::kMeshSystem);
}

HeldDesign::HeldDesign(const DesignCalls& calls, const DaSc* ship) : m_calls(calls), m_ship(ship)
{
    const void* const design = calls.lock(ship);
    if (design)
        m_parts = static_cast<const QHash<quint16, const void*>*>(calls.parts(design));
    if (m_parts && (m_parts->size() < 0 || m_parts->size() > 0x10000))
        m_parts = nullptr;
}

HeldDesign::~HeldDesign()
{
    m_calls.unlock(m_ship);
}

// One walk over the parts, then the tagged ones alone are packed. The design is held all the while.
Design readDesign(const DesignCalls& game, const DaSc* ship, const Kinds& kinds)
{
    Design d;
    d.id = game.id(ship);
    const HeldDesign held(game, ship);
    if (!held.parts())
        return d;
    d.parts = held.parts()->size();

    struct Tagged
    {
        quint16 id;
        const void* part;
        QString group;
    };
    QVector<Tagged> tagged;
    for (auto it = held.parts()->cbegin(); it != held.parts()->cend(); ++it) {
        const void* const part = it.value();
        if (!part)
            continue;
        const QString& group = *reinterpret_cast<const QString*>(static_cast<const char*>(part) + game.group);
        const bool isDisplayTagged = mayHaveDisplayTag(group);
        if (isDisplayTagged)
            tagged.append({it.key(), part, group});
        const bool isAnyModTagged = mayHaveTag(group) || group.contains(QLatin1String("#osm"), Qt::CaseInsensitive) ||
                                    group.contains(QLatin1String("#osd"), Qt::CaseInsensitive);
        const int type = game.type >= 0 ? (entryOf<int (*)(const void*)>(part, game.type)(part) & 0xff) : 0;
        if (isAnyModTagged) {
            OsmTaggedPart tp = {};
            tp.part = it.key();
            tp.part_type = uint32_t(type);
            Point low = {}, high = {};
            if (game.extents >= 0 && entryOf<bool (*)(const void*, Point*, Point*)>(part, game.extents)(part, &low, &high)) {
                tp.min[0] = float(low.x);
                tp.min[1] = float(low.y);
                tp.min[2] = float(low.z);
                tp.max[0] = float(high.x);
                tp.max[1] = float(high.y);
                tp.max[2] = float(high.z);
            }
            tp.is_room = (type == 2 || type == 3) ? 1u : 0u;
            putText(tp.group, group);
            d.taggedParts.append(tp);

            // System marker override: BIT_HIDE (0x01) Part_Mesh (type == 1) tagged #osm1-x-sys-<key>.
            if (type == 1 && game.pack) {
                const QString markerKey = systemMarkerKey(group);
                const uint32_t markerKind = markerKey.isEmpty() ? 0u : systemKindForMarkerKey(markerKey);
                if (markerKind != 0) {
                    const QByteArray packed = game.pack(part);
                    const bool isBitHide = packed.size() >= 2 && quint8(packed.at(0)) == 1 && (quint8(packed.at(1)) & 0x01) != 0;
                    float mid[3] = {};
                    if (isBitHide && middleOf(game, part, mid)) {
                        SystemPart mp;
                        mp.part = it.key();
                        mp.type = -int(markerKind);
                        std::copy(mid, mid + 3, mp.middle);
                        d.systems.append(mp);
                    }
                }
            }

            if ((type == 1 || type == 4) && group.contains(QLatin1String("#osm1-anim"), Qt::CaseInsensitive)) {
                const QByteArray packed = game.pack(part);
                PartGeometry pg;
                pg.part = it.key();
                PackedPart pp;
                const bool ok = readPacked(packed, &pp, [&pg](const PackedCorner c[3], float opacity) {
                    if (!(opacity > 0.f))
                        return;
                    // Game winding is CW seen from outside; swap corners 1 and 2 for CCW outward OpenGL triangles.
                    const uint32_t base = uint32_t(pg.positions.size() / 3);
                    const int order[3] = {0, 2, 1};
                    for (int k = 0; k < 3; ++k) {
                        const PackedCorner& v = c[order[k]];
                        pg.positions.append(float(v.at[0]));
                        pg.positions.append(float(v.at[1]));
                        pg.positions.append(float(v.at[2]));
                        float nx = v.normal[0], ny = v.normal[1], nz = v.normal[2];
                        const float nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
                        if (nLen > 1e-6f && std::isfinite(nLen)) {
                            nx /= nLen;
                            ny /= nLen;
                            nz /= nLen;
                        } else {
                            nx = 0.f;
                            ny = 0.f;
                            nz = 1.f;
                        }
                        pg.normals.append(nx);
                        pg.normals.append(ny);
                        pg.normals.append(nz);
                        pg.uvs.append(v.uv[0]);
                        pg.uvs.append(v.uv[1]);
                        pg.indices.append(base + uint32_t(k));
                    }
                    pg.triTexIndices.append(c[0].texIndex);
                });
                if (ok && !pp.isOmitted && !pg.indices.isEmpty())
                    d.partGeoms.insert(it.key(), std::move(pg));
            }
        }
        if (game.type < 0)
            continue;
        const uint32_t system = systemOfType(type), station = stationOfType(type);
        if (!system && !station)
            continue;
        SystemPart p;
        p.part = it.key();
        p.type = type;
        if (!middleOf(game, part, p.middle))
            continue;
        if (station) {
            OsmStation s = {};
            s.part = p.part;
            s.kind = station;
            std::copy(p.middle, p.middle + 3, s.at);
            d.stations.append(s);
        }
        // SightedSystem gives an AuSysId: the system in the low half, the part in the two bytes behind it. For these two it is the station that the panel is tied to.
        if ((type == PanelWeapon || type == PanelFtlDrive) && game.system >= 0)
            p.of = uint16_t(entryOf<uint64_t (*)(const void*, quint16)>(part, game.system)(part, p.part) >> 32);
        if (system)
            d.systems.append(p);
    }
    std::sort(d.systems.begin(), d.systems.end(), [](const SystemPart& a, const SystemPart& b) { return a.part < b.part; });
    std::sort(d.stations.begin(), d.stations.end(), [](const OsmStation& a, const OsmStation& b) { return a.part < b.part; });
    std::sort(d.taggedParts.begin(), d.taggedParts.end(), [](const OsmTaggedPart& a, const OsmTaggedPart& b) { return a.part < b.part; });

    std::sort(tagged.begin(), tagged.end(), [](const Tagged& a, const Tagged& b) { return a.id < b.id; });
    for (const Tagged& t : qAsConst(tagged)) {
        QString why;
        const std::optional<Tag> tag = parseTag(t.group, kinds, &why);
        std::optional<Face> face;
        if (tag) {
            bool isLevel = tag->up;
            if (!isLevel) {
                if (!tag->pack.isEmpty()) {
                    const mods::DisplayDef* def = nullptr;
                    if (mods::resolveDisplayPackKind(tag->pack.toStdString(), tag->kind.toStdString(), def) && def)
                        isLevel = mods::isDisplayPackHologram(*def);
                    else
                        isLevel = kinds.value(tag->pack + QLatin1Char(':') + tag->kind, kinds.value(tag->kind, false));
                } else {
                    isLevel = kinds.value(tag->kind, false);
                }
            }
            face = faceOfPacked(t.id, game.pack(t.part), *tag, isLevel, &why);
        }
        if (face)
            d.faces.append(*face);
        else if (!why.isEmpty() && d.refused.size() < kMostRefused) // none for a part that is left out of the ship
            d.refused.append({t.id, t.group, why});
    }
    return d;
}

DesignBook::DesignBook(const Binding& game, const Kinds& kinds) : m_game(game), m_calls(game), m_kinds(kinds)
{
    m_clock.start();
}

const Design& DesignBook::of(const DaSc* ship, bool* fresh)
{
    *fresh = false;
    if (m_ships.size() > kMostKept)
        m_ships.clear();
    if (m_read.size() > kMostKept)
        m_read.clear();
    Ship& known = m_ships[readAt<uint32_t>(ship, m_game.at().atomId)];
    const uint32_t design = m_calls.id(ship);
    const qint64 now = m_clock.elapsed();
    if (known.design == design && now < known.lookAgain) {
        const auto it = m_read.constFind(known.key);
        if (it != m_read.constEnd())
            return *it;
        if (!known.key) {
            m_none.id = design;
            return m_none;
        }
    }
    known.design = design;
    known.key = 0;
    int parts = 0;
    {
        const HeldDesign held(m_calls, ship);
        parts = held.parts() ? held.parts()->size() : 0;
    }
    known.lookAgain = now + (parts ? kLookAgainMs : kLookSoonMs);
    if (!parts) {
        m_none.id = design;
        return m_none;
    }
    // A design in a studio has no id of its own, so what was read of one says nothing of the next: it is read again each time.
    known.key = uint64_t(design) << 32 | uint32_t(parts);
    auto it = m_read.find(known.key);
    if (it == m_read.end() || !design) {
        const bool isNew = it == m_read.end();
        const int refused = isNew ? 0 : it->refused.size();
        it = m_read.insert(known.key, readDesign(m_calls, ship, m_kinds));
        *fresh = isNew || it->refused.size() != refused;
    }
    return *it;
}

} // namespace ship

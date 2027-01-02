// SPDX-License-Identifier: MIT
#include "world_nav.h"

#include "building.h"
#include "calls.h"
#include "core/binding.h"
#include "design.h"
#include "names.h"
#include "ship.h"

#include <QDateTime>
#include <QList>
#include <QMutexLocker>
#include <QPair>
#include <QReadLocker>
#include <QReadWriteLock>
#include <QStringList>
#include <QVector>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>

namespace game {

namespace {

constexpr uint32_t kMaxWalkItems = 512;
constexpr uint32_t kMaxBuildings = 256;
constexpr uint32_t kMaxRoads = 1024;
constexpr uint32_t kMaxFences = 1024;
constexpr int kMaxSpeciesDnaCache = 256;
constexpr int kDhDnaRawSize = 24;
constexpr int kDhDnaKeySize = kDhDnaRawSize + 4; // 4-byte BE QDataStream length prefix + 24-byte DhDNA_
constexpr float kMaxPlatformSnapDistFt = 25.f;

constexpr uint32_t kIidStreetLight = 13u;
constexpr uint32_t kIidBaseHeadquarters = 28u;
constexpr uint32_t kIidCapitol = 123u;
constexpr uint32_t kIidFence = 131u;

bool isStreetFurniture(uint32_t iid)
{
    return iid == kIidStreetLight || iid == kIidFence;
}

// Aerial, sea and ground platform (data/economy/dbindustry.h:56-58).
bool isPlatformIndustry(uint32_t iid)
{
    return iid >= 36u && iid <= 38u;
}

// Military INDUSTRYID values verified from OpenShores dbindustry.h.
bool isMilitaryIndustry(uint32_t iid)
{
    switch (iid) {
    case 10:  // IID_BaseFlag
    case 11:  // IID_BaseWeapon
    case 12:  // IID_BaseShield
    case 18:  // IID_BaseMarineBarracks
    case 19:  // IID_BaseGuardPost
    case 27:  // IID_BaseBarracks
    case 28:  // IID_BaseHeadquarters
    case 29:  // IID_BaseRadar
    case 128: // IID_BaseGuardTower
    case 134: // IID_BaseAirTerminal
    case 135: // IID_BaseMotorPool
    case 136: // IID_BaseDock
    case 139: // IID_BaseAcademy
        return true;
    default:
        return false;
    }
}

void transformPointColMajor(const double m[16], const float in[3], float out[3])
{
    const double x = double(in[0]);
    const double y = double(in[1]);
    const double z = double(in[2]);
    const double ox = m[0] * x + m[4] * y + m[8] * z + m[12];
    const double oy = m[1] * x + m[5] * y + m[9] * z + m[13];
    const double oz = m[2] * x + m[6] * y + m[10] * z + m[14];
    out[0] = std::isfinite(ox) ? float(ox) : 0.f;
    out[1] = std::isfinite(oy) ? float(oy) : 0.f;
    out[2] = std::isfinite(oz) ? float(oz) : 0.f;
}

template <class T> uint32_t copyStride(const QVector<T>& items, uint32_t cap, T* out, uint32_t stride, uint32_t most)
{
    const uint32_t total = std::min(uint32_t(items.size()), cap);
    if (out && stride > 0) {
        const uint32_t n = std::min(total, most);
        const size_t bytes = std::min<size_t>(stride, sizeof(T));
        for (uint32_t i = 0; i < n; ++i)
            std::memcpy(reinterpret_cast<char*>(out) + size_t(i) * stride, &items[int(i)], bytes);
    }
    return total;
}

void copySingleSized(void* dst, uint32_t dstSize, const void* src, uint32_t srcSize)
{
    if (!dst || !src || dstSize < sizeof(uint32_t))
        return;
    const uint32_t n = std::min(dstSize, srcSize);
    std::memcpy(dst, src, n);
    std::memcpy(dst, &n, sizeof(uint32_t));
}

int surfacePriority(uint32_t kind)
{
    switch (kind) {
    case OSM_SURFACE_PLATFORM: return 0;
    case OSM_SURFACE_ROAD_NET:
    case OSM_SURFACE_BRIDGE:
    case OSM_SURFACE_TUNNEL: return 1;
    case OSM_SURFACE_PAVEMENT:
    case OSM_SURFACE_TERRAIN:
    case OSM_SURFACE_SEA_FLOOR:
    default: return 2;
    }
}

struct QStringSret
{
    alignas(QString) uint8_t storage[sizeof(QString)] = {};
    QString take()
    {
        const QString* s = reinterpret_cast<const QString*>(storage);
        QString copy(*s);
        s->~QString();
        return copy;
    }
    QString* ptr() { return reinterpret_cast<QString*>(storage); }
};

bool readMatrixLocked(const void* atom, const Offsets& at, double out[16])
{
    if (!atom || !at.atomPosLock || !at.atomPosMatrix)
        return false;
    auto* lock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(atom) + at.atomPosLock));
    {
        QReadLocker locker(lock);
        std::memcpy(out, static_cast<const char*>(atom) + at.atomPosMatrix, 16 * sizeof(double));
    }
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(out[i]))
            return false;
    }
    return true;
}

template <class Fn, class LLF> QPointF invokeWindAt(Fn fn, const void* world, const LLF* llf)
{
    QPointF out;
    if (!fn || !world || !llf)
        return out;
#ifdef _WIN32
    fn(&out, world, llf);
#else
    out = fn(world, llf);
#endif
    return out;
}

// From a place to a box that lies in the world by `m`, 0 inside it.
double distanceToBox(const double m[16], const float low[3], const float high[3], const double place[3])
{
    const double d[3] = {place[0] - m[12], place[1] - m[13], place[2] - m[14]};
    double sum = 0.0;
    for (int i = 0; i < 3; ++i) {
        const double v = m[4 * i] * d[0] + m[4 * i + 1] * d[1] + m[4 * i + 2] * d[2];
        const double off = std::max(0.0, std::max(double(low[i]) - v, v - double(high[i])));
        sum += off * off;
    }
    return std::sqrt(sum);
}

// Cuts a list of road or fence segments to the `cap` nearest.
template <class T> void keepNearest(QVector<T>* items, uint32_t cap, const double place[3])
{
    if (uint32_t(items->size()) <= cap)
        return;
    const auto dist2 = [place](const T& s) {
        double along = 0.0, len2 = 0.0, d[3], v[3];
        for (int i = 0; i < 3; ++i) {
            v[i] = double(s.end_xyz[i]) - double(s.start_xyz[i]);
            d[i] = place[i] - double(s.start_xyz[i]);
            along += v[i] * d[i];
            len2 += v[i] * v[i];
        }
        const double t = len2 > 0.0 ? std::min(1.0, std::max(0.0, along / len2)) : 0.0;
        double sum = 0.0;
        for (int i = 0; i < 3; ++i)
            sum += (d[i] - t * v[i]) * (d[i] - t * v[i]);
        return sum;
    };
    QVector<QPair<double, int>> order;
    order.reserve(items->size());
    for (int i = 0; i < items->size(); ++i)
        order.append({dist2(items->at(i)), i});
    std::nth_element(order.begin(), order.begin() + int(cap), order.end());
    order.resize(int(cap));
    std::sort(order.begin(), order.end(), [](const QPair<double, int>& a, const QPair<double, int>& b) { return a.second < b.second; });
    QVector<T> kept;
    kept.reserve(int(cap));
    for (const QPair<double, int>& o : qAsConst(order))
        kept.append(items->at(o.second));
    *items = kept;
}

} // namespace

uint32_t spotKindForPart(int partType)
{
    if ((partType >= 20 && partType <= 39) || partType == 57) // a station, a console, a turret
        return OSM_SPOT_STATION;
    switch (partType) {
    case 46: // Part_Berth*, in the order of the game's own list
    case 47:
    case 48:
    case 49:
    case 50: return OSM_SPOT_BERTH;
    case 51: return OSM_SPOT_GAME_TABLE;
    case 42: return OSM_SPOT_TROOP_POST;
    case 83: return OSM_SPOT_CITIZEN_POST;
    case 84: return OSM_SPOT_LIVESTOCK_POST;
    case 85: return OSM_SPOT_PARKING_SPOT;
    case 86: return OSM_SPOT_STATION_DESIGNER;
    case 43: // parking for ground, space, water and rocket vehicles, their launchers and landing systems, a vehicle
    case 44:
    case 45:
    case 62:
    case 76:
    case 78:
    case 93: return OSM_SPOT_VEHICLE_BAY;
    case 92: return OSM_SPOT_ITEM;
    default: return OSM_SPOT_GENERIC;
    }
}

OsmWalkSpot makeSpotForPart(uint32_t spotId, uint32_t partType, uint32_t roomId, const std::array<float, 3>& pos,
                            const std::array<float, 3>& facing, uint32_t partId)
{
    OsmWalkSpot sp = {};
    sp.spot_id = spotId;
    sp.spot_kind = spotKindForPart(int(partType));
    sp.berth_type = sp.spot_kind == OSM_SPOT_BERTH ? partType : 0u;
    sp.posture = sp.spot_kind == OSM_SPOT_GAME_TABLE ? 1u : 0u;
    sp.room_id = roomId;
    sp.part_id = partId;
    std::copy(pos.begin(), pos.end(), sp.pos);
    std::copy(facing.begin(), facing.end(), sp.facing);
    sp.gravity_up[2] = 1.f;
    return sp;
}

double WorldShape::altitudeMsl(const double p[3]) const
{
    switch (kind) {
    case 1u:
    case 3u: return std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]) - radius;
    case 2u: return radius - std::hypot(p[0], radius - p[2]);
    default: return p[2];
    }
}

void WorldShape::compass(const double p[3], double north[3], double east[3], double up[3]) const
{
    const auto set = [](double v[3], double x, double y, double z) { v[0] = x; v[1] = y; v[2] = z; };
    set(east, 1, 0, 0);
    set(north, 0, 1, 0);
    set(up, 0, 0, 1);
    if (kind == 1u || kind == 3u) {
        const double len = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
        if (!(len > 0.0))
            return;
        set(up, p[0] / len, p[1] / len, p[2] / len);
        // The game's own compass has no east at a pole and, on a gas giant, a north that leaves the ground
        // (daworldgasgiant.cpp:3868).
        const double flat = std::hypot(p[0], p[1]);
        if (flat > 1e-6 * len)
            set(east, -p[1] / flat, p[0] / flat, 0);
        set(north, up[1] * east[2] - up[2] * east[1], up[2] * east[0] - up[0] * east[2], up[0] * east[1] - up[1] * east[0]);
    } else if (kind == 2u) {
        const double dz = radius - p[2];
        const double len = std::hypot(p[0], dz);
        if (!(len > 0.0))
            return;
        set(up, -p[0] / len, 0, dz / len);
        set(east, dz / len, 0, p[0] / len);
    }
}

WorldShape worldShapeOf(const void* world, uint32_t kind, LocOfLLFn sphereLocOfLL, LocOfLLFn ringLocOfLL)
{
    WorldShape shape;
    ship::Point p = {};
    if (kind == 2u && ringLocOfLL) {
        // Halfway to the section's end, at sea level: the circle through the origin and this place.
        const WorldNav::AuGlobeLL side{0.0, 1.5707963267948966};
        ringLocOfLL(&p, world, &side);
        if (p.z > 1e-3) {
            shape.radius = (p.x * p.x + p.z * p.z) / (2.0 * p.z);
            const double q = std::atan2(std::fabs(p.x), shape.radius - p.z);
            if (q > 1e-6)
                shape.ringSections = std::max(1, int(std::lround(3.14159265358979323846 / (2.0 * q))));
        }
    } else if ((kind == 1u || kind == 3u) && sphereLocOfLL) {
        const WorldNav::AuGlobeLL origin{0.0, 0.0};
        sphereLocOfLL(&p, world, &origin);
        shape.radius = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
    }
    if (std::isfinite(shape.radius) && shape.radius > 1.0)
        shape.kind = kind;
    else {
        shape.radius = 0.0;
        shape.ringSections = 0;
    }
    return shape;
}
void WorldNav::bind(const Binding& game)
{
    Game g;
    const auto take = [&game](auto& to, const char* name) { to = reinterpret_cast<std::decay_t<decltype(to)>>(game.fn(name)); };
    g.bound = game.build() != nullptr;
    g.at = game.at();
    g.bdVtbl = game.table(names::kBdTable);
    g.scVtbl = game.table(game::kScTable);
    g.npcVtbl = game.table(names::kNpcTable);
    g.globeVtbl = game.table(names::kWorldGlobeTable);
    g.ringVtbl = game.table(names::kWorldRingSectionTable);
    g.gasVtbl = game.table(names::kWorldGasGiantTable);
    g.meshTypeSlot = game.slotOf(names::kMeshTable, names::kMeshType);
    g.meshExtentsSlot = game.slotOf(names::kMeshTable, names::kMeshExtents);
    g.geoTypeSlot = game.slotOf(names::kGeoRoadTable, names::kGeoRoadType);

    take(g.empireId, names::kEmpireId);
    take(g.enclosureContaining, names::kWorldEnclosureContaining);
    take(g.listSubatoms, names::kListSubatoms);
    take(g.atomParent, names::kAtomParent);
    take(g.findEnvironment, names::kFindEnvironmentAtom);
    take(g.findIdRecursive, names::kFindIdRecursive);
    take(g.findStar, names::kAtomFindStar);
    take(g.envTransform, names::kEnvTransform);
    take(g.findRingRefSection, names::kStarFindRingRefSection);
    take(g.ringCalcAngleOfRotation, names::kRingCalcAngleOfRotation);
    g.auGlobalPtr = reinterpret_cast<const void* const*>(game.fn(names::kAuGlobalPtr));
    take(g.worldSceneRenderParams, names::kWorldSceneRenderParameters);

    take(g.scLockDesign, game::kLockDesign);
    take(g.scUnlockDesign, game::kUnlockDesign);
    take(g.scDesignId, game::kDesignId);
    take(g.scDesignParts, game::kDesignParts);
    take(g.partPack, game::kPartPack);
    take(g.scPartsOldPlan, names::kScPartsOldPlan);
    take(g.scPartsRoomVoidIsSunlit, names::kScPartsRoomVoidIsSunlit);
    take(g.scPartsRoomLightId, names::kScPartsRoomLightId);
    take(g.oldPlanRoomName, names::kOldPlanRoomName);
    take(g.oldPlanRoomAccess, names::kOldPlanRoomAccess);
    take(g.oldPlanHullExtents, names::kOldPlanHullExtents);
    take(g.oldPlanModelRoomIdAt, names::kOldPlanModelRoomIdAt);
    take(g.oldPlanRoomIsSunlit, names::kScOldPlanRoomIsSunlit);
    take(g.oldPlanRoomLight, names::kScOldPlanRoomLight);
    take(g.scPartsRoomVoidContainingLoc, names::kScPartsRoomVoidContainingLoc);
    take(g.scFloorHt, names::kScFloorHt);
    take(g.scIsPathBlocked, names::kScIsPathBlocked);

    take(g.nlClientChoices, names::kNameListClientChoices);
    take(g.nlChoicesDtor, names::kNameListChoicesDtor);
    take(g.nlChoicesResolve, names::kNameListChoicesResolve);
    take(g.nlRefDtor, names::kNameListRefDtor);
    take(g.nlRefList, names::kNameListRefList);
    take(g.nlPersonName, names::kNameListPersonName);
    take(g.nlClassic, names::kNameListClassic);

    take(g.bdLockDesign, names::kBdLockDesign);
    take(g.bdUnlockDesign, names::kBdUnlockDesign);
    take(g.bdDesignClosestEntrance, names::kBdDesignClosestEntrance);
    take(g.bdCityName, names::kBdCityName);
    take(g.bdResidentSpecies, names::kBdResidentSpecies);
    take(g.creatureSpecies, names::kCreatureSpecies);
    take(g.speciesName, names::kSpeciesName);
    take(g.speciesNameOrDesc, names::kSpeciesNameOrDesc);
    take(g.speciesDestroy, names::kSpeciesDestroy);
    take(g.bdPopulation, names::kBdPopulation);
    take(g.bdDesignId, names::kBdDesignId);
    take(g.bdIsMilitary, names::kBdIsMilitary);
    take(g.bdIsPlatform, names::kBdIsPlatform);
    take(g.bdFenceSegments, names::kBdFenceSegments);
    take(g.bdFloorHt, names::kBdFloorHt);

    take(g.globeQuerySunlight, names::kGlobeQuerySunlight);
    take(g.globeWindAt, names::kGlobeWindAt);
    take(g.globeWeatherAt, names::kGlobeWeatherAt);
    take(g.globeWxProfile, names::kGlobeWxProfile);
    take(g.ringQuerySunlight, names::kRingQuerySunlight);
    take(g.ringWindAt, names::kRingWindAt);
    take(g.ringWeatherAt, names::kRingWeatherAt);
    take(g.ringWxProfile, names::kRingWxProfile);
    take(g.gasQuerySunlight, names::kGasGiantQuerySunlight);
    take(g.globeBreathable, names::kGlobeBreathable);
    take(g.ringBreathable, names::kRingBreathable);
    take(g.globeWater, names::kGlobeHydrographics);
    take(g.ringWater, names::kRingHydrographics);
    take(g.setRoadRef, names::kWorldSetRoadRef);
    take(g.roadRef, names::kWorldRoadRef);
    take(g.wxProfileCondition, names::kWxProfileCondition);
    take(g.wxHazardAt, names::kWxHazardAt);
    take(g.sphereLocOfLL, names::kSphereLocOfLL);
    take(g.sphereLLOfLoc, names::kSphereLLOfLoc);
    take(g.sphereSurfaceAltMsl, names::kSphereSurfaceAltitudeMSL);
    take(g.ringLocOfLL, names::kRingLocOfLL);
    take(g.ringLLOfLoc, names::kRingLLOfLoc);
    take(g.ringSurfaceAltMsl, names::kRingSurfaceAltitudeMSL);
    take(g.worldTerrainAltMslPave, names::kWorldTerrainAltitudeMSLPave);
    take(g.worldRoadNetSurfaceAt, names::kWorldRoadNetSurfaceAt);
    take(g.worldRoadNetTubeFloorAt, names::kWorldRoadNetTubeFloorAt);

    QMutexLocker locker(&m_lock);
    m_game = g;
}

void WorldNav::setGameForTest(const Game& game)
{
    QMutexLocker locker(&m_lock);
    m_game = game;
}

void WorldNav::setBuildings(Buildings* buildings)
{
    QMutexLocker locker(&m_lock);
    m_buildings = buildings;
}

void WorldNav::setShips(const ship::Ships* ships)
{
    QMutexLocker locker(&m_lock);
    m_ships = ships;
}

void WorldNav::setFrameContext(const void* matrices, const void* sceneAtom)
{
    const uint32_t empire = sceneAtom && m_game.empireId ? m_game.empireId(sceneAtom) : 0u;
    QMutexLocker locker(&m_lock);
    m_matrices = matrices;
    m_sceneAtom = sceneAtom;
    if (sceneAtom && m_game.empireId)
        m_playerEmpireId = empire;
}

uint32_t WorldNav::kindOf(const void* atom) const
{
    if (!atom)
        return 0u;
    const quintptr table = *static_cast<const quintptr*>(atom);
    if (!table)
        return 0u;
    return table == m_game.globeVtbl ? 1u : table == m_game.ringVtbl ? 2u : table == m_game.gasVtbl ? 3u : 0u;
}

const void* WorldNav::worldAround(const void* atom) const
{
    const void* cur = atom;
    for (int hop = 0; hop < 8 && cur; ++hop) {
        if (kindOf(cur) != 0u)
            return cur;
        cur = m_game.atomParent ? m_game.atomParent(cur) : nullptr;
    }
    return nullptr;
}

bool WorldNav::isLive(const void* root, const void* atom, uint32_t atomId) const
{
    return root && atom && atomId != 0u && m_game.findIdRecursive && m_game.findIdRecursive(root, &atomId) == atom;
}

qint64 WorldNav::coordinatedMsecs() const
{
    qint64 ms = QDateTime::currentMSecsSinceEpoch();
    if (m_game.auGlobalPtr && m_game.at.auGlobalServerSkew) {
        const void* au = *m_game.auGlobalPtr;
        if (au)
            ms += ship::readAt<qint64>(au, m_game.at.auGlobalServerSkew);
    }
    return ms;
}

float WorldNav::utcSecondsOfDay(qint64 coordMs)
{
    constexpr qint64 kDayMs = 86400000LL;
    qint64 rem = coordMs % kDayMs;
    if (rem < 0)
        rem += kDayMs;
    const float sec = float(double(rem) / 1000.0);
    return sec > 0.f ? sec : 0.001f;
}

QByteArray WorldNav::extractDhDnaFromSpeciesKey(const QByteArray& speciesKey)
{
    // Verified in OpenShoresMain dhdna.cpp:1458-1466 and OpenShores 2.0.9.6 DhDNA::FromSpecies (size == 0x1c == 24 + 4).
    if (speciesKey.size() != kDhDnaKeySize)
        return QByteArray();
    const auto* raw = reinterpret_cast<const unsigned char*>(speciesKey.constData());
    const uint32_t beLen = (uint32_t(raw[0]) << 24) | (uint32_t(raw[1]) << 16) |
                           (uint32_t(raw[2]) << 8) | uint32_t(raw[3]);
    if (beLen != uint32_t(kDhDnaRawSize))
        return QByteArray();
    return speciesKey.mid(4, kDhDnaRawSize);
}

QString WorldNav::formatResidentSpeciesWeights(const QVector<QPair<QString, uint32_t>>& counts)
{
    constexpr int kMaxBytes = int(sizeof(OsmCityInfo::resident_species)) - 1; // 63 bytes + NUL
    QHash<QString, uint64_t> merged;
    for (const auto& entry : counts) {
        const QString name = entry.first.trimmed();
        if (name.isEmpty())
            continue;
        merged[name] += uint64_t(entry.second);
    }
    if (merged.isEmpty())
        return QString();

    struct Item
    {
        QString name;
        uint64_t count = 0;
        int pct = 0;
        double rem = 0.0;
    };
    QVector<Item> items;
    items.reserve(merged.size());
    uint64_t total = 0;
    for (auto it = merged.constBegin(); it != merged.constEnd(); ++it) {
        items.append({it.key(), it.value(), 0, 0.0});
        total += it.value();
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        if (a.count != b.count)
            return a.count > b.count;
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });

    auto truncateUtf8 = [](const QString& s, int maxBytes) -> QString {
        if (s.toUtf8().size() <= maxBytes)
            return s;
        QString out;
        int bytes = 0;
        for (int i = 0; i < s.size(); ++i) {
            const QString ch = s.mid(i, 1);
            const int cb = ch.toUtf8().size();
            if (bytes + cb > maxBytes)
                break;
            out.append(ch);
            bytes += cb;
        }
        return out;
    };

    if (items.size() == 1)
        return truncateUtf8(items[0].name, kMaxBytes);

    // Assign percentage weights in [1, 99] using largest-remainder when counts sum > 0.
    if (total > 0 && items.size() < 100) {
        int pctSum = 0;
        for (Item& it : items) {
            const double exact = (double(it.count) * 100.0) / double(total);
            const int base = std::max(1, std::min(99, int(std::floor(exact))));
            it.pct = base;
            it.rem = exact - double(base);
            pctSum += base;
        }
        while (pctSum < 100) {
            int best = -1;
            for (int i = 0; i < items.size(); ++i) {
                if (items[i].pct >= 99)
                    continue;
                if (best < 0 || items[i].rem > items[best].rem)
                    best = i;
            }
            if (best < 0)
                break;
            ++items[best].pct;
            items[best].rem -= 1.0;
            ++pctSum;
        }
        while (pctSum > 100) {
            int worst = -1;
            for (int i = 0; i < items.size(); ++i) {
                if (items[i].pct <= 1)
                    continue;
                if (worst < 0 || items[i].rem < items[worst].rem)
                    worst = i;
            }
            if (worst < 0)
                break;
            --items[worst].pct;
            items[worst].rem += 1.0;
            --pctSum;
        }

        QString weighted;
        int weightedBytes = 0;
        bool allFit = true;
        for (int i = 0; i < items.size(); ++i) {
            const QString piece = QStringLiteral("%1=%2").arg(items[i].name).arg(items[i].pct);
            const int pieceBytes = piece.toUtf8().size() + (i > 0 ? 1 : 0);
            if (weightedBytes + pieceBytes > kMaxBytes) {
                allFit = false;
                break;
            }
            if (i > 0)
                weighted.append(QLatin1Char(';'));
            weighted.append(piece);
            weightedBytes += pieceBytes;
        }
        if (allFit)
            return weighted;
    }

    // Fallback: unweighted names, keeping as many top species as fit without splitting a name mid-word.
    QString plain;
    int plainBytes = 0;
    for (int i = 0; i < items.size(); ++i) {
        const int pieceBytes = items[i].name.toUtf8().size() + (i > 0 ? 1 : 0);
        if (plainBytes + pieceBytes > kMaxBytes) {
            if (i == 0)
                return truncateUtf8(items[0].name, kMaxBytes);
            break;
        }
        if (i > 0)
            plain.append(QLatin1Char(';'));
        plain.append(items[i].name);
        plainBytes += pieceBytes;
    }
    return plain;
}

QString WorldNav::applyCrewSpeciesToRoster(QVector<OsmRosterEntry>* roster,
                                           const QVector<QPair<uint32_t, QString>>& npcAtomSpecies)
{
    QHash<QString, uint32_t> speciesCounts;
    QHash<uint32_t, QString> atomIdToSpecies;
    for (const auto& entry : npcAtomSpecies) {
        const QString spName = entry.second.trimmed();
        if (spName.isEmpty())
            continue;
        speciesCounts[spName] += 1u;
        if (entry.first != 0u)
            atomIdToSpecies.insert(entry.first, spName);
    }
    if (roster) {
        for (OsmRosterEntry& r : *roster) {
            if (r.occ_id == 0u)
                continue;
            const auto it = atomIdToSpecies.constFind(r.occ_id);
            if (it != atomIdToSpecies.constEnd())
                ship::putText(r.species_key, *it);
        }
    }
    QVector<QPair<QString, uint32_t>> pairs;
    pairs.reserve(speciesCounts.size());
    for (auto it = speciesCounts.constBegin(); it != speciesCounts.constEnd(); ++it)
        pairs.append({it.key(), it.value()});
    return formatResidentSpeciesWeights(pairs);
}

void WorldNav::computeSunState(const WorldShape& shape, const double player[3], const double worldEnvMat[16],
                               const double starEnvMat[16], double ringRotationRad, float* sunElevRadOut, float* sunPhaseOut)
{
    if (sunElevRadOut)
        *sunElevRadOut = 0.f;
    if (sunPhaseOut)
        *sunPhaseOut = 0.f;
    if (!player || !worldEnvMat || !starEnvMat || shape.kind == 0u)
        return;

    constexpr double kPi = 3.14159265358979323846;
    const double dx = starEnvMat[12] - worldEnvMat[12];
    const double dy = starEnvMat[13] - worldEnvMat[13];
    const double dz = starEnvMat[14] - worldEnvMat[14];
    const double sunLocal[3] = {
        worldEnvMat[0] * dx + worldEnvMat[1] * dy + worldEnvMat[2] * dz,
        worldEnvMat[4] * dx + worldEnvMat[5] * dy + worldEnvMat[6] * dz,
        worldEnvMat[8] * dx + worldEnvMat[9] * dy + worldEnvMat[10] * dz,
    };
    if (!std::isfinite(sunLocal[0]) || !std::isfinite(sunLocal[1]) || !std::isfinite(sunLocal[2]))
        return;

    if (shape.kind == 2u) {
        if (shape.ringSections <= 0 || !std::isfinite(ringRotationRad))
            return;
        // Shadow panel modulation matches DaWorldRingSection::QuerySunlight / DaWorldLL::ComputeSunLight
        // (daworldringsection.cpp:6311-6314, daworldll.cpp:4824-4835).
        const auto unprojVec = [worldEnvMat](const double v[3], double out[3]) {
            out[0] = worldEnvMat[0] * v[0] + worldEnvMat[1] * v[1] + worldEnvMat[2] * v[2];
            out[1] = worldEnvMat[4] * v[0] + worldEnvMat[5] * v[1] + worldEnvMat[6] * v[2];
            out[2] = worldEnvMat[8] * v[0] + worldEnvMat[9] * v[1] + worldEnvMat[10] * v[2];
        };
        double xvec[3], yvec[3];
        unprojVec(starEnvMat + 0, xvec);
        unprojVec(starEnvMat + 4, yvec);
        const double ps[3] = {player[0] - sunLocal[0], player[1] - sunLocal[1], player[2] - sunLocal[2]};
        const double sunx = ps[0] * xvec[0] + ps[1] * xvec[1] + ps[2] * xvec[2];
        const double suny = ps[0] * yvec[0] + ps[1] * yvec[1] + ps[2] * yvec[2];
        const double orgx = -(sunLocal[0] * xvec[0] + sunLocal[1] * xvec[1] + sunLocal[2] * xvec[2]);
        const double orgy = -(sunLocal[0] * yvec[0] + sunLocal[1] * yvec[1] + sunLocal[2] * yvec[2]);
        if (!(std::hypot(sunx, suny) > 1e-6) || !(std::hypot(orgx, orgy) > 1e-6))
            return;
        const double sectionAngle = (2.0 * kPi) / double(shape.ringSections);
        const double shadowAngle = ringRotationRad + std::atan2(orgy, orgx) + sectionAngle * 0.25;
        const double theta = (std::atan2(suny, sunx) - shadowAngle) * double(shape.ringSections);
        if (sunElevRadOut)
            *sunElevRadOut = float(std::asin(std::clamp(std::sin(theta), -1.0, 1.0)));
        if (sunPhaseOut) {
            double phase = std::fmod(0.75 - theta / (2.0 * kPi), 1.0);
            if (phase < 0.0)
                phase += 1.0;
            *sunPhaseOut = float(phase < 1e-3 ? 1e-3 : phase);
        }
        return;
    }

    const double toSun[3] = {sunLocal[0] - player[0], sunLocal[1] - player[1], sunLocal[2] - player[2]};
    const double len = std::sqrt(toSun[0] * toSun[0] + toSun[1] * toSun[1] + toSun[2] * toSun[2]);
    if (!(len > 1e-6))
        return;
    const double dir[3] = {toSun[0] / len, toSun[1] / len, toSun[2] / len};
    double north[3], east[3], up[3];
    shape.compass(player, north, east, up);
    const double dUp = dir[0] * up[0] + dir[1] * up[1] + dir[2] * up[2];
    const double dEast = dir[0] * east[0] + dir[1] * east[1] + dir[2] * east[2];
    if (sunElevRadOut)
        *sunElevRadOut = float(std::asin(std::clamp(dUp, -1.0, 1.0)));
    if (sunPhaseOut && std::hypot(dEast, dUp) > 1e-6) {
        double phase = std::fmod(0.5 + std::atan2(-dEast, dUp) / (2.0 * kPi), 1.0);
        if (phase < 0.0)
            phase += 1.0;
        *sunPhaseOut = float(phase < 1e-3 ? 1e-3 : phase);
    }
}

bool WorldNav::playerPlace(const void* sceneAtom, const void* world, double out[3]) const
{
    double p[3] = {0, 0, 0};
    const void* cur = sceneAtom;
    for (int hop = 0; hop < 8 && cur && m_game.atomParent; ++hop) {
        if (cur == world) {
            std::memcpy(out, p, sizeof p);
            return hop > 0;
        }
        double m[16];
        if (!readMatrixLocked(cur, m_game.at, m))
            return false;
        const double q[3] = {p[0], p[1], p[2]};
        for (int i = 0; i < 3; ++i)
            p[i] = m[i] * q[0] + m[4 + i] * q[1] + m[8 + i] * q[2] + m[12 + i];
        cur = m_game.atomParent(cur);
    }
    return false;
}

void WorldNav::extractOldPlan(const OldPlanInput& input, QVector<OsmWalkRoom>* roomsOut, QVector<OsmWalkEdge>* edgesOut)
{
    if (roomsOut) {
        roomsOut->clear();
        const int n = std::min<int>(input.rooms.size(), int(kMaxWalkItems));
        roomsOut->reserve(n);
        for (int i = 0; i < n; ++i) {
            const OldPlanRoomInput& src = input.rooms[i];
            OsmWalkRoom r = {};
            r.room_id = kOldPlanRoomIdBase + uint32_t(i);
            ship::putText(r.name, src.name.isEmpty() ? QStringLiteral("Deck Room %1").arg(i) : src.name);
            r.room_type = 94u; // Part_OldPlan synthetic room
            r.access = src.access;
            r.gravity_type = 1u;
            r.gravity_up[2] = 1.f;
            r.air = 1.f;
            r.light_state = src.lightState;
            r.sunlit = src.sunlit ? 1u : 0u;
            std::copy(src.bboxMin.begin(), src.bboxMin.end(), r.bbox_min);
            std::copy(src.bboxMax.begin(), src.bboxMax.end(), r.bbox_max);
            roomsOut->append(r);
        }
    }
    if (edgesOut) {
        edgesOut->clear();
        const int roomCount = input.rooms.size();
        const int n = std::min<int>(input.edges.size(), int(kMaxWalkItems));
        edgesOut->reserve(n);
        for (int i = 0; i < n; ++i) {
            const OldPlanEdgeInput& src = input.edges[i];
            if (src.fromRoomIndex < 0 || src.fromRoomIndex >= roomCount || src.toRoomIndex < 0 || src.toRoomIndex >= roomCount)
                continue;
            OsmWalkEdge e = {};
            e.edge_id = uint32_t(i + 1);
            e.edge_kind = uint32_t(OSM_EDGE_WALK);
            e.from_room = kOldPlanRoomIdBase + uint32_t(src.fromRoomIndex);
            e.to_room = kOldPlanRoomIdBase + uint32_t(src.toRoomIndex);
            std::copy(src.p0.begin(), src.p0.end(), e.p0);
            std::copy(src.p1.begin(), src.p1.end(), e.p1);
            e.open = src.open ? 1u : 0u;
            e.locked = src.locked ? 1u : 0u;
            e.gravity_up[2] = 1.f;
            edgesOut->append(e);
        }
    }
}

uint32_t WorldNav::classifySettlement(uint32_t capitolId, uint32_t primaryIndustryId, bool hasAnyMilitaryBase)
{
    if (capitolId != 0)
        return OSM_SETTLEMENT_CITY;
    if (hasAnyMilitaryBase || isMilitaryIndustry(primaryIndustryId))
        return OSM_SETTLEMENT_MILITARY_BASE;
    return OSM_SETTLEMENT_OUTPOST;
}

bool WorldNav::canAccessShipWalk(bool isAboard, uint32_t playerEmpireId, uint32_t shipEmpireId, bool isOpenAccess)
{
    if (isAboard || isOpenAccess)
        return true;
    return playerEmpireId != 0 && shipEmpireId == playerEmpireId;
}

void WorldNav::buildCityInfo(const CitySnapshot& snap, uint32_t playerEmpireId, OsmCityInfo* out)
{
    if (!out)
        return;
    const uint32_t callerSize = out->size;
    OsmCityInfo info = {};
    info.size = sizeof(OsmCityInfo);
    info.settlement_kind = classifySettlement(snap.capitolId, snap.primaryIndustryId, snap.hasAnyMilitaryBase);
    info.capitol_id = snap.capitolId;
    info.empire_id = snap.empireId;
    ship::putText(info.name, snap.name);
    ship::putText(info.resident_species, snap.residentSpecies);
    info.residents = snap.residents;
    info.employed = snap.employed;
    // Anti-cheat gate: foreign empire morale is never leaked.
    if (playerEmpireId != 0 && snap.empireId == playerEmpireId) {
        info.has_morale = 1u;
        info.morale_x100 = std::isfinite(snap.moraleX100) ? snap.moraleX100 : 0.f;
    } else {
        info.has_morale = 0u;
        info.morale_x100 = 0.f;
    }
    info.has_air = snap.hasAir ? 1u : 0u;
    info.power_short = snap.powerShort ? 1u : 0u;
    info.sun_elev_rad = std::isfinite(snap.sunElevRad) ? snap.sunElevRad : 0.f;
    info.sun_level = std::isfinite(snap.sunLevel) ? snap.sunLevel : 1.f;
    // Null-safe async m_Wx fallback: clear/calm, zero wind when weather has not arrived.
    if (snap.hasWeather) {
        info.wx_condition = snap.wxCondition;
        info.hazard_kind = snap.hazardKind;
        info.wind_fps[0] = std::isfinite(snap.windFps[0]) ? snap.windFps[0] : 0.f;
        info.wind_fps[1] = std::isfinite(snap.windFps[1]) ? snap.windFps[1] : 0.f;
        info.wind_fps[2] = std::isfinite(snap.windFps[2]) ? snap.windFps[2] : 0.f;
    }
    info.flags = snap.flags;
    copySingleSized(out, callerSize, &info, sizeof(info));
}

void WorldNav::buildBuildingInfo(const BuildingSnapshot& snap, OsmBuildingInfo* out)
{
    if (!out)
        return;
    OsmBuildingInfo bi = {};
    bi.handle = snap.handle;
    bi.industry_type = snap.industryType;
    bi.capitol_id = snap.capitolId;
    bi.empire_id = snap.empireId;
    bi.platform_id = snap.platformId;
    bi.enclosure_id = snap.enclosureId;
    bi.is_military = snap.isMilitary ? 1u : 0u;
    bi.is_undersea = snap.isUndersea ? 1u : 0u;
    bi.design_loaded = snap.designLoaded ? 1u : 0u;
    bi.under_construction = snap.underConstruction ? 1u : 0u;
    bi.residents = snap.residents;
    bi.workers = snap.workers;

    // Column-major 4x4 -> row-major 3x4 planet-local transform (translation at indices [3, 7, 11]).
    bi.transform[0] = float(snap.transform[0]);
    bi.transform[1] = float(snap.transform[4]);
    bi.transform[2] = float(snap.transform[8]);
    bi.transform[3] = float(snap.transform[12]);
    bi.transform[4] = float(snap.transform[1]);
    bi.transform[5] = float(snap.transform[5]);
    bi.transform[6] = float(snap.transform[9]);
    bi.transform[7] = float(snap.transform[13]);
    bi.transform[8] = float(snap.transform[2]);
    bi.transform[9] = float(snap.transform[6]);
    bi.transform[10] = float(snap.transform[10]);
    bi.transform[11] = float(snap.transform[14]);

    // Building-local bounds from AuBdReport (valid even while LockDesign() == nullptr).
    std::memcpy(bi.site_min, snap.siteMin, sizeof(bi.site_min));
    std::memcpy(bi.site_max, snap.siteMax, sizeof(bi.site_max));
    std::memcpy(bi.hull_min, snap.hullMin, sizeof(bi.hull_min));
    std::memcpy(bi.hull_max, snap.hullMax, sizeof(bi.hull_max));

    if (snap.designLoaded) {
        const uint32_t count = std::min<uint32_t>(uint32_t(snap.localEntrances.size()), uint32_t(OSM_BUILDING_MAX_ENTRANCES));
        bi.entrance_count = count;
        for (uint32_t i = 0; i < count; ++i) {
            const float local[3] = {snap.localEntrances[int(i)][0], snap.localEntrances[int(i)][1], snap.localEntrances[int(i)][2]};
            transformPointColMajor(snap.transform, local, bi.entrances[i]);
        }
    } else {
        bi.entrance_count = 0u;
    }
    *out = bi;
}

OsmFenceSegment WorldNav::convertFenceSegmentToPlanetLocal(uint32_t platformId, uint32_t enclosureId, float heightFt,
                                                           const double bdTransformColMajor[16],
                                                           const float localStart[3], const float localEnd[3])
{
    OsmFenceSegment seg = {};
    seg.platform_id = platformId;
    seg.enclosure_id = enclosureId;
    seg.height_ft = std::isfinite(heightFt) ? heightFt : 0.f;
    if (bdTransformColMajor && localStart)
        transformPointColMajor(bdTransformColMajor, localStart, seg.start_xyz);
    else if (localStart)
        std::memcpy(seg.start_xyz, localStart, sizeof(seg.start_xyz));
    if (bdTransformColMajor && localEnd)
        transformPointColMajor(bdTransformColMajor, localEnd, seg.end_xyz);
    else if (localEnd)
        std::memcpy(seg.end_xyz, localEnd, sizeof(seg.end_xyz));
    return seg;
}

uint32_t WorldNav::queryEnclosureId(void (*encFn)(uint32_t* sret, const void* self, const void* worldLoc),
                                    const void* worldAtom, const double pos[3])
{
    if (!encFn || !worldAtom || !pos)
        return 0u;
    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]))
        return 0u;
    const ship::Point pt{pos[0], pos[1], pos[2]};
    uint32_t encId = 0u;
    encFn(&encId, worldAtom, &pt);
    return encId;
}

QVector<OsmRosterEntry> WorldNav::decodeRosterEntries(const void* auRosterPtr, uint32_t maxEntries)
{
    QVector<OsmRosterEntry> out;
    if (!auRosterPtr || maxEntries == 0)
        return out;
    // AuRoster: +0x00 vptr, +0x08 QListData::Data* d (begin +0x08, end +0x0c, void** array +0x10).
    const char* d = ship::readAt<const char*>(auRosterPtr, 0x08);
    if (!d)
        return out;
    const int begin = ship::readAt<int>(d, 0x08);
    const int end = ship::readAt<int>(d, 0x0c);
    if (begin < 0 || end <= begin || (end - begin) >= 4096)
        return out;
    const uint32_t count = std::min<uint32_t>(uint32_t(end - begin), maxEntries);
    void* const* array = reinterpret_cast<void* const*>(d + 0x10);
    out.reserve(int(count));
    for (uint32_t i = 0; i < count; ++i) {
        const char* entry = static_cast<const char*>(array[begin + int(i)]);
        if (!entry)
            continue;
        OsmRosterEntry r = {};
        // AuRosterEntry: +0x08 m_BerthId, +0x0c m_OccId, +0x10 m_OccName (QString), +0x18 int m_Type.
        r.berth_id = ship::readAt<uint32_t>(entry, 0x08);
        r.occ_id = ship::readAt<uint32_t>(entry, 0x0c);
        const QString& occName = *reinterpret_cast<const QString*>(entry + 0x10);
        ship::putText(r.occ_name, occName);
        const int type = ship::readAt<int>(entry, 0x18);
        r.berth_type = (type >= 0 && type <= 32) ? uint32_t(type) : 0u;
        r.role = r.berth_type;
        out.append(r);
    }
    return out;
}

bool WorldNav::classifyRoadFeature(uint8_t geoType, bool isSlab, bool underConstruction, uint32_t* flagsOut)
{
    const bool isLegacy = (geoType >= 11u && geoType <= 13u);
    const bool isNet = (geoType >= 20u && geoType <= 25u);
    if (!isLegacy && !isNet)
        return false;
    if (flagsOut) {
        uint32_t flags = 0u;
        // Asphalt and concrete in turn: ground, bridge, tunnel (atom/core/auroadnet.h:136).
        if (geoType == 22u || geoType == 23u)
            flags |= 1u; // bridge
        if (geoType == 24u || geoType == 25u)
            flags |= 2u; // tunnel
        if (isSlab)
            flags |= 4u; // slab
        if (underConstruction)
            flags |= 8u; // under construction
        *flagsOut = flags;
    }
    return true;
}

void WorldNav::planetLocalToLocal(const double colMajor[16], const float worldPt[3], float localOut[3])
{
    if (!colMajor || !worldPt || !localOut)
        return;
    const double dx = double(worldPt[0]) - colMajor[12];
    const double dy = double(worldPt[1]) - colMajor[13];
    const double dz = double(worldPt[2]) - colMajor[14];
    const double lx = colMajor[0] * dx + colMajor[1] * dy + colMajor[2] * dz;
    const double ly = colMajor[4] * dx + colMajor[5] * dy + colMajor[6] * dz;
    const double lz = colMajor[8] * dx + colMajor[9] * dy + colMajor[10] * dz;
    localOut[0] = std::isfinite(lx) ? float(lx) : 0.f;
    localOut[1] = std::isfinite(ly) ? float(ly) : 0.f;
    localOut[2] = std::isfinite(lz) ? float(lz) : 0.f;
}

void WorldNav::refreshShipLive(OsmShip ship, const void* daSc, bool isAboard, uint32_t playerEmpireId, double nowSec)
{
    if (!ship || !daSc)
        return;

    const Game& g = m_game;
    const auto lockFn = g.scLockDesign;
    const auto unlockFn = g.scUnlockDesign;
    const auto designIdFn = g.scDesignId;
    const auto partsFn = g.scDesignParts;
    const auto packFn = g.partPack;
    const auto oldPlanFn = g.scPartsOldPlan;
    const auto voidSunlitFn = g.scPartsRoomVoidIsSunlit;
    const auto voidLightFn = g.scPartsRoomLightId;
    const auto oldNameFn = g.oldPlanRoomName;
    const auto oldAccessFn = g.oldPlanRoomAccess;
    const auto oldExtentsFn = g.oldPlanHullExtents;
    const auto oldSunlitFn = g.oldPlanRoomIsSunlit;
    const auto oldLightFn = g.oldPlanRoomLight;
    const auto empireFn = g.empireId;
    const int typeSlot = g.meshTypeSlot;
    const int extentsSlot = g.meshExtentsSlot;
    LiveShipRef prevRef;

    {
        QMutexLocker locker(&m_lock);
        if (m_shipWalkForTestKeys.contains(ship))
            return;
        if (!g.bound)
            return;
        if (playerEmpireId != 0)
            m_playerEmpireId = playerEmpireId;
        if (isAboard)
            m_aboardShip = ship;
        else if (m_aboardShip == ship)
            m_aboardShip = 0;
        prevRef = m_liveShips.value(ship);
    }

    if (!lockFn || !unlockFn || !partsFn)
        return;
    const Offsets& at = g.at;
    const uint32_t atomId = at.atomId ? ship::readAt<uint32_t>(daSc, at.atomId) : 0u;
    const uint32_t empireId = empireFn ? empireFn(daSc) : 0u;
    const uint32_t designId = designIdFn ? designIdFn(daSc) : 0u;

    // Never hold m_lock across OpenShores LockDesign/m_RosterLock/m_AirLock!
    const bool needRoster = (prevRef.lastRosterSec < 0.0 || nowSec < prevRef.lastRosterSec || nowSec - prevRef.lastRosterSec >= 1.0);
    QVector<OsmRosterEntry> roster;
    QString dominantSpecies;
    QHash<QString, QByteArray> newDna;
    bool gotRoster = false;
    bool sampledCrewSpecies = false;
    if (needRoster && at.vesselRosterLock && at.vesselRoster) {
        auto* lock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(daSc) + at.vesselRosterLock));
        QReadLocker locker(lock);
        roster = decodeRosterEntries(static_cast<const char*>(daSc) + at.vesselRoster, kMaxWalkItems);
        gotRoster = true;
    }
    const auto speciesLabelFn = g.speciesNameOrDesc ? g.speciesNameOrDesc : g.speciesName;
    if (gotRoster && g.listSubatoms && g.creatureSpecies && speciesLabelFn && g.speciesDestroy && g.npcVtbl) {
        sampledCrewSpecies = true;
        QList<void*> children;
        g.listSubatoms(daSc, &children);
        QHash<QByteArray, QString> keyToName;
        QVector<QPair<uint32_t, QString>> npcSpecies;
        npcSpecies.reserve(children.size());
        for (void* child : qAsConst(children)) {
            if (!child || *static_cast<const quintptr*>(child) != g.npcVtbl)
                continue;
            const uint32_t npcAtomId = at.atomId ? ship::readAt<uint32_t>(child, at.atomId) : 0u;
            alignas(16) uint8_t species[64] = {}; // AuSpecies has 16 bytes: vptr +0x00, QByteArray m_Key +0x08
            g.creatureSpecies(species, child);
            QByteArray spKey;
            if (*reinterpret_cast<const void* const*>(species + 8) != nullptr)
                spKey = *reinterpret_cast<const QByteArray*>(species + 8);
            QString spName;
            const auto cachedName = !spKey.isEmpty() ? keyToName.constFind(spKey) : keyToName.constEnd();
            if (cachedName != keyToName.constEnd()) {
                spName = *cachedName;
            } else {
                QStringSret name;
                speciesLabelFn(name.ptr(), species);
                spName = name.take().trimmed();
                if (spName.isEmpty() && !spKey.isEmpty())
                    spName = QStringLiteral("species_%1").arg(qHash(spKey), 8, 16, QLatin1Char('0'));
                if (!spKey.isEmpty() && !spName.isEmpty())
                    keyToName.insert(spKey, spName);
            }
            g.speciesDestroy(species);
            if (spName.isEmpty())
                continue;
            npcSpecies.append({npcAtomId, spName});
            if (!spKey.isEmpty()) {
                const QByteArray dna = extractDhDnaFromSpeciesKey(spKey);
                if (!dna.isEmpty())
                    newDna.insert(spName.toLower(), dna);
            }
        }
        dominantSpecies = applyCrewSpeciesToRoster(&roster, npcSpecies);
    }

    struct ScUnlockGuard
    {
        void (*fn)(const void*) = nullptr;
        const void* obj = nullptr;
        ~ScUnlockGuard()
        {
            if (fn && obj)
                fn(obj);
        }
    };

    const void* design = lockFn(daSc);
    const ScUnlockGuard unlockGuard{unlockFn, daSc};
    if (!design)
        return;

    const auto* parts = static_cast<const QHash<quint16, const void*>*>(partsFn(design));
    if (!parts)
        return;
    const int partCount = parts->size();
    if (partCount < 0 || partCount > 0x10000)
        return;

    const bool sameDesign = (designId != 0 && prevRef.designId == designId) ||
                            (designId == 0 && prevRef.designId == 0 && prevRef.lastRosterSec >= 0.0 &&
                             nowSec >= prevRef.lastRosterSec && (nowSec - prevRef.lastRosterSec) < 2.0);
    const bool cacheHit = (prevRef.ptr == daSc && prevRef.atomId == atomId &&
                           prevRef.partCount == partCount && sameDesign);
    if (cacheHit) {
        QMutexLocker locker(&m_lock);
        if (m_shipWalkForTestKeys.contains(ship))
            return;
        for (auto it = newDna.constBegin(); it != newDna.constEnd(); ++it) {
            if (m_speciesDna.size() >= kMaxSpeciesDnaCache && !m_speciesDna.contains(it.key()))
                break;
            m_speciesDna.insert(it.key(), it.value());
        }
        ShipWalkData& dst = m_shipWalk[ship];
        dst.empireId = empireId;
        dst.isAboard = isAboard;
        if (gotRoster) {
            dst.roster = std::move(roster);
            if (!dominantSpecies.isEmpty() || sampledCrewSpecies)
                dst.dominantSpecies = dominantSpecies;
            for (auto it = newDna.constBegin(); it != newDna.constEnd(); ++it) {
                if (dst.speciesDna.size() >= kMaxSpeciesDnaCache && !dst.speciesDna.contains(it.key()))
                    break;
                dst.speciesDna.insert(it.key(), it.value());
            }
            m_liveShips[ship].lastRosterSec = nowSec;
        }
        return;
    }

    QHash<QString, float> airMap;
    if (at.scAirLock && at.scAirPressures) {
        auto* airLock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(daSc) + at.scAirLock));
        const auto* airHash = reinterpret_cast<const QHash<QString, quint8>*>(static_cast<const char*>(daSc) + at.scAirPressures);
        QReadLocker locker(airLock);
        for (auto it = airHash->constBegin(); it != airHash->constEnd() && airMap.size() < 256; ++it)
            airMap.insert(QString(it.key().constData(), it.key().size()), std::min(1.f, float(it.value()) / 200.f));
    }

    ShipWalkData data;
    data.empireId = empireId;
    data.isAboard = isAboard;
    data.isOpenAccess = false;
    uint32_t nextEdgeId = 1u;
    QVector<PropObstacleBox> rawPropBoxes;

    for (auto it = parts->cbegin(); it != parts->cend(); ++it) {
        const void* part = it.value();
        if (!part)
            continue;
        const QString& group = at.partGroup ? *reinterpret_cast<const QString*>(static_cast<const char*>(part) + at.partGroup) : QString();
        const int partType = typeSlot >= 0 ? (ship::entryOf<int (*)(const void*)>(part, typeSlot)(part) & 0xff) : 0;
        const bool isWalkPack = (partType == 6 || partType == 9 || partType == 72 || partType == 73 || partType == 74);

        ship::ParsedWalkPart parsed;
        bool hasParsed = false;
        if (isWalkPack && packFn)
            hasParsed = ship::parsePackedWalkPart(packFn(part), &parsed);

        ship::Point low = {}, high = {};
        const bool hasExtents = extentsSlot >= 0 && ship::entryOf<bool (*)(const void*, ship::Point*, ship::Point*)>(part, extentsSlot)(part, &low, &high);
        const float bboxMin[3] = {float(low.x), float(low.y), float(low.z)};
        const float bboxMax[3] = {float(high.x), float(high.y), float(high.z)};

        if (ship::isRoomPartType(partType) && uint32_t(data.rooms.size()) < kMaxWalkItems) {
            OsmWalkRoom r = {};
            r.room_id = it.key();
            r.room_type = uint32_t(partType);
            r.gravity_type = (partType == 72 && hasParsed) ? parsed.gravityType : 1u;
            if (partType == 72 && hasParsed) {
                std::copy(parsed.gravityUp.begin(), parsed.gravityUp.end(), r.gravity_up);
                r.access = parsed.access;
            } else {
                r.gravity_up[2] = 1.f;
            }
            if (partType == 72 && voidSunlitFn)
                r.sunlit = voidSunlitFn(parts, it.key()) ? 1u : 0u;
            if (partType == 72 && voidLightFn)
                r.light_state = uint32_t(std::max(0, voidLightFn(parts, it.key())));
            if (hasExtents) {
                std::memcpy(r.bbox_min, bboxMin, sizeof(r.bbox_min));
                std::memcpy(r.bbox_max, bboxMax, sizeof(r.bbox_max));
            }
            const QString roomName = group.section(QLatin1Char('#'), 0, 0).trimmed();
            ship::putText(r.name, roomName.isEmpty() ? QStringLiteral("Room %1").arg(it.key()) : roomName);
            r.air = airMap.isEmpty() ? 1.f : airMap.value(roomName, airMap.value(group, 1.f));
            data.rooms.append(r);
        } else if (isWalkPack && hasParsed && !parsed.isOmitted) {
            ship::appendWalkEdgesForPart(it.key(), parsed, hasExtents, bboxMin, bboxMax, &nextEdgeId, &data.edges);
        }

        if (spotKindForPart(partType) != OSM_SPOT_GENERIC && uint32_t(data.spots.size()) < kMaxWalkItems) {
            const std::array<float, 3> pos = hasExtents
                ? std::array<float, 3>{float((low.x + high.x) * 0.5), float((low.y + high.y) * 0.5), float((low.z + high.z) * 0.5)}
                : std::array<float, 3>{0.f, 0.f, 0.f};
            data.spots.append(makeSpotForPart(uint32_t(data.spots.size() + 1), uint32_t(partType), 0u, pos, {0.f, 1.f, 0.f}, it.key()));
        }

        // Collect compact non-marker interior MESH props (partType == 1) so shipFloorSample
        // keeps NPCs out of collisionless furniture, consoles, pillars, and crates.
        if (partType == 1 && hasExtents && rawPropBoxes.size() < 2048 &&
            !group.contains(QStringLiteral("#osm1-"))) {
            const float dx = std::fabs(bboxMax[0] - bboxMin[0]);
            const float dy = std::fabs(bboxMax[1] - bboxMin[1]);
            const float dz = std::fabs(bboxMax[2] - bboxMin[2]);
            if (dz >= 0.9f && dx <= 30.f && dy <= 30.f && (dx * dy) <= 450.f) {
                PropObstacleBox ob;
                std::memcpy(ob.min, bboxMin, sizeof(ob.min));
                std::memcpy(ob.max, bboxMax, sizeof(ob.max));
                rawPropBoxes.append(ob);
            }
        }
    }

    // Bind compact mesh prop boxes to their tightest containing room, rejecting room-shell sizes.
    for (PropObstacleBox ob : rawPropBoxes) {
        const float cx = 0.5f * (ob.min[0] + ob.max[0]);
        const float cy = 0.5f * (ob.min[1] + ob.max[1]);
        const float cz = 0.5f * (ob.min[2] + ob.max[2]);
        const float propArea = std::max(0.f, ob.max[0] - ob.min[0]) * std::max(0.f, ob.max[1] - ob.min[1]);
        const OsmWalkRoom* bestRoom = nullptr;
        double bestVol = std::numeric_limits<double>::max();
        for (const OsmWalkRoom& r : data.rooms) {
            if (r.room_type == 9u) continue;
            if (cx >= r.bbox_min[0] && cx <= r.bbox_max[0] &&
                cy >= r.bbox_min[1] && cy <= r.bbox_max[1] &&
                cz >= r.bbox_min[2] && cz <= r.bbox_max[2]) {
                const double vol = double(std::max(0.1f, r.bbox_max[0] - r.bbox_min[0])) *
                                   double(std::max(0.1f, r.bbox_max[1] - r.bbox_min[1])) *
                                   double(std::max(0.1f, r.bbox_max[2] - r.bbox_min[2]));
                if (!bestRoom || vol < bestVol) {
                    bestRoom = &r;
                    bestVol = vol;
                }
            }
        }
        if (!bestRoom) continue;
        const float roomArea = std::max(1.f, bestRoom->bbox_max[0] - bestRoom->bbox_min[0]) *
                               std::max(1.f, bestRoom->bbox_max[1] - bestRoom->bbox_min[1]);
        if (propArea >= roomArea * 0.45f) continue;
        if (ob.max[2] <= bestRoom->bbox_min[2] + 0.9f || ob.min[2] >= bestRoom->bbox_min[2] + 5.0f) continue;
        ob.roomId = bestRoom->room_id;
        data.propObstacles.append(ob);
    }

    // Fallback to compact AuScOldPlan synthetic rooms when no Room/RoomVoid parts exist.
    if (data.rooms.isEmpty() && oldPlanFn) {
        if (const void* oldPlan = oldPlanFn(parts)) {
            const bool compact = ship::readAt<quint8>(oldPlan, 0x160) != 0;
            const auto& names = *reinterpret_cast<const QStringList*>(static_cast<const char*>(oldPlan) + 0x150);
            const int roomCount = std::min<int>(names.size(), int(kMaxWalkItems));
            if (compact && roomCount > 0) {
                ship::Point hullMin = {}, hullMax = {};
                if (!oldExtentsFn || !oldExtentsFn(oldPlan, &hullMin, &hullMax)) {
                    if (ship::readAt<quint8>(oldPlan, 0x1d8) == 0) {
                        std::memcpy(&hullMin, static_cast<const char*>(oldPlan) + 0x168, sizeof(hullMin));
                        std::memcpy(&hullMax, static_cast<const char*>(oldPlan) + 0x180, sizeof(hullMax));
                    }
                }
                OldPlanInput opIn;
                opIn.rooms.reserve(roomCount);
                for (int i = 0; i < roomCount; ++i) {
                    OldPlanRoomInput ri;
                    if (oldNameFn) {
                        QStringSret buf;
                        oldNameFn(buf.ptr(), oldPlan, i);
                        ri.name = buf.take();
                    } else {
                        ri.name = names[i];
                    }
                    ri.access = oldAccessFn ? uint32_t(std::max(0, oldAccessFn(oldPlan, i))) : 0u;
                    ri.sunlit = oldSunlitFn ? oldSunlitFn(oldPlan, i) : false;
                    ri.lightState = oldLightFn ? uint32_t(std::max(0, oldLightFn(oldPlan, i))) : 0u;
                    ri.bboxMin = {float(hullMin.x), float(hullMin.y), float(hullMin.z)};
                    ri.bboxMax = {float(hullMax.x), float(hullMax.y), float(hullMax.z)};
                    opIn.rooms.append(std::move(ri));
                }
                extractOldPlan(opIn, &data.rooms, &data.edges);
            }
        }
    }

    for (OsmWalkSpot& sp : data.spots)
        sp.room_id = ship::smallestContainingRoomId(data.rooms, sp.pos);
    for (OsmWalkEdge& ed : data.edges) {
        ed.from_room = ship::smallestContainingRoomId(data.rooms, ed.p0);
        ed.to_room = ship::smallestContainingRoomId(data.rooms, ed.p1);
    }

    std::sort(data.rooms.begin(), data.rooms.end(), [](const OsmWalkRoom& a, const OsmWalkRoom& b) { return a.room_id < b.room_id; });
    std::sort(data.edges.begin(), data.edges.end(), [](const OsmWalkEdge& a, const OsmWalkEdge& b) {
        if (a.part_id != b.part_id) return a.part_id < b.part_id;
        return a.stop_index < b.stop_index;
    });
    std::sort(data.spots.begin(), data.spots.end(), [](const OsmWalkSpot& a, const OsmWalkSpot& b) { return a.part_id < b.part_id; });

    QMutexLocker locker(&m_lock);
    if (m_shipWalkForTestKeys.contains(ship))
        return;
    for (auto it = newDna.constBegin(); it != newDna.constEnd(); ++it) {
        if (m_speciesDna.size() >= kMaxSpeciesDnaCache && !m_speciesDna.contains(it.key()))
            break;
        m_speciesDna.insert(it.key(), it.value());
    }
    if (gotRoster) {
        data.roster = std::move(roster);
        if (!dominantSpecies.isEmpty() || sampledCrewSpecies)
            data.dominantSpecies = dominantSpecies;
        else if (m_shipWalk.contains(ship))
            data.dominantSpecies = m_shipWalk[ship].dominantSpecies;
        if (m_shipWalk.contains(ship))
            data.speciesDna = m_shipWalk[ship].speciesDna;
        for (auto it = newDna.constBegin(); it != newDna.constEnd(); ++it) {
            if (data.speciesDna.size() >= kMaxSpeciesDnaCache && !data.speciesDna.contains(it.key()))
                break;
            data.speciesDna.insert(it.key(), it.value());
        }
    } else if (m_shipWalk.contains(ship)) {
        data.roster = m_shipWalk[ship].roster;
        data.dominantSpecies = m_shipWalk[ship].dominantSpecies;
        data.speciesDna = m_shipWalk[ship].speciesDna;
    }
    m_shipWalk.insert(ship, std::move(data));
    m_liveShips.insert(ship, LiveShipRef{daSc, atomId, designId, partCount, gotRoster ? nowSec : prevRef.lastRosterSec});
}

void WorldNav::clearShipAboard(OsmShip ship)
{
    if (!ship)
        return;
    QMutexLocker locker(&m_lock);
    if (m_aboardShip == ship)
        m_aboardShip = 0;
    const auto it = m_shipWalk.find(ship);
    if (it != m_shipWalk.end())
        it->isAboard = false;
}

QString WorldNav::shipDominantSpecies(OsmShip ship) const
{
    QMutexLocker locker(&m_lock);
    const auto it = m_shipWalk.constFind(ship);
    if (it == m_shipWalk.constEnd())
        return QString();
    const bool aboardNow = it->isAboard || (m_aboardShip != 0 && m_aboardShip == ship);
    if (!canAccessShipWalk(aboardNow, m_playerEmpireId, it->empireId, it->isOpenAccess))
        return QString();
    return it->dominantSpecies;
}

CityPick WorldNav::pickCity(const QVector<CityMember>& all)
{
    constexpr double kCityReachFt = 5280.0;
    // A lone guard tower or power plant inside a city must not turn the city into a base as one walks by.
    constexpr double kCityLeadFt = 500.0;
    CityPick pick;
    int nearest = -1, nearestCity = -1;
    for (int i = 0; i < all.size(); ++i) {
        if (all[i].distFt > kCityReachFt)
            continue;
        if (nearest < 0 || all[i].distFt < all[nearest].distFt)
            nearest = i;
        if (all[i].capitolId != 0 && (nearestCity < 0 || all[i].distFt < all[nearestCity].distFt))
            nearestCity = i;
    }
    if (nearest < 0)
        return pick;
    if (nearestCity >= 0 && all[nearestCity].distFt <= all[nearest].distFt + kCityLeadFt)
        pick.capitolId = all[nearestCity].capitolId;
    bool isBase = false;
    for (const CityMember& b : all)
        isBase = isBase || (pick.capitolId == 0 && b.capitolId == 0 && b.industry == kIidBaseHeadquarters && b.distFt <= kCityReachFt);

    pick.anchor = pick.capitolId != 0 ? nearestCity : nearest;
    for (int i = 0; i < all.size(); ++i) {
        const CityMember& b = all[i];
        // A city is every building with its capitol's id (dabd.cpp:31430), a base every military one of the world
        // (daatom.cpp:1596); an outpost has no rule in the game.
        const bool in = pick.capitolId != 0 ? b.capitolId == pick.capitolId && !b.military
                                            : b.capitolId == 0 && (isBase ? b.military : b.distFt <= kCityReachFt);
        if (!in)
            continue;
        if (pick.capitolId != 0 ? b.atomId == pick.capitolId : b.industry == kIidBaseHeadquarters)
            pick.anchor = i;
        pick.military = pick.military || b.military;
        pick.powerShort = pick.powerShort || b.powerShort;
        if (!b.underConstruction) { // as the city report counts them, dabd.cpp:29887-29922
            pick.residents += b.population;
            pick.workers += b.workers;
        }
    }
    return pick;
}

SurfaceCandidate WorldNav::surfaceAt(const WorldShape& shape, const double at[3], double altMsl, uint32_t kind)
{
    SurfaceCandidate c;
    double north[3], east[3], up[3];
    shape.compass(at, north, east, up);
    const double rise = altMsl - shape.altitudeMsl(at);
    c.kind = kind;
    c.altMsl = float(altMsl);
    for (int i = 0; i < 3; ++i) {
        c.xyz[i] = float(at[i] + up[i] * rise);
        c.normal[i] = c.up[i] = float(up[i]);
        c.north[i] = float(north[i]);
        c.east[i] = float(east[i]);
    }
    return c;
}

void WorldNav::raisedTo(const WorldShape& shape, const double seaLevel[3], double altMsl, float out[3])
{
    double north[3], east[3], up[3];
    shape.compass(seaLevel, north, east, up);
    for (int i = 0; i < 3; ++i) {
        const double v = seaLevel[i] + up[i] * altMsl;
        out[i] = std::isfinite(v) ? float(v) : 0.f;
    }
}

bool WorldNav::hullUnder(const float local[3], const float hullMin[3], const float hullMax[3], float marginFt, float aboveFt)
{
    return local[0] >= hullMin[0] - marginFt && local[0] <= hullMax[0] + marginFt &&
           local[1] >= hullMin[1] - marginFt && local[1] <= hullMax[1] + marginFt &&
           local[2] >= hullMin[2] - marginFt && local[2] <= hullMax[2] + aboveFt;
}

void WorldNav::listBuildings(const void* world, const double player[3], double nowSec)
{
    const Game& g = m_game;
    const Offsets& at = g.at;
    m_facts.clear();
    m_pending.clear();
    if (!g.listSubatoms || !g.bdVtbl || !at.atomId)
        return;
    QList<void*> children;
    g.listSubatoms(world, &children);
    QSet<uint32_t> present;
    for (void* child : qAsConst(children)) {
        if (!child || *static_cast<const quintptr*>(child) != g.bdVtbl)
            continue;
        BuildingFact b;
        b.ptr = child;
        b.atomId = ship::readAt<uint32_t>(child, at.atomId);
        if (!b.atomId || !readMatrixLocked(child, at, b.transform))
            continue;
        b.industry = at.bdIndustryType ? uint32_t(std::max(0, ship::readAt<int>(child, at.bdIndustryType))) : 0u;
        if (at.bdLock) {
            QReadLocker locker(reinterpret_cast<QReadWriteLock*>(static_cast<char*>(child) + at.bdLock));
            if (at.bdCapitolId)
                b.capitolId = ship::readAt<uint32_t>(child, at.bdCapitolId);
            if (at.bdPlatformId)
                b.platformId = ship::readAt<uint32_t>(child, at.bdPlatformId);
            if (at.bdResidents)
                b.residents = ship::readAt<quint16>(child, at.bdResidents);
            if (at.bdWorkers)
                b.workers = ship::readAt<quint16>(child, at.bdWorkers);
        }
        if (b.industry == kIidCapitol)
            b.capitolId = b.atomId;
        b.population = g.bdPopulation ? g.bdPopulation(child) : b.residents;
        b.powerShort = at.bdPowerSupplyShort && ship::readAt<quint8>(child, at.bdPowerSupplyShort) != 0;
        b.empireId = g.empireId ? g.empireId(child) : 0u;
        if (at.bdConstructionLock && at.bdConstructPtr) {
            QReadLocker locker(reinterpret_cast<QReadWriteLock*>(static_cast<char*>(child) + at.bdConstructionLock));
            b.underConstruction = ship::readAt<const void*>(child, at.bdConstructPtr) != nullptr;
        }
        const auto known = m_details.constFind(b.atomId);
        b.distFt = known != m_details.constEnd() ? distanceToBox(b.transform, known->hullMin, known->hullMax, player)
                                                 : std::hypot(std::hypot(b.transform[12] - player[0], b.transform[13] - player[1]), b.transform[14] - player[2]);
        present.insert(b.atomId);
        m_facts.append(b);
    }
    // Street lights and fences must not take the places of houses.
    std::sort(m_facts.begin(), m_facts.end(), [](const BuildingFact& a, const BuildingFact& b) {
        const bool smallA = isStreetFurniture(a.industry), smallB = isStreetFurniture(b.industry);
        return smallA != smallB ? smallB : a.distFt != b.distFt ? a.distFt < b.distFt : a.atomId < b.atomId;
    });
    for (auto it = m_details.begin(); it != m_details.end();) {
        if (present.contains(it.key()))
            ++it;
        else
            it = m_details.erase(it);
    }

    uint32_t houses = 0, furniture = 0;
    for (int i = 0; i < m_facts.size(); ++i) {
        const BuildingFact& b = m_facts[i];
        if ((isStreetFurniture(b.industry) ? furniture : houses)++ >= kMaxBuildings)
            continue;
        const auto known = m_details.constFind(b.atomId);
        bool old = known == m_details.constEnd() || nowSec < known->readSec || nowSec - known->readSec > (known->designLoaded ? 30.0 : 2.0) ||
                   (g.bdDesignId && g.bdDesignId(b.ptr) != known->designId);
        for (int k = 0; !old && k < 16; ++k)
            old = std::fabs(known->transform[k] - b.transform[k]) > 0.01;
        if (old)
            m_pending.append(i);
    }
    std::reverse(m_pending.begin(), m_pending.end());
}

void WorldNav::readDetail(const void* world, const BuildingFact& fact, double nowSec, BuildingDetail* out) const
{
    const Game& g = m_game;
    const Offsets& at = g.at;
    const void* bd = fact.ptr;
    BuildingDetail d;
    d.readSec = nowSec;
    std::memcpy(d.transform, fact.transform, sizeof d.transform);
    d.designId = g.bdDesignId ? g.bdDesignId(bd) : 0u;
    d.isMilitary = g.bdIsMilitary ? g.bdIsMilitary(bd) : isMilitaryIndustry(fact.industry);
    d.isPlatform = isPlatformIndustry(fact.industry) || (g.bdIsPlatform && g.bdIsPlatform(bd));
    d.enclosureId = queryEnclosureId(g.enclosureContaining, world, d.transform + 12);
    d.isUndersea = m_hasSea && !d.isPlatform && m_shape.altitudeMsl(d.transform + 12) < -1.0;

    // m_DesignLock first, then LockDesign, as DaBd::FloorHt does; UnlockDesign also after a null design (dabd.cpp:3156-3200).
    if (at.bdDesignLock && at.bdDesignReport) {
        QReadLocker locker(reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(bd)) + at.bdDesignLock));
        const char* report = static_cast<const char*>(bd) + at.bdDesignReport;
        const auto point = [report](int offset, float to[3]) {
            const ship::Point p = ship::readAt<ship::Point>(report, offset);
            to[0] = std::isfinite(p.x) ? float(p.x) : 0.f;
            to[1] = std::isfinite(p.y) ? float(p.y) : 0.f;
            to[2] = std::isfinite(p.z) ? float(p.z) : 0.f;
        };
        // AuBdReport: m_HullMax, m_HullMin, m_SiteMax, m_SiteMin (data/designs/aubdreport.h:38-41).
        point(0x50, d.hullMax);
        point(0x68, d.hullMin);
        point(0x80, d.siteMax);
        point(0x98, d.siteMin);
        if (g.bdLockDesign && g.bdUnlockDesign) {
            if (const void* design = g.bdLockDesign(bd)) {
                d.designLoaded = true;
                if (g.bdDesignClosestEntrance && at.bdDoorStates && at.bdLifts && !isStreetFurniture(fact.industry)) {
                    const bool hasHull = std::isfinite(d.hullMin[0]) && std::isfinite(d.hullMax[0]) &&
                                         std::isfinite(d.hullMin[1]) && std::isfinite(d.hullMax[1]) &&
                                         d.hullMax[0] > d.hullMin[0] + 0.1f && d.hullMax[1] > d.hullMin[1] + 0.1f;
                    const bool hasSite = std::isfinite(d.siteMin[0]) && std::isfinite(d.siteMax[0]) &&
                                         std::isfinite(d.siteMin[1]) && std::isfinite(d.siteMax[1]) &&
                                         d.siteMax[0] > d.siteMin[0] + 0.1f && d.siteMax[1] > d.siteMin[1] + 0.1f;
                    const double loX = hasHull ? d.hullMin[0] : hasSite ? d.siteMin[0] : 0.0;
                    const double hiX = hasHull ? d.hullMax[0] : hasSite ? d.siteMax[0] : 0.0;
                    const double loY = hasHull ? d.hullMin[1] : hasSite ? d.siteMin[1] : 0.0;
                    const double hiY = hasHull ? d.hullMax[1] : hasSite ? d.siteMax[1] : 0.0;
                    const double midX = 0.5 * (loX + hiX), midY = 0.5 * (loY + hiY);
                    QVector<ship::Point> probes;
                    probes.reserve(d.isPlatform ? 17 : 9);
                    probes.append({midX, midY, 0});
                    probes.append({midX, loY - 5.0, 0});
                    probes.append({midX, hiY + 5.0, 0});
                    probes.append({loX - 5.0, midY, 0});
                    probes.append({hiX + 5.0, midY, 0});
                    probes.append({loX - 5.0, loY - 5.0, 0});
                    probes.append({hiX + 5.0, loY - 5.0, 0});
                    probes.append({loX - 5.0, hiY + 5.0, 0});
                    probes.append({hiX + 5.0, hiY + 5.0, 0});
                    if (d.isPlatform) {
                        const double qx1 = loX + 0.25 * (hiX - loX), qx3 = loX + 0.75 * (hiX - loX);
                        const double qy1 = loY + 0.25 * (hiY - loY), qy3 = loY + 0.75 * (hiY - loY);
                        probes.append({qx1, loY - 5.0, 0});
                        probes.append({qx3, loY - 5.0, 0});
                        probes.append({qx1, hiY + 5.0, 0});
                        probes.append({qx3, hiY + 5.0, 0});
                        probes.append({loX - 5.0, qy1, 0});
                        probes.append({loX - 5.0, qy3, 0});
                        probes.append({hiX + 5.0, qy1, 0});
                        probes.append({hiX + 5.0, qy3, 0});
                    }
                    for (const ship::Point& side : qAsConst(probes)) {
                        ship::Point e = {};
                        quint16 door = 0, ladder = 0;
                        if (d.entrances.size() >= int(OSM_BUILDING_MAX_ENTRANCES) ||
                            !g.bdDesignClosestEntrance(design, &e, &door, &ladder, &side, /*useGroundLevel=*/false, true,
                                                       static_cast<const char*>(bd) + at.bdDoorStates,
                                                       static_cast<const char*>(bd) + at.bdLifts) ||
                            !std::isfinite(e.x) || !std::isfinite(e.y) || !std::isfinite(e.z) ||
                            e.z < -6.0 || e.z > 24.0)
                            continue;
                        bool known = false;
                        for (const std::array<float, 3>& o : qAsConst(d.entrances))
                            known = known || std::hypot(std::hypot(o[0] - e.x, o[1] - e.y), o[2] - e.z) < 3.0;
                        if (!known)
                            d.entrances.append({float(e.x), float(e.y), float(e.z)});
                    }
                }
            }
            g.bdUnlockDesign(bd);
        }
    }

    if (g.bdFenceSegments) {
        struct RawSeg { ship::Point p1; ship::Point p2; }; // AuSegment, in an AuSegmentArray, a QVector (math/ausegment.h:16, :133)
        QVector<RawSeg> segs;
        if (g.bdFenceSegments(bd, &segs)) {
            for (int i = 0; i < segs.size() && uint32_t(i) < kMaxFences; ++i) {
                const RawSeg& s = segs.at(i);
                d.fences.append({float(s.p1.x), float(s.p1.y), float(s.p1.z), float(s.p2.x), float(s.p2.y), float(s.p2.z)});
            }
        }
    }
    *out = d;
}

void WorldNav::readPending(const void* world, double nowSec, double budgetSec)
{
    const auto start = std::chrono::steady_clock::now();
    while (!m_pending.isEmpty()) {
        const BuildingFact& fact = m_facts[m_pending.takeLast()];
        if (!isLive(world, fact.ptr, fact.atomId))
            continue;
        BuildingDetail d;
        readDetail(world, fact, nowSec, &d);
        m_details.insert(fact.atomId, d);
        if (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= budgetSec)
            return;
    }
}

void WorldNav::publishBuildings(const double player[3])
{
    QVector<int> kept;
    QVector<OsmFenceSegment> fences;
    for (int i = 0; i < m_facts.size(); ++i) {
        const BuildingFact& b = m_facts[i];
        const auto d = m_details.constFind(b.atomId);
        if (d == m_details.constEnd())
            continue;
        if (uint32_t(kept.size()) < kMaxBuildings)
            kept.append(i);
        for (const std::array<float, 6>& f : d->fences)
            fences.append(convertFenceSegmentToPlanetLocal(d->isPlatform ? b.atomId : b.platformId, d->enclosureId, 0.f, b.transform, f.data(), f.data() + 3));
    }
    keepNearest(&fences, kMaxFences, player);
    std::sort(kept.begin(), kept.end(), [this](int a, int b) { return m_facts[a].atomId < m_facts[b].atomId; });

    QVector<BuildingSnapshot> snaps;
    QVector<LiveBuildingRef> refs;
    for (int i : qAsConst(kept)) {
        const BuildingFact& b = m_facts[i];
        const BuildingDetail& d = *m_details.constFind(b.atomId);
        BuildingSnapshot s;
        s.handle = m_buildings ? m_buildings->handleFor(b.ptr) : 0;
        s.industryType = b.industry;
        s.capitolId = b.capitolId;
        s.empireId = b.empireId;
        s.platformId = d.isPlatform ? b.atomId : b.platformId;
        s.enclosureId = d.enclosureId;
        s.isMilitary = d.isMilitary;
        s.isUndersea = d.isUndersea;
        s.designLoaded = d.designLoaded;
        s.underConstruction = b.underConstruction;
        s.residents = b.residents;
        s.workers = b.workers;
        std::memcpy(s.transform, b.transform, sizeof s.transform);
        std::memcpy(s.siteMin, d.siteMin, sizeof s.siteMin);
        std::memcpy(s.siteMax, d.siteMax, sizeof s.siteMax);
        std::memcpy(s.hullMin, d.hullMin, sizeof s.hullMin);
        std::memcpy(s.hullMax, d.hullMax, sizeof s.hullMax);
        s.localEntrances = d.entrances;
        snaps.append(s);
        if (isStreetFurniture(b.industry) || !d.designLoaded)
            continue;
        LiveBuildingRef r;
        r.ptr = b.ptr;
        r.handle = s.handle;
        r.atomId = b.atomId;
        r.platformId = b.platformId;
        r.isPlatform = d.isPlatform;
        std::memcpy(r.hullMin, d.hullMin, sizeof r.hullMin);
        std::memcpy(r.hullMax, d.hullMax, sizeof r.hullMax);
        std::memcpy(r.transform, b.transform, sizeof r.transform);
        refs.append(r);
    }
    QMutexLocker locker(&m_lock);
    if (!m_hasTestBuildings) {
        m_cityBuildings = snaps;
        m_liveBuildings = refs;
    }
    if (!m_hasTestFences)
        m_fences = fences;
}

void WorldNav::publishCity(const void* world, const double player[3])
{
    const Game& g = m_game;
    const Offsets& at = g.at;
    QVector<CityMember> members;
    members.reserve(m_facts.size());
    for (const BuildingFact& b : qAsConst(m_facts)) {
        const auto d = m_details.constFind(b.atomId);
        CityMember m;
        m.atomId = b.atomId;
        m.capitolId = b.capitolId;
        m.industry = b.industry;
        m.military = d != m_details.constEnd() ? d->isMilitary : isMilitaryIndustry(b.industry);
        m.powerShort = b.powerShort;
        m.underConstruction = b.underConstruction;
        m.population = b.population;
        m.workers = b.workers;
        m.distFt = b.distFt;
        members.append(m);
    }
    const CityPick pick = pickCity(members);
    CitySnapshot city;
    QHash<QString, QByteArray> newDna;
    if (pick.anchor >= 0) {
        const BuildingFact& anchor = m_facts[pick.anchor];
        city.capitolId = pick.capitolId;
        city.primaryIndustryId = anchor.industry;
        city.hasAnyMilitaryBase = pick.military;
        city.empireId = anchor.empireId;
        city.residents = pick.residents;
        city.employed = pick.workers;
        city.powerShort = pick.powerShort;
        if (g.bdCityName) {
            QStringSret name;
            g.bdCityName(name.ptr(), anchor.ptr);
            city.name = name.take();
        }
        const auto speciesLabelFn = g.speciesNameOrDesc ? g.speciesNameOrDesc : g.speciesName;
        if (g.bdResidentSpecies && speciesLabelFn && g.speciesDestroy) {
            QHash<QByteArray, QString> keyToName;
            QHash<QString, uint32_t> speciesCounts;
            const auto sampleSpecies = [&](const void* bdPtr, uint32_t resCount) {
                alignas(16) uint8_t species[64] = {}; // AuSpecies has 16 bytes: vptr +0x00, QByteArray m_Key +0x08
                g.bdResidentSpecies(species, bdPtr);
                QByteArray spKey;
                if (*reinterpret_cast<const void* const*>(species + 8) != nullptr)
                    spKey = *reinterpret_cast<const QByteArray*>(species + 8);
                QString spName;
                const auto cachedName = !spKey.isEmpty() ? keyToName.constFind(spKey) : keyToName.constEnd();
                if (cachedName != keyToName.constEnd()) {
                    spName = *cachedName;
                } else {
                    QStringSret name;
                    speciesLabelFn(name.ptr(), species);
                    spName = name.take().trimmed();
                    if (spName.isEmpty() && !spKey.isEmpty())
                        spName = QStringLiteral("species_%1").arg(qHash(spKey), 8, 16, QLatin1Char('0'));
                    if (!spKey.isEmpty() && !spName.isEmpty())
                        keyToName.insert(spKey, spName);
                }
                g.speciesDestroy(species);
                if (spName.isEmpty())
                    return;
                speciesCounts[spName] += resCount;
                if (!spKey.isEmpty()) {
                    const QByteArray dna = extractDhDnaFromSpeciesKey(spKey);
                    if (!dna.isEmpty())
                        newDna.insert(spName.toLower(), dna);
                }
            };

            bool anyRes = false;
            for (const BuildingFact& b : qAsConst(m_facts)) {
                const uint32_t resWeight = std::max<uint32_t>(b.residents, b.population);
                if (resWeight == 0)
                    continue;
                const auto d = m_details.constFind(b.atomId);
                const bool mil = d != m_details.constEnd() ? d->isMilitary : isMilitaryIndustry(b.industry);
                const bool in = pick.capitolId != 0 ? (b.capitolId == pick.capitolId && !mil)
                                                    : (b.capitolId == 0 && b.distFt <= 5280.0);
                if (!in)
                    continue;
                anyRes = true;
                sampleSpecies(b.ptr, resWeight);
            }
            if (!anyRes || speciesCounts.isEmpty()) {
                for (const BuildingFact& b : qAsConst(m_facts)) {
                    if (b.underConstruction || isStreetFurniture(b.industry))
                        continue;
                    const auto d = m_details.constFind(b.atomId);
                    const bool mil = d != m_details.constEnd() ? d->isMilitary : isMilitaryIndustry(b.industry);
                    const bool in = pick.capitolId != 0 ? (b.capitolId == pick.capitolId && !mil)
                                                        : (b.capitolId == 0 && b.distFt <= 5280.0);
                    if (!in)
                        continue;
                    sampleSpecies(b.ptr, 1u);
                }
            }
            if (speciesCounts.isEmpty())
                sampleSpecies(anchor.ptr, std::max<uint32_t>(1u, std::max<uint32_t>(anchor.residents, anchor.population)));

            QVector<QPair<QString, uint32_t>> pairs;
            pairs.reserve(speciesCounts.size());
            for (auto it = speciesCounts.constBegin(); it != speciesCounts.constEnd(); ++it)
                pairs.append({it.key(), it.value()});
            city.residentSpecies = formatResidentSpeciesWeights(pairs);
        }
        city.hasMorale = at.bdMorale && (anchor.industry == kIidCapitol || anchor.industry == kIidBaseHeadquarters);
        if (city.hasMorale)
            city.moraleX100 = float(ship::readAt<qint8>(anchor.ptr, at.bdMorale));

        // Outdoors a person without a suit takes damage once a second unless the world's air is breathable, whatever the species
        // (danpc.cpp:1042-1048, daperson.cpp:8899-8907, dacreature.cpp:6897, daatom.cpp:3977-3983). A gas giant never is
        // (daworld.h:705). DaBd::m_HasAir says something else: whether the city has air in store.
        const uint32_t kind = kindOf(world);
        city.hasAir = kind == 2u ? (!g.ringBreathable || g.ringBreathable(world)) : kind == 1u && g.globeBreathable && g.globeBreathable(world);

        const ship::Point here{player[0], player[1], player[2]};
        city.sunLevel = m_rawSunLevel;
        city.sunElevRad = m_sunElevRad;

        // A gas giant has neither wind nor weather of its own (daworldgasgiant.cpp:5896, :5976).
        const auto windAt = kind == 2u ? g.ringWindAt : g.globeWindAt;
        const auto weatherAt = kind == 2u ? g.ringWeatherAt : g.globeWeatherAt;
        const auto profileOf = kind == 2u ? g.ringWxProfile : g.globeWxProfile;
        const auto placeOf = kind == 2u ? g.ringLLOfLoc : g.sphereLLOfLoc;
        AuGlobeLL ll = {};
        if (kind != 3u && placeOf && placeOf(world, &ll, &here)) {
            const AuGlobeLLF llf{float(ll.lat), float(ll.lon)};
            const QPointF windMph = invokeWindAt(windAt, world, &llf);
            constexpr float kMphToFps = 5280.f / 3600.f;
            city.windFps[0] = float(windMph.x()) * kMphToFps;
            city.windFps[1] = float(windMph.y()) * kMphToFps;
            if (weatherAt && profileOf && g.wxProfileCondition) {
                float rh = 0.f, oat = 0.f, bar = 0.f, severity = 0.f;
                weatherAt(world, &llf, float(m_shape.altitudeMsl(player)), &rh, &oat, &bar);
                alignas(16) uint8_t profile[256] = {}; // AuWxProfile has 84 bytes
                profileOf(profile, world);
                const float mph = float(std::hypot(windMph.x(), windMph.y()));
                city.wxCondition = uint32_t(std::max(0, g.wxProfileCondition(profile, rh, oat, mph, &severity)));
                city.hasWeather = true;
            }
            if (g.wxHazardAt) {
                float intensity = 0.f;
                bool active = false;
                const int hazard = g.wxHazardAt(world, coordinatedMsecs(), &intensity, &active);
                city.hazardKind = active && hazard > 0 ? uint32_t(hazard) : 0u;
                city.hasWeather = true;
            }
            if (m_inEnclosure) { // no rain under a dome
                city.wxCondition = 0u;
                city.hazardKind = 0u;
            }
        }
    }
    QMutexLocker locker(&m_lock);
    for (auto it = newDna.constBegin(); it != newDna.constEnd(); ++it) {
        if (m_speciesDna.size() >= kMaxSpeciesDnaCache && !m_speciesDna.contains(it.key()))
            break;
        m_speciesDna.insert(it.key(), it.value());
    }
    if (!m_hasTestCity) {
        m_hasCity = pick.anchor >= 0;
        m_city = city;
    }
}

void WorldNav::readRoads(const void* world, const double player[3], double nowSec)
{
    const Game& g = m_game;
    const Offsets& at = g.at;
    const auto locOf = kindOf(world) == 2u ? g.ringLocOfLL : g.sphereLocOfLL;
    if (!at.worldGeologyLock || !at.worldGeologicalFeatures || g.geoTypeSlot < 0 || !locOf)
        return;
    QVector<OsmRoadSegment> roads;
    {
        QReadLocker locker(reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(world)) + at.worldGeologyLock));
        const char* d = ship::readAt<const char*>(world, at.worldGeologicalFeatures);
        const int begin = d ? ship::readAt<int>(d, 8) : 0, end = d ? ship::readAt<int>(d, 12) : 0;
        const double moved = std::hypot(std::hypot(player[0] - m_roadStamp.from[0], player[1] - m_roadStamp.from[1]), player[2] - m_roadStamp.from[2]);
        if (m_roadStamp.world == world && m_roadStamp.list == d && m_roadStamp.begin == begin && m_roadStamp.end == end && moved < 300.0 &&
            nowSec >= m_roadStamp.sec && nowSec - m_roadStamp.sec < 15.0)
            return;
        m_roadStamp = RoadStamp{world, d, begin, end, nowSec, {player[0], player[1], player[2]}};
        void* const* features = d ? reinterpret_cast<void* const*>(d + 0x10) : nullptr;
        for (int i = begin; begin >= 0 && i < end && end - begin < 65536; ++i) {
            const void* f = features[i];
            uint32_t flags = 0u;
            if (!f)
                continue;
            const uint8_t type = ship::entryOf<uint8_t (*)(const void*)>(f, g.geoTypeSlot)(f);
            if (!classifyRoadFeature(type, false, false, &flags))
                continue;
            // AuGeoRoadGrade (atom/core/augeologicalfeature.h:1311): the end, its altitude, construction, slab, the start, its
            // altitude, a time, the width.
            classifyRoadFeature(type, ship::readAt<quint8>(f, 0x20) != 0, ship::readAt<const void*>(f, 0x18) != nullptr, &flags);
            const float width = ship::readAt<float>(f, 0x38);
            OsmRoadSegment seg = {};
            seg.road_type = type;
            seg.flags = flags;
            seg.width_ft = std::isfinite(width) ? width : 0.f;
            const auto endPoint = [&](int llAt, int altAt, float* alt, float xyz[3]) {
                const AuGlobeLLF llf = ship::readAt<AuGlobeLLF>(f, llAt);
                const AuGlobeLL ll{double(llf.lat), double(llf.lon)};
                const float msl = ship::readAt<float>(f, altAt);
                *alt = std::isfinite(msl) ? msl : 0.f;
                ship::Point p = {};
                locOf(&p, world, &ll);
                raisedTo(m_shape, &p.x, *alt, xyz);
            };
            endPoint(0x24, 0x2c, &seg.start_alt_msl, seg.start_xyz);
            endPoint(0x08, 0x10, &seg.end_alt_msl, seg.end_xyz);
            roads.append(seg);
        }
    }
    keepNearest(&roads, kMaxRoads, player);
    QMutexLocker locker(&m_lock);
    if (!m_hasTestRoads)
        m_roads = roads;
}

void WorldNav::updateSummary()
{
    const auto follow = [](uint32_t* shown, uint32_t now) {
        const uint32_t apart = now > *shown ? now - *shown : *shown - now;
        if ((now == 0) != (*shown == 0) || apart > std::max(5u, now / 10u)) {
            uint32_t step = 1;
            while (now / step >= 100u)
                step *= 10u;
            *shown = (now + step / 2u) / step * step;
        }
    };
    QMutexLocker locker(&m_lock);
    follow(&m_shownBuildings, uint32_t(m_facts.size()));
    follow(&m_shownResidents, m_hasCity ? m_city.residents : 0u);
    const char* kind = m_worldKind == 2u ? "ring section" : m_worldKind == 3u ? "gas giant" : "globe";
    m_summary = QStringLiteral("%1, %2 buildings, ").arg(QLatin1String(kind)).arg(m_shownBuildings);
    m_summary += m_hasCity ? QStringLiteral("city found, %1 residents").arg(m_shownResidents) : QStringLiteral("no city near");
    if (m_hasCity && !m_city.residentSpecies.isEmpty())
        m_summary += QStringLiteral(" (%1)").arg(m_city.residentSpecies);
}

QString WorldNav::summary() const
{
    QMutexLocker locker(&m_lock);
    return m_summary;
}

float WorldNav::worldSunlight() const
{
    QMutexLocker locker(&m_lock);
    return m_worldSunlight;
}

void WorldNav::worldAtmosphere(float outAmbientRgb[3], float outFogRgb[3], float* outFogDensity,
                               float* outSunlight, bool* outHasSceneAmbient) const
{
    QMutexLocker locker(&m_lock);
    if (outAmbientRgb)
        std::memcpy(outAmbientRgb, m_ambientRgb, sizeof m_ambientRgb);
    if (outFogRgb)
        std::memcpy(outFogRgb, m_fogRgb, sizeof m_fogRgb);
    if (outFogDensity)
        *outFogDensity = m_fogDensity;
    if (outSunlight)
        *outSunlight = m_worldSunlight;
    if (outHasSceneAmbient)
        *outHasSceneAmbient = m_hasSceneAmbient;
}

bool WorldNav::lookupSpeciesDna(const QString& speciesName, QByteArray* outDnaBytes) const
{
    const QString key = speciesName.trimmed().toLower();
    if (key.isEmpty())
        return false;
    QMutexLocker locker(&m_lock);
    const auto it = m_speciesDna.constFind(key);
    if (it != m_speciesDna.constEnd() && !it->isEmpty()) {
        if (outDnaBytes)
            *outDnaBytes = *it;
        return true;
    }
    if (m_aboardShip != 0) {
        const auto sit = m_shipWalk.constFind(m_aboardShip);
        if (sit != m_shipWalk.constEnd()) {
            const auto dit = sit->speciesDna.constFind(key);
            if (dit != sit->speciesDna.constEnd() && !dit->isEmpty()) {
                if (outDnaBytes)
                    *outDnaBytes = *dit;
                return true;
            }
        }
    }
    for (auto sit = m_shipWalk.constBegin(); sit != m_shipWalk.constEnd(); ++sit) {
        const auto dit = sit->speciesDna.constFind(key);
        if (dit != sit->speciesDna.constEnd() && !dit->isEmpty()) {
            if (outDnaBytes)
                *outDnaBytes = *dit;
            return true;
        }
    }
    return false;
}

void WorldNav::refreshWorldLive(const void* atom, const void* sceneAtom, double nowSec)
{
    if (!m_game.bound)
        return;
    const void* world = worldAround(atom);
    if (!world) {
        QMutexLocker locker(&m_lock);
        if (m_worldAtom != nullptr || m_worldKind != 0u || m_hasWorldFrame || m_hasPlayer || !m_facts.isEmpty())
            clearLiveWorldLocked();
        return;
    }
    const uint32_t worldId = m_game.at.atomId ? ship::readAt<uint32_t>(world, m_game.at.atomId) : 0u;
    const bool isNew = world != m_worldAtom || worldId != m_worldAtomId || m_worldKind == 0u;
    const bool due = isNew || m_lastWorldRefreshSec < 0.0 || nowSec < m_lastWorldRefreshSec || nowSec - m_lastWorldRefreshSec >= 1.0;
    if (!due && m_pending.isEmpty())
        return;

    double player[3] = {m_player[0], m_player[1], m_player[2]};
    const bool placed = playerPlace(sceneAtom, world, player);
    if (due) {
        const bool enclosed = placed && queryEnclosureId(m_game.enclosureContaining, world, player) != 0u;
        const uint32_t kind = kindOf(world);
        const WorldShape shape = worldShapeOf(world, kind, m_game.sphereLocOfLL, m_game.ringLocOfLL);
        const auto water = kind == 2u ? m_game.ringWater : m_game.globeWater;
        const bool hasSea = kind == 3u || !water || water(world) != 0;

        float rawSun = 1.f;
        float sunElevRad = 0.f;
        float sunPhase = 0.f;
        float ambRgb[3] = {};
        float fogDensity = 0.f;
        float fogRgb[3] = {};
        if (placed) {
            const ship::Point here{player[0], player[1], player[2]};
            const auto sunlight = kind == 2u ? m_game.ringQuerySunlight : kind == 3u ? m_game.gasQuerySunlight : m_game.globeQuerySunlight;
            if (sunlight) {
                const float s = sunlight(world, &here);
                if (std::isfinite(s))
                    rawSun = s;
            }
            if (m_game.findEnvironment && m_game.findStar && m_game.envTransform) {
                if (const void* env = m_game.findEnvironment(world)) {
                    if (const void* star = m_game.findStar(env)) {
                        alignas(16) uint8_t worldMat[320] = {}; // AuMatrix4x4 is 264 bytes
                        alignas(16) uint8_t starMat[320] = {};
                        m_game.envTransform(worldMat, world);
                        m_game.envTransform(starMat, star);
                        double ringRot = 0.0;
                        if (kind == 2u && m_game.ringCalcAngleOfRotation) {
                            const void* refSec = m_game.findRingRefSection ? m_game.findRingRefSection(star) : nullptr;
                            ringRot = m_game.ringCalcAngleOfRotation(refSec ? refSec : world);
                        }
                        computeSunState(shape, player, reinterpret_cast<const double*>(worldMat),
                                        reinterpret_cast<const double*>(starMat), ringRot, &sunElevRad, &sunPhase);
                    }
                }
            }
            bool gotSceneAmb = false;
            if (sceneAtom && m_game.worldSceneRenderParams) {
                float ar = 0.f, ag = 0.f, ab = 0.f, fd = 0.f, fr = 0.f, fg = 0.f, fb = 0.f;
                bool sunsBlocked = false;
                m_game.worldSceneRenderParams(world, sceneAtom, &ar, &ag, &ab, &fd, &fr, &fg, &fb, false, &sunsBlocked);
                ambRgb[0] = std::isfinite(ar) ? std::clamp(ar, 0.f, 1.f) : 0.f;
                ambRgb[1] = std::isfinite(ag) ? std::clamp(ag, 0.f, 1.f) : 0.f;
                ambRgb[2] = std::isfinite(ab) ? std::clamp(ab, 0.f, 1.f) : 0.f;
                fogDensity = std::isfinite(fd) && fd > 0.f ? fd : 0.f;
                fogRgb[0] = std::isfinite(fr) ? std::clamp(fr, 0.f, 1.f) : 0.f;
                fogRgb[1] = std::isfinite(fg) ? std::clamp(fg, 0.f, 1.f) : 0.f;
                fogRgb[2] = std::isfinite(fb) ? std::clamp(fb, 0.f, 1.f) : 0.f;
                gotSceneAmb = true;
            }
            if (gotSceneAmb) {
                // Keep track for lock-guarded publish below.
            }
        }
        const bool hasSceneAmb = placed && sceneAtom && (m_game.worldSceneRenderParams != nullptr);
        const float worldSun = std::clamp(rawSun, 0.f, 1.f);

        QMutexLocker locker(&m_lock);
        if (isNew)
            clearLiveWorldLocked();
        m_worldAtom = world;
        m_worldAtomId = worldId;
        m_worldKind = kind;
        m_shape = shape;
        m_hasSea = hasSea;
        m_lastWorldRefreshSec = nowSec;
        if (placed) {
            std::memcpy(m_player, player, sizeof m_player);
            m_rawSunLevel = rawSun;
            m_worldSunlight = worldSun;
            m_sunElevRad = sunElevRad;
            m_sunPhase = sunPhase;
            std::memcpy(m_ambientRgb, ambRgb, sizeof m_ambientRgb);
            m_hasSceneAmbient = hasSceneAmb;
            m_fogDensity = fogDensity;
            std::memcpy(m_fogRgb, fogRgb, sizeof m_fogRgb);
        }
        m_hasPlayer = m_hasPlayer || placed;
        m_inEnclosure = enclosed;
    }
    if (!m_hasPlayer)
        return; // without a place there is no "near"
    if (due)
        listBuildings(world, player, nowSec);
    readPending(world, nowSec, isNew ? 0.004 : 0.001);
    if (!due && !m_pending.isEmpty())
        return;
    publishBuildings(player);
    publishCity(world, player);
    readRoads(world, player, nowSec);
    updateSummary();
}

uint32_t WorldNav::resolveSurfaceZ(const float at[3], float refAltMsl, uint32_t platformHint,
                                   const QVector<SurfaceCandidate>& candidates, OsmSurfaceSample* out)
{
    if (!at || !out || out->size < sizeof(uint32_t) || candidates.isEmpty())
        return 0;

    const float targetAlt = std::isfinite(refAltMsl) ? refAltMsl : at[2];
    const SurfaceCandidate* best = nullptr;
    float bestDelta = 0.f;
    int bestPrio = 99;
    bool bestPlatformMatched = false;

    for (const SurfaceCandidate& c : candidates) {
        const float delta = std::fabs(c.altMsl - targetAlt);
        // Only honor platformHint when vertically close to refAltMsl so falling actors never snap upward onto aerial decks.
        const bool platMatch = (platformHint != 0 && c.kind == OSM_SURFACE_PLATFORM && c.platformId == platformHint &&
                                delta <= kMaxPlatformSnapDistFt);
        const int prio = surfacePriority(c.kind);

        bool take = false;
        if (!best) {
            take = true;
        } else if (platMatch && !bestPlatformMatched) {
            take = true;
        } else if (platMatch == bestPlatformMatched) {
            // Pick surface closest to refAltMsl; break ties by priority (platform > road/bridge/tunnel > terrain).
            if (delta + 0.05f < bestDelta)
                take = true;
            else if (std::fabs(delta - bestDelta) <= 0.05f && prio < bestPrio)
                take = true;
        }
        if (take) {
            best = &c;
            bestDelta = delta;
            bestPrio = prio;
            bestPlatformMatched = platMatch;
        }
    }
    if (!best)
        return 0;

    const uint32_t callerSize = out->size;
    OsmSurfaceSample ss = {};
    ss.size = sizeof(OsmSurfaceSample);
    ss.has_surface = 1u;
    ss.surface_kind = best->kind;
    ss.pavement_type = best->pavementType;
    ss.platform_id = best->platformId;
    ss.alt_msl = best->altMsl;
    ss.sea_depth_ft = best->seaDepthFt;
    std::memcpy(ss.surface_xyz, best->xyz, sizeof(ss.surface_xyz));
    std::memcpy(ss.normal, best->normal, sizeof(ss.normal));
    std::memcpy(ss.north, best->north, sizeof(ss.north));
    std::memcpy(ss.east, best->east, sizeof(ss.east));
    std::memcpy(ss.up, best->up, sizeof(ss.up));
    copySingleSized(out, callerSize, &ss, sizeof(ss));
    return 1u;
}

uint32_t WorldNav::shipWalkRooms(OsmShip ship, OsmWalkRoom* out, uint32_t stride, uint32_t most) const
{
    QMutexLocker locker(&m_lock);
    const auto it = m_shipWalk.constFind(ship);
    if (it == m_shipWalk.constEnd())
        return 0;
    const bool aboardNow = it->isAboard || (m_aboardShip != 0 && m_aboardShip == ship);
    if (!canAccessShipWalk(aboardNow, m_playerEmpireId, it->empireId, it->isOpenAccess))
        return 0;
    return copyStride(it->rooms, kMaxWalkItems, out, stride, most);
}

uint32_t WorldNav::shipWalkEdges(OsmShip ship, OsmWalkEdge* out, uint32_t stride, uint32_t most) const
{
    QMutexLocker locker(&m_lock);
    const auto it = m_shipWalk.constFind(ship);
    if (it == m_shipWalk.constEnd())
        return 0;
    const bool aboardNow = it->isAboard || (m_aboardShip != 0 && m_aboardShip == ship);
    if (!canAccessShipWalk(aboardNow, m_playerEmpireId, it->empireId, it->isOpenAccess))
        return 0;
    return copyStride(it->edges, kMaxWalkItems, out, stride, most);
}

uint32_t WorldNav::shipWalkSpots(OsmShip ship, OsmWalkSpot* out, uint32_t stride, uint32_t most) const
{
    QMutexLocker locker(&m_lock);
    const auto it = m_shipWalk.constFind(ship);
    if (it == m_shipWalk.constEnd())
        return 0;
    const bool aboardNow = it->isAboard || (m_aboardShip != 0 && m_aboardShip == ship);
    if (!canAccessShipWalk(aboardNow, m_playerEmpireId, it->empireId, it->isOpenAccess))
        return 0;
    return copyStride(it->spots, kMaxWalkItems, out, stride, most);
}

uint32_t WorldNav::shipFloorSample(OsmShip ship, const float at[3], const float up[3], OsmFloorSample* out) const
{
    if (!at || !out || out->size < sizeof(uint32_t))
        return 0;

    ShipWalkData walk;
    LiveShipRef live;
    bool isTest = false;
    const void* scene = nullptr;
    {
        QMutexLocker locker(&m_lock);
        const auto it = m_shipWalk.constFind(ship);
        if (it == m_shipWalk.constEnd())
            return 0;
        const bool aboardNow = it->isAboard || (m_aboardShip != 0 && m_aboardShip == ship);
        if (!canAccessShipWalk(aboardNow, m_playerEmpireId, it->empireId, it->isOpenAccess))
            return 0;
        walk = *it;
        isTest = m_shipWalkForTestKeys.contains(ship);
        live = m_liveShips.value(ship);
        scene = m_sceneAtom;
    }

    const uint32_t callerSize = out->size;
    OsmFloorSample sample = {};
    sample.size = sizeof(OsmFloorSample);
    double ux = (up && std::isfinite(up[0])) ? double(up[0]) : 0.0;
    double uy = (up && std::isfinite(up[1])) ? double(up[1]) : 0.0;
    double uz = (up && std::isfinite(up[2])) ? double(up[2]) : 1.0;
    const double ulen = std::sqrt(ux * ux + uy * uy + uz * uz);
    if (ulen > 1e-6 && std::isfinite(ulen)) {
        ux /= ulen;
        uy /= ulen;
        uz /= ulen;
    } else {
        ux = 0.0; uy = 0.0; uz = 1.0;
    }
    sample.normal[0] = float(ux);
    sample.normal[1] = float(uy);
    sample.normal[2] = float(uz);

    const Game& g = m_game;
    const void* root = scene && g.findEnvironment ? g.findEnvironment(scene) : nullptr;
    if (!isTest && g.bound && isLive(root, live.ptr, live.atomId) && *static_cast<const quintptr*>(live.ptr) == g.scVtbl) {
        struct DesignLock
        {
            const Game& g;
            const void* sc;
            const void* parts = nullptr;
            DesignLock(const Game& game, const void* ship) : g(game), sc(ship)
            {
                if (const void* design = g.scLockDesign(sc))
                    parts = g.scDesignParts(design);
            }
            ~DesignLock() { g.scUnlockDesign(sc); } // also after a null design (dasc.cpp LockDesign)
        };
        const bool canLock = g.scLockDesign && g.scUnlockDesign && g.scDesignParts;
        // AuScOldPlan::m_Model: a ship from the old designer, which the game walks by its own plan (dasc.cpp:62).
        const auto oldPlanModel = [&g](const void* parts, const void** plan) -> const void* {
            *plan = parts && g.scPartsOldPlan ? g.scPartsOldPlan(parts) : nullptr;
            return *plan ? ship::readAt<const void*>(*plan, 0x1f0) : nullptr;
        };
        const ship::Point pt{double(at[0]), double(at[1]), double(at[2])};
        const ship::Point upPt{ux, uy, uz};
        double htAbv = 0.0;
        bool inGravWell = false;
        bool onStairs = false;
        ship::Point n{0.0, 0.0, 0.0};
        if (g.scFloorHt && g.scFloorHt(live.ptr, &pt, &upPt, &htAbv, &inGravWell, &onStairs, &n, true, nullptr) && std::isfinite(htAbv)) {
            double nx = ux, ny = uy, nz = uz, align = 1.0;
            const double nlen = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            if (nlen > 1e-5 && std::isfinite(nlen)) {
                align = (n.x * ux + n.y * uy + n.z * uz) / nlen;
                const double sign = align < 0.0 ? -1.0 : 1.0;
                nx = sign * n.x / nlen;
                ny = sign * n.y / nlen;
                nz = sign * n.z / nlen;
                align = std::fabs(align);
            }
            if (align > 0.65) {
                const ship::Point foot{pt.x - ux * htAbv, pt.y - uy * htAbv, pt.z - uz * htAbv};
                uint32_t roomId = 0u;
                bool isOldPlan = false, isOutside = false;
                if (canLock) {
                    const DesignLock design(g, live.ptr);
                    const ship::Point probe{foot.x + ux * 0.25, foot.y + uy * 0.25, foot.z + uz * 0.25};
                    const void* plan = nullptr;
                    if (const void* model = oldPlanModel(design.parts, &plan)) {
                        isOldPlan = true;
                        const ship::Point chest{foot.x + ux * 3.0, foot.y + uy * 3.0, foot.z + uz * 3.0};
                        roomId = g.oldPlanModelRoomIdAt ? uint32_t(g.oldPlanModelRoomIdAt(model, &chest)) : 0u;
                        isOutside = g.oldPlanModelRoomIdAt && roomId == 0u;
                    } else if (design.parts && g.scPartsRoomVoidContainingLoc) {
                        roomId = uint32_t(g.scPartsRoomVoidContainingLoc(design.parts, &probe));
                    }
                }
                bool blocked = isOutside;
                // On an old plan the game opens every unlocked door that such a step meets, whoever takes it (dasc.cpp:7484).
                if (!blocked && !isOldPlan && g.scIsPathBlocked) {
                    const ship::Point low{foot.x + ux * 0.5, foot.y + uy * 0.5, foot.z + uz * 0.5};
                    const ship::Point high{foot.x + ux * 5.2, foot.y + uy * 5.2, foot.z + uz * 5.2};
                    ship::Point hitAt = {}, hitNorm = {};
                    // The ship stands in for the walker: the game reads through the walker at once (dasc.cpp:7386), and a person
                    // would open the automatic doors nearby (daperson.h:622, daatom.h:1597).
                    blocked = g.scIsPathBlocked(live.ptr, &low, &high, &hitAt, &hitNorm, live.ptr);
                }
                const float foot3[3] = {float(foot.x + ux * 0.25), float(foot.y + uy * 0.25), float(foot.z + uz * 0.25)};
                if (roomId == 0u) // a room made of Part_Room has no void to be found by
                    roomId = ship::smallestContainingRoomId(walk.rooms, foot3);
                // Reject cells whose body column [0.9..6.0 ft] overlaps a collisionless interior MESH prop.
                if (!blocked) {
                    const float fx = float(foot.x);
                    const float fy = float(foot.y);
                    const float fz0 = float(foot.z + uz * 0.9);
                    const float fz1 = float(foot.z + uz * 6.0);
                    const float zLo = std::min(fz0, fz1);
                    const float zHi = std::max(fz0, fz1);
                    constexpr float kPad = 0.55f;
                    for (const PropObstacleBox& ob : qAsConst(walk.propObstacles)) {
                        if (roomId != 0u && ob.roomId != 0u && ob.roomId != roomId) continue;
                        if (fx + kPad >= ob.min[0] && fx - kPad <= ob.max[0] &&
                            fy + kPad >= ob.min[1] && fy - kPad <= ob.max[1] &&
                            zHi >= ob.min[2] && zLo <= ob.max[2]) {
                            blocked = true;
                            break;
                        }
                    }
                }
                // The boxes of the rooms, below, know nothing of what stands in the way.
                if (blocked)
                    return 0;
                sample.has_floor = 1u;
                sample.floor_z = float(pt.x * ux + pt.y * uy + pt.z * uz - htAbv);
                sample.ceiling_z = sample.floor_z + 8.f;
                sample.normal[0] = float(nx);
                sample.normal[1] = float(ny);
                sample.normal[2] = float(nz);
                sample.in_gravity_well = inGravWell ? 1u : 0u;
                sample.room_id = roomId;
                for (const OsmWalkRoom& r : qAsConst(walk.rooms)) {
                    if (roomId != 0u && r.room_id == roomId) {
                        std::memcpy(sample.room_name, r.name, sizeof(sample.room_name));
                        sample.ceiling_z = r.bbox_max[2];
                        break;
                    }
                }
                copySingleSized(out, callerSize, &sample, sizeof(sample));
                return 1u;
            }
        }
    }

    // Pick the smallest-volume containing room bbox.
    const OsmWalkRoom* best = nullptr;
    double bestVol = std::numeric_limits<double>::max();
    for (const OsmWalkRoom& r : qAsConst(walk.rooms)) {
        if (at[0] >= r.bbox_min[0] && at[0] <= r.bbox_max[0] &&
            at[1] >= r.bbox_min[1] && at[1] <= r.bbox_max[1] &&
            at[2] >= r.bbox_min[2] - 0.5f && at[2] <= r.bbox_max[2] + 0.5f) {
            const double vol = double(std::max(0.f, r.bbox_max[0] - r.bbox_min[0])) *
                               double(std::max(0.f, r.bbox_max[1] - r.bbox_min[1])) *
                               double(std::max(0.f, r.bbox_max[2] - r.bbox_min[2]));
            if (!best || vol < bestVol) {
                best = &r;
                bestVol = vol;
            }
        }
    }
    if (!best)
        return 0;
    sample.has_floor = 1u;
    sample.floor_z = best->bbox_min[2];
    sample.ceiling_z = best->bbox_max[2];
    sample.room_id = best->room_id;
    std::memcpy(sample.room_name, best->name, sizeof(sample.room_name));
    sample.normal[0] = best->gravity_up[0];
    sample.normal[1] = best->gravity_up[1];
    sample.normal[2] = best->gravity_up[2];
    sample.in_gravity_well = (best->gravity_type != 2u) ? 1u : 0u;
    copySingleSized(out, callerSize, &sample, sizeof(sample));
    return 1u;
}

uint32_t WorldNav::shipRoster(OsmShip ship, OsmRosterEntry* out, uint32_t stride, uint32_t most) const
{
    QMutexLocker locker(&m_lock);
    const auto it = m_shipWalk.constFind(ship);
    if (it == m_shipWalk.constEnd())
        return 0;
    const bool aboardNow = it->isAboard || (m_aboardShip != 0 && m_aboardShip == ship);
    if (!canAccessShipWalk(aboardNow, m_playerEmpireId, it->empireId, it->isOpenAccess))
        return 0;
    return copyStride(it->roster, kMaxWalkItems, out, stride, most);
}

uint32_t WorldNav::cityInfo(OsmCityInfo* out) const
{
    if (!out || out->size < sizeof(uint32_t))
        return 0;
    QMutexLocker locker(&m_lock);
    if (!m_hasCity)
        return 0;
    buildCityInfo(m_city, m_playerEmpireId, out);
    return 1u;
}

uint32_t WorldNav::cityBuildings(OsmBuildingInfo* out, uint32_t stride, uint32_t most) const
{
    QMutexLocker locker(&m_lock);
    const uint32_t total = std::min(uint32_t(m_cityBuildings.size()), kMaxBuildings);
    if (out && stride > 0) {
        const uint32_t n = std::min(total, most);
        const size_t bytes = std::min<size_t>(stride, sizeof(OsmBuildingInfo));
        const size_t entOff = offsetof(OsmBuildingInfo, entrances);
        const uint32_t maxEnt = (bytes > entOff) ? uint32_t((bytes - entOff) / sizeof(OsmBuildingInfo::entrances[0])) : 0u;
        for (uint32_t i = 0; i < n; ++i) {
            OsmBuildingInfo bi = {};
            buildBuildingInfo(m_cityBuildings[int(i)], &bi);
            if (bi.entrance_count > maxEnt)
                bi.entrance_count = maxEnt;
            std::memcpy(reinterpret_cast<char*>(out) + size_t(i) * stride, &bi, bytes);
        }
    }
    return total;
}

uint32_t WorldNav::worldRoads(OsmRoadSegment* out, uint32_t stride, uint32_t most) const
{
    QMutexLocker locker(&m_lock);
    return copyStride(m_roads, kMaxRoads, out, stride, most);
}

uint32_t WorldNav::cityFences(OsmFenceSegment* out, uint32_t stride, uint32_t most) const
{
    QMutexLocker locker(&m_lock);
    return copyStride(m_fences, kMaxFences, out, stride, most);
}

uint32_t WorldNav::buildingWalkRooms(OsmBuilding building, OsmWalkRoom* out, uint32_t stride, uint32_t most) const
{
    const Buildings* bds = nullptr;
    uint32_t playerEmp = 0;
    OsmBuilding insideBd = 0;
    {
        QMutexLocker locker(&m_lock);
        bds = m_buildings;
        playerEmp = m_playerEmpireId;
        insideBd = m_insideBuilding;
    }
    const bool insideMatch = (insideBd != 0 && insideBd == building);
    if (!bds || building == 0 || (!insideMatch && !bds->isAccessibleToPlayer(building, playerEmp)))
        return 0;
    return bds->walkRooms(building, out, stride, most);
}

uint32_t WorldNav::buildingWalkEdges(OsmBuilding building, OsmWalkEdge* out, uint32_t stride, uint32_t most) const
{
    const Buildings* bds = nullptr;
    uint32_t playerEmp = 0;
    OsmBuilding insideBd = 0;
    {
        QMutexLocker locker(&m_lock);
        bds = m_buildings;
        playerEmp = m_playerEmpireId;
        insideBd = m_insideBuilding;
    }
    const bool insideMatch = (insideBd != 0 && insideBd == building);
    if (!bds || building == 0 || (!insideMatch && !bds->isAccessibleToPlayer(building, playerEmp)))
        return 0;
    return bds->walkEdges(building, out, stride, most);
}

uint32_t WorldNav::buildingWalkSpots(OsmBuilding building, OsmWalkSpot* out, uint32_t stride, uint32_t most) const
{
    const Buildings* bds = nullptr;
    uint32_t playerEmp = 0;
    OsmBuilding insideBd = 0;
    {
        QMutexLocker locker(&m_lock);
        bds = m_buildings;
        playerEmp = m_playerEmpireId;
        insideBd = m_insideBuilding;
    }
    const bool insideMatch = (insideBd != 0 && insideBd == building);
    if (!bds || building == 0 || (!insideMatch && !bds->isAccessibleToPlayer(building, playerEmp)))
        return 0;
    return bds->walkSpots(building, out, stride, most);
}

uint32_t WorldNav::buildingPartsTagged(OsmBuilding building, const QString& tag, OsmTaggedPart* out, uint32_t stride, uint32_t most) const
{
    const Buildings* bds = nullptr;
    uint32_t playerEmp = 0;
    OsmBuilding insideBd = 0;
    {
        QMutexLocker locker(&m_lock);
        bds = m_buildings;
        playerEmp = m_playerEmpireId;
        insideBd = m_insideBuilding;
    }
    const bool insideMatch = (insideBd != 0 && insideBd == building);
    if (!bds || building == 0 || (!insideMatch && !bds->isAccessibleToPlayer(building, playerEmp)))
        return 0;
    return bds->partsTagged(building, tag, out, stride, most);
}

uint32_t WorldNav::worldSurfaceSample(const float at[3], float refAltMsl, uint32_t platformHint, OsmSurfaceSample* out) const
{
    if (!at || !out || out->size < sizeof(uint32_t))
        return 0;

    QVector<SurfaceCandidate> cands;
    const void* world = nullptr;
    const void* scene = nullptr;
    WorldShape shape;
    bool hasSea = false;
    QVector<LiveBuildingRef> liveBds;
    const Buildings* bds = nullptr;
    OsmBuilding insideBd = 0;
    {
        QMutexLocker locker(&m_lock);
        cands = m_surfaceCandidates;
        world = m_worldAtom;
        scene = m_sceneAtom;
        shape = m_shape;
        hasSea = m_hasSea;
        liveBds = m_liveBuildings;
        bds = m_buildings;
        insideBd = m_insideBuilding;
    }
    if (!cands.isEmpty())
        return resolveSurfaceZ(at, refAltMsl, platformHint, cands, out);

    const Game& g = m_game;
    if (!g.bound || !world || !scene || shape.kind == 0u || worldAround(scene) != world)
        return 0;
    const Offsets& off = g.at;
    const double p[3] = {double(at[0]), double(at[1]), double(at[2])};
    const ship::Point pt{p[0], p[1], p[2]};
    AuGlobeLL ll = {};
    const auto placeOf = shape.kind == 2u ? g.ringLLOfLoc : g.sphereLLOfLoc;
    if (!placeOf || !placeOf(world, &ll, &pt))
        return 0;

    // The step up the game allows itself when it looks for the road under somebody (augeologicalfeature.cpp:473).
    constexpr double kRoadStepFt = 1.5;
    const bool hasRef = std::isfinite(refAltMsl);
    QVector<SurfaceCandidate> found;
    double terrain = std::numeric_limits<double>::quiet_NaN();
    bool paved = false;
    int pavement = -1;
    {
        // Told the altitude, the game's own terrain answers with the road, bridge or tunnel floor there and not with the bridge
        // overhead (augeologicalfeature.cpp:472-500, daatom.cpp:3987).
        struct RoadRefScope
        {
            const Game& g;
            double before = 0.0;
            bool was = false;
            bool used = false;
            RoadRefScope(const Game& game, bool on, double msl) : g(game), used(on && game.setRoadRef && game.roadRef)
            {
                if (used) {
                    was = g.roadRef(&before);
                    g.setRoadRef(true, msl);
                }
            }
            ~RoadRefScope()
            {
                if (used)
                    g.setRoadRef(was, before);
            }
        } const scope(g, hasRef, double(refAltMsl));
        const auto surfaceAltitude = shape.kind == 2u ? g.ringSurfaceAltMsl : g.sphereSurfaceAltMsl;
        if (g.worldTerrainAltMslPave) {
            bool rocks = false, shrubs = false, trees = false;
            int grass = 0;
            uint32_t shrub = 0, tree = 0;
            double shrubMsl = 0.0, treeMsl = 0.0;
            terrain = g.worldTerrainAltMslPave(world, &ll, &rocks, &grass, &shrubs, &trees, &pavement, &shrub, &shrubMsl, &tree, &treeMsl);
            paved = isPavement(pavement);
            // The dais in the middle of the first ring section isn't terrain (daworldringsection.cpp:8158).
            if (shape.kind == 2u && std::fabs(ll.lat) < 0.0175 && std::fabs(ll.lon) < 0.035 && surfaceAltitude) {
                const double dais = surfaceAltitude(world, &ll);
                if (std::isfinite(dais) && dais > terrain)
                    terrain = dais;
            }
        } else if (surfaceAltitude) {
            terrain = surfaceAltitude(world, &ll);
        }
    }
    const bool hasTerrain = std::isfinite(terrain);
    if (hasTerrain) {
        const double depth = seaDepthFor(hasSea, terrain);
        SurfaceCandidate c = surfaceAt(shape, p, terrain, depth > 0.5 ? OSM_SURFACE_SEA_FLOOR : paved ? OSM_SURFACE_PAVEMENT : OSM_SURFACE_TERRAIN);
        c.pavementType = paved ? uint32_t(pavement) : 0u;
        c.seaDepthFt = float(depth);
        found.append(c);
    }
    if (!hasRef && !hasTerrain)
        return 0;
    const double queryAlt = hasRef ? double(refAltMsl) : terrain;

    if (off.worldGeologyLock && off.worldGeologicalFeatures && (g.worldRoadNetSurfaceAt || g.worldRoadNetTubeFloorAt)) {
        const void* features = static_cast<const char*>(world) + off.worldGeologicalFeatures;
        QReadLocker locker(reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(world)) + off.worldGeologyLock));
        float road = 0.f;
        uint8_t material = 0, structure = 0;
        bool onRoad = false;
        if (g.worldRoadNetSurfaceAt && g.worldRoadNetSurfaceAt(world, features, &ll, &road, &material, &onRoad, &structure, queryAlt + kRoadStepFt) &&
            onRoad && std::isfinite(road)) {
            SurfaceCandidate c = surfaceAt(shape, p, road, structure == 1u ? OSM_SURFACE_BRIDGE : structure == 2u ? OSM_SURFACE_TUNNEL : OSM_SURFACE_ROAD_NET);
            c.pavementType = material;
            found.append(c);
        }
        double tube = 0.0;
        if (g.worldRoadNetTubeFloorAt && g.worldRoadNetTubeFloorAt(world, features, &ll, &tube) && std::isfinite(tube) && tube <= queryAlt + kRoadStepFt)
            found.append(surfaceAt(shape, p, tube, OSM_SURFACE_TUNNEL));
    }

    if (g.bdFloorHt && !liveBds.isEmpty()) {
        const SurfaceCandidate q = surfaceAt(shape, p, queryAlt, OSM_SURFACE_PLATFORM);
        for (const LiveBuildingRef& br : qAsConst(liveBds)) {
            if (platformHint != 0 && (br.isPlatform ? br.atomId : br.platformId) != platformHint && (br.isPlatform || br.platformId != 0))
                continue;
            float local[3] = {};
            planetLocalToLocal(br.transform, q.xyz, local);
            if (!hullUnder(local, br.hullMin, br.hullMax, 2.f, br.isPlatform ? 300.f : 4.f) || !isLive(world, br.ptr, br.atomId))
                continue;
            const bool inside = insideBd != 0 ? br.handle == insideBd : bds && bds->aboard(br.handle);
            const auto cast = [&](double fromZ) {
                const ship::Point from{double(local[0]), double(local[1]), fromZ};
                const ship::Point up{0.0, 0.0, 1.0}; // only used inside, where the game means up (auscparts.cpp:23997)
                double height = 0.0;
                bool well = false, stairs = false;
                ship::Point n = {};
                // The scene's person is who it is for: a vehicle in the building reads through a null one (davehicle.cpp:11037).
                if (!g.bdFloorHt(br.ptr, &from, &up, &height, &well, &stairs, &n, inside, scene) || !std::isfinite(height))
                    return false;
                SurfaceCandidate c = surfaceAt(shape, p, queryAlt + (fromZ - double(local[2])) - height, OSM_SURFACE_PLATFORM);
                c.platformId = br.isPlatform ? br.atomId : br.platformId;
                const double nx = br.transform[0] * n.x + br.transform[4] * n.y + br.transform[8] * n.z;
                const double ny = br.transform[1] * n.x + br.transform[5] * n.y + br.transform[9] * n.z;
                const double nz = br.transform[2] * n.x + br.transform[6] * n.y + br.transform[10] * n.z;
                if (nx * c.up[0] + ny * c.up[1] + nz * c.up[2] > 0.1) {
                    c.normal[0] = float(nx);
                    c.normal[1] = float(ny);
                    c.normal[2] = float(nz);
                }
                found.append(c);
                return true;
            };
            // From a little above, or a place exactly on the floor would see through it.
            const double lift = inside ? 1.5 : 3.0;
            if (!cast(double(local[2]) + lift) && br.isPlatform && br.atomId == platformHint && br.hullMax[2] > local[2] &&
                br.hullMax[2] - local[2] <= kMaxPlatformSnapDistFt)
                cast(double(br.hullMax[2]) + 1.0);
        }
    }
    // Tag road-net surfaces that sit directly on a live platform with that platform's ID so mods can distinguish
    // internal platform roads from outside terrain roads across battlements.
    for (SurfaceCandidate& rc : found) {
        if (rc.kind != OSM_SURFACE_ROAD_NET || rc.platformId != 0u)
            continue;
        float bestDz = 6.0f;
        for (const SurfaceCandidate& pc : qAsConst(found)) {
            if (pc.kind != OSM_SURFACE_PLATFORM || pc.platformId == 0u)
                continue;
            const float dz = std::fabs(rc.altMsl - pc.altMsl);
            if (dz <= bestDz) {
                bestDz = dz;
                rc.platformId = pc.platformId;
            }
        }
    }
    return resolveSurfaceZ(at, float(queryAlt), platformHint, found, out);
}

uint32_t WorldNav::worldFrame(OsmWorldFrame* out) const
{
    if (!out || out->size < sizeof(uint32_t))
        return 0;
    const uint32_t callerSize = out->size;
    QMutexLocker locker(&m_lock);
    if (m_hasExplicitWorldFrame) {
        copySingleSized(out, callerSize, &m_worldFrame, sizeof(m_worldFrame));
        return 1u;
    }
    if (!m_hasWorldFrame || !m_worldAtom)
        return 0;
    OsmWorldFrame wf = {};
    wf.size = sizeof(OsmWorldFrame);
    wf.world_id = m_worldAtomId;
    wf.world_kind = m_worldKind;
    wf.radius_ft = float(m_shape.radius);
    wf.utc_s = m_game.bound ? utcSecondsOfDay(coordinatedMsecs()) : 0.f;
    wf.sun_phase = m_sunPhase;
    wf.in_enclosure = m_inEnclosure ? 1u : 0u;
    std::memcpy(wf.ambient_rgb, m_ambientRgb, sizeof wf.ambient_rgb);
    wf.fog_density = m_fogDensity;
    std::memcpy(wf.fog_rgb, m_fogRgb, sizeof wf.fog_rgb);
    copySingleSized(out, callerSize, &wf, sizeof(wf));
    return 1u;
}

void WorldNav::clearLiveWorldLocked()
{
    m_worldAtom = nullptr;
    m_worldAtomId = 0u;
    m_worldKind = 0u;
    m_shape = WorldShape{};
    m_hasSea = false;
    m_inEnclosure = false;
    m_hasPlayer = false;
    m_worldSunlight = 1.f;
    m_rawSunLevel = 1.f;
    m_sunElevRad = 0.f;
    m_sunPhase = 0.f;
    std::memset(m_ambientRgb, 0, sizeof m_ambientRgb);
    m_hasSceneAmbient = false;
    m_fogDensity = 0.f;
    std::memset(m_fogRgb, 0, sizeof m_fogRgb);
    m_hasWorldFrame = false;
    m_lastWorldRefreshSec = -1.0;
    m_facts.clear();
    m_details.clear();
    m_pending.clear();
    m_roadStamp = RoadStamp{};
    m_shownBuildings = 0;
    m_shownResidents = 0;
    m_summary.clear();
    m_speciesDna.clear();
    if (!m_hasTestCity) {
        m_hasCity = false;
        m_city = CitySnapshot{};
    }
    if (!m_hasTestBuildings) {
        m_cityBuildings.clear();
        m_liveBuildings.clear();
    }
    if (!m_hasTestRoads)
        m_roads.clear();
    if (!m_hasTestFences)
        m_fences.clear();
}

void WorldNav::onWorldFrame(const void* worldAtom, const double* projection)
{
    QMutexLocker locker(&m_lock);
    if (worldAtom != m_worldAtom) {
        clearLiveWorldLocked();
        m_worldAtom = worldAtom;
    }
    if (projection) {
        std::memcpy(m_lastProj, projection, sizeof(m_lastProj));
        m_hasWorldFrame = (worldAtom != nullptr);
    }
}

void WorldNav::onWorldProjection(const double* projection)
{
    QMutexLocker locker(&m_lock);
    if (projection) {
        std::memcpy(m_lastProj, projection, sizeof(m_lastProj));
        m_hasWorldFrame = (m_worldAtom != nullptr);
    }
}

void WorldNav::forgetShip(OsmShip ship)
{
    if (!ship)
        return;
    QMutexLocker locker(&m_lock);
    m_shipWalk.remove(ship);
    m_shipWalkForTestKeys.remove(ship);
    m_liveShips.remove(ship);
    if (m_aboardShip == ship)
        m_aboardShip = 0;
}

void WorldNav::setPlayerContextForTest(uint32_t playerEmpireId, OsmShip aboardShip, OsmBuilding insideBuilding)
{
    QMutexLocker locker(&m_lock);
    m_playerEmpireId = playerEmpireId;
    m_aboardShip = aboardShip;
    m_insideBuilding = insideBuilding;
}

void WorldNav::setShipWalkForTest(OsmShip ship, const ShipWalkData& data)
{
    QMutexLocker locker(&m_lock);
    m_shipWalk.insert(ship, data);
    m_shipWalkForTestKeys.insert(ship);
}

void WorldNav::setCityForTest(const CitySnapshot& city)
{
    QMutexLocker locker(&m_lock);
    m_city = city;
    m_hasCity = true;
    m_hasTestCity = true;
}

void WorldNav::setBuildingsForTest(const QVector<BuildingSnapshot>& bds)
{
    QMutexLocker locker(&m_lock);
    m_cityBuildings = bds;
    m_hasTestBuildings = true;
}

void WorldNav::setRoadsForTest(const QVector<OsmRoadSegment>& roads)
{
    QMutexLocker locker(&m_lock);
    m_roads = roads;
    m_hasTestRoads = true;
}

void WorldNav::setFencesForTest(const QVector<OsmFenceSegment>& fences)
{
    QMutexLocker locker(&m_lock);
    m_fences = fences;
    m_hasTestFences = true;
}

void WorldNav::setSurfaceCandidatesForTest(const QVector<SurfaceCandidate>& candidates)
{
    QMutexLocker locker(&m_lock);
    m_surfaceCandidates = candidates;
}

uint32_t WorldNav::empirePersonName(uint32_t empireId, uint32_t seed, uint32_t sex, char* out, uint32_t most) const
{
    if (!out || most == 0)
        return 0;
    out[0] = '\0';

    QString testName;
    {
        QMutexLocker locker(&m_lock);
        testName = m_testEmpireNameOverride;
    }

    const Game& g = m_game;
    const auto choicesFn = g.nlClientChoices;
    const auto choicesDtorFn = g.nlChoicesDtor;
    const auto resolveFn = g.nlChoicesResolve;
    const auto refDtorFn = g.nlRefDtor;
    const auto refListFn = g.nlRefList;
    const auto personNameFn = g.nlPersonName;
    const auto classicFn = g.nlClassic;
    QString resolved;
    if (!testName.isEmpty()) {
        resolved = testName;
    } else if (personNameFn) {
        const void* nameList = nullptr;
        alignas(16) uint8_t choicesBuf[64] = {};
        alignas(16) uint8_t refBuf[32] = {};
        struct DtorGuard
        {
            void (*fn)(void*) = nullptr;
            void* obj = nullptr;
            ~DtorGuard()
            {
                if (fn && obj)
                    fn(obj);
            }
        };
        if (empireId != 0u && choicesFn && choicesDtorFn && resolveFn && refDtorFn && refListFn) {
            choicesFn(choicesBuf, empireId);
            const DtorGuard cg{choicesDtorFn, choicesBuf};
            resolveFn(refBuf, choicesBuf, 0ull, 0ull, 0ull, nullptr);
            const DtorGuard rg{refDtorFn, refBuf};
            nameList = refListFn(refBuf);
            if (nameList) {
                uint32_t dice = seed ? seed : 1u;
                const uint32_t safeSex = (sex <= 2u) ? sex : 0u;
                QStringSret name;
                personNameFn(name.ptr(), nameList, &dice, safeSex);
                resolved = name.take();
            }
        } else if (classicFn) {
            nameList = classicFn();
            if (nameList) {
                uint32_t dice = seed ? seed : 1u;
                const uint32_t safeSex = (sex <= 2u) ? sex : 0u;
                QStringSret name;
                personNameFn(name.ptr(), nameList, &dice, safeSex);
                resolved = name.take();
            }
        }
    }

    if (resolved.isEmpty())
        return 0;
    const QByteArray utf8 = resolved.toUtf8();
    const uint32_t n = std::min<uint32_t>(most - 1u, uint32_t(utf8.size()));
    std::memcpy(out, utf8.constData(), n);
    out[n] = '\0';
    return n;
}

void WorldNav::setEmpireNameOverrideForTest(const QString& name)
{
    QMutexLocker locker(&m_lock);
    m_testEmpireNameOverride = name;
}

void WorldNav::setWorldFrameForTest(const OsmWorldFrame& frame)
{
    QMutexLocker locker(&m_lock);
    m_worldFrame = frame;
    m_worldFrame.size = sizeof(OsmWorldFrame);
    m_hasExplicitWorldFrame = true;
}

} // namespace game

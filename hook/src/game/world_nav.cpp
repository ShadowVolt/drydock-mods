// SPDX-License-Identifier: MIT
#include "world_nav.h"

#include "building.h"
#include "calls.h"
#include "core/binding.h"
#include "design.h"
#include "names.h"
#include "os/os.h"
#include "ship.h"

#include <QDateTime>
#include <QList>
#include <QMutexLocker>
#include <QReadLocker>
#include <QReadWriteLock>
#include <QStringList>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#ifdef __linux__
#include <dlfcn.h>
#endif

namespace game {

namespace {

constexpr uint32_t kMaxWalkItems = 512;
constexpr uint32_t kMaxBuildings = 256;
constexpr uint32_t kMaxRoads = 1024;
constexpr uint32_t kMaxFences = 1024;
constexpr float kMaxPlatformSnapDistFt = 25.f;

uint32_t worldKindOfVtbl(const Binding* game, const void* atom)
{
    if (!game || !atom)
        return 0u;
    const quintptr vptr = *reinterpret_cast<const quintptr*>(atom);
    if (const quintptr g = game->table(names::kWorldGlobeTable); g && vptr == g)
        return 1u;
    if (const quintptr r = game->table(names::kWorldRingSectionTable); r && vptr == r)
        return 2u;
    if (const quintptr s = game->table(names::kWorldSphereTable); s && vptr == s)
        return 3u;
    return 0u;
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

struct EtheriumDeleteGuard
{
    void (*unlock)() = nullptr;
    EtheriumDeleteGuard(void (*lockFn)(), void (*unlockFn)()) : unlock(lockFn && unlockFn ? unlockFn : nullptr)
    {
        if (lockFn && unlockFn)
            lockFn();
    }
    ~EtheriumDeleteGuard()
    {
        if (unlock)
            unlock();
    }
};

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

bool probeVptrGuarded(const void* obj, quintptr* outVptr)
{
    if (!obj || !outVptr)
        return false;
    struct Ctx
    {
        const void* obj;
        quintptr vptr;
    } ctx{obj, 0};
    QString fault;
    const bool ok = os::runGuarded([](void* raw) {
        auto* c = static_cast<Ctx*>(raw);
        c->vptr = *reinterpret_cast<const quintptr*>(c->obj);
    }, &ctx, &fault);
    if (!ok)
        return false;
    *outVptr = ctx.vptr;
    return true;
}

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

double vecLen3(const double v[3])
{
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

void readAuRoadEndPoints(const void* feat, int type, const void* world, uint32_t worldKind,
                         void (*sphereLoc)(void*, const void*, const WorldNav::AuGlobeLL*),
                         void (*ringLoc)(void*, const void*, const WorldNav::AuGlobeLL*),
                         double (*sphereSurf)(const void*, const WorldNav::AuGlobeLL*),
                         double (*ringSurf)(const void*, const WorldNav::AuGlobeLL*),
                         OsmRoadSegment* seg)
{
    // Verified AuGeoRoadGrade offsets across Win 2.0.9/2.0.9.1/2.0.9.6 & Lin 2.0.9.6.
    const WorldNav::AuGlobeLLF endLlf = ship::readAt<WorldNav::AuGlobeLLF>(feat, 0x08);
    const float endMsl = ship::readAt<float>(feat, 0x10);
    const WorldNav::AuGlobeLLF startLlf = ship::readAt<WorldNav::AuGlobeLLF>(feat, 0x24);
    const float startMsl = ship::readAt<float>(feat, 0x2c);
    const float width = ship::readAt<float>(feat, 0x38);

    seg->road_type = uint32_t(type);
    seg->width_ft = std::isfinite(width) ? width : 0.f;
    seg->start_alt_msl = std::isfinite(startMsl) ? startMsl : 0.f;
    seg->end_alt_msl = std::isfinite(endMsl) ? endMsl : 0.f;

    auto convert = [&](const WorldNav::AuGlobeLLF& llf, float targetMsl, float outXyz[3]) {
        const WorldNav::AuGlobeLL ll{double(llf.lat), double(llf.lon)};
        ship::Point p = {};
        if (worldKind == 2u && ringLoc) {
            ringLoc(&p, world, &ll);
            const double surf = ringSurf ? ringSurf(world, &ll) : 0.0;
            const double dAlt = double(targetMsl) - surf;
            const double r = std::sqrt(p.x * p.x + p.y * p.y);
            if (r > 1.0 && std::isfinite(dAlt)) {
                p.x -= (p.x / r) * dAlt;
                p.y -= (p.y / r) * dAlt;
            }
        } else if (sphereLoc) {
            sphereLoc(&p, world, &ll);
            const double surf = sphereSurf ? sphereSurf(world, &ll) : 0.0;
            const double dAlt = double(targetMsl) - surf;
            const double r = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
            if (r > 1.0 && std::isfinite(dAlt)) {
                p.x += (p.x / r) * dAlt;
                p.y += (p.y / r) * dAlt;
                p.z += (p.z / r) * dAlt;
            }
        }
        outXyz[0] = std::isfinite(p.x) ? float(p.x) : 0.f;
        outXyz[1] = std::isfinite(p.y) ? float(p.y) : 0.f;
        outXyz[2] = std::isfinite(p.z) ? float(p.z) : 0.f;
    };
    convert(startLlf, seg->start_alt_msl, seg->start_xyz);
    convert(endLlf, seg->end_alt_msl, seg->end_xyz);
}

} // namespace

OsmWalkSpot makeSpotForPart(uint32_t spotId, uint32_t partType, uint32_t roomId, const std::array<float, 3>& pos,
                            const std::array<float, 3>& facing, uint32_t partId)
{
    OsmWalkSpot sp = {};
    sp.spot_id = spotId;
    sp.spot_kind = partType;
    sp.room_id = roomId;
    sp.part_id = partId;
    sp.pos[0] = pos[0];
    sp.pos[1] = pos[1];
    sp.pos[2] = pos[2];
    sp.facing[0] = facing[0];
    sp.facing[1] = facing[1];
    sp.facing[2] = facing[2];
    sp.gravity_up[2] = 1.f;
    return sp;
}

void WorldNav::bind(const Binding& game)
{
    QMutexLocker locker(&m_lock);
    m_game = &game;
    m_empireIdFn = reinterpret_cast<uint32_t (*)(const void*)>(game.fn(names::kEmpireId));
    m_enclosureContainingFn = reinterpret_cast<void (*)(uint32_t*, const void*, const void*)>(game.fn(names::kWorldEnclosureContaining));
    m_listSubatomsFn = reinterpret_cast<void (*)(const void*, void*)>(game.fn(names::kListSubatoms));
    m_atomParentFn = reinterpret_cast<const void* (*)(const void*)>(game.fn(names::kAtomParent));
    m_atomLocationFn = reinterpret_cast<void (*)(void*, const void*)>(game.fn(names::kAtomLocation));
    m_atomRotationFn = reinterpret_cast<void (*)(void*, const void*)>(game.fn(names::kAtomRotation));
    m_lockEtheriumDeleteFn = reinterpret_cast<void (*)()>(game.fn(names::kClientLockEtheriumDelete));
    m_unlockEtheriumDeleteFn = reinterpret_cast<void (*)()>(game.fn(names::kClientUnlockEtheriumDelete));
#ifdef __linux__
    m_dynamicCastFn = reinterpret_cast<DynamicCastFn>(dlsym(RTLD_DEFAULT, "__dynamic_cast"));
#else
    m_dynamicCastFn = reinterpret_cast<DynamicCastFn>(game.fn(names::kDynamicCast));
#endif
    m_atomTypeInfo = reinterpret_cast<const void*>(game.fn(names::kAtomType));
    m_bdTypeInfo = reinterpret_cast<const void*>(game.fn("_ZTI4DaBd"));

    m_bdVtbl = game.table(names::kBdTable);
    m_scVtbl = game.table(game::kScTable);
    m_worldGlobeVtbl = game.table(names::kWorldGlobeTable);
    m_worldRingVtbl = game.table(names::kWorldRingSectionTable);
    m_worldSphereVtbl = game.table(names::kWorldSphereTable);
    m_meshTypeSlot = game.slotOf(names::kMeshTable, names::kMeshType);
    m_meshExtentsSlot = game.slotOf(names::kMeshTable, names::kMeshExtents);

    m_scLockDesignFn = reinterpret_cast<decltype(m_scLockDesignFn)>(game.fn(game::kLockDesign));
    m_scUnlockDesignFn = reinterpret_cast<decltype(m_scUnlockDesignFn)>(game.fn(game::kUnlockDesign));
    m_scDesignIdFn = reinterpret_cast<decltype(m_scDesignIdFn)>(game.fn(game::kDesignId));
    m_scDesignPartsFn = reinterpret_cast<decltype(m_scDesignPartsFn)>(game.fn(game::kDesignParts));
    m_partPackFn = reinterpret_cast<decltype(m_partPackFn)>(game.fn(game::kPartPack));
    m_scPartsOldPlanFn = reinterpret_cast<decltype(m_scPartsOldPlanFn)>(game.fn(names::kScPartsOldPlan));
    m_scPartsRoomVoidGravityUpFn = reinterpret_cast<decltype(m_scPartsRoomVoidGravityUpFn)>(game.fn(names::kScPartsRoomVoidGravityUp));
    m_scPartsRoomVoidIsSunlitFn = reinterpret_cast<decltype(m_scPartsRoomVoidIsSunlitFn)>(game.fn(names::kScPartsRoomVoidIsSunlit));
    m_scPartsRoomLightIdFn = reinterpret_cast<decltype(m_scPartsRoomLightIdFn)>(game.fn(names::kScPartsRoomLightId));
    m_oldPlanRoomNameFn = reinterpret_cast<decltype(m_oldPlanRoomNameFn)>(game.fn(names::kOldPlanRoomName));
    m_oldPlanRoomAccessFn = reinterpret_cast<decltype(m_oldPlanRoomAccessFn)>(game.fn(names::kOldPlanRoomAccess));
    m_oldPlanHullExtentsFn = reinterpret_cast<decltype(m_oldPlanHullExtentsFn)>(game.fn(names::kOldPlanHullExtents));
    m_oldPlanModelRoomIdAtFn = reinterpret_cast<decltype(m_oldPlanModelRoomIdAtFn)>(game.fn(names::kOldPlanModelRoomIdAt));
    m_oldPlanRoomIsSunlitFn = reinterpret_cast<decltype(m_oldPlanRoomIsSunlitFn)>(game.fn(names::kScOldPlanRoomIsSunlit));
    m_oldPlanRoomLightFn = reinterpret_cast<decltype(m_oldPlanRoomLightFn)>(game.fn(names::kScOldPlanRoomLight));
    m_scPartsRoomVoidContainingLocFn = reinterpret_cast<decltype(m_scPartsRoomVoidContainingLocFn)>(game.fn(names::kScPartsRoomVoidContainingLoc));
    m_scFloorHtFn = reinterpret_cast<decltype(m_scFloorHtFn)>(game.fn(names::kScFloorHt));
    m_scIsPathBlockedFn = reinterpret_cast<decltype(m_scIsPathBlockedFn)>(game.fn(names::kScIsPathBlocked));
    m_nlClientChoicesFn = reinterpret_cast<decltype(m_nlClientChoicesFn)>(game.fn(names::kNameListClientChoices));
    m_nlChoicesDtorFn = reinterpret_cast<decltype(m_nlChoicesDtorFn)>(game.fn(names::kNameListChoicesDtor));
    m_nlChoicesResolveFn = reinterpret_cast<decltype(m_nlChoicesResolveFn)>(game.fn(names::kNameListChoicesResolve));
    m_nlRefDtorFn = reinterpret_cast<decltype(m_nlRefDtorFn)>(game.fn(names::kNameListRefDtor));
    m_nlRefListFn = reinterpret_cast<decltype(m_nlRefListFn)>(game.fn(names::kNameListRefList));
    m_nlPersonNameFn = reinterpret_cast<decltype(m_nlPersonNameFn)>(game.fn(names::kNameListPersonName));
    m_nlClassicFn = reinterpret_cast<decltype(m_nlClassicFn)>(game.fn(names::kNameListClassic));

    m_bdLockDesignFn = reinterpret_cast<decltype(m_bdLockDesignFn)>(game.fn(names::kBdLockDesign));
    m_bdUnlockDesignFn = reinterpret_cast<decltype(m_bdUnlockDesignFn)>(game.fn(names::kBdUnlockDesign));
    m_bdDesignClosestEntranceFn = reinterpret_cast<decltype(m_bdDesignClosestEntranceFn)>(game.fn(names::kBdDesignClosestEntrance));
    m_bdCityNameFn = reinterpret_cast<decltype(m_bdCityNameFn)>(game.fn(names::kBdCityName));
    m_bdResidentSpeciesFn = reinterpret_cast<decltype(m_bdResidentSpeciesFn)>(game.fn(names::kBdResidentSpecies));
    m_speciesNameFn = reinterpret_cast<decltype(m_speciesNameFn)>(game.fn(names::kSpeciesName));
    m_speciesDestroyFn = reinterpret_cast<decltype(m_speciesDestroyFn)>(game.fn(names::kSpeciesDestroy));
    m_bdReportLastFn = reinterpret_cast<decltype(m_bdReportLastFn)>(game.fn(names::kBdReportLast));
    m_cityReportCtorFn = reinterpret_cast<decltype(m_cityReportCtorFn)>(game.fn(names::kCityReportCtor));
    m_cityReportDtorFn = reinterpret_cast<decltype(m_cityReportDtorFn)>(game.fn(names::kCityReportDtor));
    m_cityReportMoraleFn = reinterpret_cast<decltype(m_cityReportMoraleFn)>(game.fn(names::kCityReportMorale));
    m_bdIsMilitaryFn = reinterpret_cast<decltype(m_bdIsMilitaryFn)>(game.fn(names::kBdIsMilitary));
    m_bdIsPlatformFn = reinterpret_cast<decltype(m_bdIsPlatformFn)>(game.fn(names::kBdIsPlatform));
    m_bdFenceSegmentsFn = reinterpret_cast<decltype(m_bdFenceSegmentsFn)>(game.fn(names::kBdFenceSegments));
    m_bdFloorHtFn = reinterpret_cast<decltype(m_bdFloorHtFn)>(game.fn(names::kBdFloorHt));

    m_globeQuerySunlightFn = reinterpret_cast<decltype(m_globeQuerySunlightFn)>(game.fn(names::kGlobeQuerySunlight));
    m_globeCompassVectorsFn = reinterpret_cast<decltype(m_globeCompassVectorsFn)>(game.fn(names::kGlobeCompassVectors));
    m_globeWindAtFn = reinterpret_cast<decltype(m_globeWindAtFn)>(game.fn(names::kGlobeWindAt));
    m_globeWeatherAtFn = reinterpret_cast<decltype(m_globeWeatherAtFn)>(game.fn(names::kGlobeWeatherAt));
    m_globeWxProfileFn = reinterpret_cast<decltype(m_globeWxProfileFn)>(game.fn(names::kGlobeWxProfile));
    m_globeRadiusFn = reinterpret_cast<decltype(m_globeRadiusFn)>(game.fn(names::kGlobeRadius));
    m_ringQuerySunlightFn = reinterpret_cast<decltype(m_ringQuerySunlightFn)>(game.fn(names::kRingQuerySunlight));
    m_ringCompassVectorsFn = reinterpret_cast<decltype(m_ringCompassVectorsFn)>(game.fn(names::kRingCompassVectors));
    m_ringWindAtFn = reinterpret_cast<decltype(m_ringWindAtFn)>(game.fn(names::kRingWindAt));
    m_ringWeatherAtFn = reinterpret_cast<decltype(m_ringWeatherAtFn)>(game.fn(names::kRingWeatherAt));
    m_ringWxProfileFn = reinterpret_cast<decltype(m_ringWxProfileFn)>(game.fn(names::kRingWxProfile));
    m_wxProfileConditionFn = reinterpret_cast<decltype(m_wxProfileConditionFn)>(game.fn(names::kWxProfileCondition));
    m_wxHazardAtFn = reinterpret_cast<decltype(m_wxHazardAtFn)>(game.fn(names::kWxHazardAt));
    m_sphereLocOfLLFn = reinterpret_cast<decltype(m_sphereLocOfLLFn)>(game.fn(names::kSphereLocOfLL));
    m_sphereLLOfLocFn = reinterpret_cast<decltype(m_sphereLLOfLocFn)>(game.fn(names::kSphereLLOfLoc));
    m_sphereSurfaceAltMslFn = reinterpret_cast<decltype(m_sphereSurfaceAltMslFn)>(game.fn(names::kSphereSurfaceAltitudeMSL));
    m_ringLocOfLLFn = reinterpret_cast<decltype(m_ringLocOfLLFn)>(game.fn(names::kRingLocOfLL));
    m_ringLLOfLocFn = reinterpret_cast<decltype(m_ringLLOfLocFn)>(game.fn(names::kRingLLOfLoc));
    m_ringSurfaceAltMslFn = reinterpret_cast<decltype(m_ringSurfaceAltMslFn)>(game.fn(names::kRingSurfaceAltitudeMSL));
    m_worldSeaDepthAtFn = reinterpret_cast<decltype(m_worldSeaDepthAtFn)>(game.fn(names::kWorldSeaDepthAt));
    m_worldTerrainAltMslPaveFn = reinterpret_cast<decltype(m_worldTerrainAltMslPaveFn)>(game.fn(names::kWorldTerrainAltitudeMSLPave));
    m_worldRoadNetSurfaceAtFn = reinterpret_cast<decltype(m_worldRoadNetSurfaceAtFn)>(game.fn(names::kWorldRoadNetSurfaceAt));
    m_worldRoadNetTubeFloorAtFn = reinterpret_cast<decltype(m_worldRoadNetTubeFloorAtFn)>(game.fn(names::kWorldRoadNetTubeFloorAt));
}

void WorldNav::setBuildings(const Buildings* buildings)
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
    QMutexLocker locker(&m_lock);
    m_matrices = matrices;
    m_sceneAtom = sceneAtom;
    if (sceneAtom && m_empireIdFn)
        m_playerEmpireId = m_empireIdFn(sceneAtom);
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
        const uint32_t count = std::min<uint32_t>(uint32_t(snap.localEntrances.size()), 4u);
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
        if (geoType == 22u || geoType == 24u)
            flags |= 1u; // bridge
        if (geoType == 23u || geoType == 25u)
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

    const Binding* game = nullptr;
    decltype(m_scLockDesignFn) lockFn = nullptr;
    decltype(m_scUnlockDesignFn) unlockFn = nullptr;
    decltype(m_scDesignIdFn) designIdFn = nullptr;
    decltype(m_scDesignPartsFn) partsFn = nullptr;
    decltype(m_partPackFn) packFn = nullptr;
    decltype(m_scPartsOldPlanFn) oldPlanFn = nullptr;
    decltype(m_scPartsRoomVoidIsSunlitFn) voidSunlitFn = nullptr;
    decltype(m_scPartsRoomLightIdFn) voidLightFn = nullptr;
    decltype(m_oldPlanRoomNameFn) oldNameFn = nullptr;
    decltype(m_oldPlanRoomAccessFn) oldAccessFn = nullptr;
    decltype(m_oldPlanHullExtentsFn) oldExtentsFn = nullptr;
    decltype(m_oldPlanRoomIsSunlitFn) oldSunlitFn = nullptr;
    decltype(m_oldPlanRoomLightFn) oldLightFn = nullptr;
    decltype(m_empireIdFn) empireFn = nullptr;
    int typeSlot = -1;
    int extentsSlot = -1;
    LiveShipRef prevRef;

    {
        QMutexLocker locker(&m_lock);
        if (m_shipWalkForTestKeys.contains(ship))
            return;
        game = m_game;
        if (!game || !game->build())
            return;
        if (playerEmpireId != 0)
            m_playerEmpireId = playerEmpireId;
        if (isAboard)
            m_aboardShip = ship;
        lockFn = m_scLockDesignFn;
        unlockFn = m_scUnlockDesignFn;
        designIdFn = m_scDesignIdFn;
        partsFn = m_scDesignPartsFn;
        packFn = m_partPackFn;
        oldPlanFn = m_scPartsOldPlanFn;
        voidSunlitFn = m_scPartsRoomVoidIsSunlitFn;
        voidLightFn = m_scPartsRoomLightIdFn;
        oldNameFn = m_oldPlanRoomNameFn;
        oldAccessFn = m_oldPlanRoomAccessFn;
        oldExtentsFn = m_oldPlanHullExtentsFn;
        oldSunlitFn = m_oldPlanRoomIsSunlitFn;
        oldLightFn = m_oldPlanRoomLightFn;
        empireFn = m_empireIdFn;
        typeSlot = m_meshTypeSlot;
        extentsSlot = m_meshExtentsSlot;
        prevRef = m_liveShips.value(ship);
    }

    if (!lockFn || !unlockFn || !partsFn)
        return;
    const Offsets& at = game->at();
    const uint32_t atomId = at.atomId ? ship::readAt<uint32_t>(daSc, at.atomId) : 0u;
    const uint32_t empireId = empireFn ? empireFn(daSc) : 0u;
    const uint32_t designId = designIdFn ? designIdFn(daSc) : 0u;

    // Never hold m_lock across OpenShores LockDesign/m_RosterLock/m_AirLock!
    const bool needRoster = (prevRef.lastRosterSec < 0.0 || nowSec < prevRef.lastRosterSec || nowSec - prevRef.lastRosterSec >= 1.0);
    QVector<OsmRosterEntry> roster;
    bool gotRoster = false;
    if (needRoster && at.vesselRosterLock && at.vesselRoster) {
        auto* lock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(daSc) + at.vesselRosterLock));
        QReadLocker locker(lock);
        roster = decodeRosterEntries(static_cast<const char*>(daSc) + at.vesselRoster, kMaxWalkItems);
        gotRoster = true;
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

    const bool cacheHit = (prevRef.ptr == daSc && prevRef.atomId == atomId &&
                           designId != 0 && prevRef.designId == designId && prevRef.partCount == partCount);
    if (cacheHit) {
        QMutexLocker locker(&m_lock);
        if (m_shipWalkForTestKeys.contains(ship))
            return;
        ShipWalkData& dst = m_shipWalk[ship];
        dst.empireId = empireId;
        dst.isAboard = isAboard;
        if (gotRoster) {
            dst.roster = std::move(roster);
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

        if (ship::isWalkSpotPartType(partType) && uint32_t(data.spots.size()) < kMaxWalkItems) {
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
            if (dz >= 0.9f && dx <= 25.f && dy <= 25.f && (dx * dy) <= 400.f) {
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
    if (gotRoster) {
        data.roster = std::move(roster);
    } else if (m_shipWalk.contains(ship)) {
        data.roster = m_shipWalk[ship].roster;
    }
    m_shipWalk.insert(ship, std::move(data));
    m_liveShips.insert(ship, LiveShipRef{daSc, atomId, designId, partCount, gotRoster ? nowSec : prevRef.lastRosterSec});
}

void WorldNav::refreshWorldLive(const void* atom, const void* sceneAtom, double nowSec)
{
    if (!atom)
        return;

    const Binding* game = nullptr;
    decltype(m_lockEtheriumDeleteFn) lockEth = nullptr;
    decltype(m_unlockEtheriumDeleteFn) unlockEth = nullptr;
    decltype(m_atomParentFn) parentFn = nullptr;
    decltype(m_listSubatomsFn) listFn = nullptr;
    decltype(m_empireIdFn) empireFn = nullptr;
    decltype(m_enclosureContainingFn) encFn = nullptr;
    decltype(m_dynamicCastFn) castFn = nullptr;
    const void* atomTi = nullptr;
    const void* bdTi = nullptr;
    quintptr bdVtbl = 0;
    decltype(m_bdLockDesignFn) bdLockDes = nullptr;
    decltype(m_bdUnlockDesignFn) bdUnlockDes = nullptr;
    decltype(m_bdDesignClosestEntranceFn) bdClosestEnt = nullptr;
    decltype(m_bdCityNameFn) bdCityName = nullptr;
    decltype(m_bdResidentSpeciesFn) bdResSpecies = nullptr;
    decltype(m_speciesNameFn) spName = nullptr;
    decltype(m_speciesDestroyFn) spDestroy = nullptr;
    decltype(m_bdReportLastFn) bdRepLast = nullptr;
    decltype(m_cityReportCtorFn) crCtor = nullptr;
    decltype(m_cityReportDtorFn) crDtor = nullptr;
    decltype(m_cityReportMoraleFn) crMorale = nullptr;
    decltype(m_bdIsMilitaryFn) bdIsMil = nullptr;
    decltype(m_bdIsPlatformFn) bdIsPlat = nullptr;
    decltype(m_bdFenceSegmentsFn) bdFences = nullptr;
    decltype(m_globeQuerySunlightFn) gSun = nullptr;
    decltype(m_globeWindAtFn) gWind = nullptr;
    decltype(m_globeWeatherAtFn) gWx = nullptr;
    decltype(m_globeWxProfileFn) gWxProf = nullptr;
    decltype(m_ringQuerySunlightFn) rSun = nullptr;
    decltype(m_ringWindAtFn) rWind = nullptr;
    decltype(m_ringWeatherAtFn) rWx = nullptr;
    decltype(m_ringWxProfileFn) rWxProf = nullptr;
    decltype(m_wxProfileConditionFn) wxCond = nullptr;
    decltype(m_wxHazardAtFn) wxHaz = nullptr;
    decltype(m_sphereLocOfLLFn) sLoc = nullptr;
    decltype(m_sphereLLOfLocFn) sLl = nullptr;
    decltype(m_sphereSurfaceAltMslFn) sSurf = nullptr;
    decltype(m_ringLocOfLLFn) rLoc = nullptr;
    decltype(m_ringLLOfLocFn) rLl = nullptr;
    decltype(m_ringSurfaceAltMslFn) rSurf = nullptr;
    decltype(m_worldSeaDepthAtFn) seaDepth = nullptr;
    const void* prevWorld = nullptr;
    double prevRefresh = -1.0;
    bool skipCity = false, skipBds = false, skipRoads = false, skipFences = false;

    {
        QMutexLocker locker(&m_lock);
        game = m_game;
        if (!game || !game->build())
            return;
        prevWorld = m_worldAtom;
        prevRefresh = m_lastWorldRefreshSec;
        lockEth = m_lockEtheriumDeleteFn;
        unlockEth = m_unlockEtheriumDeleteFn;
        parentFn = m_atomParentFn;
        listFn = m_listSubatomsFn;
        empireFn = m_empireIdFn;
        encFn = m_enclosureContainingFn;
        castFn = m_dynamicCastFn;
        atomTi = m_atomTypeInfo;
        bdTi = m_bdTypeInfo;
        bdVtbl = m_bdVtbl;
        bdLockDes = m_bdLockDesignFn;
        bdUnlockDes = m_bdUnlockDesignFn;
        bdClosestEnt = m_bdDesignClosestEntranceFn;
        bdCityName = m_bdCityNameFn;
        bdResSpecies = m_bdResidentSpeciesFn;
        spName = m_speciesNameFn;
        spDestroy = m_speciesDestroyFn;
        bdRepLast = m_bdReportLastFn;
        crCtor = m_cityReportCtorFn;
        crDtor = m_cityReportDtorFn;
        crMorale = m_cityReportMoraleFn;
        bdIsMil = m_bdIsMilitaryFn;
        bdIsPlat = m_bdIsPlatformFn;
        bdFences = m_bdFenceSegmentsFn;
        gSun = m_globeQuerySunlightFn;
        gWind = m_globeWindAtFn;
        gWx = m_globeWeatherAtFn;
        gWxProf = m_globeWxProfileFn;
        rSun = m_ringQuerySunlightFn;
        rWind = m_ringWindAtFn;
        rWx = m_ringWeatherAtFn;
        rWxProf = m_ringWxProfileFn;
        wxCond = m_wxProfileConditionFn;
        wxHaz = m_wxHazardAtFn;
        sLoc = m_sphereLocOfLLFn;
        sLl = m_sphereLLOfLocFn;
        sSurf = m_sphereSurfaceAltMslFn;
        rLoc = m_ringLocOfLLFn;
        rLl = m_ringLLOfLocFn;
        rSurf = m_ringSurfaceAltMslFn;
        seaDepth = m_worldSeaDepthAtFn;
        skipCity = m_hasTestCity;
        skipBds = m_hasTestBuildings;
        skipRoads = m_hasTestRoads;
        skipFences = m_hasTestFences;
    }

    // Fast throttle check before acquiring EtheriumDeleteLock for repeated probes on the same world atom.
    if (atom == prevWorld && prevRefresh >= 0.0 && nowSec >= prevRefresh && (nowSec - prevRefresh) < 1.0)
        return;

    // Never hold m_lock across EtheriumDeleteLock or any OpenShores lock!
    const EtheriumDeleteGuard ethGuard(lockEth, unlockEth);

    // Resolve active DaWorldLL* directly or by walking kAtomParent up to 8 hops.
    const void* worldAtom = nullptr;
    uint32_t worldKind = 0u;
    const void* cur = atom;
    for (int hop = 0; hop < 8 && cur; ++hop) {
        quintptr vptr = 0;
        if (!probeVptrGuarded(cur, &vptr))
            break;
        const uint32_t k = worldKindOfVtbl(game, cur);
        if (k != 0u) {
            worldAtom = cur;
            worldKind = k;
            break;
        }
        cur = parentFn ? parentFn(cur) : nullptr;
    }
    if (!worldAtom) {
        QMutexLocker locker(&m_lock);
        clearLiveWorldLocked();
        return;
    }

    // Throttle to <= 1 Hz unless the active world atom changed.
    if (worldAtom == prevWorld && prevRefresh >= 0.0 && nowSec >= prevRefresh && (nowSec - prevRefresh) < 1.0)
        return;

    const Offsets& at = game->at();
    const uint32_t worldAtomId = at.atomId ? ship::readAt<uint32_t>(worldAtom, at.atomId) : 0u;
    const uint32_t playerEmp = (sceneAtom && empireFn) ? empireFn(sceneAtom) : 0u;

    QVector<BuildingSnapshot> nextBds;
    QVector<LiveBuildingRef> nextLiveBds;
    QVector<OsmFenceSegment> nextFences;
    CitySnapshot nextCity;
    bool gotCity = false;
    const void* cityBd = nullptr;
    double cityPos[3] = {};
    bool hasAnyMil = false;
    uint32_t primaryCityCapId = 0u;

    if (listFn && (!skipBds || !skipCity || !skipFences)) {
        QList<void*> children;
        listFn(worldAtom, &children);
        uint32_t nextHandle = 1u;
        for (void* child : qAsConst(children)) {
            if (!child || uint32_t(nextBds.size()) >= kMaxBuildings)
                break;
            quintptr vptr = 0;
            if (!probeVptrGuarded(child, &vptr))
                continue;
            bool isBd = (bdVtbl && vptr == bdVtbl);
            if (!isBd && castFn && atomTi && bdTi) {
                struct CastCtx
                {
                    DynamicCastFn fn;
                    const void* obj;
                    const void* srcTi;
                    const void* dstTi;
                    const void* out;
                } cctx{castFn, child, atomTi, bdTi, nullptr};
                QString fault;
                if (os::runGuarded([](void* raw) {
                        auto* c = static_cast<CastCtx*>(raw);
                        c->out = c->fn(c->obj, c->srcTi, c->dstTi, -1);
                    }, &cctx, &fault)) {
                    isBd = (cctx.out != nullptr);
                }
            }
            if (!isBd)
                continue;

            BuildingSnapshot bs;
            bs.handle = OsmBuilding(nextHandle++);
            bs.industryType = at.bdIndustryType ? uint32_t(std::max(0, ship::readAt<int>(child, at.bdIndustryType))) : 0u;
            if (at.bdLock) {
                auto* lock = reinterpret_cast<QReadWriteLock*>(static_cast<char*>(child) + at.bdLock);
                QReadLocker locker(lock);
                if (at.bdCapitolId)
                    bs.capitolId = ship::readAt<uint32_t>(child, at.bdCapitolId);
                if (at.bdPlatformId)
                    bs.platformId = ship::readAt<uint32_t>(child, at.bdPlatformId);
                if (at.bdHasAir && ship::readAt<quint8>(child, at.bdHasAir) != 0)
                    nextCity.hasAir = true;
                if (at.bdPowerSupplyShort && ship::readAt<quint8>(child, at.bdPowerSupplyShort) != 0)
                    nextCity.powerShort = true;
            }
            bs.empireId = empireFn ? empireFn(child) : 0u;
            bs.isMilitary = bdIsMil ? bdIsMil(child) : false;
            const bool isPlat = bdIsPlat ? bdIsPlat(child) : false;
            if (bs.isMilitary)
                hasAnyMil = true;
            if (at.bdResidents)
                bs.residents = uint32_t(ship::readAt<quint16>(child, at.bdResidents));
            if (at.bdWorkers)
                bs.workers = uint32_t(ship::readAt<quint16>(child, at.bdWorkers));
            if (at.bdConstructionLock && at.bdConstructPtr) {
                auto* cLock = reinterpret_cast<QReadWriteLock*>(static_cast<char*>(child) + at.bdConstructionLock);
                QReadLocker locker(cLock);
                bs.underConstruction = ship::readAt<const void*>(child, at.bdConstructPtr) != nullptr;
            }
            if (!readMatrixLocked(child, at, bs.transform) && m_atomLocationFn) {
                ship::Point loc = {};
                m_atomLocationFn(&loc, child);
                if (std::isfinite(loc.x) && std::isfinite(loc.y) && std::isfinite(loc.z)) {
                    bs.transform[12] = loc.x;
                    bs.transform[13] = loc.y;
                    bs.transform[14] = loc.z;
                }
            }
            bs.enclosureId = queryEnclosureId(encFn, worldAtom, bs.transform + 12);
            if (seaDepth && !isPlat) {
                const ship::Point bp{bs.transform[12], bs.transform[13], bs.transform[14]};
                bs.isUndersea = seaDepth(worldAtom, &bp) > 0.5;
            }

            // Lock order: m_DesignLock (+0xa00) read-lock FIRST, then LockDesign() -> ClosestEntrance -> UnlockDesign().
            if (at.bdDesignLock && at.bdDesignReport) {
                auto* dLock = reinterpret_cast<QReadWriteLock*>(static_cast<char*>(child) + at.bdDesignLock);
                QReadLocker locker(dLock);
                const char* rep = static_cast<const char*>(child) + at.bdDesignReport;
                // AuBdReport offsets: +0x50 hullMax, +0x68 hullMin, +0x80 siteMax, +0x98 siteMin (AuPoint = 3 doubles).
                const ship::Point hullMax = ship::readAt<ship::Point>(rep, 0x50);
                const ship::Point hullMin = ship::readAt<ship::Point>(rep, 0x68);
                const ship::Point siteMax = ship::readAt<ship::Point>(rep, 0x80);
                const ship::Point siteMin = ship::readAt<ship::Point>(rep, 0x98);
                bs.hullMin[0] = float(hullMin.x); bs.hullMin[1] = float(hullMin.y); bs.hullMin[2] = float(hullMin.z);
                bs.hullMax[0] = float(hullMax.x); bs.hullMax[1] = float(hullMax.y); bs.hullMax[2] = float(hullMax.z);
                bs.siteMin[0] = float(siteMin.x); bs.siteMin[1] = float(siteMin.y); bs.siteMin[2] = float(siteMin.z);
                bs.siteMax[0] = float(siteMax.x); bs.siteMax[1] = float(siteMax.y); bs.siteMax[2] = float(siteMax.z);
                if (bdLockDes && bdUnlockDes) {
                    const void* design = bdLockDes(child);
                    if (design) {
                        bs.designLoaded = true;
                        if (bdClosestEnt && at.bdDoorStates && at.bdLifts) {
                            ship::Point ent = {}, queryPt = {};
                            quint16 doorId = 0, ladderId = 0;
                            if (bdClosestEnt(design, &ent, &doorId, &ladderId, &queryPt, true, true,
                                             static_cast<const char*>(child) + at.bdDoorStates,
                                             static_cast<const char*>(child) + at.bdLifts)) {
                                if (std::isfinite(ent.x) && std::isfinite(ent.y) && std::isfinite(ent.z))
                                    bs.localEntrances.append({float(ent.x), float(ent.y), float(ent.z)});
                            }
                        }
                    }
                    bdUnlockDes(child);
                }
            }

            if (!skipFences && bdFences && uint32_t(nextFences.size()) < kMaxFences) {
                // AuSegment is two AuPoints (48 bytes); AuSegmentArray inherits QVector<AuSegment>.
                struct RawSeg { ship::Point p1; ship::Point p2; };
                QVector<RawSeg> segs;
                if (bdFences(child, &segs)) {
                    for (const RawSeg& seg : qAsConst(segs)) {
                        if (uint32_t(nextFences.size()) >= kMaxFences)
                            break;
                        const float la[3] = {float(seg.p1.x), float(seg.p1.y), float(seg.p1.z)};
                        const float lb[3] = {float(seg.p2.x), float(seg.p2.y), float(seg.p2.z)};
                        const float h = float(std::fabs(seg.p2.z - seg.p1.z));
                        nextFences.append(convertFenceSegmentToPlanetLocal(bs.platformId, bs.enclosureId, h, bs.transform, la, lb));
                    }
                }
            }

            const uint32_t bAtomId = at.atomId ? ship::readAt<uint32_t>(child, at.atomId) : 0u;
            const bool isCap = (bs.industryType == 123u) || (bs.capitolId != 0 && bAtomId == bs.capitolId);
            const bool isHq = (bs.industryType == 28u);
            if (!cityBd || isCap || (primaryCityCapId == 0 && isHq)) {
                cityBd = child;
                if (isCap)
                    primaryCityCapId = bAtomId ? bAtomId : bs.capitolId;
                std::memcpy(cityPos, bs.transform + 12, sizeof(cityPos));
            }
            nextCity.residents += bs.residents;
            nextCity.employed += bs.workers;

            LiveBuildingRef lref;
            lref.ptr = child;
            lref.handle = bs.handle;
            lref.atomId = bAtomId;
            lref.platformId = bs.platformId;
            std::memcpy(lref.transform, bs.transform, sizeof(lref.transform));
            nextLiveBds.append(lref);
            nextBds.append(std::move(bs));
        }
    }

    if (!skipCity && cityBd) {
        gotCity = true;
        nextCity.hasAnyMilitaryBase = hasAnyMil;
        if (at.bdIndustryType)
            nextCity.primaryIndustryId = uint32_t(std::max(0, ship::readAt<int>(cityBd, at.bdIndustryType)));
        if (at.bdLock && at.bdCapitolId) {
            auto* lock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(cityBd) + at.bdLock));
            QReadLocker locker(lock);
            nextCity.capitolId = ship::readAt<uint32_t>(cityBd, at.bdCapitolId);
        }
        if (nextCity.capitolId == 0 && primaryCityCapId != 0)
            nextCity.capitolId = primaryCityCapId;
        nextCity.empireId = empireFn ? empireFn(cityBd) : 0u;
        if (bdCityName) {
            QStringSret buf;
            bdCityName(buf.ptr(), cityBd);
            nextCity.name = buf.take();
        }
        if (bdResSpecies && spName && spDestroy) {
            alignas(16) uint8_t spBuf[64] = {};
            bdResSpecies(spBuf, cityBd);
            QStringSret sbuf;
            spName(sbuf.ptr(), spBuf);
            nextCity.residentSpecies = sbuf.take();
            spDestroy(spBuf);
        }
        // Anti-cheat gate: only compute/populate morale for the player's own empire.
        if (playerEmp != 0 && nextCity.empireId == playerEmp && bdRepLast && crCtor && crDtor && crMorale) {
            alignas(16) uint8_t crBuf[1024] = {};
            crCtor(crBuf);
            if (bdRepLast(cityBd, crBuf))
                nextCity.moraleX100 = float(crMorale(crBuf));
            crDtor(crBuf);
        }

        // Weather, sunlight, wind (platform-specific QPointF ABI), and hazards.
        const ship::Point cPt{cityPos[0], cityPos[1], cityPos[2]};
        const float sunLvl = (worldKind == 2u && rSun) ? rSun(worldAtom, &cPt) : (gSun ? gSun(worldAtom, &cPt) : 1.f);
        nextCity.sunLevel = std::isfinite(sunLvl) ? sunLvl : 1.f;
        AuGlobeLL ll = {};
        const bool haveLl = (worldKind == 2u && rLl) ? rLl(worldAtom, &ll, &cPt) : (sLl ? sLl(worldAtom, &ll, &cPt) : false);
        if (haveLl) {
            const AuGlobeLLF llf{float(ll.lat), float(ll.lon)};
            const double surfAlt = (worldKind == 2u && rSurf) ? rSurf(worldAtom, &ll) : (sSurf ? sSurf(worldAtom, &ll) : 0.0);
            const QPointF windMph = (worldKind == 2u) ? invokeWindAt(rWind, worldAtom, &llf) : invokeWindAt(gWind, worldAtom, &llf);
            constexpr float kMphToFps = 5280.f / 3600.f;
            nextCity.windFps[0] = std::isfinite(windMph.x()) ? float(windMph.x()) * kMphToFps : 0.f;
            nextCity.windFps[1] = std::isfinite(windMph.y()) ? float(windMph.y()) * kMphToFps : 0.f;
            float rh = 0.f, oat = 0.f, bar = 0.f;
            if (worldKind == 2u && rWx)
                rWx(worldAtom, &llf, float(surfAlt), &rh, &oat, &bar);
            else if (gWx)
                gWx(worldAtom, &llf, float(surfAlt), &rh, &oat, &bar);
            if (wxCond && ((worldKind == 2u && rWxProf) || (worldKind != 2u && gWxProf))) {
                alignas(16) uint8_t wxBuf[256] = {};
                if (worldKind == 2u)
                    rWxProf(wxBuf, worldAtom);
                else
                    gWxProf(wxBuf, worldAtom);
                float severity = 0.f;
                nextCity.wxCondition = uint32_t(std::max(0, wxCond(wxBuf, rh, oat, bar, &severity)));
                nextCity.hasWeather = true;
            }
            if (wxHaz) {
                float intensity = 0.f;
                bool active = false;
                const int hz = wxHaz(worldAtom, QDateTime::currentMSecsSinceEpoch(), &intensity, &active);
                if (active && hz > 0)
                    nextCity.hazardKind = uint32_t(hz);
                nextCity.hasWeather = true;
            }
        }
    }

    QVector<OsmRoadSegment> nextRoads;
    if (!skipRoads && at.worldGeologyLock && at.worldGeologicalFeatures) {
        auto* gLock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(worldAtom) + at.worldGeologyLock));
        const char* geoPtr = static_cast<const char*>(worldAtom) + at.worldGeologicalFeatures;
        QReadLocker locker(gLock);
        const char* d = ship::readAt<const char*>(geoPtr, 0);
        if (d) {
            const int begin = ship::readAt<int>(d, 8);
            const int end = ship::readAt<int>(d, 12);
            if (begin >= 0 && end > begin && (end - begin) < 65536) {
                void* const* arr = reinterpret_cast<void* const*>(d + 0x10);
                for (int i = begin; i < end && uint32_t(nextRoads.size()) < kMaxRoads; ++i) {
                    const void* feat = arr[i];
                    if (!feat)
                        continue;
                    quintptr fvptr = 0;
                    if (!probeVptrGuarded(feat, &fvptr) || !fvptr)
                        continue;
                    // AuGeologicalFeature vtable slot 51: Type().
                    const uint8_t type = ship::entryOf<uint8_t (*)(const void*)>(feat, 51)(feat);
                    uint32_t flags = 0u;
                    if (!classifyRoadFeature(type, false, false, &flags))
                        continue;
                    const bool isSlab = ship::readAt<quint8>(feat, 0x20) != 0;
                    const bool underConst = ship::readAt<const void*>(feat, 0x18) != nullptr;
                    classifyRoadFeature(type, isSlab, underConst, &flags);
                    OsmRoadSegment seg = {};
                    seg.flags = flags;
                    readAuRoadEndPoints(feat, type, worldAtom, worldKind, sLoc, rLoc, sSurf, rSurf, &seg);
                    nextRoads.append(seg);
                }
            }
        }
    }

    QMutexLocker locker(&m_lock);
    if (m_worldAtom != worldAtom) {
        if (!skipCity) {
            m_hasCity = false;
            m_city = CitySnapshot{};
        }
        if (!skipBds) {
            m_cityBuildings.clear();
            m_liveBuildings.clear();
        }
        if (!skipRoads)
            m_roads.clear();
        if (!skipFences)
            m_fences.clear();
    }
    m_worldAtom = worldAtom;
    m_worldAtomId = worldAtomId;
    m_worldKind = worldKind;
    m_lastWorldRefreshSec = nowSec;
    if (playerEmp != 0)
        m_playerEmpireId = playerEmp;
    if (!skipBds) {
        m_cityBuildings = std::move(nextBds);
        m_liveBuildings = std::move(nextLiveBds);
    }
    if (!skipFences)
        m_fences = std::move(nextFences);
    if (!skipRoads)
        m_roads = std::move(nextRoads);
    if (!skipCity) {
        if (gotCity) {
            m_city = std::move(nextCity);
            m_hasCity = true;
        } else {
            m_city = CitySnapshot{};
            m_hasCity = false;
        }
    }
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

    // Gather pointers & check access under m_lock without holding it across game calls.
    ShipWalkData walkCopy;
    LiveShipRef liveRef;
    bool isTest = false;
    decltype(m_lockEtheriumDeleteFn) lockEth = nullptr;
    decltype(m_unlockEtheriumDeleteFn) unlockEth = nullptr;
    decltype(m_scLockDesignFn) lockDes = nullptr;
    decltype(m_scUnlockDesignFn) unlockDes = nullptr;
    decltype(m_scDesignPartsFn) partsFn = nullptr;
    decltype(m_scPartsOldPlanFn) oldPlanFn = nullptr;
    decltype(m_oldPlanModelRoomIdAtFn) roomIdAtFn = nullptr;
    decltype(m_oldPlanRoomNameFn) oldNameFn = nullptr;
    decltype(m_scPartsRoomVoidContainingLocFn) roomVoidAtFn = nullptr;
    decltype(m_scFloorHtFn) floorHtFn = nullptr;
    decltype(m_scIsPathBlockedFn) pathBlockedFn = nullptr;
    const Binding* game = nullptr;
    quintptr scVtbl = 0;

    {
        QMutexLocker locker(&m_lock);
        const auto it = m_shipWalk.constFind(ship);
        if (it == m_shipWalk.constEnd())
            return 0;
        const bool aboardNow = it->isAboard || (m_aboardShip != 0 && m_aboardShip == ship);
        if (!canAccessShipWalk(aboardNow, m_playerEmpireId, it->empireId, it->isOpenAccess))
            return 0;
        walkCopy = *it;
        isTest = m_shipWalkForTestKeys.contains(ship);
        liveRef = m_liveShips.value(ship);
        lockEth = m_lockEtheriumDeleteFn;
        unlockEth = m_unlockEtheriumDeleteFn;
        lockDes = m_scLockDesignFn;
        unlockDes = m_scUnlockDesignFn;
        partsFn = m_scDesignPartsFn;
        oldPlanFn = m_scPartsOldPlanFn;
        roomIdAtFn = m_oldPlanModelRoomIdAtFn;
        oldNameFn = m_oldPlanRoomNameFn;
        roomVoidAtFn = m_scPartsRoomVoidContainingLocFn;
        floorHtFn = m_scFloorHtFn;
        pathBlockedFn = m_scIsPathBlockedFn;
        game = m_game;
        scVtbl = m_scVtbl;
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

    // Live OpenShores floor + collision + room-void query (never holding m_lock).
    if (!isTest && liveRef.ptr && game && lockEth && unlockEth && floorHtFn) {
        const EtheriumDeleteGuard ethGuard(lockEth, unlockEth);
        quintptr vptr = 0;
        if (probeVptrGuarded(liveRef.ptr, &vptr) && (!scVtbl || vptr == scVtbl)) {
            const Offsets& off = game->at();
            if (!off.atomId || ship::readAt<uint32_t>(liveRef.ptr, off.atomId) == liveRef.atomId) {
                const ship::Point pt{double(at[0]), double(at[1]), double(at[2])};
                const ship::Point upPt{ux, uy, uz};
                double htAbv = 0.0;
                bool inGravWell = false;
                bool onStairs = false;
                ship::Point nOut{0.0, 0.0, 0.0};
                const bool ok = floorHtFn(liveRef.ptr, &pt, &upPt, &htAbv, &inGravWell, &onStairs, &nOut, true, nullptr);
                if (ok && std::isfinite(htAbv)) {
                    double nx = nOut.x, ny = nOut.y, nz = nOut.z;
                    const double nlen = std::sqrt(nx * nx + ny * ny + nz * nz);
                    double align = 1.0;
                    if (nlen > 1e-5 && std::isfinite(nlen)) {
                        nx /= nlen; ny /= nlen; nz /= nlen;
                        align = nx * ux + ny * uy + nz * uz;
                        if (align < 0.0) {
                            nx = -nx; ny = -ny; nz = -nz;
                            align = -align;
                        }
                    } else {
                        nx = ux; ny = uy; nz = uz;
                    }
                    if (align > 0.65) {
                        const ship::Point foot{pt.x - ux * htAbv, pt.y - uy * htAbv, pt.z - uz * htAbv};
                        bool blocked = false;
                        if (pathBlockedFn) {
                            const ship::Point c0{foot.x + ux * 0.5, foot.y + uy * 0.5, foot.z + uz * 0.5};
                            const ship::Point c1{foot.x + ux * 5.2, foot.y + uy * 5.2, foot.z + uz * 5.2};
                            ship::Point hitAt = {}, hitNorm = {};
                            blocked = pathBlockedFn(liveRef.ptr, &c0, &c1, &hitAt, &hitNorm, nullptr);
                        }
                        uint32_t roomId = 0u;
                        if (!blocked) {
                            if (roomVoidAtFn && lockDes && unlockDes && partsFn) {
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
                                const void* design = lockDes(liveRef.ptr);
                                const ScUnlockGuard ug{unlockDes, liveRef.ptr};
                                if (design) {
                                    if (const void* parts = partsFn(design)) {
                                        const ship::Point probe{foot.x + ux * 0.25, foot.y + uy * 0.25, foot.z + uz * 0.25};
                                        roomId = uint32_t(roomVoidAtFn(parts, &probe));
                                    }
                                }
                            }
                            // Reject cells whose body column [0.9..5.0 ft] overlaps a collisionless interior MESH prop.
                            if (!walkCopy.propObstacles.isEmpty()) {
                                const float fx = float(foot.x);
                                const float fy = float(foot.y);
                                const float fz0 = float(foot.z + uz * 0.9);
                                const float fz1 = float(foot.z + uz * 5.0);
                                const float zLo = std::min(fz0, fz1);
                                const float zHi = std::max(fz0, fz1);
                                constexpr float kPad = 0.55f;
                                for (const PropObstacleBox& ob : walkCopy.propObstacles) {
                                    if (roomId != 0u && ob.roomId != 0u && ob.roomId != roomId) continue;
                                    if (fx + kPad >= ob.min[0] && fx - kPad <= ob.max[0] &&
                                        fy + kPad >= ob.min[1] && fy - kPad <= ob.max[1] &&
                                        zHi >= ob.min[2] && zLo <= ob.max[2]) {
                                        blocked = true;
                                        break;
                                    }
                                }
                            }
                        }
                        if (!blocked) {
                            const double queryH = pt.x * ux + pt.y * uy + pt.z * uz;
                            sample.has_floor = 1u;
                            sample.floor_z = float(queryH - htAbv);
                            sample.ceiling_z = sample.floor_z + 8.f;
                            sample.normal[0] = float(nx);
                            sample.normal[1] = float(ny);
                            sample.normal[2] = float(nz);
                            sample.in_gravity_well = inGravWell ? 1u : 0u;
                            if (roomId != 0u) {
                                sample.room_id = roomId;
                                for (const OsmWalkRoom& r : walkCopy.rooms) {
                                    if (r.room_id == roomId) {
                                        std::memcpy(sample.room_name, r.name, sizeof(sample.room_name));
                                        sample.ceiling_z = r.bbox_max[2];
                                        break;
                                    }
                                }
                            }
                            copySingleSized(out, callerSize, &sample, sizeof(sample));
                            return 1u;
                        }
                    }
                }
            }
        }
    }

    // Pick the smallest-volume containing room bbox.
    const OsmWalkRoom* best = nullptr;
    double bestVol = std::numeric_limits<double>::max();
    for (const OsmWalkRoom& r : walkCopy.rooms) {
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
    if (best) {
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

    // Fallback to AuOldPlanModel::RoomIdAt when oldPlan->+0x1f0 != nullptr.
    if (!isTest && liveRef.ptr && game && lockEth && unlockEth && lockDes && unlockDes && partsFn && oldPlanFn && roomIdAtFn) {
        const EtheriumDeleteGuard ethGuard(lockEth, unlockEth);
        quintptr vptr = 0;
        if (probeVptrGuarded(liveRef.ptr, &vptr) && (!scVtbl || vptr == scVtbl)) {
            const Offsets& off = game->at();
            if (!off.atomId || ship::readAt<uint32_t>(liveRef.ptr, off.atomId) == liveRef.atomId) {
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
                const void* design = lockDes(liveRef.ptr);
                const ScUnlockGuard ug{unlockDes, liveRef.ptr};
                if (design) {
                    const void* parts = partsFn(design);
                    if (const void* oldPlan = parts ? oldPlanFn(parts) : nullptr) {
                        if (const void* model = ship::readAt<const void*>(oldPlan, 0x1f0)) {
                            const ship::Point pt{double(at[0]), double(at[1]), double(at[2])};
                            const quint16 rid = roomIdAtFn(model, &pt);
                            if (rid != 0u) {
                                sample.has_floor = 1u;
                                sample.floor_z = at[2];
                                sample.ceiling_z = at[2] + 8.f;
                                sample.room_id = uint32_t(rid);
                                sample.in_gravity_well = 1u;
                                if (oldNameFn && rid >= kOldPlanRoomIdBase) {
                                    QStringSret buf;
                                    oldNameFn(buf.ptr(), oldPlan, int(rid - kOldPlanRoomIdBase));
                                    ship::putText(sample.room_name, buf.take());
                                }
                                copySingleSized(out, callerSize, &sample, sizeof(sample));
                                return 1u;
                            }
                        }
                    }
                }
            }
        }
    }
    return 0;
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
        for (uint32_t i = 0; i < n; ++i) {
            OsmBuildingInfo bi = {};
            buildBuildingInfo(m_cityBuildings[int(i)], &bi);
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
    const void* worldAtom = nullptr;
    uint32_t worldAtomId = 0;
    uint32_t worldKind = 0;
    QVector<LiveBuildingRef> liveBds;
    const Binding* game = nullptr;
    const Buildings* bds = nullptr;
    OsmBuilding insideBd = 0;
    decltype(m_lockEtheriumDeleteFn) lockEth = nullptr;
    decltype(m_unlockEtheriumDeleteFn) unlockEth = nullptr;
    decltype(m_sphereLLOfLocFn) sLl = nullptr;
    decltype(m_ringLLOfLocFn) rLl = nullptr;
    decltype(m_sphereSurfaceAltMslFn) sSurf = nullptr;
    decltype(m_ringSurfaceAltMslFn) rSurf = nullptr;
    decltype(m_globeCompassVectorsFn) gComp = nullptr;
    decltype(m_ringCompassVectorsFn) rComp = nullptr;
    decltype(m_worldSeaDepthAtFn) seaDepthFn = nullptr;
    decltype(m_worldTerrainAltMslPaveFn) terrFn = nullptr;
    decltype(m_worldRoadNetSurfaceAtFn) rnSurfFn = nullptr;
    decltype(m_worldRoadNetTubeFloorAtFn) rnTubeFn = nullptr;
    decltype(m_bdFloorHtFn) bdFloorFn = nullptr;
    quintptr bdVtbl = 0;

    {
        QMutexLocker locker(&m_lock);
        cands = m_surfaceCandidates;
        worldAtom = m_worldAtom;
        worldAtomId = m_worldAtomId;
        worldKind = m_worldKind;
        liveBds = m_liveBuildings;
        game = m_game;
        bds = m_buildings;
        insideBd = m_insideBuilding;
        lockEth = m_lockEtheriumDeleteFn;
        unlockEth = m_unlockEtheriumDeleteFn;
        sLl = m_sphereLLOfLocFn;
        rLl = m_ringLLOfLocFn;
        sSurf = m_sphereSurfaceAltMslFn;
        rSurf = m_ringSurfaceAltMslFn;
        gComp = m_globeCompassVectorsFn;
        rComp = m_ringCompassVectorsFn;
        seaDepthFn = m_worldSeaDepthAtFn;
        terrFn = m_worldTerrainAltMslPaveFn;
        rnSurfFn = m_worldRoadNetSurfaceAtFn;
        rnTubeFn = m_worldRoadNetTubeFloorAtFn;
        bdFloorFn = m_bdFloorHtFn;
        bdVtbl = m_bdVtbl;
    }

    if (!cands.isEmpty())
        return resolveSurfaceZ(at, refAltMsl, platformHint, cands, out);
    if (!worldAtom || !game || !game->build())
        return 0;

    // Live OpenShores surface query under EtheriumDeleteLock (never holding m_lock).
    const EtheriumDeleteGuard ethGuard(lockEth, unlockEth);
    quintptr vptr = 0;
    if (!probeVptrGuarded(worldAtom, &vptr) || worldKindOfVtbl(game, worldAtom) == 0u)
        return 0;
    const Offsets& off = game->at();
    if (off.atomId && worldAtomId != 0 && ship::readAt<uint32_t>(worldAtom, off.atomId) != worldAtomId)
        return 0;

    const ship::Point pt{double(at[0]), double(at[1]), double(at[2])};
    AuGlobeLL ll = {};
    const bool haveLl = (worldKind == 2u && rLl) ? rLl(worldAtom, &ll, &pt) : (sLl ? sLl(worldAtom, &ll, &pt) : false);
    if (!haveLl)
        return 0;

    ship::Point north{0, 1, 0}, east{1, 0, 0}, up{0, 0, 1};
    const bool haveComp = (worldKind == 2u && rComp) ? rComp(worldAtom, &pt, &north, &east, &up)
                                                     : (gComp ? gComp(worldAtom, &pt, &north, &east, &up) : false);
    if (!haveComp) {
        const double len = vecLen3(&pt.x);
        if (len > 1.0)
            up = {pt.x / len, pt.y / len, pt.z / len};
    }

    const float seaDepth = seaDepthFn ? float(std::max(0.0, seaDepthFn(worldAtom, &pt))) : 0.f;
    QVector<SurfaceCandidate> liveCands;

    bool haveTerrAlt = false;
    double terrAlt = 0.0;
    int paveType = 0;
    if (terrFn) {
        bool hR = false, hS = false, hT = false;
        int hG = 0;
        uint32_t fShrub = 0, oTree = 0;
        double fMsl = 0.0, oMsl = 0.0;
        terrAlt = terrFn(worldAtom, &ll, &hR, &hG, &hS, &hT, &paveType, &fShrub, &fMsl, &oTree, &oMsl);
        haveTerrAlt = std::isfinite(terrAlt);
    }
    if (!haveTerrAlt) {
        const double sAlt = (worldKind == 2u && rSurf) ? rSurf(worldAtom, &ll) : (sSurf ? sSurf(worldAtom, &ll) : 0.0);
        if (std::isfinite(sAlt)) {
            terrAlt = sAlt;
            haveTerrAlt = true;
        }
    }
    if (haveTerrAlt) {
        SurfaceCandidate tc;
        tc.kind = (seaDepth > 0.5f) ? OSM_SURFACE_SEA_FLOOR : ((paveType > 0) ? OSM_SURFACE_PAVEMENT : OSM_SURFACE_TERRAIN);
        tc.pavementType = uint32_t(std::max(0, paveType));
        tc.altMsl = float(terrAlt);
        tc.seaDepthFt = seaDepth;
        tc.xyz[0] = at[0]; tc.xyz[1] = at[1]; tc.xyz[2] = at[2];
        tc.normal[0] = float(up.x); tc.normal[1] = float(up.y); tc.normal[2] = float(up.z);
        tc.north[0] = float(north.x); tc.north[1] = float(north.y); tc.north[2] = float(north.z);
        tc.east[0] = float(east.x); tc.east[1] = float(east.y); tc.east[2] = float(east.z);
        tc.up[0] = float(up.x); tc.up[1] = float(up.y); tc.up[2] = float(up.z);
        liveCands.append(tc);
    }

    const bool haveQueryAlt = std::isfinite(refAltMsl) || haveTerrAlt;
    const double queryAlt = std::isfinite(refAltMsl) ? double(refAltMsl) : terrAlt;

    if (off.worldGeologyLock && off.worldGeologicalFeatures && ((rnSurfFn && haveQueryAlt) || rnTubeFn)) {
        auto* gLock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(worldAtom) + off.worldGeologyLock));
        const void* geoPtr = static_cast<const char*>(worldAtom) + off.worldGeologicalFeatures;
        QReadLocker locker(gLock);
        if (rnSurfFn && haveQueryAlt) {
            float rnAlt = 0.f;
            uint8_t rnType = 0, rnPave = 0;
            bool isBridge = false;
            if (rnSurfFn(worldAtom, geoPtr, &ll, &rnAlt, &rnType, &isBridge, &rnPave, queryAlt) &&
                std::isfinite(rnAlt)) {
                SurfaceCandidate rc;
                rc.kind = isBridge ? OSM_SURFACE_BRIDGE : OSM_SURFACE_ROAD_NET;
                rc.pavementType = rnPave;
                rc.altMsl = rnAlt;
                rc.xyz[0] = at[0]; rc.xyz[1] = at[1]; rc.xyz[2] = at[2];
                rc.normal[0] = float(up.x); rc.normal[1] = float(up.y); rc.normal[2] = float(up.z);
                rc.north[0] = float(north.x); rc.north[1] = float(north.y); rc.north[2] = float(north.z);
                rc.east[0] = float(east.x); rc.east[1] = float(east.y); rc.east[2] = float(east.z);
                rc.up[0] = float(up.x); rc.up[1] = float(up.y); rc.up[2] = float(up.z);
                liveCands.append(rc);
            }
        }
        if (rnTubeFn) {
            double tubeMsl = 0.0;
            if (rnTubeFn(worldAtom, geoPtr, &ll, &tubeMsl) && std::isfinite(tubeMsl)) {
                SurfaceCandidate tc;
                tc.kind = OSM_SURFACE_TUNNEL;
                tc.altMsl = float(tubeMsl);
                tc.xyz[0] = at[0]; tc.xyz[1] = at[1]; tc.xyz[2] = at[2];
                tc.normal[0] = float(up.x); tc.normal[1] = float(up.y); tc.normal[2] = float(up.z);
                tc.north[0] = float(north.x); tc.north[1] = float(north.y); tc.north[2] = float(north.z);
                tc.east[0] = float(east.x); tc.east[1] = float(east.y); tc.east[2] = float(east.z);
                tc.up[0] = float(up.x); tc.up[1] = float(up.y); tc.up[2] = float(up.z);
                liveCands.append(tc);
            }
        }
    }

    if (bdFloorFn && haveQueryAlt && !liveBds.isEmpty()) {
        for (const LiveBuildingRef& br : liveBds) {
            if (!br.ptr || (platformHint != 0 && br.platformId != 0 && br.platformId != platformHint))
                continue;
            quintptr bv = 0;
            if (!probeVptrGuarded(br.ptr, &bv) || (bdVtbl && bv != bdVtbl))
                continue;
            if (off.atomId && br.atomId != 0 && ship::readAt<uint32_t>(br.ptr, off.atomId) != br.atomId)
                continue;
            float localPt[3] = {};
            planetLocalToLocal(br.transform, at, localPt);
            if (std::fabs(localPt[0]) > 2000.f || std::fabs(localPt[1]) > 2000.f || std::fabs(localPt[2]) > 2000.f)
                continue;
            const OsmBuilding bdHandle = bds ? bds->findHandle(br.ptr) : 0;
            const bool isLocInside = (insideBd != 0 && (br.handle == insideBd || (bdHandle != 0 && bdHandle == insideBd))) ||
                                     (insideBd == 0 && bds && bdHandle != 0 && bds->aboard(bdHandle));
            const ship::Point bLoc{double(localPt[0]), double(localPt[1]), double(localPt[2])};
            const ship::Point gravN{0.0, 0.0, -1.0};
            double htAbv = 0.0;
            bool inGrav = false, onStairs = false;
            ship::Point stairN = {};
            if (bdFloorFn(br.ptr, &bLoc, &gravN, &htAbv, &inGrav, &onStairs, &stairN, isLocInside, nullptr) && std::isfinite(htAbv)) {
                SurfaceCandidate pc;
                pc.kind = OSM_SURFACE_PLATFORM;
                pc.platformId = br.platformId ? br.platformId : br.atomId;
                pc.altMsl = float(queryAlt - htAbv);
                pc.xyz[0] = at[0]; pc.xyz[1] = at[1]; pc.xyz[2] = at[2];
                pc.normal[0] = float(up.x); pc.normal[1] = float(up.y); pc.normal[2] = float(up.z);
                pc.north[0] = float(north.x); pc.north[1] = float(north.y); pc.north[2] = float(north.z);
                pc.east[0] = float(east.x); pc.east[1] = float(east.y); pc.east[2] = float(east.z);
                pc.up[0] = float(up.x); pc.up[1] = float(up.y); pc.up[2] = float(up.z);
                liveCands.append(pc);
            }
        }
    }

    return resolveSurfaceZ(at, haveQueryAlt ? float(queryAlt) : refAltMsl, platformHint, liveCands, out);
}

uint32_t WorldNav::worldFrame(OsmWorldFrame* out) const
{
    if (!out || out->size < sizeof(uint32_t))
        return 0;
    const uint32_t callerSize = out->size;
    const void* worldAtom = nullptr;
    const void* sceneAtom = nullptr;
    const Binding* game = nullptr;
    decltype(m_enclosureContainingFn) encFn = nullptr;
    decltype(m_globeRadiusFn) radiusFn = nullptr;
    {
        QMutexLocker locker(&m_lock);
        if (m_hasExplicitWorldFrame) {
            copySingleSized(out, callerSize, &m_worldFrame, sizeof(m_worldFrame));
            return 1u;
        }
        if (!m_hasWorldFrame || !m_worldAtom)
            return 0;
        worldAtom = m_worldAtom;
        sceneAtom = m_sceneAtom;
        game = m_game;
        encFn = m_enclosureContainingFn;
        radiusFn = m_globeRadiusFn;
    }
    OsmWorldFrame wf = {};
    wf.size = sizeof(OsmWorldFrame);
    if (game && game->build()) {
        const Offsets& at = game->at();
        if (at.atomId)
            wf.world_id = ship::readAt<uint32_t>(worldAtom, at.atomId);
        wf.world_kind = worldKindOfVtbl(game, worldAtom);
        if (radiusFn && wf.world_kind == 1u) {
            const double r = radiusFn(worldAtom);
            if (std::isfinite(r) && r > 0.0)
                wf.radius_ft = float(r);
        }
        if (encFn && wf.world_kind != 0 && wf.world_id != 0 && sceneAtom &&
            at.atomParentId && at.atomPosLock && at.atomPosMatrix &&
            ship::readAt<uint32_t>(sceneAtom, at.atomParentId) == wf.world_id) {
            auto* lock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(sceneAtom) + at.atomPosLock));
            double c16[16] = {};
            {
                QReadLocker locker(lock);
                std::memcpy(c16, static_cast<const char*>(sceneAtom) + at.atomPosMatrix, sizeof(c16));
            }
            if (std::isfinite(c16[12]) && std::isfinite(c16[13]) && std::isfinite(c16[14]))
                wf.in_enclosure = queryEnclosureId(encFn, worldAtom, c16 + 12) != 0u ? 1u : 0u;
        }
    }
    copySingleSized(out, callerSize, &wf, sizeof(wf));
    return 1u;
}

void WorldNav::clearLiveWorldLocked()
{
    m_worldAtom = nullptr;
    m_worldAtomId = 0u;
    m_worldKind = 0u;
    m_hasWorldFrame = false;
    m_lastWorldRefreshSec = -1.0;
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
    decltype(m_nlClientChoicesFn) choicesFn = nullptr;
    decltype(m_nlChoicesDtorFn) choicesDtorFn = nullptr;
    decltype(m_nlChoicesResolveFn) resolveFn = nullptr;
    decltype(m_nlRefDtorFn) refDtorFn = nullptr;
    decltype(m_nlRefListFn) refListFn = nullptr;
    decltype(m_nlPersonNameFn) personNameFn = nullptr;
    decltype(m_nlClassicFn) classicFn = nullptr;
    {
        QMutexLocker locker(&m_lock);
        testName = m_testEmpireNameOverride;
        choicesFn = m_nlClientChoicesFn;
        choicesDtorFn = m_nlChoicesDtorFn;
        resolveFn = m_nlChoicesResolveFn;
        refDtorFn = m_nlRefDtorFn;
        refListFn = m_nlRefListFn;
        personNameFn = m_nlPersonNameFn;
        classicFn = m_nlClassicFn;
    }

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

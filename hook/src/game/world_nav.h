// SPDX-License-Identifier: MIT
// Ship, building, city, road, fence, and surface navigation queries (OSM API 1.3, uses: "world").
#pragma once

#include "osm.h"

#include <QHash>
#include <QMutex>
#include <QPointF>
#include <QSet>
#include <QString>
#include <QVector>

#include <array>
#include <cstdint>

class Binding;

namespace ship {
class Ships;
}

namespace game {

class Buildings;

// Pure-data input for compact AuScOldPlan synthetic room/graph extraction (AuOldPlanModel::RoomIdBase = 0xF000).
struct OldPlanRoomInput
{
    QString name;
    uint32_t access = 0;
    bool sunlit = false;
    uint32_t lightState = 0;
    std::array<float, 3> bboxMin = {};
    std::array<float, 3> bboxMax = {};
};

struct OldPlanEdgeInput
{
    int fromRoomIndex = 0;
    int toRoomIndex = 0;
    std::array<float, 3> p0 = {};
    std::array<float, 3> p1 = {};
    bool open = true;
    bool locked = false;
};

struct OldPlanInput
{
    QVector<OldPlanRoomInput> rooms;
    QVector<OldPlanEdgeInput> edges;
};

struct PropObstacleBox
{
    float min[3] = {};
    float max[3] = {};
    uint32_t roomId = 0;
};

struct ShipWalkData
{
    QVector<OsmWalkRoom> rooms;
    QVector<OsmWalkEdge> edges;
    QVector<OsmWalkSpot> spots;
    QVector<OsmRosterEntry> roster;
    QVector<PropObstacleBox> propObstacles;
    uint32_t empireId = 0;
    bool isAboard = false;
    bool isOpenAccess = false;
};

struct CitySnapshot
{
    uint32_t capitolId = 0;
    uint32_t primaryIndustryId = 0;
    bool hasAnyMilitaryBase = false;
    uint32_t empireId = 0;
    QString name;
    QString residentSpecies;
    uint32_t residents = 0;
    uint32_t employed = 0;
    float moraleX100 = 0.f;
    bool hasAir = false;
    bool powerShort = false;
    float sunElevRad = 0.f;
    float sunLevel = 1.f;
    bool hasWeather = false; // false when async m_Wx == nullptr
    uint32_t wxCondition = 0;
    uint32_t hazardKind = 0;
    float windFps[3] = {};
    uint32_t flags = 0;
};

struct BuildingSnapshot
{
    OsmBuilding handle = 0;
    uint32_t industryType = 0;
    uint32_t capitolId = 0;
    uint32_t empireId = 0;
    uint32_t platformId = 0;
    uint32_t enclosureId = 0;
    bool isMilitary = false;
    bool isUndersea = false;
    bool designLoaded = false;
    bool underConstruction = false;
    uint32_t residents = 0;
    uint32_t workers = 0;
    double transform[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; // column-major planet-local
    float siteMin[3] = {};
    float siteMax[3] = {};
    float hullMin[3] = {};
    float hullMax[3] = {};
    QVector<std::array<float, 3>> localEntrances;
};

struct SurfaceCandidate
{
    uint32_t kind = OSM_SURFACE_TERRAIN; // OSM_SURFACE_*
    uint32_t pavementType = 0;
    uint32_t platformId = 0;
    float altMsl = 0.f;
    float seaDepthFt = 0.f;
    float xyz[3] = {};
    float normal[3] = {0.f, 0.f, 1.f};
    float north[3] = {0.f, 1.f, 0.f};
    float east[3] = {1.f, 0.f, 0.f};
    float up[3] = {0.f, 0.f, 1.f};
};

// Pure helper constructing an OsmWalkSpot for station/ship anchor parts (83, 85, 42, 84, 86, vehicle bays, etc.).
OsmWalkSpot makeSpotForPart(uint32_t spotId, uint32_t partType, uint32_t roomId, const std::array<float, 3>& pos,
                            const std::array<float, 3>& facing, uint32_t partId = 0);

class WorldNav
{
public:
    static constexpr uint32_t kOldPlanRoomIdBase = 0xF000u;

    struct AuGlobeLLF { float lat = 0.f; float lon = 0.f; };
    struct AuGlobeLL { double lat = 0.0; double lon = 0.0; };

    WorldNav() = default;
    ~WorldNav() = default;

    void bind(const Binding& game);
    void setBuildings(const Buildings* buildings);
    void setShips(const ship::Ships* ships);

    // Sets the active model-matrix hash and scene atom for the current world render frame.
    void setFrameContext(const void* matrices, const void* sceneAtom);

    // Pure-data helpers (unit-testable headless without live OpenShores objects).
    static void extractOldPlan(const OldPlanInput& input, QVector<OsmWalkRoom>* roomsOut, QVector<OsmWalkEdge>* edgesOut);
    static uint32_t classifySettlement(uint32_t capitolId, uint32_t primaryIndustryId, bool hasAnyMilitaryBase);
    static bool canAccessShipWalk(bool isAboard, uint32_t playerEmpireId, uint32_t shipEmpireId, bool isOpenAccess);
    static void buildCityInfo(const CitySnapshot& snap, uint32_t playerEmpireId, OsmCityInfo* out);
    static void buildBuildingInfo(const BuildingSnapshot& snap, OsmBuildingInfo* out);
    static OsmFenceSegment convertFenceSegmentToPlanetLocal(uint32_t platformId, uint32_t enclosureId, float heightFt,
                                                            const double bdTransformColMajor[16],
                                                            const float localStart[3], const float localEnd[3]);
    static uint32_t queryEnclosureId(void (*encFn)(uint32_t* sret, const void* self, const void* worldLoc),
                                     const void* worldAtom, const double pos[3]);
    static uint32_t resolveSurfaceZ(const float at[3], float refAltMsl, uint32_t platformHint,
                                    const QVector<SurfaceCandidate>& candidates, OsmSurfaceSample* out);
    static QVector<OsmRosterEntry> decodeRosterEntries(const void* auRosterPtr, uint32_t maxEntries = 512);
    static bool classifyRoadFeature(uint8_t geoType, bool isSlab, bool underConstruction, uint32_t* flagsOut);
    static void planetLocalToLocal(const double colMajor[16], const float worldPt[3], float localOut[3]);

    // Live OpenShores refresh entry points (never hold m_lock across game locks; throttled for render frames).
    void refreshShipLive(OsmShip ship, const void* daSc, bool isAboard, uint32_t playerEmpireId, double nowSec);
    void refreshWorldLive(const void* atom, const void* sceneAtom, double nowSec);

    uint32_t shipWalkRooms(OsmShip ship, OsmWalkRoom* out, uint32_t stride, uint32_t most) const;
    uint32_t shipWalkEdges(OsmShip ship, OsmWalkEdge* out, uint32_t stride, uint32_t most) const;
    uint32_t shipWalkSpots(OsmShip ship, OsmWalkSpot* out, uint32_t stride, uint32_t most) const;
    uint32_t shipFloorSample(OsmShip ship, const float at[3], const float up[3], OsmFloorSample* out) const;
    uint32_t shipRoster(OsmShip ship, OsmRosterEntry* out, uint32_t stride, uint32_t most) const;
    uint32_t empirePersonName(uint32_t empireId, uint32_t seed, uint32_t sex, char* out, uint32_t most) const;

    uint32_t cityInfo(OsmCityInfo* out) const;
    uint32_t cityBuildings(OsmBuildingInfo* out, uint32_t stride, uint32_t most) const;
    uint32_t worldRoads(OsmRoadSegment* out, uint32_t stride, uint32_t most) const;
    uint32_t cityFences(OsmFenceSegment* out, uint32_t stride, uint32_t most) const;

    uint32_t buildingWalkRooms(OsmBuilding building, OsmWalkRoom* out, uint32_t stride, uint32_t most) const;
    uint32_t buildingWalkEdges(OsmBuilding building, OsmWalkEdge* out, uint32_t stride, uint32_t most) const;
    uint32_t buildingWalkSpots(OsmBuilding building, OsmWalkSpot* out, uint32_t stride, uint32_t most) const;
    uint32_t buildingPartsTagged(OsmBuilding building, const QString& tag, OsmTaggedPart* out, uint32_t stride, uint32_t most) const;

    uint32_t worldSurfaceSample(const float at[3], float refAltMsl, uint32_t platformHint, OsmSurfaceSample* out) const;
    uint32_t worldFrame(OsmWorldFrame* out) const;

    void onWorldFrame(const void* worldAtom, const double* projection);
    void onWorldProjection(const double* projection);
    void forgetShip(OsmShip ship);

    // Headless test setters.
    void setPlayerContextForTest(uint32_t playerEmpireId, OsmShip aboardShip, OsmBuilding insideBuilding);
    void setShipWalkForTest(OsmShip ship, const ShipWalkData& data);
    void setCityForTest(const CitySnapshot& city);
    void setBuildingsForTest(const QVector<BuildingSnapshot>& bds);
    void setRoadsForTest(const QVector<OsmRoadSegment>& roads);
    void setFencesForTest(const QVector<OsmFenceSegment>& fences);
    void setSurfaceCandidatesForTest(const QVector<SurfaceCandidate>& candidates);
    void setWorldFrameForTest(const OsmWorldFrame& frame);
    void setEmpireNameOverrideForTest(const QString& name);

private:
    const Binding* m_game = nullptr;
    const Buildings* m_buildings = nullptr;
    const ship::Ships* m_ships = nullptr;

    struct LiveShipRef
    {
        const void* ptr = nullptr;
        uint32_t atomId = 0;
        uint32_t designId = 0;
        int partCount = -1;
        double lastRosterSec = -1.0;
    };

    struct LiveBuildingRef
    {
        const void* ptr = nullptr;
        OsmBuilding handle = 0;
        uint32_t atomId = 0;
        uint32_t platformId = 0;
        double transform[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    };

#ifdef _WIN32
    using WindAtFn = void (*)(QPointF* sret, const void* self, const AuGlobeLLF* ll);
#else
    using WindAtFn = QPointF (*)(const void* self, const AuGlobeLLF* ll);
#endif
    using DynamicCastFn = const void* (*)(const void*, const void*, const void*, ptrdiff_t);

    uint32_t (*m_empireIdFn)(const void*) = nullptr;
    // AuId has a user-defined ~AuId() destructor, so Itanium C++ ABI passes a hidden first sret pointer.
    void (*m_enclosureContainingFn)(uint32_t* sret, const void* self, const void* worldLoc) = nullptr;
    void (*m_listSubatomsFn)(const void* self, void* atomList) = nullptr;
    const void* (*m_atomParentFn)(const void* self) = nullptr;
    void (*m_atomLocationFn)(void* sretPoint, const void* self) = nullptr;
    void (*m_atomRotationFn)(void* sretPoint, const void* self) = nullptr;
    void (*m_lockEtheriumDeleteFn)() = nullptr;
    void (*m_unlockEtheriumDeleteFn)() = nullptr;
    DynamicCastFn m_dynamicCastFn = nullptr;
    const void* m_atomTypeInfo = nullptr;
    const void* m_bdTypeInfo = nullptr;

    quintptr m_bdVtbl = 0;
    quintptr m_scVtbl = 0;
    quintptr m_worldGlobeVtbl = 0;
    quintptr m_worldRingVtbl = 0;
    quintptr m_worldSphereVtbl = 0;
    int m_meshTypeSlot = -1;
    int m_meshExtentsSlot = -1;

    // Ship/station design & OldPlan functions.
    const void* (*m_scLockDesignFn)(const void*) = nullptr;
    void (*m_scUnlockDesignFn)(const void*) = nullptr;
    uint32_t (*m_scDesignIdFn)(const void*) = nullptr;
    const void* (*m_scDesignPartsFn)(const void*) = nullptr;
    QByteArray (*m_partPackFn)(const void*) = nullptr;
    const void* (*m_scPartsOldPlanFn)(const void*) = nullptr;
    void (*m_scPartsRoomVoidGravityUpFn)(void* sretPoint, const void* scParts, quint16 partId, const void* liftHash) = nullptr;
    bool (*m_scPartsRoomVoidIsSunlitFn)(const void* scParts, quint16 partId) = nullptr;
    int (*m_scPartsRoomLightIdFn)(const void* scParts, quint16 partId) = nullptr;
    void (*m_oldPlanRoomNameFn)(QString* sret, const void* oldPlan, int idx) = nullptr;
    int (*m_oldPlanRoomAccessFn)(const void* oldPlan, int idx) = nullptr;
    bool (*m_oldPlanHullExtentsFn)(const void* oldPlan, void* minPt, void* maxPt) = nullptr;
    quint16 (*m_oldPlanModelRoomIdAtFn)(const void* oldPlanModel, const void* pt) = nullptr;
    bool (*m_oldPlanRoomIsSunlitFn)(const void* oldPlan, int idx) = nullptr;
    int (*m_oldPlanRoomLightFn)(const void* oldPlan, int idx) = nullptr;
    quint16 (*m_scPartsRoomVoidContainingLocFn)(const void* scParts, const void* pt) = nullptr;
    bool (*m_scFloorHtFn)(const void* sc, const void* loc, const void* gravN, double* htAbvFloor, bool* inGravWell,
                          bool* onStairs, void* stairNormal, bool isLocInside, const void* forWho) = nullptr;
    bool (*m_scIsPathBlockedFn)(const void* sc, const void* from, const void* to, void* hitAt, void* hitNorm,
                                const void* forWho) = nullptr;

    // Empire name list functions.
    void (*m_nlClientChoicesFn)(void* sretChoices, uint32_t empireId) = nullptr;
    void (*m_nlChoicesDtorFn)(void* choices) = nullptr;
    void (*m_nlChoicesResolveFn)(void* sretRef, const void* choices, uint64_t sysId, uint64_t worldId, uint64_t cityId, int* outLevel) = nullptr;
    void (*m_nlRefDtorFn)(void* ref) = nullptr;
    const void* (*m_nlRefListFn)(const void* ref) = nullptr;
    void (*m_nlPersonNameFn)(QString* sret, const void* nameList, uint32_t* dice, uint32_t sex) = nullptr;
    const void* (*m_nlClassicFn)() = nullptr;

    // Building & city functions.
    const void* (*m_bdLockDesignFn)(const void*) = nullptr;
    void (*m_bdUnlockDesignFn)(const void*) = nullptr;
    const void* (*m_bdDesignClosestEntranceFn)(const void* design, void* entrance, quint16* doorId, quint16* ladderId,
                                               const void* loc, bool useGroundLevel, bool hullDoorsUsable,
                                               const void* doorStates, const void* liftStops) = nullptr;
    void (*m_bdCityNameFn)(QString* sret, const void* bd) = nullptr;
    void (*m_bdResidentSpeciesFn)(void* sretSpecies, const void* bd) = nullptr;
    void (*m_speciesNameFn)(QString* sret, const void* species) = nullptr;
    void (*m_speciesDestroyFn)(void* species) = nullptr;
    bool (*m_bdReportLastFn)(const void* bd, void* cityReport) = nullptr;
    void (*m_cityReportCtorFn)(void* cityReport) = nullptr;
    void (*m_cityReportDtorFn)(void* cityReport) = nullptr;
    int (*m_cityReportMoraleFn)(const void* cityReport) = nullptr;
    bool (*m_bdIsMilitaryFn)(const void* bd) = nullptr;
    bool (*m_bdIsPlatformFn)(const void* bd) = nullptr;
    bool (*m_bdFenceSegmentsFn)(const void* bd, void* segArray) = nullptr;
    bool (*m_bdFloorHtFn)(const void* bd, const void* loc, const void* gravN, double* htAbvFloor, bool* inGravWell,
                          bool* onStairs, void* stairNormal, bool isLocInside, const void* forWho) = nullptr;

    // World weather, sunlight, tangent frame, radius, coordinates, and surface queries.
    float (*m_globeQuerySunlightFn)(const void*, const void*) = nullptr;
    bool (*m_globeCompassVectorsFn)(const void*, const void*, void*, void*, void*) = nullptr;
    WindAtFn m_globeWindAtFn = nullptr;
    void (*m_globeWeatherAtFn)(const void*, const AuGlobeLLF*, float, float*, float*, float*) = nullptr;
    void (*m_globeWxProfileFn)(void* sretProfile, const void*) = nullptr;
    double (*m_globeRadiusFn)(const void*) = nullptr;
    float (*m_ringQuerySunlightFn)(const void*, const void*) = nullptr;
    bool (*m_ringCompassVectorsFn)(const void*, const void*, void*, void*, void*) = nullptr;
    WindAtFn m_ringWindAtFn = nullptr;
    void (*m_ringWeatherAtFn)(const void*, const AuGlobeLLF*, float, float*, float*, float*) = nullptr;
    void (*m_ringWxProfileFn)(void* sretProfile, const void*) = nullptr;
    int (*m_wxProfileConditionFn)(const void* wxProfile, float rh, float oat, float bar, float* severity) = nullptr;
    int (*m_wxHazardAtFn)(const void* world, qint64 nowTick, float* intensity, bool* active) = nullptr;
    void (*m_sphereLocOfLLFn)(void* sretPoint, const void*, const AuGlobeLL*) = nullptr;
    bool (*m_sphereLLOfLocFn)(const void*, AuGlobeLL*, const void*) = nullptr;
    double (*m_sphereSurfaceAltMslFn)(const void*, const AuGlobeLL*) = nullptr;
    void (*m_ringLocOfLLFn)(void* sretPoint, const void*, const AuGlobeLL*) = nullptr;
    bool (*m_ringLLOfLocFn)(const void*, AuGlobeLL*, const void*) = nullptr;
    double (*m_ringSurfaceAltMslFn)(const void*, const AuGlobeLL*) = nullptr;
    double (*m_worldSeaDepthAtFn)(const void*, const void*) = nullptr;
    double (*m_worldTerrainAltMslPaveFn)(const void*, const AuGlobeLL*, bool*, int*, bool*, bool*, int*, uint32_t*, double*, uint32_t*, double*) = nullptr;
    bool (*m_worldRoadNetSurfaceAtFn)(const void*, const void*, const AuGlobeLL*, float*, uint8_t*, bool*, uint8_t*, double) = nullptr;
    bool (*m_worldRoadNetTubeFloorAtFn)(const void*, const void*, const AuGlobeLL*, double*) = nullptr;

    void clearLiveWorldLocked();

    mutable QMutex m_lock;
    const void* m_worldAtom = nullptr;
    uint32_t m_worldAtomId = 0;
    uint32_t m_worldKind = 0;
    double m_lastWorldRefreshSec = -1.0;
    const void* m_matrices = nullptr;
    const void* m_sceneAtom = nullptr;
    double m_lastProj[16] = {};
    bool m_hasWorldFrame = false;

    uint32_t m_playerEmpireId = 0;
    OsmShip m_aboardShip = 0;
    OsmBuilding m_insideBuilding = 0;

    QHash<OsmShip, ShipWalkData> m_shipWalk;
    QSet<OsmShip> m_shipWalkForTestKeys;
    QHash<OsmShip, LiveShipRef> m_liveShips;
    bool m_hasCity = false;
    bool m_hasTestCity = false;
    CitySnapshot m_city;
    bool m_hasTestBuildings = false;
    QVector<BuildingSnapshot> m_cityBuildings;
    QVector<LiveBuildingRef> m_liveBuildings;
    bool m_hasTestRoads = false;
    QVector<OsmRoadSegment> m_roads;
    bool m_hasTestFences = false;
    QVector<OsmFenceSegment> m_fences;
    QVector<SurfaceCandidate> m_surfaceCandidates;
    bool m_hasExplicitWorldFrame = false;
    OsmWorldFrame m_worldFrame = {};
    QString m_testEmpireNameOverride;
};

} // namespace game

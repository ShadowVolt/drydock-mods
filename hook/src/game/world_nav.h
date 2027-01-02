// SPDX-License-Identifier: MIT
// Ship, building, city, road, fence, and surface navigation queries (OSM API 1.3, uses: "world").
#pragma once

#include "core/builds.h"
#include "osm.h"

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QPair>
#include <QPointF>
#include <QSet>
#include <QString>
#include <QVector>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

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
    QString dominantSpecies;
    QHash<QString, QByteArray> speciesDna; // lower-case species name -> 24-byte DhDNA_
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
    bool hasMorale = true;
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

// Where up, north and altitude lie on a world. A globe and a gas giant have their center at the origin; a ring section is a slice
// of a cylinder around an axis along y through (0, 0, radius), with sea level at the origin (math/aupoint.h:215,
// daworldringsection.h:261, :427, :889). Kind 0 is flat ground.
struct WorldShape
{
    uint32_t kind = 0; // 1 globe, 2 ring section, 3 gas giant
    double radius = 0.0;
    int ringSections = 0; // ringworld sections around the star (kind == 2)

    double altitudeMsl(const double p[3]) const;
    void compass(const double p[3], double north[3], double east[3], double up[3]) const;
};
// The shape of a world of the game, asked through its DaWorldSphere or DaWorldRingSection::LocOfLL; kind 0 when it can't be told.
using LocOfLLFn = void (*)(void* sretPoint, const void* world, const void* ll);
WorldShape worldShapeOf(const void* world, uint32_t kind, LocOfLLFn sphereLocOfLL, LocOfLLFn ringLocOfLL);

// What picking the city needs of every building of the world.
struct CityMember
{
    uint32_t atomId = 0;
    uint32_t capitolId = 0; // the capitol's own id for the capitol itself
    uint32_t industry = 0;
    bool military = false;
    bool powerShort = false;
    bool underConstruction = false;
    uint32_t population = 0;
    uint32_t workers = 0;
    double distFt = 0.0;    // from the player to the hull
};
struct CityPick
{
    int anchor = -1;        // the building that names the place; -1 when there is none near
    uint32_t capitolId = 0;
    uint32_t residents = 0;
    uint32_t workers = 0;
    bool powerShort = false;
    bool military = false;
};

// OSM_SPOT_* for a part of a design (AuScPart::TYPE); OSM_SPOT_GENERIC for one that is no spot.
uint32_t spotKindForPart(int partType);

// Pure helper constructing an OsmWalkSpot for a berth, a station, a post or a parking spot.
OsmWalkSpot makeSpotForPart(uint32_t spotId, uint32_t partType, uint32_t roomId, const std::array<float, 3>& pos,
                            const std::array<float, 3>& facing, uint32_t partId = 0);

// Exact binary layout of AuGLSun (OpenShoresMain augleffects.h:387-404; verified in OpenShores 2.0.9.6).
struct AuGLSunRaw
{
    float attenuation;  // 0x00: inverse-square factor; irradiance = 1 / (attenuation * dist^2)
    float r, g, b, a;   // 0x04..0x13
    float diskRadius;   // 0x14
    quint8 enabled;     // 0x18
    quint8 pad0[3];     // 0x19..0x1b
    float locX;         // 0x1c (eye space)
    float locY;         // 0x20
    float locZ;         // 0x24
    double xVec[3];     // 0x28..0x3f
    double yVec[3];     // 0x40..0x57
    float shadowAngle;  // 0x58
    qint32 shadowCount; // 0x5c
};
static_assert(sizeof(AuGLSunRaw) == 0x60, "AuGLSun size mismatch");
static_assert(offsetof(AuGLSunRaw, enabled) == 0x18, "AuGLSun::m_Enabled offset");
static_assert(offsetof(AuGLSunRaw, locX) == 0x1c, "AuGLSun::m_LocX offset");
static_assert(offsetof(AuGLSunRaw, xVec) == 0x28, "AuGLSun::m_XVec offset");
static_assert(offsetof(AuGLSunRaw, yVec) == 0x40, "AuGLSun::m_YVec offset");
static_assert(offsetof(AuGLSunRaw, shadowAngle) == 0x58, "AuGLSun::m_ShadowAngle offset");
static_assert(offsetof(AuGLSunRaw, shadowCount) == 0x5c, "AuGLSun::m_ShadowCount offset");

// Exact binary layout of AuGLLight (OpenShoresMain augllight.h:30-45; verified in OpenShores 2.0.9.6).
struct AuGLLightRaw
{
    quint32 atomId;     // 0x00 (AuId)
    quint8 enabled;     // 0x04
    quint8 pad0[3];     // 0x05..0x07
    float kL;           // 0x08
    float kQ;           // 0x0c
    float r, g, b, a;   // 0x10..0x1f
    double pos[3];      // 0x20..0x37 (eye space)
    float cosOuter;     // 0x38
    float cosInner;     // 0x3c
    double dir[3];      // 0x40..0x57 (eye space)
    qint32 role;        // 0x58 (AuGLLight::ROLE; 9 == Effect)
    qint32 pad1;        // 0x5c
};
static_assert(sizeof(AuGLLightRaw) == 0x60, "AuGLLight size mismatch");
static_assert(offsetof(AuGLLightRaw, enabled) == 0x04, "AuGLLight::m_bEnabled offset");
static_assert(offsetof(AuGLLightRaw, kL) == 0x08, "AuGLLight::m_kL offset");
static_assert(offsetof(AuGLLightRaw, r) == 0x10, "AuGLLight::m_ColorR offset");
static_assert(offsetof(AuGLLightRaw, pos) == 0x20, "AuGLLight::m_Position offset");
static_assert(offsetof(AuGLLightRaw, cosOuter) == 0x38, "AuGLLight::m_cosOuter offset");
static_assert(offsetof(AuGLLightRaw, dir) == 0x40, "AuGLLight::m_Direction offset");
static_assert(offsetof(AuGLLightRaw, role) == 0x58, "AuGLLight::m_Role offset");

// Qt 5 QList<T> stores pointers in d->array whenever sizeof(T) > sizeof(void*).
struct RawQListDataHeader
{
    int ref;
    int alloc;
    int begin;
    int end;
    void* array[1];
};

// Extracts up to 3 suns and 8 closest enabled point/spot lights from DaAtom::SetRenderLights into SceneLightsT.
template <class SceneLightsT>
inline void extractSceneLights(const void* sunsList, const void* lightsList, float ambientLight, SceneLightsT* out)
{
    if (!out)
        return;
    *out = SceneLightsT{};
    out->valid = true;
    out->ambient = std::isfinite(ambientLight) ? std::clamp(ambientLight, 0.f, 1.f) : 0.1f;

    if (sunsList) {
        const auto* d = *static_cast<const RawQListDataHeader* const*>(sunsList);
        if (d && d->begin >= 0 && d->end >= d->begin && (d->end - d->begin) <= 64) {
            for (int i = d->begin; i < d->end && out->sunCount < 3u; ++i) {
                const auto* s = static_cast<const AuGLSunRaw*>(d->array[i]);
                if (!s || s->enabled == 0u)
                    continue;
                if (!std::isfinite(s->attenuation) || !(s->attenuation > 0.f))
                    continue;
                if (!std::isfinite(s->locX) || !std::isfinite(s->locY) || !std::isfinite(s->locZ))
                    continue;
                if (!std::isfinite(s->r) || !std::isfinite(s->g) || !std::isfinite(s->b))
                    continue;
                const double dx = double(s->locX);
                const double dy = double(s->locY);
                const double dz = double(s->locZ);
                const double ds = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (!(ds > 1e-6) || !std::isfinite(ds))
                    continue;
                // OpenShores shaders compute irradiance = 1 / (m_Attenuation * dist^2), capped at 1.2 (auglsl.cpp:292, Body.f.glsl:233).
                // Cap at 1.0 here to keep SceneSun::color within [0, 1] while preserving star chromaticity.
                const double denom = double(s->attenuation) * ds * ds;
                if (!std::isfinite(denom) || !(denom > 0.0))
                    continue;
                const float irr = float(denom <= 1e-30 ? 1.2 : std::min(1.0 / denom, 1.2));
                const float cr = std::clamp(s->r, 0.f, 1.f) * irr;
                const float cg = std::clamp(s->g, 0.f, 1.f) * irr;
                const float cb = std::clamp(s->b, 0.f, 1.f) * irr;
                if (!(cr > 0.f || cg > 0.f || cb > 0.f))
                    continue;
                auto& dst = out->suns[out->sunCount++];
                dst.dirEye[0] = float(dx / ds);
                dst.dirEye[1] = float(dy / ds);
                dst.dirEye[2] = float(dz / ds);
                dst.color[0] = cr;
                dst.color[1] = cg;
                dst.color[2] = cb;
            }
        }
    }

    if (lightsList) {
        const auto* d = *static_cast<const RawQListDataHeader* const*>(lightsList);
        if (d && d->begin >= 0 && d->end >= d->begin && (d->end - d->begin) <= 4096) {
            struct Candidate
            {
                double distSq = 0.0;
                const AuGLLightRaw* ptr = nullptr;
            };
            QVector<Candidate> cands;
            cands.reserve(std::min(d->end - d->begin, 64));
            for (int i = d->begin; i < d->end; ++i) {
                const auto* l = static_cast<const AuGLLightRaw*>(d->array[i]);
                if (!l || l->enabled == 0u)
                    continue;
                if (!std::isfinite(l->pos[0]) || !std::isfinite(l->pos[1]) || !std::isfinite(l->pos[2]))
                    continue;
                if (!std::isfinite(l->r) || !std::isfinite(l->g) || !std::isfinite(l->b))
                    continue;
                if (!std::isfinite(l->kL) || !std::isfinite(l->kQ) || l->kL < 0.f || l->kQ < 0.f)
                    continue;
                if (!(l->kL > 0.f || l->kQ > 0.f))
                    continue;
                if (!std::isfinite(l->cosInner) || !std::isfinite(l->cosOuter))
                    continue;
                if (!std::isfinite(l->dir[0]) || !std::isfinite(l->dir[1]) || !std::isfinite(l->dir[2]))
                    continue;
                const float cr = std::clamp(l->r, 0.f, 1.f);
                const float cg = std::clamp(l->g, 0.f, 1.f);
                const float cb = std::clamp(l->b, 0.f, 1.f);
                if (!(cr > 0.f || cg > 0.f || cb > 0.f))
                    continue;
                const double distSq = l->pos[0] * l->pos[0] + l->pos[1] * l->pos[1] + l->pos[2] * l->pos[2];
                if (!std::isfinite(distSq))
                    continue;
                cands.append({distSq, l});
            }
            std::stable_sort(cands.begin(), cands.end(), [](const Candidate& a, const Candidate& b) {
                return a.distSq < b.distSq;
            });
            // Match OpenShoresMain daatom.cpp:8636-8720 role priority before filling remaining slots by distance:
            // ScenePerson(1), SceneVehicle(2), SceneSpacecraft(3), then closest Spacecraft(6) and closest HengeFire(8).
            QVector<int> picked;
            picked.reserve(8);
            QVector<bool> used(cands.size(), false);
            auto tryPick = [&](int idx) {
                if (idx >= 0 && idx < cands.size() && !used[idx] && picked.size() < 8) {
                    used[idx] = true;
                    picked.append(idx);
                }
            };
            for (int i = 0; i < cands.size() && picked.size() < 8; ++i) {
                const int32_t r = cands[i].ptr->role;
                if (r == 1 || r == 2 || r == 3)
                    tryPick(i);
            }
            for (int i = 0; i < cands.size() && picked.size() < 8; ++i) {
                if (cands[i].ptr->role == 6) {
                    tryPick(i);
                    break;
                }
            }
            for (int i = 0; i < cands.size() && picked.size() < 8; ++i) {
                if (cands[i].ptr->role == 8) {
                    tryPick(i);
                    break;
                }
            }
            for (int i = 0; i < cands.size() && picked.size() < 8; ++i)
                tryPick(i);

            for (int idx : picked) {
                const AuGLLightRaw& l = *cands[idx].ptr;
                auto& dst = out->lights[out->lightCount++];
                dst.posEye[0] = float(l.pos[0]);
                dst.posEye[1] = float(l.pos[1]);
                dst.posEye[2] = float(l.pos[2]);
                dst.color[0] = std::clamp(l.r, 0.f, 1.f);
                dst.color[1] = std::clamp(l.g, 0.f, 1.f);
                dst.color[2] = std::clamp(l.b, 0.f, 1.f);
                dst.kL = l.kL;
                dst.kQ = l.kQ;
                const double dirLen = std::sqrt(l.dir[0] * l.dir[0] + l.dir[1] * l.dir[1] + l.dir[2] * l.dir[2]);
                if (dirLen > 1e-6 && std::isfinite(dirLen)) {
                    dst.dirEye[0] = float(l.dir[0] / dirLen);
                    dst.dirEye[1] = float(l.dir[1] / dirLen);
                    dst.dirEye[2] = float(l.dir[2] / dirLen);
                } else {
                    dst.dirEye[0] = 0.f;
                    dst.dirEye[1] = 1.f;
                    dst.dirEye[2] = 0.f;
                }
                dst.cosInner = l.cosInner;
                dst.cosOuter = l.cosOuter;
            }
        }
    }
}

class WorldNav
{
public:
    static constexpr uint32_t kOldPlanRoomIdBase = 0xF000u;

    struct AuGlobeLLF { float lat = 0.f; float lon = 0.f; };
    struct AuGlobeLL { double lat = 0.0; double lon = 0.0; };

    WorldNav() = default;
    ~WorldNav() = default;

    void bind(const Binding& game);
    void setBuildings(Buildings* buildings);
    void setShips(const ship::Ships* ships);

    // Sets the active model-matrix hash and scene atom for the current world render frame. The game's objects are only asked while
    // there is a scene atom: the view then holds its scene lock, and nothing it shows can be deleted.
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
    static CityPick pickCity(const QVector<CityMember>& all);
    // A surface at `altMsl` under or above `at`.
    static SurfaceCandidate surfaceAt(const WorldShape& shape, const double at[3], double altMsl, uint32_t kind);
    // `seaLevel` raised along the local up; where a road end stored as a latitude, a longitude and an altitude lies.
    static void raisedTo(const WorldShape& shape, const double seaLevel[3], double altMsl, float out[3]);
    static double seaDepthFor(bool hasSea, double terrainAltMsl) { return hasSea && terrainAltMsl < 0.0 ? -terrainAltMsl : 0.0; }
    // AuDef::WORLDTEX_ConstructionZone to WORLDTEX_RockTan; "no pavement" is WORLDTEX_Count, 28 (util/audef.h:837-882).
    static bool isPavement(int worldTexture) { return worldTexture >= 0 && worldTexture <= 6; }
    // Whether a column through a building-local point can meet the hull.
    static bool hullUnder(const float local[3], const float hullMin[3], const float hullMax[3], float marginFt, float aboveFt);
    // Sun elevation (rad) and day phase [0, 1) (0.5 = noon, 0.25 = sunrise, 0.75 = sunset) from world/star env transforms.
    static void computeSunState(const WorldShape& shape, const double player[3], const double worldEnvMat[16],
                                const double starEnvMat[16], double ringRotationRad, float* sunElevRadOut, float* sunPhaseOut);
    static float utcSecondsOfDay(qint64 coordMs);
    static QByteArray extractDhDnaFromSpeciesKey(const QByteArray& speciesKey);
    static QString formatResidentSpeciesWeights(const QVector<QPair<QString, uint32_t>>& counts);
    static QString applyCrewSpeciesToRoster(QVector<OsmRosterEntry>* roster,
                                            const QVector<QPair<uint32_t, QString>>& npcAtomSpecies);

    // Live OpenShores refresh entry points (never hold m_lock across game locks; throttled for render frames).
    void refreshShipLive(OsmShip ship, const void* daSc, bool isAboard, uint32_t playerEmpireId, double nowSec);
    void clearShipAboard(OsmShip ship);
    QString shipDominantSpecies(OsmShip ship) const;
    // Once per frame, with the world the player is on; null when there is none.
    void refreshWorldLive(const void* world, const void* sceneAtom, double nowSec);
    // For the log line: "ring section, 140 buildings, city found, 32000 residents", empty on no world. It doesn't change for a few
    // buildings or people more or less.
    QString summary() const;
    // Current world sunlight intensity in [0, 1] from QuerySunlight (1.0 when not on a world or unbound).
    float worldSunlight() const;
    // Current world atmosphere from DaWorld::SceneRenderParameters (ambient RGB, fog RGB/density, sunlight).
    void worldAtmosphere(float outAmbientRgb[3], float outFogRgb[3], float* outFogDensity,
                         float* outSunlight, bool* outHasSceneAmbient) const;
    // Looks up cached 24-byte DhDNA_ bytes captured from AuSpecies::m_Key by case-insensitive species name.
    bool lookupSpeciesDna(const QString& speciesName, QByteArray* outDnaBytes) const;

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

    // What the live queries call and read; bind() fills it. Every function here is called with its object first, or second behind
    // the hidden place of a returned object.
    struct Game
    {
        bool bound = false;
        Offsets at = {};
#ifdef _WIN32
        using WindAtFn = void (*)(QPointF* sret, const void* self, const AuGlobeLLF* ll);
#else
        using WindAtFn = QPointF (*)(const void* self, const AuGlobeLLF* ll);
#endif

        uint32_t (*empireId)(const void*) = nullptr;
        // AuId has a user-defined ~AuId() destructor, so Itanium C++ ABI passes a hidden first sret pointer.
        void (*enclosureContaining)(uint32_t* sret, const void* self, const void* worldLoc) = nullptr;
        void (*listSubatoms)(const void* self, void* atomList) = nullptr;
        const void* (*atomParent)(const void* self) = nullptr;
        void (*atomLocation)(void* sretPoint, const void* self) = nullptr;
        void (*atomRotation)(void* sretPoint, const void* self) = nullptr;
        const void* (*findEnvironment)(const void* self) = nullptr;
        const void* (*findIdRecursive)(const void* self, const void* id) = nullptr;
        const void* (*findStar)(const void* env) = nullptr;
        // AuMatrix4x4 is 264 bytes (C[16], I[16], Iok); sret must be >= 264 bytes.
        void (*envTransform)(void* sretMat, const void* atom) = nullptr;
        const void* (*findRingRefSection)(const void* star) = nullptr;
        double (*ringCalcAngleOfRotation)(const void* ring) = nullptr;
        const void* const* auGlobalPtr = nullptr;
        void (*worldSceneRenderParams)(const void* world, const void* sceneAtom, float* ambR, float* ambG, float* ambB,
                                       float* fogD, float* fogR, float* fogG, float* fogB, bool viewIsTopDown, bool* sunsBlocked) = nullptr;

        quintptr bdVtbl = 0;
        quintptr scVtbl = 0;
        quintptr npcVtbl = 0;
        quintptr globeVtbl = 0;
        quintptr ringVtbl = 0;
        quintptr gasVtbl = 0;
        int meshTypeSlot = -1;
        int meshExtentsSlot = -1;
        int geoTypeSlot = -1; // AuGeologicalFeature::Type

        // Ship/station design & OldPlan functions.
        const void* (*scLockDesign)(const void*) = nullptr;
        void (*scUnlockDesign)(const void*) = nullptr;
        uint32_t (*scDesignId)(const void*) = nullptr;
        const void* (*scDesignParts)(const void*) = nullptr;
        QByteArray (*partPack)(const void*) = nullptr;
        const void* (*scPartsOldPlan)(const void*) = nullptr;
        void (*scPartsRoomVoidGravityUp)(void* sretPoint, const void* scParts, quint16 partId, const void* liftHash) = nullptr;
        bool (*scPartsRoomVoidIsSunlit)(const void* scParts, quint16 partId) = nullptr;
        int (*scPartsRoomLightId)(const void* scParts, quint16 partId) = nullptr;
        void (*oldPlanRoomName)(QString* sret, const void* oldPlan, int idx) = nullptr;
        int (*oldPlanRoomAccess)(const void* oldPlan, int idx) = nullptr;
        bool (*oldPlanHullExtents)(const void* oldPlan, void* minPt, void* maxPt) = nullptr;
        quint16 (*oldPlanModelRoomIdAt)(const void* oldPlanModel, const void* pt) = nullptr;
        bool (*oldPlanRoomIsSunlit)(const void* oldPlan, int idx) = nullptr;
        int (*oldPlanRoomLight)(const void* oldPlan, int idx) = nullptr;
        quint16 (*scPartsRoomVoidContainingLoc)(const void* scParts, const void* pt) = nullptr;
        bool (*scFloorHt)(const void* sc, const void* loc, const void* gravN, double* htAbvFloor, bool* inGravWell,
                              bool* onStairs, void* stairNormal, bool isLocInside, const void* forWho) = nullptr;
        bool (*scIsPathBlocked)(const void* sc, const void* from, const void* to, void* hitAt, void* hitNorm,
                                    const void* forWho) = nullptr;

        // Empire name list functions.
        void (*nlClientChoices)(void* sretChoices, uint32_t empireId) = nullptr;
        void (*nlChoicesDtor)(void* choices) = nullptr;
        void (*nlChoicesResolve)(void* sretRef, const void* choices, uint64_t sysId, uint64_t worldId, uint64_t cityId, int* outLevel) = nullptr;
        void (*nlRefDtor)(void* ref) = nullptr;
        const void* (*nlRefList)(const void* ref) = nullptr;
        void (*nlPersonName)(QString* sret, const void* nameList, uint32_t* dice, uint32_t sex) = nullptr;
        const void* (*nlClassic)() = nullptr;

        // Building & city functions.
        const void* (*bdLockDesign)(const void*) = nullptr;
        void (*bdUnlockDesign)(const void*) = nullptr;
        const void* (*bdDesignClosestEntrance)(const void* design, void* entrance, quint16* doorId, quint16* ladderId,
                                                   const void* loc, bool useGroundLevel, bool hullDoorsUsable,
                                                   const void* doorStates, const void* liftStops) = nullptr;
        void (*bdCityName)(QString* sret, const void* bd) = nullptr;
        void (*bdResidentSpecies)(void* sretSpecies, const void* bd) = nullptr;
        void (*creatureSpecies)(void* sretSpecies, const void* creature) = nullptr;
        void (*speciesName)(QString* sret, const void* species) = nullptr;
        void (*speciesNameOrDesc)(QString* sret, const void* species) = nullptr;
        void (*speciesDestroy)(void* species) = nullptr;
        uint32_t (*bdPopulation)(const void* bd) = nullptr;
        uint32_t (*bdDesignId)(const void* bd) = nullptr;
        bool (*bdIsMilitary)(const void* bd) = nullptr;
        bool (*bdIsPlatform)(const void* bd) = nullptr;
        bool (*bdFenceSegments)(const void* bd, void* segArray) = nullptr;
        bool (*bdFloorHt)(const void* bd, const void* loc, const void* gravN, double* htAbvFloor, bool* inGravWell,
                              bool* onStairs, void* stairNormal, bool isLocInside, const void* forWho) = nullptr;

        // World weather, sunlight, tangent frame, radius, coordinates, and surface queries.
        float (*globeQuerySunlight)(const void*, const void*) = nullptr;
        WindAtFn globeWindAt = nullptr;
        void (*globeWeatherAt)(const void*, const AuGlobeLLF*, float, float*, float*, float*) = nullptr;
        void (*globeWxProfile)(void* sretProfile, const void*) = nullptr;
        float (*ringQuerySunlight)(const void*, const void*) = nullptr;
        WindAtFn ringWindAt = nullptr;
        void (*ringWeatherAt)(const void*, const AuGlobeLLF*, float, float*, float*, float*) = nullptr;
        void (*ringWxProfile)(void* sretProfile, const void*) = nullptr;
        float (*gasQuerySunlight)(const void*, const void*) = nullptr;
        bool (*globeBreathable)(const void*) = nullptr;
        bool (*ringBreathable)(const void*) = nullptr;
        uint8_t (*globeWater)(const void*) = nullptr;
        uint8_t (*ringWater)(const void*) = nullptr;
        void (*setRoadRef)(bool on, double msl) = nullptr;
        bool (*roadRef)(double* msl) = nullptr;
        int (*wxProfileCondition)(const void* wxProfile, float rh, float oat, float windMph, float* severity) = nullptr;
        int (*wxHazardAt)(const void* world, qint64 nowTick, float* intensity, bool* active) = nullptr;
        LocOfLLFn sphereLocOfLL = nullptr;
        bool (*sphereLLOfLoc)(const void*, AuGlobeLL*, const void*) = nullptr;
        double (*sphereSurfaceAltMsl)(const void*, const AuGlobeLL*) = nullptr;
        LocOfLLFn ringLocOfLL = nullptr;
        bool (*ringLLOfLoc)(const void*, AuGlobeLL*, const void*) = nullptr;
        double (*ringSurfaceAltMsl)(const void*, const AuGlobeLL*) = nullptr;
        double (*worldTerrainAltMslPave)(const void*, const AuGlobeLL*, bool*, int*, bool*, bool*, int*, uint32_t*, double*, uint32_t*, double*) = nullptr;
        bool (*worldRoadNetSurfaceAt)(const void*, const void* features, const AuGlobeLL*, float* alt, uint8_t* material, bool* onSurface, uint8_t* structure, double below) = nullptr;
        bool (*worldRoadNetTubeFloorAt)(const void*, const void*, const AuGlobeLL*, double*) = nullptr;
    };
    void setGameForTest(const Game& game);

private:
    Game m_game;
    Buildings* m_buildings = nullptr;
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
        bool isPlatform = false;
        float hullMin[3] = {};
        float hullMax[3] = {};
        double transform[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    };

    // What is read of every building of the world once a second, and what is read of the near ones once, as their turn comes.
    struct BuildingFact
    {
        const void* ptr = nullptr;
        uint32_t atomId = 0, industry = 0, capitolId = 0, platformId = 0, empireId = 0;
        uint32_t residents = 0, population = 0, workers = 0;
        bool underConstruction = false, powerShort = false;
        double transform[16] = {};
        double distFt = 0.0;
    };
    struct BuildingDetail
    {
        uint32_t designId = 0;
        double transform[16] = {};
        double readSec = -1.0;
        bool designLoaded = false, isMilitary = false, isPlatform = false, isUndersea = false;
        uint32_t enclosureId = 0;
        float siteMin[3] = {}, siteMax[3] = {}, hullMin[3] = {}, hullMax[3] = {};
        QVector<std::array<float, 3>> entrances;
        QVector<std::array<float, 6>> fences; // building-local
    };
    struct RoadStamp
    {
        const void* world = nullptr;
        const void* list = nullptr;
        int begin = 0, end = 0;
        double sec = -1.0;
        double from[3] = {};
    };

    uint32_t kindOf(const void* atom) const;
    const void* worldAround(const void* atom) const;
    bool isLive(const void* root, const void* atom, uint32_t atomId) const;
    qint64 coordinatedMsecs() const;
    bool playerPlace(const void* sceneAtom, const void* world, double out[3]) const;
    void listBuildings(const void* world, const double player[3], double nowSec);
    void readDetail(const void* world, const BuildingFact& fact, double nowSec, BuildingDetail* out) const;
    void readPending(const void* world, double nowSec, double budgetSec);
    void publishBuildings(const double player[3]);
    void publishCity(const void* world, const double player[3]);
    void readRoads(const void* world, const double player[3], double nowSec);
    void updateSummary();
    void clearLiveWorldLocked();

    mutable QMutex m_lock;
    const void* m_worldAtom = nullptr;
    WorldShape m_shape;
    bool m_hasSea = false;
    bool m_inEnclosure = false;
    bool m_hasPlayer = false;
    double m_player[3] = {};
    float m_worldSunlight = 1.f;
    float m_rawSunLevel = 1.f;
    float m_sunElevRad = 0.f;
    float m_sunPhase = 0.f;
    float m_ambientRgb[3] = {};
    bool m_hasSceneAmbient = false;
    float m_fogDensity = 0.f;
    float m_fogRgb[3] = {};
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
    // Of the drawing thread alone.
    QVector<BuildingFact> m_facts;          // nearest first
    QHash<uint32_t, BuildingDetail> m_details; // by atom id
    QVector<int> m_pending;                 // places in m_facts, the nearest last
    RoadStamp m_roadStamp;
    uint32_t m_shownBuildings = 0;
    uint32_t m_shownResidents = 0;

    QString m_summary;

    bool m_hasExplicitWorldFrame = false;
    OsmWorldFrame m_worldFrame = {};
    QString m_testEmpireNameOverride;
    QHash<QString, QByteArray> m_speciesDna; // lower-case species name -> 24-byte DhDNA_
};

} // namespace game

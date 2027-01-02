// SPDX-License-Identifier: MIT
// 3D multi-domain settlement & city navigation graph (OSM API 1.3).
// Separates Terrain, each platform_id deck, each enclosure_id biodome, and is_undersea
// so NPCs never clip across stacked aerial/sea/undersea/dome boundaries.
#pragma once

#include "nav_ship.h"
#include "osm.h"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace npc {

enum class DomainKind : uint8_t {
    Terrain = 0,
    Platform = 1,
    Enclosure = 2,
    Undersea = 3
};

enum class CityBuildingCategory : uint8_t {
    Home = 0,
    TavernLeisure = 1,
    CivicCommercial = 2,
    Industrial = 3,
    Military = 4,
    Infrastructure = 5
};

constexpr uint8_t kCellOpen = 0u;
constexpr uint8_t kCellRoadShoulder = 1u;
constexpr uint8_t kCellYard = 2u;
constexpr uint8_t kCellBuildingHull = 3u;
constexpr uint8_t kCellFence = 4u;
constexpr uint8_t kCellWater = 5u;
constexpr uint8_t kCellCliff = 6u;
constexpr uint8_t kCellDomeWall = 7u;
constexpr uint8_t kCellEntrance = 8u;

struct NavDomainKey {
    DomainKind kind = DomainKind::Terrain;
    uint32_t platform_id = 0;
    uint32_t enclosure_id = 0;
    bool is_undersea = false;

    bool operator==(const NavDomainKey& o) const {
        return kind == o.kind && platform_id == o.platform_id &&
               enclosure_id == o.enclosure_id && is_undersea == o.is_undersea;
    }

    static NavDomainKey terrain() { return { DomainKind::Terrain, 0u, 0u, false }; }
    static NavDomainKey platform(uint32_t pid) { return { DomainKind::Platform, pid, 0u, false }; }
    static NavDomainKey enclosure(uint32_t eid, uint32_t pid = 0u) { return { DomainKind::Enclosure, pid, eid, false }; }
    static NavDomainKey undersea(uint32_t pid = 0u) { return { DomainKind::Undersea, pid, 0u, true }; }
    static NavDomainKey fromBuilding(const OsmBuildingInfo& b);
};

struct NavDomainKeyHash {
    size_t operator()(const NavDomainKey& k) const {
        uint64_t h = static_cast<uint64_t>(k.kind);
        h = (h * 1099511628211ull) ^ k.platform_id;
        h = (h * 1099511628211ull) ^ k.enclosure_id;
        h = (h * 1099511628211ull) ^ (k.is_undersea ? 1ull : 0ull);
        return static_cast<size_t>(h ^ (h >> 32));
    }
};

struct CityWaypoint {
    NavDomainKey domain;
    float pos[3] = { 0.0f, 0.0f, 0.0f };
    float up[3] = { 0.0f, 0.0f, 1.0f };
    OsmBuilding entrance_building = 0;
};

struct CityBuildingState {
    OsmBuildingInfo info = {};
    NavDomainKey domain;
    bool refined = false; // true once design_loaded == 1 processed
    float entrance_xyz[3] = { 0.0f, 0.0f, 0.0f };
    float bbox_min_xy[2] = { 0.0f, 0.0f };
    float bbox_max_xy[2] = { 0.0f, 0.0f };
    float site_min_xy[2] = { 0.0f, 0.0f };
    float site_max_xy[2] = { 0.0f, 0.0f };
    ShipNavData interior;
};

struct DomainLink {
    NavDomainKey from;
    float from_pos[3] = { 0.0f, 0.0f, 0.0f };
    NavDomainKey to;
    float to_pos[3] = { 0.0f, 0.0f, 0.0f };
};

struct CityPlazaCandidate {
    NavDomainKey domain;
    float pos[3] = { 0.0f, 0.0f, 0.0f };
    OsmBuilding building = 0;
    float base_score = 0.0f;
    uint32_t soft_capacity = 8;
};

struct DomainGrid {
    NavDomainKey key;
    float origin_x = 0.0f;
    float origin_y = 0.0f;
    float ref_alt_msl = 0.0f;
    float cell_size = 6.0f;
    int32_t width = 0;
    int32_t height = 0;
    std::vector<uint8_t> cells;
    std::vector<float> heights;
    std::vector<uint32_t> building_indices;
    bool has_roads = false;

    bool inBounds(int32_t gx, int32_t gy) const {
        return gx >= 0 && gy >= 0 && gx < width && gy < height;
    }
    int32_t worldToGridX(float x) const;
    int32_t worldToGridY(float y) const;
    float gridToWorldX(int32_t gx) const { return origin_x + (static_cast<float>(gx) + 0.5f) * cell_size; }
    float gridToWorldY(int32_t gy) const { return origin_y + (static_cast<float>(gy) + 0.5f) * cell_size; }
    static bool isBlocked(uint8_t kind);
};

class CityNav {
public:
    static constexpr uint32_t kMaxBuildings = 256u;
    static constexpr uint32_t kMaxRoads = 2048u;
    static constexpr uint32_t kMaxFences = 2048u;
    static constexpr int32_t kMaxGridDim = 80;
    static constexpr float kMaxStepFt = 6.0f;
    static constexpr float kLocalBuildingRadiusFt = 256.0f;
    static constexpr float kRebuildMoveThresholdFt = 32.0f;

    // Lazy-builds / refreshes 3D domain-partitioned nav grids around (focus_x, focus_y, focus_z).
    // Performs progressive refinement when a building transitions design_loaded: 0 -> 1.
    // Skips full rebuild when focus hasn't moved significantly and world inputs are unchanged.
    void refreshWorld(float focus_x, float focus_y, float focus_z, bool force = false);
    void clear();
    uint32_t rebuildCount() const { return m_rebuildCount; }
    uint32_t revision() const { return m_rebuildCount; }

    bool hasDomain(const NavDomainKey& key) const;
    bool domainsLinked(const NavDomainKey& a, const NavDomainKey& b) const;
    const DomainGrid* findDomain(const NavDomainKey& key) const;
    const std::vector<DomainGrid>& domains() const { return m_domains; }
    const std::vector<CityBuildingState>& buildings() const { return m_buildings; }
    const OsmCityInfo& cityInfo() const { return m_cityInfo; }

    uint8_t cellKindAt(const NavDomainKey& key, float x, float y) const;
    bool sampleDomainZ(const NavDomainKey& key, float x, float y, float& out_z) const;
    bool findNearestWalkable(const NavDomainKey& key, float x, float y,
                             float& out_x, float& out_y, float& out_z) const;
    static bool findPathInGrid(const DomainGrid& grid, const float from_pos[3],
                               const float to_pos[3], std::vector<CityWaypoint>& out_path);

    bool isBuildingRefined(OsmBuilding b) const;
    bool getBuildingEntrance(OsmBuilding b, float& out_x, float& out_y, float& out_z) const;
    bool findNearestEnclosedShelter(const NavDomainKey& key, const float from_pos[3],
                                    OsmBuilding& out_building, float out_pos[3]) const;

    // Returns false whenever domains are unlinked (never jumps across aerial/sea/undersea/dome).
    bool findPath(const NavDomainKey& from_domain, const float from_pos[3],
                  const NavDomainKey& to_domain, const float to_pos[3],
                  std::vector<CityWaypoint>& out_path) const;

    // Settlement classification & population target (handles capitol_id == 0 bases/outposts).
    static uint32_t classifySettlement(const OsmCityInfo& info,
                                       const std::vector<CityBuildingState>& buildings);
    static uint32_t computeTargetCityNpcCount(const OsmCityInfo& info,
                                              const std::vector<CityBuildingState>& buildings,
                                              Density density);
    static bool isWeatherHazard(const OsmCityInfo& info);
    static bool isNight(const OsmCityInfo& info);

    // Building industry classifier, Tier-5 plaza scorer, DomainGrid perimeter handoff, and interior nav cache.
    static CityBuildingCategory classifyBuildingIndustry(const OsmBuildingInfo& b);
    std::vector<CityPlazaCandidate> rankCityPlazas(const NavDomainKey& domain) const;
    static bool nearestBoundaryCell(const DomainGrid& grid,
                                    const float from_pos[3],
                                    const float toward_xyz[3],
                                    float out_pos[3]);
    const ShipNavData* getOrBuildInteriorNav(OsmBuilding building, double now_s = -1.0);

private:
    const DomainGrid* findDomainLocked(const NavDomainKey& key) const;
    int32_t ensureDomain(const NavDomainKey& key, float ref_alt_msl);
    void buildDomainGrid(DomainGrid& grid,
                         const std::vector<OsmRoadSegment>& roads,
                         const std::vector<OsmFenceSegment>& fences,
                         float focus_x, float focus_y);
    void rasterizeSegment(DomainGrid& grid, float x0, float y0, float x1, float y1,
                          uint8_t kind, float half_width_ft, bool supercover);
    static void transformBoxXY(const OsmBuildingInfo& b, const float bmin[3], const float bmax[3],
                               float out_min_xy[2], float out_max_xy[2]);

    OsmCityInfo m_cityInfo = {};
    bool m_hasBuilt = false;
    float m_lastFocus[3] = { 0.0f, 0.0f, 0.0f };
    uint64_t m_lastSignature = 0;
    uint32_t m_rebuildCount = 0;
    std::vector<CityBuildingState> m_buildings;
    std::unordered_map<OsmBuilding, uint32_t> m_buildingIndex;
    std::vector<DomainGrid> m_domains;
    std::unordered_map<NavDomainKey, uint32_t, NavDomainKeyHash> m_domainIndex;
    std::vector<DomainLink> m_links;
    struct InteriorMeta {
        double last_probe_s = -1.0e30;
        uint32_t raw_rooms = 0;
        uint32_t raw_edges = 0;
        uint32_t raw_spots = 0;
        uint32_t raw_tagged = 0;
        bool probed = false;
    };

    std::unordered_map<OsmBuilding, ShipNavData> m_interiorCache;
    std::unordered_map<OsmBuilding, InteriorMeta> m_interiorMeta;
};

} // namespace npc

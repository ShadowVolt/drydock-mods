// SPDX-License-Identifier: MIT
// The streets, doors, squares and platform decks around the player as a net of places to walk between, for cities in
// the running game. Built a little per tick from the host's lists and replaced in one piece, so moving never stalls.
#pragma once

#include "nav_city.h"
#include "osm.h"
#include "work_budget.h"
#include "world_shape.h"

#include <array>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

namespace npc {

class StreetNet {
public:
    static constexpr float kRadiusFt = 2050.0f;
    static constexpr float kVertexSpacingFt = 48.0f;
    static constexpr float kRebuildMoveFt = 200.0f;
    static constexpr float kCityReachFt = 5280.0f;
    static constexpr uint32_t kNone = UINT32_MAX;

    enum class Place : uint8_t { Road = 0, Path = 1, Apron = 2, Plaza = 3, Deck = 4, Yard = 5, Frontage = 6 };
    enum DoorKind : uint8_t { Home = 0, Work = 1, Leisure = 2, AnyDoor = 3 };
    enum class Ground : uint8_t { Unknown = 0, Good = 1, Bad = 2 };

    struct Vertex {
        float p[3] = { 0.0f, 0.0f, 0.0f };
        uint64_t key = 0;
        Place place = Place::Road;
        Ground ground = Ground::Unknown;
        uint8_t gather = 0xFFu;      // which way the spot for a group lies (eighths of a turn), 0xFF: no room for one
        uint16_t enclosure = 0;      // 1 + index of the dome around it
        bool in_enclosure = false;   // breathable dome air (from dome box or building enclosure_id)
        bool on_empty_deck = false;  // Deck vertex on a platform with zero buildings on it
        bool is_gate = false;        // platform wall-gate portal vertex (pass-through, never gather)
        uint32_t platform_id = 0;        // owning Ground Platform id (0 = terrain / outside)
        uint32_t ground_platform_id = 0; // grounded surface platform id from osm_world_surface_sample (0 = non-platform)
        uint32_t door = kNone;           // an apron's door
        uint32_t first = 0;          // its links in m_links
        uint32_t count = 0;
        // Next vertex on the way to the nearest door of each kind (see DoorKind), and how far that is.
        uint32_t to_door[4] = { kNone, kNone, kNone, kNone };
        float door_ft[4] = { 1.0e30f, 1.0e30f, 1.0e30f, 1.0e30f };
        float alt = 0.0f;            // feet above sea level, once the ground is known
    };

    struct Link {
        uint32_t to = 0;
        float len = 0.0f;
        float half = 2.5f;           // how far from the middle people may walk
        bool road = false;           // true for paved game OsmRoadSegment links
    };

    struct Door {
        OsmBuilding building = 0;
        uint32_t block = 0;
        uint32_t apron = 0;
        uint64_t key = 0;            // the same in every session, from the place
        float inside[3] = { 0.0f, 0.0f, 0.0f };
        float threshold[3] = { 0.0f, 0.0f, 0.0f };
        bool has_threshold = false;
        uint32_t enclosure_id = 0;
        CityBuildingCategory category = CityBuildingCategory::CivicCommercial;
    };

    // One building: an oriented box in its own frame.
    struct Block {
        OsmBuildingInfo info = {};
        float lo[3] = { 0.0f, 0.0f, 0.0f };
        float hi[3] = { 0.0f, 0.0f, 0.0f };
        float center[3] = { 0.0f, 0.0f, 0.0f };
        float reach = 0.0f;
        float ground_z = 0.0f;       // local ground plane (site Z when flat & near 0, else 0)
        float deck_z = 0.0f;         // local Z of platform deck floor
        float deck_alt = 0.0f;       // world altitude of platform deck floor (for parapet rejection)
        uint32_t building_count = 0; // count of non-deck, non-dome buildings on this platform
        bool has_deck_alt = false;
        bool has_buildings = false;  // true on a platform block that carries non-deck buildings
        bool has_roads = false;      // true on a platform block that carries game roads
        bool walled = false;         // true on a walled platform (parapet > 6 ft or perimeter gates)
        bool solid = false;
        bool deck = false;
        bool dome = false;
        bool square = false;
        CityBuildingCategory category = CityBuildingCategory::Infrastructure;
    };

    struct Fence {
        float a[3];
        float b[3];
        float mid[3];
        float reach;
    };

    void clear();

    // Reads the host's lists now and then, goes on building, and looks up the ground under new places.
    // True when a new net has taken the old one's place.
    bool advance(const WorldShape& shape, const float focus[3], double now_s, WorkBudget& budget);

    bool ready() const { return m_published; }
    bool hasDomes() const { return m_hasDomes; }
    bool hasRoads() const { return m_hasRoads; }
    // All ground within reach has been looked up.
    bool grounded() const { return m_published && m_groundCursor >= m_order.size(); }
    uint32_t generation() const { return m_generation; }

    const std::vector<Vertex>& vertices() const { return m_vertices; }
    const std::vector<Link>& links() const { return m_links; }
    const std::vector<Door>& doors() const { return m_doors; }
    const std::vector<Block>& blocks() const { return m_blocks; }

    uint32_t find(uint64_t key) const;
    uint32_t findDoor(uint64_t key) const;
    const Block* findBlock(OsmBuilding b) const;
    uint32_t nearestGood(const WorldShape& shape, const float p[3], float most_ft) const;
    bool usable(uint32_t from, const Link& l) const;

    // No building or fence between two places, for somebody `half` feet wide to each side.
    bool clear(const WorldShape& shape, const float a[3], const float b[3], float half) const;
    bool gatherCenter(const WorldShape& shape, uint32_t vertex, float out[3]) const;

    static DoorKind doorKind(CityBuildingCategory c);
    static float blockGroundZ(const OsmBuildingInfo& b);
    static uint64_t placeKey(const float p[3]);
    static void toLocal(const float m[12], const float p[3], float out[3]);
    static void toWorld(const float m[12], const float l[3], float out[3]);

    uint32_t surfaceLookups() const { return m_lookups; }

private:
    struct RawLink { uint32_t a, b; float half; bool road; };
    struct SolidRef { float c[3]; float reach; uint32_t idx; };
    struct GroundSample {
        float p[3] = { 0.0f, 0.0f, 0.0f };
        float alt = std::numeric_limits<float>::quiet_NaN();
        uint8_t surface_kind = 0;
        uint32_t platform_id = 0;
    };
    struct DirtyZone {
        float center[3] = { 0.0f, 0.0f, 0.0f };
        float r2 = 0.0f;
    };
    enum class Stage : uint8_t { Idle, Blocks, Fences, Roads, Doors, Decks, Crossings, DoorLinks, Lanes, Gather, Sort, Publish };

    struct Job {
        Stage stage = Stage::Idle;
        uint32_t i = 0;
        uint32_t sub = 0;
        float focus[3] = { 0.0f, 0.0f, 0.0f };
        std::vector<Vertex> vertices;
        std::vector<RawLink> raw;
        std::vector<Link> links;
        std::vector<Door> doors;
        std::vector<Block> blocks;
        std::vector<SolidRef> solid_blocks;
        std::vector<uint32_t> walled_platforms;
        std::vector<Fence> fences;
        std::vector<uint32_t> square_anchors;
        std::vector<uint32_t> gate_anchors;
        std::vector<uint32_t> yard_anchors;
        std::vector<uint32_t> frontage_verts;
        std::vector<uint32_t> vertex_block;
        std::vector<int32_t> head, next;
        std::vector<std::array<float, 3>> gather_centers;
        uint32_t crossings_end = 0;
        uint32_t lanes_end = 0;
        bool has_roads = false;
    };

    void poll(double now_s);
    void startJob(const float focus[3]);
    bool stepJob(const WorldShape& shape, WorkBudget& budget);
    void publish();
    uint32_t addVertex(Job& j, const float p[3], Place place, bool weld);
    template <typename F> void eachNear(const Job& j, const float p[3], F&& f) const;
    void addYard(const WorldShape& shape, Job& j, const Block& k, uint32_t apron);
    void addLink(Job& j, uint32_t a, uint32_t b, float half, bool road);
    void addPath(const WorldShape& shape, Job& j, uint32_t a, uint32_t b);
    static bool clearOf(const WorldShape& shape, const std::vector<Block>& blocks, const std::vector<Fence>& fences,
                        const float a[3], const float b[3], float half);
    static bool insideAny(const std::vector<Block>& blocks, const float p[3], float margin);
    static bool clearInJob(const WorldShape& shape, const Job& j, const float a[3], const float b[3], float half);
    static bool insideInJob(const Job& j, const float p[3], float margin);
    void lookUpGround(const WorldShape& shape, WorkBudget& budget);
    void findDoorWays(uint8_t kind);
    bool isWalledPlatform(uint32_t pid) const {
        if (pid == 0u) return false;
        for (uint32_t w : m_walledPlatforms) {
            if (w == pid) return true;
        }
        return false;
    }

    std::vector<OsmBuildingInfo> m_rawBuildings;
    std::vector<OsmRoadSegment> m_rawRoads;
    std::vector<OsmFenceSegment> m_rawFences;
    uint64_t m_rawHash[3] = { 0, 0, 0 };
    double m_nextPollS = -1.0e30;
    uint32_t m_pollTurn = 0;
    bool m_polledAll = false;
    bool m_rawChanged = false;

    Job m_job;
    bool m_published = false;
    bool m_hasDomes = false;
    bool m_hasRoads = false;
    uint32_t m_generation = 0;
    float m_builtFocus[3] = { 0.0f, 0.0f, 0.0f };
    std::vector<Vertex> m_vertices;
    std::vector<Link> m_links;
    std::vector<Door> m_doors;
    std::vector<Block> m_blocks;
    std::vector<Fence> m_fences;
    std::vector<uint32_t> m_walledPlatforms;
    std::vector<std::pair<uint64_t, uint32_t>> m_byKey;
    std::vector<uint32_t> m_order;
    size_t m_groundCursor = 0;
    bool m_groundNew = false;
    uint8_t m_waysLeft = 0;
    double m_lastWaysS = -1.0e30;
    double m_nowS = 0.0;
    std::unordered_map<uint64_t, GroundSample> m_groundKnown; // raw surface sample, or NaN alt where nobody can stand
    std::vector<DirtyZone> m_dirtyZones;
    bool m_dirtyAllGround = false;
    std::vector<uint32_t> m_scratch;
    uint32_t m_lookups = 0;
};

} // namespace npc

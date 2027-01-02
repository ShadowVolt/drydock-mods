// SPDX-License-Identifier: MIT
// Cached ship & space-station navigation graph, heuristic room classifier, Drydock marker
// parser, compact AuScOldPlan fallback, and arbitrary gravity_up tangent-frame math.
#pragma once

#include "osm.h"
#include "work_budget.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace npc {

enum class Density : uint8_t {
    Low = 0,
    Medium = 1,
    High = 2,
    Crowded = 3
};

// Matches OpenShores SPACECRAFT_STRUCTURE (OsmShipState.ship_structure at offset 520).
enum class ShipStructure : uint32_t {
    Hull = 0,
    Starship = 1,
    Spaceship = 2,
    Station = 4
};

enum class RoomClass : uint8_t {
    Unknown = 0,
    Bridge,
    Ops,
    Engineering,
    Mess,
    Bar,
    Lounge,
    Quarters,
    Medical,
    Cargo,
    Hangar,
    Airlock,
    Transporter,
    Corridor
};

enum class ZoneRule : uint8_t {
    None = 0,
    Private = 1,
    CrewOnly = 2,
    Busy = 3,
    Quiet = 4,
    Gather = 5,
    Meal = 6,
    Sleep = 7
};

enum class SpaceGoal : uint8_t {
    Gather = 0,
    Meal = 1,
    Sleep = 2,
    Work = 3
};

enum class GravityType : uint32_t {
    Natural = 0,
    Artificial = 1,
    Zero = 2
};

enum class WalkEdgeKind : uint32_t {
    Walk = OSM_EDGE_WALK,
    Door = OSM_EDGE_DOOR,
    Ladder = OSM_EDGE_LADDER,
    Lift = OSM_EDGE_LIFT,
    Airlock = OSM_EDGE_AIRLOCK,
    Stair = OSM_EDGE_STAIR
};

// Compact API 1.3 spot kinds (0..13) and raw OpenShores AuScPart::PART_TYPE anchors (>= 42).
constexpr uint32_t kSpotGeneric = OSM_SPOT_GENERIC;
constexpr uint32_t kSpotBerth = OSM_SPOT_BERTH;
constexpr uint32_t kSpotStation = OSM_SPOT_STATION;
constexpr uint32_t kSpotSeat = OSM_SPOT_SEAT;
constexpr uint32_t kSpotWork = OSM_SPOT_WORK;
constexpr uint32_t kSpotWaypoint = OSM_SPOT_WAYPOINT;
constexpr uint32_t kSpotItem = OSM_SPOT_ITEM;
constexpr uint32_t kSpotGameTable = OSM_SPOT_GAME_TABLE;
constexpr uint32_t kSpotCitizenPost = OSM_SPOT_CITIZEN_POST;
constexpr uint32_t kSpotTroopPost = OSM_SPOT_TROOP_POST;
constexpr uint32_t kSpotLivestockPost = OSM_SPOT_LIVESTOCK_POST;
constexpr uint32_t kSpotStationDesigner = OSM_SPOT_STATION_DESIGNER;
constexpr uint32_t kSpotParkingSpot = OSM_SPOT_PARKING_SPOT;
constexpr uint32_t kSpotVehicleBay = OSM_SPOT_VEHICLE_BAY;

constexpr uint32_t kPartLift = 9u;
constexpr uint32_t kPartTroopPost = 42u;
constexpr uint32_t kPartVehicleBay = 43u;
constexpr uint32_t kPartVehiclePark = 44u;
constexpr uint32_t kPartVehicleLaunch = 45u;
constexpr uint32_t kPartGameTable = 51u;
constexpr uint32_t kPartVehicleLand = 62u;
constexpr uint32_t kPartRocketPark = 78u;
constexpr uint32_t kPartCitizenPost = 83u;
constexpr uint32_t kPartLivestockPost = 84u;
constexpr uint32_t kPartSpacecraftParkingSpot = 85u;
constexpr uint32_t kPartStationDesigner = 86u;

constexpr uint32_t kOldPlanRoomIdBase = 0xF000u;
constexpr const char* kNpcMarkerPrefix = "#osm1-x-immersive-npcs-";

// Arbitrary-up tangent-frame math (never assumes hardcoded +Z).
void normalizeOrFallback(const float v[3], const float fallback[3], float out[3]);
void buildTangentBasis(const float up[3], const float forward_hint[3],
                       float right_out[3], float forward_out[3], float up_out[3]);
void composeActorXform(const float pos[3], const float forward[3], const float up[3],
                       float scale, float xform_out[12]);

struct ShipRoomNode {
    uint32_t room_id = 0;
    std::string name;
    RoomClass room_class = RoomClass::Unknown;
    uint32_t room_type = 0;
    uint32_t access = 0;
    uint32_t gravity_type = static_cast<uint32_t>(GravityType::Artificial);
    float gravity_up[3] = { 0.0f, 0.0f, 1.0f };
    float air = 1.0f;
    uint32_t light_state = 1u;
    uint32_t sunlit = 0u;
    float bbox_min[3] = { 0.0f, 0.0f, 0.0f };
    float bbox_max[3] = { 0.0f, 0.0f, 0.0f };
    float center[3] = { 0.0f, 0.0f, 0.0f };
    bool is_private = false;
    bool is_crew_only = false;
    bool is_busy = false;
    bool is_quiet = false;
    bool is_gather_zone = false;
    bool is_meal_zone = false;
    bool is_sleep_zone = false;
    bool is_lift_room = false;
    bool is_transporter_room = false;
    bool is_synthetic_old_plan = false;
    bool isTransitOnly() const { return is_lift_room || is_transporter_room; }
};

struct ShipEdgeNode {
    uint32_t edge_id = 0;
    uint32_t edge_kind = 0;
    uint32_t from_room = 0;
    uint32_t to_room = 0;
    uint32_t part_id = 0;
    float p0[3] = { 0.0f, 0.0f, 0.0f };
    float p1[3] = { 0.0f, 0.0f, 0.0f };
    uint32_t access = 0;
    bool open = true;
    bool locked = false;
    uint32_t lift_id = 0;
    uint32_t stop_index = 0;
    std::string stop_name;
    float from_gravity_up[3] = { 0.0f, 0.0f, 1.0f };
    float gravity_up[3] = { 0.0f, 0.0f, 1.0f };
    float length = 0.0f;
};

struct ShipSpotNode {
    uint32_t spot_id = 0;
    uint32_t spot_kind = 0;
    uint32_t room_id = 0;
    uint32_t part_id = 0;
    float pos[3] = { 0.0f, 0.0f, 0.0f };
    float facing[3] = { 0.0f, 1.0f, 0.0f };
    float gravity_up[3] = { 0.0f, 0.0f, 1.0f };
    uint32_t posture = 0;
    bool occupied = false;
    uint32_t berth_type = 0;
    uint32_t flags = 0;
    bool from_marker = false;
    std::string activity;
    std::string wp_role;
    float dwell_s = 15.0f;
    uint32_t priority = 5u;
};

struct ShipZoneMarker {
    uint32_t part_id = 0;
    ZoneRule rule = ZoneRule::None;
    float pos[3] = { 0.0f, 0.0f, 0.0f };
    float radius_ft = 12.0f;
    uint32_t room_id = 0;
};

struct ShipWaypoint {
    uint32_t room_id = 0;
    float pos[3] = { 0.0f, 0.0f, 0.0f };
    float gravity_up[3] = { 0.0f, 0.0f, 1.0f };
    uint32_t edge_id = 0;
    uint32_t edge_kind = 0;
    uint32_t lift_id = 0;
    uint32_t stop_index = 0;
    uint8_t transit_kind = 0; // 0 = Normal, 1 = LiftEnter, 2 = LiftExit
};

struct ShipRoomGrid {
    enum class GridStage : uint8_t { Unstarted = 0, Seeding = 1, Flooding = 2, Ready = 3 };
    bool built = false;
    bool has_floor_data = false;
    GridStage stage = GridStage::Unstarted;
    float right[3] = { 1.0f, 0.0f, 0.0f };
    float forward[3] = { 0.0f, 1.0f, 0.0f };
    float up[3] = { 0.0f, 0.0f, 1.0f };
    float origin_u = 0.0f;
    float origin_v = 0.0f;
    float cell_size = 2.5f;
    float max_step_dh = 3.0f;
    int32_t width = 0;
    int32_t height = 0;
    // Incremental build scratch (emptied when stage == Ready).
    float h_min = 0.0f;
    float h_max = 0.0f;
    uint8_t seed_phase = 0;
    uint32_t seed_cursor = 0;
    bool fallback_has_best = false;
    int32_t fallback_bx = 0;
    int32_t fallback_by = 0;
    float fallback_bh = 0.0f;
    std::vector<std::pair<int32_t, int32_t>> bfs_queue;
    size_t bfs_head = 0;
    uint8_t bfs_dir = 0;
    // 0 = blocked/void/wall/barrier, 1 = open interior floor, 2 = wall-adjacent floor.
    std::vector<uint8_t> walkable;
    // 0 = blocked/void/wall/barrier, 1 = 8-adj to blocked/OOB, 2 = 8-adj to 1, 3 = deep interior (>= 2 cells from walls).
    std::vector<uint8_t> wall_dist;
    // 1 = transit-only no-dwell cell (within 5.0 ft of doors/lifts/stairs or 1-cell bottleneck).
    std::vector<uint8_t> no_dwell;
    std::vector<float> floor_h;
};

struct RoomSuitability {
    uint32_t room_id = 0;
    float gather_score = 0.0f;
    float meal_score = 0.0f;
    float sleep_score = 0.0f;
    float work_score = 0.0f;
    bool transit_only = false;
    uint32_t soft_capacity = 2;
    uint32_t berth_count = 0;
    uint32_t seat_count = 0;
    uint32_t work_spot_count = 0;
    float walkable_sqft = 0.0f;
};

struct OpenFloorSpot {
    float pos[3] = { 0.0f, 0.0f, 0.0f };
    float facing[3] = { 0.0f, 1.0f, 0.0f };
    bool is_ring = false;
    uint32_t ring_id = 0;
};

struct ShipNavData {
    uint64_t design_id = 0;
    uint32_t revision = 1;
    uint32_t air_revision = 1;
    OsmShip ship = 0;
    bool is_old_plan = false;
    std::vector<ShipRoomNode> rooms;
    std::vector<ShipEdgeNode> edges;
    std::vector<ShipSpotNode> spots;
    std::vector<ShipZoneMarker> zones;
    uint32_t skipped_stale_markers = 0;
    std::unordered_map<uint32_t, uint32_t> room_index_by_id;
    std::vector<std::vector<uint32_t>> adj_edges;
    std::shared_ptr<std::vector<ShipRoomGrid>> room_grids;
    std::vector<RoomSuitability> room_suitability;
    bool has_bar_room = false;
    bool budgeted_grids = false;
    bool has_crew_count_tag = false;
    uint32_t crew_count_tag = 0;
    uint32_t berth_count = 0;
    uint32_t citizen_post_count = 0;
    uint32_t troop_post_count = 0;
    uint32_t parking_spot_count = 0;
};

class ShipNav {
public:
    static constexpr uint32_t kMaxRooms = 512u;
    static constexpr uint32_t kMaxEdges = 2048u;
    static constexpr uint32_t kMaxSpots = 2048u;
    static constexpr uint32_t kMaxTagged = 512u;

    // Fetches cached graph for design_id or builds via osm_ship_walk_* / osm_parts_tagged
    // (with osm_ship_floor_sample AuScOldPlan fallback when walk rooms are empty).
    // Optional bounds_hint = {min_x, min_y, min_z, max_x, max_y, max_z} expands OldPlan probing.
    const ShipNavData* getOrBuild(OsmShip ship, uint64_t design_id,
                                  bool force_rebuild = false,
                                  const float bounds_hint[6] = nullptr,
                                  double now_s = -1.0);

    // Pure builder used by both ships and loaded building interiors.
    static ShipNavData buildFromRaw(
        uint64_t design_id,
        OsmShip ship,
        const std::vector<OsmWalkRoom>& raw_rooms,
        const std::vector<OsmWalkEdge>& raw_edges,
        const std::vector<OsmWalkSpot>& raw_spots,
        const std::vector<OsmTaggedPart>& raw_tagged);

    // Live state mutators on cached designs (air pressure, door lock/open state).
    bool updateRoomAir(uint64_t design_id, uint32_t room_id, float air);
    bool refreshLiveRoomConditions(OsmShip ship, uint64_t design_id);
    bool updateEdgeState(uint64_t design_id, uint32_t edge_id, bool open, bool locked);
    void invalidate(uint64_t design_id);
    void clear();
    void setBudgetedGrids(bool enabled) { m_budgetedGrids = enabled; }

    static RoomClass classifyRoom(const char* name, uint32_t room_type,
                                  bool has_bar_spot = false, bool has_parking_spot = false);
    static bool isParkingSpotKind(uint32_t spot_kind);
    static bool isCitizenPostKind(uint32_t spot_kind);
    static bool isTroopPostKind(uint32_t spot_kind);
    static bool isStationDesignerKind(uint32_t spot_kind);
    static bool isRoomHit(const ShipRoomNode& room, const float pos[3], float margin_ft = 0.0f);
    static void roomFloorAnchor(const ShipRoomNode& room, float out_pos[3]);
    static bool snapToShipFloor(OsmShip ship, float pos[3], const float up[3],
                                float probe_up_ft = 2.0f, float max_delta_ft = 4.5f,
                                uint32_t* out_room_id = nullptr);
    static const ShipRoomGrid* ensureRoomGrid(const ShipNavData& nav, uint32_t room_idx);
    static const ShipRoomGrid* stepRoomGrid(const ShipNavData& nav, uint32_t room_idx, WorkBudget* budget);
    static bool advanceRoomGrids(const ShipNavData& nav, const float* focus_pos, WorkBudget& budget);
    static bool isRoomGridReady(const ShipNavData& nav, uint32_t room_id);
    static bool roomHasFloorGrid(const ShipNavData& nav, uint32_t room_id);
    static bool isPointWalkableInRoom(const ShipNavData& nav, uint32_t room_id,
                                      const float pos[3], float max_dh_ft = 3.0f);
    static bool nearestWalkablePointInRoom(const ShipNavData& nav, uint32_t room_id,
                                           const float pos[3], float out_pos[3],
                                           int32_t max_radius_cells = 6);
    static bool pickWalkablePointInRoom(const ShipNavData& nav, uint32_t room_id,
                                        uint32_t seed, const float* avoid_near,
                                        float min_dist_ft, float out_pos[3]);
    static bool roomWallClearancePush(const ShipNavData& nav, uint32_t room_id,
                                      const float pos[3], float out_push[3]);
    static uint32_t findContainingRoom(const ShipNavData& nav, const float pos[3], float margin_ft = 1.5f);
    static bool roomAllowsAmbient(const ShipNavData& nav, uint32_t room_id);

    // 5-tier Space Suitability Scorer & Stage B anti-dogpiling samplers.
    static void computeRoomSuitability(ShipNavData& nav,
                                       uint32_t ship_flags = 0u,
                                       const std::vector<OsmStation>* stations = nullptr,
                                       const std::vector<OsmSystem>* systems = nullptr);
    static uint32_t pickBestRoomForGoal(const ShipNavData& nav,
                                        SpaceGoal goal,
                                        uint32_t seed,
                                        const std::unordered_map<uint32_t, uint32_t>* room_occupancy = nullptr,
                                        uint32_t tie_room_id = 0u,
                                        uint32_t avoid_room_id = 0u);
    static bool isCellNoDwell(const ShipNavData& nav, uint32_t room_id, const float pos[3]);
    static bool sampleOpenFloorGatherSpot(const ShipNavData& nav,
                                          uint32_t room_id,
                                          uint32_t seed,
                                          const std::vector<float>& occupied_xyz,
                                          const float* tie_pos,
                                          OpenFloorSpot& out);
    static bool sampleWorkPerimeterSpot(const ShipNavData& nav,
                                        uint32_t room_id,
                                        uint32_t seed,
                                        const std::vector<float>& occupied_xyz,
                                        OpenFloorSpot& out);

    // Quiet-space scaling honoring ship_structure (offset 520), power, berths, density,
    // station facilities (park_spacecraft, has_bar, cargo_used, repair_secs), and moored vessels.
    static uint32_t computeTargetNpcCount(const ShipNavData& nav,
                                          const OsmShipState& state,
                                          uint32_t roster_count,
                                          Density density,
                                          uint32_t nearby_moored_or_docked = 0);

    // Hierarchical A* across doors, ladders, and turbo lifts (never clips deck jumps).
    static bool findPath(const ShipNavData& nav,
                         uint32_t start_room_id, const float start_pos[3],
                         uint32_t goal_room_id, const float goal_pos[3],
                         std::vector<ShipWaypoint>& out_path,
                         bool respect_private = true);

    static bool isCloaked(const OsmShipState& state);
    static bool isStation(const ShipNavData& nav, const OsmShipState& state);

private:
    static bool synthesizeOldPlan(OsmShip ship,
                                  const float bounds_hint[6],
                                  std::vector<OsmWalkRoom>& out_rooms,
                                  std::vector<OsmWalkEdge>& out_edges,
                                  std::vector<OsmWalkSpot>& out_spots);
    static void applyTaggedMarkers(ShipNavData& data, const std::vector<OsmTaggedPart>& tagged);
    static void rebuildAdjacency(ShipNavData& data);

    struct CacheMeta {
        double last_probe_s = -1.0e30;
        uint32_t raw_rooms = 0;
        uint32_t raw_edges = 0;
        uint32_t raw_spots = 0;
        uint32_t raw_tagged = 0;
    };

    bool m_budgetedGrids = false;
    std::unordered_map<uint64_t, ShipNavData> m_cache;
    std::unordered_map<uint64_t, CacheMeta> m_cacheMeta;
    ShipNavData m_transient; // used only when design_id == 0
};

} // namespace npc

// SPDX-License-Identifier: MIT
// Flat Structure-of-Arrays (SoA) crowd simulator with 20/5/1 Hz LOD cadence, spatial-hash
// local separation, arbitrary gravity_up tangent-frame locomotion, social clusters, service
// droids, concurrent ship+station batches, and full dynamic reactivity (OSM API 1.3).
#pragma once

#include "identity.h"
#include "nav_city.h"
#include "nav_ship.h"
#include "osm.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace npc {

enum class NpcRole : uint8_t {
    Crew = 0,
    Officer = 1,
    Engineer = 2,
    Security = 3,
    Passenger = 4,
    Shopkeeper = 5,
    HangarTech = 6,
    RepairTech = 7,
    MooredVisitor = 8,
    ServiceDroid = 9,
    Civilian = 10,
    Worker = 11,
    Garrison = 12,
    OutpostTech = 13
};

enum class NpcState : uint8_t {
    Idle = 0,
    Walk = 1,
    Run = 2,
    Sit = 3,
    Eat = 4,
    WorkConsole = 5,
    WorkKneel = 6,
    TalkGesture = 7,
    TalkNod = 8,
    Salute = 9,
    Brace = 10,
    Sleep = 11,
    Carry = 12,
    Cower = 13
};

struct SocialCluster {
    uint32_t id = 0;
    uint32_t frame_kind = OSM_FRAME_SHIP;
    uint32_t frame_handle = 0;
    uint32_t room_or_domain = 0;
    float cx = 0.0f;
    float cy = 0.0f;
    float cz = 0.0f;
    float ux = 0.0f;
    float uy = 0.0f;
    float uz = 1.0f;
    uint32_t speaker_member = 0;
    float turn_timer = 0.0f;
    std::vector<uint32_t> member_indices;
};

struct ActorDebugState {
    uint32_t actor_id = 0;
    uint32_t slot_idx = 0;
    NpcRole role = NpcRole::Crew;
    NpcState state = NpcState::Idle;
    uint32_t outfit = 0;
    uint32_t room_id = 0;
    uint32_t target_room_id = 0;
    uint32_t clip_a = 0;
    float px = 0.0f, py = 0.0f, pz = 0.0f;
    float fx = 0.0f, fy = 1.0f, fz = 0.0f;
    float ux = 0.0f, uy = 0.0f, uz = 1.0f;
    bool is_droid = false;
    bool in_zero_g = false;
    bool evading_player = false;
    bool ghost_pass = false;
    bool sheltered = false;
    uint32_t unstuck_count = 0;
    uint8_t lift_phase = 0; // 0 = None, 1 = WaitingAtVestibule, 2 = InTransitHidden
    uint8_t lod = 0;
};

struct PathNode {
    uint32_t room_id = 0;
    float x = 0.0f, y = 0.0f, z = 0.0f;
    float ux = 0.0f, uy = 0.0f, uz = 1.0f;
    uint32_t edge_kind = 0;
    uint8_t transit_kind = 0; // 0 = Normal, 1 = LiftEnter, 2 = LiftExit
};

// Flat SoA container backing one simulation batch (either one ship/station or the outdoor world).
struct CrowdSoA {
    std::vector<uint32_t> actor_id;
    std::vector<uint32_t> slot_idx;
    std::vector<uint32_t> frame_kind;
    std::vector<uint32_t> frame_handle;
    std::vector<uint32_t> domain_idx;
    std::vector<uint32_t> room_id;
    std::vector<uint32_t> target_room_id;
    std::vector<uint32_t> archetype;
    std::vector<uint32_t> outfit;
    std::vector<uint32_t> base_outfit;
    std::vector<uint32_t> tint_rgba;
    std::vector<float> scale;
    std::vector<uint8_t> role;
    std::vector<uint8_t> is_droid;
    std::vector<uint8_t> in_zero_g;
    std::vector<uint8_t> evading_player;
    std::vector<uint8_t> ghost_pass;
    std::vector<uint8_t> sheltered;
    std::vector<uint8_t> forced_blocked;
    std::vector<uint8_t> lod;

    std::vector<float> px, py, pz;
    std::vector<float> vx, vy, vz;
    std::vector<float> fx, fy, fz;
    std::vector<float> ux, uy, uz;
    std::vector<float> tx, ty, tz;
    std::vector<float> home_x, home_y, home_z;
    std::vector<uint32_t> home_room_id;

    std::vector<float> base_speed;
    std::vector<float> stride_phase;
    std::vector<float> stuck_timer;
    std::vector<float> last_prog_x, last_prog_y, last_prog_z;
    std::vector<uint32_t> unstuck_count;
    std::vector<float> tick_accum;

    std::vector<uint8_t> state;
    std::vector<uint8_t> duty_state;
    std::vector<uint32_t> clip_a;
    std::vector<uint32_t> clip_b;
    std::vector<float> phase_a;
    std::vector<float> phase_b;
    std::vector<float> blend;
    std::vector<float> head_yaw;
    std::vector<float> head_pitch;
    std::vector<float> state_timer;
    std::vector<float> activity_timer;
    std::vector<uint32_t> spot_idx;
    std::vector<uint8_t> arrival_state;
    std::vector<float> arrival_fx, arrival_fy, arrival_fz;
    std::vector<float> arrival_dwell;
    std::vector<uint32_t> task_seq;
    std::vector<uint32_t> prop_mesh;
    std::vector<uint32_t> cluster_id;
    std::vector<uint32_t> flags;
    std::vector<uint32_t> ship_order;
    std::vector<uint32_t> order_room_id;

    std::vector<std::vector<PathNode>> paths;
    std::vector<uint32_t> path_cursor;
    std::vector<uint8_t> lift_phase;
    std::vector<float> lift_timer;
    std::vector<uint8_t> lift_hold_retries;

    size_t size() const { return actor_id.size(); }
    void clear();
    void reserve(size_t cap);
    void resize(size_t n);
};

class CrowdSim {
public:
    static constexpr float kNearShipFt = 65.0f;
    static constexpr float kMidShipFt = 150.0f;
    static constexpr float kNearCityFt = 80.0f;
    static constexpr float kMidCityFt = 280.0f;
    static constexpr float kNearIntervalS = 0.0f;  // full host frame rate (60 Hz)
    static constexpr float kMidIntervalS = 0.20f;  // 5 Hz (ship uses 20 Hz)
    static constexpr float kFarIntervalS = 1.00f;  // 1 Hz
    static constexpr float kUnstuckTimeoutS = 3.0f;
    static constexpr float kHashCellFt = 8.0f;
    static constexpr uint32_t kHashBuckets = 1024u; // power of two

    static uint32_t clipForState(NpcState st);
    static NpcState representativeStateForClip(uint32_t clip_id);

    void setPlayerView(const OsmPlayerView& view);
    void setNightMode(bool is_night) { m_shipNightOverride = is_night; }
    void setShadowsEnabled(bool enabled) { m_shadowsEnabled = enabled; }

    // Synchronizes a ship/station batch without disturbing other concurrently active batches
    // (supports docked child ship + parent SC_Station simultaneously).
    void syncShip(OsmShip ship,
                  const ShipNavData& nav,
                  const OsmShipState& state,
                  const std::vector<OsmRosterEntry>& roster,
                  const IdentityStore& ids,
                  Density density,
                  uint32_t nearby_moored_or_docked = 0);
    void removeShip(OsmShip ship);

    // Synchronizes outdoor city/military-base/outpost crowd.
    void syncWorld(const CityNav& city_nav,
                   const OsmCityInfo& city_info,
                   const IdentityStore& ids,
                   Density density);
    void clearWorld();

    // Event & order hooks.
    void onShipEvent(OsmShip ship, const OsmEvent& ev);
    void applyShipOrder(OsmShip ship, uint32_t slot_idx, ShipOrder order, uint32_t room_id);

    // Advances all active ship/station batches and the world batch.
    void tick(float dt_s);

    // Emits GPU-instanced actor batches independently per ship/station and for world.
    void buildShipInstances(OsmShip ship, std::vector<OsmActorInstance>& out) const;
    void buildWorldInstances(std::vector<OsmActorInstance>& out) const;

    uint32_t shipActorCount(OsmShip ship) const;
    uint32_t worldActorCount() const;
    float shipSpeedScale(OsmShip ship) const;

    // Debug / headless test helpers.
    bool debugGetShipActor(OsmShip ship, uint32_t idx, ActorDebugState& out) const;
    bool debugGetShipActorById(OsmShip ship, uint32_t actor_id, ActorDebugState& out) const;
    bool debugGetWorldActor(uint32_t idx, ActorDebugState& out) const;
    bool debugGetWorldActorById(uint32_t actor_id, ActorDebugState& out) const;
    void debugPlaceShipActor(OsmShip ship, uint32_t idx,
                             float px, float py, float pz,
                             float tx, float ty, float tz);
    void debugPlaceShipActorInRoom(OsmShip ship, uint32_t idx, uint32_t room_id,
                                   float px, float py, float pz);
    void debugForceBlocked(OsmShip ship, uint32_t idx, bool blocked);
    void debugSetWorldActorCount(const CityNav& city_nav,
                                 const OsmCityInfo& city_info,
                                 const IdentityStore& ids,
                                 uint32_t count);
    bool debugGetWorldBounds(uint32_t domain_idx, float& min_x, float& max_x,
                             float& min_y, float& max_y) const;
    uint8_t debugWorldCellAt(uint32_t domain_idx, float x, float y) const;

private:
    struct ShipBatch {
        OsmShip ship = 0;
        ShipNavData nav;
        uint32_t nav_revision = 0;
        uint32_t air_revision = 0;
        OsmShipState state = {};
        float speed_scale = 1.0f;
        float combat_brace_timer = 0.0f;
        std::unordered_map<uint32_t, float> room_fire_timer;
        std::unordered_map<uint32_t, float> room_air_override;
        CrowdSoA soa;
        std::vector<SocialCluster> clusters;
        float cluster_refresh_timer = 4.0f;
        uint32_t nearby_moored = 0;
        bool initialized = false;
    };

    struct WorldBatch {
        OsmCityInfo city = {};
        bool hazard_active = false;
        bool is_night = false;
        float morale = 75.0f;
        CrowdSoA soa;
        std::vector<SocialCluster> clusters;
        std::vector<DomainGrid> grids;
        std::vector<NavDomainKey> domain_keys;
        std::vector<float> domain_bounds_min_x;
        std::vector<float> domain_bounds_max_x;
        std::vector<float> domain_bounds_min_y;
        std::vector<float> domain_bounds_max_y;
        std::vector<float> domain_ref_z;
        std::vector<float> building_ent_x;
        std::vector<float> building_ent_y;
        std::vector<float> building_ent_z;
        std::vector<uint32_t> building_dom_idx;
        std::vector<uint8_t> needs_path;
        uint32_t nav_revision = 0;
        uint32_t repath_cursor = 0;
        bool initialized = false;
    };

    void populateShipActors(ShipBatch& batch,
                            const std::vector<OsmRosterEntry>& roster,
                            const IdentityStore& ids,
                            uint32_t target_count);
    void populateWorldActors(WorldBatch& batch,
                             const CityNav& city_nav,
                             const IdentityStore& ids,
                             uint32_t target_count);
    void updateShipReactivity(ShipBatch& batch);
    void updateWorldReactivity(WorldBatch& batch, const CityNav& city_nav);
    void stepBatch(CrowdSoA& soa,
                   std::vector<SocialCluster>& clusters,
                   const ShipBatch* ship_ctx,
                   WorldBatch* world_ctx,
                   float dt_s,
                   bool is_ship);
    void assignShipNextTask(const ShipBatch& batch, CrowdSoA& s, uint32_t idx, uint32_t seed,
                            bool same_room_only = false);
    void assignShipRoamTarget(const ShipBatch& batch, CrowdSoA& s, uint32_t idx, uint32_t seed,
                              bool same_room_only = false);
    void rebuildClusters(CrowdSoA& soa, std::vector<SocialCluster>& clusters,
                         uint32_t frame_kind, uint32_t frame_handle, bool allow_social,
                         const ShipNavData* ship_nav = nullptr);
    void assignShipEvacuationTarget(ShipBatch& batch, uint32_t idx, uint32_t avoid_room_id);
    void buildInstances(const CrowdSoA& soa, bool allow_talking,
                        std::vector<OsmActorInstance>& out) const;
    void computeSpatialHash(const CrowdSoA& soa);
    static void fillDebugState(const CrowdSoA& soa, uint32_t idx, ActorDebugState& out);

    OsmPlayerView m_player = {};
    bool m_hasPlayer = false;
    bool m_shipNightOverride = false;
    bool m_shadowsEnabled = true;

    std::unordered_map<OsmShip, ShipBatch> m_ships;
    WorldBatch m_world;

    // Reusable zero-allocation spatial hash buffers.
    std::vector<int32_t> m_hashHead;
    std::vector<int32_t> m_hashNext;
};

} // namespace npc

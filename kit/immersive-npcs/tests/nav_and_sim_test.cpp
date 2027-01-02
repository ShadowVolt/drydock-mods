// SPDX-License-Identifier: MIT
// Headless tests for npc::ShipNav, npc::CityNav, and npc::CrowdSim (OSM API 1.3).

#include "identity.h"
#include "nav_city.h"
#include "nav_ship.h"
#include "osm.h"
#include "sim_crowd.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

extern "C" {
const OsmHost* osm_host = nullptr;
}

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                              \
    do {                                                                                         \
        if (!(cond)) {                                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (0)

#define CHECK_NEAR(a, b, eps)                                                                    \
    do {                                                                                         \
        const float _va = (a);                                                                   \
        const float _vb = (b);                                                                   \
        if (std::fabs(_va - _vb) > (eps)) {                                                      \
            std::fprintf(stderr, "FAIL %s:%d: %f != %f (eps %f)\n", __FILE__, __LINE__,          \
                         double(_va), double(_vb), double(eps));                                 \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (0)

void copyText(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    std::memset(dst, 0, cap);
    if (!src) return;
    const size_t n = std::min(std::strlen(src), cap - 1);
    std::memcpy(dst, src, n);
}

bool segCrossesSeg2D(float ax, float ay, float bx, float by,
                     float cx, float cy, float dx, float dy) {
    auto orient = [](float px, float py, float qx, float qy, float rx, float ry) {
        return (qx - px) * (ry - py) - (qy - py) * (rx - px);
    };
    const float o1 = orient(ax, ay, bx, by, cx, cy);
    const float o2 = orient(ax, ay, bx, by, dx, dy);
    const float o3 = orient(cx, cy, dx, dy, ax, ay);
    const float o4 = orient(cx, cy, dx, dy, bx, by);
    return ((o1 > 0.0f && o2 < 0.0f) || (o1 < 0.0f && o2 > 0.0f)) &&
           ((o3 > 0.0f && o4 < 0.0f) || (o3 < 0.0f && o4 > 0.0f));
}

// ---------------------------------------------------------------- Mock Host

struct MockShipData {
    OsmShipState state = {};
    std::vector<OsmWalkRoom> rooms;
    std::vector<OsmWalkEdge> edges;
    std::vector<OsmWalkSpot> spots;
    std::vector<OsmRosterEntry> roster;
    std::vector<OsmTaggedPart> tagged;
    std::vector<OsmStation> stations;
    // Floor sample fallback for AuScOldPlan tests
    bool use_old_plan_floors = false;
    float old_plan_min[3] = { 0.0f, 0.0f, 0.0f };
    float old_plan_max[3] = { 0.0f, 0.0f, 0.0f };
    float old_plan_floor_z = 0.0f;
    float old_plan_ceil_z = 10.0f;
    // Optional custom floor sampler (leaves default MockHostEnv behavior unchanged when false)
    bool use_custom_floor_height = false;
    float custom_floor_height = 0.0f;
    float custom_floor_up[3] = { 0.0f, 0.0f, 1.0f };
    std::function<bool(const float[3], const float[3], OsmFloorSample&)> custom_floor_fn;
};

struct MockWorldData {
    OsmCityInfo city = {};
    std::vector<OsmBuildingInfo> buildings;
    std::vector<OsmRoadSegment> roads;
    std::vector<OsmFenceSegment> fences;
    std::map<OsmBuilding, std::vector<OsmWalkRoom>> bld_rooms;
    std::map<OsmBuilding, std::vector<OsmWalkEdge>> bld_edges;
    std::map<OsmBuilding, std::vector<OsmWalkSpot>> bld_spots;
    // Surface model callback parameters
    float terrain_z = 0.0f;
    bool has_sea_platform = false;
    uint32_t sea_platform_id = 0;
    float sea_platform_z = 0.1f;
    float sea_floor_z = -80.0f;
    bool has_aerial_platform = false;
    uint32_t aerial_platform_id = 0;
    float aerial_platform_z = 328.084f; // +100 m in feet
    float aerial_half_ext = 120.0f;
    float sea_half_ext = 120.0f;
    uint32_t surface_sample_calls = 0;
};

struct MockHostEnv {
    std::map<OsmShip, MockShipData> ships;
    MockWorldData world;
    OsmHost table = {};

    void reset() {
        ships.clear();
        world = MockWorldData{};
        std::memset(&table, 0, sizeof(table));
        table.size = sizeof(OsmHost);
        table.version = OSM_API_VERSION;
        table.self = this;
        table.ship_state = &shipState;
        table.ship_walk_rooms = &shipWalkRooms;
        table.ship_walk_edges = &shipWalkEdges;
        table.ship_walk_spots = &shipWalkSpots;
        table.ship_floor_sample = &shipFloorSample;
        table.ship_roster = &shipRoster;
        table.parts_tagged = &partsTagged;
        table.stations = &shipStations;
        table.city_info = &cityInfo;
        table.city_buildings = &cityBuildings;
        table.world_roads = &worldRoads;
        table.city_fences = &cityFences;
        table.building_walk_rooms = &buildingWalkRooms;
        table.building_walk_edges = &buildingWalkEdges;
        table.building_walk_spots = &buildingWalkSpots;
        table.world_surface_sample = &worldSurfaceSample;
        osm_host = &table;
    }

    template <typename T>
    static uint32_t copyBatch(const std::vector<T>& src, T* out, uint32_t stride, uint32_t most) {
        if (!out || most == 0 || stride == 0) return static_cast<uint32_t>(src.size());
        const uint32_t n = std::min<uint32_t>(static_cast<uint32_t>(src.size()), most);
        const uint32_t copy_bytes = std::min<uint32_t>(stride, sizeof(T));
        uint8_t* dst = reinterpret_cast<uint8_t*>(out);
        for (uint32_t i = 0; i < n; ++i) {
            std::memset(dst + i * stride, 0, stride);
            std::memcpy(dst + i * stride, &src[i], copy_bytes);
        }
        return static_cast<uint32_t>(src.size());
    }

    static int shipState(void* self, OsmShip ship, OsmShipState* out) {
        auto* env = static_cast<MockHostEnv*>(self);
        auto it = env->ships.find(ship);
        if (it == env->ships.end() || !out) return 0;
        const uint32_t sz = out->size ? out->size : sizeof(OsmShipState);
        std::memset(out, 0, sz);
        const uint32_t n = std::min<uint32_t>(sz, sizeof(OsmShipState));
        std::memcpy(out, &it->second.state, n);
        out->size = sizeof(OsmShipState);
        return 1;
    }

    static uint32_t shipWalkRooms(void* self, OsmShip ship, OsmWalkRoom* out, uint32_t stride, uint32_t most) {
        auto* env = static_cast<MockHostEnv*>(self);
        auto it = env->ships.find(ship);
        if (it == env->ships.end()) return 0;
        return copyBatch(it->second.rooms, out, stride, most);
    }

    static uint32_t shipWalkEdges(void* self, OsmShip ship, OsmWalkEdge* out, uint32_t stride, uint32_t most) {
        auto* env = static_cast<MockHostEnv*>(self);
        auto it = env->ships.find(ship);
        if (it == env->ships.end()) return 0;
        return copyBatch(it->second.edges, out, stride, most);
    }

    static uint32_t shipWalkSpots(void* self, OsmShip ship, OsmWalkSpot* out, uint32_t stride, uint32_t most) {
        auto* env = static_cast<MockHostEnv*>(self);
        auto it = env->ships.find(ship);
        if (it == env->ships.end()) return 0;
        return copyBatch(it->second.spots, out, stride, most);
    }

    static uint32_t shipFloorSample(void* self, OsmShip ship, const float at[3], const float up[3], OsmFloorSample* out) {
        (void)up;
        auto* env = static_cast<MockHostEnv*>(self);
        auto it = env->ships.find(ship);
        if (it == env->ships.end() || !at || !out) return 0;
        const MockShipData& sd = it->second;
        if (sd.custom_floor_fn) {
            return sd.custom_floor_fn(at, up, *out) ? 1u : 0u;
        }
        if (sd.use_custom_floor_height) {
            out->size = sizeof(OsmFloorSample);
            out->has_floor = 1;
            out->floor_z = sd.custom_floor_height;
            out->ceiling_z = sd.custom_floor_height + 10.0f;
            out->normal[0] = sd.custom_floor_up[0];
            out->normal[1] = sd.custom_floor_up[1];
            out->normal[2] = sd.custom_floor_up[2];
            out->room_id = sd.rooms.empty() ? 1u : sd.rooms[0].room_id;
            out->in_gravity_well = 1;
            return 1;
        }
        if (!sd.use_old_plan_floors) return 0;
        if (at[0] < sd.old_plan_min[0] || at[0] > sd.old_plan_max[0] ||
            at[1] < sd.old_plan_min[1] || at[1] > sd.old_plan_max[1]) {
            out->has_floor = 0;
            return 0;
        }
        out->size = sizeof(OsmFloorSample);
        out->has_floor = 1;
        out->floor_z = sd.old_plan_floor_z;
        out->ceiling_z = sd.old_plan_ceil_z;
        out->normal[0] = 0.0f;
        out->normal[1] = 0.0f;
        out->normal[2] = 1.0f;
        out->room_id = 0xF000u + (at[1] >= 12.0f ? 1u : 0u);
        copyText(out->room_name, sizeof(out->room_name), at[1] >= 12.0f ? "OldPlan Aft" : "OldPlan Fwd");
        out->in_gravity_well = 1;
        return 1;
    }

    static uint32_t shipRoster(void* self, OsmShip ship, OsmRosterEntry* out, uint32_t stride, uint32_t most) {
        auto* env = static_cast<MockHostEnv*>(self);
        auto it = env->ships.find(ship);
        if (it == env->ships.end()) return 0;
        return copyBatch(it->second.roster, out, stride, most);
    }

    static uint32_t shipStations(void* self, OsmShip ship, OsmStation* out, uint32_t stride, uint32_t most) {
        auto* env = static_cast<MockHostEnv*>(self);
        auto it = env->ships.find(ship);
        if (it == env->ships.end()) return 0;
        return copyBatch(it->second.stations, out, stride, most);
    }

    static uint32_t partsTagged(void* self, OsmShip ship, const char* prefix, OsmTaggedPart* out, uint32_t stride, uint32_t most) {
        auto* env = static_cast<MockHostEnv*>(self);
        auto it = env->ships.find(ship);
        if (it == env->ships.end()) return 0;
        std::vector<OsmTaggedPart> matched;
        const size_t plen = prefix ? std::strlen(prefix) : 0;
        for (const auto& tp : it->second.tagged) {
            if (plen == 0 || std::strstr(tp.group, prefix) != nullptr) {
                matched.push_back(tp);
            }
        }
        return copyBatch(matched, out, stride, most);
    }

    static uint32_t cityInfo(void* self, OsmCityInfo* out) {
        auto* env = static_cast<MockHostEnv*>(self);
        if (!out) return 0;
        const uint32_t sz = out->size ? out->size : sizeof(OsmCityInfo);
        std::memset(out, 0, sz);
        std::memcpy(out, &env->world.city, std::min<uint32_t>(sz, sizeof(OsmCityInfo)));
        out->size = sizeof(OsmCityInfo);
        return 1;
    }

    static uint32_t cityBuildings(void* self, OsmBuildingInfo* out, uint32_t stride, uint32_t most) {
        auto* env = static_cast<MockHostEnv*>(self);
        return copyBatch(env->world.buildings, out, stride, most);
    }

    static uint32_t worldRoads(void* self, OsmRoadSegment* out, uint32_t stride, uint32_t most) {
        auto* env = static_cast<MockHostEnv*>(self);
        return copyBatch(env->world.roads, out, stride, most);
    }

    static uint32_t cityFences(void* self, OsmFenceSegment* out, uint32_t stride, uint32_t most) {
        auto* env = static_cast<MockHostEnv*>(self);
        return copyBatch(env->world.fences, out, stride, most);
    }

    static uint32_t buildingWalkRooms(void* self, OsmBuilding b, OsmWalkRoom* out, uint32_t stride, uint32_t most) {
        auto* env = static_cast<MockHostEnv*>(self);
        auto it = env->world.bld_rooms.find(b);
        if (it == env->world.bld_rooms.end()) return 0;
        return copyBatch(it->second, out, stride, most);
    }

    static uint32_t buildingWalkEdges(void* self, OsmBuilding b, OsmWalkEdge* out, uint32_t stride, uint32_t most) {
        auto* env = static_cast<MockHostEnv*>(self);
        auto it = env->world.bld_edges.find(b);
        if (it == env->world.bld_edges.end()) return 0;
        return copyBatch(it->second, out, stride, most);
    }

    static uint32_t buildingWalkSpots(void* self, OsmBuilding b, OsmWalkSpot* out, uint32_t stride, uint32_t most) {
        auto* env = static_cast<MockHostEnv*>(self);
        auto it = env->world.bld_spots.find(b);
        if (it == env->world.bld_spots.end()) return 0;
        return copyBatch(it->second, out, stride, most);
    }

    static uint32_t worldSurfaceSample(void* self, const float at[3], float ref_alt_msl, uint32_t platform_hint, OsmSurfaceSample* out) {
        auto* env = static_cast<MockHostEnv*>(self);
        if (!at || !out) return 0;
        ++env->world.surface_sample_calls;
        out->size = sizeof(OsmSurfaceSample);
        out->has_surface = 1;
        out->surface_xyz[0] = at[0];
        out->surface_xyz[1] = at[1];
        out->normal[0] = 0.0f; out->normal[1] = 0.0f; out->normal[2] = 1.0f;
        out->north[0] = 0.0f;  out->north[1] = 1.0f;  out->north[2] = 0.0f;
        out->east[0] = 1.0f;   out->east[1] = 0.0f;   out->east[2] = 0.0f;
        out->up[0] = 0.0f;     out->up[1] = 0.0f;     out->up[2] = 1.0f;
        out->platform_id = 0;
        out->sea_depth_ft = 0.0f;

        if (env->world.has_aerial_platform && platform_hint == env->world.aerial_platform_id &&
            std::fabs(at[0]) <= env->world.aerial_half_ext && std::fabs(at[1]) <= env->world.aerial_half_ext) {
            out->surface_kind = OSM_SURFACE_PLATFORM;
            out->platform_id = env->world.aerial_platform_id;
            out->alt_msl = env->world.aerial_platform_z;
            out->surface_xyz[2] = env->world.aerial_platform_z;
            return 1;
        }
        if (env->world.has_sea_platform && platform_hint == env->world.sea_platform_id &&
            std::fabs(at[0]) <= env->world.sea_half_ext && std::fabs(at[1]) <= env->world.sea_half_ext) {
            out->surface_kind = OSM_SURFACE_PLATFORM;
            out->platform_id = env->world.sea_platform_id;
            out->alt_msl = env->world.sea_platform_z;
            out->surface_xyz[2] = env->world.sea_platform_z;
            return 1;
        }
        if (env->world.has_sea_platform && ref_alt_msl < -10.0f) {
            out->surface_kind = OSM_SURFACE_SEA_FLOOR;
            out->alt_msl = env->world.sea_floor_z;
            out->sea_depth_ft = -env->world.sea_floor_z;
            out->surface_xyz[2] = env->world.sea_floor_z;
            return 1;
        }
        if (env->world.has_sea_platform && platform_hint == 0 && ref_alt_msl >= -10.0f) {
            // Open ocean around sea platform
            out->surface_kind = OSM_SURFACE_SEA_FLOOR;
            out->alt_msl = env->world.sea_floor_z;
            out->sea_depth_ft = -env->world.sea_floor_z;
            out->surface_xyz[2] = env->world.sea_floor_z;
            return 1;
        }
        out->surface_kind = OSM_SURFACE_TERRAIN;
        out->alt_msl = env->world.terrain_z;
        out->surface_xyz[2] = env->world.terrain_z;
        return 1;
    }
};

OsmWalkRoom makeRoom(uint32_t id, const char* name,
                     float x0, float y0, float z0,
                     float x1, float y1, float z1,
                     uint32_t grav_type = 1,
                     float ux = 0.0f, float uy = 0.0f, float uz = 1.0f,
                     float air = 1.0f) {
    OsmWalkRoom r = {};
    r.room_id = id;
    copyText(r.name, sizeof(r.name), name);
    r.gravity_type = grav_type;
    r.gravity_up[0] = ux; r.gravity_up[1] = uy; r.gravity_up[2] = uz;
    r.air = air;
    r.light_state = 1;
    r.bbox_min[0] = x0; r.bbox_min[1] = y0; r.bbox_min[2] = z0;
    r.bbox_max[0] = x1; r.bbox_max[1] = y1; r.bbox_max[2] = z1;
    return r;
}

OsmWalkEdge makeEdge(uint32_t id, uint32_t kind, uint32_t from_r, uint32_t to_r,
                     float p0x, float p0y, float p0z,
                     float p1x, float p1y, float p1z,
                     bool open = true, bool locked = false,
                     uint32_t lift_id = 0, uint32_t stop_idx = 0,
                     float ux = 0.0f, float uy = 0.0f, float uz = 1.0f) {
    OsmWalkEdge e = {};
    e.edge_id = id;
    e.edge_kind = kind;
    e.from_room = from_r;
    e.to_room = to_r;
    e.p0[0] = p0x; e.p0[1] = p0y; e.p0[2] = p0z;
    e.p1[0] = p1x; e.p1[1] = p1y; e.p1[2] = p1z;
    e.open = open ? 1u : 0u;
    e.locked = locked ? 1u : 0u;
    e.lift_id = lift_id;
    e.stop_index = stop_idx;
    e.gravity_up[0] = ux; e.gravity_up[1] = uy; e.gravity_up[2] = uz;
    return e;
}

OsmWalkSpot makeSpot(uint32_t id, uint32_t kind, uint32_t room_id,
                     float x, float y, float z,
                     float fx = 0.0f, float fy = 1.0f, float fz = 0.0f,
                     uint32_t berth_type = 0) {
    OsmWalkSpot s = {};
    s.spot_id = id;
    s.spot_kind = kind;
    s.room_id = room_id;
    s.pos[0] = x; s.pos[1] = y; s.pos[2] = z;
    s.facing[0] = fx; s.facing[1] = fy; s.facing[2] = fz;
    s.gravity_up[2] = 1.0f;
    s.berth_type = berth_type;
    return s;
}

OsmBuildingInfo makeBuilding(OsmBuilding h, float tx, float ty, float tz,
                             float hx, float hy, float hz,
                             float sx, float sy,
                             uint32_t platform_id = 0, uint32_t enclosure_id = 0,
                             uint32_t is_military = 0, uint32_t is_undersea = 0,
                             uint32_t design_loaded = 1) {
    OsmBuildingInfo b = {};
    b.handle = h;
    b.platform_id = platform_id;
    b.enclosure_id = enclosure_id;
    b.is_military = is_military;
    b.is_undersea = is_undersea;
    b.design_loaded = design_loaded;
    b.transform[0] = 1.0f; b.transform[5] = 1.0f; b.transform[10] = 1.0f;
    b.transform[3] = tx; b.transform[7] = ty; b.transform[11] = tz;
    b.hull_min[0] = -hx; b.hull_min[1] = -hy; b.hull_min[2] = 0.0f;
    b.hull_max[0] =  hx; b.hull_max[1] =  hy; b.hull_max[2] = hz;
    b.site_min[0] = -sx; b.site_min[1] = -sy; b.site_min[2] = 0.0f;
    b.site_max[0] =  sx; b.site_max[1] =  sy; b.site_max[2] = hz;
    if (design_loaded) {
        b.entrance_count = 1;
        b.entrances[0][0] = tx;
        b.entrances[0][1] = ty - hy - 2.0f;
        b.entrances[0][2] = tz;
    }
    return b;
}

// ---------------------------------------------------------------- Tests

void testQuietSpacesAndShipStructure() {
    MockHostEnv env;
    env.reset();

    // 1. Derelict / powerless SC_Hull (ship_structure == 0, float structure HP == 1.0f!).
    auto& hull = env.ships[1];
    hull.state.has = OSM_HAS_ON | OSM_HAS_STRUCTURE | OSM_HAS_CREW_META;
    hull.state.on = 0; // powerless
    hull.state.structure = 1.0f; // HP at offset 20 — must NOT be mistaken for ship_structure!
    hull.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Hull); // 0 at offset 520
    hull.state.crew_capacity = 0;
    hull.rooms.push_back(makeRoom(1, "Cargo Hold", -20, -20, 0, 20, 20, 10));

    npc::ShipNav nav;
    const auto* hull_nav = nav.getOrBuild(1, 101);
    CHECK(hull_nav != nullptr);
    CHECK(hull_nav->rooms.size() == 1);
    CHECK(hull_nav->rooms[0].room_class == npc::RoomClass::Cargo);
    CHECK(npc::ShipNav::computeTargetNpcCount(*hull_nav, hull.state, 0, npc::Density::Crowded, 0) == 0u);

    // 2. 2-berth shuttle (SC_Starship, ship_structure == 1).
    auto& shuttle = env.ships[2];
    shuttle.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    shuttle.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    shuttle.state.structure = 1.0f;
    shuttle.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Starship);
    shuttle.state.crew_capacity = 2;
    shuttle.rooms.push_back(makeRoom(1, "Cockpit", -6, 0, 0, 6, 12, 8));
    shuttle.rooms.push_back(makeRoom(2, "Crew Quarters", -6, -12, 0, 6, 0, 8));
    shuttle.spots.push_back(makeSpot(1, npc::kSpotBerth, 2, -2, -6, 0, 0, 1, 0, 1));
    shuttle.spots.push_back(makeSpot(2, npc::kSpotBerth, 2,  2, -6, 0, 0, 1, 0, 1));

    const auto* shuttle_nav = nav.getOrBuild(2, 102);
    CHECK(shuttle_nav != nullptr);
    CHECK(shuttle_nav->rooms[0].room_class == npc::RoomClass::Bridge);
    CHECK(shuttle_nav->rooms[1].room_class == npc::RoomClass::Quarters);
    for (int d = 0; d < 4; ++d) {
        const uint32_t count = npc::ShipNav::computeTargetNpcCount(
            *shuttle_nav, shuttle.state, 2, static_cast<npc::Density>(d), 0);
        CHECK(count >= 1u && count <= 3u);
    }

    // 3. Capital ship scales with density.
    auto& cap = env.ships[3];
    cap.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    cap.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    cap.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    cap.state.crew_capacity = 24;
    cap.rooms.push_back(makeRoom(1, "Bridge", -15, 40, 12, 15, 60, 22));
    cap.rooms.push_back(makeRoom(2, "Engineering", -20, -40, 0, 20, -10, 12));
    cap.rooms.push_back(makeRoom(3, "Mess Hall", -20, 0, 0, 20, 25, 10));
    cap.rooms.push_back(makeRoom(4, "Crew Quarters", -20, 25, 0, 20, 45, 10));
    cap.rooms.push_back(makeRoom(5, "Medical Bay", 0, -10, 12, 20, 10, 22));
    for (uint32_t i = 0; i < 16; ++i) {
        cap.spots.push_back(makeSpot(10 + i, npc::kSpotBerth, 4, float(i % 4) * 4.0f - 6.0f, 30.0f + float(i / 4) * 3.0f, 0.0f));
    }
    const auto* cap_nav = nav.getOrBuild(3, 103);
    CHECK(cap_nav != nullptr);
    const uint32_t c_low = npc::ShipNav::computeTargetNpcCount(*cap_nav, cap.state, 8, npc::Density::Low, 0);
    const uint32_t c_med = npc::ShipNav::computeTargetNpcCount(*cap_nav, cap.state, 8, npc::Density::Medium, 0);
    const uint32_t c_hi  = npc::ShipNav::computeTargetNpcCount(*cap_nav, cap.state, 8, npc::Density::High, 0);
    const uint32_t c_crw = npc::ShipNav::computeTargetNpcCount(*cap_nav, cap.state, 8, npc::Density::Crowded, 0);
    CHECK(c_low < c_med && c_med < c_hi && c_hi < c_crw);

    // 4. -zone rule=private blocks ambient spawns and loitering.
    auto& priv = env.ships[4];
    priv.state = shuttle.state;
    priv.rooms.push_back(makeRoom(1, "Captain Cabin", -10, -10, 0, 10, 10, 9));
    priv.spots.push_back(makeSpot(1, npc::kSpotBerth, 1, 0, 0, 0));
    OsmTaggedPart ztag = {};
    ztag.part = 99;
    ztag.min[0] = -1; ztag.min[1] = -1; ztag.min[2] = 0;
    ztag.max[0] =  1; ztag.max[1] =  1; ztag.max[2] = 1;
    copyText(ztag.group, sizeof(ztag.group), "#osm1-x-immersive-npcs-zone-kprivate-r16");
    priv.tagged.push_back(ztag);
    const auto* priv_nav = nav.getOrBuild(4, 104);
    CHECK(priv_nav != nullptr);
    CHECK(priv_nav->rooms[0].is_private);
    CHECK(npc::ShipNav::computeTargetNpcCount(*priv_nav, priv.state, 0, npc::Density::Crowded, 0) == 0u);
    CHECK(!npc::ShipNav::roomAllowsAmbient(*priv_nav, 1));

    // Also confirm ship_structure offset matches ABI contract!
    CHECK(offsetof(OsmShipState, structure) == 20u);
    CHECK(offsetof(OsmShipState, ship_structure) == 520u);
    CHECK(sizeof(OsmShipState) == 600u);
}

void testTwoDeckAStarDoorLiftAndStaleMarker() {
    MockHostEnv env;
    env.reset();

    auto& sd = env.ships[10];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 8;

    // Deck 1: Room 1 (Quarters) --Door--> Room 2 (Corridor) --Lift(id=7)--> Room 3 (Bridge on Deck 2, tilted up)
    sd.rooms.push_back(makeRoom(1, "Quarters", -10, -20, 0, 10, 0, 9));
    sd.rooms.push_back(makeRoom(2, "Corridor", -10, 0, 0, 10, 20, 9));
    sd.rooms.push_back(makeRoom(3, "Bridge", -10, 0, 12, 10, 20, 21, 1, 0.0f, 0.0f, 1.0f));
    sd.rooms.push_back(makeRoom(4, "Locked Armory", 10, 0, 0, 25, 20, 9));

    sd.edges.push_back(makeEdge(1, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 1, 2, 0, 0, 0, 0, 2, 0));
    sd.edges.push_back(makeEdge(2, static_cast<uint32_t>(npc::WalkEdgeKind::Lift), 2, 3, 5, 10, 0, 5, 10, 12, true, false, 7, 1, 0.0f, 0.0f, 1.0f));
    sd.edges.push_back(makeEdge(3, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 2, 4, 10, 10, 0, 12, 10, 0, false, true));

    // Valid -seat marker in Room 1, valid -work marker in Room 3, STALE marker far outside ship.
    OsmTaggedPart seat = {};
    seat.part = 20;
    seat.min[0] = -2; seat.min[1] = -8; seat.min[2] = 0;
    seat.max[0] = -1; seat.max[1] = -7; seat.max[2] = 1;
    copyText(seat.group, sizeof(seat.group), "#osm1-x-immersive-npcs-seat-f90-peat-r8");
    sd.tagged.push_back(seat);

    OsmTaggedPart stale = {};
    stale.part = 21;
    stale.min[0] = 500; stale.min[1] = 500; stale.min[2] = 500;
    stale.max[0] = 501; stale.max[1] = 501; stale.max[2] = 501;
    copyText(stale.group, sizeof(stale.group), "#osm1-x-immersive-npcs-work-f0-aconsole-sstand");
    sd.tagged.push_back(stale);

    npc::ShipNav nav;
    const auto* d = nav.getOrBuild(10, 200);
    CHECK(d != nullptr);
    CHECK(d->skipped_stale_markers == 1u);
    bool found_seat = false;
    for (const auto& sp : d->spots) {
        if (sp.from_marker && sp.part_id == 20) {
            found_seat = true;
            CHECK(sp.room_id == 1u);
            CHECK(sp.activity == "eat");
            CHECK(sp.priority == 8u);
        }
    }
    CHECK(found_seat);

    const float start[3] = { 0.0f, -10.0f, 0.0f };
    const float goal[3]  = { 0.0f,  10.0f, 12.0f };
    std::vector<npc::ShipWaypoint> path;
    CHECK(npc::ShipNav::findPath(*d, 1, start, 3, goal, path, true));
    CHECK(path.size() >= 4u);
    bool saw_door = false, saw_lift = false;
    for (const auto& wp : path) {
        if (wp.edge_kind == static_cast<uint32_t>(npc::WalkEdgeKind::Door)) saw_door = true;
        if (wp.edge_kind == static_cast<uint32_t>(npc::WalkEdgeKind::Lift)) saw_lift = true;
    }
    CHECK(saw_door);
    CHECK(saw_lift);
    // Confirm no clipped jump from z=0 directly to z=12 across a non-lift segment.
    for (size_t i = 1; i < path.size(); ++i) {
        if (std::fabs(path[i].pos[2] - path[i - 1].pos[2]) > 3.0f) {
            CHECK(path[i].edge_kind == static_cast<uint32_t>(npc::WalkEdgeKind::Lift));
        }
    }

    // Locked armory has no path.
    const float armory[3] = { 18.0f, 10.0f, 0.0f };
    std::vector<npc::ShipWaypoint> blocked_path;
    CHECK(!npc::ShipNav::findPath(*d, 1, start, 4, armory, blocked_path, true));

    // Cache reuse check.
    CHECK(nav.getOrBuild(10, 200) == d);
}

void testPlayerYieldingAndUnstuckRecovery() {
    MockHostEnv env;
    env.reset();

    auto& sd = env.ships[15];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 4;
    // Narrow 4 ft corridor along Y (x in [-2, +2])
    sd.rooms.push_back(makeRoom(1, "Corridor", -2, -30, 0, 2, 30, 8));
    sd.spots.push_back(makeSpot(1, npc::kSpotWaypoint, 1, 0, 25, 0));

    npc::ShipNav nav;
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    const auto* sd_nav = nav.getOrBuild(15, 300);
    CHECK(sd_nav != nullptr);

    sim.syncShip(15, *sd_nav, sd.state, {}, ids, npc::Density::Low, 0);
    CHECK(sim.shipActorCount(15) >= 1u);

    // Put NPC at (0, -6, 0) walking toward (0, +20, 0), player standing dead-center at (0, 0, 0).
    sim.debugPlaceShipActor(15, 0, 0.0f, -6.0f, 0.0f, 0.0f, 20.0f, 0.0f);
    OsmPlayerView pv = {};
    pv.size = sizeof(pv);
    pv.parent_kind = OSM_FRAME_SHIP;
    pv.parent_handle = 15;
    pv.pos[0] = 0.0f; pv.pos[1] = 0.0f; pv.pos[2] = 0.0f;
    pv.eye[0] = 0.0f; pv.eye[1] = 0.0f; pv.eye[2] = 5.5f;
    pv.look[0] = 0.0f; pv.look[1] = -1.0f; pv.look[2] = 0.0f;
    sim.setPlayerView(pv);

    bool yielded = false;
    bool overlapped = false;
    for (int t = 0; t < 160; ++t) {
        sim.tick(0.05f);
        npc::ActorDebugState st = {};
        if (sim.debugGetShipActor(15, 0, st)) {
            if (st.evading_player || st.ghost_pass || std::fabs(st.px) > 0.35f) yielded = true;
            const float dx = st.px - pv.pos[0];
            const float dy = st.py - pv.pos[1];
            const float d = std::sqrt(dx * dx + dy * dy);
            if (d < 0.8f && !st.ghost_pass) overlapped = true;
        }
    }
    npc::ActorDebugState after = {};
    CHECK(sim.debugGetShipActor(15, 0, after));
    CHECK(yielded);
    CHECK(!overlapped);
    CHECK(after.py > 5.0f); // Passed the player cleanly without stalling!

    // Unstuck recovery (> 3.0 s blocked path).
    sim.debugForceBlocked(15, 0, true);
    // Player looking away / far away so recovery triggers cleanly out of sight.
    pv.pos[0] = 0.0f; pv.pos[1] = -25.0f; pv.pos[2] = 0.0f;
    pv.look[0] = 0.0f; pv.look[1] = -1.0f; pv.look[2] = 0.0f;
    sim.setPlayerView(pv);
    for (int t = 0; t < 80; ++t) { // 4.0 s
        sim.tick(0.05f);
    }
    npc::ActorDebugState unstuck = {};
    CHECK(sim.debugGetShipActor(15, 0, unstuck));
    CHECK(unstuck.unstuck_count >= 1u);
}

void testReactivityAndAll14Clips() {
    MockHostEnv env;
    env.reset();

    auto& sd = env.ships[20];
    sd.state.has = OSM_HAS_ON | OSM_HAS_ALERT | OSM_HAS_FTL | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.alert = OSM_GREEN;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 14;
    sd.rooms.push_back(makeRoom(1, "Lounge", -20, 0, 0, 20, 20, 10));
    sd.rooms.push_back(makeRoom(2, "Airlock", -10, -20, 0, 10, 0, 10));
    sd.rooms.push_back(makeRoom(3, "Engineering", -20, -40, 0, 20, -20, 10));
    sd.rooms.push_back(makeRoom(4, "Quarters", -20, 20, 0, 20, 40, 10));
    sd.edges.push_back(makeEdge(1, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 1, 2, 0, 0, 0, 0, -2, 0));
    sd.edges.push_back(makeEdge(2, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 2, 3, 0, -20, 0, 0, -22, 0));
    sd.edges.push_back(makeEdge(3, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 1, 4, 0, 20, 0, 0, 22, 0));
    for (uint32_t i = 0; i < 6; ++i) {
        sd.spots.push_back(makeSpot(1 + i, npc::kSpotSeat, 1, -10.0f + float(i) * 4.0f, 10.0f, 0.0f));
    }
    sd.spots.push_back(makeSpot(10, npc::kSpotBerth, 4, 0, 30, 0));

    npc::ShipNav nav;
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    const auto* sd_nav = nav.getOrBuild(20, 400);
    CHECK(sd_nav != nullptr);
    sim.syncShip(20, *sd_nav, sd.state, {}, ids, npc::Density::High, 0);
    const uint32_t n = sim.shipActorCount(20);
    CHECK(n >= 6u);

    // Confirm at least one service droid exists on mid/large ship.
    int droid_idx = -1;
    int human_idx = -1;
    for (uint32_t i = 0; i < n; ++i) {
        npc::ActorDebugState st = {};
        sim.debugGetShipActor(20, i, st);
        if (st.is_droid && droid_idx < 0) droid_idx = static_cast<int>(i);
        if (!st.is_droid && human_idx < 0) human_idx = static_cast<int>(i);
    }
    CHECK(droid_idx >= 0);
    CHECK(human_idx >= 0);

    // 1. Red Alert -> brace!
    sd.state.alert = OSM_RED;
    sim.syncShip(20, *sd_nav, sd.state, {}, ids, npc::Density::High, 0);
    sim.tick(0.1f);
    uint32_t brace_count = 0;
    for (uint32_t i = 0; i < n; ++i) {
        npc::ActorDebugState st = {};
        sim.debugGetShipActor(20, i, st);
        if (st.clip_a == OSM_CLIP_BRACE) ++brace_count;
    }
    CHECK(brace_count >= 1u);

    // 2. Green + Decompression in Lounge (room 1) -> vacsuit swap on humans (NOT droids) + evacuate.
    sd.state.alert = OSM_GREEN;
    nav.updateRoomAir(400, 1, 0.05f);
    sim.debugPlaceShipActor(20, static_cast<uint32_t>(human_idx), 0, 10, 0, 0, 10, 0);
    sim.debugPlaceShipActor(20, static_cast<uint32_t>(droid_idx), 4, 10, 0, 4, 10, 0);
    sim.syncShip(20, *sd_nav, sd.state, {}, ids, npc::Density::High, 0);
    sim.tick(0.1f);
    npc::ActorDebugState hum = {}, drd = {};
    sim.debugGetShipActor(20, static_cast<uint32_t>(human_idx), hum);
    sim.debugGetShipActor(20, static_cast<uint32_t>(droid_idx), drd);
    CHECK(hum.outfit == OSM_OUTFIT_VACSUIT);
    CHECK(hum.target_room_id != 1u); // evacuating out of depressurized room!
    CHECK(drd.outfit != OSM_OUTFIT_VACSUIT);

    // Restore air -> outfit reverts to base_outfit.
    nav.updateRoomAir(400, 1, 1.0f);
    sim.syncShip(20, *sd_nav, sd.state, {}, ids, npc::Density::High, 0);
    sim.tick(0.1f);
    sim.debugGetShipActor(20, static_cast<uint32_t>(human_idx), hum);
    CHECK(hum.outfit != OSM_OUTFIT_VACSUIT);

    // 3. Cloak hush -> drops speed multiplier and suppresses OSM_ACTOR_TALKING.
    sd.state.on |= OSM_CLOAK;
    sim.syncShip(20, *sd_nav, sd.state, {}, ids, npc::Density::High, 0);
    CHECK(sim.shipSpeedScale(20) < 0.7f);
    sim.tick(0.1f);
    std::vector<OsmActorInstance> insts;
    sim.buildShipInstances(20, insts);
    bool any_talking = false;
    for (const auto& inst : insts) {
        if (inst.flags & OSM_ACTOR_TALKING) any_talking = true;
    }
    CHECK(!any_talking);

    // 4. FTL charging -> brace!
    sd.state.on &= ~OSM_CLOAK;
    sd.state.ftl_state = OSM_FTL_CHARGING;
    sim.syncShip(20, *sd_nav, sd.state, {}, ids, npc::Density::High, 0);
    sim.tick(0.1f);
    uint32_t ftl_braced = 0;
    for (uint32_t i = 0; i < n; ++i) {
        npc::ActorDebugState st = {};
        sim.debugGetShipActor(20, i, st);
        if (st.clip_a == OSM_CLIP_BRACE) ++ftl_braced;
    }
    CHECK(ftl_braced >= 1u);

    // 5. ShipOrder::ClearRoom evacuates ordered NPC out of Room 1.
    sd.state.ftl_state = OSM_FTL_OFF;
    sim.debugPlaceShipActor(20, static_cast<uint32_t>(human_idx), 0, 10, 0, 0, 10, 0);
    sim.syncShip(20, *sd_nav, sd.state, {}, ids, npc::Density::High, 0);
    sim.applyShipOrder(20, hum.slot_idx, npc::ShipOrder::ClearRoom, 1);
    sim.tick(0.1f);
    sim.debugGetShipActor(20, static_cast<uint32_t>(human_idx), hum);
    CHECK(hum.target_room_id != 1u);

    // 6. Fire event triggers cower/evacuation!
    OsmEvent fire_ev = {};
    fire_ev.size = sizeof(fire_ev);
    fire_ev.kind = OSM_EVENT_FIRE;
    fire_ev.at[0] = 0; fire_ev.at[1] = 10; fire_ev.at[2] = 0;
    fire_ev.flags = OSM_HIT_HAS_AT;
    sim.onShipEvent(20, fire_ev);
    sim.tick(0.1f);
    bool saw_fire_reaction = false;
    for (uint32_t i = 0; i < n; ++i) {
        npc::ActorDebugState st = {};
        sim.debugGetShipActor(20, i, st);
        if (st.clip_a == OSM_CLIP_COWER || st.clip_a == OSM_CLIP_RUN) saw_fire_reaction = true;
    }
    CHECK(saw_fire_reaction);

    // 7. Storm / acid rain routes outdoor city NPCs into nearest enclosed building.
    env.world.city.size = sizeof(OsmCityInfo);
    env.world.city.settlement_kind = OSM_SETTLEMENT_CITY;
    env.world.city.capitol_id = 1;
    env.world.city.residents = 80;
    env.world.city.has_air = 1;
    env.world.city.sun_level = 1.0f;
    env.world.city.wx_condition = 0;
    env.world.city.hazard_kind = 0;
    env.world.buildings.push_back(makeBuilding(100, 0, 0, 0, 12, 12, 16, 20, 20));
    npc::CityNav cnav;
    cnav.refreshWorld(0, 0, 0);
    sim.syncWorld(cnav, env.world.city, ids, npc::Density::Low);
    CHECK(sim.worldActorCount() >= 2u);
    env.world.city.wx_condition = 3; // storm
    env.world.city.hazard_kind = 2;  // acid rain
    cnav.refreshWorld(0, 0, 0);
    sim.syncWorld(cnav, env.world.city, ids, npc::Density::Low);
    for (int t = 0; t < 200; ++t) sim.tick(0.05f);
    bool any_sheltered = false;
    for (uint32_t i = 0; i < sim.worldActorCount(); ++i) {
        npc::ActorDebugState st = {};
        sim.debugGetWorldActor(i, st);
        if (st.sheltered || st.clip_a == OSM_CLIP_RUN || st.clip_a == OSM_CLIP_COWER) any_sheltered = true;
    }
    CHECK(any_sheltered);

    // 8. Verify all 14 canonical .osma clip IDs (0..13) are mapped by state machine.
    for (uint32_t c = OSM_CLIP_IDLE; c <= OSM_CLIP_COWER; ++c) {
        CHECK(npc::CrowdSim::clipForState(npc::CrowdSim::representativeStateForClip(c)) == c);
    }
}

void testOldPlanSyntheticRooms() {
    MockHostEnv env;
    env.reset();

    auto& sd = env.ships[30];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 6;
    // Zero Part_RoomVoid / Part_PathWalk -> must fall back to osm_ship_floor_sample with 0xF000 + i!
    sd.use_old_plan_floors = true;
    sd.old_plan_min[0] = -16.0f; sd.old_plan_min[1] = -8.0f;
    sd.old_plan_max[0] =  16.0f; sd.old_plan_max[1] = 28.0f;
    sd.old_plan_floor_z = 2.0f;
    sd.old_plan_ceil_z = 12.0f;

    npc::ShipNav nav;
    const auto* d = nav.getOrBuild(30, 500);
    CHECK(d != nullptr);
    CHECK(d->is_old_plan);
    CHECK(d->rooms.size() >= 2u);
    CHECK(d->rooms[0].room_id >= npc::kOldPlanRoomIdBase);
    CHECK(d->rooms[0].is_synthetic_old_plan);
    CHECK(!d->edges.empty());
    CHECK(npc::ShipNav::computeTargetNpcCount(*d, sd.state, 2, npc::Density::Medium, 0) >= 2u);
}

void testStationDockedConcurrencyAndMultiGravity() {
    MockHostEnv env;
    env.reset();

    // Parent SC_Station
    auto& stn = env.ships[40];
    stn.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    stn.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    stn.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Station); // 4
    stn.state.ship_flags = OSM_SHIP_IS_STATION | OSM_SHIP_HAS_BAR | OSM_SHIP_HAS_GRAV_LS;
    stn.state.park_spacecraft = 4;
    stn.state.cargo_used = 120.0f;
    stn.state.cargo_cap = 200.0f;
    stn.state.repair_secs = 45.0f;

    stn.rooms.push_back(makeRoom(1, "Concourse", -30, -30, 0, 30, 30, 14));
    stn.rooms.push_back(makeRoom(2, "Station Bar", 30, -15, 0, 55, 15, 12));
    stn.rooms.push_back(makeRoom(3, "Hangar Bay", -30, 30, 0, 30, 70, 24));
    // Inverted ceiling gravity deck & radial ring deck & zero-G shaft!
    stn.rooms.push_back(makeRoom(4, "Inverted Lab", -15, -60, 0, 15, -30, 12, 1, 0.0f, 0.0f, -1.0f));
    stn.rooms.push_back(makeRoom(5, "Radial Ring", 30, 15, 0, 60, 45, 12, 1, 1.0f, 0.0f, 0.0f));
    stn.rooms.push_back(makeRoom(6, "Zero-G Tube", -5, -10, 14, 5, 10, 30, static_cast<uint32_t>(npc::GravityType::Zero), 0.0f, 0.0f, 1.0f));

    stn.edges.push_back(makeEdge(1, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 1, 2, 30, 0, 0, 32, 0, 0));
    stn.edges.push_back(makeEdge(2, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 1, 3, 0, 30, 0, 0, 32, 0));
    stn.edges.push_back(makeEdge(3, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 1, 4, 0, -30, 0, 0, -32, 12, true, false, 0, 0, 0.0f, 0.0f, -1.0f));
    stn.edges.push_back(makeEdge(4, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 1, 5, 30, 20, 0, 32, 20, 0, true, false, 0, 0, 1.0f, 0.0f, 0.0f));
    stn.edges.push_back(makeEdge(5, static_cast<uint32_t>(npc::WalkEdgeKind::Ladder), 1, 6, 0, 0, 14, 0, 0, 16));

    stn.spots.push_back(makeSpot(1, npc::kPartCitizenPost, 2, 42, 0, 0));
    stn.spots.push_back(makeSpot(2, npc::kPartTroopPost, 1, 15, 15, 0));
    stn.spots.push_back(makeSpot(3, npc::kPartSpacecraftParkingSpot, 3, 0, 50, 0));
    stn.spots.push_back(makeSpot(4, npc::kSpotWaypoint, 4, 0, -45, 11));
    stn.spots.push_back(makeSpot(5, npc::kSpotWaypoint, 5, 45, 30, 5));
    stn.spots.push_back(makeSpot(6, npc::kSpotWaypoint, 6, 0, 0, 22));

    // Docked child ship inside station hangar bay
    auto& docked = env.ships[41];
    docked.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    docked.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT | OSM_MOORED;
    docked.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Starship);
    docked.state.ship_flags = OSM_SHIP_DOCKED_IN_BAY | OSM_SHIP_DIRECTLY_ABOARD;
    docked.state.parent_ship = 40;
    docked.state.crew_capacity = 4;
    docked.rooms.push_back(makeRoom(1, "Bridge", -8, -8, 0, 8, 8, 8));
    docked.spots.push_back(makeSpot(1, npc::kSpotBerth, 1, 0, 0, 0));

    npc::ShipNav nav;
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    const auto* stn_nav = nav.getOrBuild(40, 600);
    const auto* dock_nav = nav.getOrBuild(41, 601);
    CHECK(stn_nav != nullptr && dock_nav != nullptr);
    CHECK(stn_nav->citizen_post_count == 1u);
    CHECK(stn_nav->troop_post_count == 1u);
    CHECK(stn_nav->parking_spot_count == 1u);

    const uint32_t n_no_dock = npc::ShipNav::computeTargetNpcCount(*stn_nav, stn.state, 0, npc::Density::Medium, 0);
    const uint32_t n_with_dock = npc::ShipNav::computeTargetNpcCount(*stn_nav, stn.state, 0, npc::Density::Medium, 2);
    CHECK(n_with_dock > n_no_dock);

    sim.syncShip(40, *stn_nav, stn.state, {}, ids, npc::Density::Medium, 1);
    sim.syncShip(41, *dock_nav, docked.state, {}, ids, npc::Density::Medium, 0);
    // Both station AND docked ship remain simultaneously active!
    CHECK(sim.shipActorCount(40) >= 8u);
    CHECK(sim.shipActorCount(41) >= 1u);

    std::vector<OsmActorInstance> stn_insts, dock_insts;
    sim.buildShipInstances(40, stn_insts);
    sim.buildShipInstances(41, dock_insts);
    CHECK(stn_insts.size() == sim.shipActorCount(40));
    CHECK(dock_insts.size() == sim.shipActorCount(41));

    // Role presence checks on station.
    bool has_hangar_tech = false, has_shopkeep = false, has_repair = false, has_visitor = false;
    for (uint32_t i = 0; i < sim.shipActorCount(40); ++i) {
        npc::ActorDebugState st = {};
        sim.debugGetShipActor(40, i, st);
        if (st.role == npc::NpcRole::HangarTech) has_hangar_tech = true;
        if (st.role == npc::NpcRole::Shopkeeper) has_shopkeep = true;
        if (st.role == npc::NpcRole::RepairTech) has_repair = true;
        if (st.role == npc::NpcRole::MooredVisitor) has_visitor = true;
    }
    CHECK(has_hangar_tech);
    CHECK(has_shopkeep);
    CHECK(has_repair);
    CHECK(has_visitor);

    // Inverted ceiling gravity_up = (0,0,-1) & radial (1,0,0) & Zero-G float-brace!
    sim.debugPlaceShipActorInRoom(40, 0, 4, 0.0f, -45.0f, 11.0f);
    sim.debugPlaceShipActorInRoom(40, 1, 5, 45.0f, 30.0f, 5.0f);
    sim.debugPlaceShipActorInRoom(40, 2, 6, 0.0f, 0.0f, 22.0f);
    sim.tick(0.1f);
    sim.buildShipInstances(40, stn_insts);

    // Column 2 (indices 2, 6, 10 of row-major 3x4) holds scaled up vector!
    auto checkUpDir = [](const float xform[12], float wx, float wy, float wz) {
        const float lx = xform[2], ly = xform[6], lz = xform[10];
        const float len = std::sqrt(lx * lx + ly * ly + lz * lz);
        if (len < 1e-4f) return false;
        const float dot = (lx * wx + ly * wy + lz * wz) / len;
        return dot > 0.99f;
    };
    CHECK(checkUpDir(stn_insts[0].xform, 0.0f, 0.0f, -1.0f));
    CHECK(checkUpDir(stn_insts[1].xform, 1.0f, 0.0f, 0.0f));
    npc::ActorDebugState zg = {};
    sim.debugGetShipActor(40, 2, zg);
    CHECK(zg.in_zero_g);
    CHECK(zg.clip_a == OSM_CLIP_BRACE);

    // Powerless SC_Hull stays strictly at 0.
    auto& dead_hull = env.ships[42];
    dead_hull.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    dead_hull.state.on = 0;
    dead_hull.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Hull);
    dead_hull.rooms.push_back(makeRoom(1, "Derelict", -10, -10, 0, 10, 10, 10));
    const auto* dead_nav = nav.getOrBuild(42, 602);
    sim.syncShip(42, *dead_nav, dead_hull.state, {}, ids, npc::Density::Crowded, 0);
    CHECK(sim.shipActorCount(42) == 0u);
}

void testMultiDomainSettlements() {
    MockHostEnv env;
    env.reset();

    // 1. Stacked BD_AerialPlatform (+100 m = +328.084 ft) over ground city (z = 0).
    env.world.has_aerial_platform = true;
    env.world.aerial_platform_id = 7;
    env.world.aerial_platform_z = 328.084f;
    env.world.terrain_z = 0.0f;
    env.world.city.size = sizeof(OsmCityInfo);
    env.world.city.settlement_kind = OSM_SETTLEMENT_CITY;
    env.world.city.capitol_id = 10;
    env.world.city.residents = 120;
    env.world.city.has_air = 1;
    env.world.city.sun_level = 1.0f;

    // Ground building A (z=0) and Aerial building B (platform 7, z=328.084).
    env.world.buildings.push_back(makeBuilding(1, 0, 0, 0, 12, 12, 16, 25, 25, 0, 0));
    env.world.buildings.push_back(makeBuilding(2, 0, 0, 328.084f, 12, 12, 16, 30, 30, 7, 0));
    OsmRoadSegment g_road = {};
    g_road.road_type = 20; g_road.width_ft = 16.0f;
    g_road.start_xyz[0] = -40; g_road.start_xyz[1] = -25; g_road.start_xyz[2] = 0;
    g_road.end_xyz[0]   =  40; g_road.end_xyz[1]   = -25; g_road.end_xyz[2]   = 0;
    env.world.roads.push_back(g_road);

    npc::CityNav cnav;
    cnav.refreshWorld(0, 0, 0);
    const auto d_ground = npc::NavDomainKey::terrain();
    const auto d_aerial = npc::NavDomainKey::platform(7);
    CHECK(cnav.hasDomain(d_ground));
    CHECK(cnav.hasDomain(d_aerial));
    CHECK(!cnav.domainsLinked(d_ground, d_aerial));

    std::vector<npc::CityWaypoint> cross_path;
    const float gp[3] = { 0, -25, 0 };
    const float ap[3] = { 0, -20, 328.084f };
    CHECK(!cnav.findPath(d_ground, gp, d_aerial, ap, cross_path));
    // Verify surface sample used for aerial stays at +328.084 ft!
    float out_z = 0.0f;
    CHECK(cnav.sampleDomainZ(d_aerial, 10.0f, 10.0f, out_z));
    CHECK_NEAR(out_z, 328.084f, 1.0f);

    // 2. BD_SeaPlatform (+0.1 ft) over ocean floor (-80 ft) -> separated from is_undersea!
    env.reset();
    env.world.has_sea_platform = true;
    env.world.sea_platform_id = 9;
    env.world.sea_platform_z = 0.1f;
    env.world.sea_floor_z = -80.0f;
    env.world.city.size = sizeof(OsmCityInfo);
    env.world.city.settlement_kind = OSM_SETTLEMENT_CITY;
    env.world.city.capitol_id = 11;
    env.world.city.residents = 40;
    env.world.buildings.push_back(makeBuilding(10, 0, 0, 0.1f, 12, 12, 16, 40, 40, 9, 0, 0, 0));
    env.world.buildings.push_back(makeBuilding(11, 0, 0, -80.0f, 12, 12, 16, 30, 30, 0, 0, 0, 1));
    npc::CityNav sea_nav;
    sea_nav.refreshWorld(0, 0, 0);
    const auto d_sea = npc::NavDomainKey::platform(9);
    const auto d_under = npc::NavDomainKey::undersea();
    CHECK(sea_nav.hasDomain(d_sea));
    CHECK(sea_nav.hasDomain(d_under));
    CHECK(!sea_nav.domainsLinked(d_sea, d_under));
    float sea_z = -999.0f;
    CHECK(sea_nav.sampleDomainZ(d_sea, 20.0f, 20.0f, sea_z));
    CHECK(sea_z >= 0.0f); // NEVER dropped onto seafloor!
    float sub_z = 999.0f;
    CHECK(sea_nav.sampleDomainZ(d_under, 20.0f, 20.0f, sub_z));
    CHECK(sub_z < -10.0f);

    // 3. Solid OsmFenceSegment -> A* routes around fence instead of through it!
    env.reset();
    env.world.city.size = sizeof(OsmCityInfo);
    env.world.city.settlement_kind = OSM_SETTLEMENT_CITY;
    env.world.city.capitol_id = 12;
    env.world.city.residents = 30;
    OsmFenceSegment fence = {};
    fence.platform_id = 0; fence.enclosure_id = 0; fence.height_ft = 8.0f;
    fence.start_xyz[0] = -24.0f; fence.start_xyz[1] = 0.0f; fence.start_xyz[2] = 0.0f;
    fence.end_xyz[0]   =  24.0f; fence.end_xyz[1]   = 0.0f; fence.end_xyz[2]   = 0.0f;
    env.world.fences.push_back(fence);
    npc::CityNav fence_nav;
    fence_nav.refreshWorld(0, 0, 0);
    std::vector<npc::CityWaypoint> fpath;
    const float fs[3] = { 0.0f, -24.0f, 0.0f };
    const float fg[3] = { 0.0f,  24.0f, 0.0f };
    CHECK(fence_nav.findPath(d_ground, fs, d_ground, fg, fpath));
    CHECK(fpath.size() >= 3u);
    for (size_t i = 1; i < fpath.size(); ++i) {
        CHECK(!segCrossesSeg2D(fpath[i - 1].pos[0], fpath[i - 1].pos[1],
                               fpath[i].pos[0], fpath[i].pos[1],
                               fence.start_xyz[0], fence.start_xyz[1],
                               fence.end_xyz[0], fence.end_xyz[1]));
    }

    // 4. Biodome enclosure isolates interior building from exterior road 5 m (16.4 ft) outside.
    env.reset();
    env.world.city.size = sizeof(OsmCityInfo);
    env.world.city.settlement_kind = OSM_SETTLEMENT_CITY;
    env.world.city.capitol_id = 13;
    env.world.city.residents = 50;
    env.world.buildings.push_back(makeBuilding(20, 0, 0, 0, 12, 12, 16, 20, 20, 0, 3));
    OsmRoadSegment dome_ext_road = {};
    dome_ext_road.road_type = 20; dome_ext_road.width_ft = 12.0f;
    dome_ext_road.start_xyz[0] = -40; dome_ext_road.start_xyz[1] = -36.4f; dome_ext_road.start_xyz[2] = 0;
    dome_ext_road.end_xyz[0]   =  40; dome_ext_road.end_xyz[1]   = -36.4f; dome_ext_road.end_xyz[2]   = 0;
    env.world.roads.push_back(dome_ext_road);
    npc::CityNav dome_nav;
    dome_nav.refreshWorld(0, 0, 0);
    const auto d_dome = npc::NavDomainKey::enclosure(3);
    CHECK(dome_nav.hasDomain(d_dome));
    CHECK(!dome_nav.domainsLinked(d_dome, d_ground));
    std::vector<npc::CityWaypoint> dome_path;
    const float dp[3] = { 0, -14, 0 };
    const float er[3] = { 0, -36.4f, 0 };
    CHECK(!dome_nav.findPath(d_dome, dp, d_ground, er, dome_path));

    // 5. Roadless city connects buildings cleanly across Part_Site yards & platform decks.
    env.reset();
    env.world.city.size = sizeof(OsmCityInfo);
    env.world.city.settlement_kind = OSM_SETTLEMENT_CITY;
    env.world.city.capitol_id = 14;
    env.world.city.residents = 60;
    env.world.buildings.push_back(makeBuilding(30, -30, 0, 0, 10, 10, 12, 35, 35));
    env.world.buildings.push_back(makeBuilding(31,  30, 0, 0, 10, 10, 12, 35, 35));
    // Zero roads!
    npc::CityNav roadless_nav;
    roadless_nav.refreshWorld(0, 0, 0);
    std::vector<npc::CityWaypoint> rpath;
    const float ra[3] = { -30, -12, 0 };
    const float rb[3] = {  30, -12, 0 };
    CHECK(roadless_nav.findPath(d_ground, ra, d_ground, rb, rpath));
    CHECK(!rpath.empty());

    // 6. Async AuBdReport (design_loaded == 0) -> refined (design_loaded == 1).
    env.reset();
    env.world.city.size = sizeof(OsmCityInfo);
    env.world.city.settlement_kind = OSM_SETTLEMENT_CITY;
    env.world.city.capitol_id = 15;
    env.world.city.residents = 20;
    env.world.buildings.push_back(makeBuilding(40, 0, 0, 0, 14, 14, 16, 22, 22, 0, 0, 0, 0, 0)); // unloaded!
    npc::CityNav async_nav;
    async_nav.refreshWorld(0, 0, 0);
    CHECK(!async_nav.isBuildingRefined(40));
    env.world.buildings[0].design_loaded = 1;
    env.world.buildings[0].entrance_count = 1;
    env.world.buildings[0].entrances[0][0] = 14.0f;
    env.world.buildings[0].entrances[0][1] = 0.0f;
    env.world.buildings[0].entrances[0][2] = 0.0f;
    env.world.bld_rooms[40].push_back(makeRoom(1, "Lobby", -10, -10, 0, 10, 10, 10));
    async_nav.refreshWorld(0, 0, 0);
    CHECK(async_nav.isBuildingRefined(40));
    float ex = 0, ey = 0, ez = 0;
    CHECK(async_nav.getBuildingEntrance(40, ex, ey, ez));
    CHECK_NEAR(ex, 14.0f, 0.5f);

    // 7. Military base (m_CapitolId == 0) & Outpost (m_CapitolId == 0).
    env.reset();
    env.world.city.size = sizeof(OsmCityInfo);
    env.world.city.settlement_kind = OSM_SETTLEMENT_MILITARY_BASE;
    env.world.city.capitol_id = 0;
    env.world.city.residents = 0;
    env.world.city.has_air = 1;
    env.world.city.sun_level = 1.0f;
    env.world.buildings.push_back(makeBuilding(50, 0, 0, 0, 14, 14, 16, 30, 30, 0, 0, 1));
    npc::CityNav base_nav;
    base_nav.refreshWorld(0, 0, 0);
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    sim.syncWorld(base_nav, env.world.city, ids, npc::Density::Medium);
    CHECK(sim.worldActorCount() >= 4u);
    bool saw_garrison = false;
    for (uint32_t i = 0; i < sim.worldActorCount(); ++i) {
        npc::ActorDebugState st = {};
        sim.debugGetWorldActor(i, st);
        if (st.role == npc::NpcRole::Garrison &&
            (st.outfit == OSM_OUTFIT_ARMOR || st.outfit == OSM_OUTFIT_UNIFORM)) {
            saw_garrison = true;
        }
    }
    CHECK(saw_garrison);

    // Outpost (m_CapitolId == 0)
    env.reset();
    env.world.city.size = sizeof(OsmCityInfo);
    env.world.city.settlement_kind = OSM_SETTLEMENT_OUTPOST;
    env.world.city.capitol_id = 0;
    env.world.city.residents = 6;
    env.world.city.has_air = 0; // airless outpost -> vacsuit techs!
    env.world.city.sun_level = 1.0f;
    env.world.buildings.push_back(makeBuilding(60, 0, 0, 0, 10, 10, 12, 24, 24));
    npc::CityNav out_nav;
    out_nav.refreshWorld(0, 0, 0);
    npc::CrowdSim out_sim;
    out_sim.syncWorld(out_nav, env.world.city, ids, npc::Density::Medium);
    CHECK(out_sim.worldActorCount() >= 3u);
    bool saw_outpost_tech = false;
    for (uint32_t i = 0; i < out_sim.worldActorCount(); ++i) {
        npc::ActorDebugState st = {};
        out_sim.debugGetWorldActor(i, st);
        if (st.role == npc::NpcRole::OutpostTech && st.outfit == OSM_OUTFIT_VACSUIT) {
            saw_outpost_tech = true;
        }
    }
    CHECK(saw_outpost_tech);
}

void testRoadShoulderPreference() {
    MockHostEnv env;
    env.reset();
    env.world.city.size = sizeof(OsmCityInfo);
    env.world.city.settlement_kind = OSM_SETTLEMENT_CITY;
    env.world.city.capitol_id = 20;
    env.world.city.residents = 80;
    OsmRoadSegment road = {};
    road.road_type = 20; road.width_ft = 12.0f;
    road.start_xyz[0] = -80; road.start_xyz[1] = 24; road.start_xyz[2] = 0;
    road.end_xyz[0]   =  80; road.end_xyz[1]   = 24; road.end_xyz[2]   = 0;
    env.world.roads.push_back(road);
    npc::CityNav nav;
    nav.refreshWorld(0, 0, 0);
    const auto d = npc::NavDomainKey::terrain();
    CHECK(nav.cellKindAt(d, 0.0f, 24.0f) == npc::kCellRoadShoulder);

    // Confirm A* actively prefers routing onto the road shoulder at y=24 when walking east.
    std::vector<npc::CityWaypoint> path;
    const float s[3] = { -60.0f, 12.0f, 0.0f };
    const float g[3] = {  60.0f, 12.0f, 0.0f };
    CHECK(nav.findPath(d, s, d, g, path));
    bool used_road = false;
    for (const auto& wp : path) {
        if (nav.cellKindAt(d, wp.pos[0], wp.pos[1]) == npc::kCellRoadShoulder) {
            used_road = true;
            break;
        }
    }
    CHECK(used_road);
}

void testVerticalLiftEndToEndAndSelfLoopLiftStops() {
    MockHostEnv env;
    env.reset();

    // 1. End-to-end CrowdSim tick through a 2-deck vertical turbo lift (z=0 -> z=12).
    auto& sd = env.ships[50];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 6;
    sd.rooms.push_back(makeRoom(1, "Lower Deck", -10, -10, 0, 10, 10, 9));
    sd.rooms.push_back(makeRoom(2, "Upper Deck", -10, -10, 12, 10, 10, 21));
    sd.edges.push_back(makeEdge(1, static_cast<uint32_t>(npc::WalkEdgeKind::Lift), 1, 2,
                                0, 0, 0, 0, 0, 12, true, false, 9, 1, 0, 0, 1));

    npc::ShipNav nav;
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    const auto* d = nav.getOrBuild(50, 700);
    CHECK(d != nullptr);

    sim.syncShip(50, *d, sd.state, {}, ids, npc::Density::Low, 0);
    CHECK(sim.shipActorCount(50) >= 1u);
    sim.debugPlaceShipActorInRoom(50, 0, 1, 0.0f, 0.0f, 0.0f);
    // Clear room 1 forces NPC 0 to evacuate up the vertical lift to room 2!
    npc::ActorDebugState st0 = {};
    CHECK(sim.debugGetShipActor(50, 0, st0));
    sim.applyShipOrder(50, st0.slot_idx, npc::ShipOrder::ClearRoom, 1);

    for (int t = 0; t < 160; ++t) sim.tick(0.05f);
    npc::ActorDebugState st1 = {};
    CHECK(sim.debugGetShipActor(50, 0, st1));
    CHECK(st1.room_id == 2u);
    CHECK(st1.pz >= 10.5f);

    // 2. Self-loop lift-stop edges sharing lift_id == 11 (from_room == to_room) must chain!
    auto& sl = env.ships[51];
    sl.state = sd.state;
    sl.rooms.push_back(makeRoom(1, "Deck A", -10, -10, 0, 10, 10, 9));
    sl.rooms.push_back(makeRoom(2, "Deck B", -10, -10, 12, 10, 10, 21, 1, 0.0f, 0.0f, -1.0f));
    sl.edges.push_back(makeEdge(10, static_cast<uint32_t>(npc::WalkEdgeKind::Lift), 1, 1,
                                2, 2, 0, 2, 2, 0, true, false, 11, 0, 0, 0, 1));
    sl.edges.push_back(makeEdge(11, static_cast<uint32_t>(npc::WalkEdgeKind::Lift), 2, 2,
                                2, 2, 20, 2, 2, 20, true, false, 11, 1, 0, 0, -1));
    const auto* sl_nav = nav.getOrBuild(51, 701);
    CHECK(sl_nav != nullptr);
    const float pA[3] = { 0, 0, 0 };
    const float pB[3] = { 0, 0, 20 };
    std::vector<npc::ShipWaypoint> chain_path;
    CHECK(npc::ShipNav::findPath(*sl_nav, 1, pA, 2, pB, chain_path, true));
    CHECK(chain_path.size() >= 3u);
    bool saw_inverted_up = false;
    for (const auto& wp : chain_path) {
        if (wp.gravity_up[2] < -0.5f) saw_inverted_up = true;
    }
    CHECK(saw_inverted_up);

    // Reverse self-loop lift traversal (2 -> 1) MUST apply stop 1's gravity_up (+Z), NOT stop 2's (-Z)!
    std::vector<npc::ShipWaypoint> rev_path;
    CHECK(npc::ShipNav::findPath(*sl_nav, 2, pB, 1, pA, rev_path, true));
    CHECK(rev_path.size() >= 3u);
    CHECK(rev_path[1].gravity_up[2] > 0.5f);
}

void testClusterAndOfficerEmergencyHoldAndRecovery() {
    MockHostEnv env;
    env.reset();

    auto& sd = env.ships[55];
    sd.state.has = OSM_HAS_ON | OSM_HAS_ALERT | OSM_HAS_FTL | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.alert = OSM_GREEN;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 10;
    sd.rooms.push_back(makeRoom(1, "Bridge", -12, -12, 0, 12, 12, 10));

    npc::ShipNav nav;
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    const auto* d = nav.getOrBuild(55, 710);
    CHECK(d != nullptr);
    sim.syncShip(55, *d, sd.state, {}, ids, npc::Density::High, 0);
    CHECK(sim.shipActorCount(55) >= 4u);

    // Player stands right next to the Officer during Red Alert -> MUST stay in Brace (no Salute!).
    OsmPlayerView pv = {};
    pv.size = sizeof(pv);
    pv.parent_kind = OSM_FRAME_SHIP;
    pv.parent_handle = 55;
    pv.pos[0] = 0; pv.pos[1] = 0; pv.pos[2] = 0;
    pv.look[0] = 0; pv.look[1] = 1; pv.look[2] = 0;
    sim.setPlayerView(pv);

    sd.state.alert = OSM_RED;
    sim.syncShip(55, *d, sd.state, {}, ids, npc::Density::High, 0);
    for (int t = 0; t < 20; ++t) sim.tick(0.05f);
    for (uint32_t i = 0; i < sim.shipActorCount(55); ++i) {
        npc::ActorDebugState st = {};
        sim.debugGetShipActor(55, i, st);
        CHECK(st.clip_a == OSM_CLIP_BRACE);
    }

    // Return to Green Alert -> actors recover cleanly from Brace back to non-Brace duty states!
    sd.state.alert = OSM_GREEN;
    sim.syncShip(55, *d, sd.state, {}, ids, npc::Density::High, 0);
    sim.tick(0.1f);
    uint32_t recovered = 0;
    for (uint32_t i = 0; i < sim.shipActorCount(55); ++i) {
        npc::ActorDebugState st = {};
        sim.debugGetShipActor(55, i, st);
        if (st.clip_a != OSM_CLIP_BRACE) ++recovered;
    }
    CHECK(recovered >= sim.shipActorCount(55));

    // Fire hold + timer expiration recovery.
    OsmEvent fire_ev = {};
    fire_ev.size = sizeof(fire_ev);
    fire_ev.kind = OSM_EVENT_FIRE;
    fire_ev.flags = OSM_HIT_HAS_AT;
    fire_ev.at[0] = 0; fire_ev.at[1] = 0; fire_ev.at[2] = 0;
    sim.onShipEvent(55, fire_ev);
    sim.tick(0.1f);
    npc::ActorDebugState fire_st = {};
    CHECK(sim.debugGetShipActor(55, 0, fire_st));
    CHECK(fire_st.clip_a == OSM_CLIP_COWER);
    // Advance past 15 s fire duration -> recovers cleanly without calling syncShip!
    for (int t = 0; t < 20; ++t) sim.tick(1.0f);
    CHECK(sim.debugGetShipActor(55, 0, fire_st));
    CHECK(fire_st.clip_a != OSM_CLIP_COWER);

    // Power-loss event sets OSM_HAS_ON and drops ship into zero-G brace.
    OsmEvent pwr = {};
    pwr.size = sizeof(pwr);
    pwr.kind = OSM_EVENT_POWER_LOST;
    sim.onShipEvent(55, pwr);
    sim.tick(0.1f);
    CHECK(sim.debugGetShipActor(55, 0, fire_st));
    CHECK(fire_st.in_zero_g);
    CHECK(fire_st.clip_a == OSM_CLIP_BRACE);

    // Salute clears back to duty state when player walks away.
    sd.state.has = OSM_HAS_ON | OSM_HAS_ALERT | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.alert = OSM_GREEN;
    sim.syncShip(55, *d, sd.state, {}, ids, npc::Density::High, 0);
    pv.pos[0] = 0; pv.pos[1] = 0; pv.pos[2] = 0;
    sim.setPlayerView(pv);
    sim.debugPlaceShipActorInRoom(55, 0, 1, 2.0f, 0.0f, 0.0f);
    sim.tick(0.1f);
    CHECK(sim.debugGetShipActor(55, 0, fire_st));
    CHECK(fire_st.role == npc::NpcRole::Officer);
    CHECK(fire_st.clip_a == OSM_CLIP_SALUTE);
    pv.pos[0] = 25.0f; // far beyond salute radius
    sim.setPlayerView(pv);
    sim.tick(0.1f);
    CHECK(sim.debugGetShipActor(55, 0, fire_st));
    CHECK(fire_st.clip_a != OSM_CLIP_SALUTE);
}

void testPrivateZoneBulkheadAndDistantBuildingGridAndDroidRoam() {
    MockHostEnv env;
    env.reset();

    // 1. Default r12 -zone rule=private in Room 1 must NOT bleed into adjacent Room 2!
    auto& sd = env.ships[60];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 10;
    sd.rooms.push_back(makeRoom(1, "Captain Cabin", -10, -10, 0, 0, 10, 9));
    sd.rooms.push_back(makeRoom(2, "Corridor", 0, -10, 0, 16, 10, 9));
    sd.edges.push_back(makeEdge(1, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 1, 2, 0, 0, 0, 2, 0, 0));
    OsmTaggedPart ztag = {};
    ztag.part = 77;
    ztag.min[0] = -3; ztag.min[1] = -1; ztag.min[2] = 0;
    ztag.max[0] = -2; ztag.max[1] =  1; ztag.max[2] = 1;
    copyText(ztag.group, sizeof(ztag.group), "#osm1-x-immersive-npcs-zone-kprivate-r12");
    sd.tagged.push_back(ztag);

    npc::ShipNav nav;
    const auto* d = nav.getOrBuild(60, 720);
    CHECK(d != nullptr);
    CHECK(!npc::ShipNav::roomAllowsAmbient(*d, 1));
    CHECK(npc::ShipNav::roomAllowsAmbient(*d, 2)); // Must NOT bleed through bulkhead!

    // 2. ServiceDroid actively roams across ship rooms during tick().
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    sim.syncShip(60, *d, sd.state, {}, ids, npc::Density::High, 0);
    int droid_idx = -1;
    for (uint32_t i = 0; i < sim.shipActorCount(60); ++i) {
        npc::ActorDebugState st = {};
        sim.debugGetShipActor(60, i, st);
        if (st.is_droid) { droid_idx = static_cast<int>(i); break; }
    }
    CHECK(droid_idx >= 0);
    npc::ActorDebugState d0 = {}, d1 = {};
    sim.debugGetShipActor(60, static_cast<uint32_t>(droid_idx), d0);
    float max_moved = 0.0f;
    for (int t = 0; t < 120; ++t) {
        sim.tick(0.05f);
        sim.debugGetShipActor(60, static_cast<uint32_t>(droid_idx), d1);
        const float dist = std::sqrt((d1.px - d0.px) * (d1.px - d0.px) + (d1.py - d0.py) * (d1.py - d0.py));
        if (dist > max_moved) max_moved = dist;
    }
    CHECK(max_moved > 2.0f);

    // 3. Distant building at x=+2000 must NOT drag player's local CityNav grid off-center!
    env.world.city.size = sizeof(OsmCityInfo);
    env.world.city.settlement_kind = OSM_SETTLEMENT_CITY;
    env.world.city.capitol_id = 33;
    env.world.city.residents = 100;
    env.world.buildings.push_back(makeBuilding(1, 0, 0, 0, 12, 12, 16, 20, 20));
    env.world.buildings.push_back(makeBuilding(2, 2000, 0, 0, 20, 20, 24, 30, 30));
    npc::CityNav cnav;
    cnav.refreshWorld(0, 0, 0);
    const uint32_t r1 = cnav.rebuildCount();
    const npc::DomainGrid* tg = cnav.findDomain(npc::NavDomainKey::terrain());
    CHECK(tg != nullptr);
    CHECK(tg->inBounds(tg->worldToGridX(0.0f), tg->worldToGridY(0.0f)));
    CHECK(!tg->inBounds(tg->worldToGridX(2000.0f), tg->worldToGridY(0.0f)));
    // Calling refreshWorld again without moving skips full rebuild.
    cnav.refreshWorld(4.0f, 0.0f, 0.0f);
    CHECK(cnav.rebuildCount() == r1);

    // 4. room_air_override survives unrelated updateEdgeState door toggle, cleared on air restore.
    OsmEvent air_ev = {};
    air_ev.size = sizeof(air_ev);
    air_ev.kind = OSM_EVENT_AIR_LOST;
    air_ev.flags = OSM_HIT_HAS_AT;
    air_ev.at[0] = 4.0f; air_ev.at[1] = 0.0f; air_ev.at[2] = 0.0f;
    sim.debugPlaceShipActorInRoom(60, 0, 2, 4.0f, 0.0f, 0.0f);
    sim.onShipEvent(60, air_ev);
    npc::ActorDebugState air_st = {};
    CHECK(sim.debugGetShipActor(60, 0, air_st));
    CHECK(air_st.outfit == OSM_OUTFIT_VACSUIT);
    CHECK(nav.updateEdgeState(720, 1, false, false)); // unrelated door toggle bumps revision
    sim.syncShip(60, *nav.getOrBuild(60, 720), sd.state, {}, ids, npc::Density::High, 0);
    sim.debugPlaceShipActorInRoom(60, 0, 2, 4.0f, 0.0f, 0.0f);
    sim.tick(0.1f);
    CHECK(sim.debugGetShipActor(60, 0, air_st));
    CHECK(air_st.outfit == OSM_OUTFIT_VACSUIT); // override survived unrelated edge revision bump!
    CHECK(nav.updateRoomAir(720, 2, 1.0f)); // explicit air restore bumps air_revision
    sim.syncShip(60, *nav.getOrBuild(60, 720), sd.state, {}, ids, npc::Density::High, 0);
    sim.debugPlaceShipActorInRoom(60, 0, 2, 4.0f, 0.0f, 0.0f);
    sim.tick(0.1f);
    CHECK(sim.debugGetShipActor(60, 0, air_st));
    CHECK(air_st.outfit != OSM_OUTFIT_VACSUIT); // restored cleanly!

    // 5. Unsheltered Cower clears cleanly when hazard ends, and syncWorld refreshes grids & bounds
    //    at the same domain/actor count while preserving existing actor identity & position.
    env.world.buildings.clear(); // no shelter buildings -> forces unsheltered Cower
    env.world.city.wx_condition = 3;
    env.world.city.hazard_kind = 2;
    cnav.refreshWorld(0, 0, 0, true);
    const uint32_t rev_a = cnav.revision();
    npc::CrowdSim wsim;
    wsim.syncWorld(cnav, env.world.city, ids, npc::Density::Low);
    CHECK(wsim.worldActorCount() >= 1u);
    npc::ActorDebugState ws0 = {}, ws = {};
    CHECK(wsim.debugGetWorldActor(0, ws0));
    CHECK(ws0.clip_a == OSM_CLIP_COWER);
    float bminx0 = 0, bmaxx0 = 0, bminy0 = 0, bmaxy0 = 0;
    CHECK(wsim.debugGetWorldBounds(0, bminx0, bmaxx0, bminy0, bmaxy0));
    CHECK(wsim.debugWorldCellAt(0, 0.0f, 0.0f) == npc::kCellOpen);

    // Clear hazard, add a fence at (0,0), and shift focus with equal actor & domain count.
    env.world.city.wx_condition = 0;
    env.world.city.hazard_kind = 0;
    OsmFenceSegment new_fence = {};
    new_fence.platform_id = 0; new_fence.enclosure_id = 0; new_fence.height_ft = 8.0f;
    new_fence.start_xyz[0] = -12.0f; new_fence.start_xyz[1] = 0.0f; new_fence.start_xyz[2] = 0.0f;
    new_fence.end_xyz[0]   =  12.0f; new_fence.end_xyz[1]   = 0.0f; new_fence.end_xyz[2]   = 0.0f;
    env.world.fences.push_back(new_fence);
    cnav.refreshWorld(40.0f, 0.0f, 0.0f, true);
    CHECK(cnav.revision() > rev_a);
    wsim.syncWorld(cnav, env.world.city, ids, npc::Density::Low);
    CHECK(wsim.debugGetWorldActor(0, ws));
    CHECK(ws.actor_id == ws0.actor_id);
    CHECK_NEAR(ws.px, ws0.px, 0.01f);
    CHECK_NEAR(ws.py, ws0.py, 0.01f);
    CHECK(ws.clip_a != OSM_CLIP_COWER);
    float bminx1 = 0, bmaxx1 = 0, bminy1 = 0, bmaxy1 = 0;
    CHECK(wsim.debugGetWorldBounds(0, bminx1, bmaxx1, bminy1, bmaxy1));
    CHECK(bminx1 > bminx0 + 10.0f);
    CHECK(wsim.debugWorldCellAt(0, 0.0f, 0.0f) == npc::kCellFence);
}

void testTransientAirRevisionPerRoomOverridesAndSafeRoomPathClear() {
    MockHostEnv env;
    env.reset();

    // 1. Transient (design_id == 0) air_revision increments on subsequent rebuilds instead of staying stuck at 1.
    auto& ts = env.ships[71];
    ts.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    ts.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    ts.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    ts.state.crew_capacity = 6;
    ts.rooms.push_back(makeRoom(1, "Room A", -16, -8, 0, 0, 8, 9));
    ts.rooms.push_back(makeRoom(2, "Room B", 0, -8, 0, 16, 8, 9));
    npc::ShipNav nav;
    const auto* t1 = nav.getOrBuild(71, 0, true);
    CHECK(t1 != nullptr);
    const uint32_t ar1 = t1->air_revision;
    ts.rooms[0].air = 0.0f;
    const auto* t2 = nav.getOrBuild(71, 0, true);
    CHECK(t2 != nullptr);
    const uint32_t ar2 = t2->air_revision;
    CHECK(ar2 > ar1);
    ts.rooms[0].air = 1.0f;
    const auto* t3 = nav.getOrBuild(71, 0, true);
    CHECK(t3 != nullptr);
    CHECK(t3->air_revision > ar2);

    // 2. Updating room A's air does NOT clear room B's active decompression override.
    auto& sd = env.ships[72];
    sd.state = ts.state;
    sd.state.crew_capacity = 10;
    sd.rooms.push_back(makeRoom(1, "Room A", -20, -10, 0, 0, 10, 9));
    sd.rooms.push_back(makeRoom(2, "Room B", 0, -10, 0, 20, 10, 9));
    sd.rooms.push_back(makeRoom(3, "Room C", 20, -10, 0, 40, 10, 9));
    sd.edges.push_back(makeEdge(1, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 1, 2, 0, 0, 0, 2, 0, 0));
    sd.edges.push_back(makeEdge(2, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 2, 3, 20, 0, 0, 22, 0, 0));

    npc::IdentityStore ids;
    npc::CrowdSim sim;
    const auto* d72 = nav.getOrBuild(72, 800);
    CHECK(d72 != nullptr);
    sim.syncShip(72, *d72, sd.state, {}, ids, npc::Density::High, 0);
    uint32_t human_a = UINT32_MAX, human_b = UINT32_MAX;
    for (uint32_t i = 0; i < sim.shipActorCount(72); ++i) {
        npc::ActorDebugState st = {};
        if (!sim.debugGetShipActor(72, i, st) || st.is_droid) continue;
        if (human_a == UINT32_MAX) human_a = i;
        else if (human_b == UINT32_MAX) { human_b = i; break; }
    }
    CHECK(human_a != UINT32_MAX && human_b != UINT32_MAX);
    if (human_a != UINT32_MAX && human_b != UINT32_MAX) {
        sim.debugPlaceShipActorInRoom(72, human_a, 1, -10.0f, 0.0f, 0.0f);
        sim.debugPlaceShipActorInRoom(72, human_b, 2, 10.0f, 0.0f, 0.0f);

        OsmEvent air_a = {};
        air_a.size = sizeof(air_a);
        air_a.kind = OSM_EVENT_AIR_LOST;
        air_a.flags = OSM_HIT_HAS_AT;
        air_a.at[0] = -10.0f; air_a.at[1] = 0.0f; air_a.at[2] = 0.0f;
        sim.onShipEvent(72, air_a);

        OsmEvent air_b = air_a;
        air_b.at[0] = 10.0f;
        sim.onShipEvent(72, air_b);

        npc::ActorDebugState st_a = {}, st_b = {};
        CHECK(sim.debugGetShipActor(72, human_a, st_a));
        CHECK(sim.debugGetShipActor(72, human_b, st_b));
        CHECK(st_a.outfit == OSM_OUTFIT_VACSUIT);
        CHECK(st_b.outfit == OSM_OUTFIT_VACSUIT);

        CHECK(nav.updateRoomAir(800, 1, 1.0f));
        sim.syncShip(72, *nav.getOrBuild(72, 800), sd.state, {}, ids, npc::Density::High, 0);
        sim.debugPlaceShipActorInRoom(72, human_a, 1, -10.0f, 0.0f, 0.0f);
        sim.debugPlaceShipActorInRoom(72, human_b, 2, 10.0f, 0.0f, 0.0f);
        sim.tick(0.1f);
        CHECK(sim.debugGetShipActor(72, human_a, st_a));
        CHECK(sim.debugGetShipActor(72, human_b, st_b));
        CHECK(st_a.outfit != OSM_OUTFIT_VACSUIT);
        CHECK(st_b.outfit == OSM_OUTFIT_VACSUIT);

        CHECK(nav.updateRoomAir(800, 2, 1.0f));
        sim.syncShip(72, *nav.getOrBuild(72, 800), sd.state, {}, ids, npc::Density::High, 0);
        sim.debugPlaceShipActorInRoom(72, human_b, 2, 10.0f, 0.0f, 0.0f);
        sim.tick(0.1f);
        CHECK(sim.debugGetShipActor(72, human_b, st_b));
        CHECK(st_b.outfit != OSM_OUTFIT_VACSUIT);
    }

    // 3. Clearing Room 1 when no safe room remains clears paths[idx] instead of following stale waypoints.
    auto& s73 = env.ships[73];
    s73.state = ts.state;
    s73.state.crew_capacity = 4;
    s73.rooms.push_back(makeRoom(1, "Room 1", -16, -8, 0, 0, 8, 9));
    s73.rooms.push_back(makeRoom(2, "Room 2", 0, -8, 0, 16, 8, 9));
    s73.edges.push_back(makeEdge(1, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 1, 2, 0, 0, 0, 2, 0, 0));

    const auto* d73 = nav.getOrBuild(73, 801);
    CHECK(d73 != nullptr);
    sim.syncShip(73, *d73, s73.state, {}, ids, npc::Density::Low, 0);
    CHECK(sim.shipActorCount(73) >= 1u);
    sim.debugPlaceShipActorInRoom(73, 0, 1, -10.0f, 0.0f, 0.0f);
    npc::ActorDebugState evac = {};
    CHECK(sim.debugGetShipActor(73, 0, evac));
    sim.applyShipOrder(73, evac.slot_idx, npc::ShipOrder::ClearRoom, 1);
    CHECK(sim.debugGetShipActor(73, 0, evac));
    CHECK(evac.target_room_id == 2u);

    CHECK(nav.updateRoomAir(801, 2, 0.0f));
    sim.syncShip(73, *nav.getOrBuild(73, 801), s73.state, {}, ids, npc::Density::Low, 0);
    // Re-trigger ClearRoom while the prior Room 2 path is still active; no-safe-room early return must clear it.
    sim.applyShipOrder(73, evac.slot_idx, npc::ShipOrder::ClearRoom, 1);
    CHECK(sim.debugGetShipActor(73, 0, evac));
    CHECK(evac.target_room_id == 1u);
    for (int t = 0; t < 40; ++t) sim.tick(0.05f);
    CHECK(sim.debugGetShipActor(73, 0, evac));
    CHECK(evac.room_id == 1u);
    CHECK_NEAR(evac.px, -10.0f, 0.5f);
}

void testCityCrowdPerformanceBudget() {
    MockHostEnv env;
    env.reset();
    env.world.city.size = sizeof(OsmCityInfo);
    env.world.city.settlement_kind = OSM_SETTLEMENT_CITY;
    env.world.city.capitol_id = 99;
    env.world.city.residents = 600;
    env.world.city.has_air = 1;
    env.world.city.sun_level = 1.0f;
    env.world.city.has_morale = 1;
    env.world.city.morale_x100 = 80.0f;
    for (int i = 0; i < 6; ++i) {
        const float x = -120.0f + float(i % 3) * 120.0f;
        const float y = -60.0f + float(i / 3) * 120.0f;
        env.world.buildings.push_back(makeBuilding(200 + uint32_t(i), x, y, 0, 14, 14, 20, 28, 28));
    }
    OsmRoadSegment r = {};
    r.road_type = 20; r.width_ft = 18.0f;
    r.start_xyz[0] = -180; r.start_xyz[1] = 0; r.start_xyz[2] = 0;
    r.end_xyz[0]   =  180; r.end_xyz[1] = 0; r.end_xyz[2] = 0;
    env.world.roads.push_back(r);

    npc::CityNav cnav;
    cnav.refreshWorld(0, 0, 0);
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    sim.syncWorld(cnav, env.world.city, ids, npc::Density::Crowded);
    // Force exact 250 city NPC population for the budget assertion.
    sim.debugSetWorldActorCount(cnav, env.world.city, ids, 250u);
    CHECK(sim.worldActorCount() == 250u);

    OsmPlayerView pv = {};
    pv.size = sizeof(pv);
    pv.parent_kind = OSM_FRAME_WORLD;
    pv.pos[0] = 0; pv.pos[1] = 0; pv.pos[2] = 0;
    pv.look[0] = 0; pv.look[1] = 1; pv.look[2] = 0;
    sim.setPlayerView(pv);

    // Warm up 1 tick, then time 100 ticks.
    sim.tick(0.05f);
    std::vector<OsmActorInstance> out;
    out.reserve(256);

    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 100; ++i) {
        sim.tick(0.05f);
        sim.buildWorldInstances(out);
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::printf("[perf] 250 city NPCs x 100 ticks = %.2f ms (%.3f ms/tick, instances=%zu)\n",
                ms, ms / 100.0, out.size());
    CHECK(out.size() == 250u);
    CHECK(ms < 150.0);
}

void testMarkerBoxFloorPlacement() {
    MockHostEnv env;
    env.reset();

    auto& sd = env.ships[88];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 4;

    sd.rooms.push_back(makeRoom(1, "Upper Deck", -10, -10, 10, 10, 10, 20, 1, 0.0f, 0.0f, 1.0f));
    sd.rooms.push_back(makeRoom(2, "Inverted Deck", -10, -10, 22, 10, 10, 32, 1, 0.0f, 0.0f, -1.0f));

    // Standard 2.0 ft tall marker box placed on deck z=10 must seat feet flush at z=10.0f (NOT z=11.0f).
    OsmTaggedPart seat = {};
    seat.part = 301;
    seat.min[0] = 0.0f; seat.min[1] = 0.0f; seat.min[2] = 10.0f;
    seat.max[0] = 1.5f; seat.max[1] = 1.5f; seat.max[2] = 12.0f;
    copyText(seat.group, sizeof(seat.group), "#osm1-x-immersive-npcs-seat-f0-psit-r5");
    sd.tagged.push_back(seat);

    // Inverted room (gravity_up = -Z) marker box [0,0,30]..[1.5,1.5,32] rests on ceiling deck at z=32.0f.
    OsmTaggedPart work_inv = {};
    work_inv.part = 302;
    work_inv.min[0] = 0.0f; work_inv.min[1] = 0.0f; work_inv.min[2] = 30.0f;
    work_inv.max[0] = 1.5f; work_inv.max[1] = 1.5f; work_inv.max[2] = 32.0f;
    copyText(work_inv.group, sizeof(work_inv.group), "#osm1-x-immersive-npcs-work-f0-aconsole-sstand");
    sd.tagged.push_back(work_inv);

    npc::ShipNav nav;
    const auto* d = nav.getOrBuild(88, 900);
    CHECK(d != nullptr);
    bool found_seat = false, found_inv = false;
    for (const auto& sp : d->spots) {
        if (sp.part_id == 301) {
            found_seat = true;
            CHECK_NEAR(sp.pos[0], 0.75f, 1e-4f);
            CHECK_NEAR(sp.pos[1], 0.75f, 1e-4f);
            CHECK_NEAR(sp.pos[2], 10.0f, 1e-4f);
        } else if (sp.part_id == 302) {
            found_inv = true;
            CHECK_NEAR(sp.pos[2], 32.0f, 1e-4f);
        }
    }
    CHECK(found_seat);
    CHECK(found_inv);
}

void testHeadYawSignAndBehindDecay() {
    MockHostEnv env;
    env.reset();

    auto& sd = env.ships[89];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 2;
    sd.rooms.push_back(makeRoom(1, "Bridge", -20, -20, 0, 20, 20, 12));
    sd.spots.push_back(makeSpot(1, npc::kSpotBerth, 1, 0, 0, 0, 0.0f, 1.0f, 0.0f));

    npc::ShipNav nav;
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    const auto* d = nav.getOrBuild(89, 910);
    CHECK(d != nullptr);
    sim.syncShip(89, *d, sd.state, {}, ids, npc::Density::Low, 1);
    CHECK(sim.shipActorCount(89) >= 1u);

    // Let NPC settle on its spot facing roughly forward.
    for (int t = 0; t < 10; ++t) sim.tick(0.05f);
    npc::ActorDebugState st = {};
    sim.debugGetShipActor(89, 0, st);
    // Build orthonormal tangent basis: right = forward x up.
    const float rx = st.fy * st.uz - st.fz * st.uy;
    const float ry = st.fz * st.ux - st.fx * st.uz;
    const float rz = st.fx * st.uy - st.fy * st.ux;

    OsmPlayerView pv = {};
    pv.size = sizeof(pv);
    pv.parent_kind = OSM_FRAME_SHIP;
    pv.parent_handle = 89;

    // 1. Player to NPC's LEFT (-right, in front) -> head_yaw must be positive (+yaw turns LEFT via rotZ).
    pv.pos[0] = st.px + st.fx * 6.0f - rx * 4.0f;
    pv.pos[1] = st.py + st.fy * 6.0f - ry * 4.0f;
    pv.pos[2] = st.pz + st.fz * 6.0f - rz * 4.0f;
    pv.eye[0] = pv.pos[0]; pv.eye[1] = pv.pos[1]; pv.eye[2] = pv.pos[2] + 5.5f;
    sim.setPlayerView(pv);
    for (int t = 0; t < 30; ++t) sim.tick(0.05f);
    std::vector<OsmActorInstance> insts;
    sim.buildShipInstances(89, insts);
    CHECK(!insts.empty());
    CHECK(insts[0].head_yaw > 0.1f);
    CHECK(insts[0].head_yaw <= 0.651f);

    // 2. Player to NPC's RIGHT (+right, in front) -> head_yaw must be negative.
    pv.pos[0] = st.px + st.fx * 6.0f + rx * 4.0f;
    pv.pos[1] = st.py + st.fy * 6.0f + ry * 4.0f;
    pv.pos[2] = st.pz + st.fz * 6.0f + rz * 4.0f;
    pv.eye[0] = pv.pos[0]; pv.eye[1] = pv.pos[1]; pv.eye[2] = pv.pos[2] + 5.5f;
    sim.setPlayerView(pv);
    for (int t = 0; t < 40; ++t) sim.tick(0.05f);
    sim.buildShipInstances(89, insts);
    CHECK(insts[0].head_yaw < -0.1f);
    CHECK(insts[0].head_yaw >= -0.651f);

    // 3. Player behind NPC -> head_yaw decays smoothly toward 0 (never twists neck backwards).
    const float before = std::fabs(insts[0].head_yaw);
    pv.pos[0] = st.px - st.fx * 6.0f + rx * 4.0f;
    pv.pos[1] = st.py - st.fy * 6.0f + ry * 4.0f;
    pv.pos[2] = st.pz - st.fz * 6.0f + rz * 4.0f;
    pv.eye[0] = pv.pos[0]; pv.eye[1] = pv.pos[1]; pv.eye[2] = pv.pos[2] + 5.5f;
    sim.setPlayerView(pv);
    for (int t = 0; t < 20; ++t) sim.tick(0.05f);
    sim.buildShipInstances(89, insts);
    CHECK(std::fabs(insts[0].head_yaw) < before * 0.2f);
}

void testShipCrewMovesBetweenSpotsAndCyclesAnimations() {
    MockHostEnv env;
    env.reset();

    auto& sd = env.ships[90];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 8;

    sd.rooms.push_back(makeRoom(1, "Bridge", -20, -10, 0, 20, 10, 12));
    sd.rooms.push_back(makeRoom(2, "Engineering", -20, 10, 0, 20, 30, 12));
    sd.edges.push_back(makeEdge(1, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 1, 2, 0, 10, 0, 0, 12, 0));

    sd.spots.push_back(makeSpot(1, npc::kSpotWork, 1, -10, -2, 0));
    sd.spots.push_back(makeSpot(2, npc::kSpotWork, 1,  10, -2, 0));
    sd.spots.push_back(makeSpot(3, npc::kSpotSeat, 1,   0, -6, 0));
    sd.spots.push_back(makeSpot(4, npc::kSpotWork, 2, -10, 20, 0));
    sd.spots.push_back(makeSpot(5, npc::kSpotWork, 2,  10, 20, 0));
    sd.spots.push_back(makeSpot(6, npc::kSpotWaypoint, 2, 0, 26, 0));

    npc::ShipNav nav;
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    const auto* d = nav.getOrBuild(90, 920);
    CHECK(d != nullptr);
    sim.syncShip(90, *d, sd.state, {}, ids, npc::Density::High, 0);
    const uint32_t n = sim.shipActorCount(90);
    CHECK(n >= 6u);

    std::vector<float> start_x(n), start_y(n), max_dist(n, 0.0f);
    std::vector<uint32_t> start_room(n), clip_mask(n, 0u);
    std::vector<bool> saw_walk(n, false), moved_room(n, false);
    for (uint32_t i = 0; i < n; ++i) {
        npc::ActorDebugState st = {};
        sim.debugGetShipActor(90, i, st);
        start_x[i] = st.px;
        start_y[i] = st.py;
        start_room[i] = st.room_id;
        clip_mask[i] |= (1u << st.clip_a);
    }

    // Phase 1: During the first 15 s, the majority of non-patrol crew MUST stay put at their posts.
    uint32_t stayed_early = 0;
    uint32_t non_patrol_total = 0;
    for (int t = 0; t < 300; ++t) {
        sim.tick(0.05f);
        for (uint32_t i = 0; i < n; ++i) {
            npc::ActorDebugState st = {};
            sim.debugGetShipActor(90, i, st);
            const float dx = st.px - start_x[i];
            const float dy = st.py - start_y[i];
            const float dist = std::sqrt(dx * dx + dy * dy);
            if (dist > max_dist[i]) max_dist[i] = dist;
            if (st.room_id != start_room[i]) moved_room[i] = true;
            if (st.clip_a == OSM_CLIP_WALK || st.clip_a == OSM_CLIP_CARRY) saw_walk[i] = true;
            if (st.clip_a < 32u) clip_mask[i] |= (1u << st.clip_a);
        }
    }
    for (uint32_t i = 0; i < n; ++i) {
        npc::ActorDebugState st = {};
        sim.debugGetShipActor(90, i, st);
        if (st.role == npc::NpcRole::Officer || st.role == npc::NpcRole::Crew ||
            st.role == npc::NpcRole::Engineer || st.role == npc::NpcRole::Passenger) {
            ++non_patrol_total;
            if (max_dist[i] < 4.0f) ++stayed_early;
        }
    }
    CHECK(non_patrol_total >= 2u);
    CHECK(stayed_early * 2u >= non_patrol_total);

    // Phase 2: Advance another 105 s (120 s total) so normal crew finish realistic shifts and cycle spots & clips.
    for (int t = 0; t < 2100; ++t) {
        sim.tick(0.05f);
        for (uint32_t i = 0; i < n; ++i) {
            npc::ActorDebugState st = {};
            sim.debugGetShipActor(90, i, st);
            const float dx = st.px - start_x[i];
            const float dy = st.py - start_y[i];
            const float dist = std::sqrt(dx * dx + dy * dy);
            if (dist > max_dist[i]) max_dist[i] = dist;
            if (st.room_id != start_room[i]) moved_room[i] = true;
            if (st.clip_a == OSM_CLIP_WALK || st.clip_a == OSM_CLIP_CARRY) saw_walk[i] = true;
            if (st.clip_a < 32u) clip_mask[i] |= (1u << st.clip_a);
        }
    }

    uint32_t moved_count = 0;
    uint32_t cycled_clips_count = 0;
    uint32_t normal_role_moved = 0;
    for (uint32_t i = 0; i < n; ++i) {
        npc::ActorDebugState st = {};
        sim.debugGetShipActor(90, i, st);
        if (max_dist[i] >= 4.0f) {
            ++moved_count;
            if (st.role == npc::NpcRole::Officer || st.role == npc::NpcRole::Crew ||
                st.role == npc::NpcRole::Engineer || st.role == npc::NpcRole::Passenger) {
                ++normal_role_moved;
            }
        }
        // Count distinct non-walk/carry clips observed.
        uint32_t non_walk_mask = clip_mask[i] & ~((1u << OSM_CLIP_WALK) | (1u << OSM_CLIP_CARRY));
        uint32_t distinct_non_walk = 0;
        while (non_walk_mask) {
            distinct_non_walk += (non_walk_mask & 1u);
            non_walk_mask >>= 1u;
        }
        if (saw_walk[i] && distinct_non_walk >= 2u) {
            ++cycled_clips_count;
        }
    }
    CHECK(moved_count >= 4u);
    CHECK(normal_role_moved >= 1u);
    CHECK(cycled_clips_count >= 2u);

    // Ensure no two stationary actors are stacked on the exact same spot (< 0.5 ft).
    std::vector<npc::ActorDebugState> final_states(n);
    for (uint32_t i = 0; i < n; ++i) sim.debugGetShipActor(90, i, final_states[i]);
    for (uint32_t i = 0; i < n; ++i) {
        if (final_states[i].state == npc::NpcState::Walk || final_states[i].state == npc::NpcState::Carry) continue;
        for (uint32_t j = i + 1; j < n; ++j) {
            if (final_states[j].state == npc::NpcState::Walk || final_states[j].state == npc::NpcState::Carry) continue;
            if (final_states[i].room_id != final_states[j].room_id) continue;
            const float dx = final_states[i].px - final_states[j].px;
            const float dy = final_states[i].py - final_states[j].py;
            CHECK(std::sqrt(dx * dx + dy * dy) >= 0.5f);
        }
    }
}

void testShipFloorSnapLiftsRaisedPadAndHandlesInvertedDeck() {
    MockHostEnv env;
    env.reset();

    // 1. Raised deck pad: room bbox_min.z = 0.0, actual floor surface = 2.5 ft (+Z up).
    auto& sd = env.ships[91];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 2;
    sd.rooms.push_back(makeRoom(1, "Raised Pad Deck", -10, -10, 0, 10, 10, 12));
    sd.use_custom_floor_height = true;
    sd.custom_floor_height = 2.5f;
    sd.custom_floor_up[0] = 0.0f; sd.custom_floor_up[1] = 0.0f; sd.custom_floor_up[2] = 1.0f;

    float up_pos[3] = { 0.0f, 0.0f, 0.0f };
    CHECK(npc::ShipNav::snapToShipFloor(91, up_pos, sd.custom_floor_up, 2.0f, 4.5f));
    CHECK_NEAR(up_pos[2], 2.5f, 1e-4f);

    npc::ShipNav nav;
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    const auto* d = nav.getOrBuild(91, 930);
    CHECK(d != nullptr);
    sim.syncShip(91, *d, sd.state, {}, ids, npc::Density::Low, 0);
    CHECK(sim.shipActorCount(91) >= 1u);
    npc::ActorDebugState st = {};
    sim.debugGetShipActor(91, 0, st);
    CHECK_NEAR(st.pz, 2.5f, 1e-3f);

    // 2. Inverted gravity deck (-Z up): ceiling floor at z = 30.0 (signed projection along -Z = -30.0).
    auto& inv = env.ships[92];
    inv.use_custom_floor_height = true;
    inv.custom_floor_height = -30.0f;
    inv.custom_floor_up[0] = 0.0f; inv.custom_floor_up[1] = 0.0f; inv.custom_floor_up[2] = -1.0f;
    float inv_pos[3] = { 0.0f, 0.0f, 32.0f };
    CHECK(npc::ShipNav::snapToShipFloor(92, inv_pos, inv.custom_floor_up, 2.0f, 4.5f));
    CHECK_NEAR(inv_pos[2], 30.0f, 1e-4f);
}

void testLiftTeleportTransitAndTransporterTransitOnly() {
    MockHostEnv env;
    env.reset();

    auto& sd = env.ships[95];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 6;

    // Regular decks + transit-only Turbo Lift (room_type=9) + Teleportation Room (room_type=72).
    sd.rooms.push_back(makeRoom(1, "Bridge", -20, -20, 332, 20, 20, 350, 1, 0.0f, 0.0f, 1.0f));
    sd.rooms.push_back(makeRoom(2, "Top Deck", 100, 50, 133, 140, 90, 151, 1, 0.0f, 0.0f, 1.0f));
    sd.rooms.push_back(makeRoom(3, "Cupola", -20, -34, -74, 20, 6, -54, 1, 0.0f, 0.0f, -1.0f));
    OsmWalkRoom lift_room = makeRoom(10, "Turbo Lift", -4, -4, 332, 4, 4, 342, 1, 0.0f, 0.0f, 1.0f);
    lift_room.room_type = npc::kPartLift;
    sd.rooms.push_back(lift_room);
    OsmWalkRoom tp_room = makeRoom(20, "Teleportation Room", 140, 50, 133, 180, 90, 151, 1, 0.0f, 0.0f, 1.0f);
    tp_room.room_type = 72u;
    sd.rooms.push_back(tp_room);
    sd.rooms.push_back(makeRoom(4, "Cargo Bay", 180, 50, 133, 220, 90, 151, 1, 0.0f, 0.0f, 1.0f));

    // Preview-style non-collinear teleporting lift stop edges (from_room=10 lift, to_room=deck).
    sd.edges.push_back(makeEdge(1, OSM_EDGE_LIFT, 10, 1, 0, 0, 332, 4, 2, 332, true, false, 10, 0, 0.0f, 0.0f, 1.0f));
    sd.edges.push_back(makeEdge(2, OSM_EDGE_LIFT, 10, 2, 120, 70, 133, 120, 72, 133, true, false, 10, 1, 0.0f, 0.0f, 1.0f));
    sd.edges.push_back(makeEdge(3, OSM_EDGE_LIFT, 10, 3, 0, -14, -54, 0, -10, -54, true, false, 10, 2, 0.0f, 0.0f, -1.0f));
    // Doors bridging Top Deck -> Teleportation Room -> Cargo Bay (walk-through transit allowed).
    sd.edges.push_back(makeEdge(4, OSM_EDGE_DOOR, 2, 20, 140, 70, 133, 142, 70, 133));
    sd.edges.push_back(makeEdge(5, OSM_EDGE_DOOR, 20, 4, 180, 70, 133, 182, 70, 133));

    sd.spots.push_back(makeSpot(1, OSM_SPOT_WORK, 1, 4, 2, 332));
    sd.spots.push_back(makeSpot(2, OSM_SPOT_WORK, 2, 118, 70, 133));
    sd.spots.push_back(makeSpot(3, OSM_SPOT_WORK, 3, 0, -10, -54));
    sd.spots.push_back(makeSpot(4, OSM_SPOT_WORK, 10, 0, 0, 332));
    sd.spots.push_back(makeSpot(5, OSM_SPOT_WORK, 20, 160, 70, 133));

    npc::ShipNav nav;
    const auto* d = nav.getOrBuild(95, 950);
    CHECK(d != nullptr);
    CHECK(!npc::ShipNav::roomAllowsAmbient(*d, 10u));
    CHECK(!npc::ShipNav::roomAllowsAmbient(*d, 20u));
    CHECK(npc::ShipNav::roomAllowsAmbient(*d, 1u));
    CHECK(npc::ShipNav::roomAllowsAmbient(*d, 2u));
    CHECK(npc::ShipNav::roomAllowsAmbient(*d, 3u));
    const auto tp_it = d->room_index_by_id.find(20u);
    CHECK(tp_it != d->room_index_by_id.end() && d->rooms[tp_it->second].room_class == npc::RoomClass::Transporter);

    // Bridge -> Cupola connects via virtual direct lift link, NEVER entering room 10, with LiftEnter/LiftExit & -Z up.
    const float bridge_p[3] = { 0.0f, 0.0f, 332.0f };
    const float cupola_p[3] = { 0.0f, -12.0f, -54.0f };
    const float top_p[3] = { 120.0f, 70.0f, 133.0f };
    const float cargo_p[3] = { 200.0f, 70.0f, 133.0f };
    std::vector<npc::ShipWaypoint> p_bc;
    CHECK(npc::ShipNav::findPath(*d, 1u, bridge_p, 3u, cupola_p, p_bc, true));
    bool saw_enter = false, saw_exit = false, visited_lift = false, saw_neg_up = false;
    for (const auto& wp : p_bc) {
        if (wp.room_id == 10u) visited_lift = true;
        if (wp.transit_kind == 1u) saw_enter = true;
        if (wp.transit_kind == 2u) {
            saw_exit = true;
            if (wp.gravity_up[2] < -0.9f) saw_neg_up = true;
        }
    }
    CHECK(!visited_lift);
    CHECK(saw_enter);
    CHECK(saw_exit);
    CHECK(saw_neg_up);

    // Cupola -> Top Deck restores +Z up.
    std::vector<npc::ShipWaypoint> p_ct;
    CHECK(npc::ShipNav::findPath(*d, 3u, cupola_p, 2u, top_p, p_ct, true));
    bool saw_pos_up = false;
    for (const auto& wp : p_ct) {
        CHECK(wp.room_id != 10u);
        if (wp.transit_kind == 2u && wp.gravity_up[2] > 0.9f) saw_pos_up = true;
    }
    CHECK(saw_pos_up);

    // Top Deck -> Cargo Bay can pass *through* transit-only Teleportation Room (20).
    std::vector<npc::ShipWaypoint> p_tc;
    CHECK(npc::ShipNav::findPath(*d, 2u, top_p, 4u, cargo_p, p_tc, true));
    bool passed_tp = false;
    for (const auto& wp : p_tc) {
        if (wp.room_id == 20u) passed_tp = true;
    }
    CHECK(passed_tp);

    // Zero NPCs spawn inside lift room (10) or transporter room (20).
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    sim.syncShip(95, *d, sd.state, {}, ids, npc::Density::High, 0);
    const uint32_t count = sim.shipActorCount(95);
    CHECK(count >= 2u);
    for (uint32_t i = 0; i < count; ++i) {
        npc::ActorDebugState st = {};
        CHECK(sim.debugGetShipActor(95, i, st));
        CHECK(st.room_id != 10u);
        CHECK(st.room_id != 20u);
    }

    // Commute Bridge -> Cupola: verify WaitingAtVestibule -> InTransitHidden (omitted from instances) -> Cupola (-Z up),
    // with ZERO mid-hull flying (no z in (0, 300)).
    sim.debugPlaceShipActorInRoom(95, 0, 1u, 4.0f, 2.0f, 332.0f);
    npc::ActorDebugState st0 = {};
    CHECK(sim.debugGetShipActor(95, 0, st0));
    sim.applyShipOrder(95, st0.slot_idx, npc::ShipOrder::ClearRoom, 1u);
    bool saw_wait = false, saw_hidden = false, saw_omitted = false, saw_mid_hull = false, arrived_cupola = false;
    for (int t = 0; t < 240; ++t) {
        sim.tick(0.05f);
        npc::ActorDebugState st = {};
        sim.debugGetShipActor(95, 0, st);
        if (st.lift_phase == 1u) saw_wait = true;
        if (st.lift_phase == 2u) {
            saw_hidden = true;
            std::vector<OsmActorInstance> insts;
            sim.buildShipInstances(95, insts);
            bool present = false;
            for (const auto& inst : insts) {
                if (inst.actor_id == st.actor_id) present = true;
            }
            if (!present) saw_omitted = true;
        } else {
            if (st.pz > 0.0f && st.pz < 300.0f && st.room_id != 2u && st.room_id != 4u) saw_mid_hull = true;
        }
        if (st.room_id == 3u && st.uz < -0.9f) {
            arrived_cupola = true;
            break;
        }
    }
    CHECK(saw_wait);
    CHECK(saw_hidden);
    CHECK(saw_omitted);
    CHECK(!saw_mid_hull);
    CHECK(arrived_cupola);

    // Player standing right at Bridge lift doorway staring at a non-evac commuting NPC:
    // NPC must NOT vanish (never enters lift_phase == 2) and cancels cross-deck trip locally.
    auto& watch_sd = env.ships[96];
    watch_sd.state = sd.state;
    watch_sd.rooms = sd.rooms;
    watch_sd.edges = sd.edges;
    watch_sd.spots.clear();
    watch_sd.spots.push_back(makeSpot(1, OSM_SPOT_WORK, 1, -12, -12, 332));
    watch_sd.spots.push_back(makeSpot(2, OSM_SPOT_WORK, 3, 0, -10, -54));
    const auto* wd = nav.getOrBuild(96, 960);
    CHECK(wd != nullptr);
    npc::CrowdSim wsim;
    wsim.syncShip(96, *wd, watch_sd.state, {}, ids, npc::Density::Low, 0);
    CHECK(wsim.shipActorCount(96) >= 1u);
    OsmPlayerView pv = {};
    pv.size = sizeof(pv);
    pv.parent_kind = OSM_FRAME_SHIP;
    pv.parent_handle = 96;
    pv.pos[0] = 4.0f; pv.pos[1] = -4.0f; pv.pos[2] = 332.0f;
    pv.eye[0] = 4.0f; pv.eye[1] = -4.0f; pv.eye[2] = 337.5f;
    pv.look[0] = 0.0f; pv.look[1] = 1.0f; pv.look[2] = 0.0f;
    wsim.setPlayerView(pv);

    // Pick a patrolling actor (Security/ServiceDroid) or tick until an actor attempts Bridge->Cupola lift.
    uint32_t watch_idx = 0u;
    for (uint32_t i = 0; i < wsim.shipActorCount(96); ++i) {
        npc::ActorDebugState st = {};
        wsim.debugGetShipActor(96, i, st);
        if (st.role == npc::NpcRole::Security || st.role == npc::NpcRole::ServiceDroid) {
            watch_idx = i;
            break;
        }
    }
    bool ever_vanished = false;
    bool canceled_to_local = false;
    wsim.debugPlaceShipActorInRoom(96, watch_idx, 1u, 4.0f, 2.0f, 332.0f);
    for (int t = 0; t < 1600; ++t) {
        wsim.tick(0.05f);
        npc::ActorDebugState st = {};
        wsim.debugGetShipActor(96, watch_idx, st);
        if (st.lift_phase == 2u) ever_vanished = true;
        if (st.room_id == 1u && st.target_room_id == 1u && t > 20) canceled_to_local = true;
    }
    CHECK(!ever_vanished);
    CHECK(canceled_to_local);
}

void testNonConvexRoomGridAvoidsHolePillarRoofNoGhostFlyAndSkipsCrewStations() {
    MockHostEnv env;
    env.reset();

    // A. Bridge-like triangular deck with central solid turbolift pillar [-10..10, -6..11]
    //    and a disconnected roof at z=345.1 above the pillar (must NOT be walkable).
    auto& br = env.ships[97];
    br.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    br.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    br.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    br.state.crew_capacity = 4;
    br.rooms.push_back(makeRoom(239, "Bridge", -52, -28, 332, 52, 60, 352));
    auto inBridgeFloor = [](float x, float y) -> bool {
        if (y < -28.0f || y > 60.0f) return false;
        const float half_w = 50.0f * (1.0f - (y + 28.0f) / 90.0f);
        if (std::fabs(x) > half_w) return false;
        if (x >= -10.0f && x <= 10.0f && y >= -6.0f && y <= 11.0f) return false;
        return true;
    };
    br.custom_floor_fn = [inBridgeFloor](const float at[3], const float*, OsmFloorSample& out) -> bool {
        if (at[0] >= -10.0f && at[0] <= 10.0f && at[1] >= -6.0f && at[1] <= 11.0f) {
            if (at[2] >= 344.0f) {
                out.size = sizeof(OsmFloorSample);
                out.has_floor = 1;
                out.floor_z = 345.1f;
                out.ceiling_z = 352.0f;
                out.normal[2] = 1.0f;
                out.room_id = 239u;
                out.in_gravity_well = 1;
                return true;
            }
            return false;
        }
        if (!inBridgeFloor(at[0], at[1])) return false;
        out.size = sizeof(OsmFloorSample);
        out.has_floor = 1;
        out.floor_z = 332.0f;
        out.ceiling_z = 352.0f;
        out.normal[2] = 1.0f;
        out.room_id = 239u;
        out.in_gravity_well = 1;
        return true;
    };
    br.spots.push_back(makeSpot(1, npc::kSpotWork, 239, 0.0f, -18.0f, 332.0f));
    br.spots.push_back(makeSpot(2, npc::kSpotWork, 239, 0.0f, 24.0f, 332.0f));
    // Crew station (kSpotStation) and occupied spot: must NEVER be claimed or targeted by ambient NPCs!
    br.spots.push_back(makeSpot(3, npc::kSpotStation, 239, -18.0f, -18.0f, 332.0f));
    OsmWalkSpot occ = makeSpot(4, npc::kSpotWork, 239, 18.0f, -18.0f, 332.0f);
    occ.occupied = 1u;
    br.spots.push_back(occ);

    npc::ShipNav nav;
    const auto* bd = nav.getOrBuild(97, 970);
    CHECK(bd != nullptr);
    const float b_start[3] = { 0.0f, -18.0f, 332.0f };
    const float b_goal[3] = { 0.0f, 24.0f, 332.0f };
    std::vector<npc::ShipWaypoint> b_path;
    CHECK(npc::ShipNav::findPath(*bd, 239u, b_start, 239u, b_goal, b_path, true));
    CHECK(b_path.size() >= 2u); // Must route around pillar, not a single straight line!
    for (const auto& wp : b_path) {
        CHECK_NEAR(wp.pos[2], 332.0f, 0.5f);
        CHECK(!(wp.pos[0] > -9.5f && wp.pos[0] < 9.5f && wp.pos[1] > -5.5f && wp.pos[1] < 10.5f));
    }

    // Also confirm NPCs spawned on Bridge never land on pillar/roof/occupied/crew station.
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    sim.syncShip(97, *bd, br.state, {}, ids, npc::Density::High, 0);
    CHECK(sim.shipActorCount(97) >= 2u);
    for (uint32_t i = 0; i < sim.shipActorCount(97); ++i) {
        npc::ActorDebugState st = {};
        sim.debugGetShipActor(97, i, st);
        CHECK_NEAR(st.pz, 332.0f, 0.5f);
        CHECK(inBridgeFloor(st.px, st.py));
        // Never sitting/working right on kSpotStation (-18,-18) or occupied spot (18,-18).
        const float d_stat = std::hypot(st.px + 18.0f, st.py + 18.0f);
        const float d_occ = std::hypot(st.px - 18.0f, st.py + 18.0f);
        CHECK(d_stat >= 1.5f);
        CHECK(d_occ >= 1.5f);
    }

    // B. Top-Deck-like hollow ring: 145 <= r <= 190 at z=133 (291-ft solid center hole).
    auto& td = env.ships[98];
    td.state = br.state;
    td.rooms.push_back(makeRoom(365, "Top Deck", -195, -195, 133, 195, 195, 151));
    td.custom_floor_fn = [](const float at[3], const float*, OsmFloorSample& out) -> bool {
        const float r = std::hypot(at[0], at[1]);
        if (r < 145.0f || r > 190.0f) return false;
        out.size = sizeof(OsmFloorSample);
        out.has_floor = 1;
        out.floor_z = 132.9f;
        out.ceiling_z = 151.0f;
        out.normal[2] = 1.0f;
        out.room_id = 365u;
        out.in_gravity_well = 1;
        return true;
    };
    const auto* tdd = nav.getOrBuild(98, 980);
    CHECK(tdd != nullptr);
    const float ring_s[3] = { 165.0f, 0.0f, 132.9f };
    const float ring_g[3] = { -165.0f, 0.0f, 132.9f };
    std::vector<npc::ShipWaypoint> r_path;
    CHECK(npc::ShipNav::findPath(*tdd, 365u, ring_s, 365u, ring_g, r_path, true));
    CHECK(r_path.size() >= 3u);
    for (const auto& wp : r_path) {
        const float r = std::hypot(wp.pos[0], wp.pos[1]);
        CHECK(r >= 140.0f && r <= 195.0f);
    }
    for (uint32_t s = 0; s < 16u; ++s) {
        float picked[3] = {};
        CHECK(npc::ShipNav::pickWalkablePointInRoom(*tdd, 365u, s * 73u + 11u, nullptr, 0.0f, picked));
        CHECK(std::hypot(picked[0], picked[1]) >= 145.0f);
    }

    // Also confirm intermediate Bridge waypoints stay clear of wall-adjacent cells (wall_dist >= 2).
    const auto* bgrid = npc::ShipNav::ensureRoomGrid(*bd, 0u);
    CHECK(bgrid != nullptr && bgrid->has_floor_data);
    for (size_t wi = 0; wi + 1 < b_path.size(); ++wi) {
        const auto& wp = b_path[wi];
        const int32_t gx = static_cast<int32_t>(std::floor((wp.pos[0] - bgrid->origin_u) / bgrid->cell_size));
        const int32_t gy = static_cast<int32_t>(std::floor((wp.pos[1] - bgrid->origin_v) / bgrid->cell_size));
        CHECK(gx >= 0 && gy >= 0 && gx < bgrid->width && gy < bgrid->height);
        CHECK(bgrid->wall_dist[static_cast<size_t>(gy * bgrid->width + gx)] >= 2u);
    }

    // C. No 3D ghost-flying when a flat-floor target differs by 2.0 ft in Z.
    auto& fl = env.ships[99];
    fl.state = br.state;
    fl.rooms.push_back(makeRoom(1, "Flat Deck", -20, -20, 0, 20, 20, 12));
    fl.use_custom_floor_height = true;
    fl.custom_floor_height = 0.0f;
    fl.custom_floor_up[0] = 0.0f; fl.custom_floor_up[1] = 0.0f; fl.custom_floor_up[2] = 1.0f;
    const auto* fld = nav.getOrBuild(99, 990);
    npc::CrowdSim fsim;
    fsim.syncShip(99, *fld, fl.state, {}, ids, npc::Density::Low, 0);
    fsim.debugPlaceShipActor(99, 0u, 0.0f, 0.0f, 0.0f, 10.0f, 0.0f, 2.0f);
    for (int t = 0; t < 40; ++t) {
        fsim.tick(0.05f);
        npc::ActorDebugState st = {};
        fsim.debugGetShipActor(99, 0u, st);
        CHECK(std::fabs(st.pz) < 0.1f);
    }

    // D. Stride-locked 60 Hz phase progression (~1.05..1.15 cycles/s walk on 4.2 ft stride, ~0.26 idle)
    //    and smooth rate-limited turning (no instant 90/180 deg facing snap).
    {
        npc::CrowdSim psim;
        psim.syncShip(99, *fld, fl.state, {}, ids, npc::Density::Low, 0);
        OsmPlayerView pv = {};
        pv.parent_kind = OSM_FRAME_SHIP;
        pv.parent_handle = 99;
        pv.pos[0] = 0.0f; pv.pos[1] = 12.0f; pv.pos[2] = 0.0f;
        psim.setPlayerView(pv);
        psim.debugPlaceShipActor(99, 0u, -10.0f, 0.0f, 0.0f, 15.0f, 0.0f, 0.0f);
        std::vector<OsmActorInstance> b0, b1, b_prev, b_cur;
        psim.buildShipInstances(99, b0);
        CHECK(!b0.empty());
        const float p0 = b0[0].phase_a;
        const float f0x = b0[0].xform[1], f0y = b0[0].xform[5], f0z = b0[0].xform[9];
        psim.tick(1.0f / 60.0f);
        psim.buildShipInstances(99, b1);
        const float dp1 = std::fmod(b1[0].phase_a - p0 + 1.0f, 1.0f);
        CHECK(dp1 > 0.012f && dp1 < 0.025f); // stride-matched step on very first 60 Hz frame!
        // Facing must NOT snap immediately to (+1, 0, 0) on a single 60 Hz frame.
        const float f1x = b1[0].xform[1], f1y = b1[0].xform[5], f1z = b1[0].xform[9];
        const float dot01 = std::max(-1.0f, std::min(1.0f, f0x * f1x + f0y * f1y + f0z * f1z));
        CHECK(std::acos(dot01) <= 0.12f);

        float walk_rate = dp1;
        b_prev = b1;
        for (int f = 1; f < 60; ++f) {
            psim.tick(1.0f / 60.0f);
            psim.buildShipInstances(99, b_cur);
            walk_rate += std::fmod(b_cur[0].phase_a - b_prev[0].phase_a + 1.0f, 1.0f);
            const float px = b_prev[0].xform[1], py = b_prev[0].xform[5], pz = b_prev[0].xform[9];
            const float cx = b_cur[0].xform[1], cy = b_cur[0].xform[5], cz = b_cur[0].xform[9];
            const float step_dot = std::max(-1.0f, std::min(1.0f, px * cx + py * cy + pz * cz));
            CHECK(std::acos(step_dot) <= 0.12f);
            b_prev = b_cur;
        }
        CHECK(walk_rate > 0.85f && walk_rate < 1.30f); // stride-locked (~1.09 cycles/s at ~4.6 ft/s)
        // After 1 s walking toward +X, facing must have smoothly converged toward (+1, 0, 0).
        CHECK(b_prev[0].xform[1] > 0.95f);

        // Idle actor advances near 0.26 cycles/s.
        npc::CrowdSim isim;
        isim.syncShip(99, *fld, fl.state, {}, ids, npc::Density::Low, 0);
        isim.setPlayerView(pv);
        std::vector<OsmActorInstance> ib0, ib60;
        isim.buildShipInstances(99, ib0);
        if (!ib0.empty() && ib0[0].clip_a == OSM_CLIP_IDLE) {
            const float ip0 = ib0[0].phase_a;
            for (int f = 0; f < 60; ++f) isim.tick(1.0f / 60.0f);
            isim.buildShipInstances(99, ib60);
            const float idle_rate = std::fmod(ib60[0].phase_a - ip0 + 1.0f, 1.0f);
            CHECK(idle_rate > 0.18f && idle_rate < 0.34f);
        }
    }
}

void testHiddenLiftActorDoesNotShiftOutfitsOrIds() {
    MockHostEnv env;
    env.reset();

    auto& sd = env.ships[100];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 8;
    sd.rooms.push_back(makeRoom(1, "Bridge", -20, -20, 332, 20, 20, 350, 1, 0.0f, 0.0f, 1.0f));
    sd.rooms.push_back(makeRoom(2, "Cupola", -20, -20, -70, 20, 20, -52, 1, 0.0f, 0.0f, -1.0f));
    OsmWalkRoom lift_r = makeRoom(10, "Turbo Lift", -4, -4, 332, 4, 4, 342);
    lift_r.room_type = npc::kPartLift;
    sd.rooms.push_back(lift_r);
    sd.edges.push_back(makeEdge(1, OSM_EDGE_LIFT, 10, 1, 0, 0, 332, 4, 2, 332, true, false, 10, 0, 0, 0, 1));
    sd.edges.push_back(makeEdge(2, OSM_EDGE_LIFT, 10, 2, 0, 0, -52, 4, 2, -52, true, false, 10, 1, 0, 0, -1));

    npc::ShipNav nav;
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    const auto* d = nav.getOrBuild(100, 1000);
    sim.syncShip(100, *d, sd.state, {}, ids, npc::Density::High, 0);
    const uint32_t n = sim.shipActorCount(100);
    CHECK(n >= 4u);

    std::vector<npc::ActorDebugState> before(n);
    for (uint32_t i = 0; i < n; ++i) sim.debugGetShipActor(100, i, before[i]);

    // Send actor 0 into the lift until lift_phase == 2 (omitted from buildShipInstances).
    sim.debugPlaceShipActorInRoom(100, 0u, 1u, 4.0f, 2.0f, 332.0f);
    sim.applyShipOrder(100, before[0].slot_idx, npc::ShipOrder::ClearRoom, 1u);
    bool verified = false;
    for (int t = 0; t < 160; ++t) {
        sim.tick(0.05f);
        npc::ActorDebugState st0 = {};
        sim.debugGetShipActor(100, 0u, st0);
        if (st0.lift_phase != 2u) continue;
        std::vector<OsmActorInstance> insts;
        sim.buildShipInstances(100, insts);
        CHECK(insts.size() == n - 1u);
        for (size_t i = 0; i < insts.size(); ++i) {
            npc::ActorDebugState by_id = {};
            CHECK(sim.debugGetShipActorById(100, insts[i].actor_id, by_id));
            CHECK(by_id.actor_id == before[i + 1].actor_id);
            CHECK(by_id.slot_idx == before[i + 1].slot_idx);
            CHECK(by_id.outfit == before[i + 1].outfit);
            CHECK(by_id.role == before[i + 1].role);
        }
        verified = true;
        break;
    }
    CHECK(verified);
}

void testNestedTransporterRoomDoesNotPoisonOuterRing() {
    MockHostEnv env;
    env.reset();

    auto& sd = env.ships[101];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 15;

    // Reproduce Stalwart Defender geometry:
    // - Bridge (239) at z=332..384.5
    // - Top Deck (365) ring promenade at z=132.9..163.4 whose AABB encloses Teleportation Room (370)
    // - Teleportation Room (370) nested in the center hole at [-34..34, -29..29, 131.9..177.8]
    //   holding a StationTransporter (kind == OSM_STATION_TRANSPORTER) at (0, 0, 132.9).
    sd.rooms.push_back(makeRoom(239, "Bridge", -52, -28, 332, 52, 60, 384.5f));
    sd.rooms.push_back(makeRoom(365, "Top Deck", -189, -189, 132.9f, 189, 189, 163.4f));
    sd.rooms.push_back(makeRoom(370, "Teleportation Room", -34, -29, 131.9f, 34, 29, 177.8f));

    OsmStation tp = {};
    tp.kind = OSM_STATION_TRANSPORTER;
    tp.at[0] = 0.0f; tp.at[1] = 0.0f; tp.at[2] = 132.9f;
    sd.stations.push_back(tp);

    // Put spots on Bridge & Top Deck (and a transporter spot in room 370).
    sd.spots.push_back(makeSpot(1, OSM_SPOT_BERTH, 239, -12, 10, 332));
    sd.spots.push_back(makeSpot(2, OSM_SPOT_BERTH, 239, 12, 10, 332));
    sd.spots.push_back(makeSpot(3, OSM_SPOT_WORK, 365, -80, 0, 132.9f));
    sd.spots.push_back(makeSpot(4, OSM_SPOT_WORK, 365, 80, 0, 132.9f));
    sd.spots.push_back(makeSpot(5, OSM_SPOT_STATION, 370, 0, 0, 132.9f));

    npc::ShipNav nav;
    const auto* d = nav.getOrBuild(101, 1010);
    CHECK(d != nullptr);
    CHECK(npc::ShipNav::roomAllowsAmbient(*d, 239u));
    CHECK(npc::ShipNav::roomAllowsAmbient(*d, 365u)); // Top Deck must NOT be flagged as transporter room!
    CHECK(!npc::ShipNav::roomAllowsAmbient(*d, 370u)); // Teleportation Room stays transit-only.

    // Verify CrowdSim spawns crew on BOTH Bridge and Top Deck.
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    sim.syncShip(101, *d, sd.state, {}, ids, npc::Density::High, 0);
    uint32_t bridge_n = 0, top_deck_n = 0, tp_n = 0;
    for (uint32_t i = 0; i < sim.shipActorCount(101); ++i) {
        npc::ActorDebugState st = {};
        CHECK(sim.debugGetShipActor(101, i, st));
        if (st.room_id == 239u) ++bridge_n;
        else if (st.room_id == 365u) ++top_deck_n;
        else if (st.room_id == 370u) ++tp_n;
    }
    CHECK(bridge_n >= 1u);
    CHECK(top_deck_n >= 1u);
    CHECK(tp_n == 0u);
}

void testPersonalSpaceSeparatesCrowdedNpcs() {
    MockHostEnv env;
    env.reset();

    auto& sd = env.ships[102];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 12;
    sd.rooms.push_back(makeRoom(1, "Lounge", 0, 0, 0, 36, 36, 12));
    sd.spots.push_back(makeSpot(1, OSM_SPOT_WORK, 1, 18, 18, 0));

    npc::ShipNav nav;
    const auto* d = nav.getOrBuild(102, 1020);
    CHECK(d != nullptr);

    npc::IdentityStore ids;
    npc::CrowdSim sim;
    sim.syncShip(102, *d, sd.state, {}, ids, npc::Density::High, 0);
    const uint32_t n = sim.shipActorCount(102);
    CHECK(n >= 2u);

    // Place actor 0 and actor 1 almost on top of each other inside the room.
    sim.debugPlaceShipActorInRoom(102, 0u, 1u, 18.0f, 18.0f, 0.0f);
    sim.debugPlaceShipActorInRoom(102, 1u, 1u, 18.15f, 18.10f, 0.0f);

    for (int t = 0; t < 80; ++t) {
        sim.tick(0.05f);
    }

    npc::ActorDebugState a0 = {}, a1 = {};
    CHECK(sim.debugGetShipActor(102, 0u, a0));
    CHECK(sim.debugGetShipActor(102, 1u, a1));
    const float dx = a0.px - a1.px;
    const float dy = a0.py - a1.py;
    const float dz = a0.pz - a1.pz;
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    CHECK(dist >= 2.2f);
    CHECK(a0.px >= 0.0f && a0.px <= 36.0f && a0.py >= 0.0f && a0.py <= 36.0f);
    CHECK(a1.px >= 0.0f && a1.px <= 36.0f && a1.py >= 0.0f && a1.py <= 36.0f);
}

void testLateShipAndBuildingNavRebuild() {
    MockHostEnv env;
    env.reset();

    // 1. Late ship nav: empty on looks 1 & 2 (t=0.0, t=1.0), rooms appear before t=2.0.
    auto& sd = env.ships[103];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 8;

    npc::ShipNav nav;
    const auto* d0 = nav.getOrBuild(103, 1030, false, nullptr, 0.0);
    CHECK(d0 != nullptr && d0->rooms.empty());
    const uint32_t rev0 = d0 ? d0->revision : 0u;

    const auto* d1 = nav.getOrBuild(103, 1030, false, nullptr, 1.0);
    CHECK(d1 != nullptr && d1->rooms.empty());

    // Rooms arrive mid-second; call at t=1.4 is throttled (<1.0s since t=1.0), call at t=2.0 rebuilds.
    sd.rooms.push_back(makeRoom(1, "Bridge", -12, -12, 0, 12, 12, 10));
    sd.rooms.push_back(makeRoom(2, "Engineering", 12, -12, 0, 36, 12, 10));
    sd.edges.push_back(makeEdge(1, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 1, 2, 12, 0, 0, 13, 0, 0));
    sd.spots.push_back(makeSpot(1, OSM_SPOT_BERTH, 1, 0, 0, 0));
    sd.spots.push_back(makeSpot(2, OSM_SPOT_WORK, 2, 24, 0, 0));

    const auto* d_throttled = nav.getOrBuild(103, 1030, false, nullptr, 1.4);
    CHECK(d_throttled != nullptr && d_throttled->rooms.empty());

    const auto* d2 = nav.getOrBuild(103, 1030, false, nullptr, 2.0);
    CHECK(d2 != nullptr);
    CHECK(d2->rooms.size() == 2u);
    CHECK(d2->revision > rev0);

    // 2. OldPlan synthesized -> real rooms rebuild preserves actors in place and doesn't trim in view.
    auto& s104 = env.ships[104];
    s104.state = sd.state;
    s104.state.crew_capacity = 6;
    s104.use_old_plan_floors = true;
    s104.old_plan_min[0] = -16.0f; s104.old_plan_min[1] = -16.0f;
    s104.old_plan_max[0] =  16.0f; s104.old_plan_max[1] =  16.0f;
    s104.old_plan_floor_z = 0.0f;
    s104.old_plan_ceil_z = 10.0f;
    const float bounds_hint[6] = { -16.0f, -16.0f, 0.0f, 16.0f, 16.0f, 10.0f };

    const auto* synth = nav.getOrBuild(104, 1040, false, bounds_hint, 0.0);
    CHECK(synth != nullptr && synth->is_old_plan && !synth->rooms.empty());

    npc::IdentityStore ids;
    npc::CrowdSim sim;
    OsmPlayerView pv = {};
    pv.size = sizeof(pv);
    pv.parent_kind = OSM_FRAME_SHIP;
    pv.parent_handle = 104u;
    pv.pos[0] = 0.0f; pv.pos[1] = 0.0f; pv.pos[2] = 0.0f;
    pv.look[0] = 0.0f; pv.look[1] = 1.0f; pv.look[2] = 0.0f;
    sim.setPlayerView(pv);

    sim.syncShip(104, *synth, s104.state, {}, ids, npc::Density::High, 0);
    const uint32_t before_count = sim.shipActorCount(104);
    CHECK(before_count >= 2u);
    sim.debugPlaceShipActorInRoom(104, 0u, synth->rooms[0].room_id, 2.0f, 5.0f, 0.0f);
    npc::ActorDebugState before_a0 = {};
    CHECK(sim.debugGetShipActor(104, 0u, before_a0));

    // Real rooms now arrive covering (2, 5, 0) in room 10, and crew capacity shrinks to 1 while actor 0 is in view.
    s104.rooms.push_back(makeRoom(10, "Main Deck", -16, -16, 0, 16, 16, 10));
    s104.spots.push_back(makeSpot(1, OSM_SPOT_WORK, 10, 0, 4, 0));
    s104.state.crew_capacity = 1;
    const auto* real_nav = nav.getOrBuild(104, 1040, false, bounds_hint, 1.5);
    CHECK(real_nav != nullptr && !real_nav->is_old_plan && real_nav->rooms.size() == 1u);

    sim.syncShip(104, *real_nav, s104.state, {}, ids, npc::Density::Low, 0);
    // Late rebuild must NOT trim actors in view, and actor 0 keeps position + updates room_id to 10.
    CHECK(sim.shipActorCount(104) == before_count);
    npc::ActorDebugState after_a0 = {};
    CHECK(sim.debugGetShipActor(104, 0u, after_a0));
    CHECK(after_a0.actor_id == before_a0.actor_id);
    CHECK(after_a0.room_id == 10u);
    CHECK_NEAR(after_a0.px, 2.0f, 0.05f);
    CHECK_NEAR(after_a0.py, 5.0f, 0.05f);

    // 3. Late building interior nav: rooms appear on the 3rd look (t=2.0), throttled inside 1s.
    npc::CityNav cnav;
    CHECK(cnav.getOrBuildInteriorNav(77u, 0.0) == nullptr);
    CHECK(cnav.getOrBuildInteriorNav(77u, 1.0) == nullptr);

    env.world.bld_rooms[77u].push_back(makeRoom(1, "Lobby", -12, -12, 0, 12, 12, 10));
    env.world.bld_rooms[77u].push_back(makeRoom(2, "Backroom", 12, -12, 0, 28, 12, 10));
    // Throttled inside 1s window since t=1.0:
    CHECK(cnav.getOrBuildInteriorNav(77u, 1.5) == nullptr);
    // 3rd look at t=2.0 builds cleanly:
    const auto* bnav = cnav.getOrBuildInteriorNav(77u, 2.0);
    CHECK(bnav != nullptr);
    CHECK(bnav->rooms.size() == 2u);
    const uint32_t brev = bnav ? bnav->revision : 0u;
    // Later edge + spot addition triggers clean rebuild after 1s:
    env.world.bld_edges[77u].push_back(makeEdge(1, static_cast<uint32_t>(npc::WalkEdgeKind::Door), 1, 2, 12, 0, 0, 13, 0, 0));
    env.world.bld_spots[77u].push_back(makeSpot(1, OSM_SPOT_WORK, 1, 0, 0, 0));
    const auto* bnav2 = cnav.getOrBuildInteriorNav(77u, 3.1);
    CHECK(bnav2 != nullptr);
    CHECK(bnav2->revision > brev);
    CHECK(bnav2->edges.size() == 1u);
}

void testBudgetedRoomGridAndSpawnReadiness() {
    MockHostEnv env;
    env.reset();

    auto& sd = env.ships[105];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 9;
    sd.use_custom_floor_height = true;
    sd.custom_floor_height = 0.0f;

    // Three 20x20 rooms at increasing distances from focus (0, 0, 0).
    sd.rooms.push_back(makeRoom(1, "Near Hall",   -10, -10, 0,  10, 10, 10));
    sd.rooms.push_back(makeRoom(2, "Mid Hall",     50, -10, 0,  70, 10, 10));
    sd.rooms.push_back(makeRoom(3, "Far Hall",    130, -10, 0, 150, 10, 10));
    sd.spots.push_back(makeSpot(1, OSM_SPOT_WORK, 1,   0, 0, 0));
    sd.spots.push_back(makeSpot(2, OSM_SPOT_WORK, 2,  60, 0, 0));
    sd.spots.push_back(makeSpot(3, OSM_SPOT_WORK, 3, 140, 0, 0));

    npc::ShipNav nav;
    nav.setBudgetedGrids(true);
    const auto* d = nav.getOrBuild(105, 1050, false, nullptr, 0.0);
    CHECK(d != nullptr && d->budgeted_grids);
    CHECK(!npc::ShipNav::isRoomGridReady(*d, 1u));
    CHECK(!npc::ShipNav::isRoomGridReady(*d, 2u));
    CHECK(!npc::ShipNav::isRoomGridReady(*d, 3u));

    npc::IdentityStore ids;
    npc::CrowdSim sim;
    // Before any grid is ready, no actors may spawn.
    sim.syncShip(105, *d, sd.state, {}, ids, npc::Density::High, 0);
    CHECK(sim.shipActorCount(105) == 0u);

    const float focus[3] = { 0.0f, 0.0f, 0.0f };
    // Advance small budgets (~10 floor samples per step) until nearest room (1) becomes ready; room 3 stays unready.
    for (int step = 0; step < 64 && !npc::ShipNav::isRoomGridReady(*d, 1u); ++step) {
        npc::WorkBudget b = npc::WorkBudget::units(600);
        npc::ShipNav::advanceRoomGrids(*d, focus, b);
    }
    CHECK(npc::ShipNav::isRoomGridReady(*d, 1u));
    CHECK(!npc::ShipNav::isRoomGridReady(*d, 3u));

    // Syncing now must spawn actors ONLY in ready rooms (room 1, never unready room 3).
    sim.syncShip(105, *d, sd.state, {}, ids, npc::Density::High, 0);
    CHECK(sim.shipActorCount(105) >= 1u);
    for (uint32_t i = 0; i < sim.shipActorCount(105); ++i) {
        npc::ActorDebugState st = {};
        CHECK(sim.debugGetShipActor(105, i, st));
        CHECK(npc::ShipNav::isRoomGridReady(*d, st.room_id));
        CHECK(st.room_id != 3u);
    }

    // Finish remaining room grids, then full crew spawns.
    for (int step = 0; step < 256; ++step) {
        npc::WorkBudget b = npc::WorkBudget::units(1200);
        if (npc::ShipNav::advanceRoomGrids(*d, focus, b)) break;
    }
    CHECK(npc::ShipNav::isRoomGridReady(*d, 2u));
    CHECK(npc::ShipNav::isRoomGridReady(*d, 3u));
    sim.syncShip(105, *d, sd.state, {}, ids, npc::Density::High, 0);
    CHECK(sim.shipActorCount(105) >= 3u);
}

void testCrewCountDesignTagParsing() {
    MockHostEnv env;
    env.reset();

    auto& sd = env.ships[106];
    sd.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    sd.state.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    sd.state.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Spaceship);
    sd.state.crew_capacity = 12;
    sd.rooms.push_back(makeRoom(1, "Bridge", -10, -10, 0, 10, 10, 10));

    // Canonical tag placed far outside any room AABB must still be parsed.
    OsmTaggedPart tag = {};
    tag.part = 900;
    tag.min[0] = 500.0f; tag.min[1] = 500.0f; tag.min[2] = 500.0f;
    tag.max[0] = 501.0f; tag.max[1] = 501.0f; tag.max[2] = 501.0f;
    copyText(tag.group, sizeof(tag.group), "#osm1-x-immersive-npcs-crew-n0");
    sd.tagged = { tag };

    npc::ShipNav nav;
    const auto* d0_ptr = nav.getOrBuild(106, 1060);
    CHECK(d0_ptr != nullptr && d0_ptr->has_crew_count_tag && d0_ptr->crew_count_tag == 0u);
    const npc::ShipNavData d0 = d0_ptr ? *d0_ptr : npc::ShipNavData{};

    copyText(sd.tagged[0].group, sizeof(sd.tagged[0].group), "#osm1-x-immersive-npcs-crew-n7");
    nav.invalidate(1060);
    const auto* d7_ptr = nav.getOrBuild(106, 1060);
    CHECK(d7_ptr != nullptr && d7_ptr->has_crew_count_tag && d7_ptr->crew_count_tag == 7u);
    const npc::ShipNavData d7 = d7_ptr ? *d7_ptr : npc::ShipNavData{};

    // Hand-typed shorthand & clamping at 120.
    copyText(sd.tagged[0].group, sizeof(sd.tagged[0].group), "#osm1-x-immersive-npcs-crew-250");
    nav.invalidate(1060);
    const auto* dmax = nav.getOrBuild(106, 1060);
    CHECK(dmax != nullptr && dmax->has_crew_count_tag && dmax->crew_count_tag == 120u);

    npc::IdentityStore ids;
    npc::CrowdSim sim;
    sim.syncShip(106, d7, sd.state, {}, ids, npc::Density::Low, 0, static_cast<int32_t>(d7.crew_count_tag));
    CHECK(sim.shipActorCount(106) == 7u);
    sim.syncShip(106, d0, sd.state, {}, ids, npc::Density::High, 0, static_cast<int32_t>(d0.crew_count_tag));
    CHECK(sim.shipActorCount(106) == 0u);
}

} // namespace

int main() {
    testQuietSpacesAndShipStructure();
    testTwoDeckAStarDoorLiftAndStaleMarker();
    testPlayerYieldingAndUnstuckRecovery();
    testReactivityAndAll14Clips();
    testOldPlanSyntheticRooms();
    testStationDockedConcurrencyAndMultiGravity();
    testMultiDomainSettlements();
    testRoadShoulderPreference();
    testVerticalLiftEndToEndAndSelfLoopLiftStops();
    testClusterAndOfficerEmergencyHoldAndRecovery();
    testPrivateZoneBulkheadAndDistantBuildingGridAndDroidRoam();
    testTransientAirRevisionPerRoomOverridesAndSafeRoomPathClear();
    testCityCrowdPerformanceBudget();
    testMarkerBoxFloorPlacement();
    testHeadYawSignAndBehindDecay();
    testShipCrewMovesBetweenSpotsAndCyclesAnimations();
    testShipFloorSnapLiftsRaisedPadAndHandlesInvertedDeck();
    testLiftTeleportTransitAndTransporterTransitOnly();
    testNonConvexRoomGridAvoidsHolePillarRoofNoGhostFlyAndSkipsCrewStations();
    testHiddenLiftActorDoesNotShiftOutfitsOrIds();
    testNestedTransporterRoomDoesNotPoisonOuterRing();
    testPersonalSpaceSeparatesCrowdedNpcs();
    testLateShipAndBuildingNavRebuild();
    testBudgetedRoomGridAndSpawnReadiness();
    testCrewCountDesignTagParsing();

    if (g_failures != 0) {
        std::fprintf(stderr, "nav_and_sim_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("nav_and_sim_test: ALL PASSED\n");
    return 0;
}

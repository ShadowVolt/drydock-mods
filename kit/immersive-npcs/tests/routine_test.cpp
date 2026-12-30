// SPDX-License-Identifier: MIT
// Headless unit, integration, Review Focus, and 250-NPC perf tests for Radiant NPC daily routines (OSM API 1.3).

#include "dialogue.h"
#include "identity.h"
#include "nav_city.h"
#include "nav_ship.h"
#include "osm.h"
#include "pack_loader.h"
#include "prop_cache.h"
#include "routine.h"
#include "sim_clock.h"
#include "sim_crowd.h"
#include "social.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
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

bool containsStr(const std::string& hay, const char* needle) {
    return needle && hay.find(needle) != std::string::npos;
}

// ---------------------------------------------------------------- Self-Contained Mock Host

struct BubbleRecord {
    uint32_t actor_id = 0;
    std::string text;
    float duration_s = 0.0f;
    uint32_t style = 0;
};

struct MockShipData {
    OsmShipState state = {};
    std::vector<OsmWalkRoom> rooms;
    std::vector<OsmWalkEdge> edges;
    std::vector<OsmWalkSpot> spots;
    std::vector<OsmRosterEntry> roster;
    std::vector<OsmTaggedPart> tagged;
    std::function<bool(const float[3], const float[3], OsmFloorSample&)> floor_fn;
};

struct MockHostEnv {
    OsmHost table = {};
    std::map<OsmShip, MockShipData> ships;
    OsmCityInfo city = {};
    std::vector<OsmBuildingInfo> buildings;
    std::vector<OsmRoadSegment> roads;
    std::vector<OsmFenceSegment> fences;
    std::map<OsmBuilding, std::vector<OsmWalkRoom>> bld_rooms;
    std::map<OsmBuilding, std::vector<OsmWalkEdge>> bld_edges;
    std::map<OsmBuilding, std::vector<OsmWalkSpot>> bld_spots;
    std::map<OsmBuilding, std::vector<OsmTaggedPart>> bld_tagged;
    std::map<std::pair<std::string, std::string>, std::vector<uint8_t>> pack_files;
    std::map<std::string, std::vector<uint8_t>> store;
    std::vector<BubbleRecord> bubbles;
    std::vector<OsmDialogueCard> opened_cards;

    uint32_t next_mesh = 1;
    uint32_t mesh_create_calls = 0;
    uint32_t mesh_free_calls = 0;
    std::set<OsmMesh> live_meshes;

    void reset() {
        *this = MockHostEnv{};
        std::memset(&table, 0, sizeof(table));
        table.size = sizeof(OsmHost);
        table.version = OSM_API_VERSION;
        table.self = this;
        table.log = &fnLog;
        table.ship_state = &fnShipState;
        table.ship_walk_rooms = &fnShipWalkRooms;
        table.ship_walk_edges = &fnShipWalkEdges;
        table.ship_walk_spots = &fnShipWalkSpots;
        table.ship_floor_sample = &fnShipFloorSample;
        table.ship_roster = &fnShipRoster;
        table.parts_tagged = &fnPartsTagged;
        table.city_info = &fnCityInfo;
        table.city_buildings = &fnCityBuildings;
        table.world_roads = &fnWorldRoads;
        table.city_fences = &fnCityFences;
        table.building_walk_rooms = &fnBuildingWalkRooms;
        table.building_walk_edges = &fnBuildingWalkEdges;
        table.building_walk_spots = &fnBuildingWalkSpots;
        table.building_parts_tagged = &fnBuildingPartsTagged;
        table.world_surface_sample = &fnWorldSurfaceSample;
        table.pack_file = &fnPackFile;
        table.image_decode = &fnImageDecode;
        table.mesh_create = &fnMeshCreate;
        table.mesh_free = &fnMeshFree;
        table.speech_bubble = &fnSpeechBubble;
        table.ui_card_open = &fnUiCardOpen;
        table.ui_card_close = &fnUiCardClose;
        table.store_get = &fnStoreGet;
        table.store_set = &fnStoreSet;
        table.store_del = &fnStoreDel;
        table.store_list = &fnStoreList;
        osm_host = &table;
    }

    template <typename T>
    static uint32_t copyBatch(const std::vector<T>& src, T* out, uint32_t stride, uint32_t most) {
        if (!out || most == 0 || stride == 0) return static_cast<uint32_t>(src.size());
        const uint32_t n = std::min<uint32_t>(static_cast<uint32_t>(src.size()), most);
        const uint32_t bytes = std::min<uint32_t>(stride, sizeof(T));
        uint8_t* dst = reinterpret_cast<uint8_t*>(out);
        for (uint32_t i = 0; i < n; ++i) {
            std::memset(dst + i * stride, 0, stride);
            std::memcpy(dst + i * stride, &src[i], bytes);
        }
        return static_cast<uint32_t>(src.size());
    }

    static void fnLog(void*, const char*) {}
    static int fnShipState(void* self, OsmShip ship, OsmShipState* out) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->ships.find(ship);
        if (it == e->ships.end() || !out) return 0;
        const uint32_t sz = out->size ? out->size : sizeof(OsmShipState);
        std::memset(out, 0, sz);
        std::memcpy(out, &it->second.state, std::min<uint32_t>(sz, sizeof(OsmShipState)));
        out->size = sizeof(OsmShipState);
        return 1;
    }
    static uint32_t fnShipWalkRooms(void* self, OsmShip ship, OsmWalkRoom* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->ships.find(ship);
        return it == e->ships.end() ? 0u : copyBatch(it->second.rooms, out, stride, most);
    }
    static uint32_t fnShipWalkEdges(void* self, OsmShip ship, OsmWalkEdge* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->ships.find(ship);
        return it == e->ships.end() ? 0u : copyBatch(it->second.edges, out, stride, most);
    }
    static uint32_t fnShipWalkSpots(void* self, OsmShip ship, OsmWalkSpot* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->ships.find(ship);
        return it == e->ships.end() ? 0u : copyBatch(it->second.spots, out, stride, most);
    }
    static uint32_t fnShipFloorSample(void* self, OsmShip ship, const float at[3], const float up[3], OsmFloorSample* out) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->ships.find(ship);
        if (it == e->ships.end() || !at || !out) return 0u;
        if (it->second.floor_fn) {
            return it->second.floor_fn(at, up, *out) ? 1u : 0u;
        }
        return 0u;
    }
    static uint32_t fnShipRoster(void* self, OsmShip ship, OsmRosterEntry* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->ships.find(ship);
        return it == e->ships.end() ? 0u : copyBatch(it->second.roster, out, stride, most);
    }
    static uint32_t fnPartsTagged(void* self, OsmShip ship, const char* prefix, OsmTaggedPart* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->ships.find(ship);
        if (it == e->ships.end()) return 0u;
        std::vector<OsmTaggedPart> matched;
        const size_t plen = prefix ? std::strlen(prefix) : 0u;
        for (const auto& tp : it->second.tagged) {
            if (plen == 0u || std::strstr(tp.group, prefix) != nullptr) matched.push_back(tp);
        }
        return copyBatch(matched, out, stride, most);
    }
    static uint32_t fnCityInfo(void* self, OsmCityInfo* out) {
        auto* e = static_cast<MockHostEnv*>(self);
        if (!out || e->city.settlement_kind == 0u) return 0u;
        const uint32_t sz = out->size ? out->size : sizeof(OsmCityInfo);
        std::memset(out, 0, sz);
        std::memcpy(out, &e->city, std::min<uint32_t>(sz, sizeof(OsmCityInfo)));
        out->size = sizeof(OsmCityInfo);
        return 1u;
    }
    static uint32_t fnCityBuildings(void* self, OsmBuildingInfo* out, uint32_t stride, uint32_t most) {
        return copyBatch(static_cast<MockHostEnv*>(self)->buildings, out, stride, most);
    }
    static uint32_t fnWorldRoads(void* self, OsmRoadSegment* out, uint32_t stride, uint32_t most) {
        return copyBatch(static_cast<MockHostEnv*>(self)->roads, out, stride, most);
    }
    static uint32_t fnCityFences(void* self, OsmFenceSegment* out, uint32_t stride, uint32_t most) {
        return copyBatch(static_cast<MockHostEnv*>(self)->fences, out, stride, most);
    }
    static uint32_t fnBuildingWalkRooms(void* self, OsmBuilding b, OsmWalkRoom* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->bld_rooms.find(b);
        return it == e->bld_rooms.end() ? 0u : copyBatch(it->second, out, stride, most);
    }
    static uint32_t fnBuildingWalkEdges(void* self, OsmBuilding b, OsmWalkEdge* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->bld_edges.find(b);
        return it == e->bld_edges.end() ? 0u : copyBatch(it->second, out, stride, most);
    }
    static uint32_t fnBuildingWalkSpots(void* self, OsmBuilding b, OsmWalkSpot* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->bld_spots.find(b);
        return it == e->bld_spots.end() ? 0u : copyBatch(it->second, out, stride, most);
    }
    static uint32_t fnBuildingPartsTagged(void* self, OsmBuilding b, const char* prefix, OsmTaggedPart* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->bld_tagged.find(b);
        if (it == e->bld_tagged.end()) return 0u;
        std::vector<OsmTaggedPart> matched;
        const size_t plen = prefix ? std::strlen(prefix) : 0u;
        for (const auto& tp : it->second) {
            if (plen == 0u || std::strstr(tp.group, prefix) != nullptr) matched.push_back(tp);
        }
        return copyBatch(matched, out, stride, most);
    }
    static uint32_t fnWorldSurfaceSample(void*, const float at[3], float ref_alt, uint32_t, OsmSurfaceSample* out) {
        if (!out) return 0u;
        const uint32_t sz = out->size ? out->size : sizeof(OsmSurfaceSample);
        std::memset(out, 0, sz);
        out->size = sizeof(OsmSurfaceSample);
        out->has_surface = 1u;
        out->surface_kind = OSM_SURFACE_PAVEMENT;
        out->alt_msl = ref_alt;
        out->surface_xyz[0] = at[0];
        out->surface_xyz[1] = at[1];
        out->surface_xyz[2] = ref_alt;
        out->normal[2] = 1.0f;
        out->north[1] = 1.0f;
        out->east[0] = 1.0f;
        out->up[2] = 1.0f;
        return 1u;
    }
    static uint32_t fnPackFile(void* self, const char* pack_id, const char* file, uint8_t* out, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        if (!pack_id || !file) return 0u;
        const auto it = e->pack_files.find({ std::string(pack_id), std::string(file) });
        if (it == e->pack_files.end()) return 0u;
        const auto& bytes = it->second;
        if (!out || most == 0u) return static_cast<uint32_t>(bytes.size());
        const uint32_t n = std::min<uint32_t>(most, static_cast<uint32_t>(bytes.size()));
        if (n > 0u) std::memcpy(out, bytes.data(), n);
        return static_cast<uint32_t>(bytes.size());
    }
    static uint32_t fnImageDecode(void*, const uint8_t* data, uint32_t len,
                                  uint32_t* out_w, uint32_t* out_h,
                                  uint8_t* out_rgba, uint32_t max_bytes) {
        // Accept synthetic 4-byte marker "PNG!" as a valid 2x2 RGBA texture; reject everything else.
        if (!data || len < 4u || std::memcmp(data, "PNG!", 4u) != 0) return 0u;
        if (out_w) *out_w = 2u;
        if (out_h) *out_h = 2u;
        if (!out_rgba) return 1u;
        if (max_bytes < 16u) return 0u;
        std::memset(out_rgba, 0xFF, 16u);
        return 1u;
    }
    static OsmMesh fnMeshCreate(void* self, const OsmMeshDesc* desc) {
        auto* e = static_cast<MockHostEnv*>(self);
        if (!desc || !desc->positions || desc->vertex_count == 0u || !desc->indices || desc->index_count < 3u) {
            return 0u;
        }
        const OsmMesh h = e->next_mesh++;
        ++e->mesh_create_calls;
        e->live_meshes.insert(h);
        return h;
    }
    static void fnMeshFree(void* self, OsmMesh mesh) {
        auto* e = static_cast<MockHostEnv*>(self);
        if (mesh == 0u) return;
        ++e->mesh_free_calls;
        e->live_meshes.erase(mesh);
    }
    static uint32_t fnSpeechBubble(void* self, uint32_t actor_id, const char* text, float dur, uint32_t style) {
        auto* e = static_cast<MockHostEnv*>(self);
        e->bubbles.push_back({ actor_id, text ? text : "", dur, style });
        return 1u;
    }
    static uint32_t fnUiCardOpen(void* self, const OsmDialogueCard* card) {
        auto* e = static_cast<MockHostEnv*>(self);
        if (!card) return 0u;
        e->opened_cards.push_back(*card);
        return 1u;
    }
    static void fnUiCardClose(void*) {}
    static uint32_t fnStoreGet(void* self, const char* key, uint8_t* out, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->store.find(key ? key : "");
        if (it == e->store.end()) return 0u;
        if (!out) return static_cast<uint32_t>(it->second.size());
        const uint32_t n = std::min<uint32_t>(most, static_cast<uint32_t>(it->second.size()));
        if (n > 0u) std::memcpy(out, it->second.data(), n);
        return n;
    }
    static uint32_t fnStoreSet(void* self, const char* key, const uint8_t* data, uint32_t len) {
        auto* e = static_cast<MockHostEnv*>(self);
        if (!key) return 0u;
        e->store[key].assign(data, data + len);
        return 1u;
    }
    static uint32_t fnStoreDel(void* self, const char* key) {
        return static_cast<MockHostEnv*>(self)->store.erase(key ? key : "") ? 1u : 0u;
    }
    static uint32_t fnStoreList(void* self, const char* prefix, char* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        const std::string pfx = prefix ? prefix : "";
        uint32_t total = 0u;
        for (const auto& kv : e->store) {
            if (!pfx.empty() && kv.first.compare(0, pfx.size(), pfx) != 0) continue;
            if (out && stride > 0u && total < most) {
                copyText(out + static_cast<size_t>(total) * stride, stride, kv.first.c_str());
            }
            ++total;
        }
        return total;
    }
};

MockHostEnv g_env;

// ---------------------------------------------------------------- Geometry & Asset Helpers

OsmWalkRoom makeRoom(uint32_t id, const char* name, uint32_t rtype,
                     float x0, float y0, float x1, float y1, uint32_t sunlit = 0u) {
    OsmWalkRoom r = {};
    r.room_id = id;
    copyText(r.name, sizeof(r.name), name);
    r.room_type = rtype;
    r.gravity_type = static_cast<uint32_t>(npc::GravityType::Artificial);
    r.gravity_up[2] = 1.0f;
    r.air = 1.0f;
    r.light_state = 1u;
    r.sunlit = sunlit;
    r.bbox_min[0] = x0; r.bbox_min[1] = y0; r.bbox_min[2] = 0.0f;
    r.bbox_max[0] = x1; r.bbox_max[1] = y1; r.bbox_max[2] = 10.0f;
    return r;
}

OsmWalkEdge makeDoor(uint32_t id, uint32_t from_r, uint32_t to_r, float x, float y) {
    OsmWalkEdge e = {};
    e.edge_id = id;
    e.edge_kind = OSM_EDGE_DOOR;
    e.from_room = from_r;
    e.to_room = to_r;
    e.p0[0] = x; e.p0[1] = y; e.p0[2] = 0.0f;
    e.p1[0] = x; e.p1[1] = y; e.p1[2] = 0.0f;
    e.open = 1u;
    e.locked = 0u;
    e.gravity_up[2] = 1.0f;
    return e;
}

OsmWalkSpot makeSpot(uint32_t id, uint32_t kind, uint32_t room_id, float x, float y) {
    OsmWalkSpot s = {};
    s.spot_id = id;
    s.spot_kind = kind;
    s.room_id = room_id;
    s.pos[0] = x; s.pos[1] = y; s.pos[2] = 0.0f;
    s.facing[1] = 1.0f;
    s.gravity_up[2] = 1.0f;
    return s;
}

OsmShipState makeShipState(const char* name, uint32_t crew_cap = 12u, uint32_t alert = OSM_GREEN) {
    OsmShipState st = {};
    st.size = sizeof(st);
    st.has = OSM_HAS_ALERT | OSM_HAS_ON | OSM_HAS_STRUCTURE | OSM_HAS_FUEL |
             OSM_HAS_NAME | OSM_HAS_PLACE | OSM_HAS_CREW_META;
    st.alert = alert;
    st.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT;
    st.fitted = OSM_POWER_PLANT | OSM_LIFE_SUPPORT | OSM_DRIVE | OSM_SHIELDS;
    st.structure = 0.95f;
    st.fuel = 0.85f;
    copyText(st.name, sizeof(st.name), name);
    copyText(st.place, sizeof(st.place), "Vega Sector");
    st.crew_capacity = crew_cap;
    st.ship_structure = static_cast<uint32_t>(npc::ShipStructure::Starship);
    copyText(st.dominant_species, sizeof(st.dominant_species), "human");
    return st;
}

OsmBuildingInfo makeBuilding(OsmBuilding handle, uint32_t industry, float x, float y,
                             uint32_t residents = 0u, uint32_t workers = 0u,
                             uint32_t design_loaded = 0u, uint32_t is_mil = 0u) {
    OsmBuildingInfo b = {};
    b.handle = handle;
    b.industry_type = industry;
    b.capitol_id = 10u;
    b.empire_id = 1u;
    b.is_military = is_mil;
    b.design_loaded = design_loaded;
    b.residents = residents;
    b.workers = workers;
    b.transform[0] = 1.0f;
    b.transform[5] = 1.0f;
    b.transform[10] = 1.0f;
    b.transform[3] = x;
    b.transform[7] = y;
    b.transform[11] = 0.0f;
    b.site_min[0] = -8.0f; b.site_min[1] = -8.0f; b.site_min[2] = 0.0f;
    b.site_max[0] =  8.0f; b.site_max[1] =  8.0f; b.site_max[2] = 12.0f;
    b.hull_min[0] = -6.0f; b.hull_min[1] = -6.0f; b.hull_min[2] = 0.0f;
    b.hull_max[0] =  6.0f; b.hull_max[1] =  6.0f; b.hull_max[2] = 12.0f;
    b.entrance_count = 1u;
    b.entrances[0][0] = x;
    b.entrances[0][1] = y - 8.5f;
    b.entrances[0][2] = 0.0f;
    return b;
}

OsmRoadSegment makeRoad(float x0, float y0, float x1, float y1, float width = 12.0f) {
    OsmRoadSegment r = {};
    r.road_type = 20u;
    r.width_ft = width;
    r.start_xyz[0] = x0; r.start_xyz[1] = y0; r.start_xyz[2] = 0.0f;
    r.end_xyz[0] = x1; r.end_xyz[1] = y1; r.end_xyz[2] = 0.0f;
    return r;
}

std::vector<uint8_t> buildSyntheticOsmmV1() {
    std::vector<uint8_t> buf;
    const uint32_t ver = 1u;
    const uint32_t vcount = 3u;
    const uint32_t icount = 3u;
    const size_t total = 16u + vcount * 32u + icount * 4u;
    buf.resize(total, 0u);
    std::memcpy(buf.data(), "OSMM", 4u);
    std::memcpy(buf.data() + 4u, &ver, 4u);
    std::memcpy(buf.data() + 8u, &vcount, 4u);
    std::memcpy(buf.data() + 12u, &icount, 4u);
    const float pos[9] = { 0.0f, 0.0f, 0.0f, 0.3f, 0.0f, 0.0f, 0.0f, 0.3f, 0.0f };
    const float nrm[9] = { 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f };
    const float uvs[6] = { 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f };
    const uint32_t idx[3] = { 0u, 1u, 2u };
    size_t off = 16u;
    std::memcpy(buf.data() + off, pos, sizeof(pos)); off += sizeof(pos);
    std::memcpy(buf.data() + off, nrm, sizeof(nrm)); off += sizeof(nrm);
    std::memcpy(buf.data() + off, uvs, sizeof(uvs)); off += sizeof(uvs);
    std::memcpy(buf.data() + off, idx, sizeof(idx));
    return buf;
}

void populateMockPropAssets() {
    const std::vector<uint8_t> mesh_bytes = buildSyntheticOsmmV1();
    const std::vector<uint8_t> png_bytes = { 'P', 'N', 'G', '!' };
    static constexpr const char* kProps[4] = { "prop_mug", "prop_datapad", "prop_wrench", "prop_crate" };
    for (int i = 0; i < 4; ++i) {
        g_env.pack_files[{ npc::PackLoader::kBuiltinPackId, std::string(kProps[i]) + ".osmm" }] = mesh_bytes;
        g_env.pack_files[{ npc::PackLoader::kBuiltinPackId, std::string(kProps[i]) + ".png" }] = png_bytes;
    }
}

bool readFileBytes(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    if (std::fseek(f, 0, SEEK_END) != 0) { std::fclose(f); return false; }
    const long sz = std::ftell(f);
    if (sz <= 0 || sz > 16 * 1024 * 1024) { std::fclose(f); return false; }
    std::rewind(f);
    out.resize(static_cast<size_t>(sz));
    const size_t got = std::fread(out.data(), 1u, out.size(), f);
    std::fclose(f);
    return got == out.size();
}

// ---------------------------------------------------------------- Task 1 Tests

void testZoneMarkerGatherMealSleep() {
    g_env.reset();
    std::vector<OsmWalkRoom> rooms(3);
    for (uint32_t i = 0; i < 3u; ++i) {
        char name[32];
        std::snprintf(name, sizeof(name), "Room %u", i + 1u);
        rooms[i] = makeRoom(i + 1u, name, 72u,
                            static_cast<float>(i) * 30.0f, 0.0f,
                            static_cast<float>(i) * 30.0f + 20.0f, 20.0f);
    }
    auto makeZone = [](uint32_t part, float x, const char* grp) {
        OsmTaggedPart p = {};
        p.part = part;
        p.min[0] = x - 1.0f; p.max[0] = x + 1.0f;
        p.min[1] = 9.0f; p.max[1] = 11.0f;
        p.min[2] = 0.0f; p.max[2] = 1.0f;
        copyText(p.group, sizeof(p.group), grp);
        return p;
    };
    const std::vector<OsmTaggedPart> tagged = {
        makeZone(10u, 10.0f, "#osm1-x-immersive-npcs-zone-kgather-r12"),
        makeZone(11u, 40.0f, "#osm1-x-immersive-npcs-zone-kmeal-r12"),
        makeZone(12u, 70.0f, "#osm1-x-immersive-npcs-zone-ksleep-r12")
    };
    const npc::ShipNavData nav = npc::ShipNav::buildFromRaw(1ull, 1u, rooms, {}, {}, tagged);
    CHECK(nav.zones.size() == 3u);
    CHECK(nav.zones[0].rule == npc::ZoneRule::Gather);
    CHECK(nav.zones[1].rule == npc::ZoneRule::Meal);
    CHECK(nav.zones[2].rule == npc::ZoneRule::Sleep);
    CHECK(nav.rooms[0].is_gather_zone);
    CHECK(nav.rooms[1].is_meal_zone);
    CHECK(nav.rooms[2].is_sleep_zone);
}

// ---------------------------------------------------------------- Task 2 Tests

void testShipClockDeterminismAndPeriods() {
    CHECK(npc::SimClock::parseDayCycle("24m") == npc::DayCycleSetting::Fast24m);
    CHECK(npc::SimClock::parseDayCycle("36m") == npc::DayCycleSetting::Default36m);
    CHECK(npc::SimClock::parseDayCycle("60m") == npc::DayCycleSetting::Slow60m);
    CHECK(npc::SimClock::parseDayCycle("realtime") == npc::DayCycleSetting::RealTime);
    CHECK(npc::SimClock::parseDayCycle("unknown") == npc::DayCycleSetting::Default36m);
    CHECK(npc::SimClock::parseDayCycle(nullptr) == npc::DayCycleSetting::Default36m);

    CHECK_NEAR(npc::SimClock::cyclePeriodSeconds(npc::DayCycleSetting::Fast24m), 1440.0f, 1e-3f);
    CHECK_NEAR(npc::SimClock::cyclePeriodSeconds(npc::DayCycleSetting::Default36m), 2160.0f, 1e-3f);
    CHECK_NEAR(npc::SimClock::cyclePeriodSeconds(npc::DayCycleSetting::Slow60m), 3600.0f, 1e-3f);
    CHECK_NEAR(npc::SimClock::cyclePeriodSeconds(npc::DayCycleSetting::RealTime), 86400.0f, 1e-3f);

    CHECK_NEAR(npc::SimClock::wrapHour24(-0.5f), 23.5f, 1e-4f);
    CHECK_NEAR(npc::SimClock::wrapHour24(24.0f), 0.0f, 1e-4f);
    CHECK_NEAR(npc::SimClock::wrapHour24(25.25f), 1.25f, 1e-4f);
    CHECK_NEAR(npc::SimClock::wrapHour24(std::numeric_limits<float>::quiet_NaN()), 0.0f, 1e-4f);
    CHECK_NEAR(npc::SimClock::wrapHour24(std::numeric_limits<float>::infinity()), 0.0f, 1e-4f);

    npc::SimClock clk;
    clk.setDayCycle(npc::DayCycleSetting::Default36m);
    const npc::LocalClock a0 = clk.updateShipClock(101ull, 0.0, nullptr);
    const npc::LocalClock a0_repeat = clk.updateShipClock(101ull, 0.0, nullptr);
    const npc::LocalClock b0 = clk.updateShipClock(202ull, 0.0, nullptr);
    CHECK(a0.hour_24 >= 0.0f && a0.hour_24 < 24.0f);
    CHECK(b0.hour_24 >= 0.0f && b0.hour_24 < 24.0f);
    CHECK_NEAR(a0.hour_24, a0_repeat.hour_24, 1e-5f);
    CHECK(std::fabs(a0.hour_24 - b0.hour_24) > 0.05f);
    CHECK(!a0.is_night);
    CHECK(!a0.clock_from_sun);

    const npc::LocalClock a1 = clk.updateShipClock(101ull, 540.0, nullptr);
    CHECK_NEAR(a1.hour_24, npc::SimClock::wrapHour24(a0.hour_24 + 6.0f), 0.02f);
    CHECK(!a1.is_night);
    CHECK(!a1.clock_from_sun);

    clk.setDayCycle(npc::DayCycleSetting::RealTime);
    OsmWorldFrame wf = {};
    wf.size = sizeof(wf);
    wf.utc_s = 43200.0f; // 12:00 UTC
    const npc::LocalClock rt = clk.updateShipClock(101ull, 10.0, &wf);
    CHECK_NEAR(rt.hour_24, 12.0f, 0.02f);
}

void testCitySolarClockPriorityAndHysteresis() {
    OsmCityInfo city = {};
    city.size = sizeof(city);
    city.settlement_kind = OSM_SETTLEMENT_CITY;
    city.sun_level = 0.8f;

    // Priority 1: advancing wf.sun_phase maps directly to [0, 24).
    {
        npc::SimClock clk;
        OsmWorldFrame wf = {};
        wf.size = sizeof(wf);
        wf.sun_phase = 0.25f;
        const npc::LocalClock c1 = clk.updateCityClock(1ull, 1.0, city, &wf);
        CHECK_NEAR(c1.hour_24, 6.0f, 0.05f);
        CHECK(c1.clock_from_sun);
        wf.sun_phase = 0.50f;
        const npc::LocalClock c2 = clk.updateCityClock(1ull, 2.0, city, &wf);
        CHECK_NEAR(c2.hour_24, 12.0f, 0.05f);
        CHECK(c2.clock_from_sun);
        wf.sun_phase = 0.75f;
        const npc::LocalClock c3 = clk.updateCityClock(1ull, 3.0, city, &wf);
        CHECK_NEAR(c3.hour_24, 18.0f, 0.05f);
        CHECK(c3.clock_from_sun);
    }

    // Priority 2: live sun_level initialization & rising/falling hysteresis.
    {
        npc::SimClock clk_night;
        city.sun_level = 0.02f;
        const npc::LocalClock cn = clk_night.updateCityClock(10ull, 0.0, city, nullptr);
        CHECK(cn.is_night);
        CHECK(cn.hour_24 >= 21.0f || cn.hour_24 < 5.0f);

        npc::SimClock clk_dawn;
        city.sun_level = 0.30f;
        const npc::LocalClock cd = clk_dawn.updateCityClock(11ull, 0.0, city, nullptr);
        CHECK(!cd.is_night);
        CHECK(cd.hour_24 >= 5.0f && cd.hour_24 <= 8.5f);

        npc::SimClock clk_day;
        city.sun_level = 0.85f;
        const npc::LocalClock cm = clk_day.updateCityClock(12ull, 0.0, city, nullptr);
        CHECK(!cm.is_night);
        CHECK(cm.hour_24 >= 10.5f && cm.hour_24 <= 13.0f);

        // Rising through dawn -> day, then falling through dusk -> night.
        npc::SimClock clk;
        double t = 0.0;
        city.sun_level = 0.02f;
        clk.updateCityClock(20ull, t, city, nullptr);
        const float rise_seq[] = { 0.12f, 0.25f, 0.40f, 0.50f, 0.65f, 0.80f };
        float prev_h = 0.0f;
        bool in_dawn_day = false;
        for (float s : rise_seq) {
            for (int k = 0; k < 4; ++k) {
                t += 1.0;
                city.sun_level = s;
                const npc::LocalClock cur = clk.updateCityClock(20ull, t, city, nullptr);
                CHECK(std::isfinite(cur.hour_24));
                CHECK(cur.hour_24 >= 0.0f && cur.hour_24 < 24.0f);
                if (cur.hour_24 >= 5.0f && cur.hour_24 < 18.0f) {
                    if (in_dawn_day) CHECK(cur.hour_24 + 0.05f >= prev_h);
                    in_dawn_day = true;
                    prev_h = cur.hour_24;
                }
            }
        }
        CHECK(in_dawn_day);
        CHECK(prev_h >= 7.5f && prev_h < 18.0f);

        const float fall_seq[] = { 0.50f, 0.35f, 0.20f, 0.10f, 0.02f };
        npc::LocalClock last_fall;
        for (float s : fall_seq) {
            for (int k = 0; k < 4; ++k) {
                t += 1.0;
                city.sun_level = s;
                last_fall = clk.updateCityClock(20ull, t, city, nullptr);
            }
        }
        CHECK(last_fall.is_night);

        // Extended night clamp: while sun_level stays <= 0.05 (with slight sensor jitter so static fallback doesn't trigger),
        // night never falsely jumps into daytime [5.0, 21.0).
        npc::SimClock clk_hold;
        clk_hold.setDayCycle(npc::DayCycleSetting::Fast24m);
        for (int step = 0; step < 40; ++step) {
            city.sun_level = (step % 2 == 0) ? 0.01f : 0.02f;
            const npc::LocalClock nh = clk_hold.updateCityClock(30ull, static_cast<double>(step) * 20.0, city, nullptr);
            CHECK(nh.is_night);
            CHECK(nh.hour_24 >= 20.9f || nh.hour_24 <= 5.05f);
        }
    }

    // Priority 3: static-sun fallback (> 120s constant sun_level advances synthetic clock cleanly).
    {
        npc::SimClock clk;
        clk.setDayCycle(npc::DayCycleSetting::Fast24m);
        city.sun_level = 0.80f;
        const npc::LocalClock start = clk.updateCityClock(40ull, 0.0, city, nullptr);
        npc::LocalClock cur = start;
        bool wrapped = false;
        float prev = start.hour_24;
        for (int step = 1; step <= 180; ++step) {
            cur = clk.updateCityClock(40ull, static_cast<double>(step) * 10.0, city, nullptr);
            CHECK(cur.hour_24 >= 0.0f && cur.hour_24 < 24.0f);
            if (step > 15 && cur.hour_24 < prev) wrapped = true;
            prev = cur.hour_24;
        }
        CHECK(!cur.clock_from_sun);
        CHECK(wrapped);
    }
}

// ---------------------------------------------------------------- Task 3 Tests

void testRoomSuitabilityFiveTiers() {
    g_env.reset();
    std::vector<OsmWalkRoom> rooms = {
        makeRoom(1u, "Room 1", 72u,   0.0f,  0.0f,   6.0f, 40.0f, 0u), // narrow corridor
        makeRoom(2u, "Room 2", 72u,   6.0f,  0.0f,  36.0f, 30.0f, 1u), // wide sunlit hub
        makeRoom(3u, "Room 3", 72u,  36.0f,  0.0f,  56.0f, 20.0f, 0u), // GameTable room
        makeRoom(4u, "Room 4", 72u,   6.0f, 30.0f,  26.0f, 50.0f, 0u), // Meal zone
        makeRoom(5u, "Room 5", 72u, -20.0f,  0.0f,   0.0f, 20.0f, 0u)  // Berth room
    };
    std::vector<OsmWalkEdge> edges = {
        makeDoor(1u, 1u, 2u,  6.0f, 10.0f),
        makeDoor(2u, 1u, 5u,  0.0f, 10.0f),
        makeDoor(3u, 2u, 3u, 36.0f, 10.0f),
        makeDoor(4u, 2u, 4u, 16.0f, 30.0f)
    };
    std::vector<OsmWalkSpot> spots = {
        makeSpot(1u, OSM_SPOT_GAME_TABLE, 3u, 46.0f, 10.0f),
        makeSpot(2u, OSM_SPOT_BERTH,      5u, -10.0f, 10.0f)
    };
    OsmTaggedPart meal_zone = {};
    meal_zone.part = 99u;
    meal_zone.min[0] = 14.0f; meal_zone.max[0] = 18.0f;
    meal_zone.min[1] = 38.0f; meal_zone.max[1] = 42.0f;
    meal_zone.min[2] = 0.0f;  meal_zone.max[2] = 1.0f;
    copyText(meal_zone.group, sizeof(meal_zone.group), "#osm1-x-immersive-npcs-zone-kmeal-r12");

    const npc::ShipNavData nav = npc::ShipNav::buildFromRaw(100ull, 1u, rooms, edges, spots, { meal_zone });
    CHECK(nav.room_suitability.size() == 5u);
    if (nav.room_suitability.size() == 5u) {
        CHECK(nav.room_suitability[0].transit_only);
        CHECK(!nav.room_suitability[1].transit_only);
        CHECK(nav.room_suitability[1].gather_score > 40.0f);
        CHECK(nav.room_suitability[1].soft_capacity >= 10u);
        CHECK(nav.room_suitability[2].gather_score > nav.room_suitability[1].gather_score);
        CHECK(nav.room_suitability[3].meal_score >= nav.room_suitability[2].meal_score);
        CHECK(nav.room_suitability[4].sleep_score > nav.room_suitability[1].sleep_score);
    }

    CHECK(npc::ShipNav::pickBestRoomForGoal(nav, npc::SpaceGoal::Meal, 1u) == 4u);
    CHECK(npc::ShipNav::pickBestRoomForGoal(nav, npc::SpaceGoal::Sleep, 1u) == 5u);
    const uint32_t gather_empty = npc::ShipNav::pickBestRoomForGoal(nav, npc::SpaceGoal::Gather, 1u);
    CHECK(gather_empty == 3u);

    // Soft-capacity spillover from Room 3 to Room 2.
    std::unordered_map<uint32_t, uint32_t> occ;
    occ[3u] = (nav.room_suitability.size() > 2u ? nav.room_suitability[2].soft_capacity : 10u) + 5u;
    const uint32_t gather_spill = npc::ShipNav::pickBestRoomForGoal(nav, npc::SpaceGoal::Gather, 1u, &occ);
    CHECK(gather_spill == 2u);

    // Social gravity tie boost: two identical open rooms, tie_room_id selects tied room.
    std::vector<OsmWalkRoom> twin_rooms = {
        makeRoom(10u, "Room A", 72u,  0.0f, 0.0f, 24.0f, 24.0f, 0u),
        makeRoom(11u, "Room B", 72u, 24.0f, 0.0f, 48.0f, 24.0f, 0u)
    };
    const npc::ShipNavData twin_nav = npc::ShipNav::buildFromRaw(101ull, 1u, twin_rooms,
                                                                 { makeDoor(1u, 10u, 11u, 24.0f, 12.0f) }, {}, {});
    CHECK(npc::ShipNav::pickBestRoomForGoal(twin_nav, npc::SpaceGoal::Gather, 7u, nullptr, 10u) == 10u);
    CHECK(npc::ShipNav::pickBestRoomForGoal(twin_nav, npc::SpaceGoal::Gather, 7u, nullptr, 11u) == 11u);
}

void testStageBNoDwellRingsAndWorkPerimeter() {
    g_env.reset();
    const OsmShip ship = 5u;
    MockShipData sd;
    sd.rooms = {
        makeRoom(1u, "Commons", 72u, 0.0f, 0.0f, 30.0f, 30.0f, 1u),
        makeRoom(2u, "Entry",   72u, -20.0f, 0.0f, 0.0f, 30.0f, 0u)
    };
    sd.edges = { makeDoor(1u, 1u, 2u, 0.0f, 15.0f) };
    sd.floor_fn = [](const float at[3], const float[3], OsmFloorSample& out) -> bool {
        if (at[0] < 0.5f || at[0] > 29.5f || at[1] < 0.5f || at[1] > 29.5f) return false;
        out.size = sizeof(out);
        out.has_floor = 1u;
        out.floor_z = 0.0f;
        out.ceiling_z = 10.0f;
        out.normal[2] = 1.0f;
        out.room_id = 1u;
        out.in_gravity_well = 1u;
        return true;
    };
    g_env.ships[ship] = std::move(sd);

    const npc::ShipNavData nav = npc::ShipNav::buildFromRaw(
        200ull, ship, g_env.ships[ship].rooms, g_env.ships[ship].edges, {}, {});
    const npc::ShipRoomGrid* grid = npc::ShipNav::ensureRoomGrid(nav, 0u);
    CHECK(grid != nullptr && grid->has_floor_data);

    const float near_door[3] = { 3.0f, 15.0f, 0.0f };
    const float room_mid[3] = { 15.0f, 15.0f, 0.0f };
    CHECK(npc::ShipNav::isCellNoDwell(nav, 1u, near_door));
    CHECK(!npc::ShipNav::isCellNoDwell(nav, 1u, room_mid));

    // Stage B open-floor gathering: 2-4 person rings + solo browsers, zero no-dwell spots.
    std::vector<float> occ_xyz;
    std::vector<npc::OpenFloorSpot> gathered;
    uint32_t ring_count = 0u;
    uint32_t solo_count = 0u;
    for (uint32_t s = 1u; s <= 12u; ++s) {
        npc::OpenFloorSpot spot;
        if (npc::ShipNav::sampleOpenFloorGatherSpot(nav, 1u, s * 17u, occ_xyz, nullptr, spot)) {
            CHECK(!npc::ShipNav::isCellNoDwell(nav, 1u, spot.pos));
            const float dx = spot.pos[0] - 0.0f;
            const float dy = spot.pos[1] - 15.0f;
            CHECK(std::sqrt(dx * dx + dy * dy) >= 4.5f);
            if (spot.is_ring) ++ring_count;
            else ++solo_count;
            occ_xyz.push_back(spot.pos[0]);
            occ_xyz.push_back(spot.pos[1]);
            occ_xyz.push_back(spot.pos[2]);
            gathered.push_back(spot);
        }
    }
    CHECK(gathered.size() >= 8u);
    CHECK(ring_count >= 2u);
    CHECK(solo_count >= 1u);

    // Check inward facing for rings with >= 2 members.
    std::map<uint32_t, std::vector<npc::OpenFloorSpot>> by_ring;
    for (const auto& g : gathered) {
        if (g.is_ring) by_ring[g.ring_id].push_back(g);
    }
    for (const auto& kv : by_ring) {
        if (kv.second.size() < 2u) continue;
        float cx = 0.0f, cy = 0.0f;
        for (const auto& m : kv.second) { cx += m.pos[0]; cy += m.pos[1]; }
        cx /= static_cast<float>(kv.second.size());
        cy /= static_cast<float>(kv.second.size());
        for (const auto& m : kv.second) {
            const float vx = cx - m.pos[0];
            const float vy = cy - m.pos[1];
            const float len = std::sqrt(vx * vx + vy * vy);
            if (len > 0.5f) {
                const float dot = (m.facing[0] * vx + m.facing[1] * vy) / len;
                CHECK(dot > 0.3f);
            }
        }
    }

    // Stage B work perimeter spots: wall-adjacent, spaced apart, outward facing toward bulkhead.
    std::vector<float> work_occ;
    std::vector<npc::OpenFloorSpot> work_spots;
    for (uint32_t s = 1u; s <= 4u; ++s) {
        npc::OpenFloorSpot ws;
        CHECK(npc::ShipNav::sampleWorkPerimeterSpot(nav, 1u, s * 31u, work_occ, ws));
        CHECK(!npc::ShipNav::isCellNoDwell(nav, 1u, ws.pos));
        // Outward from room center (15, 15).
        const float ox = ws.pos[0] - 15.0f;
        const float oy = ws.pos[1] - 15.0f;
        const float olen = std::sqrt(ox * ox + oy * oy);
        CHECK(olen >= 5.0f);
        if (olen > 1e-3f) {
            const float out_dot = (ws.facing[0] * ox + ws.facing[1] * oy) / olen;
            CHECK(out_dot > 0.1f);
        }
        for (const auto& prev : work_spots) {
            const float dx = ws.pos[0] - prev.pos[0];
            const float dy = ws.pos[1] - prev.pos[1];
            CHECK(std::sqrt(dx * dx + dy * dy) >= 5.0f);
        }
        work_occ.push_back(ws.pos[0]);
        work_occ.push_back(ws.pos[1]);
        work_occ.push_back(ws.pos[2]);
        work_spots.push_back(ws);
    }
}

void testCityBuildingClassifierAndPlazas() {
    g_env.reset();
    auto cat = [](uint32_t ind, uint32_t res = 0u, uint32_t mil = 0u) {
        OsmBuildingInfo b = {};
        b.industry_type = ind;
        b.residents = res;
        b.is_military = mil;
        return npc::CityNav::classifyBuildingIndustry(b);
    };

    // Spec Section 5.2 exact INDUSTRYID table.
    for (uint32_t id : { 18u, 20u, 21u, 22u, 27u }) CHECK(cat(id) == npc::CityBuildingCategory::Home);
    CHECK(cat(999u, 5u, 0u) == npc::CityBuildingCategory::Home);
    for (uint32_t id : { 1u, 40u, 102u, 103u, 104u, 105u, 112u, 113u, 114u, 120u }) {
        CHECK(cat(id) == npc::CityBuildingCategory::TavernLeisure);
    }
    for (uint32_t id : { 3u, 100u, 101u, 111u, 119u, 121u, 122u, 123u, 124u, 125u, 127u, 130u }) {
        CHECK(cat(id) == npc::CityBuildingCategory::CivicCommercial);
    }
    for (uint32_t id : { 4u, 30u, 45u, 50u, 62u, 75u, 126u, 140u }) {
        CHECK(cat(id) == npc::CityBuildingCategory::Industrial);
    }
    for (uint32_t id : { 11u, 19u, 29u, 128u, 134u }) CHECK(cat(id) == npc::CityBuildingCategory::Military);
    CHECK(cat(999u, 0u, 1u) == npc::CityBuildingCategory::Military);
    for (uint32_t id : { 2u, 5u, 10u, 13u, 36u, 129u, 131u, 132u, 133u }) {
        CHECK(cat(id) == npc::CityBuildingCategory::Infrastructure);
    }

    // Plaza ranking: TownSquare(1) / Park(114) > Cantina(105) > RetailStore(104), excluding Infrastructure.
    g_env.city.size = sizeof(OsmCityInfo);
    g_env.city.settlement_kind = OSM_SETTLEMENT_CITY;
    g_env.city.capitol_id = 10u;
    copyText(g_env.city.name, sizeof(g_env.city.name), "Alder Port");
    g_env.city.residents = 100u;
    g_env.buildings = {
        makeBuilding(1u, 104u,  30.0f,  0.0f, 0u, 6u), // RetailStore
        makeBuilding(2u, 105u,  60.0f,  0.0f, 0u, 8u), // Cantina
        makeBuilding(3u,   1u,  90.0f,  0.0f, 0u, 0u), // TownSquare
        makeBuilding(4u, 114u, 120.0f,  0.0f, 0u, 0u), // Park
        makeBuilding(5u,   2u,  10.0f, 20.0f, 0u, 0u), // Road (Infra)
        makeBuilding(6u,  13u,  20.0f, 20.0f, 0u, 0u)  // StreetLight (Infra)
    };
    g_env.roads = { makeRoad(-20.0f, -12.0f, 140.0f, -12.0f) };

    npc::CityNav cnav;
    cnav.refreshWorld(60.0f, 0.0f, 0.0f, true);
    const auto plazas = cnav.rankCityPlazas(npc::NavDomainKey::terrain());
    CHECK(plazas.size() >= 3u);
    if (plazas.size() >= 3u) {
        CHECK(plazas[0].building == 3u || plazas[0].building == 4u);
        float sq_score = -1.0f, cantina_score = -1.0f, retail_score = -1.0f;
        for (const auto& p : plazas) {
            CHECK(p.building != 5u && p.building != 6u);
            if (p.building == 3u || p.building == 4u) sq_score = std::max(sq_score, p.base_score);
            if (p.building == 2u) cantina_score = p.base_score;
            if (p.building == 1u) retail_score = p.base_score;
        }
        CHECK(sq_score > cantina_score);
        CHECK(cantina_score > retail_score);
    }
}

void testScorerDegenerateShipAndOutpost() {
    g_env.reset();
    // Review Focus #2: 1-room Bridge + Transporter only, zero berths, zero markers.
    std::vector<OsmWalkRoom> rooms = {
        makeRoom(1u, "Bridge",      72u,  0.0f, 0.0f, 16.0f, 16.0f),
        makeRoom(2u, "Transporter", 72u, 16.0f, 0.0f, 26.0f, 10.0f)
    };
    const npc::ShipNavData nav = npc::ShipNav::buildFromRaw(
        300ull, 1u, rooms, { makeDoor(1u, 1u, 2u, 16.0f, 5.0f) }, {}, {});
    for (const auto& rs : nav.room_suitability) {
        CHECK(std::isfinite(rs.gather_score));
        CHECK(std::isfinite(rs.meal_score));
        CHECK(std::isfinite(rs.sleep_score));
        CHECK(std::isfinite(rs.work_score));
    }
    CHECK(npc::ShipNav::pickBestRoomForGoal(nav, npc::SpaceGoal::Gather, 1u) == 1u);
    CHECK(npc::ShipNav::pickBestRoomForGoal(nav, npc::SpaceGoal::Meal,   1u) == 1u);
    CHECK(npc::ShipNav::pickBestRoomForGoal(nav, npc::SpaceGoal::Sleep,  1u) == 1u);
    CHECK(npc::ShipNav::pickBestRoomForGoal(nav, npc::SpaceGoal::Work,   1u) == 1u);

    // Infrastructure-only outpost must return a safe finite fallback plaza.
    g_env.city.size = sizeof(OsmCityInfo);
    g_env.city.settlement_kind = OSM_SETTLEMENT_OUTPOST;
    g_env.city.capitol_id = 0u;
    copyText(g_env.city.name, sizeof(g_env.city.name), "Relay Seven");
    g_env.buildings = {
        makeBuilding(1u,  2u,  0.0f, 0.0f),
        makeBuilding(2u, 13u, 15.0f, 0.0f)
    };
    g_env.roads = { makeRoad(-30.0f, 0.0f, 30.0f, 0.0f) };
    npc::CityNav cnav;
    cnav.refreshWorld(0.0f, 0.0f, 0.0f, true);
    const auto plazas = cnav.rankCityPlazas(npc::NavDomainKey::terrain());
    CHECK(!plazas.empty());
    if (!plazas.empty()) {
        CHECK(std::isfinite(plazas[0].pos[0]) && std::isfinite(plazas[0].pos[1]) && std::isfinite(plazas[0].pos[2]));
        CHECK(plazas[0].building != 1u && plazas[0].building != 2u);
    }
}

// ---------------------------------------------------------------- Task 4 Tests

void testShipThreeWatchCoverageAndHotBunking() {
    g_env.reset();
    std::vector<OsmWalkRoom> rooms = {
        makeRoom(1u, "Bridge",      72u,  0.0f,  0.0f, 20.0f, 20.0f),
        makeRoom(2u, "Engineering", 72u, 20.0f,  0.0f, 40.0f, 20.0f),
        makeRoom(3u, "Mess",        72u,  0.0f, 20.0f, 20.0f, 40.0f),
        makeRoom(4u, "Lounge",      72u, 20.0f, 20.0f, 40.0f, 40.0f),
        makeRoom(5u, "Quarters",    72u, 40.0f,  0.0f, 60.0f, 20.0f)
    };
    std::vector<OsmWalkEdge> edges = {
        makeDoor(1u, 1u, 2u, 20.0f, 10.0f),
        makeDoor(2u, 1u, 3u, 10.0f, 20.0f),
        makeDoor(3u, 2u, 4u, 30.0f, 20.0f),
        makeDoor(4u, 2u, 5u, 40.0f, 10.0f)
    };
    std::vector<OsmWalkSpot> spots = {
        makeSpot(1u, OSM_SPOT_BERTH, 5u, 45.0f,  6.0f),
        makeSpot(2u, OSM_SPOT_BERTH, 5u, 55.0f, 14.0f),
        makeSpot(3u, OSM_SPOT_GAME_TABLE, 4u, 30.0f, 30.0f)
    };
    const npc::ShipNavData nav = npc::ShipNav::buildFromRaw(400ull, 1u, rooms, edges, spots, {});

    std::unordered_map<uint64_t, uint32_t> berth_claims;
    std::vector<npc::RoutineProfile> profs;
    std::vector<npc::NpcRole> roles;
    uint32_t watch_counts[3] = { 0u, 0u, 0u };
    const npc::NpcRole role_order[3] = { npc::NpcRole::Officer, npc::NpcRole::Engineer, npc::NpcRole::Crew };
    uint32_t slot = 0u;
    for (int r = 0; r < 3; ++r) {
        for (uint32_t ord = 0; ord < 3u; ++ord) {
            const npc::RoutineProfile p = npc::RoutinePlanner::assignShipProfile(
                400ull, slot++, role_order[r], ord, nav, berth_claims);
            CHECK(p.watch_idx < 3u);
            if (p.watch_idx < 3u) ++watch_counts[p.watch_idx];
            profs.push_back(p);
            roles.push_back(role_order[r]);
        }
    }
    CHECK(watch_counts[0] == 3u && watch_counts[1] == 3u && watch_counts[2] == 3u);

    // At 02:00, 10:00, 18:00, exactly one full watch (3 crew) is on Work.
    for (float hr : { 2.0f, 10.0f, 18.0f }) {
        uint32_t working = 0u;
        for (size_t i = 0; i < profs.size(); ++i) {
            npc::RoutineInputs in;
            in.clock.hour_24 = hr;
            in.role = roles[i];
            in.is_city = false;
            const npc::RoutineEval ev = npc::RoutinePlanner::evaluate(profs[i], in);
            if (ev.package == npc::PackageKind::Work) ++working;
        }
        CHECK(working == 3u);
    }

    // Hot-bunking across different watches: multiple watches share the 2 berths without same-watch duplication on first 2 claims.
    CHECK(berth_claims.size() >= 4u);

    // ServiceDroid: Charging 2h every 10h, Work otherwise, never Sleep.
    const npc::RoutineProfile droid = npc::RoutinePlanner::assignShipProfile(
        400ull, 20u, npc::NpcRole::ServiceDroid, 0u, nav, berth_claims);
    uint32_t droid_charging_hrs = 0u;
    uint32_t droid_work_hrs = 0u;
    for (int h = 0; h < 24; ++h) {
        npc::RoutineInputs in;
        in.clock.hour_24 = static_cast<float>(h) + 0.5f;
        in.role = npc::NpcRole::ServiceDroid;
        in.is_city = false;
        const npc::RoutineEval ev = npc::RoutinePlanner::evaluate(droid, in);
        CHECK(ev.package != npc::PackageKind::Sleep);
        if (ev.package == npc::PackageKind::Charging) ++droid_charging_hrs;
        else if (ev.package == npc::PackageKind::Work) ++droid_work_hrs;
    }
    CHECK(droid_charging_hrs >= 2u && droid_charging_hrs <= 6u);
    CHECK(droid_work_hrs >= 16u);

    // Passenger: sleeps at 02:00, eats around 07:30 / 12:30 / 19:00.
    npc::RoutineProfile pax = npc::RoutinePlanner::assignShipProfile(
        400ull, 21u, npc::NpcRole::Passenger, 0u, nav, berth_claims);
    pax.stagger_hours = 0.0f;
    auto evalPax = [&](float hr) {
        npc::RoutineInputs in;
        in.clock.hour_24 = hr;
        in.role = npc::NpcRole::Passenger;
        in.is_city = false;
        return npc::RoutinePlanner::evaluate(pax, in).package;
    };
    CHECK(evalPax(2.0f) == npc::PackageKind::Sleep);
    CHECK(evalPax(7.5f) == npc::PackageKind::Meal);
    CHECK(evalPax(12.5f) == npc::PackageKind::Meal);
    CHECK(evalPax(19.0f) == npc::PackageKind::Meal);
}

void testCityShiftsAndBuildingAnchors() {
    g_env.reset();
    g_env.city.size = sizeof(OsmCityInfo);
    g_env.city.settlement_kind = OSM_SETTLEMENT_CITY;
    g_env.city.capitol_id = 55u;
    copyText(g_env.city.name, sizeof(g_env.city.name), "Cinder Vale");
    g_env.city.residents = 200u;
    g_env.buildings = {
        makeBuilding(1u,  20u,   0.0f,  0.0f, 40u,  0u), // Home
        makeBuilding(2u,  22u,  30.0f,  0.0f, 60u,  0u), // Apartment
        makeBuilding(3u,  75u,  60.0f,  0.0f,  0u, 50u), // Industrial
        makeBuilding(4u, 105u,  90.0f,  0.0f,  0u, 15u), // Cantina
        makeBuilding(5u, 121u, 120.0f,  0.0f,  0u, 20u), // Hospital (Civic)
        makeBuilding(6u, 128u, 150.0f,  0.0f,  0u, 20u, 0u, 1u), // Military
        makeBuilding(7u,   2u,  10.0f, 20.0f,  0u,  0u), // Infra
        makeBuilding(8u,  13u,  20.0f, 20.0f,  0u,  0u)  // Infra
    };
    g_env.roads = { makeRoad(-20.0f, -12.0f, 170.0f, -12.0f) };

    npc::CityNav cnav;
    cnav.refreshWorld(60.0f, 0.0f, 0.0f, true);
    const auto plazas = cnav.rankCityPlazas(npc::NavDomainKey::terrain());

    uint32_t day_n = 0u, eve_n = 0u, night_n = 0u;
    npc::RoutineProfile sample_day;
    bool has_day = false;
    for (uint32_t i = 0; i < 100u; ++i) {
        npc::NpcRole role = npc::NpcRole::Civilian;
        if (i % 10u == 0u) role = npc::NpcRole::Garrison;
        else if (i % 10u == 1u) role = npc::NpcRole::Shopkeeper;
        else if (i % 3u == 0u) role = npc::NpcRole::Worker;
        const npc::RoutineProfile p = npc::RoutinePlanner::assignCityProfile(
            55ull, i, role, npc::NavDomainKey::terrain(), cnav.buildings(), plazas);
        CHECK(p.home_building != 7u && p.home_building != 8u);
        CHECK(p.work_building != 7u && p.work_building != 8u);
        CHECK(p.hangout_building != 7u && p.hangout_building != 8u);
        if (p.shift == npc::ShiftKind::DayShift) {
            ++day_n;
            if (!has_day) { sample_day = p; has_day = true; }
        } else if (p.shift == npc::ShiftKind::EveningShift) {
            ++eve_n;
        } else if (p.shift == npc::ShiftKind::NightShift) {
            ++night_n;
        }
    }
    CHECK(day_n >= 55u && day_n <= 90u);
    CHECK(eve_n >= 4u);
    CHECK(night_n >= 4u);
    CHECK(has_day);

    sample_day.stagger_hours = 0.0f;
    npc::RoutineInputs in;
    in.is_city = true;
    in.role = npc::NpcRole::Civilian;
    in.clock.hour_24 = 2.0f;
    const npc::RoutineEval e_sleep = npc::RoutinePlanner::evaluate(sample_day, in);
    CHECK(e_sleep.package == npc::PackageKind::Sleep);
    CHECK(e_sleep.prefer_indoors);
    CHECK(e_sleep.target_building == sample_day.home_building);

    in.clock.hour_24 = 10.0f;
    const npc::RoutineEval e_work = npc::RoutinePlanner::evaluate(sample_day, in);
    CHECK(e_work.package == npc::PackageKind::Work);
    CHECK(e_work.target_building == sample_day.work_building);

    in.clock.hour_24 = 20.0f;
    const npc::RoutineEval e_leisure = npc::RoutinePlanner::evaluate(sample_day, in);
    CHECK(e_leisure.package == npc::PackageKind::Leisure);
    CHECK(e_leisure.target_building == sample_day.hangout_building);
}

void testPriorityPackageStackAndCommuteWindow() {
    npc::RoutineProfile prof;
    prof.watch_idx = 1u; // Beta watch W=8.0
    prof.shift = npc::ShiftKind::WatchBeta;
    prof.stagger_hours = 0.0f;
    prof.home_room_id = 5u;
    prof.work_room_id = 2u;
    prof.meal_room_id = 3u;
    prof.leisure_room_id = 4u;

    // Tier 1: Emergency overrides everything.
    npc::RoutineInputs in;
    in.clock.hour_24 = 10.0f;
    in.role = npc::NpcRole::Engineer;
    in.is_city = false;
    in.emergency_active = true;
    in.dialogue_open = true;
    in.post_event_active = true;
    const npc::RoutineEval t1 = npc::RoutinePlanner::evaluate(prof, in);
    CHECK(t1.package == npc::PackageKind::Emergency);
    CHECK(t1.priority_tier == 1u);

    // Tier 2: DirectInteraction overrides PostEventRecovery and Schedule.
    in.emergency_active = false;
    const npc::RoutineEval t2 = npc::RoutinePlanner::evaluate(prof, in);
    CHECK(t2.package == npc::PackageKind::DirectInteraction);
    CHECK(t2.priority_tier == 2u);

    // Tier 3: PostEventRecovery overrides Schedule.
    in.dialogue_open = false;
    const npc::RoutineEval t3 = npc::RoutinePlanner::evaluate(prof, in);
    CHECK(t3.package == npc::PackageKind::PostEventRecovery);
    CHECK(t3.priority_tier == 3u);

    // Tier 4: ScheduledPackage.
    in.post_event_active = false;
    const npc::RoutineEval t4 = npc::RoutinePlanner::evaluate(prof, in);
    CHECK(t4.package == npc::PackageKind::Work);
    CHECK(t4.priority_tier == 4u);
    CHECK(!t4.in_commute_window);
    CHECK(npc::RoutinePlanner::commuteWindowFraction(prof, 10.0f, false) < 0.0f);

    // Tier 5: FallbackIdle when anchor room is missing.
    npc::RoutineProfile bare = prof;
    bare.work_room_id = 0u;
    bare.home_room_id = 0u;
    bare.meal_room_id = 0u;
    bare.leisure_room_id = 0u;
    const npc::RoutineEval t5 = npc::RoutinePlanner::evaluate(bare, in);
    CHECK(t5.package == npc::PackageKind::FallbackIdle);
    CHECK(t5.priority_tier == 5u);

    // Commute window: 08:04 (4 min into Beta watch Work after Pre-Watch Meal).
    in.clock.hour_24 = 8.0f + (4.0f / 60.0f);
    const npc::RoutineEval comm = npc::RoutinePlanner::evaluate(prof, in);
    CHECK(comm.in_commute_window);
    const float frac = npc::RoutinePlanner::commuteWindowFraction(prof, in.clock.hour_24, false);
    CHECK(frac > 0.0f && frac < 1.0f);
    CHECK(comm.prev_room_id != comm.target_room_id);
}

void testRoutineMidnightWrapAndStagger() {
    // Review Focus #1: sweep [23.50..24.00) and [0.00..0.50] in 0.01h increments across all watches & shifts.
    const float staggers[3] = { -0.35f, 0.0f, 0.35f };
    for (int mode = 0; mode < 2; ++mode) {
        const bool is_city = (mode == 1);
        for (int sidx = 0; sidx < 3; ++sidx) {
            for (float stag : staggers) {
                npc::RoutineProfile p;
                p.watch_idx = static_cast<uint8_t>(sidx);
                p.shift = is_city ? (sidx == 0 ? npc::ShiftKind::DayShift
                                               : (sidx == 1 ? npc::ShiftKind::EveningShift : npc::ShiftKind::NightShift))
                                  : (sidx == 0 ? npc::ShiftKind::WatchAlpha
                                               : (sidx == 1 ? npc::ShiftKind::WatchBeta : npc::ShiftKind::WatchGamma));
                p.stagger_hours = stag;
                p.home_room_id = 5u; p.work_room_id = 2u; p.meal_room_id = 3u; p.leisure_room_id = 4u;
                p.home_building = 10u; p.work_building = 20u; p.hangout_building = 30u;

                npc::PackageKind prev = npc::PackageKind::FallbackIdle;
                npc::PackageKind prev2 = npc::PackageKind::FallbackIdle;
                uint32_t transitions = 0u;
                for (int step = 0; step <= 100; ++step) {
                    const float h = npc::SimClock::wrapHour24(23.50f + static_cast<float>(step) * 0.01f);
                    npc::RoutineInputs in;
                    in.clock.hour_24 = h;
                    in.role = is_city ? npc::NpcRole::Civilian : npc::NpcRole::Crew;
                    in.is_city = is_city;
                    const npc::RoutineEval ev = npc::RoutinePlanner::evaluate(p, in);
                    CHECK(ev.activity_label != nullptr);
                    const float cf = npc::RoutinePlanner::commuteWindowFraction(p, h, is_city);
                    CHECK(std::isfinite(cf));
                    if (step >= 1 && ev.package != prev) ++transitions;
                    if (step >= 2) {
                        // Zero 1-step A -> B -> A flicker at midnight boundary.
                        CHECK(!(ev.package == prev2 && ev.package != prev));
                    }
                    prev2 = prev;
                    prev = ev.package;
                }
                CHECK(transitions <= 2u);
            }
        }
    }
}

void testSocialGraphSymmetryAndNamedBanter() {
    std::vector<npc::SocialMemberSeed> members;
    for (uint32_t i = 0; i < 24u; ++i) {
        npc::SocialMemberSeed m;
        m.slot_idx = i;
        m.watch_idx = static_cast<uint8_t>(i % 3u);
        m.shift = (m.watch_idx == 0u) ? npc::ShiftKind::WatchAlpha
                                      : (m.watch_idx == 1u ? npc::ShiftKind::WatchBeta : npc::ShiftKind::WatchGamma);
        m.home_anchor = 100u + (i / 4u);
        m.work_anchor = 200u + (i % 4u);
        m.is_droid = (i >= 22u);
        members.push_back(m);
    }

    npc::SocialGraph g1;
    g1.build(777ull, members);
    npc::SocialGraph g2;
    g2.build(777ull, members);

    for (uint32_t i = 0; i < 24u; ++i) {
        const npc::SocialTies& t1 = g1.tiesFor(i);
        const npc::SocialTies& t2 = g2.tiesFor(i);
        CHECK(t1.count == t2.count);
        if (i >= 22u) {
            CHECK(t1.count == 0u);
        } else {
            CHECK(t1.count >= 1u && t1.count <= 3u);
        }
        for (uint32_t k = 0; k < t1.count; ++k) {
            const uint32_t peer = t1.peer_slot[k];
            CHECK(peer != i);
            CHECK(peer < 22u);
            CHECK(t2.peer_slot[k] == peer);
            CHECK(g1.areTied(i, peer));
            CHECK(g1.areTied(peer, i));
        }
    }

    for (npc::TieKind tk : { npc::TieKind::Watchmate, npc::TieKind::Coworker,
                             npc::TieKind::Household, npc::TieKind::Friend }) {
        const std::string line = npc::SocialGraph::buildNamedBanter(
            tk, npc::PackageKind::Leisure, 1u, "Mira", "red alert just stood down", 42u);
        CHECK(!line.empty());
        CHECK(line.size() <= 100u);
        CHECK(containsStr(line, "Mira"));
    }
}

// ---------------------------------------------------------------- Task 5 Tests

void testOsmmV1ParserValidAndRealBundledProps() {
    // 1. Synthesized valid v1 buffer.
    {
        const std::vector<uint8_t> syn = buildSyntheticOsmmV1();
        npc::ParsedOsmmV1 parsed;
        CHECK(npc::PropCache::parseOsmmV1(syn.data(), syn.size(), parsed));
        CHECK(parsed.positions.size() == 9u);
        CHECK(parsed.normals.size() == 9u);
        CHECK(parsed.uvs.size() == 6u);
        CHECK(parsed.indices.size() == 3u);
    }

    // 2. Real bundled .osmm assets from disk (probe common relative roots).
    static constexpr const char* kFiles[4] = {
        "prop_mug.osmm", "prop_datapad.osmm", "prop_wrench.osmm", "prop_crate.osmm"
    };
    static constexpr const char* kPrefixes[4] = {
        "kit/immersive-npcs/assets/", "assets/", "../assets/", "../../kit/immersive-npcs/assets/"
    };
    uint32_t found_real = 0u;
    for (const char* fname : kFiles) {
        std::vector<uint8_t> bytes;
        for (const char* pfx : kPrefixes) {
            if (readFileBytes(std::string(pfx) + fname, bytes)) break;
        }
        if (bytes.empty()) continue;
        ++found_real;
        npc::ParsedOsmmV1 parsed;
        CHECK(npc::PropCache::parseOsmmV1(bytes.data(), bytes.size(), parsed));
        const uint32_t vcount = static_cast<uint32_t>(parsed.positions.size() / 3u);
        CHECK(vcount > 0u);
        CHECK(parsed.normals.size() == vcount * 3u);
        CHECK(parsed.uvs.size() == vcount * 2u);
        CHECK(!parsed.indices.empty() && (parsed.indices.size() % 3u) == 0u);
        for (uint32_t idx : parsed.indices) {
            CHECK(idx < vcount);
        }
    }
    // When running from repo root (run.sh), all 4 bundled props are found; check 0 or 4.
    CHECK(found_real == 0u || found_real == 4u);
}

void testPropMappingMatchesSpec() {
    CHECK(npc::PropCache::propKindFor(npc::PackageKind::Meal, npc::NpcRole::Crew, npc::NpcState::Eat) == npc::PropKind::Mug);
    CHECK(npc::PropCache::propKindFor(npc::PackageKind::Leisure, npc::NpcRole::Passenger, npc::NpcState::Sit) == npc::PropKind::Mug);
    CHECK(npc::PropCache::propKindFor(npc::PackageKind::Work, npc::NpcRole::Officer, npc::NpcState::WorkConsole) == npc::PropKind::Datapad);
    CHECK(npc::PropCache::propKindFor(npc::PackageKind::Work, npc::NpcRole::Crew, npc::NpcState::Idle) == npc::PropKind::Datapad);
    CHECK(npc::PropCache::propKindFor(npc::PackageKind::Work, npc::NpcRole::Engineer, npc::NpcState::WorkKneel) == npc::PropKind::Wrench);
    CHECK(npc::PropCache::propKindFor(npc::PackageKind::Work, npc::NpcRole::RepairTech, npc::NpcState::WorkConsole) == npc::PropKind::Wrench);
    CHECK(npc::PropCache::propKindFor(npc::PackageKind::Work, npc::NpcRole::Engineer, npc::NpcState::Carry) == npc::PropKind::Crate);
    CHECK(npc::PropCache::propKindFor(npc::PackageKind::Sleep, npc::NpcRole::Crew, npc::NpcState::Sleep) == npc::PropKind::None);
    CHECK(npc::PropCache::propKindFor(npc::PackageKind::Emergency, npc::NpcRole::Crew, npc::NpcState::Brace) == npc::PropKind::None);
    CHECK(npc::PropCache::propKindFor(npc::PackageKind::Work, npc::NpcRole::Crew, npc::NpcState::Walk) == npc::PropKind::None);
}

void testPropCacheMalformedAndShutdownCleanup() {
    // Review Focus #3: malformed OSMM v1 buffers & osm_mesh_free leak check.
    npc::ParsedOsmmV1 parsed;
    const std::vector<uint8_t> good = buildSyntheticOsmmV1();

    CHECK(!npc::PropCache::parseOsmmV1(nullptr, 0u, parsed));
    CHECK(!npc::PropCache::parseOsmmV1(good.data(), 10u, parsed));

    std::vector<uint8_t> bad_magic = good;
    std::memcpy(bad_magic.data(), "NOPE", 4u);
    CHECK(!npc::PropCache::parseOsmmV1(bad_magic.data(), bad_magic.size(), parsed));

    std::vector<uint8_t> bad_ver = good;
    const uint32_t v99 = 99u;
    std::memcpy(bad_ver.data() + 4u, &v99, 4u);
    CHECK(!npc::PropCache::parseOsmmV1(bad_ver.data(), bad_ver.size(), parsed));

    CHECK(!npc::PropCache::parseOsmmV1(good.data(), good.size() - 4u, parsed));

    std::vector<uint8_t> bad_icount = good;
    const uint32_t i4 = 4u;
    std::memcpy(bad_icount.data() + 12u, &i4, 4u);
    CHECK(!npc::PropCache::parseOsmmV1(bad_icount.data(), bad_icount.size(), parsed));

    std::vector<uint8_t> oob_idx = good;
    const uint32_t big_idx = 5u;
    std::memcpy(oob_idx.data() + oob_idx.size() - 4u, &big_idx, 4u);
    CHECK(!npc::PropCache::parseOsmmV1(oob_idx.data(), oob_idx.size(), parsed));

    std::vector<uint8_t> overflow_v = good;
    const uint32_t huge_v = 0x40000000u;
    std::memcpy(overflow_v.data() + 8u, &huge_v, 4u);
    CHECK(!npc::PropCache::parseOsmmV1(overflow_v.data(), overflow_v.size(), parsed));

    std::vector<uint8_t> nan_pos = good;
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(nan_pos.data() + 16u, &qnan, 4u);
    CHECK(!npc::PropCache::parseOsmmV1(nan_pos.data(), nan_pos.size(), parsed));

    // Mock init + corrupt PNG + missing .osmm + shutdown cleanup.
    g_env.reset();
    populateMockPropAssets();
    // Corrupt one PNG and remove one .osmm to verify graceful handling without UB.
    g_env.pack_files[{ npc::PackLoader::kBuiltinPackId, "prop_wrench.png" }] = { 'B', 'A', 'D', '!' };
    g_env.pack_files.erase({ npc::PackLoader::kBuiltinPackId, "prop_crate.osmm" });

    npc::PackLoader packs;
    packs.loadDefaults();
    npc::PropCache cache;
    cache.init(packs);
    CHECK(cache.meshFor(npc::PropKind::Mug) != 0u);
    CHECK(cache.meshFor(npc::PropKind::Datapad) != 0u);
    CHECK(cache.meshFor(npc::PropKind::Crate) == 0u);
    CHECK(g_env.mesh_create_calls >= 2u);

    cache.shutdown();
    CHECK(g_env.mesh_free_calls == g_env.mesh_create_calls);
    CHECK(g_env.live_meshes.empty());
    CHECK(cache.meshFor(npc::PropKind::Mug) == 0u);
    CHECK(cache.meshFor(npc::PropKind::Datapad) == 0u);
    CHECK(cache.meshFor(npc::PropKind::Wrench) == 0u);
    CHECK(cache.meshFor(npc::PropKind::Crate) == 0u);
}

// ---------------------------------------------------------------- Task 6 Tests

void testShipInstantCatchUpAndNoMidRolloverTeleport() {
    g_env.reset();
    populateMockPropAssets();
    npc::PackLoader packs;
    packs.loadDefaults();
    npc::PropCache props;
    props.init(packs);

    const OsmShip ship = 10u;
    std::vector<OsmWalkRoom> rooms = {
        makeRoom(1u, "Bridge",      72u,  0.0f,  0.0f, 20.0f, 20.0f),
        makeRoom(2u, "Engineering", 72u, 20.0f,  0.0f, 40.0f, 20.0f),
        makeRoom(3u, "Mess",        72u,  0.0f, 20.0f, 20.0f, 40.0f),
        makeRoom(4u, "Lounge",      72u, 20.0f, 20.0f, 40.0f, 40.0f),
        makeRoom(5u, "Quarters",    72u, 40.0f,  0.0f, 60.0f, 20.0f)
    };
    std::vector<OsmWalkEdge> edges = {
        makeDoor(1u, 1u, 2u, 20.0f, 10.0f),
        makeDoor(2u, 1u, 3u, 10.0f, 20.0f),
        makeDoor(3u, 2u, 4u, 30.0f, 20.0f),
        makeDoor(4u, 2u, 5u, 40.0f, 10.0f)
    };
    std::vector<OsmWalkSpot> spots;
    for (uint32_t i = 0; i < 6u; ++i) {
        spots.push_back(makeSpot(10u + i, OSM_SPOT_BERTH, 5u,
                                 44.0f + static_cast<float>(i % 3u) * 5.0f,
                                 5.0f + static_cast<float>(i / 3u) * 8.0f));
    }
    spots.push_back(makeSpot(20u, OSM_SPOT_WORK, 1u, 10.0f, 10.0f));
    spots.push_back(makeSpot(21u, OSM_SPOT_WORK, 2u, 30.0f, 10.0f));
    spots.push_back(makeSpot(22u, OSM_SPOT_GAME_TABLE, 4u, 30.0f, 30.0f));

    const npc::ShipNavData nav = npc::ShipNav::buildFromRaw(500ull, ship, rooms, edges, spots, {});
    const OsmShipState st = makeShipState("ISV Horizon", 12u);
    std::vector<OsmRosterEntry> roster(12u);
    for (uint32_t i = 0; i < 12u; ++i) {
        roster[i].berth_id = i + 1u;
        roster[i].occ_id = 100u + i;
        std::snprintf(roster[i].occ_name, sizeof(roster[i].occ_name), "Crew %u", i + 1u);
    }

    npc::IdentityStore ids;
    npc::CrowdSim sim;
    sim.setPropCache(&props);
    OsmPlayerView pv = {};
    pv.parent_kind = OSM_FRAME_SHIP;
    pv.parent_handle = ship;
    pv.pos[0] = 20.0f; pv.pos[1] = 10.0f; pv.pos[2] = 0.0f;
    sim.setPlayerView(pv);

    npc::LocalClock clk;
    clk.hour_24 = 3.0f;
    sim.setShipClock(ship, clk);
    sim.syncShip(ship, nav, st, roster, ids, npc::Density::High, 0u);
    sim.tick(0.05f);

    const uint32_t count = sim.shipActorCount(ship);
    CHECK(count >= 6u);
    uint32_t sleeping_in_quarters = 0u;
    uint32_t working_with_prop = 0u;
    std::vector<float> prev_x(count), prev_y(count), prev_z(count);
    for (uint32_t i = 0; i < count; ++i) {
        npc::ActorDebugState dbg;
        CHECK(sim.debugGetShipActor(ship, i, dbg));
        if (dbg.active_package == npc::PackageKind::Sleep && dbg.room_id == 5u) ++sleeping_in_quarters;
        if (dbg.active_package == npc::PackageKind::Work && dbg.prop_mesh != 0u) ++working_with_prop;
        prev_x[i] = dbg.px; prev_y[i] = dbg.py; prev_z[i] = dbg.pz;
    }
    CHECK(sleeping_in_quarters >= 1u);
    CHECK(working_with_prop >= 1u);

    // Roll clock smoothly across 08:00 watch handover while ticking 0.05s: ZERO mid-rollover teleports!
    float max_step_ft = 0.0f;
    bool any_walked = false;
    for (int step = 0; step < 200; ++step) {
        clk.hour_24 = 7.5f + static_cast<float>(step) * (1.0f / 200.0f);
        sim.setShipClock(ship, clk);
        sim.tick(0.05f);
        for (uint32_t i = 0; i < count; ++i) {
            npc::ActorDebugState dbg;
            CHECK(sim.debugGetShipActor(ship, i, dbg));
            const float dx = dbg.px - prev_x[i];
            const float dy = dbg.py - prev_y[i];
            const float dz = dbg.pz - prev_z[i];
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (dist > max_step_ft) max_step_ft = dist;
            if (dbg.state == npc::NpcState::Walk) any_walked = true;
            prev_x[i] = dbg.px; prev_y[i] = dbg.py; prev_z[i] = dbg.pz;
        }
    }
    CHECK(max_step_ft <= 2.0f);
    CHECK(any_walked);

    sim.setPropCache(nullptr);
    props.shutdown();
}

void testSmallShipHotBunkAndSeatedSleepFallback() {
    g_env.reset();
    // Review Focus #2 + Major #4: zero berths, chairless Bridge + Lounge + Transporter only.
    const OsmShip ship = 11u;
    std::vector<OsmWalkRoom> rooms = {
        makeRoom(1u, "Bridge",      72u,  0.0f, 0.0f, 18.0f, 18.0f),
        makeRoom(2u, "Lounge",      72u, 18.0f, 0.0f, 36.0f, 18.0f),
        makeRoom(3u, "Transporter", 72u, 36.0f, 0.0f, 46.0f, 10.0f)
    };
    std::vector<OsmWalkEdge> edges = {
        makeDoor(1u, 1u, 2u, 18.0f, 9.0f),
        makeDoor(2u, 2u, 3u, 36.0f, 5.0f)
    };
    const npc::ShipNavData nav = npc::ShipNav::buildFromRaw(501ull, ship, rooms, edges, {}, {});
    const OsmShipState st = makeShipState("ISV Dart", 6u);
    npc::IdentityStore ids;
    npc::CrowdSim sim;

    uint32_t chairless_sleep_idle = 0u;
    for (float hr : { 2.0f, 7.5f, 10.0f, 12.5f, 18.0f, 20.5f }) {
        npc::LocalClock clk;
        clk.hour_24 = hr;
        sim.setShipClock(ship, clk);
        sim.syncShip(ship, nav, st, {}, ids, npc::Density::High, 0u);
        for (int t = 0; t < 10; ++t) sim.tick(0.1f);
        const uint32_t n = sim.shipActorCount(ship);
        CHECK(n > 0u);
        for (uint32_t i = 0; i < n; ++i) {
            npc::ActorDebugState dbg;
            CHECK(sim.debugGetShipActor(ship, i, dbg));
            // Without berths or seats: never lie flat in Sleep, NEVER air-sit or air-eat, never camp in Transporter.
            CHECK(dbg.state != npc::NpcState::Sleep);
            CHECK(dbg.state != npc::NpcState::Sit);
            CHECK(dbg.state != npc::NpcState::Eat);
            CHECK(dbg.clip_a != OSM_CLIP_SIT);
            CHECK(dbg.clip_a != OSM_CLIP_SIT_EAT);
            if (dbg.active_package == npc::PackageKind::Sleep &&
                dbg.state != npc::NpcState::Walk && dbg.state != npc::NpcState::Run) {
                CHECK(dbg.state == npc::NpcState::Idle);
                ++chairless_sleep_idle;
            }
            if (dbg.state != npc::NpcState::Walk && dbg.state != npc::NpcState::Run) {
                CHECK(dbg.room_id != 3u);
            }
        }
    }
    CHECK(chairless_sleep_idle >= 1u);

    // With actual kSpotSeat spots present (still zero berths), sleeping crew CAN reserve a seat and sit!
    const OsmShip seated_ship = 13u;
    std::vector<OsmWalkSpot> seats = {
        makeSpot(1u, OSM_SPOT_SEAT, 2u, 22.0f,  6.0f),
        makeSpot(2u, OSM_SPOT_SEAT, 2u, 28.0f,  6.0f),
        makeSpot(3u, OSM_SPOT_SEAT, 2u, 22.0f, 12.0f),
        makeSpot(4u, OSM_SPOT_SEAT, 2u, 28.0f, 12.0f)
    };
    const npc::ShipNavData seated_nav = npc::ShipNav::buildFromRaw(503ull, seated_ship, rooms, edges, seats, {});
    npc::LocalClock sleep_clk;
    sleep_clk.hour_24 = 2.0f;
    sim.setShipClock(seated_ship, sleep_clk);
    sim.syncShip(seated_ship, seated_nav, st, {}, ids, npc::Density::High, 0u);
    for (int t = 0; t < 10; ++t) sim.tick(0.1f);
    uint32_t seated_sleepers = 0u;
    for (uint32_t i = 0; i < sim.shipActorCount(seated_ship); ++i) {
        npc::ActorDebugState dbg;
        CHECK(sim.debugGetShipActor(seated_ship, i, dbg));
        CHECK(dbg.state != npc::NpcState::Sleep);
        if (dbg.active_package == npc::PackageKind::Sleep && dbg.state == npc::NpcState::Sit) {
            ++seated_sleepers;
        }
    }
    CHECK(seated_sleepers >= 1u);
}

void testPostEventRecoveryWindow() {
    g_env.reset();
    populateMockPropAssets();
    npc::PackLoader packs;
    packs.loadDefaults();
    npc::PropCache props;
    props.init(packs);

    const OsmShip ship = 12u;
    std::vector<OsmWalkRoom> rooms = {
        makeRoom(1u, "Bridge",      72u,  0.0f,  0.0f, 20.0f, 20.0f),
        makeRoom(2u, "Engineering", 72u, 20.0f,  0.0f, 40.0f, 20.0f),
        makeRoom(3u, "Lounge",      72u,  0.0f, 20.0f, 20.0f, 40.0f),
        makeRoom(4u, "Quarters",    72u, 20.0f, 20.0f, 40.0f, 40.0f)
    };
    std::vector<OsmWalkEdge> edges = {
        makeDoor(1u, 1u, 2u, 20.0f, 10.0f),
        makeDoor(2u, 1u, 3u, 10.0f, 20.0f),
        makeDoor(3u, 2u, 4u, 30.0f, 20.0f)
    };
    const npc::ShipNavData nav = npc::ShipNav::buildFromRaw(502ull, ship, rooms, edges, {}, {});
    OsmShipState st = makeShipState("ISV Sentinel", 10u, OSM_GREEN);
    npc::IdentityStore ids;
    npc::CrowdSim sim;
    sim.setPropCache(&props);
    npc::LocalClock clk;
    clk.hour_24 = 10.0f;
    sim.setShipClock(ship, clk);
    sim.syncShip(ship, nav, st, {}, ids, npc::Density::High, 0u);
    sim.tick(0.05f);

    OsmEvent red = {};
    red.size = sizeof(red);
    red.kind = OSM_EVENT_ALERT;
    red.value = static_cast<float>(OSM_RED);
    sim.onShipEvent(ship, red);
    sim.tick(0.1f);

    OsmEvent green = {};
    green.size = sizeof(green);
    green.kind = OSM_EVENT_ALERT;
    green.value = static_cast<float>(OSM_GREEN);
    sim.onShipEvent(ship, green);
    for (int i = 0; i < 10; ++i) sim.tick(0.1f);

    uint32_t in_recovery = 0u;
    const uint32_t n = sim.shipActorCount(ship);
    CHECK(n > 0u);
    for (uint32_t i = 0; i < n; ++i) {
        npc::ActorDebugState dbg;
        CHECK(sim.debugGetShipActor(ship, i, dbg));
        if (dbg.active_package == npc::PackageKind::PostEventRecovery) ++in_recovery;
    }
    CHECK(in_recovery >= 1u);

    // Advance past 300s recovery window -> returns to normal scheduled packages.
    for (int i = 0; i < 320; ++i) sim.tick(1.0f);
    uint32_t still_recovery = 0u;
    for (uint32_t i = 0; i < n; ++i) {
        npc::ActorDebugState dbg;
        CHECK(sim.debugGetShipActor(ship, i, dbg));
        if (dbg.active_package == npc::PackageKind::PostEventRecovery) ++still_recovery;
    }
    CHECK(still_recovery == 0u);

    // Step-down OSM_RED -> OSM_YELLOW -> OSM_GREEN also fires PostEventRecovery on reaching OSM_GREEN!
    sim.onShipEvent(ship, red);
    sim.tick(0.1f);
    OsmEvent yellow = {};
    yellow.size = sizeof(yellow);
    yellow.kind = OSM_EVENT_ALERT;
    yellow.value = static_cast<float>(OSM_YELLOW);
    sim.onShipEvent(ship, yellow);
    sim.tick(0.1f);
    sim.onShipEvent(ship, green);
    for (int i = 0; i < 10; ++i) sim.tick(0.1f);
    uint32_t stepped_recovery = 0u;
    for (uint32_t i = 0; i < n; ++i) {
        npc::ActorDebugState dbg;
        CHECK(sim.debugGetShipActor(ship, i, dbg));
        if (dbg.active_package == npc::PackageKind::PostEventRecovery) ++stepped_recovery;
    }
    CHECK(stepped_recovery >= 1u);

    sim.setPropCache(nullptr);
    props.shutdown();
}

void testUnfittedPowerPlantDialoguePreservationAndBareFloorNoAirSit() {
    g_env.reset();
    const OsmShip ship = 18u;
    std::vector<OsmWalkRoom> rooms = {
        makeRoom(1u, "Bridge", 72u,  0.0f, 0.0f, 20.0f, 20.0f),
        makeRoom(2u, "Mess",   72u, 20.0f, 0.0f, 40.0f, 20.0f)
    };
    // Preview encodes 68% air as 0.34f — must NOT trigger decompression (< 0.25f).
    rooms[0].air = 0.34f;
    rooms[1].air = 0.34f;
    std::vector<OsmWalkEdge> edges = { makeDoor(1u, 1u, 2u, 20.0f, 10.0f) };
    std::vector<OsmWalkSpot> spots = {
        makeSpot(1u, OSM_SPOT_SEAT, 2u, 26.0f, 10.0f),
        makeSpot(2u, OSM_SPOT_WORK, 1u, 10.0f, 10.0f)
    };
    const npc::ShipNavData nav = npc::ShipNav::buildFromRaw(518ull, ship, rooms, edges, spots, {});

    // (a) Green-alert ship with NO OSM_POWER_PLANT fitted (and on == 0) must NEVER enter Emergency.
    OsmShipState st = makeShipState("ISV Unfitted", 8u, OSM_GREEN);
    st.fitted = OSM_LIFE_SUPPORT; // no OSM_POWER_PLANT fitted
    st.on = OSM_LIFE_SUPPORT;

    npc::IdentityStore ids;
    npc::CrowdSim sim;
    npc::LocalClock clk;
    clk.hour_24 = 12.5f;
    sim.setShipClock(ship, clk);
    sim.syncShip(ship, nav, st, {}, ids, npc::Density::High, 0u);
    for (int t = 0; t < 10; ++t) sim.tick(0.1f);

    const uint32_t n = sim.shipActorCount(ship);
    CHECK(n >= 2u);
    for (uint32_t i = 0; i < n; ++i) {
        npc::ActorDebugState dbg;
        CHECK(sim.debugGetShipActor(ship, i, dbg));
        CHECK(dbg.active_package != npc::PackageKind::Emergency);
        CHECK(dbg.state != npc::NpcState::Brace);
        CHECK(dbg.outfit != OSM_OUTFIT_VACSUIT);
    }

    // (b) Opening and closing dialogue preserves the actor's reserved spot, package, and position (no eviction).
    npc::ActorDebugState target_before;
    CHECK(sim.debugGetShipActor(ship, 0u, target_before));
    const npc::PackageKind pkg_before = target_before.active_package;
    const uint32_t room_before = target_before.room_id;
    const float px_before = target_before.px;
    const float py_before = target_before.py;

    OsmPlayerView pv = {};
    pv.parent_kind = OSM_FRAME_SHIP;
    pv.parent_handle = ship;
    pv.pos[0] = px_before + 3.0f; pv.pos[1] = py_before; pv.pos[2] = target_before.pz;
    sim.setPlayerView(pv);

    sim.setDialogueActiveActor(target_before.actor_id);
    for (int t = 0; t < 5; ++t) sim.tick(0.1f);
    npc::ActorDebugState target_during;
    CHECK(sim.debugGetShipActor(ship, 0u, target_during));
    CHECK(target_during.active_package == pkg_before);

    sim.setDialogueActiveActor(0u);
    for (int t = 0; t < 5; ++t) sim.tick(0.1f);
    npc::ActorDebugState target_after;
    CHECK(sim.debugGetShipActor(ship, 0u, target_after));
    CHECK(target_after.active_package == pkg_before);
    CHECK(target_after.room_id == room_before);
    CHECK(target_after.target_room_id == target_before.target_room_id);

    // (d) Bare-floor Meal/Leisure/Sleep ship with zero seat spots never plays OSM_CLIP_SIT / OSM_CLIP_SIT_EAT.
    const OsmShip bare_ship = 19u;
    std::vector<OsmWalkRoom> bare_rooms = {
        makeRoom(1u, "Bridge", 72u,  0.0f, 0.0f, 20.0f, 20.0f),
        makeRoom(2u, "Mess",   72u, 20.0f, 0.0f, 40.0f, 20.0f),
        makeRoom(3u, "Lounge", 72u, 40.0f, 0.0f, 60.0f, 20.0f)
    };
    std::vector<OsmWalkEdge> bare_edges = {
        makeDoor(1u, 1u, 2u, 20.0f, 10.0f),
        makeDoor(2u, 2u, 3u, 40.0f, 10.0f)
    };
    const npc::ShipNavData bare_nav = npc::ShipNav::buildFromRaw(519ull, bare_ship, bare_rooms, bare_edges, {}, {});
    OsmShipState bare_st = makeShipState("ISV Bare", 8u, OSM_GREEN);
    for (float hr : { 2.0f, 7.5f, 12.5f, 19.0f, 21.0f }) {
        npc::LocalClock bclk;
        bclk.hour_24 = hr;
        sim.setShipClock(bare_ship, bclk);
        sim.syncShip(bare_ship, bare_nav, bare_st, {}, ids, npc::Density::High, 0u);
        for (int t = 0; t < 25; ++t) sim.tick(0.2f);
        for (uint32_t i = 0; i < sim.shipActorCount(bare_ship); ++i) {
            npc::ActorDebugState dbg;
            CHECK(sim.debugGetShipActor(bare_ship, i, dbg));
            CHECK(dbg.clip_a != OSM_CLIP_SIT);
            CHECK(dbg.clip_a != OSM_CLIP_SIT_EAT);
        }
    }
}

void testCityStable24hRosterVirtualCommuteAndDoorwayStagger() {
    g_env.reset();
    g_env.city.size = sizeof(OsmCityInfo);
    g_env.city.settlement_kind = OSM_SETTLEMENT_CITY;
    g_env.city.capitol_id = 70u;
    copyText(g_env.city.name, sizeof(g_env.city.name), "Vespera");
    g_env.city.residents = 120u;
    g_env.city.has_air = 1u;
    g_env.city.has_morale = 1u;
    g_env.city.morale_x100 = 85.0f;
    g_env.city.sun_level = 1.0f;

    g_env.buildings = {
        makeBuilding(10u, 20u, -400.0f, 0.0f, 80u,  0u, 0u), // Home outside 512x512 grid around (0,0)
        makeBuilding(20u, 75u,   20.0f, 0.0f,  0u, 80u, 0u), // Work inside grid (unloaded)
        makeBuilding(30u,  1u,    0.0f, 30.0f, 0u,  0u, 0u)  // TownSquare
    };
    g_env.roads = { makeRoad(-420.0f, -10.0f, 60.0f, -10.0f, 16.0f) };

    npc::CityNav cnav;
    cnav.refreshWorld(0.0f, 0.0f, 0.0f, true);

    // Stable 24h resident count: noon == midnight.
    OsmCityInfo noon_ci = g_env.city; noon_ci.sun_level = 1.0f;
    OsmCityInfo night_ci = g_env.city; night_ci.sun_level = 0.0f;
    CHECK(npc::CityNav::computeTargetCityNpcCount(noon_ci, cnav.buildings(), npc::Density::Medium) ==
          npc::CityNav::computeTargetCityNpcCount(night_ci, cnav.buildings(), npc::Density::Medium));

    npc::IdentityStore ids;
    npc::CrowdSim sim;
    OsmPlayerView pv = {};
    pv.parent_kind = OSM_FRAME_WORLD;
    sim.setPlayerView(pv);

    // At 02:00, DayShift residents spawn IndoorsHidden in Home(10) and are omitted from world instances.
    npc::LocalClock clk;
    clk.hour_24 = 2.0f;
    clk.is_night = true;
    sim.setCityClock(clk);
    sim.syncWorld(cnav, night_ci, ids, npc::Density::Medium);
    sim.tick(0.05f);

    const uint32_t total_n = sim.worldActorCount();
    CHECK(total_n >= 10u);
    uint32_t hidden_home = 0u;
    for (uint32_t i = 0; i < total_n; ++i) {
        npc::ActorDebugState dbg;
        CHECK(sim.debugGetWorldActor(i, dbg));
        if (dbg.city_loc == npc::CityLocationMode::IndoorsHidden && dbg.bound_building == 10u) {
            ++hidden_home;
        }
    }
    CHECK(hidden_home >= 4u);
    std::vector<OsmActorInstance> night_inst;
    sim.buildWorldInstances(night_inst);
    CHECK(night_inst.size() <= total_n - hidden_home);

    // Advance clock to 08:30 (well inside DayShift Work past any +-0.35h stagger) and tick!
    clk.hour_24 = 8.5f;
    clk.is_night = false;
    sim.setCityClock(clk);

    // Check doorway stagger on early ticks: not all hidden residents pop out in a single tick.
    sim.tick(0.25f);
    uint32_t exited_tick1 = 0u;
    for (uint32_t i = 0; i < total_n; ++i) {
        npc::ActorDebugState dbg;
        CHECK(sim.debugGetWorldActor(i, dbg));
        if (dbg.city_loc == npc::CityLocationMode::Outdoors) ++exited_tick1;
    }
    // Tick enough time for 0.2 Hz hidden checks + 2.5s stagger + virtual commute across 420 ft (~100s at ~4.5 ft/s).
    bool saw_virtual_progress = false;
    uint32_t hidden_work = 0u;
    for (int step = 0; step < 300; ++step) {
        sim.tick(0.5f);
        for (uint32_t i = 0; i < total_n; ++i) {
            npc::ActorDebugState dbg;
            if (!sim.debugGetWorldActor(i, dbg)) continue;
            if (dbg.city_loc == npc::CityLocationMode::Outdoors && dbg.px > -380.0f && dbg.px < -50.0f) {
                saw_virtual_progress = true;
            }
        }
    }
    for (uint32_t i = 0; i < total_n; ++i) {
        npc::ActorDebugState dbg;
        CHECK(sim.debugGetWorldActor(i, dbg));
        if (dbg.city_loc == npc::CityLocationMode::IndoorsHidden && dbg.bound_building == 20u) {
            ++hidden_work;
        }
    }
    CHECK(exited_tick1 < total_n);
    CHECK(saw_virtual_progress || hidden_work >= 1u);
    CHECK(hidden_work >= 1u);
}

void testIncrementalReconcileAndReservationRelease() {
    g_env.reset();
    // Review Focus #5: density drop preserves surviving actor_id/pos & releases trimmed reservations.
    const OsmShip ship = 15u;
    std::vector<OsmWalkRoom> rooms = {
        makeRoom(1u, "Bridge",      72u,  0.0f,  0.0f, 20.0f, 20.0f),
        makeRoom(2u, "Engineering", 72u, 20.0f,  0.0f, 40.0f, 20.0f),
        makeRoom(3u, "Mess",        72u,  0.0f, 20.0f, 20.0f, 40.0f),
        makeRoom(4u, "Quarters",    72u, 20.0f, 20.0f, 40.0f, 40.0f)
    };
    std::vector<OsmWalkEdge> edges = {
        makeDoor(1u, 1u, 2u, 20.0f, 10.0f),
        makeDoor(2u, 1u, 3u, 10.0f, 20.0f),
        makeDoor(3u, 2u, 4u, 30.0f, 20.0f)
    };
    std::vector<OsmWalkSpot> spots;
    for (uint32_t i = 0; i < 4u; ++i) {
        spots.push_back(makeSpot(1u + i, OSM_SPOT_BERTH, 4u, 24.0f + static_cast<float>(i) * 3.5f, 28.0f));
        spots.push_back(makeSpot(10u + i, OSM_SPOT_SEAT, 3u,  4.0f + static_cast<float>(i) * 3.5f, 28.0f));
    }
    const npc::ShipNavData nav = npc::ShipNav::buildFromRaw(515ull, ship, rooms, edges, spots, {});
    const OsmShipState st = makeShipState("ISV Endurance", 20u);

    npc::IdentityStore ids;
    npc::CrowdSim sim;
    npc::LocalClock clk;
    clk.hour_24 = 12.0f;
    sim.setShipClock(ship, clk);
    sim.syncShip(ship, nav, st, {}, ids, npc::Density::Crowded, 0u);
    for (int i = 0; i < 10; ++i) sim.tick(0.05f);

    const uint32_t n_crowded = sim.shipActorCount(ship);
    CHECK(n_crowded >= 6u);
    npc::ActorDebugState before0;
    CHECK(sim.debugGetShipActor(ship, 0u, before0));

    // Drop Crowded -> Low: surviving slot 0 keeps identical actor_id & position.
    sim.syncShip(ship, nav, st, {}, ids, npc::Density::Low, 0u);
    const uint32_t n_low = sim.shipActorCount(ship);
    CHECK(n_low > 0u && n_low < n_crowded);
    npc::ActorDebugState after0;
    CHECK(sim.debugGetShipActor(ship, 0u, after0));
    CHECK(after0.actor_id == before0.actor_id);
    const float dx = after0.px - before0.px;
    const float dy = after0.py - before0.py;
    const float dz = after0.pz - before0.pz;
    CHECK(std::sqrt(dx * dx + dy * dy + dz * dz) < 0.01f);

    // Trigger Red Alert then recover cleanly without leaking reservations when re-expanding to Crowded.
    OsmEvent red = {};
    red.size = sizeof(red);
    red.kind = OSM_EVENT_ALERT;
    red.value = static_cast<float>(OSM_RED);
    sim.onShipEvent(ship, red);
    for (int i = 0; i < 5; ++i) sim.tick(0.1f);

    OsmEvent green = {};
    green.size = sizeof(green);
    green.kind = OSM_EVENT_ALERT;
    green.value = static_cast<float>(OSM_GREEN);
    sim.onShipEvent(ship, green);
    sim.syncShip(ship, nav, st, {}, ids, npc::Density::Crowded, 0u);
    for (int i = 0; i < 10; ++i) sim.tick(0.1f);
    CHECK(sim.shipActorCount(ship) == n_crowded);
    npc::ActorDebugState after_reexpand0;
    CHECK(sim.debugGetShipActor(ship, 0u, after_reexpand0));
    CHECK(after_reexpand0.actor_id == before0.actor_id);
}

// ---------------------------------------------------------------- Task 7 Tests

void testBuildingInteriorPromotionCapAndDemotion() {
    g_env.reset();
    const OsmBuilding bld = 77u;
    g_env.city.size = sizeof(OsmCityInfo);
    g_env.city.settlement_kind = OSM_SETTLEMENT_CITY;
    g_env.city.capitol_id = 77u;
    copyText(g_env.city.name, sizeof(g_env.city.name), "Haven Tower");
    g_env.city.residents = 150u;
    g_env.city.sun_level = 0.01f;
    g_env.buildings = {
        makeBuilding(bld, 20u,  0.0f,  0.0f, 150u, 0u, 1u),
        makeBuilding(78u, 75u, 40.0f,  0.0f,   0u, 40u, 0u)
    };
    g_env.roads = { makeRoad(-30.0f, -12.0f, 70.0f, -12.0f) };
    g_env.bld_rooms[bld] = {
        makeRoom(1u, "Lobby",    72u,  0.0f, 0.0f, 20.0f, 20.0f),
        makeRoom(2u, "Quarters", 72u, 20.0f, 0.0f, 40.0f, 20.0f)
    };
    g_env.bld_edges[bld] = { makeDoor(1u, 1u, 2u, 20.0f, 10.0f) };
    g_env.bld_spots[bld] = {
        makeSpot(1u, OSM_SPOT_BERTH, 2u, 25.0f,  6.0f),
        makeSpot(2u, OSM_SPOT_BERTH, 2u, 32.0f, 14.0f),
        makeSpot(3u, OSM_SPOT_SEAT,  1u, 10.0f, 10.0f)
    };

    npc::CityNav cnav;
    cnav.refreshWorld(0.0f, 0.0f, 0.0f, true);
    const npc::ShipNavData* interior = cnav.getOrBuildInteriorNav(bld);
    CHECK(interior != nullptr && interior->rooms.size() == 2u);

    npc::IdentityStore ids;
    npc::CrowdSim sim;
    npc::LocalClock clk;
    clk.hour_24 = 2.0f;
    clk.is_night = true;
    sim.setCityClock(clk);
    sim.debugSetWorldActorCount(cnav, g_env.city, ids, 32u);
    sim.tick(0.05f);

    uint32_t hidden_77 = 0u;
    for (uint32_t i = 0; i < sim.worldActorCount(); ++i) {
        npc::ActorDebugState dbg;
        CHECK(sim.debugGetWorldActor(i, dbg));
        if (dbg.city_loc == npc::CityLocationMode::IndoorsHidden && dbg.bound_building == bld) {
            ++hidden_77;
        }
    }
    CHECK(hidden_77 >= 16u);

    // Promote active interior -> strictly capped at <= 16 actors!
    sim.setActiveBuildingInterior(bld, interior, 10.0);
    const uint32_t promoted = sim.buildingActorCount(bld);
    CHECK(promoted > 0u && promoted <= npc::CrowdSim::kMaxInteriorActorsPerBuilding);
    CHECK(promoted == npc::CrowdSim::kMaxInteriorActorsPerBuilding);

    std::vector<OsmActorInstance> bld_inst;
    sim.buildBuildingInstances(bld, bld_inst);
    CHECK(bld_inst.size() == promoted);
    std::set<uint32_t> promoted_ids;
    for (const auto& inst : bld_inst) {
        promoted_ids.insert(inst.actor_id);
        CHECK(inst.xform[3] >= -1.0f && inst.xform[3] <= 41.0f);
        CHECK(inst.xform[7] >= -1.0f && inst.xform[7] <= 21.0f);
    }

    // World instances must omit all promoted & hidden interior residents.
    std::vector<OsmActorInstance> world_inst;
    sim.buildWorldInstances(world_inst);
    for (const auto& wi : world_inst) {
        CHECK(promoted_ids.count(wi.actor_id) == 0u);
    }

    // Tick interior actors: stay within interior room bounds.
    for (int t = 0; t < 20; ++t) sim.tick(0.05f);
    bld_inst.clear();
    sim.buildBuildingInstances(bld, bld_inst);
    for (const auto& inst : bld_inst) {
        CHECK(inst.xform[3] >= -1.0f && inst.xform[3] <= 41.0f);
        CHECK(inst.xform[7] >= -1.0f && inst.xform[7] <= 21.0f);
    }

    // Demote back to IndoorsHidden preserving actor_id & slot_idx.
    sim.setActiveBuildingInterior(0u, nullptr, 13.0);
    CHECK(sim.buildingActorCount(bld) == 0u);
    for (uint32_t aid : promoted_ids) {
        npc::ActorDebugState dbg;
        CHECK(sim.debugGetWorldActorById(aid, dbg));
        CHECK(dbg.city_loc == npc::CityLocationMode::IndoorsHidden);
        CHECK(dbg.bound_building == bld);
    }
}

// ---------------------------------------------------------------- Task 8 Tests

void testScheduleAwareDialogueAndNamedBanter() {
    g_env.reset();
    npc::PackLoader packs;
    packs.loadDefaults();
    npc::StructuredDialogueProvider provider(&packs);

    npc::DialogueRequest req;
    req.actor_id = 501u;
    req.slot_idx = 3u;
    req.name = "Ivar Mercer";
    req.role = "Engineer";
    req.trait = npc::Trait::Methodical;
    req.live_world_snapshot.is_ship = true;
    req.live_world_snapshot.has_ship_state = true;
    req.live_world_snapshot.ship_state = makeShipState("ISV Horizon", 12u, OSM_GREEN);
    req.live_world_snapshot.room_name = "Engineering";
    req.live_world_snapshot.place_name = "Vega Sector";
    req.routine.valid = true;
    req.routine.active_package = npc::PackageKind::Work;
    req.routine.watch_idx = 1u;
    req.routine.local_hour_24 = 10.5f;
    req.routine.activity_label = "on Beta Watch";
    req.routine.home_label = "Quarters";
    req.routine.work_label = "Engineering";
    req.routine.companion_name = "Mira Vance";
    req.routine.recent_event_note = "red alert just stood down";

    auto ask = [&](const char* input, uint64_t id) -> std::string {
        req.player_input = input;
        provider.requestAsync(req, id);
        npc::DialogueReply rep;
        CHECK(provider.pollReply(id, rep));
        CHECK(!rep.lines.empty());
        if (rep.lines.empty()) return {};
        CHECK(rep.lines[0].size() <= 255u);
        return rep.lines[0];
    };

    const std::string greet = ask("greeting", 1u);
    CHECK(containsStr(greet, "Beta Watch"));
    CHECK(containsStr(greet, "Engineering"));

    const std::string status = ask("Status / News", 2u);
    CHECK(containsStr(status, "Beta Watch"));
    CHECK(containsStr(status, "red alert just stood down"));

    const std::string chat = ask("Chat", 3u);
    CHECK(containsStr(chat, "Mira Vance"));

    const std::string clear_ord = ask("Clear this room", 4u);
    CHECK(containsStr(clear_ord, "watch rollover") || containsStr(clear_ord, "Carry On"));

    const std::string ease_ord = ask("Stand at ease", 5u);
    CHECK(containsStr(ease_ord, "watch rollover") || containsStr(ease_ord, "Carry On"));

    // Named banter: bubble-only channel, cloak silence, dedup ring.
    npc::DialogueEngine engine;
    engine.attachPacks(&packs);
    engine.setChatterMode(npc::ChatterMode::Normal);

    CHECK(!engine.tryEmitNamedBanter(501u, 2u, "Engineering",
                                     "Rough Beta watch, Mira Vance?", true, false, false, 10.0));
    CHECK(g_env.bubbles.empty());

    CHECK(engine.tryEmitNamedBanter(501u, 2u, "Engineering",
                                    "Rough Beta watch, Mira Vance?", false, false, false, 10.0));
    CHECK(g_env.bubbles.size() == 1u);
    CHECK(containsStr(g_env.bubbles[0].text, "Mira Vance"));

    // Duplicate within 120s window blocked by dedup ring even in a different room.
    CHECK(!engine.tryEmitNamedBanter(502u, 3u, "Mess",
                                     "Rough Beta watch, Mira Vance?", false, false, false, 30.0));
    CHECK(g_env.bubbles.size() == 1u);
}

void testPerf250CityNpcsWithRadiantRoutines() {
    g_env.reset();
    populateMockPropAssets();
    npc::PackLoader packs;
    packs.loadDefaults();
    npc::PropCache props;
    props.init(packs);

    g_env.city.size = sizeof(OsmCityInfo);
    g_env.city.settlement_kind = OSM_SETTLEMENT_CITY;
    g_env.city.capitol_id = 900u;
    copyText(g_env.city.name, sizeof(g_env.city.name), "Metro Prime");
    copyText(g_env.city.resident_species, sizeof(g_env.city.resident_species), "human");
    g_env.city.residents = 1000u;
    g_env.city.employed = 700u;
    g_env.city.has_air = 1u;
    g_env.city.has_morale = 1u;
    g_env.city.morale_x100 = 88.0f;
    g_env.city.sun_level = 0.85f;

    const uint32_t industries[8] = { 20u, 22u, 75u, 105u, 121u, 128u, 1u, 104u };
    for (uint32_t i = 0; i < 40u; ++i) {
        const float gx = static_cast<float>(static_cast<int>(i % 8u) - 4) * 52.0f;
        const float gy = static_cast<float>(static_cast<int>(i / 8u) - 2) * 52.0f;
        const uint32_t ind = industries[i % 8u];
        const uint32_t res = (ind == 20u || ind == 22u) ? 40u : 0u;
        const uint32_t wrk = (ind == 75u || ind == 105u || ind == 121u || ind == 128u || ind == 104u) ? 25u : 0u;
        g_env.buildings.push_back(makeBuilding(i + 1u, ind, gx, gy, res, wrk, 0u, ind == 128u ? 1u : 0u));
    }
    for (int r = -2; r <= 2; ++r) {
        const float y = static_cast<float>(r) * 52.0f - 16.0f;
        g_env.roads.push_back(makeRoad(-220.0f, y, 220.0f, y, 14.0f));
    }
    for (int c = -4; c <= 4; ++c) {
        const float x = static_cast<float>(c) * 52.0f - 16.0f;
        g_env.roads.push_back(makeRoad(x, -160.0f, x, 160.0f, 14.0f));
    }

    npc::CityNav cnav;
    cnav.refreshWorld(0.0f, 0.0f, 0.0f, true);

    npc::IdentityStore ids;
    npc::CrowdSim sim;
    sim.setPropCache(&props);
    OsmPlayerView pv = {};
    pv.parent_kind = OSM_FRAME_WORLD;
    sim.setPlayerView(pv);

    npc::SimClock clk_gen;
    clk_gen.setDayCycle(npc::DayCycleSetting::Fast24m);
    npc::LocalClock clk = clk_gen.updateCityClock(900ull, 0.0, g_env.city, nullptr);
    sim.setCityClock(clk);
    sim.debugSetWorldActorCount(cnav, g_env.city, ids, 250u);
    CHECK(sim.worldActorCount() == 250u);

    // Warmup 20 ticks.
    for (int i = 0; i < 20; ++i) {
        sim.tick(0.05f);
    }

    // Time 200 ticks across daytime rush (07:30..12:00) and night rollover (21:00..23:30).
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 200; ++i) {
        if (i < 100) {
            clk.hour_24 = 7.5f + static_cast<float>(i) * 0.045f;
            clk.is_night = false;
        } else {
            clk.hour_24 = 21.0f + static_cast<float>(i - 100) * 0.025f;
            clk.is_night = (clk.hour_24 >= 21.5f);
        }
        sim.setCityClock(clk);
        sim.tick(0.05f);
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double avg_ms = total_ms / 200.0;
    std::printf("[perf] 250 city NPCs radiant routines: %.4f ms/tick (200 ticks = %.2f ms)\n",
                avg_ms, total_ms);
    CHECK(avg_ms <= 0.25);

    sim.setPropCache(nullptr);
    props.shutdown();
}

} // namespace

int main() {
    testZoneMarkerGatherMealSleep();
    testShipClockDeterminismAndPeriods();
    testCitySolarClockPriorityAndHysteresis();
    testRoomSuitabilityFiveTiers();
    testStageBNoDwellRingsAndWorkPerimeter();
    testCityBuildingClassifierAndPlazas();
    testScorerDegenerateShipAndOutpost();
    testShipThreeWatchCoverageAndHotBunking();
    testCityShiftsAndBuildingAnchors();
    testPriorityPackageStackAndCommuteWindow();
    testRoutineMidnightWrapAndStagger();
    testSocialGraphSymmetryAndNamedBanter();
    testOsmmV1ParserValidAndRealBundledProps();
    testPropMappingMatchesSpec();
    testPropCacheMalformedAndShutdownCleanup();
    testShipInstantCatchUpAndNoMidRolloverTeleport();
    testSmallShipHotBunkAndSeatedSleepFallback();
    testPostEventRecoveryWindow();
    testUnfittedPowerPlantDialoguePreservationAndBareFloorNoAirSit();
    testCityStable24hRosterVirtualCommuteAndDoorwayStagger();
    testIncrementalReconcileAndReservationRelease();
    testBuildingInteriorPromotionCapAndDemotion();
    testScheduleAwareDialogueAndNamedBanter();
    testPerf250CityNpcsWithRadiantRoutines();

    if (g_failures > 0) {
        std::fprintf(stderr, "routine_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("routine_test: ALL TESTS PASSED\n");
    return 0;
}

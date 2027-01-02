// SPDX-License-Identifier: MIT
// Headless unit & integration tests for DialogueEngine, DialogueProvider seam,
// Soundscape, and mod entry (main.cpp) under OSM API 1.3.

#include "dialogue.h"
#include "identity.h"
#include "nav_city.h"
#include "nav_ship.h"
#include "osm.h"
#include "pack_loader.h"
#include "sim_crowd.h"
#include "soundscape.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

static_assert(sizeof(OsmShipState) == 600, "OsmShipState ABI size must be 600 bytes");
static_assert(offsetof(OsmShipState, structure) == 20, "OsmShipState.structure must stay at offset 20");
static_assert(offsetof(OsmShipState, ship_structure) == 520, "OsmShipState.ship_structure must be at offset 520");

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

// ---------------------------------------------------------------- Mock OsmHost

struct BubbleRecord {
    uint32_t actor_id = 0;
    std::string text;
    float duration_s = 0.0f;
    uint32_t style = 0;
};

struct LoadedSound {
    OsmSound handle = 0;
    std::string pack_id;
    std::string file;
    uint32_t channel = 0;
    bool freed = false;
};

struct ActiveVoice {
    uint32_t voice = 0;
    OsmSound sound = 0;
    uint32_t channel = 0;
    std::string file;
    uint32_t frame_kind = 0;
    uint32_t frame_handle = 0;
    float at[3] = { 0.0f, 0.0f, 0.0f };
    bool has_pos = false;
    float gain = 0.0f;
    float pitch = 1.0f;
    uint32_t flags = 0;
    bool playing = true;
};

struct SubmittedBatch {
    uint32_t frame_kind = 0;
    uint32_t frame_handle = 0;
    std::vector<OsmActorInstance> instances;
};

struct MockHostEnv {
    OsmHost table = {};
    OsmMod mod = {};
    std::map<std::string, std::string> options;
    std::map<std::string, std::vector<uint8_t>> store;
    std::vector<std::string> logs;

    // Ships & world
    std::map<OsmShip, OsmShipState> ship_states;
    std::map<OsmShip, std::vector<OsmWalkRoom>> ship_rooms;
    std::map<OsmShip, std::vector<OsmWalkEdge>> ship_edges;
    std::map<OsmShip, std::vector<OsmWalkSpot>> ship_spots;
    std::map<OsmShip, std::vector<OsmRosterEntry>> ship_roster;
    std::map<OsmShip, std::vector<OsmTaggedPart>> ship_tagged;
    std::map<OsmShip, std::vector<OsmStation>> ship_stations;
    OsmCityInfo city = {};
    OsmWorldFrame world_frame = {};
    std::vector<OsmBuildingInfo> buildings;
    std::vector<OsmRoadSegment> roads;
    std::vector<OsmFenceSegment> fences;
    std::map<OsmBuilding, std::vector<OsmWalkRoom>> bld_rooms;
    std::map<OsmBuilding, std::vector<OsmWalkEdge>> bld_edges;
    std::map<OsmBuilding, std::vector<OsmWalkSpot>> bld_spots;
    std::map<OsmBuilding, std::vector<OsmTaggedPart>> bld_tagged;
    std::map<std::pair<std::string, std::string>, std::vector<uint8_t>> pack_files;
    std::vector<OsmServerActor> server_actors;
    OsmPlayerView player = {};
    OsmWhere where = {};

    // Recorded calls
    uint32_t next_arch = 1;
    std::set<OsmArchetype> live_archetypes;
    std::vector<std::string> archetype_species_keys;
    uint32_t next_mesh = 1;
    std::set<OsmMesh> live_meshes;
    uint32_t next_clip = 1;
    std::map<std::string, OsmClip> clips;
    std::vector<SubmittedBatch> submissions;
    std::vector<BubbleRecord> bubbles;
    std::vector<OsmDialogueCard> opened_cards;
    uint32_t card_close_calls = 0;
    bool card_open = false;
    uint32_t last_prompt_actor = 0;
    std::string last_prompt_key;
    std::string last_prompt_text;
    std::vector<uint32_t> walker_mode_calls;
    uint32_t walker_mode = 0;
    std::map<OsmShip, uint32_t> ship_paces;
    std::map<OsmShip, uint32_t> ship_pace_calls;
    std::map<OsmShip, int> ship_aboard_map;
    std::map<OsmShip, uint32_t> ship_walk_rooms_calls;

    // Audio
    uint32_t next_sound = 1;
    uint32_t next_voice = 1;
    std::map<OsmSound, LoadedSound> sounds;
    std::map<uint32_t, ActiveVoice> voices;

    uint32_t liveVoiceCount() const {
        uint32_t c = 0;
        for (const auto& kv : voices) {
            if (kv.second.playing) ++c;
        }
        return c;
    }

    const ActiveVoice* findVoiceByFile(const char* file) const {
        for (const auto& kv : voices) {
            if (kv.second.playing && kv.second.file == file) return &kv.second;
        }
        return nullptr;
    }

    void reset() {
        *this = MockHostEnv{};
        std::memset(&table, 0, sizeof(table));
        table.size = sizeof(OsmHost);
        table.version = OSM_API_VERSION;
        table.self = this;
        table.log = &fnLog;
        table.option = &fnOption;
        table.ship_state = &fnShipState;
        table.ship_aboard = &fnShipAboard;
        table.ship_pace = &fnShipPace;
        table.ship_walk_rooms = &fnShipWalkRooms;
        table.ship_walk_edges = &fnShipWalkEdges;
        table.ship_walk_spots = &fnShipWalkSpots;
        table.ship_roster = &fnShipRoster;
        table.parts_tagged = &fnPartsTagged;
        table.stations = &fnShipStations;
        table.city_info = &fnCityInfo;
        table.city_buildings = &fnCityBuildings;
        table.world_roads = &fnWorldRoads;
        table.city_fences = &fnCityFences;
        table.building_walk_rooms = &fnBuildingWalkRooms;
        table.building_walk_edges = &fnBuildingWalkEdges;
        table.building_walk_spots = &fnBuildingWalkSpots;
        table.building_parts_tagged = &fnBuildingPartsTagged;
        table.world_surface_sample = &fnWorldSurfaceSample;
        table.world_frame = &fnWorldFrame;
        table.where = &fnWhere;
        table.player_view = &fnPlayerView;
        table.pack_file = &fnPackFile;
        table.image_decode = &fnImageDecode;
        table.mesh_create = &fnMeshCreate;
        table.mesh_free = &fnMeshFree;
        table.archetype_from_species = &fnArchetypeFromSpecies;
        table.archetype_ready = &fnArchetypeReady;
        table.archetype_free = &fnArchetypeFree;
        table.clip_load = &fnClipLoad;
        table.actors_submit = &fnActorsSubmit;
        table.server_actors = &fnServerActors;
        table.server_walker_mode = &fnServerWalkerMode;
        table.speech_bubble = &fnSpeechBubble;
        table.ui_prompt = &fnUiPrompt;
        table.ui_card_open = &fnUiCardOpen;
        table.ui_card_close = &fnUiCardClose;
        table.store_get = &fnStoreGet;
        table.store_set = &fnStoreSet;
        table.store_del = &fnStoreDel;
        table.store_list = &fnStoreList;
        table.sound_load = &fnSoundLoad;
        table.sound_play_in = &fnSoundPlayIn;
        table.sound_stop = &fnSoundStop;
        table.sound_set = &fnSoundSet;
        table.sound_free = &fnSoundFree;
        table.sound_playing = &fnSoundPlaying;

        options["density"] = "medium";
        options["ship-npcs"] = "on";
        options["city-npcs"] = "on";
        options["chatter"] = "normal";
        options["ambient-audio"] = "on";
        options["shadows"] = "near";
        options["interact-key"] = "auto-e";
        options["server-city-walkers"] = "off";
        options["day-cycle"] = "36m";
        options["night-crowd"] = "normal";
        options["ship-crew"] = "auto";

        std::memset(&mod, 0, sizeof(mod));
        mod.size = sizeof(OsmMod);
        CHECK(osm_mod_entry(&table, &mod) == 1);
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

    static void fnLog(void* self, const char* text) {
        if (text) static_cast<MockHostEnv*>(self)->logs.emplace_back(text);
    }
    static int fnOption(void* self, const char* id, char* out, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        if (!id || !out || most == 0) return 0;
        out[0] = '\0';
        auto it = e->options.find(id);
        if (it == e->options.end()) return 0;
        copyText(out, most, it->second.c_str());
        return 1;
    }
    static void fnShipPace(void* self, OsmShip ship, uint32_t times_a_second) {
        auto* e = static_cast<MockHostEnv*>(self);
        e->ship_paces[ship] = times_a_second;
        ++e->ship_pace_calls[ship];
    }
    static int fnShipAboard(void* self, OsmShip ship) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->ship_aboard_map.find(ship);
        return it == e->ship_aboard_map.end() ? 1 : it->second;
    }
    static int fnShipState(void* self, OsmShip ship, OsmShipState* out) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->ship_states.find(ship);
        if (it == e->ship_states.end() || !out) return 0;
        const uint32_t sz = out->size ? out->size : sizeof(OsmShipState);
        std::memset(out, 0, sz);
        std::memcpy(out, &it->second, std::min<uint32_t>(sz, sizeof(OsmShipState)));
        out->size = sizeof(OsmShipState);
        return 1;
    }
    static uint32_t fnShipWalkRooms(void* self, OsmShip ship, OsmWalkRoom* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        ++e->ship_walk_rooms_calls[ship];
        auto it = e->ship_rooms.find(ship);
        return it == e->ship_rooms.end() ? 0u : copyBatch(it->second, out, stride, most);
    }
    static uint32_t fnShipWalkEdges(void* self, OsmShip ship, OsmWalkEdge* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->ship_edges.find(ship);
        return it == e->ship_edges.end() ? 0u : copyBatch(it->second, out, stride, most);
    }
    static uint32_t fnShipWalkSpots(void* self, OsmShip ship, OsmWalkSpot* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->ship_spots.find(ship);
        return it == e->ship_spots.end() ? 0u : copyBatch(it->second, out, stride, most);
    }
    static uint32_t fnShipRoster(void* self, OsmShip ship, OsmRosterEntry* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->ship_roster.find(ship);
        return it == e->ship_roster.end() ? 0u : copyBatch(it->second, out, stride, most);
    }
    static uint32_t fnPartsTagged(void* self, OsmShip ship, const char* prefix, OsmTaggedPart* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->ship_tagged.find(ship);
        if (it == e->ship_tagged.end()) return 0u;
        std::vector<OsmTaggedPart> matched;
        const size_t plen = prefix ? std::strlen(prefix) : 0u;
        for (const auto& tp : it->second) {
            if (plen == 0u || std::strstr(tp.group, prefix) != nullptr) matched.push_back(tp);
        }
        return copyBatch(matched, out, stride, most);
    }
    static uint32_t fnShipStations(void* self, OsmShip ship, OsmStation* out, uint32_t stride, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->ship_stations.find(ship);
        return it == e->ship_stations.end() ? 0u : copyBatch(it->second, out, stride, most);
    }
    static uint32_t fnCityInfo(void* self, OsmCityInfo* out) {
        auto* e = static_cast<MockHostEnv*>(self);
        if (!out || e->city.settlement_kind == 0) return 0;
        const uint32_t sz = out->size ? out->size : sizeof(OsmCityInfo);
        std::memset(out, 0, sz);
        std::memcpy(out, &e->city, std::min<uint32_t>(sz, sizeof(OsmCityInfo)));
        out->size = sizeof(OsmCityInfo);
        return 1;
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
    static uint32_t fnPackFile(void* self, const char* pack_id, const char* file, uint8_t* out, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        if (!pack_id || !file) return 0u;
        auto it = e->pack_files.find({ std::string(pack_id), std::string(file) });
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
        e->live_meshes.insert(h);
        return h;
    }
    static void fnMeshFree(void* self, OsmMesh mesh) {
        static_cast<MockHostEnv*>(self)->live_meshes.erase(mesh);
    }
    static uint32_t fnWorldSurfaceSample(void*, const float at[3], float ref_alt, uint32_t, OsmSurfaceSample* out) {
        if (!out) return 0;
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
    static uint32_t fnWorldFrame(void* self, OsmWorldFrame* out) {
        auto* e = static_cast<MockHostEnv*>(self);
        if (!out || e->world_frame.world_id == 0) return 0;
        const uint32_t sz = out->size ? out->size : sizeof(OsmWorldFrame);
        std::memset(out, 0, sz);
        std::memcpy(out, &e->world_frame, std::min<uint32_t>(sz, sizeof(OsmWorldFrame)));
        out->size = sizeof(OsmWorldFrame);
        return 1u;
    }
    static int fnWhere(void* self, OsmWhere* out) {
        auto* e = static_cast<MockHostEnv*>(self);
        if (!out) return 0;
        out->size = sizeof(OsmWhere);
        out->at = e->where.at;
        out->aboard = e->where.aboard;
        out->breathable = e->where.breathable;
        out->night = e->where.night;
        return 1;
    }
    static uint32_t fnPlayerView(void* self, OsmPlayerView* out) {
        auto* e = static_cast<MockHostEnv*>(self);
        if (!out || e->player.parent_kind == 0) return 0;
        const uint32_t sz = out->size ? out->size : sizeof(OsmPlayerView);
        std::memset(out, 0, sz);
        std::memcpy(out, &e->player, std::min<uint32_t>(sz, sizeof(OsmPlayerView)));
        out->size = sizeof(OsmPlayerView);
        return 1u;
    }
    static OsmArchetype fnArchetypeFromSpecies(void* self, const OsmArchetypeDesc* desc) {
        auto* e = static_cast<MockHostEnv*>(self);
        if (desc) e->archetype_species_keys.emplace_back(desc->species_key);
        const OsmArchetype h = e->next_arch++;
        e->live_archetypes.insert(h);
        return h;
    }
    static uint32_t fnArchetypeReady(void* self, OsmArchetype a) {
        return static_cast<MockHostEnv*>(self)->live_archetypes.count(a) ? 1u : 0u;
    }
    static void fnArchetypeFree(void* self, OsmArchetype a) {
        static_cast<MockHostEnv*>(self)->live_archetypes.erase(a);
    }
    static OsmClip fnClipLoad(void* self, const char* pack_id, const char* file) {
        auto* e = static_cast<MockHostEnv*>(self);
        const std::string key = std::string(pack_id ? pack_id : "") + "/" + (file ? file : "");
        auto it = e->clips.find(key);
        if (it != e->clips.end()) return it->second;
        const OsmClip h = e->next_clip++;
        e->clips[key] = h;
        return h;
    }
    static uint32_t fnActorsSubmit(void* self, uint32_t fk, uint32_t fh,
                                   const OsmActorInstance* list, uint32_t stride, uint32_t count) {
        auto* e = static_cast<MockHostEnv*>(self);
        SubmittedBatch b;
        b.frame_kind = fk;
        b.frame_handle = fh;
        if (list && stride >= sizeof(uint32_t) && count > 0) {
            const uint8_t* src = reinterpret_cast<const uint8_t*>(list);
            const uint32_t copy_bytes = std::min<uint32_t>(stride, sizeof(OsmActorInstance));
            for (uint32_t i = 0; i < count; ++i) {
                OsmActorInstance inst = {};
                std::memcpy(&inst, src + i * stride, copy_bytes);
                b.instances.push_back(inst);
            }
        }
        e->submissions.push_back(std::move(b));
        return count;
    }
    static uint32_t fnServerActors(void* self, OsmServerActor* out, uint32_t stride, uint32_t most) {
        return copyBatch(static_cast<MockHostEnv*>(self)->server_actors, out, stride, most);
    }
    static uint32_t fnServerWalkerMode(void* self, uint32_t mode) {
        auto* e = static_cast<MockHostEnv*>(self);
        e->walker_mode_calls.push_back(mode);
        e->walker_mode = mode;
        return 1u;
    }
    static uint32_t fnSpeechBubble(void* self, uint32_t actor_id, const char* text, float dur, uint32_t style) {
        auto* e = static_cast<MockHostEnv*>(self);
        e->bubbles.push_back({ actor_id, text ? text : "", dur, style });
        return 1u;
    }
    static void fnUiPrompt(void* self, uint32_t actor_id, const char* key_label, const char* text) {
        auto* e = static_cast<MockHostEnv*>(self);
        e->last_prompt_actor = actor_id;
        e->last_prompt_key = key_label ? key_label : "";
        e->last_prompt_text = text ? text : "";
    }
    static uint32_t fnUiCardOpen(void* self, const OsmDialogueCard* card) {
        auto* e = static_cast<MockHostEnv*>(self);
        if (!card) return 0u;
        e->opened_cards.push_back(*card);
        e->card_open = true;
        return 1u;
    }
    static void fnUiCardClose(void* self) {
        auto* e = static_cast<MockHostEnv*>(self);
        ++e->card_close_calls;
        e->card_open = false;
    }
    static uint32_t fnStoreGet(void* self, const char* key, uint8_t* out, uint32_t most) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->store.find(key ? key : "");
        if (it == e->store.end()) return 0u;
        if (!out) return static_cast<uint32_t>(it->second.size());
        const uint32_t n = std::min<uint32_t>(most, static_cast<uint32_t>(it->second.size()));
        if (n > 0) std::memcpy(out, it->second.data(), n);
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
        uint32_t total = 0;
        for (const auto& kv : e->store) {
            if (!pfx.empty() && kv.first.compare(0, pfx.size(), pfx) != 0) continue;
            if (out && stride > 0 && total < most) {
                copyText(out + static_cast<size_t>(total) * stride, stride, kv.first.c_str());
            }
            ++total;
        }
        return total;
    }
    static OsmSound fnSoundLoad(void* self, const char* pack_id, const char* file, uint32_t channel) {
        auto* e = static_cast<MockHostEnv*>(self);
        LoadedSound ls;
        ls.handle = e->next_sound++;
        ls.pack_id = pack_id ? pack_id : "";
        ls.file = file ? file : "";
        ls.channel = channel;
        e->sounds[ls.handle] = ls;
        return ls.handle;
    }
    static uint32_t fnSoundPlayIn(void* self, OsmSound sound, uint32_t fk, uint32_t fh,
                                  const float at[3], float gain, float pitch, uint32_t flags) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->sounds.find(sound);
        if (it == e->sounds.end() || it->second.freed) return 0u;
        ActiveVoice v;
        v.voice = e->next_voice++;
        v.sound = sound;
        v.channel = it->second.channel;
        v.file = it->second.file;
        v.frame_kind = fk;
        v.frame_handle = fh;
        if (at) { v.at[0] = at[0]; v.at[1] = at[1]; v.at[2] = at[2]; v.has_pos = true; }
        v.gain = gain;
        v.pitch = pitch;
        v.flags = flags;
        v.playing = true;
        e->voices[v.voice] = v;
        return v.voice;
    }
    static void fnSoundStop(void* self, uint32_t voice) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->voices.find(voice);
        if (it != e->voices.end()) it->second.playing = false;
    }
    static void fnSoundSet(void* self, uint32_t voice, float gain, float pitch) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->voices.find(voice);
        if (it != e->voices.end()) {
            it->second.gain = gain;
            it->second.pitch = pitch;
        }
    }
    static void fnSoundFree(void* self, OsmSound sound) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->sounds.find(sound);
        if (it != e->sounds.end()) it->second.freed = true;
    }
    static int fnSoundPlaying(void* self, uint32_t voice) {
        auto* e = static_cast<MockHostEnv*>(self);
        auto it = e->voices.find(voice);
        return (it != e->voices.end() && it->second.playing) ? 1 : 0;
    }
};

MockHostEnv g_env;

OsmShipState makeSampleShipState(uint32_t on_bits = OSM_POWER_PLANT | OSM_LIFE_SUPPORT,
                                 uint32_t alert = OSM_GREEN,
                                 uint32_t ship_struct = 1u) {
    OsmShipState st = {};
    st.size = sizeof(st);
    st.has = OSM_HAS_ALERT | OSM_HAS_ON | OSM_HAS_STRUCTURE | OSM_HAS_FUEL |
             OSM_HAS_NAME | OSM_HAS_PLACE | OSM_HAS_CREW_META;
    st.alert = alert;
    st.on = on_bits;
    st.fitted = OSM_POWER_PLANT | OSM_LIFE_SUPPORT | OSM_CLOAK | OSM_DRIVE | OSM_SHIELDS;
    st.structure = 0.78f;
    st.fuel = 0.64f;
    copyText(st.name, sizeof(st.name), "ISV Horizon");
    copyText(st.place, sizeof(st.place), "Kestrel Reach");
    st.crew_capacity = 12u;
    st.ship_structure = ship_struct; // 0=Hull, 1=Starship, 2=Spaceship, 4=Station
    copyText(st.dominant_species, sizeof(st.dominant_species), "human");
    return st;
}

OsmWalkRoom makeRoom(uint32_t id, const char* name, float x0, float y0, float x1, float y1) {
    OsmWalkRoom r = {};
    r.room_id = id;
    copyText(r.name, sizeof(r.name), name);
    r.gravity_type = static_cast<uint32_t>(npc::GravityType::Artificial);
    r.gravity_up[2] = 1.0f;
    r.air = 1.0f;
    r.light_state = 1u;
    r.bbox_min[0] = x0; r.bbox_min[1] = y0; r.bbox_min[2] = 0.0f;
    r.bbox_max[0] = x1; r.bbox_max[1] = y1; r.bbox_max[2] = 10.0f;
    return r;
}

// ---------------------------------------------------------------- Custom Mock Provider

class AsyncMockProvider : public npc::DialogueProvider {
public:
    uint32_t request_count = 0;
    bool defer_reply = false;
    bool ready_to_release = false;
    std::string last_input;
    npc::DialogueReply canned_reply;
    std::map<uint64_t, npc::DialogueReply> pending;

    void requestAsync(const npc::DialogueRequest& req, uint64_t request_id) override {
        ++request_count;
        last_input = req.player_input;
        npc::DialogueReply r = canned_reply;
        if (r.lines.empty()) {
            r.lines.push_back("MOCK_AI(" + req.name + "): heard '" + req.player_input + "'");
        }
        r.mood = npc::DialogueMood::Warm;
        r.gesture = OSM_CLIP_TALK_NOD;
        r.duration_s = 5.5f;
        pending[request_id] = std::move(r);
    }

    bool pollReply(uint64_t request_id, npc::DialogueReply& out) override {
        if (defer_reply && !ready_to_release) return false;
        auto it = pending.find(request_id);
        if (it == pending.end()) return false;
        out = std::move(it->second);
        pending.erase(it);
        return true;
    }
};

// ---------------------------------------------------------------- Tests

void testChatterDedupPreemptionAndCloakHush() {
    g_env.reset();
    npc::PackLoader packs;
    packs.loadDefaults();
    npc::DialogueEngine engine;
    engine.attachPacks(&packs);
    engine.setChatterMode(npc::ChatterMode::Normal);

    // 1. Dedup ring buffer blocks repeating the exact same line inside cooldown window.
    CHECK(engine.tryEmitFillerChatter(101u, 1u, "Bridge", "Reactor holding steady.", false, false, false, 10.0));
    CHECK(!engine.tryEmitFillerChatter(102u, 2u, "Mess", "Reactor holding steady.", false, false, false, 12.0));
    CHECK(g_env.bubbles.size() == 1u);

    // 2. Per-room cooldown blocks a distinct line in the same room until cooldown expires.
    CHECK(!engine.tryEmitFillerChatter(102u, 1u, "Bridge", "Checking sensor drift.", false, false, false, 15.0));
    // Different room succeeds right away with a distinct line.
    CHECK(engine.tryEmitFillerChatter(103u, 2u, "Mess", "Fresh coffee in the galley.", false, false, false, 16.0));
    CHECK(g_env.bubbles.size() == 2u);
    // After room cooldown expires, Bridge speaks again with a new line.
    CHECK(engine.tryEmitFillerChatter(104u, 1u, "Bridge", "Nav lock confirmed.", false, false, false, 30.0));
    CHECK(g_env.bubbles.size() == 3u);

    // 3. Live OSM_EVENT_HIT and OSM_EVENT_ALERT preempt filler even inside room cooldown!
    OsmEvent hit_ev = {};
    hit_ev.size = sizeof(hit_ev);
    hit_ev.kind = OSM_EVENT_HIT;
    hit_ev.severity = 0.7f;
    CHECK(engine.tryEmitEventCallout(101u, 1u, "Bridge", hit_ev, false, 31.0));
    CHECK(g_env.bubbles.size() == 4u);
    CHECK(containsStr(g_env.bubbles.back().text, "hit") || containsStr(g_env.bubbles.back().text, "Hit") ||
          containsStr(g_env.bubbles.back().text, "impact") || containsStr(g_env.bubbles.back().text, "Brace"));

    OsmEvent alert_ev = {};
    alert_ev.size = sizeof(alert_ev);
    alert_ev.kind = OSM_EVENT_ALERT;
    alert_ev.value = static_cast<float>(OSM_RED);
    CHECK(engine.tryEmitEventCallout(104u, 1u, "Bridge", alert_ev, false, 33.0));
    CHECK(g_env.bubbles.size() == 5u);
    CHECK(containsStr(g_env.bubbles.back().text, "alert") || containsStr(g_env.bubbles.back().text, "Alert") ||
          containsStr(g_env.bubbles.back().text, "stations"));

    // 4. Cloak (shipState.on & OSM_CLOAK) completely silences ambient chatter.
    const size_t before_cloak = g_env.bubbles.size();
    CHECK(!engine.tryEmitFillerChatter(105u, 3u, "Ops", "Running silent checks.", true, false, false, 100.0));
    CHECK(g_env.bubbles.size() == before_cloak);

    // 5. Night-watch hushes chatter (longer cooldown than daytime).
    CHECK(engine.tryEmitFillerChatter(106u, 4u, "Lounge", "Quiet night watch ahead.", false, true, false, 200.0));
    // 20s later would pass Normal daytime cooldown (14s), but must stay hushed under night-watch.
    CHECK(!engine.tryEmitFillerChatter(107u, 4u, "Lounge", "Dimming the deck strips.", false, true, false, 220.0));
    CHECK(engine.chatterCooldownS(false, true, false) > engine.chatterCooldownS(false, false, false));

    // 6. Cloak silences OSM_EVENT_ALERT while uncloaked alert emits.
    const size_t before_cloaked_alert = g_env.bubbles.size();
    CHECK(!engine.tryEmitEventCallout(108u, 5u, "Ops", alert_ev, true, 250.0));
    CHECK(g_env.bubbles.size() == before_cloaked_alert);
    CHECK(engine.tryEmitEventCallout(108u, 5u, "Ops", alert_ev, false, 251.0));
    CHECK(g_env.bubbles.size() == before_cloaked_alert + 1u);

    // 7. Dedup ring wraparound (> 16 distinct lines evicts the earliest line).
    const char* first_line = "Wraparound test line 00";
    CHECK(engine.tryEmitFillerChatter(200u, 100u, "Bay", first_line, false, false, false, 300.0));
    // Inside dedup window and before wraparound, repeating fails.
    CHECK(!engine.tryEmitFillerChatter(201u, 101u, "Bay", first_line, false, false, false, 301.0));
    for (uint32_t i = 1; i <= npc::DialogueEngine::kDedupRingSize; ++i) {
        const std::string line = "Wraparound test line " + std::to_string(i);
        CHECK(engine.tryEmitFillerChatter(200u + i, 100u + i, "Bay", line.c_str(), false, false, false, 300.0 + i * 0.5));
    }
    // After 16 newer distinct lines, first_line has wrapped out of the ring and can emit again!
    CHECK(engine.tryEmitFillerChatter(250u, 150u, "Bay", first_line, false, false, false, 320.0));
}

void testSoundscapeCloakQuietOptionAndVoiceCap() {
    g_env.reset();
    npc::Soundscape snd;
    snd.init(npc::PackLoader::kBuiltinPackId);
    snd.setEnabled(true);

    const float at[3] = { 10.0f, 2.0f, 0.0f };
    // Ship murmur bed loads and loops via OSM_AUDIO_AMBIENT.
    snd.updateAmbientBed(OSM_FRAME_SHIP, 7u, npc::RoomClass::Bridge, at, false, false, false);
    const ActiveVoice* bed = g_env.findVoiceByFile("audio_murmur_ship.wav");
    CHECK(bed != nullptr);
    if (bed) {
        CHECK(bed->channel == OSM_AUDIO_AMBIENT);
        CHECK(bed->frame_kind == OSM_FRAME_SHIP);
        CHECK(bed->frame_handle == 7u);
        CHECK(!bed->has_pos); // ship ambient bed is non-positional (at == nullptr)
        CHECK(bed->gain > 0.1f);
    }

    // Cloak drops ambient bed gain to near-zero (<= 0.05) and silences chatter/footsteps.
    snd.updateAmbientBed(OSM_FRAME_SHIP, 7u, npc::RoomClass::Bridge, at, true, false, false);
    bed = g_env.findVoiceByFile("audio_murmur_ship.wav");
    CHECK(bed != nullptr);
    if (bed) CHECK(bed->gain <= 0.05f);
    CHECK(!snd.playChatter(OSM_FRAME_SHIP, 7u, at, true, false));
    CHECK(!snd.playFootstep(OSM_FRAME_SHIP, 7u, at, true, true, false));

    // Uncloak & switch to quiet room: ambient gain attenuated, chatter suppressed.
    snd.updateAmbientBed(OSM_FRAME_SHIP, 7u, npc::RoomClass::Quarters, at, false, true, false);
    bed = g_env.findVoiceByFile("audio_murmur_ship.wav");
    CHECK(bed != nullptr);
    const float quiet_gain = bed ? bed->gain : 1.0f;
    snd.updateAmbientBed(OSM_FRAME_SHIP, 7u, npc::RoomClass::Bridge, at, false, false, false);
    bed = g_env.findVoiceByFile("audio_murmur_ship.wav");
    CHECK(bed != nullptr);
    if (bed) CHECK(quiet_gain < bed->gain);
    CHECK(!snd.playChatter(OSM_FRAME_SHIP, 7u, at, false, true));

    // Hard voice cap <= 16 even under heavy chatter/footstep bursts.
    for (int i = 0; i < 20; ++i) {
        const float p[3] = { static_cast<float>(i), 0.0f, 0.0f };
        snd.playChatter(OSM_FRAME_SHIP, 7u, p, false, false);
        snd.playFootstep(OSM_FRAME_SHIP, 7u, p, true, false, false);
        CHECK(snd.activeVoiceCount() <= npc::Soundscape::kMaxActiveVoices);
        CHECK(g_env.liveVoiceCount() <= npc::Soundscape::kMaxActiveVoices);
    }

    // Disabling ambient-audio stops all voices and prevents new playback.
    snd.setEnabled(false);
    CHECK(snd.activeVoiceCount() == 0u);
    CHECK(g_env.liveVoiceCount() == 0u);
    CHECK(!snd.playChatter(OSM_FRAME_SHIP, 7u, at, false, false));

    // Re-enable, spawn plaza bed (positional), verify >80 ft move restarts it, then shutdown cleans up.
    snd.setEnabled(true);
    snd.updateAmbientBed(OSM_FRAME_WORLD, 0u, npc::RoomClass::Unknown, at, false, false, true);
    const ActiveVoice* plaza = g_env.findVoiceByFile("audio_murmur_plaza.wav");
    CHECK(plaza != nullptr);
    if (plaza) {
        CHECK(plaza->has_pos);
        const uint32_t first_voice = plaza->voice;
        const float near_at[3] = { at[0] + 30.0f, at[1], at[2] };
        snd.updateAmbientBed(OSM_FRAME_WORLD, 0u, npc::RoomClass::Unknown, near_at, false, false, true);
        const ActiveVoice* plaza_same = g_env.findVoiceByFile("audio_murmur_plaza.wav");
        CHECK(plaza_same != nullptr && plaza_same->voice == first_voice);
        const float far_at[3] = { at[0] + 100.0f, at[1], at[2] };
        snd.updateAmbientBed(OSM_FRAME_WORLD, 0u, npc::RoomClass::Unknown, far_at, false, false, true);
        const ActiveVoice* plaza_moved = g_env.findVoiceByFile("audio_murmur_plaza.wav");
        CHECK(plaza_moved != nullptr && plaza_moved->voice != first_voice);
        if (plaza_moved) CHECK_NEAR(plaza_moved->at[0], far_at[0], 0.01f);
    }
    snd.shutdown();
    CHECK(g_env.liveVoiceCount() == 0u);
    for (const auto& kv : g_env.sounds) {
        CHECK(kv.second.freed);
    }
}

void testFourCardChoicesGroundedAndClearRoomOrder() {
    g_env.reset();
    npc::PackLoader packs;
    packs.loadDefaults();
    npc::IdentityStore ids;
    ids.loadIndex();
    npc::ShipNav ship_nav;
    npc::CrowdSim crowd;
    npc::DialogueEngine engine;
    engine.attachPacks(&packs);

    const OsmShip ship = 42u;
    const uint64_t design_id = 0x1234ull;
    const OsmShipState st = makeSampleShipState(OSM_POWER_PLANT | OSM_LIFE_SUPPORT, OSM_YELLOW, 4u); // Station!
    std::vector<OsmWalkRoom> raw_rooms = {
        makeRoom(1u, "Bridge", -12.0f, -12.0f, 12.0f, 12.0f),
        makeRoom(2u, "Lounge",  12.0f, -12.0f, 36.0f, 12.0f)
    };
    OsmWalkEdge edge = {};
    edge.edge_id = 1u;
    edge.edge_kind = static_cast<uint32_t>(npc::WalkEdgeKind::Door);
    edge.from_room = 1u; edge.to_room = 2u;
    edge.p0[0] = 12.0f; edge.p1[0] = 12.0f;
    edge.open = 1u;
    edge.gravity_up[2] = 1.0f;
    const npc::ShipNavData nav = npc::ShipNav::buildFromRaw(design_id, ship, raw_rooms, { edge }, {}, {});
    crowd.syncShip(ship, nav, st, {}, ids, npc::Density::High, 0u);
    CHECK(crowd.shipActorCount(ship) > 0u);

    npc::ActorDebugState target_dbg;
    CHECK(crowd.debugGetShipActor(ship, 0u, target_dbg));
    crowd.debugPlaceShipActorInRoom(ship, 0u, 1u, 0.0f, 0.0f, 0.0f);
    CHECK(crowd.debugGetShipActor(ship, 0u, target_dbg));
    const uint32_t target_actor_id = target_dbg.actor_id;
    const uint32_t target_slot = target_dbg.slot_idx;

    npc::DialogueRequest req;
    req.actor_id = target_actor_id;
    req.slot_idx = target_slot;
    req.entity_id = design_id;
    req.is_city = false;
    req.name = "Hana Reeves";
    req.role = "Officer";
    req.trait = npc::Trait::Cheerful;
    req.live_world_snapshot.is_ship = true;
    req.live_world_snapshot.has_ship_state = true;
    req.live_world_snapshot.ship_state = st;
    req.live_world_snapshot.room_id = 1u;
    req.live_world_snapshot.room_name = "Bridge";
    req.live_world_snapshot.place_name = "Kestrel Reach";
    req.live_world_snapshot.nearest_dir_hint = "Lounge";
    req.live_world_snapshot.active_alert = OSM_YELLOW;

    // First opening sees met == false (introduction).
    CHECK(engine.openDialogue(ship, req, ids));
    CHECK(g_env.card_open);
    CHECK(!g_env.opened_cards.empty());
    const OsmDialogueCard& c0 = g_env.opened_cards.back();
    CHECK(c0.choice_count == 4u);
    CHECK(containsStr(c0.choices[0], "Status"));
    CHECK(containsStr(c0.choices[1], "Directions"));
    CHECK(containsStr(c0.choices[2], "Ship Order"));
    CHECK(containsStr(c0.choices[3], "Chat"));
    const std::string first_body = c0.body;
    CHECK(!containsStr(first_body, "Good to see you again"));

    // Choice 1: Status / News (now met == true!) grounded in ship state (Station + Kestrel Reach + yellow alert + 78%).
    CHECK(engine.handleChoice(1u, ids, crowd));
    const std::string status_body = g_env.opened_cards.back().body;
    CHECK(containsStr(status_body, "Kestrel Reach") || containsStr(status_body, "Station"));
    CHECK(containsStr(status_body, "78") || containsStr(status_body, "yellow") || containsStr(status_body, "Yellow"));
    CHECK(containsStr(status_body, "again") || containsStr(status_body, "back"));

    // Choice 2: Directions / Tour grounded in Bridge & Lounge hint.
    CHECK(engine.handleChoice(2u, ids, crowd));
    const std::string dir_body = g_env.opened_cards.back().body;
    CHECK(containsStr(dir_body, "Bridge"));
    CHECK(containsStr(dir_body, "Lounge"));

    // Choice 4: Chat grounded in trait/place and records memory note.
    CHECK(engine.handleChoice(4u, ids, crowd));
    const std::string chat_body = g_env.opened_cards.back().body;
    CHECK(!chat_body.empty());

    // Choice 3: Ship Order -> opens submenu -> Choice 1: Clear this room persists via IdentityStore & notifies CrowdSim!
    CHECK(engine.handleChoice(3u, ids, crowd));
    CHECK(containsStr(g_env.opened_cards.back().choices[0], "Clear"));
    CHECK(engine.handleChoice(1u, ids, crowd));
    CHECK(containsStr(g_env.opened_cards.back().body, "Bridge") || containsStr(g_env.opened_cards.back().body, "clear"));

    // Verify persistence via a completely fresh IdentityStore instance reading mock store.
    npc::IdentityStore reloaded;
    reloaded.loadIndex();
    const npc::NpcMemory mem = reloaded.getMemory(design_id, target_slot, false);
    CHECK(mem.met);
    CHECK(mem.ship_order == npc::ShipOrder::ClearRoom);
    CHECK(mem.order_room == "Bridge");
    CHECK(!mem.recent_memory.empty());

    // Verify CrowdSim received the ClearRoom order (evacuating toward another room != 1).
    npc::ActorDebugState after_order;
    CHECK(crowd.debugGetShipActor(ship, 0u, after_order));
    CHECK(after_order.target_room_id != 1u);

    // Choice 0 dismisses the card cleanly.
    CHECK(engine.handleChoice(0u, ids, crowd));
    CHECK(!g_env.card_open);
    CHECK(g_env.card_close_calls >= 1u);

    // City Status / News grounding check.
    npc::StructuredDialogueProvider city_provider(&packs);
    npc::DialogueRequest creq;
    creq.name = "Milo Darrow";
    creq.role = "Civilian";
    creq.met = true;
    creq.player_input = "Status / News";
    creq.live_world_snapshot.is_ship = false;
    creq.live_world_snapshot.has_city_info = true;
    creq.live_world_snapshot.city_info.size = sizeof(OsmCityInfo);
    creq.live_world_snapshot.city_info.settlement_kind = OSM_SETTLEMENT_CITY;
    copyText(creq.live_world_snapshot.city_info.name, sizeof(creq.live_world_snapshot.city_info.name), "Port Halcyon");
    creq.live_world_snapshot.city_info.residents = 140u;
    creq.live_world_snapshot.city_info.has_morale = 1u;
    creq.live_world_snapshot.city_info.morale_x100 = 84.0f;
    city_provider.requestAsync(creq, 99u);
    npc::DialogueReply creply;
    CHECK(city_provider.pollReply(99u, creply));
    CHECK(!creply.lines.empty());
    CHECK(containsStr(creply.lines[0], "Port Halcyon"));
    CHECK(containsStr(creply.lines[0], "140"));
}

void testMockDialogueProviderSeamSyncAndAsync() {
    g_env.reset();
    npc::IdentityStore ids;
    npc::CrowdSim crowd;
    npc::DialogueEngine engine;
    AsyncMockProvider mock;
    engine.setProvider(&mock);

    npc::DialogueRequest req;
    req.actor_id = 777u;
    req.slot_idx = 0u;
    req.entity_id = 99ull;
    req.name = "Cael Solis";
    req.role = "Engineer";
    req.live_world_snapshot.is_ship = true;
    req.live_world_snapshot.room_name = "Engineering";

    // Synchronous swap.
    CHECK(engine.openDialogue(1u, req, ids));
    CHECK(mock.request_count == 1u);
    CHECK(engine.handleChoice(1u, ids, crowd));
    CHECK(mock.request_count == 2u);
    CHECK(containsStr(g_env.opened_cards.back().body, "MOCK_AI(Cael Solis)"));

    // Deferred async reply completes on tick() without changing callers.
    mock.defer_reply = true;
    mock.ready_to_release = false;
    mock.canned_reply.lines = { "ASYNC_PROVIDER_READY" };
    CHECK(engine.handleChoice(4u, ids, crowd));
    CHECK(mock.request_count == 3u);
    CHECK(!containsStr(g_env.opened_cards.back().body, "ASYNC_PROVIDER_READY"));
    engine.tick(0.1);
    CHECK(!containsStr(g_env.opened_cards.back().body, "ASYNC_PROVIDER_READY"));
    mock.ready_to_release = true;
    engine.tick(0.1);
    CHECK(containsStr(g_env.opened_cards.back().body, "ASYNC_PROVIDER_READY"));

    // Resetting provider to nullptr restores default offline StructuredDialogueProvider.
    engine.setProvider(nullptr);
    CHECK(engine.handleChoice(1u, ids, crowd));
    CHECK(!containsStr(g_env.opened_cards.back().body, "ASYNC_PROVIDER_READY"));
    CHECK(mock.request_count == 3u);
}

void testServerCityWalkersModesAndTakeoverParity() {
    g_env.reset();
    g_env.where.at = OSM_AT_CITY;
    g_env.player.parent_kind = OSM_FRAME_WORLD;
    g_env.world_frame.size = sizeof(OsmWorldFrame);
    g_env.world_frame.world_id = 55u;
    g_env.world_frame.world_kind = 1u;
    g_env.city.size = sizeof(OsmCityInfo);
    g_env.city.settlement_kind = OSM_SETTLEMENT_CITY;
    copyText(g_env.city.name, sizeof(g_env.city.name), "Solis Landing");
    g_env.city.residents = 10u;

    // One ambient server city walker.
    OsmServerActor sa = {};
    sa.atom_id = 9001u;
    sa.parent_kind = OSM_FRAME_WORLD;
    sa.parent_handle = 0u;
    sa.pos[0] = 123.5f;
    sa.pos[1] = -45.25f;
    sa.pos[2] = 10.0f;
    sa.yaw = 1.5707963f; // +90 deg
    sa.speed = 4.2f;
    sa.flags = OSM_SA_IS_ALIVE | OSM_SA_AMBIENT_WALKER;
    copyText(sa.species_key, sizeof(sa.species_key), "human");
    g_env.server_actors.push_back(sa);

    // 1. Default "off" -> mode 0, zero takeover instance matching atom_id 9001.
    g_env.options["server-city-walkers"] = "off";
    CHECK(g_env.mod.start() == 1);
    CHECK(!g_env.walker_mode_calls.empty());
    CHECK(g_env.walker_mode == OSM_WALKERS_OFF);
    g_env.submissions.clear();
    g_env.mod.world_tick(0.5);
    for (const auto& b : g_env.submissions) {
        for (const auto& inst : b.instances) {
            CHECK(inst.actor_id != sa.atom_id);
        }
    }
    g_env.mod.stop();

    // 2. "takeover" -> mode 1, exact single instance matching atom_id 9001 and pose.
    g_env.options["server-city-walkers"] = "takeover";
    g_env.walker_mode_calls.clear();
    CHECK(g_env.mod.start() == 1);
    CHECK(g_env.walker_mode == OSM_WALKERS_TAKEOVER);
    g_env.submissions.clear();
    g_env.mod.world_tick(1.0);
    uint32_t matches = 0;
    OsmActorInstance matched = {};
    for (const auto& b : g_env.submissions) {
        if (b.frame_kind != OSM_FRAME_WORLD) continue;
        for (const auto& inst : b.instances) {
            if (inst.actor_id == sa.atom_id) {
                ++matches;
                matched = inst;
            }
        }
    }
    CHECK(matches == 1u); // ZERO duplicate actor!
    // composeActorXform is row-major 3x4 affine: translation at [3, 7, 11], forward at [1, 5, 9].
    CHECK_NEAR(matched.xform[3], sa.pos[0], 0.01f);
    CHECK_NEAR(matched.xform[7], sa.pos[1], 0.01f);
    CHECK_NEAR(matched.xform[11], sa.pos[2], 0.01f);
    const float expected_fx = -std::sin(sa.yaw);
    const float expected_fy = std::cos(sa.yaw);
    const float flen = std::sqrt(matched.xform[1] * matched.xform[1] +
                                 matched.xform[5] * matched.xform[5] +
                                 matched.xform[9] * matched.xform[9]);
    CHECK(flen > 0.1f);
    CHECK_NEAR(matched.xform[1] / flen, expected_fx, 0.02f);
    CHECK_NEAR(matched.xform[5] / flen, expected_fy, 0.02f);
    // Clip handle must be mapped through osm_clip_load handle table (not raw enum when loaded != 0).
    CHECK(g_env.clips["immersive-npcs/anim_walk.osma"] != 0u);
    CHECK(matched.clip_a == g_env.clips["immersive-npcs/anim_walk.osma"]);

    // Open a dialogue card on the takeover server walker, then verify mod_stop actively closes it.
    OsmEvent interact = {};
    interact.size = sizeof(interact);
    interact.kind = OSM_EVENT_INTERACT;
    interact.contact = sa.atom_id;
    g_env.mod.event(0u, &interact);
    CHECK(g_env.card_open);
    const uint32_t closes_before = g_env.card_close_calls;

    // 3. Verify mod_stop resets walker mode to 0, closes the open card, and frees archetypes/sounds.
    g_env.mod.stop();
    CHECK(g_env.walker_mode == OSM_WALKERS_OFF);
    CHECK(!g_env.card_open);
    CHECK(g_env.card_close_calls > closes_before);
    CHECK(g_env.live_archetypes.empty());
    CHECK(g_env.liveVoiceCount() == 0u);

    // 3b. Switching takeover -> off while running prunes stale server walkers across ALL frames (including non-world).
    OsmServerActor bld_walker = {};
    bld_walker.atom_id = 9002u;
    bld_walker.parent_kind = OSM_FRAME_BUILDING;
    bld_walker.parent_handle = 77u;
    bld_walker.pos[0] = 4.0f; bld_walker.pos[1] = 4.0f; bld_walker.pos[2] = 0.0f;
    bld_walker.flags = OSM_SA_IS_ALIVE | OSM_SA_AMBIENT_WALKER;
    copyText(bld_walker.species_key, sizeof(bld_walker.species_key), "human");
    g_env.server_actors.push_back(bld_walker);

    g_env.options["server-city-walkers"] = "takeover";
    CHECK(g_env.mod.start() == 1);
    g_env.mod.world_tick(0.5);
    g_env.options["server-city-walkers"] = "off";
    g_env.mod.world_tick(2.0); // past kOptionRefreshS -> mode=0 and pruneServerWalkerRegistry removes 9001 & 9002
    CHECK(g_env.walker_mode == OSM_WALKERS_OFF);
    g_env.mod.event(0u, &interact);
    CHECK(!g_env.card_open);
    OsmEvent interact_bld = interact;
    interact_bld.contact = bld_walker.atom_id;
    g_env.mod.event(0u, &interact_bld);
    CHECK(!g_env.card_open);
    g_env.server_actors.pop_back();
    g_env.mod.stop();

    // 4. "hide" -> mode 2, zero takeover instance matching atom_id 9001.
    g_env.options["server-city-walkers"] = "hide";
    CHECK(g_env.mod.start() == 1);
    CHECK(g_env.walker_mode == OSM_WALKERS_HIDE);
    g_env.submissions.clear();
    g_env.mod.world_tick(1.5);
    for (const auto& b : g_env.submissions) {
        for (const auto& inst : b.instances) {
            CHECK(inst.actor_id != sa.atom_id);
        }
    }
    g_env.mod.stop();
    CHECK(g_env.walker_mode == OSM_WALKERS_OFF);
}

void testWorldTickBeforeShipDrawDoesNotFreezeShipAndArchetypeCap() {
    // Part A: Calling osm_world_tick before osm_ship_draw in space (no city / city-npcs off)
    // must NOT consume last_sim_time_s and freeze ship NPCs at dt == 0.
    g_env.reset();
    g_env.options["city-npcs"] = "off";
    const OsmShip ship = 12u;
    g_env.ship_states[ship] = makeSampleShipState(OSM_POWER_PLANT | OSM_LIFE_SUPPORT, OSM_GREEN, 1u);
    g_env.ship_rooms[ship] = {
        makeRoom(1u, "Bridge", -12.0f, -12.0f, 12.0f, 12.0f),
        makeRoom(2u, "Engine Room", -12.0f, -36.0f, 12.0f, -12.0f)
    };
    g_env.where.at = OSM_AT_SPACE;
    g_env.where.aboard = ship;
    g_env.player.parent_kind = OSM_FRAME_SHIP;
    g_env.player.parent_handle = ship;

    CHECK(g_env.mod.start() == 1);
    g_env.mod.world_tick(1.0);
    g_env.mod.ship_draw(ship, 1.0);
    CHECK(!g_env.submissions.empty());
    const auto first_batch = g_env.submissions.back().instances;
    CHECK(!first_batch.empty());
    const float init_phase = first_batch[0].phase_a;
    const float init_x = first_batch[0].xform[3];
    const float init_y = first_batch[0].xform[7];

    // Advance several frames calling world_tick BEFORE ship_draw every frame!
    for (int f = 1; f <= 20; ++f) {
        const double t = 1.0 + static_cast<double>(f) * 0.2;
        g_env.mod.world_tick(t);
        g_env.mod.ship_draw(ship, t);
    }
    const auto later_batch = g_env.submissions.back().instances;
    CHECK(later_batch.size() == first_batch.size());
    bool any_advanced = false;
    for (size_t i = 0; i < later_batch.size(); ++i) {
        const float dx = later_batch[i].xform[3] - first_batch[i].xform[3];
        const float dy = later_batch[i].xform[7] - first_batch[i].xform[7];
        if (std::fabs(dx) > 0.01f || std::fabs(dy) > 0.01f ||
            std::fabs(later_batch[i].phase_a - first_batch[i].phase_a) > 0.01f) {
            any_advanced = true;
            break;
        }
    }
    CHECK(any_advanced || std::fabs(later_batch[0].phase_a - init_phase) > 0.01f ||
          std::fabs(later_batch[0].xform[3] - init_x) > 0.01f ||
          std::fabs(later_batch[0].xform[7] - init_y) > 0.01f);
    g_env.mod.stop();

    // Part B: Large city crowd (> 64 NPCs) must NEVER exhaust kMaxArchetypes or emit archetype == 0.
    g_env.reset();
    g_env.options["density"] = "crowded";
    g_env.where.at = OSM_AT_CITY;
    g_env.player.parent_kind = OSM_FRAME_WORLD;
    g_env.world_frame.size = sizeof(OsmWorldFrame);
    g_env.world_frame.world_id = 77u;
    g_env.world_frame.world_kind = 1u;
    g_env.city.size = sizeof(OsmCityInfo);
    g_env.city.settlement_kind = OSM_SETTLEMENT_CITY;
    g_env.city.capitol_id = 77u;
    copyText(g_env.city.name, sizeof(g_env.city.name), "New Meridian");
    copyText(g_env.city.resident_species, sizeof(g_env.city.resident_species), "human");
    g_env.city.residents = 500u;
    g_env.city.has_air = 1u;
    g_env.city.has_morale = 1u;
    g_env.city.morale_x100 = 100.0f;
    g_env.city.sun_level = 1.0f;

    CHECK(g_env.mod.start() == 1);
    g_env.submissions.clear();
    g_env.mod.world_tick(0.5);
    CHECK(!g_env.submissions.empty());
    const auto& city_batch = g_env.submissions.back().instances;
    CHECK(city_batch.size() > 64u);
    for (const auto& inst : city_batch) {
        CHECK(inst.archetype != 0u);
    }
    CHECK(g_env.live_archetypes.size() <= 16u);
    g_env.mod.stop();
    // Part C: Multi-species city never passes raw "SpeciesA=60;SpeciesB=40" into archetypes.
    g_env.reset();
    g_env.options["density"] = "crowded";
    g_env.where.at = OSM_AT_CITY;
    g_env.player.parent_kind = OSM_FRAME_WORLD;
    g_env.world_frame.size = sizeof(OsmWorldFrame);
    g_env.world_frame.world_id = 78u;
    g_env.world_frame.world_kind = 1u;
    g_env.city.size = sizeof(OsmCityInfo);
    g_env.city.settlement_kind = OSM_SETTLEMENT_CITY;
    g_env.city.capitol_id = 78u;
    copyText(g_env.city.name, sizeof(g_env.city.name), "Twin Harbor");
    copyText(g_env.city.resident_species, sizeof(g_env.city.resident_species), "SpeciesA=60;SpeciesB=40");
    g_env.city.residents = 500u;
    g_env.city.has_air = 1u;
    g_env.city.has_morale = 1u;
    g_env.city.morale_x100 = 100.0f;
    g_env.city.sun_level = 1.0f;

    CHECK(g_env.mod.start() == 1);
    g_env.submissions.clear();
    g_env.archetype_species_keys.clear();
    g_env.mod.world_tick(0.5);
    CHECK(!g_env.submissions.empty());
    bool saw_a = false, saw_b = false, saw_raw = false;
    for (const std::string& key : g_env.archetype_species_keys) {
        if (key == "SpeciesA") saw_a = true;
        else if (key == "SpeciesB") saw_b = true;
        else if (key.find(';') != std::string::npos || key.find('=') != std::string::npos) saw_raw = true;
    }
    CHECK(saw_a);
    CHECK(saw_b);
    CHECK(!saw_raw);
    g_env.mod.stop();
}

void testTakeoverTintAndCityAmbientStop() {
    g_env.reset();
    g_env.options["server-city-walkers"] = "takeover";
    g_env.options["city-npcs"] = "on";
    g_env.where.at = OSM_AT_CITY;
    g_env.player.parent_kind = OSM_FRAME_WORLD;
    g_env.world_frame.size = sizeof(OsmWorldFrame);
    g_env.world_frame.world_id = 88u;
    g_env.world_frame.world_kind = 1u;
    g_env.city.size = sizeof(OsmCityInfo);
    g_env.city.settlement_kind = OSM_SETTLEMENT_CITY;
    g_env.city.capitol_id = 88u;
    copyText(g_env.city.name, sizeof(g_env.city.name), "Vela Harbor");
    g_env.city.residents = 12u;

    OsmServerActor sa = {};
    sa.atom_id = 9101u;
    sa.parent_kind = OSM_FRAME_WORLD;
    sa.pos[0] = 10.0f; sa.pos[1] = 20.0f; sa.pos[2] = 0.0f;
    sa.speed = 3.0f;
    sa.flags = OSM_SA_IS_ALIVE | OSM_SA_AMBIENT_WALKER;
    copyText(sa.species_key, sizeof(sa.species_key), "human");
    g_env.server_actors.push_back(sa);

    auto findTakeoverTint = [&](uint32_t atom_id) -> uint32_t {
        for (const auto& b : g_env.submissions) {
            if (b.frame_kind != OSM_FRAME_WORLD) continue;
            for (const auto& inst : b.instances) {
                if (inst.actor_id == atom_id) return inst.tint_rgba;
            }
        }
        return 0u;
    };

    CHECK(g_env.mod.start() == 1);
    g_env.submissions.clear();
    g_env.mod.world_tick(0.5);
    const uint32_t tint1 = findTakeoverTint(sa.atom_id);
    CHECK(tint1 != 0u);
    CHECK((tint1 & 0xFFu) == 0xFFu);
    CHECK(g_env.findVoiceByFile("audio_murmur_plaza.wav") != nullptr);

    // Turning city-npcs off stops the plaza ambient soundscape bed and keeps it stopped.
    g_env.options["city-npcs"] = "off";
    g_env.mod.world_tick(2.0);
    CHECK(g_env.findVoiceByFile("audio_murmur_plaza.wav") == nullptr);
    g_env.mod.world_tick(3.5);
    CHECK(g_env.findVoiceByFile("audio_murmur_plaza.wav") == nullptr);
    g_env.mod.stop();

    // Restarting reproduces the exact same deterministic tint_rgba for the takeover walker.
    g_env.options["city-npcs"] = "off";
    CHECK(g_env.mod.start() == 1);
    g_env.submissions.clear();
    g_env.mod.world_tick(0.5);
    CHECK(findTakeoverTint(sa.atom_id) == tint1);
    g_env.mod.stop();
}

void testMainLifecycleShipInteractAndBuildingDraw() {
    g_env.reset();
    CHECK(g_env.mod.ship_draw != nullptr);
    CHECK(g_env.mod.world_tick != nullptr);
    CHECK(g_env.mod.building_draw != nullptr);

    const OsmShip ship = 10u;
    g_env.ship_states[ship] = makeSampleShipState(OSM_POWER_PLANT | OSM_LIFE_SUPPORT, OSM_GREEN, 1u);
    g_env.ship_rooms[ship] = {
        makeRoom(1u, "Bridge", -10.0f, -10.0f, 10.0f, 10.0f),
        makeRoom(2u, "Engine Room", -10.0f, -30.0f, 10.0f, -10.0f)
    };
    g_env.where.at = OSM_AT_SPACE;
    g_env.where.aboard = ship;
    g_env.player.parent_kind = OSM_FRAME_SHIP;
    g_env.player.parent_handle = ship;
    g_env.player.look[1] = 1.0f;

    CHECK(g_env.mod.start() == 1);
    g_env.mod.ship_draw(ship, 0.5);
    CHECK(g_env.ship_paces[ship] == 60u);
    CHECK(!g_env.submissions.empty());
    CHECK(g_env.submissions.back().frame_kind == OSM_FRAME_SHIP);
    CHECK(g_env.submissions.back().frame_handle == ship);
    CHECK(!g_env.submissions.back().instances.empty());

    const uint32_t actor_id = g_env.submissions.back().instances[0].actor_id;

    // Trigger OSM_EVENT_INTERACT using contact=actor_id (API 1.3 wire convention).
    OsmEvent interact = {};
    interact.size = sizeof(interact);
    interact.kind = OSM_EVENT_INTERACT;
    interact.contact = actor_id;
    g_env.mod.event(ship, &interact);
    CHECK(g_env.card_open);
    CHECK(!g_env.opened_cards.empty());

    // Trigger OSM_EVENT_UI_CHOICE value=1 ("Status / News"), then value=0 (dismiss).
    OsmEvent choice = {};
    choice.size = sizeof(choice);
    choice.kind = OSM_EVENT_UI_CHOICE;
    choice.value = 1.0f;
    g_env.mod.event(ship, &choice);
    CHECK(g_env.card_open);
    CHECK(containsStr(g_env.opened_cards.back().body, "Kestrel Reach") ||
          containsStr(g_env.opened_cards.back().body, "Starship"));

    choice.value = 0.0f;
    g_env.mod.event(ship, &choice);
    CHECK(!g_env.card_open);

    // osm_building_draw runs safely without crashing even with an empty building interior.
    g_env.mod.building_draw(99u, 0.75);

    g_env.mod.stop();
    CHECK(g_env.live_archetypes.empty());
    CHECK(g_env.liveVoiceCount() == 0u);
    CHECK(g_env.last_prompt_actor == 0u);
}

void testCrosshairPromptTargeting() {
    g_env.reset();
    const OsmShip ship = 11u;
    g_env.ship_states[ship] = makeSampleShipState(OSM_POWER_PLANT | OSM_LIFE_SUPPORT, OSM_GREEN, 1u);
    g_env.ship_rooms[ship] = {
        makeRoom(1u, "Bridge", -20.0f, -20.0f, 20.0f, 20.0f)
    };
    g_env.where.at = OSM_AT_SPACE;
    g_env.where.aboard = ship;
    g_env.player.parent_kind = OSM_FRAME_SHIP;
    g_env.player.parent_handle = ship;

    CHECK(g_env.mod.start() == 1);
    g_env.mod.ship_draw(ship, 0.5);
    CHECK(g_env.ship_paces[ship] == 60u);
    CHECK(!g_env.submissions.empty());
    const auto& insts = g_env.submissions.back().instances;
    CHECK(!insts.empty());

    const auto& a = insts[0];
    const float ax = a.xform[3], ay = a.xform[7], az = a.xform[11];

    // 1. Standing 6 ft away and looking directly at actor A -> prompts A.
    g_env.player.pos[0] = ax; g_env.player.pos[1] = ay - 6.0f; g_env.player.pos[2] = az;
    g_env.player.eye[0] = ax; g_env.player.eye[1] = ay - 6.0f; g_env.player.eye[2] = az + 4.5f;
    g_env.player.look[0] = 0.0f; g_env.player.look[1] = 1.0f; g_env.player.look[2] = -0.25f;
    g_env.mod.ship_draw(ship, 0.7);
    CHECK(g_env.last_prompt_actor == a.actor_id);

    // 2. Same 6 ft away, looking away -> clears prompt.
    g_env.player.look[0] = 1.0f; g_env.player.look[1] = 0.0f; g_env.player.look[2] = 0.0f;
    g_env.mod.ship_draw(ship, 0.9);
    CHECK(g_env.last_prompt_actor == 0u);

    // 3. Looking straight behind -> clears prompt.
    g_env.player.look[0] = 0.0f; g_env.player.look[1] = -1.0f; g_env.player.look[2] = 0.0f;
    g_env.mod.ship_draw(ship, 1.1);
    CHECK(g_env.last_prompt_actor == 0u);

    // 4. Looking directly at A from 14 ft away (within 15 ft DiControl::ActivationDistance) -> prompts A.
    g_env.player.pos[0] = ax; g_env.player.pos[1] = ay - 14.0f; g_env.player.pos[2] = az;
    g_env.player.eye[0] = ax; g_env.player.eye[1] = ay - 14.0f; g_env.player.eye[2] = az + 4.5f;
    g_env.player.look[0] = 0.0f; g_env.player.look[1] = 1.0f; g_env.player.look[2] = -0.1f;
    g_env.mod.ship_draw(ship, 1.3);
    CHECK(g_env.last_prompt_actor == a.actor_id);

    // 4b. Hovering above and looking downward at A from 12 ft away -> prompts A cleanly.
    {
        const float dx = 0.0f;
        const float dy = -9.6f;
        const float dz_chest = 7.2f; // hypot(9.6, 7.2) == 12.0 ft from player pos to chest (az + 3.0)
        g_env.player.pos[0] = ax + dx; g_env.player.pos[1] = ay + dy; g_env.player.pos[2] = az + 3.0f + dz_chest;
        g_env.player.eye[0] = g_env.player.pos[0];
        g_env.player.eye[1] = g_env.player.pos[1];
        g_env.player.eye[2] = g_env.player.pos[2] + 1.5f;
        g_env.player.look[0] = ax - g_env.player.eye[0];
        g_env.player.look[1] = ay - g_env.player.eye[1];
        g_env.player.look[2] = (az + 3.0f) - g_env.player.eye[2];
        g_env.mod.ship_draw(ship, 1.35);
        CHECK(g_env.last_prompt_actor == a.actor_id);
    }

    // 4c. Looking directly at A, but 18 ft away (> 15 ft reach) -> clears prompt.
    g_env.player.pos[0] = ax; g_env.player.pos[1] = ay - 18.0f; g_env.player.pos[2] = az;
    g_env.player.eye[0] = ax; g_env.player.eye[1] = ay - 18.0f; g_env.player.eye[2] = az + 4.5f;
    g_env.player.look[0] = 0.0f; g_env.player.look[1] = 1.0f; g_env.player.look[2] = -0.1f;
    g_env.mod.ship_draw(ship, 1.4);
    CHECK(g_env.last_prompt_actor == 0u);

    // 5. With multiple NPCs in reach, aiming directly at an unobstructed NPC targets it (even if another is closer in 360 deg).
    const auto& fresh = g_env.submissions.back().instances;
    if (fresh.size() >= 2u) {
        const float dirs[8][2] = {
            {1.0f, 0.0f}, {-1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, -1.0f},
            {0.7071f, 0.7071f}, {-0.7071f, 0.7071f}, {0.7071f, -0.7071f}, {-0.7071f, -0.7071f}
        };
        uint32_t chosen_id = 0u;
        float best_clear = -1.0f;
        float best_eye[3] = {0.0f, 0.0f, 0.0f};
        float best_pos[3] = {0.0f, 0.0f, 0.0f};
        float best_look[3] = {0.0f, 0.0f, 0.0f};
        for (const auto& cand : fresh) {
            const float bx = cand.xform[3], by = cand.xform[7], bz = cand.xform[11];
            for (int k = 0; k < 8; ++k) {
                const float ex = bx + dirs[k][0] * 4.0f;
                const float ey = by + dirs[k][1] * 4.0f;
                const float lx = -dirs[k][0], ly = -dirs[k][1];
                float min_off = 1e9f;
                for (const auto& other : fresh) {
                    if (other.actor_id == cand.actor_id) continue;
                    const float vx = other.xform[3] - ex, vy = other.xform[7] - ey;
                    const float proj = vx * lx + vy * ly;
                    if (proj > 0.0f && proj < 6.0f) {
                        const float perp = std::fabs(vx * (-ly) + vy * lx);
                        if (perp < min_off) min_off = perp;
                    }
                }
                if (min_off > best_clear) {
                    best_clear = min_off;
                    chosen_id = cand.actor_id;
                    best_pos[0] = ex; best_pos[1] = ey; best_pos[2] = bz;
                    best_eye[0] = ex; best_eye[1] = ey; best_eye[2] = bz + 2.5f;
                    best_look[0] = lx; best_look[1] = ly; best_look[2] = 0.0f;
                }
            }
        }
        CHECK(chosen_id != 0u);
        CHECK(best_clear > 1.6f);
        g_env.player.pos[0] = best_pos[0]; g_env.player.pos[1] = best_pos[1]; g_env.player.pos[2] = best_pos[2];
        g_env.player.eye[0] = best_eye[0]; g_env.player.eye[1] = best_eye[1]; g_env.player.eye[2] = best_eye[2];
        g_env.player.look[0] = best_look[0]; g_env.player.look[1] = best_look[1]; g_env.player.look[2] = best_look[2];
        g_env.mod.ship_draw(ship, 1.5);
        CHECK(g_env.last_prompt_actor == chosen_id);
    }

    g_env.mod.stop();
}

void testBuildingDrawGatingAndMultiFrameRegistry() {
    // Review Focus #4: outdoors osm_building_draw promotes zero actors & preserves street prompt;
    // entering building 77 promotes <= 16 interior actors, osm_world_tick does not prune building 77's
    // registry, interior prompt + OSM_EVENT_INTERACT works, and leaving demotes & clears cleanly.
    g_env.reset();
    g_env.options["density"] = "crowded";
    g_env.options["city-npcs"] = "on";
    g_env.options["server-city-walkers"] = "takeover";
    g_env.where.at = OSM_AT_CITY;
    g_env.world_frame.size = sizeof(OsmWorldFrame);
    g_env.world_frame.world_id = 77u;
    g_env.world_frame.world_kind = 1u;
    g_env.city.size = sizeof(OsmCityInfo);
    g_env.city.settlement_kind = OSM_SETTLEMENT_CITY;
    g_env.city.capitol_id = 77u;
    copyText(g_env.city.name, sizeof(g_env.city.name), "Solis Harbor");
    copyText(g_env.city.resident_species, sizeof(g_env.city.resident_species), "human");
    g_env.city.residents = 160u;
    g_env.city.has_air = 1u;
    g_env.city.has_morale = 1u;
    g_env.city.morale_x100 = 85.0f;
    g_env.city.sun_level = 0.01f; // night -> DayShift residents IndoorsHidden inside Home(77)

    auto makeBld = [](OsmBuilding h, uint32_t ind, float x, float y, uint32_t res, uint32_t wrk, uint32_t loaded) {
        OsmBuildingInfo b = {};
        b.handle = h;
        b.industry_type = ind;
        b.capitol_id = 77u;
        b.design_loaded = loaded;
        b.residents = res;
        b.workers = wrk;
        b.transform[0] = 1.0f; b.transform[5] = 1.0f; b.transform[10] = 1.0f;
        b.transform[3] = x; b.transform[7] = y; b.transform[11] = 0.0f;
        b.site_min[0] = -8.0f; b.site_min[1] = -8.0f; b.site_max[0] = 8.0f; b.site_max[1] = 8.0f; b.site_max[2] = 12.0f;
        b.hull_min[0] = -6.0f; b.hull_min[1] = -6.0f; b.hull_max[0] = 6.0f; b.hull_max[1] = 6.0f; b.hull_max[2] = 12.0f;
        b.entrance_count = 1u;
        b.entrances[0][0] = x; b.entrances[0][1] = y - 8.5f; b.entrances[0][2] = 0.0f;
        return b;
    };
    g_env.buildings = {
        makeBld(77u, 20u,  0.0f, 20.0f, 140u,  0u, 1u),
        makeBld(78u, 20u, 40.0f, 20.0f,  20u,  0u, 1u),
        makeBld(79u, 75u, 80.0f, 20.0f,   0u, 40u, 0u)
    };
    OsmRoadSegment road = {};
    road.road_type = 20u;
    road.width_ft = 14.0f;
    road.start_xyz[0] = -40.0f; road.start_xyz[1] = 0.0f;
    road.end_xyz[0]   = 100.0f; road.end_xyz[1]   = 0.0f;
    g_env.roads = { road };

    g_env.bld_rooms[77u] = {
        makeRoom(1u, "Lobby",    -10.0f, -10.0f, 10.0f, 10.0f),
        makeRoom(2u, "Quarters",  10.0f, -10.0f, 30.0f, 10.0f)
    };
    OsmWalkEdge b77_door = {};
    b77_door.edge_id = 1u; b77_door.edge_kind = OSM_EDGE_DOOR;
    b77_door.from_room = 1u; b77_door.to_room = 2u;
    b77_door.p0[0] = 10.0f; b77_door.p1[0] = 10.0f;
    b77_door.open = 1u; b77_door.gravity_up[2] = 1.0f;
    g_env.bld_edges[77u] = { b77_door };
    OsmWalkSpot b77_berth = {};
    b77_berth.spot_id = 1u; b77_berth.spot_kind = OSM_SPOT_BERTH; b77_berth.room_id = 2u;
    b77_berth.pos[0] = 18.0f; b77_berth.pos[1] = 0.0f; b77_berth.facing[1] = 1.0f; b77_berth.gravity_up[2] = 1.0f;
    g_env.bld_spots[77u] = { b77_berth };
    g_env.bld_rooms[78u] = { makeRoom(1u, "Hall", -10.0f, -10.0f, 10.0f, 10.0f) };

    // Deterministic outdoor street walker right in front of the player so street prompt is testable.
    OsmServerActor street_npc = {};
    street_npc.atom_id = 9501u;
    street_npc.parent_kind = OSM_FRAME_WORLD;
    street_npc.parent_handle = 0u;
    street_npc.pos[0] = 0.0f; street_npc.pos[1] = 6.0f; street_npc.pos[2] = 0.0f;
    street_npc.flags = OSM_SA_IS_ALIVE | OSM_SA_AMBIENT_WALKER;
    copyText(street_npc.species_key, sizeof(street_npc.species_key), "human");
    g_env.server_actors.push_back(street_npc);

    // 1. Outdoors (OSM_FRAME_WORLD): multiple osm_building_draw calls produce ZERO building submissions
    //    and leave the outdoor street prompt intact.
    g_env.player.parent_kind = OSM_FRAME_WORLD;
    g_env.player.parent_handle = 0u;
    g_env.player.pos[0] = 0.0f; g_env.player.pos[1] = 0.0f; g_env.player.pos[2] = 0.0f;
    g_env.player.eye[0] = 0.0f; g_env.player.eye[1] = 0.0f; g_env.player.eye[2] = 3.0f;
    g_env.player.look[0] = 0.0f; g_env.player.look[1] = 1.0f; g_env.player.look[2] = 0.0f;

    CHECK(g_env.mod.start() == 1);
    g_env.mod.world_tick(1.0);
    CHECK(g_env.last_prompt_actor == street_npc.atom_id);

    g_env.submissions.clear();
    g_env.mod.building_draw(77u, 1.0);
    g_env.mod.building_draw(78u, 1.0);
    for (const auto& b : g_env.submissions) {
        CHECK(b.frame_kind != OSM_FRAME_BUILDING);
    }
    CHECK(g_env.last_prompt_actor == street_npc.atom_id);

    // 2. Enter building 77 (OSM_FRAME_BUILDING, handle 77): promotes <= 16 interior actors;
    //    osm_world_tick does NOT prune building 77's registry; interior prompt + interact works!
    g_env.player.parent_kind = OSM_FRAME_BUILDING;
    g_env.player.parent_handle = 77u;
    g_env.mod.world_tick(2.0);
    g_env.submissions.clear();
    g_env.mod.building_draw(77u, 2.0);
    g_env.mod.building_draw(78u, 2.0); // non-active building must still be gated out!

    const SubmittedBatch* b77_batch = nullptr;
    for (const auto& b : g_env.submissions) {
        if (b.frame_kind == OSM_FRAME_BUILDING) {
            CHECK(b.frame_handle == 77u);
            b77_batch = &b;
        }
    }
    CHECK(b77_batch != nullptr);
    uint32_t interior_actor_id = 0u;
    if (b77_batch) {
        CHECK(!b77_batch->instances.empty());
        CHECK(b77_batch->instances.size() <= npc::CrowdSim::kMaxInteriorActorsPerBuilding);
        const auto& a = b77_batch->instances[0];
        interior_actor_id = a.actor_id;
        // Aim directly at interior actor a from 5 ft away.
        g_env.player.pos[0] = a.xform[3]; g_env.player.pos[1] = a.xform[7] - 5.0f; g_env.player.pos[2] = a.xform[11];
        g_env.player.eye[0] = a.xform[3]; g_env.player.eye[1] = a.xform[7] - 5.0f; g_env.player.eye[2] = a.xform[11] + 3.0f;
        g_env.player.look[0] = 0.0f; g_env.player.look[1] = 1.0f; g_env.player.look[2] = 0.0f;
        g_env.mod.building_draw(77u, 2.05);
        CHECK(g_env.last_prompt_actor == interior_actor_id);
        CHECK(containsStr(g_env.last_prompt_text, "Talk to "));
    }

    // Subsequent osm_world_tick while indoors must NOT prune building 77's registry or clear interior prompt!
    g_env.mod.world_tick(2.1);
    CHECK(g_env.last_prompt_actor == interior_actor_id);

    OsmEvent interact = {};
    interact.size = sizeof(interact);
    interact.kind = OSM_EVENT_INTERACT;
    interact.contact = interior_actor_id;
    g_env.mod.event(0u, &interact);
    CHECK(g_env.card_open);
    CHECK(!g_env.opened_cards.empty());
    CHECK(g_env.opened_cards.back().actor_id == interior_actor_id);

    OsmEvent close_ev = {};
    close_ev.size = sizeof(close_ev);
    close_ev.kind = OSM_EVENT_UI_CHOICE;
    close_ev.value = 0.0f;
    g_env.mod.event(0u, &close_ev);
    CHECK(!g_env.card_open);

    // 3. Leave building 77 back to OSM_FRAME_WORLD -> clean demotion & building registry clear.
    g_env.player.parent_kind = OSM_FRAME_WORLD;
    g_env.player.parent_handle = 0u;
    g_env.player.pos[0] = 0.0f; g_env.player.pos[1] = 0.0f; g_env.player.pos[2] = 0.0f;
    g_env.player.eye[0] = 0.0f; g_env.player.eye[1] = 0.0f; g_env.player.eye[2] = 3.0f;
    g_env.player.look[0] = 0.0f; g_env.player.look[1] = 1.0f; g_env.player.look[2] = 0.0f;
    g_env.mod.world_tick(2.5);
    g_env.mod.world_tick(4.8);

    // Old interior actor must no longer be interactable in registry while outdoors.
    g_env.mod.event(0u, &interact);
    CHECK(!g_env.card_open);

    g_env.submissions.clear();
    g_env.mod.building_draw(77u, 4.9);
    for (const auto& b : g_env.submissions) {
        CHECK(b.frame_kind != OSM_FRAME_BUILDING);
    }

    g_env.mod.stop();
    CHECK(g_env.live_archetypes.empty());
    CHECK(g_env.live_meshes.empty());
    CHECK(g_env.liveVoiceCount() == 0u);
}

void testLiveCityMainIntegrationAndInteriors() {
    g_env.reset();
    g_env.options["night-crowd"] = "low";
    g_env.options["city-npcs"] = "on";
    g_env.options["density"] = "medium";

    // Ringworld with real WorldShape (kind=2, radius=2818897.64 ft).
    g_env.world_frame.size = sizeof(OsmWorldFrame);
    g_env.world_frame.world_id = 0xA11CE001ull;
    g_env.world_frame.world_kind = 2u;
    g_env.world_frame.radius_ft = 2818897.64f;
    g_env.world_frame.in_enclosure = 0u;

    g_env.city.size = sizeof(OsmCityInfo);
    g_env.city.settlement_kind = OSM_SETTLEMENT_CITY;
    g_env.city.capitol_id = 77u;
    g_env.city.residents = 1200u;
    g_env.city.has_air = 1u;
    g_env.city.sun_level = 1.0f;
    copyText(g_env.city.resident_species, sizeof(g_env.city.resident_species), "human");

    // Two buildings with doors near origin + roads.
    auto addBld = [&](OsmBuilding h, float x, float y) {
        OsmBuildingInfo b = {};
        b.handle = h;
        b.industry_type = 105u;
        b.capitol_id = 77u;
        b.design_loaded = 1u;
        b.residents = 20u;
        b.transform[0] = 1.0f; b.transform[5] = 1.0f; b.transform[10] = 1.0f;
        b.transform[3] = x; b.transform[7] = y; b.transform[11] = 0.0f;
        b.hull_min[0] = -16.0f; b.hull_min[1] = -16.0f; b.hull_min[2] = 0.0f;
        b.hull_max[0] =  16.0f; b.hull_max[1] =  16.0f; b.hull_max[2] = 24.0f;
        std::memcpy(b.site_min, b.hull_min, sizeof(b.site_min));
        std::memcpy(b.site_max, b.hull_max, sizeof(b.site_max));
        b.entrance_count = 1u;
        b.entrances[0][0] = x; b.entrances[0][1] = y - 16.0f; b.entrances[0][2] = 0.0f;
        g_env.buildings.push_back(b);
    };
    addBld(501u, 0.0f, 30.0f);
    addBld(502u, 120.0f, 30.0f);
    g_env.bld_rooms[501u] = { makeRoom(1u, "Tavern Hall", -14.0f, -14.0f, 14.0f, 14.0f) };
    OsmRoadSegment rd = {};
    rd.road_type = 20u; rd.width_ft = 24.0f;
    rd.start_xyz[0] = -160.0f; rd.start_xyz[1] = 0.0f; rd.start_xyz[2] = 0.0f;
    rd.end_xyz[0] = 240.0f; rd.end_xyz[1] = 0.0f; rd.end_xyz[2] = 0.0f;
    g_env.roads.push_back(rd);

    g_env.player.parent_kind = OSM_FRAME_WORLD;
    g_env.player.parent_handle = 0u;
    g_env.player.pos[0] = 0.0f; g_env.player.pos[1] = 0.0f; g_env.player.pos[2] = 0.0f;
    g_env.player.eye[0] = 0.0f; g_env.player.eye[1] = 0.0f; g_env.player.eye[2] = 3.0f;
    g_env.player.look[0] = 0.0f; g_env.player.look[1] = 1.0f; g_env.player.look[2] = 0.0f;

    CHECK(g_env.mod.start() == 1);
    double t = 0.0;
    for (int i = 0; i < 90; ++i) {
        t += 0.05;
        g_env.mod.world_tick(t);
    }

    // LiveCrowd submitted world actors, and interacting with one opens a dialogue card.
    uint32_t live_actor_id = 0u;
    size_t last_world_count = 0u;
    for (const auto& b : g_env.submissions) {
        if (b.frame_kind == OSM_FRAME_WORLD) {
            last_world_count = b.instances.size();
            if (!b.instances.empty()) live_actor_id = b.instances[0].actor_id;
        }
    }
    CHECK(last_world_count > 0u);
    CHECK(live_actor_id != 0u);

    // Building 501 door is at (0, 14, 0) — within 60 ft of player -> live interior opens on building_draw!
    g_env.submissions.clear();
    g_env.mod.building_draw(501u, t + 0.05);
    bool b501_drawn = false;
    for (const auto& b : g_env.submissions) {
        if (b.frame_kind == OSM_FRAME_BUILDING && b.frame_handle == 501u) {
            b501_drawn = true;
            CHECK(!b.instances.empty());
            CHECK(b.instances.size() <= npc::CrowdSim::kMaxInteriorActorsPerBuilding);
        }
    }
    CHECK(b501_drawn);

    // Viewer transform from SHIP frame using to_parent keeps LiveCrowd alive while aboard landed ship.
    OsmShipState landed = makeSampleShipState();
    landed.parent_ship = 0u;
    landed.to_parent[0] = 1.0f; landed.to_parent[5] = 1.0f; landed.to_parent[10] = 1.0f;
    landed.to_parent[3] = 10.0f; landed.to_parent[7] = -10.0f; landed.to_parent[11] = 2.0f;
    g_env.ship_states[99u] = landed;
    g_env.player.parent_kind = OSM_FRAME_SHIP;
    g_env.player.parent_handle = 99u;
    g_env.submissions.clear();
    t += 0.1;
    g_env.mod.world_tick(t);
    bool world_still_submitted = false;
    for (const auto& b : g_env.submissions) {
        if (b.frame_kind == OSM_FRAME_WORLD && !b.instances.empty()) world_still_submitted = true;
    }
    CHECK(world_still_submitted);

    // City absent for > 5 seconds clears LiveCrowd and submits an empty world batch.
    g_env.city.settlement_kind = 0u;
    g_env.submissions.clear();
    g_env.mod.world_tick(t + 1.0);
    g_env.mod.world_tick(t + 6.5);
    bool cleared_empty = false;
    for (const auto& b : g_env.submissions) {
        if (b.frame_kind == OSM_FRAME_WORLD && b.instances.empty()) cleared_empty = true;
    }
    CHECK(cleared_empty);

    // Radius 0 + |pos| > 1500 draws nobody (submits empty batch rather than stale actors).
    g_env.world_frame.world_id = 0xA11CE002ull;
    g_env.world_frame.world_kind = 0u;
    g_env.world_frame.radius_ft = 0.0f;
    g_env.city.settlement_kind = OSM_SETTLEMENT_CITY;
    g_env.player.parent_kind = OSM_FRAME_WORLD;
    g_env.player.parent_handle = 0u;
    g_env.player.pos[0] = 2500.0f; g_env.player.pos[1] = 0.0f; g_env.player.pos[2] = 0.0f;
    g_env.submissions.clear();
    g_env.mod.world_tick(t + 7.0);
    for (const auto& b : g_env.submissions) {
        if (b.frame_kind == OSM_FRAME_WORLD) CHECK(b.instances.empty());
    }

    g_env.mod.stop();
}

void testCrewCountOverridePrecedenceAndZeroCrewUi() {
    g_env.reset();
    const OsmShip ship = 55u;
    OsmShipState st = makeSampleShipState();
    st.crew_capacity = 10u;
    copyText(st.design, sizeof(st.design), "Horizon Mk2");
    g_env.ship_states[ship] = st;
    g_env.ship_rooms[ship] = {
        makeRoom(1u, "Bridge", -14.0f, -14.0f, 14.0f, 14.0f),
        makeRoom(2u, "Crew Quarters", 14.0f, -14.0f, 36.0f, 14.0f)
    };
    OsmWalkEdge e = {};
    e.edge_id = 1u; e.edge_kind = static_cast<uint32_t>(npc::WalkEdgeKind::Door);
    e.from_room = 1u; e.to_room = 2u;
    e.p0[0] = 14.0f; e.p1[0] = 14.0f; e.open = 1u; e.gravity_up[2] = 1.0f;
    g_env.ship_edges[ship] = { e };

    OsmStation cmd = {};
    cmd.kind = OSM_STATION_COMMAND;
    cmd.at[0] = 0.0f; cmd.at[1] = 5.0f; cmd.at[2] = 2.0f;
    g_env.ship_stations[ship] = { cmd };

    // Builder design tag requests 4 crew; mod option requests 2 -> tag must win over option!
    OsmTaggedPart tag = {};
    tag.part = 701u;
    copyText(tag.group, sizeof(tag.group), "#osm1-x-immersive-npcs-crew-n4");
    g_env.ship_tagged[ship] = { tag };
    g_env.options["ship-crew"] = "2";

    g_env.player.parent_kind = OSM_FRAME_SHIP;
    g_env.player.parent_handle = ship;
    g_env.player.pos[0] = 0.0f; g_env.player.pos[1] = 0.0f; g_env.player.pos[2] = 0.0f;
    g_env.player.eye[0] = 0.0f; g_env.player.eye[1] = 0.0f; g_env.player.eye[2] = 3.0f;
    g_env.player.look[0] = 0.0f; g_env.player.look[1] = 1.0f; g_env.player.look[2] = 0.0f;

    CHECK(g_env.mod.start() == 1);
    auto lastShipCount = [&]() -> size_t {
        for (auto it = g_env.submissions.rbegin(); it != g_env.submissions.rend(); ++it) {
            if (it->frame_kind == OSM_FRAME_SHIP && it->frame_handle == ship) return it->instances.size();
        }
        return 9999u;
    };

    // Advance enough frames for budgeted room grids to finish.
    double t = 0.0;
    for (int i = 0; i < 40; ++i) {
        t += 0.05;
        g_env.mod.ship_draw(ship, t);
    }
    CHECK(lastShipCount() == 4u);

    // Move crew out of crosshair if needed, aim at Command station -> "Ship Crew" prompt appears (0x5F000001u).
    // Even if an NPC happens to be in front of the player, interacting directly with 0x5F000001u opens the card.
    OsmEvent interact_ctrl = {};
    interact_ctrl.size = sizeof(interact_ctrl);
    interact_ctrl.kind = OSM_EVENT_INTERACT;
    interact_ctrl.contact = 0x5F000001u;
    g_env.mod.event(ship, &interact_ctrl);
    CHECK(g_env.card_open);
    CHECK(!g_env.opened_cards.empty());
    CHECK(containsStr(g_env.opened_cards.back().speaker, "Ship Crew"));
    CHECK(g_env.opened_cards.back().choice_count == 4u);

    // Page 1: "-1 Crew", "+1 Crew", "More", "As Built".
    CHECK(containsStr(g_env.opened_cards.back().choices[0], "-1 Crew"));
    CHECK(containsStr(g_env.opened_cards.back().choices[1], "+1 Crew"));
    CHECK(containsStr(g_env.opened_cards.back().choices[2], "More"));
    CHECK(containsStr(g_env.opened_cards.back().choices[3], "As Built"));

    // Choice 3: "More" -> Page 2: "None (0)", "-5 Crew", "+5 Crew", "Back".
    OsmEvent pick = {};
    pick.size = sizeof(pick);
    pick.kind = OSM_EVENT_UI_CHOICE;
    pick.value = 3.0f;
    g_env.mod.event(ship, &pick);
    CHECK(containsStr(g_env.opened_cards.back().choices[0], "None (0)"));

    // Choice 1 on Page 2: "None (0)" -> persists per-ship override = 0, beats design tag & option, submits empty batch!
    pick.value = 1.0f;
    g_env.mod.event(ship, &pick);
    // Close card (choice 0) so crosshair prompt resumes.
    pick.value = 0.0f;
    g_env.mod.event(ship, &pick);
    CHECK(!g_env.card_open);

    g_env.submissions.clear();
    t += 0.1;
    g_env.mod.ship_draw(ship, t);
    CHECK(lastShipCount() == 0u);

    // On the 0-crew ship, aiming at Command station MUST still offer the "Ship Crew" prompt!
    g_env.last_prompt_actor = 0u;
    g_env.last_prompt_text.clear();
    t += 0.1;
    g_env.mod.ship_draw(ship, t);
    CHECK(g_env.last_prompt_actor == 0x5F000001u);
    CHECK(containsStr(g_env.last_prompt_text, "Ship Crew"));

    // Re-open card via prompt interact -> Choice 2 ("+1 Crew") restores 1 crew member immediately.
    g_env.mod.event(ship, &interact_ctrl);
    CHECK(g_env.card_open);
    pick.value = 2.0f;
    g_env.mod.event(ship, &pick);
    t += 0.1;
    g_env.mod.ship_draw(ship, t);
    CHECK(lastShipCount() == 1u);

    // Choice 4 ("As Built") removes the per-ship override -> reverts to design tag (4 crew).
    pick.value = 4.0f;
    g_env.mod.event(ship, &pick);
    t += 0.1;
    g_env.mod.ship_draw(ship, t);
    CHECK(lastShipCount() == 4u);

    g_env.mod.stop();

    // Without design tag, mod option "ship-crew" = "2" applies.
    g_env.ship_tagged[ship].clear();
    CHECK(g_env.mod.start() == 1);
    g_env.submissions.clear();
    for (int i = 0; i < 40; ++i) {
        t += 0.05;
        g_env.mod.ship_draw(ship, t);
    }
    CHECK(lastShipCount() == 2u);
    g_env.mod.stop();
}

void testShipAboardEarlyExitAndCrewSpecies() {
    g_env.reset();
    g_env.options["ship-crew"] = "16";

    const OsmShip distant_ship = 201u;
    const OsmShip board_ship = 202u;
    const OsmShip fallback_ship = 203u;

    auto setupShip = [&](OsmShip sh, const char* name, const char* dom_species) {
        OsmShipState st = makeSampleShipState();
        copyText(st.name, sizeof(st.name), name);
        copyText(st.design, sizeof(st.design), name);
        copyText(st.dominant_species, sizeof(st.dominant_species), dom_species);
        st.crew_capacity = 16u;
        g_env.ship_states[sh] = st;
        g_env.ship_rooms[sh] = {
            makeRoom(1u, "Bridge", -14.0f, -14.0f, 14.0f, 14.0f),
            makeRoom(2u, "Crew Quarters", 14.0f, -14.0f, 40.0f, 14.0f)
        };
        OsmWalkEdge e = {};
        e.edge_id = 1u; e.edge_kind = static_cast<uint32_t>(npc::WalkEdgeKind::Door);
        e.from_room = 1u; e.to_room = 2u;
        e.p0[0] = 14.0f; e.p1[0] = 14.0f; e.open = 1u; e.gravity_up[2] = 1.0f;
        g_env.ship_edges[sh] = { e };
    };

    setupShip(distant_ship, "Distant Station", "human");
    setupShip(board_ship, "Mixed Cruiser", "Flycanthrope=50;Chudlet=50");
    setupShip(fallback_ship, "Server Crew Ship", "");

    // Roster entry on slot 0 overrides dominant_species with Myridian.
    OsmRosterEntry re0 = {};
    re0.berth_id = 1u;
    re0.occ_id = 501u;
    copyText(re0.occ_name, sizeof(re0.occ_name), "Captain Vex");
    copyText(re0.species_key, sizeof(re0.species_key), "Myridian");
    g_env.ship_roster[board_ship] = { re0 };

    // Live server actor aboard fallback_ship provides species fallback when dominant_species & roster are empty.
    OsmServerActor sa = {};
    sa.atom_id = 7777u;
    sa.parent_kind = OSM_FRAME_SHIP;
    sa.parent_handle = fallback_ship;
    sa.flags = OSM_SA_IS_ALIVE;
    copyText(sa.species_key, sizeof(sa.species_key), "Krellian");
    g_env.server_actors.push_back(sa);

    g_env.ship_aboard_map[distant_ship] = 0;
    g_env.ship_aboard_map[board_ship] = 1;
    g_env.ship_aboard_map[fallback_ship] = 1;

    g_env.player.parent_kind = OSM_FRAME_SHIP;
    g_env.player.parent_handle = board_ship;

    CHECK(g_env.mod.start() == 1);

    // 1. Not aboard distant_ship: early exit -> zero nav build, zero submissions, pace throttled once to 2 Hz.
    g_env.submissions.clear();
    g_env.mod.ship_draw(distant_ship, 1.0);
    g_env.mod.ship_draw(distant_ship, 1.1);
    g_env.mod.ship_draw(distant_ship, 1.2);
    CHECK(g_env.ship_walk_rooms_calls[distant_ship] == 0u);
    CHECK(g_env.submissions.empty());
    CHECK(g_env.ship_paces[distant_ship] == 2u);
    CHECK(g_env.ship_pace_calls[distant_ship] == 1u);

    // 2. Un-submitted building drawn while outdoors -> zero redundant clear submissions.
    g_env.submissions.clear();
    g_env.mod.building_draw(999u, 1.3);
    g_env.mod.building_draw(999u, 1.4);
    CHECK(g_env.submissions.empty());

    // 3. Aboard board_ship: pace set to 60 Hz, actors submitted with Myridian (roster[0]) + weighted Flycanthrope & Chudlet.
    g_env.archetype_species_keys.clear();
    double t = 2.0;
    for (int i = 0; i < 40; ++i) {
        t += 0.05;
        g_env.mod.ship_draw(board_ship, t);
    }
    CHECK(g_env.ship_paces[board_ship] == 60u);
    CHECK(g_env.ship_walk_rooms_calls[board_ship] > 0u);
    bool saw_myridian = false, saw_fly = false, saw_chud = false;
    for (const auto& sp : g_env.archetype_species_keys) {
        if (sp == "Myridian") saw_myridian = true;
        if (sp == "Flycanthrope") saw_fly = true;
        if (sp == "Chudlet") saw_chud = true;
    }
    CHECK(saw_myridian);
    CHECK(saw_fly);
    CHECK(saw_chud);

    // 4. Disembark board_ship: first call clears once and throttles to 2 Hz; second call does zero work/submissions.
    g_env.ship_aboard_map[board_ship] = 0;
    const uint32_t walk_calls_before_leave = g_env.ship_walk_rooms_calls[board_ship];
    g_env.submissions.clear();
    g_env.mod.ship_draw(board_ship, t + 0.1);
    CHECK(g_env.ship_paces[board_ship] == 2u);
    CHECK(g_env.submissions.size() == 1u && g_env.submissions[0].instances.empty());
    CHECK(g_env.ship_walk_rooms_calls[board_ship] == walk_calls_before_leave);

    g_env.submissions.clear();
    g_env.mod.ship_draw(board_ship, t + 0.2);
    CHECK(g_env.submissions.empty());
    CHECK(g_env.ship_walk_rooms_calls[board_ship] == walk_calls_before_leave);

    // Re-board board_ship: restores 60 Hz pace immediately.
    g_env.ship_aboard_map[board_ship] = 1;
    g_env.mod.ship_draw(board_ship, t + 0.3);
    CHECK(g_env.ship_paces[board_ship] == 60u);

    // 5. Fallback ship with empty dominant_species & roster uses live osm_server_actors species ("Krellian").
    g_env.archetype_species_keys.clear();
    g_env.player.parent_handle = fallback_ship;
    for (int i = 0; i < 40; ++i) {
        t += 0.05;
        g_env.mod.ship_draw(fallback_ship, t);
    }
    bool saw_krellian = false;
    for (const auto& sp : g_env.archetype_species_keys) {
        if (sp == "Krellian") saw_krellian = true;
    }
    CHECK(saw_krellian);

    g_env.mod.stop();
}

} // namespace

int main() {
    testChatterDedupPreemptionAndCloakHush();
    testSoundscapeCloakQuietOptionAndVoiceCap();
    testFourCardChoicesGroundedAndClearRoomOrder();
    testMockDialogueProviderSeamSyncAndAsync();
    testServerCityWalkersModesAndTakeoverParity();
    testWorldTickBeforeShipDrawDoesNotFreezeShipAndArchetypeCap();
    testTakeoverTintAndCityAmbientStop();
    testMainLifecycleShipInteractAndBuildingDraw();
    testCrosshairPromptTargeting();
    testBuildingDrawGatingAndMultiFrameRegistry();
    testLiveCityMainIntegrationAndInteriors();
    testCrewCountOverridePrecedenceAndZeroCrewUi();
    testShipAboardEarlyExitAndCrewSpecies();

    if (g_failures > 0) {
        std::fprintf(stderr, "dialogue_and_sound_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("dialogue_and_sound_test: ALL TESTS PASSED\n");
    return 0;
}

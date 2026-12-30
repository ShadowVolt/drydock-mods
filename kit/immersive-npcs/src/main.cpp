// SPDX-License-Identifier: MIT
// Immersive NPCs mod entry (OSM API 1.3): pure portable C++17 compiled to .dll, .so, and .wasm.
#define OSM_MAIN
#define OSM_HAS_SHIP_DRAW
#define OSM_HAS_WORLD_TICK
#define OSM_HAS_BUILDING_DRAW
#include "osm.h"

OSM_NO_DISPLAYS

#include "dialogue.h"
#include "identity.h"
#include "nav_city.h"
#include "nav_ship.h"
#include "pack_loader.h"
#include "prop_cache.h"
#include "routine.h"
#include "sim_clock.h"
#include "sim_crowd.h"
#include "social.h"
#include "soundscape.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

static_assert(sizeof(OsmShipState) == 600, "OsmShipState ABI size must be 600 bytes");
static_assert(offsetof(OsmShipState, structure) == 20, "OsmShipState.structure must stay at offset 20");
static_assert(offsetof(OsmShipState, ship_structure) == 520, "OsmShipState.ship_structure must be at offset 520");

#if defined(__wasm__)
// Sandboxed Preview WASM permits only "osm" host imports. wasi-sdk libc++/libc++abi
// reference fd_close/fd_seek/fd_write through abort/stdio paths that never run in a mod;
// stub those imports to ENOSYS (52), matching api/osm_preview.c's poll_oneoff pattern.
extern "C" {
__attribute__((weak)) int32_t __imported_wasi_snapshot_preview1_fd_close(int32_t fd) {
    (void)fd;
    return 52;
}
__attribute__((weak)) int32_t __imported_wasi_snapshot_preview1_fd_seek(int32_t fd, int64_t offset, int32_t whence, int32_t retptr0) {
    (void)fd; (void)offset; (void)whence; (void)retptr0;
    return 52;
}
__attribute__((weak)) int32_t __imported_wasi_snapshot_preview1_fd_write(int32_t fd, int32_t iovs, int32_t iovs_len, int32_t retptr0) {
    (void)fd; (void)iovs; (void)iovs_len; (void)retptr0;
    return 52;
}
}
#endif

namespace {

constexpr uint32_t kMaxArchetypes = 64u;
constexpr uint32_t kMaxServerActors = 64u;
constexpr uint32_t kMaxRoster = 128u;
constexpr float kInteractRangeFt = 10.0f;
constexpr float kCrosshairRadiusFt = 1.5f;
constexpr double kOptionRefreshS = 1.0;

struct ActorMeta {
    uint32_t actor_id = 0;
    uint32_t npc_id = 0;
    uint32_t slot_idx = 0;
    uint64_t entity_id = 0;
    uint64_t seen_gen = 0;
    uint32_t frame_kind = OSM_FRAME_SHIP;
    uint32_t frame_handle = 0;
    OsmShip ship = 0;
    bool is_city = false;
    bool is_server_walker = false;
    bool is_droid = false;
    std::string name;
    std::string role;
    npc::Trait trait = npc::Trait::Stoic;
    uint32_t room_id = 0;
    std::string room_name;
    float pos[3] = { 0.0f, 0.0f, 0.0f };
    float up[3] = { 0.0f, 0.0f, 1.0f };
};

// Key archetypes strictly on (species, outfit); per-NPC color variation flows through
// OsmActorInstance::tint_rgba so large crowds never exhaust kMaxArchetypes.
struct ArchetypeKey {
    std::string species;
    uint32_t outfit = 0;

    bool operator==(const ArchetypeKey& o) const {
        return outfit == o.outfit && species == o.species;
    }
};

struct ArchetypeKeyHash {
    size_t operator()(const ArchetypeKey& k) const {
        uint64_t h = 14695981039346656037ull;
        for (unsigned char c : k.species) {
            h ^= c;
            h *= 1099511628211ull;
        }
        h ^= k.outfit;
        h *= 1099511628211ull;
        return static_cast<size_t>(h ^ (h >> 32));
    }
};

struct ModState {
    bool running = false;
    npc::PackLoader packs;
    npc::IdentityStore ids;
    npc::ShipNav ship_nav;
    npc::CityNav city_nav;
    npc::CrowdSim crowd;
    npc::DialogueEngine dialogue;
    npc::Soundscape soundscape;
    npc::SimClock clock;
    npc::PropCache prop_cache;

    // Parsed options
    npc::Density density = npc::Density::Medium;
    bool ship_npcs = true;
    bool city_npcs = true;
    bool shadows = true;
    bool ambient_audio = true;
    std::string interact_key_label = "E";
    uint32_t walker_mode = OSM_WALKERS_OFF;
    uint32_t applied_walker_mode = UINT32_MAX;

    double last_option_poll_s = -100.0;
    double last_room_cond_poll_s = -100.0;
    uint32_t last_power_bits = UINT32_MAX;
    double last_ship_time_s = 0.0;
    double last_sim_time_s = 0.0;
    double last_chatter_step_s = -100.0;
    bool has_ship_time = false;
    bool has_sim_time = false;

    OsmShip last_ship = 0;
    OsmShip paced_ship = 0;
    OsmShipState last_ship_state = {};
    bool has_last_ship_state = false;
    OsmCityInfo last_city_info = {};
    bool has_last_city_info = false;
    npc::LocalClock last_city_clock;
    bool has_last_city_clock = false;
    uint32_t prompt_actor_id = 0;

    uint64_t next_reg_gen = 1;
    uint32_t chatter_topic_cursor = 0;
    std::unordered_map<ArchetypeKey, OsmArchetype, ArchetypeKeyHash> archetypes;
    std::vector<OsmClip> clips;
    std::unordered_map<uint32_t, ActorMeta> registry;
};

ModState g_mod;

// Host wrappers safe on both WASM (direct imports) and native tests (partial mock tables).
bool readOption(const char* id, char* out, uint32_t most) {
#if defined(__wasm__)
    return osm_option(id, out, most) != 0;
#else
    return (osm_host && osm_host->option) ? (osm_option(id, out, most) != 0) : false;
#endif
}

bool readShipState(OsmShip ship, OsmShipState* out) {
#if defined(__wasm__)
    return osm_ship_state(ship, out) != 0;
#else
    return (osm_host && osm_host->ship_state) ? (osm_ship_state(ship, out) != 0) : false;
#endif
}

bool readWhere(OsmWhere* out) {
#if defined(__wasm__)
    return osm_where(out) != 0;
#else
    return (osm_host && osm_host->where) ? (osm_where(out) != 0) : false;
#endif
}

bool readWorldFrame(OsmWorldFrame* out) {
#if defined(__wasm__)
    return osm_world_frame(out) != 0u;
#else
    return (osm_host && osm_host->world_frame) ? (osm_world_frame(out) != 0u) : false;
#endif
}

void writePrompt(uint32_t actor_id, const char* key_label, const char* text) {
#if defined(__wasm__)
    osm_ui_prompt(actor_id, key_label, text);
#else
    if (osm_host && osm_host->ui_prompt) osm_ui_prompt(actor_id, key_label, text);
#endif
}

void setShipPaceHost(OsmShip ship, uint32_t hz) {
#if defined(__wasm__)
    osm_ship_pace(ship, hz);
#else
    if (osm_host && osm_host->ship_pace) osm_ship_pace(ship, hz);
#endif
}

void setWalkerModeHost(uint32_t mode) {
#if defined(__wasm__)
    osm_server_walker_mode(mode);
#else
    if (osm_host && osm_host->server_walker_mode) osm_server_walker_mode(mode);
#endif
}

void freeArchetypeHost(OsmArchetype a) {
#if defined(__wasm__)
    osm_archetype_free(a);
#else
    if (osm_host && osm_host->archetype_free) osm_archetype_free(a);
#endif
}

OsmArchetype createArchetypeHost(const OsmArchetypeDesc* desc) {
#if defined(__wasm__)
    return osm_archetype_from_species(desc);
#else
    return (osm_host && osm_host->archetype_from_species) ? osm_archetype_from_species(desc) : 0u;
#endif
}

OsmClip loadClipHost(const char* pack_id, const char* file) {
#if defined(__wasm__)
    return osm_clip_load(pack_id, file);
#else
    return (osm_host && osm_host->clip_load) ? osm_clip_load(pack_id, file) : 0u;
#endif
}

uint32_t submitActorsHost(uint32_t fk, uint32_t fh, const OsmActorInstance* list, uint32_t count) {
#if defined(__wasm__)
    return osm_actors_submit(fk, fh, list, static_cast<uint32_t>(sizeof(OsmActorInstance)), count);
#else
    return (osm_host && osm_host->actors_submit)
               ? osm_actors_submit(fk, fh, list, static_cast<uint32_t>(sizeof(OsmActorInstance)), count)
               : 0u;
#endif
}

void copyText(char* dst, size_t cap, const std::string& src) {
    if (!dst || cap == 0) return;
    std::memset(dst, 0, cap);
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
}

std::string fixedText(const char* s, size_t cap) {
    if (!s || cap == 0) return {};
    size_t len = 0;
    while (len < cap && s[len] != '\0') ++len;
    return std::string(s, len);
}

uint64_t shipEntityKey(OsmShip ship, const OsmShipState& st) {
    uint64_t h = 14695981039346656037ull;
    const std::string name = fixedText(st.name, sizeof(st.name));
    const std::string design = fixedText(st.design, sizeof(st.design));
    if (!name.empty() || !design.empty()) {
        for (unsigned char c : name) { h ^= c; h *= 1099511628211ull; }
        h ^= 0xFFu;
        for (unsigned char c : design) { h ^= c; h *= 1099511628211ull; }
        return h ? h : static_cast<uint64_t>(ship);
    }
    return static_cast<uint64_t>(ship);
}

// Matches sim_crowd.cpp populateWorldActors entity key verbatim.
uint64_t cityEntityKey(const OsmCityInfo& ci) {
    return 0xC1710000ull + ci.capitol_id;
}

const char* roleLabel(npc::NpcRole role) {
    switch (role) {
        case npc::NpcRole::Crew: return "Crew";
        case npc::NpcRole::Officer: return "Officer";
        case npc::NpcRole::Engineer: return "Engineer";
        case npc::NpcRole::Security: return "Security";
        case npc::NpcRole::Passenger: return "Passenger";
        case npc::NpcRole::Shopkeeper: return "Shopkeeper";
        case npc::NpcRole::HangarTech: return "Hangar Tech";
        case npc::NpcRole::RepairTech: return "Repair Tech";
        case npc::NpcRole::MooredVisitor: return "Visitor";
        case npc::NpcRole::ServiceDroid: return "Service Droid";
        case npc::NpcRole::Civilian: return "Civilian";
        case npc::NpcRole::Worker: return "Worker";
        case npc::NpcRole::Garrison: return "Garrison";
        case npc::NpcRole::OutpostTech: return "Outpost Tech";
    }
    return "Crew";
}

OsmArchetype getOrCreateArchetype(const std::string& species, uint32_t outfit) {
    const ArchetypeKey key{ species.empty() ? std::string("human") : species, std::min<uint32_t>(outfit, 4u) };
    const auto it = g_mod.archetypes.find(key);
    if (it != g_mod.archetypes.end()) return it->second;
    if (g_mod.archetypes.size() >= kMaxArchetypes) return 0u;

    OsmArchetypeDesc desc = {};
    copyText(desc.species_key, sizeof(desc.species_key), key.species);
    desc.outfit_kind = key.outfit;
    desc.body_scale_hint = 1.0f;
    const npc::AssetRef outfit_ref = g_mod.packs.outfitAsset(key.outfit);
    if (!outfit_ref.file.empty()) {
        copyText(desc.outfit_pack_id, sizeof(desc.outfit_pack_id), outfit_ref.pack_id);
        copyText(desc.outfit_tex_file, sizeof(desc.outfit_tex_file), outfit_ref.file);
    }
    const OsmArchetype h = createArchetypeHost(&desc);
    if (h != 0u) g_mod.archetypes[key] = h;
    return h;
}

OsmArchetype getOrCreateDroidArchetype() {
    static const ArchetypeKey kDroidKey{ "__service_droid_rig__", 4u };
    const auto it = g_mod.archetypes.find(kDroidKey);
    if (it != g_mod.archetypes.end()) return it->second;
    const auto& rigs = g_mod.packs.rigs();
    if (rigs.empty() || rigs[0].file.empty() || g_mod.archetypes.size() >= kMaxArchetypes) return 0u;

    OsmArchetypeDesc desc = {};
    desc.outfit_kind = OSM_OUTFIT_WORKWEAR;
    desc.body_scale_hint = 1.0f;
    copyText(desc.custom_pack_id, sizeof(desc.custom_pack_id), rigs[0].pack_id);
    copyText(desc.custom_rig_file, sizeof(desc.custom_rig_file), rigs[0].file);
    const OsmArchetype h = createArchetypeHost(&desc);
    if (h != 0u) g_mod.archetypes[kDroidKey] = h;
    return h;
}

uint32_t mapClipHandle(uint32_t canonical_clip) {
    if (canonical_clip < g_mod.clips.size() && g_mod.clips[canonical_clip] != 0u) {
        return g_mod.clips[canonical_clip];
    }
    return canonical_clip;
}

void advanceCrowdSim(double seconds) {
    if (!g_mod.has_sim_time) {
        g_mod.last_sim_time_s = seconds;
        g_mod.has_sim_time = true;
        g_mod.crowd.tick(0.05f);
        return;
    }
    if (seconds <= g_mod.last_sim_time_s) return;
    const float dt = static_cast<float>(std::min(1.0, seconds - g_mod.last_sim_time_s));
    g_mod.last_sim_time_s = seconds;
    if (dt > 0.0f) g_mod.crowd.tick(dt);
}

void pruneShipRegistry(OsmShip ship, uint64_t keep_gen) {
    for (auto it = g_mod.registry.begin(); it != g_mod.registry.end(); ) {
        if (it->second.frame_kind == OSM_FRAME_SHIP && it->second.frame_handle == ship &&
            it->second.seen_gen != keep_gen) {
            if (it->first == g_mod.prompt_actor_id) {
                writePrompt(0u, "", "");
                g_mod.prompt_actor_id = 0u;
            }
            it = g_mod.registry.erase(it);
        } else {
            ++it;
        }
    }
}

void pruneWorldRegistry(uint64_t keep_gen) {
    for (auto it = g_mod.registry.begin(); it != g_mod.registry.end(); ) {
        if (it->second.frame_kind == OSM_FRAME_WORLD && it->second.seen_gen != keep_gen) {
            if (it->first == g_mod.prompt_actor_id) {
                writePrompt(0u, "", "");
                g_mod.prompt_actor_id = 0u;
            }
            it = g_mod.registry.erase(it);
        } else {
            ++it;
        }
    }
}

void pruneBuildingRegistry(OsmBuilding building, uint64_t keep_gen) {
    for (auto it = g_mod.registry.begin(); it != g_mod.registry.end(); ) {
        if (it->second.frame_kind == OSM_FRAME_BUILDING &&
            it->second.frame_handle == building &&
            it->second.seen_gen != keep_gen) {
            if (it->first == g_mod.prompt_actor_id) {
                writePrompt(0u, "", "");
                g_mod.prompt_actor_id = 0u;
            }
            it = g_mod.registry.erase(it);
        } else {
            ++it;
        }
    }
}

void pruneInactiveBuildingRegistries(OsmBuilding active_building) {
    for (auto it = g_mod.registry.begin(); it != g_mod.registry.end(); ) {
        if (it->second.frame_kind == OSM_FRAME_BUILDING &&
            (active_building == 0u || it->second.frame_handle != active_building)) {
            if (it->first == g_mod.prompt_actor_id) {
                writePrompt(0u, "", "");
                g_mod.prompt_actor_id = 0u;
            }
            it = g_mod.registry.erase(it);
        } else {
            ++it;
        }
    }
}

void pruneServerWalkerRegistry() {
    for (auto it = g_mod.registry.begin(); it != g_mod.registry.end(); ) {
        if (it->second.is_server_walker) {
            if (it->first == g_mod.prompt_actor_id) {
                writePrompt(0u, "", "");
                g_mod.prompt_actor_id = 0u;
            }
            it = g_mod.registry.erase(it);
        } else {
            ++it;
        }
    }
}

void drainPendingBanter(uint32_t frame_kind,
                        uint32_t frame_handle,
                        double seconds,
                        uint64_t fallback_entity_id,
                        const std::string& fallback_species,
                        uint32_t fallback_empire_id,
                        bool is_cloaked,
                        bool is_night,
                        bool fallback_quiet,
                        const npc::ShipNavData* nav,
                        const std::string& fallback_room_name) {
    npc::BanterEvent ev;
    while (g_mod.crowd.popPendingBanterForFrame(frame_kind, frame_handle, ev)) {
        std::string partner_name;
        if (ev.partner_actor_id != 0u) {
            const auto pit = g_mod.registry.find(ev.partner_actor_id);
            if (pit != g_mod.registry.end() && !pit->second.name.empty()) {
                partner_name = pit->second.name;
            }
        }
        if (partner_name.empty() && ev.partner_slot_idx != UINT32_MAX) {
            uint64_t eid = fallback_entity_id;
            const auto sit = g_mod.registry.find(ev.speaker_actor_id);
            if (sit != g_mod.registry.end() && sit->second.entity_id != 0ull) {
                eid = sit->second.entity_id;
            }
            if (eid != 0ull) {
                const npc::NpcIdentity pid = g_mod.ids.generate(
                    eid, ev.partner_slot_idx, nullptr,
                    fallback_species.empty() ? nullptr : fallback_species.c_str(),
                    UINT32_MAX, &g_mod.packs.namePool(), &g_mod.packs.species(), fallback_empire_id);
                partner_name = pid.name;
            }
        }
        if (partner_name.empty()) partner_name = "friend";

        std::string room_name = fallback_room_name;
        bool quiet = fallback_quiet;
        if (nav) {
            const auto rit = nav->room_index_by_id.find(ev.room_or_domain);
            if (rit != nav->room_index_by_id.end() && rit->second < nav->rooms.size()) {
                room_name = nav->rooms[rit->second].name;
                quiet = nav->rooms[rit->second].is_quiet;
            }
        } else {
            const auto sit = g_mod.registry.find(ev.speaker_actor_id);
            if (sit != g_mod.registry.end() && !sit->second.room_name.empty()) {
                room_name = sit->second.room_name;
            }
        }

        const uint32_t seed = ev.speaker_actor_id ^
                              (ev.partner_slot_idx * 2654435761u) ^
                              static_cast<uint32_t>(std::lround(seconds));
        const std::string line = npc::SocialGraph::buildNamedBanter(
            ev.tie_kind, ev.active_package, ev.watch_idx, partner_name, ev.recent_event_note, seed);
        if (g_mod.dialogue.tryEmitNamedBanter(ev.speaker_actor_id, ev.room_or_domain,
                                              room_name.c_str(), line, is_cloaked,
                                              is_night, quiet, seconds)) {
            g_mod.soundscape.playChatter(ev.frame_kind, ev.frame_handle, ev.pos, is_cloaked, quiet);
        }
    }
}

std::string pickAmbientChatterLine(double seconds) {
    static constexpr const char* kTopics[] = {
        "greeting", "status_ok", "directions",
        "chat_chatty", "chat_stoic", "chat_nervous", "chat_methodical", "chat_cheerful"
    };
    constexpr uint32_t kTopicCount = static_cast<uint32_t>(sizeof(kTopics) / sizeof(kTopics[0]));
    for (uint32_t tries = 0; tries < kTopicCount; ++tries) {
        const char* topic = kTopics[(g_mod.chatter_topic_cursor + tries) % kTopicCount];
        const auto lines = g_mod.packs.dialogueLines(topic);
        if (!lines.empty()) {
            const uint32_t pick = (g_mod.chatter_topic_cursor + static_cast<uint32_t>(std::lround(seconds))) %
                                  static_cast<uint32_t>(lines.size());
            g_mod.chatter_topic_cursor = (g_mod.chatter_topic_cursor + tries + 1u) % kTopicCount;
            return lines[pick];
        }
    }
    return {};
}

void loadBuiltinClips() {
    static constexpr const char* kClipKeys[14] = {
        "idle", "walk", "run", "sit", "sit_eat", "work_console", "work_kneel",
        "talk_gesture", "talk_nod", "salute", "brace", "sleep", "carry", "cower"
    };
    g_mod.clips.assign(14u, 0u);
    for (uint32_t i = 0; i < 14u; ++i) {
        const npc::AssetRef ref = g_mod.packs.clipAsset(kClipKeys[i]);
        g_mod.clips[i] = loadClipHost(ref.pack_id.c_str(), ref.file.c_str());
    }
}

void refreshOptions(double now_s, bool force) {
    if (!force && (now_s - g_mod.last_option_poll_s) < kOptionRefreshS) return;
    g_mod.last_option_poll_s = now_s;

    char buf[64];
    if (readOption("density", buf, sizeof(buf))) {
        const std::string v(buf);
        if (v == "low") g_mod.density = npc::Density::Low;
        else if (v == "high") g_mod.density = npc::Density::High;
        else if (v == "crowded") g_mod.density = npc::Density::Crowded;
        else g_mod.density = npc::Density::Medium;
    }
    const bool was_ship_npcs = g_mod.ship_npcs;
    if (readOption("ship-npcs", buf, sizeof(buf))) {
        g_mod.ship_npcs = (std::strcmp(buf, "off") != 0);
    }
    if (was_ship_npcs && !g_mod.ship_npcs) {
        g_mod.soundscape.stopAmbientBedForFrame(OSM_FRAME_SHIP);
        if (g_mod.prompt_actor_id != 0u) {
            const auto pit = g_mod.registry.find(g_mod.prompt_actor_id);
            if (pit == g_mod.registry.end() || !pit->second.is_city) {
                writePrompt(0u, "", "");
                g_mod.prompt_actor_id = 0u;
            }
        }
    }
    const bool was_city_npcs = g_mod.city_npcs;
    if (readOption("city-npcs", buf, sizeof(buf))) {
        g_mod.city_npcs = (std::strcmp(buf, "off") != 0);
    }
    if (was_city_npcs && !g_mod.city_npcs) {
        g_mod.soundscape.stopAmbientBedForFrame(OSM_FRAME_WORLD);
    }
    if (readOption("chatter", buf, sizeof(buf))) {
        g_mod.dialogue.setChatterMode(npc::DialogueEngine::parseChatterMode(buf));
    }
    if (readOption("ambient-audio", buf, sizeof(buf))) {
        g_mod.ambient_audio = (std::strcmp(buf, "off") != 0);
        g_mod.soundscape.setEnabled(g_mod.ambient_audio);
    }
    if (readOption("shadows", buf, sizeof(buf))) {
        g_mod.shadows = (std::strcmp(buf, "off") != 0);
        g_mod.crowd.setShadowsEnabled(g_mod.shadows);
    }
    if (readOption("interact-key", buf, sizeof(buf))) {
        const std::string v(buf);
        if (v == "b") g_mod.interact_key_label = "B";
        else if (v == "k") g_mod.interact_key_label = "K";
        else if (v == "l") g_mod.interact_key_label = "L";
        else if (v == "f6") g_mod.interact_key_label = "F6";
        else g_mod.interact_key_label = "E";
    }
    if (readOption("server-city-walkers", buf, sizeof(buf))) {
        const std::string v(buf);
        if (v == "takeover") g_mod.walker_mode = OSM_WALKERS_TAKEOVER;
        else if (v == "hide") g_mod.walker_mode = OSM_WALKERS_HIDE;
        else g_mod.walker_mode = OSM_WALKERS_OFF;
    } else {
        g_mod.walker_mode = OSM_WALKERS_OFF;
    }
    if (readOption("day-cycle", buf, sizeof(buf))) {
        g_mod.clock.setDayCycle(npc::SimClock::parseDayCycle(buf));
    }

    if (g_mod.applied_walker_mode != g_mod.walker_mode) {
        setWalkerModeHost(g_mod.walker_mode);
        g_mod.applied_walker_mode = g_mod.walker_mode;
    }
    if (g_mod.walker_mode == OSM_WALKERS_OFF) {
        pruneServerWalkerRegistry();
    }
}

float dot3(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// Exact closest approach between ray P(t) = eye + t * unit_dir (t >= 0) and segment Q(s) = a + s * (b - a) (s in [0, 1]).
void rayToSegmentClosest(const float eye[3], const float unit_dir[3], const float a[3], const float b[3],
                         float& out_t, float& out_d2) {
    const float v[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
    const float w0[3] = { eye[0] - a[0], eye[1] - a[1], eye[2] - a[2] };
    const float b_dot = dot3(unit_dir, v);
    const float c_dot = dot3(v, v);
    const float d_dot = dot3(unit_dir, w0);
    const float e_dot = dot3(v, w0);
    const float denom = c_dot - b_dot * b_dot; // a_dot == 1.0f

    float s = 0.0f;
    if (c_dot > 1e-6f && denom > 1e-6f) {
        s = (e_dot - b_dot * d_dot) / denom;
        if (s < 0.0f) s = 0.0f;
        else if (s > 1.0f) s = 1.0f;
    } else if (c_dot > 1e-6f) {
        s = e_dot / c_dot;
        if (s < 0.0f) s = 0.0f;
        else if (s > 1.0f) s = 1.0f;
    }

    const float q[3] = { a[0] + s * v[0], a[1] + s * v[1], a[2] + s * v[2] };
    const float q_minus_eye[3] = { q[0] - eye[0], q[1] - eye[1], q[2] - eye[2] };
    float t = dot3(q_minus_eye, unit_dir);
    if (t <= 0.0f) {
        t = 0.0f;
        if (c_dot > 1e-6f) {
            s = e_dot / c_dot;
            if (s < 0.0f) s = 0.0f;
            else if (s > 1.0f) s = 1.0f;
        }
    }

    const float px = eye[0] + t * unit_dir[0];
    const float py = eye[1] + t * unit_dir[1];
    const float pz = eye[2] + t * unit_dir[2];
    const float qx = a[0] + s * v[0];
    const float qy = a[1] + s * v[1];
    const float qz = a[2] + s * v[2];
    const float dx = px - qx;
    const float dy = py - qy;
    const float dz = pz - qz;
    out_t = t;
    out_d2 = dx * dx + dy * dy + dz * dz;
}

void updateNearestPrompt(uint32_t frame_kind, uint32_t frame_handle, const OsmPlayerView& pv, bool has_pv) {
    if (!has_pv || pv.parent_kind != frame_kind || pv.parent_handle != frame_handle || g_mod.dialogue.isCardOpen()) {
        if (g_mod.prompt_actor_id != 0u) {
            writePrompt(0u, "", "");
            g_mod.prompt_actor_id = 0u;
        }
        return;
    }

    const float look_len = std::sqrt(dot3(pv.look, pv.look));
    if (look_len < 1e-4f) {
        if (g_mod.prompt_actor_id != 0u) {
            writePrompt(0u, "", "");
            g_mod.prompt_actor_id = 0u;
        }
        return;
    }
    const float dir[3] = { pv.look[0] / look_len, pv.look[1] / look_len, pv.look[2] / look_len };
    const float max_dist2 = kInteractRangeFt * kInteractRangeFt;
    const float max_rad2 = kCrosshairRadiusFt * kCrosshairRadiusFt;

    uint32_t best_id = 0u;
    float best_t = 1e30f;
    std::string best_name;
    for (const auto& kv : g_mod.registry) {
        const ActorMeta& m = kv.second;
        const bool match = (m.frame_kind == frame_kind && m.frame_handle == frame_handle);
        if (!match) continue;
        const float mid_h = m.is_droid ? 1.8f : 3.0f;
        const float top_h = m.is_droid ? 3.5f : 5.8f;
        const float mx = m.pos[0] + mid_h * m.up[0] - pv.pos[0];
        const float my = m.pos[1] + mid_h * m.up[1] - pv.pos[1];
        const float mz = m.pos[2] + mid_h * m.up[2] - pv.pos[2];
        if ((mx * mx + my * my + mz * mz) > max_dist2) continue;

        const float seg_a[3] = {
            m.pos[0] + 0.5f * m.up[0],
            m.pos[1] + 0.5f * m.up[1],
            m.pos[2] + 0.5f * m.up[2]
        };
        const float seg_b[3] = {
            m.pos[0] + top_h * m.up[0],
            m.pos[1] + top_h * m.up[1],
            m.pos[2] + top_h * m.up[2]
        };
        float ray_t = 0.0f;
        float ray_d2 = 0.0f;
        rayToSegmentClosest(pv.eye, dir, seg_a, seg_b, ray_t, ray_d2);
        if (ray_t <= 0.0f || ray_d2 > max_rad2) continue;
        if (ray_t < best_t) {
            best_t = ray_t;
            best_id = m.actor_id;
            best_name = m.name;
        }
    }

    if (best_id != 0u) {
        const std::string label = "Talk to " + (best_name.empty() ? std::string("NPC") : best_name);
        writePrompt(best_id, g_mod.interact_key_label.c_str(), label.c_str());
        g_mod.prompt_actor_id = best_id;
    } else if (g_mod.prompt_actor_id != 0u) {
        writePrompt(0u, "", "");
        g_mod.prompt_actor_id = 0u;
    }
}

std::string findRoomHint(const npc::ShipNavData& nav, uint32_t room_id) {
    for (const auto& e : nav.edges) {
        uint32_t other = 0u;
        if (e.from_room == room_id) other = e.to_room;
        else if (e.to_room == room_id) other = e.from_room;
        if (other == 0u) continue;
        const auto it = nav.room_index_by_id.find(other);
        if (it != nav.room_index_by_id.end() && it->second < nav.rooms.size()) {
            return nav.rooms[it->second].name;
        }
    }
    return {};
}

npc::DialogueRequest buildDialogueRequestForActor(uint32_t actor_id, OsmShip event_ship) {
    npc::DialogueRequest req;
    req.actor_id = actor_id;

    const auto it = g_mod.registry.find(actor_id);
    if (it != g_mod.registry.end()) {
        const ActorMeta& m = it->second;
        req.npc_id = m.npc_id;
        req.slot_idx = m.slot_idx;
        req.entity_id = m.entity_id;
        req.is_city = m.is_city;
        req.name = m.name;
        req.role = m.role;
        req.trait = m.trait;
        req.live_world_snapshot.is_ship = !m.is_city;
        req.live_world_snapshot.room_id = m.room_id;
        req.live_world_snapshot.room_name = m.room_name;
    } else {
        req.is_city = (event_ship == 0u);
        req.name = "Crew";
        req.role = "Crew";
        req.live_world_snapshot.is_ship = (event_ship != 0u);
    }

    if (req.live_world_snapshot.is_ship) {
        const OsmShip sh = event_ship ? event_ship : g_mod.last_ship;
        OsmShipState st = {};
        if (sh && readShipState(sh, &st)) {
            req.live_world_snapshot.has_ship_state = true;
            req.live_world_snapshot.ship_state = st;
            req.live_world_snapshot.is_cloaked = npc::ShipNav::isCloaked(st);
            if (st.has & OSM_HAS_ALERT) req.live_world_snapshot.active_alert = st.alert;
            if (st.has & OSM_HAS_PLACE) {
                req.live_world_snapshot.place_name = fixedText(st.place, sizeof(st.place));
            }
            const uint64_t did = shipEntityKey(sh, st);
            if (const npc::ShipNavData* nav = g_mod.ship_nav.getOrBuild(sh, did, false, nullptr)) {
                if (req.live_world_snapshot.room_id != 0u) {
                    req.live_world_snapshot.nearest_dir_hint = findRoomHint(*nav, req.live_world_snapshot.room_id);
                }
            }
        } else if (g_mod.has_last_ship_state) {
            req.live_world_snapshot.has_ship_state = true;
            req.live_world_snapshot.ship_state = g_mod.last_ship_state;
            req.live_world_snapshot.is_cloaked = npc::ShipNav::isCloaked(g_mod.last_ship_state);
        }
    } else if (g_mod.has_last_city_info) {
        req.live_world_snapshot.has_city_info = true;
        req.live_world_snapshot.city_info = g_mod.last_city_info;
        req.live_world_snapshot.place_name = fixedText(g_mod.last_city_info.name, sizeof(g_mod.last_city_info.name));
        req.live_world_snapshot.is_night = g_mod.has_last_city_clock
                                               ? g_mod.last_city_clock.is_night
                                               : npc::CityNav::isNight(g_mod.last_city_info);
    }

    npc::ActorRoutineSnapshot snap;
    bool has_snap = false;
    if (req.live_world_snapshot.is_ship) {
        const OsmShip sh = event_ship ? event_ship : g_mod.last_ship;
        if (sh != 0u) has_snap = g_mod.crowd.getShipActorRoutine(sh, actor_id, snap);
    } else {
        has_snap = g_mod.crowd.getWorldActorRoutine(actor_id, snap);
    }
    if (has_snap) {
        req.routine.valid = true;
        req.routine.active_package = snap.active_package;
        req.routine.watch_idx = snap.watch_idx;
        req.routine.local_hour_24 = snap.local_hour_24;
        req.routine.activity_label = snap.activity_label;
        req.routine.home_label = snap.home_label;
        req.routine.work_label = snap.work_label;
        req.routine.recent_event_note = snap.recent_event_note;
        if (!snap.companion_name.empty()) {
            req.routine.companion_name = snap.companion_name;
        } else if (snap.companion_slot != UINT32_MAX) {
            for (const auto& kv : g_mod.registry) {
                if (kv.second.entity_id == req.entity_id &&
                    kv.second.slot_idx == snap.companion_slot &&
                    !kv.second.name.empty()) {
                    req.routine.companion_name = kv.second.name;
                    break;
                }
            }
            if (req.routine.companion_name.empty() && req.entity_id != 0ull) {
                std::string sp_buf;
                uint32_t emp_id = 0u;
                if (req.live_world_snapshot.is_ship && req.live_world_snapshot.has_ship_state) {
                    sp_buf = fixedText(req.live_world_snapshot.ship_state.dominant_species,
                                       sizeof(req.live_world_snapshot.ship_state.dominant_species));
                    emp_id = req.live_world_snapshot.ship_state.empire_id;
                } else if (g_mod.has_last_city_info) {
                    sp_buf = fixedText(g_mod.last_city_info.resident_species,
                                       sizeof(g_mod.last_city_info.resident_species));
                    emp_id = g_mod.last_city_info.empire_id;
                }
                const npc::NpcIdentity cid = g_mod.ids.generate(
                    req.entity_id, snap.companion_slot, nullptr,
                    sp_buf.empty() ? nullptr : sp_buf.c_str(),
                    UINT32_MAX, &g_mod.packs.namePool(), &g_mod.packs.species(), emp_id);
                req.routine.companion_name = cid.name;
            }
        }
    }
    return req;
}

void buildTakeoverInstances(std::vector<OsmActorInstance>& world_out, uint64_t world_gen) {
    if (g_mod.walker_mode != OSM_WALKERS_TAKEOVER) return;
    std::vector<OsmServerActor> server_list(kMaxServerActors);
    const uint32_t total = osm_server_actors(server_list.data(),
                                             static_cast<uint32_t>(sizeof(OsmServerActor)),
                                             kMaxServerActors);
    const uint32_t n = std::min<uint32_t>(total, kMaxServerActors);
    if (n == 0u) return;

    std::unordered_set<uint32_t> existing_ids;
    existing_ids.reserve(world_out.size() + n);
    for (const auto& inst : world_out) existing_ids.insert(inst.actor_id);

    std::unordered_map<uint64_t, std::vector<OsmActorInstance>> non_world_batches;
    const uint64_t city_eid = g_mod.has_last_city_info ? cityEntityKey(g_mod.last_city_info) : 0xC1710000ull;

    for (uint32_t i = 0; i < n; ++i) {
        const OsmServerActor& sa = server_list[i];
        if ((sa.flags & OSM_SA_AMBIENT_WALKER) == 0u) continue;
        if ((sa.flags & OSM_SA_IS_ALIVE) == 0u) continue;
        if ((sa.flags & OSM_SA_IS_PLAYER) != 0u) continue;
        if (sa.atom_id == 0u || !existing_ids.insert(sa.atom_id).second) continue;

        const std::string species = fixedText(sa.species_key, sizeof(sa.species_key));
        const float fwd[3] = { std::sin(sa.yaw), std::cos(sa.yaw), 0.0f };
        const float up[3] = { 0.0f, 0.0f, 1.0f };

        const npc::NpcIdentity id = g_mod.ids.generate(
            city_eid, sa.atom_id, nullptr, species.empty() ? nullptr : species.c_str(),
            OSM_OUTFIT_CIVILIAN, &g_mod.packs.namePool(), &g_mod.packs.species());

        OsmActorInstance inst = {};
        inst.actor_id = sa.atom_id;
        inst.archetype = getOrCreateArchetype(species, OSM_OUTFIT_CIVILIAN);
        npc::composeActorXform(sa.pos, fwd, up, 1.0f, inst.xform);
        uint32_t canonical_clip = OSM_CLIP_IDLE;
        if (sa.speed > 7.5f) canonical_clip = OSM_CLIP_RUN;
        else if (sa.speed > 0.35f) canonical_clip = OSM_CLIP_WALK;
        else if (sa.posture == 1u) canonical_clip = OSM_CLIP_SIT;
        inst.clip_a = mapClipHandle(canonical_clip);
        inst.clip_b = inst.clip_a;
        inst.tint_rgba = id.accent_primary_rgba;
        inst.light[0] = 1.0f; inst.light[1] = 1.0f; inst.light[2] = 1.0f; inst.light[3] = -1.0f;
        inst.flags = static_cast<uint32_t>(OSM_ACTOR_INTERACTABLE | OSM_ACTOR_LOD_NEAR) |
                     (g_mod.shadows ? static_cast<uint32_t>(OSM_ACTOR_CAST_SHADOW) : 0u);

        ActorMeta meta;
        meta.actor_id = sa.atom_id;
        meta.npc_id = id.npc_id;
        meta.slot_idx = sa.atom_id;
        meta.entity_id = city_eid;
        meta.seen_gen = world_gen;
        meta.frame_kind = (sa.parent_kind == OSM_FRAME_WORLD || sa.parent_kind == 0u)
                              ? static_cast<uint32_t>(OSM_FRAME_WORLD)
                              : sa.parent_kind;
        meta.frame_handle = (meta.frame_kind == OSM_FRAME_WORLD) ? 0u : sa.parent_handle;
        meta.is_city = true;
        meta.is_server_walker = true;
        meta.name = id.name;
        meta.role = "Citizen";
        meta.trait = id.trait;
        meta.pos[0] = sa.pos[0]; meta.pos[1] = sa.pos[1]; meta.pos[2] = sa.pos[2];
        g_mod.registry[sa.atom_id] = std::move(meta);

        if (sa.parent_kind == OSM_FRAME_WORLD || sa.parent_kind == 0u) {
            world_out.push_back(inst);
        } else {
            const uint64_t bkey = (static_cast<uint64_t>(sa.parent_kind) << 32) | sa.parent_handle;
            non_world_batches[bkey].push_back(inst);
        }
    }

    for (const auto& kv : non_world_batches) {
        const uint32_t fk = static_cast<uint32_t>(kv.first >> 32);
        const uint32_t fh = static_cast<uint32_t>(kv.first & 0xFFFFFFFFu);
        submitActorsHost(fk, fh, kv.second.data(), static_cast<uint32_t>(kv.second.size()));
    }
}

void maybeResetState() {
    g_mod.packs.loadDefaults();
    g_mod.ship_nav.clear();
    g_mod.city_nav.clear();
    g_mod.crowd = npc::CrowdSim{};
    g_mod.clock.reset();
    g_mod.prop_cache.shutdown();
    g_mod.dialogue.reset();
    g_mod.dialogue.attachPacks(&g_mod.packs);
    g_mod.soundscape = npc::Soundscape{};
    g_mod.registry.clear();
    g_mod.archetypes.clear();
    g_mod.clips.clear();
    g_mod.density = npc::Density::Medium;
    g_mod.ship_npcs = true;
    g_mod.city_npcs = true;
    g_mod.shadows = true;
    g_mod.ambient_audio = true;
    g_mod.interact_key_label = "E";
    g_mod.walker_mode = OSM_WALKERS_OFF;
    g_mod.applied_walker_mode = UINT32_MAX;
    g_mod.last_option_poll_s = -100.0;
    g_mod.last_room_cond_poll_s = -100.0;
    g_mod.last_power_bits = UINT32_MAX;
    g_mod.last_ship_time_s = 0.0;
    g_mod.last_sim_time_s = 0.0;
    g_mod.last_chatter_step_s = -100.0;
    g_mod.has_ship_time = false;
    g_mod.has_sim_time = false;
    g_mod.next_reg_gen = 1;
    g_mod.chatter_topic_cursor = 0;
    g_mod.last_ship = 0;
    g_mod.paced_ship = 0;
    g_mod.last_ship_state = OsmShipState{};
    g_mod.has_last_ship_state = false;
    g_mod.last_city_info = OsmCityInfo{};
    g_mod.has_last_city_info = false;
    g_mod.last_city_clock = npc::LocalClock{};
    g_mod.has_last_city_clock = false;
    g_mod.prompt_actor_id = 0;
}

} // namespace

int osm_mod_start(void) {
    maybeResetState();
    g_mod.running = true;
    g_mod.packs.loadAll();
    g_mod.prop_cache.init(g_mod.packs);
    g_mod.crowd.setPropCache(&g_mod.prop_cache);
    g_mod.ids.loadIndex();
    g_mod.soundscape.init(npc::PackLoader::kBuiltinPackId);
    loadBuiltinClips();
    refreshOptions(0.0, true);
    return 1;
}

void osm_mod_stop(void) {
    g_mod.running = false;
    setWalkerModeHost(OSM_WALKERS_OFF);
    g_mod.applied_walker_mode = OSM_WALKERS_OFF;
    g_mod.dialogue.closeCard();
    g_mod.dialogue.clearBubbles();
    writePrompt(0u, "", "");
    g_mod.prompt_actor_id = 0u;
    g_mod.soundscape.shutdown();
    g_mod.crowd.setPropCache(nullptr);
    g_mod.prop_cache.shutdown();
    for (const auto& kv : g_mod.archetypes) {
        freeArchetypeHost(kv.second);
    }
    g_mod.archetypes.clear();
    g_mod.clips.clear();
    g_mod.registry.clear();
    g_mod.ids.flush();
    g_mod.ship_nav.clear();
    g_mod.city_nav.clear();
    g_mod.crowd = npc::CrowdSim{};
    g_mod.paced_ship = 0;
}

void osm_event(OsmShip ship, const OsmEvent* event) {
    if (!g_mod.running || !event) return;

    if (event->kind == OSM_EVENT_INTERACT) {
        uint32_t target = event->contact ? event->contact : event->part;
        if (target == 0u) target = g_mod.prompt_actor_id;
        if (target == 0u || g_mod.registry.find(target) == g_mod.registry.end()) return;
        const npc::DialogueRequest req = buildDialogueRequestForActor(target, ship);
        g_mod.dialogue.openDialogue(ship, req, g_mod.ids);
        return;
    }

    if (event->kind == OSM_EVENT_UI_CHOICE) {
        const uint32_t choice = static_cast<uint32_t>(std::max(0, static_cast<int>(std::lround(event->value))));
        g_mod.dialogue.handleChoice(choice, g_mod.ids, g_mod.crowd);
        return;
    }

    if (ship != 0u) {
        g_mod.crowd.onShipEvent(ship, *event);
        bool is_cloaked = false;
        uint32_t room_id = 0u;
        std::string room_name;
        OsmShipState st = {};
        if (readShipState(ship, &st)) {
            is_cloaked = npc::ShipNav::isCloaked(st);
            const uint64_t did = shipEntityKey(ship, st);
            if (event->kind == OSM_EVENT_AIR_LOST && (event->flags & OSM_HIT_HAS_AT)) {
                if (const npc::ShipNavData* nav = g_mod.ship_nav.getOrBuild(ship, did, false, nullptr)) {
                    room_id = npc::ShipNav::findContainingRoom(*nav, event->at, 4.0f);
                    if (room_id != 0u) {
                        g_mod.ship_nav.updateRoomAir(did, room_id, 0.0f);
                    }
                }
            }
            if (const npc::ShipNavData* nav = g_mod.ship_nav.getOrBuild(ship, did, false, nullptr)) {
                if (room_id == 0u && !nav->rooms.empty()) room_id = nav->rooms[0].room_id;
                const auto rit = nav->room_index_by_id.find(room_id);
                if (rit != nav->room_index_by_id.end() && rit->second < nav->rooms.size()) {
                    room_name = nav->rooms[rit->second].name;
                }
            }
        }
        npc::ActorDebugState dbg;
        if (g_mod.crowd.debugGetShipActor(ship, 0u, dbg)) {
            g_mod.dialogue.tryEmitEventCallout(dbg.actor_id,
                                               room_id ? room_id : dbg.room_id,
                                               room_name.c_str(),
                                               *event,
                                               is_cloaked,
                                               g_mod.last_ship_time_s);
        }
    }
}

void osm_ship_draw(OsmShip ship, double seconds) {
    if (!g_mod.running || ship == 0u) return;
    if (g_mod.paced_ship != ship) {
        setShipPaceHost(ship, 60u);
        g_mod.paced_ship = ship;
    }
    refreshOptions(seconds, false);
    g_mod.dialogue.tick(seconds);

    if (!g_mod.ship_npcs) {
        const uint64_t empty_gen = g_mod.next_reg_gen++;
        pruneShipRegistry(ship, empty_gen);
        g_mod.soundscape.stopAmbientBedForFrame(OSM_FRAME_SHIP);
        return;
    }

    OsmShipState st = {};
    if (!readShipState(ship, &st)) return;

    const uint64_t design_id = shipEntityKey(ship, st);
    const npc::ShipNavData* nav = g_mod.ship_nav.getOrBuild(ship, design_id, false, nullptr);
    if (!nav) return;

    const uint32_t cur_power_bits = (st.on & (OSM_POWER_PLANT | OSM_LIFE_SUPPORT));
    if (g_mod.last_ship != ship || cur_power_bits != g_mod.last_power_bits ||
        (seconds - g_mod.last_room_cond_poll_s) >= 1.0) {
        g_mod.ship_nav.refreshLiveRoomConditions(ship, design_id);
        g_mod.last_power_bits = cur_power_bits;
        g_mod.last_room_cond_poll_s = seconds;
    }

    g_mod.last_ship = ship;
    g_mod.last_ship_state = st;
    g_mod.has_last_ship_state = true;
    g_mod.last_ship_time_s = seconds;
    g_mod.has_ship_time = true;

    OsmPlayerView pv = {};
    const bool has_pv = (osm_player_view(&pv) != 0u);
    if (has_pv) g_mod.crowd.setPlayerView(pv);

    OsmWhere where = {};
    const bool is_night = readWhere(&where) && (where.night != 0u);
    g_mod.crowd.setNightMode(is_night);

    OsmWorldFrame wf = {};
    const bool has_wf = readWorldFrame(&wf);
    const npc::LocalClock ship_clk = g_mod.clock.updateShipClock(design_id, seconds, has_wf ? &wf : nullptr);
    g_mod.crowd.setShipClock(ship, ship_clk);
    g_mod.crowd.setDialogueActiveActor(g_mod.dialogue.isCardOpen() ? g_mod.dialogue.activeActorId() : 0u);

    std::vector<OsmRosterEntry> roster(kMaxRoster);
    const uint32_t rcount = osm_ship_roster(ship, roster.data(), static_cast<uint32_t>(sizeof(OsmRosterEntry)), kMaxRoster);
    roster.resize(std::min<uint32_t>(rcount, kMaxRoster));

    g_mod.crowd.syncShip(ship, *nav, st, roster, g_mod.ids, g_mod.density, 0u);
    advanceCrowdSim(seconds);

    std::vector<OsmActorInstance> instances;
    g_mod.crowd.buildShipInstances(ship, instances);
    const std::string species_hint = fixedText(st.dominant_species, sizeof(st.dominant_species));
    const uint64_t ship_gen = g_mod.next_reg_gen++;

    for (uint32_t i = 0; i < instances.size(); ++i) {
        npc::ActorDebugState dbg;
        if (!g_mod.crowd.debugGetShipActorById(ship, instances[i].actor_id, dbg)) continue;
        const char* rname = (dbg.slot_idx < roster.size() && roster[dbg.slot_idx].occ_name[0] != '\0')
                                ? roster[dbg.slot_idx].occ_name
                                : nullptr;
        const npc::NpcIdentity id = g_mod.ids.generate(
            design_id, dbg.slot_idx, rname,
            species_hint.empty() ? nullptr : species_hint.c_str(),
            dbg.outfit, &g_mod.packs.namePool(), &g_mod.packs.species(), st.empire_id);
        OsmArchetype arch = dbg.is_droid ? getOrCreateDroidArchetype() : 0u;
        if (arch == 0u) arch = getOrCreateArchetype(id.species, dbg.outfit);
        instances[i].archetype = arch;
        instances[i].clip_a = mapClipHandle(instances[i].clip_a);
        instances[i].clip_b = mapClipHandle(instances[i].clip_b);

        ActorMeta meta;
        meta.actor_id = dbg.actor_id;
        meta.npc_id = id.npc_id;
        meta.slot_idx = dbg.slot_idx;
        meta.entity_id = design_id;
        meta.seen_gen = ship_gen;
        meta.frame_kind = OSM_FRAME_SHIP;
        meta.frame_handle = ship;
        meta.ship = ship;
        meta.is_city = false;
        meta.is_droid = dbg.is_droid;
        meta.name = id.name;
        meta.role = roleLabel(dbg.role);
        meta.trait = id.trait;
        meta.room_id = dbg.room_id;
        const auto rit = nav->room_index_by_id.find(dbg.room_id);
        if (rit != nav->room_index_by_id.end() && rit->second < nav->rooms.size()) {
            meta.room_name = nav->rooms[rit->second].name;
        }
        meta.pos[0] = dbg.px; meta.pos[1] = dbg.py; meta.pos[2] = dbg.pz;
        const float ux = instances[i].xform[2];
        const float uy = instances[i].xform[6];
        const float uz = instances[i].xform[10];
        const float ul = std::sqrt(ux * ux + uy * uy + uz * uz);
        if (ul > 1e-4f) {
            meta.up[0] = ux / ul; meta.up[1] = uy / ul; meta.up[2] = uz / ul;
        }
        g_mod.registry[dbg.actor_id] = std::move(meta);
    }
    pruneShipRegistry(ship, ship_gen);

    if (!instances.empty()) {
        submitActorsHost(OSM_FRAME_SHIP, ship, instances.data(), static_cast<uint32_t>(instances.size()));
    }

    // Room soundscape & ambient chatter
    const bool cloaked = npc::ShipNav::isCloaked(st);
    npc::RoomClass rclass = npc::RoomClass::Unknown;
    bool is_quiet_room = false;
    uint32_t cur_room_id = 0u;
    std::string cur_room_name;
    if (has_pv && pv.parent_kind == OSM_FRAME_SHIP && pv.parent_handle == ship) {
        cur_room_id = npc::ShipNav::findContainingRoom(*nav, pv.pos, 2.0f);
        const auto rit = nav->room_index_by_id.find(cur_room_id);
        if (rit != nav->room_index_by_id.end() && rit->second < nav->rooms.size()) {
            rclass = nav->rooms[rit->second].room_class;
            is_quiet_room = nav->rooms[rit->second].is_quiet;
            cur_room_name = nav->rooms[rit->second].name;
        }
        g_mod.soundscape.updateAmbientBed(OSM_FRAME_SHIP, ship, rclass, pv.pos, cloaked, is_quiet_room, false);
    }

    drainPendingBanter(OSM_FRAME_SHIP, ship, seconds, design_id, species_hint, st.empire_id,
                       cloaked, is_night, is_quiet_room, nav, cur_room_name);

    if ((seconds - g_mod.last_chatter_step_s) >= 2.0 && !instances.empty()) {
        g_mod.last_chatter_step_s = seconds;
        const std::string line = pickAmbientChatterLine(seconds);
        if (!line.empty()) {
            const uint32_t idx = static_cast<uint32_t>(std::lround(seconds)) % static_cast<uint32_t>(instances.size());
            if (g_mod.dialogue.tryEmitFillerChatter(instances[idx].actor_id, cur_room_id, cur_room_name.c_str(),
                                                    line.c_str(), cloaked, is_night, is_quiet_room, seconds)) {
                const float at[3] = { instances[idx].xform[3], instances[idx].xform[7], instances[idx].xform[11] };
                g_mod.soundscape.playChatter(OSM_FRAME_SHIP, ship, at, cloaked, is_quiet_room);
            }
        }
    }

    updateNearestPrompt(OSM_FRAME_SHIP, ship, pv, has_pv);
}

void osm_world_tick(double seconds) {
    if (!g_mod.running) return;
    refreshOptions(seconds, false);
    g_mod.dialogue.tick(seconds);

    OsmPlayerView pv = {};
    const bool has_pv = (osm_player_view(&pv) != 0u);
    if (has_pv) g_mod.crowd.setPlayerView(pv);

    OsmCityInfo city = {};
    const bool has_city = (osm_city_info(&city) != 0u);
    if (has_city) {
        g_mod.last_city_info = city;
        g_mod.has_last_city_info = true;
    }

    const uint64_t world_gen = g_mod.next_reg_gen++;
    std::vector<OsmActorInstance> world_instances;
    g_mod.crowd.setDialogueActiveActor(g_mod.dialogue.isCardOpen() ? g_mod.dialogue.activeActorId() : 0u);

    if (!has_pv || pv.parent_kind != OSM_FRAME_BUILDING) {
        g_mod.crowd.setActiveBuildingInterior(0u, nullptr, seconds);
        pruneInactiveBuildingRegistries(0u);
    }

    npc::LocalClock city_clk;
    uint64_t city_eid = 0xC1710000ull;
    std::string city_sp;
    uint32_t city_empire_id = 0u;
    std::string city_name;
    if (g_mod.city_npcs && has_city) {
        city_eid = cityEntityKey(city);
        city_sp = fixedText(city.resident_species, sizeof(city.resident_species));
        city_empire_id = city.empire_id;
        city_name = fixedText(city.name, sizeof(city.name));

        OsmWorldFrame wf = {};
        const bool has_wf = readWorldFrame(&wf);
        city_clk = g_mod.clock.updateCityClock(city_eid, seconds, city, has_wf ? &wf : nullptr);
        g_mod.last_city_clock = city_clk;
        g_mod.has_last_city_clock = true;
        g_mod.crowd.setCityClock(city_clk);

        const float fx = has_pv ? pv.pos[0] : 0.0f;
        const float fy = has_pv ? pv.pos[1] : 0.0f;
        const float fz = has_pv ? pv.pos[2] : 0.0f;
        g_mod.city_nav.refreshWorld(fx, fy, fz, false);
        g_mod.crowd.syncWorld(g_mod.city_nav, city, g_mod.ids, g_mod.density);
        advanceCrowdSim(seconds);
        g_mod.crowd.buildWorldInstances(world_instances);

        for (uint32_t i = 0; i < world_instances.size(); ++i) {
            npc::ActorDebugState dbg;
            if (!g_mod.crowd.debugGetWorldActorById(world_instances[i].actor_id, dbg)) continue;
            const npc::NpcIdentity id = g_mod.ids.generate(
                city_eid, dbg.slot_idx, nullptr, city_sp.empty() ? nullptr : city_sp.c_str(),
                dbg.outfit, &g_mod.packs.namePool(), &g_mod.packs.species(), city.empire_id);
            OsmArchetype arch = dbg.is_droid ? getOrCreateDroidArchetype() : 0u;
            if (arch == 0u) arch = getOrCreateArchetype(id.species, dbg.outfit);
            world_instances[i].archetype = arch;
            world_instances[i].clip_a = mapClipHandle(world_instances[i].clip_a);
            world_instances[i].clip_b = mapClipHandle(world_instances[i].clip_b);

            ActorMeta meta;
            meta.actor_id = dbg.actor_id;
            meta.npc_id = id.npc_id;
            meta.slot_idx = dbg.slot_idx;
            meta.entity_id = city_eid;
            meta.seen_gen = world_gen;
            meta.frame_kind = OSM_FRAME_WORLD;
            meta.frame_handle = 0u;
            meta.is_city = true;
            meta.is_droid = dbg.is_droid;
            meta.name = id.name;
            meta.role = roleLabel(dbg.role);
            meta.trait = id.trait;
            meta.room_name = city_name;
            meta.pos[0] = dbg.px; meta.pos[1] = dbg.py; meta.pos[2] = dbg.pz;
            g_mod.registry[dbg.actor_id] = std::move(meta);
        }
    }

    // Option 3: experimental takeover submits instanced draws matching each server walker's atom_id and pose.
    if (g_mod.walker_mode == OSM_WALKERS_OFF) {
        pruneServerWalkerRegistry();
    } else {
        buildTakeoverInstances(world_instances, world_gen);
    }
    pruneWorldRegistry(world_gen);

    if (!world_instances.empty()) {
        submitActorsHost(OSM_FRAME_WORLD, 0u, world_instances.data(), static_cast<uint32_t>(world_instances.size()));
    }

    if (g_mod.city_npcs && has_city) {
        drainPendingBanter(OSM_FRAME_WORLD, 0u, seconds, city_eid, city_sp, city_empire_id,
                           false, city_clk.is_night, false, nullptr, city_name);
    }

    if (!g_mod.city_npcs) {
        g_mod.soundscape.stopAmbientBedForFrame(OSM_FRAME_WORLD);
        if (has_pv && pv.parent_kind == OSM_FRAME_WORLD) {
            updateNearestPrompt(OSM_FRAME_WORLD, 0u, pv, has_pv);
        }
    } else if (has_pv && pv.parent_kind == OSM_FRAME_WORLD && has_city) {
        g_mod.soundscape.updateAmbientBed(OSM_FRAME_WORLD, 0u, npc::RoomClass::Unknown, pv.pos, false, false, true);
        updateNearestPrompt(OSM_FRAME_WORLD, 0u, pv, has_pv);
    }
}

void osm_building_draw(OsmBuilding building, double seconds) {
    if (!g_mod.running || !g_mod.city_npcs || building == 0u) return;
    refreshOptions(seconds, false);

    OsmPlayerView pv = {};
    const bool has_pv = (osm_player_view(&pv) != 0u);
    if (!has_pv || pv.parent_kind != OSM_FRAME_BUILDING || pv.parent_handle != building) {
        return;
    }

    g_mod.crowd.setPlayerView(pv);
    g_mod.crowd.setDialogueActiveActor(g_mod.dialogue.isCardOpen() ? g_mod.dialogue.activeActorId() : 0u);

    const npc::ShipNavData* interior_nav = g_mod.city_nav.getOrBuildInteriorNav(building);
    if (!interior_nav) {
        g_mod.crowd.setActiveBuildingInterior(0u, nullptr, seconds);
        pruneInactiveBuildingRegistries(0u);
        return;
    }

    g_mod.crowd.setActiveBuildingInterior(building, interior_nav, seconds);
    pruneInactiveBuildingRegistries(building);

    std::vector<OsmActorInstance> bld_instances;
    g_mod.crowd.buildBuildingInstances(building, bld_instances);

    const uint64_t bld_gen = g_mod.next_reg_gen++;
    const uint64_t city_eid = g_mod.has_last_city_info ? cityEntityKey(g_mod.last_city_info) : 0xC1710000ull;
    const std::string sp = g_mod.has_last_city_info
                               ? fixedText(g_mod.last_city_info.resident_species,
                                           sizeof(g_mod.last_city_info.resident_species))
                               : std::string();
    const uint32_t empire_id = g_mod.has_last_city_info ? g_mod.last_city_info.empire_id : 0u;
    const std::string city_name = g_mod.has_last_city_info
                                      ? fixedText(g_mod.last_city_info.name, sizeof(g_mod.last_city_info.name))
                                      : std::string();

    for (uint32_t i = 0; i < bld_instances.size(); ++i) {
        npc::ActorDebugState dbg;
        if (!g_mod.crowd.debugGetBuildingActorById(building, bld_instances[i].actor_id, dbg)) continue;
        const npc::NpcIdentity id = g_mod.ids.generate(
            city_eid, dbg.slot_idx, nullptr, sp.empty() ? nullptr : sp.c_str(),
            dbg.outfit, &g_mod.packs.namePool(), &g_mod.packs.species(), empire_id);
        OsmArchetype arch = dbg.is_droid ? getOrCreateDroidArchetype() : 0u;
        if (arch == 0u) arch = getOrCreateArchetype(id.species, dbg.outfit);
        bld_instances[i].archetype = arch;
        bld_instances[i].clip_a = mapClipHandle(bld_instances[i].clip_a);
        bld_instances[i].clip_b = mapClipHandle(bld_instances[i].clip_b);

        ActorMeta meta;
        meta.actor_id = dbg.actor_id;
        meta.npc_id = id.npc_id;
        meta.slot_idx = dbg.slot_idx;
        meta.entity_id = city_eid;
        meta.seen_gen = bld_gen;
        meta.frame_kind = OSM_FRAME_BUILDING;
        meta.frame_handle = building;
        meta.ship = 0u;
        meta.is_city = true;
        meta.is_droid = dbg.is_droid;
        meta.name = id.name;
        meta.role = roleLabel(dbg.role);
        meta.trait = id.trait;
        meta.room_id = dbg.room_id;
        const auto rit = interior_nav->room_index_by_id.find(dbg.room_id);
        if (rit != interior_nav->room_index_by_id.end() && rit->second < interior_nav->rooms.size()) {
            meta.room_name = interior_nav->rooms[rit->second].name;
        } else {
            meta.room_name = city_name;
        }
        meta.pos[0] = dbg.px; meta.pos[1] = dbg.py; meta.pos[2] = dbg.pz;
        const float ux = bld_instances[i].xform[2];
        const float uy = bld_instances[i].xform[6];
        const float uz = bld_instances[i].xform[10];
        const float ul = std::sqrt(ux * ux + uy * uy + uz * uz);
        if (ul > 1e-4f) {
            meta.up[0] = ux / ul; meta.up[1] = uy / ul; meta.up[2] = uz / ul;
        }
        g_mod.registry[dbg.actor_id] = std::move(meta);
    }

    pruneBuildingRegistry(building, bld_gen);
    if (!bld_instances.empty()) {
        submitActorsHost(OSM_FRAME_BUILDING, building, bld_instances.data(),
                         static_cast<uint32_t>(bld_instances.size()));
    }
    updateNearestPrompt(OSM_FRAME_BUILDING, building, pv, has_pv);
}

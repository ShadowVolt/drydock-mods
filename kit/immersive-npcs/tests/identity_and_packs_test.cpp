// SPDX-License-Identifier: MIT
// Unit tests for npc::IdentityStore and npc::PackLoader (pure portable API 1.3).

#include "identity.h"
#include "osm.h"
#include "pack_loader.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                              \
    do {                                                                                         \
        if (!(cond)) {                                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (0)

#define CHECK_EQ_STR(a, b)                                                                       \
    do {                                                                                         \
        const std::string _sa = (a);                                                             \
        const std::string _sb = (b);                                                             \
        if (_sa != _sb) {                                                                        \
            std::fprintf(stderr, "FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__,           \
                         _sa.c_str(), _sb.c_str());                                              \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (0)

// ---------------------------------------------------------------- Mock OsmHost

struct MockStoreState {
    static constexpr uint32_t kMaxKeyLen = 96u;
    static constexpr uint32_t kMaxKeyBytes = 524288u;
    static constexpr uint64_t kMaxTotalBytes = 8388608ull;
    static constexpr uint32_t kMaxKeys = 1024u;

    std::map<std::string, std::vector<uint8_t>> kv;
    uint64_t total_bytes = 0;
    uint32_t set_calls = 0;
    uint32_t del_calls = 0;

    static bool isValidKey(const char* key) {
        if (!key) return false;
        size_t len = std::strlen(key);
        if (len == 0 || len > kMaxKeyLen) return false;
        for (size_t i = 0; i < len; ++i) {
            const char c = key[i];
            const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                            (c >= '0' && c <= '9') || c == '_' || c == '.' ||
                            c == ':' || c == '-';
            if (!ok) return false;
        }
        return true;
    }

    void reset() {
        kv.clear();
        total_bytes = 0;
        set_calls = 0;
        del_calls = 0;
    }
};

struct MockPacksState {
    struct Pack {
        std::string id;
        std::map<std::string, std::string> files;
    };
    std::vector<Pack> packs; // intentionally unsorted order allowed

    void reset() { packs.clear(); }
    void addFile(const std::string& pack_id, const std::string& file, const std::string& data) {
        for (auto& p : packs) {
            if (p.id == pack_id) {
                p.files[file] = data;
                return;
            }
        }
        Pack p;
        p.id = pack_id;
        p.files[file] = data;
        packs.push_back(std::move(p));
    }
};

struct MockEnv {
    MockStoreState store;
    MockPacksState packs;
    std::vector<std::string> logs;
    std::string empire_name;
};

MockEnv g_env;

void mockLog(void*, const char* text) {
    if (text) g_env.logs.emplace_back(text);
}

uint32_t mockStoreGet(void*, const char* key, uint8_t* out, uint32_t most) {
    if (!MockStoreState::isValidKey(key)) return 0;
    auto it = g_env.store.kv.find(key);
    if (it == g_env.store.kv.end()) return 0;
    const auto& bytes = it->second;
    if (!out) return static_cast<uint32_t>(bytes.size());
    const uint32_t n = std::min<uint32_t>(most, static_cast<uint32_t>(bytes.size()));
    if (n > 0) std::memcpy(out, bytes.data(), n);
    return n;
}

uint32_t mockStoreSet(void*, const char* key, const uint8_t* data, uint32_t len) {
    ++g_env.store.set_calls;
    if (!MockStoreState::isValidKey(key)) return 0;
    if (len > MockStoreState::kMaxKeyBytes) return 0;
    if (len > 0 && !data) return 0;

    auto it = g_env.store.kv.find(key);
    const uint64_t old_bytes = (it != g_env.store.kv.end()) ? it->second.size() : 0ull;
    const bool is_new = (it == g_env.store.kv.end());
    if (is_new && g_env.store.kv.size() >= MockStoreState::kMaxKeys) return 0;
    if (g_env.store.total_bytes - old_bytes + len > MockStoreState::kMaxTotalBytes) return 0;

    std::vector<uint8_t> val;
    if (len > 0) val.assign(data, data + len);
    g_env.store.total_bytes = g_env.store.total_bytes - old_bytes + len;
    g_env.store.kv[key] = std::move(val);
    return 1;
}

uint32_t mockStoreDel(void*, const char* key) {
    ++g_env.store.del_calls;
    if (!MockStoreState::isValidKey(key)) return 0;
    auto it = g_env.store.kv.find(key);
    if (it == g_env.store.kv.end()) return 0;
    g_env.store.total_bytes -= it->second.size();
    g_env.store.kv.erase(it);
    return 1;
}

uint32_t mockStoreList(void*, const char* prefix, char* out, uint32_t stride, uint32_t most) {
    const std::string pfx = prefix ? prefix : "";
    uint32_t total = 0;
    for (const auto& entry : g_env.store.kv) {
        if (!pfx.empty() && entry.first.compare(0, pfx.size(), pfx) != 0) continue;
        if (out && stride > 0 && total < most) {
            char* dst = out + static_cast<size_t>(total) * stride;
            std::memset(dst, 0, stride);
            const size_t n = std::min<size_t>(stride - 1, entry.first.size());
            std::memcpy(dst, entry.first.data(), n);
        }
        ++total;
    }
    return total;
}

uint32_t mockPackList(void*, const char* pack_type, char* out, uint32_t stride, uint32_t most) {
    if (!pack_type || std::strcmp(pack_type, "npc") != 0) return 0;
    uint32_t count = 0;
    for (const auto& p : g_env.packs.packs) {
        if (out && stride > 0 && count < most) {
            char* dst = out + static_cast<size_t>(count) * stride;
            std::memset(dst, 0, stride);
            const size_t n = std::min<size_t>(stride - 1, p.id.size());
            std::memcpy(dst, p.id.data(), n);
        }
        ++count;
    }
    return count;
}

uint32_t mockPackFile(void*, const char* pack_id, const char* file, uint8_t* out, uint32_t most) {
    if (!pack_id || !file) return 0;
    for (const auto& p : g_env.packs.packs) {
        if (p.id != pack_id) continue;
        auto it = p.files.find(file);
        if (it == p.files.end()) return 0;
        if (it->second.size() > most) return 0; // matches hook Packs::readFromEntry
        if (out && !it->second.empty()) {
            std::memcpy(out, it->second.data(), it->second.size());
        }
        return static_cast<uint32_t>(it->second.size());
    }
    return 0;
}

uint32_t mockEmpirePersonName(void*, uint32_t empire_id, uint32_t, uint32_t, char* out, uint32_t most) {
    if (!out || most == 0 || empire_id == 0 || g_env.empire_name.empty()) return 0;
    const uint32_t n = std::min<uint32_t>(most - 1u, static_cast<uint32_t>(g_env.empire_name.size()));
    std::memcpy(out, g_env.empire_name.data(), n);
    out[n] = '\0';
    return n;
}

OsmHost makeMockHost() {
    OsmHost h{};
    h.size = static_cast<uint32_t>(sizeof(OsmHost));
    h.version = OSM_API_VERSION;
    h.self = &g_env;
    h.log = mockLog;
    h.pack_list = mockPackList;
    h.pack_file = mockPackFile;
    h.store_get = mockStoreGet;
    h.store_set = mockStoreSet;
    h.store_del = mockStoreDel;
    h.store_list = mockStoreList;
    h.empire_person_name = mockEmpirePersonName;
    return h;
}

const OsmHost g_host = makeMockHost();

bool sameIdentity(const npc::NpcIdentity& a, const npc::NpcIdentity& b) {
    return a.entity_id == b.entity_id &&
           a.slot_idx == b.slot_idx &&
           a.npc_id == b.npc_id &&
           a.dna_hash == b.dna_hash &&
           a.name == b.name &&
           a.species == b.species &&
           a.chroma == b.chroma &&
           a.scale == b.scale &&
           a.outfit == b.outfit &&
           a.accent_primary_rgba == b.accent_primary_rgba &&
           a.accent_secondary_rgba == b.accent_secondary_rgba &&
           a.trait == b.trait &&
           a.walk_speed == b.walk_speed &&
           a.stride_phase == b.stride_phase &&
           a.has_roster_name == b.has_roster_name;
}

// ---------------------------------------------------------------- Tests

void testDeterministicIdentity() {
    g_env.store.reset();
    npc::IdentityStore store;

    std::set<std::string> names;
    std::set<uint32_t> outfits;
    std::set<uint8_t> traits;
    std::set<uint32_t> npc_ids;

    for (uint32_t slot = 0; slot < 16; ++slot) {
        const npc::NpcIdentity a = store.generate(0x1234ull, slot);
        const npc::NpcIdentity b = store.generate(0x1234ull, slot);
        CHECK(sameIdentity(a, b));
        CHECK(!a.name.empty());
        CHECK(!a.species.empty());
        CHECK(a.outfit <= OSM_OUTFIT_WORKWEAR);
        CHECK(static_cast<uint8_t>(a.trait) <= 4);
        CHECK(a.scale >= 0.85f && a.scale <= 1.15f);
        CHECK(a.walk_speed >= 3.5f && a.walk_speed <= 6.5f);
        CHECK(a.stride_phase >= 0.0f && a.stride_phase < 1.0f);
        CHECK(a.npc_id != 0);
        CHECK(!a.has_roster_name);

        names.insert(a.name);
        outfits.insert(a.outfit);
        traits.insert(static_cast<uint8_t>(a.trait));
        npc_ids.insert(a.npc_id);
    }

    // Variety check: no clone army across 16 slots.
    CHECK(npc_ids.size() == 16);
    CHECK(names.size() >= 10);
    CHECK(outfits.size() >= 3);
    CHECK(traits.size() >= 3);

    // Different ship ID produces distinct identity.
    const npc::NpcIdentity s1 = store.generate(0x1234ull, 0);
    const npc::NpcIdentity s2 = store.generate(0x5678ull, 0);
    CHECK(s1.npc_id != s2.npc_id);
    CHECK(s1.dna_hash != s2.dna_hash);

    // AuRoster override wins over generated name, keeping rest deterministic.
    const npc::NpcIdentity overridden = store.generate(0x1234ull, 0, "Capt. Elena Vance");
    CHECK_EQ_STR(overridden.name, "Capt. Elena Vance");
    CHECK(overridden.has_roster_name);
    CHECK(overridden.dna_hash == s1.dna_hash);
    CHECK(overridden.outfit == s1.outfit);
    CHECK(overridden.trait == s1.trait);
    CHECK(overridden.walk_speed == s1.walk_speed);

    // Explicit species hint & preferred outfit respected.
    const npc::NpcIdentity spec = store.generate(0x1234ull, 3, nullptr, "seraph", OSM_OUTFIT_VACSUIT);
    CHECK_EQ_STR(spec.species, "seraph");
    CHECK(spec.outfit == OSM_OUTFIT_VACSUIT);
}

void testPersistenceAndRollingMemory() {
    g_env.store.reset();
    {
        npc::IdentityStore store;
        store.loadIndex();
        store.markMet(0x1234ull, 2);
        store.markMet(0x1234ull, 2);
        store.setShipOrder(0x1234ull, 2, "clear-room", "Engineering");
        for (int i = 0; i < 12; ++i) {
            const std::string note = "note_" + std::to_string(i);
            store.addMemoryNote(0x1234ull, 2, note.c_str());
        }
        // Also persist a city NPC separately from ship NPC with same numeric ID.
        store.markMet(0x1234ull, 0, /*is_city=*/true);
        store.addMemoryNote(0x1234ull, 0, "met_at_plaza", /*is_city=*/true);
        CHECK(store.flush());
        CHECK(g_env.store.kv.size() == 2);
    }

    // Reload into a completely fresh IdentityStore instance.
    npc::IdentityStore reloaded;
    reloaded.loadIndex();
    const npc::NpcMemory m = reloaded.getMemory(0x1234ull, 2);
    CHECK(m.met);
    CHECK(m.visit_count == 2);
    CHECK(m.ship_order == npc::ShipOrder::ClearRoom);
    CHECK_EQ_STR(npc::IdentityStore::shipOrderName(m.ship_order), "clear-room");
    CHECK_EQ_STR(m.order_room, "Engineering");
    CHECK(m.recent_memory.size() == npc::IdentityStore::kMaxRecentMemory);
    CHECK_EQ_STR(m.recent_memory.front(), "note_4");
    CHECK_EQ_STR(m.recent_memory.back(), "note_11");

    const npc::NpcMemory cm = reloaded.getMemory(0x1234ull, 0, /*is_city=*/true);
    CHECK(cm.met);
    CHECK(cm.visit_count == 1);
    CHECK(cm.recent_memory.size() == 1);
    CHECK_EQ_STR(cm.recent_memory[0], "met_at_plaza");

    // Corrupt stored record fails safely without crashing.
    const std::string bad_key = npc::IdentityStore::makeKey(0x9999ull, false);
    const uint8_t garbage[] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x01 };
    CHECK(mockStoreSet(nullptr, bad_key.c_str(), garbage, sizeof(garbage)) == 1);
    npc::IdentityStore after_corrupt;
    after_corrupt.loadIndex();
    const npc::NpcMemory clean = after_corrupt.getMemory(0x9999ull, 0);
    CHECK(!clean.met);
    CHECK(clean.visit_count == 0);
    CHECK(clean.ship_order == npc::ShipOrder::CarryOn);
}

void testLruEviction1024Keys() {
    g_env.store.reset();
    npc::IdentityStore store;
    store.loadIndex();

    for (uint64_t id = 1; id <= 1032; ++id) {
        store.markMet(id, 0);
        // Keep id=1 hot right before overflow so id=2..9 should be evicted instead of id=1.
        if (id == 1024) {
            store.markMet(1, 0);
        }
    }
    CHECK(store.flush());
    CHECK(g_env.store.kv.size() <= npc::IdentityStore::kMaxKeys);
    CHECK(g_env.store.kv.size() == npc::IdentityStore::kMaxKeys);
    CHECK(g_env.store.total_bytes <= npc::IdentityStore::kMaxTotalBytes);

    // Hot id=1 and newest id=1032 survive; oldest id=2..9 were evicted.
    CHECK(g_env.store.kv.count(npc::IdentityStore::makeKey(1, false)) == 1);
    CHECK(g_env.store.kv.count(npc::IdentityStore::makeKey(1032, false)) == 1);
    for (uint64_t evicted = 2; evicted <= 9; ++evicted) {
        CHECK(g_env.store.kv.count(npc::IdentityStore::makeKey(evicted, false)) == 0);
    }

    // Verify surviving count and LRU order survive reload.
    npc::IdentityStore fresh;
    fresh.loadIndex();
    CHECK(fresh.trackedKeyCount() == npc::IdentityStore::kMaxKeys);
    CHECK(fresh.getMemory(1, 0).met);
    CHECK(fresh.getMemory(1, 0).visit_count == 2);
    CHECK(fresh.getMemory(1032, 0).met);
}

void testLruEviction8MbBudgetAndPerKeyCap() {
    g_env.store.reset();
    npc::IdentityStore store;
    store.loadIndex();

    // Build ~470 KB per entity (within 512 KB per key), pushing 20 entities (~9.2 MB > 8 MB).
    const std::string big_note(npc::IdentityStore::kMaxMemoryNoteLen, 'A');
    for (uint64_t id = 1001; id <= 1020; ++id) {
        for (uint32_t slot = 0; slot < 600; ++slot) {
            store.markMet(id, slot);
            for (int n = 0; n < 8; ++n) {
                store.addMemoryNote(id, slot, big_note.c_str());
            }
        }
    }
    CHECK(store.flush());
    CHECK(g_env.store.total_bytes <= npc::IdentityStore::kMaxTotalBytes);
    CHECK(g_env.store.kv.size() <= npc::IdentityStore::kMaxKeys);
    CHECK(g_env.store.kv.count(npc::IdentityStore::makeKey(1001, false)) == 0);
    CHECK(g_env.store.kv.count(npc::IdentityStore::makeKey(1020, false)) == 1);
    for (const auto& entry : g_env.store.kv) {
        CHECK(entry.second.size() <= npc::IdentityStore::kMaxValueBytes);
    }

    // Single entity over 512 KB is compacted cleanly to fit <= 512 KB.
    g_env.store.reset();
    npc::IdentityStore single;
    single.loadIndex();
    for (uint32_t slot = 0; slot < 700; ++slot) {
        single.markMet(0xBEEFull, slot);
        for (int n = 0; n < 8; ++n) {
            single.addMemoryNote(0xBEEFull, slot, big_note.c_str());
        }
    }
    CHECK(single.flush());
    CHECK(g_env.store.kv.size() == 1);
    CHECK(g_env.store.kv.begin()->second.size() <= npc::IdentityStore::kMaxValueBytes);
}

void testPackLoaderDefaultsAndLayering() {
    g_env.packs.reset();
    g_env.logs.clear();

    // 1. Default frozen 39 flat filenames (vacsuit & armor use vanilla game suit textures).
    const std::set<std::string> expected_assets = {
        "outfit_civilian.png", "outfit_uniform.png", "outfit_workwear.png",
        "outfit_civilian_mask.png", "outfit_uniform_mask.png", "outfit_workwear_mask.png",
        "anim_idle.osma", "anim_walk.osma", "anim_run.osma", "anim_sit.osma",
        "anim_sit_eat.osma", "anim_work_console.osma", "anim_work_kneel.osma",
        "anim_talk_gesture.osma", "anim_talk_nod.osma", "anim_salute.osma",
        "anim_brace.osma", "anim_sleep.osma", "anim_carry.osma", "anim_cower.osma",
        "prop_datapad.osmm", "prop_datapad.png", "prop_mug.osmm", "prop_mug.png",
        "prop_wrench.osmm", "prop_wrench.png", "prop_crate.osmm", "prop_crate.png",
        "rig_service_droid.osmm", "rig_service_droid.png",
        "audio_murmur_ship.wav", "audio_murmur_cantina.wav", "audio_murmur_plaza.wav",
        "audio_chatter_a.wav", "audio_chatter_b.wav", "audio_chatter_c.wav",
        "audio_step_metal.wav", "audio_step_stone.wav",
        "retarget.json"
    };
    npc::PackLoader defaults;
    defaults.loadAll();
    const auto builtin = defaults.builtinAssetList();
    CHECK(builtin.size() == 39);
    std::set<std::string> unique_assets;
    for (const auto& name : builtin) {
        CHECK(!name.empty());
        CHECK(name.find('/') == std::string::npos);
        CHECK(name.find('\\') == std::string::npos);
        CHECK(name.find("..") == std::string::npos);
        unique_assets.insert(name);
    }
    CHECK(unique_assets.size() == 39);
    CHECK(unique_assets == expected_assets);
    CHECK_EQ_STR(defaults.outfitAsset(OSM_OUTFIT_CIVILIAN).file, "outfit_civilian.png");
    CHECK_EQ_STR(defaults.outfitAsset(OSM_OUTFIT_WORKWEAR).file, "outfit_workwear.png");
    CHECK_EQ_STR(defaults.outfitAsset(OSM_OUTFIT_VACSUIT).pack_id, "");
    CHECK_EQ_STR(defaults.outfitAsset(OSM_OUTFIT_VACSUIT).file, "");
    CHECK_EQ_STR(defaults.outfitMaskAsset(OSM_OUTFIT_VACSUIT).pack_id, "");
    CHECK_EQ_STR(defaults.outfitMaskAsset(OSM_OUTFIT_VACSUIT).file, "");
    CHECK_EQ_STR(defaults.outfitAsset(OSM_OUTFIT_ARMOR).pack_id, "");
    CHECK_EQ_STR(defaults.outfitAsset(OSM_OUTFIT_ARMOR).file, "");
    CHECK_EQ_STR(defaults.outfitMaskAsset(OSM_OUTFIT_ARMOR).pack_id, "");
    CHECK_EQ_STR(defaults.outfitMaskAsset(OSM_OUTFIT_ARMOR).file, "");
    CHECK_EQ_STR(defaults.clipAsset("idle").file, "anim_idle.osma");
    CHECK_EQ_STR(defaults.clipAsset("cower").file, "anim_cower.osma");
    CHECK(defaults.loadedPackCount() == 0);

    // 2. Intentionally register packs out of priority order + malformed packs.
    g_env.packs.addFile("high_pack", "npc-pack.json", R"JSON({
        "id": "high_pack",
        "name": "High Priority Pack",
        "version": "1.2.0",
        "priority": 50,
        "merge_mode": "override",
        "species": ["auroran"],
        "cultures": ["frontier"],
        "dialogue_files": ["dlg_high.json", "dlg_broken.json"],
        "name_pools": ["names_high.json"],
        "outfits": { "uniform": "high_uniform.png" },
        "clips": { "salute": "high_salute.osma" },
        "props": ["prop_high.osmm"],
        "rigs": ["rig_high.osmm"],
        "audio": ["audio_high.wav"]
    })JSON");
    g_env.packs.addFile("high_pack", "dlg_high.json", R"JSON({
        "greeting": ["Welcome aboard, \"Captain\"!\nAll clear \u2014 standing by."]
    })JSON");
    g_env.packs.addFile("high_pack", "dlg_broken.json", "{ \"greeting\": [ unquoted ] }");
    g_env.packs.addFile("high_pack", "names_high.json", R"JSON(["Zara Vos", "Orin Kael"])JSON");

    g_env.packs.addFile("low_pack", "npc-pack.json", R"JSON({
        "id": "low_pack",
        "name": "Low Priority Pack",
        "version": "1.0.0",
        "priority": 10,
        "merge_mode": "append",
        "species": ["verdan"],
        "cultures": ["core"],
        "dialogue_files": ["dlg_low.json"],
        "name_pools": ["names_low.json"],
        "outfits": { "uniform": "low_uniform.png", "civilian": "low_civilian.png" },
        "clips": { "salute": "low_salute.osma", "idle": "low_idle.osma" },
        "props": ["prop_low.osmm"],
        "rigs": ["rig_low.osmm"],
        "audio": ["audio_low.wav"]
    })JSON");
    g_env.packs.addFile("low_pack", "dlg_low.json", R"JSON({
        "lines": {
            "greeting": ["Low greeting"],
            "directions": ["Head aft along Deck 2."]
        }
    })JSON");
    g_env.packs.addFile("low_pack", "names_low.json", R"JSON({ "pools": { "core": ["Mira Sol", "Dax Renn"] } })JSON");

    // Malformed pack JSONs (must be skipped cleanly without affecting valid packs).
    g_env.packs.addFile("bad_syntax", "npc-pack.json", "{ \"id\": \"bad_syntax\", ");
    g_env.packs.addFile("bad_version", "npc-pack.json", R"JSON({"id":"bad_version","name":"Bad","version":"1.x"})JSON");
    g_env.packs.addFile("bad_prio", "npc-pack.json", R"JSON({"id":"bad_prio","name":"Bad","version":"1.0.0","priority":5000})JSON");
    g_env.packs.addFile("bad_path", "npc-pack.json", R"JSON({"id":"bad_path","name":"Bad","version":"1.0.0","outfits":{"uniform":"../evil.png"}})JSON");
    g_env.packs.addFile("bad_trail", "npc-pack.json", R"JSON({"id":"bad_trail","name":"Bad","version":"1.0.0"} trailing)JSON");
    g_env.packs.addFile("bad_surrogate", "npc-pack.json", "{\"id\":\"bad_surrogate\",\"name\":\"\\uD800\",\"version\":\"1.0.0\"}");
    g_env.packs.addFile("bad_ctrl", "npc-pack.json", "{\"id\":\"bad_ctrl\",\"name\":\"Line1\nLine2\",\"version\":\"1.0.0\"}");
    g_env.packs.addFile("bad_dup_key", "npc-pack.json", R"JSON({"id":"bad_dup_key","id":"bad_dup_key","name":"Dup","version":"1.0.0"})JSON");

    npc::PackLoader loader;
    loader.loadAll();

    CHECK(loader.loadedPackCount() == 2);
    CHECK(loader.skippedPackCount() == 8);
    CHECK(!g_env.logs.empty());

    // Priority order: high_pack (50) beats low_pack (10) on uniform & salute,
    // while low_pack's civilian & idle overrides survive untouched.
    CHECK_EQ_STR(loader.outfitAsset(OSM_OUTFIT_UNIFORM).pack_id, "high_pack");
    CHECK_EQ_STR(loader.outfitAsset(OSM_OUTFIT_UNIFORM).file, "high_uniform.png");
    CHECK_EQ_STR(loader.outfitAsset(OSM_OUTFIT_CIVILIAN).pack_id, "low_pack");
    CHECK_EQ_STR(loader.outfitAsset(OSM_OUTFIT_CIVILIAN).file, "low_civilian.png");
    CHECK_EQ_STR(loader.outfitAsset(OSM_OUTFIT_VACSUIT).pack_id, "");
    CHECK_EQ_STR(loader.outfitAsset(OSM_OUTFIT_VACSUIT).file, "");
    CHECK_EQ_STR(loader.outfitAsset(OSM_OUTFIT_ARMOR).pack_id, "");
    CHECK_EQ_STR(loader.outfitAsset(OSM_OUTFIT_ARMOR).file, "");

    CHECK_EQ_STR(loader.clipAsset("salute").pack_id, "high_pack");
    CHECK_EQ_STR(loader.clipAsset("salute").file, "high_salute.osma");
    CHECK_EQ_STR(loader.clipAsset("idle").pack_id, "low_pack");
    CHECK_EQ_STR(loader.clipAsset("idle").file, "low_idle.osma");

    // High pack override replaced greeting (with decoded UTF-8 escapes) while keeping low pack directions.
    const auto greetings = loader.dialogueLines("greeting");
    CHECK(greetings.size() == 1);
    if (!greetings.empty()) {
        CHECK_EQ_STR(greetings[0], "Welcome aboard, \"Captain\"!\nAll clear \xE2\x80\x94 standing by.");
    }
    const auto dirs = loader.dialogueLines("directions");
    CHECK(std::find(dirs.begin(), dirs.end(), "Head aft along Deck 2.") != dirs.end());

    // High pack override replaced names, species, cultures, props, rigs, audio.
    CHECK(loader.namePool().size() == 2);
    CHECK_EQ_STR(loader.namePool()[0], "Zara Vos");
    CHECK_EQ_STR(loader.namePool()[1], "Orin Kael");
    CHECK(loader.species().size() == 1 && loader.species()[0] == "auroran");
    CHECK(loader.cultures().size() == 1 && loader.cultures()[0] == "frontier");
    CHECK(loader.props().size() == 1 && loader.props()[0].file == "prop_high.osmm");
    CHECK(loader.rigs().size() == 1 && loader.rigs()[0].file == "rig_high.osmm");
    CHECK(loader.audio().size() == 1 && loader.audio()[0].file == "audio_high.wav");

    // Also verify append mode merges {"pools":{...}} and {"lines":{...}} without wiping defaults.
    g_env.packs.reset();
    g_env.packs.addFile("append_pack", "npc-pack.json", R"JSON({
        "id": "append_pack",
        "name": "Append Pack",
        "version": "1.0.0",
        "merge_mode": "append",
        "name_pools": ["names.json"],
        "dialogue_files": ["dlg.json"]
    })JSON");
    g_env.packs.addFile("append_pack", "names.json", R"JSON({ "pools": { "outer": ["Vex Korr"] } })JSON");
    g_env.packs.addFile("append_pack", "dlg.json", R"JSON({ "lines": { "greeting": ["Fresh docking line."] } })JSON");
    npc::PackLoader appended;
    appended.loadAll();
    CHECK(appended.loadedPackCount() == 1);
    const auto& ap_names = appended.namePool();
    CHECK(std::find(ap_names.begin(), ap_names.end(), "Vex Korr") != ap_names.end());
    CHECK(std::find(ap_names.begin(), ap_names.end(), "Aria Vance") != ap_names.end());
    const auto ap_greet = appended.dialogueLines("greeting");
    CHECK(std::find(ap_greet.begin(), ap_greet.end(), "Fresh docking line.") != ap_greet.end());
    CHECK(std::find(ap_greet.begin(), ap_greet.end(), "Quiet shift so far.") != ap_greet.end());
}

void testPackTieBreakById() {
    g_env.packs.reset();
    g_env.packs.addFile("zeta", "npc-pack.json", R"JSON({
        "id": "zeta", "name": "Zeta", "version": "1.0.0", "priority": 10,
        "outfits": { "armor": "zeta_armor.png" }
    })JSON");
    g_env.packs.addFile("alpha", "npc-pack.json", R"JSON({
        "id": "alpha", "name": "Alpha", "version": "1.0.0", "priority": 10,
        "outfits": { "armor": "alpha_armor.png" }
    })JSON");
    npc::PackLoader loader;
    loader.loadAll();
    CHECK(loader.loadedPackCount() == 2);
    // Alphabetical tie-break: alpha runs first, zeta runs second and wins.
    CHECK_EQ_STR(loader.outfitAsset(OSM_OUTFIT_ARMOR).pack_id, "zeta");
    CHECK_EQ_STR(loader.outfitAsset(OSM_OUTFIT_ARMOR).file, "zeta_armor.png");
}

std::vector<uint8_t> makeRawRecordBlob(uint64_t seq) {
    std::vector<uint8_t> blob(20, 0);
    blob[0] = 'N'; blob[1] = 'M'; blob[2] = 'E'; blob[3] = 'M';
    blob[4] = 1u; // format version 1
    for (int i = 0; i < 8; ++i) {
        blob[8 + i] = static_cast<uint8_t>((seq >> (i * 8)) & 0xFFu);
    }
    return blob;
}

uint64_t readBlobSeq(const std::vector<uint8_t>& blob) {
    if (blob.size() < 16) return 0;
    uint64_t seq = 0;
    for (int i = 0; i < 8; ++i) {
        seq |= static_cast<uint64_t>(blob[8 + i]) << (i * 8);
    }
    return seq;
}

void testSequenceClampAtUint64MaxMinusOne() {
    const uint64_t kMaxValidSeq = UINT64_MAX - 1u;

    // 1. loadIndex() clamps m_nextSeq to UINT64_MAX - 1 when a stored blob has seq == UINT64_MAX - 1.
    g_env.store.reset();
    g_env.store.kv[npc::IdentityStore::makeKey(0xCAFEull, false)] = makeRawRecordBlob(kMaxValidSeq);
    g_env.store.total_bytes = 20u;
    {
        npc::IdentityStore store;
        store.loadIndex();
        store.markMet(0xBEEFull, 0);
        CHECK(store.flush());
    }
    const std::string beef_key = npc::IdentityStore::makeKey(0xBEEFull, false);
    CHECK(g_env.store.kv.count(beef_key) == 1);
    if (g_env.store.kv.count(beef_key) == 1) {
        CHECK(readBlobSeq(g_env.store.kv[beef_key]) == kMaxValidSeq);
    }
    {
        npc::IdentityStore reloaded;
        reloaded.loadIndex();
        CHECK(reloaded.getMemory(0xBEEFull, 0).met);
    }

    // 2. touchOrLoadRecord() also clamps m_nextSeq when decoding a blob with seq == UINT64_MAX - 1.
    g_env.store.reset();
    const std::string late_key = npc::IdentityStore::makeKey(0xF00Dull, false);
    const uint8_t corrupt[] = { 0xDE, 0xAD, 0xBE, 0xEF };
    g_env.store.kv[late_key].assign(corrupt, corrupt + sizeof(corrupt));
    g_env.store.total_bytes = sizeof(corrupt);
    {
        npc::IdentityStore store;
        store.loadIndex();
        g_env.store.kv[late_key] = makeRawRecordBlob(kMaxValidSeq);
        g_env.store.total_bytes = 20u;
        (void)store.getMemory(0xF00Dull, 0);
        store.markMet(0xD00Dull, 0);
        CHECK(store.flush());
    }
    const std::string dood_key = npc::IdentityStore::makeKey(0xD00Dull, false);
    CHECK(g_env.store.kv.count(dood_key) == 1);
    if (g_env.store.kv.count(dood_key) == 1) {
        CHECK(readBlobSeq(g_env.store.kv[dood_key]) == kMaxValidSeq);
    }
    {
        npc::IdentityStore reloaded;
        reloaded.loadIndex();
        CHECK(reloaded.getMemory(0xD00Dull, 0).met);
    }
}

void testEmpireNameListPriorityAndFallback() {
    npc::IdentityStore store;
    const std::vector<std::string> pool = { "Pool Name" };

    // 1. Empire namelist overrides name_pool / built-in names when non-empty.
    g_env.empire_name = "Soren Brandt";
    const npc::NpcIdentity from_emp = store.generate(1234ull, 2u, nullptr, nullptr, UINT32_MAX, &pool, nullptr, 7u);
    CHECK_EQ_STR(from_emp.name, "Soren Brandt");
    CHECK(!from_emp.has_roster_name);

    // 2. AuRoster name still takes highest priority over empire namelist.
    const npc::NpcIdentity from_roster = store.generate(1234ull, 2u, "LTJG Aria", nullptr, UINT32_MAX, &pool, nullptr, 7u);
    CHECK_EQ_STR(from_roster.name, "LTJG Aria");
    CHECK(from_roster.has_roster_name);

    // 3. When host returns 0 (empire_id == 0 or empty), fall back cleanly to name_pool.
    const npc::NpcIdentity from_pool = store.generate(1234ull, 2u, nullptr, nullptr, UINT32_MAX, &pool, nullptr, 0u);
    CHECK_EQ_STR(from_pool.name, "Pool Name");
    g_env.empire_name.clear();
}

void testMultiSpeciesParsingAndPicking() {
    // Single species unchanged.
    const auto single = npc::parseWeightedSpecies("Human");
    CHECK(single.size() == 1u);
    CHECK_EQ_STR(single[0].name, "Human");
    CHECK(single[0].weight == 1u);
    CHECK_EQ_STR(npc::pickWeightedSpecies(single, 0ull), "Human");
    CHECK_EQ_STR(npc::pickWeightedSpecies(single, 999ull), "Human");

    // Weighted multi-species.
    const auto weighted = npc::parseWeightedSpecies("Kethari=65;Valkyn=35");
    CHECK(weighted.size() == 2u);
    CHECK_EQ_STR(weighted[0].name, "Kethari");
    CHECK(weighted[0].weight == 65u);
    CHECK_EQ_STR(weighted[1].name, "Valkyn");
    CHECK(weighted[1].weight == 35u);

    // Equal weights when omitted.
    const auto equal = npc::parseWeightedSpecies("A;B");
    CHECK(equal.size() == 2u);
    CHECK_EQ_STR(equal[0].name, "A");
    CHECK(equal[0].weight == 1u);
    CHECK_EQ_STR(equal[1].name, "B");
    CHECK(equal[1].weight == 1u);

    // Whitespace, empty entries, multiple '=', invalid/zero/out-of-range weights.
    const auto messy = npc::parseWeightedSpecies("  Alpha = 40 ; ; Beta=foo ; Gamma=bar=25 ; Delta=0 ; Epsilon=10001 ; =50 ");
    CHECK(messy.size() == 5u);
    CHECK_EQ_STR(messy[0].name, "Alpha");
    CHECK(messy[0].weight == 40u);
    CHECK_EQ_STR(messy[1].name, "Beta=foo");
    CHECK(messy[1].weight == 1u);
    CHECK_EQ_STR(messy[2].name, "Gamma=bar");
    CHECK(messy[2].weight == 25u);
    CHECK_EQ_STR(messy[3].name, "Delta=0");
    CHECK(messy[3].weight == 1u);
    CHECK_EQ_STR(messy[4].name, "Epsilon=10001");
    CHECK(messy[4].weight == 1u);

    CHECK(npc::parseWeightedSpecies("").empty());
    CHECK(npc::parseWeightedSpecies("  ;  ; ").empty());
    CHECK_EQ_STR(npc::pickWeightedSpecies({}, 42ull), "");

    // Distribution across sequential IDs is smooth and roughly matches 65/35 and 50/50.
    uint32_t k_count = 0u, v_count = 0u;
    for (uint32_t i = 0u; i < 2000u; ++i) {
        const std::string sp = npc::pickWeightedSpecies(weighted, 0xC1710000ull ^ static_cast<uint64_t>(i));
        if (sp == "Kethari") ++k_count;
        else if (sp == "Valkyn") ++v_count;
        else CHECK(false);
    }
    CHECK(k_count >= 1150u && k_count <= 1450u);
    CHECK(v_count >= 550u && v_count <= 850u);

    uint32_t a_count = 0u, b_count = 0u;
    for (uint32_t i = 0u; i < 1000u; ++i) {
        const std::string sp = npc::pickWeightedSpecies(equal, 100ull ^ static_cast<uint64_t>(i));
        if (sp == "A") ++a_count;
        else if (sp == "B") ++b_count;
        else CHECK(false);
    }
    CHECK(a_count >= 420u && a_count <= 580u);
    CHECK(b_count >= 420u && b_count <= 580u);
}

} // namespace

// Define osm_host for static inline wrappers in api/osm.h.
const OsmHost* osm_host = &g_host;

int main() {
    testDeterministicIdentity();
    testPersistenceAndRollingMemory();
    testLruEviction1024Keys();
    testLruEviction8MbBudgetAndPerKeyCap();
    testPackLoaderDefaultsAndLayering();
    testPackTieBreakById();
    testSequenceClampAtUint64MaxMinusOne();
    testEmpireNameListPriorityAndFallback();
    testMultiSpeciesParsingAndPicking();

    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED with %d error(s)\n", g_failures);
        return 1;
    }
    std::printf("identity_and_packs_test: all tests passed\n");
    return 0;
}

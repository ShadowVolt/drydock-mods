// SPDX-License-Identifier: MIT
// Deterministic NPC identity generator and LRU-bounded persistent memory store (OSM API 1.3).
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace npc {

enum class Trait : uint8_t {
    Chatty = 0,
    Stoic = 1,
    Nervous = 2,
    Methodical = 3,
    Cheerful = 4
};

enum class ShipOrder : uint8_t {
    CarryOn = 0,
    ClearRoom = 1,
    StandAtEase = 2
};

struct NpcIdentity {
    uint64_t entity_id = 0;
    uint32_t slot_idx = 0;
    uint32_t npc_id = 0;
    uint32_t dna_hash = 0;
    std::string name;
    std::string species;
    uint32_t chroma = 0;
    float scale = 1.0f;
    uint32_t outfit = 0; // 0..4 matching OSM_OUTFIT_*
    uint32_t accent_primary_rgba = 0;
    uint32_t accent_secondary_rgba = 0;
    Trait trait = Trait::Stoic;
    float walk_speed = 4.6f;
    float stride_phase = 0.0f;
    bool has_roster_name = false;
};

struct WeightedSpecies {
    std::string name;
    uint32_t weight = 1u;
};

// Parses a city resident_species list:
//   "SpeciesA"               -> [{ "SpeciesA", 1 }]
//   "SpeciesA=60;SpeciesB=40" -> [{ "SpeciesA", 60 }, { "SpeciesB", 40 }]
//   "SpeciesA;SpeciesB"       -> [{ "SpeciesA", 1 }, { "SpeciesB", 1 }]
// Splits on ';', trims ASCII whitespace, splits at the last '=' when the suffix
// is a positive integer in [1..10000], and skips empty names.
std::vector<WeightedSpecies> parseWeightedSpecies(const std::string& raw);

// Deterministically selects one species proportional to weight using a splitmix hash of seed.
std::string pickWeightedSpecies(const std::vector<WeightedSpecies>& list, uint64_t seed);

struct NpcMemory {
    uint32_t slot_idx = 0;
    bool met = false;
    uint32_t visit_count = 0;
    ShipOrder ship_order = ShipOrder::CarryOn;
    std::string order_room;
    std::vector<std::string> recent_memory;
};

class IdentityStore {
public:
    static constexpr uint32_t kMaxKeyLen = 96u;
    static constexpr uint32_t kMaxValueBytes = 524288u;   // 512 KB per key
    static constexpr uint64_t kMaxTotalBytes = 8388608ull; // 8 MB total per mod
    static constexpr uint32_t kMaxKeys = 1024u;
    static constexpr uint32_t kMaxRecentMemory = 8u;
    static constexpr uint32_t kMaxMemoryNoteLen = 96u;
    static constexpr uint32_t kMaxOrderRoomLen = 64u;

    static uint64_t hashPair(uint64_t entity_id, uint32_t slot_idx);
    static std::string makeKey(uint64_t entity_id, bool is_city = false);
    static const char* traitName(Trait t);
    static const char* shipOrderName(ShipOrder o);
    static bool parseShipOrder(const std::string& text, ShipOrder& out);

    // Generates a deterministic identity for (entity_id, slot_idx).
    // When roster_name is non-empty, it overrides the generated name (AuRoster priority).
    // When preferred_outfit <= 4, it selects that OSM_OUTFIT_* value directly.
    NpcIdentity generate(
        uint64_t entity_id,
        uint32_t slot_idx,
        const char* roster_name = nullptr,
        const char* species_hint = nullptr,
        uint32_t preferred_outfit = UINT32_MAX,
        const std::vector<std::string>* name_pool = nullptr,
        const std::vector<std::string>* species_pool = nullptr,
        uint32_t empire_id = 0u) const;

    // Scans osm_store_list("") to rebuild key count, byte usage, and LRU order.
    void loadIndex();

    // Reads per-slot persisted memory (returns default-initialized memory when absent).
    NpcMemory getMemory(uint64_t entity_id, uint32_t slot_idx, bool is_city = false);

    // Mutations mark the entity record dirty and bump its LRU sequence number.
    void markMet(uint64_t entity_id, uint32_t slot_idx, bool is_city = false);
    void setShipOrder(uint64_t entity_id, uint32_t slot_idx, ShipOrder order, const char* room_name = nullptr, bool is_city = false);
    void setShipOrder(uint64_t entity_id, uint32_t slot_idx, const char* order_text, const char* room_name = nullptr, bool is_city = false);
    void addMemoryNote(uint64_t entity_id, uint32_t slot_idx, const char* note, bool is_city = false);

    // Persists dirty records via osm_store_set, LRU-evicting oldest keys to stay
    // strictly within kMaxKeys (1024) and kMaxTotalBytes (8 MB), with <= kMaxValueBytes per key.
    bool flush();

    uint32_t trackedKeyCount() const;
    uint64_t trackedTotalBytes() const { return m_totalBytes; }

private:
    struct EntityRecord {
        bool is_city = false;
        uint64_t entity_id = 0;
        uint64_t last_access_seq = 0;
        bool dirty = false;
        bool loaded = false;
        std::vector<NpcMemory> slots;
    };

    struct IndexEntry {
        uint64_t size_bytes = 0;
        uint64_t last_access_seq = 0;
        bool in_store = false;
    };

    void ensureIndexLoaded();
    EntityRecord& touchOrLoadRecord(uint64_t entity_id, bool is_city, bool mark_dirty);
    NpcMemory& findOrAddSlot(EntityRecord& rec, uint32_t slot_idx);
    void touchSeq(const std::string& key, EntityRecord& rec);
    void evictFor(const std::string& keep_key, uint64_t incoming_bytes);

    static std::vector<uint8_t> serializeRecord(const EntityRecord& rec);
    static bool deserializeRecord(const uint8_t* data, size_t len, EntityRecord& out);
    static std::string truncateUtf8(const std::string& s, size_t max_bytes);

    bool m_indexLoaded = false;
    uint64_t m_nextSeq = 1;
    uint64_t m_totalBytes = 0;
    uint32_t m_storedKeyCount = 0;
    std::unordered_map<std::string, IndexEntry> m_index;
    std::unordered_map<std::string, EntityRecord> m_records;
};

} // namespace npc

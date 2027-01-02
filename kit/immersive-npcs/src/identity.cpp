// SPDX-License-Identifier: MIT
#include "identity.h"

#include "osm.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace npc {

namespace {

constexpr uint8_t kMagic[4] = { 'N', 'M', 'E', 'M' };
constexpr uint32_t kFormatVersion = 1u;
constexpr uint32_t kListStride = 128u;
constexpr uint32_t kMaxStoredSlots = 4096u;
constexpr uint32_t kMaxStoredNotes = 64u;

const char* const kFirstNames[] = {
    "Aria", "Bram", "Cael", "Dena", "Eren", "Faye",
    "Garr", "Hana", "Ivar", "Juno", "Kael", "Lina",
    "Milo", "Nora", "Orin", "Pria", "Quin", "Rhea",
    "Soren", "Tala", "Umar", "Veda", "Wren", "Zara"
};

const char* const kLastNames[] = {
    "Avery", "Barrow", "Corvus", "Darrow", "Evren", "Fletcher",
    "Gale", "Halcyon", "Ivers", "Kessler", "Lorne", "Mercer",
    "Novak", "Oakhart", "Paxton", "Quill", "Reeves", "Solis",
    "Thorn", "Vance", "Ward", "Yarrow", "Zane", "Kerr"
};

const uint32_t kDepartmentPrimary[5] = {
    OSM_RGBA(118, 148, 178, 255), // civilian: slate blue
    OSM_RGBA(218, 174, 72, 255),  // uniform: command gold
    OSM_RGBA(230, 122, 48, 255),  // vacsuit: EVA orange
    OSM_RGBA(186, 62, 58, 255),   // armor: security crimson
    OSM_RGBA(214, 186, 66, 255)   // workwear: hazard amber
};

const uint32_t kDepartmentSecondary[5] = {
    OSM_RGBA(192, 168, 134, 255), // civilian: warm tan
    OSM_RGBA(56, 86, 128, 255),   // uniform: navy trim
    OSM_RGBA(210, 224, 232, 255), // vacsuit: ceramic white
    OSM_RGBA(82, 92, 102, 255),   // armor: gunmetal
    OSM_RGBA(68, 94, 112, 255)    // workwear: steel blue
};

uint64_t splitMix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

void writeU8(std::vector<uint8_t>& buf, uint8_t v) {
    buf.push_back(v);
}

void writeU16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void writeU32(std::vector<uint8_t>& buf, uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
    }
}

void writeU64(std::vector<uint8_t>& buf, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
    }
}

bool readU8(const uint8_t* data, size_t len, size_t& pos, uint8_t& out) {
    if (pos + 1 > len) return false;
    out = data[pos++];
    return true;
}

bool readU16(const uint8_t* data, size_t len, size_t& pos, uint16_t& out) {
    if (pos + 2 > len) return false;
    out = static_cast<uint16_t>(data[pos]) |
          static_cast<uint16_t>(static_cast<uint16_t>(data[pos + 1]) << 8);
    pos += 2;
    return true;
}

bool readU32(const uint8_t* data, size_t len, size_t& pos, uint32_t& out) {
    if (pos + 4 > len) return false;
    out = static_cast<uint32_t>(data[pos]) |
          (static_cast<uint32_t>(data[pos + 1]) << 8) |
          (static_cast<uint32_t>(data[pos + 2]) << 16) |
          (static_cast<uint32_t>(data[pos + 3]) << 24);
    pos += 4;
    return true;
}

bool readU64(const uint8_t* data, size_t len, size_t& pos, uint64_t& out) {
    if (pos + 8 > len) return false;
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<uint64_t>(data[pos + i]) << (i * 8);
    }
    pos += 8;
    out = v;
    return true;
}

void mixAccent(uint32_t base_rgba, uint32_t h, uint32_t& out_rgba) {
    const int r = static_cast<int>((base_rgba >> 24) & 0xFFu);
    const int g = static_cast<int>((base_rgba >> 16) & 0xFFu);
    const int b = static_cast<int>((base_rgba >> 8) & 0xFFu);
    const int dr = static_cast<int>(h & 0x1Fu) - 16;
    const int dg = static_cast<int>((h >> 5) & 0x1Fu) - 16;
    const int db = static_cast<int>((h >> 10) & 0x1Fu) - 16;
    const uint32_t nr = static_cast<uint32_t>(std::max(0, std::min(255, r + dr)));
    const uint32_t ng = static_cast<uint32_t>(std::max(0, std::min(255, g + dg)));
    const uint32_t nb = static_cast<uint32_t>(std::max(0, std::min(255, b + db)));
    out_rgba = OSM_RGBA(nr, ng, nb, 255u);
}

std::string hexLower(uint64_t v) {
    if (v == 0) return "0";
    static constexpr char kHex[] = "0123456789abcdef";
    char buf[16];
    int idx = 16;
    while (v != 0) {
        buf[--idx] = kHex[v & 0xFu];
        v >>= 4;
    }
    return std::string(buf + idx, static_cast<size_t>(16 - idx));
}

size_t boundedStrLen(const char* s, size_t max_len) {
    size_t len = 0;
    while (len < max_len && s[len] != '\0') ++len;
    return len;
}

bool isAsciiSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

std::string trimAscii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && isAsciiSpace(s[start])) ++start;
    size_t end = s.size();
    while (end > start && isAsciiSpace(s[end - 1])) --end;
    return s.substr(start, end - start);
}

bool parsePositiveWeight(const std::string& s, uint32_t& out) {
    if (s.empty()) return false;
    uint32_t val = 0u;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        val = val * 10u + static_cast<uint32_t>(c - '0');
        if (val > 10000u) return false;
    }
    if (val == 0u) return false;
    out = val;
    return true;
}

} // namespace

std::vector<WeightedSpecies> parseWeightedSpecies(const std::string& raw) {
    std::vector<WeightedSpecies> out;
    size_t pos = 0;
    while (pos <= raw.size()) {
        const size_t sep = raw.find(';', pos);
        const size_t end = (sep == std::string::npos) ? raw.size() : sep;
        std::string token = trimAscii(raw.substr(pos, end - pos));
        if (!token.empty()) {
            std::string name = token;
            uint32_t weight = 1u;
            const size_t eq = token.rfind('=');
            if (eq != std::string::npos) {
                const std::string suffix = trimAscii(token.substr(eq + 1));
                uint32_t parsed = 0u;
                if (parsePositiveWeight(suffix, parsed)) {
                    name = trimAscii(token.substr(0, eq));
                    weight = parsed;
                }
            }
            if (!name.empty()) {
                WeightedSpecies entry;
                entry.name = std::move(name);
                entry.weight = weight;
                out.push_back(std::move(entry));
            }
        }
        if (sep == std::string::npos) break;
        pos = sep + 1;
    }
    return out;
}

std::string pickWeightedSpecies(const std::vector<WeightedSpecies>& list, uint64_t seed) {
    if (list.empty()) return {};
    if (list.size() == 1u) return list[0].name;
    uint64_t total = 0u;
    for (const WeightedSpecies& entry : list) {
        if (entry.weight > 0u && !entry.name.empty()) {
            total += static_cast<uint64_t>(entry.weight);
        }
    }
    if (total == 0u) return list[0].name;
    uint64_t pick = splitMix64(seed ^ 0x5350454349455331ull) % total;
    for (const WeightedSpecies& entry : list) {
        if (entry.weight == 0u || entry.name.empty()) continue;
        if (pick < static_cast<uint64_t>(entry.weight)) return entry.name;
        pick -= static_cast<uint64_t>(entry.weight);
    }
    return list.back().name;
}

uint64_t IdentityStore::hashPair(uint64_t entity_id, uint32_t slot_idx) {
    const uint64_t a = splitMix64(entity_id ^ 0x4f534d5f4e504331ull);
    const uint64_t b = splitMix64(static_cast<uint64_t>(slot_idx) + 0x9e3779b97f4a7c15ull);
    return splitMix64(a ^ (b + (a << 6) + (a >> 2)));
}

std::string IdentityStore::makeKey(uint64_t entity_id, bool is_city) {
    return std::string(is_city ? "city:" : "ship:") + hexLower(entity_id);
}

const char* IdentityStore::traitName(Trait t) {
    switch (t) {
        case Trait::Chatty: return "chatty";
        case Trait::Stoic: return "stoic";
        case Trait::Nervous: return "nervous";
        case Trait::Methodical: return "methodical";
        case Trait::Cheerful: return "cheerful";
    }
    return "stoic";
}

const char* IdentityStore::shipOrderName(ShipOrder o) {
    switch (o) {
        case ShipOrder::CarryOn: return "carry-on";
        case ShipOrder::ClearRoom: return "clear-room";
        case ShipOrder::StandAtEase: return "stand-at-ease";
    }
    return "carry-on";
}

bool IdentityStore::parseShipOrder(const std::string& text, ShipOrder& out) {
    if (text == "carry-on") {
        out = ShipOrder::CarryOn;
        return true;
    }
    if (text == "clear-room") {
        out = ShipOrder::ClearRoom;
        return true;
    }
    if (text == "stand-at-ease") {
        out = ShipOrder::StandAtEase;
        return true;
    }
    return false;
}

std::string IdentityStore::truncateUtf8(const std::string& s, size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    size_t cut = max_bytes;
    while (cut > 0 && (static_cast<uint8_t>(s[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    return s.substr(0, cut);
}

NpcIdentity IdentityStore::generate(
    uint64_t entity_id,
    uint32_t slot_idx,
    const char* roster_name,
    const char* species_hint,
    uint32_t preferred_outfit,
    const std::vector<std::string>* name_pool,
    const std::vector<std::string>* species_pool,
    uint32_t empire_id) const {
    const uint64_t h0 = hashPair(entity_id, slot_idx);
    const uint64_t h1 = splitMix64(h0 ^ 0x1111222233334444ull);
    const uint64_t h2 = splitMix64(h1 ^ 0x5555666677778888ull);
    const uint64_t h3 = splitMix64(h2 ^ 0x9999aaaabbbbccccull);

    NpcIdentity id;
    id.entity_id = entity_id;
    id.slot_idx = slot_idx;
    id.npc_id = static_cast<uint32_t>(h0 & 0xFFFFFFFFu);
    if (id.npc_id == 0) id.npc_id = 1u;
    id.dna_hash = static_cast<uint32_t>(h1 & 0xFFFFFFFFu);
    id.chroma = static_cast<uint32_t>(h1 >> 32);

    if (roster_name && roster_name[0] != '\0') {
        id.name = truncateUtf8(std::string(roster_name), 63u);
        id.has_roster_name = true;
    } else {
        char empire_buf[64] = {};
        uint32_t ename_len = 0u;
#if defined(__wasm__)
        ename_len = osm_empire_person_name(
            empire_id,
            static_cast<uint32_t>(h0 ^ (h0 >> 32)),
            static_cast<uint32_t>(h1 % 3u),
            empire_buf,
            static_cast<uint32_t>(sizeof(empire_buf)));
#else
        if (osm_host &&
            osm_host->size >= static_cast<uint32_t>(offsetof(OsmHost, empire_person_name) + sizeof(void*)) &&
            osm_host->empire_person_name) {
            ename_len = osm_empire_person_name(
                empire_id,
                static_cast<uint32_t>(h0 ^ (h0 >> 32)),
                static_cast<uint32_t>(h1 % 3u),
                empire_buf,
                static_cast<uint32_t>(sizeof(empire_buf)));
        }
#endif
        if (ename_len > 0u && empire_buf[0] != '\0') {
            id.name = truncateUtf8(std::string(empire_buf, boundedStrLen(empire_buf, sizeof(empire_buf) - 1u)), 63u);
        } else if (name_pool && !name_pool->empty()) {
            id.name = truncateUtf8((*name_pool)[static_cast<size_t>(h0 % name_pool->size())], 63u);
        } else {
            const size_t first_count = sizeof(kFirstNames) / sizeof(kFirstNames[0]);
            const size_t last_count = sizeof(kLastNames) / sizeof(kLastNames[0]);
            id.name = std::string(kFirstNames[h0 % first_count]) + " " +
                      kLastNames[(h0 >> 16) % last_count];
        }
    }

    if (species_hint && species_hint[0] != '\0') {
        id.species = truncateUtf8(std::string(species_hint), 63u);
    } else if (species_pool && !species_pool->empty()) {
        id.species = truncateUtf8((*species_pool)[static_cast<size_t>(h2 % species_pool->size())], 63u);
    } else {
        id.species = "human";
    }

    const uint32_t scale_steps = static_cast<uint32_t>(h2 & 0xFFFFu);
    id.scale = 0.90f + (static_cast<float>(scale_steps) / 65535.0f) * 0.20f;

    if (preferred_outfit <= OSM_OUTFIT_WORKWEAR) {
        id.outfit = preferred_outfit;
    } else {
        id.outfit = static_cast<uint32_t>((h2 >> 16) % 5u);
    }

    mixAccent(kDepartmentPrimary[id.outfit], static_cast<uint32_t>(h3 & 0xFFFFu), id.accent_primary_rgba);
    mixAccent(kDepartmentSecondary[id.outfit], static_cast<uint32_t>((h3 >> 16) & 0xFFFFu), id.accent_secondary_rgba);

    id.trait = static_cast<Trait>((h3 >> 32) % 5u);

    const uint32_t speed_steps = static_cast<uint32_t>((h3 >> 40) & 0xFFFu);
    id.walk_speed = 4.0f + (static_cast<float>(speed_steps) / 4095.0f) * 1.4f;

    const uint32_t phase_steps = static_cast<uint32_t>((h3 >> 52) & 0xFFFu);
    id.stride_phase = static_cast<float>(phase_steps) / 4096.0f;

    return id;
}

void IdentityStore::loadIndex() {
    m_index.clear();
    m_records.clear();
    m_totalBytes = 0;
    m_storedKeyCount = 0;
    m_nextSeq = 1;
    m_indexLoaded = true;

    std::vector<char> names(static_cast<size_t>(kMaxKeys) * kListStride, 0);
    const uint32_t listed = osm_store_list("", names.data(), kListStride, kMaxKeys);
    const uint32_t count = std::min<uint32_t>(listed, kMaxKeys);

    std::vector<uint8_t> buf(kMaxValueBytes);
    for (uint32_t i = 0; i < count; ++i) {
        const char* raw_key = names.data() + static_cast<size_t>(i) * kListStride;
        const size_t key_len = boundedStrLen(raw_key, kListStride - 1u);
        if (key_len == 0 || key_len > kMaxKeyLen) continue;
        std::string key(raw_key, key_len);

        const uint32_t got = osm_store_get(key.c_str(), buf.data(), kMaxValueBytes);
        if (got == 0 || got > kMaxValueBytes) continue;

        IndexEntry entry;
        entry.size_bytes = got;
        entry.in_store = true;
        entry.last_access_seq = 0;

        EntityRecord rec;
        if (deserializeRecord(buf.data(), got, rec)) {
            entry.last_access_seq = rec.last_access_seq;
            if (rec.last_access_seq < UINT64_MAX) {
                const uint64_t next = (rec.last_access_seq >= UINT64_MAX - 2u)
                                          ? (UINT64_MAX - 1u)
                                          : (rec.last_access_seq + 1u);
                if (next > m_nextSeq) m_nextSeq = next;
            }
            rec.loaded = true;
            rec.dirty = false;
            m_records[key] = std::move(rec);
        }

        m_index[key] = entry;
        m_totalBytes += got;
        ++m_storedKeyCount;
    }
}

void IdentityStore::ensureIndexLoaded() {
    if (!m_indexLoaded) loadIndex();
}

IdentityStore::EntityRecord& IdentityStore::touchOrLoadRecord(uint64_t entity_id, bool is_city, bool mark_dirty) {
    ensureIndexLoaded();
    const std::string key = makeKey(entity_id, is_city);
    auto it = m_records.find(key);
    if (it == m_records.end()) {
        EntityRecord rec;
        rec.is_city = is_city;
        rec.entity_id = entity_id;
        rec.loaded = true;

        const auto idx_it = m_index.find(key);
        if (idx_it != m_index.end() && idx_it->second.in_store) {
            std::vector<uint8_t> buf(kMaxValueBytes);
            const uint32_t got = osm_store_get(key.c_str(), buf.data(), kMaxValueBytes);
            if (got > 0 && got <= kMaxValueBytes) {
                EntityRecord decoded;
                if (deserializeRecord(buf.data(), got, decoded)) {
                    decoded.is_city = is_city;
                    decoded.entity_id = entity_id;
                    decoded.loaded = true;
                    decoded.dirty = false;
                    if (decoded.last_access_seq < UINT64_MAX) {
                        const uint64_t next = (decoded.last_access_seq >= UINT64_MAX - 2u)
                                                  ? (UINT64_MAX - 1u)
                                                  : (decoded.last_access_seq + 1u);
                        if (next > m_nextSeq) m_nextSeq = next;
                    }
                    rec = std::move(decoded);
                }
            }
        }
        it = m_records.emplace(key, std::move(rec)).first;
    }

    if (mark_dirty) {
        it->second.dirty = true;
        touchSeq(key, it->second);
    }
    return it->second;
}

void IdentityStore::touchSeq(const std::string& key, EntityRecord& rec) {
    rec.last_access_seq = m_nextSeq;
    if (m_nextSeq < UINT64_MAX - 1u) ++m_nextSeq;
    auto idx_it = m_index.find(key);
    if (idx_it != m_index.end()) {
        idx_it->second.last_access_seq = rec.last_access_seq;
    } else {
        IndexEntry e;
        e.size_bytes = 0;
        e.last_access_seq = rec.last_access_seq;
        e.in_store = false;
        m_index[key] = e;
    }
}

NpcMemory& IdentityStore::findOrAddSlot(EntityRecord& rec, uint32_t slot_idx) {
    for (auto& s : rec.slots) {
        if (s.slot_idx == slot_idx) return s;
    }
    NpcMemory m;
    m.slot_idx = slot_idx;
    rec.slots.push_back(std::move(m));
    return rec.slots.back();
}

NpcMemory IdentityStore::getMemory(uint64_t entity_id, uint32_t slot_idx, bool is_city) {
    EntityRecord& rec = touchOrLoadRecord(entity_id, is_city, false);
    for (const auto& s : rec.slots) {
        if (s.slot_idx == slot_idx) return s;
    }
    NpcMemory empty;
    empty.slot_idx = slot_idx;
    return empty;
}

void IdentityStore::markMet(uint64_t entity_id, uint32_t slot_idx, bool is_city) {
    EntityRecord& rec = touchOrLoadRecord(entity_id, is_city, true);
    NpcMemory& m = findOrAddSlot(rec, slot_idx);
    m.met = true;
    ++m.visit_count;
}

void IdentityStore::setShipOrder(uint64_t entity_id, uint32_t slot_idx, ShipOrder order, const char* room_name, bool is_city) {
    EntityRecord& rec = touchOrLoadRecord(entity_id, is_city, true);
    NpcMemory& m = findOrAddSlot(rec, slot_idx);
    m.ship_order = order;
    if (room_name && room_name[0] != '\0') {
        m.order_room = truncateUtf8(std::string(room_name), kMaxOrderRoomLen);
    } else {
        m.order_room.clear();
    }
}

void IdentityStore::setShipOrder(uint64_t entity_id, uint32_t slot_idx, const char* order_text, const char* room_name, bool is_city) {
    if (!order_text) return;
    ShipOrder parsed = ShipOrder::CarryOn;
    if (!parseShipOrder(std::string(order_text), parsed)) return;
    setShipOrder(entity_id, slot_idx, parsed, room_name, is_city);
}

void IdentityStore::addMemoryNote(uint64_t entity_id, uint32_t slot_idx, const char* note, bool is_city) {
    if (!note || note[0] == '\0') return;
    EntityRecord& rec = touchOrLoadRecord(entity_id, is_city, true);
    NpcMemory& m = findOrAddSlot(rec, slot_idx);
    m.recent_memory.push_back(truncateUtf8(std::string(note), kMaxMemoryNoteLen));
    while (m.recent_memory.size() > kMaxRecentMemory) {
        m.recent_memory.erase(m.recent_memory.begin());
    }
}

std::vector<uint8_t> IdentityStore::serializeRecord(const EntityRecord& rec) {
    std::vector<uint8_t> buf;
    buf.reserve(64 + rec.slots.size() * 64);
    for (int i = 0; i < 4; ++i) writeU8(buf, kMagic[i]);
    writeU32(buf, kFormatVersion);
    writeU64(buf, rec.last_access_seq);
    writeU32(buf, static_cast<uint32_t>(rec.slots.size()));
    for (const auto& s : rec.slots) {
        writeU32(buf, s.slot_idx);
        writeU32(buf, s.met ? 1u : 0u);
        writeU32(buf, s.visit_count);
        writeU32(buf, static_cast<uint32_t>(s.ship_order));
        const std::string room = truncateUtf8(s.order_room, kMaxOrderRoomLen);
        writeU16(buf, static_cast<uint16_t>(room.size()));
        buf.insert(buf.end(), room.begin(), room.end());
        const size_t nnotes = std::min<size_t>(s.recent_memory.size(), kMaxRecentMemory);
        writeU8(buf, static_cast<uint8_t>(nnotes));
        const size_t start = s.recent_memory.size() - nnotes;
        for (size_t i = start; i < s.recent_memory.size(); ++i) {
            const std::string note = truncateUtf8(s.recent_memory[i], kMaxMemoryNoteLen);
            writeU16(buf, static_cast<uint16_t>(note.size()));
            buf.insert(buf.end(), note.begin(), note.end());
        }
    }
    return buf;
}

bool IdentityStore::deserializeRecord(const uint8_t* data, size_t len, EntityRecord& out) {
    if (!data || len < 20) return false;
    if (std::memcmp(data, kMagic, 4) != 0) return false;
    size_t pos = 4;
    uint32_t version = 0;
    uint64_t seq = 0;
    uint32_t slot_count = 0;
    if (!readU32(data, len, pos, version) || version != kFormatVersion) return false;
    if (!readU64(data, len, pos, seq) || seq == UINT64_MAX) return false;
    if (!readU32(data, len, pos, slot_count) || slot_count > kMaxStoredSlots) return false;

    EntityRecord tmp;
    tmp.last_access_seq = seq;
    tmp.slots.reserve(slot_count);

    for (uint32_t i = 0; i < slot_count; ++i) {
        NpcMemory m;
        uint32_t flags = 0;
        uint32_t order_raw = 0;
        uint16_t room_len = 0;
        uint8_t note_count = 0;
        if (!readU32(data, len, pos, m.slot_idx)) return false;
        if (!readU32(data, len, pos, flags)) return false;
        if (!readU32(data, len, pos, m.visit_count)) return false;
        if (!readU32(data, len, pos, order_raw) || order_raw > 2u) return false;
        if (!readU16(data, len, pos, room_len) || room_len > kMaxOrderRoomLen) return false;
        if (pos + room_len > len) return false;
        m.met = (flags & 1u) != 0;
        m.ship_order = static_cast<ShipOrder>(order_raw);
        if (room_len > 0) {
            m.order_room.assign(reinterpret_cast<const char*>(data + pos), room_len);
            pos += room_len;
        }
        if (!readU8(data, len, pos, note_count) || note_count > kMaxStoredNotes) return false;
        for (uint8_t j = 0; j < note_count; ++j) {
            uint16_t nlen = 0;
            if (!readU16(data, len, pos, nlen) || nlen > kMaxMemoryNoteLen) return false;
            if (pos + nlen > len) return false;
            if (m.recent_memory.size() < kMaxRecentMemory) {
                m.recent_memory.emplace_back(reinterpret_cast<const char*>(data + pos), nlen);
            } else {
                m.recent_memory.erase(m.recent_memory.begin());
                m.recent_memory.emplace_back(reinterpret_cast<const char*>(data + pos), nlen);
            }
            pos += nlen;
        }
        tmp.slots.push_back(std::move(m));
    }
    if (pos != len) return false;
    out = std::move(tmp);
    return true;
}

void IdentityStore::evictFor(const std::string& keep_key, uint64_t incoming_bytes) {
    auto cur_it = m_index.find(keep_key);
    const bool already_stored = (cur_it != m_index.end() && cur_it->second.in_store);
    const uint64_t old_bytes = already_stored ? cur_it->second.size_bytes : 0ull;

    while ((!already_stored && m_storedKeyCount >= kMaxKeys) ||
           (m_totalBytes - old_bytes + incoming_bytes > kMaxTotalBytes)) {
        std::string victim_key;
        uint64_t victim_seq = UINT64_MAX;
        for (const auto& kv : m_index) {
            if (!kv.second.in_store || kv.first == keep_key) continue;
            if (kv.second.last_access_seq < victim_seq ||
                (kv.second.last_access_seq == victim_seq && (victim_key.empty() || kv.first < victim_key))) {
                victim_seq = kv.second.last_access_seq;
                victim_key = kv.first;
            }
        }
        if (victim_key.empty()) break;

        osm_store_del(victim_key.c_str());
        const uint64_t freed = m_index[victim_key].size_bytes;
        if (m_totalBytes >= freed) m_totalBytes -= freed;
        else m_totalBytes = 0;
        if (m_storedKeyCount > 0) --m_storedKeyCount;
        m_index.erase(victim_key);
        m_records.erase(victim_key);
    }
}

bool IdentityStore::flush() {
    ensureIndexLoaded();

    // Sort dirty records oldest-first so newer entries naturally displace older ones on LRU overflow.
    std::vector<std::pair<uint64_t, std::string>> dirty;
    for (const auto& kv : m_records) {
        if (kv.second.dirty) {
            dirty.emplace_back(kv.second.last_access_seq, kv.first);
        }
    }
    std::sort(dirty.begin(), dirty.end());

    bool ok = true;
    for (const auto& item : dirty) {
        auto rec_it = m_records.find(item.second);
        if (rec_it == m_records.end() || !rec_it->second.dirty) continue;

        EntityRecord& rec = rec_it->second;

        // Normalize truncated fields and compute exact encoded size in O(N) before serializing once.
        size_t est_size = 20u; // magic(4) + version(4) + seq(8) + slot_count(4)
        for (auto& s : rec.slots) {
            if (s.order_room.size() > kMaxOrderRoomLen) {
                s.order_room = truncateUtf8(s.order_room, kMaxOrderRoomLen);
            }
            if (s.recent_memory.size() > kMaxRecentMemory) {
                s.recent_memory.erase(
                    s.recent_memory.begin(),
                    s.recent_memory.begin() + static_cast<std::ptrdiff_t>(s.recent_memory.size() - kMaxRecentMemory));
            }
            est_size += 19u + s.order_room.size();
            for (auto& note : s.recent_memory) {
                if (note.size() > kMaxMemoryNoteLen) {
                    note = truncateUtf8(note, kMaxMemoryNoteLen);
                }
                est_size += 2u + note.size();
            }
        }

        // Compact single entity gracefully if it exceeds the 512 KB per-key limit.
        // Drain oldest notes round-robin across slots first, then drop oldest slots.
        bool draining_notes = true;
        while (est_size > kMaxValueBytes) {
            if (draining_notes) {
                bool drained_any = false;
                for (auto& s : rec.slots) {
                    if (est_size <= kMaxValueBytes) break;
                    if (!s.recent_memory.empty()) {
                        est_size -= 2u + s.recent_memory.front().size();
                        s.recent_memory.erase(s.recent_memory.begin());
                        drained_any = true;
                    }
                }
                if (!drained_any) draining_notes = false;
            } else {
                if (rec.slots.empty()) break;
                const auto& front = rec.slots.front();
                size_t slot_bytes = 19u + front.order_room.size();
                for (const auto& note : front.recent_memory) {
                    slot_bytes += 2u + note.size();
                }
                est_size -= slot_bytes;
                rec.slots.erase(rec.slots.begin());
            }
        }

        std::vector<uint8_t> bytes = serializeRecord(rec);
        if (bytes.size() > kMaxValueBytes) {
            ok = false;
            continue;
        }

        evictFor(item.second, bytes.size());

        // Re-check iterator in case eviction touched unrelated entries.
        rec_it = m_records.find(item.second);
        if (rec_it == m_records.end()) continue;

        if (osm_store_set(item.second.c_str(), bytes.data(), static_cast<uint32_t>(bytes.size())) == 1u) {
            auto idx_it = m_index.find(item.second);
            if (idx_it != m_index.end()) {
                if (idx_it->second.in_store) {
                    if (m_totalBytes >= idx_it->second.size_bytes) m_totalBytes -= idx_it->second.size_bytes;
                    else m_totalBytes = 0;
                } else {
                    idx_it->second.in_store = true;
                    ++m_storedKeyCount;
                }
                idx_it->second.size_bytes = bytes.size();
                idx_it->second.last_access_seq = rec_it->second.last_access_seq;
            } else {
                IndexEntry e;
                e.size_bytes = bytes.size();
                e.last_access_seq = rec_it->second.last_access_seq;
                e.in_store = true;
                m_index[item.second] = e;
                ++m_storedKeyCount;
            }
            m_totalBytes += bytes.size();
            rec_it->second.dirty = false;
        } else {
            ok = false;
        }
    }
    return ok;
}

uint32_t IdentityStore::trackedKeyCount() const {
    return m_storedKeyCount;
}

} // namespace npc

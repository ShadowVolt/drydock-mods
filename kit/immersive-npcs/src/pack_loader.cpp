// SPDX-License-Identifier: MIT
#include "pack_loader.h"

#include "osm.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace npc {

namespace {

constexpr uint32_t kPackListStride = 64u;
constexpr uint32_t kMaxArrayItems = 64u;
constexpr int kMaxJsonDepth = 32;

const char* const kOutfitKeys[5] = {
    "civilian", "uniform", "vacsuit", "armor", "workwear"
};

const char* const kBuiltinOutfitFiles[5] = {
    "outfit_civilian.png",
    "outfit_uniform.png",
    "",
    "",
    "outfit_workwear.png"
};

const char* const kBuiltinMaskFiles[5] = {
    "outfit_civilian_mask.png",
    "outfit_uniform_mask.png",
    "",
    "",
    "outfit_workwear_mask.png"
};

struct ClipDefault {
    const char* key;
    const char* file;
};

const ClipDefault kBuiltinClips[14] = {
    { "idle", "anim_idle.osma" },
    { "walk", "anim_walk.osma" },
    { "run", "anim_run.osma" },
    { "sit", "anim_sit.osma" },
    { "sit_eat", "anim_sit_eat.osma" },
    { "work_console", "anim_work_console.osma" },
    { "work_kneel", "anim_work_kneel.osma" },
    { "talk_gesture", "anim_talk_gesture.osma" },
    { "talk_nod", "anim_talk_nod.osma" },
    { "salute", "anim_salute.osma" },
    { "brace", "anim_brace.osma" },
    { "sleep", "anim_sleep.osma" },
    { "carry", "anim_carry.osma" },
    { "cower", "anim_cower.osma" }
};

const char* const kBuiltinProps[4] = {
    "prop_datapad.osmm",
    "prop_mug.osmm",
    "prop_wrench.osmm",
    "prop_crate.osmm"
};

const char* const kBuiltinPropTextures[4] = {
    "prop_datapad.png",
    "prop_mug.png",
    "prop_wrench.png",
    "prop_crate.png"
};

const char* const kBuiltinAudio[8] = {
    "audio_murmur_ship.wav",
    "audio_murmur_cantina.wav",
    "audio_murmur_plaza.wav",
    "audio_chatter_a.wav",
    "audio_chatter_b.wav",
    "audio_chatter_c.wav",
    "audio_step_metal.wav",
    "audio_step_stone.wav"
};

void safeLog(const std::string& msg) {
#if defined(__wasm__)
    osm_log(msg.c_str());
#else
    if (osm_host && osm_host->log) {
        osm_log(msg.c_str());
    }
#endif
}

size_t utf8CodePointCount(const std::string& s) {
    size_t count = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0u) != 0x80u) ++count;
    }
    return count;
}

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

void appendUnique(std::vector<std::string>& dst, const std::string& val) {
    if (val.empty()) return;
    if (std::find(dst.begin(), dst.end(), val) == dst.end()) {
        dst.push_back(val);
    }
}

// ---------------------------------------------------------------- Clean-room strict JSON parser

enum class JsonType : uint8_t {
    Null,
    Bool,
    Number,
    String,
    Array,
    Object
};

struct JsonValue {
    JsonType type = JsonType::Null;
    bool bool_val = false;
    bool is_int = false;
    int64_t int_val = 0;
    double num_val = 0.0;
    std::string str_val;
    std::vector<JsonValue> arr_val;
    std::vector<std::pair<std::string, JsonValue>> obj_val;

    const JsonValue* find(const char* key) const {
        if (type != JsonType::Object) return nullptr;
        for (const auto& kv : obj_val) {
            if (kv.first == key) return &kv.second;
        }
        return nullptr;
    }
};

class JsonParser {
public:
    JsonParser(const char* data, size_t len) : m_data(data), m_len(len) {}

    bool parse(JsonValue& out) {
        skipWs();
        if (!parseValue(out, 0)) return false;
        skipWs();
        return m_pos == m_len;
    }

private:
    void skipWs() {
        while (m_pos < m_len) {
            const char c = m_data[m_pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++m_pos;
            } else {
                break;
            }
        }
    }

    bool consume(char expected) {
        if (m_pos < m_len && m_data[m_pos] == expected) {
            ++m_pos;
            return true;
        }
        return false;
    }

    bool matchLiteral(const char* lit) {
        const size_t n = std::strlen(lit);
        if (m_pos + n > m_len) return false;
        if (std::memcmp(m_data + m_pos, lit, n) != 0) return false;
        m_pos += n;
        return true;
    }

    bool parseHex4(uint32_t& out) {
        if (m_pos + 4 > m_len) return false;
        uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = m_data[m_pos++];
            val <<= 4;
            if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') val |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        out = val;
        return true;
    }

    bool parseString(std::string& out) {
        if (!consume('"')) return false;
        out.clear();
        while (m_pos < m_len) {
            const unsigned char c = static_cast<unsigned char>(m_data[m_pos++]);
            if (c == '"') return true;
            if (c < 0x20u) return false; // unescaped control char
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (m_pos >= m_len) return false;
            const char esc = m_data[m_pos++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!parseHex4(cp)) return false;
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (m_pos + 2 > m_len || m_data[m_pos] != '\\' || m_data[m_pos + 1] != 'u') {
                            return false;
                        }
                        m_pos += 2;
                        uint32_t low = 0;
                        if (!parseHex4(low) || low < 0xDC00u || low > 0xDFFFu) return false;
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        return false;
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default:
                    return false;
            }
        }
        return false;
    }

    bool parseNumber(JsonValue& out) {
        const size_t start = m_pos;
        if (m_pos < m_len && m_data[m_pos] == '-') ++m_pos;
        if (m_pos >= m_len) return false;

        if (m_data[m_pos] == '0') {
            ++m_pos;
        } else if (m_data[m_pos] >= '1' && m_data[m_pos] <= '9') {
            while (m_pos < m_len && m_data[m_pos] >= '0' && m_data[m_pos] <= '9') ++m_pos;
        } else {
            return false;
        }

        bool is_int = true;
        if (m_pos < m_len && m_data[m_pos] == '.') {
            is_int = false;
            ++m_pos;
            if (m_pos >= m_len || m_data[m_pos] < '0' || m_data[m_pos] > '9') return false;
            while (m_pos < m_len && m_data[m_pos] >= '0' && m_data[m_pos] <= '9') ++m_pos;
        }
        if (m_pos < m_len && (m_data[m_pos] == 'e' || m_data[m_pos] == 'E')) {
            is_int = false;
            ++m_pos;
            if (m_pos < m_len && (m_data[m_pos] == '+' || m_data[m_pos] == '-')) ++m_pos;
            if (m_pos >= m_len || m_data[m_pos] < '0' || m_data[m_pos] > '9') return false;
            while (m_pos < m_len && m_data[m_pos] >= '0' && m_data[m_pos] <= '9') ++m_pos;
        }

        const std::string token(m_data + start, m_pos - start);
        char* endp = nullptr;
        out.type = JsonType::Number;
        if (is_int) {
            const long long iv = std::strtoll(token.c_str(), &endp, 10);
            if (endp == token.c_str() + token.size()) {
                out.is_int = true;
                out.int_val = static_cast<int64_t>(iv);
                out.num_val = static_cast<double>(iv);
                return true;
            }
        }
        const double dv = std::strtod(token.c_str(), &endp);
        if (endp != token.c_str() + token.size() || !std::isfinite(dv)) return false;
        out.is_int = false;
        out.num_val = dv;
        return true;
    }

    bool parseArray(JsonValue& out, int depth) {
        if (!consume('[')) return false;
        out.type = JsonType::Array;
        skipWs();
        if (consume(']')) return true;
        for (;;) {
            JsonValue elem;
            skipWs();
            if (!parseValue(elem, depth + 1)) return false;
            out.arr_val.push_back(std::move(elem));
            skipWs();
            if (consume(']')) return true;
            if (!consume(',')) return false;
        }
    }

    bool parseObject(JsonValue& out, int depth) {
        if (!consume('{')) return false;
        out.type = JsonType::Object;
        skipWs();
        if (consume('}')) return true;
        for (;;) {
            skipWs();
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (!consume(':')) return false;
            skipWs();
            JsonValue val;
            if (!parseValue(val, depth + 1)) return false;
            for (const auto& existing : out.obj_val) {
                if (existing.first == key) return false; // reject duplicate object keys
            }
            out.obj_val.emplace_back(std::move(key), std::move(val));
            skipWs();
            if (consume('}')) return true;
            if (!consume(',')) return false;
        }
    }

    bool parseValue(JsonValue& out, int depth) {
        if (depth > kMaxJsonDepth || m_pos >= m_len) return false;
        const char c = m_data[m_pos];
        if (c == '{') return parseObject(out, depth);
        if (c == '[') return parseArray(out, depth);
        if (c == '"') {
            out.type = JsonType::String;
            return parseString(out.str_val);
        }
        if (c == 't') {
            if (!matchLiteral("true")) return false;
            out.type = JsonType::Bool;
            out.bool_val = true;
            return true;
        }
        if (c == 'f') {
            if (!matchLiteral("false")) return false;
            out.type = JsonType::Bool;
            out.bool_val = false;
            return true;
        }
        if (c == 'n') {
            if (!matchLiteral("null")) return false;
            out.type = JsonType::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parseNumber(out);
        }
        return false;
    }

    const char* m_data;
    size_t m_len;
    size_t m_pos = 0;
};

bool readStringArray(const JsonValue& val, size_t min_len, size_t max_len, bool require_safe_file,
                     std::vector<std::string>& out, bool (*safe_fn)(const std::string&)) {
    if (val.type != JsonType::Array || val.arr_val.size() > kMaxArrayItems) return false;
    out.clear();
    out.reserve(val.arr_val.size());
    for (const auto& elem : val.arr_val) {
        if (elem.type != JsonType::String) return false;
        const size_t cp_len = utf8CodePointCount(elem.str_val);
        if (cp_len < min_len || cp_len > max_len) return false;
        if (require_safe_file && !safe_fn(elem.str_val)) return false;
        out.push_back(elem.str_val);
    }
    return true;
}

bool readDigits(const std::string& s, size_t& pos) {
    if (pos >= s.size() || s[pos] < '0' || s[pos] > '9') return false;
    if (s[pos] == '0') {
        ++pos;
        return pos == s.size() || s[pos] < '0' || s[pos] > '9';
    }
    while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') ++pos;
    return true;
}

size_t boundedStrLen(const char* s, size_t max_len) {
    size_t len = 0;
    while (len < max_len && s[len] != '\0') ++len;
    return len;
}

} // namespace

PackLoader::PackLoader() {
    loadDefaults();
}

bool PackLoader::isSafeFlatFileName(const std::string& file) {
    if (file.empty() || file.size() > 100u) return false;
    if (file.find('\0') != std::string::npos ||
        file.find('/') != std::string::npos ||
        file.find('\\') != std::string::npos ||
        file.find("..") != std::string::npos) {
        return false;
    }
    const char f = file[0];
    const bool first_ok = (f >= 'A' && f <= 'Z') || (f >= 'a' && f <= 'z') ||
                          (f >= '0' && f <= '9') || f == '_';
    if (!first_ok) return false;
    for (char c : file) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool PackLoader::isValidSemver(const std::string& ver) {
    size_t pos = 0;
    if (!readDigits(ver, pos)) return false;
    if (pos >= ver.size() || ver[pos++] != '.') return false;
    if (!readDigits(ver, pos)) return false;
    if (pos >= ver.size() || ver[pos++] != '.') return false;
    if (!readDigits(ver, pos)) return false;
    return pos == ver.size();
}

bool PackLoader::isValidPackId(const std::string& id) {
    if (id.size() < 2u || id.size() > 40u) return false;
    if (id[0] < 'a' || id[0] > 'z') return false;
    for (char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool PackLoader::isValidClipKey(const std::string& key) {
    if (key.empty() || key.size() > 32u) return false;
    if (key[0] < 'a' || key[0] > 'z') return false;
    for (char c : key) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return true;
}

void PackLoader::loadDefaults() {
    m_builtinAssets.clear();
    m_builtinAssets.reserve(39);

    for (int i = 0; i < 5; ++i) {
        if (kBuiltinOutfitFiles[i][0] != '\0') {
            m_outfits[i] = { kBuiltinPackId, kBuiltinOutfitFiles[i] };
            m_builtinAssets.emplace_back(kBuiltinOutfitFiles[i]);
        } else {
            m_outfits[i] = {};
        }
        if (kBuiltinMaskFiles[i][0] != '\0') {
            m_outfitMasks[i] = { kBuiltinPackId, kBuiltinMaskFiles[i] };
        } else {
            m_outfitMasks[i] = {};
        }
    }
    for (int i = 0; i < 5; ++i) {
        if (kBuiltinMaskFiles[i][0] != '\0') {
            m_builtinAssets.emplace_back(kBuiltinMaskFiles[i]);
        }
    }

    m_clips.clear();
    for (int i = 0; i < 14; ++i) {
        m_clips[kBuiltinClips[i].key] = { kBuiltinPackId, kBuiltinClips[i].file };
        m_builtinAssets.emplace_back(kBuiltinClips[i].file);
    }

    m_props.clear();
    for (int i = 0; i < 4; ++i) {
        m_props.push_back({ kBuiltinPackId, kBuiltinProps[i] });
        m_builtinAssets.emplace_back(kBuiltinProps[i]);
        m_builtinAssets.emplace_back(kBuiltinPropTextures[i]);
    }

    m_rigs.clear();
    m_rigs.push_back({ kBuiltinPackId, "rig_service_droid.osmm" });
    m_builtinAssets.emplace_back("rig_service_droid.osmm");
    m_builtinAssets.emplace_back("rig_service_droid.png");

    m_audio.clear();
    for (int i = 0; i < 8; ++i) {
        m_audio.push_back({ kBuiltinPackId, kBuiltinAudio[i] });
        m_builtinAssets.emplace_back(kBuiltinAudio[i]);
    }

    m_retarget = { kBuiltinPackId, "retarget.json" };
    m_builtinAssets.emplace_back("retarget.json");

    m_species = { "human" };
    m_cultures = { "standard" };
    m_namePool = {
        "Aria Vance", "Bram Kessler", "Cael Solis", "Dena Ward",
        "Eren Novak", "Faye Lorne", "Garr Paxton", "Hana Reeves",
        "Ivar Mercer", "Juno Gale", "Kael Thorn", "Lina Avery",
        "Milo Darrow", "Nora Halcyon", "Orin Oakhart", "Pria Quill",
        "Quin Barrow", "Rhea Fletcher", "Soren Corvus", "Tala Evren"
    };

    m_dialogue.clear();
    m_dialogue["greeting"] = {
        "Quiet shift so far.",
        "Good to see you on deck.",
        "All stations holding steady."
    };
    m_dialogue["status_ok"] = {
        "Systems are green from where I stand.",
        "No faults reported in this section."
    };
    m_dialogue["status_alert"] = {
        "Brace! We have active alert conditions!",
        "Keep clear of open hatches and stay ready."
    };
    m_dialogue["directions"] = {
        "Main corridor connects forward decks to engineering aft.",
        "Follow the floor strip toward the nearest lift."
    };
    m_dialogue["chat_chatty"] = {
        "Word travels fast between shifts — I hear the next run pays well.",
        "Always nice having someone to talk to besides the consoles."
    };
    m_dialogue["chat_stoic"] = {
        "Just doing my job.",
        "Duty first."
    };
    m_dialogue["chat_nervous"] = {
        "Hope the hull seals stay tight on this leg.",
        "Did you hear that rattle in the bulkhead?"
    };
    m_dialogue["chat_methodical"] = {
        "Checklist is 94 percent complete. Next inspection in ten minutes.",
        "Everything runs smoothly when you keep to the schedule."
    };
    m_dialogue["chat_cheerful"] = {
        "Best view in the sector right out that port.",
        "Not a bad cycle to be flying."
    };

    m_loadedPacks = 0;
    m_skippedPacks = 0;
}

bool PackLoader::parsePackManifest(const std::string& pack_id, const char* data, size_t len, ParsedPack& out) {
    JsonValue root;
    JsonParser parser(data, len);
    if (!parser.parse(root) || root.type != JsonType::Object) return false;

    const JsonValue* v_id = root.find("id");
    const JsonValue* v_name = root.find("name");
    const JsonValue* v_version = root.find("version");
    if (!v_id || v_id->type != JsonType::String || !isValidPackId(v_id->str_val)) return false;
    if (!v_name || v_name->type != JsonType::String) return false;
    const size_t name_len = utf8CodePointCount(v_name->str_val);
    if (name_len < 1 || name_len > 60) return false;
    if (!v_version || v_version->type != JsonType::String || !isValidSemver(v_version->str_val)) return false;

    ParsedPack parsed;
    parsed.pack_id = pack_id;

    for (const auto& kv : root.obj_val) {
        const std::string& key = kv.first;
        const JsonValue& val = kv.second;
        if (key == "id" || key == "name" || key == "version") {
            continue;
        } else if (key == "priority") {
            if (val.type != JsonType::Number || !val.is_int || val.int_val < -1000 || val.int_val > 1000) {
                return false;
            }
            parsed.priority = static_cast<int32_t>(val.int_val);
        } else if (key == "merge_mode") {
            if (val.type != JsonType::String) return false;
            if (val.str_val == "append") parsed.merge_mode = MergeMode::Append;
            else if (val.str_val == "override") parsed.merge_mode = MergeMode::Override;
            else return false;
        } else if (key == "species") {
            if (!readStringArray(val, 1, 64, false, parsed.species, isSafeFlatFileName)) return false;
        } else if (key == "cultures") {
            if (!readStringArray(val, 1, 64, false, parsed.cultures, isSafeFlatFileName)) return false;
        } else if (key == "dialogue_files") {
            if (!readStringArray(val, 1, 100, true, parsed.dialogue_files, isSafeFlatFileName)) return false;
        } else if (key == "name_pools") {
            if (!readStringArray(val, 1, 100, true, parsed.name_pools, isSafeFlatFileName)) return false;
        } else if (key == "rigs") {
            if (!readStringArray(val, 1, 100, true, parsed.rigs, isSafeFlatFileName)) return false;
        } else if (key == "props") {
            if (!readStringArray(val, 1, 100, true, parsed.props, isSafeFlatFileName)) return false;
        } else if (key == "audio") {
            if (!readStringArray(val, 1, 100, true, parsed.audio, isSafeFlatFileName)) return false;
        } else if (key == "outfits") {
            if (val.type != JsonType::Object) return false;
            for (const auto& ov : val.obj_val) {
                int slot = -1;
                for (int i = 0; i < 5; ++i) {
                    if (ov.first == kOutfitKeys[i]) {
                        slot = i;
                        break;
                    }
                }
                if (slot < 0 || ov.second.type != JsonType::String || !isSafeFlatFileName(ov.second.str_val)) {
                    return false;
                }
                parsed.has_outfit[slot] = true;
                parsed.outfits[slot] = { ov.first, ov.second.str_val };
            }
        } else if (key == "clips") {
            if (val.type != JsonType::Object || val.obj_val.size() > kMaxArrayItems) return false;
            for (const auto& cv : val.obj_val) {
                if (!isValidClipKey(cv.first) || cv.second.type != JsonType::String || !isSafeFlatFileName(cv.second.str_val)) {
                    return false;
                }
                parsed.clips.emplace_back(cv.first, cv.second.str_val);
            }
        } else {
            return false; // additionalProperties: false per api/npc.schema.json
        }
    }

    out = std::move(parsed);
    return true;
}

void PackLoader::applyNamePoolFile(const ParsedPack& pack, const std::string& file,
                                   std::vector<uint8_t>& scratch, bool& replaced_names) {
    const uint32_t got = osm_pack_file(pack.pack_id.c_str(), file.c_str(), scratch.data(),
                                       static_cast<uint32_t>(scratch.size()));
    if (got == 0 || got > scratch.size()) {
        safeLog("npc pack '" + pack.pack_id + "': missing or oversized name pool '" + file + "'");
        return;
    }

    JsonValue root;
    JsonParser parser(reinterpret_cast<const char*>(scratch.data()), got);
    if (!parser.parse(root)) {
        safeLog("npc pack '" + pack.pack_id + "': malformed JSON in name pool '" + file + "'");
        return;
    }

    std::vector<std::string> collected;
    const auto collectArray = [&](const JsonValue& arr) {
        if (arr.type != JsonType::Array) return;
        for (const auto& item : arr.arr_val) {
            if (item.type == JsonType::String && !item.str_val.empty()) {
                collected.push_back(item.str_val);
            }
        }
    };

    if (root.type == JsonType::Array) {
        collectArray(root);
    } else if (root.type == JsonType::Object) {
        if (const JsonValue* names = root.find("names")) collectArray(*names);
        if (const JsonValue* pools = root.find("pools")) {
            if (pools->type == JsonType::Object) {
                for (const auto& kv : pools->obj_val) collectArray(kv.second);
            }
        }
    } else {
        safeLog("npc pack '" + pack.pack_id + "': invalid root type in name pool '" + file + "'");
        return;
    }

    if (collected.empty()) return;
    if (pack.merge_mode == MergeMode::Override && !replaced_names) {
        m_namePool.clear();
        replaced_names = true;
    }
    for (const auto& n : collected) {
        appendUnique(m_namePool, n);
    }
}

void PackLoader::applyDialogueFile(const ParsedPack& pack, const std::string& file,
                                   std::vector<uint8_t>& scratch,
                                   std::unordered_map<std::string, bool>& replaced_topics) {
    const uint32_t got = osm_pack_file(pack.pack_id.c_str(), file.c_str(), scratch.data(),
                                       static_cast<uint32_t>(scratch.size()));
    if (got == 0 || got > scratch.size()) {
        safeLog("npc pack '" + pack.pack_id + "': missing or oversized dialogue file '" + file + "'");
        return;
    }

    JsonValue root;
    JsonParser parser(reinterpret_cast<const char*>(scratch.data()), got);
    if (!parser.parse(root) || root.type != JsonType::Object) {
        safeLog("npc pack '" + pack.pack_id + "': malformed JSON in dialogue file '" + file + "'");
        return;
    }

    const JsonValue* table = &root;
    if (const JsonValue* lines = root.find("lines")) {
        if (lines->type == JsonType::Object) table = lines;
    }

    for (const auto& kv : table->obj_val) {
        if (kv.second.type != JsonType::Array) continue;
        std::vector<std::string> valid_lines;
        for (const auto& elem : kv.second.arr_val) {
            if (elem.type == JsonType::String && !elem.str_val.empty()) {
                valid_lines.push_back(elem.str_val);
            }
        }
        if (valid_lines.empty()) continue;

        auto& dst = m_dialogue[kv.first];
        if (pack.merge_mode == MergeMode::Override && !replaced_topics[kv.first]) {
            dst.clear();
            replaced_topics[kv.first] = true;
        }
        for (const auto& line : valid_lines) {
            dst.push_back(line);
        }
    }
}

void PackLoader::applyPack(const ParsedPack& pack, std::vector<uint8_t>& scratch) {
    if (!pack.species.empty()) {
        if (pack.merge_mode == MergeMode::Override) m_species.clear();
        for (const auto& s : pack.species) appendUnique(m_species, s);
    }
    if (!pack.cultures.empty()) {
        if (pack.merge_mode == MergeMode::Override) m_cultures.clear();
        for (const auto& c : pack.cultures) appendUnique(m_cultures, c);
    }
    for (int i = 0; i < 5; ++i) {
        if (pack.has_outfit[i]) {
            m_outfits[i] = { pack.pack_id, pack.outfits[i].second };
        }
    }
    for (const auto& clip : pack.clips) {
        m_clips[clip.first] = { pack.pack_id, clip.second };
    }
    if (!pack.props.empty()) {
        if (pack.merge_mode == MergeMode::Override) m_props.clear();
        for (const auto& p : pack.props) m_props.push_back({ pack.pack_id, p });
    }
    if (!pack.rigs.empty()) {
        if (pack.merge_mode == MergeMode::Override) m_rigs.clear();
        for (const auto& r : pack.rigs) m_rigs.push_back({ pack.pack_id, r });
    }
    if (!pack.audio.empty()) {
        if (pack.merge_mode == MergeMode::Override) m_audio.clear();
        for (const auto& a : pack.audio) m_audio.push_back({ pack.pack_id, a });
    }

    bool replaced_names = false;
    for (const auto& f : pack.name_pools) {
        applyNamePoolFile(pack, f, scratch, replaced_names);
    }
    std::unordered_map<std::string, bool> replaced_topics;
    for (const auto& f : pack.dialogue_files) {
        applyDialogueFile(pack, f, scratch, replaced_topics);
    }
}

void PackLoader::loadAll() {
    loadDefaults();

    std::vector<char> ids_buf(static_cast<size_t>(kMaxPacks) * kPackListStride, 0);
    const uint32_t listed = osm_pack_list("npc", ids_buf.data(), kPackListStride, kMaxPacks);
    const uint32_t count = std::min<uint32_t>(listed, kMaxPacks);
    if (count == 0) return;

    std::vector<uint8_t> manifest_buf(kMaxPackJsonBytes);
    std::vector<ParsedPack> valid;
    valid.reserve(count);

    for (uint32_t i = 0; i < count; ++i) {
        const char* raw_id = ids_buf.data() + static_cast<size_t>(i) * kPackListStride;
        const size_t id_len = boundedStrLen(raw_id, kPackListStride - 1u);
        if (id_len == 0) continue;
        const std::string pack_id(raw_id, id_len);

        const uint32_t got = osm_pack_file(pack_id.c_str(), "npc-pack.json",
                                           manifest_buf.data(), kMaxPackJsonBytes);
        if (got == 0 || got > kMaxPackJsonBytes) {
            safeLog("npc pack '" + pack_id + "': missing or oversized npc-pack.json; skipped");
            ++m_skippedPacks;
            continue;
        }

        ParsedPack parsed;
        if (!parsePackManifest(pack_id, reinterpret_cast<const char*>(manifest_buf.data()), got, parsed)) {
            safeLog("npc pack '" + pack_id + "': invalid npc-pack.json; skipped");
            ++m_skippedPacks;
            continue;
        }
        valid.push_back(std::move(parsed));
    }

    // Layer from lowest priority to highest; tie-break alphabetically by pack_id.
    std::sort(valid.begin(), valid.end(), [](const ParsedPack& a, const ParsedPack& b) {
        if (a.priority != b.priority) return a.priority < b.priority;
        return a.pack_id < b.pack_id;
    });

    if (valid.empty()) return;
    std::vector<uint8_t> scratch(kMaxDataFileBytes);
    for (const auto& pack : valid) {
        applyPack(pack, scratch);
        ++m_loadedPacks;
    }
}

AssetRef PackLoader::outfitAsset(uint32_t outfit_kind) const {
    if (outfit_kind > 4u) return m_outfits[0];
    return m_outfits[outfit_kind];
}

AssetRef PackLoader::outfitMaskAsset(uint32_t outfit_kind) const {
    if (outfit_kind > 4u) return m_outfitMasks[0];
    return m_outfitMasks[outfit_kind];
}

AssetRef PackLoader::clipAsset(const std::string& clip_key) const {
    auto it = m_clips.find(clip_key);
    if (it != m_clips.end()) return it->second;
    auto fallback = m_clips.find("idle");
    if (fallback != m_clips.end()) return fallback->second;
    return { kBuiltinPackId, "anim_idle.osma" };
}

std::vector<std::string> PackLoader::dialogueLines(const std::string& topic) const {
    auto it = m_dialogue.find(topic);
    if (it != m_dialogue.end()) return it->second;
    return {};
}

} // namespace npc

// SPDX-License-Identifier: MIT
// Built-in asset registry and priority-layered "npc" expansion pack loader (OSM API 1.3).
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace npc {

struct AssetRef {
    std::string pack_id;
    std::string file;
};

class PackLoader {
public:
    static constexpr const char* kBuiltinPackId = "immersive-npcs";
    static constexpr uint32_t kMaxPacks = 64u;
    static constexpr uint32_t kMaxPackJsonBytes = 262144u;    // 256 KB manifest
    static constexpr uint32_t kMaxDataFileBytes = 4194304u;   // 4 MB flat-pack cap

    PackLoader();

    // Resets to built-in defaults (all 39 frozen flat runtime filenames, starter names & dialogue).
    void loadDefaults();

    // Loads built-in defaults and layers all enabled "npc" packs sorted by (priority ASC, id ASC).
    // Malformed pack metadata or data files are logged and skipped without crashing.
    void loadAll();

    // Exact frozen 39 flat runtime filenames bundled with kit/immersive-npcs.
    const std::vector<std::string>& builtinAssetList() const { return m_builtinAssets; }

    AssetRef outfitAsset(uint32_t outfit_kind) const;
    AssetRef outfitMaskAsset(uint32_t outfit_kind) const;
    AssetRef clipAsset(const std::string& clip_key) const;
    AssetRef retargetAsset() const { return m_retarget; }

    const std::vector<std::string>& namePool() const { return m_namePool; }
    const std::vector<std::string>& species() const { return m_species; }
    const std::vector<std::string>& cultures() const { return m_cultures; }
    const std::vector<AssetRef>& props() const { return m_props; }
    const std::vector<AssetRef>& rigs() const { return m_rigs; }
    const std::vector<AssetRef>& audio() const { return m_audio; }
    std::vector<std::string> dialogueLines(const std::string& topic) const;

    uint32_t loadedPackCount() const { return m_loadedPacks; }
    uint32_t skippedPackCount() const { return m_skippedPacks; }

private:
    enum class MergeMode : uint8_t {
        Append = 0,
        Override = 1
    };

    struct ParsedPack {
        std::string pack_id;
        int32_t priority = 0;
        MergeMode merge_mode = MergeMode::Append;
        std::vector<std::string> species;
        std::vector<std::string> cultures;
        std::vector<std::string> dialogue_files;
        std::vector<std::string> name_pools;
        std::pair<std::string, std::string> outfits[5]; // (key, file)
        bool has_outfit[5] = { false, false, false, false, false };
        std::vector<std::pair<std::string, std::string>> clips;
        std::vector<std::string> rigs;
        std::vector<std::string> props;
        std::vector<std::string> audio;
    };

    static bool isSafeFlatFileName(const std::string& file);
    static bool isValidSemver(const std::string& ver);
    static bool isValidPackId(const std::string& id);
    static bool isValidClipKey(const std::string& key);
    static bool parsePackManifest(const std::string& pack_id, const char* data, size_t len, ParsedPack& out);
    void applyPack(const ParsedPack& pack, std::vector<uint8_t>& scratch);
    void applyNamePoolFile(const ParsedPack& pack, const std::string& file, std::vector<uint8_t>& scratch, bool& replaced_names);
    void applyDialogueFile(const ParsedPack& pack, const std::string& file, std::vector<uint8_t>& scratch, std::unordered_map<std::string, bool>& replaced_topics);

    std::vector<std::string> m_builtinAssets;
    AssetRef m_outfits[5];
    AssetRef m_outfitMasks[5];
    AssetRef m_retarget;
    std::unordered_map<std::string, AssetRef> m_clips;
    std::vector<std::string> m_namePool;
    std::vector<std::string> m_species;
    std::vector<std::string> m_cultures;
    std::vector<AssetRef> m_props;
    std::vector<AssetRef> m_rigs;
    std::vector<AssetRef> m_audio;
    std::unordered_map<std::string, std::vector<std::string>> m_dialogue;
    uint32_t m_loadedPacks = 0;
    uint32_t m_skippedPacks = 0;
};

} // namespace npc

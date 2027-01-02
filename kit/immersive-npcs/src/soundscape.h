// SPDX-License-Identifier: MIT
// Spatial ambient murmur beds (OSM_AUDIO_AMBIENT) and capped sparse chatter/footsteps
// (OSM_AUDIO_CHATTER) using frame-unambiguous osm_sound_play_in (OSM API 1.3).
#pragma once

#include "nav_ship.h"
#include "osm.h"

#include <cstdint>
#include <string>
#include <vector>

namespace npc {

class Soundscape {
public:
    static constexpr uint32_t kMaxActiveVoices = 16u;
    static constexpr float kCloakAmbientGain = 0.02f;
    static constexpr float kQuietRoomGainScale = 0.28f;
    static constexpr float kDefaultAmbientGain = 0.24f;
    static constexpr float kDefaultChatterGain = 0.28f;
    static constexpr float kDefaultStepGain = 0.20f;

    static constexpr float kPlazaMoveRestartFt = 80.0f;

    void init(const char* pack_id);
    void setEnabled(bool enabled);
    bool isEnabled() const { return m_enabled; }

    // Ensures the appropriate looped room/cantina/plaza murmur bed is playing with
    // gain attenuated for cloak or quiet rooms.
    void updateAmbientBed(uint32_t frame_kind,
                          uint32_t frame_handle,
                          RoomClass room_class,
                          const float at[3],
                          bool is_cloaked,
                          bool is_quiet_room,
                          bool is_outdoor_plaza);

    // Sparse positional chatter & footsteps (silenced under cloak, quiet rooms, or disabled).
    bool playChatter(uint32_t frame_kind,
                     uint32_t frame_handle,
                     const float at[3],
                     bool is_cloaked,
                     bool is_quiet_room);

    bool playFootstep(uint32_t frame_kind,
                      uint32_t frame_handle,
                      const float at[3],
                      bool is_metal,
                      bool is_cloaked,
                      bool is_quiet_room);

    void stopAmbientBedForFrame(uint32_t frame_kind);
    void stopAllVoices();
    void shutdown();

    uint32_t activeVoiceCount();

private:
    struct VoiceSlot {
        uint32_t voice = 0;
        OsmSound sound = 0;
        bool is_ambient = false;
        uint32_t seq = 0;
        float gain = 0.0f;
        float pitch = 1.0f;
    };

    enum BedKind : uint8_t {
        BedNone = 0,
        BedShip = 1,
        BedCantina = 2,
        BedPlaza = 3
    };

    OsmSound ensureSound(OsmSound& slot, const char* file, uint32_t channel);
    void pruneFinished();
    void evictForNewVoice();
    static BedKind selectBed(RoomClass room_class, bool is_outdoor_plaza);

    std::string m_packId = "immersive-npcs";
    bool m_enabled = true;

    OsmSound m_murmurShip = 0;
    OsmSound m_murmurCantina = 0;
    OsmSound m_murmurPlaza = 0;
    OsmSound m_chatter[3] = { 0, 0, 0 };
    OsmSound m_stepMetal = 0;
    OsmSound m_stepStone = 0;

    BedKind m_activeBed = BedNone;
    uint32_t m_bedFrameKind = 0;
    uint32_t m_bedFrameHandle = 0;
    uint32_t m_bedVoice = 0;
    float m_bedGain = 0.0f;
    float m_bedPos[3] = { 0.0f, 0.0f, 0.0f };
    bool m_hasBedPos = false;

    uint32_t m_nextSeq = 1;
    uint32_t m_chatterCursor = 0;
    std::vector<VoiceSlot> m_voices;
};

} // namespace npc

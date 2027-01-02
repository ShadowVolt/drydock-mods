// SPDX-License-Identifier: MIT
#include "soundscape.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace npc {

namespace {

OsmSound hostSoundLoad(const char* pack_id, const char* file, uint32_t channel) {
#if defined(__wasm__)
    return osm_sound_load(pack_id, file, channel);
#else
    return (osm_host && osm_host->sound_load) ? osm_sound_load(pack_id, file, channel) : 0u;
#endif
}

uint32_t hostSoundPlayIn(OsmSound sound, uint32_t fk, uint32_t fh,
                         const float at[3], float gain, float pitch, uint32_t flags) {
#if defined(__wasm__)
    return osm_sound_play_in(sound, fk, fh, at, gain, pitch, flags);
#else
    return (osm_host && osm_host->sound_play_in) ? osm_sound_play_in(sound, fk, fh, at, gain, pitch, flags) : 0u;
#endif
}

void hostSoundStop(uint32_t voice) {
#if defined(__wasm__)
    osm_sound_stop(voice);
#else
    if (osm_host && osm_host->sound_stop) osm_sound_stop(voice);
#endif
}

void hostSoundSet(uint32_t voice, float gain, float pitch) {
#if defined(__wasm__)
    osm_sound_set(voice, gain, pitch);
#else
    if (osm_host && osm_host->sound_set) osm_sound_set(voice, gain, pitch);
#endif
}

void hostSoundFree(OsmSound sound) {
#if defined(__wasm__)
    osm_sound_free(sound);
#else
    if (osm_host && osm_host->sound_free) osm_sound_free(sound);
#endif
}

int hostSoundPlaying(uint32_t voice) {
#if defined(__wasm__)
    return osm_sound_playing(voice);
#else
    return (osm_host && osm_host->sound_playing) ? osm_sound_playing(voice) : 1;
#endif
}

} // namespace

void Soundscape::init(const char* pack_id) {
    m_packId = (pack_id && pack_id[0] != '\0') ? pack_id : "immersive-npcs";
}

void Soundscape::setEnabled(bool enabled) {
    if (m_enabled == enabled) return;
    m_enabled = enabled;
    if (!m_enabled) {
        stopAllVoices();
    }
}

OsmSound Soundscape::ensureSound(OsmSound& slot, const char* file, uint32_t channel) {
    if (slot == 0u) {
        slot = hostSoundLoad(m_packId.c_str(), file, channel);
    }
    return slot;
}

void Soundscape::pruneFinished() {
    for (size_t i = 0; i < m_voices.size(); ) {
        if (!hostSoundPlaying(m_voices[i].voice)) {
            if (m_voices[i].voice == m_bedVoice) {
                m_bedVoice = 0u;
                m_activeBed = BedNone;
            }
            m_voices.erase(m_voices.begin() + static_cast<ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
}

void Soundscape::evictForNewVoice() {
    while (m_voices.size() >= kMaxActiveVoices) {
        // Prefer evicting the oldest non-ambient voice so room murmur beds remain stable.
        size_t victim = m_voices.size();
        uint32_t best_seq = UINT32_MAX;
        for (size_t i = 0; i < m_voices.size(); ++i) {
            if (!m_voices[i].is_ambient && m_voices[i].seq < best_seq) {
                best_seq = m_voices[i].seq;
                victim = i;
            }
        }
        if (victim == m_voices.size()) {
            best_seq = UINT32_MAX;
            for (size_t i = 0; i < m_voices.size(); ++i) {
                if (m_voices[i].seq < best_seq) {
                    best_seq = m_voices[i].seq;
                    victim = i;
                }
            }
        }
        if (victim == m_voices.size()) break;
        const uint32_t v = m_voices[victim].voice;
        hostSoundStop(v);
        if (v == m_bedVoice) {
            m_bedVoice = 0u;
            m_activeBed = BedNone;
        }
        m_voices.erase(m_voices.begin() + static_cast<ptrdiff_t>(victim));
    }
}

Soundscape::BedKind Soundscape::selectBed(RoomClass room_class, bool is_outdoor_plaza) {
    if (is_outdoor_plaza) return BedPlaza;
    if (room_class == RoomClass::Bar || room_class == RoomClass::Mess || room_class == RoomClass::Lounge) {
        return BedCantina;
    }
    return BedShip;
}

void Soundscape::updateAmbientBed(uint32_t frame_kind,
                                  uint32_t frame_handle,
                                  RoomClass room_class,
                                  const float at[3],
                                  bool is_cloaked,
                                  bool is_quiet_room,
                                  bool is_outdoor_plaza) {
    if (!m_enabled) return;
    pruneFinished();

    const BedKind desired = selectBed(room_class, is_outdoor_plaza);
    const float target_gain = is_cloaked
                                  ? kCloakAmbientGain
                                  : (is_quiet_room ? (kDefaultAmbientGain * kQuietRoomGainScale)
                                                   : kDefaultAmbientGain);

    bool moved_too_far = false;
    if (desired == BedPlaza && at && m_hasBedPos) {
        const float dx = at[0] - m_bedPos[0];
        const float dy = at[1] - m_bedPos[1];
        const float dz = at[2] - m_bedPos[2];
        moved_too_far = (dx * dx + dy * dy + dz * dz) > (kPlazaMoveRestartFt * kPlazaMoveRestartFt);
    }

    if (m_bedVoice != 0u &&
        m_activeBed == desired &&
        m_bedFrameKind == frame_kind &&
        m_bedFrameHandle == frame_handle &&
        !moved_too_far) {
        if (std::fabs(m_bedGain - target_gain) > 0.005f) {
            hostSoundSet(m_bedVoice, target_gain, 1.0f);
            m_bedGain = target_gain;
            for (auto& slot : m_voices) {
                if (slot.voice == m_bedVoice) slot.gain = target_gain;
            }
        }
        return;
    }

    // Stop previous ambient bed before starting the new one.
    if (m_bedVoice != 0u) {
        hostSoundStop(m_bedVoice);
        for (size_t i = 0; i < m_voices.size(); ++i) {
            if (m_voices[i].voice == m_bedVoice) {
                m_voices.erase(m_voices.begin() + static_cast<ptrdiff_t>(i));
                break;
            }
        }
        m_bedVoice = 0u;
        m_activeBed = BedNone;
    }

    OsmSound snd = 0u;
    if (desired == BedPlaza) {
        snd = ensureSound(m_murmurPlaza, "audio_murmur_plaza.wav", OSM_AUDIO_AMBIENT);
    } else if (desired == BedCantina) {
        snd = ensureSound(m_murmurCantina, "audio_murmur_cantina.wav", OSM_AUDIO_AMBIENT);
    } else {
        snd = ensureSound(m_murmurShip, "audio_murmur_ship.wav", OSM_AUDIO_AMBIENT);
    }
    if (snd == 0u) return;

    evictForNewVoice();
    // Ship and cantina beds play non-positional (at == nullptr) so they stay even across a large ship;
    // outdoor plaza beds stay positional near the crowd and restart when the listener moves > 80 ft.
    const float* play_at = (desired == BedPlaza) ? at : nullptr;
    const uint32_t voice = hostSoundPlayIn(snd, frame_kind, frame_handle, play_at, target_gain, 1.0f, 1u);
    if (voice == 0u) return;

    m_bedVoice = voice;
    m_activeBed = desired;
    m_bedFrameKind = frame_kind;
    m_bedFrameHandle = frame_handle;
    m_bedGain = target_gain;
    if (play_at) {
        m_bedPos[0] = play_at[0];
        m_bedPos[1] = play_at[1];
        m_bedPos[2] = play_at[2];
        m_hasBedPos = true;
    } else {
        m_hasBedPos = false;
    }
    m_voices.push_back({ voice, snd, true, m_nextSeq++, target_gain, 1.0f });
}

bool Soundscape::playChatter(uint32_t frame_kind,
                             uint32_t frame_handle,
                             const float at[3],
                             bool is_cloaked,
                             bool is_quiet_room) {
    if (!m_enabled || is_cloaked || is_quiet_room) return false;
    pruneFinished();

    static constexpr const char* kChatterFiles[3] = {
        "audio_chatter_a.wav",
        "audio_chatter_b.wav",
        "audio_chatter_c.wav"
    };
    const uint32_t idx = m_chatterCursor % 3u;
    ++m_chatterCursor;
    const OsmSound snd = ensureSound(m_chatter[idx], kChatterFiles[idx], OSM_AUDIO_CHATTER);
    if (snd == 0u) return false;

    evictForNewVoice();
    static constexpr float kZero[3] = { 0.0f, 0.0f, 0.0f };
    const float pitch = 0.94f + 0.06f * static_cast<float>(idx);
    const uint32_t voice = hostSoundPlayIn(snd, frame_kind, frame_handle, at ? at : kZero, kDefaultChatterGain, pitch, 0u);
    if (voice == 0u) return false;

    m_voices.push_back({ voice, snd, false, m_nextSeq++, kDefaultChatterGain, pitch });
    return true;
}

bool Soundscape::playFootstep(uint32_t frame_kind,
                              uint32_t frame_handle,
                              const float at[3],
                              bool is_metal,
                              bool is_cloaked,
                              bool is_quiet_room) {
    if (!m_enabled || is_cloaked || is_quiet_room) return false;
    pruneFinished();

    const OsmSound snd = is_metal
                             ? ensureSound(m_stepMetal, "audio_step_metal.wav", OSM_AUDIO_CHATTER)
                             : ensureSound(m_stepStone, "audio_step_stone.wav", OSM_AUDIO_CHATTER);
    if (snd == 0u) return false;

    evictForNewVoice();
    static constexpr float kZero[3] = { 0.0f, 0.0f, 0.0f };
    const uint32_t voice = hostSoundPlayIn(snd, frame_kind, frame_handle, at ? at : kZero, kDefaultStepGain, 1.0f, 0u);
    if (voice == 0u) return false;

    m_voices.push_back({ voice, snd, false, m_nextSeq++, kDefaultStepGain, 1.0f });
    return true;
}

void Soundscape::stopAmbientBedForFrame(uint32_t frame_kind) {
    if (m_bedVoice == 0u || m_bedFrameKind != frame_kind) return;
    hostSoundStop(m_bedVoice);
    for (size_t i = 0; i < m_voices.size(); ++i) {
        if (m_voices[i].voice == m_bedVoice) {
            m_voices.erase(m_voices.begin() + static_cast<ptrdiff_t>(i));
            break;
        }
    }
    m_bedVoice = 0u;
    m_activeBed = BedNone;
    m_bedFrameKind = 0u;
    m_bedFrameHandle = 0u;
    m_bedGain = 0.0f;
    m_hasBedPos = false;
}

void Soundscape::stopAllVoices() {
    for (const auto& slot : m_voices) {
        hostSoundStop(slot.voice);
    }
    m_voices.clear();
    m_bedVoice = 0u;
    m_activeBed = BedNone;
    m_bedGain = 0.0f;
    m_hasBedPos = false;
}

void Soundscape::shutdown() {
    stopAllVoices();
    auto freeIf = [](OsmSound& s) {
        if (s != 0u) {
            hostSoundFree(s);
            s = 0u;
        }
    };
    freeIf(m_murmurShip);
    freeIf(m_murmurCantina);
    freeIf(m_murmurPlaza);
    for (int i = 0; i < 3; ++i) freeIf(m_chatter[i]);
    freeIf(m_stepMetal);
    freeIf(m_stepStone);
}

uint32_t Soundscape::activeVoiceCount() {
    pruneFinished();
    return static_cast<uint32_t>(m_voices.size());
}

} // namespace npc

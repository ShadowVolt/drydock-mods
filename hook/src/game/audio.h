// SPDX-License-Identifier: MIT
// OpenAL audio backend and stock alert siren mute watchdog.
#pragma once

#include "osm.h"

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QString>

#include <cstdint>

namespace mods {
class Packs;
}

namespace game {

class Audio
{
public:
    static constexpr uint32_t kMaxSfxVoicesPerMod = 8;
    static constexpr uint32_t kMaxSpatialAmbientChatterVoices = 16;
    static constexpr uint32_t kMaxVoiceChannelsPerMod = 1;
    static constexpr uint32_t kMaxKlaxonChannelsPerMod = 1;
    static constexpr uint32_t kMaxClipBytes = 4u * 1024u * 1024u;
    static constexpr uint64_t kMaxPackBytes = 32ull * 1024ull * 1024ull;
    static constexpr double kMuteTimeoutSec = 1.0;
    static constexpr float kRefDistanceFt = 10.f;
    static constexpr float kMaxDistanceFt = 500.f;
    static constexpr float kRolloffFactor = 1.f;

    explicit Audio(const mods::Packs* packs = nullptr);
    ~Audio();

    void setPacks(const mods::Packs* packs);

    // Thread-safe cache of active column-major 4x4 modelview matrix for (frameKind, frameHandle).
    // Distinguishes e.g. OSM_FRAME_SHIP handle 1 from OSM_FRAME_BUILDING handle 1.
    void setFrameMatrix(uint32_t frameKind, uint32_t frameHandle, const double model[16]);
    static void transformToListenerSpace(const double model[16], const float local[3], float out[3]);

    OsmSound load(const QString& modId, const QString& packId, const QString& file, uint32_t channel);
    OsmSound loadBytes(const QString& modId, const QString& packId, const QString& file, const QByteArray& bytes, uint32_t channel);
    uint32_t play(const QString& modId, OsmSound sound, OsmShip ship, const float at[3], float gain, float pitch, uint32_t loop);
    uint32_t playIn(const QString& modId, OsmSound sound, uint32_t frameKind, uint32_t frameHandle, const float at[3], float gain, float pitch, uint32_t flags);
    void stop(const QString& modId, uint32_t voice);
    void set(const QString& modId, uint32_t voice, float gain, float pitch);
    void freeSound(const QString& modId, OsmSound sound);

    void muteStockAlert(const QString& modId, OsmShip ship, uint32_t mask, double nowSec);
    uint32_t mutedAlertMask(OsmShip ship, double nowSec) const;
    void stopRawAlSource(uint32_t alSource);
    void tick(double nowSec);
    void stopMod(const QString& modId);

    uint32_t activeVoiceCount(const QString& modId, uint32_t channel) const;
    bool isPlaying(uint32_t voice) const;
    bool isVoiceActive() const;
    bool lastVoicePosition(uint32_t voice, float out[3]) const;
    bool voiceFrame(uint32_t voice, uint32_t* frameKind, uint32_t* frameHandle) const;

private:
    struct SoundRecord
    {
        QString modId;
        QString packId;
        uint32_t channel = OSM_AUDIO_SFX;
        uint32_t bytes = 0;
        uint32_t alBuffer = 0;
        double durationSec = 0.0;
    };
    struct VoiceRecord
    {
        QString modId;
        OsmSound sound = 0;
        OsmShip ship = 0;
        uint32_t frameKind = 0;
        uint32_t frameHandle = 0;
        bool hasLocalPos = false;
        bool trackFrame = false;
        float localPos[3] = {};
        float listenerPos[3] = {};
        uint32_t channel = OSM_AUDIO_SFX;
        uint32_t alSource = 0;
        float gain = 1.f;
        float pitch = 1.f;
        bool loop = false;
        double startedAt = 0.0;
        double durationSec = 0.0;
    };
    struct FrameMatrix
    {
        double m[16] = {};
    };
    struct MuteEntry
    {
        uint32_t mask = 0;
        double expiresAt = 0.0;
    };

    void ensureOpenAlLocked();
    void deleteAlSourceLocked(uint32_t src);
    void deleteAlBufferLocked(uint32_t buf);
    uint32_t channelCap(uint32_t channel) const;
    uint32_t countVoicesLocked(const QString& modId, uint32_t channel) const;
    uint32_t countSpatialAmbientChatterLocked() const;
    uint32_t playInternal(const QString& modId, OsmSound sound, OsmShip ship, uint32_t frameKind, uint32_t frameHandle,
                          const float at[3], bool transformFrame, float gain, float pitch, uint32_t loop);
    bool isVoicePlayingLocked(const VoiceRecord& v, bool hasOpenAl) const;

    const mods::Packs* m_packs = nullptr;
    mutable QMutex m_lock;
    bool m_alProbed = false;
    void* m_alLib = nullptr;
    void* m_fnGetCtx = nullptr;
    void* m_fnGenBuffers = nullptr;
    void* m_fnDeleteBuffers = nullptr;
    void* m_fnBufferData = nullptr;
    void* m_fnGenSources = nullptr;
    void* m_fnDeleteSources = nullptr;
    void* m_fnSourcei = nullptr;
    void* m_fnSourcef = nullptr;
    void* m_fnSource3f = nullptr;
    void* m_fnSourcePlay = nullptr;
    void* m_fnSourceStop = nullptr;
    void* m_fnGetSourcei = nullptr;

    OsmSound m_nextSound = 1;
    uint32_t m_nextVoice = 1;
    double m_lastNowSec = 0.0;
    QHash<OsmSound, SoundRecord> m_sounds;
    QHash<uint32_t, VoiceRecord> m_voices;
    QHash<QString, uint64_t> m_packBytes; // key: modId + '\0' + packId
    QHash<QString, QHash<OsmShip, MuteEntry>> m_mutes; // modId -> ship -> MuteEntry
    QHash<uint64_t, FrameMatrix> m_frameMatrices; // (uint64_t(frameKind) << 32) | frameHandle
};

} // namespace game

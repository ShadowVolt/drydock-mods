// SPDX-License-Identifier: MIT
// Single global music channel with sandboxed folder loading, multi-format decode, crossfade, and voice ducking.
#pragma once

#include <QMutex>
#include <QString>

#include <array>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace game {

class MusicPlayer
{
public:
    static constexpr float kDuckGainFactor = 0.35f;
    static constexpr int kStreamBuffers = 4;
    static constexpr size_t kStreamChunkBytes = 46080u;

    MusicPlayer();
    ~MusicPlayer();

    MusicPlayer(const MusicPlayer&) = delete;
    MusicPlayer& operator=(const MusicPlayer&) = delete;

    // Enqueues (folder, relName) to load via FolderSandbox and stream on the background worker thread.
    // If the same (folder, relName) is already active, smoothly updates gain/loop without restarting.
    // Otherwise crossfades from the previous track over fadeS seconds.
    bool play(const QString& folder, const QString& relName, float gain, float fadeS, bool loop);

    // Stops the active music track, fading out over fadeS seconds (immediate when fadeS <= 0).
    void stop(float fadeS);

    // Sets the global master volume multiplier [0..2].
    void setMasterVolume(float vol);

    // Enables or disables voice-over ducking (ramps smoothly on tick() / worker loop).
    void setDucking(bool duck);

    // Sets a callback invoked on active/inactive transitions (false on stop/shutdown/end).
    void setStockMusicMuteCallback(std::function<void(bool)> cb);

    // Advances fade and ducking envelopes. Safe to call with any monotonic clock in seconds.
    void tick(double nowSec);

    // True when a music track is currently active (loading, playing, or fading out).
    bool isActive() const;

    // Stops all playback, joins the background worker thread, and releases OpenAL resources.
    void shutdown();

private:
    struct StreamDecoder;

    struct Track
    {
        bool active = false;
        bool pendingLoad = false;
        bool stopping = false;
        bool loop = false;
        bool eof = false;
        uint64_t generation = 0;
        QString folder;
        QString relName;
        uint32_t alSource = 0;
        std::array<uint32_t, kStreamBuffers> alBuffers = {};
        int alBufferCount = 0;
        std::shared_ptr<StreamDecoder> decoder;
        float gain = 1.f;
        float fadeLevel = 0.f;
        float fadeStart = 0.f;
        float fadeTarget = 1.f;
        float fadeDuration = 0.f;
        float fadeElapsed = 0.f;
        double durationSec = 0.0;
        double elapsedSec = 0.0;
    };

    struct LoadRequest
    {
        uint64_t generation = 0;
        QString folder;
        QString relName;
        float gain = 1.f;
        float fadeS = 0.f;
        bool loop = false;
    };

    struct AlApi
    {
        bool probed = false;
        void* lib = nullptr;
        void* fnOpenDevice = nullptr;
        void* fnCloseDevice = nullptr;
        void* fnCreateCtx = nullptr;
        void* fnDestroyCtx = nullptr;
        void* fnSetThreadCtx = nullptr;
        void* fnGetCtx = nullptr;
        void* fnGenBuffers = nullptr;
        void* fnDeleteBuffers = nullptr;
        void* fnBufferData = nullptr;
        void* fnGenSources = nullptr;
        void* fnDeleteSources = nullptr;
        void* fnSourcei = nullptr;
        void* fnSourcef = nullptr;
        void* fnSourcePlay = nullptr;
        void* fnSourceStop = nullptr;
        void* fnGetSourcei = nullptr;
        void* fnQueueBuffers = nullptr;
        void* fnUnqueueBuffers = nullptr;
    };

    void startWorkerLocked();
    void workerMain();
    void ensureOpenAlLoadedLocked();
    void deleteTrackAl(Track* t, bool hasCtx);
    void applyTrackGain(const Track& t, bool hasCtx) const;
    bool queueNextChunk(Track* t, uint32_t bufferId);
    void pumpTrackStream(Track* t, bool hasCtx);
    void advanceFadeLocked(Track* t, float dt);
    void updateMuteCallback(bool wantMuted);

    mutable QMutex m_lock;
    AlApi m_al;

    std::function<void(bool)> m_stockMuteCb;
    bool m_stockMutedNotified = false;

    float m_masterVolume = 1.f;
    bool m_ducking = false;
    float m_duckFactor = 1.f;
    bool m_hasTicked = false;
    double m_lastNowSec = 0.0;
    uint64_t m_nextGeneration = 1;

    Track m_current;
    Track m_fading;

    // Background loader/streamer thread synchronization.
    std::mutex m_workerMutex;
    std::condition_variable m_workerCv;
    std::thread m_worker;
    bool m_workerRunning = false;
    bool m_workerStop = false;
    bool m_hasPendingLoad = false;
    LoadRequest m_pendingLoad;
};

} // namespace game

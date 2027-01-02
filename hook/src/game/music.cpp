// SPDX-License-Identifier: MIT
#include "music.h"

#include "dr_wav.h"
#include "mods/files.h"
#include "os/os.h"

#include <QMutexLocker>
#include <QVector>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <vector>

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wtype-limits"
#endif

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#include "dr_mp3.h"

#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_OGG
#include "dr_flac.h"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

struct stb_vorbis;
struct stb_vorbis_info
{
    unsigned int sample_rate;
    int channels;
    unsigned int setup_memory_required;
    unsigned int setup_temp_memory_required;
    unsigned int temp_memory_required;
    int max_frame_size;
};

extern "C" {
stb_vorbis* stb_vorbis_open_memory(const unsigned char* data, int len, int* error, const void* alloc_buffer);
void stb_vorbis_close(stb_vorbis* f);
stb_vorbis_info stb_vorbis_get_info(stb_vorbis* f);
int stb_vorbis_seek_start(stb_vorbis* f);
unsigned int stb_vorbis_stream_length_in_samples(stb_vorbis* f);
int stb_vorbis_get_samples_short_interleaved(stb_vorbis* f, int channels, short* buffer, int num_shorts);
}

namespace game {

namespace {

constexpr int kAlFormatMono16 = 0x1101;
constexpr int kAlFormatStereo16 = 0x1103;
constexpr int kAlGain = 0x100A;
constexpr int kAlSourceState = 0x1010;
constexpr int kAlPlaying = 0x1012;
constexpr int kAlBuffersQueued = 0x1015;
constexpr int kAlBuffersProcessed = 0x1016;

using AlcOpenDeviceFn = void* (*)(const char*);
using AlcCloseDeviceFn = char (*)(void*);
using AlcCreateContextFn = void* (*)(void*, const int*);
using AlcDestroyContextFn = void (*)(void*);
using AlcSetThreadContextFn = char (*)(void*);
using AlcGetCurrentContextFn = void* (*)();
using AlGenFn = void (*)(int, uint32_t*);
using AlDelFn = void (*)(int, const uint32_t*);
using AlBufferDataFn = void (*)(uint32_t, int, const void*, int, int);
using AlSourcefFn = void (*)(uint32_t, int, float);
using AlSourceOpFn = void (*)(uint32_t);
using AlGetSourceiFn = void (*)(uint32_t, int, int*);
using AlQueueBuffersFn = void (*)(uint32_t, int, const uint32_t*);
using AlUnqueueBuffersFn = void (*)(uint32_t, int, uint32_t*);

float clampFinite(float v, float lo, float hi, float fallback)
{
    return std::clamp(std::isfinite(v) ? v : fallback, lo, hi);
}

double monotonicSeconds()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool readSandboxedFile(const QString& folder, const QString& relName, QByteArray* out)
{
    out->clear();
    uint32_t offset = 0;
    while (uint64_t(offset) < FolderSandbox::kMaxFileBytes) {
        QByteArray chunk;
        if (!FolderSandbox::readFile(folder, relName, offset, &chunk, FolderSandbox::kMaxReadBytes, nullptr))
            return false;
        if (chunk.isEmpty())
            break;
        if (uint64_t(out->size()) + uint64_t(chunk.size()) > FolderSandbox::kMaxFileBytes)
            return false;
        out->append(chunk);
        offset += uint32_t(chunk.size());
        if (uint32_t(chunk.size()) < FolderSandbox::kMaxReadBytes)
            break;
    }
    return !out->isEmpty();
}

} // namespace

struct MusicPlayer::StreamDecoder
{
    enum class Kind { None, Wav, Ogg, Mp3, Flac };

    Kind kind = Kind::None;
    uint32_t channels = 0;
    uint32_t sampleRate = 0;
    double durationSec = 0.0;

    QByteArray encoded;
    // WAV fallback storage (decoded once on background thread, streamed in ~46 KB chunks).
    std::vector<int16_t> wavSamples;
    size_t wavCursor = 0;

    stb_vorbis* ogg = nullptr;
    drmp3 mp3 = {};
    bool mp3Open = false;
    drflac* flac = nullptr;

    ~StreamDecoder()
    {
        if (ogg)
            stb_vorbis_close(ogg);
        if (mp3Open)
            drmp3_uninit(&mp3);
        if (flac)
            drflac_close(flac);
    }

    bool open(const QString& lowerName, QByteArray bytes)
    {
        encoded = std::move(bytes);
        if (encoded.isEmpty())
            return false;
        const auto* raw = reinterpret_cast<const uint8_t*>(encoded.constData());
        size_t len = size_t(encoded.size());

        if (lowerName.endsWith(QLatin1String(".ogg"))) {
            int err = 0;
            ogg = stb_vorbis_open_memory(reinterpret_cast<const unsigned char*>(raw), int(len), &err, nullptr);
            if (!ogg)
                return false;
            const stb_vorbis_info info = stb_vorbis_get_info(ogg);
            if (info.channels < 1 || info.channels > 2 || info.sample_rate == 0)
                return false;
            kind = Kind::Ogg;
            channels = uint32_t(info.channels);
            sampleRate = uint32_t(info.sample_rate);
            const unsigned int totalFrames = stb_vorbis_stream_length_in_samples(ogg);
            durationSec = (totalFrames > 0) ? double(totalFrames) / double(sampleRate) : 0.0;
            return true;
        }

        size_t mp3At = 0, mp3Length = 0;
        const bool isMp3InWav = lowerName.endsWith(QLatin1String(".wav")) && drydock_wav::findMp3(raw, len, &mp3At, &mp3Length);
        if (isMp3InWav) {
            raw += mp3At;
            len = mp3Length;
        }

        if (lowerName.endsWith(QLatin1String(".wav")) && !isMp3InWav) {
            drydock_wav::DecodedWav wav;
            if (!drydock_wav::decodeMemory(raw, len, &wav))
                return false;
            if (wav.channels < 1 || wav.channels > 2 || wav.sampleRate == 0 || wav.samples.empty())
                return false;
            kind = Kind::Wav;
            channels = wav.channels;
            sampleRate = wav.sampleRate;
            wavSamples = std::move(wav.samples);
            wavCursor = 0;
            durationSec = double(wavSamples.size() / channels) / double(sampleRate);
            encoded.clear();
            return true;
        }

        if (lowerName.endsWith(QLatin1String(".mp3")) || isMp3InWav) {
            if (!drmp3_init_memory(&mp3, raw, len, nullptr))
                return false;
            mp3Open = true;
            if (mp3.channels < 1 || mp3.channels > 2 || mp3.sampleRate == 0)
                return false;
            kind = Kind::Mp3;
            channels = uint32_t(mp3.channels);
            sampleRate = uint32_t(mp3.sampleRate);
            durationSec = 0.0;
            return true;
        }

        if (lowerName.endsWith(QLatin1String(".flac"))) {
            flac = drflac_open_memory(raw, len, nullptr);
            if (!flac)
                return false;
            if (flac->channels < 1 || flac->channels > 2 || flac->sampleRate == 0)
                return false;
            kind = Kind::Flac;
            channels = uint32_t(flac->channels);
            sampleRate = uint32_t(flac->sampleRate);
            durationSec = (flac->totalPCMFrameCount > 0) ? double(flac->totalPCMFrameCount) / double(sampleRate) : 0.0;
            return true;
        }

        return false;
    }

    size_t readFrames(int16_t* dst, size_t maxFrames)
    {
        if (!dst || maxFrames == 0 || channels == 0)
            return 0;
        switch (kind) {
        case Kind::Wav: {
            const size_t availFrames = (wavSamples.size() - wavCursor) / channels;
            const size_t takeFrames = std::min(availFrames, maxFrames);
            const size_t takeSamples = takeFrames * channels;
            if (takeSamples > 0) {
                std::memcpy(dst, wavSamples.data() + wavCursor, takeSamples * sizeof(int16_t));
                wavCursor += takeSamples;
            }
            return takeFrames;
        }
        case Kind::Ogg:
            return ogg ? size_t(std::max(0, stb_vorbis_get_samples_short_interleaved(ogg, int(channels), dst, int(maxFrames * channels)))) : 0u;
        case Kind::Mp3:
            return mp3Open ? size_t(drmp3_read_pcm_frames_s16(&mp3, drmp3_uint64(maxFrames), dst)) : 0u;
        case Kind::Flac:
            return flac ? size_t(drflac_read_pcm_frames_s16(flac, drflac_uint64(maxFrames), dst)) : 0u;
        default:
            return 0;
        }
    }

    void seekStart()
    {
        switch (kind) {
        case Kind::Wav:
            wavCursor = 0;
            break;
        case Kind::Ogg:
            if (ogg)
                stb_vorbis_seek_start(ogg);
            break;
        case Kind::Mp3:
            if (mp3Open)
                drmp3_seek_to_pcm_frame(&mp3, 0);
            break;
        case Kind::Flac:
            if (flac)
                drflac_seek_to_pcm_frame(flac, 0);
            break;
        default:
            break;
        }
    }
};

MusicPlayer::MusicPlayer() = default;

MusicPlayer::~MusicPlayer()
{
    shutdown();
}

void MusicPlayer::ensureOpenAlLoadedLocked()
{
    if (m_al.probed)
        return;
    m_al.probed = true;
#ifdef _WIN32
    m_al.lib = os::loadModule(QStringLiteral("OpenAL32.dll"), true);
#else
    m_al.lib = os::loadModule(QStringLiteral("libopenal.so.1"), true);
#endif
    if (!m_al.lib)
        return;
    m_al.fnOpenDevice = os::symbol(m_al.lib, "alcOpenDevice");
    m_al.fnCloseDevice = os::symbol(m_al.lib, "alcCloseDevice");
    m_al.fnCreateCtx = os::symbol(m_al.lib, "alcCreateContext");
    m_al.fnDestroyCtx = os::symbol(m_al.lib, "alcDestroyContext");
    m_al.fnSetThreadCtx = os::symbol(m_al.lib, "alcSetThreadContext");
    m_al.fnGetCtx = os::symbol(m_al.lib, "alcGetCurrentContext");
    m_al.fnGenBuffers = os::symbol(m_al.lib, "alGenBuffers");
    m_al.fnDeleteBuffers = os::symbol(m_al.lib, "alDeleteBuffers");
    m_al.fnBufferData = os::symbol(m_al.lib, "alBufferData");
    m_al.fnGenSources = os::symbol(m_al.lib, "alGenSources");
    m_al.fnDeleteSources = os::symbol(m_al.lib, "alDeleteSources");
    m_al.fnSourcei = os::symbol(m_al.lib, "alSourcei");
    m_al.fnSourcef = os::symbol(m_al.lib, "alSourcef");
    m_al.fnSourcePlay = os::symbol(m_al.lib, "alSourcePlay");
    m_al.fnSourceStop = os::symbol(m_al.lib, "alSourceStop");
    m_al.fnGetSourcei = os::symbol(m_al.lib, "alGetSourcei");
    m_al.fnQueueBuffers = os::symbol(m_al.lib, "alSourceQueueBuffers");
    m_al.fnUnqueueBuffers = os::symbol(m_al.lib, "alSourceUnqueueBuffers");
}

void MusicPlayer::deleteTrackAl(Track* t, bool hasCtx)
{
    if (!t)
        return;
    if (hasCtx) {
        if (t->alSource) {
            if (m_al.fnSourceStop)
                reinterpret_cast<AlSourceOpFn>(m_al.fnSourceStop)(t->alSource);
            if (m_al.fnDeleteSources)
                reinterpret_cast<AlDelFn>(m_al.fnDeleteSources)(1, &t->alSource);
        }
        if (t->alBufferCount > 0 && m_al.fnDeleteBuffers)
            reinterpret_cast<AlDelFn>(m_al.fnDeleteBuffers)(t->alBufferCount, t->alBuffers.data());
    }
    t->alSource = 0;
    t->alBuffers.fill(0);
    t->alBufferCount = 0;
}

void MusicPlayer::applyTrackGain(const Track& t, bool hasCtx) const
{
    if (!hasCtx || !t.active || !t.alSource || !m_al.fnSourcef)
        return;
    const float effective = clampFinite(t.gain * t.fadeLevel * m_masterVolume * m_duckFactor, 0.f, 4.f, 0.f);
    reinterpret_cast<AlSourcefFn>(m_al.fnSourcef)(t.alSource, kAlGain, effective);
}

bool MusicPlayer::queueNextChunk(Track* t, uint32_t bufferId)
{
    if (!t || !t->decoder || !bufferId || !m_al.fnBufferData || !m_al.fnQueueBuffers)
        return false;
    const uint32_t ch = t->decoder->channels;
    if (ch < 1 || ch > 2)
        return false;
    const size_t maxFrames = std::max<size_t>(1u, kStreamChunkBytes / (size_t(ch) * sizeof(int16_t)));
    std::vector<int16_t> pcm(maxFrames * ch);
    size_t got = t->decoder->readFrames(pcm.data(), maxFrames);
    if (got == 0 && t->loop) {
        t->decoder->seekStart();
        got = t->decoder->readFrames(pcm.data(), maxFrames);
    }
    if (got == 0) {
        t->eof = true;
        return false;
    }
    const int fmt = (ch == 1) ? kAlFormatMono16 : kAlFormatStereo16;
    reinterpret_cast<AlBufferDataFn>(m_al.fnBufferData)(
        bufferId, fmt, pcm.data(), int(got * ch * sizeof(int16_t)), int(t->decoder->sampleRate));
    reinterpret_cast<AlQueueBuffersFn>(m_al.fnQueueBuffers)(t->alSource, 1, &bufferId);
    return true;
}

void MusicPlayer::pumpTrackStream(Track* t, bool hasCtx)
{
    if (!hasCtx || !t || !t->active || !t->alSource || !t->decoder || !m_al.fnGetSourcei || !m_al.fnUnqueueBuffers)
        return;

    int processed = 0;
    reinterpret_cast<AlGetSourceiFn>(m_al.fnGetSourcei)(t->alSource, kAlBuffersProcessed, &processed);
    while (processed-- > 0) {
        uint32_t buf = 0;
        reinterpret_cast<AlUnqueueBuffersFn>(m_al.fnUnqueueBuffers)(t->alSource, 1, &buf);
        if (buf && !t->eof)
            queueNextChunk(t, buf);
    }

    int queued = 0;
    int state = 0;
    reinterpret_cast<AlGetSourceiFn>(m_al.fnGetSourcei)(t->alSource, kAlBuffersQueued, &queued);
    reinterpret_cast<AlGetSourceiFn>(m_al.fnGetSourcei)(t->alSource, kAlSourceState, &state);
    if (queued > 0 && state != kAlPlaying && m_al.fnSourcePlay)
        reinterpret_cast<AlSourceOpFn>(m_al.fnSourcePlay)(t->alSource);
}

void MusicPlayer::advanceFadeLocked(Track* t, float dt)
{
    if (!t || !t->active)
        return;
    if (t->fadeDuration <= 0.f) {
        t->fadeLevel = t->fadeTarget;
    } else if (t->fadeElapsed < t->fadeDuration) {
        t->fadeElapsed = std::min(t->fadeElapsed + dt, t->fadeDuration);
        const float u = std::clamp(t->fadeElapsed / t->fadeDuration, 0.f, 1.f);
        t->fadeLevel = t->fadeStart + (t->fadeTarget - t->fadeStart) * u;
    } else {
        t->fadeLevel = t->fadeTarget;
    }
}

void MusicPlayer::updateMuteCallback(bool wantMuted)
{
    std::function<void(bool)> cb;
    {
        QMutexLocker locked(&m_lock);
        if (m_stockMutedNotified == wantMuted)
            return;
        m_stockMutedNotified = wantMuted;
        cb = m_stockMuteCb;
    }
    if (cb)
        cb(wantMuted);
}

void MusicPlayer::startWorkerLocked()
{
    if (m_workerRunning)
        return;
    m_workerStop = false;
    m_workerRunning = true;
    m_worker = std::thread(&MusicPlayer::workerMain, this);
}

void MusicPlayer::workerMain()
{
    AlApi al;
    {
        QMutexLocker locked(&m_lock);
        ensureOpenAlLoadedLocked();
        al = m_al;
    }

    void* device = nullptr;
    void* context = nullptr;
    bool hasCtx = false;
    bool alFailed = false;
    double lastNow = monotonicSeconds();

    // Tracks created on this worker thread (deleted exclusively on this thread so ALC context matches).
    Track activeTrack;
    Track fadingTrack;

    auto ensureWorkerContext = [&]() -> bool {
        if (hasCtx)
            return true;
        if (alFailed)
            return false;
        if (!al.fnOpenDevice || !al.fnCreateCtx || !al.fnSetThreadCtx || !al.fnDestroyCtx || !al.fnCloseDevice) {
            alFailed = true;
            return false;
        }
        device = reinterpret_cast<AlcOpenDeviceFn>(al.fnOpenDevice)(nullptr);
        if (!device) {
            alFailed = true;
            return false;
        }
        context = reinterpret_cast<AlcCreateContextFn>(al.fnCreateCtx)(device, nullptr);
        if (!context || !reinterpret_cast<AlcSetThreadContextFn>(al.fnSetThreadCtx)(context)) {
            if (context) {
                reinterpret_cast<AlcDestroyContextFn>(al.fnDestroyCtx)(context);
                context = nullptr;
            }
            reinterpret_cast<AlcCloseDeviceFn>(al.fnCloseDevice)(device);
            device = nullptr;
            alFailed = true;
            return false;
        }
        hasCtx = true;
        return true;
    };

    for (;;) {
        LoadRequest req;
        bool hasReq = false;
        bool shouldStop = false;

        {
            std::unique_lock<std::mutex> wl(m_workerMutex);
            if (!m_workerStop && !m_hasPendingLoad) {
                const auto waitMs = (activeTrack.active || fadingTrack.active)
                    ? std::chrono::milliseconds(40)
                    : std::chrono::milliseconds(150);
                m_workerCv.wait_for(wl, waitMs, [&]() { return m_workerStop || m_hasPendingLoad; });
            }
            shouldStop = m_workerStop;
            if (!shouldStop && m_hasPendingLoad) {
                req = std::move(m_pendingLoad);
                m_hasPendingLoad = false;
                hasReq = true;
            }
        }

        if (shouldStop)
            break;

        if (hasReq) {
            QByteArray bytes;
            std::shared_ptr<StreamDecoder> decoder;
            const bool loaded = readSandboxedFile(req.folder, req.relName, &bytes) &&
                                [&]() {
                                    decoder = std::make_shared<StreamDecoder>();
                                    return decoder->open(req.relName.toLower(), std::move(bytes));
                                }();

            bool dropBecauseStale = false;
            bool needMuteOff = false;
            {
                QMutexLocker locked(&m_lock);
                if (m_current.generation != req.generation || m_current.stopping) {
                    dropBecauseStale = true;
                } else if (!loaded) {
                    m_current = Track{};
                    needMuteOff = !(m_current.active || m_fading.active);
                } else {
                    m_current.pendingLoad = false;
                    m_current.durationSec = decoder->durationSec;
                }
            }

            if (needMuteOff)
                updateMuteCallback(false);

            if (!dropBecauseStale && loaded) {
                // Retire previous fading track and move previous active track to fading.
                if (fadingTrack.active)
                    deleteTrackAl(&fadingTrack, hasCtx);
                if (activeTrack.active) {
                    if (req.fadeS > 0.f) {
                        fadingTrack = std::move(activeTrack);
                        activeTrack = Track{};
                    } else {
                        deleteTrackAl(&activeTrack, hasCtx);
                    }
                }

                Track next;
                next.active = true;
                next.loop = req.loop;
                next.generation = req.generation;
                next.folder = req.folder;
                next.relName = req.relName;
                next.gain = req.gain;
                next.fadeLevel = req.fadeS > 0.f ? 0.f : 1.f;
                next.fadeTarget = 1.f;
                next.fadeDuration = req.fadeS;
                next.durationSec = decoder->durationSec;
                next.decoder = std::move(decoder);

                if (ensureWorkerContext() && al.fnGenBuffers && al.fnGenSources && al.fnSourcef && al.fnSourcePlay) {
                    uint32_t src = 0;
                    reinterpret_cast<AlGenFn>(al.fnGenSources)(1, &src);
                    if (src) {
                        next.alSource = src;
                        reinterpret_cast<AlGenFn>(al.fnGenBuffers)(kStreamBuffers, next.alBuffers.data());
                        next.alBufferCount = kStreamBuffers;
                        int queued = 0;
                        for (int i = 0; i < kStreamBuffers; ++i) {
                            if (queueNextChunk(&next, next.alBuffers[size_t(i)]))
                                ++queued;
                        }
                        if (queued > 0) {
                            QMutexLocker locked(&m_lock);
                            applyTrackGain(next, hasCtx);
                            reinterpret_cast<AlSourceOpFn>(al.fnSourcePlay)(src);
                        } else {
                            deleteTrackAl(&next, hasCtx);
                            next.eof = true;
                        }
                    }
                }
                activeTrack = std::move(next);
            }
        }

        // Sync state and pump streaming buffers.
        const double now = monotonicSeconds();
        const float dt = float(std::clamp(now - lastNow, 0.0, 0.25));
        lastNow = now;

        bool currentActive = false;
        bool fadingActive = false;
        uint64_t curGen = 0;
        uint64_t fadeGen = 0;
        bool curStopping = false;
        bool wantMuteOff = false;

        {
            QMutexLocker locked(&m_lock);
            // Smooth ducking ramp progresses in the worker even if caller ticks slowly.
            const float targetDuck = m_ducking ? kDuckGainFactor : 1.f;
            const float duckSpeed = m_ducking ? 6.f : 2.5f;
            if (dt > 0.f && !m_hasTicked) {
                const float step = std::min(1.f, dt * duckSpeed);
                m_duckFactor += (targetDuck - m_duckFactor) * step;
            }
            curGen = m_current.generation;
            fadeGen = m_fading.generation;
            curStopping = m_current.stopping;

            if (activeTrack.active) {
                if (activeTrack.generation == curGen && m_current.active) {
                    activeTrack.gain = m_current.gain;
                    activeTrack.fadeLevel = m_current.fadeLevel;
                    activeTrack.loop = m_current.loop;
                    if (activeTrack.decoder)
                        pumpTrackStream(&activeTrack, hasCtx);
                    applyTrackGain(activeTrack, hasCtx);
                    if (activeTrack.eof && !activeTrack.loop) {
                        bool done = !hasCtx || !activeTrack.alSource;
                        if (!done && al.fnGetSourcei) {
                            int state = 0;
                            reinterpret_cast<AlGetSourceiFn>(al.fnGetSourcei)(activeTrack.alSource, kAlSourceState, &state);
                            done = (state != kAlPlaying);
                        }
                        if (done) {
                            deleteTrackAl(&activeTrack, hasCtx);
                            activeTrack = Track{};
                            m_current = Track{};
                        }
                    }
                } else if (activeTrack.generation == fadeGen && m_fading.active) {
                    fadingTrack = std::move(activeTrack);
                    activeTrack = Track{};
                } else {
                    deleteTrackAl(&activeTrack, hasCtx);
                    activeTrack = Track{};
                }
            }

            if (fadingTrack.active) {
                if (fadingTrack.generation == fadeGen && m_fading.active) {
                    fadingTrack.gain = m_fading.gain;
                    fadingTrack.fadeLevel = m_fading.fadeLevel;
                    if (fadingTrack.decoder)
                        pumpTrackStream(&fadingTrack, hasCtx);
                    applyTrackGain(fadingTrack, hasCtx);
                } else {
                    deleteTrackAl(&fadingTrack, hasCtx);
                    fadingTrack = Track{};
                }
            }

            currentActive = m_current.active;
            fadingActive = m_fading.active;
            if (!currentActive && !fadingActive)
                wantMuteOff = true;
            (void)curStopping;
        }

        if (wantMuteOff)
            updateMuteCallback(false);
    }

    deleteTrackAl(&fadingTrack, hasCtx);
    deleteTrackAl(&activeTrack, hasCtx);
    if (context && al.fnSetThreadCtx && al.fnDestroyCtx) {
        reinterpret_cast<AlcSetThreadContextFn>(al.fnSetThreadCtx)(nullptr);
        reinterpret_cast<AlcDestroyContextFn>(al.fnDestroyCtx)(context);
    }
    if (device && al.fnCloseDevice)
        reinterpret_cast<AlcCloseDeviceFn>(al.fnCloseDevice)(device);
}

bool MusicPlayer::play(const QString& folder, const QString& relName, float gain, float fadeS, bool loop)
{
    if (folder.isEmpty() || relName.isEmpty())
        return false;

    const float targetGain = clampFinite(gain, 0.f, 4.f, 1.f);
    const float clampedFade = clampFinite(fadeS, 0.f, 60.f, 0.f);
    uint64_t generation = 0;
    bool notifyMuteOn = false;

    {
        QMutexLocker locked(&m_lock);
        ensureOpenAlLoadedLocked();

        if (m_current.active && !m_current.stopping && m_current.folder == folder && m_current.relName == relName) {
            m_current.gain = targetGain;
            m_current.loop = loop;
            m_current.fadeStart = m_current.fadeLevel;
            m_current.fadeTarget = 1.f;
            m_current.fadeDuration = clampedFade;
            m_current.fadeElapsed = 0.f;
            if (clampedFade <= 0.f)
                m_current.fadeLevel = 1.f;
            return true;
        }

        if (m_current.active) {
            if (clampedFade > 0.f) {
                m_fading = std::move(m_current);
                m_current = Track{};
                m_fading.stopping = true;
                m_fading.fadeStart = m_fading.fadeLevel;
                m_fading.fadeTarget = 0.f;
                m_fading.fadeDuration = clampedFade;
                m_fading.fadeElapsed = 0.f;
            } else {
                m_current = Track{};
            }
        }

        generation = m_nextGeneration++;
        Track next;
        next.active = true;
        next.pendingLoad = true;
        next.stopping = false;
        next.loop = loop;
        next.generation = generation;
        next.folder = folder;
        next.relName = relName;
        next.gain = targetGain;
        next.fadeLevel = clampedFade > 0.f ? 0.f : 1.f;
        next.fadeStart = next.fadeLevel;
        next.fadeTarget = 1.f;
        next.fadeDuration = clampedFade;
        next.fadeElapsed = 0.f;
        m_current = std::move(next);
        notifyMuteOn = true;
    }

    if (notifyMuteOn)
        updateMuteCallback(true);

    {
        std::lock_guard<std::mutex> wl(m_workerMutex);
        m_pendingLoad = LoadRequest{generation, folder, relName, targetGain, clampedFade, loop};
        m_hasPendingLoad = true;
        startWorkerLocked();
    }
    m_workerCv.notify_one();
    return true;
}

void MusicPlayer::stop(float fadeS)
{
    const float clampedFade = clampFinite(fadeS, 0.f, 60.f, 0.f);
    bool notifyMuteOff = false;
    {
        QMutexLocker locked(&m_lock);
        if (clampedFade <= 0.f) {
            m_current = Track{};
            m_fading = Track{};
            notifyMuteOff = true;
        } else {
            if (m_current.active) {
                m_current.stopping = true;
                m_current.fadeStart = m_current.fadeLevel;
                m_current.fadeTarget = 0.f;
                m_current.fadeDuration = clampedFade;
                m_current.fadeElapsed = 0.f;
            }
            if (m_fading.active) {
                m_fading.stopping = true;
                m_fading.fadeStart = m_fading.fadeLevel;
                m_fading.fadeTarget = 0.f;
                m_fading.fadeDuration = std::min(m_fading.fadeDuration, clampedFade);
                m_fading.fadeElapsed = 0.f;
            }
            if (!m_current.active && !m_fading.active)
                notifyMuteOff = true;
        }
    }
    if (clampedFade <= 0.f) {
        {
            std::lock_guard<std::mutex> wl(m_workerMutex);
            m_hasPendingLoad = false;
        }
        m_workerCv.notify_one();
    }
    if (notifyMuteOff)
        updateMuteCallback(false);
}

void MusicPlayer::setMasterVolume(float vol)
{
    QMutexLocker locked(&m_lock);
    m_masterVolume = clampFinite(vol, 0.f, 2.f, 1.f);
}

void MusicPlayer::setDucking(bool duck)
{
    // MINOR #8: Update only the target ducking flag so m_duckFactor ramps smoothly in tick()/worker.
    QMutexLocker locked(&m_lock);
    m_ducking = duck;
}

void MusicPlayer::setStockMusicMuteCallback(std::function<void(bool)> cb)
{
    QMutexLocker locked(&m_lock);
    m_stockMuteCb = std::move(cb);
}

void MusicPlayer::tick(double nowSec)
{
    bool notifyMuteOff = false;
    {
        QMutexLocker locked(&m_lock);
        float dt = 0.f;
        if (m_hasTicked && nowSec >= m_lastNowSec)
            dt = float(std::min(nowSec - m_lastNowSec, 0.5));
        m_hasTicked = true;
        m_lastNowSec = nowSec;

        const float targetDuck = m_ducking ? kDuckGainFactor : 1.f;
        const float duckSpeed = m_ducking ? 6.f : 2.5f;
        if (dt > 0.f) {
            const float step = std::min(1.f, dt * duckSpeed);
            m_duckFactor += (targetDuck - m_duckFactor) * step;
        }

        auto updateTrack = [&](Track* t) {
            if (!t->active)
                return;
            if (!t->pendingLoad)
                t->elapsedSec += dt;
            advanceFadeLocked(t, dt);
            if (t->stopping && t->fadeLevel <= 0.001f) {
                *t = Track{};
                return;
            }
            if (!t->loop && !t->pendingLoad && t->durationSec > 0.0 && t->elapsedSec >= t->durationSec)
                *t = Track{};
        };

        updateTrack(&m_fading);
        updateTrack(&m_current);
        if (!m_current.active && !m_fading.active)
            notifyMuteOff = true;
    }

    if (notifyMuteOff)
        updateMuteCallback(false);
}

bool MusicPlayer::isActive() const
{
    QMutexLocker locked(&m_lock);
    return m_current.active || m_fading.active;
}

void MusicPlayer::shutdown()
{
    std::thread workerToJoin;
    {
        std::lock_guard<std::mutex> wl(m_workerMutex);
        m_workerStop = true;
        m_hasPendingLoad = false;
        if (m_workerRunning) {
            workerToJoin = std::move(m_worker);
            m_workerRunning = false;
        }
    }
    m_workerCv.notify_all();
    if (workerToJoin.joinable())
        workerToJoin.join();

    {
        QMutexLocker locked(&m_lock);
        m_current = Track{};
        m_fading = Track{};
    }
    updateMuteCallback(false);
}

} // namespace game

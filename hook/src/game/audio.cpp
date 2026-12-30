// SPDX-License-Identifier: MIT
#include "audio.h"

#include "dr_wav.h"
#include "mods/packs.h"
#include "os/os.h"

#include <QMutexLocker>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" int stb_vorbis_decode_memory(const unsigned char* mem, int len, int* channels, int* sample_rate, short** output);

namespace game {

namespace {

// Standard OpenAL constants.
constexpr int kAlFormatMono16 = 0x1101;
constexpr int kAlFormatStereo16 = 0x1103;
constexpr int kAlBuffer = 0x1009;
constexpr int kAlLooping = 0x1007;
constexpr int kAlGain = 0x100A;
constexpr int kAlPitch = 0x1003;
constexpr int kAlPosition = 0x1004;
constexpr int kAlSourceState = 0x1010;
constexpr int kAlPlaying = 0x1012;

using AlcGetCurrentContextFn = void* (*)();
using AlGenFn = void (*)(int, uint32_t*);
using AlDelFn = void (*)(int, const uint32_t*);
using AlBufferDataFn = void (*)(uint32_t, int, const void*, int, int);
using AlSourceiFn = void (*)(uint32_t, int, int);
using AlSourcefFn = void (*)(uint32_t, int, float);
using AlSource3fFn = void (*)(uint32_t, int, float, float, float);
using AlSourceOpFn = void (*)(uint32_t);
using AlGetSourceiFn = void (*)(uint32_t, int, int*);

QString packKey(const QString& modId, const QString& packId)
{
    return modId + QLatin1Char('\0') + packId;
}

} // namespace

Audio::Audio(const mods::Packs* packs) : m_packs(packs) {}

Audio::~Audio()
{
    QMutexLocker locked(&m_lock);
    for (const VoiceRecord& v : qAsConst(m_voices))
        deleteAlSourceLocked(v.alSource);
    for (const SoundRecord& s : qAsConst(m_sounds))
        deleteAlBufferLocked(s.alBuffer);
    m_voices.clear();
    m_sounds.clear();
}

void Audio::setPacks(const mods::Packs* packs)
{
    QMutexLocker locked(&m_lock);
    m_packs = packs;
}

void Audio::ensureOpenAlLocked()
{
    if (m_alProbed)
        return;
    m_alProbed = true;
#ifdef _WIN32
    m_alLib = os::loadModule(QStringLiteral("OpenAL32.dll"), true);
#else
    m_alLib = os::loadModule(QStringLiteral("libopenal.so.1"), true);
#endif
    if (!m_alLib)
        return;
    m_fnGetCtx = os::symbol(m_alLib, "alcGetCurrentContext");
    m_fnGenBuffers = os::symbol(m_alLib, "alGenBuffers");
    m_fnDeleteBuffers = os::symbol(m_alLib, "alDeleteBuffers");
    m_fnBufferData = os::symbol(m_alLib, "alBufferData");
    m_fnGenSources = os::symbol(m_alLib, "alGenSources");
    m_fnDeleteSources = os::symbol(m_alLib, "alDeleteSources");
    m_fnSourcei = os::symbol(m_alLib, "alSourcei");
    m_fnSourcef = os::symbol(m_alLib, "alSourcef");
    m_fnSource3f = os::symbol(m_alLib, "alSource3f");
    m_fnSourcePlay = os::symbol(m_alLib, "alSourcePlay");
    m_fnSourceStop = os::symbol(m_alLib, "alSourceStop");
    m_fnGetSourcei = os::symbol(m_alLib, "alGetSourcei");
}

void Audio::deleteAlSourceLocked(uint32_t src)
{
    if (!src || !m_fnGetCtx || !reinterpret_cast<AlcGetCurrentContextFn>(m_fnGetCtx)())
        return;
    if (m_fnSourceStop)
        reinterpret_cast<AlSourceOpFn>(m_fnSourceStop)(src);
    if (m_fnDeleteSources)
        reinterpret_cast<AlDelFn>(m_fnDeleteSources)(1, &src);
}

void Audio::deleteAlBufferLocked(uint32_t buf)
{
    if (!buf || !m_fnGetCtx || !reinterpret_cast<AlcGetCurrentContextFn>(m_fnGetCtx)())
        return;
    if (m_fnDeleteBuffers)
        reinterpret_cast<AlDelFn>(m_fnDeleteBuffers)(1, &buf);
}

uint32_t Audio::channelCap(uint32_t channel) const
{
    if (channel == OSM_AUDIO_VOICE)
        return kMaxVoiceChannelsPerMod;
    if (channel == OSM_AUDIO_KLAXON)
        return kMaxKlaxonChannelsPerMod;
    return kMaxSfxVoicesPerMod;
}

uint32_t Audio::countVoicesLocked(const QString& modId, uint32_t channel) const
{
    uint32_t n = 0;
    for (const VoiceRecord& v : m_voices)
        if (v.modId == modId && v.channel == channel)
            ++n;
    return n;
}

OsmSound Audio::load(const QString& modId, const QString& packId, const QString& file, uint32_t channel)
{
    if (!m_packs || modId.isEmpty() || file.isEmpty())
        return 0;
    const QByteArray bytes = m_packs->readFileForMod(modId, packId, file, kMaxClipBytes);
    if (bytes.isEmpty())
        return 0;
    return loadBytes(modId, packId.isEmpty() ? modId : packId, file, bytes, channel);
}

OsmSound Audio::loadBytes(const QString& modId, const QString& packId, const QString& file, const QByteArray& bytes, uint32_t channel)
{
    if (modId.isEmpty() || bytes.isEmpty() || uint32_t(bytes.size()) > kMaxClipBytes)
        return 0;
    if (channel > OSM_AUDIO_SFX)
        return 0;

    uint32_t pcmChannels = 0;
    uint32_t pcmSampleRate = 0;
    std::vector<int16_t> pcmSamples;
    const bool isOgg = bytes.size() >= 4 && std::memcmp(bytes.constData(), "OggS", 4) == 0;
    if (isOgg) {
        int ch = 0;
        int sr = 0;
        short* decodedOut = nullptr;
        const int frames = stb_vorbis_decode_memory(reinterpret_cast<const unsigned char*>(bytes.constData()), int(bytes.size()), &ch, &sr, &decodedOut);
        if (frames <= 0 || !decodedOut || ch < 1 || ch > 2 || sr <= 0) {
            std::free(decodedOut);
            Q_UNUSED(file);
            return 0;
        }
        const size_t sampleCount = size_t(frames) * size_t(ch);
        pcmSamples.assign(decodedOut, decodedOut + sampleCount);
        std::free(decodedOut);
        pcmChannels = uint32_t(ch);
        pcmSampleRate = uint32_t(sr);
    } else {
        drydock_wav::DecodedWav wav;
        if (!drydock_wav::decodeMemory(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()), &wav)) {
            Q_UNUSED(file);
            return 0;
        }
        pcmChannels = wav.channels;
        pcmSampleRate = wav.sampleRate;
        pcmSamples = std::move(wav.samples);
    }
    const double durationSec = (pcmChannels > 0 && pcmSampleRate > 0) ? double(pcmSamples.size() / pcmChannels) / double(pcmSampleRate) : 0.0;

    QMutexLocker locked(&m_lock);
    const QString pk = packKey(modId, packId);
    const uint64_t used = m_packBytes.value(pk, 0);
    if (used + uint64_t(bytes.size()) > kMaxPackBytes)
        return 0;

    uint32_t alBuf = 0;
    ensureOpenAlLocked();
    if (m_fnGetCtx && reinterpret_cast<AlcGetCurrentContextFn>(m_fnGetCtx)() && m_fnGenBuffers && m_fnBufferData) {
        reinterpret_cast<AlGenFn>(m_fnGenBuffers)(1, &alBuf);
        if (alBuf) {
            const int fmt = (pcmChannels == 1) ? kAlFormatMono16 : kAlFormatStereo16;
            reinterpret_cast<AlBufferDataFn>(m_fnBufferData)(alBuf, fmt, pcmSamples.data(), int(pcmSamples.size() * sizeof(int16_t)), int(pcmSampleRate));
        }
    }

    const OsmSound id = m_nextSound++;
    SoundRecord rec;
    rec.modId = modId;
    rec.packId = packId;
    rec.channel = channel;
    rec.bytes = uint32_t(bytes.size());
    rec.alBuffer = alBuf;
    rec.durationSec = durationSec;
    m_sounds.insert(id, rec);
    m_packBytes[pk] = used + uint64_t(bytes.size());
    return id;
}

uint32_t Audio::play(const QString& modId, OsmSound sound, OsmShip ship, const float at[3], float gain, float pitch, uint32_t loop)
{
    QMutexLocker locked(&m_lock);
    const auto sit = m_sounds.constFind(sound);
    if (sit == m_sounds.constEnd() || sit->modId != modId)
        return 0;

    if (countVoicesLocked(modId, sit->channel) >= channelCap(sit->channel)) {
        if (sit->channel == OSM_AUDIO_VOICE || sit->channel == OSM_AUDIO_KLAXON) {
            // Replace the oldest active voice/klaxon on this channel (matching Preview mod-audio.ts).
            auto oldest = m_voices.end();
            for (auto vit = m_voices.begin(); vit != m_voices.end(); ++vit) {
                if (vit->modId == modId && vit->channel == sit->channel) {
                    if (oldest == m_voices.end() || vit.key() < oldest.key())
                        oldest = vit;
                }
            }
            if (oldest != m_voices.end()) {
                deleteAlSourceLocked(oldest->alSource);
                m_voices.erase(oldest);
            }
        } else {
            return 0;
        }
    }

    const float clampedGain = std::clamp(std::isfinite(gain) ? gain : 0.f, 0.f, 4.f);
    const float clampedPitch = std::clamp(std::isfinite(pitch) ? pitch : 1.f, 0.25f, 4.f);

    uint32_t alSrc = 0;
    ensureOpenAlLocked();
    if (sit->alBuffer && m_fnGetCtx && reinterpret_cast<AlcGetCurrentContextFn>(m_fnGetCtx)() && m_fnGenSources && m_fnSourcei && m_fnSourcef && m_fnSourcePlay) {
        reinterpret_cast<AlGenFn>(m_fnGenSources)(1, &alSrc);
        if (alSrc) {
            reinterpret_cast<AlSourceiFn>(m_fnSourcei)(alSrc, kAlBuffer, int(sit->alBuffer));
            reinterpret_cast<AlSourceiFn>(m_fnSourcei)(alSrc, kAlLooping, loop ? 1 : 0);
            reinterpret_cast<AlSourcefFn>(m_fnSourcef)(alSrc, kAlGain, clampedGain);
            reinterpret_cast<AlSourcefFn>(m_fnSourcef)(alSrc, kAlPitch, clampedPitch);
            if (at && m_fnSource3f)
                reinterpret_cast<AlSource3fFn>(m_fnSource3f)(alSrc, kAlPosition, at[0], at[1], at[2]);
            reinterpret_cast<AlSourceOpFn>(m_fnSourcePlay)(alSrc);
        }
    }

    const uint32_t voiceId = m_nextVoice++;
    VoiceRecord vr;
    vr.modId = modId;
    vr.sound = sound;
    vr.ship = ship;
    vr.channel = sit->channel;
    vr.alSource = alSrc;
    vr.gain = clampedGain;
    vr.pitch = clampedPitch;
    vr.loop = loop != 0;
    vr.startedAt = m_lastNowSec;
    vr.durationSec = sit->durationSec;
    m_voices.insert(voiceId, vr);
    return voiceId;
}

void Audio::stop(const QString& modId, uint32_t voice)
{
    QMutexLocker locked(&m_lock);
    const auto it = m_voices.find(voice);
    if (it == m_voices.end() || it->modId != modId)
        return;
    deleteAlSourceLocked(it->alSource);
    m_voices.erase(it);
}

void Audio::set(const QString& modId, uint32_t voice, float gain, float pitch)
{
    QMutexLocker locked(&m_lock);
    const auto it = m_voices.find(voice);
    if (it == m_voices.end() || it->modId != modId)
        return;
    it->gain = std::clamp(std::isfinite(gain) ? gain : 0.f, 0.f, 4.f);
    it->pitch = std::clamp(std::isfinite(pitch) ? pitch : 1.f, 0.25f, 4.f);
    if (it->alSource && m_fnSourcef && m_fnGetCtx && reinterpret_cast<AlcGetCurrentContextFn>(m_fnGetCtx)()) {
        reinterpret_cast<AlSourcefFn>(m_fnSourcef)(it->alSource, kAlGain, it->gain);
        reinterpret_cast<AlSourcefFn>(m_fnSourcef)(it->alSource, kAlPitch, it->pitch);
    }
}

void Audio::freeSound(const QString& modId, OsmSound sound)
{
    QMutexLocker locked(&m_lock);
    const auto sit = m_sounds.find(sound);
    if (sit == m_sounds.end() || sit->modId != modId)
        return;
    for (auto vit = m_voices.begin(); vit != m_voices.end();) {
        if (vit->sound == sound) {
            deleteAlSourceLocked(vit->alSource);
            vit = m_voices.erase(vit);
        } else {
            ++vit;
        }
    }
    const QString pk = packKey(sit->modId, sit->packId);
    const uint64_t prev = m_packBytes.value(pk, 0);
    m_packBytes[pk] = prev > sit->bytes ? (prev - sit->bytes) : 0;
    deleteAlBufferLocked(sit->alBuffer);
    m_sounds.erase(sit);
}

void Audio::muteStockAlert(const QString& modId, OsmShip ship, uint32_t mask, double nowSec)
{
    QMutexLocker locked(&m_lock);
    const uint32_t clean = mask & (OSM_ALERT_RED | OSM_ALERT_YELLOW | OSM_ALERT_GREEN);
    if (!clean) {
        m_mutes[modId].remove(ship);
        return;
    }
    m_mutes[modId].insert(ship, {clean, nowSec + kMuteTimeoutSec});
}

uint32_t Audio::mutedAlertMask(OsmShip ship, double nowSec) const
{
    QMutexLocker locked(&m_lock);
    uint32_t mask = 0;
    for (auto mit = m_mutes.cbegin(); mit != m_mutes.cend(); ++mit) {
        const auto sit = mit->constFind(ship);
        if (sit != mit->constEnd() && sit->expiresAt > nowSec)
            mask |= sit->mask;
    }
    return mask;
}

void Audio::stopRawAlSource(uint32_t alSource)
{
    if (!alSource)
        return;
    QMutexLocker locked(&m_lock);
    ensureOpenAlLocked();
    if (!m_fnGetCtx || !reinterpret_cast<AlcGetCurrentContextFn>(m_fnGetCtx)() || !m_fnGetSourcei || !m_fnSourceStop)
        return;
    int state = 0;
    reinterpret_cast<AlGetSourceiFn>(m_fnGetSourcei)(alSource, kAlSourceState, &state);
    if (state == kAlPlaying)
        reinterpret_cast<AlSourceOpFn>(m_fnSourceStop)(alSource);
}

void Audio::tick(double nowSec)
{
    QMutexLocker locked(&m_lock);
    m_lastNowSec = nowSec;
    for (auto mit = m_mutes.begin(); mit != m_mutes.end();) {
        for (auto sit = mit->begin(); sit != mit->end();) {
            if (sit->expiresAt <= nowSec)
                sit = mit->erase(sit);
            else
                ++sit;
        }
        if (mit->isEmpty())
            mit = m_mutes.erase(mit);
        else
            ++mit;
    }

    const bool hasOpenAl = m_fnGetSourcei && m_fnGetCtx && reinterpret_cast<AlcGetCurrentContextFn>(m_fnGetCtx)();
    for (auto vit = m_voices.begin(); vit != m_voices.end();) {
        if (!vit->loop) {
            if (vit->alSource && hasOpenAl) {
                int state = 0;
                reinterpret_cast<AlGetSourceiFn>(m_fnGetSourcei)(vit->alSource, kAlSourceState, &state);
                if (state != kAlPlaying) {
                    deleteAlSourceLocked(vit->alSource);
                    vit = m_voices.erase(vit);
                    continue;
                }
            } else if (!vit->alSource && vit->durationSec > 0.0 && nowSec >= vit->startedAt + vit->durationSec) {
                vit = m_voices.erase(vit);
                continue;
            }
        }
        ++vit;
    }
}

void Audio::stopMod(const QString& modId)
{
    QMutexLocker locked(&m_lock);
    m_mutes.remove(modId);
    for (auto vit = m_voices.begin(); vit != m_voices.end();) {
        if (vit->modId == modId) {
            deleteAlSourceLocked(vit->alSource);
            vit = m_voices.erase(vit);
        } else {
            ++vit;
        }
    }
    for (auto sit = m_sounds.begin(); sit != m_sounds.end();) {
        if (sit->modId == modId) {
            deleteAlBufferLocked(sit->alBuffer);
            sit = m_sounds.erase(sit);
        } else {
            ++sit;
        }
    }
    const QString prefix = modId + QLatin1Char('\0');
    for (auto pit = m_packBytes.begin(); pit != m_packBytes.end();) {
        if (pit.key().startsWith(prefix))
            pit = m_packBytes.erase(pit);
        else
            ++pit;
    }
}

bool Audio::isVoicePlayingLocked(const VoiceRecord& v, bool hasOpenAl) const
{
    if (v.alSource && hasOpenAl) {
        int state = 0;
        reinterpret_cast<AlGetSourceiFn>(m_fnGetSourcei)(v.alSource, kAlSourceState, &state);
        return state == kAlPlaying;
    }
    if (!v.alSource) {
        if (v.loop || v.durationSec <= 0.0)
            return true;
        return m_lastNowSec < v.startedAt + v.durationSec;
    }
    return false;
}

uint32_t Audio::activeVoiceCount(const QString& modId, uint32_t channel) const
{
    QMutexLocker locked(&m_lock);
    return countVoicesLocked(modId, channel);
}

bool Audio::isPlaying(uint32_t voice) const
{
    QMutexLocker locked(&m_lock);
    const auto it = m_voices.constFind(voice);
    if (it == m_voices.constEnd())
        return false;
    const bool hasOpenAl = m_fnGetSourcei && m_fnGetCtx && reinterpret_cast<AlcGetCurrentContextFn>(m_fnGetCtx)();
    return isVoicePlayingLocked(it.value(), hasOpenAl);
}

bool Audio::isVoiceActive() const
{
    QMutexLocker locked(&m_lock);
    const bool hasOpenAl = m_fnGetSourcei && m_fnGetCtx && reinterpret_cast<AlcGetCurrentContextFn>(m_fnGetCtx)();
    for (auto it = m_voices.cbegin(); it != m_voices.cend(); ++it) {
        if (it->channel == OSM_AUDIO_VOICE && isVoicePlayingLocked(it.value(), hasOpenAl))
            return true;
    }
    return false;
}

} // namespace game

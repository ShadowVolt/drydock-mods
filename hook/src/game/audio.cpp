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
constexpr int kAlSourceRelative = 0x202;
constexpr int kAlSourceState = 0x1010;
constexpr int kAlPlaying = 0x1012;
constexpr int kAlReferenceDistance = 0x1020;
constexpr int kAlRolloffFactor = 0x1021;
constexpr int kAlMaxDistance = 0x1023;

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

uint64_t frameKey(uint32_t frameKind, uint32_t frameHandle)
{
    return (uint64_t(frameKind) << 32) | uint64_t(frameHandle);
}

bool isSpatialPoolChannel(uint32_t channel)
{
    return channel == OSM_AUDIO_AMBIENT || channel == OSM_AUDIO_CHATTER;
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

void Audio::setFrameMatrix(uint32_t frameKind, uint32_t frameHandle, const double model[16])
{
    if (!frameKind || (!frameHandle && frameKind != OSM_FRAME_WORLD))
        return;
    QMutexLocker locked(&m_lock);
    const uint64_t key = frameKey(frameKind, frameHandle);
    if (!model) {
        m_frameMatrices.remove(key);
        return;
    }
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(model[i]))
            return;
    }
    FrameMatrix fm;
    std::memcpy(fm.m, model, sizeof(fm.m));
    m_frameMatrices.insert(key, fm);

    const bool hasOpenAl = m_fnSource3f && m_fnGetCtx && reinterpret_cast<AlcGetCurrentContextFn>(m_fnGetCtx)();
    for (VoiceRecord& v : m_voices) {
        if (!v.trackFrame || !v.hasLocalPos || v.frameKind != frameKind || v.frameHandle != frameHandle)
            continue;
        transformToListenerSpace(fm.m, v.localPos, v.listenerPos);
        if (v.alSource && hasOpenAl)
            reinterpret_cast<AlSource3fFn>(m_fnSource3f)(v.alSource, kAlPosition, v.listenerPos[0], v.listenerPos[1], v.listenerPos[2]);
    }
}

void Audio::transformToListenerSpace(const double model[16], const float local[3], float out[3])
{
    if (!out)
        return;
    const double x = (local && std::isfinite(local[0])) ? double(local[0]) : 0.0;
    const double y = (local && std::isfinite(local[1])) ? double(local[1]) : 0.0;
    const double z = (local && std::isfinite(local[2])) ? double(local[2]) : 0.0;
    if (!model) {
        out[0] = float(x);
        out[1] = float(y);
        out[2] = float(z);
        return;
    }
    const double ox = model[0] * x + model[4] * y + model[8] * z + model[12];
    const double oy = model[1] * x + model[5] * y + model[9] * z + model[13];
    const double oz = model[2] * x + model[6] * y + model[10] * z + model[14];
    out[0] = std::isfinite(ox) ? float(ox) : 0.f;
    out[1] = std::isfinite(oy) ? float(oy) : 0.f;
    out[2] = std::isfinite(oz) ? float(oz) : 0.f;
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

uint32_t Audio::countSpatialAmbientChatterLocked() const
{
    uint32_t n = 0;
    for (const VoiceRecord& v : m_voices)
        if (isSpatialPoolChannel(v.channel))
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
    if (channel > OSM_AUDIO_CHATTER)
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

uint32_t Audio::playInternal(const QString& modId, OsmSound sound, OsmShip ship, uint32_t frameKind, uint32_t frameHandle,
                             const float at[3], bool transformFrame, float gain, float pitch, uint32_t loop)
{
    QMutexLocker locked(&m_lock);
    const auto sit = m_sounds.constFind(sound);
    if (sit == m_sounds.constEnd() || sit->modId != modId)
        return 0;

    if (isSpatialPoolChannel(sit->channel)) {
        // Hard global cap <= 16 across pooled ambient + chatter voices; never evict VOICE/KLAXON/SFX.
        if (countSpatialAmbientChatterLocked() >= kMaxSpatialAmbientChatterVoices)
            return 0;
    } else if (countVoicesLocked(modId, sit->channel) >= channelCap(sit->channel)) {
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

    float localPos[3] = {0.f, 0.f, 0.f};
    float finalPos[3] = {0.f, 0.f, 0.f};
    const bool hasPos = (at != nullptr);
    if (hasPos) {
        localPos[0] = std::isfinite(at[0]) ? at[0] : 0.f;
        localPos[1] = std::isfinite(at[1]) ? at[1] : 0.f;
        localPos[2] = std::isfinite(at[2]) ? at[2] : 0.f;
        if (transformFrame && frameKind != 0 && (frameHandle != 0 || frameKind == OSM_FRAME_WORLD)) {
            const auto mit = m_frameMatrices.constFind(frameKey(frameKind, frameHandle));
            transformToListenerSpace((mit != m_frameMatrices.constEnd()) ? mit->m : nullptr, localPos, finalPos);
        } else {
            transformToListenerSpace(nullptr, localPos, finalPos);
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
            if (hasPos) {
                reinterpret_cast<AlSourceiFn>(m_fnSourcei)(alSrc, kAlSourceRelative, 0);
                reinterpret_cast<AlSourcefFn>(m_fnSourcef)(alSrc, kAlReferenceDistance, kRefDistanceFt);
                reinterpret_cast<AlSourcefFn>(m_fnSourcef)(alSrc, kAlMaxDistance, kMaxDistanceFt);
                reinterpret_cast<AlSourcefFn>(m_fnSourcef)(alSrc, kAlRolloffFactor, kRolloffFactor);
                if (m_fnSource3f)
                    reinterpret_cast<AlSource3fFn>(m_fnSource3f)(alSrc, kAlPosition, finalPos[0], finalPos[1], finalPos[2]);
            } else {
                reinterpret_cast<AlSourceiFn>(m_fnSourcei)(alSrc, kAlSourceRelative, 1);
                if (m_fnSource3f)
                    reinterpret_cast<AlSource3fFn>(m_fnSource3f)(alSrc, kAlPosition, 0.f, 0.f, 0.f);
            }
            reinterpret_cast<AlSourceOpFn>(m_fnSourcePlay)(alSrc);
        }
    }

    const uint32_t voiceId = m_nextVoice++;
    VoiceRecord vr;
    vr.modId = modId;
    vr.sound = sound;
    vr.ship = ship;
    vr.frameKind = frameKind;
    vr.frameHandle = frameHandle;
    vr.hasLocalPos = hasPos;
    vr.trackFrame = transformFrame && hasPos && frameKind != 0 && (frameHandle != 0 || frameKind == OSM_FRAME_WORLD);
    vr.localPos[0] = localPos[0];
    vr.localPos[1] = localPos[1];
    vr.localPos[2] = localPos[2];
    vr.listenerPos[0] = finalPos[0];
    vr.listenerPos[1] = finalPos[1];
    vr.listenerPos[2] = finalPos[2];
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

uint32_t Audio::play(const QString& modId, OsmSound sound, OsmShip ship, const float at[3], float gain, float pitch, uint32_t loop)
{
    return playInternal(modId, sound, ship, OSM_FRAME_SHIP, ship, at, ship != 0, gain, pitch, loop);
}

uint32_t Audio::playIn(const QString& modId, OsmSound sound, uint32_t frameKind, uint32_t frameHandle, const float at[3], float gain, float pitch, uint32_t flags)
{
    if (frameKind < OSM_FRAME_SHIP || frameKind > OSM_FRAME_WORLD)
        return 0;
    const OsmShip ship = (frameKind == OSM_FRAME_SHIP) ? frameHandle : 0;
    return playInternal(modId, sound, ship, frameKind, frameHandle, at, true, gain, pitch, flags & 1u);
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

bool Audio::lastVoicePosition(uint32_t voice, float out[3]) const
{
    if (!out)
        return false;
    QMutexLocker locked(&m_lock);
    const auto it = m_voices.constFind(voice);
    if (it == m_voices.constEnd())
        return false;
    out[0] = it->listenerPos[0];
    out[1] = it->listenerPos[1];
    out[2] = it->listenerPos[2];
    return true;
}

bool Audio::voiceFrame(uint32_t voice, uint32_t* frameKind, uint32_t* frameHandle) const
{
    QMutexLocker locked(&m_lock);
    const auto it = m_voices.constFind(voice);
    if (it == m_voices.constEnd())
        return false;
    if (frameKind)
        *frameKind = it->frameKind;
    if (frameHandle)
        *frameHandle = it->frameHandle;
    return true;
}

} // namespace game

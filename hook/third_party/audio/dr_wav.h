// SPDX-License-Identifier: MIT
// Clean-room minimal single-header WAV decoder (PCM 8/16/24/32-bit int and IEEE 32-bit float).
// Zero external dependencies, zero GPL/LGPL.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace drydock_wav {

struct DecodedWav
{
    uint32_t sampleRate = 0;
    uint16_t channels = 0;
    std::vector<int16_t> samples; // interleaved 16-bit PCM
};

inline bool readU16Le(const uint8_t* p, size_t n, size_t off, uint16_t* out)
{
    if (off + 2 > n)
        return false;
    *out = uint16_t(p[off]) | (uint16_t(p[off + 1]) << 8);
    return true;
}

inline bool readU32Le(const uint8_t* p, size_t n, size_t off, uint32_t* out)
{
    if (off + 4 > n)
        return false;
    *out = uint32_t(p[off]) | (uint32_t(p[off + 1]) << 8) | (uint32_t(p[off + 2]) << 16) | (uint32_t(p[off + 3]) << 24);
    return true;
}

// Some WAV files have MP3 sound inside (format 0x55): where that is in the file. False for any other.
inline bool findMp3(const uint8_t* data, size_t size, size_t* at, size_t* length)
{
    if (!data || size < 12 || std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0)
        return false;
    bool isMp3 = false;
    for (size_t pos = 12; pos + 8 <= size;) {
        uint32_t chunkSize = 0;
        readU32Le(data, size, pos + 4, &chunkSize);
        const size_t payload = pos + 8;
        const size_t there = std::min(size_t(chunkSize), size - payload); // some tell more than there is
        if (std::memcmp(data + pos, "fmt ", 4) == 0) {
            uint16_t format = 0;
            isMp3 = there >= 2 && readU16Le(data, size, payload, &format) && format == 0x55;
        } else if (std::memcmp(data + pos, "data", 4) == 0) {
            *at = payload;
            *length = there;
            return isMp3 && there > 0;
        }
        pos = payload + there + (there & 1u);
    }
    return false;
}

inline bool decodeMemory(const uint8_t* data, size_t size, DecodedWav* out)
{
    if (!data || !out || size < 44)
        return false;
    if (std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0)
        return false;

    uint16_t audioFormat = 0;
    uint16_t channels = 0;
    uint32_t sampleRate = 0;
    uint16_t bitsPerSample = 0;
    const uint8_t* pcmPtr = nullptr;
    uint32_t pcmBytes = 0;

    size_t pos = 12;
    while (pos + 8 <= size) {
        uint32_t chunkSize = 0;
        if (!readU32Le(data, size, pos + 4, &chunkSize))
            return false;
        const size_t payload = pos + 8;
        if (payload + size_t(chunkSize) > size)
            return false;
        if (std::memcmp(data + pos, "fmt ", 4) == 0 && chunkSize >= 16) {
            if (!readU16Le(data, size, payload, &audioFormat) ||
                !readU16Le(data, size, payload + 2, &channels) ||
                !readU32Le(data, size, payload + 4, &sampleRate) ||
                !readU16Le(data, size, payload + 14, &bitsPerSample)) {
                return false;
            }
        } else if (std::memcmp(data + pos, "data", 4) == 0) {
            pcmPtr = data + payload;
            pcmBytes = chunkSize;
        }
        pos = payload + size_t(chunkSize) + (size_t(chunkSize) & 1u);
    }

    if (!pcmPtr || pcmBytes == 0 || channels == 0 || channels > 2 || sampleRate == 0)
        return false;

    out->sampleRate = sampleRate;
    out->channels = channels;
    out->samples.clear();

    if (audioFormat == 1 && bitsPerSample == 16) {
        const size_t count = size_t(pcmBytes) / 2;
        out->samples.resize(count);
        std::memcpy(out->samples.data(), pcmPtr, count * 2);
        return true;
    }
    if (audioFormat == 1 && bitsPerSample == 8) {
        out->samples.resize(pcmBytes);
        for (size_t i = 0; i < pcmBytes; ++i)
            out->samples[i] = int16_t((int(pcmPtr[i]) - 128) * 256);
        return true;
    }
    if (audioFormat == 1 && bitsPerSample == 24) {
        const size_t count = size_t(pcmBytes) / 3;
        out->samples.resize(count);
        for (size_t i = 0; i < count; ++i) {
            const int32_t v = int32_t((uint32_t(pcmPtr[i * 3]) << 8) | (uint32_t(pcmPtr[i * 3 + 1]) << 16) | (uint32_t(pcmPtr[i * 3 + 2]) << 24)) >> 16;
            out->samples[i] = int16_t(std::clamp(v, -32768, 32767));
        }
        return true;
    }
    if (audioFormat == 1 && bitsPerSample == 32) {
        const size_t count = size_t(pcmBytes) / 4;
        out->samples.resize(count);
        for (size_t i = 0; i < count; ++i) {
            int32_t v = 0;
            std::memcpy(&v, pcmPtr + i * 4, 4);
            out->samples[i] = int16_t(v >> 16);
        }
        return true;
    }
    if (audioFormat == 3 && bitsPerSample == 32) {
        const size_t count = size_t(pcmBytes) / 4;
        out->samples.resize(count);
        for (size_t i = 0; i < count; ++i) {
            float f = 0.f;
            std::memcpy(&f, pcmPtr + i * 4, 4);
            f = std::clamp(f, -1.f, 1.f);
            out->samples[i] = int16_t(f * 32767.f);
        }
        return true;
    }
    return false;
}

} // namespace drydock_wav

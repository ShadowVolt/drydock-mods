// SPDX-License-Identifier: MIT
// Sandboxed writable per-mod persistent key-value storage (OSM API 1.3, uses: "storage").
#pragma once

#include <QDir>
#include <QString>

#include <cstdint>
#include <memory>

namespace mods {

class Storage
{
public:
    static constexpr uint32_t kMaxKeyBytes = 524288u;
    static constexpr uint64_t kMaxTotalBytes = 8388608ull;
    static constexpr uint32_t kMaxKeys = 1024u;
    static constexpr uint32_t kMaxKeyLen = 96u;

    Storage();
    explicit Storage(const QDir& root);
    ~Storage();

    Storage(const Storage&) = delete;
    Storage& operator=(const Storage&) = delete;

    void setRoot(const QDir& root);
    uint32_t get(const QString& modId, const QString& key, uint8_t* out, uint32_t most) const;
    uint32_t set(const QString& modId, const QString& key, const uint8_t* data, uint32_t len);
    uint32_t del(const QString& modId, const QString& key);
    uint32_t list(const QString& modId, const QString& prefix, char* out, uint32_t stride, uint32_t most) const;

    // Blocks until all queued writes/deletes for `modId` (or all mods) are atomically persisted.
    void flush(const QString& modId);
    void flushAll();
    void stopMod(const QString& modId);

    static bool isValidModId(const QString& modId);
    static bool isValidKey(const QString& key);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace mods

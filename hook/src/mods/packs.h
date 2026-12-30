// SPDX-License-Identifier: MIT
// Read-only registry for installed signed asset packs ("kind": "assets").
#pragma once

#include <QByteArray>
#include <QDir>
#include <QHash>
#include <QMutex>
#include <QString>
#include <QStringList>

#include <cstdint>

namespace mods {

class Packs
{
public:
    static constexpr uint64_t kMaxPackBytes = 32ull * 1024ull * 1024ull;
    static constexpr uint32_t kMaxFileBytes = 4u * 1024u * 1024u;

    Packs() = default;

    // Registers a validated pack directory. Returns false if total bytes exceed kMaxPackBytes.
    bool registerPack(const QString& packId, const QString& packType, const QDir& folder, bool isSigned, const QHash<QString, QByteArray>& files);
    // Registers a code mod's own folder for private read-only asset reads (never listed by list()).
    bool registerModFolder(const QString& modId, const QDir& folder, bool isSigned, const QHash<QString, QByteArray>& files);
    void clear();

    QStringList list(const QString& packType) const;
    QByteArray readFile(const QString& packId, const QString& file, uint32_t maxBytes) const;
    QByteArray readFileForMod(const QString& modId, const QString& packId, const QString& file, uint32_t maxBytes) const;

    static bool isSafeFileName(const QString& file);

private:
    struct Entry
    {
        QString id;
        QString type;
        QDir folder;
        bool isSigned = false;
        QHash<QString, QByteArray> files;
        uint64_t totalBytes = 0;
    };

    QByteArray readFromEntry(const Entry& e, const QString& file, uint32_t maxBytes) const;

    mutable QMutex m_lock;
    QHash<QString, Entry> m_packs;
    QHash<QString, Entry> m_modFolders;
};

} // namespace mods

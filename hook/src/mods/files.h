// SPDX-License-Identifier: MIT
// Strict sandbox for user-selected mod asset folders (API 1.2 osm_files / osm_file_read / music).
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <cstdint>

namespace FolderSandbox {

inline constexpr uint32_t kMaxEntries = 1024u;
inline constexpr int kMaxDepth = 3;
inline constexpr uint32_t kMaxReadBytes = 4u * 1024u * 1024u;
inline constexpr uint64_t kMaxFileBytes = 64ull * 1024ull * 1024ull;

// Lists allowlisted relative forward-slash file paths (up to depth 3, max 1,024 entries), sorted lexicographically.
bool listFiles(const QString& rootDir, QStringList* outNames, QString* err = nullptr);

// Reads up to min(maxBytes, 4 MB) starting at `offset` from a sandboxed file after validating path, containment, and magic bytes.
bool readFile(const QString& rootDir, const QString& relName, uint32_t offset, QByteArray* out, uint32_t maxBytes, QString* err = nullptr);

} // namespace FolderSandbox

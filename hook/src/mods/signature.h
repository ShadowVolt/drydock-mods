// SPDX-License-Identifier: MIT
// Whether a mod is what was approved: mod.sig over the bytes of mod.json, and each file by the sha256 there (api/manifest.md, mod.sig). With Windows' own
// cryptography (bcrypt.dll). tools/sign.mjs signs, and Drydock checks the same (packages/app/src/main/mods.ts there).
#pragma once

#include <QByteArray>
#include <QDir>
#include <QString>

namespace mods {

struct TrustedKey
{
    const char* label;
    const char* hex128;
};

extern const TrustedKey kTrustedKeys[];
extern const int kTrustedKeyCount;

// The public half of the primary mods key, x and y, 64 bytes; aliased to kTrustedKeys[0].hex128.
extern const char* const kModsKeyHex;

enum class Signed { Yes, No, Broken };

// `why` has a reason with Broken. `publicKey`: 64 bytes. `signerLabel` (optional) is set when Signed::Yes matches a trusted key.
Signed checkMod(const QDir& mod, const QByteArray& publicKey, QString* why, QString* signerLabel = nullptr);

// Checks `mod` against all keys in kTrustedKeys in order. Missing mod.sig -> Signed::No.
// First matching key verifies file hashes once and returns Signed::Yes with `*signerLabel` set.
Signed checkModTrusted(const QDir& mod, QString* why, QString* signerLabel = nullptr);

} // namespace mods

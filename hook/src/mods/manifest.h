// SPDX-License-Identifier: MIT
// mod.json, as api/manifest.md and api/manifest.schema.json have it (API 1.3).
// Fields that aren't known are left out; a wrong one refuses the mod or asset pack.
#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

#include <cstdint>
#include <optional>

namespace mods {

enum Use : uint32_t {
    UseShip = 1,
    UseContacts = 2,
    UseEvents = 4,
    UsePanels = 8,
    UseHolograms = 16,
    UseMixins = 32,
    UseShape = 64,
    // API 1.1
    UseAudio = 128,
    UseEffects = 256,
    UseLights = 512,
    UseParts = 1024,
    UsePacks = 2048,
    // API 1.2
    UseView = 4096,
    UseStarmap = 8192,
    UseCombat = 16384,
    UseMusic = 32768,
    UseFiles = 65536,
    // API 1.3
    UseActors = 131072,
    UseWorld = 262144,
    UseUi = 524288,
    UseStorage = 1048576,
};

struct DisplayKind
{
    QString kind;
    bool hologram = false;
};

struct Choice
{
    QString value, name;
};

struct Option
{
    QString id, name, description, byDefault;
    QString type = QStringLiteral("choice"); // "choice", "folder", or "pack-ref"
    QString packType;                        // for "pack-ref": "voice", "klaxon", "models", "displays", "npc"
    QVector<Choice> choices;
};

struct Mixin
{
    QByteArray function;
    QStringList fingerprints;
    int order = 0;
    bool alone = false;
};

struct Manifest
{
    QString id, tagId, name, description, version;
    int apiMajor = 0, apiMinor = 0;
    QString kind;      // "mod" (default) or "assets"
    bool defaultEnabled = true; // API 1.3: false => opt-in (enabled iff id in mods.json on[] && id not in off[])
    QString packType;  // optional: "voice", "klaxon", "models", "displays", "npc"
    QVector<DisplayKind> displays;
    uint32_t uses = 0; // Use, added up
    QString native;      // Windows DLL, empty for null / asset packs
    QString nativeLinux; // Linux .so, empty for null / omitted
    QString preview;     // empty for none
    QString wasm;        // portable WebAssembly binary, empty for null / omitted
    QVector<Option> options;
    QVector<Mixin> mixins;
    QStringList runtimeHiddenPrefixes; // API 1.3 objects[].tag.prefix with runtime_hidden: true
    QHash<QString, QByteArray> files; // name to sha256, in lower-case hex

    bool isAssets() const { return kind == QLatin1String("assets"); }
    QString wasmBinary() const { return !wasm.isEmpty() ? wasm : preview; }
};

constexpr int kMostManifestBytes = 256 * 1024;

bool isReservedDisplayPackId(const QString& id);

// `why` says which field is wrong. For a mod built for a newer API than this hook has,
// only `id`, `name`, `version` and `api` are read: isNewer().
std::optional<Manifest> readManifest(const QByteArray& json, QString* why);
bool isNewer(const Manifest& mod); // or of another major version

} // namespace mods

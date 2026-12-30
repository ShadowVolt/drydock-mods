// SPDX-License-Identifier: MIT
// The tags in a part's group name (API 1.2). Independent families: display, anim, light, model.
// The form and order of refusals: api/manifest.md, Tags; tests: cases/tags.json.
#pragma once

#include <QHash>
#include <QString>

#include <cstdint>
#include <optional>

namespace ship {

// The kinds of display that the loaded mods have, and whether each is a hologram.
using Kinds = QHash<QString, bool>;

struct Tag
{
    int version = 1;
    QString pack; // empty: not of a pack's own
    QString kind;
    int look = 0;
    bool high = false;
    int scale100 = 100;
    int raise10 = 0;
    bool holo = false;
    bool up = false; // rises out of its plate; the face has to be level
};

struct AnimTag
{
    QString motion;  // spin, slide, hinge, bob, pulse
    QString axis;    // x, y, z (default z)
    int speed10 = 10; // integer tenths (spin: 1 deg/s per tick; others: 0.1 Hz per tick)
    int range10 = 10; // integer tenths (hinge: deg; slide/bob: ft; pulse: %)
    QString trigger; // always, pwr, ftl, alert, gear, seat, dmg (default always)
    QString pivot;   // c, lo, hi (default c)
};

struct LightTag
{
    QString rgbHex;  // 6 lowercase hex digits
    int rangeFt = 20;
    QString behavior; // on, pulse, flicker, alert, pwr, ftl, dmg (default on)
    std::optional<int> coneDeg;
};

struct ModelTag
{
    QString pack;    // non-hyphenated models pack id
    QString id;      // rig id in models.json
    QString trigger; // always, pwr, ftl, alert, gear, seat, dmg (default always)
};

struct AllTags
{
    std::optional<Tag> display;
    QString displayRefusal;
    std::optional<AnimTag> anim;
    std::optional<LightTag> light;
    std::optional<ModelTag> model;
};

// Fast check for whether a group name contains "#osd" or "#osm" in any case.
bool mayHaveTag(const QString& group);

// Fast check specifically for display tags (false when only non-display #osm1-anim/-light/-model/-x tokens are present).
bool mayHaveDisplayTag(const QString& group);

// Extracts the canonical key from a `#osm1-x-sys-<key>` marker token, or empty string if absent/unknown.
QString systemMarkerKey(const QString& group);

// Maps one of the 9 canonical system marker keys to its OSM_SYSTEM_* constant (0 if unknown).
uint32_t systemKindForMarkerKey(const QString& key);

// Parses all tag families independently. Malformed anim/light/model tokens and #osm1-x-* custom tokens never block display or other families.
AllTags parseAllTags(const QString& group, const Kinds& kinds);

// Display-family tag parser (API 1.0 + 1.1 + 1.2 compatible).
std::optional<Tag> parseTag(const QString& group, const Kinds& kinds, QString* refusal);

} // namespace ship

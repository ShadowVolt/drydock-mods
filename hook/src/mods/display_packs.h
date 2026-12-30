// SPDX-License-Identifier: MIT
// Declarative data-only display packs (displays.json) — parser, registry, and pure C++17 RGBA8888 renderer.
#pragma once

#include "osm.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mods {

struct DisplayRgb
{
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
};

struct DisplayPalette
{
    DisplayRgb bg;
    DisplayRgb primary;
    DisplayRgb accent;
    DisplayRgb warn;
    DisplayRgb crit;
    DisplayRgb text;
};

struct DisplayLook
{
    int id = 0;
    std::string name;
    DisplayPalette normal;
    bool hasHighContrast = false;
    DisplayPalette h;
};

struct DisplayColorRef
{
    enum class Slot : uint8_t { None, Bg, Primary, Accent, Warn, Crit, Text, Literal };
    Slot slot = Slot::None;
    DisplayRgb literal;
};

struct DisplayProjection
{
    float heightFt = 2.0f;
    float spinDps = 0.0f;
    float opacity = 0.85f;
    float tiltDeg = 0.0f;
};

struct DisplayImage
{
    uint32_t w = 0;
    uint32_t h = 0;
    std::vector<uint8_t> rgba; // w * h * 4 bytes, RGBA8888
};

struct DisplayWidget
{
    enum class Type : uint8_t {
        Rect,
        Label,
        Bar,
        AlertBanner,
        SystemList,
        ShieldRing,
        Image
    };

    enum class Align : uint8_t { Left, Center, Right };
    enum class Orientation : uint8_t { Horizontal, Vertical };
    enum class Fit : uint8_t { Contain, Cover, Stretch };
    enum class Metric : uint8_t { Hull, Shield, Fuel, Capacitor, Power, Ftl, WorstSystem };

    Type type = Type::Rect;
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    // rect
    DisplayColorRef fill;
    DisplayColorRef border;
    float radius = 0.0f;

    // label
    std::string text;
    DisplayColorRef color;
    float size = 0.0f; // 0 = auto
    Align align = Align::Left;
    bool bold = false;

    // bar
    Metric metric = Metric::Hull;
    std::string label;
    Orientation orientation = Orientation::Horizontal;

    // alert_banner
    std::string textGreen;
    std::string textYellow;
    std::string textRed;

    // system_list
    int maxRows = 6;
    bool compact = false;

    // shield_ring
    bool showLabels = false;

    // image
    std::string file;
    float opacity = 1.0f;
    Fit fit = Fit::Contain;
    DisplayImage decoded;
};

struct DisplayDef
{
    std::string kind;
    std::string name;
    bool hologram = false;
    DisplayRgb background;
    std::vector<DisplayLook> looks;
    std::vector<DisplayWidget> widgets;
    bool hasProjection = false;
    DisplayProjection projection;
};

struct DisplayPack
{
    std::string id;
    std::vector<DisplayDef> displays;
};

// Hard limits matching api/displays.schema.json and Wave 2 contracts.
constexpr uint32_t kMaxDisplayImageDim = 1024;
constexpr uint32_t kMaxDisplayImageBytes = kMaxDisplayImageDim * kMaxDisplayImageDim * 4u;
constexpr uint32_t kMaxDisplaysJsonBytes = 256u * 1024u;

// Optional PNG decoder callback for standalone non-Qt builds / tests.
// When nullptr, Qt builds fall back to QImage::fromData with PNG header & cap validation.
using DisplayImageDecodeFn = bool (*)(const uint8_t* data, size_t len, uint32_t& outW, uint32_t& outH, std::vector<uint8_t>& outRgba, std::string& err);
void setDisplayPackImageDecoder(DisplayImageDecodeFn fn);

// Loads and strictly validates <folder>/displays.json (and referenced .png files).
bool loadDisplayPack(const std::string& folder, const std::string& packId, DisplayPack& out, std::string& err);

// Thread-safe global registry of loaded display packs.
void registerDisplayPack(DisplayPack pack);
void clearDisplayPacks();
bool resolveDisplayPackKind(const std::string& packId, const std::string& kind, const DisplayDef*& out);

bool isDisplayPackHologram(const DisplayDef& def);

// Pure C++17 software RGBA8888 renderer (top row first, 4 bytes/pixel: R, G, B, A).
void renderDisplayPackFrame(const DisplayDef& def,
                            int lookIndex,
                            bool highContrast,
                            const OsmShipState& ship,
                            const OsmSystem* systems,
                            int sysCount,
                            uint32_t* rgbaOut,
                            int w,
                            int h);

} // namespace mods

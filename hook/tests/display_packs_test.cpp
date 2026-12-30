// SPDX-License-Identifier: MIT
// Standalone pure C++17 unit tests for declarative display packs (hook/src/mods/display_packs.*).
#include "mods/display_packs.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static int g_failures = 0;

static void check(bool ok, const char* expr, int line)
{
    if (!ok) {
        std::printf("FAILED line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define EXPECT(x) check(static_cast<bool>(x), #x, __LINE__)

static std::vector<uint8_t> makeMinimalPngHeader(uint32_t w, uint32_t h)
{
    std::vector<uint8_t> bytes = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, // PNG sig
        0x00, 0x00, 0x00, 0x0D,                         // IHDR len = 13
        'I',  'H',  'D',  'R',                          // chunk type
        uint8_t((w >> 24) & 0xFF), uint8_t((w >> 16) & 0xFF), uint8_t((w >> 8) & 0xFF), uint8_t(w & 0xFF),
        uint8_t((h >> 24) & 0xFF), uint8_t((h >> 16) & 0xFF), uint8_t((h >> 8) & 0xFF), uint8_t(h & 0xFF),
        8, 6, 0, 0, 0,                                  // 8-bit RGBA
        0, 0, 0, 0                                      // dummy CRC
    };
    return bytes;
}

static bool testPngDecoder(const uint8_t* data,
                           size_t len,
                           uint32_t& outW,
                           uint32_t& outH,
                           std::vector<uint8_t>& outRgba,
                           std::string& err)
{
    if (len < 24 || data[0] != 0x89 || data[1] != 'P' || data[2] != 'N' || data[3] != 'G') {
        err = "not a PNG";
        return false;
    }
    const uint32_t w = (uint32_t(data[16]) << 24) | (uint32_t(data[17]) << 16) | (uint32_t(data[18]) << 8) | uint32_t(data[19]);
    const uint32_t h = (uint32_t(data[20]) << 24) | (uint32_t(data[21]) << 16) | (uint32_t(data[22]) << 8) | uint32_t(data[23]);
    if (w == 0 || h == 0 || w > 2048 || h > 2048) {
        err = "bad dimensions";
        return false;
    }
    outW = w;
    outH = h;
    outRgba.assign(size_t(w) * size_t(h) * 4u, 0);
    for (uint32_t i = 0; i < w * h; ++i) {
        outRgba[i * 4u + 0] = 255;
        outRgba[i * 4u + 1] = 128;
        outRgba[i * 4u + 2] = 0;
        outRgba[i * 4u + 3] = 255;
    }
    return true;
}

static void writeFile(const fs::path& p, const std::string& s)
{
    std::ofstream f(p, std::ios::binary);
    f.write(s.data(), static_cast<std::streamsize>(s.size()));
}

static void writeBytes(const fs::path& p, const std::vector<uint8_t>& b)
{
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

static uint32_t rgbaPx(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255)
{
    return uint32_t(r) | (uint32_t(g) << 8) | (uint32_t(b) << 16) | (uint32_t(a) << 24);
}

static int countDifferentPixels(const std::vector<uint32_t>& buf, uint32_t bg)
{
    int n = 0;
    for (uint32_t px : buf) {
        if (px != bg)
            ++n;
    }
    return n;
}

static OsmShipState sampleShip()
{
    OsmShipState s{};
    s.size = sizeof(OsmShipState);
    s.has = OSM_HAS_ALERT | OSM_HAS_ON | OSM_HAS_STRUCTURE | OSM_HAS_WORST_SYSTEM |
            OSM_HAS_FUEL | OSM_HAS_CAPACITOR | OSM_HAS_SHIELDS | OSM_HAS_FTL;
    s.alert = OSM_YELLOW;
    s.on = OSM_POWER_PLANT | OSM_SHIELDS | OSM_DRIVE | OSM_FTL;
    s.fitted = s.on;
    s.structure = 0.82f;
    s.worst_system = 0.45f;
    s.fuel = 0.67f;
    s.capacitor = 0.91f;
    s.shields[0] = 0.90f;
    s.shields[1] = 0.35f;
    s.shields[2] = 0.15f;
    s.shields[3] = 0.78f;
    s.shields[4] = 0.60f;
    s.shields[5] = 0.50f;
    s.ftl_state = OSM_FTL_CHARGING;
    s.ftl_charge = 0.55f;
    return s;
}

static mods::DisplayDef baseDef(bool hologram = false)
{
    mods::DisplayDef def;
    def.kind = "test_panel";
    def.name = "Test";
    def.hologram = hologram;
    def.background = {0x10, 0x18, 0x20};
    mods::DisplayLook look;
    look.id = 0;
    look.name = "Default";
    look.normal.bg = {0x10, 0x18, 0x20};
    look.normal.primary = {0x20, 0xC0, 0xFF};
    look.normal.accent = {0x40, 0x60, 0x80};
    look.normal.warn = {0xFF, 0xC0, 0x20};
    look.normal.crit = {0xFF, 0x30, 0x30};
    look.normal.text = {0xEE, 0xF4, 0xFF};
    look.hasHighContrast = true;
    look.h.bg = {0x00, 0x00, 0x00};
    look.h.primary = {0xFF, 0xFF, 0x00};
    look.h.accent = {0xFF, 0xFF, 0xFF};
    look.h.warn = {0xFF, 0x80, 0x00};
    look.h.crit = {0xFF, 0x00, 0x00};
    look.h.text = {0xFF, 0xFF, 0xFF};
    def.looks.push_back(look);
    return def;
}

int main()
{
    mods::setDisplayPackImageDecoder(&testPngDecoder);

    const fs::path tmp = fs::temp_directory_path() / "drydock_display_packs_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // 1. Valid displays.json with ALL 7 widget types + hologram projection + high-contrast palette.
    writeBytes(tmp / "badge.png", makeMinimalPngHeader(4, 4));
    const std::string validJson = R"({
      "displays": [
        {
          "kind": "tactical_holo",
          "name": "Tactical Hologram",
          "hologram": true,
          "background": "101820",
          "projection": { "height_ft": 3.5, "spin_dps": 15, "opacity": 0.9, "tilt_deg": 10 },
          "looks": [
            {
              "id": 0,
              "name": "Standard",
              "bg": "101820",
              "primary": "20c0ff",
              "accent": "406080",
              "warn": "ffc020",
              "crit": "ff3030",
              "text": "eef4ff",
              "h": {
                "bg": "000000",
                "primary": "ffff00",
                "accent": "ffffff",
                "warn": "ff8000",
                "crit": "ff0000",
                "text": "ffffff"
              }
            }
          ],
          "widgets": [
            { "type": "rect", "x": 0.02, "y": 0.02, "w": 0.96, "h": 0.96, "fill": "bg", "border": "primary", "radius": 0.05 },
            { "type": "label", "x": 0.04, "y": 0.05, "w": 0.92, "h": 0.12, "text": "HULL {hull_pct} SHD {shield_pct} {alert} {ftl} {power} {fuel} {capacitor}", "color": "text", "align": "center", "bold": true },
            { "type": "bar", "x": 0.04, "y": 0.20, "w": 0.42, "h": 0.12, "metric": "hull", "label": "HULL", "orientation": "horizontal" },
            { "type": "alert_banner", "x": 0.52, "y": 0.20, "w": 0.42, "h": 0.12, "text_green": "OK", "text_yellow": "CAUTION", "text_red": "DANGER" },
            { "type": "system_list", "x": 0.04, "y": 0.36, "w": 0.44, "h": 0.56, "max_rows": 4, "compact": false },
            { "type": "shield_ring", "x": 0.52, "y": 0.36, "w": 0.26, "h": 0.54, "show_labels": true },
            { "type": "image", "x": 0.80, "y": 0.36, "w": 0.16, "h": 0.40, "file": "badge.png", "opacity": 0.95, "fit": "contain" }
          ]
        }
      ]
    })";
    writeFile(tmp / "displays.json", validJson);

    mods::DisplayPack pack;
    std::string err;
    EXPECT(mods::loadDisplayPack(tmp.string(), "mypack1", pack, err));
    EXPECT(err.empty());
    EXPECT(pack.displays.size() == 1);
    EXPECT(pack.displays[0].widgets.size() == 7);
    EXPECT(mods::isDisplayPackHologram(pack.displays[0]));

    mods::registerDisplayPack(std::move(pack));
    const mods::DisplayDef* resolved = nullptr;
    EXPECT(mods::resolveDisplayPackKind("mypack1", "tactical_holo", resolved));
    EXPECT(resolved != nullptr);
    EXPECT(mods::isDisplayPackHologram(*resolved));
    EXPECT(!mods::resolveDisplayPackKind("mypack1", "missing_kind", resolved));
    EXPECT(!mods::resolveDisplayPackKind("otherpack", "tactical_holo", resolved));

    // 2. Reject reserved pack IDs.
    mods::DisplayPack dummy;
    EXPECT(!mods::loadDisplayPack(tmp.string(), "anim", dummy, err));
    EXPECT(!mods::loadDisplayPack(tmp.string(), "light", dummy, err));
    EXPECT(!mods::loadDisplayPack(tmp.string(), "model", dummy, err));
    EXPECT(!mods::loadDisplayPack(tmp.string(), "x", dummy, err));

    // 3. Reject hyphenated kind.
    const std::string hyphenJson = R"({
      "displays": [
        {
          "kind": "tactical-holo",
          "name": "Bad Kind",
          "hologram": false,
          "background": "000000",
          "looks": [{ "id": 0, "name": "L", "bg": "000000", "primary": "ffffff", "accent": "888888", "warn": "ffff00", "crit": "ff0000", "text": "ffffff" }],
          "widgets": [{ "type": "rect", "x": 0, "y": 0, "w": 1, "h": 1, "fill": "primary" }]
        }
      ]
    })";
    writeFile(tmp / "displays.json", hyphenJson);
    EXPECT(!mods::loadDisplayPack(tmp.string(), "mypack1", dummy, err));

    // 4. Reject missing image file.
    const std::string missingImgJson = R"({
      "displays": [
        {
          "kind": "img_test",
          "name": "Missing Img",
          "hologram": false,
          "background": "000000",
          "looks": [{ "id": 0, "name": "L", "bg": "000000", "primary": "ffffff", "accent": "888888", "warn": "ffff00", "crit": "ff0000", "text": "ffffff" }],
          "widgets": [{ "type": "image", "x": 0, "y": 0, "w": 1, "h": 1, "file": "does_not_exist.png" }]
        }
      ]
    })";
    writeFile(tmp / "displays.json", missingImgJson);
    EXPECT(!mods::loadDisplayPack(tmp.string(), "mypack1", dummy, err));

    // 5. Reject oversized PNG (4096x4096 > 2048x2048 cap).
    writeBytes(tmp / "huge.png", makeMinimalPngHeader(4096, 4096));
    const std::string hugeImgJson = R"({
      "displays": [
        {
          "kind": "img_test",
          "name": "Huge Img",
          "hologram": false,
          "background": "000000",
          "looks": [{ "id": 0, "name": "L", "bg": "000000", "primary": "ffffff", "accent": "888888", "warn": "ffff00", "crit": "ff0000", "text": "ffffff" }],
          "widgets": [{ "type": "image", "x": 0, "y": 0, "w": 1, "h": 1, "file": "huge.png" }]
        }
      ]
    })";
    writeFile(tmp / "displays.json", hugeImgJson);
    EXPECT(!mods::loadDisplayPack(tmp.string(), "mypack1", dummy, err));

    // 6. Reject corrupt / truncated PNG.
    writeBytes(tmp / "bad.png", {0x89, 0x50, 0x4E, 0x47, 0x00, 0x01});
    const std::string badImgJson = R"({
      "displays": [
        {
          "kind": "img_test",
          "name": "Bad Img",
          "hologram": false,
          "background": "000000",
          "looks": [{ "id": 0, "name": "L", "bg": "000000", "primary": "ffffff", "accent": "888888", "warn": "ffff00", "crit": "ff0000", "text": "ffffff" }],
          "widgets": [{ "type": "image", "x": 0, "y": 0, "w": 1, "h": 1, "file": "bad.png" }]
        }
      ]
    })";
    writeFile(tmp / "displays.json", badImgJson);
    EXPECT(!mods::loadDisplayPack(tmp.string(), "mypack1", dummy, err));

    // 7. Non-blank pixel rendering for EACH of the 7 widgets individually.
    constexpr int W = 256, H = 128;
    const uint32_t bg = rgbaPx(0x10, 0x18, 0x20, 255);
    const OsmShipState ship = sampleShip();
    const OsmSystem systems[3] = {
        {OSM_SYSTEM_POWER_PLANT, 0, 1, 0.90f, {0, 0, 0}, 1, {}},
        {OSM_SYSTEM_SHIELDS, 0, 1, 0.45f, {0, 0, 0}, 1, {}},
        {OSM_SYSTEM_DRIVE, 0, 1, 0.15f, {0, 0, 0}, 1, {}},
    };
    std::vector<uint32_t> buf(W * H);

    auto testSingleWidget = [&](mods::DisplayWidget wd, const char* name) {
        mods::DisplayDef d = baseDef(false);
        d.widgets.push_back(std::move(wd));
        mods::renderDisplayPackFrame(d, 0, false, ship, systems, 3, buf.data(), W, H);
        const int diff = countDifferentPixels(buf, bg);
        if (diff <= 0)
            std::printf("  widget '%s' rendered zero non-background pixels!\n", name);
        EXPECT(diff > 0);
    };

    {
        mods::DisplayWidget wd;
        wd.type = mods::DisplayWidget::Type::Rect;
        wd.x = 0.1f; wd.y = 0.1f; wd.w = 0.5f; wd.h = 0.5f;
        wd.fill.slot = mods::DisplayColorRef::Slot::Primary;
        wd.border.slot = mods::DisplayColorRef::Slot::Accent;
        wd.radius = 0.1f;
        testSingleWidget(wd, "rect");
    }
    {
        mods::DisplayWidget wd;
        wd.type = mods::DisplayWidget::Type::Label;
        wd.x = 0.05f; wd.y = 0.2f; wd.w = 0.9f; wd.h = 0.4f;
        wd.text = "{hull_pct} {shield_pct} {alert} {ftl} {power} {fuel} {capacitor}";
        wd.color.slot = mods::DisplayColorRef::Slot::Text;
        wd.align = mods::DisplayWidget::Align::Center;
        testSingleWidget(wd, "label");
    }
    {
        mods::DisplayWidget wd;
        wd.type = mods::DisplayWidget::Type::Bar;
        wd.x = 0.1f; wd.y = 0.3f; wd.w = 0.8f; wd.h = 0.25f;
        wd.metric = mods::DisplayWidget::Metric::Hull;
        wd.label = "HULL";
        testSingleWidget(wd, "bar");
    }
    {
        mods::DisplayWidget wd;
        wd.type = mods::DisplayWidget::Type::AlertBanner;
        wd.x = 0.1f; wd.y = 0.2f; wd.w = 0.8f; wd.h = 0.3f;
        wd.textYellow = "CAUTION";
        testSingleWidget(wd, "alert_banner");
    }
    {
        mods::DisplayWidget wd;
        wd.type = mods::DisplayWidget::Type::SystemList;
        wd.x = 0.05f; wd.y = 0.05f; wd.w = 0.9f; wd.h = 0.9f;
        wd.maxRows = 4;
        testSingleWidget(wd, "system_list");
    }
    {
        mods::DisplayWidget wd;
        wd.type = mods::DisplayWidget::Type::ShieldRing;
        wd.x = 0.2f; wd.y = 0.05f; wd.w = 0.6f; wd.h = 0.9f;
        wd.showLabels = true;
        testSingleWidget(wd, "shield_ring");
    }
    {
        mods::DisplayWidget wd;
        wd.type = mods::DisplayWidget::Type::Image;
        wd.x = 0.2f; wd.y = 0.2f; wd.w = 0.6f; wd.h = 0.6f;
        wd.opacity = 1.0f;
        wd.decoded.w = 2;
        wd.decoded.h = 2;
        wd.decoded.rgba = {
            255, 0, 0, 255,   0, 255, 0, 255,
            0, 0, 255, 255,   255, 255, 0, 255
        };
        testSingleWidget(wd, "image");
    }

    // 8. Empty/unloaded image widget safety (must not crash or draw garbage).
    {
        mods::DisplayDef d = baseDef(false);
        mods::DisplayWidget wd;
        wd.type = mods::DisplayWidget::Type::Image;
        wd.x = 0.0f; wd.y = 0.0f; wd.w = 1.0f; wd.h = 1.0f;
        d.widgets.push_back(wd);
        mods::renderDisplayPackFrame(d, 0, false, ship, systems, 3, buf.data(), W, H);
        EXPECT(countDifferentPixels(buf, bg) == 0);
    }

    // 9. High-contrast 'h' palette switch verification.
    {
        mods::DisplayDef d = baseDef(false);
        mods::DisplayWidget wd;
        wd.type = mods::DisplayWidget::Type::Rect;
        wd.x = 0.25f; wd.y = 0.25f; wd.w = 0.5f; wd.h = 0.5f;
        wd.fill.slot = mods::DisplayColorRef::Slot::Primary;
        d.widgets.push_back(wd);

        mods::renderDisplayPackFrame(d, 0, false, ship, systems, 3, buf.data(), W, H);
        EXPECT(buf[0] == rgbaPx(0x10, 0x18, 0x20, 255));
        EXPECT(buf[(H / 2) * W + (W / 2)] == rgbaPx(0x20, 0xC0, 0xFF, 255));

        mods::renderDisplayPackFrame(d, 0, true, ship, systems, 3, buf.data(), W, H);
        EXPECT(buf[0] == rgbaPx(0x00, 0x00, 0x00, 255));
        EXPECT(buf[(H / 2) * W + (W / 2)] == rgbaPx(0xFF, 0xFF, 0x00, 255));
    }

    // 10. Label telemetry placeholders affect rendered pixels.
    {
        mods::DisplayDef d = baseDef(false);
        mods::DisplayWidget wd;
        wd.type = mods::DisplayWidget::Type::Label;
        wd.x = 0.0f; wd.y = 0.0f; wd.w = 1.0f; wd.h = 1.0f;
        wd.text = "{hull_pct}|{shield_pct}|{alert}|{ftl}|{power}|{fuel}|{capacitor}";
        d.widgets.push_back(wd);

        std::vector<uint32_t> b1(W * H), b2(W * H);
        OsmShipState s2 = ship;
        s2.structure = 0.12f;
        s2.alert = OSM_RED;
        s2.ftl_state = OSM_FTL_READY;
        s2.on &= ~uint32_t(OSM_POWER_PLANT);
        mods::renderDisplayPackFrame(d, 0, false, ship, systems, 3, b1.data(), W, H);
        mods::renderDisplayPackFrame(d, 0, false, s2, systems, 3, b2.data(), W, H);
        EXPECT(b1 != b2);
    }

    mods::clearDisplayPacks();
    EXPECT(!mods::resolveDisplayPackKind("mypack1", "tactical_holo", resolved));

    fs::remove_all(tmp, ec);

    if (g_failures == 0) {
        std::printf("ALL display_packs_test PASSED\n");
        return 0;
    }
    std::printf("%d failure(s) in display_packs_test\n", g_failures);
    return 1;
}

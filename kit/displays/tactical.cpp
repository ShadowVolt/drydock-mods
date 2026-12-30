// SPDX-License-Identifier: MIT
// The tactical display: incoming missile warning banner, locked target summary (shield % only when OSM_TARGET_HAS_SHIELD),
// weapon bay and turret readiness jewel bars, and capacitor reserve.
// From outside: a dark brass-framed panel with the ship's name alone. With "up", it rests in its plate and rises on two brass arms.
#include "osm.h"
#include "displays.h"

#include "../shared/draw.h"
#include "../shared/rise.h"
#include "tactical_words.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {

using draw::kPi;

constexpr int kDisplays = 64;
constexpr int kContacts = 128;
constexpr double kFeetPerMeter = 3.28084;
constexpr double kFlashSeconds = 1.2;

constexpr uint32_t kGround = 0x1D2C38FF, kGlass = 0x111B24FF, kEdge = 0x3B5163FF, kDim = 0x93A8B7FF, kDead = 0x4B5F6FFF, kLit = 0xF1EEDFFF, kInk = 0x0D151CFF;
constexpr uint32_t kAmber = 0xFFB224FF, kRed = 0xFF5143FF, kGreen = 0x4FD694FF, kBlue = 0x4A84DAFF, kBrass = 0xCFA44CFF, kBrassDark = 0x7A5C28FF;
constexpr uint32_t kArmLight = 0xF0CF82FF, kArmBrass = 0xCFA44CFF, kArmDark = 0x8A672AFF, kPlate = 0x0B1015FF;

constexpr uint32_t kStoneDark[5] = {0x14212BFF, 0x2B4050FF, 0x1E2F3CFF, 0x182631FF, 0x0C141BFF};
constexpr uint32_t kStonePale[5] = {0xE9EDE6FF, 0xFFFFFFFF, 0xD3DCDBFF, 0xB9C6C8FF, 0x93A4A9FF};
constexpr uint32_t kStoneAmber[5] = {0xFFB224FF, 0xFFDB8CFF, 0xFFC55AFF, 0xE39A18FF, 0xB37209FF};
constexpr uint32_t kStoneRed[5] = {0xFF5143FF, 0xFFA399FF, 0xFF7568FF, 0xDB382BFF, 0xA0211AFF};
constexpr uint32_t kStoneGreen[5] = {0x4FD694FF, 0xA9F2CBFF, 0x79E4ADFF, 0x2FB175FF, 0x1C7D51FF};
constexpr uint32_t kStoneBlue[5] = {0x4A84DAFF, 0x9CC2F5FF, 0x6AA0EAFF, 0x356AB9FF, 0x234785FF};

struct Display {
  OsmDisplay id = 0;
  OsmDisplayInfo info = {};
  rise::Rise rise = {};
  double lastSeconds = 0.0;
  double missileAt = -100.0;
  double hitAt = -100.0;
};
Display displays[kDisplays];

Display* find(OsmDisplay id) {
  for (Display& d : displays)
    if (d.id == id) return &d;
  return nullptr;
}

void rect(double x, double y, double w, double h, double radius, uint32_t rgba) { osm_panel_rect((float)x, (float)y, (float)w, (float)h, (float)radius, rgba); }
void disc(double cx, double cy, double r, uint32_t rgba) { rect(cx - r, cy - r, 2 * r, 2 * r, r, rgba); }
void write(double x, double y, double size, uint32_t align, uint32_t rgba, const char* text) { osm_panel_text((float)x, (float)y, (float)size, align, rgba, text); }
void shape4(double x0, double y0, double x1, double y1, double x2, double y2, double x3, double y3, uint32_t rgba) {
  const float p[8] = {(float)x0, (float)y0, (float)x1, (float)y1, (float)x2, (float)y2, (float)x3, (float)y3};
  osm_panel_shape(p, 4, rgba);
}

void stone(double x, double y, double w, double h, double cut, const uint32_t c[5]) {
  rect(x - 2.5, y - 2.5, w + 5, h + 5, 3, kBrassDark);
  rect(x, y, w, h, 0, c[0]);
  shape4(x, y, x + w, y, x + w - cut, y + cut, x + cut, y + cut, c[1]);
  shape4(x, y, x + cut, y + cut, x + cut, y + h - cut, x, y + h, c[2]);
  shape4(x + w, y, x + w, y + h, x + w - cut, y + h - cut, x + w - cut, y + cut, c[3]);
  shape4(x, y + h, x + cut, y + h - cut, x + w - cut, y + h - cut, x + w, y + h, c[4]);
}

void roundStone(double cx, double cy, double r, const uint32_t c[5], bool lit) {
  disc(cx, cy, r + 6, kBrassDark);
  disc(cx, cy, r + 4, lit ? kBrass : kBrassDark);
  disc(cx, cy, r + 1, kInk);
  static const int tone[8] = {1, 1, 3, 3, 4, 4, 2, 1};
  for (int i = 0; i < 8; i++) {
    const double a = (i - .5) * kPi / 4, b = (i + .5) * kPi / 4, u = .58;
    shape4(cx + r * sin(a), cy - r * cos(a), cx + r * sin(b), cy - r * cos(b), cx + r * u * sin(b), cy - r * u * cos(b), cx + r * u * sin(a), cy - r * u * cos(a), c[tone[i]]);
  }
  float t[16];
  for (int i = 0; i < 8; i++) {
    const double a = (i - .5) * kPi / 4;
    t[2 * i] = (float)(cx + r * .58 * sin(a));
    t[2 * i + 1] = (float)(cy - r * .58 * cos(a));
  }
  osm_panel_shape(t, 8, c[0]);
}

void glassBox(double x, double y, double w, double h, uint32_t edgeColor) {
  rect(x, y, w, h, 4, edgeColor);
  rect(x + 2, y + 2, w - 4, h - 4, 3, kGlass);
}

void jewelLadder(double x, double y, double w, int segments, double v, const uint32_t* litStone, bool active) {
  const double step = w / segments;
  for (int i = 0; i < segments; i++) {
    const bool on = active && (v * segments > i + .02);
    const uint32_t* c = on ? litStone : kStoneDark;
    const double sx = x + i * step, sw = step - 4;
    rect(sx, y, sw, 26, 0, c[0]);
    rect(sx, y, sw, 5, 0, c[1]);
    rect(sx, y + 21, sw, 5, 0, c[4]);
  }
}

uint32_t levelColor(double v) { return v <= .25 ? kRed : v <= .5 ? kAmber : kLit; }
const uint32_t* levelStone(double v) { return v <= .25 ? kStoneRed : v <= .5 ? kStoneAmber : kStoneGreen; }

void distanceText(double feet, char* out, size_t room) {
  const double m = feet / kFeetPerMeter;
  if (m < 1000.0) {
    snprintf(out, room, "%.0f %s", floor(m + 0.5), tactical_words::kMeters);
    return;
  }
  const double km = m / 1000.0;
  if (km < 9.95 && fabs(km - floor(km + 0.5)) > 0.04) snprintf(out, room, "%.1f %s", floor(km * 10.0 + 0.5) / 10.0, tactical_words::kKilometers);
  else snprintf(out, room, "%.0f %s", floor(km + 0.5), tactical_words::kKilometers);
}

void drawAtRest(const OsmShipState& s) {
  const char* label = (s.has & OSM_HAS_NAME) && s.name[0] ? s.name : tactical_words::kTitle;
  rect(0, 0, 1024, 512, 0, kGlass);
  for (int i = 0; i < 2; i++) {
    const double a = 26 + i * 12;
    const uint32_t c = i ? kBrassDark : 0x3A3220FF;
    rect(a, a, 1024 - 2 * a, 2, 0, c);
    rect(a, 510 - a, 1024 - 2 * a, 2, 0, c);
    rect(a, a, 2, 512 - 2 * a, 0, c);
    rect(1022 - a, a, 2, 512 - 2 * a, 0, c);
  }
  write(512, 278, draw::fitSize(label, 76, 860), OSM_AT_MIDDLE, 0x8C7A4CFF, label);
}

void drawAboard(const Display& d, const OsmShipState& s, double seconds) {
  const bool hasAlert = (s.has & OSM_HAS_ALERT) != 0;
  const uint32_t alert = hasAlert && s.alert <= 2 ? s.alert : 0;
  const bool hasWeapons = (s.has & OSM_HAS_WEAPONS) != 0;
  const bool missileWarning = hasWeapons && s.incoming_missiles > 0;
  const uint32_t frame = missileWarning ? kRed : hasAlert ? (alert == 2 ? kRed : alert == 1 ? kAmber : kEdge) : kEdge;
  const double thick = missileWarning || (hasAlert && alert) ? 9 : 3;

  rect(0, 0, 1024, thick, 0, frame);
  rect(0, 512 - thick, 1024, thick, 0, frame);
  rect(0, 0, thick, 512, 0, frame);
  rect(1024 - thick, 0, thick, 512, 0, frame);
  rect(40, 13, 944, 2, 0, kBrass);
  rect(40, 497, 944, 2, 0, kBrass);
  rect(13, 40, 2, 432, 0, kBrass);
  rect(1009, 40, 2, 432, 0, kBrass);
  for (int i = 0; i < 4; i++) {
    const double x = i & 1 ? 996 : 28, y = i & 2 ? 484 : 28, k = i & 1 ? 1 : -1, j = i & 2 ? 1 : -1;
    osm_panel_line((float)(x - k * 12), (float)(y + j * 14), (float)(x + k * 14), (float)(y - j * 12), 2, kBrass);
    disc(x + k * 6, y + j * 6, 4, kBrass);
  }

  // Header
  const char* shipName = (s.has & OSM_HAS_NAME) && s.name[0] ? s.name : tactical_words::kTitle;
  write(38, 66, draw::fitSize(shipName, 44, 420), OSM_AT_LEFT, kLit, shipName);
  write(512, 66, 26, OSM_AT_MIDDLE | OSM_BOLD, kBrass, tactical_words::kTitle);
  const uint32_t alertColor[3] = {kGreen, kAmber, kRed};
  const uint32_t* alertStone[3] = {kStoneGreen, kStoneAmber, kStoneRed};
  if (hasAlert) {
    write(782, 66, 36, OSM_AT_RIGHT | OSM_BOLD, alertColor[alert], tactical_words::kAlerts[alert]);
    for (int i = 0; i < 3; i++) roundStone(826 + i * 68, 54, 21, (int)alert == i ? alertStone[i] : kStoneDark, (int)alert == i);
  } else {
    write(782, 66, 28, OSM_AT_RIGHT, kDead, tactical_words::kNoData);
    for (int i = 0; i < 3; i++) roundStone(826 + i * 68, 54, 21, kStoneDark, false);
  }

  // Incoming missile warning banner
  const double bx = 36, by = 96, bw = 952, bh = 52;
  if (missileWarning) {
    const double pulse = 0.5 + 0.5 * sin(seconds * 10.0);
    const bool bright = pulse > 0.35 || (seconds - d.missileAt < kFlashSeconds);
    stone(bx, by, bw, bh, 8, bright ? kStoneRed : kStoneAmber);
    char banner[80];
    if (s.incoming_missiles == 1) snprintf(banner, sizeof banner, "%s", tactical_words::kIncomingMissile);
    else snprintf(banner, sizeof banner, "%s: %u", tactical_words::kIncomingMissiles, (unsigned)s.incoming_missiles);
    write(512, by + 36, 30, OSM_AT_MIDDLE | OSM_BOLD, kInk, banner);
  } else if (hasWeapons) {
    glassBox(bx, by, bw, bh, kBrassDark);
    write(512, by + 35, 24, OSM_AT_MIDDLE, kDim, tactical_words::kNoThreats);
  } else {
    glassBox(bx, by, bw, bh, kEdge);
    write(512, by + 35, 24, OSM_AT_MIDDLE, kDead, tactical_words::kNoThreatData);
  }

  // Left panel: Locked Target Summary
  const double lx = 36, ly = 166, lw = 464, lh = 314;
  glassBox(lx, ly, lw, lh, seconds - d.hitAt < kFlashSeconds ? kRed : kBrassDark);
  write(lx + 22, ly + 36, 24, OSM_AT_LEFT | OSM_BOLD, kBrass, tactical_words::kTargetLock);
  rect(lx + 20, ly + 48, lw - 40, 2, 0, kBrassDark);

  const bool hasTarget = (s.has & OSM_HAS_TARGET) != 0;
  if (!hasTarget) {
    write(lx + lw / 2, ly + 186, 30, OSM_AT_MIDDLE, kDead, tactical_words::kNoTargetData);
  } else if (s.target_id == 0) {
    write(lx + lw / 2, ly + 186, 30, OSM_AT_MIDDLE, kDim, tactical_words::kNoTarget);
  } else {
    static OsmContact contacts[kContacts];
    uint32_t cn = osm_contacts(d.info.ship, contacts, sizeof contacts[0], kContacts);
    if (cn > kContacts) cn = kContacts;
    const OsmContact* found = nullptr;
    for (uint32_t i = 0; i < cn; i++) {
      if (contacts[i].id == s.target_id) {
        found = &contacts[i];
        break;
      }
    }
    char targetName[80];
    if (found && found->name[0]) snprintf(targetName, sizeof targetName, "%s", found->name);
    else snprintf(targetName, sizeof targetName, "%s #%u", tactical_words::kTargetId, (unsigned)s.target_id);
    write(lx + 22, ly + 96, draw::fitSize(targetName, 36, lw - 44, true), OSM_AT_LEFT | OSM_BOLD, kLit, targetName);

    const uint32_t stance = s.target_stance <= (uint32_t)OSM_ENEMY ? s.target_stance : (uint32_t)OSM_UNKNOWN;
    const uint32_t* stanceStones[5] = {kStoneAmber, kStoneBlue, kStoneGreen, kStonePale, kStoneRed};
    const uint32_t stanceColors[5] = {kAmber, kBlue, kGreen, kLit, kRed};
    stone(lx + 22, ly + 114, 152, 42, 6, stanceStones[stance]);
    write(lx + 98, ly + 143, 22, OSM_AT_MIDDLE | OSM_BOLD, kInk, tactical_words::kStances[stance]);

    char rangeText[32];
    if (s.target_range_ft >= 0.0f) distanceText(s.target_range_ft, rangeText, sizeof rangeText);
    else snprintf(rangeText, sizeof rangeText, "%s", "--");
    write(lx + lw - 22, ly + 124, 20, OSM_AT_RIGHT, kDim, tactical_words::kRange);
    write(lx + lw - 22, ly + 154, 30, OSM_AT_RIGHT | OSM_BOLD, stanceColors[stance], rangeText);

    // Target shields: ONLY shown when OSM_TARGET_HAS_SHIELD is set and value is non-negative.
    const bool hasShield = (s.has & OSM_TARGET_HAS_SHIELD) != 0 && s.target_shield_avg >= 0.0f;
    write(lx + 22, ly + 216, 22, OSM_AT_LEFT, kDim, tactical_words::kShields);
    if (hasShield) {
      const double sh = draw::hundredths(s.target_shield_avg);
      char pct[12];
      draw::percentText(sh, pct, sizeof pct);
      write(lx + lw - 22, ly + 216, 30, OSM_AT_RIGHT | OSM_BOLD, levelColor(sh), pct);
      jewelLadder(lx + 22, ly + 234, lw - 44, 10, sh, levelStone(sh), true);
    } else {
      write(lx + lw - 22, ly + 216, 24, OSM_AT_RIGHT, kDead, tactical_words::kShieldNoData);
      jewelLadder(lx + 22, ly + 234, lw - 44, 10, 0.0, kStoneDark, false);
    }
  }

  // Right panel: Weapons Readiness & Capacitor
  const double rx = 524, ry = 166, rw = 464, rh = 314;
  glassBox(rx, ry, rw, rh, kBrassDark);
  write(rx + 22, ry + 36, 24, OSM_AT_LEFT | OSM_BOLD, kBrass, tactical_words::kWeapons);
  rect(rx + 20, ry + 48, rw - 40, 2, 0, kBrassDark);

  if (!hasWeapons) {
    write(rx + rw / 2, ry + 148, 30, OSM_AT_MIDDLE, kDead, tactical_words::kNoWeaponData);
  } else {
    auto drawBank = [&](double y, const char* label, uint32_t ready, uint32_t total) {
      write(rx + 22, y, 22, OSM_AT_LEFT, kDim, label);
      char count[40];
      if (total == 0) {
        write(rx + rw - 22, y, 26, OSM_AT_RIGHT, kDead, tactical_words::kNone);
        jewelLadder(rx + 22, y + 16, rw - 44, 10, 0.0, kStoneDark, false);
        return;
      }
      const uint32_t clampedReady = ready > total ? total : ready;
      const double ratio = (double)clampedReady / (double)total;
      snprintf(count, sizeof count, "%u / %u %s", (unsigned)clampedReady, (unsigned)total, tactical_words::kReady);
      write(rx + rw - 22, y, 26, OSM_AT_RIGHT | OSM_BOLD, levelColor(ratio), count);
      jewelLadder(rx + 22, y + 16, rw - 44, 10, ratio, levelStone(ratio), true);
    };
    drawBank(ry + 92, tactical_words::kBays, s.bays_ready, s.bays_total);
    drawBank(ry + 174, tactical_words::kTurrets, s.turrets_ready, s.turrets_total);
  }

  const bool hasCap = (s.has & OSM_HAS_CAPACITOR) != 0;
  write(rx + 22, ry + 254, 22, OSM_AT_LEFT, kDim, tactical_words::kCapacitor);
  if (hasCap) {
    const double cap = draw::hundredths(s.capacitor);
    char pct[12];
    draw::percentText(cap, pct, sizeof pct);
    write(rx + rw - 22, ry + 254, 26, OSM_AT_RIGHT | OSM_BOLD, levelColor(cap), pct);
    jewelLadder(rx + 22, ry + 270, rw - 44, 10, cap, levelStone(cap), true);
  } else {
    write(rx + rw - 22, ry + 254, 24, OSM_AT_RIGHT, kDead, tactical_words::kNoData);
    jewelLadder(rx + 22, ry + 270, rw - 44, 10, 0.0, kStoneDark, false);
  }
}

struct Point {
  double x, y, z;
};

void levelRect(double x0, double y0, double x1, double y1, double z, uint32_t rgba) {
  const float p[12] = {(float)x0, (float)y0, (float)z, (float)x1, (float)y0, (float)z, (float)x1, (float)y1, (float)z, (float)x0, (float)y1, (float)z};
  const uint32_t t[6] = {0, 1, 2, 0, 2, 3};
  osm_scene_mesh(p, 4, t, 6, rgba);
}

void screenArms(const Display& d, OsmDisplay id, double v) {
  const double size = d.info.scale_100 / 100.0, w = d.info.width_ft * size, h = d.info.height_ft * size;
  osm_pace(id, rise::moving(d.rise) ? 60 : 10);
  float from[3];
  double eye[3] = {0, -60, 12};
  if (osm_viewer(id, from)) eye[0] = from[0], eye[1] = from[1], eye[2] = from[2];
  const double a = 76 * kPi / 180 * draw::stage(v, .15, 1), z = .03 + (h * .42) * draw::stage(v, 0, .75), y = -h / 2 + h * .5 * draw::stage(v, .1, .9), uy = cos(a), uz = sin(a), k = .05;
  auto at = [&](double x, double u, double o = 0) { return Point{x, y + u * uy - o * uz, z + u * uz + o * uy}; };
  auto bar = [&](double x0, double x1, double u0, double u1, uint32_t c) {
    const Point corner[4] = {at(x0, u0), at(x1, u0), at(x1, u1), at(x0, u1)};
    float p[12];
    for (int i = 0; i < 4; i++) p[3 * i] = (float)corner[i].x, p[3 * i + 1] = (float)corner[i].y, p[3 * i + 2] = (float)corner[i].z;
    const uint32_t t[6] = {0, 1, 2, 0, 2, 3};
    osm_scene_mesh(p, 4, t, 6, c);
  };
  const bool front = eye[1] < y + h * .5 * uy || v < .5;
  auto arms = [&] {
    if (!(v > .02)) return;
    for (int s = -1; s <= 1; s += 2) {
      const double x = s * w * .34;
      const Point p = at(x, h * .4, -.04);
      draw::line(x, h * .36, .02, p.x, p.y, p.z, 7, kArmDark);
      draw::line(x - .015, h * .36, .02, p.x - .015, p.y, p.z, 3, kArmLight);
      draw::foot(x, h * .36, .02, .09, kArmBrass);
    }
  };
  static const draw::Body gem = draw::gem(4, 1, 1);
  osm_scene_begin(id);
  levelRect(-w / 2, -h / 2, w / 2, h / 2, .012, kPlate);
  const double edge[4][4] = {{-w / 2, w / 2, -h / 2, -h / 2 + .03}, {-w / 2, w / 2, h / 2 - .03, h / 2}, {-w / 2, -w / 2 + .03, -h / 2, h / 2}, {w / 2 - .03, w / 2, -h / 2, h / 2}};
  for (const auto& e : edge) levelRect(e[0], e[2], e[1], e[3], .014, kArmDark);
  if (front) arms();
  const Point low = at(-w / 2 + k, k);
  const float corner[3] = {(float)low.x, (float)low.y, (float)low.z}, right[3] = {(float)(w - 2 * k), 0, 0}, up[3] = {0, (float)((h - 2 * k) * uy), (float)((h - 2 * k) * uz)};
  osm_scene_panel(corner, right, up);
  const uint32_t c = v < .3 ? kArmDark : kArmBrass;
  bar(-w / 2, w / 2, 0, k, c);
  bar(-w / 2, w / 2, h - k, h, c);
  bar(-w / 2, -w / 2 + k, 0, h, c);
  bar(w / 2 - k, w / 2, 0, h, c);
  if (v > .5) {
    const uint32_t colors[3] = {kArmLight, kArmBrass, kArmDark};
    const double r = .07 * draw::stage(v, .5, .8);
    for (int s = -1; s <= 1; s += 2)
      for (int top = 0; top < 2; top++) {
        const Point p = at(s * w / 2, top ? h : 0);
        draw::solid(gem, eye, p.x, p.y, p.z, r, r, r, colors);
      }
  }
  if (!front) arms();
  osm_scene_end();
}

} // namespace

namespace disp_tactical {

void open(OsmDisplay display, const OsmDisplayInfo* info) {
  if (Display* d = find(0)) {
    *d = Display();
    d->id = display;
    d->info = *info;
    rise::open(d->rise, d->info);
  }
}

void close(OsmDisplay display) {
  if (Display* d = find(display)) d->id = 0;
}

void draw(OsmDisplay display, double seconds) {
  Display* d = find(display);
  OsmShipState ship = {};
  if (!d || !osm_ship_state(d->info.ship, &ship)) return;
  d->lastSeconds = seconds;
  const double v = rise::step(d->rise, d->info, seconds);
  const bool aboard = osm_aboard(display) != 0;
  const bool active = aboard && v >= 0.3 && (ship.has & OSM_HAS_WEAPONS) && ship.incoming_missiles > 0;
  if (!d->rise.has) osm_pace(display, active ? 30 : 10);
  osm_panel_begin(display, kGround);
  if (!aboard || v < 0.3) drawAtRest(ship);
  else drawAboard(*d, ship, seconds);
  osm_panel_end();
  if (d->rise.has) screenArms(*d, display, v);
}

void event(OsmShip ship, const OsmEvent* event) {
  for (Display& d : displays) {
    if (!d.id || d.info.ship != ship) continue;
    if (event->kind == OSM_EVENT_MISSILE_INCOMING) d.missileAt = d.lastSeconds;
    else if (event->kind == OSM_EVENT_HIT) d.hitAt = d.lastSeconds;
  }
}

} // namespace disp_tactical

// SPDX-License-Identifier: MIT
// The FTL display: drive readiness and charge ring gauge, jump/cooldown state ladder,
// capacitor vs. required power balance, fuel reserve, and destination line.
// From outside: a dark brass-framed panel with the ship's name alone. With "up", it rests in its plate and rises on two brass arms.
#include "osm.h"
#include "displays.h"

#include "../shared/draw.h"
#include "../shared/rise.h"
#include "ftl_words.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {

using draw::kPi;

constexpr int kDisplays = 64;

constexpr uint32_t kGround = 0x1D2C38FF, kGlass = 0x111B24FF, kEdge = 0x3B5163FF, kDim = 0x93A8B7FF, kDead = 0x4B5F6FFF, kLit = 0xF1EEDFFF, kInk = 0x0D151CFF;
constexpr uint32_t kAmber = 0xFFB224FF, kRed = 0xFF5143FF, kGreen = 0x4FD694FF, kCyan = 0x5EC8D8FF, kBrass = 0xCFA44CFF, kBrassDark = 0x7A5C28FF;
constexpr uint32_t kArmLight = 0xF0CF82FF, kArmBrass = 0xCFA44CFF, kArmDark = 0x8A672AFF, kPlate = 0x0B1015FF;

constexpr uint32_t kStoneDark[5] = {0x14212BFF, 0x2B4050FF, 0x1E2F3CFF, 0x182631FF, 0x0C141BFF};
constexpr uint32_t kStoneAmber[5] = {0xFFB224FF, 0xFFDB8CFF, 0xFFC55AFF, 0xE39A18FF, 0xB37209FF};
constexpr uint32_t kStoneRed[5] = {0xFF5143FF, 0xFFA399FF, 0xFF7568FF, 0xDB382BFF, 0xA0211AFF};
constexpr uint32_t kStoneGreen[5] = {0x4FD694FF, 0xA9F2CBFF, 0x79E4ADFF, 0x2FB175FF, 0x1C7D51FF};
constexpr uint32_t kStoneCyan[5] = {0x5EC8D8FF, 0xB5EEF7FF, 0x85D8E5FF, 0x3A9EB0FF, 0x246A78FF};

struct Display {
  OsmDisplay id = 0;
  OsmDisplayInfo info = {};
  rise::Rise rise = {};
  double lastSeconds = 0.0;
  double powerLowAt = -100.0;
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

void sector(double cx, double cy, double r0, double r1, double a0, double a1, uint32_t rgba) {
  int n = (int)ceil(fabs(a1 - a0) / 5);
  n = n < 2 ? 2 : n > 72 ? 72 : n;
  float p[73 * 4];
  int used = 0;
  for (int i = 0; i <= n; i++) {
    const double a = (a0 + (a1 - a0) * i / n) * kPi / 180;
    p[used++] = (float)(cx + r1 * sin(a));
    p[used++] = (float)(cy - r1 * cos(a));
  }
  for (int i = n; i >= 0; i--) {
    const double a = (a0 + (a1 - a0) * i / n) * kPi / 180;
    p[used++] = (float)(cx + r0 * sin(a));
    p[used++] = (float)(cy - r0 * cos(a));
  }
  osm_panel_shape(p, 2 * (uint32_t)(n + 1), rgba);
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
    rect(sx, y, sw, 22, 0, c[0]);
    rect(sx, y, sw, 4, 0, c[1]);
    rect(sx, y + 18, sw, 4, 0, c[4]);
  }
}

uint32_t levelColor(double v) { return v <= .25 ? kRed : v <= .5 ? kAmber : kLit; }
const uint32_t* levelStone(double v) { return v <= .25 ? kStoneRed : v <= .5 ? kStoneAmber : kStoneGreen; }

void drawAtRest(const OsmShipState& s) {
  const char* label = (s.has & OSM_HAS_NAME) && s.name[0] ? s.name : ftl_words::kTitle;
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

void drawAboard(const OsmShipState& s, double seconds) {
  const bool hasAlert = (s.has & OSM_HAS_ALERT) != 0;
  const uint32_t alert = hasAlert && s.alert <= 2 ? s.alert : 0;
  const bool hasFtl = (s.has & OSM_HAS_FTL) != 0;
  const bool hasOn = (s.has & OSM_HAS_ON) != 0;
  const bool fittedFtl = hasOn ? (s.fitted & OSM_FTL) != 0 : true;
  const uint32_t st = hasFtl && s.ftl_state <= (uint32_t)OSM_FTL_COOLING ? s.ftl_state : (uint32_t)OSM_FTL_OFF;
  const uint32_t frame = hasAlert ? (alert == 2 ? kRed : alert == 1 ? kAmber : kEdge) : kEdge;
  const double thick = hasAlert && alert ? 9 : 3;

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
  const char* shipName = (s.has & OSM_HAS_NAME) && s.name[0] ? s.name : ftl_words::kTitle;
  write(38, 66, draw::fitSize(shipName, 44, 420), OSM_AT_LEFT, kLit, shipName);
  write(512, 66, 26, OSM_AT_MIDDLE | OSM_BOLD, kBrass, ftl_words::kTitle);
  const uint32_t alertColor[3] = {kGreen, kAmber, kRed};
  const uint32_t* alertStone[3] = {kStoneGreen, kStoneAmber, kStoneRed};
  if (hasAlert) {
    write(782, 66, 36, OSM_AT_RIGHT | OSM_BOLD, alertColor[alert], ftl_words::kAlerts[alert]);
    for (int i = 0; i < 3; i++) roundStone(826 + i * 68, 54, 21, (int)alert == i ? alertStone[i] : kStoneDark, (int)alert == i);
  } else {
    write(782, 66, 28, OSM_AT_RIGHT, kDead, ftl_words::kNoData);
    for (int i = 0; i < 3; i++) roundStone(826 + i * 68, 54, 21, kStoneDark, false);
  }

  // Left: Drive Charge Ring Gauge
  const double lx = 36, ly = 98, lw = 372, lh = 386;
  glassBox(lx, ly, lw, lh, kBrassDark);
  write(lx + lw / 2, ly + 36, 22, OSM_AT_MIDDLE | OSM_BOLD, kBrass, ftl_words::kCharge);

  const double cx = lx + lw / 2, cy = ly + 214, r0 = 96, r1 = 128;
  constexpr int kSegs = 24;
  const double charge = hasFtl ? draw::hundredths(s.ftl_charge) : 0.0;
  const uint32_t activeColor = st == OSM_FTL_ENGAGED ? kCyan : st == OSM_FTL_READY ? kGreen : st == OSM_FTL_COOLING ? kRed : st == OSM_FTL_CHARGING ? kAmber : kBrass;
  const double pulse = st == OSM_FTL_CHARGING || st == OSM_FTL_ENGAGED ? (0.7 + 0.3 * sin(seconds * 5.0)) : 1.0;

  for (int i = 0; i < kSegs; i++) {
    const double a0 = i * (360.0 / kSegs) + 2.0, a1 = (i + 1) * (360.0 / kSegs) - 2.0;
    const bool lit = hasFtl && (charge * kSegs > i + 0.02);
    sector(cx, cy, r0, r1, a0, a1, lit ? draw::fade(activeColor, pulse) : kGlass);
  }
  sector(cx, cy, r0 - 6, r0 - 2, 0, 360, kBrassDark);
  sector(cx, cy, r1 + 2, r1 + 6, 0, 360, kBrass);

  if (!hasFtl) {
    write(cx, cy + 8, 26, OSM_AT_MIDDLE, kDead, fittedFtl ? ftl_words::kNoFtlData : ftl_words::kNoFtlDrive);
  } else {
    char pct[12];
    draw::percentText(charge, pct, sizeof pct);
    write(cx, cy + 12, 54, OSM_AT_MIDDLE | OSM_BOLD, activeColor, pct);
    write(cx, cy + 48, 24, OSM_AT_MIDDLE | OSM_BOLD, st == OSM_FTL_OFF ? kDim : activeColor, ftl_words::kFtlStates[st]);
  }

  // Right Top: Jump / Cooldown State Ladder
  const double rx = 430, rw = 558;
  glassBox(rx, 98, rw, 120, kBrassDark);
  write(rx + 22, 130, 22, OSM_AT_LEFT | OSM_BOLD, kBrass, ftl_words::kState);
  if (!hasFtl) write(rx + rw - 22, 130, 22, OSM_AT_RIGHT, kDead, ftl_words::kNoData);
  const uint32_t* stStones[5] = {kStoneDark, kStoneAmber, kStoneGreen, kStoneCyan, kStoneRed};
  const double sw = (rw - 44 - 4 * 8) / 5.0;
  for (int i = 0; i < 5; i++) {
    const double sx = rx + 22 + i * (sw + 8), sy = 148;
    const bool isNow = hasFtl && (int)st == i;
    stone(sx, sy, sw, 52, 6, isNow ? (i == 0 ? kStoneAmber : stStones[i]) : kStoneDark);
    write(sx + sw / 2, sy + 34, draw::fitSize(ftl_words::kFtlStates[i], 20, sw - 12, isNow), OSM_AT_MIDDLE | (isNow ? OSM_BOLD : 0), isNow ? kInk : kDim, ftl_words::kFtlStates[i]);
  }

  // Right Middle: Capacitor vs Power Required + Fuel
  glassBox(rx, 234, rw, 174, kBrassDark);
  write(rx + 22, 266, 22, OSM_AT_LEFT | OSM_BOLD, kBrass, ftl_words::kPowerBalance);
  const bool hasCap = (s.has & OSM_HAS_CAPACITOR) != 0;
  if (hasCap && hasFtl) {
    const bool enough = s.capacitor >= s.ftl_power_need;
    stone(rx + rw - 160, 244, 140, 32, 4, enough ? kStoneGreen : kStoneRed);
    write(rx + rw - 90, 267, 18, OSM_AT_MIDDLE | OSM_BOLD, kInk, enough ? ftl_words::kSufficient : ftl_words::kInsufficient);
  } else {
    write(rx + rw - 22, 266, 20, OSM_AT_RIGHT, kDead, ftl_words::kUnknown);
  }
  rect(rx + 20, 282, rw - 40, 2, 0, kBrassDark);

  // Capacitor
  write(rx + 22, 312, 20, OSM_AT_LEFT, kDim, ftl_words::kCapacitor);
  if (hasCap) {
    const double cap = draw::hundredths(s.capacitor);
    char pct[12];
    draw::percentText(cap, pct, sizeof pct);
    write(rx + 266, 312, 22, OSM_AT_RIGHT | OSM_BOLD, levelColor(cap), pct);
    jewelLadder(rx + 22, 322, 244, 10, cap, levelStone(cap), true);
  } else {
    write(rx + 266, 312, 20, OSM_AT_RIGHT, kDead, ftl_words::kNoData);
    jewelLadder(rx + 22, 322, 244, 10, 0.0, kStoneDark, false);
  }

  // Power Required
  write(rx + 292, 312, 20, OSM_AT_LEFT, kDim, ftl_words::kPowerNeed);
  if (hasFtl) {
    const double need = draw::hundredths(s.ftl_power_need);
    char pct[12];
    draw::percentText(need, pct, sizeof pct);
    const bool enough = hasCap && (s.capacitor >= s.ftl_power_need);
    write(rx + rw - 22, 312, 22, OSM_AT_RIGHT | OSM_BOLD, hasCap ? (enough ? kGreen : kRed) : kAmber, pct);
    jewelLadder(rx + 292, 322, 244, 10, need, hasCap ? (enough ? kStoneGreen : kStoneRed) : kStoneAmber, true);
  } else {
    write(rx + rw - 22, 312, 20, OSM_AT_RIGHT, kDead, ftl_words::kNoData);
    jewelLadder(rx + 292, 322, 244, 10, 0.0, kStoneDark, false);
  }

  // Fuel
  const bool hasFuel = (s.has & OSM_HAS_FUEL) != 0;
  write(rx + 22, 370, 20, OSM_AT_LEFT, kDim, ftl_words::kFuel);
  if (hasFuel) {
    const double fuel = draw::hundredths(s.fuel);
    char pct[12];
    draw::percentText(fuel, pct, sizeof pct);
    write(rx + rw - 22, 370, 22, OSM_AT_RIGHT | OSM_BOLD, levelColor(fuel), pct);
    jewelLadder(rx + 22, 378, rw - 44, 10, fuel, levelStone(fuel), true);
  } else {
    write(rx + rw - 22, 370, 20, OSM_AT_RIGHT, kDead, ftl_words::kNoData);
    jewelLadder(rx + 22, 378, rw - 44, 10, 0.0, kStoneDark, false);
  }

  // Right Bottom: Destination & System Pills
  glassBox(rx, 422, rw, 62, kBrassDark);
  write(rx + 22, 444, 17, OSM_AT_LEFT, kDim, ftl_words::kDestination);
  if (hasFtl && s.ftl_dest[0]) write(rx + 22, 472, draw::fitSize(s.ftl_dest, 24, 290, true), OSM_AT_LEFT | OSM_BOLD, kLit, s.ftl_dest);
  else if (hasFtl) write(rx + 22, 472, 20, OSM_AT_LEFT, kDim, ftl_words::kNoDestination);
  else write(rx + 22, 472, 20, OSM_AT_LEFT, kDead, ftl_words::kNoData);

  auto pill = [&](double x, const char* label, uint32_t bit) {
    const bool known = hasOn;
    const bool fitted = known && (s.fitted & bit) != 0;
    const bool on = fitted && (s.on & bit) != 0;
    stone(x, 434, 106, 38, 4, !known ? kStoneDark : on ? kStoneGreen : fitted ? kStoneAmber : kStoneDark);
    const char* txt = !known ? ftl_words::kNoData : on ? ftl_words::kOn : fitted ? ftl_words::kOff : ftl_words::kNone;
    write(x + 53, 450, 13, OSM_AT_MIDDLE, on || (fitted && !on) ? kInk : kDim, label);
    write(x + 53, 466, 15, OSM_AT_MIDDLE | OSM_BOLD, on || (fitted && !on) ? kInk : kDim, txt);
  };
  pill(rx + rw - 234, ftl_words::kPowerPlant, OSM_POWER_PLANT);
  pill(rx + rw - 118, ftl_words::kDrive, OSM_DRIVE);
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

namespace disp_ftl {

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
  const bool active = aboard && v >= 0.3 && (ship.has & OSM_HAS_FTL) && (ship.ftl_state == OSM_FTL_CHARGING || ship.ftl_state == OSM_FTL_ENGAGED);
  if (!d->rise.has) osm_pace(display, active ? 30 : 10);
  osm_panel_begin(display, kGround);
  if (!aboard || v < 0.3) drawAtRest(ship);
  else drawAboard(ship, seconds);
  osm_panel_end();
  if (d->rise.has) screenArms(*d, display, v);
}

void event(OsmShip ship, const OsmEvent* event) {
  for (Display& d : displays) {
    if (!d.id || d.info.ship != ship) continue;
    if (event->kind == OSM_EVENT_POWER_LOW) d.powerLowAt = d.lastSeconds;
  }
}

} // namespace disp_ftl

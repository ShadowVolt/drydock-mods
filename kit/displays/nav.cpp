// SPDX-License-Identifier: MIT
// The navigation display: brass gimbaled attitude indicator (heading, pitch, roll), speed & velocity vector,
// altitude / atmosphere / gravity readout, and FTL destination line.
// From outside: a dark brass-framed panel with the ship's name alone. With "up", it rests in its plate and rises on two brass arms.
#include "osm.h"
#include "displays.h"

#include "../shared/draw.h"
#include "../shared/rise.h"
#include "nav_words.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {

using draw::kPi;

constexpr int kDisplays = 64;
constexpr double kFeetPerMeter = 3.28084;
constexpr double kEarthG = 32.17405;

constexpr uint32_t kGround = 0x1D2C38FF, kGlass = 0x111B24FF, kEdge = 0x3B5163FF, kDim = 0x93A8B7FF, kDead = 0x4B5F6FFF, kLit = 0xF1EEDFFF, kInk = 0x0D151CFF;
constexpr uint32_t kAmber = 0xFFB224FF, kRed = 0xFF5143FF, kGreen = 0x4FD694FF, kCyan = 0x5EC8D8FF, kSky = 0x1B4A68FF, kEarth = 0x5C4326FF;
constexpr uint32_t kBrass = 0xCFA44CFF, kBrassDark = 0x7A5C28FF, kArmLight = 0xF0CF82FF, kArmBrass = 0xCFA44CFF, kArmDark = 0x8A672AFF, kPlate = 0x0B1015FF;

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
  double transitionAt = -100.0;
};
Display displays[kDisplays];

Display* find(OsmDisplay id) {
  for (Display& d : displays)
    if (d.id == id) return &d;
  return nullptr;
}

void rect(double x, double y, double w, double h, double radius, uint32_t rgba) { osm_panel_rect((float)x, (float)y, (float)w, (float)h, (float)radius, rgba); }
void disc(double cx, double cy, double r, uint32_t rgba) { rect(cx - r, cy - r, 2 * r, 2 * r, r, rgba); }
void line(double x1, double y1, double x2, double y2, double w, uint32_t rgba) { osm_panel_line((float)x1, (float)y1, (float)x2, (float)y2, (float)w, rgba); }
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

void distanceText(double feet, char* out, size_t room) {
  const double m = feet / kFeetPerMeter;
  if (fabs(m) < 1000.0) {
    snprintf(out, room, "%.0f %s", floor(m + 0.5), nav_words::kMeters);
    return;
  }
  const double km = m / 1000.0;
  if (fabs(km) < 9.95 && fabs(fabs(km) - floor(fabs(km) + 0.5)) > 0.04) snprintf(out, room, "%.1f %s", floor(km * 10.0 + 0.5) / 10.0, nav_words::kKilometers);
  else snprintf(out, room, "%.0f %s", floor(km + 0.5), nav_words::kKilometers);
}

double clamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

void drawAtRest(const OsmShipState& s) {
  const char* label = (s.has & OSM_HAS_NAME) && s.name[0] ? s.name : nav_words::kTitle;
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

// Clipped artificial horizon ball inside circle (cx, cy, r)
void drawHorizon(double cx, double cy, double r, double pitchDeg, double rollDeg) {
  disc(cx, cy, r, kSky);
  const double rollRad = rollDeg * kPi / 180.0;
  const double cosR = cos(rollRad), sinR = sin(rollRad);
  const double nx = -sinR, ny = cosR; // points downward along rolled horizon normal
  const double shift = clamp(pitchDeg / 45.0, -0.92, 0.92) * r;
  // Build lower-half ground polygon clipped to the circle.
  constexpr int kSeg = 36;
  float poly[(kSeg + 3) * 2];
  int count = 0;
  auto proj = [&](double px, double py) { return (px - cx) * nx + (py - cy) * ny - shift; };
  // Collect points on the circle where proj >= 0, plus the two chord intersections.
  const double chord = sqrt(fmax(0.0, r * r - shift * shift));
  const double tx = cosR, ty = sinR;
  const double p0x = cx + nx * shift - tx * chord, p0y = cy + ny * shift - ty * chord;
  const double p1x = cx + nx * shift + tx * chord, p1y = cy + ny * shift + ty * chord;
  poly[count++] = (float)p0x;
  poly[count++] = (float)p0y;
  const double baseAngle = atan2(ny, nx);
  for (int i = 0; i <= kSeg; i++) {
    const double a = baseAngle - kPi * 0.5 + kPi * i / kSeg;
    const double x = cx + cos(a) * r, y = cy + sin(a) * r;
    if (proj(x, y) >= -0.5) {
      poly[count++] = (float)x;
      poly[count++] = (float)y;
    }
  }
  poly[count++] = (float)p1x;
  poly[count++] = (float)p1y;
  if (count >= 6) osm_panel_shape(poly, (uint32_t)(count / 2), kEarth);

  // Horizon bar
  line(p0x, p0y, p1x, p1y, 3.0, kBrass);

  // Pitch ladder ticks (-30, -15, +15, +30)
  static const int marks[4] = {-30, -15, 15, 30};
  for (int deg : marks) {
    const double off = shift - (deg / 45.0) * r;
    if (fabs(off) > r * 0.78) continue;
    const double half = (abs(deg) == 30) ? 28.0 : 18.0;
    const double mx = cx + nx * off, my = cy + ny * off;
    line(mx - tx * half, my - ty * half, mx + tx * half, my + ty * half, 2.0, kLit);
  }

  // Fixed brass center reticle
  line(cx - 46, cy, cx - 14, cy, 3.5, kAmber);
  line(cx + 14, cy, cx + 46, cy, 3.5, kAmber);
  disc(cx, cy, 4.5, kAmber);
}

void drawAboard(const OsmShipState& s) {
  const bool hasAlert = (s.has & OSM_HAS_ALERT) != 0;
  const uint32_t alert = hasAlert && s.alert <= 2 ? s.alert : 0;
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
    line(x - k * 12, y + j * 14, x + k * 14, y - j * 12, 2, kBrass);
    disc(x + k * 6, y + j * 6, 4, kBrass);
  }

  // Header
  const char* shipName = (s.has & OSM_HAS_NAME) && s.name[0] ? s.name : nav_words::kTitle;
  write(38, 66, draw::fitSize(shipName, 44, 420), OSM_AT_LEFT, kLit, shipName);
  write(512, 66, 26, OSM_AT_MIDDLE | OSM_BOLD, kBrass, nav_words::kTitle);
  const uint32_t alertColor[3] = {kGreen, kAmber, kRed};
  const uint32_t* alertStone[3] = {kStoneGreen, kStoneAmber, kStoneRed};
  if (hasAlert) {
    write(782, 66, 36, OSM_AT_RIGHT | OSM_BOLD, alertColor[alert], nav_words::kAlerts[alert]);
    for (int i = 0; i < 3; i++) roundStone(826 + i * 68, 54, 21, (int)alert == i ? alertStone[i] : kStoneDark, (int)alert == i);
  } else {
    write(782, 66, 28, OSM_AT_RIGHT, kDead, nav_words::kNoData);
    for (int i = 0; i < 3; i++) roundStone(826 + i * 68, 54, 21, kStoneDark, false);
  }

  // Left: Brass gimbaled Attitude Indicator
  const double ax = 36, ay = 98, aw = 420, ah = 386;
  glassBox(ax, ay, aw, ah, kBrassDark);
  write(ax + 20, ay + 34, 22, OSM_AT_LEFT | OSM_BOLD, kBrass, nav_words::kAttitude);
  const double cx = ax + aw * 0.5, cy = ay + 200, r = 114;

  const bool hasAtt = (s.has & OSM_HAS_ATTITUDE) != 0;
  double heading = 0.0, pitch = 0.0, roll = 0.0;
  bool validAtt = false;
  if (hasAtt) {
    const double fx = s.forward[0], fy = s.forward[1], fz = s.forward[2];
    const double ux = s.up[0], uy = s.up[1], uz = s.up[2];
    const double fl = sqrt(fx * fx + fy * fy + fz * fz);
    const double ul = sqrt(ux * ux + uy * uy + uz * uz);
    if (fl > 1e-5 && ul > 1e-5) {
      const double nfx = fx / fl, nfy = fy / fl, nfz = fz / fl;
      const double nux = ux / ul, nuy = uy / ul, nuz = uz / ul;
      // Right = forward x up
      const double rz = nfx * nuy - nfy * nux;
      heading = atan2(nfx, nfy) * 180.0 / kPi;
      if (heading < 0.0) heading += 360.0;
      pitch = asin(clamp(nfz, -1.0, 1.0)) * 180.0 / kPi;
      roll = atan2(rz, nuz) * 180.0 / kPi;
      validAtt = true;
    }
  }

  if (validAtt) {
    drawHorizon(cx, cy, r, pitch, roll);
  } else {
    disc(cx, cy, r, kGlass);
    write(cx, cy + 8, 22, OSM_AT_MIDDLE, kDead, nav_words::kNoAttitudeData);
  }
  // Outer brass bezel ticks
  for (int a = 0; a < 360; a += 15) sector(cx, cy, a % 45 ? r + 4 : r + 2, r + 11, a - (a % 45 ? 0.8 : 1.4), a + (a % 45 ? 0.8 : 1.4), kBrass);
  sector(cx, cy, r, r + 4, 0, 360, kBrassDark);

  if (validAtt) {
    char hdg[24], pr[48];
    snprintf(hdg, sizeof hdg, "%s %03.0f", nav_words::kHeading, floor(heading + 0.5) >= 360.0 ? 0.0 : floor(heading + 0.5));
    write(ax + aw - 20, ay + 34, 24, OSM_AT_RIGHT | OSM_BOLD, kLit, hdg);
    snprintf(pr, sizeof pr, "%s %+.1f deg   %s %+.1f deg", nav_words::kPitch, pitch, nav_words::kRoll, roll);
    write(cx, ay + 362, 22, OSM_AT_MIDDLE, kLit, pr);
  } else {
    write(ax + aw - 20, ay + 34, 22, OSM_AT_RIGHT, kDead, nav_words::kNoData);
    write(cx, ay + 362, 22, OSM_AT_MIDDLE, kDead, "--");
  }

  // Right Top: Speed & Velocity Vector
  const double rx = 478, rw = 510;
  glassBox(rx, 98, rw, 166, kBrassDark);
  write(rx + 22, 132, 22, OSM_AT_LEFT | OSM_BOLD, kBrass, nav_words::kSpeed);
  if (s.has & OSM_HAS_SPEED) {
    char sp[32];
    const double mps = s.speed_fps / kFeetPerMeter;
    snprintf(sp, sizeof sp, "%.1f %s", mps, nav_words::kMps);
    write(rx + rw - 22, 136, 34, OSM_AT_RIGHT | OSM_BOLD, kLit, sp);
  } else {
    write(rx + rw - 22, 134, 26, OSM_AT_RIGHT, kDead, nav_words::kNoData);
  }
  rect(rx + 20, 150, rw - 40, 2, 0, kBrassDark);

  write(rx + 22, 182, 20, OSM_AT_LEFT, kDim, nav_words::kVelocity);
  if (s.has & OSM_HAS_VELOCITY) {
    const double vx = s.velocity_fps[0] / kFeetPerMeter, vy = s.velocity_fps[1] / kFeetPerMeter, vz = s.velocity_fps[2] / kFeetPerMeter;
    char vec[80];
    snprintf(vec, sizeof vec, "X %+.1f   Y %+.1f   Z %+.1f %s", vx, vy, vz, nav_words::kMps);
    write(rx + 22, 224, draw::fitSize(vec, 25, rw - 130, true), OSM_AT_LEFT | OSM_BOLD, kCyan, vec);
    // Mini horizontal velocity arrow indicator
    const double mx = rx + rw - 60, my = 208, mr = 34;
    sector(mx, my, mr - 2, mr, 0, 360, kBrassDark);
    disc(mx, my, 3, kBrass);
    const double horiz = sqrt(vx * vx + vy * vy);
    if (horiz > 0.1) {
      const double scale = fmin(1.0, horiz / 200.0) * (mr - 6);
      line(mx, my, mx + (vx / horiz) * scale, my - (vy / horiz) * scale, 3.0, kCyan);
    }
  } else {
    write(rx + 22, 222, 24, OSM_AT_LEFT, kDead, nav_words::kNoVelocityData);
  }

  // Right Middle: Altitude, Atmosphere, Gravity
  glassBox(rx, 280, rw, 122, kBrassDark);
  write(rx + 22, 312, 22, OSM_AT_LEFT | OSM_BOLD, kBrass, nav_words::kEnvironment);
  rect(rx + 20, 324, rw - 40, 2, 0, kBrassDark);
  if (s.has & OSM_HAS_ALTITUDE) {
    char alt[32], grav[40];
    distanceText(s.altitude_ft, alt, sizeof alt);
    const double g = s.gravity_fps2 / kEarthG;
    snprintf(grav, sizeof grav, "%.2f g", g);
    write(rx + 22, 352, 18, OSM_AT_LEFT, kDim, nav_words::kAltitude);
    write(rx + 22, 384, 28, OSM_AT_LEFT | OSM_BOLD, kLit, alt);
    write(rx + 190, 352, 18, OSM_AT_LEFT, kDim, nav_words::kGravity);
    write(rx + 190, 384, 28, OSM_AT_LEFT | OSM_BOLD, kLit, grav);
    const bool atmo = s.in_atmosphere != 0;
    stone(rx + 332, 338, 156, 48, 6, atmo ? kStoneCyan : kStoneDark);
    write(rx + 410, 370, 20, OSM_AT_MIDDLE | OSM_BOLD, atmo ? kInk : kDim, atmo ? nav_words::kAtmosphere : nav_words::kVacuum);
  } else {
    write(rx + 22, 370, 26, OSM_AT_LEFT, kDead, nav_words::kNoAltitudeData);
  }

  // Right Bottom: FTL Destination Line
  glassBox(rx, 418, rw, 66, kBrassDark);
  write(rx + 22, 444, 18, OSM_AT_LEFT, kDim, nav_words::kDestination);
  if (s.has & OSM_HAS_FTL) {
    const uint32_t st = s.ftl_state <= (uint32_t)OSM_FTL_COOLING ? s.ftl_state : (uint32_t)OSM_FTL_OFF;
    const uint32_t* stStones[5] = {kStoneDark, kStoneAmber, kStoneGreen, kStoneCyan, kStoneRed};
    const bool lit = st != OSM_FTL_OFF;
    stone(rx + rw - 134, 430, 114, 42, 5, stStones[st]);
    write(rx + rw - 77, 459, 19, OSM_AT_MIDDLE | OSM_BOLD, lit ? kInk : kDim, nav_words::kFtlStates[st]);
    if (s.ftl_dest[0]) write(rx + 22, 472, draw::fitSize(s.ftl_dest, 24, rw - 170, true), OSM_AT_LEFT | OSM_BOLD, kLit, s.ftl_dest);
    else write(rx + 22, 472, 22, OSM_AT_LEFT, kDim, nav_words::kNoDestination);
  } else {
    write(rx + 22, 472, 22, OSM_AT_LEFT, kDead, nav_words::kNoFtlData);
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

namespace disp_nav {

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
  if (!d->rise.has) osm_pace(display, 10);
  osm_panel_begin(display, kGround);
  if (!aboard || v < 0.3) drawAtRest(ship);
  else drawAboard(ship);
  osm_panel_end();
  if (d->rise.has) screenArms(*d, display, v);
}

void event(OsmShip ship, const OsmEvent* event) {
  for (Display& d : displays) {
    if (!d.id || d.info.ship != ship) continue;
    if (event->kind == OSM_EVENT_LANDED || event->kind == OSM_EVENT_TOOK_OFF || event->kind == OSM_EVENT_FTL_ON || event->kind == OSM_EVENT_FTL_OFF) {
      d.transitionAt = d.lastSeconds;
    }
  }
}

} // namespace disp_nav

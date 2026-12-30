// SPDX-License-Identifier: MIT
// The 3D navmap hologram: brass system chart of stars, planets, moons, and stations relative to the ship.
// Uses logarithmic radial scaling so nearby stations and distant stars both read clearly on one chart.
// Matches Orrery radar's Option B smooth idle folding: when !aboard, sensors are off, or unseated with "up",
// the brass rings and meridian arches fold flat into the plate.
#include "osm.h"
#include "displays.h"

#include "../shared/draw.h"
#include "../shared/rise.h"
#include "navmap_words.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {

using draw::kPi;

constexpr int kDisplays = 64;
constexpr int kContacts = 128;
constexpr int kNamed = 10;
constexpr int kRings = 3;
constexpr double kFeetPerMeter = 3.28084;

constexpr uint32_t kLight = 0xF0CF82FF, kBrass = 0xCFA44CFF, kDark = 0x8A672AFF, kDeep = 0x12383F88, kName = 0xFBF1D9FF, kUnlit = 0x1A1712FF;
constexpr uint32_t kShip[3] = {0xFFFFFFFF, 0xE8DEC4FF, 0xA79A78FF};
constexpr uint32_t kStar[3] = {0xFFF6D2FF, 0xFFD15CFF, 0xD08F22FF};
constexpr uint32_t kPlanet[3] = {0xA9CFC7FF, 0x5C9A92FF, 0x2F5F5BFF};
constexpr uint32_t kBead[5][3] = {
    {0xFFF0B8FF, 0xEBC55AFF, 0xA5812BFF},
    {0x9CC2F5FF, 0x4A84DAFF, 0x2A5199FF},
    {0x8FDDA6FF, 0x3BA063FF, 0x1F653BFF},
    {0xFFFFFFFF, 0xD5D0C2FF, 0x918B7CFF},
    {0xFF9C85FF, 0xE03A22FF, 0x961F12FF}};

struct Bodies {
  draw::Body dart, gem4, drum, ball;
};
Bodies bodies;

void makeBodies() {
  draw::Body& d = bodies.dart = {};
  const double v[6][3] = {{0, 1, 0}, {-.62, -.8, 0}, {.62, -.8, 0}, {0, -.5, 0}, {0, -.42, .3}, {0, -.42, -.16}};
  const int t[8][3] = {{0, 1, 4}, {0, 4, 2}, {1, 3, 4}, {2, 4, 3}, {0, 5, 1}, {0, 2, 5}, {1, 5, 3}, {2, 3, 5}};
  for (const auto& p : v) draw::corner(d, p[0], p[1], p[2]);
  for (const auto& k : t) draw::triangle(d, k[0], k[1], k[2]);
  draw::finish(d);
  bodies.gem4 = draw::gem(4, 1, 1);
  bodies.drum = draw::prism(8, .45);
  bodies.ball = draw::ball(12, 7);
}

struct Display {
  OsmDisplay id = 0;
  OsmDisplayInfo info = {};
  rise::Rise rise = {};
  double open = 0.0;
  double lastAt = 0.0;
  bool hasDrawn = false;
};
Display displays[kDisplays];

Display* find(OsmDisplay id) {
  for (Display& d : displays)
    if (d.id == id) return &d;
  return nullptr;
}

double eye[3];

bool sensorsWork(const OsmShipState& s) {
  return (s.has & OSM_HAS_SENSOR_RANGE) && (s.has & OSM_HAS_ON) && (s.on & OSM_SENSORS) && s.sensor_range_ft > 0.0f;
}

const char* sensorsWord(const OsmShipState& s) {
  return ((s.has & OSM_HAS_ON) && (s.fitted & OSM_SENSORS)) ? navmap_words::kSensorsOff : navmap_words::kNoSensors;
}

bool isChartBody(uint32_t kind) {
  return kind == OSM_CONTACT_STAR || kind == OSM_CONTACT_PLANET || kind == OSM_CONTACT_STATION;
}

void formatDist(double feet, char* out, size_t room) {
  const double m = feet / kFeetPerMeter;
  if (m < 1000.0) snprintf(out, room, "%.0f %s", floor(m + 0.5), navmap_words::kMeters);
  else if (m < 1000000.0) snprintf(out, room, "%.0f %s", floor(m / 1000.0 + 0.5), navmap_words::kKilometers);
  else snprintf(out, room, "%.0f %s", floor(m / 1000000.0 + 0.5), navmap_words::kMegameters);
}

struct Place {
  const OsmContact* c;
  double x, y, z, far, distFt;
  bool beyond;
};

int placesOf(const OsmContact* list, uint32_t n, double R, double lift, double go, Place* out) {
  int count = 0;
  double minLog = 1e30, maxLog = -1e30;
  for (uint32_t i = 0; i < n; i++) {
    if (!isChartBody(list[i].kind)) continue;
    const double d = sqrt((double)list[i].at[0] * list[i].at[0] + (double)list[i].at[1] * list[i].at[1] + (double)list[i].at[2] * list[i].at[2]);
    const double l = log10(fmax(1000.0, d));
    if (l < minLog) minLog = l;
    if (l > maxLog) maxLog = l;
  }
  const double span = fmax(1.0, maxLog - minLog);
  for (uint32_t i = 0; i < n && count < kContacts; i++) {
    const OsmContact& c = list[i];
    if (!isChartBody(c.kind)) continue;
    const double cx = c.at[0], cy = c.at[1], cz = c.at[2];
    double d = sqrt(cx * cx + cy * cy + cz * cz);
    if (d < 1.0) d = 1.0;
    const double u = (log10(fmax(1000.0, d)) - minLog) / span;
    double r = R * (0.20 + 0.76 * u) * go;
    const double up = cz / d;
    if (r * up < -lift * 0.84) r = -lift * 0.84 / up;
    Place& p = out[count++];
    p = {};
    p.c = &c;
    p.distFt = d;
    p.x = cx / d * r;
    p.y = cy / d * r;
    p.z = lift + up * r * 0.65;
    p.beyond = (p.z < lift) == (eye[2] > lift);
    p.far = sqrt((p.x - eye[0]) * (p.x - eye[0]) + (p.y - eye[1]) * (p.y - eye[1]) + (p.z - eye[2]) * (p.z - eye[2]));
  }
  return count;
}

void drawBody(const Place& p, double W, double L, double go) {
  const uint32_t kind = p.c->kind;
  draw::line(p.x, p.y, L, p.x, p.y, p.z, 2.2, kLight);
  if (kind == OSM_CONTACT_STAR) {
    const double k = W * 0.044 * go;
    for (int i = 0; i < 3; i++) draw::solid(bodies.gem4, eye, p.x, p.y, p.z, k * (i == 0 ? 2.1 : 0.34), k * (i == 1 ? 2.1 : 0.34), k * (i == 2 ? 2.1 : 0.34), kStar);
    draw::solid(bodies.ball, eye, p.x, p.y, p.z, k, k, k, kStar);
  } else if (kind == OSM_CONTACT_PLANET) {
    const double k = W * 0.032 * go;
    draw::solid(bodies.ball, eye, p.x, p.y, p.z, k, k, k, kPlanet);
    float q[64 * 3];
    for (int i = 0; i < 32; i++)
      for (int j = 0; j < 2; j++) {
        const double a = 2 * kPi * (i + j) / 32;
        float* ptr = q + 3 * (2 * i + j);
        ptr[0] = (float)(p.x + k * 1.55 * cos(a));
        ptr[1] = (float)(p.y + k * 1.55 * sin(a));
        ptr[2] = (float)(p.z + k * 0.45 * cos(a));
      }
    osm_scene_lines(q, 64, 1.8f, kLight);
  } else {
    const uint32_t* g = kBead[p.c->stance <= (uint32_t)OSM_ENEMY ? p.c->stance : 0];
    const double m = W * 0.028 * go;
    draw::solid(bodies.drum, eye, p.x, p.y, p.z, m * 1.3, m * 1.3, m * 1.0, g);
  }
}

template <class One, class Ship>
void eachBody(const Place* all, int count, bool beyond, double lift, One one, Ship ship) {
  const double own = sqrt(eye[0] * eye[0] + eye[1] * eye[1] + (lift - eye[2]) * (lift - eye[2]));
  int some[kContacts], n = 0;
  for (int i = 0; i < count; i++) {
    if (all[i].beyond != beyond) continue;
    int j = n++;
    for (; j > 0 && all[some[j - 1]].far < all[i].far; j--) some[j] = some[j - 1];
    some[j] = i;
  }
  bool done = beyond;
  for (int i = 0; i < n; i++) {
    const Place& p = all[some[i]];
    if (!done && p.far < own) {
      ship();
      done = true;
    }
    one(p);
  }
  if (!done) ship();
}

void chart(Display& d, const OsmShipState& s, bool showNames, double seconds) {
  static OsmContact list[kContacts];
  static Place all[kContacts];
  const OsmDisplay id = d.id;
  const double W = fmin(d.info.width_ft, d.info.height_ft) * (d.info.scale_100 / 100.0), R = W * 0.42;
  const bool aboard = osm_aboard(id) != 0;
  const bool works = aboard && sensorsWork(s);
  const double want = works ? rise::step(d.rise, d.info, seconds) : 0.0;
  if (!d.hasDrawn) {
    d.open = want;
    d.hasDrawn = true;
  } else {
    const double passed = fmin(rise::kMostStep, fmax(0.0, seconds - d.lastAt)) / rise::kSeconds;
    d.open = d.open < want ? fmin(want, d.open + passed) : fmax(want, d.open - passed);
  }
  d.lastAt = seconds;
  const double v = d.open;
  const bool active = rise::moving(d.rise) || fabs(want - d.open) > 1e-6;
  osm_pace(id, active ? 60 : 10);

  const double low = 0.02;
  const float raise = disp_info::raiseFt(d.info);
  const bool holoTag = disp_info::hasHoloFlag(d.info);
  const double liftTop = raise > 0.0f ? (double)raise : R * 0.50;
  auto lift = [&](int k) { return low + (liftTop - low) * draw::stage(v, 0.06 * k, 0.5 + 0.06 * k); };
  const double L = lift(2);

  float from[3];
  if (osm_viewer(id, from)) eye[0] = from[0], eye[1] = from[1], eye[2] = from[2];
  else eye[0] = 0, eye[1] = -60, eye[2] = 12;

  const double size = W * 0.04, go = draw::stage(v, 0.6, 1.0), words = draw::stage(v, 0.85, 1.0);
  int count = 0;
  if (works && go > 0.0) {
    uint32_t n = osm_contacts(d.info.ship, list, sizeof list[0], kContacts);
    if (n > kContacts) n = kContacts;
    count = placesOf(list, n, R, L, go, all);
  }

  const double bright = draw::stage(v, 0.0, 0.4);
  const uint32_t brass = draw::mix(kDark, kBrass, aboard ? bright : 0.0);
  auto one = [&](const Place& p) { drawBody(p, W, L, go); };

  osm_scene_begin(id);
  eachBody(all, count, true, L, one, [] {});
  if (aboard && v > 0.3 && !holoTag) draw::levelSector(0, R, 0, 360, L, draw::fade(kDeep, draw::stage(v, 0.3, 0.7)));
  for (int i = kRings - 1; i >= 0; i--) {
    const double rr = i == 2 ? R : R * (i + 1) / 3.0;
    draw::levelSector(rr - W * (i == 2 ? 0.016 : 0.007), rr, 0, 360, lift(2 - i), brass);
  }
  constexpr double kDiag = 0.70710678118654752440; // cos(45 deg) = sin(45 deg)
  for (int k = 0; k < 2; k++) {
    float p[96 * 3];
    const double a1 = kPi / 2 * draw::stage(v, 0.35 + 0.08 * k, 0.85 + 0.08 * k), side = cos(a1), high = sin(a1), z = lift(0);
    for (int i = 0; i < 48; i++)
      for (int j = 0; j < 2; j++) {
        const double a = kPi * (i + j) / 48, c = R * cos(a), o = R * sin(a);
        const double lx = k ? o * side : c, ly = k ? c : o * side;
        float* q = p + 3 * (2 * i + j);
        q[0] = (float)((lx - ly) * kDiag);
        q[1] = (float)((lx + ly) * kDiag);
        q[2] = (float)(z + o * high);
      }
    osm_scene_lines(p, 96, 2.0f, draw::fade(brass, aboard ? 0.6 : 0.4));
  }
  if (!aboard) {
    osm_scene_end();
    return;
  }
  for (int a = 0; a < 360; a += 15) {
    const double wide = a % 45 ? 0.5 : 0.9;
    draw::levelSector(R, R + W * (a % 45 ? 0.01 : 0.02), a - wide, a + wide, lift(0), brass);
  }
  // Subtle brass compass star
  for (int i = 0; i < 8; i++) {
    const double a = i * kPi / 4, far = i == 0 ? R - W * 0.016 : i % 2 ? W * 0.065 : W * 0.11, near = W * 0.025, x = far * sin(a), y = far * cos(a), dim = 0.45 + 0.55 * bright;
    draw::levelTriangle(0, 0, x, y, near * sin(a - kPi / 8), near * cos(a - kPi / 8), L, draw::mix(kUnlit, kLight, dim));
    draw::levelTriangle(0, 0, x, y, near * sin(a + kPi / 8), near * cos(a + kPi / 8), L, draw::mix(kUnlit, kDark, dim));
  }
  draw::levelTriangle(0, R + W * 0.06, -W * 0.022, R + W * 0.004, W * 0.022, R + W * 0.004, lift(0), draw::mix(kDark, kLight, bright));

  if (v < 0.3) {
    osm_scene_end();
    return;
  }
  for (int i = 0; i < count; i++) draw::foot(all[i].x, all[i].y, L, W * 0.014, kLight);

  const double grown = draw::stage(v, 0.3, 0.6);
  eachBody(all, count, false, L, one, [&] {
    draw::solid(bodies.dart, eye, 0, 0, L + W * 0.012, W * 0.03 * grown, W * 0.052 * grown, W * 0.06 * grown, kShip);
  });

  if (words > 0.0) {
    draw::text(0, R + W * 0.075, L, size, OSM_AT_MIDDLE | OSM_BOLD, draw::fade(kLight, words), navmap_words::kBow);
    if ((s.has & OSM_HAS_FTL) && s.ftl_dest[0]) {
      char destLine[80];
      snprintf(destLine, sizeof destLine, "%s: %s", navmap_words::kDest, s.ftl_dest);
      draw::text(0, R + W * 0.145, L + W * 0.02, W * 0.036, OSM_AT_MIDDLE, draw::fade(kLight, words), destLine);
    }
    if (!works) {
      draw::text(0, 0, L + W * 0.08, W * 0.062, OSM_AT_MIDDLE, draw::fade(kName, words), sensorsWord(s));
    } else if (count == 0) {
      draw::text(0, 0, L + W * 0.08, W * 0.056, OSM_AT_MIDDLE, draw::fade(kName, words), navmap_words::kNoBodies);
    } else if (showNames) {
      const int named = count < kNamed ? count : kNamed;
      for (int i = 0; i < named; i++) {
        const Place& p = all[i];
        const char* nm = p.c->name[0] ? p.c->name : "";
        char dist[24];
        formatDist(p.distFt, dist, sizeof dist);
        const double zOff = W * (p.c->kind == OSM_CONTACT_STAR ? 0.095 : 0.065) + (i % 3) * W * 0.028;
        draw::line(p.x, p.y, p.z, p.x, p.y, p.z + zOff - size * 0.15, 1.0, draw::fade(kName, 0.5 * words));
        if (nm[0]) draw::text(p.x, p.y, p.z + zOff, size, OSM_AT_MIDDLE, draw::fade(kName, words), nm);
        draw::text(p.x, p.y, p.z + zOff - size * 0.95, size * 0.72, OSM_AT_MIDDLE, draw::fade(kLight, 0.9 * words), dist);
      }
    }
  }
  osm_scene_end();
}

} // namespace

namespace disp_navmap {

int start() {
  makeBodies();
  return 1;
}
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
  char option[8];
  const bool showNames = !osm_option("navmap-names", option, sizeof option) || strcmp(option, "off") != 0;
  chart(*d, ship, showNames, seconds);
}

} // namespace disp_navmap

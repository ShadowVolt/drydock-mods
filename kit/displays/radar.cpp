// SPDX-License-Identifier: MIT
// The 3D radar, "Orrery": brass rings under two arches, a compass star, the contacts as enamel beads on pins, colored by stance and shaped by kind, the nearest eight
// named. Distance goes by its square root, so near and far both show; the outer ring is the sensor range. Planets and stars stand at the edge. A contact that hides
// shows as the game shows it. From outside: the rings and arches alone.
// With "up", or while idle (outside or sensors off), the rings and arches lie flat in the plate as an inlay; they rise one after another, then the arches swing up and the contacts go out to their places.
#include "osm.h"
#include "displays.h"

#include "../shared/draw.h"
#include "../shared/rise.h"
#include "radar_words.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {

using draw::kPi;

constexpr int kDisplays = 64;  // the host opens at most 32 a ship
constexpr int kContacts = 128; // the nearest
constexpr int kNamed = 8;
constexpr int kRings = 3;
constexpr int kKept = 2 + kRings; // places that no name may cover
constexpr double kFeetPerMeter = 3.28084;
constexpr double kSoon[3] = {1.5, 3, 5}; // seconds ahead that a name looks before it moves

constexpr uint32_t kLight = 0xF0CF82FF, kBrass = 0xCFA44CFF, kDark = 0x8A672AFF, kDeep = 0x12383F88, kName = 0xFBF1D9FF, kUnlit = 0x1A1712FF;
constexpr uint32_t kShip[3] = {0xFFFFFFFF, 0xE8DEC4FF, 0xA79A78FF}, kStar[3] = {0xFFF6D2FF, 0xFFD15CFF, 0xD08F22FF}, kPlanet[3] = {0xA9CFC7FF, 0x5C9A92FF, 0x2F5F5BFF};
constexpr uint32_t kBead[5][3] = { // not known, own, friend, neutral, enemy; light, middle, dark
    {0xFFF0B8FF, 0xEBC55AFF, 0xA5812BFF}, {0x9CC2F5FF, 0x4A84DAFF, 0x2A5199FF}, {0x8FDDA6FF, 0x3BA063FF, 0x1F653BFF},
    {0xFFFFFFFF, 0xD5D0C2FF, 0x918B7CFF}, {0xFF9C85FF, 0xE03A22FF, 0x961F12FF}};

struct Bodies {
  draw::Body dart, gem4, gem6, spike, box, drum, cone, ball, rock;
};
Bodies bodies; // made at the mod's start

void makeBodies() {
  draw::Body& d = bodies.dart = {};
  const double v[6][3] = {{0, 1, 0}, {-.62, -.8, 0}, {.62, -.8, 0}, {0, -.5, 0}, {0, -.42, .3}, {0, -.42, -.16}};
  const int t[8][3] = {{0, 1, 4}, {0, 4, 2}, {1, 3, 4}, {2, 4, 3}, {0, 5, 1}, {0, 2, 5}, {1, 5, 3}, {2, 3, 5}};
  for (const auto& p : v) draw::corner(d, p[0], p[1], p[2]);
  for (const auto& k : t) draw::triangle(d, k[0], k[1], k[2]);
  draw::finish(d);
  bodies.gem4 = draw::gem(4, 1, 1);
  bodies.gem6 = draw::gem(6, .9, .9);
  bodies.spike = draw::gem(4, 2.4, .7);
  bodies.box = draw::prism(4, .7);
  bodies.drum = draw::prism(8, .45);
  bodies.cone = draw::gem(4, 1.3, .01);
  bodies.ball = draw::ball(12, 7);
  bodies.rock = draw::gem(5, .7, .9);
}

// A display's names: whose, since when, how high over its place, and how high it is drawn.
struct Name {
  bool used;
  bool fresh;
  uint32_t id;
  double since, off, drawn;
  bool moves;              // `at`, `qx`, `qy` and the speed hold something
  double at, qx, qy, vx, vy; // where its place was seen last, and how fast it goes in the picture
};

struct Display {
  OsmDisplay id = 0; // 0: free
  OsmDisplayInfo info;
  rise::Rise rise = {};
  Name names[kNamed] = {};
  double open = 0;
  double lastAt = 0;
  bool hasDrawn = false;
};
Display displays[kDisplays];

Display* find(OsmDisplay id) {
  for (Display& d : displays)
    if (d.id == id) return &d;
  return nullptr;
}

// Where the viewer's eye is; a body shows only the sides that face it.
double eye[3];

/* ---------------------------------------------------------------- Rings and distances */

// A distance that reads well: 1, 1.5, 2, 3, 4, 5, 6, 8 and their tens.
double roundOff(double m) {
  const double ten = pow(10, floor(log10(m))), k = m / ten;
  double best = 1;
  static const double nice[] = {1.0, 1.5, 2.0, 3.0, 4.0, 5.0, 6.0, 8.0, 10.0};
  for (double a : nice)
    if (fabs(a - k) < fabs(best - k)) best = a;
  return best * ten;
}
void distanceText(double m, char* out, size_t room) {
  if (m < 1000) {
    snprintf(out, room, "%.0f %s", floor(m + .5), radar_words::kMeters);
    return;
  }
  const double k = m / 1000;
  if (k < 9.95 && fabs(k - floor(k + .5)) > .04) snprintf(out, room, "%.1f %s", floor(k * 10 + .5) / 10, radar_words::kKilometers);
  else snprintf(out, room, "%.0f %s", floor(k + .5), radar_words::kKilometers);
}

struct Ring {
  double r;
  char text[24];
};
// The three rings: how far out, and what stands on them; thirds without distances when the sensors don't work.
void ringsOf(double R, bool works, double range_ft, Ring at[kRings]) {
  if (!works) {
    for (int i = 0; i < kRings; i++) at[i] = {i == 2 ? R : R * (i + 1) / 3, ""};
    return;
  }
  const double m = range_ft / kFeetPerMeter, a = roundOff(m / 9), b = roundOff(m * 4 / 9), far[kRings] = {a, b, m};
  for (int i = 0; i < kRings; i++) {
    at[i].r = i == 2 ? R : R * sqrt(far[i] / m);
    distanceText(far[i], at[i].text, sizeof at[i].text);
  }
}
bool sensorsWork(const OsmShipState& s) { return (s.has & OSM_HAS_SENSOR_RANGE) && (s.on & OSM_SENSORS) && s.sensor_range_ft > 0; }
const char* sensorsWord(const OsmShipState& s) { return s.fitted & OSM_SENSORS ? radar_words::kSensorsOff : radar_words::kNoSensors; }

/* ---------------------------------------------------------------- Contacts */

// Where a contact stands. Those on the far side of the plane, seen from the eye, are `beyond`.
struct Place {
  const OsmContact* c;
  bool edge, beyond, named, away;
  double x, y, z, far;
  double tx, ty, tz; // its name
  double lx, ly, lz; // the end of the line to its name
};

int placesOf(const OsmContact* list, int n, double R, double lift, double range_ft, double out_, Place* out) {
  int count = 0;
  for (int i = 0; i < n; i++) {
    const OsmContact& c = list[i];
    const double cx = c.at[0], cy = c.at[1], cz = c.at[2];
    double d = sqrt(cx * cx + cy * cy + cz * cz);
    if (d == 0) d = 1;
    const bool edge = c.kind == OSM_CONTACT_PLANET || c.kind == OSM_CONTACT_STAR;
    if (!edge && d > range_ft * 1.001) continue;
    double r = (edge ? R : fmax(R * .13, R * sqrt(d / range_ft))) * out_;
    const double up = cz / d;
    if (r * up < -lift * .86) r = -lift * .86 / up; // never under the table
    Place& p = out[count++];
    p = {};
    p.c = &c, p.edge = edge;
    p.x = cx / d * r, p.y = cy / d * r, p.z = lift + up * r;
    p.beyond = (p.z < lift) == (eye[2] > lift);
    p.far = sqrt((p.x - eye[0]) * (p.x - eye[0]) + (p.y - eye[1]) * (p.y - eye[1]) + (p.z - eye[2]) * (p.z - eye[2]));
  }
  return count;
}

bool threat(const OsmContact& c) { return c.stance == OSM_ENEMY && !(c.flags & OSM_HIDES); }

// Only the edges of a gem, for a contact that hides.
void hiding(const Place& p, double s, double width, uint32_t rgba) {
  const double e[4][2] = {{s, 0}, {0, s}, {-s, 0}, {0, -s}};
  float q[4 * 6 * 3];
  int n = 0;
  auto put = [&](double x, double y, double z) { q[n++] = (float)x, q[n++] = (float)y, q[n++] = (float)z; };
  for (int i = 0; i < 4; i++) {
    const double *m = e[i], *o = e[(i + 1) % 4];
    put(p.x + m[0], p.y + m[1], p.z), put(p.x + o[0], p.y + o[1], p.z);
    put(p.x + m[0], p.y + m[1], p.z), put(p.x, p.y, p.z + s);
    put(p.x + m[0], p.y + m[1], p.z), put(p.x, p.y, p.z - s);
  }
  osm_scene_lines(q, 24, (float)width, rgba);
}
// The body of a contact of the other kinds; s is its size in feet.
void marker(const Place& p, double s, const uint32_t g[3]) {
  const uint32_t k = p.c->kind;
  if (k == OSM_CONTACT_STATION || k == OSM_CONTACT_BUILDING) draw::solid(bodies.box, eye, p.x, p.y, p.z, s * 1.15, s * 1.15, s * 1.15, g);
  else if (k == OSM_CONTACT_MISSILE) draw::solid(bodies.spike, eye, p.x, p.y, p.z, s * .42, s * .42, s * .62, g);
  else if (k == OSM_CONTACT_ASTEROID) draw::solid(bodies.rock, eye, p.x, p.y, p.z, s * .6, s * .5, s * .55, g);
  else {
    const float at[3] = {(float)p.x, (float)p.y, (float)p.z};
    osm_scene_points(at, 1, 7, g[1]);
  }
}
// A planet or a star at the edge; a star has rays, three thin gems through its middle.
void heavenly(const Place& p, double s) {
  const uint32_t* g = p.c->kind == OSM_CONTACT_STAR ? kStar : kPlanet;
  if (p.c->kind == OSM_CONTACT_STAR)
    for (int i = 0; i < 3; i++) draw::solid(bodies.gem4, eye, p.x, p.y, p.z, s * (i == 0 ? 2.1 : .34), s * (i == 1 ? 2.1 : .34), s * (i == 2 ? 2.1 : .34), g);
  draw::solid(bodies.ball, eye, p.x, p.y, p.z, s, s, s, g);
}

// A contact on its pin. W: the face's short side; L: the height of the plane; go: how far out the contacts are.
void drawContact(const Place& c, double W, double L, double go) {
  const uint32_t* g = kBead[c.c->stance <= (uint32_t)OSM_ENEMY ? c.c->stance : 0];
  const uint32_t kind = c.c->kind;
  const double m = W * .027;
  draw::line(c.x, c.y, L, c.x, c.y, c.z, 2.5, kLight);
  if (c.edge) {
    const double k = W * .032 * go;
    heavenly(c, k);
    if (kind == OSM_CONTACT_STAR) return;
    float q[64 * 3];
    for (int i = 0; i < 32; i++)
      for (int j = 0; j < 2; j++) {
        const double a = 2 * kPi * (i + j) / 32;
        float* p = q + 3 * (2 * i + j);
        p[0] = (float)(c.x + k * 1.55 * cos(a)), p[1] = (float)(c.y + k * 1.55 * sin(a)), p[2] = (float)(c.z + k * .5 * cos(a));
      }
    osm_scene_lines(q, 64, 2, kLight);
  } else if (c.c->flags & OSM_HIDES) hiding(c, m, 2.5, g[0]);
  else if (kind == OSM_CONTACT_SHIP) draw::solid(bodies.gem6, eye, c.x, c.y, c.z, m, m, m, g);
  else if (kind == OSM_CONTACT_STATION) draw::solid(bodies.drum, eye, c.x, c.y, c.z, m * 1.3, m * 1.3, m * 1.1, g);
  else if (kind == OSM_CONTACT_PERSON || kind == OSM_CONTACT_VEHICLE || kind == OSM_CONTACT_ANIMAL) draw::solid(bodies.ball, eye, c.x, c.y, c.z, m * .5, m * .5, m * .5, g);
  else marker(c, m, g);
}

// The contacts of one side of the plane, the farthest first, and the ship herself among them on the eye's side.
template <class One, class Ship>
void eachContact(const Place* all, int count, bool beyond, double lift, One one, Ship ship) {
  const double own = sqrt(eye[0] * eye[0] + eye[1] * eye[1] + (lift - eye[2]) * (lift - eye[2]));
  int some[kContacts], n = 0;
  for (int i = 0; i < count; i++) { // sorted as they go in; those as far as each other stay in their order
    if (all[i].beyond != beyond) continue;
    int j = n++;
    for (; j > 0 && all[some[j - 1]].far < all[i].far; j--) some[j] = some[j - 1];
    some[j] = i;
  }
  bool done = beyond;
  for (int i = 0; i < n; i++) {
    const Place& p = all[some[i]];
    if (!done && p.far < own) ship(), done = true;
    one(p);
  }
  if (!done) ship();
}

/* ---------------------------------------------------------------- Names */

Name* nameOf(Display& d, uint32_t id) {
  for (Name& n : d.names)
    if (n.used && n.id == id) return &n;
  return nullptr;
}

// Eight of the contacts have a name: the nearest. One that has its name keeps it until it is no longer among the nearest eleven,
// so that two at the same distance don't take it from each other; a missile always has one.
void chooseNames(Display& d, Place* at, int count, double seconds) {
  int held = 0;
  for (Name& n : d.names) {
    if (!n.used) continue;
    int i = 0;
    while (i < count && at[i].c->id != n.id) i++;
    if (i == count || i > 10) n.used = false;
    else held++;
  }
  int now[kContacts], waiting = 0;
  for (int missiles = 1; missiles >= 0; missiles--)
    for (int i = 0; i < count; i++)
      if ((at[i].c->kind == OSM_CONTACT_MISSILE) == (missiles == 1) && !nameOf(d, at[i].c->id)) now[waiting++] = i;
  for (int w = 0; w < waiting; w++) {
    const OsmContact& c = *at[now[w]].c;
    if (held >= kNamed && c.kind == OSM_CONTACT_MISSILE) {
      Name* far = nullptr;
      for (int i = count - 1; i >= 0 && !far; i--)
        if (at[i].c->kind != OSM_CONTACT_MISSILE) far = nameOf(d, at[i].c->id);
      if (far) far->used = false, held--;
    }
    if (held >= kNamed) continue;
    for (Name& n : d.names)
      if (!n.used) {
        n = {true, true, c.id, seconds, 0, 0, false, 0, 0, 0, 0, 0};
        held++;
        break;
      }
  }
  for (int i = 0; i < count; i++) at[i].named = nameOf(d, at[i].c->id) != nullptr;
}

struct Seen { // a place in the picture: its middle, half its width, its height
  double x, y, half, high;
  int of; // the contact it is, -1 for a name or a kept place
  double vx, vy;
};

struct Kept {
  double x, y, z, width, height;
};

// Names keep out of each other's way as the viewer sees them. A name stands over its contact and stays at that height for as long as it
// touches no other; then it alone moves, to the nearest height with room to spare, now and in the next seconds, and glides there. Those that have stood longest choose
// first. `kept` are places that are taken already.
void placeNames(Display& d, Place* at, int count, double seconds, double size, double above, double middle, const Kept* kept, int keptCount) {
  chooseNames(d, at, count, seconds);
  double f[3] = {-eye[0], -eye[1], middle - eye[2]};
  const double far = sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
  for (double& v : f) v /= far;
  double flat = sqrt(f[0] * f[0] + f[1] * f[1]);
  if (flat == 0) flat = 1e-6;
  const double rx = f[1] / flat, ry = -f[0] / flat, ux = -f[2] * f[0] / flat, uy = -f[2] * f[1] / flat, uz = flat;
  auto see = [&](double x, double y, double z, double out[3]) {
    const double a = x - eye[0], b = y - eye[1], c = z - eye[2], deep = a * f[0] + b * f[1] + c * f[2];
    out[0] = (a * rx + b * ry) / deep, out[1] = (a * ux + b * uy + c * uz) / deep, out[2] = deep;
  };
  static Seen taken[kKept + kNamed], soft[kContacts];
  int takenCount = 0;
  for (int i = 0; i < keptCount; i++) {
    double q[3];
    see(kept[i].x, kept[i].y, kept[i].z, q);
    taken[takenCount++] = {q[0], q[1], kept[i].width / 2 / q[2], kept[i].height / q[2], -1, 0, 0};
  }
  for (int i = 0; i < count; i++) {
    const double r = size * (at[i].edge ? 1.3 : .55);
    double q[3];
    see(at[i].x, at[i].y, at[i].z, q);
    soft[i] = {q[0], q[1] - r / q[2], r / q[2], 2 * r / q[2], i, 0, 0};
  }
  int order[kNamed], named = 0;
  auto before = [&](int a, int b) {
    const Name *p = nameOf(d, at[a].c->id), *q = nameOf(d, at[b].c->id);
    return p->since < q->since || (p->since == q->since && at[a].c->id < at[b].c->id);
  };
  for (int i = 0; i < count && named < kNamed; i++) {
    if (!at[i].named) continue;
    int j = named++;
    for (; j > 0 && before(i, order[j - 1]); j--) order[j] = order[j - 1];
    order[j] = i;
  }
  for (int k = 0; k < named; k++) {
    Place& a = at[order[k]];
    Name& b = *nameOf(d, a.c->id);
    const double up = above * (a.edge ? 1.8 : 1);
    double q[3];
    see(a.x + ux * up, a.y + uy * up, a.z + uz * up, q);
    const double half = draw::textWidth(a.c->name, size) / 2 / q[2], line = size / q[2];
    if (b.moves) {
      const double dt = seconds - b.at;
      if (dt > .02) {
        const double f = fmin(1.0, dt * 3);
        b.vx += ((q[0] - b.qx) / dt - b.vx) * f, b.vy += ((q[1] - b.qy) / dt - b.vy) * f;
        b.qx = q[0], b.qy = q[1], b.at = seconds;
      }
    } else b.moves = true, b.qx = q[0], b.qy = q[1], b.at = seconds, b.vx = b.vy = 0;
    // Does a name at height y touch something in so many seconds, with so much of a line's height to spare.
    auto clash = [&](double y, const Seen& t, double spare, double soon = 0) {
      const double x = q[0] - t.x + (b.vx - t.vx) * soon, u = y - t.y + (b.vy - t.vy) * soon;
      return fabs(x) < half + t.half + line * (.15 + spare) && u < t.high * .8 + line * spare && u > -line * (.8 + spare);
    };
    auto clashes = [&](double y, double spare) {
      for (int i = 0; i < takenCount; i++)
        if (clash(y, taken[i], spare)) return true;
      return false;
    };
    double y = q[1] + b.off / q[2];
    if (b.fresh || clashes(y, .04)) {
      static double tries[1 + 4 * (kKept + kNamed + kContacts)];
      int n = 0;
      tries[n++] = q[1];
      auto offer = [&](const Seen& t) {
        if (t.of == order[k]) return;
        tries[n++] = t.y + t.high * .8 + line * .42;
        tries[n++] = t.y - line * 1.22;
        tries[n++] = t.y + t.high * .8 + line * 1.3;
        tries[n++] = t.y - line * 2.1;
      };
      for (int i = 0; i < takenCount; i++) offer(taken[i]);
      for (int i = 0; i < count; i++) offer(soft[i]);
      double best = 1e9, to = y;
      for (int j = 0; j < n; j++) {
        const double u = tries[j];
        if (a.z + uz * (up + (u - q[1]) * q[2]) < size * .2) continue;
        double cost = fabs(u - q[1]) + (b.fresh ? 0 : 1.2 * fabs(u - y));
        for (int i = 0; i < count; i++)
          if (soft[i].of != order[k] && clash(u, soft[i], 0)) cost += line * 1.2;
        for (int i = 0; i < takenCount; i++)
          for (double soon : kSoon)
            if (clash(u, taken[i], .08, soon)) cost += line * 3.6 / soon;
        if (cost < best && !clashes(u, .38)) best = cost, to = u;
      }
      y = to;
      b.off = (y - q[1]) * q[2];
      if (b.fresh) b.drawn = b.off, b.fresh = false;
    }
    taken[takenCount++] = {q[0], y, half, line, -1, b.vx, b.vy};
    b.drawn += (b.off - b.drawn) * .3;
    const double by = up + b.drawn, end = by > 0 ? by - size * .2 : by + size * .9;
    a.tx = a.x + ux * by, a.ty = a.y + uy * by, a.tz = a.z + uz * by;
    a.away = by > up * 1.9 || by < -up * 2.6;
    a.lx = a.x + ux * end, a.ly = a.y + uy * end, a.lz = a.z + uz * end;
  }
}
// The name, and a thin line to it when it had to move away.
void nameTag(const Place& p, double size, uint32_t rgba, double a) {
  if (p.away) draw::line(p.x, p.y, p.z, p.lx, p.ly, p.lz, 1, draw::fade(rgba, .6 * a));
  draw::text(p.tx, p.ty, p.tz, size, OSM_AT_MIDDLE, draw::fade(rgba, a), p.c->name);
}

/* ---------------------------------------------------------------- The orrery */

void orrery(Display& d, const OsmShipState& s, bool names, double seconds) {
  static OsmContact list[kContacts];
  static Place all[kContacts];
  const OsmDisplay id = d.id;
  const double W = fmin(d.info.width_ft, d.info.height_ft) * (d.info.scale_100 / 100.0), R = W * .42;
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
  const double low = .02;
  const float raise = disp_info::raiseFt(d.info);
  const bool holoTag = disp_info::hasHoloFlag(d.info);
  const double liftTop = raise > 0.0f ? (double)raise : R * .52;
  auto lift = [&](int k) { return low + (liftTop - low) * draw::stage(v, .06 * k, .5 + .06 * k); };
  const double L = lift(2); // the star's plane comes last
  float from[3];
  if (osm_viewer(id, from)) eye[0] = from[0], eye[1] = from[1], eye[2] = from[2];
  else eye[0] = 0, eye[1] = -60, eye[2] = 12; // not known: from aft and above
  Ring at[kRings];
  ringsOf(R, works && v > 0, s.sensor_range_ft, at);
  const double size = W * .04, go = draw::stage(v, .6, 1), words = draw::stage(v, .85, 1);
  int count = 0;
  if (works && go > 0) {
    uint32_t n = osm_contacts(d.info.ship, list, sizeof list[0], kContacts);
    if (n > kContacts) n = kContacts;
    count = placesOf(list, (int)n, R, L, s.sensor_range_ft, go, all);
  }
  Kept kept[kKept] = {{0, R + W * .075, L, W * .1, size}, {0, 0, L - size * .4, W * .08, size * 1.4}};
  int keptCount = 2;
  const double bright = draw::stage(v, 0, .4);
  const uint32_t brass = draw::mix(kDark, kBrass, aboard ? bright : 0);
  auto one = [&](const Place& c) { drawContact(c, W, L, go); };

  osm_scene_begin(id);
  eachContact(all, count, true, L, one, [] {});
  if (aboard && v > .3 && !holoTag) draw::levelSector(0, R, 0, 360, L, draw::fade(kDeep, draw::stage(v, .3, .7)));
  for (int i = 2; i >= 0; i--) draw::levelSector(at[i].r - W * (i == 2 ? .016 : .007), at[i].r, 0, 360, lift(2 - i), brass);
  for (int k = 0; k < 2; k++) { // the arches, fore to aft and across; they lie in the outer ring until they swing up
    float p[96 * 3];
    const double a1 = kPi / 2 * draw::stage(v, .35 + .08 * k, .85 + .08 * k), side = cos(a1), high = sin(a1), z = lift(0);
    for (int i = 0; i < 48; i++)
      for (int j = 0; j < 2; j++) {
        const double a = kPi * (i + j) / 48, c = R * cos(a), o = R * sin(a);
        float* q = p + 3 * (2 * i + j);
        q[0] = (float)(k ? o * side : c), q[1] = (float)(k ? c : o * side), q[2] = (float)(z + o * high);
      }
    osm_scene_lines(p, 96, 2, draw::fade(brass, aboard ? .6 : .4));
  }
  if (!aboard) {
    osm_scene_end();
    return;
  }
  for (int a = 0; a < 360; a += 15) {
    const double wide = a % 45 ? .5 : .9;
    draw::levelSector(R, R + W * (a % 45 ? .01 : .02), a - wide, a + wide, lift(0), brass);
  }
  for (int i = 0; i < 8; i++) { // the star: each point half light, half dark; the bow's runs out to the edge
    const double a = i * kPi / 4, far = i == 0 ? R - W * .016 : i % 2 ? W * .07 : W * .12, near = W * .027, x = far * sin(a), y = far * cos(a), dim = .45 + .55 * bright;
    draw::levelTriangle(0, 0, x, y, near * sin(a - kPi / 8), near * cos(a - kPi / 8), L, draw::mix(kUnlit, kLight, dim));
    draw::levelTriangle(0, 0, x, y, near * sin(a + kPi / 8), near * cos(a + kPi / 8), L, draw::mix(kUnlit, kDark, dim));
  }
  draw::levelTriangle(0, R + W * .06, -W * .022, R + W * .004, W * .022, R + W * .004, lift(0), draw::mix(kDark, kLight, bright));
  if (v < .3) {
    osm_scene_end();
    return;
  }
  for (int i = 0; i < count; i++) {
    const Place& c = all[i];
    draw::foot(c.x, c.y, L, W * .014, threat(*c.c) ? kBead[4][1] : kLight);
    if (c.c->kind == OSM_CONTACT_MISSILE) draw::line(c.x, c.y, L, 0, 0, L, 3, kBead[4][1]);
  }
  const double grown = draw::stage(v, .3, .6);
  eachContact(all, count, false, L, one, [&] { draw::solid(bodies.dart, eye, 0, 0, L + W * .012, W * .03 * grown, W * .052 * grown, W * .06 * grown, kShip); });
  if (words > 0) {
    draw::text(0, R + W * .075, L, size, OSM_AT_MIDDLE | OSM_BOLD, draw::fade(kLight, words), radar_words::kBow);
    if (!works) draw::text(0, 0, L + W * .08, W * .065, OSM_AT_MIDDLE, draw::fade(kName, words), sensorsWord(s));
    else {
      for (int i = 0; i < kRings; i++) { // each ring's distance stands on it, on the starboard side
        const double a = (100 + 18 * i) * kPi / 180, x = at[i].r * sin(a), y = at[i].r * cos(a), z = L + W * .008, high = W * .034;
        draw::text(x, y, z, high, OSM_AT_MIDDLE, draw::fade(kLight, words), at[i].text);
        kept[keptCount++] = {x, y, z, draw::textWidth(at[i].text, high), high};
      }
      if (names) {
        placeNames(d, all, count, seconds, size, W * .036, L, kept, keptCount);
        for (int i = 0; i < count; i++)
          if (all[i].named) nameTag(all[i], size, threat(*all[i].c) ? kBead[4][0] : kName, words);
      }
    }
  }
  osm_scene_end();
}

} // namespace

namespace disp_radar {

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
  OsmShipState ship;
  if (!d || !osm_ship_state(d->info.ship, &ship)) return;
  char option[8];
  const bool names = !osm_option("radar-names", option, sizeof option) || strcmp(option, "off") != 0;
  orrery(*d, ship, names, seconds);
}

} // namespace disp_radar

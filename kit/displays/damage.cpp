// SPDX-License-Identifier: MIT
// The damage display: the ship as a hologram, her own hull made small over the face, lit from above, a brass ring under her that marks the bow. Near damage her faces glow, the
// damaged places carry a cut stone, and their names stand in two columns beside her, those without a known place in a list. From outside: the model alone.
// With "up" she lies as a flat relief in her plate and grows out of it.
//
// The model is made from the ship's own triangles (osm_ship_triangles), a piece at a draw (model.h), and shown as far as it is.
#include "osm.h"
#include "displays.h"

#include "../shared/draw.h"
#include "../shared/rise.h"
#include "damage_model.h"
#include "damage_words.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {

using draw::kPi;

constexpr int kDisplays = 8; // at once; those in one ship share its model
constexpr int kSystems = 128, kStationList = 64;
constexpr int kColumn = 5;      // names in a column
constexpr int kPlacedNamed = 10; // the worst of the damaged places
constexpr int kBook = 64;
constexpr int kPoints = 19000;  // of a scene's 20,000, for the hull's faces and the turrets
constexpr int kGunPoints = 54;
constexpr int kMostFaces = kPoints / 3;
constexpr int kMaking = 600;    // draws at pace 60 while the triangles aren't there

constexpr uint32_t kCalm[7] = {0x16303BFF, 0x1F414EFF, 0x2C5664FF, 0x41707EFF, 0x638F9CFF, 0x92B4BDFF, 0xC6DADDFF};
constexpr uint32_t kAmber = 0xFFB224FF, kRed = 0xFF4A3AFF, kName = 0xFBF1D9FF, kLight = 0xF0CF82FF, kBrass = 0xCFA44CFF, kDark = 0x8A672AFF, kShade = 0x0D161BFF;
constexpr uint32_t kGemAmber[3] = {0xFFE0A0FF, 0xFFB224FF, 0xB9780CFF}, kGemRed[3] = {0xFFB1A6FF, 0xFF4A3AFF, 0xA0211AFF}, kGun[3] = {0xB4CBD0FF, 0x537D8AFF, 0x234753FF};

draw::Body drum, gem; // made at the mod's start

/* ---------------------------------------------------------------- Models, one a ship */

struct Ship {
  OsmShip ship;
  int users;
  int waited;
  model::Model model;
};
Ship ships[kDisplays];
double workedAt = -1e30; // the picture that had its piece: one a picture, however many models are being made

Ship* take(OsmShip ship) {
  for (Ship& s : ships)
    if (s.users && s.ship == ship) {
      s.users++;
      return &s;
    }
  for (Ship& s : ships)
    if (!s.users) {
      s.ship = ship, s.users = 1, s.waited = 0;
      model::start(s.model);
      return &s;
    }
  return nullptr;
}
void give(Ship* s) {
  if (s && !--s->users) model::end(s->model);
}

// Where a name of the columns stands.
struct Callout {
  uint32_t key;
  bool used, hasY;
  int side;
  double y, row;
};

struct Display {
  OsmDisplay id = 0; // 0: free
  OsmDisplayInfo info;
  rise::Rise rise = {};
  Ship* ship = nullptr;
  Callout book[kBook] = {};
};
Display displays[kDisplays];

Display* find(OsmDisplay id) {
  for (Display& d : displays)
    if (d.id == id) return &d;
  return nullptr;
}

double eye[3]; // where the viewer's eye is

/* ---------------------------------------------------------------- Where she stands */

struct Stand {
  double W, k, c, s, z, keel, flat, mx, my, lz;
};

Stand standOf(const Display& d, const model::Model& m, double seconds, double v) {
  Stand t = {};
  t.W = fmin(d.info.width_ft, d.info.height_ft) * (d.info.scale_100 / 100.0);
  const double a = 50 * kPi / 180 * sin(2 * kPi * seconds / 48) * draw::stage(v, .7, 1);
  const double base = d.rise.has ? .02 : 0;
  const float raise = disp_info::raiseFt(d.info);
  const double liftTop = raise > 0.0f ? (double)raise : t.W * .07;
  t.z = base + liftTop * draw::stage(v, 0, .5);
  t.keel = t.z + (t.W * .055 + .001) * draw::stage(v, .1, .7);
  t.flat = .012 + .988 * draw::stage(v, .22, .9);
  t.c = cos(a), t.s = sin(a);
  if (model::hasBox(m)) {
    t.k = t.W * .84 / m.length;
    t.mx = (m.low[0] + m.high[0]) / 2, t.my = (m.low[1] + m.high[1]) / 2, t.lz = m.low[2];
  }
  return t;
}
void placeOf(const Stand& t, double x, double y, double z, double out[3]) {
  const double a = (x - t.mx) * t.k, b = (y - t.my) * t.k;
  out[0] = a * t.c + b * t.s, out[1] = b * t.c - a * t.s, out[2] = t.keel + (z - t.lz) * t.k * t.flat;
}

// The brass ring under her turns with her and marks the bow.
void ring(const Stand& t, double v, bool aboard, bool holoTag) {
  const double R = t.W * .455, turn = atan2(t.s, t.c) * 180 / kPi;
  const uint32_t brass = draw::mix(kDark, kBrass, aboard ? draw::stage(v, 0, .4) : 0);
  if (v > .3 && !holoTag) draw::levelSector(0, R, 0, 360, t.z, draw::fade(0x12383F70, draw::stage(v, .3, .7)));
  draw::levelSector(R - t.W * .012, R, 0, 360, t.z, brass);
  for (int a = 0; a < 360; a += 15) {
    const double wide = a % 45 ? .5 : .9;
    draw::levelSector(R, R + t.W * (a % 45 ? .009 : .018), a + turn - wide, a + turn + wide, t.z, brass);
  }
  auto at = [&](double r, double o, double out[2]) {
    const double a = (turn + o) * kPi / 180;
    out[0] = r * sin(a), out[1] = r * cos(a);
  };
  double tip[2], left[2], right[2];
  at(R + t.W * .055, 0, tip), at(R + t.W * .004, -2.8, left), at(R + t.W * .004, 2.8, right);
  draw::levelTriangle(tip[0], tip[1], left[0], left[1], right[0], right[1], t.z, draw::mix(kDark, kLight, aboard ? draw::stage(v, 0, .4) : 0));
}

/* ---------------------------------------------------------------- What is damaged */

struct Hurt {
  uint32_t key;
  float left, at[3];
  char name[32], word[8];
  double x, y, p[3]; // in the picture's flat, and over the face
  Callout* b;
};
struct Damage {
  int placed, others;
  Hurt place[kSystems], other[kSystems]; // the places worst last, so that they lie on top; the others worst first
};

void hurtSystems(const OsmSystem* list, uint32_t n, const OsmStation* stations, uint32_t m, Damage& out) {
  out.placed = out.others = 0;
  for (uint32_t i = 0; i < n; i++) {
    const OsmSystem& s = list[i];
    if (s.left >= 1 || s.kind < 1 || s.kind > OSM_SYSTEM_VEHICLE_LANDING) continue;
    int same = 0, mine = 0;
    const char* name = damage_words::kSystems[s.kind];
    if (s.kind == OSM_SYSTEM_CONSOLE)
      for (uint32_t o = 0; o < m; o++)
        if (stations[o].part == s.part && stations[o].kind >= 1 && stations[o].kind <= OSM_STATION_TURRET) name = damage_words::kStations[stations[o].kind];
    for (uint32_t j = 0; j < n; j++)
      if (list[j].kind == s.kind) {
        same++;
        if (j <= i) mine++;
      }
    const bool placed = s.placed != 0;
    Hurt h = {};
    h.key = s.kind * 65536 + s.part;
    h.left = s.left;
    memcpy(h.at, s.at, sizeof h.at);
    if (same > 1 && s.kind != OSM_SYSTEM_CONSOLE) snprintf(h.name, sizeof h.name, "%s %d", name, mine);
    else snprintf(h.name, sizeof h.name, "%s", name);
    if (s.left > 0) draw::percentText(s.left, h.word, sizeof h.word);
    else snprintf(h.word, sizeof h.word, "%s", damage_words::kLost);
    // Put in their order as they come; those with as much left as each other stay as the list has them.
    Hurt* to = placed ? out.place : out.other;
    int& count = placed ? out.placed : out.others;
    int j = count++;
    for (; j > 0 && (placed ? to[j - 1].left < h.left : to[j - 1].left > h.left); j--) to[j] = to[j - 1];
    to[j] = h;
  }
}

uint32_t hot(float left) { return left <= .25f ? kRed : kAmber; }

// How much a place on the hull glows, 0 to 3, and in which color, from the damaged systems near it.
int heat(const Damage& d, double reach, double x, double y, double z, uint32_t& color) {
  double most = 0;
  color = kAmber;
  for (int i = 0; i < d.placed; i++) {
    const Hurt& h = d.place[i];
    const double dx = x - h.at[0], dy = y - h.at[1], dz = z - h.at[2];
    const double u = sqrt(dx * dx + dy * dy + dz * dz) / (reach * (h.left <= 0 ? 1.25 : h.left <= .5f ? 1 : .75));
    if (u < 1) {
      const double k = (1 - u) * (h.left <= .5f ? 4.6 : 3.4);
      if (k > most) most = k, color = hot(h.left);
    }
  }
  const int k = (int)floor(most + .5);
  return k > 3 ? 3 : k;
}

/* ---------------------------------------------------------------- Names */

Callout* calloutOf(Display& d, const Hurt& h) {
  Callout* spare = nullptr;
  for (Callout& c : d.book) {
    if (c.used && c.key == h.key) return &c;
    if (!c.used && !spare) spare = &c;
  }
  if (!spare) { // full: start over
    for (Callout& c : d.book) c.used = false;
    spare = d.book;
  }
  *spare = {h.key, true, false, h.x > 0 ? 1 : 0, 0, -h.y};
  return spare;
}
void change(Hurt& h, int side) { h.b->side = side, h.b->hasY = false, h.b->row = -h.y; }

// The names of the damaged systems, in two columns beside her, each with a line to its place; the ones without a known place in a list below on the left. The columns stand
// still while she turns.
void names(Display& d, const Stand& t, Damage& damage, double a) {
  const double W = t.W, size = W * .043, step = size * 1.42;
  double f[3] = {-eye[0], -eye[1], W * .28 - eye[2]};
  const double far = sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
  for (double& v : f) v /= far;
  double flat = sqrt(f[0] * f[0] + f[1] * f[1]);
  if (flat == 0) flat = 1e-6;
  const double r[3] = {f[1] / flat, -f[0] / flat, 0}, u[3] = {-f[2] * f[0] / flat, -f[2] * f[1] / flat, flat};
  auto at = [&](double x, double y, double out[3]) { out[0] = r[0] * x + u[0] * y, out[1] = r[1] * x + u[1] * y, out[2] = W * .28 + u[2] * y; };
  auto text = [&](const double p[3], double high, uint32_t align, uint32_t rgba, const char* s) { draw::text(p[0], p[1], p[2], high, align, rgba, s); };
  auto line = [&](const double p[3], const double q[3], double width, uint32_t rgba) { draw::line(p[0], p[1], p[2], q[0], q[1], q[2], width, rgba); };

  Hurt* side[2][kPlacedNamed];
  int count[2] = {0, 0};
  for (int i = damage.placed > kPlacedNamed ? damage.placed - kPlacedNamed : 0; i < damage.placed; i++) {
    Hurt& h = damage.place[i];
    placeOf(t, h.at[0], h.at[1], h.at[2], h.p);
    h.x = h.p[0] * r[0] + h.p[1] * r[1];
    h.y = h.p[0] * u[0] + h.p[1] * u[1] + (h.p[2] - W * .28) * u[2];
    h.b = calloutOf(d, h);
    if ((h.x < -W * .16 && h.b->side) || (h.x > W * .16 && !h.b->side)) change(h, 1 - h.b->side); // it changes sides only when its place clearly has
    side[h.b->side][count[h.b->side]++] = &h;
  }
  for (int s = 0; s < 2; s++)
    while (count[s] > kColumn) {
      for (int i = 1; i < count[s]; i++) // the farthest out first
        for (int j = i; j > 0 && fabs(side[s][j - 1]->x) < fabs(side[s][j]->x); j--) {
          Hurt* swap = side[s][j];
          side[s][j] = side[s][j - 1], side[s][j - 1] = swap;
        }
      Hurt* h = side[s][--count[s]];
      change(*h, 1 - s);
      side[1 - s][count[1 - s]++] = h;
    }
  for (int s = 0; s < 2; s++) {
    const double k = s ? 1 : -1;
    const int n = count[s];
    if (!n) continue;
    Hurt** l = side[s];
    for (int i = 1; i < n; i++)
      for (int j = i; j > 0 && (l[j - 1]->b->row > l[j]->b->row || (l[j - 1]->b->row == l[j]->b->row && l[j - 1]->key > l[j]->key)); j--) {
        Hurt* swap = l[j];
        l[j] = l[j - 1], l[j - 1] = swap;
      }
    double mean = 0;
    for (int i = 0; i < n; i++) mean += l[i]->y;
    mean /= n;
    const double top = fmin(W * .37, fmax(W * .37 - (kColumn - n) * step, mean + (n - 1) / 2.0 * step));
    auto up = [&](int i) { return top - i * step; };
    for (int again = 0; again < n; again++)
      for (int i = 0; i + 1 < n; i++) { // two whose lines would cross change places
        Hurt *one_ = l[i], *other = l[i + 1];
        const double X = k * W * .44, e = W * W * .0012;
        auto turn = [](double px, double py, double qx, double qy, double rx, double ry) { return (qx - px) * (ry - py) - (qy - py) * (rx - px); };
        const double one = turn(X, up(i), one_->x, one_->y, X, up(i + 1)) * turn(X, up(i), one_->x, one_->y, other->x, other->y);
        const double two = turn(X, up(i + 1), other->x, other->y, X, up(i)) * turn(X, up(i + 1), other->x, other->y, one_->x, one_->y);
        if (one < -e * e && two < -e * e) l[i] = other, l[i + 1] = one_;
      }
    for (int i = 0; i < n; i++) l[i]->b->row = i;
    for (int i = 0; i < n; i++) {
      const Hurt& h = *l[i];
      Callout& b = *h.b;
      b.y = !b.hasY ? up(i) : b.y + (up(i) - b.y) * .15;
      b.hasY = true;
      const double y = b.y;
      const uint32_t c = hot(h.left);
      double e[3], g[3], q[3], o[3];
      at(k * W * .475, y + size * .32, e), at(k * W * .44, y + size * .32, g);
      line(h.p, g, 1.5, draw::fade(c, .75 * a)), line(g, e, 1.5, draw::fade(c, .75 * a));
      at(k * W * .49, y, q);
      const double wide = draw::textWidth(h.word, size, true) + size * .45;
      at(s ? k * W * .49 + wide : k * W * .49 - wide, y, o);
      text(q, size, (s ? OSM_AT_LEFT : OSM_AT_RIGHT) + OSM_BOLD, draw::fade(c, a), h.word);
      text(o, size, s ? OSM_AT_LEFT : OSM_AT_RIGHT, draw::fade(kName, a), h.name);
    }
  }
  if (!damage.others) return;
  const double x = -W * .49, top = W * .37 - (count[0] > kColumn ? count[0] : kColumn) * step - size * .35;
  double head[3], l0[3], l1[3];
  at(x, top, head); // the list
  text(head, size * .84, OSM_AT_RIGHT, draw::fade(kLight, a), damage_words::kOtherSystems);
  at(x, top - size * .4, l0), at(x - draw::textWidth(damage_words::kOtherSystems, size * .84), top - size * .4, l1);
  line(l0, l1, 1, draw::fade(kLight, .6 * a));
  for (int i = 0; i < damage.others && i < kColumn; i++) {
    const Hurt& h = damage.other[i];
    const double y = top - size * .3 - (i + 1) * size * 1.18;
    double q[3], o[3];
    at(x, y, q), at(x - draw::textWidth(h.word, size, true) - size * .45, y, o);
    text(q, size, OSM_AT_RIGHT + OSM_BOLD, draw::fade(hot(h.left), a), h.word);
    text(o, size, OSM_AT_RIGHT, draw::fade(kName, a), h.name);
  }
}

// The places themselves: a cut stone, larger the worse it is, with a ring round what is lost.
void marks(const Stand& t, const Damage& damage, double seconds, double grow) {
  for (int n = 0; n < damage.placed; n++) {
    const Hurt& h = damage.place[n];
    double p[3];
    placeOf(t, h.at[0], h.at[1], h.at[2], p);
    const double s = t.W * (h.left <= 0 ? .021 : h.left <= .5f ? .018 : .013) * grow;
    draw::solid(gem, eye, p[0], p[1], p[2], s, s, s * 1.25, h.left <= .25f ? kGemRed : kGemAmber);
    if (h.left <= 0) {
      float q[40 * 3];
      const double e = s * (1.9 + .35 * sin(seconds * 3));
      for (int i = 0; i < 20; i++)
        for (int j = 0; j < 2; j++) {
          const double a = kPi * (i + j) / 10;
          float* to = q + 3 * (2 * i + j);
          to[0] = (float)(p[0] + e * cos(a)), to[1] = (float)(p[1] + e * sin(a)), to[2] = (float)p[2];
        }
      osm_scene_lines(q, 40, 2, kRed);
    }
  }
}

/* ---------------------------------------------------------------- The hull */

struct Seen {
  double far;
  int of;        // a face of the model, or a turret in the systems' list
  uint32_t color;
  bool gun;
};
constexpr int kSeen = 2 * (model::kWant + 1000) + kSystems;

// The farthest first; those as far as each other stay in their order. Gives the list that holds them.
const Seen* sorted(Seen* from, Seen* to, int n) {
  for (int wide = 1; wide < n; wide *= 2) {
    for (int at = 0; at < n; at += 2 * wide) {
      const int mid = at + wide < n ? at + wide : n, end = at + 2 * wide < n ? at + 2 * wide : n;
      for (int a = at, b = mid, o = at; o < end; o++) to[o] = a < mid && (b >= end || !(from[b].far > from[a].far)) ? from[a++] : from[b++];
    }
    Seen* swap = from;
    from = to, to = swap;
  }
  return from;
}

void hull(const Stand& t, const model::Model& m, const Damage& damage, const OsmSystem* systems, uint32_t n, double v, bool aboard) {
  static Seen one[kSeen], two[kSeen];
  static float q[kMostFaces * 9];
  static uint32_t w[kMostFaces * 3];
  const double reach = m.length * .085, dim = aboard ? .35 + .65 * draw::stage(v, 0, .5) : .6;
  const int faces = m.shows ? (int)(m.t.count / 3) : 0;
  int seen = 0, guns = 0;
  for (int i = 0; i < faces && seen < kSeen - kSystems; i++) { // what faces the eye
    const int* c = m.t.at + 3 * i;
    double p[3][3], middle[3] = {0, 0, 0}, at[3] = {0, 0, 0};
    for (int k = 0; k < 3; k++) {
      const double* from = m.v.at + 3 * c[k];
      placeOf(t, from[0], from[1], from[2], p[k]);
      for (int e = 0; e < 3; e++) at[e] += from[e];
    }
    for (int e = 0; e < 3; e++) middle[e] = (p[0][e] + p[1][e] + p[2][e]) / 3;
    const double* face = m.n.at + 3 * i;
    const double nx = face[0], ny = face[1], nz = face[2] / t.flat, l = sqrt(nx * nx + ny * ny + nz * nz), gx = (nx * t.c + ny * t.s) / l, gy = (ny * t.c - nx * t.s) / l, gz = nz / l;
    const double ex = eye[0] - middle[0], ey = eye[1] - middle[1], ez = eye[2] - middle[2], far = sqrt(ex * ex + ey * ey + ez * ez), to = (gx * ex + gy * ey + gz * ez) / far;
    if (!(to > 0)) continue;
    const double l2 = fmax(0.0, face[0] * .42 + face[1] * -.3 + face[2] * .86), rim = 1 - to;
    const int tone = (int)fmin(6.0, floor((.04 + .6 * l2 * l2 + .16 * l2 + .4 * rim * rim * rim) * 7));
    uint32_t color = kCalm[tone];
    if (damage.placed) {
      uint32_t hue;
      const int k = heat(damage, reach, at[0] / 3, at[1] / 3, at[2] / 3, hue);
      static const double much[4] = {0, .5, .82, 1};
      if (k) color = draw::mix(color, draw::mix(draw::mix(0x1C0B08FF, hue, .5), hue, tone / 6.0), much[k] * draw::stage(v, .8, 1));
    }
    one[seen++] = {far, i, color, false};
  }
  if (aboard || v > 0)
    for (uint32_t i = 0; i < n; i++) {
      const OsmSystem& g = systems[i];
      if (g.kind != OSM_SYSTEM_TURRET || !g.placed) continue;
      double p[3];
      placeOf(t, g.at[0], g.at[1], g.at[2], p);
      const double dx = p[0] - eye[0], dy = p[1] - eye[1], dz = p[2] - eye[2];
      one[seen++] = {sqrt(dx * dx + dy * dy + dz * dz) - m.length * t.k * .012, (int)i, 0, true};
      guns++;
    }
  const Seen* list = sorted(one, two, seen);
  // A scene has room for so many points: the farthest faces are left out where there are more.
  const int room = (kPoints - kGunPoints * guns) / 3;
  int over = seen - guns - (room > 0 ? room : 0);
  for (int i = 0; i < seen;) { // neighbors of one color go together
    if (list[i].gun) {
      const OsmSystem& g = systems[list[i++].of];
      double p[3];
      placeOf(t, g.at[0], g.at[1], g.at[2], p);
      const double s = m.length * t.k * .013;
      uint32_t dimmed[3];
      for (int k = 0; k < 3; k++) dimmed[k] = draw::mix(kShade, kGun[k], dim);
      const uint32_t* colors = aboard && g.left < 1 && v > .8 ? (g.left <= .25f ? kGemRed : kGemAmber) : dimmed;
      draw::solid(drum, eye, p[0], p[1], p[2], s, s, s * 1.1 * fmax(.05, t.flat), colors);
      continue;
    }
    if (over > 0) {
      over--, i++;
      continue;
    }
    const uint32_t color = list[i].color;
    uint32_t used = 0;
    for (; i < seen && !list[i].gun && list[i].color == color && used < kMostFaces * 3; i++)
      for (int k = 0; k < 3; k++) {
        const double* from = m.v.at + 3 * m.t.at[3 * list[i].of + k];
        double p[3];
        placeOf(t, from[0], from[1], from[2], p);
        q[3 * used] = (float)p[0], q[3 * used + 1] = (float)p[1], q[3 * used + 2] = (float)p[2];
        w[used] = used;
        used++;
      }
    osm_scene_mesh(q, used, w, used, draw::mix(kShade, color, dim));
  }
}

} // namespace

namespace disp_damage {

int start() {
  drum = draw::prism(8, .45);
  gem = draw::gem(4, 1, 1);
  return 1;
}
void stop() {
  for (Ship& s : ships) model::end(s.model), s.users = 0;
}

void open(OsmDisplay display, const OsmDisplayInfo* info) {
  if (Display* d = find(0)) {
    *d = Display();
    d->id = display;
    d->info = *info;
    rise::open(d->rise, d->info);
    d->ship = take(info->ship);
  }
}
void close(OsmDisplay display) {
  if (Display* d = find(display)) {
    give(d->ship);
    d->ship = nullptr;
    d->id = 0;
  }
}
void draw(OsmDisplay display, double seconds) {
  static OsmSystem systems[kSystems];
  static OsmStation stations[kStationList];
  static Damage damage;
  Display* d = find(display);
  if (!d || !d->ship) return;
  Ship& s = *d->ship;
  model::Model& m = s.model;
  if (!model::done(m) && seconds != workedAt) {
    if (model::work(m, s.ship)) workedAt = seconds, s.waited = 0;
    else if (s.waited < kMaking) s.waited++;
  }
  const double v = rise::step(d->rise, d->info, seconds);
  const bool aboard = osm_aboard(display) != 0;
  const Stand t = standOf(*d, m, seconds, v);
  const bool making = !model::done(m) && s.waited < kMaking;
  osm_pace(display, making || rise::moving(d->rise) ? 60 : v > 0 ? 30 : 10);
  float from[3];
  if (osm_viewer(display, from)) eye[0] = from[0], eye[1] = from[1], eye[2] = from[2];
  else eye[0] = 0, eye[1] = -60, eye[2] = 12; // not known: from aft and above

  uint32_t n = 0;
  if (aboard || v > 0) {
    n = osm_systems(d->info.ship, systems, sizeof systems[0], kSystems);
    if (n > kSystems) n = kSystems;
  }
  damage.placed = damage.others = 0;
  if (aboard && v > .6) {
    uint32_t c = osm_stations(d->info.ship, stations, sizeof stations[0], kStationList);
    if (c > kStationList) c = kStationList;
    hurtSystems(systems, n, stations, c, damage);
  }

  char option[8];
  const bool named = !osm_option("damage-names", option, sizeof option) || strcmp(option, "off") != 0;
  osm_scene_begin(display);
  ring(t, v, aboard, disp_info::hasHoloFlag(d->info));
  if (model::hasBox(m)) {
    hull(t, m, damage, systems, n, v, aboard);
    if (v > .8) {
      marks(t, damage, seconds, draw::stage(v, .8, 1));
      if (named) names(*d, t, damage, draw::stage(v, .88, 1));
    }
  }
  osm_scene_end();
}

} // namespace disp_damage

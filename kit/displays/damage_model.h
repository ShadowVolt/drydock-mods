// SPDX-License-Identifier: MIT
// A small model of any ship, out of the triangles of her hull (osm_ship_triangles).
//
// work() is called at a draw until the model is done, and does a little each time, so that the game never waits for it. It asks for the triangles in runs, and never holds
// more than one.
//
//   size     the box round the ship; from it the two cell sizes
//   walls    every small cell that a triangle goes through is wall
//   outside  from the box's rim, all that can be reached without squeezing through a gap of a few cells, such as a window or a door; what isn't next to it is an inner
//            wall and is left out
//   corners  in each large cell the one corner is chosen that lies best on all the faces there (least squares), so edges stay sharp
//   faces    each triangle goes to the chosen corners; one that falls together is dropped
//   split    long faces are split, so that they can be drawn from far to near; too many: again with larger cells
#pragma once

#include "osm.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

namespace model {

constexpr uint32_t kRun = 4096;    // triangles asked for at once
constexpr int kWant = 11000;       // faces of the model, at the most
constexpr int kTries = 8;
constexpr double kPiece = 1500000; // of work in one draw, in units of about a nanosecond of a normal PC

// A list that grows. `failed` is set when there is no room.
template <class T> struct List {
  T* at;
  size_t count, room;
  bool push(const T& v, bool& failed) {
    if (count == room) {
      const size_t more = room ? room * 2 : 1024;
      T* to = (T*)realloc(at, more * sizeof(T));
      if (!to) {
        failed = true;
        return false;
      }
      at = to, room = more;
    }
    at[count++] = v;
    return true;
  }
  T& operator[](size_t i) { return at[i]; }
  const T& operator[](size_t i) const { return at[i]; }
  void drop() {
    free(at);
    at = nullptr;
    count = room = 0;
  }
};

// From a key to a number, both given once.
struct Table {
  struct Slot {
    uint64_t key; // the key and 1; 0: free
    int value;
  };
  Slot* slots;
  size_t count, room;
  static size_t spread(uint64_t k) { return (size_t)((k * 0x9E3779B97F4A7C15ull) >> 29); }
  // The place of `key`'s number; a new one holds -1. Null when there is no room.
  int* place(uint64_t key, bool& failed) {
    if (2 * (count + 1) > room) {
      const size_t more = room ? room * 2 : 4096;
      Slot* to = (Slot*)calloc(more, sizeof(Slot));
      if (!to) {
        failed = true;
        return nullptr;
      }
      for (size_t i = 0; i < room; i++) {
        if (!slots[i].key) continue;
        size_t j = spread(slots[i].key - 1) & (more - 1);
        while (to[j].key) j = (j + 1) & (more - 1);
        to[j] = slots[i];
      }
      free(slots);
      slots = to, room = more;
    }
    size_t j = spread(key) & (room - 1);
    for (; slots[j].key; j = (j + 1) & (room - 1))
      if (slots[j].key == key + 1) return &slots[j].value;
    slots[j] = {key + 1, -1};
    count++;
    return &slots[j].value;
  }
  void drop() {
    free(slots);
    slots = nullptr;
    count = room = 0;
  }
};

struct Corner {
  double q[10], sum[3], w, best, at[3];
  int id; // of its point in `v`, -1 before it has one
};

enum Step { kSize, kWalls, kNarrow, kFlood, kBack, kPlanes, kChoose, kFaces, kSplit, kDone };

// All 0 until start().
struct Model {
  Step step;
  bool failed; // no room: it stays as far as it got
  bool shows;  // there are faces to draw
  uint32_t first, have, pos;
  float* run;
  double low[3], high[3], length, cell, big, coarse;
  int dim[3], tries;
  uint8_t *grid, *near, *was;
  size_t cells, cursor;
  int pass;
  bool copying;
  List<int> open;
  List<Corner> corners;
  Table of, seen, halves;
  // The model: points, three corners a face, and which way each faces.
  List<double> v, n, splitN;
  List<int> t, splitT, todo;
};

inline void drop(Model& m) {
  free(m.run), free(m.grid), free(m.near), free(m.was);
  m.run = nullptr, m.grid = m.near = m.was = nullptr;
  m.open.drop(), m.corners.drop(), m.of.drop(), m.seen.drop(), m.halves.drop(), m.splitN.drop(), m.splitT.drop(), m.todo.drop();
}
inline void end(Model& m) {
  drop(m);
  m.v.drop(), m.n.drop(), m.t.drop();
  m = {};
}
inline void start(Model& m) {
  end(m);
  m.coarse = 84;
  for (int k = 0; k < 3; k++) m.low[k] = 1e30, m.high[k] = -1e30;
  m.run = (float*)malloc(kRun * 9 * sizeof(float));
  if (!m.run) m.failed = true;
}
inline bool done(const Model& m) { return m.step == kDone || m.failed; }
inline bool hasBox(const Model& m) { return m.step > kSize; }

// 1: triangles are there to be gone through. 0: the pass is over. -1: they aren't ready.
inline int fill(Model& m, OsmShip ship) {
  if (m.pos < m.have) return 1;
  const uint32_t all = osm_ship_triangles(ship, m.first, m.run, kRun);
  if (!all) return -1;
  uint32_t n = all > m.first ? all - m.first : 0;
  if (n > kRun) n = kRun;
  m.first += n;
  m.have = n, m.pos = 0;
  return n ? 1 : 0;
}
inline void again(Model& m) { m.first = m.have = m.pos = 0; }

inline int cellOf(const Model& m, double x, int k) {
  const int c = (int)floor((x - m.low[k]) / m.cell) + 2;
  return c < 0 ? 0 : c > m.dim[k] - 1 ? m.dim[k] - 1 : c;
}
inline size_t indexOf(const Model& m, int i, int j, int k) { return i + (size_t)m.dim[0] * (j + (size_t)m.dim[1] * k); }

// Outward, and as long as twice the face's area.
inline void normalOf(const float* r, double q[3]) {
  const double a = (double)r[3] - r[0], b = (double)r[4] - r[1], c = (double)r[5] - r[2], d = (double)r[6] - r[0], e = (double)r[7] - r[1], f = (double)r[8] - r[2];
  q[0] = b * f - c * e, q[1] = c * d - a * f, q[2] = a * e - b * d;
}
// Is there open space in front of the face: at its middle or near one of its corners.
inline bool outer(const Model& m, const float* r, const double q[3], double l) {
  const double s = m.cell * 1.8 / l, u[3] = {(double)r[0] + r[3] + r[6], (double)r[1] + r[4] + r[7], (double)r[2] + r[5] + r[8]};
  for (int k = 0; k < 4; k++) {
    const double w = k ? .75 : 0;
    double p[3];
    for (int c = 0; c < 3; c++) p[c] = (k ? (double)r[3 * (k - 1) + c] : 0) * w + u[c] / 3 * (1 - w) + q[c] * s;
    if (m.grid[indexOf(m, cellOf(m, p[0], 0), cellOf(m, p[1], 1), cellOf(m, p[2], 2))] == 2) return true;
  }
  return false;
}
inline uint64_t largeOf(const Model& m, const float* r) {
  uint64_t q[3];
  for (int k = 0; k < 3; k++) q[k] = (uint64_t)floor(((double)r[k] - m.low[k]) / m.big);
  return q[0] + 2048 * (q[1] + 2048 * q[2]);
}
inline double lengthOf(double x, double y, double z) { return sqrt(x * x + y * y + z * z); }

// One pass, a piece at a time, that gives `value` to every empty cell of `grid` with a neighbor along `d` that `from` takes. True when the pass is over.
template <class From> inline bool spread(Model& m, uint8_t* grid, size_t d, uint8_t value, From from, double& spent) {
  if (m.copying) {
    size_t n = m.cells - m.cursor;
    if (n > 2000000) n = 2000000;
    memcpy(m.was + m.cursor, grid + m.cursor, n);
    m.cursor += n;
    spent += n / 8.0;
    if (m.cursor == m.cells) m.copying = false, m.cursor = d;
    return false;
  }
  const size_t last = m.cells > d ? m.cells - d : 0;
  size_t to = m.cursor + 250000;
  if (to > last) to = last;
  spent += (double)(to > m.cursor ? to - m.cursor : 0) * 2;
  for (size_t c = m.cursor; c < to; c++)
    if (!m.was[c] && (from(m.was[c - d]) || from(m.was[c + d]))) grid[c] = value;
  m.cursor = to;
  if (to < last) return false;
  m.copying = true, m.cursor = 0;
  return true;
}

inline void sizeFound(Model& m) {
  m.length = fmax(fmax(m.high[0] - m.low[0], m.high[1] - m.low[1]), m.high[2] - m.low[2]);
  if (!(m.length > 0)) {
    m.length = 1;
    m.step = kDone;
    drop(m);
    return;
  }
  m.cell = m.length / 200;
  m.big = m.length / m.coarse;
  for (int k = 0; k < 3; k++) m.dim[k] = (int)ceil((m.high[k] - m.low[k]) / m.cell) + 5;
  m.cells = (size_t)m.dim[0] * m.dim[1] * m.dim[2];
  m.grid = (uint8_t*)calloc(m.cells, 1);
  m.near = (uint8_t*)malloc(m.cells);
  m.was = (uint8_t*)malloc(m.cells);
  if (!m.grid || !m.near || !m.was) m.failed = true;
  again(m);
  m.step = kWalls;
}

inline void wall(Model& m, const float* r, double& spent) {
  const double one = lengthOf((double)r[3] - r[0], (double)r[4] - r[1], (double)r[5] - r[2]), other = lengthOf((double)r[6] - r[0], (double)r[7] - r[1], (double)r[8] - r[2]);
  int k = (int)ceil(fmax(one, other) / m.cell * 1.7);
  if (k < 1) k = 1;
  for (int a = 0; a <= k; a++)
    for (int b = 0; a + b <= k; b++) {
      const double u = (double)a / k, v = (double)b / k, w = 1 - u - v;
      m.grid[indexOf(m, cellOf(m, r[0] * w + r[3] * u + r[6] * v, 0), cellOf(m, r[1] * w + r[4] * u + r[7] * v, 1), cellOf(m, r[2] * w + r[5] * u + r[8] * v, 2))] = 1;
    }
  spent += 60 + 6.0 * (k + 1) * (k + 2);
}

inline void flood(Model& m, double& spent) {
  const int X = m.dim[0], Y = m.dim[1], Z = m.dim[2];
  for (int done_ = 0; m.open.count && done_ < 20000; done_++) {
    const int c = m.open[--m.open.count], x = c % X, y = c / X % Y, z = c / X / Y;
    auto go = [&](bool ok, int d) {
      if (ok && !m.near[c + d]) m.near[c + d] = 2, m.open.push(c + d, m.failed);
    };
    go(x > 0, -1), go(x < X - 1, 1), go(y > 0, -X), go(y < Y - 1, X), go(z > 0, -X * Y), go(z < Z - 1, X * Y);
    spent += 20;
  }
}

// One of the two passes over the triangles that choose the corners: first the sum of all planes in a cell, then the corner with the least error against it.
inline void corner(Model& m, const float* r) {
  double q[3];
  normalOf(r, q);
  const double l = lengthOf(q[0], q[1], q[2]);
  if (l < 1e-6 || !outer(m, r, q, l)) return;
  const double a = q[0] / l, b = q[1] / l, c = q[2] / l, d = -(a * r[0] + b * r[1] + c * r[2]);
  for (int k = 0; k < 9; k += 3) {
    int* id = m.of.place(largeOf(m, r + k), m.failed);
    if (!id) return;
    if (m.step == kPlanes) {
      if (*id < 0) {
        Corner fresh = {};
        fresh.best = 1e300, fresh.id = -1;
        if (!m.corners.push(fresh, m.failed)) return;
        *id = (int)m.corners.count - 1;
      }
      Corner& s = m.corners[*id];
      const double w = l, g[4] = {a, b, c, d};
      int z = 0;
      for (int e = 0; e < 4; e++)
        for (int f = e; f < 4; f++) s.q[z++] += w * g[e] * g[f];
      for (int e = 0; e < 3; e++) s.sum[e] += r[k + e] * w;
      s.w += w;
    } else {
      if (*id < 0) continue;
      Corner& s = m.corners[*id];
      const double x = r[k], y = r[k + 1], z = r[k + 2], *Q = s.q;
      double err = Q[0] * x * x + 2 * Q[1] * x * y + 2 * Q[2] * x * z + 2 * Q[3] * x + Q[4] * y * y + 2 * Q[5] * y * z + 2 * Q[6] * y + Q[7] * z * z + 2 * Q[8] * z + Q[9];
      const double dx = x - s.sum[0] / s.w, dy = y - s.sum[1] / s.w, dz = z - s.sum[2] / s.w;
      err = err / s.w + .02 * (dx * dx + dy * dy + dz * dz);
      if (err < s.best) s.best = err, s.at[0] = x, s.at[1] = y, s.at[2] = z;
    }
  }
}

inline void face(Model& m, const float* r) {
  double q[3];
  normalOf(r, q);
  const double l = lengthOf(q[0], q[1], q[2]);
  if (l < 1e-6 || !outer(m, r, q, l)) return;
  int s[3];
  for (int i = 0; i < 3; i++) {
    int* id = m.of.place(largeOf(m, r + 3 * i), m.failed);
    if (!id || *id < 0) return;
    s[i] = *id;
  }
  if (s[0] == s[1] || s[1] == s[2] || s[2] == s[0]) return;
  int id[3];
  for (int i = 0; i < 3; i++) {
    Corner& c = m.corners[s[i]];
    if (c.id < 0) {
      c.id = (int)(m.v.count / 3);
      for (int k = 0; k < 3; k++) m.v.push(c.at[k], m.failed);
    }
    id[i] = c.id;
  }
  if (m.failed) return;
  int sorted[3] = {id[0], id[1], id[2]};
  for (int i = 0; i < 2; i++)
    for (int j = 0; j < 2 - i; j++)
      if (sorted[j] > sorted[j + 1]) {
        const int swap = sorted[j];
        sorted[j] = sorted[j + 1], sorted[j + 1] = swap;
      }
  int* seen = m.seen.place((uint64_t)sorted[0] | (uint64_t)sorted[1] << 21 | (uint64_t)sorted[2] << 42, m.failed);
  if (!seen || *seen >= 0) return;
  const double *a = m.corners[s[0]].at, *b = m.corners[s[1]].at, *c = m.corners[s[2]].at;
  const double u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, w[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
  const double g[3] = {u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0]}, h = lengthOf(g[0], g[1], g[2]);
  const double longest = fmax(fmax(lengthOf(u[0], u[1], u[2]), lengthOf(w[0], w[1], w[2])), lengthOf(u[0] - w[0], u[1] - w[1], u[2] - w[2]));
  if (!(h > 0) || h < longest * m.big * .03 || (g[0] * q[0] + g[1] * q[1] + g[2] * q[2]) / h / l < .3) return; // a sliver, or turned over
  *seen = 1;
  for (int i = 0; i < 3; i++) m.t.push(id[i], m.failed);
  for (int i = 0; i < 3; i++) m.n.push(g[i] / h, m.failed);
}

// The point halfway between two, made once.
inline int middle(Model& m, int a, int b) {
  int* id = m.halves.place((uint64_t)(a < b ? a : b) << 32 | (uint32_t)(a < b ? b : a), m.failed);
  if (!id) return 0;
  if (*id < 0) {
    *id = (int)(m.v.count / 3);
    for (int k = 0; k < 3; k++) {
      const double v = (m.v[3 * a + k] + m.v[3 * b + k]) / 2;
      m.v.push(v, m.failed);
    }
  }
  return *id;
}
inline double between(const Model& m, int a, int b) { return lengthOf(m.v[3 * a] - m.v[3 * b], m.v[3 * a + 1] - m.v[3 * b + 1], m.v[3 * a + 2] - m.v[3 * b + 2]); }

inline void split(Model& m, size_t i, double& spent) {
  const double most = m.big * 3.2, n[3] = {m.n[3 * i], m.n[3 * i + 1], m.n[3 * i + 2]};
  m.todo.count = 0;
  for (int k = 0; k < 3; k++) m.todo.push(m.t[3 * i + k], m.failed);
  while (m.todo.count && !m.failed) {
    m.todo.count -= 3;
    const int a = m.todo[m.todo.count], b = m.todo[m.todo.count + 1], c = m.todo[m.todo.count + 2];
    const double l[3] = {between(m, a, b), between(m, b, c), between(m, c, a)};
    const int k = l[0] >= l[1] && l[0] >= l[2] ? 0 : l[1] >= l[2] ? 1 : 2;
    spent += 200;
    if (l[k] <= most) {
      m.splitT.push(a, m.failed), m.splitT.push(b, m.failed), m.splitT.push(c, m.failed);
      for (int e = 0; e < 3; e++) m.splitN.push(n[e], m.failed);
      continue;
    }
    const int h = k == 0 ? middle(m, a, b) : k == 1 ? middle(m, b, c) : middle(m, c, a);
    const int two[3][6] = {{a, h, c, h, b, c}, {a, b, h, a, h, c}, {a, b, h, h, b, c}};
    for (int e = 0; e < 6; e++) m.todo.push(two[k][e], m.failed);
  }
}

// One piece more. False when the triangles aren't ready.
inline bool work(Model& m, OsmShip ship) {
  double spent = 0;
  while (spent < kPiece && !done(m)) {
    switch (m.step) {
      case kSize: {
        const int f = fill(m, ship);
        if (f < 0) return false;
        if (!f) {
          sizeFound(m);
          break;
        }
        for (uint32_t i = 0; i < m.have * 9; i++) {
          const int k = i % 3;
          if (m.run[i] < m.low[k]) m.low[k] = m.run[i];
          if (m.run[i] > m.high[k]) m.high[k] = m.run[i];
        }
        spent += m.have * 60.0;
        m.pos = m.have;
        break;
      }
      case kWalls:
      case kPlanes:
      case kChoose:
      case kFaces: {
        const int f = fill(m, ship);
        if (f < 0) return false;
        if (f) {
          for (; m.pos < m.have && spent < kPiece && !m.failed; m.pos++) {
            const float* r = m.run + 9 * (size_t)m.pos;
            if (m.step == kWalls) wall(m, r, spent);
            else if (m.step == kFaces) face(m, r), spent += 300;
            else corner(m, r), spent += 250;
          }
          break;
        }
        again(m);
        if (m.step == kWalls) { // cells within two of a wall are too narrow to pass: 3
          memcpy(m.near, m.grid, m.cells);
          spent += m.cells / 8.0;
          m.pass = 0, m.copying = true, m.cursor = 0;
          m.step = kNarrow;
        } else if (m.step == kPlanes) m.step = kChoose;
        else if (m.step == kChoose) {
          m.v.count = m.t.count = m.n.count = 0;
          m.seen.drop();
          m.shows = true;
          m.step = kFaces;
        } else {
          m.splitT.count = m.splitN.count = 0;
          m.halves.drop();
          m.cursor = 0;
          m.step = kSplit;
        }
        break;
      }
      case kNarrow: {
        const size_t along[3] = {1, (size_t)m.dim[0], (size_t)m.dim[0] * m.dim[1]};
        if (!spread(m, m.near, along[m.pass % 3], 3, [](uint8_t c) { return c != 0; }, spent)) break;
        if (++m.pass < 6) break;
        m.near[0] = 2;
        m.open.count = 0;
        m.open.push(0, m.failed);
        m.step = kFlood;
        break;
      }
      case kFlood: {
        flood(m, spent);
        if (m.open.count) break;
        // And back again up to the walls.
        for (size_t c = 0; c < m.cells; c++)
          if (m.near[c] == 2) m.grid[c] = 2;
        spent += (double)m.cells / 2;
        m.pass = 0, m.copying = true, m.cursor = 0;
        m.step = kBack;
        break;
      }
      case kBack: {
        const size_t along[3] = {1, (size_t)m.dim[0], (size_t)m.dim[0] * m.dim[1]};
        if (!spread(m, m.grid, along[m.pass % 3], 2, [](uint8_t c) { return c == 2; }, spent)) break;
        if (++m.pass < 12) break;
        free(m.near), free(m.was);
        m.near = m.was = nullptr;
        m.open.drop();
        again(m);
        m.step = kPlanes;
        break;
      }
      case kSplit: {
        const size_t faces = m.t.count / 3;
        for (; m.cursor < faces && spent < kPiece && !m.failed; m.cursor++) split(m, m.cursor, spent);
        if (m.cursor < faces || m.failed) break;
        if (m.splitT.count / 3 > (size_t)kWant && m.tries++ < kTries) {
          m.coarse *= .88;
          m.big = m.length / m.coarse;
          m.of.drop(), m.corners.drop();
          again(m);
          m.step = kPlanes;
          break;
        }
        const List<int> t = m.t;
        m.t = m.splitT, m.splitT = t;
        const List<double> n = m.n;
        m.n = m.splitN, m.splitN = n;
        m.step = kDone;
        drop(m);
        break;
      }
      case kDone: break;
    }
  }
  if (m.failed) {
    m.shows = false;
    drop(m);
  }
  return true;
}

} // namespace model

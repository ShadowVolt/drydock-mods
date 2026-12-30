// SPDX-License-Identifier: MIT
// What the displays of the kit share: the width of a line of text, percentages, colors, and the pieces of a hologram (rings, shapes, closed bodies).
#pragma once

#include "osm.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace draw {

constexpr double kPi = 3.14159265358979323846;

// Arial's letter widths, in thousandths of the size, from space to tilde.
constexpr uint16_t kWide[95] = {
    278, 278, 355, 556, 556, 889, 667, 191, 333, 333, 389, 584, 278, 333, 278, 278, 556, 556, 556, 556, 556, 556, 556, 556, 556, 556, 278, 278, 584, 584, 584, 556,
    1015, 667, 667, 722, 722, 667, 611, 778, 722, 278, 500, 667, 556, 833, 722, 778, 667, 778, 722, 667, 611, 722, 667, 944, 667, 667, 611, 278, 278, 278, 469, 556,
    333, 556, 556, 500, 556, 556, 278, 556, 556, 222, 222, 500, 222, 833, 556, 556, 556, 556, 333, 500, 278, 556, 500, 722, 500, 500, 500, 334, 260, 334, 584};
constexpr uint16_t kWideBold[95] = {
    278, 333, 474, 556, 556, 889, 722, 238, 333, 333, 389, 584, 278, 333, 278, 278, 556, 556, 556, 556, 556, 556, 556, 556, 556, 556, 333, 333, 584, 584, 584, 611,
    975, 722, 722, 722, 722, 667, 611, 778, 722, 278, 556, 722, 611, 833, 722, 778, 667, 778, 722, 667, 611, 722, 667, 944, 667, 667, 611, 333, 278, 333, 584, 556,
    333, 556, 611, 556, 611, 556, 333, 611, 611, 278, 278, 556, 278, 889, 611, 611, 611, 611, 389, 556, 333, 611, 556, 778, 556, 556, 500, 389, 280, 389, 584};

// A letter outside the table counts as a whole size, once for all its bytes.
inline double textWidth(const char* s, double size, bool bold = false) {
  double w = 0;
  for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
    if ((*p & 0xC0) == 0x80) continue;
    w += *p >= 32 && *p < 127 ? (bold ? kWideBold : kWide)[*p - 32] : 1000;
  }
  return w * size / 1000;
}
// The size at which the text is `most` wide at the most.
inline double fitSize(const char* s, double size, double most, bool bold = false) {
  const double w = textWidth(s, size, bold);
  return w > most ? size * most / w : size;
}

// 100 only when nothing is missing, 0 only when nothing is left.
inline int percent(double v) {
  const int p = (int)floor(v * 100 + 0.5);
  return v <= 0 ? 0 : v >= 1 ? 100 : p < 1 ? 1 : p > 99 ? 99 : p;
}
inline void percentText(double v, char* out, size_t room) { snprintf(out, room, "%d%%", percent(v)); }
inline double hundredths(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

// The color with `a` times its alpha.
inline uint32_t fade(uint32_t rgba, double a) { return (rgba & 0xFFFFFF00u) | (uint32_t)floor((rgba & 255) * a + 0.5); }
// Between two colors.
inline uint32_t mix(uint32_t a, uint32_t b, double u) {
  uint32_t out = 0;
  for (int s = 0; s < 32; s += 8) {
    const int from = (int)(a >> s & 255), to = (int)(b >> s & 255);
    out |= (uint32_t)floor(from + (to - from) * u + 0.5) << s;
  }
  return out;
}
// The share of a movement that lies between two moments, gently begun and ended.
inline double stage(double v, double from, double to) {
  const double u = v <= from ? 0 : v >= to ? 1 : (v - from) / (to - from);
  return u * u * (3 - 2 * u);
}

/* ---------------------------------------------------------------- Closed bodies */

constexpr int kCorners = 80;     // of a body, at the most
constexpr int kTriangles = 150;

// Its corners, and for each triangle its corners, which way it faces and its shade: 0 light, 1 middle, 2 dark.
struct Body {
  int corners, triangles;
  double v[kCorners * 3];
  uint32_t t[kTriangles * 3];
  double n[kTriangles * 3];
  int shade[kTriangles];
};

inline void corner(Body& b, double x, double y, double z) {
  double* p = b.v + 3 * b.corners++;
  p[0] = x, p[1] = y, p[2] = z;
}
inline void triangle(Body& b, int i, int j, int k) {
  uint32_t* p = b.t + 3 * b.triangles++;
  p[0] = (uint32_t)i, p[1] = (uint32_t)j, p[2] = (uint32_t)k;
}
// Which way each triangle faces, outward from the body's middle, and by that its shade.
inline void finish(Body& b) {
  for (int i = 0; i < b.triangles; i++) {
    const double *a = b.v + 3 * b.t[3 * i], *p = b.v + 3 * b.t[3 * i + 1], *q = b.v + 3 * b.t[3 * i + 2];
    const double u[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]}, w[3] = {q[0] - a[0], q[1] - a[1], q[2] - a[2]};
    double m[3] = {u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0]};
    double l = sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
    if (m[0] * (a[0] + p[0] + q[0]) + m[1] * (a[1] + p[1] + q[1]) + m[2] * (a[2] + p[2] + q[2]) < 0) l = -l;
    for (int k = 0; k < 3; k++) b.n[3 * i + k] = m[k] /= l;
    const double s = m[0] * .45 + m[1] * -.2 + m[2] * .87;
    b.shade[i] = s > .45 ? 0 : s > -.2 ? 1 : 2;
  }
}

// `n` corners around a middle, pointed above and below.
inline Body gem(int n, double up, double down) {
  Body b = {};
  corner(b, 0, 0, up);
  corner(b, 0, 0, -down);
  for (int i = 0; i < n; i++) corner(b, sin(2 * kPi * i / n), cos(2 * kPi * i / n), 0);
  for (int i = 0; i < n; i++) {
    triangle(b, 0, 2 + i, 2 + (i + 1) % n);
    triangle(b, 1, 2 + i, 2 + (i + 1) % n);
  }
  finish(b);
  return b;
}
inline Body prism(int n, double h) {
  Body b = {};
  corner(b, 0, 0, h);
  corner(b, 0, 0, -h);
  for (int i = 0; i < n; i++) {
    const double a = 2 * kPi * (i + .5) / n;
    corner(b, sin(a), cos(a), h);
    corner(b, sin(a), cos(a), -h);
  }
  for (int i = 0; i < n; i++) {
    const int a = 2 + 2 * i, c = 2 + 2 * ((i + 1) % n);
    triangle(b, 0, a, c);
    triangle(b, 1, a + 1, c + 1);
    triangle(b, a, c, c + 1);
    triangle(b, a, c + 1, a + 1);
  }
  finish(b);
  return b;
}
inline Body ball(int n, int m) {
  Body b = {};
  corner(b, 0, 0, 1);
  corner(b, 0, 0, -1);
  for (int j = 1; j < m; j++)
    for (int i = 0; i < n; i++) {
      const double a = kPi * j / m, c = 2 * kPi * i / n;
      corner(b, sin(a) * sin(c), sin(a) * cos(c), cos(a));
    }
  for (int i = 0; i < n; i++) {
    const int k = (i + 1) % n;
    triangle(b, 0, 2 + i, 2 + k);
    triangle(b, 1, 2 + (m - 2) * n + i, 2 + (m - 2) * n + k);
    for (int j = 0; j < m - 2; j++) {
      const int a = 2 + j * n;
      triangle(b, a + i, a + k, a + n + k);
      triangle(b, a + i, a + n + k, a + n + i);
    }
  }
  finish(b);
  return b;
}

// Colors light, middle, dark. Only the sides that face `eye` are drawn.
inline void solid(const Body& b, const double eye[3], double x, double y, double z, double sx, double sy, double sz, const uint32_t colors[3]) {
  double p[kCorners * 3];
  for (int i = 0; i < b.corners; i++) {
    p[3 * i] = x + b.v[3 * i] * sx;
    p[3 * i + 1] = y + b.v[3 * i + 1] * sy;
    p[3 * i + 2] = z + b.v[3 * i + 2] * sz;
  }
  bool faces[kTriangles];
  for (int i = 0; i < b.triangles; i++) {
    const double* a = p + 3 * b.t[3 * i];
    faces[i] = (eye[0] - a[0]) * b.n[3 * i] / sx + (eye[1] - a[1]) * b.n[3 * i + 1] / sy + (eye[2] - a[2]) * b.n[3 * i + 2] / sz > 0;
  }
  for (int shade = 0; shade < 3; shade++) {
    // Each mesh takes the corners it uses alone: a scene has room for 20,000 points.
    float xyz[kCorners * 3];
    uint32_t index[kTriangles * 3], count = 0, used = 0;
    int as[kCorners];
    for (int i = 0; i < b.corners; i++) as[i] = -1;
    for (int i = 0; i < b.triangles; i++) {
      if (!faces[i] || b.shade[i] != shade) continue;
      for (int k = 0; k < 3; k++) {
        const uint32_t c = b.t[3 * i + k];
        if (as[c] < 0) {
          for (int j = 0; j < 3; j++) xyz[3 * used + j] = (float)p[3 * c + j];
          as[c] = (int)used++;
        }
        index[count++] = (uint32_t)as[c];
      }
    }
    if (count) osm_scene_mesh(xyz, used, index, count, colors[shade]);
  }
}

/* ---------------------------------------------------------------- Level pieces of a hologram */

// A piece of a ring; degrees, 0 is the bow, 90 starboard.
inline void levelSector(double r0, double r1, double a0, double a1, double z, uint32_t rgba) {
  int n = (int)ceil(fabs(a1 - a0) / 5);
  n = n < 1 ? 1 : n > 72 ? 72 : n;
  float p[73 * 6];
  uint32_t t[72 * 6];
  for (int i = 0; i <= n; i++) {
    const double a = (a0 + (a1 - a0) * i / n) * kPi / 180, x = sin(a), y = cos(a);
    float* q = p + 6 * i;
    q[0] = (float)(r0 * x), q[1] = (float)(r0 * y), q[2] = (float)z;
    q[3] = (float)(r1 * x), q[4] = (float)(r1 * y), q[5] = (float)z;
  }
  for (int i = 0; i < n; i++) {
    const uint32_t a = 2 * (uint32_t)i, six[6] = {a, a + 1, a + 3, a, a + 3, a + 2};
    memcpy(t + 6 * i, six, sizeof six);
  }
  osm_scene_mesh(p, 2 * (uint32_t)(n + 1), t, 6 * (uint32_t)n, rgba);
}
inline void levelTriangle(double x0, double y0, double x1, double y1, double x2, double y2, double z, uint32_t rgba) {
  const float p[9] = {(float)x0, (float)y0, (float)z, (float)x1, (float)y1, (float)z, (float)x2, (float)y2, (float)z};
  const uint32_t t[3] = {0, 1, 2};
  osm_scene_mesh(p, 3, t, 3, rgba);
}
// A small level plate of eight corners, where a stem meets a plane.
inline void foot(double x, double y, double z, double r, uint32_t rgba) {
  float p[8 * 3];
  uint32_t t[6 * 3];
  for (int i = 0; i < 8; i++) {
    p[3 * i] = (float)(x + r * sin(i * kPi / 4));
    p[3 * i + 1] = (float)(y + r * cos(i * kPi / 4));
    p[3 * i + 2] = (float)z;
  }
  for (uint32_t i = 1; i < 7; i++) t[3 * i - 3] = 0, t[3 * i - 2] = i, t[3 * i - 1] = i + 1;
  osm_scene_mesh(p, 8, t, 18, rgba);
}
inline void line(double x1, double y1, double z1, double x2, double y2, double z2, double width, uint32_t rgba) {
  const float p[6] = {(float)x1, (float)y1, (float)z1, (float)x2, (float)y2, (float)z2};
  osm_scene_lines(p, 2, (float)width, rgba);
}
inline void text(double x, double y, double z, double size, uint32_t align, uint32_t rgba, const char* s) {
  osm_scene_text((float)x, (float)y, (float)z, (float)size, align, rgba, s);
}

} // namespace draw

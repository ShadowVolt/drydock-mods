// SPDX-License-Identifier: MIT
// The status display, "Jewels": a panel with the ship's name, alert, structure, worst system, the six shield sides as arcs round the ship, fuel, capacitor, and a window for
// each kind of system, a cut stone set in brass that lights when something is wrong. What the ship hasn't got says so in a word. From outside: a dark panel with the ship's
// name. With "up" the panel rests in its plate, and is lifted and tilted up on two brass arms.
#include "osm.h"
#include "displays.h"

#include "../shared/draw.h"
#include "../shared/rise.h"
#include "status_reading.h"
#include "status_words.h"

#include <math.h>

namespace {

using draw::kPi;

constexpr int kDisplays = 64; // the host opens at most 32 a ship

constexpr uint32_t kGround = 0x1D2C38FF, kGlass = 0x111B24FF, kEdge = 0x3B5163FF, kDim = 0x93A8B7FF, kDead = 0x4B5F6FFF, kLit = 0xF1EEDFFF, kInk = 0x0D151CFF, kAmber = 0xFFB224FF, kRed = 0xFF5143FF,
                   kGreen = 0x4FD694FF, kFlash = 0xFFFFFFFF, kBrass = 0xCFA44CFF, kBrassDark = 0x7A5C28FF;
// A cut stone in five tones: its table, then the slopes above, left, right and below.
constexpr uint32_t kStoneDark[5] = {0x14212BFF, 0x2B4050FF, 0x1E2F3CFF, 0x182631FF, 0x0C141BFF}, kStonePale[5] = {0xE9EDE6FF, 0xFFFFFFFF, 0xD3DCDBFF, 0xB9C6C8FF, 0x93A4A9FF},
                   kStoneAmber[5] = {0xFFB224FF, 0xFFDB8CFF, 0xFFC55AFF, 0xE39A18FF, 0xB37209FF}, kStoneRed[5] = {0xFF5143FF, 0xFFA399FF, 0xFF7568FF, 0xDB382BFF, 0xA0211AFF},
                   kStoneGreen[5] = {0x4FD694FF, 0xA9F2CBFF, 0x79E4ADFF, 0x2FB175FF, 0x1C7D51FF};
// The brass of the standing screen.
constexpr uint32_t kArmLight = 0xF0CF82FF, kArmBrass = 0xCFA44CFF, kArmDark = 0x8A672AFF, kPlate = 0x0B1015FF;

// The outline of a ship, right half from the bow back: from above, and from the bow.
constexpr double kAbove[] = {0, -1, .08, -.93, .14, -.74, .16, -.40, .24, -.28, .24, 0, .44, .24, .5, .38, .5, .66, .4, .72, .27, .62, .26, .84, .19, .9, .19, 1, .07, 1, .07, .92, 0, .92};
constexpr double kAhead[] = {0, -.62, .16, -.62, .22, -.34, .42, -.2, 1, -.04, 1, .1, .44, .24, .24, .46, 0, .5};

// Where each system's window is: column, row, how many wide.
constexpr int kWindowAt[17][3] = {{0, 0, 2}, {2, 1, 1}, {0, 2, 1}, {2, 5, 1}, {1, 5, 1}, {1, 4, 1}, {2, 0, 1}, {0, 1, 1}, {2, 2, 1}, {0, 3, 1}, {0, 5, 1}, {0, 4, 1}, {2, 3, 1}, {1, 3, 1}, {1, 2, 1}, {1, 1, 1},
    {2, 4, 1}};

struct Display {
  OsmDisplay id = 0; // 0: free
  OsmDisplayInfo info;
  rise::Rise rise = {};
  reading::Flashes flashes = {};
};
Display displays[kDisplays];

Display* find(OsmDisplay id) {
  for (Display& d : displays)
    if (d.id == id) return &d;
  return nullptr;
}

/* ---------------------------------------------------------------- Pieces of the panel */

void rect(double x, double y, double w, double h, double radius, uint32_t rgba) { osm_panel_rect((float)x, (float)y, (float)w, (float)h, (float)radius, rgba); }
void write(double x, double y, double size, uint32_t align, uint32_t rgba, const char* text) { osm_panel_text((float)x, (float)y, (float)size, align, rgba, text); }
void shape4(double x0, double y0, double x1, double y1, double x2, double y2, double x3, double y3, uint32_t rgba) {
  const float p[8] = {(float)x0, (float)y0, (float)x1, (float)y1, (float)x2, (float)y2, (float)x3, (float)y3};
  osm_panel_shape(p, 4, rgba);
}
// A piece of a ring; degrees, 0 is up, clockwise.
void sector(double cx, double cy, double r0, double r1, double a0, double a1, uint32_t rgba) {
  int n = (int)ceil(fabs(a1 - a0) / 4);
  n = n < 2 ? 2 : n > 90 ? 90 : n;
  float p[91 * 4];
  int used = 0;
  for (int i = 0; i <= n; i++) {
    const double a = (a0 + (a1 - a0) * i / n) * kPi / 180;
    p[used++] = (float)(cx + r1 * sin(a)), p[used++] = (float)(cy - r1 * cos(a));
  }
  for (int i = n; i >= 0; i--) {
    const double a = (a0 + (a1 - a0) * i / n) * kPi / 180;
    p[used++] = (float)(cx + r0 * sin(a)), p[used++] = (float)(cy - r0 * cos(a));
  }
  osm_panel_shape(p, 2 * (uint32_t)(n + 1), rgba);
}
void disc(double cx, double cy, double r, uint32_t rgba) { rect(cx - r, cy - r, 2 * r, 2 * r, r, rgba); }

template <int N> void outline(const double (&half)[N], double cx, double cy, double sx, double sy, uint32_t rgba) {
  float p[2 * N];
  int used = 0;
  const int n = N / 2;
  for (int i = 0; i < n; i++) p[used++] = (float)(cx + half[2 * i] * sx), p[used++] = (float)(cy + half[2 * i + 1] * sy);
  for (int i = n - 1; i >= 0; i--)
    if (half[2 * i] > 0) p[used++] = (float)(cx - half[2 * i] * sx), p[used++] = (float)(cy + half[2 * i + 1] * sy);
  osm_panel_shape(p, (uint32_t)(used / 2), rgba);
}

uint32_t lampColor(double v) { return v <= .25 ? kRed : v <= .5 ? kAmber : kLit; }
const uint32_t* lampStone(double v) { return v <= .25 ? kStoneRed : v <= .5 ? kStoneAmber : kStonePale; }

// Seen from outside, or lying in its plate.
void drawAtRest(const OsmShipState& s) {
  rect(0, 0, 1024, 512, 0, kGlass);
  for (int i = 0; i < 2; i++) {
    const double a = 26 + i * 12;
    const uint32_t c = i ? kBrassDark : 0x3A3220FF;
    rect(a, a, 1024 - 2 * a, 2, 0, c), rect(a, 510 - a, 1024 - 2 * a, 2, 0, c), rect(a, a, 2, 512 - 2 * a, 0, c), rect(1022 - a, a, 2, 512 - 2 * a, 0, c);
  }
  write(512, 278, draw::fitSize(s.name, 76, 860), OSM_AT_MIDDLE, 0x8C7A4CFF, s.name);
}

void stone(double x, double y, double w, double h, double cut, const uint32_t c[5]) {
  rect(x - 2.5, y - 2.5, w + 5, h + 5, 3, kBrassDark);
  rect(x, y, w, h, 0, c[0]);
  shape4(x, y, x + w, y, x + w - cut, y + cut, x + cut, y + cut, c[1]);
  shape4(x, y, x + cut, y + cut, x + cut, y + h - cut, x, y + h, c[2]);
  shape4(x + w, y, x + w, y + h, x + w - cut, y + h - cut, x + w - cut, y + cut, c[3]);
  shape4(x, y + h, x + cut, y + h - cut, x + w - cut, y + h - cut, x + w, y + h, c[4]);
}
// Eight slopes round an eight-sided table.
void roundStone(double cx, double cy, double r, const uint32_t c[5], bool lit) {
  disc(cx, cy, r + 6, kBrassDark), disc(cx, cy, r + 4, lit ? kBrass : kBrassDark), disc(cx, cy, r + 1, kInk);
  static const int tone[8] = {1, 1, 3, 3, 4, 4, 2, 1};
  for (int i = 0; i < 8; i++) {
    const double a = (i - .5) * kPi / 4, b = (i + .5) * kPi / 4, u = .58;
    shape4(cx + r * sin(a), cy - r * cos(a), cx + r * sin(b), cy - r * cos(b), cx + r * u * sin(b), cy - r * u * cos(b), cx + r * u * sin(a), cy - r * u * cos(a), c[tone[i]]);
  }
  float t[16];
  for (int i = 0; i < 8; i++) {
    const double a = (i - .5) * kPi / 4;
    t[2 * i] = (float)(cx + r * .58 * sin(a)), t[2 * i + 1] = (float)(cy - r * .58 * cos(a));
  }
  osm_panel_shape(t, 8, c[0]);
}
void jewelLadder(double x, double y, double w, const char* label, bool has, double v) {
  char percent[8];
  draw::percentText(v, percent, sizeof percent);
  write(x, y, 24, OSM_AT_LEFT, kDim, label);
  write(x + w, y, 28, OSM_AT_RIGHT, has ? lampColor(v) : kDim, has ? percent : status_words::kNone);
  if (!has) return;
  for (int i = 0; i < 10; i++) {
    const uint32_t* c = v * 10 > i + .02 ? lampStone(v) : kStoneDark;
    const double a = x + i * w / 10, b = w / 10 - 4;
    rect(a, y + 11, b, 26, 0, c[0]), rect(a, y + 11, b, 5, 0, c[1]), rect(a, y + 32, b, 5, 0, c[4]);
  }
}

// A large number, or the word for a thing the ship hasn't got.
void figure(double x, double y, bool has, double v) {
  char percent[8];
  draw::percentText(v, percent, sizeof percent);
  write(x, y, has ? 88 : 54, OSM_AT_LEFT, has ? lampColor(v) : kDim, has ? percent : status_words::kNone);
}

// `least`: reading::leastByKind. `test`: as reading::window takes it.
void drawAboard(const Display& d, const OsmShipState& s, const float* least, double seconds, double test) {
  const uint32_t alert = s.alert <= 2 ? s.alert : 2;
  const uint32_t frame = alert == 2 ? kRed : alert == 1 ? kAmber : kEdge;
  const double thick = alert ? 9 : 3;
  // The frame: the alert's color outside, a brass line inside, a rivet in each corner.
  rect(0, 0, 1024, thick, 0, frame), rect(0, 512 - thick, 1024, thick, 0, frame), rect(0, 0, thick, 512, 0, frame), rect(1024 - thick, 0, thick, 512, 0, frame);
  rect(40, 13, 944, 2, 0, kBrass), rect(40, 497, 944, 2, 0, kBrass), rect(13, 40, 2, 432, 0, kBrass), rect(1009, 40, 2, 432, 0, kBrass);
  for (int i = 0; i < 4; i++) {
    const double x = i & 1 ? 996 : 28, y = i & 2 ? 484 : 28, k = i & 1 ? 1 : -1, j = i & 2 ? 1 : -1;
    osm_panel_line((float)(x - k * 12), (float)(y + j * 14), (float)(x + k * 14), (float)(y - j * 12), 2, kBrass);
    disc(x + k * 6, y + j * 6, 4, kBrass);
  }

  write(38, 74, draw::fitSize(s.name, 50, 540), OSM_AT_LEFT, kLit, s.name);
  const uint32_t alertColor[3] = {kGreen, kAmber, kRed};
  const uint32_t* alertStone[3] = {kStoneGreen, kStoneAmber, kStoneRed};
  write(782, 75, 48, OSM_AT_RIGHT + OSM_BOLD, alertColor[alert], status_words::kAlerts[alert]);
  for (int i = 0; i < 3; i++) roundStone(826 + i * 68, 58, 23, (int)alert == i ? alertStone[i] : kStoneDark, (int)alert == i);

  write(38, 128, 24, OSM_AT_LEFT, kDim, status_words::kStructure);
  figure(35, 204, s.has & OSM_HAS_STRUCTURE, s.structure);
  write(38, 246, 24, OSM_AT_LEFT, kDim, status_words::kWorstSystem);
  figure(35, 322, s.has & OSM_HAS_WORST_SYSTEM, s.worst_system);
  jewelLadder(38, 370, 190, status_words::kFuel, s.has & OSM_HAS_FUEL, s.fuel);
  jewelLadder(38, 440, 190, status_words::kCapacitor, s.has & OSM_HAS_CAPACITOR, s.capacitor);

  // The ship, bow up, in a ring like a compass card's.
  const double cx = 404, cy = 294;
  const uint32_t hull = s.has & OSM_HAS_STRUCTURE ? lampColor(s.structure) : kDim;
  for (int a = 0; a < 360; a += 15) sector(cx, cy, a % 45 ? 146 : 142, 151, a - (a % 45 ? .5 : 1.1), a + (a % 45 ? .5 : 1.1), kBrass);
  outline(kAbove, cx, cy + 2, 68, 82, hull);
  if (s.has & OSM_HAS_SHIELDS) {
    char percent[8];
    for (int side = 0; side < 4; side++) {
      static const double middle[4] = {0, 180, 270, 90}, textX[4] = {0, 0, -114, 122}, textY[4] = {-160, 182, 148, 148};
      const double u = draw::hundredths(s.shields[side]), mid = middle[side];
      const uint32_t c = seconds - d.flashes.hitAt[side] < reading::kHitSeconds ? kFlash : lampColor(u);
      for (int k = 0; k < 4; k++) sector(cx, cy, 92 + k * 12, 100 + k * 12, mid - 33 - k * 1.5, mid + 33 + k * 1.5, u * 4 > k + .02 ? c : kGlass);
      const bool low = u <= .5;
      draw::percentText(u, percent, sizeof percent);
      write(cx + textX[side], cy + textY[side], 27, low ? OSM_AT_MIDDLE + OSM_BOLD : OSM_AT_MIDDLE, low ? c : kDim, u > 0 ? percent : status_words::kDown);
    }
    outline(kAhead, 576, cy - 2, 30, 36, hull);
    for (int side = 4; side < 6; side++) {
      const double u = draw::hundredths(s.shields[side]), mid = side == 4 ? 0 : 180;
      const uint32_t c = seconds - d.flashes.hitAt[side] < reading::kHitSeconds ? kFlash : lampColor(u);
      const double y = cy + (side == 4 ? 14 : -14);
      const bool low = u <= .5;
      for (int k = 0; k < 4; k++) sector(576, y, 44 + k * 9, 50 + k * 9, mid - 32, mid + 32, u * 4 > k + .02 ? c : kGlass);
      draw::percentText(u, percent, sizeof percent);
      write(576, cy + (side == 4 ? -76 : 96), 25, low ? OSM_AT_MIDDLE + OSM_BOLD : OSM_AT_MIDDLE, low ? c : kDim, u > 0 ? percent : status_words::kDown);
    }
  } else write(cx, cy + 196, 28, OSM_AT_MIDDLE, kDim, status_words::kNoShields);

  const uint32_t* light[4] = {kStoneDark, kStoneAmber, kStoneRed, kStonePale};
  for (int k = 1; k < reading::kKinds; k++) {
    const int* at = kWindowAt[k - 1];
    const double x = 630 + at[0] * 122, y = 104 + at[1] * 64, w = 112 + (at[2] - 1) * 122, h = 54;
    const reading::Window o = reading::window(k, least, s, d.flashes, seconds, test);
    const bool lit = o.light > 0;
    const uint32_t ink = lit ? kInk : o.none ? kDead : kDim, bold = lit ? OSM_BOLD : 0;
    if (o.none) rect(x, y, w, h, 0, kGlass);
    else stone(x, y, w, h, 7, light[o.light]);
    const double size = draw::fitSize(o.name, 21, w - 14, lit);
    if (!o.word[0]) {
      write(x + w / 2, y + 35, size, OSM_AT_MIDDLE + bold, ink, o.name);
      continue;
    }
    write(x + w / 2, y + 24, size, OSM_AT_MIDDLE + bold, ink, o.name);
    write(x + w / 2, y + 46, 22, OSM_AT_MIDDLE + bold, lit || o.none ? ink : o.off ? kAmber : kLit, o.word);
  }
}

/* ---------------------------------------------------------------- The standing screen */

struct Point {
  double x, y, z;
};

void levelRect(double x0, double y0, double x1, double y1, double z, uint32_t rgba) {
  const float p[12] = {(float)x0, (float)y0, (float)z, (float)x1, (float)y0, (float)z, (float)x1, (float)y1, (float)z, (float)x0, (float)y1, (float)z};
  const uint32_t t[6] = {0, 1, 2, 0, 2, 3};
  osm_scene_mesh(p, 4, t, 6, rgba);
}

// The panel lies in the plate, and is lifted and tilted up on two brass arms. `v`: how far the display has risen.
void screenArms(const Display& d, OsmDisplay id, double v) {
  const double size = d.info.scale_100 / 100.0, w = d.info.width_ft * size, h = d.info.height_ft * size;
  osm_pace(id, rise::moving(d.rise) ? 60 : 10);
  float from[3];
  double eye[3] = {0, -60, 12}; // not known: from aft and above
  if (osm_viewer(id, from)) eye[0] = from[0], eye[1] = from[1], eye[2] = from[2];
  const double a = 76 * kPi / 180 * draw::stage(v, .15, 1), z = .03 + (h * .42) * draw::stage(v, 0, .75), y = -h / 2 + h * .5 * draw::stage(v, .1, .9), uy = cos(a), uz = sin(a), k = .05;
  // A place on the screen: across, up, before it.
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
  levelRect(-w / 2, -h / 2, w / 2, h / 2, .012, kPlate); // the empty plate under it
  const double edge[4][4] = {{-w / 2, w / 2, -h / 2, -h / 2 + .03}, {-w / 2, w / 2, h / 2 - .03, h / 2}, {-w / 2, -w / 2 + .03, -h / 2, h / 2}, {w / 2 - .03, w / 2, -h / 2, h / 2}};
  for (const auto& e : edge) levelRect(e[0], e[2], e[1], e[3], .014, kArmDark);
  if (front) arms();
  const Point low = at(-w / 2 + k, k);
  const float corner[3] = {(float)low.x, (float)low.y, (float)low.z}, right[3] = {(float)(w - 2 * k), 0, 0}, up[3] = {0, (float)((h - 2 * k) * uy), (float)((h - 2 * k) * uz)};
  osm_scene_panel(corner, right, up);
  const uint32_t c = v < .3 ? kArmDark : kArmBrass;
  bar(-w / 2, w / 2, 0, k, c), bar(-w / 2, w / 2, h - k, h, c), bar(-w / 2, -w / 2 + k, 0, h, c), bar(w / 2 - k, w / 2, 0, h, c);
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

namespace disp_status {

void open(OsmDisplay display, const OsmDisplayInfo* info) {
  if (Display* d = find(0)) {
    d->id = display;
    d->info = *info;
    rise::open(d->rise, d->info);
    reading::open(d->flashes);
  }
}
void close(OsmDisplay display) {
  if (Display* d = find(display)) d->id = 0;
}
void draw(OsmDisplay display, double seconds) {
  Display* d = find(display);
  OsmShipState ship;
  if (!d || !osm_ship_state(d->info.ship, &ship)) return;
  reading::stamp(d->flashes, seconds);
  const double v = rise::step(d->rise, d->info, seconds);
  osm_panel_begin(display, kGround);
  if (!osm_aboard(display) || v < .3) drawAtRest(ship);
  else {
    float least[reading::kKinds];
    reading::leastByKind(d->info.ship, least);
    const double test = d->rise.has && v < 1 && d->rise.up ? draw::stage(v, .5, 1) : -1;
    drawAboard(*d, ship, least, seconds, test);
  }
  osm_panel_end();
  if (d->rise.has) screenArms(*d, display, v);
}
void event(OsmShip ship, const OsmEvent* event) {
  for (Display& d : displays)
    if (d.id && d.info.ship == ship) reading::event(d.flashes, *event);
}

} // namespace disp_status

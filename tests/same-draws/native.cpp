// SPDX-License-Identifier: MIT
// Runs a mod's native binary (.dll on Windows, .so on Linux) over the packed cases (pack.mjs) and prints the text that run.sh describes.
//
//   native <the mod's DLL or SO> <packed cases>
#include "osm.h"

#if defined(_WIN32)
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <dlfcn.h>
#endif

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

void stop(const char* why) {
  std::fprintf(stderr, "same-draws native: %s\n", why);
  std::exit(1);
}

struct Name64 {
  char text[64];
};
struct Option {
  char id[64], value[64];
};
struct Display {
  OsmDisplayInfo info;
  float eye[3];
};
struct Ship {
  Name64 name;
  uint32_t aboard, source, systemCount, stationCount, contactCount;
  OsmShipState state;
  std::vector<OsmSystem> systems;
  std::vector<OsmStation> stations;
  std::vector<OsmContact> contacts;
};

struct Cases {
  std::vector<float> seconds, hull;
  std::vector<Display> displays;
  std::vector<Option> options;
  std::vector<Ship> ships;
  const Ship* ship = nullptr;
  const Display* display = nullptr;
};
Cases cases;

struct File {
  std::FILE* f;
  void read(void* to, size_t bytes) {
    if (bytes && std::fread(to, 1, bytes, f) != bytes) stop("the packed cases are cut short");
  }
  template <class T> void all(std::vector<T>& to, size_t count) {
    to.resize(count);
    read(to.data(), count * sizeof(T));
  }
};

void load(const char* path) {
  File in{std::fopen(path, "rb")};
  if (!in.f) stop("no packed cases");
  uint32_t n[4];
  in.read(n, sizeof n);
  in.all(cases.seconds, n[0]);
  in.all(cases.displays, n[1]);
  in.all(cases.options, n[2]);
  cases.ships.resize(n[3]);
  for (Ship& s : cases.ships) {
    in.read(&s.name, sizeof s.name);
    in.read(&s.aboard, 5 * sizeof(uint32_t));
    in.read(&s.state, sizeof s.state);
    in.all(s.systems, s.systemCount);
    in.all(s.stations, s.stationCount);
    in.all(s.contacts, s.contactCount);
  }
  uint32_t triangles;
  in.read(&triangles, sizeof triangles);
  in.all(cases.hull, 9 * (size_t)triangles);
  std::fclose(in.f);
}

/* ---------------------------------------------------------------- The text */

// Three decimals, half away from zero, the same arithmetic as preview.mjs; never -0.000.
std::string number(double v) {
  if (std::isnan(v)) return "nan";
  if (std::isinf(v)) return v > 0 ? "inf" : "-inf";
  const double r = std::floor(std::fabs(v) * 1000 + 0.5);
  char out[64];
  std::snprintf(out, sizeof out, "%s%.0f.%03d", v < 0 && r != 0 ? "-" : "", std::floor(r / 1000), (int)std::fmod(r, 1000.0));
  return out;
}
std::string numbers(std::initializer_list<double> v) {
  std::string out;
  for (double x : v) out += (out.empty() ? "" : " ") + number(x);
  return out;
}
std::string list(const float* v, size_t count) {
  std::string out = "[";
  for (size_t i = 0; i < count; i++) out += (i ? " " : "") + number(v[i]);
  return out + "]";
}
std::string color(uint32_t v) {
  char out[9];
  std::snprintf(out, sizeof out, "%08x", (unsigned)v);
  return out;
}
std::string quoted(const char* s) {
  std::string out = "\"";
  for (; *s; s++) {
    if (*s == '"' || *s == '\\') out += '\\';
    out += *s;
  }
  return out + "\"";
}
void say(const std::string& line) {
  std::fputs(line.c_str(), stdout);
  std::fputc('\n', stdout);
}
std::string whole(uint32_t v) { return std::to_string(v); }

// FIPS 180-4, for panel_pixels alone.
std::string sha256(const uint8_t* data, size_t size) {
  static const uint32_t k[64] = {0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
      0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
      0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624,
      0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb,
      0xbef9a3f7, 0xc67178f2};
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  std::vector<uint8_t> m(data, data + size);
  m.push_back(0x80);
  while (m.size() % 64 != 56) m.push_back(0);
  for (int i = 7; i >= 0; i--) m.push_back((uint8_t)((uint64_t)size * 8 >> (8 * i)));
  auto turn = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
  for (size_t at = 0; at < m.size(); at += 64) {
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)m[at + 4 * i] << 24 | (uint32_t)m[at + 4 * i + 1] << 16 | (uint32_t)m[at + 4 * i + 2] << 8 | m[at + 4 * i + 3];
    for (int i = 16; i < 64; i++) w[i] = w[i - 16] + (turn(w[i - 15], 7) ^ turn(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] + (turn(w[i - 2], 17) ^ turn(w[i - 2], 19) ^ (w[i - 2] >> 10));
    std::memcpy(v, h, sizeof v);
    for (int i = 0; i < 64; i++) {
      const uint32_t a = v[0], e = v[4];
      const uint32_t first = v[7] + (turn(e, 6) ^ turn(e, 11) ^ turn(e, 25)) + ((e & v[5]) ^ (~e & v[6])) + k[i] + w[i];
      const uint32_t second = (turn(a, 2) ^ turn(a, 13) ^ turn(a, 22)) + ((a & v[1]) ^ (a & v[2]) ^ (v[1] & v[2]));
      for (int j = 7; j > 0; j--) v[j] = v[j - 1];
      v[4] += first;
      v[0] = first + second;
    }
    for (int i = 0; i < 8; i++) h[i] += v[i];
  }
  std::string out;
  for (uint32_t x : h) out += color(x);
  return out;
}

/* ---------------------------------------------------------------- What the host gives */

template <class T> uint32_t give(const std::vector<T>& from, void* out, uint32_t stride, uint32_t most) {
  for (uint32_t i = 0; i < from.size() && i < most; i++) std::memcpy((char*)out + (size_t)i * stride, &from[i], stride < sizeof(T) ? stride : sizeof(T));
  return (uint32_t)from.size();
}

void hostLog(void*, const char* s) { say("log " + quoted(s)); }
int hostAboard(void*, OsmDisplay) { return (int)cases.ship->aboard; }
int hostViewer(void*, OsmDisplay, float* eye) {
  std::memcpy(eye, cases.display->eye, sizeof cases.display->eye);
  return 1;
}
int hostShipState(void*, OsmShip, OsmShipState* out) {
  *out = cases.ship->state;
  return 1;
}
uint32_t hostSystems(void*, OsmShip, OsmSystem* out, uint32_t stride, uint32_t most) { return give(cases.ship->systems, out, stride, most); }
uint32_t hostStations(void*, OsmShip, OsmStation* out, uint32_t stride, uint32_t most) { return give(cases.ship->stations, out, stride, most); }
uint32_t hostContacts(void*, OsmShip, OsmContact* out, uint32_t stride, uint32_t most) { return give(cases.ship->contacts, out, stride, most); }
uint32_t hostSource(void*, OsmShip) { return cases.ship->source; }
uint32_t hostTriangles(void*, OsmShip, uint32_t first, float* xyz, uint32_t most) {
  const uint32_t all = (uint32_t)(cases.hull.size() / 9);
  const uint32_t n = first >= all ? 0 : all - first < most ? all - first : most;
  if (n) std::memcpy(xyz, cases.hull.data() + 9 * (size_t)first, 9 * sizeof(float) * n);
  return all;
}
int hostOption(void*, const char* id, char* out, uint32_t most) {
  for (const Option& o : cases.options)
    if (!std::strcmp(o.id, id)) {
      if (most) std::snprintf(out, most, "%s", o.value);
      return 1;
    }
  if (most) out[0] = 0;
  return 0;
}
void hostPace(void*, OsmDisplay d, uint32_t times) { say("pace " + whole(d) + " " + whole(times)); }
void panelBegin(void*, OsmDisplay d, uint32_t c) { say("panel_begin " + whole(d) + " " + color(c)); }
void panelRect(void*, float x, float y, float w, float h, float r, uint32_t c) { say("panel_rect " + numbers({x, y, w, h, r}) + " " + color(c)); }
void panelLine(void*, float x1, float y1, float x2, float y2, float w, uint32_t c) { say("panel_line " + numbers({x1, y1, x2, y2, w}) + " " + color(c)); }
void panelShape(void*, const float* xy, uint32_t points, uint32_t c) { say("panel_shape " + list(xy, 2 * (size_t)points) + " " + color(c)); }
void panelText(void*, float x, float y, float size, uint32_t align, uint32_t c, const char* s) { say("panel_text " + numbers({x, y, size}) + " " + whole(align) + " " + color(c) + " " + quoted(s)); }
void panelPixels(void*, uint32_t w, uint32_t h, const uint8_t* rgba) { say("panel_pixels " + whole(w) + " " + whole(h) + " " + sha256(rgba, 4 * (size_t)w * h)); }
void panelEnd(void*) { say("panel_end"); }
void sceneBegin(void*, OsmDisplay d) { say("scene_begin " + whole(d)); }
void sceneLines(void*, const float* xyz, uint32_t points, float w, uint32_t c) { say("scene_lines " + list(xyz, 3 * (size_t)points) + " " + number(w) + " " + color(c)); }
void scenePoints(void*, const float* xyz, uint32_t points, float s, uint32_t c) { say("scene_points " + list(xyz, 3 * (size_t)points) + " " + number(s) + " " + color(c)); }
void sceneMesh(void*, const float* xyz, uint32_t points, const uint32_t* triangles, uint32_t indices, uint32_t c) {
  std::string t = "[";
  for (uint32_t i = 0; i < indices; i++) t += (i ? " " : "") + whole(triangles[i]);
  say("scene_mesh " + list(xyz, 3 * (size_t)points) + " " + t + "] " + color(c));
}
void sceneText(void*, float x, float y, float z, float size, uint32_t align, uint32_t c, const char* s) { say("scene_text " + numbers({x, y, z, size}) + " " + whole(align) + " " + color(c) + " " + quoted(s)); }
void scenePanel(void*, const float* corner, const float* right, const float* up) { say("scene_panel " + list(corner, 3) + " " + list(right, 3) + " " + list(up, 3)); }
void sceneEnd(void*) { say("scene_end"); }

OsmHost makeHost() {
  OsmHost h = {};
  h.size = sizeof(OsmHost);
  h.version = OSM_API_VERSION;
  h.self = nullptr;
  h.log = hostLog;
  h.aboard = hostAboard;
  h.viewer = hostViewer;
  h.ship_state = hostShipState;
  h.systems = hostSystems;
  h.stations = hostStations;
  h.contacts = hostContacts;
  h.contacts_source = hostSource;
  h.ship_triangles = hostTriangles;
  h.option = hostOption;
  h.pace = hostPace;
  h.panel_begin = panelBegin;
  h.panel_rect = panelRect;
  h.panel_line = panelLine;
  h.panel_shape = panelShape;
  h.panel_text = panelText;
  h.panel_pixels = panelPixels;
  h.panel_end = panelEnd;
  h.scene_begin = sceneBegin;
  h.scene_lines = sceneLines;
  h.scene_points = scenePoints;
  h.scene_mesh = sceneMesh;
  h.scene_text = sceneText;
  h.scene_panel = scenePanel;
  h.scene_end = sceneEnd;
  return h;
}

OsmModEntry loadEntry(const char* path) {
#if defined(_WIN32)
  HMODULE library = LoadLibraryA(path);
  if (!library) stop("the mod's DLL didn't load");
  return reinterpret_cast<OsmModEntry>(reinterpret_cast<void*>(GetProcAddress(library, "osm_mod_entry")));
#else
  void* library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!library) stop(dlerror());
  return reinterpret_cast<OsmModEntry>(dlsym(library, "osm_mod_entry"));
#endif
}

} // namespace

int main(int argc, char** argv) {
  if (argc != 3) stop("native <the mod's DLL or SO> <packed cases>");
#if defined(_WIN32)
  _setmode(_fileno(stdout), _O_BINARY);
#endif
  load(argv[2]);
  const OsmHost host = makeHost();
  const OsmModEntry entry = loadEntry(argv[1]);
  OsmMod mod = {};
  mod.size = sizeof mod;
  if (!entry || !entry(&host, &mod)) stop("the mod didn't take the host");
  if (cases.ships.empty()) stop("no ships");
  cases.ship = &cases.ships[0];
  if (!mod.start()) stop("the mod didn't start");
  uint32_t handle = 0;
  for (size_t i = 0; i < cases.ships.size(); i++) {
    cases.ship = &cases.ships[i];
    say(std::string("ship ") + cases.ship->name.text);
    for (const Display& display : cases.displays) {
      cases.display = &display;
      const OsmDisplay d = ++handle;
      say("open " + whole(d) + " " + display.info.kind);
      OsmDisplayInfo info = display.info;
      info.ship = (OsmShip)(i + 1);
      mod.display_open(d, &info);
      for (float seconds : cases.seconds) {
        say("draw " + whole(d) + " " + number(seconds));
        mod.display_draw(d, seconds);
      }
      say("close " + whole(d));
      mod.display_close(d);
    }
  }
  mod.stop();
  return 0;
}

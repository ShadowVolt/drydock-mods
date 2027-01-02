// SPDX-License-Identifier: MIT
// Standalone host-ABI test harness for kit/part-fx: verifies PNG texture decode & fallback,
// OSMM v1 AABB per-node pivot calculation (c/lo/hi), and no-hyphen rig ID rejection.
// Build and run standalone with:
// With arguments it plays a pack and writes what the mod asks of the host; tests/part-fx-rigs.test.mjs runs it so:
//   test_part_fx <folder with the packs> <group tag of the part> [on|alert|gear=<number>] [to=<seconds>] [show] ...
//   g++ -std=c++17 -Wall -Wextra -Werror -DPART_FX_TEST -I../../api part_fx.cpp test_part_fx.cpp -o test_part_fx && ./test_part_fx
#ifdef PART_FX_TEST
#include "osm.h"

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

struct DrawnCall {
  OsmMesh mesh = 0;
  float mat[16] = {};
  float emissive = 0.0f;
};

struct CreatedMesh {
  OsmMesh handle = 0;
  bool hadTexture = false;
  uint32_t texW = 0;
  uint32_t texH = 0;
  std::vector<uint8_t> texRgba;
};

struct StubState {
  std::string tagGroup;
  std::string modelsJson;
  std::vector<uint8_t> meshBytes;
  std::vector<uint8_t> texBytes;
  bool texExists = false;
  uint32_t decodeReturn = 0;
  uint32_t decodeW = 0;
  uint32_t decodeH = 0;
  std::vector<uint8_t> decodePixels;
  uint32_t decodeCalls = 0;
  OsmMesh nextMesh = 10;
  std::vector<CreatedMesh> created;
  std::vector<DrawnCall> drawn;
  int hiddenCount = 0;
  std::string folder; // of the packs; empty: the files above
  uint32_t on = OSM_POWER_PLANT;
  uint32_t alert = OSM_GREEN;
  uint32_t pace = 0;
  bool isHidden = false;
  uint32_t archetypeState = 1;
  std::vector<std::string> log;
  std::vector<std::string> archetypes; // "<pack>/<model> <pack>/<picture>", by handle - 1
  std::vector<std::string> clips;
  std::vector<OsmActorInstance> actors;
};

StubState gStub;

void stubLog(void*, const char* text) { gStub.log.push_back(text); }
int stubAboard(void*, OsmDisplay) { return 1; }
int stubViewer(void*, OsmDisplay, float*) { return 0; }
int stubShipState(void*, OsmShip, OsmShipState* out) {
  if (!out) return 0;
  memset(out, 0, sizeof(*out));
  out->size = sizeof(*out);
  out->has = OSM_HAS_ON | OSM_HAS_ALERT;
  out->on = gStub.on;
  out->alert = gStub.alert;
  return 1;
}
uint32_t stubSystems(void*, OsmShip, OsmSystem*, uint32_t, uint32_t) { return 0; }
uint32_t stubStations(void*, OsmShip, OsmStation*, uint32_t, uint32_t) { return 0; }
uint32_t stubContacts(void*, OsmShip, OsmContact*, uint32_t, uint32_t) { return 0; }
uint32_t stubContactsSource(void*, OsmShip) { return 0; }
uint32_t stubShipTriangles(void*, OsmShip, uint32_t, float*, uint32_t) { return 0; }
int stubOption(void*, const char*, char* out, uint32_t most) {
  if (most > 0) out[0] = '\0';
  return 0;
}
void stubPace(void*, OsmDisplay, uint32_t) {}
void stubPanelBegin(void*, OsmDisplay, uint32_t) {}
void stubPanelRect(void*, float, float, float, float, float, uint32_t) {}
void stubPanelLine(void*, float, float, float, float, float, uint32_t) {}
void stubPanelShape(void*, const float*, uint32_t, uint32_t) {}
void stubPanelText(void*, float, float, float, uint32_t, uint32_t, const char*) {}
void stubPanelPixels(void*, uint32_t, uint32_t, const uint8_t*) {}
void stubPanelEnd(void*) {}
void stubSceneBegin(void*, OsmDisplay) {}
void stubSceneLines(void*, const float*, uint32_t, float, uint32_t) {}
void stubScenePoints(void*, const float*, uint32_t, float, uint32_t) {}
void stubSceneMesh(void*, const float*, uint32_t, const uint32_t*, uint32_t, uint32_t) {}
void stubSceneText(void*, float, float, float, float, uint32_t, uint32_t, const char*) {}
void stubScenePanel(void*, const float*, const float*, const float*) {}
void stubSceneEnd(void*) {}
void stubShipPace(void*, OsmShip, uint32_t pace) { gStub.pace = pace; }
OsmSound stubSoundLoad(void*, const char*, const char*, uint32_t) { return 0; }
uint32_t stubSoundPlay(void*, OsmSound, OsmShip, const float*, float, float, uint32_t) { return 0; }
void stubSoundStop(void*, uint32_t) {}
void stubSoundSet(void*, uint32_t, float, float) {}
void stubSoundFree(void*, OsmSound) {}
void stubAudioMute(void*, OsmShip, uint32_t) {}
void stubParticlesEmit(void*, OsmShip, const OsmParticle*, uint32_t) {}
void stubShipSceneBegin(void*, OsmShip) {}
void stubShipSceneLines(void*, const float*, uint32_t, float, uint32_t) {}
void stubShipScenePoints(void*, const float*, uint32_t, float, uint32_t) {}
void stubShipSceneMesh(void*, const float*, uint32_t, const uint32_t*, uint32_t, uint32_t) {}
void stubShipSceneText(void*, float, float, float, float, uint32_t, uint32_t, const char*) {}
void stubShipSceneEnd(void*) {}
void stubLightSet(void*, OsmShip, uint32_t, const OsmLight*) {}
void stubLightClear(void*, OsmShip, uint32_t) {}
void stubRoomLightScale(void*, OsmShip, const char*, float, float, float) {}

uint32_t stubPartsTagged(void*, OsmShip, const char*, OsmTaggedPart* out, uint32_t stride, uint32_t most) {
  if (!out || most == 0 || stride < sizeof(OsmTaggedPart)) return 0;
  OsmTaggedPart tp{};
  tp.part = 42;
  tp.part_type = 1;
  tp.is_room = 0;
  tp.min[0] = 0.0f; tp.min[1] = 0.0f; tp.min[2] = 0.0f;
  tp.max[0] = 0.0f; tp.max[1] = 0.0f; tp.max[2] = 0.0f;
  size_t n = gStub.tagGroup.size();
  if (n >= sizeof(tp.group)) n = sizeof(tp.group) - 1;
  memcpy(tp.group, gStub.tagGroup.data(), n);
  tp.group[n] = '\0';
  memcpy(out, &tp, sizeof(tp));
  return 1;
}

void stubPartHide(void*, OsmShip, uint16_t, uint32_t hidden) {
  if (hidden) ++gStub.hiddenCount;
  gStub.isHidden = hidden != 0;
}
OsmMesh stubPartMeshOf(void*, OsmShip, uint16_t) { return 0; }

OsmMesh stubMeshCreate(void*, const OsmMeshDesc* desc) {
  CreatedMesh cm{};
  cm.handle = gStub.nextMesh++;
  cm.hadTexture = desc->texture_rgba != nullptr;
  cm.texW = desc->texture_w;
  cm.texH = desc->texture_h;
  if (desc->texture_rgba && desc->texture_w > 0 && desc->texture_h > 0) {
    size_t sz = static_cast<size_t>(desc->texture_w) * desc->texture_h * 4;
    cm.texRgba.assign(desc->texture_rgba, desc->texture_rgba + sz);
  }
  gStub.created.push_back(cm);
  return cm.handle;
}
void stubMeshFree(void*, OsmMesh) {}

void stubDrawMesh(void*, OsmShip, OsmMesh mesh, const float* mat4, uint32_t, float emissive) {
  DrawnCall dc{};
  dc.mesh = mesh;
  memcpy(dc.mat, mat4, sizeof(dc.mat));
  dc.emissive = emissive;
  gStub.drawn.push_back(dc);
}

uint32_t stubPackList(void*, const char*, char*, uint32_t, uint32_t) { return 0; }

uint32_t stubPackFile(void*, const char* pack, const char* file, uint8_t* out, uint32_t most) {
  if (!gStub.folder.empty()) {
    std::ifstream in(gStub.folder + "/" + pack + "/" + file, std::ios::binary);
    const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (out && !bytes.empty()) memcpy(out, bytes.data(), bytes.size() < most ? bytes.size() : most);
    return static_cast<uint32_t>(bytes.size());
  }
  if (strcmp(file, "models.json") == 0) {
    if (gStub.modelsJson.size() > most) return 0;
    memcpy(out, gStub.modelsJson.data(), gStub.modelsJson.size());
    return static_cast<uint32_t>(gStub.modelsJson.size());
  }
  if (strcmp(file, "bar.osmm") == 0) {
    if (gStub.meshBytes.size() > most) return 0;
    memcpy(out, gStub.meshBytes.data(), gStub.meshBytes.size());
    return static_cast<uint32_t>(gStub.meshBytes.size());
  }
  if (strcmp(file, "tex.png") == 0 && gStub.texExists) {
    if (gStub.texBytes.size() > most) return 0;
    memcpy(out, gStub.texBytes.data(), gStub.texBytes.size());
    return static_cast<uint32_t>(gStub.texBytes.size());
  }
  return 0;
}

OsmArchetype stubArchetype(void*, const OsmArchetypeDesc* d) {
  gStub.archetypes.push_back(std::string(d->custom_pack_id) + "/" + d->custom_rig_file + " " + d->outfit_pack_id + "/" + d->outfit_tex_file);
  return static_cast<OsmArchetype>(gStub.archetypes.size());
}
uint32_t stubArchetypeReady(void*, OsmArchetype) { return gStub.archetypeState; }
void stubArchetypeFree(void*, OsmArchetype) {}
OsmClip stubClipLoad(void*, const char* pack, const char* file) {
  gStub.clips.push_back(std::string(pack) + "/" + file);
  return static_cast<OsmClip>(gStub.clips.size());
}
uint32_t stubActorsSubmit(void*, uint32_t, uint32_t, const OsmActorInstance* list, uint32_t, uint32_t count) {
  gStub.actors.assign(list, list + count);
  return count;
}

uint32_t stubImageDecode(void*, const uint8_t* data, uint32_t len, uint32_t* out_w, uint32_t* out_h,
                         uint8_t* out_rgba, uint32_t max_bytes) {
  ++gStub.decodeCalls;
  (void)data;
  if (len == 0 || !gStub.decodeReturn) return 0;
  if (out_w) *out_w = gStub.decodeW;
  if (out_h) *out_h = gStub.decodeH;
  if (!out_rgba) return 1;
  uint64_t need = static_cast<uint64_t>(gStub.decodeW) * gStub.decodeH * 4ull;
  if (need > max_bytes || need > gStub.decodePixels.size()) return 0;
  memcpy(out_rgba, gStub.decodePixels.data(), static_cast<size_t>(need));
  return 1;
}

OsmHost makeHost() {
  OsmHost h{};
  h.size = sizeof(OsmHost);
  h.version = OSM_API_VERSION;
  h.self = &gStub;
  h.log = stubLog;
  h.aboard = stubAboard;
  h.viewer = stubViewer;
  h.ship_state = stubShipState;
  h.systems = stubSystems;
  h.stations = stubStations;
  h.contacts = stubContacts;
  h.contacts_source = stubContactsSource;
  h.ship_triangles = stubShipTriangles;
  h.option = stubOption;
  h.pace = stubPace;
  h.panel_begin = stubPanelBegin;
  h.panel_rect = stubPanelRect;
  h.panel_line = stubPanelLine;
  h.panel_shape = stubPanelShape;
  h.panel_text = stubPanelText;
  h.panel_pixels = stubPanelPixels;
  h.panel_end = stubPanelEnd;
  h.scene_begin = stubSceneBegin;
  h.scene_lines = stubSceneLines;
  h.scene_points = stubScenePoints;
  h.scene_mesh = stubSceneMesh;
  h.scene_text = stubSceneText;
  h.scene_panel = stubScenePanel;
  h.scene_end = stubSceneEnd;
  h.ship_pace = stubShipPace;
  h.sound_load = stubSoundLoad;
  h.sound_play = stubSoundPlay;
  h.sound_stop = stubSoundStop;
  h.sound_set = stubSoundSet;
  h.sound_free = stubSoundFree;
  h.audio_mute_stock_alert = stubAudioMute;
  h.particles_emit = stubParticlesEmit;
  h.ship_scene_begin = stubShipSceneBegin;
  h.ship_scene_lines = stubShipSceneLines;
  h.ship_scene_points = stubShipScenePoints;
  h.ship_scene_mesh = stubShipSceneMesh;
  h.ship_scene_text = stubShipSceneText;
  h.ship_scene_end = stubShipSceneEnd;
  h.light_set = stubLightSet;
  h.light_clear = stubLightClear;
  h.room_light_scale = stubRoomLightScale;
  h.parts_tagged = stubPartsTagged;
  h.part_hide = stubPartHide;
  h.part_mesh_of = stubPartMeshOf;
  h.mesh_create = stubMeshCreate;
  h.mesh_free = stubMeshFree;
  h.draw_mesh = stubDrawMesh;
  h.pack_list = stubPackList;
  h.pack_file = stubPackFile;
  h.image_decode = stubImageDecode;
  h.archetype_from_species = stubArchetype;
  h.archetype_ready = stubArchetypeReady;
  h.archetype_free = stubArchetypeFree;
  h.clip_load = stubClipLoad;
  h.actors_submit = stubActorsSubmit;
  return h;
}

void writeU32LE(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

void appendFloats(std::vector<uint8_t>& out, const float* f, size_t count) {
  const uint8_t* p = reinterpret_cast<const uint8_t*>(f);
  out.insert(out.end(), p, p + count * sizeof(float));
}

// Single triangle spanning x in [2, 6], y in [0, 0], z in [0, 2] -> center (4,0,1), lo-x (2,0,1), hi-x (6,0,1).
std::vector<uint8_t> makeSampleOsmm() {
  std::vector<uint8_t> b;
  b.push_back('O'); b.push_back('S'); b.push_back('M'); b.push_back('M');
  writeU32LE(b, 1); // version
  writeU32LE(b, 3); // vertex_count
  writeU32LE(b, 3); // index_count
  const float pos[9] = {2.0f, 0.0f, 0.0f, 6.0f, 0.0f, 0.0f, 4.0f, 0.0f, 2.0f};
  const float nrm[9] = {0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f};
  const float uv[6] = {0.0f, 0.0f, 1.0f, 0.0f, 0.5f, 1.0f};
  appendFloats(b, pos, 9);
  appendFloats(b, nrm, 9);
  appendFloats(b, uv, 6);
  writeU32LE(b, 0);
  writeU32LE(b, 1);
  writeU32LE(b, 2);
  return b;
}

void transformPoint(const float m[16], const float p[3], float out[3]) {
  out[0] = m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12];
  out[1] = m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13];
  out[2] = m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14];
}

void assertNear(float a, float b, float eps, const char* msg) {
  if (fabsf(a - b) > eps) {
    fprintf(stderr, "FAIL: %s (got %.4f, expected %.4f)\n", msg, a, b);
    exit(1);
  }
}

void runPivotCase(const char* pivotName, const float expectedPivot[3]) {
  gStub = StubState{};
  gStub.tagGroup = "#osm1-model-scifi-hinge_bar";
  gStub.meshBytes = makeSampleOsmm();
  gStub.modelsJson = std::string(
      "{\"rigs\":[{\"id\":\"hinge_bar\",\"nodes\":[{\"name\":\"arm\",\"mesh\":\"bar.osmm\",\"pivot\":\"") +
      pivotName +
      "\",\"motion\":{\"kind\":\"spin\",\"axis\":\"x\",\"speed\":90}}]}]}";

  OsmHost host = makeHost();
  OsmMod mod{};
  mod.size = sizeof(OsmMod);
  assert(osm_mod_entry(&host, &mod) == 1);
  assert(mod.start() == 1);
  // Step forward so spin advances noticeably from 0 deg.
  mod.ship_draw(1, 0.0);
  for (int i = 1; i <= 20; ++i) {
    gStub.drawn.clear();
    mod.ship_draw(1, i * 0.05);
  }
  assert(gStub.drawn.size() == 1);
  // The pivot point itself must remain fixed by the animation matrix!
  float out[3] = {};
  transformPoint(gStub.drawn[0].mat, expectedPivot, out);
  assertNear(out[0], expectedPivot[0], 1e-3f, "pivot X stationary");
  assertNear(out[1], expectedPivot[1], 1e-3f, "pivot Y stationary");
  assertNear(out[2], expectedPivot[2], 1e-3f, "pivot Z stationary");

  // Confirm the matrix actually rotated (not identity) by testing a point 2 ft away along Z.
  float off[3] = {expectedPivot[0], expectedPivot[1], expectedPivot[2] + 2.0f};
  float offOut[3] = {};
  transformPoint(gStub.drawn[0].mat, off, offOut);
  assert(fabsf(offOut[1] - off[1]) > 0.1f || fabsf(offOut[2] - off[2]) > 0.1f);
  mod.stop();
}

void testTextures() {
  // 1. Valid PNG decodes into OsmMeshDesc.texture_rgba.
  gStub = StubState{};
  gStub.tagGroup = "#osm1-model-scifi-tex_rig";
  gStub.meshBytes = makeSampleOsmm();
  gStub.texExists = true;
  gStub.texBytes = {0x89, 'P', 'N', 'G'};
  gStub.decodeReturn = 1;
  gStub.decodeW = 2;
  gStub.decodeH = 1;
  gStub.decodePixels = {255, 0, 0, 255, 0, 255, 0, 255};
  gStub.modelsJson =
      "{\"rigs\":[{\"id\":\"tex_rig\",\"nodes\":[{\"name\":\"n\",\"mesh\":\"bar.osmm\",\"texture\":\"tex.png\"}]}]}";

  OsmHost host = makeHost();
  OsmMod mod{};
  mod.size = sizeof(OsmMod);
  assert(osm_mod_entry(&host, &mod) == 1);
  assert(mod.start() == 1);
  mod.ship_draw(1, 0.0);
  assert(gStub.decodeCalls == 1);
  assert(gStub.created.size() == 1);
  assert(gStub.created[0].hadTexture);
  assert(gStub.created[0].texW == 2 && gStub.created[0].texH == 1);
  assert(gStub.created[0].texRgba == gStub.decodePixels);
  mod.stop();

  // 2. Corrupt PNG falls back cleanly to untextured mesh.
  gStub = StubState{};
  gStub.tagGroup = "#osm1-model-scifi-bad_tex";
  gStub.meshBytes = makeSampleOsmm();
  gStub.texExists = true;
  gStub.texBytes = {1, 2, 3};
  gStub.decodeReturn = 0;
  gStub.modelsJson =
      "{\"rigs\":[{\"id\":\"bad_tex\",\"nodes\":[{\"name\":\"n\",\"mesh\":\"bar.osmm\",\"texture\":\"tex.png\"}]}]}";

  assert(osm_mod_entry(&host, &mod) == 1);
  assert(mod.start() == 1);
  mod.ship_draw(1, 0.0);
  assert(gStub.decodeCalls == 1);
  assert(gStub.created.size() == 1);
  assert(!gStub.created[0].hadTexture);
  assert(gStub.created[0].texW == 0 && gStub.created[0].texH == 0);
  mod.stop();

  // 3. Oversized dimensions (>2048) returned by decoder fall back cleanly to untextured mesh.
  gStub = StubState{};
  gStub.tagGroup = "#osm1-model-scifi-big_tex";
  gStub.meshBytes = makeSampleOsmm();
  gStub.texExists = true;
  gStub.texBytes = {0x89, 'P', 'N', 'G'};
  gStub.decodeReturn = 1;
  gStub.decodeW = 4096;
  gStub.decodeH = 1;
  gStub.decodePixels.assign(4096 * 4, 0xFF);
  gStub.modelsJson =
      "{\"rigs\":[{\"id\":\"big_tex\",\"nodes\":[{\"name\":\"n\",\"mesh\":\"bar.osmm\",\"texture\":\"tex.png\"}]}]}";

  assert(osm_mod_entry(&host, &mod) == 1);
  assert(mod.start() == 1);
  mod.ship_draw(1, 0.0);
  assert(gStub.created.size() == 1);
  assert(!gStub.created[0].hadTexture);
  mod.stop();
}

void testHyphenatedRigIdRejected() {
  gStub = StubState{};
  gStub.tagGroup = "#osm1-model-scifi-warp-core";
  gStub.meshBytes = makeSampleOsmm();
  gStub.modelsJson =
      "{\"rigs\":[{\"id\":\"warp-core\",\"nodes\":[{\"name\":\"n\",\"mesh\":\"bar.osmm\"}]}]}";

  OsmHost host = makeHost();
  OsmMod mod{};
  mod.size = sizeof(OsmMod);
  assert(osm_mod_entry(&host, &mod) == 1);
  assert(mod.start() == 1);
  mod.ship_draw(1, 0.0);
  assert(gStub.created.empty());
  assert(gStub.hiddenCount == 0);
  mod.stop();
}

template <typename T, typename F>
void printList(const char* name, const std::vector<T>& list, F one) {
  printf("\"%s\":[", name);
  for (size_t i = 0; i < list.size(); ++i) {
    if (i) printf(",");
    one(list[i]);
  }
  printf("]");
}

int play(int argc, char** argv) {
  gStub.folder = argv[1];
  gStub.tagGroup = argv[2];
  gStub.decodeReturn = 1;
  gStub.decodeW = gStub.decodeH = 1;
  gStub.decodePixels = {255, 255, 255, 255};
  OsmHost host = makeHost();
  OsmMod mod{};
  mod.size = sizeof(OsmMod);
  if (!osm_mod_entry(&host, &mod) || !mod.start()) return 1;
  const auto text = [](const std::string& t) { printf("\"%s\"", t.c_str()); };
  int draws = 0; // at 120 a second, which divides into frames of 24 and of 30
  for (int i = 3; i < argc; ++i) {
    const std::string word = argv[i];
    const std::string key = word.substr(0, word.find('='));
    const double value = word.find('=') == std::string::npos ? 0.0 : atof(word.c_str() + word.find('=') + 1);
    if (key == "on") gStub.on = value != 0.0 ? uint32_t(OSM_POWER_PLANT) : 0u;
    else if (key == "gear") gStub.on = (gStub.on & ~uint32_t(OSM_LANDED)) | (value != 0.0 ? uint32_t(OSM_LANDED) : 0u);
    else if (key == "alert") gStub.alert = static_cast<uint32_t>(value);
    else if (key == "ready") gStub.archetypeState = static_cast<uint32_t>(value);
    else if (key == "to") {
      for (; draws <= value * 120.0 + 1e-6; ++draws) {
        gStub.drawn.clear();
        mod.ship_draw(1, draws / 120.0);
      }
    } else if (key == "show") {
      printf("{\"hidden\":%s,\"pace\":%u,\"meshes\":%u,", gStub.isHidden ? "true" : "false", gStub.pace, static_cast<unsigned>(gStub.drawn.size()));
      printList("log", gStub.log, text);
      printf(",");
      printList("archetypes", gStub.archetypes, text);
      printf(",");
      printList("clips", gStub.clips, text);
      printf(",");
      printList("actors", gStub.actors, [](const OsmActorInstance& a) {
        printf("{\"archetype\":%u,\"a\":%u,\"b\":%u,\"phaseA\":%.7f,\"phaseB\":%.7f,\"blend\":%.5f,\"flags\":%u,\"light\":%g,\"xform\":[",
               a.archetype, a.clip_a, a.clip_b, a.phase_a, a.phase_b, a.blend, a.flags, a.light[0]);
        for (int k = 0; k < 12; ++k) printf(k ? ",%.6f" : "%.6f", a.xform[k]);
        printf("]}");
      });
      printf("}\n");
    }
  }
  mod.stop();
  return gStub.actors.empty() ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
  if (argc > 2) return play(argc, argv);
  // Verify pivot c, lo, hi against sample OSMM AABB x=[2,6], y=[0,0], z=[0,2].
  // Note: rotation is around X axis, so test lo/hi along X as well as Y/Z center.
  const float pCenter[3] = {4.0f, 0.0f, 1.0f};
  const float pLo[3] = {2.0f, 0.0f, 1.0f};
  const float pHi[3] = {6.0f, 0.0f, 1.0f};
  runPivotCase("c", pCenter);
  runPivotCase("lo", pLo);
  runPivotCase("hi", pHi);

  testTextures();
  testHyphenatedRigIdRejected();

  // Also test non-X motion axis pivot (e.g. Z) with lo/hi.
  gStub = StubState{};
  gStub.tagGroup = "#osm1-model-scifi-door_z";
  gStub.meshBytes = makeSampleOsmm();
  gStub.modelsJson =
      "{\"rigs\":[{\"id\":\"door_z\",\"nodes\":[{\"name\":\"arm\",\"mesh\":\"bar.osmm\",\"pivot\":\"hi\","
      "\"motion\":{\"kind\":\"spin\",\"axis\":\"z\",\"speed\":90}}]}]}";
  OsmHost host = makeHost();
  OsmMod mod{};
  mod.size = sizeof(OsmMod);
  assert(osm_mod_entry(&host, &mod) == 1);
  assert(mod.start() == 1);
  mod.ship_draw(1, 0.0);
  for (int i = 1; i <= 20; ++i) {
    gStub.drawn.clear();
    mod.ship_draw(1, i * 0.05);
  }
  assert(gStub.drawn.size() == 1);
  const float pHiZ[3] = {4.0f, 0.0f, 2.0f};
  float out[3] = {};
  transformPoint(gStub.drawn[0].mat, pHiZ, out);
  assertNear(out[0], pHiZ[0], 1e-3f, "hi-Z pivot X stationary");
  assertNear(out[1], pHiZ[1], 1e-3f, "hi-Z pivot Y stationary");
  assertNear(out[2], pHiZ[2], 1e-3f, "hi-Z pivot Z stationary");
  mod.stop();

  printf("test_part_fx: all tests passed\n");
  return 0;
}
#endif // PART_FX_TEST

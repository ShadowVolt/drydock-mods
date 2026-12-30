// SPDX-License-Identifier: MIT
// Ship computer announcer and configurable alert klaxons (API 1.1).
// Features a priority queue (incoming missile > hull critical > shields down >
// system lost > alert change > power/fuel/life support > routine), per-event
// cooldowns, stale-event dropping, live data-only klaxon/voice pack swapping,
// regular stock-alert mute refreshing (<1 s), and silent-with-klaxons fallback
// when no voice clips are bundled.
#define OSM_MAIN
#define OSM_HAS_SHIP_DRAW
#include "osm.h"

#include "words.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr int kMaxShips = 8;
constexpr int kMaxQueue = 16;
constexpr int kMaxPacks = 16;
constexpr int kMaxVariants = 8;
constexpr int kMaxLoadedVariants = 4;
constexpr uint32_t kPackStride = 64;
constexpr uint32_t kMaxJsonBytes = 65536;
constexpr uint32_t kHandledAlertMask = OSM_ALERT_RED | OSM_ALERT_YELLOW | OSM_ALERT_GREEN;
constexpr double kMuteRefreshSec = 0.4; // strictly below the 1.0 s host auto-clear
constexpr double kRedPulseSec = 2.2;
constexpr double kYellowPulseSec = 3.0;
constexpr double kOptionPollSec = 1.0;

enum RedMode { RED_OFF = 0, RED_SINGLE = 1, RED_PULSE = 2, RED_LOOP = 3 };
enum YellowMode { YELLOW_OFF = 0, YELLOW_CHIME = 1, YELLOW_PULSE = 2 };

// Canonical voice clip slot indices.
enum VoiceId {
  V_NONE = -1,
  V_ALERT_RED = 0,
  V_ALERT_YELLOW,
  V_ALERT_GREEN,
  V_MISSILE,
  V_SHIELDS_HALF,
  V_SHIELDS_LOW,
  V_SHIELDS_DOWN,
  V_HULL_75,
  V_HULL_50,
  V_HULL_25,
  V_HULL_10,
  V_SYS_DAMAGED,
  V_SYS_LOST,
  V_POWER_LOW,
  V_FUEL_LOW,
  V_LIFE_LOW,
  V_FTL_CHARGING,
  V_FTL_READY,
  V_FTL_ENGAGED,
  V_COUNT
};

// Canonical klaxon clip slot indices.
enum KlaxonId {
  K_RED = 0,
  K_YELLOW,
  K_CHIME,
  K_GREEN,
  K_MISSILE,
  K_COUNT
};

// Priority bands (higher interrupts lower).
enum Priority {
  PRIO_ROUTINE = 20,
  PRIO_RESOURCE = 30,
  PRIO_ALERT = 40,
  PRIO_SYS_LOST = 45,
  PRIO_SHIELDS_DOWN = 50,
  PRIO_HULL_CRIT = 60,
  PRIO_MISSILE = 70
};

struct VoiceMeta {
  const char* key;
  int priority;
  double cooldown;
  double maxAge;
  double estDuration;
};

constexpr VoiceMeta kVoiceMeta[V_COUNT] = {
    {words::kVoiceAlertRed, PRIO_ALERT, 2.0, 5.0, 1.8},
    {words::kVoiceAlertYellow, PRIO_ALERT, 2.0, 5.0, 1.8},
    {words::kVoiceAlertGreen, PRIO_ALERT, 2.0, 5.0, 1.6},
    {words::kVoiceMissile, PRIO_MISSILE, 4.0, 4.0, 1.8},
    {words::kVoiceShieldsHalf, PRIO_ROUTINE, 10.0, 8.0, 1.8},
    {words::kVoiceShieldsLow, PRIO_ROUTINE, 8.0, 8.0, 1.8},
    {words::kVoiceShieldsDown, PRIO_SHIELDS_DOWN, 5.0, 8.0, 2.0},
    {words::kVoiceHull75, PRIO_ROUTINE, 12.0, 10.0, 1.8},
    {words::kVoiceHull50, PRIO_ROUTINE, 10.0, 10.0, 1.8},
    {words::kVoiceHull25, PRIO_HULL_CRIT, 6.0, 10.0, 2.0},
    {words::kVoiceHull10, PRIO_HULL_CRIT, 6.0, 10.0, 2.2},
    {words::kVoiceSysDamaged, PRIO_ROUTINE, 8.0, 6.0, 1.8},
    {words::kVoiceSysLost, PRIO_SYS_LOST, 5.0, 10.0, 2.0},
    {words::kVoicePowerLow, PRIO_RESOURCE, 15.0, 12.0, 1.8},
    {words::kVoiceFuelLow, PRIO_RESOURCE, 15.0, 12.0, 1.8},
    {words::kVoiceLifeLow, PRIO_RESOURCE, 15.0, 12.0, 2.0},
    {words::kVoiceFtlCharging, PRIO_ROUTINE, 8.0, 6.0, 1.8},
    {words::kVoiceFtlReady, PRIO_ROUTINE, 8.0, 6.0, 1.8},
    {words::kVoiceFtlEngaged, PRIO_ROUTINE, 8.0, 6.0, 1.8},
};

struct KlaxonSpec {
  const char* key;
  const char* fallbackFile;
};

constexpr KlaxonSpec kKlaxonSpecs[K_COUNT] = {
    {words::kKlaxonRed, "klaxon_red.ogg"},
    {words::kKlaxonYellow, "klaxon_yellow.ogg"},
    {words::kKlaxonChime, "klaxon_chime.ogg"},
    {words::kAlertGreen, "alert_green.ogg"},
    {words::kMissileIncoming, "missile_incoming.ogg"},
};

struct Options {
  bool voiceOn = true;
  float voiceVol = 0.8f;
  int redMode = RED_LOOP;
  int yellowMode = YELLOW_CHIME;
  float klaxonVol = 0.7f;
  char klaxonPack[64] = "default";
  char voicePack[64] = "default";
};

struct QueueItem {
  bool used = false;
  int voiceId = V_NONE;
  int priority = 0;
  double queuedAt = 0.0;
  double maxAge = 5.0;
};

struct ShipState {
  OsmShip ship = 0;
  bool seenAlert = false;
  uint32_t alert = OSM_GREEN;
  bool seenFtl = false;
  uint32_t ftlState = OSM_FTL_OFF;
  bool seenShieldsHalf = false;
  double lastMuteAt = -1e9;
  double lastKlaxonAt = -1e9;
  uint32_t klaxonVoice = 0;
  uint32_t activeVoice = 0;
  int activeVoiceId = V_NONE;
  int activePriority = 0;
  double activeUntil = -1e9;
  double lastPlayed[V_COUNT] = {};
  QueueItem queue[kMaxQueue] = {};
};

Options gOpt;
ShipState gShips[kMaxShips];
OsmSound gKlaxons[K_COUNT] = {};
OsmSound gVoices[V_COUNT][kMaxLoadedVariants] = {};
int gVoiceCounts[V_COUNT] = {};
int gLastVariant[V_COUNT] = {};
uint32_t gRngState = 0x9E3779B9u;
char gLoadedKlaxonPack[64] = {};
char gLoadedVoicePack[64] = {};
double gNow = 0.0;
double gLastOptionPoll = -1e9;
bool gAnyVoiceLoaded = false;

// Returns true when `ship` is boarded (falls back to true on older 1.0/1.1 hosts without ship_aboard).
bool isShipAboard(OsmShip ship) {
#if defined(__wasm__)
  return osm_ship_aboard(ship) != 0;
#else
  if (osm_host && osm_host->size >= offsetof(OsmHost, ship_aboard) + sizeof(osm_host->ship_aboard) && osm_host->ship_aboard)
    return osm_host->ship_aboard(osm_host->self, ship) != 0;
  return true;
#endif
}

// Returns 1 if `voice` is playing, 0 if finished, or -1 if the host does not report playback state.
int querySoundPlaying(uint32_t voice) {
  if (!voice) return 0;
#if defined(__wasm__)
  return osm_sound_playing(voice) ? 1 : 0;
#else
  if (osm_host && osm_host->size >= offsetof(OsmHost, sound_playing) + sizeof(osm_host->sound_playing) && osm_host->sound_playing)
    return osm_host->sound_playing(osm_host->self, voice) ? 1 : 0;
  return -1;
#endif
}

uint32_t nextRng() {
  uint32_t x = gRngState ? gRngState : 0x9E3779B9u;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  gRngState = x;
  return x;
}

void copyStr(char* dst, size_t dstSize, const char* src) {
  if (!dstSize) return;
  if (!src) {
    dst[0] = '\0';
    return;
  }
  size_t len = strlen(src);
  if (len >= dstSize) len = dstSize - 1;
  memcpy(dst, src, len);
  dst[len] = '\0';
}

float parsePercentOption(const char* id, float fallback) {
  char buf[32] = {};
  if (!osm_option(id, buf, sizeof(buf)) || !buf[0]) return fallback;
  char* end = nullptr;
  long v = strtol(buf, &end, 10);
  if (end == buf) return fallback;
  if (v < 0) v = 0;
  if (v > 100) v = 100;
  return static_cast<float>(v) * 0.01f;
}

void readOptions(Options& out) {
  char buf[64] = {};
  out.voiceOn = true;
  if (osm_option(words::kOptVoice, buf, sizeof(buf)) && strcmp(buf, "off") == 0) out.voiceOn = false;

  out.voiceVol = parsePercentOption(words::kOptVoiceVol, 0.8f);
  out.klaxonVol = parsePercentOption(words::kOptKlaxonVol, 0.7f);

  out.redMode = RED_LOOP;
  if (osm_option(words::kOptRedKlaxon, buf, sizeof(buf))) {
    if (strcmp(buf, "off") == 0) out.redMode = RED_OFF;
    else if (strcmp(buf, "single") == 0) out.redMode = RED_SINGLE;
    else if (strcmp(buf, "pulse") == 0) out.redMode = RED_PULSE;
    else if (strcmp(buf, "loop") == 0) out.redMode = RED_LOOP;
  }

  out.yellowMode = YELLOW_CHIME;
  if (osm_option(words::kOptYellowKlaxon, buf, sizeof(buf))) {
    if (strcmp(buf, "off") == 0) out.yellowMode = YELLOW_OFF;
    else if (strcmp(buf, "chime") == 0) out.yellowMode = YELLOW_CHIME;
    else if (strcmp(buf, "pulse") == 0) out.yellowMode = YELLOW_PULSE;
  }

  copyStr(out.klaxonPack, sizeof(out.klaxonPack), "default");
  if (osm_option(words::kOptKlaxonPack, buf, sizeof(buf)) && buf[0]) {
    copyStr(out.klaxonPack, sizeof(out.klaxonPack), buf);
  }

  copyStr(out.voicePack, sizeof(out.voicePack), "default");
  if (osm_option(words::kOptVoicePack, buf, sizeof(buf)) && buf[0]) {
    copyStr(out.voicePack, sizeof(out.voicePack), buf);
  }
}

// Minimal safe JSON extractor for "<key>": ["clip1.wav", "clip2.ogg", ...]
int jsonReadClipList(const char* json, uint32_t len, const char* key, char outFiles[][112], int maxOut) {
  if (!json || !key || !outFiles || maxOut <= 0) return 0;
  char needle[96];
  int nlen = snprintf(needle, sizeof(needle), "\"%s\"", key);
  if (nlen <= 0 || static_cast<size_t>(nlen) >= sizeof(needle)) return 0;

  const char* p = json;
  const char* end = json + len;
  while (p < end) {
    const char* hit = strstr(p, needle);
    if (!hit || hit >= end) return 0;
    const char* q = hit + nlen;
    while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) ++q;
    if (q >= end || *q != ':') {
      p = hit + nlen;
      continue;
    }
    ++q;
    while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) ++q;
    if (q >= end || *q != '[') return 0;
    ++q;

    int found = 0;
    while (q < end && found < maxOut) {
      while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) ++q;
      if (q >= end || *q == ']') break;
      if (*q != '"') return found;
      ++q;
      size_t i = 0;
      char tmp[112] = {};
      bool bad = false;
      while (q < end && *q != '"') {
        if (*q == '\\' || *q == '/' || *q == '\0' || i + 1 >= sizeof(tmp)) {
          bad = true;
          break;
        }
        tmp[i++] = *q++;
      }
      if (bad || q >= end || *q != '"') break;
      ++q;
      if (i > 0 && strstr(tmp, "..") == nullptr) {
        copyStr(outFiles[found], sizeof(outFiles[found]), tmp);
        ++found;
      }
      while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) ++q;
      if (q < end && *q == ',') {
        ++q;
        continue;
      }
      break;
    }
    return found;
  }
  return 0;
}

void freeKlaxons() {
  for (int i = 0; i < K_COUNT; ++i) {
    if (gKlaxons[i]) {
      osm_sound_free(gKlaxons[i]);
      gKlaxons[i] = 0;
    }
  }
}

void freeVoices() {
  for (int i = 0; i < V_COUNT; ++i) {
    for (int v = 0; v < kMaxLoadedVariants; ++v) {
      if (gVoices[i][v]) {
        osm_sound_free(gVoices[i][v]);
        gVoices[i][v] = 0;
      }
    }
    gVoiceCounts[i] = 0;
    gLastVariant[i] = -1;
  }
  gAnyVoiceLoaded = false;
}

OsmSound pickVoiceClip(int voiceId) {
  if (voiceId < 0 || voiceId >= V_COUNT) return 0;
  int count = gVoiceCounts[voiceId];
  if (count <= 0) return 0;
  if (count == 1) {
    gLastVariant[voiceId] = 0;
    return gVoices[voiceId][0];
  }
  int pick = static_cast<int>(nextRng() % static_cast<uint32_t>(count));
  if (pick == gLastVariant[voiceId]) pick = (pick + 1) % count;
  gLastVariant[voiceId] = pick;
  return gVoices[voiceId][pick];
}

void resolveKlaxonPack(const char* requested, char* outPack, size_t outSize) {
  outPack[0] = '\0';
  char packs[kMaxPacks * kPackStride] = {};
  uint32_t count = osm_pack_list(words::kPackTypeKlaxon, packs, kPackStride, kMaxPacks);
  if (count > kMaxPacks) count = kMaxPacks;

  if (requested && requested[0] && strcmp(requested, "default") != 0 && strcmp(requested, "auto") != 0) {
    copyStr(outPack, outSize, requested);
    return;
  }
  if (requested && strcmp(requested, "auto") == 0 && count > 0) {
    // Prefer a non-default installed klaxon pack if present.
    for (uint32_t i = 0; i < count; ++i) {
      const char* id = packs + i * kPackStride;
      if (id[0] && strcmp(id, words::kDefaultPack) != 0) {
        copyStr(outPack, outSize, id);
        return;
      }
    }
    if (packs[0]) {
      copyStr(outPack, outSize, packs);
      return;
    }
  }
  // Default: use bundled "announcer" pack, or fall back to first installed klaxon pack.
  if (count > 0) {
    for (uint32_t i = 0; i < count; ++i) {
      const char* id = packs + i * kPackStride;
      if (strcmp(id, words::kDefaultPack) == 0) {
        copyStr(outPack, outSize, id);
        return;
      }
    }
    if (packs[0]) {
      copyStr(outPack, outSize, packs);
      return;
    }
  }
  copyStr(outPack, outSize, words::kDefaultPack);
}

void loadKlaxonPack(const char* packId) {
  freeKlaxons();
  copyStr(gLoadedKlaxonPack, sizeof(gLoadedKlaxonPack), packId);

  static uint8_t jsonBuf[kMaxJsonBytes + 1];
  const char* readPack = packId;
  uint32_t n = osm_pack_file(readPack, words::kKlaxonFile, jsonBuf, kMaxJsonBytes);
  if ((n == 0 || n > kMaxJsonBytes) && strcmp(packId, words::kDefaultPack) == 0) {
    readPack = "";
    n = osm_pack_file(readPack, words::kKlaxonFile, jsonBuf, kMaxJsonBytes);
  }
  bool haveJson = (n > 0 && n <= kMaxJsonBytes);
  if (haveJson) jsonBuf[n] = '\0';

  for (int i = 0; i < K_COUNT; ++i) {
    char files[kMaxVariants][112] = {};
    int count = haveJson ? jsonReadClipList(reinterpret_cast<const char*>(jsonBuf), n, kKlaxonSpecs[i].key, files, kMaxVariants) : 0;
    const char* file = count > 0 ? files[0] : kKlaxonSpecs[i].fallbackFile;
    gKlaxons[i] = osm_sound_load(readPack, file, OSM_AUDIO_KLAXON);
    if (!gKlaxons[i] && strcmp(readPack, words::kDefaultPack) == 0) {
      gKlaxons[i] = osm_sound_load("", file, OSM_AUDIO_KLAXON);
    }
  }
}

void resolveVoicePack(const char* requested, char* outPack, size_t outSize) {
  outPack[0] = '\0';
  char packs[kMaxPacks * kPackStride] = {};
  uint32_t count = osm_pack_list(words::kPackTypeVoice, packs, kPackStride, kMaxPacks);
  if (count > kMaxPacks) count = kMaxPacks;

  if (requested && requested[0] && strcmp(requested, "default") != 0 && strcmp(requested, "auto") != 0) {
    copyStr(outPack, outSize, requested);
    return;
  }
  if (requested && strcmp(requested, "auto") == 0 && count > 0) {
    for (uint32_t i = 0; i < count; ++i) {
      const char* id = packs + i * kPackStride;
      if (id[0] && strcmp(id, words::kDefaultVoicePack) != 0) {
        copyStr(outPack, outSize, id);
        return;
      }
    }
    if (packs[0]) {
      copyStr(outPack, outSize, packs);
      return;
    }
  }
  // Default: prefer voice-default, then first installed voice pack, then own folder.
  for (uint32_t i = 0; i < count; ++i) {
    const char* id = packs + i * kPackStride;
    if (strcmp(id, words::kDefaultVoicePack) == 0) {
      copyStr(outPack, outSize, id);
      return;
    }
  }
  if (count > 0 && packs[0]) {
    copyStr(outPack, outSize, packs);
    return;
  }
  copyStr(outPack, outSize, words::kDefaultVoicePack);
}

void loadVoicePack(const char* requested) {
  freeVoices();
  char packId[64] = {};
  resolveVoicePack(requested, packId, sizeof(packId));
  copyStr(gLoadedVoicePack, sizeof(gLoadedVoicePack), packId);

  static uint8_t jsonBuf[kMaxJsonBytes + 1];
  const char* readPack = packId;
  uint32_t n = osm_pack_file(readPack, words::kVoiceFile, jsonBuf, kMaxJsonBytes);
  if (n == 0 || n > kMaxJsonBytes) {
    readPack = "";
    n = osm_pack_file(readPack, words::kVoiceFile, jsonBuf, kMaxJsonBytes);
  }
  if (n == 0 || n > kMaxJsonBytes) {
    osm_log(words::kNoVoiceFallback);
    return;
  }
  jsonBuf[n] = '\0';

  for (int i = 0; i < V_COUNT; ++i) {
    char files[kMaxVariants][112] = {};
    int found = jsonReadClipList(reinterpret_cast<const char*>(jsonBuf), n, kVoiceMeta[i].key, files, kMaxVariants);
    int loaded = 0;
    for (int j = 0; j < found && loaded < kMaxLoadedVariants; ++j) {
      OsmSound snd = osm_sound_load(readPack, files[j], OSM_AUDIO_VOICE);
      if (snd) {
        gVoices[i][loaded++] = snd;
        gAnyVoiceLoaded = true;
      }
    }
    gVoiceCounts[i] = loaded;
  }
  if (!gAnyVoiceLoaded) osm_log(words::kNoVoiceFallback);
}

void stopShipKlaxon(ShipState& s) {
  if (s.klaxonVoice) {
    osm_sound_stop(s.klaxonVoice);
    s.klaxonVoice = 0;
  }
}

void stopShipVoice(ShipState& s) {
  if (s.activeVoice) {
    osm_sound_stop(s.activeVoice);
    s.activeVoice = 0;
  }
  s.activeVoiceId = V_NONE;
  s.activePriority = 0;
  s.activeUntil = -1e9;
}

static const ShipState kEmptyShip{};

void resetShip(ShipState& s) {
  stopShipKlaxon(s);
  stopShipVoice(s);
  if (s.ship) osm_audio_mute_stock_alert(s.ship, 0);
  s = kEmptyShip;
  for (int i = 0; i < V_COUNT; ++i) s.lastPlayed[i] = -1e9;
  s.lastMuteAt = -1e9;
  s.lastKlaxonAt = -1e9;
  s.activeUntil = -1e9;
}

ShipState* findOrAddShip(OsmShip ship) {
  if (!ship) return nullptr;
  for (int i = 0; i < kMaxShips; ++i) {
    if (gShips[i].ship == ship) return &gShips[i];
  }
  for (int i = 0; i < kMaxShips; ++i) {
    if (!gShips[i].ship) {
      gShips[i] = kEmptyShip;
      gShips[i].ship = ship;
      for (int v = 0; v < V_COUNT; ++v) gShips[i].lastPlayed[v] = -1e9;
      gShips[i].lastMuteAt = -1e9;
      gShips[i].lastKlaxonAt = -1e9;
      gShips[i].activeUntil = -1e9;
      return &gShips[i];
    }
  }
  return nullptr;
}

void refreshMute(ShipState& s, double now) {
  if (now - s.lastMuteAt >= kMuteRefreshSec) {
    osm_audio_mute_stock_alert(s.ship, kHandledAlertMask);
    s.lastMuteAt = now;
  }
}

void dropStale(ShipState& s, double now) {
  for (int i = 0; i < kMaxQueue; ++i) {
    if (s.queue[i].used && (now - s.queue[i].queuedAt > s.queue[i].maxAge)) {
      s.queue[i].used = false;
    }
  }
}

void startKlaxonSound(ShipState& s, int klaxonId, uint32_t loop, double now) {
  if (klaxonId < 0 || klaxonId >= K_COUNT) return;
  if (gOpt.klaxonVol <= 0.001f || !gKlaxons[klaxonId]) return;
  stopShipKlaxon(s);
  s.klaxonVoice = osm_sound_play(gKlaxons[klaxonId], s.ship, nullptr, gOpt.klaxonVol, 1.0f, loop);
  s.lastKlaxonAt = now;
}

void enqueueVoice(ShipState& s, int voiceId, double now) {
  if (voiceId < 0 || voiceId >= V_COUNT) return;
  if (!gOpt.voiceOn || gOpt.voiceVol <= 0.001f || gVoiceCounts[voiceId] <= 0) return;

  const VoiceMeta& meta = kVoiceMeta[voiceId];
  // Per-event cooldown check.
  if (now - s.lastPlayed[voiceId] < meta.cooldown) return;

  dropStale(s, now);

  // Deduplicate if already queued.
  for (int i = 0; i < kMaxQueue; ++i) {
    if (s.queue[i].used && s.queue[i].voiceId == voiceId) {
      s.queue[i].queuedAt = now;
      s.queue[i].priority = meta.priority;
      s.queue[i].maxAge = meta.maxAge;
      return;
    }
  }

  // Find empty slot or evict lowest-priority item if strictly lower.
  int slot = -1;
  int lowestIdx = -1;
  int lowestPrio = meta.priority;
  double oldestTime = now;
  for (int i = 0; i < kMaxQueue; ++i) {
    if (!s.queue[i].used) {
      slot = i;
      break;
    }
    if (s.queue[i].priority < lowestPrio ||
        (s.queue[i].priority == lowestPrio && s.queue[i].queuedAt < oldestTime)) {
      lowestPrio = s.queue[i].priority;
      oldestTime = s.queue[i].queuedAt;
      lowestIdx = i;
    }
  }
  if (slot < 0) slot = lowestIdx;
  if (slot < 0) return;

  s.queue[slot].used = true;
  s.queue[slot].voiceId = voiceId;
  s.queue[slot].priority = meta.priority;
  s.queue[slot].queuedAt = now;
  s.queue[slot].maxAge = meta.maxAge;
}

void pumpVoiceQueue(ShipState& s, double now) {
  dropStale(s, now);

  if (s.activeVoice) {
    const int playing = querySoundPlaying(s.activeVoice);
    if (playing == 0 || (playing < 0 && now >= s.activeUntil)) {
      s.activeVoice = 0;
      s.activeVoiceId = V_NONE;
      s.activePriority = 0;
    }
  }

  int bestIdx = -1;
  int bestPrio = -1;
  double bestTime = 1e30;
  for (int i = 0; i < kMaxQueue; ++i) {
    if (!s.queue[i].used) continue;
    if (s.queue[i].priority > bestPrio ||
        (s.queue[i].priority == bestPrio && s.queue[i].queuedAt < bestTime)) {
      bestPrio = s.queue[i].priority;
      bestTime = s.queue[i].queuedAt;
      bestIdx = i;
    }
  }
  if (bestIdx < 0) return;

  // Interrupt currently playing clip only if the queued event is strictly higher priority.
  if (s.activeVoice && bestPrio <= s.activePriority) return;

  QueueItem item = s.queue[bestIdx];
  s.queue[bestIdx].used = false;
  if (!gOpt.voiceOn || gOpt.voiceVol <= 0.001f || gVoiceCounts[item.voiceId] <= 0) return;

  const VoiceMeta& meta = kVoiceMeta[item.voiceId];
  if (now - s.lastPlayed[item.voiceId] < meta.cooldown) return;

  OsmSound clip = pickVoiceClip(item.voiceId);
  if (!clip) return;
  if (s.activeVoice) stopShipVoice(s);
  uint32_t voice = osm_sound_play(clip, s.ship, nullptr, gOpt.voiceVol, 1.0f, 0);
  if (voice) {
    s.activeVoice = voice;
    s.activeVoiceId = item.voiceId;
    s.activePriority = item.priority;
    s.activeUntil = now + meta.estDuration;
    s.lastPlayed[item.voiceId] = now;
  }
}

void handleAlertTransition(ShipState& s, uint32_t newAlert, bool playTransition, double now) {
  uint32_t prev = s.alert;
  s.seenAlert = true;
  s.alert = newAlert;

  // Always mute every alert level this mod owns (even when set to "off").
  osm_audio_mute_stock_alert(s.ship, kHandledAlertMask);
  s.lastMuteAt = now;

  if (!playTransition) return;

  stopShipKlaxon(s);
  if (newAlert == OSM_RED) {
    if (gOpt.redMode == RED_SINGLE) startKlaxonSound(s, K_RED, 0, now);
    else if (gOpt.redMode == RED_PULSE) startKlaxonSound(s, K_RED, 0, now);
    else if (gOpt.redMode == RED_LOOP) startKlaxonSound(s, K_RED, 1, now);
    enqueueVoice(s, V_ALERT_RED, now);
  } else if (newAlert == OSM_YELLOW) {
    if (gOpt.yellowMode == YELLOW_CHIME) startKlaxonSound(s, K_CHIME, 0, now);
    else if (gOpt.yellowMode == YELLOW_PULSE) startKlaxonSound(s, K_YELLOW, 0, now);
    enqueueVoice(s, V_ALERT_YELLOW, now);
  } else if (newAlert == OSM_GREEN && prev != OSM_GREEN) {
    startKlaxonSound(s, K_GREEN, 0, now);
    enqueueVoice(s, V_ALERT_GREEN, now);
  }
}

void tickKlaxonLoop(ShipState& s, double now) {
  if (s.klaxonVoice && querySoundPlaying(s.klaxonVoice) == 0) {
    s.klaxonVoice = 0;
  }
  if (s.alert == OSM_RED && gOpt.redMode == RED_PULSE) {
    if (now - s.lastKlaxonAt >= kRedPulseSec) startKlaxonSound(s, K_RED, 0, now);
  } else if (s.alert == OSM_YELLOW && gOpt.yellowMode == YELLOW_PULSE) {
    if (now - s.lastKlaxonAt >= kYellowPulseSec) startKlaxonSound(s, K_YELLOW, 0, now);
  } else if (s.alert == OSM_RED && gOpt.redMode == RED_LOOP) {
    if (!s.klaxonVoice && gOpt.klaxonVol > 0.001f && gKlaxons[K_RED]) {
      startKlaxonSound(s, K_RED, 1, now);
    }
  } else if (s.alert == OSM_RED && gOpt.redMode == RED_OFF) {
    stopShipKlaxon(s);
  } else if (s.alert == OSM_YELLOW && gOpt.yellowMode == YELLOW_OFF) {
    stopShipKlaxon(s);
  }
}

void pollOptionsIfDue(double now) {
  if (now - gLastOptionPoll < kOptionPollSec) return;
  gLastOptionPoll = now;

  Options next;
  readOptions(next);
  bool packChanged = strcmp(next.klaxonPack, gOpt.klaxonPack) != 0;
  bool voicePackChanged = strcmp(next.voicePack, gOpt.voicePack) != 0;
  bool klaxonOff = (next.redMode == RED_OFF && gOpt.redMode != RED_OFF) ||
                   (next.yellowMode == YELLOW_OFF && gOpt.yellowMode != YELLOW_OFF);
  gOpt = next;

  if (packChanged) {
    char resolved[64] = {};
    resolveKlaxonPack(gOpt.klaxonPack, resolved, sizeof(resolved));
    if (strcmp(resolved, gLoadedKlaxonPack) != 0) {
      for (int i = 0; i < kMaxShips; ++i) {
        if (gShips[i].ship) stopShipKlaxon(gShips[i]);
      }
      loadKlaxonPack(resolved);
    }
  }
  if (voicePackChanged) {
    char resolvedVoice[64] = {};
    resolveVoicePack(gOpt.voicePack, resolvedVoice, sizeof(resolvedVoice));
    if (strcmp(resolvedVoice, gLoadedVoicePack) != 0) {
      for (int i = 0; i < kMaxShips; ++i) {
        if (gShips[i].ship) stopShipVoice(gShips[i]);
      }
      loadVoicePack(gOpt.voicePack);
    }
  }
  if (klaxonOff) {
    for (int i = 0; i < kMaxShips; ++i) {
      if (!gShips[i].ship) continue;
      if ((gShips[i].alert == OSM_RED && gOpt.redMode == RED_OFF) ||
          (gShips[i].alert == OSM_YELLOW && gOpt.yellowMode == YELLOW_OFF)) {
        stopShipKlaxon(gShips[i]);
      }
    }
  }
  if (!gOpt.voiceOn) {
    for (int i = 0; i < kMaxShips; ++i) {
      if (gShips[i].ship) stopShipVoice(gShips[i]);
    }
  }
}

} // namespace

OSM_NO_DISPLAYS

int osm_mod_start(void) {
  readOptions(gOpt);
  gNow = 0.0;
  gLastOptionPoll = 0.0;
  for (int i = 0; i < kMaxShips; ++i) gShips[i] = kEmptyShip;

  char resolved[64] = {};
  resolveKlaxonPack(gOpt.klaxonPack, resolved, sizeof(resolved));
  loadKlaxonPack(resolved);
  loadVoicePack(gOpt.voicePack);
  osm_log(words::kStarted);
  return 1;
}

void osm_mod_stop(void) {
  for (int i = 0; i < kMaxShips; ++i) {
    if (gShips[i].ship) resetShip(gShips[i]);
  }
  freeKlaxons();
  freeVoices();
  osm_log(words::kStopped);
}

void osm_event(OsmShip ship, const OsmEvent* event) {
  if (!ship || !event || !isShipAboard(ship)) return;
  ShipState* s = findOrAddShip(ship);
  if (!s) return;

  refreshMute(*s, gNow);

  switch (event->kind) {
  case OSM_EVENT_ALERT: {
    uint32_t nextAlert = static_cast<uint32_t>(event->value + 0.5f);
    if (nextAlert <= OSM_RED) handleAlertTransition(*s, nextAlert, true, gNow);
    break;
  }
  case OSM_EVENT_MISSILE_INCOMING:
    if (gOpt.klaxonVol > 0.001f && gKlaxons[K_MISSILE]) {
      osm_sound_play(gKlaxons[K_MISSILE], ship, nullptr, gOpt.klaxonVol, 1.0f, 0);
    }
    enqueueVoice(*s, V_MISSILE, gNow);
    break;
  case OSM_EVENT_HULL_THRESHOLD: {
    int pct = static_cast<int>(event->value + 0.5f);
    if (pct <= 10) enqueueVoice(*s, V_HULL_10, gNow);
    else if (pct <= 25) enqueueVoice(*s, V_HULL_25, gNow);
    else if (pct <= 50) enqueueVoice(*s, V_HULL_50, gNow);
    else if (pct <= 75) enqueueVoice(*s, V_HULL_75, gNow);
    break;
  }
  case OSM_EVENT_SIDE_LOW:
    enqueueVoice(*s, V_SHIELDS_LOW, gNow);
    break;
  case OSM_EVENT_SIDE_DOWN:
    enqueueVoice(*s, V_SHIELDS_DOWN, gNow);
    break;
  case OSM_EVENT_SYSTEM_DAMAGED:
    enqueueVoice(*s, V_SYS_DAMAGED, gNow);
    break;
  case OSM_EVENT_SYSTEM_LOST:
    enqueueVoice(*s, V_SYS_LOST, gNow);
    break;
  case OSM_EVENT_SYSTEM_THRESHOLD: {
    int pct = static_cast<int>(event->value + 0.5f);
    if (pct <= 0) enqueueVoice(*s, V_SYS_LOST, gNow);
    else enqueueVoice(*s, V_SYS_DAMAGED, gNow);
    break;
  }
  case OSM_EVENT_POWER_LOW:
    enqueueVoice(*s, V_POWER_LOW, gNow);
    break;
  case OSM_EVENT_FUEL_LOW:
    enqueueVoice(*s, V_FUEL_LOW, gNow);
    break;
  case OSM_EVENT_LIFE_SUPPORT_LOW:
    enqueueVoice(*s, V_LIFE_LOW, gNow);
    break;
  case OSM_EVENT_FTL_ON:
    enqueueVoice(*s, V_FTL_ENGAGED, gNow);
    break;
  default:
    break;
  }

  pumpVoiceQueue(*s, gNow);
}

void osm_ship_draw(OsmShip ship, double seconds) {
  if (!ship) return;
  gNow = seconds;
  pollOptionsIfDue(seconds);

  if (!isShipAboard(ship)) {
    for (int i = 0; i < kMaxShips; ++i) {
      if (gShips[i].ship == ship) {
        resetShip(gShips[i]);
        break;
      }
    }
    return;
  }

  ShipState* s = findOrAddShip(ship);
  if (!s) return;

  // Always refresh stock alert mute well within the 1.0 s auto-clear window.
  refreshMute(*s, seconds);

  OsmShipState st{};
  if (osm_ship_state(ship, &st)) {
    if (st.has & OSM_HAS_ALERT) {
      if (!s->seenAlert) {
        handleAlertTransition(*s, st.alert, st.alert != OSM_GREEN, seconds);
      } else if (st.alert != s->alert) {
        handleAlertTransition(*s, st.alert, true, seconds);
      }
    }
    if (st.has & OSM_HAS_SHIELDS) {
      float sum = 0.0f;
      for (int i = 0; i < 6; ++i) sum += st.shields[i];
      float avg = sum / 6.0f;
      if (avg < 0.5f && !s->seenShieldsHalf && (st.on & OSM_SHIELDS)) {
        s->seenShieldsHalf = true;
        enqueueVoice(*s, V_SHIELDS_HALF, seconds);
      } else if (avg >= 0.6f) {
        s->seenShieldsHalf = false;
      }
    }
    if (st.size >= sizeof(OsmShipState) && (st.has & OSM_HAS_FTL)) {
      if (s->seenFtl && st.ftl_state != s->ftlState) {
        if (st.ftl_state == OSM_FTL_CHARGING) enqueueVoice(*s, V_FTL_CHARGING, seconds);
        else if (st.ftl_state == OSM_FTL_READY) enqueueVoice(*s, V_FTL_READY, seconds);
        else if (st.ftl_state == OSM_FTL_ENGAGED) enqueueVoice(*s, V_FTL_ENGAGED, seconds);
      }
      s->seenFtl = true;
      s->ftlState = st.ftl_state;
    }
  }

  tickKlaxonLoop(*s, seconds);
  pumpVoiceQueue(*s, seconds);
}

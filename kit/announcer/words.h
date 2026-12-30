// SPDX-License-Identifier: MIT
// Every text token and log message of the announcer mod. Plain American English, short.
#pragma once

namespace words {

constexpr const char* kStarted = "announcer started";
constexpr const char* kStopped = "announcer stopped";
constexpr const char* kNoVoiceFallback = "no voice clips found; running klaxons only";
constexpr const char* kDefaultPack = "announcer";
constexpr const char* kDefaultVoicePack = "voice-default";
constexpr const char* kKlaxonFile = "klaxon.json";
constexpr const char* kVoiceFile = "voice.json";
constexpr const char* kPackTypeKlaxon = "klaxon";
constexpr const char* kPackTypeVoice = "voice";

// Option IDs matching mod.json.
constexpr const char* kOptVoice = "voice";
constexpr const char* kOptVoiceVol = "voice-volume";
constexpr const char* kOptVoicePack = "voice-pack";
constexpr const char* kOptRedKlaxon = "red-klaxon";
constexpr const char* kOptYellowKlaxon = "yellow-klaxon";
constexpr const char* kOptKlaxonVol = "klaxon-volume";
constexpr const char* kOptKlaxonPack = "klaxon-pack";

// Canonical klaxon.json keys matching api/klaxon.schema.json.
constexpr const char* kKlaxonRed = "klaxon_red";
constexpr const char* kKlaxonYellow = "klaxon_yellow";
constexpr const char* kKlaxonChime = "klaxon_chime";
constexpr const char* kAlertGreen = "alert_green";
constexpr const char* kMissileIncoming = "missile_incoming";

// Canonical voice.json keys matching api/voice.schema.json.
constexpr const char* kVoiceAlertRed = "alert_red";
constexpr const char* kVoiceAlertYellow = "alert_yellow";
constexpr const char* kVoiceAlertGreen = "alert_green";
constexpr const char* kVoiceMissile = "missile_incoming";
constexpr const char* kVoiceShieldsHalf = "shields_half";
constexpr const char* kVoiceShieldsLow = "shields_low";
constexpr const char* kVoiceShieldsDown = "shields_down";
constexpr const char* kVoiceHull75 = "hull_75";
constexpr const char* kVoiceHull50 = "hull_50";
constexpr const char* kVoiceHull25 = "hull_25";
constexpr const char* kVoiceHull10 = "hull_10";
constexpr const char* kVoiceSysDamaged = "system_damaged";
constexpr const char* kVoiceSysLost = "system_lost";
constexpr const char* kVoicePowerLow = "power_low";
constexpr const char* kVoiceFuelLow = "fuel_low";
constexpr const char* kVoiceLifeLow = "life_support_low";
constexpr const char* kVoiceFtlCharging = "ftl_charging";
constexpr const char* kVoiceFtlReady = "ftl_ready";
constexpr const char* kVoiceFtlEngaged = "ftl_engaged";

} // namespace words

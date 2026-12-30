// SPDX-License-Identifier: MIT
// Every word of the tactical display. Plain American English, short.
#pragma once

namespace tactical_words {

constexpr const char* kTitle = "Tactical";
constexpr const char* kAlerts[3] = {"Green", "Yellow", "Red"};
constexpr const char* kNoData = "No Data";
constexpr const char* kNone = "None";

constexpr const char* kIncomingMissile = "Incoming Missile";
constexpr const char* kIncomingMissiles = "Incoming Missiles";
constexpr const char* kNoThreats = "No Incoming Threats";
constexpr const char* kNoThreatData = "No Threat Data";

constexpr const char* kTargetLock = "Target Lock";
constexpr const char* kNoTargetData = "No Target Data";
constexpr const char* kNoTarget = "No Target Locked";
constexpr const char* kRange = "Range";
constexpr const char* kShields = "Shields";
constexpr const char* kShieldNoData = "No Telemetry";
constexpr const char* kTargetId = "Contact";
constexpr const char* kStances[5] = {"Unknown", "Own", "Friend", "Neutral", "Enemy"};
constexpr const char* kMeters = "m";
constexpr const char* kKilometers = "km";

constexpr const char* kWeapons = "Weapons";
constexpr const char* kNoWeaponData = "No Weapon Data";
constexpr const char* kBays = "Weapon Bays";
constexpr const char* kTurrets = "Turrets";
constexpr const char* kCapacitor = "Capacitor";
constexpr const char* kReady = "Ready";

} // namespace tactical_words

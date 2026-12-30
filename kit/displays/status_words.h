// SPDX-License-Identifier: MIT
// Every word of the status display. Plain American English, short.
#pragma once

namespace status_words {

constexpr const char* kAlerts[3] = {"Green", "Yellow", "Red"}; // by OsmShipState.alert
constexpr const char* kStructure = "Structure";
constexpr const char* kWorstSystem = "Worst System";
constexpr const char* kFuel = "Fuel";
constexpr const char* kCapacitor = "Capacitor";
constexpr const char* kOn = "On";
constexpr const char* kOff = "Off";
constexpr const char* kNone = "None"; // the ship has no such thing
constexpr const char* kLost = "Lost"; // nothing is left of a system
constexpr const char* kDown = "Down";
constexpr const char* kNoShields = "No Shields";

// By OSM_SYSTEM_.
constexpr const char* kSystems[18] = {"", "Controls", "Fuel", "Drive", "Hold", "Quarters", "Launcher", "Life Support", "Power", "Sensors", "Shields", "Surgery", "Transporter", "Turret", "Weapon", "FTL Drive",
    "Capacitor", "Landing Bay"};

} // namespace status_words

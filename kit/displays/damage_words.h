// SPDX-License-Identifier: MIT
// Every word of the damage display. Plain American English, short.
#pragma once

namespace damage_words {

constexpr const char* kLost = "Lost"; // nothing is left of a system
constexpr const char* kOtherSystems = "Other Systems"; // the damaged ones without a known place

// By OSM_SYSTEM_.
constexpr const char* kSystems[18] = {"", "Controls", "Fuel", "Drive", "Hold", "Quarters", "Launcher", "Life Support", "Power", "Sensors", "Shields", "Surgery", "Transporter", "Turret", "Weapon", "FTL Drive",
    "Capacitor", "Landing Bay"};

// By OSM_STATION_: what a damaged console is called.
constexpr const char* kStations[12] = {"", "Command", "Helm", "Navigation", "Sensor Station", "Shield Station", "Fire Control", "Engineer", "Power Relay", "Transporter Station", "Surgery Station", "Turret"};

} // namespace damage_words

// SPDX-License-Identifier: MIT
// Every word of the FTL display. Plain American English, short.
#pragma once

namespace ftl_words {

constexpr const char* kTitle = "FTL Drive";
constexpr const char* kAlerts[3] = {"Green", "Yellow", "Red"};
constexpr const char* kNoData = "No Data";

constexpr const char* kCharge = "Drive Charge";
constexpr const char* kNoFtlDrive = "No FTL Drive";
constexpr const char* kNoFtlData = "No FTL Data";
constexpr const char* kState = "Jump State";
constexpr const char* kFtlStates[5] = {"Off", "Charging", "Ready", "Engaged", "Cooling"};

constexpr const char* kPowerBalance = "Power & Reserves";
constexpr const char* kCapacitor = "Capacitor";
constexpr const char* kPowerNeed = "Power Required";
constexpr const char* kFuel = "Fuel";
constexpr const char* kSufficient = "Sufficient";
constexpr const char* kInsufficient = "Insufficient";
constexpr const char* kUnknown = "Unknown";

constexpr const char* kDestination = "Destination";
constexpr const char* kNoDestination = "No Destination Set";
constexpr const char* kPowerPlant = "Power Plant";
constexpr const char* kDrive = "Sublight";
constexpr const char* kOn = "On";
constexpr const char* kOff = "Off";
constexpr const char* kNone = "None";

} // namespace ftl_words

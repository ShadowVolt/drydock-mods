// SPDX-License-Identifier: MIT
// Every word of the navigation display. Plain American English, short.
#pragma once

namespace nav_words {

constexpr const char* kTitle = "Navigation";
constexpr const char* kAlerts[3] = {"Green", "Yellow", "Red"};
constexpr const char* kNoData = "No Data";

constexpr const char* kAttitude = "Attitude";
constexpr const char* kNoAttitudeData = "No Attitude Data";
constexpr const char* kHeading = "HDG";
constexpr const char* kPitch = "Pitch";
constexpr const char* kRoll = "Roll";

constexpr const char* kSpeed = "Speed";
constexpr const char* kVelocity = "Velocity Vector";
constexpr const char* kNoVelocityData = "No Velocity Data";
constexpr const char* kMps = "m/s";
constexpr const char* kMeters = "m";
constexpr const char* kKilometers = "km";

constexpr const char* kEnvironment = "Environment";
constexpr const char* kAltitude = "Altitude";
constexpr const char* kGravity = "Gravity";
constexpr const char* kNoAltitudeData = "No Altitude Data";
constexpr const char* kAtmosphere = "Atmosphere";
constexpr const char* kVacuum = "Vacuum";
constexpr const char* kLanded = "Landed";
constexpr const char* kAirborne = "Flight";

constexpr const char* kDestination = "FTL Destination";
constexpr const char* kNoDestination = "No Destination Set";
constexpr const char* kNoFtlData = "No FTL Data";
constexpr const char* kFtlStates[5] = {"Off", "Charging", "Ready", "Engaged", "Cooling"};

} // namespace nav_words

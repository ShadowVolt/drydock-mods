// SPDX-License-Identifier: MIT
// The numbers that Drydock's side has too (packages/app/src/shared/mods/limits.ts there): a mod meets the same limits in both.
#pragma once

#include <cstdint>

namespace limits {

constexpr int kDisplaysAShip = 32;          // open at once, the nearest to the viewer first
constexpr uint32_t kSteps = 4000;           // of one panel
constexpr uint32_t kPoints = 20000;         // of one scene, over all its lines, points and meshes; a text or a panel counts for one
constexpr uint32_t kIndices = 120000;       // of one scene's triangles
constexpr uint32_t kPixels = 2048;          // a side of osm_panel_pixels
constexpr uint32_t kTextBytes = 1024;       // of one text or log line; the rest is cut
constexpr int kPanelLongSide = 1024;        // pixels
constexpr double kCopyEvery = 0.1;          // seconds between two copies of a ship
constexpr uint32_t kPace = 10, kMostPace = 60; // draws of a display in a second: from the start, and the most
constexpr uint32_t kTriangles = 2000000;    // of a ship's hull
constexpr double kHullMs = 5;               // on the drawing thread for them, in one picture
constexpr double kForgetAfter = 2.0;        // seconds without being drawn until a ship is gone
constexpr int kContacts = 256;              // of one ship, the nearest first

} // namespace limits

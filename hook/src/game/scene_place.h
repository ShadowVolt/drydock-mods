// SPDX-License-Identifier: MIT
// Where the player is: on which world, and in which ship or building. The game draws a solar system, never a world
// (dasolarsystem.cpp:2968-3056), so everything that is tied to a place starts from the player and goes up.
#pragma once

#include <cstdint>

class Binding;

namespace game {

struct AtomTypes
{
    const void* (*parent)(const void* atom) = nullptr; // DaAtom::Parent
    uintptr_t ship = 0;                                // the tables of virtual functions
    uintptr_t building = 0;
    uintptr_t worlds[3] = {};
    int posLock = 0; // DaAtom's place in its parent: the lock and the 16 numbers, column by column
    int posMatrix = 0;

    void bind(const Binding& game);
    bool isWorld(const void* atom) const;
};

struct ScenePlace
{
    const void* world = nullptr;     // the world the player is on or over, also from inside a ship; null in space
    uint32_t frameKind = 0;          // OSM_FRAME_*: the ship, building or world that the pose is in; 0 when there is none
    const void* frameAtom = nullptr;
    bool hasPose = false;
    double pose[16] = {};            // the player in that frame, column by column, also from a vehicle's seat
};

// The player has to stay alive while this runs: on the drawing thread, inside the game's own drawing of the scene.
ScenePlace placeOf(const AtomTypes& types, const void* player);

} // namespace game

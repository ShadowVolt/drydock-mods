// SPDX-License-Identifier: MIT
#include "scene_place.h"

#include "core/binding.h"
#include "names.h"
#include "osm.h"

#include <QReadLocker>
#include <QReadWriteLock>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace game {

namespace {

constexpr int kMostParents = 16;

uintptr_t tableOf(const void* atom)
{
    uintptr_t t = 0;
    std::memcpy(&t, atom, sizeof t);
    return t;
}

bool readPose(const AtomTypes& types, const void* atom, double out[16])
{
    if (types.posLock <= 0 || types.posMatrix <= 0)
        return false;
    const char* const at = static_cast<const char*>(atom);
    {
        QReadLocker locked(reinterpret_cast<QReadWriteLock*>(const_cast<char*>(at + types.posLock)));
        std::memcpy(out, at + types.posMatrix, 16 * sizeof(double));
    }
    return std::all_of(out, out + 16, [](double v) { return std::isfinite(v); });
}

void multiply(const double a[16], const double b[16], double out[16])
{
    double r[16];
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row)
            r[col * 4 + row] = a[row] * b[col * 4] + a[4 + row] * b[col * 4 + 1] + a[8 + row] * b[col * 4 + 2] + a[12 + row] * b[col * 4 + 3];
    std::memcpy(out, r, sizeof r);
}

} // namespace

void AtomTypes::bind(const Binding& game)
{
    parent = reinterpret_cast<const void* (*)(const void*)>(game.fn(names::kAtomParent));
    ship = game.table(game::kScTable);
    building = game.table(names::kBdTable);
    worlds[0] = game.table(names::kWorldGlobeTable);
    worlds[1] = game.table(names::kWorldRingSectionTable);
    worlds[2] = game.table(names::kWorldSphereTable);
    posLock = game.at().atomPosLock;
    posMatrix = game.at().atomPosMatrix;
}

bool AtomTypes::isWorld(const void* atom) const
{
    if (!atom)
        return false;
    const uintptr_t t = tableOf(atom);
    return t != 0 && (t == worlds[0] || t == worlds[1] || t == worlds[2]);
}

ScenePlace placeOf(const AtomTypes& types, const void* player)
{
    ScenePlace place;
    if (!player || !types.parent)
        return place;
    place.hasPose = readPose(types, player, place.pose);
    const void* atom = player;
    for (int i = 0; i < kMostParents; ++i) {
        atom = types.parent(atom);
        if (!atom)
            break;
        const uintptr_t table = tableOf(atom);
        const bool isWorld = types.isWorld(atom);
        if (!place.frameKind) {
            if (isWorld)
                place.frameKind = OSM_FRAME_WORLD;
            else if (types.ship && table == types.ship)
                place.frameKind = OSM_FRAME_SHIP;
            else if (types.building && table == types.building)
                place.frameKind = OSM_FRAME_BUILDING;
            if (place.frameKind) {
                place.frameAtom = atom;
            } else if (place.hasPose) {
                // A vehicle or a mount: on to the place that it stands in.
                double seat[16];
                place.hasPose = readPose(types, atom, seat);
                if (place.hasPose)
                    multiply(seat, place.pose, place.pose);
            }
        }
        if (isWorld) {
            place.world = atom;
            break;
        }
    }
    if (!place.frameKind)
        place.hasPose = false;
    return place;
}

} // namespace game

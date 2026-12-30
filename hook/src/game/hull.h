// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): the packed form of a part.
//
// The triangles of a ship's hull (osm_ship_triangles). A large ship has several hundred thousand, and the game must not wait for them. So the drawing thread only copies the
// packed form of the hull parts (Part_Hull), limits::kHullMs at the most in one picture and the rest in the next ones; a thread of our own reads the faces out of the copies. Nothing is done for
// a ship whose triangles no mod has asked for. Kept by design, so that sister ships share them, and let go of with the last ship that has it.
#pragma once

#include "osm.h"

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QVector>

#include <cstdint>
#include <functional>
#include <memory>

class Binding;
class DaSc;
class QThread;

namespace ship {

// The triangles of one part, nine floats each, in the ship's frame, counterclockwise seen from outside (the game shows a triangle from where it runs clockwise). It touches nothing of the game.
// False for bytes that aren't a part; then nothing is added.
bool trianglesOfPacked(const QByteArray& packed, QVector<float>* xyz);

class Hulls
{
public:
    Hulls(const Binding& game, std::function<void(const QString&)> log);
    ~Hulls(); // waits for the thread

    // osm_ship_triangles. Any thread. The first call for a ship asks for them, and answers 0 until all of them are there. By part id, and then as the part has them; limits::kTriangles at the most.
    uint32_t triangles(OsmShip ship, uint32_t first, float* xyz, uint32_t most);

    // On the drawing thread, while the game draws this ship.
    void drawn(OsmShip ship, const DaSc* game, uint32_t design);
    void forget(OsmShip ship);

private:
    struct Hull;
    struct Queue;
    const Binding& m_game;
    std::function<void(const QString&)> m_log;
    mutable QMutex m_lock; // m_byShip, m_byDesign, and what of a Hull both threads use
    QHash<OsmShip, uint32_t> m_byShip; // the design; 0 while nobody has asked
    QHash<uint32_t, std::shared_ptr<Hull>> m_byDesign;
    std::shared_ptr<Queue> m_queue;
    std::unique_ptr<QThread> m_thread;
};

} // namespace ship

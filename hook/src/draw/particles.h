// SPDX-License-Identifier: MIT
// Ship-frame camera-facing billboard particles (max 2,048 active per ship).
#pragma once

#include "osm.h"

#include <QHash>
#include <QMutex>
#include <QVector>

#include <cstdint>

namespace draw {

class Particles
{
public:
    static constexpr uint32_t kMaxParticlesPerShip = 2048;

    Particles() = default;
    ~Particles();

    uint32_t emit(OsmShip ship, const OsmParticle* list, uint32_t count);
    void step(double dtSec);
    void render(OsmShip ship, const double pmv[16] = nullptr) const;
    uint32_t activeCount(OsmShip ship) const;
    void clear(OsmShip ship);

private:
    struct LiveParticle
    {
        OsmParticle p = {};
        float age = 0.f;
    };

    mutable QMutex m_lock;
    QHash<OsmShip, QVector<LiveParticle>> m_byShip;
};

} // namespace draw

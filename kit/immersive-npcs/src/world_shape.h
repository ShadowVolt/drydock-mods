// SPDX-License-Identifier: MIT
// Up, altitude and compass on the game's three kinds of world. Everything here works in the game's own
// planet-local feet, so nothing has to be unrolled or moved to another origin as the player travels.
//   globe, gas giant: the center is the origin, altitude = |p| - radius
//   ring section:     a slice of a cylinder around the axis x = 0, z = radius (parallel to y); up points at the axis
// (OpenShoresMain@063e763 src/lib/atom/entities/celestial/daworldglobe.h:261, daworldringsection.h:261, :427)
#pragma once

#include "osm.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace npc {

class WorldShape {
public:
    enum Kind : uint32_t { None = 0, Globe = 1, Ring = 2, GasGiant = 3 };

    WorldShape() = default;
    WorldShape(uint32_t kind, double radius_ft) : m_kind(kind), m_radius(radius_ft) {}

    static WorldShape from(const OsmWorldFrame& wf) {
        const bool known = (wf.world_kind == Globe || wf.world_kind == Ring || wf.world_kind == GasGiant) &&
                           std::isfinite(wf.radius_ft) && wf.radius_ft > 100.0f;
        return known ? WorldShape(wf.world_kind, wf.radius_ft) : WorldShape();
    }

    bool valid() const { return m_kind != None; }
    uint32_t kind() const { return m_kind; }
    double radius() const { return m_radius; }

    void up(const float p[3], float out[3]) const {
        if (m_kind == Ring) {
            const double rz = m_radius - p[2];
            const double h = std::sqrt(static_cast<double>(p[0]) * p[0] + rz * rz);
            if (h > 1.0e-6) {
                out[0] = static_cast<float>(-p[0] / h);
                out[1] = 0.0f;
                out[2] = static_cast<float>(rz / h);
                return;
            }
        } else if (m_kind != None) {
            const double l = length(p);
            if (l > 1.0e-6) {
                for (int a = 0; a < 3; ++a) out[a] = static_cast<float>(p[a] / l);
                return;
            }
        }
        out[0] = out[1] = 0.0f;
        out[2] = 1.0f;
    }

    // Feet above sea level.
    double altitude(const float p[3]) const {
        if (m_kind == Ring) {
            const double rz = m_radius - p[2];
            const double x = p[0];
            // radius - hypot(x, rz), written so that the tiny difference of two huge numbers isn't taken.
            return (2.0 * m_radius * p[2] - static_cast<double>(p[2]) * p[2] - x * x) / (m_radius + std::sqrt(x * x + rz * rz));
        }
        if (m_kind != None) return length(p) - m_radius;
        return p[2];
    }

    // The same spot seen from above, at another altitude.
    void atAltitude(const float p[3], double alt, float out[3]) const {
        float u[3];
        up(p, u);
        const double d = alt - altitude(p);
        for (int a = 0; a < 3; ++a) out[a] = static_cast<float>(p[a] + u[a] * d);
    }

    // Right-handed local compass. Well defined at the poles too, where "north" is taken along +x.
    void compass(const float p[3], float east[3], float north[3], float u[3]) const {
        up(p, u);
        if (m_kind == Ring) {
            east[0] = u[2]; east[1] = 0.0f; east[2] = -u[0];
            north[0] = 0.0f; north[1] = 1.0f; north[2] = 0.0f;
            return;
        }
        if (m_kind == None) {
            east[0] = 1.0f; east[1] = 0.0f; east[2] = 0.0f;
            north[0] = 0.0f; north[1] = 1.0f; north[2] = 0.0f;
            return;
        }
        const float el = std::sqrt(u[0] * u[0] + u[1] * u[1]);
        if (el > 1.0e-4f) {
            east[0] = -u[1] / el; east[1] = u[0] / el; east[2] = 0.0f;
        } else {
            east[0] = 0.0f; east[1] = (u[2] > 0.0f) ? -1.0f : 1.0f; east[2] = 0.0f;
        }
        north[0] = u[1] * east[2] - u[2] * east[1];
        north[1] = u[2] * east[0] - u[0] * east[2];
        north[2] = u[0] * east[1] - u[1] * east[0];
        const float nl = std::sqrt(north[0] * north[0] + north[1] * north[1] + north[2] * north[2]);
        for (int a = 0; a < 3; ++a) north[a] /= (nl > 1.0e-6f ? nl : 1.0f);
    }

private:
    static double length(const float p[3]) {
        return std::sqrt(static_cast<double>(p[0]) * p[0] + static_cast<double>(p[1]) * p[1] +
                         static_cast<double>(p[2]) * p[2]);
    }

    uint32_t m_kind = None;
    double m_radius = 0.0;
};

} // namespace npc

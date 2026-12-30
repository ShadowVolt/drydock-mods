// SPDX-License-Identifier: MIT
// Dynamic mod lights (max 16/ship) and interior room ambient scaling.
#pragma once

#include "osm.h"

#include <QHash>
#include <QMutex>
#include <QString>

#include <array>
#include <cstdint>

namespace draw {

struct CollectedLight
{
    float at[3] = {};
    float dir[3] = {};
    float rgb[3] = {};
    float kL = 0.f;
    float kQ = 0.f;
    float cosInner = -1.f;
    float cosOuter = -1.f;
    bool aboardOnly = false;
};

class Lights
{
public:
    static constexpr uint32_t kMaxLightsPerShip = 16;
    static constexpr uint32_t kMinGlPointLights = 24;
    static constexpr uint32_t kMaxGlPointLights = 80;
    static constexpr double kRoomScaleTimeoutSec = 1.0;

    Lights() = default;

    // AuGLEffects::InitializeGL floor: max(userSetting, 24) capped below MAX_POINT_LIGHTS (80).
    static uint32_t effectiveMaxLights(uint32_t userSetting);

    void set(const QString& modId, OsmShip ship, uint32_t slot, const OsmLight* light);
    void clear(const QString& modId, OsmShip ship, uint32_t slot);
    void roomScale(const QString& modId, OsmShip ship, const QString& roomName, float r, float g, float b, double nowSec);

    uint32_t collectForShip(OsmShip ship, const float eye[3], bool aboard, CollectedLight* out, uint32_t most) const;
    std::array<float, 3> roomMultiplier(OsmShip ship, const QString& roomName, double nowSec) const;
    void forgetShip(OsmShip ship);
    void stopMod(const QString& modId);

private:
    struct ScaleEntry
    {
        float rgb[3] = {1.f, 1.f, 1.f};
        double expiresAt = 0.0;
    };

    mutable QMutex m_lock;
    // modId -> ship -> slot -> CollectedLight
    QHash<QString, QHash<OsmShip, QHash<uint32_t, CollectedLight>>> m_lights;
    // modId -> ship -> roomName -> ScaleEntry
    QHash<QString, QHash<OsmShip, QHash<QString, ScaleEntry>>> m_roomScales;
};

} // namespace draw

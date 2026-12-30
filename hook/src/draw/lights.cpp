// SPDX-License-Identifier: MIT
#include "lights.h"

#include <QMutexLocker>

#include <algorithm>
#include <cmath>
#include <vector>

namespace draw {

uint32_t Lights::effectiveMaxLights(uint32_t userSetting)
{
    return std::min(std::max(userSetting, kMinGlPointLights), kMaxGlPointLights);
}

void Lights::set(const QString& modId, OsmShip ship, uint32_t slot, const OsmLight* light)
{
    if (modId.isEmpty() || !ship || !light || slot >= kMaxLightsPerShip)
        return;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(light->at[i]) || !std::isfinite(light->dir[i]) || !std::isfinite(light->rgb[i]))
            return;
    if (!std::isfinite(light->range_ft))
        return;

    CollectedLight c;
    c.at[0] = light->at[0];
    c.at[1] = light->at[1];
    c.at[2] = light->at[2];
    const float dLen = std::sqrt(light->dir[0] * light->dir[0] + light->dir[1] * light->dir[1] + light->dir[2] * light->dir[2]);
    if (dLen > 1e-6f) {
        c.dir[0] = light->dir[0] / dLen;
        c.dir[1] = light->dir[1] / dLen;
        c.dir[2] = light->dir[2] / dLen;
    } else {
        c.dir[0] = 0.f;
        c.dir[1] = 1.f;
        c.dir[2] = 0.f;
    }
    c.rgb[0] = std::clamp(light->rgb[0], 0.f, 4.f);
    c.rgb[1] = std::clamp(light->rgb[1], 0.f, 4.f);
    c.rgb[2] = std::clamp(light->rgb[2], 0.f, 4.f);

    const float r = std::max(light->range_ft, 1.f);
    c.kL = 2.0f / r;
    c.kQ = 12.0f / (r * r);
    c.cosInner = std::isfinite(light->cos_inner) ? std::clamp(light->cos_inner, -1.f, 1.f) : -1.f;
    c.cosOuter = std::isfinite(light->cos_outer) ? std::clamp(light->cos_outer, -1.f, 1.f) : -1.f;
    c.aboardOnly = light->aboard_only != 0;

    QMutexLocker locked(&m_lock);
    m_lights[modId][ship].insert(slot, c);
}

void Lights::clear(const QString& modId, OsmShip ship, uint32_t slot)
{
    QMutexLocker locked(&m_lock);
    auto mit = m_lights.find(modId);
    if (mit == m_lights.end())
        return;
    auto sit = mit->find(ship);
    if (sit == mit->end())
        return;
    sit->remove(slot);
    if (sit->isEmpty())
        mit->erase(sit);
}

void Lights::roomScale(const QString& modId, OsmShip ship, const QString& roomName, float r, float g, float b, double nowSec)
{
    if (modId.isEmpty() || !ship)
        return;
    const auto clean = [](float v) { return std::clamp(std::isfinite(v) ? v : 1.f, 0.f, 2.f); };
    ScaleEntry e;
    e.rgb[0] = clean(r);
    e.rgb[1] = clean(g);
    e.rgb[2] = clean(b);
    e.expiresAt = nowSec + kRoomScaleTimeoutSec;

    QMutexLocker locked(&m_lock);
    auto& shipRooms = m_roomScales[modId][ship];
    if (!shipRooms.contains(roomName) && shipRooms.size() >= 64)
        return;
    shipRooms.insert(roomName, e);
}

uint32_t Lights::collectForShip(OsmShip ship, const float eye[3], bool aboard, CollectedLight* out, uint32_t most) const
{
    if (!ship || !out || most == 0)
        return 0;
    const uint32_t cap = std::min(most, kMaxLightsPerShip);
    struct Candidate
    {
        float distSq;
        CollectedLight light;
    };
    std::vector<Candidate> all;
    const float ex = eye ? eye[0] : 0.f;
    const float ey = eye ? eye[1] : 0.f;
    const float ez = eye ? eye[2] : 0.f;

    {
        QMutexLocker locked(&m_lock);
        for (auto mit = m_lights.cbegin(); mit != m_lights.cend(); ++mit) {
            const auto sit = mit->constFind(ship);
            if (sit == mit->constEnd())
                continue;
            for (const CollectedLight& c : sit.value()) {
                if (c.aboardOnly && !aboard)
                    continue;
                const float dx = c.at[0] - ex;
                const float dy = c.at[1] - ey;
                const float dz = c.at[2] - ez;
                all.push_back({dx * dx + dy * dy + dz * dz, c});
            }
        }
    }

    std::sort(all.begin(), all.end(), [](const Candidate& a, const Candidate& b) { return a.distSq < b.distSq; });
    const uint32_t count = std::min(uint32_t(all.size()), cap);
    for (uint32_t i = 0; i < count; ++i)
        out[i] = all[i].light;
    return count;
}

std::array<float, 3> Lights::roomMultiplier(OsmShip ship, const QString& roomName, double nowSec) const
{
    std::array<float, 3> out = {1.f, 1.f, 1.f};
    if (!ship)
        return out;
    QMutexLocker locked(&m_lock);
    for (auto mit = m_roomScales.cbegin(); mit != m_roomScales.cend(); ++mit) {
        const auto sit = mit->constFind(ship);
        if (sit == mit->constEnd())
            continue;
        // Apply global ("") scale first, then room-specific override if present.
        const auto globalIt = sit->constFind(QString());
        if (globalIt != sit->constEnd() && globalIt->expiresAt > nowSec) {
            out[0] *= globalIt->rgb[0];
            out[1] *= globalIt->rgb[1];
            out[2] *= globalIt->rgb[2];
        }
        if (!roomName.isEmpty()) {
            const auto roomIt = sit->constFind(roomName);
            if (roomIt != sit->constEnd() && roomIt->expiresAt > nowSec) {
                out[0] *= roomIt->rgb[0];
                out[1] *= roomIt->rgb[1];
                out[2] *= roomIt->rgb[2];
            }
        }
    }
    for (int i = 0; i < 3; ++i)
        out[i] = std::clamp(out[i], 0.f, 2.f);
    return out;
}

void Lights::forgetShip(OsmShip ship)
{
    if (!ship)
        return;
    QMutexLocker locked(&m_lock);
    for (auto mit = m_lights.begin(); mit != m_lights.end();) {
        mit->remove(ship);
        if (mit->isEmpty())
            mit = m_lights.erase(mit);
        else
            ++mit;
    }
    for (auto mit = m_roomScales.begin(); mit != m_roomScales.end();) {
        mit->remove(ship);
        if (mit->isEmpty())
            mit = m_roomScales.erase(mit);
        else
            ++mit;
    }
}

void Lights::stopMod(const QString& modId)
{
    QMutexLocker locked(&m_lock);
    m_lights.remove(modId);
    m_roomScales.remove(modId);
}

} // namespace draw

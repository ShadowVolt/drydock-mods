// SPDX-License-Identifier: MIT
// Ship 24-hour rotating watch clock and sun-synced planetary city solar clock (OSM API 1.3).
#pragma once

#include "osm.h"

#include <cstdint>

namespace npc {

enum class DayCycleSetting : uint8_t {
    Fast24m = 0,
    Default36m = 1,
    Slow60m = 2,
    RealTime = 3
};

struct LocalClock {
    float hour_24 = 12.0f;
    float day_index = 0.0f;
    bool is_night = false;
    bool clock_from_sun = false;
};

class SimClock {
public:
    static DayCycleSetting parseDayCycle(const char* text);
    static float cyclePeriodSeconds(DayCycleSetting s);
    static float wrapHour24(float h);

    void setDayCycle(DayCycleSetting s);
    DayCycleSetting dayCycle() const;
    void reset();

    LocalClock updateShipClock(uint64_t entity_id, double seconds, const OsmWorldFrame* wf);
    LocalClock updateCityClock(uint64_t city_entity_id, double seconds,
                               const OsmCityInfo& city, const OsmWorldFrame* wf);

private:
    enum class SunTrend : uint8_t {
        Dark = 0,
        Rising = 1,
        DayPeak = 2,
        Falling = 3
    };

    DayCycleSetting m_setting = DayCycleSetting::Default36m;
    bool m_cityInitialized = false;
    uint64_t m_lastCityId = 0;
    double m_lastSeconds = 0.0;
    float m_smoothedSun = 0.5f;
    float m_prevRawSun = 0.5f;
    float m_peakSun = 0.5f;
    double m_lastSunChangeS = 0.0;
    float m_lastSunPhase = 0.0f;
    bool m_sunPhaseActive = false;
    float m_bandHour24 = 12.0f;
    float m_cityDayIndex = 0.0f;
    SunTrend m_trend = SunTrend::DayPeak;
    bool m_staticFallbackActive = false;
};

} // namespace npc

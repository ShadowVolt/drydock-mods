// SPDX-License-Identifier: MIT
#include "sim_clock.h"

namespace npc {

DayCycleSetting SimClock::parseDayCycle(const char* text) {
    // TODO(Writer A)
    (void)text;
    return DayCycleSetting::Default36m;
}

float SimClock::cyclePeriodSeconds(DayCycleSetting s) {
    // TODO(Writer A)
    (void)s;
    return 2160.0f;
}

float SimClock::wrapHour24(float h) {
    // TODO(Writer A)
    (void)h;
    return 0.0f;
}

void SimClock::setDayCycle(DayCycleSetting s) {
    // TODO(Writer A)
    m_setting = s;
}

DayCycleSetting SimClock::dayCycle() const {
    // TODO(Writer A)
    return m_setting;
}

void SimClock::reset() {
    // TODO(Writer A)
    m_cityInitialized = false;
    m_lastCityId = 0;
    m_lastSeconds = 0.0;
    m_smoothedSun = 0.5f;
    m_prevRawSun = 0.5f;
    m_peakSun = 0.5f;
    m_lastSunChangeS = 0.0;
    m_lastSunPhase = 0.0f;
    m_sunPhaseActive = false;
    m_bandHour24 = 12.0f;
    m_cityDayIndex = 0.0f;
    m_trend = SunTrend::DayPeak;
    m_staticFallbackActive = false;
}

LocalClock SimClock::updateShipClock(uint64_t entity_id, double seconds, const OsmWorldFrame* wf) {
    // TODO(Writer A)
    (void)entity_id;
    (void)seconds;
    (void)wf;
    return LocalClock{};
}

LocalClock SimClock::updateCityClock(uint64_t city_entity_id, double seconds,
                                     const OsmCityInfo& city, const OsmWorldFrame* wf) {
    // TODO(Writer A)
    (void)city_entity_id;
    (void)seconds;
    (void)city;
    (void)wf;
    return LocalClock{};
}

} // namespace npc

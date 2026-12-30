// SPDX-License-Identifier: MIT
#include "sim_clock.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace npc {

namespace {

uint64_t fnv1a64(uint64_t val) {
    uint64_t h = 14695981039346656037ull;
    for (int i = 0; i < 8; ++i) {
        h ^= static_cast<uint64_t>((val >> (i * 8)) & 0xFFull);
        h *= 1099511628211ull;
    }
    return h;
}

} // namespace

DayCycleSetting SimClock::parseDayCycle(const char* text) {
    if (!text) return DayCycleSetting::Default36m;
    if (std::strcmp(text, "24m") == 0) return DayCycleSetting::Fast24m;
    if (std::strcmp(text, "36m") == 0) return DayCycleSetting::Default36m;
    if (std::strcmp(text, "60m") == 0) return DayCycleSetting::Slow60m;
    if (std::strcmp(text, "realtime") == 0) return DayCycleSetting::RealTime;
    return DayCycleSetting::Default36m;
}

float SimClock::cyclePeriodSeconds(DayCycleSetting s) {
    switch (s) {
        case DayCycleSetting::Fast24m:    return 1440.0f;
        case DayCycleSetting::Default36m: return 2160.0f;
        case DayCycleSetting::Slow60m:    return 3600.0f;
        case DayCycleSetting::RealTime:   return 86400.0f;
    }
    return 2160.0f;
}

float SimClock::wrapHour24(float h) {
    if (!std::isfinite(h)) return 0.0f;
    float r = std::fmod(h, 24.0f);
    if (r < 0.0f) r += 24.0f;
    if (!std::isfinite(r) || r < 0.0f || r >= 24.0f) return 0.0f;
    return r;
}

void SimClock::setDayCycle(DayCycleSetting s) {
    m_setting = s;
}

DayCycleSetting SimClock::dayCycle() const {
    return m_setting;
}

void SimClock::reset() {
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
    const double period_s = static_cast<double>(cyclePeriodSeconds(m_setting));
    const double ship_offset_h = static_cast<double>(fnv1a64(entity_id) % 240ull) * 0.1;
    const bool has_utc = (wf != nullptr) && std::isfinite(wf->utc_s) && (wf->utc_s > 0.0f);
    const double safe_sec = std::isfinite(seconds) ? seconds : 0.0;

    double base_s = safe_sec;
    double offset_h = ship_offset_h;
    if (m_setting == DayCycleSetting::RealTime && has_utc) {
        base_s = static_cast<double>(wf->utc_s);
        offset_h = 0.0;
    } else if (has_utc) {
        base_s = static_cast<double>(wf->utc_s);
    }

    const double total_hours = offset_h + (base_s / period_s) * 24.0;
    const double mod_hours = std::fmod(total_hours, 24.0);

    LocalClock out;
    out.hour_24 = wrapHour24(static_cast<float>(mod_hours));
    const double days = std::floor(total_hours / 24.0);
    out.day_index = std::isfinite(days) ? static_cast<float>(days) : 0.0f;
    out.is_night = false;
    out.clock_from_sun = false;
    return out;
}

LocalClock SimClock::updateCityClock(uint64_t city_entity_id, double seconds,
                                     const OsmCityInfo& city, const OsmWorldFrame* wf) {
    const double safe_sec = std::isfinite(seconds) ? seconds : m_lastSeconds;
    const float raw_sun = std::isfinite(city.sun_level)
                              ? std::clamp(city.sun_level, 0.0f, 1.0f)
                              : 0.5f;
    const double period_s = static_cast<double>(cyclePeriodSeconds(m_setting));

    bool just_initialized = false;
    if (!m_cityInitialized || m_lastCityId != city_entity_id) {
        just_initialized = true;
        m_cityInitialized = true;
        m_lastCityId = city_entity_id;
        m_lastSeconds = safe_sec;
        m_smoothedSun = raw_sun;
        m_prevRawSun = raw_sun;
        m_peakSun = raw_sun;
        m_lastSunChangeS = safe_sec;
        m_lastSunPhase = (wf && std::isfinite(wf->sun_phase)) ? wf->sun_phase : 0.0f;
        m_sunPhaseActive = (wf && std::isfinite(wf->sun_phase) && wf->sun_phase > 1e-4f);
        m_staticFallbackActive = false;
        m_cityDayIndex = 0.0f;

        if (raw_sun <= 0.05f) {
            m_bandHour24 = 23.5f;
            m_trend = SunTrend::Dark;
        } else if (raw_sun < 0.55f) {
            m_bandHour24 = 7.0f;
            m_trend = SunTrend::Rising;
        } else {
            const float jitter = static_cast<float>(fnv1a64(city_entity_id) % 10ull) * 0.08f;
            m_bandHour24 = 11.5f + jitter;
            m_trend = SunTrend::DayPeak;
        }
    }

    double dt = safe_sec - m_lastSeconds;
    if (!std::isfinite(dt) || dt < 0.0) dt = 0.0;
    m_lastSeconds = safe_sec;

    // Priority 1: Host OsmWorldFrame.sun_phase (when finite and active / non-zero).
    if (wf != nullptr && std::isfinite(wf->sun_phase)) {
        const bool phase_changed = std::fabs(wf->sun_phase - m_lastSunPhase) > 1e-5f;
        if (wf->sun_phase > 1e-4f || phase_changed) {
            m_sunPhaseActive = true;
        }
        if (m_sunPhaseActive) {
            const float h = wrapHour24(wf->sun_phase * 24.0f);
            if (!just_initialized && (h + 12.0f < m_bandHour24)) {
                m_cityDayIndex += 1.0f;
            }
            m_bandHour24 = h;
            m_lastSunPhase = wf->sun_phase;
            m_staticFallbackActive = false;

            LocalClock out;
            out.hour_24 = h;
            out.day_index = m_cityDayIndex;
            out.clock_from_sun = true;
            out.is_night = (out.hour_24 >= 21.5f || out.hour_24 < 5.5f);
            return out;
        }
    }

    // Track whether sun_level has changed to detect static-sun worlds (Priority 3).
    if (!just_initialized) {
        if (std::fabs(raw_sun - m_prevRawSun) > 0.002f) {
            m_lastSunChangeS = safe_sec;
            m_staticFallbackActive = false;
        }
        m_prevRawSun = raw_sun;

        const double static_elapsed = safe_sec - m_lastSunChangeS;
        // Dark-side tidally locked worlds (raw_sun <= 0.05f) intentionally stay in the night
        // band rather than activating the static-sun fallback and forcing synthetic daylight.
        if (static_elapsed > 120.0 && raw_sun > 0.05f) {
            m_staticFallbackActive = true;
        }

        // Priority 3: Static-sun fallback (> 120s constant lit sun).
        if (m_staticFallbackActive) {
            const float step_h = static_cast<float>((dt / period_s) * 24.0);
            const float next_raw = m_bandHour24 + step_h;
            if (next_raw >= 24.0f) {
                m_cityDayIndex += std::floor(next_raw / 24.0f);
            }
            m_bandHour24 = wrapHour24(next_raw);

            LocalClock out;
            out.hour_24 = m_bandHour24;
            out.day_index = m_cityDayIndex;
            out.clock_from_sun = false;
            out.is_night = (out.hour_24 >= 21.5f || out.hour_24 < 5.5f);
            return out;
        }

        // Priority 2: Live sun_level solar tracker with 0.05 / 0.55 hysteresis.
        const float prev_smoothed = m_smoothedSun;
        const float delta_raw = std::fabs(raw_sun - m_smoothedSun);
        const float base_alpha = std::clamp(static_cast<float>(dt) * 0.5f, 0.05f, 1.0f);
        const float alpha = (delta_raw >= 0.08f) ? std::max(base_alpha, 0.85f) : base_alpha;
        m_smoothedSun += alpha * (raw_sun - m_smoothedSun);
        const float sun_slope = m_smoothedSun - prev_smoothed;
        const float step_h = static_cast<float>((dt / period_s) * 24.0);

        if (m_smoothedSun <= 0.05f) {
            if (m_trend != SunTrend::Dark) {
                m_trend = SunTrend::Dark;
                m_peakSun = m_smoothedSun;
                if (m_bandHour24 >= 5.0f && m_bandHour24 < 21.0f) {
                    m_bandHour24 = 21.0f;
                }
            }
            const float night_elapsed = (m_bandHour24 >= 21.0f)
                                            ? (m_bandHour24 - 21.0f)
                                            : (m_bandHour24 + 3.0f);
            // Clamp strictly before 5.0 (21.0 + 7.95 -> 4.95) until sun_level rises.
            const float new_night = std::min(7.95f, night_elapsed + step_h);
            const float next_h = wrapHour24(21.0f + new_night);
            if (m_bandHour24 >= 21.0f && next_h < 5.0f) {
                m_cityDayIndex += 1.0f;
            }
            m_bandHour24 = next_h;
        } else if (m_smoothedSun >= 0.55f) {
            if (m_trend != SunTrend::DayPeak) {
                m_trend = SunTrend::DayPeak;
                m_peakSun = m_smoothedSun;
                if (m_bandHour24 < 8.0f || m_bandHour24 >= 17.5f) {
                    if (m_bandHour24 >= 21.0f) {
                        m_cityDayIndex += 1.0f;
                    }
                    m_bandHour24 = 8.0f;
                }
            }
            if (m_smoothedSun > m_peakSun) {
                m_peakSun = m_smoothedSun;
            }
            if (m_smoothedSun < m_peakSun - 0.02f) {
                const float denom = std::max(0.05f, m_peakSun - 0.55f);
                const float frac = std::clamp((m_peakSun - m_smoothedSun) / denom, 0.0f, 1.0f);
                const float ease_target = 12.5f + 4.95f * frac;
                const float next_step = m_bandHour24 + step_h;
                if (ease_target > next_step) {
                    // Smooth rate-limited slew toward ease_target so a minor morning dip after an
                    // early peak never jumps hour_24 straight from ~08:05 to 12:30+.
                    const float max_slew = std::max(step_h, static_cast<float>(dt) * 0.15f);
                    m_bandHour24 = std::min(17.45f, std::min(ease_target, m_bandHour24 + max_slew));
                } else {
                    m_bandHour24 = std::min(17.45f, next_step);
                }
            } else {
                m_bandHour24 = std::min(17.45f, m_bandHour24 + step_h);
            }
        } else {
            // Twilight band: 0.05 < smoothed < 0.55.
            if (m_trend == SunTrend::Dark) {
                m_trend = SunTrend::Rising;
            } else if (m_trend == SunTrend::DayPeak) {
                m_trend = SunTrend::Falling;
            } else if (sun_slope > 0.003f) {
                m_trend = SunTrend::Rising;
            } else if (sun_slope < -0.003f) {
                m_trend = SunTrend::Falling;
            }

            if (m_trend == SunTrend::Rising) {
                const float t = std::clamp((m_smoothedSun - 0.05f) / 0.50f, 0.0f, 1.0f);
                const float target_h = 5.0f + 3.0f * t;
                if (m_bandHour24 >= 21.0f) {
                    m_cityDayIndex += 1.0f;
                }
                if (m_bandHour24 >= 5.0f && m_bandHour24 < 8.0f) {
                    m_bandHour24 = std::max(m_bandHour24, target_h);
                } else {
                    m_bandHour24 = target_h;
                }
                m_bandHour24 = std::min(m_bandHour24, 7.99f);
            } else {
                const float t = std::clamp((0.55f - m_smoothedSun) / 0.50f, 0.0f, 1.0f);
                const float target_h = 17.5f + 3.5f * t;
                if (m_bandHour24 >= 17.5f && m_bandHour24 < 21.0f) {
                    m_bandHour24 = std::max(m_bandHour24, target_h);
                } else {
                    m_bandHour24 = target_h;
                }
                m_bandHour24 = std::min(m_bandHour24, 20.99f);
            }
        }
    }

    LocalClock out;
    out.hour_24 = wrapHour24(m_bandHour24);
    out.day_index = m_cityDayIndex;
    out.clock_from_sun = !m_staticFallbackActive;
    out.is_night = (out.hour_24 >= 21.5f || out.hour_24 < 5.5f ||
                    (!m_staticFallbackActive && raw_sun <= 0.05f));
    return out;
}

} // namespace npc

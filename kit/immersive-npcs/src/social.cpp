// SPDX-License-Identifier: MIT
#include "social.h"

#include <algorithm>
#include <cstddef>

namespace npc {

namespace {

constexpr size_t kMaxBanterBytes = 100u;

uint64_t splitMix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

bool isShipWatchShift(ShiftKind s) {
    return s == ShiftKind::WatchAlpha ||
           s == ShiftKind::WatchBeta ||
           s == ShiftKind::WatchGamma;
}

std::string truncateUtf8(const std::string& s, size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    return s.substr(0, cut);
}

} // namespace

void SocialGraph::build(uint64_t entity_id, const std::vector<SocialMemberSeed>& members) {
    m_ties.clear();

    // Filter out droids and deduplicate slot_idx while keeping deterministic order.
    std::vector<SocialMemberSeed> active;
    active.reserve(members.size());
    std::unordered_map<uint32_t, uint32_t> slot_to_idx;
    slot_to_idx.reserve(members.size());
    for (const auto& m : members) {
        if (m.is_droid) continue;
        if (slot_to_idx.find(m.slot_idx) != slot_to_idx.end()) continue;
        const uint32_t idx = static_cast<uint32_t>(active.size());
        slot_to_idx[m.slot_idx] = idx;
        active.push_back(m);
    }

    const size_t n = active.size();
    if (n < 2u) return;

    std::vector<SocialTies> ties(n);
    std::vector<uint8_t> has_kind_mask(n, 0u);

    auto alreadyLinked = [&](size_t a, size_t b) -> bool {
        const uint32_t slot_b = active[b].slot_idx;
        for (uint32_t k = 0; k < ties[a].count; ++k) {
            if (ties[a].peer_slot[k] == slot_b) return true;
        }
        return false;
    };

    // Strict symmetric link insertion: B in A.ties iff A in B.ties, max 3 ties, zero self-ties.
    auto tryLink = [&](size_t a, size_t b, TieKind kind) -> bool {
        if (a == b || a >= n || b >= n) return false;
        if (ties[a].count >= 3u || ties[b].count >= 3u) return false;
        if (alreadyLinked(a, b)) return false;

        ties[a].peer_slot[ties[a].count] = active[b].slot_idx;
        ties[a].kind[ties[a].count] = kind;
        ++ties[a].count;

        ties[b].peer_slot[ties[b].count] = active[a].slot_idx;
        ties[b].kind[ties[b].count] = kind;
        ++ties[b].count;

        const uint8_t bit = static_cast<uint8_t>(1u << static_cast<uint8_t>(kind));
        has_kind_mask[a] |= bit;
        has_kind_mask[b] |= bit;
        return true;
    };

    // Helper: O(N) deterministic bucket builder preserving insertion order (no unordered_map iteration).
    auto buildBuckets = [&](auto key_fn, std::vector<std::vector<size_t>>& out_buckets) {
        out_buckets.clear();
        std::unordered_map<uint64_t, size_t> key_to_bucket;
        key_to_bucket.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            uint64_t k = 0;
            if (!key_fn(active[i], k)) continue;
            auto it = key_to_bucket.find(k);
            if (it == key_to_bucket.end()) {
                const size_t bidx = out_buckets.size();
                key_to_bucket[k] = bidx;
                out_buckets.emplace_back();
                out_buckets.back().push_back(i);
            } else {
                out_buckets[it->second].push_back(i);
            }
        }
    };

    std::vector<std::vector<size_t>> buckets;

    // Pass 1: Watchmate / Coworker — pair within (watch_idx, work_anchor), then fallback to shift.
    buildBuckets([](const SocialMemberSeed& m, uint64_t& out_key) -> bool {
        out_key = (static_cast<uint64_t>(m.shift) << 40) |
                  (static_cast<uint64_t>(m.watch_idx) << 32) |
                  static_cast<uint64_t>(m.work_anchor);
        return true;
    }, buckets);

    for (size_t b = 0; b < buckets.size(); ++b) {
        const auto& grp = buckets[b];
        const size_t m = grp.size();
        if (m < 2u) continue;
        const size_t rot = static_cast<size_t>(splitMix64(entity_id ^ static_cast<uint64_t>(b + 1u)) % m);
        for (size_t k = 0; k + 1u < m; k += 2u) {
            const size_t ia = grp[(rot + k) % m];
            const size_t ib = grp[(rot + k + 1u) % m];
            const TieKind tk = isShipWatchShift(active[ia].shift) ? TieKind::Watchmate : TieKind::Coworker;
            tryLink(ia, ib, tk);
        }
        if ((m & 1u) != 0u && m >= 3u) {
            const size_t last = grp[(rot + m - 1u) % m];
            const size_t first = grp[rot % m];
            const TieKind tk = isShipWatchShift(active[last].shift) ? TieKind::Watchmate : TieKind::Coworker;
            tryLink(last, first, tk);
        }
    }

    // Pass 1b: Catch members who were alone in their work_anchor by pairing within same watch/shift.
    buildBuckets([&](const SocialMemberSeed& m, uint64_t& out_key) -> bool {
        const size_t idx = slot_to_idx[m.slot_idx];
        if (ties[idx].count > 0u) return false;
        out_key = (static_cast<uint64_t>(m.shift) << 8) | static_cast<uint64_t>(m.watch_idx);
        return true;
    }, buckets);

    for (size_t b = 0; b < buckets.size(); ++b) {
        const auto& grp = buckets[b];
        const size_t m = grp.size();
        if (m < 2u) continue;
        for (size_t k = 0; k + 1u < m; k += 2u) {
            const TieKind tk = isShipWatchShift(active[grp[k]].shift) ? TieKind::Watchmate : TieKind::Coworker;
            tryLink(grp[k], grp[k + 1u], tk);
        }
        if ((m & 1u) != 0u && m >= 3u) {
            const TieKind tk = isShipWatchShift(active[grp[m - 1u]].shift) ? TieKind::Watchmate : TieKind::Coworker;
            tryLink(grp[m - 1u], grp[0], tk);
        }
    }

    // Pass 2: Household — pair members sharing the same home_anchor.
    buildBuckets([](const SocialMemberSeed& m, uint64_t& out_key) -> bool {
        if (m.home_anchor == 0u) return false;
        out_key = static_cast<uint64_t>(m.home_anchor);
        return true;
    }, buckets);

    const uint8_t household_bit = static_cast<uint8_t>(1u << static_cast<uint8_t>(TieKind::Household));
    for (size_t b = 0; b < buckets.size(); ++b) {
        const auto& grp = buckets[b];
        const size_t m = grp.size();
        if (m < 2u) continue;
        const size_t rot = static_cast<size_t>(splitMix64(entity_id ^ (static_cast<uint64_t>(b) * 0x9e3779b9ull)) % m);
        for (size_t k = 0; k < m; ++k) {
            const size_t ia = grp[(rot + k) % m];
            if (ties[ia].count >= 3u || (has_kind_mask[ia] & household_bit) != 0u) continue;
            // Try up to 3 neighbors in the same household bucket.
            const size_t probe_lim = std::min<size_t>(m - 1u, 3u);
            for (size_t p = 1u; p <= probe_lim; ++p) {
                const size_t ib = grp[(rot + k + p) % m];
                if (ties[ib].count >= 3u || (has_kind_mask[ib] & household_bit) != 0u) continue;
                if (tryLink(ia, ib, TieKind::Household)) break;
            }
        }
    }

    // Pass 3: Friend — pair members with overlapping off-duty shift (same shift) using offset stride.
    buildBuckets([](const SocialMemberSeed& m, uint64_t& out_key) -> bool {
        out_key = static_cast<uint64_t>(m.shift);
        return true;
    }, buckets);

    const uint8_t friend_bit = static_cast<uint8_t>(1u << static_cast<uint8_t>(TieKind::Friend));
    for (size_t b = 0; b < buckets.size(); ++b) {
        const auto& grp = buckets[b];
        const size_t m = grp.size();
        if (m < 2u) continue;
        const size_t stride = (m > 3u) ? 2u : 1u;
        const size_t rot = static_cast<size_t>(splitMix64(entity_id ^ 0xabcdef01ull ^ static_cast<uint64_t>(b)) % m);
        for (size_t k = 0; k < m; ++k) {
            const size_t ia = grp[(rot + k) % m];
            if (ties[ia].count >= 3u || (has_kind_mask[ia] & friend_bit) != 0u) continue;
            const size_t probe_lim = std::min<size_t>(m - 1u, 4u);
            for (size_t p = 0u; p < probe_lim; ++p) {
                const size_t ib = grp[(rot + k + stride + p) % m];
                if (ties[ib].count >= 3u || (has_kind_mask[ib] & friend_bit) != 0u) continue;
                if (tryLink(ia, ib, TieKind::Friend)) break;
            }
        }
    }

    // Final safety pass: ensure every non-droid in a group of >= 2 gets at least 1 symmetric tie.
    const size_t probe_cap = std::min<size_t>(n - 1u, 8u);
    for (size_t i = 0; i < n; ++i) {
        if (ties[i].count > 0u) continue;
        const size_t base = static_cast<size_t>(splitMix64(entity_id ^ static_cast<uint64_t>(i)) % n);
        for (size_t p = 0u; p < probe_cap; ++p) {
            const size_t j = (base + p) % n;
            if (tryLink(i, j, TieKind::Friend)) break;
        }
    }

    m_ties.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        if (ties[i].count > 0u) {
            m_ties[active[i].slot_idx] = ties[i];
        }
    }
}

void SocialGraph::clear() {
    m_ties.clear();
}

const SocialTies& SocialGraph::tiesFor(uint32_t slot_idx) const {
    auto it = m_ties.find(slot_idx);
    if (it != m_ties.end()) return it->second;
    return m_empty;
}

bool SocialGraph::areTied(uint32_t slot_a, uint32_t slot_b, TieKind* out_kind) const {
    if (out_kind) *out_kind = TieKind::None;
    if (slot_a == slot_b) return false;
    auto it = m_ties.find(slot_a);
    if (it == m_ties.end()) return false;
    const SocialTies& st = it->second;
    for (uint32_t k = 0; k < st.count; ++k) {
        if (st.peer_slot[k] == slot_b) {
            if (out_kind) *out_kind = st.kind[k];
            return true;
        }
    }
    return false;
}

std::string SocialGraph::buildNamedBanter(TieKind kind,
                                          PackageKind pkg,
                                          uint8_t watch_idx,
                                          const std::string& partner_name,
                                          const std::string& recent_event_note,
                                          uint32_t seed) {
    const std::string name = partner_name.empty()
                                 ? std::string("friend")
                                 : truncateUtf8(partner_name, 36u);
    const char* watch = RoutinePlanner::watchName(watch_idx);
    std::string line;

    // Prioritize post-event banter when a recent event note is active.
    if (!recent_event_note.empty()) {
        if ((seed & 1u) == 0u) {
            line = name + ", glad that passed — " + recent_event_note + ".";
        } else {
            line = "Holding up okay, " + name + "? " + recent_event_note + ".";
        }
        return truncateUtf8(line, kMaxBanterBytes);
    }

    const uint32_t variant = seed % 3u;
    switch (kind) {
        case TieKind::Watchmate:
            if (pkg == PackageKind::Work || pkg == PackageKind::PostEventRecovery) {
                if (variant == 0u) line = std::string("Readings look steady on ") + watch + ", " + name + ".";
                else if (variant == 1u) line = std::string("Almost through ") + watch + ", " + name + ".";
                else line = name + ", manifolds are holding on " + watch + ".";
            } else if (pkg == PackageKind::Meal) {
                if (variant == 0u) line = std::string("Rough ") + watch + ", " + name + "? Grab a seat.";
                else if (variant == 1u) line = "Good shift, " + name + ". Coffee's still hot.";
                else line = name + ", saved you a spot after " + watch + ".";
            } else {
                if (variant == 0u) line = std::string("Good ") + watch + " today, " + name + ".";
                else if (variant == 1u) line = name + ", nice to unwind after " + watch + ".";
                else line = "Catching up before next " + std::string(watch) + ", " + name + "?";
            }
            break;

        case TieKind::Coworker:
            if (pkg == PackageKind::Work) {
                if (variant == 0u) line = name + ", steady pace on shift today.";
                else if (variant == 1u) line = "Almost ready for break, " + name + "?";
                else line = "Everything's running smooth here, " + name + ".";
            } else {
                if (variant == 0u) line = "Long shift today, " + name + ". Ready to unwind?";
                else if (variant == 1u) line = name + ", good to see you off the clock.";
                else line = "Saved a spot for you, " + name + ".";
            }
            break;

        case TieKind::Household:
            if (pkg == PackageKind::Meal) {
                if (variant == 0u) line = name + ", beat me to the table again.";
                else if (variant == 1u) line = "Good to share a meal, " + name + ".";
                else line = "Save me a seat, " + name + ".";
            } else {
                if (variant == 0u) line = "See you back home later, " + name + ".";
                else if (variant == 1u) line = name + ", quiet evening ahead.";
                else line = "Heading back soon, " + name + "?";
            }
            break;

        case TieKind::Friend:
        case TieKind::None:
            if (pkg == PackageKind::Meal) {
                if (variant == 0u) line = name + ", grab a mug and join us.";
                else if (variant == 1u) line = "Good timing, " + name + " — just sat down.";
                else line = "How's the cycle treating you, " + name + "?";
            } else {
                if (variant == 0u) line = "Good to catch you off duty, " + name + "!";
                else if (variant == 1u) line = name + ", saved you a spot over here.";
                else line = "Glad you made it out, " + name + ".";
            }
            break;
    }

    return truncateUtf8(line, kMaxBanterBytes);
}

} // namespace npc

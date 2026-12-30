// SPDX-License-Identifier: MIT
#include "dialogue.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace npc {

namespace {

std::string toLowerAscii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

bool containsIgnoreCase(const std::string& hay, const char* needle) {
    if (!needle || !*needle) return false;
    return toLowerAscii(hay).find(toLowerAscii(needle)) != std::string::npos;
}

std::string formatU32(uint32_t v) {
    char buf[16];
    size_t i = sizeof(buf);
    if (v == 0u) return "0";
    while (v != 0u) {
        buf[--i] = static_cast<char>('0' + (v % 10u));
        v /= 10u;
    }
    return std::string(buf + i, sizeof(buf) - i);
}

std::string formatPercent(float share) {
    const float clamped = std::max(0.0f, std::min(1.0f, share));
    const uint32_t pct = static_cast<uint32_t>(std::max(0L, std::lround(clamped * 100.0f)));
    return formatU32(pct) + "%";
}

std::string fixedCStr(const char* s, size_t max_len) {
    if (!s || max_len == 0) return {};
    size_t len = 0;
    while (len < max_len && s[len] != '\0') ++len;
    return std::string(s, len);
}

std::string clampUtf8(const std::string& src, size_t max_bytes) {
    if (src.size() <= max_bytes) return src;
    size_t n = max_bytes;
    while (n > 0 && (static_cast<unsigned char>(src[n]) & 0xC0u) == 0x80u) {
        --n;
    }
    return src.substr(0, n);
}

void ensureTerminalPunct(std::string& s) {
    if (s.empty()) return;
    const char c = s.back();
    if (c != '.' && c != '!' && c != '?') s.push_back('.');
}

uint32_t hostOpenCard(const OsmDialogueCard* card) {
#if defined(__wasm__)
    return osm_ui_card_open(card);
#else
    return (osm_host && osm_host->ui_card_open) ? osm_ui_card_open(card) : 0u;
#endif
}

void hostCloseCard() {
#if defined(__wasm__)
    osm_ui_card_close();
#else
    if (osm_host && osm_host->ui_card_close) osm_ui_card_close();
#endif
}

std::string eventCalloutText(const OsmEvent& ev, const char* room_name, uint32_t& out_style, float& out_dur) {
    const std::string where = (room_name && room_name[0] != '\0') ? std::string(room_name) : std::string("this deck");
    out_style = 2u; // urgent
    out_dur = 4.0f;
    switch (ev.kind) {
        case OSM_EVENT_HIT:
        case OSM_EVENT_UNDER_FIRE:
            return "Impact! Brace in " + where + "!";
        case OSM_EVENT_ALERT: {
            const uint32_t alert = static_cast<uint32_t>(std::lround(ev.value));
            if (alert == OSM_RED) return "Red alert! All hands to stations!";
            if (alert == OSM_YELLOW) {
                out_style = 1u;
                return "Yellow alert. Stay sharp.";
            }
            out_style = 0u;
            out_dur = 3.0f;
            return "Alert cleared. Returning to duty.";
        }
        case OSM_EVENT_FIRE:
            return "Fire reported in " + where + "! Clear out!";
        case OSM_EVENT_AIR_LOST:
            return "Pressure drop in " + where + "! Suits on!";
        case OSM_EVENT_SIDE_DOWN:
            return "Shield facing down! Watch the hull!";
        case OSM_EVENT_SYSTEM_LOST:
            return "We just lost a system!";
        case OSM_EVENT_MISSILE_INCOMING:
            return "Incoming missile! Brace for impact!";
        case OSM_EVENT_POWER_LOST:
            return "Main power is out!";
        default:
            return {};
    }
}

bool isUrgentEventKind(uint32_t kind) {
    switch (kind) {
        case OSM_EVENT_HIT:
        case OSM_EVENT_UNDER_FIRE:
        case OSM_EVENT_ALERT:
        case OSM_EVENT_FIRE:
        case OSM_EVENT_AIR_LOST:
        case OSM_EVENT_SIDE_DOWN:
        case OSM_EVENT_SYSTEM_LOST:
        case OSM_EVENT_MISSILE_INCOMING:
        case OSM_EVENT_POWER_LOST:
            return true;
        default:
            return false;
    }
}

} // namespace

// ---------------------------------------------------------------- StructuredDialogueProvider

StructuredDialogueProvider::StructuredDialogueProvider(const PackLoader* packs)
    : m_packs(packs) {}

const char* StructuredDialogueProvider::shipStructureLabel(uint32_t ship_structure) {
    switch (ship_structure) {
        case 0u: return "Hull";
        case 1u: return "Starship";
        case 2u: return "Spaceship";
        case 4u: return "Station";
        default: return "Vessel";
    }
}

std::string StructuredDialogueProvider::pickPackLine(const std::string& topic,
                                                     uint32_t seed,
                                                     const char* fallback) const {
    if (m_packs) {
        const auto lines = m_packs->dialogueLines(topic);
        if (!lines.empty()) {
            return lines[seed % lines.size()];
        }
    }
    return fallback ? std::string(fallback) : std::string();
}

DialogueReply StructuredDialogueProvider::buildReply(const DialogueRequest& req) const {
    DialogueReply reply;
    const WorldSnapshot& ws = req.live_world_snapshot;
    const uint32_t seed = req.actor_id ^ (req.visit_count * 2654435761u) ^ req.slot_idx;

    const std::string place = !ws.place_name.empty()
                                  ? ws.place_name
                                  : (ws.has_ship_state && (ws.ship_state.has & OSM_HAS_PLACE)
                                         ? fixedCStr(ws.ship_state.place, sizeof(ws.ship_state.place))
                                         : (ws.has_city_info
                                                ? fixedCStr(ws.city_info.name, sizeof(ws.city_info.name))
                                                : std::string()));
    const std::string room = !ws.room_name.empty() ? ws.room_name : "this section";
    const bool cloaked = ws.is_cloaked ||
                         (ws.has_ship_state && (ws.ship_state.has & OSM_HAS_ON) &&
                          (ws.ship_state.on & OSM_CLOAK) != 0u);
    const uint32_t alert = ws.has_ship_state && (ws.ship_state.has & OSM_HAS_ALERT)
                               ? ws.ship_state.alert
                               : ws.active_alert;

    std::string prefix;
    if (cloaked) {
        prefix = req.met ? "(Hushed) Back again. " : "(Hushed) Keep it quiet. ";
    } else if (req.met) {
        prefix = "Good to see you again. ";
    } else if (!req.name.empty()) {
        prefix = "I'm " + req.name + (req.role.empty() ? ". " : (", " + req.role + ". "));
    }

    const std::string& input = req.player_input;

    // 1. Greeting on initial card open.
    if (input.empty() || containsIgnoreCase(input, "greet")) {
        if (alert == OSM_RED || ws.has_fire || ws.has_air_loss) {
            reply.mood = DialogueMood::Urgent;
            reply.gesture = OSM_CLIP_BRACE;
            reply.duration_s = 3.5f;
            reply.lines.push_back(clampUtf8(prefix + pickPackLine("status_alert", seed,
                "Brace! We have active emergency conditions!"), 255u));
        } else if (cloaked) {
            reply.mood = DialogueMood::Hushed;
            reply.gesture = OSM_CLIP_TALK_NOD;
            reply.duration_s = 3.0f;
            reply.lines.push_back(clampUtf8(prefix + "Cloak is up — running silent in " + room + ".", 255u));
        } else {
            reply.mood = (req.trait == Trait::Cheerful) ? DialogueMood::Cheerful : DialogueMood::Warm;
            reply.gesture = OSM_CLIP_TALK_GESTURE;
            reply.duration_s = 4.0f;
            std::string line = prefix;
            if (req.routine.valid && !req.routine.activity_label.empty()) {
                line += "Currently " + req.routine.activity_label + " in " + room + ".";
                if (!req.routine.recent_event_note.empty()) {
                    line += " " + req.routine.recent_event_note;
                    ensureTerminalPunct(line);
                } else if (!place.empty()) {
                    line += " Current sector: " + place + ".";
                }
            } else {
                line += pickPackLine("greeting", seed, "All stations holding steady.");
                if (!place.empty()) line += " Current sector: " + place + ".";
            }
            reply.lines.push_back(clampUtf8(line, 255u));
        }
        return reply;
    }

    // 2. Ship Order confirmations and overview.
    if (containsIgnoreCase(input, "clear this room") || containsIgnoreCase(input, "clear-room")) {
        reply.mood = DialogueMood::Urgent;
        reply.gesture = OSM_CLIP_SALUTE;
        reply.duration_s = 4.0f;
        reply.lines.push_back(clampUtf8((req.met ? "Understood, moving out. " : "Aye. ") +
                              std::string("Clearing ") + room +
                              " now. I'll return to routine at watch rollover or on Carry On.", 255u));
        return reply;
    }
    if (containsIgnoreCase(input, "stand at ease") || containsIgnoreCase(input, "stand-at-ease")) {
        reply.mood = DialogueMood::Neutral;
        reply.gesture = OSM_CLIP_TALK_NOD;
        reply.duration_s = 3.5f;
        reply.lines.push_back(clampUtf8("Standing at ease in " + room +
                              ". I'll return to routine at watch rollover or on Carry On.", 255u));
        return reply;
    }
    if (containsIgnoreCase(input, "carry on") || containsIgnoreCase(input, "carry-on")) {
        reply.mood = DialogueMood::Warm;
        reply.gesture = OSM_CLIP_SALUTE;
        reply.duration_s = 3.5f;
        reply.lines.push_back(clampUtf8("Back to regular duties in " + room + ".", 255u));
        return reply;
    }
    if (containsIgnoreCase(input, "order")) {
        reply.mood = DialogueMood::Neutral;
        reply.gesture = OSM_CLIP_TALK_NOD;
        reply.duration_s = 4.0f;
        if (ws.is_ship) {
            reply.lines.push_back(clampUtf8(prefix + "Ready for orders in " + room +
                                  ". Current order: " + IdentityStore::shipOrderName(req.current_order) + ".", 255u));
        } else {
            reply.lines.push_back(clampUtf8(prefix + "Ship orders only apply aboard a spacecraft.", 255u));
        }
        return reply;
    }

    // 3. Status / News grounded in live ship or city state.
    if (containsIgnoreCase(input, "status") || containsIgnoreCase(input, "news")) {
        std::string line = prefix;
        if (ws.is_ship && ws.has_ship_state) {
            const OsmShipState& st = ws.ship_state;
            if (st.has & OSM_HAS_CREW_META) {
                line += std::string(shipStructureLabel(st.ship_structure)) + " status";
            } else {
                line += "Ship status";
            }
            if (!place.empty()) line += " near " + place;
            line += ": ";
            if (alert == OSM_RED) {
                line += "Red alert";
                reply.mood = DialogueMood::Urgent;
                reply.gesture = OSM_CLIP_BRACE;
            } else if (alert == OSM_YELLOW) {
                line += "Yellow alert";
                reply.mood = DialogueMood::Wary;
                reply.gesture = OSM_CLIP_TALK_GESTURE;
            } else {
                line += "condition green";
                reply.mood = cloaked ? DialogueMood::Hushed : DialogueMood::Neutral;
                reply.gesture = OSM_CLIP_TALK_NOD;
            }
            if (st.has & OSM_HAS_STRUCTURE) {
                line += ", hull " + formatPercent(st.structure);
            }
            if (st.has & OSM_HAS_FUEL) {
                line += ", fuel " + formatPercent(st.fuel);
            }
            if (cloaked) line += ", cloak active";
            if (ws.has_fire) line += ", fire reported";
            if (ws.has_air_loss) line += ", pressure loss";
            line += ".";
        } else if (ws.has_city_info) {
            const OsmCityInfo& ci = ws.city_info;
            const std::string cname = fixedCStr(ci.name, sizeof(ci.name));
            line += (cname.empty() ? std::string("This settlement") : cname);
            line += " has " + formatU32(ci.residents) + " residents";
            if (ci.has_morale) {
                line += ", morale " + formatU32(static_cast<uint32_t>(std::max(0L, std::lround(ci.morale_x100)))) + "%";
            }
            if (ci.power_short) line += ", running short on power";
            if (!ci.has_air) line += ", low ambient air";
            if (ci.hazard_kind != 0u) line += ", weather hazard active";
            if (ws.is_night) line += ", quiet night watch";
            line += ".";
            reply.mood = (ci.hazard_kind != 0u) ? DialogueMood::Urgent : DialogueMood::Warm;
            reply.gesture = OSM_CLIP_TALK_GESTURE;
        } else {
            line += pickPackLine("status_ok", seed, "No faults reported in this section.");
            reply.mood = cloaked ? DialogueMood::Hushed : DialogueMood::Neutral;
        }
        if (req.routine.valid) {
            if (!req.routine.activity_label.empty()) {
                line += " Currently " + req.routine.activity_label;
                if (!req.routine.work_label.empty() && req.routine.active_package == PackageKind::Work) {
                    line += " in " + req.routine.work_label;
                }
                ensureTerminalPunct(line);
            }
            if (!req.routine.recent_event_note.empty()) {
                line += " Recent: " + req.routine.recent_event_note;
                ensureTerminalPunct(line);
            }
        }
        if (ws.is_ship && ws.has_ship_state && !req.recent_memory.empty()) {
            const std::string note_add = " Last note: " + req.recent_memory.back() + ".";
            if (line.size() + note_add.size() <= 255u) {
                line += note_add;
            }
        }
        reply.duration_s = 5.0f;
        reply.lines.push_back(clampUtf8(line, 255u));
        return reply;
    }

    // 4. Directions / Tour grounded in room & adjacent hint.
    if (containsIgnoreCase(input, "direction") || containsIgnoreCase(input, "tour")) {
        reply.mood = cloaked ? DialogueMood::Hushed : DialogueMood::Warm;
        reply.gesture = OSM_CLIP_TALK_GESTURE;
        reply.duration_s = 5.0f;
        std::string line = prefix + "You're in " + room + ".";
        if (!ws.nearest_dir_hint.empty()) {
            line += " Next access leads to " + ws.nearest_dir_hint + ".";
        } else {
            line += " " + pickPackLine("directions", seed, "Follow the main corridor to the nearest lift.");
        }
        if (!place.empty()) {
            line += " Area: " + place + ".";
        }
        reply.lines.push_back(clampUtf8(line, 255u));
        return reply;
    }

    // 5. Chat grounded in trait, memory, routine, and environment.
    std::string topic = "chat_stoic";
    switch (req.trait) {
        case Trait::Chatty: topic = "chat_chatty"; break;
        case Trait::Stoic: topic = "chat_stoic"; break;
        case Trait::Nervous: topic = "chat_nervous"; break;
        case Trait::Methodical: topic = "chat_methodical"; break;
        case Trait::Cheerful: topic = "chat_cheerful"; break;
    }
    std::string line = prefix + pickPackLine(topic, seed, "Steady watch so far.");
    if (req.routine.valid && !req.routine.companion_name.empty()) {
        if (!req.routine.activity_label.empty()) {
            line += " Catching up with " + req.routine.companion_name + " while " + req.routine.activity_label + ".";
        } else {
            line += " Catching up with " + req.routine.companion_name + ".";
        }
    } else if (req.routine.valid && (!req.routine.work_label.empty() || !req.routine.activity_label.empty())) {
        if (!req.routine.activity_label.empty() && !req.routine.work_label.empty()) {
            line += " Been " + req.routine.activity_label + " over in " + req.routine.work_label + ".";
        } else if (!req.routine.activity_label.empty()) {
            line += " Currently " + req.routine.activity_label + ".";
        } else {
            line += " Busy shift over in " + req.routine.work_label + ".";
        }
    } else if (ws.is_night) {
        line += " Quiet shift tonight.";
    } else if (!place.empty()) {
        line += " Not a bad view around " + place + ".";
    }
    reply.mood = cloaked ? DialogueMood::Hushed
                         : (req.trait == Trait::Cheerful ? DialogueMood::Cheerful
                                                         : (req.trait == Trait::Nervous ? DialogueMood::Wary
                                                                                        : DialogueMood::Warm));
    reply.gesture = (req.trait == Trait::Chatty) ? OSM_CLIP_TALK_GESTURE : OSM_CLIP_TALK_NOD;
    reply.duration_s = 4.5f;
    reply.lines.push_back(clampUtf8(line, 255u));
    return reply;
}

void StructuredDialogueProvider::requestAsync(const DialogueRequest& req, uint64_t request_id) {
    m_ready[request_id] = buildReply(req);
}

bool StructuredDialogueProvider::pollReply(uint64_t request_id, DialogueReply& out) {
    auto it = m_ready.find(request_id);
    if (it == m_ready.end()) return false;
    out = std::move(it->second);
    m_ready.erase(it);
    return true;
}

void StructuredDialogueProvider::cancel(uint64_t request_id) {
    m_ready.erase(request_id);
}

// ---------------------------------------------------------------- DialogueEngine

DialogueEngine::DialogueEngine()
    : m_provider(&m_defaultProvider) {}

void DialogueEngine::attachPacks(const PackLoader* packs) {
    m_defaultProvider.setPacks(packs);
}

void DialogueEngine::setProvider(DialogueProvider* provider) {
    if (m_hasPending && m_provider) {
        m_provider->cancel(m_pendingRequestId);
        m_hasPending = false;
    }
    m_provider = provider ? provider : &m_defaultProvider;
}

ChatterMode DialogueEngine::parseChatterMode(const std::string& text) {
    const std::string lower = toLowerAscii(text);
    if (lower == "sparse") return ChatterMode::Sparse;
    if (lower == "quiet") return ChatterMode::Quiet;
    if (lower == "off") return ChatterMode::Off;
    return ChatterMode::Normal;
}

double DialogueEngine::chatterCooldownS(bool is_cloaked, bool is_night, bool is_quiet_room) const {
    if (is_cloaked || m_chatterMode == ChatterMode::Off) return 1.0e9;
    double base = kNormalCooldownS;
    if (m_chatterMode == ChatterMode::Sparse) base = kSparseCooldownS;
    else if (m_chatterMode == ChatterMode::Quiet) base = kQuietCooldownS;
    if (is_night) base *= 2.5;
    if (is_quiet_room) base *= 2.0;
    return base;
}

uint64_t DialogueEngine::hashLine(const std::string& line) {
    uint64_t h = 14695981039346656037ull;
    for (unsigned char c : line) {
        const unsigned char lc = static_cast<unsigned char>(std::tolower(c));
        if (lc == ' ' || lc == '\t' || lc == '\r' || lc == '\n') continue;
        h ^= lc;
        h *= 1099511628211ull;
    }
    return h;
}

void DialogueEngine::copyUtf8(char* dst, size_t cap, const std::string& src) {
    if (!dst || cap == 0) return;
    std::memset(dst, 0, cap);
    if (src.empty()) return;
    size_t n = std::min(src.size(), cap - 1);
    while (n > 0 && (static_cast<unsigned char>(src[n]) & 0xC0u) == 0x80u) {
        --n;
    }
    std::memcpy(dst, src.data(), n);
}

std::string DialogueEngine::joinLines(const std::vector<std::string>& lines) {
    std::string out;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) out.push_back('\n');
        out += lines[i];
    }
    return out;
}

bool DialogueEngine::emitBubbleHost(uint32_t actor_id, const char* text, float duration_s, uint32_t style) {
#if defined(__wasm__)
    return osm_speech_bubble(actor_id, text, duration_s, style) != 0u;
#else
    if (!osm_host || !osm_host->speech_bubble) return false;
    return osm_speech_bubble(actor_id, text, duration_s, style) != 0u;
#endif
}

bool DialogueEngine::isDuplicateRecent(const std::string& line, double now_s) const {
    const uint64_t h = hashLine(line);
    for (uint32_t i = 0; i < kDedupRingSize; ++i) {
        if (m_dedupRing[i].valid && m_dedupRing[i].hash == h &&
            (now_s - m_dedupRing[i].emitted_at) < kDedupWindowS) {
            return true;
        }
    }
    return false;
}

void DialogueEngine::recordRecentLine(const std::string& line, double now_s) {
    m_dedupRing[m_dedupCursor].hash = hashLine(line);
    m_dedupRing[m_dedupCursor].emitted_at = now_s;
    m_dedupRing[m_dedupCursor].valid = true;
    m_dedupCursor = (m_dedupCursor + 1u) % kDedupRingSize;
}

void DialogueEngine::trackBubbleActor(uint32_t actor_id) {
    if (std::find(m_activeBubbleActors.begin(), m_activeBubbleActors.end(), actor_id) != m_activeBubbleActors.end()) {
        return;
    }
    if (m_activeBubbleActors.size() >= kMaxTrackedBubbleActors) {
        m_activeBubbleActors.erase(m_activeBubbleActors.begin());
    }
    m_activeBubbleActors.push_back(actor_id);
}

void DialogueEngine::presentMainChoices(OsmDialogueCard& card) const {
    card.choice_count = 4u;
    copyUtf8(card.choices[0], sizeof(card.choices[0]), "Status / News");
    copyUtf8(card.choices[1], sizeof(card.choices[1]), "Directions / Tour");
    copyUtf8(card.choices[2], sizeof(card.choices[2]), "Ship Order");
    copyUtf8(card.choices[3], sizeof(card.choices[3]), "Chat");
}

void DialogueEngine::presentOrderChoices(OsmDialogueCard& card) const {
    card.choice_count = 4u;
    copyUtf8(card.choices[0], sizeof(card.choices[0]), "Clear this room");
    copyUtf8(card.choices[1], sizeof(card.choices[1]), "Carry on");
    copyUtf8(card.choices[2], sizeof(card.choices[2]), "Stand at ease");
    copyUtf8(card.choices[3], sizeof(card.choices[3]), "Back");
}

void DialogueEngine::presentCard(CardMode mode, const std::string& body) {
    m_cardMode = mode;
    OsmDialogueCard card = {};
    card.size = static_cast<uint32_t>(sizeof(OsmDialogueCard));
    card.actor_id = m_activeReq.actor_id;
    copyUtf8(card.speaker, sizeof(card.speaker), m_activeReq.name.empty() ? "Crew" : m_activeReq.name);
    std::string sub = m_activeReq.role;
    if (!m_activeReq.live_world_snapshot.room_name.empty()) {
        if (!sub.empty()) sub += " - ";
        sub += m_activeReq.live_world_snapshot.room_name;
    } else if (!sub.empty()) {
        sub += " - ";
        sub += IdentityStore::traitName(m_activeReq.trait);
    } else {
        sub = IdentityStore::traitName(m_activeReq.trait);
    }
    copyUtf8(card.subtitle, sizeof(card.subtitle), sub);
    copyUtf8(card.body, sizeof(card.body), body);
    if (mode == CardMode::ShipOrderMenu) {
        presentOrderChoices(card);
    } else {
        presentMainChoices(card);
    }
    hostOpenCard(&card);
}

void DialogueEngine::dispatchRequest(const std::string& player_input, CardMode target_mode) {
    if (m_hasPending && m_provider) {
        m_provider->cancel(m_pendingRequestId);
        m_hasPending = false;
    }
    m_activeReq.player_input = player_input;
    const uint64_t req_id = m_nextRequestId++;
    m_provider->requestAsync(m_activeReq, req_id);

    DialogueReply reply;
    if (m_provider->pollReply(req_id, reply)) {
        m_lastReply = reply;
        presentCard(target_mode, joinLines(reply.lines));
    } else {
        m_hasPending = true;
        m_pendingRequestId = req_id;
        m_pendingMode = target_mode;
        presentCard(target_mode, "Thinking...");
    }
}

bool DialogueEngine::openDialogue(OsmShip ship, const DialogueRequest& req, IdentityStore& ids) {
    if (req.actor_id == 0u) return false;
    m_activeShip = ship;
    m_activeReq = req;

    // Load persisted memory BEFORE marking met so the first conversation sees met == false.
    const NpcMemory prior = ids.getMemory(req.entity_id, req.slot_idx, req.is_city);
    m_activeReq.met = prior.met;
    m_activeReq.visit_count = prior.visit_count;
    m_activeReq.current_order = prior.ship_order;
    m_activeReq.recent_memory = prior.recent_memory;

    ids.markMet(req.entity_id, req.slot_idx, req.is_city);
    ids.flush();

    dispatchRequest("greeting", CardMode::MainMenu);
    return true;
}

bool DialogueEngine::handleChoice(uint32_t choice_1based, IdentityStore& ids, CrowdSim& crowd) {
    if (m_cardMode == CardMode::Closed) return false;
    if (choice_1based == 0u) {
        closeCard();
        return true;
    }

    // Refresh persisted memory state before dispatching so met/notes stay live.
    const NpcMemory mem = ids.getMemory(m_activeReq.entity_id, m_activeReq.slot_idx, m_activeReq.is_city);
    m_activeReq.met = mem.met;
    m_activeReq.visit_count = mem.visit_count;
    m_activeReq.current_order = mem.ship_order;
    m_activeReq.recent_memory = mem.recent_memory;

    if (m_cardMode == CardMode::ShipOrderMenu) {
        if (choice_1based == 1u) {
            const char* room = m_activeReq.live_world_snapshot.room_name.c_str();
            ids.setShipOrder(m_activeReq.entity_id, m_activeReq.slot_idx,
                             ShipOrder::ClearRoom, room, m_activeReq.is_city);
            const std::string note = std::string("Ordered to clear ") +
                                     (room[0] ? room : "room");
            ids.addMemoryNote(m_activeReq.entity_id, m_activeReq.slot_idx,
                              note.c_str(), m_activeReq.is_city);
            ids.flush();
            crowd.applyShipOrder(m_activeShip, m_activeReq.slot_idx,
                                 ShipOrder::ClearRoom, m_activeReq.live_world_snapshot.room_id);
            m_activeReq.current_order = ShipOrder::ClearRoom;
            dispatchRequest("Clear this room", CardMode::ResponseView);
            return true;
        }
        if (choice_1based == 2u) {
            ids.setShipOrder(m_activeReq.entity_id, m_activeReq.slot_idx,
                             ShipOrder::CarryOn, nullptr, m_activeReq.is_city);
            ids.flush();
            crowd.applyShipOrder(m_activeShip, m_activeReq.slot_idx,
                                 ShipOrder::CarryOn, m_activeReq.live_world_snapshot.room_id);
            m_activeReq.current_order = ShipOrder::CarryOn;
            dispatchRequest("Carry on", CardMode::ResponseView);
            return true;
        }
        if (choice_1based == 3u) {
            ids.setShipOrder(m_activeReq.entity_id, m_activeReq.slot_idx,
                             ShipOrder::StandAtEase, nullptr, m_activeReq.is_city);
            ids.flush();
            crowd.applyShipOrder(m_activeShip, m_activeReq.slot_idx,
                                 ShipOrder::StandAtEase, m_activeReq.live_world_snapshot.room_id);
            m_activeReq.current_order = ShipOrder::StandAtEase;
            dispatchRequest("Stand at ease", CardMode::ResponseView);
            return true;
        }
        if (choice_1based == 4u) {
            dispatchRequest("greeting", CardMode::MainMenu);
            return true;
        }
        return false;
    }

    switch (choice_1based) {
        case 1u:
            dispatchRequest("Status / News", CardMode::ResponseView);
            return true;
        case 2u:
            dispatchRequest("Directions / Tour", CardMode::ResponseView);
            return true;
        case 3u:
            if (m_activeReq.live_world_snapshot.is_ship) {
                presentCard(CardMode::ShipOrderMenu,
                            "Select an order for " +
                                (m_activeReq.name.empty() ? std::string("this crew member") : m_activeReq.name) +
                                ":");
            } else {
                dispatchRequest("Ship Order", CardMode::ResponseView);
            }
            return true;
        case 4u: {
            const std::string room = m_activeReq.live_world_snapshot.room_name;
            const std::string note = room.empty() ? std::string("Chatted recently")
                                                  : ("Chatted in " + room);
            ids.addMemoryNote(m_activeReq.entity_id, m_activeReq.slot_idx,
                              note.c_str(), m_activeReq.is_city);
            ids.flush();
            dispatchRequest("Chat", CardMode::ResponseView);
            return true;
        }
        default:
            return false;
    }
}

void DialogueEngine::closeCard() {
    if (m_hasPending && m_provider) {
        m_provider->cancel(m_pendingRequestId);
        m_hasPending = false;
    }
    m_cardMode = CardMode::Closed;
    m_activeShip = 0;
    m_activeReq = DialogueRequest{};
    hostCloseCard();
}

void DialogueEngine::tick(double /*now_s*/) {
    if (!m_hasPending || !m_provider || m_cardMode == CardMode::Closed) return;
    DialogueReply reply;
    if (m_provider->pollReply(m_pendingRequestId, reply)) {
        m_hasPending = false;
        m_lastReply = reply;
        presentCard(m_pendingMode, joinLines(reply.lines));
    }
}

bool DialogueEngine::tryEmitFillerChatter(uint32_t actor_id,
                                          uint32_t room_id,
                                          const char* /*room_name*/,
                                          const char* line,
                                          bool is_cloaked,
                                          bool is_night,
                                          bool is_quiet_room,
                                          double now_s) {
    if (actor_id == 0u || !line || line[0] == '\0') return false;
    if (is_cloaked || m_chatterMode == ChatterMode::Off) return false;

    const std::string text(line);
    const double cooldown = chatterCooldownS(false, is_night, is_quiet_room);
    const auto rit = m_roomLastChatter.find(room_id);
    if (rit != m_roomLastChatter.end() && (now_s - rit->second) < cooldown) {
        return false;
    }
    if (isDuplicateRecent(text, now_s)) {
        return false;
    }

    const uint32_t style = 0u;
    const float dur = is_night ? 3.0f : 3.5f;
    if (!emitBubbleHost(actor_id, text.c_str(), dur, style)) return false;

    m_roomLastChatter[room_id] = now_s;
    recordRecentLine(text, now_s);
    m_lastChatterLine = text;
    trackBubbleActor(actor_id);
    return true;
}

bool DialogueEngine::tryEmitEventCallout(uint32_t actor_id,
                                         uint32_t room_id,
                                         const char* room_name,
                                         const OsmEvent& ev,
                                         bool is_cloaked,
                                         double now_s) {
    if (actor_id == 0u || !isUrgentEventKind(ev.kind)) return false;
    // Under cloak, hush ambient/yellow alerts; let only active hull hit/fire/air loss break silence.
    if (is_cloaked && ev.kind != OSM_EVENT_HIT && ev.kind != OSM_EVENT_FIRE && ev.kind != OSM_EVENT_AIR_LOST) {
        return false;
    }
    const EventCooldownKey key{ room_id, ev.kind };
    const auto it = m_eventLastCallout.find(key);
    if (it != m_eventLastCallout.end() && (now_s - it->second) < kEventMinGapS) {
        return false;
    }
    uint32_t style = 2u;
    float dur = 4.0f;
    const std::string text = eventCalloutText(ev, room_name, style, dur);
    if (text.empty()) return false;

    if (!emitBubbleHost(actor_id, text.c_str(), dur, style)) return false;

    m_eventLastCallout[key] = now_s;
    m_roomLastChatter[room_id] = now_s;
    recordRecentLine(text, now_s);
    m_lastChatterLine = text;
    trackBubbleActor(actor_id);
    return true;
}

bool DialogueEngine::tryEmitNamedBanter(uint32_t speaker_actor_id,
                                        uint32_t room_id,
                                        const char* room_name,
                                        const std::string& line,
                                        bool is_cloaked,
                                        bool is_night,
                                        bool is_quiet_room,
                                        double now_s) {
    if (line.empty()) return false;
    return tryEmitFillerChatter(speaker_actor_id, room_id, room_name, line.c_str(),
                                is_cloaked, is_night, is_quiet_room, now_s);
}

void DialogueEngine::clearBubbles() {
    for (uint32_t actor_id : m_activeBubbleActors) {
        emitBubbleHost(actor_id, "", 0.0f, 0u);
    }
    m_activeBubbleActors.clear();
}

void DialogueEngine::reset() {
    closeCard();
    clearBubbles();
    m_roomLastChatter.clear();
    m_eventLastCallout.clear();
    for (uint32_t i = 0; i < kDedupRingSize; ++i) {
        m_dedupRing[i] = DedupEntry{};
    }
    m_dedupCursor = 0;
    m_lastChatterLine.clear();
    m_lastReply = DialogueReply{};
}

} // namespace npc

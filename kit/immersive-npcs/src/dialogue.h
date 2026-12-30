// SPDX-License-Identifier: MIT
// Structured offline dialogue engine, async DialogueProvider seam, chatter cooldown
// scheduler with dedup ring buffer, and live-event preemption (OSM API 1.3).
#pragma once

#include "identity.h"
#include "osm.h"
#include "pack_loader.h"
#include "routine.h"
#include "sim_crowd.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace npc {

enum class DialogueMood : uint8_t {
    Neutral = 0,
    Warm = 1,
    Urgent = 2,
    Wary = 3,
    Hushed = 4,
    Cheerful = 5
};

enum class ChatterMode : uint8_t {
    Normal = 0,
    Sparse = 1,
    Quiet = 2,
    Off = 3
};

struct WorldSnapshot {
    bool is_ship = false;
    bool has_ship_state = false;
    OsmShipState ship_state = {};
    bool has_city_info = false;
    OsmCityInfo city_info = {};
    uint32_t room_id = 0;
    std::string room_name;
    std::string place_name;
    std::string nearest_dir_hint;
    bool is_night = false;
    bool is_cloaked = false;
    uint32_t active_alert = OSM_GREEN;
    bool has_fire = false;
    bool has_air_loss = false;
    uint32_t actor_count = 0;
};

struct RoutineContext {
    bool valid = false;
    PackageKind active_package = PackageKind::FallbackIdle;
    uint8_t watch_idx = 0;
    float local_hour_24 = 12.0f;
    std::string activity_label;
    std::string home_label;
    std::string work_label;
    std::string companion_name;
    std::string recent_event_note;
};

struct DialogueRequest {
    uint32_t actor_id = 0;
    uint32_t npc_id = 0;
    uint32_t slot_idx = 0;
    uint64_t entity_id = 0;
    bool is_city = false;
    std::string name;
    std::string role;
    Trait trait = Trait::Stoic;
    bool met = false;
    uint32_t visit_count = 0;
    ShipOrder current_order = ShipOrder::CarryOn;
    std::vector<std::string> recent_memory;
    WorldSnapshot live_world_snapshot;
    RoutineContext routine;
    std::string player_input;
};

struct DialogueReply {
    std::vector<std::string> lines;
    DialogueMood mood = DialogueMood::Neutral;
    uint32_t gesture = OSM_CLIP_TALK_GESTURE;
    float duration_s = 4.0f;
};

// Async dialogue generation seam. Custom local/remote providers can be swapped into
// DialogueEngine::setProvider without modifying callers or UI card code.
class DialogueProvider {
public:
    virtual ~DialogueProvider() = default;
    virtual void requestAsync(const DialogueRequest& req, uint64_t request_id) = 0;
    virtual bool pollReply(uint64_t request_id, DialogueReply& out) = 0;
    virtual void cancel(uint64_t /*request_id*/) {}
};

// Default offline deterministic provider grounded in live ship/city state, roster
// identity, trait, persistent memory, and optional expansion-pack lines.
class StructuredDialogueProvider final : public DialogueProvider {
public:
    explicit StructuredDialogueProvider(const PackLoader* packs = nullptr);
    void setPacks(const PackLoader* packs) { m_packs = packs; }

    void requestAsync(const DialogueRequest& req, uint64_t request_id) override;
    bool pollReply(uint64_t request_id, DialogueReply& out) override;
    void cancel(uint64_t request_id) override;

    static const char* shipStructureLabel(uint32_t ship_structure);

private:
    DialogueReply buildReply(const DialogueRequest& req) const;
    std::string pickPackLine(const std::string& topic, uint32_t seed, const char* fallback) const;

    const PackLoader* m_packs = nullptr;
    std::unordered_map<uint64_t, DialogueReply> m_ready;
};

class DialogueEngine {
public:
    static constexpr uint32_t kDedupRingSize = 16u;
    static constexpr size_t kMaxTrackedBubbleActors = 32u;
    static constexpr double kDedupWindowS = 120.0;
    static constexpr double kNormalCooldownS = 14.0;
    static constexpr double kSparseCooldownS = 28.0;
    static constexpr double kQuietCooldownS = 55.0;
    static constexpr double kEventMinGapS = 1.0;

    DialogueEngine();

    void attachPacks(const PackLoader* packs);
    // Swaps the active DialogueProvider (non-owning). Pass nullptr to revert to default.
    void setProvider(DialogueProvider* provider);
    DialogueProvider* activeProvider() const { return m_provider; }

    void setChatterMode(ChatterMode mode) { m_chatterMode = mode; }
    static ChatterMode parseChatterMode(const std::string& text);
    ChatterMode chatterMode() const { return m_chatterMode; }

    double chatterCooldownS(bool is_cloaked, bool is_night, bool is_quiet_room) const;

    // Opens the non-pausing dialogue card for the requested NPC. Reads prior `met` flag
    // and recent memory before recording the new meeting in IdentityStore.
    bool openDialogue(OsmShip ship, const DialogueRequest& req, IdentityStore& ids);

    // Processes OSM_EVENT_UI_CHOICE values: 1..4 for choices, 0 to dismiss.
    bool handleChoice(uint32_t choice_1based, IdentityStore& ids, CrowdSim& crowd);
    void closeCard();
    bool isCardOpen() const { return m_cardMode != CardMode::Closed; }
    uint32_t activeActorId() const { return m_activeReq.actor_id; }

    // Polls any pending async DialogueProvider reply and updates the active card when ready.
    void tick(double now_s);

    // Ambient chatter scheduler: enforces per-room cooldown, rolling recent-line dedup ring,
    // cloak silence, night-watch hush, and quiet-room attenuation.
    bool tryEmitFillerChatter(uint32_t actor_id,
                              uint32_t room_id,
                              const char* room_name,
                              const char* line,
                              bool is_cloaked,
                              bool is_night,
                              bool is_quiet_room,
                              double now_s);

    // Live-event preemption: bypasses filler cooldown for urgent ship events.
    bool tryEmitEventCallout(uint32_t actor_id,
                             uint32_t room_id,
                             const char* room_name,
                             const OsmEvent& ev,
                             bool is_cloaked,
                             double now_s);

    // Named social-tie banter routed strictly through bubble-only channel & dedup ring.
    bool tryEmitNamedBanter(uint32_t speaker_actor_id,
                            uint32_t room_id,
                            const char* room_name,
                            const std::string& line,
                            bool is_cloaked,
                            bool is_night,
                            bool is_quiet_room,
                            double now_s);

    void clearBubbles();
    void reset();

    const std::string& lastChatterLine() const { return m_lastChatterLine; }
    const DialogueReply& lastReply() const { return m_lastReply; }

private:
    enum class CardMode : uint8_t {
        Closed = 0,
        MainMenu = 1,
        ShipOrderMenu = 2,
        ResponseView = 3
    };

    struct DedupEntry {
        uint64_t hash = 0;
        double emitted_at = -1000.0;
        bool valid = false;
    };

    struct EventCooldownKey {
        uint32_t room_id = 0;
        uint32_t kind = 0;
        bool operator==(const EventCooldownKey& o) const {
            return room_id == o.room_id && kind == o.kind;
        }
    };

    struct EventCooldownHash {
        size_t operator()(const EventCooldownKey& k) const {
            return static_cast<size_t>((static_cast<uint64_t>(k.room_id) << 32) ^ k.kind);
        }
    };

    static uint64_t hashLine(const std::string& line);
    static void copyUtf8(char* dst, size_t cap, const std::string& src);
    static std::string joinLines(const std::vector<std::string>& lines);
    static bool emitBubbleHost(uint32_t actor_id, const char* text, float duration_s, uint32_t style);

    bool isDuplicateRecent(const std::string& line, double now_s) const;
    void recordRecentLine(const std::string& line, double now_s);
    void trackBubbleActor(uint32_t actor_id);
    void dispatchRequest(const std::string& player_input, CardMode target_mode);
    void presentCard(CardMode mode, const std::string& body);
    void presentMainChoices(OsmDialogueCard& card) const;
    void presentOrderChoices(OsmDialogueCard& card) const;

    StructuredDialogueProvider m_defaultProvider;
    DialogueProvider* m_provider = nullptr;
    ChatterMode m_chatterMode = ChatterMode::Normal;

    CardMode m_cardMode = CardMode::Closed;
    OsmShip m_activeShip = 0;
    DialogueRequest m_activeReq;
    DialogueReply m_lastReply;
    std::string m_lastChatterLine;

    uint64_t m_nextRequestId = 1;
    uint64_t m_pendingRequestId = 0;
    bool m_hasPending = false;
    CardMode m_pendingMode = CardMode::MainMenu;

    DedupEntry m_dedupRing[kDedupRingSize];
    uint32_t m_dedupCursor = 0;
    std::unordered_map<uint32_t, double> m_roomLastChatter;
    std::unordered_map<EventCooldownKey, double, EventCooldownHash> m_eventLastCallout;
    std::vector<uint32_t> m_activeBubbleActors;
};

} // namespace npc

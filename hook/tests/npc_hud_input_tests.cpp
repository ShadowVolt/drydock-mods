// SPDX-License-Identifier: MIT
// Headless unit tests for diegetic GL NPC HUD (speech bubbles, prompt, dialogue card) and safe input routing.
#include "check.h"
#include "draw/npc_hud.h"
#include "game/player_input.h"
#include "osm.h"

#include <QCoreApplication>
#include <QKeyEvent>
#include <QObject>
#include <QReadWriteLock>
#include <QString>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>

namespace {

struct RecordedEvent
{
    uint32_t kind = 0;
    uint32_t actorId = 0;
    uint32_t choice = 0;
};

struct MockDesignerView
{
    char pad0[0x10] = {};
    QReadWriteLock interactPromptLock;
    char pad1[0x10] = {};
    QString interactPrompt;
};

OsmDialogueCard makeCard(uint32_t actorId, const char* speaker, const char* subtitle, const char* body, uint32_t choiceCount)
{
    OsmDialogueCard c = {};
    c.size = uint32_t(sizeof(c));
    c.actor_id = actorId;
    if (speaker)
        std::strncpy(c.speaker, speaker, sizeof(c.speaker) - 1);
    if (subtitle)
        std::strncpy(c.subtitle, subtitle, sizeof(c.subtitle) - 1);
    if (body)
        std::strncpy(c.body, body, sizeof(c.body) - 1);
    c.choice_count = choiceCount;
    const char* labels[4] = {"Status / News", "Directions / Tour", "Ship Order", "Chat"};
    for (uint32_t i = 0; i < std::min(choiceCount, 4u); ++i)
        std::strncpy(c.choices[i], labels[i], sizeof(c.choices[i]) - 1);
    return c;
}

bool sendKey(QObject* target, int qtKey, bool autoRepeat = false, QEvent::Type type = QEvent::KeyPress,
             Qt::KeyboardModifiers mods = Qt::NoModifier)
{
    QKeyEvent ev(type, qtKey, mods, QString(), autoRepeat);
    ev.ignore();
    const bool handled = QCoreApplication::sendEvent(target, &ev);
    return handled && ev.isAccepted();
}

} // namespace

TEST(npc_hud_input_e_collision_rule)
{
    // Pure decision helper checks for E collision against stock prompts.
    {
        const auto d = game::PlayerInput::decideInteractE(true, true, false, true, 42u, false);
        CHECK(!d.consume && !d.emitInteract && d.actorId == 0u);
    }
    {
        const auto d = game::PlayerInput::decideInteractE(true, false, true, true, 42u, false);
        CHECK(!d.consume && !d.emitInteract && d.actorId == 0u);
    }
    {
        const auto d = game::PlayerInput::decideInteractE(true, true, true, true, 42u, false);
        CHECK(d.consume && d.emitInteract && d.actorId == 42u);
    }
    {
        const auto d = game::PlayerInput::decideInteractE(true, true, true, false, 42u, false);
        CHECK(!d.consume && !d.emitInteract && d.actorId == 0u);
    }
    {
        const auto d = game::PlayerInput::decideInteractE(true, true, true, true, 42u, true);
        CHECK(!d.consume && !d.emitInteract && d.actorId == 0u);
    }

    // Full path via QReadWriteLock + QString prompt read and QObject event filter.
    draw::NpcHud hud;
    game::PlayerInput input;
    QVector<RecordedEvent> events;
    input.setHooks(&hud, [&](uint32_t kind, uint32_t actorId, uint32_t choice) {
        events.append({kind, actorId, choice});
    });

    MockDesignerView view;
    QObject watched;
    input.installEventFilterOn(&watched);
    hud.setPrompt(QStringLiteral("npc-mod"), 42u, QStringLiteral("E"), QStringLiteral("Talk to Engineer"));

    // Zero offsets or missing lock offset must be guarded safely and never hijack E.
    input.setInteractPromptOffsetsForTest(0, 0);
    view.interactPrompt.clear();
    input.onUpdateInteract(&view, nullptr, nullptr, nullptr, 0u, false, nullptr, 0);
    CHECK(!sendKey(&watched, Qt::Key_E));
    CHECK(events.isEmpty());

    input.setInteractPromptOffsetsForTest(0, int(offsetof(MockDesignerView, interactPrompt)));
    input.onUpdateInteract(&view, nullptr, nullptr, nullptr, 0u, false, nullptr, 0);
    CHECK(!sendKey(&watched, Qt::Key_E));
    CHECK(events.isEmpty());

    // Configure real offsets into MockDesignerView.
    input.setInteractPromptOffsetsForTest(int(offsetof(MockDesignerView, interactPromptLock)),
                                          int(offsetof(MockDesignerView, interactPrompt)));

    // Non-empty stock prompt (door/console/forage): E NOT consumed, no OSM_EVENT_INTERACT.
    view.interactPrompt = QStringLiteral("Open Airlock Door");
    input.onUpdateInteract(&view, nullptr, nullptr, nullptr, 0u, true, nullptr, 0);
    CHECK(!sendKey(&watched, Qt::Key_E));
    CHECK(events.isEmpty());

    view.interactPrompt = QStringLiteral("Forage Berries");
    input.onUpdateInteract(&view, nullptr, nullptr, nullptr, 0u, true, nullptr, 0);
    CHECK(!sendKey(&watched, Qt::Key_E));
    CHECK(events.isEmpty());

    // Empty stock prompt + active NPC prompt: E consumed, emits OSM_EVENT_INTERACT.
    view.interactPrompt.clear();
    input.onUpdateInteract(&view, nullptr, nullptr, nullptr, 0u, false, nullptr, 0);
    CHECK(sendKey(&watched, Qt::Key_E));
    CHECK(events.size() == 1);
    if (events.size() == 1) {
        CHECK(events[0].kind == OSM_EVENT_INTERACT);
        CHECK(events[0].actorId == 42u);
        CHECK(events[0].choice == 0u);
    }

    // Auto-repeat E and modified E (Alt+E, Ctrl+E) do not consume or emit.
    CHECK(!sendKey(&watched, Qt::Key_E, true));
    CHECK(!sendKey(&watched, Qt::Key_E, false, QEvent::KeyPress, Qt::AltModifier));
    CHECK(!sendKey(&watched, Qt::Key_E, false, QEvent::KeyPress, Qt::ControlModifier));
    CHECK(events.size() == 1);

    input.removeEventFilter();
}

TEST(npc_hud_input_fallback_keys)
{
    draw::NpcHud hud;
    game::PlayerInput input;
    QVector<RecordedEvent> events;
    input.setHooks(&hud, [&](uint32_t kind, uint32_t actorId, uint32_t choice) {
        events.append({kind, actorId, choice});
    });

    CHECK(input.fallbackInteractKey() == Qt::Key_B);
    for (int k : {int(Qt::Key_B), int(Qt::Key_K), int(Qt::Key_L), int(Qt::Key_N), int(Qt::Key_F6), int(Qt::Key_F11)}) {
        CHECK(game::PlayerInput::isAllowedFallbackKey(k));
        input.setFallbackInteractKey(k);
        CHECK(input.fallbackInteractKey() == k);
    }
    input.setFallbackInteractKey(Qt::Key_K);
    for (int bad : {int(Qt::Key_F), int(Qt::Key_T), int(Qt::Key_H), int(Qt::Key_E), int(Qt::Key_1), int(Qt::Key_Escape), 0}) {
        CHECK(!game::PlayerInput::isAllowedFallbackKey(bad));
        input.setFallbackInteractKey(bad);
        CHECK(input.fallbackInteractKey() == Qt::Key_K);
    }

    input.setFallbackInteractKey(Qt::Key_B);
    QObject watched;
    input.installEventFilterOn(&watched);

    // Without active NPC prompt, fallback B passes through untouched.
    CHECK(!sendKey(&watched, Qt::Key_B));
    CHECK(events.isEmpty());

    // With active NPC prompt (even if stock prompt is non-empty), B fires OSM_EVENT_INTERACT, F/T/H pass through.
    MockDesignerView view;
    view.interactPrompt = QStringLiteral("Helm Console");
    input.setInteractPromptOffsetsForTest(int(offsetof(MockDesignerView, interactPromptLock)),
                                          int(offsetof(MockDesignerView, interactPrompt)));
    input.onUpdateInteract(&view, nullptr, nullptr, nullptr, 0u, true, nullptr, 0);
    hud.setPrompt(QStringLiteral("npc-mod"), 99u, QStringLiteral("E"), QStringLiteral("Speak"));

    CHECK(!sendKey(&watched, Qt::Key_F));
    CHECK(!sendKey(&watched, Qt::Key_T));
    CHECK(!sendKey(&watched, Qt::Key_H));
    CHECK(events.isEmpty());

    CHECK(sendKey(&watched, Qt::Key_B));
    CHECK(events.size() == 1);
    if (events.size() == 1) {
        CHECK(events[0].kind == OSM_EVENT_INTERACT);
        CHECK(events[0].actorId == 99u);
        CHECK(events[0].choice == 0u);
    }

    // Auto-repeat B and modified fallback presses (Ctrl+B, Alt+F6) must not consume or emit.
    CHECK(!sendKey(&watched, Qt::Key_B, true));
    CHECK(!sendKey(&watched, Qt::Key_B, false, QEvent::KeyPress, Qt::ControlModifier));
    input.setFallbackInteractKey(Qt::Key_F6);
    CHECK(!sendKey(&watched, Qt::Key_F6, false, QEvent::KeyPress, Qt::AltModifier));
    CHECK(events.size() == 1);

    input.removeEventFilter();
}

TEST(npc_hud_input_dialogue_card_keys)
{
    draw::NpcHud hud;
    game::PlayerInput input;
    QVector<RecordedEvent> events;
    input.setHooks(&hud, [&](uint32_t kind, uint32_t actorId, uint32_t choice) {
        events.append({kind, actorId, choice});
    });

    QObject watched;
    input.installEventFilterOn(&watched);

    // When no card is open, 1-4 and Esc pass through untouched.
    for (int k : {int(Qt::Key_1), int(Qt::Key_2), int(Qt::Key_3), int(Qt::Key_4), int(Qt::Key_Escape)})
        CHECK(!sendKey(&watched, k));
    CHECK(events.isEmpty());

    // Open card for actor 77.
    const OsmDialogueCard card = makeCard(77u, "Ensign Kira", "Chief Engineer - Steady", "Reactor holding at 98%.", 4u);
    const uint32_t cardId = hud.openCard(QStringLiteral("npc-mod"), &card);
    CHECK(cardId != 0u);
    CHECK(hud.hasActiveCard());
    CHECK(hud.activeCardActor() == 77u);

    // Another mod cannot close npc-mod's card.
    hud.closeCard(QStringLiteral("other-mod"));
    CHECK(hud.hasActiveCard());

    // 1-4 intercepted and emit OSM_EVENT_UI_CHOICE 1..4.
    const int digitKeys[4] = {Qt::Key_1, Qt::Key_2, Qt::Key_3, Qt::Key_4};
    for (int i = 0; i < 4; ++i) {
        CHECK(sendKey(&watched, digitKeys[i]));
    }
    // Combat keys F/T/H still pass through untouched while card is open.
    CHECK(!sendKey(&watched, Qt::Key_F));
    CHECK(!sendKey(&watched, Qt::Key_T));
    CHECK(!sendKey(&watched, Qt::Key_H));

    // Modified choice keys and Esc pass through untouched while a card is open.
    CHECK(!sendKey(&watched, Qt::Key_1, false, QEvent::KeyPress, Qt::ControlModifier));
    CHECK(!sendKey(&watched, Qt::Key_Escape, false, QEvent::KeyPress, Qt::MetaModifier));
    CHECK(hud.hasActiveCard());

    // Esc closes card and emits OSM_EVENT_UI_CHOICE 0.
    CHECK(sendKey(&watched, Qt::Key_Escape));
    CHECK(!hud.hasActiveCard());

    CHECK(events.size() == 5);
    if (events.size() == 5) {
        for (int i = 0; i < 4; ++i) {
            CHECK(events[i].kind == OSM_EVENT_UI_CHOICE);
            CHECK(events[i].actorId == 77u);
            CHECK(events[i].choice == uint32_t(i + 1));
        }
        CHECK(events[4].kind == OSM_EVENT_UI_CHOICE);
        CHECK(events[4].actorId == 77u);
        CHECK(events[4].choice == 0u);
    }

    // After Esc closed the card, 1-4 and Esc pass through untouched again.
    events.clear();
    for (int k : {int(Qt::Key_1), int(Qt::Key_2), int(Qt::Key_3), int(Qt::Key_4), int(Qt::Key_Escape)})
        CHECK(!sendKey(&watched, k));
    CHECK(events.isEmpty());

    // Partial/invalid card size & oversized choice_count clamped safely.
    OsmDialogueCard tiny = {};
    tiny.size = 2u;
    CHECK(hud.openCard(QStringLiteral("npc-mod"), &tiny) == 0u);

    OsmDialogueCard many = makeCard(88u, "Cap", "Officer", "Hello.", 9u);
    CHECK(hud.openCard(QStringLiteral("npc-mod"), &many) != 0u);
    CHECK(hud.activeCard().choiceCount == 4u);
    const uint64_t firstCardId = hud.activeCard().cardId;
    OsmDialogueCard replacement = makeCard(89u, "XO", "Officer", "Report ready.", 2u);
    CHECK(hud.openCard(QStringLiteral("npc-mod"), &replacement) != 0u);
    const uint64_t secondCardId = hud.activeCard().cardId;
    CHECK(secondCardId != firstCardId);
    // Atomic dismissCardIfId must reject stale IDs and preserve the newly opened card.
    CHECK(!hud.dismissCardIfId(firstCardId));
    CHECK(hud.hasActiveCard());
    CHECK(hud.activeCardActor() == 89u);
    // Keys 3 and 4 MUST pass through unconsumed and emit zero events on a 2-choice card.
    events.clear();
    CHECK(!sendKey(&watched, Qt::Key_3));
    CHECK(!sendKey(&watched, Qt::Key_4));
    CHECK(events.isEmpty());
    CHECK(sendKey(&watched, Qt::Key_1));
    CHECK(sendKey(&watched, Qt::Key_2));
    CHECK(events.size() == 2 && events[0].choice == 1u && events[1].choice == 2u);
    CHECK(hud.dismissCardIfId(secondCardId));
    CHECK(!hud.hasActiveCard());

    input.removeEventFilter();
}

TEST(npc_hud_input_auto_dismiss)
{
    draw::NpcHud hud;
    game::PlayerInput input;
    QVector<RecordedEvent> events;
    input.setHooks(&hud, [&](uint32_t kind, uint32_t actorId, uint32_t choice) {
        events.append({kind, actorId, choice});
    });

    const float npcPos[3] = {0.f, 0.f, 0.f};
    hud.setActorAnchor(10u, npcPos, QStringLiteral("bridge"));
    const OsmDialogueCard card = makeCard(10u, "Navigator", "Helm", "Course plotted.", 2u);

    // Within range, not in combat, no modal UI: card remains open.
    CHECK(hud.openCard(QStringLiteral("npc-mod"), &card) != 0u);
    OsmPlayerView view = {};
    view.size = uint32_t(sizeof(view));
    view.pos[0] = 5.f;
    input.updatePlayerView(view);
    input.setAutoDismissState(false, false);
    input.evaluateAutoDismiss();
    CHECK(hud.hasActiveCard());
    CHECK(events.isEmpty());

    // Out of range: auto-dismisses and emits OSM_EVENT_UI_CHOICE(10, 0).
    view.pos[0] = draw::NpcHud::kCardDismissRangeFt + 5.f;
    input.updatePlayerView(view);
    input.evaluateAutoDismiss();
    CHECK(!hud.hasActiveCard());
    CHECK(events.size() == 1);
    if (events.size() == 1) {
        CHECK(events[0].kind == OSM_EVENT_UI_CHOICE);
        CHECK(events[0].actorId == 10u);
        CHECK(events[0].choice == 0u);
    }

    // Combat: auto-dismisses.
    events.clear();
    view.pos[0] = 2.f;
    input.updatePlayerView(view);
    CHECK(hud.openCard(QStringLiteral("npc-mod"), &card) != 0u);
    input.setAutoDismissState(true, false);
    input.evaluateAutoDismiss();
    CHECK(!hud.hasActiveCard());
    CHECK(events.size() == 1 && events[0].choice == 0u);

    // Modal UI: auto-dismisses.
    events.clear();
    input.setAutoDismissState(false, true);
    CHECK(hud.openCard(QStringLiteral("npc-mod"), &card) != 0u);
    input.evaluateAutoDismiss();
    CHECK(!hud.hasActiveCard());
    CHECK(events.size() == 1 && events[0].choice == 0u);
}

TEST(npc_hud_input_stop_mod_isolation)
{
    // stopMod / clearForMod clears only the owning mod's prompt, card, and bubbles.
    draw::NpcHud hud;
    double now = 1.0;
    hud.setClock([&] { return now; });

    hud.setPrompt(QStringLiteral("modA"), 1u, QStringLiteral("E"), QStringLiteral("Talk A"));
    const OsmDialogueCard cardA = makeCard(1u, "Alice", "Crew", "Hi from A", 2u);
    CHECK(hud.openCard(QStringLiteral("modA"), &cardA) != 0u);
    CHECK(hud.speechBubble(QStringLiteral("modA"), 1u, QStringLiteral("Bubble A1"), 5.f, 0u) != 0u);
    CHECK(hud.speechBubble(QStringLiteral("modA"), 2u, QStringLiteral("Bubble A2"), 5.f, 0u) != 0u);
    CHECK(hud.speechBubble(QStringLiteral("modB"), 1u, QStringLiteral("Bubble B1"), 5.f, 0u) != 0u);
    CHECK(hud.speechBubble(QStringLiteral("modB"), 3u, QStringLiteral("Bubble B2"), 5.f, 0u) != 0u);

    hud.stopMod(QStringLiteral("modA"));
    CHECK(!hud.hasActivePrompt());
    CHECK(hud.activePromptActor() == 0u);
    CHECK(!hud.hasActiveCard());
    const auto remaining = hud.liveBubbles();
    CHECK(remaining.size() == 2);
    for (const auto& b : remaining)
        CHECK(b.modId == QStringLiteral("modB"));

    // Prompt owned by modB survives clearForMod("modA").
    hud.setPrompt(QStringLiteral("modB"), 55u, QStringLiteral("E"), QStringLiteral("Talk B"));
    hud.clearForMod(QStringLiteral("modA"));
    CHECK(hud.activePromptActor() == 55u);
    hud.clearForMod(QStringLiteral("modB"));
    CHECK(!hud.hasActivePrompt());
    CHECK(hud.liveBubbles().isEmpty());
}

TEST(npc_hud_input_bubble_cap_and_expiry)
{
    draw::NpcHud hud;
    double now = 10.0;
    hud.setClock([&] { return now; });

    // Empty/whitespace bubble rejected.
    CHECK(hud.speechBubble(QStringLiteral("m"), 1u, QStringLiteral("   "), 3.f, 0u) == 0u);

    const uint32_t cap = draw::NpcHud::kDefaultMaxBubblesPerRoom;
    const QString bridge = QStringLiteral("bridge");
    const float origin[3] = {0.f, 0.f, 0.f};
    for (uint32_t i = 1; i <= cap + 3u; ++i) {
        hud.setActorAnchor(i, origin, bridge);
        now += 0.1;
        CHECK(hud.speechBubble(QStringLiteral("m"), i, QStringLiteral("Line %1").arg(i), 5.f, 0u) != 0u);
    }

    auto live = hud.liveBubbles();
    CHECK(uint32_t(live.size()) == cap);
    // Oldest 3 actors (1, 2, 3) dropped; newest remain.
    for (const auto& b : live)
        CHECK(b.actorId >= 4u);

    // Bubble in a different room does not evict bridge bubbles.
    hud.setActorAnchor(50u, origin, QStringLiteral("cargo"));
    CHECK(hud.speechBubble(QStringLiteral("m"), 50u, QStringLiteral("Cargo check"), 10.f, 0u) != 0u);
    int bridgeCount = 0;
    int cargoCount = 0;
    for (const auto& b : hud.liveBubbles()) {
        if (b.roomKey == bridge) ++bridgeCount;
        else if (b.roomKey == QStringLiteral("cargo")) ++cargoCount;
    }
    CHECK(uint32_t(bridgeCount) == cap);
    CHECK(cargoCount == 1);

    // Replacing same (modId, actorId) updates text without inflating room count.
    CHECK(hud.speechBubble(QStringLiteral("m"), 50u, QStringLiteral("Cargo updated"), 10.f, 1u) != 0u);
    cargoCount = 0;
    QString cargoText;
    for (const auto& b : hud.liveBubbles()) {
        if (b.roomKey == QStringLiteral("cargo")) {
            ++cargoCount;
            cargoText = b.text;
        }
    }
    CHECK(cargoCount == 1);
    CHECK(cargoText == QStringLiteral("Cargo updated"));

    // Advance past bridge bubbles' 5s expiry while cargo's 10s bubble stays live.
    now += 6.0;
    live = hud.liveBubbles();
    CHECK(live.size() == 1 && live[0].actorId == 50u);

    // Distance fade curve sanity.
    CHECK(std::fabs(draw::NpcHud::distanceFade(0.f) - 1.f) < 1e-4f);
    CHECK(std::fabs(draw::NpcHud::distanceFade(draw::NpcHud::kBubbleFadeStartFt) - 1.f) < 1e-4f);
    const float mid = (draw::NpcHud::kBubbleFadeStartFt + draw::NpcHud::kBubbleMaxDistanceFt) * 0.5f;
    const float midFade = draw::NpcHud::distanceFade(mid);
    CHECK(midFade > 0.4f && midFade < 0.6f);
    CHECK(draw::NpcHud::distanceFade(draw::NpcHud::kBubbleMaxDistanceFt) == 0.f);
    CHECK(draw::NpcHud::distanceFade(draw::NpcHud::kBubbleMaxDistanceFt + 20.f) == 0.f);
    CHECK(draw::NpcHud::distanceFade(std::numeric_limits<float>::quiet_NaN()) == 0.f);

    // Short bubble (durationS = 0.25f) starts inside the fade-out tail and decays cleanly to zero.
    const double shortStart = 100.0;
    now = shortStart;
    const uint32_t shortId = hud.speechBubble(QStringLiteral("m"), 61u, QStringLiteral("Hi"), 0.25f, 0u);
    CHECK(shortId != 0u);
    const auto shortLive = hud.liveBubbles(shortStart);
    double shortExpires = 0.0;
    for (const auto& b : shortLive) {
        if (b.id == shortId)
            shortExpires = b.expiresAt;
    }
    CHECK(shortExpires > shortStart);
    const float f0 = draw::NpcHud::timeFade(shortStart, shortExpires);
    const float fMid = draw::NpcHud::timeFade(shortStart + 0.125, shortExpires);
    const float fEnd = draw::NpcHud::timeFade(shortExpires, shortExpires);
    CHECK(f0 > 0.f && f0 < 1.f);
    CHECK(fMid > 0.f && fMid < f0);
    CHECK(fEnd == 0.f);
}

TEST(npc_hud_input_player_view_and_filter_cleanup)
{
    draw::NpcHud hud;
    game::PlayerInput input;
    OsmPlayerView src = {};
    src.size = uint32_t(sizeof(src));
    src.parent_kind = OSM_FRAME_SHIP;
    src.parent_handle = 17u;
    src.pos[0] = 1.f; src.pos[1] = 2.f; src.pos[2] = 3.f;
    src.eye[0] = 1.f; src.eye[1] = 2.f; src.eye[2] = 8.2f;
    src.look[0] = 0.f; src.look[1] = 1.f; src.look[2] = 0.f;
    std::strncpy(src.room_name, "Bridge", sizeof(src.room_name) - 1);
    src.flags = 3u;
    input.updatePlayerView(src);

    // Partial output struct respects leading `size` and never writes past it.
    unsigned char buf[sizeof(OsmPlayerView)] = {};
    std::memset(buf, 0xA5, sizeof(buf));
    uint32_t partialSize = 12u;
    std::memcpy(buf, &partialSize, sizeof(partialSize));
    CHECK(input.playerView(reinterpret_cast<OsmPlayerView*>(buf)) == 1u);
    uint32_t outSize = 0, outKind = 0, outHandle = 0;
    std::memcpy(&outSize, buf, 4);
    std::memcpy(&outKind, buf + 4, 4);
    std::memcpy(&outHandle, buf + 8, 4);
    CHECK(outSize == 12u && outKind == OSM_FRAME_SHIP && outHandle == 17u);
    CHECK(buf[12] == 0xA5);

    // Full query.
    OsmPlayerView full = {};
    full.size = uint32_t(sizeof(full));
    CHECK(input.playerView(&full) == 1u);
    CHECK(full.pos[2] == 3.f && full.eye[2] == 8.2f && full.look[1] == 1.f);
    CHECK(std::strcmp(full.room_name, "Bridge") == 0);
    CHECK(full.flags == 3u);

    // Destroying watched QObject before PlayerInput must be safe (QPointer).
    {
        auto ephemeral = std::make_unique<QObject>();
        input.installEventFilterOn(ephemeral.get());
        ephemeral.reset();
    }
    input.removeEventFilter();

    // Headless renderOverlay without GL context is a safe no-op.
    hud.renderOverlay(nullptr, false);
    hud.renderOverlay(nullptr, true);
}

TEST(npc_hud_input_shaders_gl150)
{
    const char* shaders[4] = {
        draw::NpcHud::bubbleVertexShaderSource(),
        draw::NpcHud::bubbleFragmentShaderSource(),
        draw::NpcHud::hudVertexShaderSource(),
        draw::NpcHud::hudFragmentShaderSource(),
    };
    for (const char* src : shaders) {
        CHECK(src != nullptr);
        if (!src)
            continue;
        CHECK(std::strstr(src, "#version 150") != nullptr);
        CHECK(std::strstr(src, "layout(location") == nullptr);
        CHECK(std::strstr(src, "glVertexAttribDivisor") == nullptr);
    }
}

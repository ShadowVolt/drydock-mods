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
    input.onRenderInteractPrompt(&view);
    CHECK(!sendKey(&watched, Qt::Key_E));
    CHECK(events.isEmpty());

    input.setInteractPromptOffsetsForTest(0, int(offsetof(MockDesignerView, interactPrompt)));
    input.onRenderInteractPrompt(&view);
    CHECK(!sendKey(&watched, Qt::Key_E));
    CHECK(events.isEmpty());

    // Configure real offsets into MockDesignerView.
    input.setInteractPromptOffsetsForTest(int(offsetof(MockDesignerView, interactPromptLock)),
                                          int(offsetof(MockDesignerView, interactPrompt)));

    // Non-empty stock prompt (door/console/forage): E NOT consumed, no OSM_EVENT_INTERACT.
    view.interactPrompt = QStringLiteral("Open Airlock Door");
    input.onRenderInteractPrompt(&view);
    CHECK(!sendKey(&watched, Qt::Key_E));
    CHECK(events.isEmpty());

    view.interactPrompt = QStringLiteral("Forage Berries");
    input.onRenderInteractPrompt(&view);
    CHECK(!sendKey(&watched, Qt::Key_E));
    CHECK(events.isEmpty());

    // Empty stock prompt + active NPC prompt: E consumed, emits OSM_EVENT_INTERACT.
    view.interactPrompt.clear();
    input.onRenderInteractPrompt(&view);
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
    input.onRenderInteractPrompt(&view);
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

TEST(npc_hud_input_camera_frame_pitch_and_persistence)
{
    auto nearF = [](float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; };
    auto makeCameraModel = [](double pitchRad, double camX, double camY, double camZ, double out[16]) {
        // Upright camera looking toward +Y, pitched upward by +pitchRad (negative = looking down).
        // row0 (+X_eye) = (1, 0, 0)
        // row1 (+Y_eye) = (0, -sin(pitch), cos(pitch))
        // row2 (+Z_eye) = (0, -cos(pitch), -sin(pitch)) so -Z_eye = (0, cos(pitch), sin(pitch))
        const double c = std::cos(pitchRad);
        const double s = std::sin(pitchRad);
        std::memset(out, 0, 16 * sizeof(double));
        out[0] = 1.0;
        out[5] = -s;
        out[6] = -c;
        out[9] = c;
        out[10] = -s;
        out[15] = 1.0;
        // T = -R * eye
        out[12] = -(out[0] * camX + out[4] * camY + out[8] * camZ);
        out[13] = -(out[1] * camX + out[5] * camY + out[9] * camZ);
        out[14] = -(out[2] * camX + out[6] * camY + out[10] * camZ);
    };

    const double identityPose[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        10, 20, 30, 1,
    };

    game::PlayerInput input;
    input.setPlace(OSM_FRAME_WORLD, 0u, identityPose);

    // Pitched down 45 degrees from eye (10.5, 20.25, 35.4).
    const double down45 = -3.14159265358979323846 / 4.0;
    double modelDown[16] = {};
    makeCameraModel(down45, 10.5, 20.25, 35.4, modelDown);
    input.setCameraFrame(OSM_FRAME_WORLD, 0u, modelDown);

    OsmPlayerView pv = {};
    pv.size = sizeof(pv);
    CHECK(input.playerView(&pv) == 1u);
    CHECK(nearF(pv.pos[0], 10.f) && nearF(pv.pos[1], 20.f) && nearF(pv.pos[2], 30.f)); // feet preserved from setPlace
    CHECK(nearF(pv.eye[0], 10.5f) && nearF(pv.eye[1], 20.25f) && nearF(pv.eye[2], 35.4f));
    CHECK(nearF(pv.look[0], 0.f) && nearF(pv.look[1], float(std::cos(down45))) && nearF(pv.look[2], float(std::sin(down45))));

    // Subsequent setPlace in the same frame updates feet pos without clobbering the pitched ray back to horizontal.
    const double movedPose[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        11, 22, 30, 1,
    };
    input.setPlace(OSM_FRAME_WORLD, 0u, movedPose);
    CHECK(input.playerView(&pv) == 1u);
    CHECK(nearF(pv.pos[0], 11.f) && nearF(pv.pos[1], 22.f) && nearF(pv.pos[2], 30.f));
    CHECK(nearF(pv.eye[0], 10.5f) && nearF(pv.eye[1], 20.25f) && nearF(pv.eye[2], 35.4f));
    CHECK(nearF(pv.look[2], float(std::sin(down45))));

    // Pitched up 30 degrees (within 1st-person eye tolerance of head at (11, 22, 32.5)).
    const double up30 = 3.14159265358979323846 / 6.0;
    double modelUp[16] = {};
    makeCameraModel(up30, 12.0, 21.0, 34.0, modelUp);
    input.setCameraFrame(OSM_FRAME_WORLD, 0u, modelUp);
    CHECK(input.playerView(&pv) == 1u);
    CHECK(nearF(pv.eye[0], 12.f) && nearF(pv.eye[1], 21.f) && nearF(pv.eye[2], 34.f));
    CHECK(nearF(pv.look[0], 0.f) && nearF(pv.look[1], float(std::cos(up30))) && nearF(pv.look[2], float(std::sin(up30))));

    // 3rd-person camera pulled 10 ft behind & 4 ft above keeps eye anchored at player's head while preserving pitched look.
    double model3rd[16] = {};
    makeCameraModel(up30, 11.0, 12.0, 36.5, model3rd);
    input.setCameraFrame(OSM_FRAME_WORLD, 0u, model3rd);
    input.setPlace(OSM_FRAME_WORLD, 0u, movedPose);
    CHECK(input.playerView(&pv) == 1u);
    CHECK(nearF(pv.eye[0], 11.f) && nearF(pv.eye[1], 22.f) && nearF(pv.eye[2], 30.f + float(game::PlayerInput::kEyeHeightFt)));
    CHECK(nearF(pv.look[1], float(std::cos(up30))) && nearF(pv.look[2], float(std::sin(up30))));

    // Degenerate / non-finite camera matrix is ignored cleanly.
    double badMat[16] = {};
    std::memcpy(badMat, modelDown, sizeof(badMat));
    badMat[6] = std::numeric_limits<double>::quiet_NaN();
    input.setCameraFrame(OSM_FRAME_WORLD, 0u, badMat);
    CHECK(input.playerView(&pv) == 1u);
    CHECK(nearF(pv.look[2], float(std::sin(up30))));

    // Switching frame kind resets cached camera frame back to setPlace fallback until updated for the new frame.
    input.setPlace(OSM_FRAME_SHIP, 5u, identityPose);
    CHECK(input.playerView(&pv) == 1u);
    CHECK(nearF(pv.eye[2], 30.f + float(game::PlayerInput::kEyeHeightFt)));
    CHECK(nearF(pv.look[1], 1.f) && nearF(pv.look[2], 0.f));

    // setCameraFrame for a different frame does not overwrite the active frame.
    input.setCameraFrame(OSM_FRAME_WORLD, 0u, modelDown);
    CHECK(input.playerView(&pv) == 1u);
    CHECK(nearF(pv.look[1], 1.f) && nearF(pv.look[2], 0.f));
}

TEST(batched_sync_anchors_updates_bubbles_cards_and_prunes)
{
    auto nearF = [](float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; };
    draw::NpcHud hud;
    double now = 10.0;
    hud.setClock([&] { return now; });

    const QString m1 = QStringLiteral("m1");
    const QString m2 = QStringLiteral("m2");
    const QString roomA = QStringLiteral("3:0");
    const QString roomB = QStringLiteral("1:5");

    // 1. Seed anchors across two rooms for m1 and one room for m2.
    const draw::NpcHud::AnchorUpdate batch1[2] = {
        {10u, {1.f, 2.f, 3.f}},
        {20u, {4.f, 5.f, 6.f}},
    };
    const draw::NpcHud::AnchorUpdate otherRoom[1] = {
        {30u, {7.f, 8.f, 9.f}},
    };
    const draw::NpcHud::AnchorUpdate otherMod[1] = {
        {40u, {11.f, 12.f, 13.f}},
    };
    hud.syncAnchorsForMod(m1, roomA, batch1, 2u);
    hud.syncAnchorsForMod(m1, roomB, otherRoom, 1u);
    hud.syncAnchorsForMod(m2, roomA, otherMod, 1u);

    // 2. Open speech bubbles on actors 10, 20, 30, 40, a prompt on actor 20, and a dialogue card on actor 10.
    CHECK(hud.speechBubble(m1, 10u, QStringLiteral("Hello 10"), 5.f, 0u) != 0u);
    CHECK(hud.speechBubble(m1, 20u, QStringLiteral("Hello 20"), 5.f, 0u) != 0u);
    CHECK(hud.speechBubble(m1, 30u, QStringLiteral("Hello 30"), 5.f, 0u) != 0u);
    CHECK(hud.speechBubble(m2, 40u, QStringLiteral("Hello 40"), 5.f, 0u) != 0u);
    hud.setPrompt(m1, 20u, QStringLiteral("E"), QStringLiteral("Talk to 20"));
    const OsmDialogueCard card10 = makeCard(10u, "Speaker 10", "Crew", "Initial line.", 2u);
    CHECK(hud.openCard(m1, &card10) != 0u);

    // 3. Sync m1 in roomA with only actor 10 at a new position (dropping actor 20).
    const draw::NpcHud::AnchorUpdate batch2[1] = {
        {10u, {5.f, 6.f, 7.f}},
    };
    hud.syncAnchorsForMod(m1, roomA, batch2, 1u);

    // 4. Verify card & bubble updates for actor 10, pruning of actor 20, and isolation of roomB / m2.
    CHECK(hud.hasActiveCard());
    const draw::NpcHud::CardEntry activeCard = hud.activeCard();
    CHECK(activeCard.actorId == 10u && activeCard.hasAnchor);
    CHECK(nearF(activeCard.anchorPos[0], 5.f) && nearF(activeCard.anchorPos[1], 6.f) && nearF(activeCard.anchorPos[2], 7.f));
    CHECK(!hud.hasActivePrompt());
    CHECK(hud.activePromptActor() == 0u);

    auto findBubble = [](const QVector<draw::NpcHud::BubbleEntry>& list, const QString& mod, uint32_t actorId) -> const draw::NpcHud::BubbleEntry* {
        for (const auto& b : list) {
            if (b.modId == mod && b.actorId == actorId)
                return &b;
        }
        return nullptr;
    };

    const auto live1 = hud.liveBubbles(now);
    CHECK(live1.size() == 3);
    const auto* b10 = findBubble(live1, m1, 10u);
    const auto* b20 = findBubble(live1, m1, 20u);
    const auto* b30 = findBubble(live1, m1, 30u);
    const auto* b40 = findBubble(live1, m2, 40u);
    CHECK(b10 != nullptr && b10->hasPos && b10->roomKey == roomA);
    if (b10)
        CHECK(nearF(b10->pos[0], 5.f) && nearF(b10->pos[1], 6.f) && nearF(b10->pos[2], 7.f));
    CHECK(b20 == nullptr);
    CHECK(b30 != nullptr && b30->hasPos && b30->roomKey == roomB);
    if (b30)
        CHECK(nearF(b30->pos[0], 7.f) && nearF(b30->pos[1], 8.f) && nearF(b30->pos[2], 9.f));
    CHECK(b40 != nullptr && b40->hasPos && b40->roomKey == roomA);
    if (b40)
        CHECK(nearF(b40->pos[0], 11.f) && nearF(b40->pos[1], 12.f) && nearF(b40->pos[2], 13.f));

    // Actor 20's anchor was pruned: a new bubble for actor 20 has no anchor position.
    CHECK(hud.speechBubble(m1, 20u, QStringLiteral("After prune"), 5.f, 0u) != 0u);
    const auto live1b = hud.liveBubbles(now);
    const auto* b20After = findBubble(live1b, m1, 20u);
    CHECK(b20After != nullptr && !b20After->hasPos);

    // 5. Empty frame sync for m1 in roomA prunes actor 10's anchor, bubble, and prompt while keeping roomB and m2 intact.
    hud.setPrompt(m1, 10u, QStringLiteral("E"), QStringLiteral("Talk to 10"));
    hud.syncAnchorsForMod(m1, roomA, nullptr, 0u);
    CHECK(!hud.hasActivePrompt());

    const auto live2 = hud.liveBubbles(now);
    CHECK(findBubble(live2, m1, 10u) == nullptr);
    const auto* b30After = findBubble(live2, m1, 30u);
    const auto* b40After = findBubble(live2, m2, 40u);
    CHECK(b30After != nullptr && b30After->hasPos && b30After->roomKey == roomB);
    CHECK(b40After != nullptr && b40After->hasPos && b40After->roomKey == roomA);

    // Confirm actor 10's anchor is gone while actor 30's anchor in roomB still exists.
    const OsmDialogueCard card10Again = makeCard(10u, "Speaker 10", "Crew", "No anchor.", 1u);
    CHECK(hud.openCard(m1, &card10Again) != 0u);
    CHECK(!hud.activeCard().hasAnchor);
    const OsmDialogueCard card30 = makeCard(30u, "Speaker 30", "Crew", "Still anchored.", 1u);
    CHECK(hud.openCard(m1, &card30) != 0u);
    CHECK(hud.activeCard().hasAnchor);
    CHECK(nearF(hud.activeCard().anchorPos[0], 7.f) && nearF(hud.activeCard().anchorPos[1], 8.f) && nearF(hud.activeCard().anchorPos[2], 9.f));

    // Empty-modId fallback sync updates bubbles without a scoped anchor, without clobbering scoped anchors.
    const draw::NpcHud::AnchorUpdate fallbackBatch[2] = {
        {50u, {21.f, 22.f, 23.f}},
        {40u, {99.f, 99.f, 99.f}},
    };
    CHECK(hud.speechBubble(m1, 50u, QStringLiteral("Fallback 50"), 5.f, 0u) != 0u);
    hud.syncAnchorsForMod(QString(), roomA, fallbackBatch, 2u);
    const auto live3 = hud.liveBubbles(now);
    const auto* b50 = findBubble(live3, m1, 50u);
    const auto* b40Scoped = findBubble(live3, m2, 40u);
    CHECK(b50 != nullptr && b50->hasPos && b50->roomKey == roomA);
    if (b50)
        CHECK(nearF(b50->pos[0], 21.f) && nearF(b50->pos[1], 22.f) && nearF(b50->pos[2], 23.f));
    CHECK(b40Scoped != nullptr && b40Scoped->hasPos);
    if (b40Scoped)
        CHECK(nearF(b40Scoped->pos[0], 11.f) && nearF(b40Scoped->pos[1], 12.f) && nearF(b40Scoped->pos[2], 13.f));
}

// SPDX-License-Identifier: MIT
// Player gaze/view query and non-pausing interact/dialogue key hooks (OSM API 1.3, uses: "ui").
#pragma once

#include "osm.h"

#include <QMutex>

#include <cstdint>
#include <functional>
#include <memory>

class Binding;
class QObject;

namespace draw {
class NpcHud;
}

namespace game {

class PlayerInput
{
public:
    using UiEventFn = std::function<void(uint32_t kind, uint32_t actorId, uint32_t choice)>;
    using UiOwnedEventFn = std::function<void(const QString& ownerMod, uint32_t kind, uint32_t actorId, uint32_t choice)>;

    struct InteractDecision
    {
        bool consume = false;
        bool emitInteract = false;
        uint32_t actorId = 0;
    };

    struct KeyDecision
    {
        bool consume = false;
        bool emitEvent = false;
        bool closeCard = false;
        uint32_t eventKind = 0;
        uint32_t actorId = 0;
        uint32_t choice = 0;
    };

    PlayerInput();
    ~PlayerInput();
    PlayerInput(const PlayerInput&) = delete;
    PlayerInput& operator=(const PlayerInput&) = delete;

    void bind(const Binding& game);
    void clearBinding();
    void setHooks(draw::NpcHud* hud, UiEventFn emitUiEvent);
    void setOwnedHooks(draw::NpcHud* hud, UiOwnedEventFn emitUiEvent);
    void setFallbackInteractKey(int qtKey);
    int fallbackInteractKey() const;

    uint32_t playerView(OsmPlayerView* out) const;
    void onRenderInteractPrompt(void* designerView);
    void onUpdateInteract(void* designerView, void* person, void* inputs, const void* targetId,
                          uint32_t context, bool canInteract, const void* loc, int mode);

    // Event-filter lifecycle and state update helpers (thread-safe, headless-testable).
    void installEventFilterOn(QObject* view);
    void removeEventFilter();
    void updatePlayerView(const OsmPlayerView& view);
    void setAutoDismissState(bool inCombat, bool modalUiOpen);
    void evaluateAutoDismiss();
    void setInteractPromptOffsetsForTest(int lockOffset, int promptOffset);

    // Pure-data testable event decision helpers.
    static bool isAllowedFallbackKey(int qtKey);
    static InteractDecision decideInteractE(bool ePressed,
                                            bool hasValidStockPromptRead,
                                            bool stockPromptEmpty,
                                            bool npcPromptActive,
                                            uint32_t npcActorId,
                                            bool cardOpen);
    static KeyDecision decideKeyEvent(int qtKey,
                                      bool isPress,
                                      bool isAutoRepeat,
                                      int fallbackKey,
                                      bool cardOpen,
                                      uint32_t cardActorId,
                                      bool npcPromptActive,
                                      uint32_t npcActorId,
                                      bool hasValidStockPromptRead,
                                      bool stockPromptEmpty);

private:
    class KeyFilter;

    bool readStockPrompt(const void* designerView, bool* outIsEmpty) const;
    void readPersonPose(const void* person);
    bool handleKeyEvent(int qtKey, bool isAutoRepeat);

    mutable QMutex m_lock;
    bool m_bound = false;
    int m_interactPromptLockOffset = 0;
    int m_interactPromptOffset = 0;
    int m_atomPosLockOffset = 0;
    int m_atomPosMatrixOffset = 0;
    int m_atomParentIdOffset = 0;

    draw::NpcHud* m_hud = nullptr;
    UiEventFn m_emitUiEvent;
    UiOwnedEventFn m_emitOwnedUiEvent;
    int m_fallbackKey = 0; // Initialized to Qt::Key_B in constructor.

    bool m_hasView = false;
    OsmPlayerView m_view = {};
    bool m_inCombat = false;
    bool m_modalUiOpen = false;

    bool m_hasStockPromptState = false;
    bool m_lastStockPromptEmpty = false;

    std::unique_ptr<KeyFilter> m_filter;
};

} // namespace game

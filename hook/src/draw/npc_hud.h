// SPDX-License-Identifier: MIT
// Diegetic speech bubbles, interact prompts, and non-pausing dialogue cards (OSM API 1.3, uses: "ui").
#pragma once

#include "osm.h"

#include <QHash>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QVector>

#include <cstdint>
#include <functional>
#include <memory>

namespace draw {

class NpcHud
{
public:
    static constexpr uint32_t kDefaultMaxBubblesPerRoom = 6u;
    static constexpr uint32_t kMaxTotalBubbles = 32u;
    static constexpr float kMinBubbleDurationS = 0.25f;
    static constexpr float kMaxBubbleDurationS = 15.0f;
    static constexpr float kDefaultBubbleDurationS = 4.0f;
    static constexpr float kBubbleFadeStartFt = 25.0f;
    static constexpr float kBubbleMaxDistanceFt = 60.0f;
    static constexpr float kBubbleFadeTailS = 0.6f;
    static constexpr float kCardDismissRangeFt = 18.0f;

    struct BubbleEntry
    {
        uint32_t id = 0;
        QString modId;
        uint32_t actorId = 0;
        QString text;
        QString roomKey;
        double createdAt = 0.0;
        double expiresAt = 0.0;
        uint32_t style = 0;
        bool hasPos = false;
        float pos[3] = {};
    };

    struct PromptEntry
    {
        QString modId;
        uint32_t actorId = 0;
        QString keyLabel;
        QString text;
    };

    struct CardEntry
    {
        uint64_t cardId = 0;
        QString modId;
        uint32_t actorId = 0;
        QString speaker;
        QString subtitle;
        QString body;
        uint32_t choiceCount = 0;
        QString choices[4];
        uint32_t flags = 0;
        bool hasAnchor = false;
        float anchorPos[3] = {};
    };

    NpcHud();
    ~NpcHud();
    NpcHud(const NpcHud&) = delete;
    NpcHud& operator=(const NpcHud&) = delete;

    uint32_t speechBubble(const QString& modId, uint32_t actorId, const QString& text, float durationS, uint32_t style);
    void setPrompt(const QString& modId, uint32_t actorId, const QString& keyLabel, const QString& text);
    uint32_t openCard(const QString& modId, const OsmDialogueCard* card);
    void closeCard(const QString& modId);

    bool hasActiveCard() const;
    uint32_t activePromptActor() const;
    void renderOverlay(const void* designerView, bool showHud);
    void stopMod(const QString& modId);

    // Alias and state/inspection helpers (thread-safe, headless-testable).
    void clearForMod(const QString& modId);
    void dismissCard();
    bool dismissCardIfId(uint64_t cardId, QString* outOwnerMod = nullptr);
    bool hasActivePrompt() const;
    PromptEntry activePrompt() const;
    CardEntry activeCard() const;
    uint32_t activeCardActor() const;
    QVector<BubbleEntry> liveBubbles(double nowSec = -1.0) const;
    void pruneExpired(double nowSec = -1.0);

    struct AnchorUpdate
    {
        uint32_t actorId = 0u;
        float pos[3] = {};
    };

    void setClock(std::function<double()> nowSec);
    void setActorAnchor(uint32_t actorId, const float pos[3], const QString& roomKey = QString());
    void setActorAnchorForMod(const QString& modId, uint32_t actorId, const float pos[3], const QString& roomKey = QString());
    void clearActorAnchor(uint32_t actorId);
    void clearActorAnchorForMod(const QString& modId, uint32_t actorId);
    // Drops this mod's anchors in `roomKey` whose actor isn't in the set, with the bubbles and the prompt of those actors.
    void keepAnchorsForMod(const QString& modId, const QString& roomKey, const QSet<uint32_t>& actorIds);
    // Single-lock batched equivalent of repeated setActorAnchorForMod + keepAnchorsForMod for one mod/frame.
    void syncAnchorsForMod(const QString& modId, const QString& roomKey, const AnchorUpdate* list, size_t count);
    void setCameraFrame(const double vpColMajor[16], const float eye[3], const QString& roomKey = QString());

    bool shouldAutoDismissCard(const float playerPos[3], bool inCombat, bool modalUiOpen,
                               float maxRangeFt = kCardDismissRangeFt) const;
    bool checkAutoDismiss(const float playerPos[3], bool inCombat, bool modalUiOpen,
                          float maxRangeFt = kCardDismissRangeFt, uint32_t* outDismissedActor = nullptr,
                          QString* outOwnerMod = nullptr);

    // Pure helpers for distance/expiry fading and GL 3.2 Core #version 150 shaders.
    static bool showsInFrame(const QString& roomKey, const QString& cameraKey);
    static float distanceFade(float distFt);
    static float timeFade(double nowSec, double expiresAt);
    static const char* bubbleVertexShaderSource();
    static const char* bubbleFragmentShaderSource();
    static const char* hudVertexShaderSource();
    static const char* hudFragmentShaderSource();

private:
    struct Anchor
    {
        bool hasPos = false;
        float pos[3] = {};
        QString roomKey;
    };

    struct GlState;

    double nowLocked() const;
    void pruneExpiredLocked(double nowSec);
    void enforceRoomCapLocked(const QString& roomKey);

    mutable QMutex m_lock;
    std::function<double()> m_clock;
    uint32_t m_nextBubbleId = 1u;
    uint64_t m_nextCardId = 1u;
    QVector<BubbleEntry> m_bubbles;
    QHash<QString, QHash<uint32_t, Anchor>> m_anchors;

    bool m_hasPrompt = false;
    PromptEntry m_prompt;

    bool m_hasCard = false;
    CardEntry m_card;

    bool m_hasCamera = false;
    double m_cameraVp[16] = {};
    float m_cameraEye[3] = {};
    QString m_currentRoomKey;

    bool m_glOff = false;
    std::unique_ptr<GlState> m_gl;
};

} // namespace draw

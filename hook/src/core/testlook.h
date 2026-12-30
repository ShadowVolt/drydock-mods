// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// the order of the game's own calls when it draws a ship, and when a cloak hides one.
//
// Draws the test picture on every tagged face of a ship, right after the game has drawn the ship's last things.
// It reads the ship through the game's own functions, writes nothing into the game, and stops for good at the
// first thing that isn't as expected.
#pragma once

#include "binding.h"
#include "testface.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>
#include <limits>

// The game's functions, as C sees them (x64: `this` is the first argument, or the second after a hidden place for
// a returned object).
struct GameCalls
{
    const void* (*lockDesign)(const void* ship) = nullptr;   // null when there is no design; unlock then too
    void (*unlockDesign)(const void* ship) = nullptr;
    quint32 (*designId)(const void* ship) = nullptr;
    const void* (*parts)(const void* design) = nullptr;      // QHash<quint16, AuScPart*>
    QByteArray (*pack)(const void* part) = nullptr;
    const double* (*matrix)(const void* matrices, const void* id) = nullptr; // an AuMatrix4x4 begins with its 16 doubles
    const double* (*identity)() = nullptr;                   // what matrix() gives for an id it doesn't have
    bool (*cloakLook)(const void* ship, float* amount, float* mode) = nullptr;
    Offsets at = {};
};
GameCalls gameCalls(const Binding& binding);

class TestLook
{
public:
    // Draws on `faces` in the current context; false with the reason on any error (TestPainter::paint).
    struct Drawn
    {
        bool setUp = false;
        unsigned foreign = 0; // a graphics error of the game's own that was waiting
    };
    using Paint = std::function<bool(const double ship[16], const QVector<TestFace>& faces, Drawn* drawn, QString* why)>;
    using Log = std::function<void(const QString&)>;
    using Clock = std::function<qint64()>; // nanoseconds

    TestLook(const GameCalls& calls, Paint paint, Log log, Clock clock);

    // `projection` is an AuMatrix4x4, `matrices` the AuModelMatrixHash that RenderLast got.
    void ship(const void* ship, const double* projection, const void* matrices);

    // Stops drawing for good and calls `whenOff` once.
    void turnOff(const QString& why);
    bool off() const { return m_off; }
    std::function<void()> whenOff;

    static constexpr int kMostFaces = 32; // a ship

private:
    struct Design
    {
        QVector<TestFace> faces;
        QStringList found, refused;
        qint64 walkNs = 0, packNs = 0;
    };
    struct Ship
    {
        quint32 design = 0;
        int parts = -1;      // -1: its design hasn't come yet
        qint64 lookNext = 0; // when to ask for the design again
        QVector<TestFace> faces;
    };
    void draw(const void* ship, const double* projection, const void* matrices);
    bool look(const void* ship, quint32 id, bool aboard, Ship* known, qint64 now);
    Design read(const QHash<quint16, const void*>& parts);
    void count(quint32 id, bool aboard, int faces, qint64 now, qint64 took);
    void report(qint64 now);

    GameCalls m_calls;
    Paint m_paint;
    Log m_log;
    Clock m_clock;
    unsigned long m_thread;
    bool m_off = false;
    QHash<quint32, Ship> m_ships;     // by atom id
    QHash<quint64, Design> m_designs; // by design id and number of parts
    bool m_foreignSaid = false;
    long m_otherThread = 0;

    // The times since the last report. A frame ends when a ship comes round again.
    QSet<quint32> m_frame;
    qint64 m_frameNs = 0, m_worstNs = 0, m_sumNs = 0, m_since = 0, m_last = std::numeric_limits<qint64>::min() / 2;
    int m_frames = 0;
    QHash<quint32, QPair<bool, int>> m_drawn; // ship: aboard, faces
};

// What takes the place of DaSc::RenderLast. `game` is the game's own; `first` draws before it instead of after.
// Set before the table is changed. `look` is null again when the hook goes; then the call is only passed on.
struct RenderLastHook
{
    using Function = void (*)(void* ship, const double* projection, void* info, void* matrices, const void* sceneAtom,
                              void* shadow1, void* shadow2, void* shadow3, void* shadow4, void* shadow5, void* shadow6);
    static Function game;
    static TestLook* look;
    static bool first;
    static void call(void* ship, const double* projection, void* info, void* matrices, const void* sceneAtom,
                     void* shadow1, void* shadow2, void* shadow3, void* shadow4, void* shadow5, void* shadow6);
};

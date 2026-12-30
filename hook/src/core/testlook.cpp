// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// the order of the game's own calls when it draws a ship, and when a cloak hides one.
#include "testlook.h"
#include "os/os.h"

#include <QStringList>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr qint64 kSecond = 1000000000;
constexpr qint64 kLookAgain = 2 * kSecond;  // how often a ship is asked whether its design has changed
constexpr qint64 kLookSoon = kSecond / 4;   // and whether it has come, while it hasn't
constexpr qint64 kReport = 10 * kSecond;
constexpr int kMostKept = 1000;

QString ms(qint64 ns)
{
    return QString::number(double(ns) / 1e6, 'f', 2) + QStringLiteral(" ms");
}

QString feet(const TestFace& f)
{
    return QStringLiteral("%1 x %2 ft").arg(f.width, 0, 'f', 2).arg(f.height, 0, 'f', 2);
}

template <class T>
T readAt(const void* object, int offset)
{
    T v;
    std::memcpy(&v, static_cast<const char*>(object) + offset, sizeof v);
    return v;
}

// A place matrix: numbers, and a last row of 0 0 0 1.
bool isPlace(const double m[16])
{
    for (int i = 0; i < 16; ++i)
        if (!std::isfinite(m[i]))
            return false;
    return std::fabs(m[3]) < 1e-6 && std::fabs(m[7]) < 1e-6 && std::fabs(m[11]) < 1e-6 && std::fabs(m[15] - 1) < 1e-6;
}

bool isFinite(const double m[16])
{
    return std::all_of(m, m + 16, [](double d) { return std::isfinite(d); });
}

// Holds a ship's design for reading. The game unlocks also when it got no design (dasc.cpp:3286-3291).
class Held
{
public:
    Held(const GameCalls& calls, const void* ship) : m_calls(calls), m_ship(ship), m_design(calls.lockDesign(ship)) {}
    ~Held() { m_calls.unlockDesign(m_ship); }
    Held(const Held&) = delete;
    Held& operator=(const Held&) = delete;
    const void* design() const { return m_design; }

private:
    const GameCalls& m_calls;
    const void* m_ship;
    const void* m_design;
};

} // namespace

GameCalls gameCalls(const Binding& b)
{
    GameCalls c;
    const auto set = [&b](auto& to, const char* name) { to = reinterpret_cast<std::decay_t<decltype(to)>>(b.fn(name)); };
    set(c.lockDesign, game::kLockDesign);
    set(c.unlockDesign, game::kUnlockDesign);
    set(c.designId, game::kDesignId);
    set(c.parts, game::kDesignParts);
    set(c.pack, game::kPartPack);
    set(c.matrix, game::kMatrix);
    set(c.identity, game::kIdentity);
    set(c.cloakLook, game::kCloakLook);
    if (b.build())
        c.at = b.build()->at;
    return c;
}

TestLook::TestLook(const GameCalls& calls, Paint paint, Log log, Clock clock)
    : m_calls(calls), m_paint(std::move(paint)), m_log(std::move(log)), m_clock(std::move(clock)), m_thread(os::currentThreadId())
{
}

void TestLook::turnOff(const QString& why)
{
    if (m_off)
        return;
    m_off = true;
    m_log(QStringLiteral("drawing is off until the next start: %1").arg(why));
    if (whenOff)
        whenOff();
}

void TestLook::ship(const void* ship, const double* projection, const void* matrices)
{
    if (m_off)
        return;
    // A ship is drawn by the thread that has the window. Another one would find this in the middle of something.
    if (os::currentThreadId() != m_thread) {
        if (!__atomic_exchange_n(&m_otherThread, 1, __ATOMIC_SEQ_CST))
            m_log(QStringLiteral("a ship was drawn by another thread than the window's; no display is drawn there"));
        return;
    }
    try {
        draw(ship, projection, matrices);
    } catch (const std::exception& e) {
        turnOff(QStringLiteral("an error was thrown: %1").arg(QString::fromLocal8Bit(e.what())));
    } catch (...) {
        turnOff(QStringLiteral("an error was thrown"));
    }
}

void TestLook::draw(const void* ship, const double* projection, const void* matrices)
{
    const qint64 start = m_clock();
    const quint8 aboardByte = readAt<quint8>(ship, m_calls.at.scIsAboard);
    if (aboardByte > 1)
        return turnOff(QStringLiteral("a ship's m_IsAboard isn't a yes or no"));
    const bool aboard = aboardByte == 1;

    // A cloaked ship seen from outside shows nothing, here and in the log. DaVessel::CloakHidesEffects, which has no
    // symbol: CloakLookNow, mode < 1.5, amount >= 0.5 (OpenShoresMain@063e763
    // src/lib/atom/entities/vehicles/davessel.h:1727-1735), asked as dasc.cpp:9614 does.
    if (!aboard) {
        float amount = 0, mode = 0;
        if (m_calls.cloakLook(ship, &amount, &mode) && mode < 1.5f && amount >= .5f)
            return;
    }

    const quint32 id = readAt<quint32>(ship, m_calls.at.atomId);
    if (!m_ships.contains(id) && m_ships.size() >= kMostKept)
        m_ships.clear();
    Ship& known = m_ships[id];
    const quint32 design = m_calls.designId(ship);
    if (known.design != design) {
        known = Ship();
        known.design = design;
    }
    if (start >= known.lookNext && !look(ship, id, aboard, &known, start))
        return;
    if (known.faces.isEmpty())
        return;

    // Where the ship stands, as the game has it for its own panels: projection * rmod.Matrix(Id()) (dasc.cpp:9620,
    // 9709).
    const double* model = m_calls.matrix(matrices, static_cast<const char*>(ship) + m_calls.at.atomId);
    if (model == m_calls.identity())
        return; // the ship has no place in this picture
    if (!isPlace(model) || !isFinite(projection))
        return turnOff(QStringLiteral("a ship's place isn't one"));
    double all[16];
    for (int column = 0; column < 4; ++column)
        for (int row = 0; row < 4; ++row) {
            double sum = 0;
            for (int k = 0; k < 4; ++k)
                sum += projection[k * 4 + row] * model[column * 4 + k];
            all[column * 4 + row] = sum;
        }

    const qint64 before = m_clock();
    Drawn drawn;
    QString why;
    const bool good = m_paint(all, known.faces, &drawn, &why);
    const qint64 now = m_clock();
    if (!good)
        return turnOff(why);
    if (drawn.foreign && !m_foreignSaid) {
        m_foreignSaid = true;
        m_log(QStringLiteral("the game had a graphics error of its own waiting (0x%1); it isn't from the displays").arg(drawn.foreign, 0, 16));
    }
    if (drawn.setUp) {
        m_log(QStringLiteral("made the test pictures in %1").arg(ms(now - before)));
        return; // not one of the times
    }
    count(id, aboard, known.faces.size(), now, now - before);
}

// Asks the ship for its design, and reads that if it isn't the one that was read. False: drawing went off.
bool TestLook::look(const void* ship, quint32 id, bool aboard, Ship* known, qint64 now)
{
    int parts = -1;
    bool walked = false;
    Design design;
    {
        const Held held(m_calls, ship);
        if (held.design()) {
            const void* list = m_calls.parts(held.design());
            if (!list) {
                turnOff(QStringLiteral("a design has no list of parts"));
                return false;
            }
            const auto& hash = *static_cast<const QHash<quint16, const void*>*>(list);
            parts = hash.size();
            if (parts < 0 || parts > 0x10000) {
                turnOff(QStringLiteral("a design's list of parts can't be read"));
                return false;
            }
            if (parts != known->parts) {
                // A design in a studio has no number of its own, so what was read of one says nothing of the next.
                const quint64 key = quint64(known->design) << 32 | quint32(parts);
                const auto before = known->design ? m_designs.constFind(key) : m_designs.constEnd();
                walked = before == m_designs.constEnd();
                design = walked ? read(hash) : *before;
                if (walked && known->design) {
                    if (m_designs.size() >= kMostKept)
                        m_designs.clear();
                    m_designs.insert(key, design);
                }
            }
        }
    }
    known->lookNext = now + (parts < 0 ? kLookSoon : kLookAgain);
    if (parts == known->parts)
        return true;
    known->parts = parts;
    known->faces = design.faces;
    if (parts < 0)
        return true;
    const auto list = [](const QStringList& l) { return l.isEmpty() ? QStringLiteral("none") : l.join(QStringLiteral(", ")); };
    m_log(QStringLiteral("ship %1: %2 parts, %3; tags: ").arg(id).arg(parts).arg(aboard ? QStringLiteral("aboard") : QStringLiteral("not aboard")) +
          list(design.found) + QStringLiteral("; refused: ") + list(design.refused) + QStringLiteral("; ") +
          (walked ? QStringLiteral("walking the parts took %1, reading the tagged ones %2").arg(ms(design.walkNs), ms(design.packNs))
                  : QStringLiteral("design read before")));
    return true;
}

// One walk over the parts that reads only each one's group name; then the tagged parts alone are packed and read.
// The design is held meanwhile.
TestLook::Design TestLook::read(const QHash<quint16, const void*>& parts)
{
    Design d;
    struct Tagged
    {
        quint16 id;
        const void* part;
        TestTag tag;
    };
    QVector<Tagged> tagged;
    const qint64 start = m_clock();
    for (auto it = parts.cbegin(); it != parts.cend(); ++it) {
        if (!it.value())
            continue;
        // AuScPart::GroupName is `return m_Group` (OpenShoresMain@063e763 src/lib/data/designs/auscparts.h:2015-2018).
        const QString& group = *reinterpret_cast<const QString*>(static_cast<const char*>(it.value()) + m_calls.at.partGroup);
        if (!group.contains(QLatin1String("#os")))
            continue;
        TestTag tag;
        QString refusal;
        switch (findTestTag(group, &tag, &refusal)) {
        case TagFound::None:
            break;
        case TagFound::Refused:
            d.refused << QStringLiteral("%1 on part %2 (%3)").arg(tag.text, QString::number(it.key()), refusal);
            break;
        case TagFound::Good:
            tagged.append({it.key(), it.value(), tag});
            break;
        }
    }
    const qint64 walked = m_clock();
    std::sort(tagged.begin(), tagged.end(), [](const Tagged& a, const Tagged& b) { return a.id < b.id; });
    for (const Tagged& t : tagged) {
        const auto refuse = [&](const QString& why) {
            d.refused << QStringLiteral("%1 on part %2 (%3)").arg(t.tag.text, QString::number(t.id), why);
        };
        if (d.faces.size() >= kMostFaces) {
            refuse(QStringLiteral("a ship shows at most %1").arg(kMostFaces));
            continue;
        }
        TestFace face;
        QString refusal;
        if (!readTestFace(m_calls.pack(t.part), &face, &refusal)) {
            refuse(refusal);
            continue;
        }
        if (t.tag.hologram && !face.level) {
            refuse(QStringLiteral("%1 needs a level face with its front up").arg(t.tag.kind));
            continue;
        }
        face.part = t.id;
        face.tag = t.tag;
        d.faces.append(face);
        d.found << QStringLiteral("%1 on part %2 (%3%4%5)")
                       .arg(t.tag.text)
                       .arg(t.id)
                       .arg(feet(face), face.level ? QStringLiteral(", level") : QString(),
                            face.upFromTexture ? QString() : QStringLiteral(", no texture direction"));
    }
    d.walkNs = walked - start;
    d.packNs = m_clock() - walked;
    return d;
}

void TestLook::count(quint32 id, bool aboard, int faces, qint64 now, qint64 took)
{
    if (now - m_last > kSecond) { // nothing was drawn for a while: begin again
        m_since = now;
        m_frame.clear();
        m_drawn.clear();
        m_frames = 0;
        m_frameNs = m_sumNs = m_worstNs = 0;
    }
    m_last = now;
    if (m_frame.contains(id)) {
        m_worstNs = std::max(m_worstNs, m_frameNs);
        m_sumNs += m_frameNs;
        ++m_frames;
        m_frame.clear();
        m_frameNs = 0;
        if (now - m_since >= kReport)
            report(now);
    }
    m_frame.insert(id);
    m_frameNs += took;
    m_drawn.insert(id, qMakePair(aboard, faces));
}

void TestLook::report(qint64 now)
{
    int faces = 0;
    QStringList ships;
    for (auto it = m_drawn.cbegin(); it != m_drawn.cend(); ++it) {
        faces += it.value().second;
        ships << QStringLiteral("%1 %2").arg(it.key()).arg(it.value().first ? QStringLiteral("aboard") : QStringLiteral("not aboard"));
    }
    ships.sort();
    const double seconds = double(now - m_since) / 1e9;
    m_log(QStringLiteral("drew %1 faces (ship %2) in %3 frames, %4 a second: mean %5, worst %6 a frame")
              .arg(faces)
              .arg(ships.join(QStringLiteral(", ship ")))
              .arg(m_frames)
              .arg(m_frames / seconds, 0, 'f', 1)
              .arg(ms(m_sumNs / m_frames), ms(m_worstNs)));
    m_since = now;
    m_frames = 0;
    m_sumNs = m_worstNs = 0;
    m_drawn.clear();
}

RenderLastHook::Function RenderLastHook::game = nullptr;
TestLook* RenderLastHook::look = nullptr;
bool RenderLastHook::first = false;

void RenderLastHook::call(void* ship, const double* projection, void* info, void* matrices, const void* sceneAtom,
                          void* shadow1, void* shadow2, void* shadow3, void* shadow4, void* shadow5, void* shadow6)
{
    if (first && look)
        look->ship(ship, projection, matrices);
    game(ship, projection, info, matrices, sceneAtom, shadow1, shadow2, shadow3, shadow4, shadow5, shadow6);
    if (!first && look)
        look->ship(ship, projection, matrices);
}

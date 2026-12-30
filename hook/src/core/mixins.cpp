// SPDX-License-Identifier: MIT
#include "mixins.h"

#ifdef _WIN32
#include "MinHook.h"
#endif
#include "binding.h"
#include "codepatch.h"
#include "fingerprint.h"
#include "os/os.h"

#include <QMutexLocker>

#include <algorithm>

namespace core {

namespace {

constexpr quint32 kJump = 5; // what MinHook writes at the start of a function

QString hex(quintptr at)
{
    return QStringLiteral("0x%1").arg(quint64(at), 0, 16);
}

bool hookIsReady(QString* why)
{
#ifdef _WIN32
    const MH_STATUS is = MH_Initialize();
    if (is == MH_OK || is == MH_ERROR_ALREADY_INITIALIZED)
        return true;
    *why = QString::fromLatin1(MH_StatusToString(is));
    return false;
#else
    Q_UNUSED(why);
    return true;
#endif
}

} // namespace

Functions functionsOf(const Binding& game)
{
    return {[&game](const QByteArray& name) { return game.fn(name.constData()); },
            [&game](const QByteArray& name) { return game.fn(name.constData()) ? game.code(name.constData()) : QByteArray(); }};
}

Mixins::Mixins(Functions game, std::function<void(const QString&)> log) : m_game(std::move(game)), m_log(std::move(log)) {}

void Mixins::declare(const QString& mod, const QVector<MixinRow>& rows)
{
    QStringList lines;
    {
        QMutexLocker locked(&m_lock);
        for (const MixinRow& row : rows) {
            const QString name = QString::fromLatin1(row.function);
            const quintptr at = m_game.at(row.function);
            const QByteArray code = at ? m_game.code(row.function) : QByteArray();
            if (!at || code.isEmpty()) {
                m_waiting[mod] << name;
                lines << QStringLiteral("%1: its mixin is off, because this version of the game has no %2").arg(mod, name);
                continue;
            }
            const QByteArray print = fingerprint(reinterpret_cast<const uint8_t*>(code.constData()), size_t(code.size()));
            if (print.isEmpty()) {
                m_waiting[mod] << name;
                lines << QStringLiteral("%1: its mixin is off, because the code of %2 can't be read").arg(mod, name);
                continue;
            }
            if (!row.fingerprints.contains(QString::fromLatin1(print))) {
                m_waiting[mod] << name;
                lines << QStringLiteral("%1: its mixin is off, because it wasn't checked with this version of %2 (fingerprint %3)").arg(mod, name, QString::fromLatin1(print));
                continue;
            }
            Function& f = m_functions[at];
            if (std::any_of(f.parts.cbegin(), f.parts.cend(), [&](const Part& p) { return p.mod == mod; })) {
                lines << QStringLiteral("%1: its second mixin in %2 is off").arg(mod, name);
                continue;
            }
            if (f.parts.isEmpty()) {
                f.name = row.function;
                f.size = quint32(code.size());
            }
            Part mine;
            mine.mod = mod;
            mine.order = row.order;
            mine.alone = row.alone;
            f.parts.append(mine);
            if (f.parts.size() > 1 && std::any_of(f.parts.cbegin(), f.parts.cend(), [](const Part& p) { return p.alone; })) {
                QStringList all, alone;
                for (Part& p : f.parts) {
                    p.isOut = true;
                    all << p.mod;
                    if (p.alone)
                        alone << p.mod;
                }
                lines << QStringLiteral("%1: their mixins in %2 are off, because %3 can't share it").arg(all.join(QStringLiteral(", ")), name, alone.join(QStringLiteral(", ")));
            }
        }
    }
    for (const QString& line : lines)
        say(line);
}

void Mixins::drop(const QString& mod)
{
    QMutexLocker locked(&m_lock);
    if (m_isDone)
        return;
    for (Function& f : m_functions)
        for (Part& p : f.parts)
            if (p.mod == mod) {
                p.isOut = true;
                p.mine = nullptr;
                p.next = nullptr;
            }
}

bool Mixins::add(const QString& mod, const QByteArray& function, void* mine, void** next)
{
    const QString name = QString::fromLatin1(function);
    QString line;
    {
        QMutexLocker locked(&m_lock);
        const quintptr at = m_game.at(function);
        const auto f = m_functions.find(at);
        Part* part = nullptr;
        if (at && f != m_functions.end())
            for (Part& p : f->parts)
                if (p.mod == mod)
                    part = &p;
        if (part && part->isOut)
            return false; // the log has it already
        if (!part) {
            if (m_waiting.value(mod).contains(name))
                return false; // this too
            line = QStringLiteral("%1: its mixin in %2 is off, because mod.json doesn't have it").arg(mod, name);
        } else if (!mine || !next) {
            line = QStringLiteral("%1: its mixin in %2 is off, because it gave no function").arg(mod, name);
        } else if (part->mine) {
            line = QStringLiteral("%1: its second mixin in %2 is off").arg(mod, name);
        } else if (m_isDone) {
            line = QStringLiteral("%1: its mixin in %2 is off, because it came after the start").arg(mod, name);
        } else {
            part->mine = mine;
            part->next = next;
            *next = reinterpret_cast<void*>(at);
            return true;
        }
    }
    say(line);
    return false;
}

// Another's change that touches these bytes.
const Mixins::Place* Mixins::overlap(quintptr at, quint32 size, const QString& but) const
{
    for (const Place& p : m_places)
        if (p.changed.who != but && at < p.changed.at + p.changed.size && p.changed.at < at + size)
            return &p;
    return nullptr;
}

bool Mixins::patch(const QString& mod, quintptr at, const QByteArray& expect, const QByteArray& bytes)
{
    QString line;
    {
        QMutexLocker locked(&m_lock);
        const quint32 size = quint32(bytes.size());
        if (!at || bytes.isEmpty() || expect.size() != bytes.size()) {
            line = QStringLiteral("%1: a patch is refused, because it says no place or no bytes").arg(mod);
        } else if (const Place* other = overlap(at, size, mod)) {
            line = QStringLiteral("%1: its patch at %2 is refused, because %3 has changed the same place").arg(mod, hex(at), other->changed.who);
        } else {
            for (auto f = m_functions.cbegin(); f != m_functions.cend() && line.isEmpty(); ++f)
                if (at < f.key() + f->size && f.key() < at + size)
                    for (const Part& p : f->parts)
                        if (!p.isOut) {
                            line = QStringLiteral("%1: its patch at %2 is refused, because %3 has a mixin in %4").arg(mod, hex(at), p.mod, QString::fromLatin1(f->name));
                            break;
                        }
        }
        if (line.isEmpty()) {
            QString why;
            if (!codepatch::writeChecked(at, expect, bytes, &why)) {
                line = QStringLiteral("%1: its patch at %2 is refused: %3").arg(mod, hex(at), why);
            } else {
                const auto same = std::find_if(m_places.begin(), m_places.end(), [&](const Place& p) { return p.changed.who == mod && p.changed.at == at && p.changed.size == size; });
                if (same == m_places.end())
                    m_places.append({{at, size, mod}, expect});
                else if (same->before == bytes)
                    m_places.erase(same); // as the game has it again
                return true;
            }
        }
    }
    say(line);
    return false;
}

bool Mixins::replace(quintptr function, void* mine, void** next, QString* why)
{
    QMutexLocker locked(&m_lock);
    if (!function || !mine || !next) {
        *why = QStringLiteral("there is no such function");
        return false;
    }
    if (const Place* other = overlap(function, kJump, QString())) {
        *why = QStringLiteral("%1 has changed the same place").arg(other->changed.who);
        return false;
    }
    if (!hookIsReady(why))
        return false;
    void* const target = reinterpret_cast<void*>(function);
    const QByteArray before(reinterpret_cast<const char*>(function), int(kJump));
    if (!os::detourInstall(target, mine, next)) {
        *why = QStringLiteral("detour failed");
        return false;
    }
    m_places.append({{function, kJump, QStringLiteral("hook")}, before});
    return true;
}

bool Mixins::claim(quintptr at, quint32 size, const QString& who)
{
    QString line;
    {
        QMutexLocker locked(&m_lock);
        if (const Place* other = overlap(at, size, who))
            line = QStringLiteral("%1 can't change %2, because %3 has changed the same place").arg(who, hex(at), other->changed.who);
        else
            m_places.append({{at, size, who}, QByteArray()});
    }
    if (line.isEmpty())
        return true;
    say(line);
    return false;
}

void Mixins::commit()
{
    QStringList lines;
    {
        QMutexLocker locked(&m_lock);
        if (m_isDone)
            return;
        m_isDone = true;
        struct Ready
        {
            quintptr at;
            QVector<Part> parts;
        };
        QVector<Ready> ready;
        const auto names = [](const QVector<Part>& parts) {
            QStringList all;
            for (const Part& p : parts)
                all << p.mod;
            return all.join(QStringLiteral(", "));
        };
        const auto out = [&](quintptr at, const QVector<Part>& parts, const QString& why) {
            Function& f = m_functions[at];
            for (Part& p : f.parts)
                p.isOut = true;
            for (const Part& p : parts)
                *p.next = reinterpret_cast<void*>(at);
            lines << QStringLiteral("%1: the mixins in %2 are off: %3").arg(names(parts), QString::fromLatin1(f.name), why);
        };
        QString why;
        bool isReady = false;
        for (auto f = m_functions.begin(); f != m_functions.end(); ++f) {
            Ready r{f.key(), {}};
            for (const Part& p : f->parts)
                if (!p.isOut && p.mine)
                    r.parts.append(p);
            if (r.parts.isEmpty())
                continue;
            std::sort(r.parts.begin(), r.parts.end(), [](const Part& a, const Part& b) { return a.order != b.order ? a.order < b.order : a.mod < b.mod; });
            if (const Place* other = overlap(r.at, f->size, QString())) {
                out(r.at, r.parts, QStringLiteral("%1 has changed its code").arg(other->changed.who));
                continue;
            }
            if (!isReady && !hookIsReady(&why)) {
                out(r.at, r.parts, why);
                continue;
            }
            isReady = true;
            void* game = nullptr;
#ifdef _WIN32
            const MH_STATUS is = MH_CreateHook(reinterpret_cast<void*>(r.at), r.parts.first().mine, &game);
            if (is != MH_OK) {
                out(r.at, r.parts, QString::fromLatin1(MH_StatusToString(is)));
                continue;
            }
            // The whole chain stands before the game can come into it.
            for (int i = 0; i < r.parts.size(); ++i)
                *r.parts[i].next = i + 1 < r.parts.size() ? r.parts[i + 1].mine : game;
            MH_QueueEnableHook(reinterpret_cast<void*>(r.at));
            ready.append(r);
#else
            if (!os::detourInstall(reinterpret_cast<void*>(r.at), r.parts.first().mine, &game)) {
                out(r.at, r.parts, QStringLiteral("detour failed"));
                continue;
            }
            for (int i = 0; i < r.parts.size(); ++i)
                *r.parts[i].next = i + 1 < r.parts.size() ? r.parts[i + 1].mine : game;
            ready.append(r);
#endif
        }
#ifdef _WIN32
        // All at once, as the game's threads are held for each time. If that fails, one by one, to know which.
        const bool atOnce = !ready.isEmpty() && MH_ApplyQueued() == MH_OK;
        for (const Ready& r : ready) {
            void* const target = reinterpret_cast<void*>(r.at);
            if (!atOnce) {
                const MH_STATUS is = MH_EnableHook(target);
                if (is != MH_OK && is != MH_ERROR_ENABLED) {
                    MH_RemoveHook(target);
                    out(r.at, r.parts, QString::fromLatin1(MH_StatusToString(is)));
                    continue;
                }
            }
            for (const Part& p : r.parts)
                m_places.append({{r.at, kJump, p.mod}, QByteArray()});
            lines << QStringLiteral("%1: in %2").arg(names(r.parts), QString::fromLatin1(m_functions[r.at].name));
        }
#else
        for (const Ready& r : ready) {
            for (const Part& p : r.parts)
                m_places.append({{r.at, kJump, p.mod}, QByteArray()});
            lines << QStringLiteral("%1: in %2").arg(names(r.parts), QString::fromLatin1(m_functions[r.at].name));
        }
#endif
    }
    for (const QString& line : lines)
        say(line);
}

QVector<Changed> Mixins::changed() const
{
    QMutexLocker locked(&m_lock);
    QVector<Changed> all;
    for (const Place& p : m_places)
        all.append(p.changed);
    return all;
}

QHash<QString, QStringList> Mixins::waiting() const
{
    QMutexLocker locked(&m_lock);
    return m_waiting;
}

} // namespace core

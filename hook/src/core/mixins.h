// SPDX-License-Identifier: MIT
// Who changes what in the game's code. Every change goes through here: the mixins and patches of mods, and the hook's own. The core keeps one
// list of all places, and refuses two that can't go together, with both names in the log.
//
// The order at the start: declare() for every mixin of every mod that will be loaded, from the manifests; then the mods start and call
// add() and patch(); then commit() puts all mixins in at once. Nothing is taken out again while the game runs. A patch may also come later.
#pragma once

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <QVector>

#include <cstdint>
#include <functional>

class Binding;

namespace core {

struct MixinRow // a row of `mixins` in mod.json
{
    QByteArray function;
    QStringList fingerprints;
    int order = 0;
    bool alone = false;
};

struct Changed // a place in the code that isn't as the game has it
{
    quintptr at = 0;
    quint32 size = 0;
    QString who; // a mod's id, or "hook"
};

// Where the game's functions are, by name. The tests have a list of their own.
struct Functions
{
    std::function<quintptr(const QByteArray& name)> at;    // 0: there is none
    std::function<QByteArray(const QByteArray& name)> code; // all of its bytes, as they are in memory
};
Functions functionsOf(const Binding& game);

class Mixins
{
public:
    Mixins(Functions game, std::function<void(const QString&)> log);

    // What a mod says it takes part in. Refused here, each with a log line that names the mod and the function: one whose function the game hasn't, or has with a
    // fingerprint not on the list; and one marked `alone`, or beside one marked so, where two mods have the same function (then both are out).
    void declare(const QString& mod, const QVector<MixinRow>& rows);
    // The mod doesn't run after all: what it declared and gave is out. Before commit().
    void drop(const QString& mod);

    // osm_mixin: false for one that isn't declared, was refused, or that the mod has given already. `next` is the game's function until commit() puts the next in line there.
    bool add(const QString& mod, const QByteArray& function, void* mine, void** next);
    // osm_patch: false when `expect` doesn't stand there, or the place overlaps another's change or lies in a function that has a mixin. A mod may change its own place again.
    bool patch(const QString& mod, quintptr at, const QByteArray& expect, const QByteArray& bytes);
    // For the hook's own use, by address: the two QAbstractSocket::connectToHost (mods/servers.h). In place at once.
    bool replace(quintptr function, void* mine, void** next, QString* why);
    // A place that the hook changes by itself, such as an entry in a table of virtual functions, so that no mod changes it too. False, with one log line, when a mod has it.
    bool claim(quintptr at, quint32 size, const QString& who);

    // Chains the mixins of each function by order and then by id, the last one's next being the game's own, and puts them in with MinHook. A function that MinHook refuses
    // is logged, and its mixins are out.
    void commit();

    QVector<Changed> changed() const;
    // The mods that wait: those with a mixin that was refused for its fingerprint, and the functions.
    QHash<QString, QStringList> waiting() const;

private:
    struct Part // of one mod in one function
    {
        QString mod;
        int order = 0;
        bool alone = false;
        bool isOut = false;
        void* mine = nullptr;
        void** next = nullptr;
    };
    struct Function
    {
        QByteArray name;
        quint32 size = 0;
        QVector<Part> parts;
    };
    struct Place
    {
        Changed changed;
        QByteArray before; // what the game had there
    };
    void say(const QString& line) const { m_log(line); }
    const Place* overlap(quintptr at, quint32 size, const QString& but) const;

    Functions m_game;
    std::function<void(const QString&)> m_log;
    mutable QMutex m_lock; // all below. Not held while the log is written
    QHash<quintptr, Function> m_functions; // by address, as two names can be one function
    QVector<Place> m_places;
    QHash<QString, QStringList> m_waiting;
    bool m_isDone = false; // commit() was here
};

} // namespace core

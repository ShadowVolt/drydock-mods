// SPDX-License-Identifier: MIT
// Which mod was at work when the game ended, so that it is off at the next start. One small file, mapped into memory, in the hook's folder. It has two names in it:
//  - `running`, the id of the mod that is being called, empty between two calls. If it still has one at the next start, the game ended inside that mod.
//  - `crashed`, for a crash in a mixin, which the game calls by itself: a last handler for exceptions nobody has handled writes the id of the mod whose
//    library holds the faulting address, or else of the first one on the stack, and then goes on to the client's own handler. It counts before the other.
// Each client that runs at the same time has a file of its own, running.bin, running2.bin and so on, and holds it alone.
#pragma once

#include <QDir>
#include <QString>
#include <QStringList>

#include <memory>

namespace mods {

class CrashNote
{
public:
    explicit CrashNote(const QDir& hookFolder);
    ~CrashNote();
    CrashNote(const CrashNote&) = delete;
    CrashNote& operator=(const CrashNote&) = delete;

    // False where no file could be made: then nothing is noted.
    bool isKept() const;

    // The mods that were at work when a game ended the last time; mostly none, or one. Asked once, before any mod is loaded; it clears the note.
    QStringList takeLast();

    // A mod's library lies at these addresses.
    void loaded(const QString& mod, quintptr base, quint32 size);
    // Once a program, and the last note made has it.
    void installHandler();

    // Around every call into a mod.
    class Running
    {
    public:
        Running(CrashNote& note, const QString& mod);
        ~Running();
        Running(const Running&) = delete;
        Running& operator=(const Running&) = delete;

    private:
        CrashNote& m_note;
        char m_before[48] = {};
        quint32 m_threadBefore = 0;
    };

private:
    struct Mapped;
    std::unique_ptr<Mapped> m_mapped;
    QStringList m_last;
};

} // namespace mods

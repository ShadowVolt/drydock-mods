// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// function names and instruction bytes read from the shipped clients.
//
// Ties the hook to the running client: which build it is, where its functions are, and whether the places inside
// objects (builds.h) are where the build's entry says. It only reads.
#pragma once

#include "builds.h"
#include "coffsymbols.h"

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>

// The game's functions and tables that the hook uses, by their names in the client's own symbol table.
namespace game {
extern const char* const kScTable;       // the table of virtual functions of DaSc, a ship
extern const char* const kRenderLast;    // DaSc::RenderLast
extern const char* const kLockDesign;    // DaSc::LockDesign() const
extern const char* const kUnlockDesign;  // DaSc::UnlockDesign() const
extern const char* const kDesignId;      // DaSc::DesignId() const
extern const char* const kDesignParts;   // AuScDesign::Parts() const
extern const char* const kPartPack;      // AuScPart::Pack() const
extern const char* const kPartWrite;     // AuScPart::operator>>(QDataStream&) const; read for a check, not called
extern const char* const kHighestPartId; // AuScParts::HighestPartId() const; read for a check, not called
extern const char* const kMatrix;        // AuModelMatrixHash::Matrix(const AuId&) const
extern const char* const kIdentity;      // AuMatrix4x4::IdentityMatrix()
extern const char* const kCloakLook;     // DaVessel::CloakLookNow(float&, float&) const

// API 1.1 optional engine hook targets.
extern const char* const kInitializeGL;
extern const char* const kGetRenderLightsRecursive;
extern const char* const kInteriorAmbientLight;
extern const char* const kRenderAudioSources;
extern const char* const kCreateDeviceObjects;
extern const char* const kDeleteDeviceObjects;
extern const char* const kRenderScShader;
extern const char* const kAppendGlLight;
} // namespace game

// All of the above core symbols. A build that lacks one is refused.
extern const char* const kNeeded[];
extern const int kNeededCount;

class Binding
{
public:
    // `exe` is the client's file, `base` where it lies in memory. False, with the reason in `why` and nothing
    // bound, if the build isn't known, a function is missing or a check fails.
    bool bindImage(const QByteArray& exe, quintptr base, QString* why);
    // The same for the program this runs in (Windows PE or Linux ELF64).
    bool bindRunning(QString* why);

    // A symbol's address, or 0: not bound, or no such name.
    quintptr fn(const char* mangled) const;
    // The address of the first function in a table of virtual functions (_ZTV...), or 0.
    quintptr table(const char* vtable) const;
    // The one entry of the table that holds the function; -1 if none does or more than one.
    int slotOf(const char* vtable, const char* function) const;
    // A function's code as it lies in memory, up to the next symbol; empty when not bound, or for no such name. It isn't a copy.
    QByteArray code(const char* mangled) const;
    // The build, or null when not bound.
    const Build* build() const { return m_build; }
    // The places inside objects, as the build's entry has them; 0 for one that the client's code doesn't use there.
    const Offsets& at() const { return m_at; }
    // The names of the places that are 0, for the log.
    const QStringList& unknown() const { return m_unknown; }

private:
    struct ElfEntry
    {
        quintptr addr = 0;
        quint64 size = 0;
    };

    ElfEntry lookupElf(const char* mangled) const;
    bool check(QString* why) const;
    void checkRest(); // fills in m_at and m_unknown

    CoffSymbols m_syms;
    mutable QHash<QByteArray, ElfEntry> m_elfCache;
    quintptr m_base = 0;
    const Build* m_build = nullptr;
    Offsets m_at = {};
    QStringList m_unknown;
    bool m_isElf = false;
};

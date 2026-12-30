// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// class offsets read from the shipped clients.
//
// The client builds the hook knows, and everything that differs between them. A build that isn't here gets no
// change at all. Functions are found by name (binding.h), so an entry holds only the places inside objects that
// no function of the game gives; each one is checked against the client's own code before it is used.
#pragma once

#include <QString>

struct Offsets
{
    // The hook does nothing without these.
    int atomId;     // DaAtom::m_Id (AuId, 4 bytes)
    int scIsAboard; // DaSc::m_IsAboard (bool)
    int partGroup;  // AuScPart::m_Group (QString)
    // One of these that isn't where the entry says takes away only what needs it: Binding::at has 0 for it then.
    int vesselShields;  // DaVessel::m_ShieldCap (double[6]), the charge of each side
    int vesselCloaked;  // DaVessel::m_Cloaked (bool)
    int vesselMoored;   // DaVessel::m_Moored (bool)
    int consoleLock;    // DaCreature::m_ConsoleLock (QReadWriteLock)
    int console;        // DaCreature::m_Console (DpStation*)
    int stationLock;    // DpStationSensor::m_BlipLock (QReadWriteLock)
    int stationBlips;   // DpStationSensor::m_SensorBlips (AuSensorBlipList)
    int blipAtom;       // AuSensorBlip::m_AtomId (AuId)
    int blipPlace;      // AuSensorBlip::m_SysLoc (AuPoint, three doubles)
    // API 1.1 live engine hook offsets.
    int partBits;       // AuScPart::m_Bits (quint8, BIT_Omit = 0x04)
    int scAudioSiren;   // DaSc::m_AudioShip[AS_Siren] (ALuint)
    int scSiren;        // DaSc::m_Siren (int: 1=green, 2=yellow, 3=red)
    int scSurfaceTex;   // DaSc::m_SurfaceTex (AuTexturePalette)
    int scVaosCreated;  // DaSc::m_VAOsCreated (bool)
    int scAmbientRgb;   // DaSc::m_AmbientR (float[3]: R, G, B)
    // API 1.1 DaAtom effect & attitude offsets.
    int atomEffectsLock; // DaAtom::m_EffectsLock (QReadWriteLock)
    int atomEffects;     // DaAtom::m_Effects (AuEffectArray*)
    int atomPosLock;     // DaAtom::m_PosLock (QReadWriteLock)
    int atomPosMatrix;   // DaAtom::m_Pos.m_Transform.C (double[16])
    int atomVector;      // DaAtom::m_Vector (double[3], ft/s)
    // API 1.2 live damage & room air offsets.
    int vesselDamageLock; // DaVessel::m_DamageLock (QReadWriteLock)
    int vesselDamage;     // DaVessel::m_Damage (AuDamage)
    int scAirLock;        // DaSc::m_AirLock (QReadWriteLock)
    int scAirPressures;   // DaSc::m_AirPressures (QHash<QString, quint8>)
};

struct Build
{
    const char* md5;        // of the whole binary file, lower-case hex
    quint32 timestamp;      // PE COFF TimeDateStamp (0 on Linux ELF)
    const char* gnuBuildId; // ELF NT_GNU_BUILD_ID lower-case hex (empty on Windows PE)
    const char* platform;   // "win32" or "linux"
    const char* label;
    Offsets at;
};

// Every known build, oldest first.
const Build* builds(int* count);
// Lookup by PE MD5 + TimeDateStamp.
const Build* findBuild(const QString& md5, quint32 timestamp);
// Lookup by ELF MD5 + GNU Build-ID (or PE hex timestamp).
const Build* findBuildById(const QString& md5, const QString& idHex);

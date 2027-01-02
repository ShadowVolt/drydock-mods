// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// class offsets and instruction bytes read from the shipped clients.
//
// The client builds the hook knows, and every value that differs between them. A new build is refused until a
// person has checked it and added an entry here (README, "Adding a build"). Each value is still checked against
// the running client before it is used: a wrong entry makes a feature refuse, it never makes it write.
#pragma once

#include "guards.h"
#include "hullvolume.h"

#include <QString>

struct KnownBuild
{
    const char* md5;     // of the whole exe file
    quint32 timestamp;   // PE TimeDateStamp
    const char* label;
    // The library list in AuClientGlobal (g_AuClient): m_ScDesignListLock (QMutex) and m_ScDesignList
    // (QHash<quint32, AuScDesignListEntry>), as DesignerGearSaveSc and DesignerAddScDesignListEntry use them.
    int clientListMutex;
    int clientList;
    BuildingScanLayout buildingScan;
    MemoryLogLayout memoryLog;
    CloudNoiseLayout cloudNoise;
    ShaftLayout shafts;
    WispLayout wisps;
    NebulaLayout nebula;
    HullVolumeLayout hullVolume; // zeros: hullVolumeFix stays off
    // The build has AuDesign::RepairTexturePalette, and loading a file into the studio runs it
    // (AuApp::DesignerLoadedFromFile, DaDesigner::LoadedFromFile; also AuScDesign::FinalizeDesign). It scales a
    // palette image over 256 px down to 256 and gives a bad library texture its default. The hook then repairs
    // its own copy of the file's design the same way before it compares it with the studio's (designer mode).
    bool repairsPaletteOnLoad;
    // offlinePaletteFullSize: RepairTexturePalette and its nine callers (guards.h). Zeros: nothing to keep.
    PaletteRepairLayout paletteRepair;
    // ELF NT_GNU_BUILD_ID (lower-case hex) for Linux builds; empty on Windows PE builds.
    const char* gnuBuildId = "";
    // Linux native Wayland mouse-look patch layout (guards.h). Zeros: inactive.
    WaylandMouseLayout waylandMouse = {};
};

// Every known build, oldest first.
const KnownBuild* knownBuilds(int* count);
// The Windows build with this md5 (lower-case hex) and PE timestamp, or null.
const KnownBuild* findKnownBuild(const QString& md5, quint32 timestamp);
// The Linux build with this md5 (lower-case hex) and GNU Build-ID (lower-case hex), or null.
const KnownBuild* findKnownBuildById(const QString& md5, const QString& buildIdHex);

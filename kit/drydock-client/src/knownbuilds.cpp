// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// class offsets and instruction bytes read from the shipped clients.
#include "knownbuilds.h"

namespace {

// RVAs at image base 0x140000000. How each value was read: hook-2.0.9.1-port-report.md (2.0.9.1),
// hull-volume-report.md (2.0.9's hullVolume), hook-2.0.8.2-port-report.md (2.0.8.2),
// hook-2.0.8-port-report.md (2.0.8) and the
// building-scan-fix, hook-patches-2 and perf-sampler reports (2.0.7), all in the private notes.
const KnownBuild kBuilds[] = {
    {
        "054f2be7e3ef8fb5d0782cd612746d50", 0x6AFE0BE8u, "OpenShores 2.0.7 (exe built 2026-11-18)",
        0x718, 0x720,
        // BuildingChanged 0x140db2170, sequence 0x140db256e; 20.0, FeetPerMeter, 1.0, 65.6168.
        {0xdb2170, 0xdb256e, 0x2511480, 0x2510c10, 0x2510bf0, 0x2510f10},
        // LogLine 0x14094f5a0, its ThreadCount call 0x14094f83f, ThreadCount 0x14094ed90.
        {0x94f5a0, 0x94f83f, 0x94ed90,
         "4c89b424d8000000" "41ffd6", // mov [rsp+0xd8],r14; call r14
         "488db42440010000",          // lea rsi,[rsp+0x140]
         "4155415456534883ec4831d2b904000000e802f806014989c54883f8ff746bff15db9c4602488d7424204c89e9c74424"
         "201c0000004889f289c3e889f706014189c485c0742d4531e40f1f800000000031d2395c242c4c89e9c74424201c0000"
         "000f94c24101d44889f2e851f7060185c075dd4c89e9ff15549c46024489e04883c4485b5e415c415dc341bcffffffff"
         "ebea"},
        // Ready 0x141959d90 (call at 0x14195af11), CreateCloudNoise 0x141955e90, CreateBlueNoise 0x141959740,
        // SetCommon 0x14195ea30 (read at 0x14195eaec), DrawNebulaFog 0x1419652c0 (0x1419656ba),
        // DrawWormhole 0x14196e900 (0x14196ef3a).
        {0x1959d90, 0x195af11, 0x1955e90, 0x1959740, 0x195ea30, 0x195eaec, 0x19652c0, 0x19656ba, 0x196e900,
         0x196ef3a, "ff9090000000", "e856f6feff", "e8d65dfeff"},
        // No -exp graphics in this build.
        {0, 0, 0, 0},
        {0, 0},
        // lateNebula: not checked in this build.
        {0, 0, 0},
        // hullVolumeFix: not checked in this build.
        {},
        false, // no palette repair on load
        {},    // offlinePaletteFullSize: nothing to keep
    },
    {
        "7179a3f9bad56e32abe31f5aacb3ff63", 0x6B11E1D0u, "OpenShores 2.0.8 (exe built 2026-12-03)",
        // AuClientGlobal grew by 0x30 ahead of the list (SyncAtomCount, LockEtheriumDelete moved the same way).
        0x748, 0x750,
        // BuildingChanged 0x140de7060, sequence 0x140de745e; the same 33 bytes but for the displacements, so
        // 2.0.8 still divides by 20 and then multiplies by FeetPerMeter.
        {0xde7060, 0xde745e, 0x25719f0, 0x2571130, 0x2571110, 0x2571428},
        // LogLine 0x1409824e0, its ThreadCount call 0x14098277d, ThreadCount 0x140981e20. The registers
        // around the call changed (r15 and rdi for r14 and rsi); the call itself is the same.
        {0x9824e0, 0x98277d, 0x981e20,
         "4c89bc24d8000000" "41ffd7", // mov [rsp+0xd8],r15; call r15
         "488dbc2440010000",          // lea rdi,[rsp+0x140]
         "4155415456534883ec4831d2b904000000e8c20b08014989c54883f8ff746bff158bfe4902488d7424204c89e9c74424"
         "201c0000004889f289c3e8490b08014189c485c0742d4531e40f1f800000000031d2395c242c4c89e9c74424201c0000"
         "000f94c24101d44889f2e8110b080185c075dd4c89e9ff1504fe49024489e04883c4485b5e415c415dc341bcffffffff"
         "ebea"},
        // Ready 0x1419a6940 (call at 0x1419a7971), CreateCloudNoise 0x1419a25f0, CreateBlueNoise 0x1419a5f70,
        // SetCommon 0x141994640 (read at 0x141994731), DrawNebulaFog 0x1419a7d90 (0x1419a8193),
        // DrawWormhole 0x1419a8530 (0x1419a8b6d).
        {0x19a6940, 0x19a7971, 0x19a25f0, 0x19a5f70, 0x1994640, 0x1994731, 0x19a7d90, 0x19a8193, 0x19a8530,
         0x19a8b6d, "ff9090000000", "e85d7dfeff", "e88373feff"},
        // No -exp graphics in this build.
        {0, 0, 0, 0},
        {0, 0},
        // lateNebula: not checked in this build.
        {0, 0, 0},
        // hullVolumeFix: not checked in this build.
        {},
        false, // no palette repair on load
        {},    // offlinePaletteFullSize: nothing to keep
    },
    {
        // The timestamp is the PE COFF-header stamp, not the export-table stamp (0x6B132313).
        "a0392ffa28f4863f5476a7869ad98012", 0x6B132315u, "OpenShores 2.0.8.2 (exe built 2026-12-04)",
        // The same AuClientGlobal layout as 2.0.8.
        0x748, 0x750,
        // BuildingChanged 0x140de9e90, sequence 0x140dea28e; still radius / 20 * FeetPerMeter. Since 2.0.8 this
        // code (and LogLine's) moved by 0x2e30, the cloudNoise functions by 0x3140, and .rdata by 0x3ea0.
        {0xde9e90, 0xdea28e, 0x2575890, 0x2574fd0, 0x2574fb0, 0x25752c8},
        // LogLine 0x140985310, its ThreadCount call 0x1409855ad, ThreadCount 0x140984c50. The bytes around the
        // call are as in 2.0.8; ThreadCount differs from 2.0.8 only in its four rel32s.
        {0x985310, 0x9855ad, 0x984c50,
         "4c89bc24d8000000" "41ffd7", // mov [rsp+0xd8],r15; call r15
         "488dbc2440010000",          // lea rdi,[rsp+0x140]
         "4155415456534883ec4831d2b904000000e8a21008014989c54883f8ff746bff155b104a02488d7424204c89e9c74424"
         "201c0000004889f289c3e8291008014189c485c0742d4531e40f1f800000000031d2395c242c4c89e9c74424201c0000"
         "000f94c24101d44889f2e8f10f080185c075dd4c89e9ff15d40f4a024489e04883c4485b5e415c415dc341bcffffffff"
         "ebea"},
        // Ready 0x1419a9a80 (call at 0x1419aaab1), CreateCloudNoise 0x1419a5730, CreateBlueNoise 0x1419a90b0,
        // SetCommon 0x141997780 (read at 0x141997871), DrawNebulaFog 0x1419aaed0 (0x1419ab2d3),
        // DrawWormhole 0x1419ab670 (0x1419abcad).
        {0x19a9a80, 0x19aaab1, 0x19a5730, 0x19a90b0, 0x1997780, 0x1997871, 0x19aaed0, 0x19ab2d3, 0x19ab670,
         0x19abcad, "ff9090000000", "e85d7dfeff", "e88373feff"},
        // No -exp graphics in this build.
        {0, 0, 0, 0},
        {0, 0},
        // lateNebula: not checked in this build.
        {0, 0, 0},
        // hullVolumeFix: not checked in this build.
        {},
        false, // no palette repair on load
        {},    // offlinePaletteFullSize: nothing to keep
    },
    {
        "c1a90aaf6c7f40afb9d62d6159a0e116", 0x6B1AEF11u, "OpenShores 2.0.9 (exe built 2026-12-10)",
        // The same AuClientGlobal layout as 2.0.8.2.
        0x748, 0x750,
        // BuildingChanged 0x140df6980, sequence 0x140df6d7e; still radius / 20 * FeetPerMeter.
        {0xdf6980, 0xdf6d7e, 0x2684170, 0x26838d0, 0x26838b0, 0x2304390},
        // LogLine 0x140986b20, its ThreadCount call 0x140986dbd, ThreadCount 0x140986460. The bytes around the
        // call are as in 2.0.8.2; ThreadCount differs only in its rel32s.
        {0x986b20, 0x986dbd, 0x986460,
         "4c89bc24d8000000" "41ffd7", // mov [rsp+0xd8],r15; call r15
         "488dbc2440010000",          // lea rdi,[rsp+0x140]
         "4155415456534883ec4831d2b904000000e8725b18014989c54883f8ff746bff158b185d02488d7424204c89e9c74424"
         "201c0000004889f289c3e8f95a18014189c485c0742d4531e40f1f800000000031d2395c242c4c89e9c74424201c0000"
         "000f94c24101d44889f2e8c15a180185c075dd4c89e9ff1504185d024489e04883c4485b5e415c415dc341bcffffffff"
         "ebea"},
        // Not ported: AuVolClouds::Ready, DrawNebulaFog and DrawWormhole were rewritten in 2.0.9. Zeros make
        // skipCloudNoise refuse.
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, "", "", ""},
        // AuExpPost::Ready 0x141920830, its AuGLSLHoldSource(true) call 0x141920887, AuGLSLHoldSource 0x141980700,
        // s_GLSLProgramSrc 0x142f50050.
        {0x1920830, 0x1920887, 0x1980700, 0x2f50050},
        // AuExpParticles::Draw 0x14191b5a0, its AuGLSLHoldSource(true) call 0x14191b767.
        {0x191b5a0, 0x191b767},
        // DaSector::RenderEnvironment 0x140c8b8e0, the checks at 0x140c8c854.
        {0x4d0, 0xf0, 0x8c},
        // hullVolumeFix (hull-volume-report.md): AuScParts::HullVolume(QProgressDialog&) 0x141686e20,
        // HullVolume() 0x141687070, AuScHull::HullVolumeVoxels 0x1416b44b0 (loop entry 0x1416b4a18, body
        // 0x1416b4a2e, after the loop 0x1416b4b03), IsInside 0x1418e27a0 (.part.0 0x1418e22e0),
        // IsPointInSilhouette 0x1418e1d10, OldPlan 0x141675a00, HullExtents 0x1416674b0, QMap<AuPoint,bool>::~QMap
        // 0x141bba4b0, IsInside's constants 0x1429789d0, FeetPerMeter 0x142745e00, CubicMetersPerCubicFoot
        // 0x142745c30.
        {0x1686e20, 0x1687070, 0x16b44b0, 0x16b4a18, 0x16b4a2e, 0x16b4b03, 0x18e27a0, 0x18e22e0, 0x18e1d10,
         0x1675a00, 0x16674b0, 0x1bba4b0, 0x29789d0, 0x2745e00, 0x2745c30,
         {"1f23c9f016400b50fb1117e33e654c230d1edfdbcd8b4f3f2be6f47039e5789e",
          "e4d525664f9f92185ab17062346b4ebc5a686a61230a1e91202eee155cde85ba",
          "27c68b90c1d231e441c976acba178fe935c6b84e43a3eb73d3075dc84ccdf374",
          "ab1b8c5f09b71861218f9fb5321b41702d0acd64267c6407a6465507a20ba381",
          "46de8e1d07546e0af0ec2f61f524220db168a8a1751ac9c88547f274880dee55",
          "faf8bf1cddfa8e1acd914f94e4b962e0eb57d9a93fc34028beaa5954e785bb2a"},
         "8b442428"     // mov eax,[rsp+0x28]
         "66450fefd2"   // pxor xmm10,xmm10
         "4c8d74246f"   // lea r14,[rsp+0x6f]
         "85c0"         // test eax,eax
         "0f8ed5000000", // jle 0x1416b4b03
         "0000000000000080" "0000000000000000" "000000000000f03f" "0000000000000000" "0000000000000000"
         "075c143326a6913c" "000000000000f0bf" "0000000000000000" "0000000000000000" "000000000000f03f"
         "075c143326a6913c" "0000000000000000" "485d8a85ce773339" "075c143326a691bc" "000000000000f03f"
         "075c143326a6913c" "075c143326a691bc" "000000000000f03f" "ffffffffffffff7f" "0000000000000000"
         "f168e388b5f8e43e" "3af54ffd53ffd43f" "0000000000003043" "0000000000000000" "000000000000e03f",
         // HullVolumeVoxels' unwind info (.pdata 0x16b44b0-0x16b4d3a, info at 0x2df7800; its handler, which
         // follows, isn't pinned): version 1, prolog 0x59, 26 slots, no frame register; xmm13..xmm6 saved at
         // +0x240..+0x1d0, sub rsp,0x258, then the pushes of rbx, rsi, rdi, rbp, r12..r15.
         "19591a00"
         "59d82400" "50c82300" "47b82200" "3ea82100" "35982000" "2c881f00" "23781e00" "1b681d00"
         "13014b00" "0c30" "0b60" "0a70" "0950" "08c0" "06d0" "04e0" "02f0"},
        false, // no palette repair on load
        {},    // offlinePaletteFullSize: nothing to keep
    },
    {
        "e101e5507cedcdeba8b73f8fd502c2ca", 0x6B1C95ADu, "OpenShores 2.0.9.1 (exe built 2026-12-12)",
        // The same AuClientGlobal layout as 2.0.9. Every function below is 2.0.9's, instruction for instruction
        // (only addresses moved), except where a comment says otherwise (hook-2.0.9.1-port-report.md).
        0x748, 0x750,
        // BuildingChanged 0x140df6940, sequence 0x140df6d3e; still radius / 20 * FeetPerMeter. .rdata moved by
        // 0x2000 since 2.0.9.
        {0xdf6940, 0xdf6d3e, 0x2686170, 0x26858d0, 0x26858b0, 0x2306390},
        // LogLine 0x140986ae0, its ThreadCount call 0x140986d7d, ThreadCount 0x140986420. The bytes around the
        // call are as in 2.0.9; ThreadCount differs only in its rel32s.
        {0x986ae0, 0x986d7d, 0x986420,
         "4c89bc24d8000000" "41ffd7", // mov [rsp+0xd8],r15; call r15
         "488dbc2440010000",          // lea rdi,[rsp+0x140]
         "4155415456534883ec4831d2b904000000e8527218014989c54883f8ff746bff15eb385d02488d7424204c89e9c74424"
         "201c0000004889f289c3e8d97118014189c485c0742d4531e40f1f800000000031d2395c242c4c89e9c74424201c0000"
         "000f94c24101d44889f2e8a171180185c075dd4c89e9ff1564385d024489e04883c4485b5e415c415dc341bcffffffff"
         "ebea"},
        // Not ported, as for 2.0.9: AuVolClouds is 2.0.9's code, which rewrote Ready, DrawNebulaFog and
        // DrawWormhole. Zeros make skipCloudNoise refuse.
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, "", "", ""},
        // AuExpPost::Ready 0x141921e90, its AuGLSLHoldSource(true) call 0x141921ee7, AuGLSLHoldSource 0x141981d60,
        // s_GLSLProgramSrc 0x142f52050.
        {0x1921e90, 0x1921ee7, 0x1981d60, 0x2f52050},
        // AuExpParticles::Draw 0x14191cc00, its AuGLSLHoldSource(true) call 0x14191cdc7.
        {0x191cc00, 0x191cdc7},
        // DaSector::RenderEnvironment 0x140c8b8a0 (unchanged), the checks at 0x140c8c814.
        {0x4d0, 0xf0, 0x8c},
        // hullVolumeFix: AuScParts::HullVolume(QProgressDialog&) 0x141688360, HullVolume() 0x1416885b0,
        // AuScHull::HullVolumeVoxels 0x1416b5b10 (loop entry 0x1416b6078, body 0x1416b608e, after the loop
        // 0x1416b6163), IsInside 0x1418e3e00 (.part.0 0x1418e3940), IsPointInSilhouette 0x1418e3370, OldPlan
        // 0x141676fe0, HullExtents 0x141668a90, QMap<AuPoint,bool>::~QMap 0x141bbbb60, IsInside's constants
        // 0x14297aad0, FeetPerMeter 0x142747f00, CubicMetersPerCubicFoot 0x142747d30. The six hashes differ from
        // 2.0.9's only through rel32s and RIP displacements; the loop bytes, the constants and the unwind info
        // are 2.0.9's.
        {0x1688360, 0x16885b0, 0x16b5b10, 0x16b6078, 0x16b608e, 0x16b6163, 0x18e3e00, 0x18e3940, 0x18e3370,
         0x1676fe0, 0x1668a90, 0x1bbbb60, 0x297aad0, 0x2747f00, 0x2747d30,
         {"9f4cd11b7c0bd77634d38b7a4d8d522251c7c3d7d3f11e7f61650d7fe4f16648",
          "cb41af4f55f8ef5af08615a0968738ed1b209008c8d1579f99f56d36bc94a4c8",
          "4b604fd9f8a9b1eaa2932be65d5abe30c24b3901df070722d656ae1798d176c3",
          "b73cc4b5eef73f30da89d3aeb7d1108e2d7c10bed8f7e355fc2c109b5e729edd",
          "0d7f235f1a8f0d7adf2bbf02338b00bd9eed2c04843704594f2a0827d8988d4d",
          "f9eb858446fbd6c77f229cb98c772d3494ee55dc5996ec91e47d3502c9bea4de"},
         "8b442428"     // mov eax,[rsp+0x28]
         "66450fefd2"   // pxor xmm10,xmm10
         "4c8d74246f"   // lea r14,[rsp+0x6f]
         "85c0"         // test eax,eax
         "0f8ed5000000", // jle 0x1416b6163
         "0000000000000080" "0000000000000000" "000000000000f03f" "0000000000000000" "0000000000000000"
         "075c143326a6913c" "000000000000f0bf" "0000000000000000" "0000000000000000" "000000000000f03f"
         "075c143326a6913c" "0000000000000000" "485d8a85ce773339" "075c143326a691bc" "000000000000f03f"
         "075c143326a6913c" "075c143326a691bc" "000000000000f03f" "ffffffffffffff7f" "0000000000000000"
         "f168e388b5f8e43e" "3af54ffd53ffd43f" "0000000000003043" "0000000000000000" "000000000000e03f",
         // .pdata 0x16b5b10-0x16b639a, info at 0x2df9948: the same codes as 2.0.9.
         "19591a00"
         "59d82400" "50c82300" "47b82200" "3ea82100" "35982000" "2c881f00" "23781e00" "1b681d00"
         "13014b00" "0c30" "0b60" "0a70" "0950" "08c0" "06d0" "04e0" "02f0"},
        // New in 2.0.9.1: loading into the studio repairs the texture palette (AuDesign::RepairTexturePalette
        // 0x141619560, called by AuApp::DesignerLoadedFromFile, DaDesigner::LoadedFromFile and FinalizeDesign).
        true,
        // offlinePaletteFullSize: RepairTexturePalette 0x141619560 and its only nine calls in .text (no jmp to it),
        // caller by caller in paletteRepairCaller's order: AuApp::DesignerLoadedFromFile 0x1405f1410 (call
        // 0x1405f142c), AuAtomInterface::DesignerLoadedFromFile 0x1408f5940 (0x1408f5956),
        // DaDesigner::LoadedFromFile 0x140f13560 (0x140f13608), AuScDesign::FinalizeDesign 0x141639a90
        // (0x141639ac1), AuScDesign::FinalizeAssembly 0x141639a10 (0x141639a32), AuBdDesign::FinalizeDesign
        // 0x1415d8c00 (0x1415d8c31), AuBdDesign::FinalizeAssembly 0x1415d8b80 (0x1415d8ba2),
        // DesignerArchitectFinalizeScDesign 0x140939720 (0x14093980b), DesignerArchitectFinalizeBdDesign
        // 0x14093a3d0 (0x14093a4eb). No caller reads the returned count.
        {0x1619560,
         {0x5f1410, 0x8f5940, 0xf13560, 0x1639a90, 0x1639a10, 0x15d8c00, 0x15d8b80, 0x939720, 0x93a3d0},
         {0x5f142c, 0x8f5956, 0xf13608, 0x1639ac1, 0x1639a32, 0x15d8c31, 0x15d8ba2, 0x93980b, 0x93a4eb},
         // The palette dialog's repair: AuDesignTex::RepairPalette 0x141619420, called from
         // AuApp::DesignerSetTexturePalette 0x14062ba30 (call 0x14062bacc) and
         // AuAtomInterface::DesignerSetTexturePalette 0x1409328d0 (0x140932964), and, left alone, from
         // RepairTexturePalette (0x141619574). No other call or jmp to it; neither dialog caller reads the count.
         0x1619420, {0x62ba30, 0x9328d0}, {0x62bacc, 0x932964}, 0x1619574,
         // AuApp::m_SceneUdpSocket at +0xb0: built there by AuApp's constructor (lea rax,[r12+0xb0] then
         // QUdpSocket::QUdpSocket, 0x1406285b3-0x1406285eb), and ConnectUdp's lea r12,[rcx+0xb0] (0x14062fffa)
         // before connectToHost (0x140630134).
         0xb0,
         // paletteFullSizeLive's palette layout: m_TexturePalette at +0x40 (RepairTexturePalette's
         // lea rcx,[rcx+0x40] at 0x141619570), 0x30 bytes a slot (RepairPalette's add rbx,0x30 at 0x14161948c),
         // m_TexLib at +0x28 (movzx r15d,word [rbx+0x28] at 0x141619478), 15 slots (lea rsi,[rsp+0x40] at
         // 0x14161943e to lea rbp,[rsp+0x5e] at 0x141619446). The client's limit is 256: MaxImageDimension
         // 0x14160e280 is mov eax,0x100.
         0x40, 0x30, 0x28, 15,
         0x1619570, 0x161948c, 0x1619478, 0x161943e, 0x1619446},
    },
    {
        "6fde3a18f14b5d77ae3935d19c4aab90", 0x6B2B0B16u, "OpenShores 2.0.9.6 (exe built 2026-12-22)",
        // AuClientGlobal::m_ScDesignListLock (+0x748) and m_ScDesignList (+0x750) unchanged from 2.0.9.1.
        0x748, 0x750,
        // buildingScanFix: OpenShores 2.0.9.6 divides directly by 65.6168 (20 m in feet) and adds 1.0,
        // so the upstream bug is already fixed; zeros keep the client's code untouched.
        {},
        // LogLine 0x14098c250, its ThreadCount call 0x14098c4ed, ThreadCount 0x14098bb90.
        {0x98c250, 0x98c4ed, 0x98bb90,
         "4c89bc24d8000000" "41ffd7", // mov [rsp+0xd8],r15; call r15
         "488dbc2440010000",          // lea rdi,[rsp+0x140]
         "4155415456534883ec4831d2b904000000e8aa411a014989c54883f8ff746bff15a3326002488d7424204c89e9c74424"
         "201c0000004889f289c3e831411a014189c485c0742d4531e40f1f800000000031d2395c242c4c89e9c74424201c0000"
         "000f94c24101d44889f2e8f9401a0185c075dd4c89e9ff151c3260024489e04883c4485b5e415c415dc341bcffffffff"
         "ebea"},
        // AuVolClouds remains unported (as in 2.0.9 / 2.0.9.1).
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, "", "", ""},
        // AuExpPost::Ready 0x1419415c0, its AuGLSLHoldSource(true) call 0x141941617, AuGLSLHoldSource 0x1419a1990,
        // s_GLSLProgramSrc 0x142f87250.
        {0x19415c0, 0x1941617, 0x19a1990, 0x2f87250},
        // AuExpParticles::Draw 0x14193c330, its AuGLSLHoldSource(true) call 0x14193c4f7.
        {0x193c330, 0x193c4f7},
        // DaSector::RenderEnvironment 0x140ca0f20, nebula offsets unchanged (0x4d0, 0xf0, 0x8c).
        {0x4d0, 0xf0, 0x8c},
        // hullVolumeFix: same function sizes, loop bytes, IsInside constants, and unwind info as 2.0.9.1.
        {0x16a5fa0, 0x16a61f0, 0x16d4550, 0x16d4ab8, 0x16d4ace, 0x16d4ba3, 0x1902f50, 0x1902a90, 0x19024c0,
         0x1694700, 0x1685e60, 0x1be77c0, 0x29abb50, 0x2778f60, 0x2778d90,
         {"f0958d054514ec43c7a561ef24ace98bd979ab5f675995ab81b25c7ebe229c73",
          "1d4bef299bae6618153523b12668917a2cb538fbf7a76f95f273335cbcee3815",
          "211dd9a2b22f0c974b41cc6a0d48e2f17fb803a55bd46785a6a30985a1e8a13c",
          "234239bce5db5edb142f71b31ca87754a386586ce23b29a4eea0b41b9b3666d6",
          "488f8b03e0da3e175ee89b6523bc6e3cb6cfc0c4f131c1729645d6c81dbee034",
          "a55108312dd5d26ecf19ec66d1cd4993b2b1a6076c5a591d6a69257221111fcb"},
         "8b442428"     // mov eax,[rsp+0x28]
         "66450fefd2"   // pxor xmm10,xmm10
         "4c8d74246f"   // lea r14,[rsp+0x6f]
         "85c0"         // test eax,eax
         "0f8ed5000000", // jle 0x1416d4ba3
         "0000000000000080" "0000000000000000" "000000000000f03f" "0000000000000000" "0000000000000000"
         "075c143326a6913c" "000000000000f0bf" "0000000000000000" "0000000000000000" "000000000000f03f"
         "075c143326a6913c" "0000000000000000" "485d8a85ce773339" "075c143326a691bc" "000000000000f03f"
         "075c143326a6913c" "075c143326a691bc" "000000000000f03f" "ffffffffffffff7f" "0000000000000000"
         "f168e388b5f8e43e" "3af54ffd53ffd43f" "0000000000003043" "0000000000000000" "000000000000e03f",
         // .pdata 0x16d4550-0x16d4dda, info at 0x2e2dd4c: identical unwind codes to 2.0.9.1.
         "19591a00"
         "59d82400" "50c82300" "47b82200" "3ea82100" "35982000" "2c881f00" "23781e00" "1b681d00"
         "13014b00" "0c30" "0b60" "0a70" "0950" "08c0" "06d0" "04e0" "02f0"},
        true,
        // offlinePaletteFullSize / paletteFullSizeLive: all 9 RepairTexturePalette callers and 2 dialog callers.
        {0x1636420,
         {0x5f61a0, 0x8fab00, 0xf2ccc0, 0x16569a0, 0x1656920, 0x15f56b0, 0x15f5630, 0x93ea00, 0x93f6b0},
         {0x5f61bc, 0x8fab16, 0xf2cd68, 0x16569d1, 0x1656942, 0x15f56e1, 0x15f5652, 0x93eaeb, 0x93f7cb},
         0x16362e0, {0x6307c0, 0x937bb0}, {0x63085c, 0x937c44}, 0x1636434,
         0xb0,
         0x40, 0x30, 0x28, 15,
         0x1636430, 0x163634c, 0x1636338, 0x16362fe, 0x1636306},
    },
    {
        "e363171b389cac03f83eb208b839e076", 0u, "OpenShores 2.0.9.6 Linux x86_64",
        // Verified against OpenShores 2.0.9.6 ELF (ba9aed75302ada88c939d7b7730de68d6613ea6f; matches hook/src/core/builds.cpp:30).
        0x748, 0x750,
        {}, {}, {}, {}, {},
        {0x4d0, 0xf0, 0x8c},
        {},
        true,
        {0, {}, {}, 0, {}, {}, 0, 0xb0, 0x40, 0x30, 0x28, 15, 0, 0, 0, 0, 0},
        "ba9aed75302ada88c939d7b7730de68d6613ea6f",
        // waylandMouse: measured on OpenShores 2.0.9.6 Linux x86_64 (ba9aed75...) via objdump -d.
        // AuRawMouse::{IsActive,Take}, s_Raw{Active,X,Y}, AuDesignerView::{GrabMouse,ReleaseMouse,SetCursor},
        // gp_AuGlobal, AuApp::IsSceneConnected, DaAtom::IsInTransition, ProcessControls() [clone .part.0],
        // and AuDesignerView offsets: m_bFreeMouse +0x49, m_MouseGrabbed +0xfd, m_SceneRendered +0x17c,
        // m_ControlLock +0x9b0, m_MouseVecAtom +0xa5c.
        {0xab6fe0, 0xab6ff0, 0x31d0358, 0x31d0360, 0x31d035c,
         0xa469e0, 0xa46a10, 0xa89200, 0xa89324, 0x32cb0f8,
         0xf6c4a0, 0x16147a0,
         0xa74d60, 0xa74e78, 0xa74dba,
         0x49, 0xfd, 0x17c, 0x9b0, 0xa5c},
    },
    {
        "de5ba6336e2b115dc7394c1950f6223f", 0u, "OpenShores 2.0.9.1 Linux x86_64 (alt)",
        // OpenShores 2.0.9.1 Linux x86_64 (f8266591c6b08ebd974ebab40949342381c9b7f2; matches hook/src/core/builds.cpp:47).
        0x748, 0x750,
        {}, {}, {}, {}, {},
        {0x4d0, 0xf0, 0x8c},
        {},
        true,
        {0, {}, {}, 0, {}, {}, 0, 0xb0, 0x40, 0x30, 0x28, 15, 0, 0, 0, 0, 0},
        "f8266591c6b08ebd974ebab40949342381c9b7f2",
        {}, // waylandMouse: not measured for this build yet
    },
};

} // namespace

const KnownBuild* knownBuilds(int* count)
{
    *count = int(sizeof kBuilds / sizeof kBuilds[0]);
    return kBuilds;
}

const KnownBuild* findKnownBuild(const QString& md5, quint32 timestamp)
{
    for (const KnownBuild& b : kBuilds)
        if (b.timestamp != 0 && md5 == QLatin1String(b.md5) && timestamp == b.timestamp)
            return &b;
    return nullptr;
}

const KnownBuild* findKnownBuildById(const QString& md5, const QString& buildIdHex)
{
    const QString lowMd5 = md5.toLower();
    const QString lowId = buildIdHex.toLower();
    for (const KnownBuild& b : kBuilds)
        if (b.gnuBuildId && b.gnuBuildId[0] != '\0' && lowMd5 == QLatin1String(b.md5) &&
            lowId == QLatin1String(b.gnuBuildId))
            return &b;
    return nullptr;
}

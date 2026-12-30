// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// class offsets read from the shipped clients.
#include "builds.h"

namespace {

// OpenShoresMain@063e763: DaAtom::m_Id, src/lib/atom/entities/base/daatom.h; DaSc::m_IsAboard,
// src/lib/atom/entities/vehicles/dasc.h:325; AuScPart's members, src/lib/data/designs/auscparts.h:1453-1457;
// DaVessel::m_ShieldCap, m_Cloaked and m_Moored, src/lib/atom/entities/vehicles/davessel.h:263, :1656 and :150;
// DaCreature::m_ConsoleLock and m_Console, src/lib/atom/entities/actors/dacreature.h:78-79; DpStationSensor's
// members, src/lib/atom/parts/dpstationsensor.h:76-78; AuSensorBlip's, src/lib/atom/systems/ausensorblip.h:77-78.
const Build kBuilds[] = {
    {"c1a90aaf6c7f40afb9d62d6159a0e116", 0x6B1AEF11u, "", "win32", "OpenShores 2.0.9 (built 2026-12-10)",
     {0x14, 0x1ca1, 0x20, 0x9b8, 0xc58, 0x5d1, 0x8a0, 0x8a8, 0x48, 0x58, 0x8, 0x10,
      0x18, 0x1118, 0x1260, 0x1288, 0x12c4, 0x1c6c,
      0x50, 0x58, 0x1c8, 0x1f0, 0x418,
      0x890, 0x898, 0x1010, 0x1028}},
    {"e101e5507cedcdeba8b73f8fd502c2ca", 0x6B1C95ADu, "", "win32", "OpenShores 2.0.9.1 (built 2026-12-12)",
     {0x14, 0x1ca1, 0x20, 0x9b8, 0xc58, 0x5d1, 0x8a0, 0x8a8, 0x48, 0x58, 0x8, 0x10,
      0x18, 0x1118, 0x1260, 0x1288, 0x12c4, 0x1c6c,
      0x50, 0x58, 0x1c8, 0x1f0, 0x418,
      0x890, 0x898, 0x1010, 0x1028}},
    {"e363171b389cac03f83eb208b839e076", 0u, "ba9aed75302ada88c939d7b7730de68d6613ea6f", "linux", "OpenShores 2.0.9.1 Linux x86_64",
     {0x14, 0x1ca1, 0x20, 0x9b8, 0xc58, 0x5d1, 0x8a0, 0x8a8, 0x48, 0x58, 0x8, 0x10,
      0x18, 0x1118, 0x1260, 0x1288, 0x12c4, 0x1c6c,
      0x50, 0x58, 0x1c8, 0x1f0, 0x418,
      0x890, 0x898, 0x1010, 0x1028}},
    {"6fde3a18f14b5d77ae3935d19c4aab90", 0x6B2B0B16u, "", "win32", "OpenShores 2.0.9.6 (built 2026-12-22)",
     {0x14, 0x1ca1, 0x20, 0x9b8, 0xc58, 0x5d1, 0x8a0, 0x8a8, 0x48, 0x58, 0x8, 0x10,
      0x18, 0x1118, 0x1260, 0x1288, 0x12c4, 0x1c6c,
      0x50, 0x58, 0x1c8, 0x1f0, 0x418,
      0x890, 0x898, 0x1010, 0x1028}},
    {"de5ba6336e2b115dc7394c1950f6223f", 0u, "f8266591c6b08ebd974ebab40949342381c9b7f2", "linux", "OpenShores 2.0.9.6 Linux x86_64",
     {0x14, 0x1ca1, 0x20, 0x9b8, 0xc58, 0x5d1, 0x8a0, 0x8a8, 0x48, 0x58, 0x8, 0x10,
      0x18, 0x1118, 0x1260, 0x1288, 0x12c4, 0x1c6c,
      0x50, 0x58, 0x1c8, 0x1f0, 0x418,
      0x890, 0x898, 0x1010, 0x1028}},
};

} // namespace

const Build* builds(int* count)
{
    *count = int(sizeof kBuilds / sizeof kBuilds[0]);
    return kBuilds;
}

const Build* findBuild(const QString& md5, quint32 timestamp)
{
    for (const Build& b : kBuilds)
        if (b.timestamp != 0 && md5 == QLatin1String(b.md5) && timestamp == b.timestamp)
            return &b;
    return nullptr;
}

const Build* findBuildById(const QString& md5, const QString& idHex)
{
    const QString lowMd5 = md5.toLower();
    const QString lowId = idHex.toLower();
    for (const Build& b : kBuilds) {
        if (lowMd5 != QLatin1String(b.md5))
            continue;
        if (b.gnuBuildId[0] != '\0' && lowId == QLatin1String(b.gnuBuildId))
            return &b;
        if (b.timestamp != 0) {
            const QString stamp = QStringLiteral("0x%1").arg(qulonglong(b.timestamp), 8, 16, QLatin1Char('0'));
            const QString bare = QStringLiteral("%1").arg(qulonglong(b.timestamp), 8, 16, QLatin1Char('0'));
            if (lowId == stamp || lowId == bare)
                return &b;
        }
    }
    return nullptr;
}

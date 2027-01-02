// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// function names and instruction bytes read from the shipped clients.
#include "binding.h"
#include "os/elf_symbols.h"
#include "os/os.h"
#include "patterns.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QVector>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__)
#include <elf.h>
#include <link.h>
#endif

namespace game {
const char* const kScTable = "_ZTV4DaSc";
const char* const kRenderLast =
    "_ZN4DaSc10RenderLastERK11AuMatrix4x4R16AuAtomRenderInfoR17AuModelMatrixHashPK8DaPersonR10DaAtomListSB_SB_SB_SB_SB_";
const char* const kLockDesign = "_ZNK4DaSc10LockDesignEv";
const char* const kUnlockDesign = "_ZNK4DaSc12UnlockDesignEv";
const char* const kDesignId = "_ZNK4DaSc8DesignIdEv";
const char* const kDesignParts = "_ZNK10AuScDesign5PartsEv";
const char* const kPartPack = "_ZNK8AuScPart4PackEv";
const char* const kPartWrite = "_ZNK8AuScPartrsER11QDataStream";
const char* const kHighestPartId = "_ZNK9AuScParts13HighestPartIdEv";
const char* const kMatrix = "_ZNK17AuModelMatrixHash6MatrixERK4AuId";
const char* const kIdentity = "_ZN11AuMatrix4x414IdentityMatrixEv";
const char* const kCloakLook = "_ZNK8DaVessel12CloakLookNowERfS0_";

// API 1.1 engine hook targets.
const char* const kInitializeGL = "_ZN11AuGLEffects12InitializeGLEj";
const char* const kGetRenderLightsRecursive =
    "_ZNK4DaSc24GetRenderLightsRecursiveERK8DaPersonRK11AuMatrix4x4R5QListI7AuGLSunERS6_I9AuGLLightE";
const char* const kInteriorAmbientLight = "_ZNK4DaSc20InteriorAmbientLightERK7QStringRfS3_S3_Rb";
const char* const kRenderAudioSources = "_ZN4DaSc18RenderAudioSourcesEPK8DaPersonRK11AuMatrix4x4P7AuSoundf";
const char* const kCreateDeviceObjects = "_ZN4DaSc19CreateDeviceObjectsER16AuAtomRenderInfo";
const char* const kDeleteDeviceObjects = "_ZN4DaSc19DeleteDeviceObjectsER16AuAtomRenderInfo";
const char* const kRenderScShader = "_ZN4DaSc14RenderScShaderEP12AuGLSLScBaseR16AuAtomRenderInfoRK11AuMatrix4x4PK8DaPerson";
const char* const kAppendGlLight = "_ZN5QListI9AuGLLightE6appendERKS0_";
} // namespace game

const char* const kNeeded[] = {
    game::kScTable,     game::kRenderLast, game::kLockDesign, game::kUnlockDesign,  game::kDesignId, game::kDesignParts,
    game::kPartPack,    game::kPartWrite,  game::kHighestPartId, game::kMatrix,     game::kIdentity, game::kCloakLook,
};
const int kNeededCount = int(sizeof kNeeded / sizeof kNeeded[0]);

namespace {

#ifdef _WIN32
struct Pattern
{
    QByteArray bytes, mask;
    explicit Pattern(const char* text)
    {
        for (const QByteArray& b : QByteArray(text).simplified().split(' ')) {
            const bool any = b == "??";
            bytes.append(any ? '\0' : char(b.toUInt(nullptr, 16)));
            mask.append(any ? '?' : 'x');
        }
    }
};

QVector<int> find(const QByteArray& code, const char* pattern)
{
    const Pattern p(pattern);
    return findMasked(code, p.bytes, p.mask);
}

qint32 int32At(const QByteArray& code, int at)
{
    qint32 v = 0;
    std::memcpy(&v, code.constData() + at, 4);
    return v;
}
#elif defined(__linux__)
struct RangeQuery
{
    uintptr_t addr = 0;
    size_t size = 0;
    bool requireExec = false;
    bool found = false;
};

int rangeCheckCallback(struct dl_phdr_info* info, size_t /*size*/, void* data)
{
    if (info->dlpi_name && info->dlpi_name[0] != '\0')
        return 0;
    auto* q = static_cast<RangeQuery*>(data);
    for (Elf64_Half i = 0; i < info->dlpi_phnum; ++i) {
        const Elf64_Phdr& ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_LOAD)
            continue;
        if ((ph.p_flags & PF_R) == 0)
            continue;
        if (q->requireExec && (ph.p_flags & PF_X) == 0)
            continue;
        const uintptr_t segStart = static_cast<uintptr_t>(info->dlpi_addr + ph.p_vaddr);
        const size_t segSize = static_cast<size_t>(ph.p_memsz);
        if (q->addr < segStart)
            continue;
        const size_t off = q->addr - segStart;
        if (q->size == 0) {
            if (off < segSize) {
                q->found = true;
                return 1;
            }
        } else if (off <= segSize && q->size <= segSize - off) {
            q->found = true;
            return 1;
        }
    }
    return 1;
}

bool isAddrInMainImage(uintptr_t addr, size_t size, bool requireExec)
{
    if (addr == 0)
        return false;
    RangeQuery q;
    q.addr = addr;
    q.size = size;
    q.requireExec = requireExec;
    dl_iterate_phdr(rangeCheckCallback, &q);
    return q.found;
}

bool isSaneOffset(int offset)
{
    return offset > 0 && offset < 0x10000;
}
#endif

} // namespace

bool Binding::bindRunning(QString* why)
{
#ifdef _WIN32
    wchar_t path[2 * MAX_PATH] = {};
    const DWORD size = DWORD(sizeof path / sizeof path[0]);
    const DWORD len = GetModuleFileNameW(nullptr, path, size);
    QFile exe(QString::fromWCharArray(path, int(len)));
    if (len == 0 || len >= size || !exe.open(QIODevice::ReadOnly)) {
        *why = QStringLiteral("the running client's file can't be read");
        return false;
    }
    return bindImage(exe.readAll(), reinterpret_cast<quintptr>(GetModuleHandleW(nullptr)), why);
#else
    m_build = nullptr;
    m_base = 0;
    m_at = {};
    m_unknown.clear();
    m_elfCache.clear();
    m_isElf = false;

    const QString exePath = QStringLiteral("/proc/self/exe");
    QString md5, buildId;
    if (!os::readBuildId(exePath, &md5, &buildId)) {
        if (why)
            *why = QStringLiteral("the running client's ELF build id can't be read");
        return false;
    }
    const Build* known = findBuildById(md5, buildId);
    if (!known) {
        if (why)
            *why = QStringLiteral("this Linux client build isn't known (build-id %1, md5 %2)").arg(buildId, md5);
        return false;
    }
    m_base = static_cast<quintptr>(elf::mainExeBase());
    m_build = known;
    m_isElf = true;
    for (int i = 0; i < kNeededCount; ++i) {
        if (!fn(kNeeded[i])) {
            if (why)
                *why = QStringLiteral("the client has no %1").arg(QLatin1String(kNeeded[i]));
            m_build = nullptr;
            m_base = 0;
            m_elfCache.clear();
            m_isElf = false;
            return false;
        }
    }
    if (!check(why)) {
        m_build = nullptr;
        m_base = 0;
        m_elfCache.clear();
        m_isElf = false;
        return false;
    }
    checkRest();
    return true;
#endif
}

bool Binding::bindImage(const QByteArray& exe, quintptr base, QString* why)
{
    m_build = nullptr;
    m_base = 0;
    m_at = {};
    m_unknown.clear();
    m_elfCache.clear();
    m_isElf = false;
#ifdef _WIN32
    const QString md5 = QString::fromLatin1(QCryptographicHash::hash(exe, QCryptographicHash::Md5).toHex());
    QString error;
    if (!m_syms.load(exe, &error)) {
        *why = QStringLiteral("the client's symbols can't be read: %1").arg(error);
        return false;
    }
    const Build* known = findBuild(md5, m_syms.timestamp());
    if (!known) {
        *why = QStringLiteral("this client build isn't known (built %1, md5 %2)")
                   .arg(QDateTime::fromSecsSinceEpoch(m_syms.timestamp(), Qt::UTC).toString(QStringLiteral("yyyy-MM-dd")), md5);
        return false;
    }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + quintptr(dos->e_lfanew));
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.TimeDateStamp != m_syms.timestamp() || nt->OptionalHeader.SizeOfImage != m_syms.sizeOfImage()) {
        *why = QStringLiteral("the client in memory isn't the one in its file");
        return false;
    }
    for (int i = 0; i < kNeededCount; ++i)
        if (!m_syms.rva(kNeeded[i])) {
            *why = QStringLiteral("the client has no %1").arg(QLatin1String(kNeeded[i]));
            return false;
        }
    m_base = base;
    m_build = known;
    if (!check(why)) {
        m_base = 0;
        m_build = nullptr;
        return false;
    }
    checkRest();
    return true;
#else
    Q_UNUSED(exe);
    Q_UNUSED(base);
    if (why)
        *why = QStringLiteral("PE image binding is only supported on Windows");
    return false;
#endif
}

Binding::ElfEntry Binding::lookupElf(const char* mangled) const
{
    if (!m_build || !m_isElf || !mangled)
        return {};
    const QByteArray key(mangled);
    const auto it = m_elfCache.constFind(key);
    if (it != m_elfCache.constEnd())
        return it.value();
    elf::SymbolInfo info;
    ElfEntry entry;
    if (elf::findSymbolInfo(QStringLiteral("/proc/self/exe"), mangled, &info)) {
        entry.addr = static_cast<quintptr>(info.addr);
        entry.size = static_cast<quint64>(info.size);
    }
    m_elfCache.insert(key, entry);
    return entry;
}

quintptr Binding::fn(const char* mangled) const
{
    if (!m_build || !mangled)
        return 0;
    if (m_isElf)
        return lookupElf(mangled).addr;
    const quint32 rva = m_syms.rva(mangled);
    return rva ? m_base + rva : 0;
}

quintptr Binding::table(const char* vtable) const
{
    const quintptr at = fn(vtable);
    return at ? at + 2 * sizeof(void*) : 0; // after offset-to-top and typeinfo
}

int Binding::slotOf(const char* vtable, const char* function) const
{
    if (!m_build || !vtable || !function)
        return -1;
    if (m_isElf) {
        const ElfEntry vt = lookupElf(vtable);
        const quintptr first = vt.addr ? vt.addr + 2 * sizeof(void*) : 0;
        const quintptr wanted = lookupElf(function).addr;
        if (!first || !wanted)
            return -1;
        const quintptr end = (vt.size > 2 * sizeof(void*)) ? vt.addr + quintptr(vt.size) : 0;
        int slot = -1;
        for (int i = 0; i < 1024; ++i) {
            const quintptr slotAddr = first + quintptr(i) * sizeof(void*);
            if (end != 0 && slotAddr + sizeof(void*) > end)
                break;
#if defined(__linux__)
            if (!isAddrInMainImage(static_cast<uintptr_t>(slotAddr), sizeof(void*), false))
                break;
#endif
            if (*reinterpret_cast<const quintptr*>(slotAddr) == wanted) {
                if (slot >= 0)
                    return -1;
                slot = i;
            }
        }
        return slot;
    }
    const quintptr first = table(vtable), wanted = fn(function);
    if (!first || !wanted)
        return -1;
    const quintptr end = m_base + m_syms.functionEnd(m_syms.rva(vtable));
    int slot = -1;
    for (int i = 0; first + quintptr(i + 1) * sizeof(void*) <= end; ++i)
        if (reinterpret_cast<const quintptr*>(first)[i] == wanted) {
            if (slot >= 0)
                return -1;
            slot = i;
        }
    return slot;
}

QByteArray Binding::code(const char* mangled) const
{
    if (!m_build || !mangled)
        return QByteArray();
    if (m_isElf) {
#if defined(__linux__)
        const ElfEntry sym = lookupElf(mangled);
        if (!sym.addr || !sym.size || sym.size > 0x10000)
            return QByteArray();
        if (!isAddrInMainImage(static_cast<uintptr_t>(sym.addr), static_cast<size_t>(sym.size), false))
            return QByteArray();
        return QByteArray::fromRawData(reinterpret_cast<const char*>(sym.addr), int(sym.size));
#else
        return QByteArray();
#endif
    }
    const quint32 rva = m_syms.rva(mangled);
    const quint32 end = m_syms.functionEnd(rva);
    if (!rva || end <= rva || end - rva > 0x10000)
        return QByteArray();
    return QByteArray::fromRawData(reinterpret_cast<const char*>(m_base + rva), int(end - rva));
}

bool Binding::check(QString* why) const
{
#ifdef _WIN32
    const auto fail = [why](const char* what) {
        *why = QStringLiteral("the client's code isn't as expected: %1").arg(QLatin1String(what));
        return false;
    };
    const Offsets& at = m_build->at;

    if (slotOf(game::kScTable, game::kRenderLast) < 0)
        return fail("DaSc::RenderLast has no entry of its own in its class's table");

    const QByteArray last = code(game::kRenderLast);
    const quint32 lastRva = m_syms.rva(game::kRenderLast), cloakRva = m_syms.rva(game::kCloakLook);
    const QVector<int> aboard = find(last.left(0x80), "44 0f b6 a9 ?? ?? ?? ??");
    const QVector<int> cloak = find(last.left(0x100), "45 84 ed 75 ?? 48 8d 94 24 ?? ?? ?? ?? 4c 8d 84 24 ?? ?? ?? ?? e8 ?? ?? ?? ??");
    if (aboard.size() != 1 || cloak.size() != 1 || int32At(last, aboard[0] + 4) != at.scIsAboard ||
        countCallsTo(last, lastRva, cloakRva) != 1 ||
        lastRva + quint32(cloak[0] + 26 + int32At(last, cloak[0] + 22)) != cloakRva)
        return fail("DaSc::m_IsAboard");

    const QVector<int> id = find(last, "45 8b 54 24 ?? 44 8b 41 24 31 d2 45 31 d0 44 89 c0 41 f7 f1");
    if (id.size() != 1 || quint8(last.at(id[0] + 4)) != at.atomId)
        return fail("DaAtom::m_Id");

    const QByteArray write = code(game::kPartWrite);
    const quint32 writeRva = m_syms.rva(game::kPartWrite);
    const QVector<int> group = find(write, "48 8b 35 ?? ?? ?? ?? 48 8d 53 10 4c 89 e1 ff d6 48 8d 53 ?? 4c 89 e1 48 89 f0 "
                                           "48 83 c4 20 5b 5e 41 5c 48 ff e0");
    if (group.size() != 1 || quint8(write.at(group[0] + 19)) != at.partGroup ||
        writeRva + quint32(group[0] + 7 + int32At(write, group[0] + 3)) != m_syms.rva("__imp__ZlsR11QDataStreamRK7QString"))
        return fail("AuScPart::m_Group");

    const QByteArray walk = code(game::kHighestPartId);
    if (find(walk, "48 8b 11 48 8b 42 08 48 89 cb 8b 4a 20 85 c9").size() != 1 ||
        find(walk, "0f b7 41 0c 66 41 39 c4 44 0f 42 e0 ff d6 48 89 c1 48 3b 03").size() != 1)
        return fail("the list of a design's parts");
    return true;
#elif defined(__linux__)
    const auto fail = [why](const QString& what) {
        if (why)
            *why = QStringLiteral("the client's code isn't as expected: %1").arg(what);
        return false;
    };
    if (!m_build)
        return fail(QStringLiteral("no build bound"));
    const Offsets& at = m_build->at;
    if (!isSaneOffset(at.atomId) || !isSaneOffset(at.scIsAboard) || !isSaneOffset(at.partGroup))
        return fail(QStringLiteral("core object offsets are invalid"));

    for (int i = 0; i < kNeededCount; ++i) {
        const ElfEntry sym = lookupElf(kNeeded[i]);
        if (!sym.addr)
            return fail(QStringLiteral("missing symbol %1").arg(QLatin1String(kNeeded[i])));
        const bool isVtable = std::strcmp(kNeeded[i], game::kScTable) == 0;
        if (isVtable) {
            if (!isAddrInMainImage(static_cast<uintptr_t>(sym.addr), 3 * sizeof(void*), false))
                return fail(QStringLiteral("vtable %1 is outside the readable image").arg(QLatin1String(kNeeded[i])));
        } else {
            const size_t span = sym.size ? static_cast<size_t>(sym.size) : 1;
            if (!isAddrInMainImage(static_cast<uintptr_t>(sym.addr), span, true))
                return fail(QStringLiteral("function %1 is outside the executable image").arg(QLatin1String(kNeeded[i])));
        }
    }

    if (slotOf(game::kScTable, game::kRenderLast) < 0)
        return fail(QStringLiteral("DaSc::RenderLast has no unique entry in its class's vtable"));
    return true;
#else
    Q_UNUSED(why);
    return true;
#endif
}

void Binding::checkRest()
{
#ifdef _WIN32
    m_at = m_build->at;
    const auto keep = [this](bool right, const char* name, std::initializer_list<int*> places) {
        if (right)
            return;
        m_unknown << QLatin1String(name);
        for (int* place : places)
            *place = 0;
    };
    const auto calls = [this](const char* function, const QByteArray& code, int at, const char* callee) {
        return m_syms.rva(function) + quint32(at + 5 + int32At(code, at + 1)) == m_syms.rva(callee);
    };

    const char* const bubble = "_ZN8DaVessel18RenderShieldBubbleERK11AuMatrix4x4S2_R16AuAtomRenderInfoPK8DaPerson";
    const QByteArray shield = code(bubble);
    const QVector<int> sides = find(shield, "f2 ?? 0f 10 ?? ?? ?? 00 00 ff d3");
    bool six = sides.size() == 6;
    for (int i = 0; six && i < 6; ++i)
        six = int32At(shield, sides[i] + 5) == m_at.vesselShields + 8 * i;
    keep(six, "DaVessel::m_ShieldCap", {&m_at.vesselShields});

    const QByteArray cloak = code("_ZN8DaVessel14CloakDisengageEv");
    keep(find(cloak.left(9), "80 b9 ?? ?? ?? ?? 00 75 ??") == QVector<int>{0} && int32At(cloak, 2) == m_at.vesselCloaked, "DaVessel::m_Cloaked", {&m_at.vesselCloaked});

    const QByteArray moor = code("_ZN8DaVessel4MoorEv").left(0x60);
    const QVector<int> moored = find(moor, "80 b9 ?? ?? ?? ?? 00 48 89 cb 75");
    keep(moored.size() == 1 && int32At(moor, moored[0] + 2) == m_at.vesselMoored, "DaVessel::m_Moored", {&m_at.vesselMoored});

    const char* const consoleType = "_ZNK10DaCreature11ConsoleTypeEv";
    const QByteArray console = code(consoleType);
    const QVector<int> asks = find(console, "48 83 b9 ?? ?? ?? ?? 00 48 89 cb 74 ?? 4c 8d a9 ?? ?? ?? ?? 41 bc ?? ?? ?? ?? 4c 89 e9 ff 15 ?? ?? ?? ?? 48 8b 8b ?? ?? ?? ?? 48 85 c9");
    keep(asks.size() == 1 && int32At(console, asks[0] + 3) == m_at.console && int32At(console, asks[0] + 38) == m_at.console && int32At(console, asks[0] + 16) == m_at.consoleLock &&
             m_syms.rva(consoleType) + quint32(asks[0] + 35 + int32At(console, asks[0] + 31)) == m_syms.rva("__imp__ZN14QReadWriteLock11lockForReadEv"),
        "DaCreature::m_Console", {&m_at.console, &m_at.consoleLock});

    const char* const stationCopy = "_ZN15DpStationSensorC1ERKS_";
    const QByteArray station = code(stationCopy);
    const QVector<int> takes = find(station, "4c 8d 6b ?? 4d 8d 7c 24 ??"), copies = find(station, "48 8d 53 ?? 4c 89 f9 e8 ?? ?? ?? ??");
    keep(takes.size() == 1 && copies.size() == 1 && quint8(station.at(takes[0] + 3)) == m_at.stationLock && quint8(station.at(takes[0] + 8)) == m_at.stationBlips &&
             quint8(station.at(copies[0] + 3)) == m_at.stationBlips && calls(stationCopy, station, copies[0] + 7, "_ZN16AuSensorBlipListaSERKS_"),
        "DpStationSensor::m_SensorBlips", {&m_at.stationLock, &m_at.stationBlips});

    const QByteArray blip = code("_ZN12AuSensorBlipC1ERK4AuIdRK7AuPoint"), list = code("_ZN16AuSensorBlipListC1ERKS_");
    const QVector<int> puts = find(blip, "8b 02 0f 11 49 ?? 89 41 ?? f2 0f 11 41 ??");
    keep(puts.size() == 1 && quint8(blip.at(puts[0] + 5)) == m_at.blipPlace && quint8(blip.at(puts[0] + 8)) == m_at.blipAtom && quint8(blip.at(puts[0] + 13)) == m_at.blipPlace + 16 &&
             find(list, "4c 8d 61 08 48 8d 6a 08 48 89 01 48 89 cf 4c 89 61 08 48 8b 5a 08 4c 89 61 10 48 c7 41 18 00 00 00 00").size() == 1 &&
             find(list, "48 8b 4b 10 48 8b 01 ff 50 20").size() == 1,
        "AuSensorBlip", {&m_at.blipAtom, &m_at.blipPlace});

    // API 1.1 optional live engine hook offsets.
    const QByteArray partWrite = code(game::kPartWrite).left(0x40);
    const QVector<int> pBits = find(partWrite, "0f b6 51 ??");
    keep(pBits.size() == 1 && quint8(partWrite.at(pBits[0] + 3)) == m_at.partBits, "AuScPart::m_Bits", {&m_at.partBits});

    const QByteArray audioCode = code(game::kRenderAudioSources);
    const QVector<int> aSiren = find(audioCode, "41 8b 8f ?? ?? ?? ?? ba 10 10 00 00 0f 28 fe");
    keep(aSiren.size() == 1 && int32At(audioCode, aSiren[0] + 3) == m_at.scAudioSiren, "DaSc::m_AudioShip[AS_Siren]", {&m_at.scAudioSiren});

    const QVector<int> sirenFlag = find(audioCode, "41 8b 87 ?? ?? ?? ?? 83 f8 03");
    keep(sirenFlag.size() == 1 && int32At(audioCode, sirenFlag[0] + 3) == m_at.scSiren, "DaSc::m_Siren", {&m_at.scSiren});

    const QByteArray delDev = code(game::kDeleteDeviceObjects).left(0x60);
    const QVector<int> vaos = find(delDev, "c6 83 ?? ?? ?? ?? 00");
    keep(vaos.size() == 1 && int32At(delDev, vaos[0] + 2) == m_at.scVaosCreated, "DaSc::m_VAOsCreated", {&m_at.scVaosCreated});

    const QByteArray renderSc = code(game::kRenderScShader);
    const QVector<int> surfTex = find(renderSc, "49 8d 95 ?? ?? ?? ?? 4c 89 f9 ff 90 a0 00 00 00");
    keep(surfTex.size() == 1 && int32At(renderSc, surfTex[0] + 3) == m_at.scSurfaceTex, "DaSc::m_SurfaceTex", {&m_at.scSurfaceTex});

    const QVector<int> ambRgb = find(renderSc, "f3 41 0f 10 9d ?? ?? ?? ?? f3 41 0f 10 95 ?? ?? ?? ?? f3 41 0f 10 8d ?? ?? ?? ??");
    keep(ambRgb.size() == 1 && int32At(renderSc, ambRgb[0] + 23) == m_at.scAmbientRgb &&
             int32At(renderSc, ambRgb[0] + 14) == m_at.scAmbientRgb + 4 && int32At(renderSc, ambRgb[0] + 5) == m_at.scAmbientRgb + 8,
        "DaSc::m_AmbientR", {&m_at.scAmbientRgb});

    // API 1.1 DaAtom effect & attitude offsets.
    const QByteArray hasVis = code("_ZN6DaAtom15HasVisualEffectEi").left(0x40);
    const QVector<int> effPtr = find(hasVis, "48 83 79 ?? 00");
    const QVector<int> effLock = find(hasVis, "4c 8d 69 ??");
    keep(effPtr.size() == 1 && effLock.size() == 1 &&
             quint8(hasVis.at(effPtr[0] + 3)) == m_at.atomEffects &&
             quint8(hasVis.at(effLock[0] + 3)) == m_at.atomEffectsLock,
        "DaAtom::m_Effects", {&m_at.atomEffects, &m_at.atomEffectsLock});

    const QByteArray spd = code("_ZNK6DaAtom5SpeedEv").left(0x48);
    const QVector<int> posLock = find(spd, "4c 8d a1 ?? ?? ?? ??");
    const QVector<int> vecRead = find(spd, "f2 0f 10 83 ?? ?? ?? ?? f2 0f 10 93 ?? ?? ?? ?? f2 0f 10 8b ?? ?? ?? ??");
    keep(posLock.size() == 1 && vecRead.size() == 1 &&
             int32At(spd, posLock[0] + 3) == m_at.atomPosLock &&
             int32At(spd, vecRead[0] + 4) == m_at.atomVector &&
             int32At(spd, vecRead[0] + 12) == m_at.atomVector + 8 &&
             int32At(spd, vecRead[0] + 20) == m_at.atomVector + 16,
        "DaAtom::m_Vector", {&m_at.atomPosLock, &m_at.atomVector});

    const QByteArray rot = code("_ZNK6DaAtom8RotationEv").left(0x70);
    const QVector<int> rotCol = find(rot, "f2 0f 10 8b ?? ?? ?? ?? f2 0f 10 83 ?? ?? ?? ?? f2 0f 10 b3 ?? ?? ?? ??");
    keep(rotCol.size() == 1 && int32At(rot, rotCol[0] + 4) == m_at.atomPosMatrix + 3 * 8 &&
             int32At(rot, rotCol[0] + 12) == m_at.atomPosMatrix + 7 * 8 &&
             int32At(rot, rotCol[0] + 20) == m_at.atomPosMatrix + 15 * 8,
        "DaAtom::m_Pos.m_Transform", {&m_at.atomPosMatrix});

    // API 1.2 live damage & per-room air offsets.
    const QByteArray dmgCode = code("_ZNK8DaVessel20HitsDamageStructuralEv").left(0x40);
    const QVector<int> dmgLock = find(dmgCode, "4c 8d a9 ?? ?? ?? ??");
    const QVector<int> dmgObj = find(dmgCode, "48 8d 8b ?? ?? ?? ??");
    keep(dmgLock.size() == 1 && dmgObj.size() == 1 &&
             int32At(dmgCode, dmgLock[0] + 3) == m_at.vesselDamageLock &&
             int32At(dmgCode, dmgObj[0] + 3) == m_at.vesselDamage,
        "DaVessel::m_Damage", {&m_at.vesselDamageLock, &m_at.vesselDamage});

    const QByteArray airCode = code("_ZNK4DaSc11AirPressureERK7QString").left(0x40);
    const QVector<int> airLock = find(airCode, "4c 8d b1 ?? ?? ?? ??");
    const QVector<int> airHash = find(airCode, "48 8b 9e ?? ?? ?? ??");
    keep(airLock.size() == 1 && airHash.size() == 1 &&
             int32At(airCode, airLock[0] + 3) == m_at.scAirLock &&
             int32At(airCode, airHash[0] + 3) == m_at.scAirPressures,
        "DaSc::m_AirPressures", {&m_at.scAirLock, &m_at.scAirPressures});

    // API 1.3 ambient-walker predicate & interact-HUD offsets.
    const QByteArray parentCode = code("_ZNK6DaAtom6ParentEv").left(0x70);
    const QVector<int> parentId = find(parentCode, "8b 83 ?? ?? 00 00");
    keep(parentId.size() == 1 && int32At(parentCode, parentId[0] + 2) == m_at.atomParentId,
         "DaAtom::m_ParentId", {&m_at.atomParentId});

    const QByteArray stSysCode = code("_ZNK10DaCreature12StationSysIdEv").left(0x40);
    const QVector<int> stLock = find(stSysCode, "4c 8d a9 ?? ?? 00 00");
    const QVector<int> stId = find(stSysCode, "41 0f b7 9c 24 ?? ?? 00 00");
    keep(stLock.size() == 1 && stId.size() == 1 &&
             int32At(stSysCode, stLock[0] + 3) == m_at.creatureStationLock &&
             int32At(stSysCode, stId[0] + 5) == m_at.creatureStationId,
         "DaCreature::m_StationId", {&m_at.creatureStationLock, &m_at.creatureStationId});

    const QByteArray ordCode = code("_ZNK10DaSentient5OrderEv").left(0x40);
    const QVector<int> ordLock = find(ordCode, "4c 8d a1 ?? ?? 00 00");
    const QVector<int> ordVec = find(ordCode, "48 8b 8b ?? ?? 00 00");
    keep(ordLock.size() == 1 && ordVec.size() == 1 &&
             int32At(ordCode, ordLock[0] + 3) == m_at.sentientOrderLock &&
             int32At(ordCode, ordVec[0] + 3) == m_at.sentientOrders,
         "DaSentient::m_AIOrders", {&m_at.sentientOrderLock, &m_at.sentientOrders});

    const QByteArray asgnCode = code("_ZNK9DaCitizen12AssignedShipEv").left(0x10);
    const QVector<int> asgnOff = find(asgnCode, "8b 92 ?? ?? 00 00");
    keep(asgnOff.size() == 1 && int32At(asgnCode, asgnOff[0] + 2) == m_at.citizenAssignedShip,
         "DaCitizen::m_AssignedShip", {&m_at.citizenAssignedShip});

    const QByteArray gearCode = code("_ZNK9DaCitizen15LockGearForReadEv").left(0x28);
    const QVector<int> gearLock = find(gearCode, "48 8d 89 ?? ?? 00 00");
    const QVector<int> gearObj = find(gearCode, "48 8d 83 ?? ?? 00 00");
    keep(gearLock.size() == 1 && gearObj.size() == 1 &&
             int32At(gearCode, gearLock[0] + 3) == m_at.citizenGearLock &&
             int32At(gearCode, gearObj[0] + 3) == m_at.citizenGear,
         "DaCitizen::m_Gear", {&m_at.citizenGearLock, &m_at.citizenGear});

    const QByteArray indCode = code("_ZN5DaNpc17SetIndestructibleEb").left(0x10);
    const QVector<int> indOff = find(indCode, "88 91 ?? ?? 00 00");
    keep(indOff.size() == 1 && int32At(indCode, indOff[0] + 2) == m_at.npcIndestructible,
         "DaNpc::m_Indestructible", {&m_at.npcIndestructible});

    const QByteArray roleCode = code("_ZNK5DaNpc7NpcRoleEv").left(0x10);
    const QVector<int> roleOff = find(roleCode, "0f b6 81 ?? ?? 00 00");
    keep(roleOff.size() == 1 && int32At(roleCode, roleOff[0] + 3) == m_at.npcRole,
         "DaNpc::m_Role", {&m_at.npcRole});

    const QByteArray compCode = code("_ZN5DaNpc12SetCompanionERK4AuId").left(0x38);
    const QVector<int> compLock = find(compCode, "4c 8d a9 ?? ?? 00 00");
    const QVector<int> compId = find(compCode, "41 89 84 24 ?? ?? 00 00");
    keep(compLock.size() == 1 && compId.size() == 1 &&
             int32At(compCode, compLock[0] + 3) == m_at.npcLock &&
             int32At(compCode, compId[0] + 4) == m_at.npcCompanion,
         "DaNpc::m_Companion", {&m_at.npcLock, &m_at.npcCompanion});

    const QByteArray riCode = code("_ZN14AuDesignerView20RenderInteractPromptEv").left(0x98);
    const QVector<int> riPtr = find(riCode, "48 8b 81 ?? ?? 00 00 0f b6 68 ??");
    const QVector<int> ipLock = find(riCode, "4c 8d a1 ?? ?? 00 00");
    const QVector<int> ipStr = find(riCode, "48 8b 93 ?? ?? 00 00");
    keep(riPtr.size() == 1 &&
             int32At(riCode, riPtr[0] + 3) == m_at.designerRenderInfo &&
             quint8(riCode.at(riPtr[0] + 10)) == m_at.ariShowHud,
         "AuDesignerView::m_RenderInfo", {&m_at.designerRenderInfo, &m_at.ariShowHud});
    keep(ipLock.size() == 1 && ipStr.size() == 1 &&
             int32At(riCode, ipLock[0] + 3) == m_at.designerInteractPromptLock &&
             int32At(riCode, ipStr[0] + 3) == m_at.designerInteractPrompt,
         "AuDesignerView::m_InteractPrompt", {&m_at.designerInteractPromptLock, &m_at.designerInteractPrompt});

    // API 1.3 world/building/roster offsets.
    const QByteArray bdRxCode = code("_ZN4DaBd8RxUpdateER11QDataStreamb").left(0x600);
    const QVector<int> bdAir = find(bdRxCode, "83 e2 01 41 88 95 ?? ?? 00 00 89 c2 66 c1 ea 0c 83 e2 01 41 88 95 ?? ?? 00 00");
    keep(bdAir.size() == 1 && int32At(bdRxCode, bdAir[0] + 6) == m_at.bdHasAir &&
             int32At(bdRxCode, bdAir[0] + 22) == m_build->at.bdPowerSupplyShort,
         "DaBd::m_HasAir", {&m_at.bdHasAir});

    const QByteArray pwrShortCode = code("_ZN4DaBd19SetPowerSupplyShortEb").left(0x20);
    const QVector<int> pwrShort = find(pwrShortCode, "38 91 ?? ?? 00 00 74 ?? 48 8b 01 88 91 ?? ?? 00 00");
    keep(pwrShort.size() == 1 && int32At(pwrShortCode, pwrShort[0] + 2) == m_at.bdPowerSupplyShort &&
             int32At(pwrShortCode, pwrShort[0] + 13) == m_at.bdPowerSupplyShort,
         "DaBd::m_PowerSupplyShort", {&m_at.bdPowerSupplyShort});

    const QByteArray bdCapCode = code("_ZNK4DaBd9CapitolIdEv").left(0x58);
    const QVector<int> bdInd = find(bdCapCode, "83 ba ?? ?? 00 00 7b");
    const QVector<int> bdLck = find(bdCapCode, "4c 8d aa ?? ?? 00 00");
    const QVector<int> bdCap = find(bdCapCode, "8b 9b ?? ?? 00 00");
    keep(bdInd.size() == 1 && int32At(bdCapCode, bdInd[0] + 2) == m_at.bdIndustryType,
         "DaBd::m_IndustryType", {&m_at.bdIndustryType});
    keep(bdLck.size() == 1 && bdCap.size() == 1 &&
             int32At(bdCapCode, bdLck[0] + 3) == m_at.bdLock &&
             int32At(bdCapCode, bdCap[0] + 2) == m_at.bdCapitolId,
         "DaBd::m_CapitolId", {&m_at.bdLock, &m_at.bdCapitolId});

    const QByteArray bdPlatCode = code("_ZNK9DaWorldLL17FindBdsOnPlatformERK4AuIdR10DaAtomList").left(0x100);
    const QVector<int> bdPlat = find(bdPlatCode, "4c 8d a0 ?? ?? 00 00 4c 89 e1 ff 15 ?? ?? ?? ?? 8b bb ?? ?? 00 00");
    keep(bdPlat.size() == 1 && int32At(bdPlatCode, bdPlat[0] + 3) == m_build->at.bdLock &&
             int32At(bdPlatCode, bdPlat[0] + 18) == m_at.bdPlatformId,
         "DaBd::m_PlatformId", {&m_at.bdPlatformId});

    // DaBd::FloorHt asks the design for a floor with the states of doors and lifts, and the report for the top of the hull
    // (AuBdReport::m_HullMax.z, 0x60 into it).
    const QByteArray bdFloor = code("_ZNK4DaBd7FloorHtERK7AuPointS2_RdRbS4_RS0_bPK6DaAtom").left(0x200);
    const QVector<int> bdDesLock = find(bdFloor, "4c 8d b1 ?? ?? 00 00 4c 89 f1 ff 15");
    const QVector<int> bdStates = find(bdFloor, "49 8d 84 24 ?? ?? 00 00");
    const QVector<int> bdTop = find(bdFloor, "f2 45 0f 10 84 24 ?? ?? 00 00");
    keep(bdDesLock.size() == 1 && bdStates.size() == 2 && bdTop.size() == 1 && int32At(bdFloor, bdDesLock[0] + 3) == m_at.bdDesignLock &&
             int32At(bdFloor, bdStates[0] + 4) == m_at.bdLifts && int32At(bdFloor, bdStates[1] + 4) == m_at.bdDoorStates &&
             int32At(bdFloor, bdTop[0] + 6) == m_at.bdDesignReport + 0x60,
         "DaBd::m_Design", {&m_at.bdDesignLock, &m_at.bdDesignReport, &m_at.bdDoorStates, &m_at.bdLifts});

    const QByteArray bdOut = code("_ZNK4DaBdrsER11QDataStream").left(0x100);
    const QVector<int> bdMor = find(bdOut, "0f be 96 ?? ?? 00 00");
    keep(bdMor.size() == 3 && int32At(bdOut, bdMor[0] + 3) == m_build->at.bdIndustryType && int32At(bdOut, bdMor[1] + 3) == m_at.bdMorale,
         "DaBd::m_Morale", {&m_at.bdMorale});
    const QByteArray bdResCode = code("_ZNK4DaBd22ResidentsReadyToDepartEb").left(0x80);
    const QVector<int> bdRes = find(bdResCode, "41 0f b7 bd ?? ?? 00 00");
    keep(bdRes.size() == 1 && int32At(bdResCode, bdRes[0] + 4) == m_at.bdResidents,
         "DaBd::m_Residents", {&m_at.bdResidents});

    const QByteArray bdWrkCode = code("_ZN4DaBd15UnemployWorkersEv").left(0x60);
    const QVector<int> bdWrk = find(bdWrkCode, "0f b7 b3 ?? ?? 00 00");
    keep(bdWrk.size() == 1 && int32At(bdWrkCode, bdWrk[0] + 3) == m_at.bdWorkers,
         "DaBd::m_Workers", {&m_at.bdWorkers});

    const QByteArray bdAirCode = code("_ZNK4DaBd11AirPressureERK7QString").left(0x40);
    const QVector<int> bdAirLck = find(bdAirCode, "4c 8d b1 ?? ?? 00 00");
    const QVector<int> bdAirHash = find(bdAirCode, "48 8b 9e ?? ?? 00 00");
    keep(bdAirLck.size() == 1 && bdAirHash.size() == 1 &&
             int32At(bdAirCode, bdAirLck[0] + 3) == m_at.bdAirLock &&
             int32At(bdAirCode, bdAirHash[0] + 3) == m_at.bdAirPressures,
         "DaBd::m_AirPressures", {&m_at.bdAirLock, &m_at.bdAirPressures});

    const QByteArray vRosterCode = code("_ZN8DaVessel15ReconcileRosterEv").left(0x48);
    const QVector<int> vRoster = find(vRosterCode, "4c 8d b1 ?? ?? 00 00 4d 8d a5 ?? ?? 00 00");
    keep(vRoster.size() == 1 && int32At(vRosterCode, vRoster[0] + 3) == m_at.vesselRosterLock &&
             int32At(vRosterCode, vRoster[0] + 10) == m_at.vesselRoster,
         "DaVessel::m_Roster", {&m_at.vesselRosterLock, &m_at.vesselRoster});

    const QByteArray wGeoCode = code("_ZN9DaWorldLL23DeleteGeologicalFeatureERK10AuGlobeLLF").left(0x60);
    const QVector<int> wGeoLck = find(wGeoCode, "4c 8d b1 ?? ?? 00 00");
    const QVector<int> wGeoObj = find(wGeoCode, "4c 8d be ?? ?? 00 00");
    keep(wGeoLck.size() == 1 && wGeoObj.size() == 1 &&
             int32At(wGeoCode, wGeoLck[0] + 3) == m_at.worldGeologyLock &&
             int32At(wGeoCode, wGeoObj[0] + 3) == m_at.worldGeologicalFeatures,
         "DaWorldLL::m_GeologicalFeatures", {&m_at.worldGeologyLock, &m_at.worldGeologicalFeatures});

    const QByteArray wEncCode = code("_ZNK9DaWorldLL12HasEnclosureEv").left(0x50);
    const QVector<int> wEncLck = find(wEncCode, "4c 8d a1 ?? ?? 00 00");
    const QVector<int> wEncPtr = find(wEncCode, "48 83 bb ?? ?? 00 00 00");
    const QVector<int> wEncVal = find(wEncCode, "80 bb ?? ?? 00 00 00");
    keep(wEncLck.size() == 1 && wEncPtr.size() == 1 && wEncVal.size() == 1 &&
             int32At(wEncCode, wEncLck[0] + 3) == m_at.worldEnclosureLock &&
             int32At(wEncCode, wEncPtr[0] + 3) == m_at.worldEnclosures &&
             int32At(wEncCode, wEncVal[0] + 2) == m_at.worldEnclosuresValid,
         "DaWorldLL::m_Enclosures", {&m_at.worldEnclosureLock, &m_at.worldEnclosures, &m_at.worldEnclosuresValid});

    const QByteArray rotTimeCode = code("_ZNK13DaWorldSphere19CalcAngleOfRotationEv").left(0x40);
    const QVector<int> skewCmp = find(rotTimeCode, "48 83 bb ?? ?? 00 00 00");
    const QVector<int> skewAdd = find(rotTimeCode, "48 03 83 ?? ?? 00 00");
    keep(skewCmp.size() == 1 && skewAdd.size() == 1 &&
             int32At(rotTimeCode, skewCmp[0] + 3) == m_at.auGlobalServerSkew &&
             int32At(rotTimeCode, skewAdd[0] + 3) == m_at.auGlobalServerSkew,
         "AuGlobal::m_ServerMSecSkew", {&m_at.auGlobalServerSkew});
#elif defined(__linux__)
    if (!m_build)
        return;
    m_at = m_build->at;
    const auto keep = [this](bool right, const char* name, std::initializer_list<int*> places) {
        if (right)
            return;
        m_unknown << QLatin1String(name);
        for (int* place : places)
            *place = 0;
    };

    keep(isSaneOffset(m_at.vesselShields), "DaVessel::m_ShieldCap", {&m_at.vesselShields});
    keep(isSaneOffset(m_at.vesselCloaked), "DaVessel::m_Cloaked", {&m_at.vesselCloaked});
    keep(isSaneOffset(m_at.vesselMoored), "DaVessel::m_Moored", {&m_at.vesselMoored});
    keep(isSaneOffset(m_at.console) && isSaneOffset(m_at.consoleLock), "DaCreature::m_Console", {&m_at.console, &m_at.consoleLock});
    keep(isSaneOffset(m_at.stationLock) && isSaneOffset(m_at.stationBlips), "DpStationSensor::m_SensorBlips",
         {&m_at.stationLock, &m_at.stationBlips});
    keep(isSaneOffset(m_at.blipAtom) && isSaneOffset(m_at.blipPlace), "AuSensorBlip", {&m_at.blipAtom, &m_at.blipPlace});
    keep(isSaneOffset(m_at.partBits), "AuScPart::m_Bits", {&m_at.partBits});
    keep(isSaneOffset(m_at.scAudioSiren), "DaSc::m_AudioShip[AS_Siren]", {&m_at.scAudioSiren});
    keep(isSaneOffset(m_at.scSiren), "DaSc::m_Siren", {&m_at.scSiren});
    keep(isSaneOffset(m_at.scVaosCreated), "DaSc::m_VAOsCreated", {&m_at.scVaosCreated});
    keep(isSaneOffset(m_at.scSurfaceTex), "DaSc::m_SurfaceTex", {&m_at.scSurfaceTex});
    keep(isSaneOffset(m_at.scAmbientRgb), "DaSc::m_AmbientR", {&m_at.scAmbientRgb});
    keep(isSaneOffset(m_at.atomEffects) && isSaneOffset(m_at.atomEffectsLock), "DaAtom::m_Effects",
         {&m_at.atomEffects, &m_at.atomEffectsLock});
    keep(isSaneOffset(m_at.atomPosLock) && isSaneOffset(m_at.atomVector), "DaAtom::m_Vector",
         {&m_at.atomPosLock, &m_at.atomVector});
    keep(isSaneOffset(m_at.atomPosMatrix), "DaAtom::m_Pos.m_Transform", {&m_at.atomPosMatrix});
    keep(isSaneOffset(m_at.vesselDamageLock) && isSaneOffset(m_at.vesselDamage), "DaVessel::m_Damage",
         {&m_at.vesselDamageLock, &m_at.vesselDamage});
    keep(isSaneOffset(m_at.scAirLock) && isSaneOffset(m_at.scAirPressures), "DaSc::m_AirPressures",
         {&m_at.scAirLock, &m_at.scAirPressures});
    keep(isSaneOffset(m_at.atomParentId), "DaAtom::m_ParentId", {&m_at.atomParentId});
    keep(isSaneOffset(m_at.creatureStationLock) && isSaneOffset(m_at.creatureStationId), "DaCreature::m_StationId",
         {&m_at.creatureStationLock, &m_at.creatureStationId});
    keep(isSaneOffset(m_at.sentientOrderLock) && isSaneOffset(m_at.sentientOrders), "DaSentient::m_AIOrders",
         {&m_at.sentientOrderLock, &m_at.sentientOrders});
    keep(isSaneOffset(m_at.citizenAssignedShip), "DaCitizen::m_AssignedShip", {&m_at.citizenAssignedShip});
    keep(isSaneOffset(m_at.citizenGearLock) && isSaneOffset(m_at.citizenGear), "DaCitizen::m_Gear",
         {&m_at.citizenGearLock, &m_at.citizenGear});
    keep(isSaneOffset(m_at.npcIndestructible), "DaNpc::m_Indestructible", {&m_at.npcIndestructible});
    keep(isSaneOffset(m_at.npcRole), "DaNpc::m_Role", {&m_at.npcRole});
    keep(isSaneOffset(m_at.npcLock) && isSaneOffset(m_at.npcCompanion), "DaNpc::m_Companion",
         {&m_at.npcLock, &m_at.npcCompanion});
    keep(isSaneOffset(m_at.designerRenderInfo) && isSaneOffset(m_at.ariShowHud), "AuDesignerView::m_RenderInfo",
         {&m_at.designerRenderInfo, &m_at.ariShowHud});
    keep(isSaneOffset(m_at.designerInteractPromptLock) && isSaneOffset(m_at.designerInteractPrompt),
         "AuDesignerView::m_InteractPrompt", {&m_at.designerInteractPromptLock, &m_at.designerInteractPrompt});
    keep(isSaneOffset(m_at.bdHasAir), "DaBd::m_HasAir", {&m_at.bdHasAir});
    keep(isSaneOffset(m_at.bdPowerSupplyShort), "DaBd::m_PowerSupplyShort", {&m_at.bdPowerSupplyShort});
    keep(isSaneOffset(m_at.bdIndustryType), "DaBd::m_IndustryType", {&m_at.bdIndustryType});
    keep(isSaneOffset(m_at.bdLock) && isSaneOffset(m_at.bdCapitolId), "DaBd::m_CapitolId", {&m_at.bdLock, &m_at.bdCapitolId});
    keep(isSaneOffset(m_build->at.bdLock) && isSaneOffset(m_at.bdPlatformId), "DaBd::m_PlatformId", {&m_at.bdPlatformId});
    keep(isSaneOffset(m_at.bdResidents), "DaBd::m_Residents", {&m_at.bdResidents});
    keep(isSaneOffset(m_at.bdWorkers), "DaBd::m_Workers", {&m_at.bdWorkers});
    keep(isSaneOffset(m_at.bdAirLock) && isSaneOffset(m_at.bdAirPressures), "DaBd::m_AirPressures", {&m_at.bdAirLock, &m_at.bdAirPressures});
    keep(isSaneOffset(m_at.vesselRosterLock) && isSaneOffset(m_at.vesselRoster), "DaVessel::m_Roster", {&m_at.vesselRosterLock, &m_at.vesselRoster});
    keep(isSaneOffset(m_at.worldGeologyLock) && isSaneOffset(m_at.worldGeologicalFeatures), "DaWorldLL::m_GeologicalFeatures",
         {&m_at.worldGeologyLock, &m_at.worldGeologicalFeatures});
    keep(isSaneOffset(m_at.worldEnclosureLock) && isSaneOffset(m_at.worldEnclosures) && isSaneOffset(m_at.worldEnclosuresValid),
         "DaWorldLL::m_Enclosures", {&m_at.worldEnclosureLock, &m_at.worldEnclosures, &m_at.worldEnclosuresValid});
    keep(isSaneOffset(m_at.bdConstructionLock) && isSaneOffset(m_at.bdConstructPtr), "DaBd::m_pConstruct",
         {&m_at.bdConstructionLock, &m_at.bdConstructPtr});
    keep(isSaneOffset(m_at.bdDesignLock) && isSaneOffset(m_at.bdDesignReport) && isSaneOffset(m_at.bdDoorStates) && isSaneOffset(m_at.bdLifts),
         "DaBd::m_DesignReport", {&m_at.bdDesignLock, &m_at.bdDesignReport, &m_at.bdDoorStates, &m_at.bdLifts});
    keep(isSaneOffset(m_at.bdMorale), "DaBd::m_Morale", {&m_at.bdMorale});
    keep(isSaneOffset(m_at.worldCachedRoadNetLock) && isSaneOffset(m_at.worldCachedRoadNet), "DaWorldLL::m_CachedRoadNet",
         {&m_at.worldCachedRoadNetLock, &m_at.worldCachedRoadNet});
    keep(isSaneOffset(m_at.sentientAlertLock) && isSaneOffset(m_at.sentientAlert), "DaSentient::m_Alert",
         {&m_at.sentientAlertLock, &m_at.sentientAlert});
    keep(isSaneOffset(m_at.sentientSpokeLock) && isSaneOffset(m_at.sentientLastSpoke), "DaSentient::m_LastSpoke",
         {&m_at.sentientSpokeLock, &m_at.sentientLastSpoke});
    keep(isSaneOffset(m_at.creatureBody), "DaCreature::m_pBody", {&m_at.creatureBody});
    keep(isSaneOffset(m_at.auGlobalServerSkew), "AuGlobal::m_ServerMSecSkew", {&m_at.auGlobalServerSkew});
#endif
}

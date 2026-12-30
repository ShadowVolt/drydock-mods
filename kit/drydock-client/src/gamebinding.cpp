// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// class layouts and call signatures. Source paths are under the source's src/lib. Each offset is also
// checked against the shipped client's code bytes or vtables in init() before it is used.
#include "gamebinding.h"

#include "guards.h"
#include "knownbuilds.h"
#include "patterns.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QSpinBox>
#include <QFile>
#include <QWidget>

#include <cstring>
#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__)
#include <dlfcn.h>
#include <link.h>
#include <unistd.h>
#endif

namespace {

// Builds callable pointers to the client's functions. A non-virtual Itanium-ABI member function
// pointer is {address, this-adjustment 0}; calling through it gives exactly the client's own
// calling convention for that member (this, hidden return slot, arguments), since the client and
// this plugin are built by the same GCC family for x86_64-w64-mingw32.
template <typename F>
F member(quintptr address)
{
    static_assert(sizeof(F) == 2 * sizeof(void*), "Itanium member function pointer");
    struct
    {
        quintptr ptr;
        std::ptrdiff_t adj;
    } raw{address, 0};
    F f;
    std::memcpy(&f, &raw, sizeof f);
    return f;
}

template <typename T>
T& field(const void* obj, int offset)
{
    return *reinterpret_cast<T*>(reinterpret_cast<quintptr>(obj) + offset);
}

quintptr vslot(const void* obj, int slotOffset)
{
    const quintptr vt = *reinterpret_cast<const quintptr*>(obj);
    return *reinterpret_cast<const quintptr*>(vt + slotOffset);
}

// The builds the hook knows, and the values that differ between them, are in knownbuilds.cpp. A new client
// build is refused until a person has checked it and added it there. Check every offset, slot and size below
// against the new binary by hand first: the code-byte checks are short patterns that a changed function can
// match by chance (README, "Adding a build").

// Symbols the hook calls or checks. Every one must be present.
const char* const S_LoadFromFile = "_ZN8AuDesign12LoadFromFileERK7QStringh";
const char* const S_LoadedFromFile = "_ZN5AuApp22DesignerLoadedFromFileER8AuDesign";
const char* const S_LibFinalize = "_ZN5AuApp29DesignerLibraryFinalizeDesignEP8AuDesignj";
const char* const S_DlgCtor = "_ZN15AuScFinalizeDlgC1ERK8AuDesignRK6QImageRK4AuIdRK7QStringP7QWidget";
const char* const S_DlgD0 = "_ZN15AuScFinalizeDlgD0Ev";
const char* const S_DlgVt = "_ZTV15AuScFinalizeDlg";
const char* const S_Finalize = "_ZN10AuScDesign14FinalizeDesignER11QStringListR15QProgressDialog";
const char* const S_ScVt = "_ZTV10AuScDesign";
const char* const S_ScClone = "_ZNK10AuScDesign5CloneEv";
const char* const S_ScD0 = "_ZN10AuScDesignD0Ev";
const char* const S_Pack = "_ZNK8AuDesign4PackEv";
const char* const S_ClearArch = "_ZN8AuDesign25ClearArchitectForFileSaveERK4AuId";
const char* const S_LockScene = "_ZN14AuDesignerView13LockSceneAtomEPP8DaPerson";
const char* const S_UnlockScene = "_ZN14AuDesignerView15UnlockSceneAtomEv";
const char* const S_EndCommands = "_ZN14AuDesignerView11EndCommandsEv";
const char* const S_InDesignEnv = "_ZNK14AuDesignerView21IsInDesignEnvironmentEv";
const char* const S_DesignMode = "_ZNK14AuDesignerView10DesignModeEv";
const char* const S_ConfirmLose = "_ZN14AuDesignerView26DesignerConfirmLoseChangesEv";
const char* const S_SelChanged = "_ZN14AuDesignerView24DesignerSelectionChangedEv";
const char* const S_PersonVt = "_ZTV8DaPerson";
const char* const S_PersonName = "_ZNK8DaPerson4NameEv";
const char* const S_FindDesigner = "_ZN6DaAtom23FindParentDesignerInEnvEv";
const char* const S_LockDesign = "_ZN10DaDesigner17LockDesignForReadEv";
const char* const S_UnlockDesign = "_ZN10DaDesigner12UnlockDesignEv";
const char* const S_ConfirmLeaveOld = "_ZN15AuDesignerFrame19ConfirmLeaveOldModeEv";
const char* const S_SetOldShip = "_ZN15AuDesignerFrame14SetOldShipModeEb";
const char* const S_SetObjectMode = "_ZN15AuDesignerFrame21DesignerSetObjectModeEb";
const char* const S_SelClear = "_ZN5QHashIt14AuScSelectInfoE5clearEv";
const char* const S_New = "_Znwy";
const char* const S_AuGlobal = "gp_AuGlobal";
// Stock functions whose code bytes pin the layout facts.
const char* const S_DesignerFinalize = "_ZN14AuDesignerView16DesignerFinalizeEv";
const char* const S_DesignerOpen = "_ZN14AuDesignerView12DesignerOpenEv";
const char* const S_DoSpacecraft = "_ZN15AuScFinalizeDlg12DoSpacecraftEv";

// Round 3: the library list, storage media and open-from-library.
const char* const S_LibRequest = "_ZN5AuApp23ScLibraryRequestDesignsEv";
const char* const S_EntryName = "_ZNK19AuScDesignListEntry4NameEv";
const char* const S_EntryStateName = "_ZNK19AuScDesignListEntry9StateNameEv";
const char* const S_EntryArchName = "_ZNK19AuScDesignListEntry13ArchitectNameEv";
const char* const S_EntryReportText = "_ZNK19AuScDesignListEntry10ReportTextEv";
const char* const S_EntryReport = "_ZNK19AuScDesignListEntry6ReportEv";
const char* const S_ViewVt = "_ZTV14AuDesignerView";
const char* const S_SceneAtomId = "_ZNK14AuDesignerView11SceneAtomIdEv";
const char* const S_SceneAtomEmpire = "_ZNK14AuDesignerView15SceneAtomEmpireEv";
const char* const S_OldShipAsk = "_ZN14AuDesignerView18OldShipAskToFinishEv";
const char* const S_GearSaveCtor = "_ZN18AuDesignerGearSaveC1ERK4AuIdP7QWidget";
const char* const S_GearSaveD0 = "_ZN18AuDesignerGearSaveD0Ev";
const char* const S_GearSaveVt = "_ZTV18AuDesignerGearSave";
const char* const S_GearSaveId = "_ZNK18AuDesignerGearSave8DesignIdEv";
const char* const S_GearSaveCanCopy = "_ZNK18AuDesignerGearSave7CanCopyEv";
const char* const S_GearSaveCanView = "_ZNK18AuDesignerGearSave7CanViewEv";
const char* const S_GearSaveUseOnce = "_ZNK18AuDesignerGearSave7UseOnceEv";
const char* const S_GearSaveStance = "_ZNK18AuDesignerGearSave9MinStanceEv";
const char* const S_GearSaveSaveDesign = "_ZN18AuDesignerGearSave10SaveDesignEv";
const char* const S_GearSaveMediaChanged = "_ZN18AuDesignerGearSave16GearMediaChangedEi";
const char* const S_ExecDialog = "_ZN7AuFrame10ExecDialogER8AuDialog";
const char* const S_ExEntryCtor = "_ZN23AuScDesignExchangeEntryC1ERK10AuScReporthjbbbjN5AuDef16POLITICAL_STANCEE";
const char* const S_ExEntryD1 = "_ZN23AuScDesignExchangeEntryD1Ev";
const char* const S_SaveToGear = "_ZN5AuApp20ScExchangeSaveToGearERK23AuScDesignExchangeEntryRK9AuGearPos";
const char* const S_StudioSaveToFile = "_ZNK10DaDesigner10SaveToFileERK4AuIdRK7QStringPK6QImage";
const char* const S_LibOpenDlgId = "_ZNK18AuDesignLibOpenDlg8DesignIdEv";
const char* const S_DesignerGearSaveSc = "_ZN14AuDesignerView18DesignerGearSaveScEv";
const char* const S_DesignerScLibraryOpen = "_ZN14AuDesignerView21DesignerScLibraryOpenEv";
const char* const S_PersonLockGear = "_ZNK8DaPerson15LockGearForReadEv";
const char* const S_PersonUnlockGear = "_ZNK8DaPerson10UnlockGearEv";
const char* const S_GearItemAt = "_ZNK6AuGear6ItemAtERK9AuGearPos";
const char* const S_GearSaveListMedia = "_ZN18AuDesignerGearSave9ListMediaEv";
const char* const S_Delete = "_ZdlPv";
const char* const S_AddListEntry = "_ZN14AuClientGlobal28DesignerAddScDesignListEntryERK10AuScReporthRK6QImage";

// Round 4: crash guards and the building window. Checked on their own, not in kAllSymbols, so a change
// here turns off one guard rather than the whole hook.
const char* const S_DeleteFlora = "_ZN12DaWorldGlobe24DeleteFloraDeviceObjectsER11AuGLEffectsR14AuGLModelMaker";
const char* const S_BuildingChanged = "_ZN12DaWorldGlobe15BuildingChangedERK11AuMatrix4x4dR14AuGLModelMaker";
const char* const S_MemoryLogLine = "_ZN13AuWorldMemory7LogLineER17AuOpenGLFunctionsi";
const char* const S_ThreadCount = "_ZN13AuWorldMemory11ThreadCountEv";
const char* const S_ExpPostReady = "_ZN9AuExpPost5ReadyEv";
const char* const S_ExpParticlesDraw = "_ZN14AuExpParticles4DrawER11AuGLEffectsRK11AuMatrix4x4S4_ijby";
const char* const S_SectorRender =
    "_ZN8DaSector17RenderEnvironmentERK11AuMatrix4x4S2_S2_R16AuAtomRenderInfoP8DaPerson";
const char* const S_SectorVt = "_ZTV8DaSector";
const char* const S_GalaxyVt = "_ZTV8DaGalaxy";
const char* const S_SectorSeed = "_ZNK8DaSector7GenSeedEv";
const char* const S_FindSectorAt = "_ZNK8DaGalaxy12FindSectorAtERK7AuPoint";
const char* const S_AtomLocation = "_ZNK6DaAtom8LocationEv";
const char* const S_AtomParent = "_ZNK6DaAtom6ParentEv";
const char* const S_HoldSource = "_Z16AuGLSLHoldSourceb";
const char* const S_ShaderSources = "s_GLSLProgramSrc";
const char* const S_VolReady = "_ZN11AuVolClouds5ReadyEv";
const char* const S_VolCreateCloudNoise = "_ZN11AuVolClouds16CreateCloudNoiseEv";
const char* const S_VolCreateBlueNoise = "_ZN11AuVolClouds15CreateBlueNoiseEv";
const char* const S_VolSetCommon = "_ZN11AuVolClouds9SetCommonER14AuGLSLVolCloudRK15AuVolCloudWorld";
const char* const S_VolDrawNebulaFog = "_ZN11AuVolClouds13DrawNebulaFogERK11AuVolNebFogRK11AuMatrix4x4S5_";
const char* const S_VolDrawWormhole = "_ZN11AuVolClouds12DrawWormholeERK13AuVolWormholejRK11AuMatrix4x4S5_";
// hullVolumeFix (hullvolume.h).
const char* const S_HullVolumeProgress = "_ZNK9AuScParts10HullVolumeER15QProgressDialog";
const char* const S_HullVolume = "_ZNK9AuScParts10HullVolumeEv";
const char* const S_HullVolumeVoxels = "_ZNK8AuScHull16HullVolumeVoxelsEtRK9AuScPartsR4QMapI7AuPointbEd";
const char* const S_SilIsInsidePart = "_ZNK16AuScSilhouette3d8IsInsideERK7AuPoint.part.0";
const char* const S_SilIsInside = "_ZNK16AuScSilhouette3d8IsInsideERK7AuPoint";
const char* const S_SilPointIn = "_ZN16AuScSilhouette3d19IsPointInSilhouetteERK7AuPointRK6QImageRK11AuMatrix4x4";
const char* const S_PartsOldPlan = "_ZNK9AuScParts7OldPlanEv";
const char* const S_PartsHullExtents = "_ZNK9AuScParts11HullExtentsER7AuPointS1_";
const char* const S_PointMapDtor = "_ZN4QMapI7AuPointbED1Ev";
const char* const S_ModelRun = "_ZN7AuModel3runEv";
const char* const S_SyncAtomCount = "_ZNK14AuClientGlobal13SyncAtomCountEv";
const char* const S_SetOnLine = "_ZN8DaPerson9SetOnLineEN5AuDef7ACCOUNTEjRK6AuTime";
const char* const S_PersonTock = "_ZN8DaPerson4TockERK6AuTimeS2_RK9AuScriptsR18DtTockTransactions";
const char* const S_DesignEnvExit = "_ZN8DaPerson21DesignEnvironmentExitEv";
const char* const S_LockEther = "_ZN14AuClientGlobal18LockEtheriumDeleteEv";
const char* const S_UnlockEther = "_ZN14AuClientGlobal20UnlockEtheriumDeleteEv";
const char* const S_FindNormalAtom = "_ZNK7AuEther14FindNormalAtomERK4AuId";
const char* const S_AvatarId = "_ZNK5AuApp8AvatarIdEv";
const char* const S_ParentControl = "_ZNK8DaPerson17ParentControlAtomEv";
const char* const S_BldVt = "_ZTV13AuBldBuilding";
const char* const S_BldTrash = "_ZN13AuBldBuilding12TrashPressedEv";
const char* const S_BldCargoSelected = "_ZN13AuBldBuilding13CargoSelectedEv";
const char* const S_BuildingTrashItem = "_ZN5AuApp17BuildingTrashItemERK6AuItemRK4AuId";
// Only in builds whose entry has repairsPaletteOnLoad (2.0.9.1 on); checked in init() against the entry.
const char* const S_RepairPalette = "_ZN8AuDesign20RepairTexturePaletteEv";
const char* const S_StudioLoadedFromFile = "_ZN10DaDesigner14LoadedFromFileERK8AuDesign";

const char* const kAllSymbols[] = {
    S_LoadFromFile, S_LoadedFromFile, S_LibFinalize, S_DlgCtor, S_DlgD0, S_DlgVt, S_Finalize, S_ScVt,
    S_ScClone, S_ScD0, S_Pack, S_ClearArch, S_LockScene, S_UnlockScene, S_EndCommands, S_InDesignEnv,
    S_DesignMode, S_ConfirmLose, S_SelChanged, S_PersonVt, S_PersonName, S_FindDesigner, S_LockDesign,
    S_UnlockDesign, S_ConfirmLeaveOld, S_SetOldShip, S_SetObjectMode, S_SelClear,
#ifdef _WIN32
    S_New,
#endif
    S_AuGlobal,
    S_DesignerFinalize, S_DesignerOpen, S_DoSpacecraft,
    S_LibRequest, S_EntryName, S_EntryStateName, S_EntryArchName, S_EntryReportText, S_EntryReport, S_ViewVt,
    S_SceneAtomId, S_SceneAtomEmpire, S_OldShipAsk, S_GearSaveCtor, S_GearSaveD0, S_GearSaveVt, S_GearSaveId,
    S_GearSaveCanCopy, S_GearSaveCanView, S_GearSaveUseOnce, S_GearSaveStance, S_GearSaveSaveDesign,
    S_GearSaveMediaChanged, S_ExecDialog, S_ExEntryCtor, S_ExEntryD1, S_SaveToGear, S_StudioSaveToFile,
    S_LibOpenDlgId, S_DesignerGearSaveSc, S_DesignerScLibraryOpen, S_AddListEntry,
    S_PersonLockGear, S_PersonUnlockGear, S_GearItemAt, S_GearSaveListMedia,
#ifdef _WIN32
    S_Delete,
#endif
};

// Offsets, each pinned by a check in init().
constexpr int kAppRunMode = 0x40;        // AuApp
constexpr int kAppFrame = 0x48;          // AuApp -> AuDesignerFrame*
constexpr int kPersonId = 0x14;          // DaPerson AuId
constexpr int kPersonName = 0x328;       // DaPerson vtable: Name()
constexpr int kAtomState = 0x1c; // DaAtom::m_State (daatom.h:757); Normal is 0 (:678). Pinned in checkKeepOnline.
constexpr int kPersonFindDesigner = 0x498; // DaPerson vtable: FindParentDesignerInEnv()
constexpr int kDesignId = 0x28;          // AuDesign id (int)
constexpr int kDesignName = 0x30;        // AuDesign m_Name (QString)
constexpr int kDesignState = 0x38;       // AuDesign m_State (byte: 0 Edit, 1 Final)
constexpr int kDlgSize = 0xb8;           // sizeof(AuScFinalizeDlg)
constexpr int kDlgDesign = 0x50;         // AuScFinalizeDlg m_Design
constexpr int kViewFileName = 0x608;     // AuDesignerView m_DesignerFileName
constexpr int kViewRenderInfo = 0x158;   // AuDesignerView render info; its selection hash at +0x50
constexpr int kRenderInfoSelection = 0x50;
constexpr int kGlobalAppName = 0x18;     // AuGlobal application name (QString)
constexpr unsigned char kSohFileType = 0x24; // SOH_FILE_TYPE, util/aufilever.h:69
// AuClientGlobal's m_ScDesignListLock and m_ScDesignList differ per build: KnownBuild::clientListMutex/clientList.
constexpr int kViewSceneAtomId = 0x220;  // AuDesignerView vtable: SceneAtomId()
constexpr int kViewSceneAtomEmpire = 0x228; // AuDesignerView vtable: SceneAtomEmpire()
constexpr int kGearSaveSize = 0x200;     // more than sizeof(AuDesignerGearSave) (its last member ends at 0xd0)
// DesignerGearSaveSc's stack frame (checked in init): `sub rsp,0x178`, the exchange entry at rsp+0x60 and
// the dialog at rsp+0xa0. So the entry is at most 0xa0-0x60 bytes and the dialog at most 0x178-0xa0.
constexpr int kGearSaveScFrame = 0x178;
constexpr int kGearSaveScEntry = 0x60;
constexpr int kGearSaveScDlg = 0xa0;
static_assert(kGearSaveScFrame - kGearSaveScDlg <= kGearSaveSize, "the gear-save block must hold the dialog");
static_assert(kGearSaveScDlg - kGearSaveScEntry <= GameBinding::kExchangeEntryStorage,
              "the entry storage must hold the exchange entry");
constexpr int kPersonLockGear = 0xae0;   // DaPerson vtable: LockGearForRead() const
constexpr int kPersonUnlockGear = 0xaf0; // DaPerson vtable: UnlockGear() const
constexpr int kItemCommodity = 0x08;     // AuItem m_CommodityId (quint16), AuItem::CommodityId()
constexpr int kGearSaveMedia = 0x48;     // AuDesignerGearSave m_Media (AuGearPos)
constexpr int kGearSaveMediaName = 0x58; // AuDesignerGearSave m_MediaName (QString)
constexpr int kBldBuyItem = 0x40;        // AuBldBuilding m_BuyItem (AuItem*)
constexpr int kBldBuySpin = 0x78;        // AuBldBuilding m_BuyCountSpin (QSpinBox*)
constexpr int kItemCount = 0x0c;         // AuItem m_Count (quint32), what TrashPressed compares

// "<prefix><v as a little-endian dword>" in hex, for a pinned instruction whose displacement is per build.
QByteArray withDisp32(const char* prefixHex, int v)
{
    QByteArray b = QByteArray::fromHex(prefixHex);
    const quint32 u = quint32(v);
    for (int i = 0; i < 4; ++i)
        b.append(char((u >> (8 * i)) & 0xff));
    return b.toHex();
}

} // namespace

quintptr GameBinding::addr(const char* sym) const
{
    return m_base + m_syms.rva(sym);
}

bool GameBinding::fail(const QString& why)
{
    m_ready = false;
    m_refusal = why;
    return false;
}

bool GameBinding::checkVtableSlot(const char* vtable, int slot, const char* expect)
{
    // Itanium vtable symbol: offset-to-top, typeinfo, then the slots.
    const quintptr got = *reinterpret_cast<const quintptr*>(addr(vtable) + 0x10 + slot);
    if (got != addr(expect))
        return fail(QStringLiteral("Layout check failed: %1 slot 0x%2 isn't %3.")
                        .arg(QLatin1String(vtable)).arg(slot, 0, 16).arg(QLatin1String(expect)));
    return true;
}

bool GameBinding::hasCode(const char* fn, const char* hexBytes, int minCount) const
{
    const quint32 rva = m_syms.rva(fn);
    if (rva == 0)
        return false;
    const quint32 end = m_syms.functionEnd(rva);
    if (end <= rva || end - rva > 0x10000)
        return false;
    const QByteArray code = QByteArray::fromRawData(reinterpret_cast<const char*>(m_base + rva), int(end - rva));
    return countBytes(code, QByteArray::fromHex(hexBytes)) >= minCount;
}

int GameBinding::callsFromTo(const char* fn, const char* callee) const
{
    const quint32 rva = m_syms.rva(fn);
    const quint32 to = m_syms.rva(callee);
    if (rva == 0 || to == 0)
        return 0;
    const quint32 end = m_syms.functionEnd(rva);
    if (end <= rva || end - rva > 0x10000)
        return 0;
    const QByteArray code = QByteArray::fromRawData(reinterpret_cast<const char*>(m_base + rva), int(end - rva));
    return countCallsTo(code, rva, to);
}

bool GameBinding::checkCode(const char* fn, const char* hexBytes, int minCount)
{
    const quint32 rva = m_syms.rva(fn);
    const quint32 end = m_syms.functionEnd(rva);
    if (end <= rva || end - rva > 0x10000)
        return fail(QStringLiteral("Layout check failed: can't size %1.").arg(QLatin1String(fn)));
    const QByteArray code = QByteArray::fromRawData(reinterpret_cast<const char*>(m_base + rva), int(end - rva));
    const int n = countBytes(code, QByteArray::fromHex(hexBytes));
    if (n < minCount)
        return fail(QStringLiteral("Layout check failed: %1 no longer contains %2.")
                        .arg(QLatin1String(fn)).arg(QLatin1String(hexBytes)));
    return true;
}

bool GameBinding::init()
{
    m_ready = false;
    m_knownBuild = false;

#ifdef _WIN32
    // 1. Fingerprint: the running module's file, hashed, against the builds this hook knows.
    wchar_t path[MAX_PATH * 2] = {};
    const DWORD len = GetModuleFileNameW(nullptr, path, DWORD(sizeof path / sizeof path[0]));
    if (len == 0 || len >= sizeof path / sizeof path[0])
        return fail(QStringLiteral("Couldn't find the running client's file."));
    m_exePath = QString::fromWCharArray(path, int(len));
    QFile exe(m_exePath);
    if (!exe.open(QIODevice::ReadOnly))
        return fail(QStringLiteral("Couldn't read the running client's file."));
    const QByteArray bytes = exe.readAll();
    return bindImage(bytes, reinterpret_cast<quintptr>(GetModuleHandleW(nullptr)));
#elif defined(__linux__)
    char buf[4096] = {};
    const ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (len <= 0 || size_t(len) >= sizeof(buf))
        return fail(QStringLiteral("Couldn't find the running client's file."));
    buf[len] = '\0';
    m_exePath = QString::fromLocal8Bit(buf, int(len));
    QFile exe(m_exePath);
    if (!exe.open(QIODevice::ReadOnly))
        return fail(QStringLiteral("Couldn't read the running client's file."));
    const QByteArray bytes = exe.readAll();
    quintptr base = 0;
    dl_iterate_phdr(
        [](struct dl_phdr_info* info, size_t, void* data) -> int {
            if (!info->dlpi_name || info->dlpi_name[0] == '\0') {
                *static_cast<quintptr*>(data) = quintptr(info->dlpi_addr);
                return 1;
            }
            return 0;
        },
        &base);
    return bindImage(bytes, base);
#else
    return fail(QStringLiteral("Unsupported platform."));
#endif
}

bool GameBinding::bindImage(const QByteArray& bytes, quintptr base)
{
    m_ready = false;
    m_knownBuild = false;
    m_build = nullptr;
    m_md5 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Md5).toHex());

    QString err;
    if (!m_syms.load(bytes, &err))
        return fail(QStringLiteral("Can't read the client's symbols: %1").arg(err));
    m_timestamp = m_syms.timestamp();

#ifdef __linux__
    const KnownBuild* known = findKnownBuildById(m_md5, m_syms.buildId());
    if (!known)
        return fail(QStringLiteral("This client build isn't one the hook knows (md5 %1, build-id %2). "
                                   "It does nothing until a person has checked this build.")
                        .arg(m_md5, m_syms.buildId()));
    m_base = base;
    m_build = known;
    m_knownBuild = true;
#else
    const KnownBuild* known = findKnownBuild(m_md5, m_timestamp);
    if (!known)
        return fail(QStringLiteral("This client build isn't one the hook knows (md5 %1, timestamp 0x%2). "
                                   "It does nothing until a person has checked this build.")
                        .arg(m_md5).arg(m_timestamp, 8, 16, QLatin1Char('0')));

    // 2. The module in memory must be that file.
    m_base = base;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(m_base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(m_base + dos->e_lfanew);
    if (nt->FileHeader.TimeDateStamp != m_timestamp || nt->OptionalHeader.SizeOfImage != m_syms.sizeOfImage())
        return fail(QStringLiteral("The client in memory doesn't match its file."));
    m_build = known;
    m_knownBuild = true;
#endif

    // 3. Every symbol present.
    for (const char* s : kAllSymbols)
        if (m_syms.rva(s) == 0)
            return fail(QStringLiteral("Symbol missing: %1").arg(QLatin1String(s)));

    // 4. Vtable slots the hook relies on (data/designs/audesign.h, auscdesign.h; Itanium order).
    if (!checkVtableSlot(S_ScVt, 0x08, S_ScD0) ||        // deleting destructor
        !checkVtableSlot(S_ScVt, 0x28, S_ScClone) ||     // AuDesign::Clone()
        !checkVtableSlot(S_ScVt, 0x60, S_Finalize) ||    // FinalizeDesign, called by DoSpacecraft through +0x60
        !checkVtableSlot(S_DlgVt, 0x20, S_DlgD0) ||      // QObject deleting destructor slot
        !checkVtableSlot(S_PersonVt, kPersonName, S_PersonName) ||
        !checkVtableSlot(S_PersonVt, kPersonFindDesigner, S_FindDesigner))
        return false;

    // 5. Field offsets and sizes, pinned to the stock code that uses them.
#ifdef __linux__
    // DesignerFinalize (Linux SysV x86_64):
    if (!checkCode(S_DesignerFinalize, "bfb8000000e8") ||        // new(0xb8) AuScFinalizeDlg (mov edi,0xb8; call)
        !checkCode(S_DesignerFinalize, "488d4e14") ||            // &person->Id() at +0x14
        !checkCode(S_DesignerFinalize, "ff9028030000") ||        // person->Name() through vtable +0x328
        !checkCode(S_DesignerFinalize, "ff9098040000") ||        // person->FindParentDesignerInEnv() through +0x498
        !checkCode(S_DesignerFinalize, "83f802"))                // DesignMode 2 = spacecraft
        return false;
    // AuScFinalizeDlg ctor: clone stored at +0x50, id cleared at +0x28.
    if (!checkCode(S_DlgCtor, "ff502848894550") || !checkCode(S_DlgCtor, "c7402800000000"))
        return false;
    // DoSpacecraft: m_Design (+0x50) -> FinalizeDesign through vtable +0x60; run mode at app +0x40.
    if (!checkCode(S_DoSpacecraft, "498b7d50") || !checkCode(S_DoSpacecraft, "ff5060") ||
        !checkCode(S_DoSpacecraft, "83784006"))
        return false;
    // FinalizeDesign: state byte at +0x38 set to Final.
    if (!checkCode(S_Finalize, "c6473801"))
        return false;
    // DesignerLibraryFinalizeDesign: the name QString at +0x30.
    if (!checkCode(S_LibFinalize, "488b4630"))
        return false;
    // DesignerOpen: LoadFromFile(.., 0x24), frame at app +0x48, file name at view +0x608,
    // selection hash at (view +0x158) +0x50.
    if (!checkCode(S_DesignerOpen, "be24000000") || !checkCode(S_DesignerOpen, "488b4048", 3) ||
        !checkCode(S_DesignerOpen, "488d8808060000") || !checkCode(S_DesignerOpen, "498b842458010000488d7850"))
        return false;
    // DesignerGearSaveSc: list mutex & hash in AuClientGlobal, entry state at +0x18, entry at +0x10,
    // SceneAtomId/SceneAtomEmpire vtable slots +0x220/+0x228.
    const QByteArray leaListMutex = withDisp32("488dbb", m_build->clientListMutex); // lea rdi,[rbx+mutex]
    const QByteArray movList = withDisp32("488b8b", m_build->clientList);           // mov rcx,[rbx+list]
    if (!checkCode(S_DesignerGearSaveSc, leaListMutex.constData()) ||
        !checkCode(S_DesignerGearSaveSc, movList.constData()) ||
        !checkCode(S_DesignerGearSaveSc, "488d7b10") || !checkCode(S_DesignerGearSaveSc, "440fb67b18") ||
        !checkCode(S_DesignerGearSaveSc, "488b8020020000") || !checkCode(S_DesignerGearSaveSc, "488b8028020000") ||
        !checkCode(S_DesignerGearSaveSc, "488b7848"))
        return false;
    // DesignerAddScDesignListEntry: hash node size 0x40, same mutex and list offsets.
    if (!checkCode(S_AddListEntry, "b940000000"))
        return false;
    if (!checkCode(S_AddListEntry, withDisp32("488d87", m_build->clientListMutex).constData()) ||
        !checkCode(S_AddListEntry, withDisp32("488d83", m_build->clientList).constData()))
        return false;
    // GearMediaChanged writes m_Media (+0x48) and m_MediaName (+0x58); SaveDesign reads +0x58.
    if (!checkCode(S_GearSaveMediaChanged, "48894548") || !checkCode(S_GearSaveMediaChanged, "48895558") ||
        !checkCode(S_GearSaveSaveDesign, "488d5058"))
        return false;
    if (!checkVtableSlot(S_ViewVt, kViewSceneAtomId, S_SceneAtomId) ||
        !checkVtableSlot(S_ViewVt, kViewSceneAtomEmpire, S_SceneAtomEmpire) ||
        !checkVtableSlot(S_GearSaveVt, 0x20, S_GearSaveD0))
        return false;
    // Exchange entry last field written at +0x38.
    if (!checkCode(S_ExEntryCtor, "44886b38"))
        return false;
    // OldShipAskToFinish true return jumps to the epilogue (stack-guard check).
    {
        const quint32 rva = m_syms.rva(S_DesignerGearSaveSc);
        const quint32 end = m_syms.functionEnd(rva);
        if (end <= rva || end - rva > 0x10000)
            return fail(QStringLiteral("Layout check failed: can't size DesignerGearSaveSc."));
        const QByteArray code = QByteArray::fromRawData(reinterpret_cast<const char*>(m_base + rva), int(end - rva));
        quint32 target = 0;
        const QByteArray epilogue = QByteArray::fromHex("488b45c864482b042528000000");
        if (!branchWhenCallReturnsTrue(code, rva, m_syms.rva(S_OldShipAsk), &target) || target < rva ||
            target >= end || code.mid(int(target - rva), epilogue.size()) != epilogue)
            return fail(QStringLiteral("Layout check failed: DesignerGearSaveSc no longer stops when "
                                       "OldShipAskToFinish returns true."));
    }
    // ListMedia: commodity id at +0x08 vs 0x70 / 0x11a; gear lock/unlock slots +0xae0/+0xaf0.
    if (!checkCode(S_GearSaveListMedia, "0fb74508") || !checkCode(S_GearSaveListMedia, "83f870") ||
        !checkCode(S_GearSaveListMedia, "3d1a010000") || !checkCode(S_GearSaveListMedia, "488b80e00a0000") ||
        !checkCode(S_GearSaveListMedia, "488b80f00a0000"))
        return false;
    if (!checkVtableSlot(S_PersonVt, kPersonLockGear, S_PersonLockGear) ||
        !checkVtableSlot(S_PersonVt, kPersonUnlockGear, S_PersonUnlockGear))
        return false;
    if (!checkCode(S_DesignerScLibraryOpen, "be02000000"))
        return false;
#else
    // DesignerFinalize (designer/core/audesignerview.cpp:14601-14656 in the source):
    if (!checkCode(S_DesignerFinalize, "b9b8000000e8") ||        // new(0xb8) AuScFinalizeDlg
        !checkCode(S_DesignerFinalize, "488d4a14") ||            // &person->Id() at +0x14
        !checkCode(S_DesignerFinalize, "ff9028030000") ||        // person->Name() through vtable +0x328
        !checkCode(S_DesignerFinalize, "ff9098040000") ||        // person->FindParentDesignerInEnv() through +0x498
        !checkCode(S_DesignerFinalize, "83f802"))                // DesignMode 2 = spacecraft
        return false;
    // AuScFinalizeDlg ctor (designer/spacecraft/workflow/auscfinalizedlg.cpp:30-35): clone stored at +0x50, id cleared at +0x28.
    if (!checkCode(S_DlgCtor, "ff50284989442450") || !checkCode(S_DlgCtor, "c7402800000000"))
        return false;
    // DoSpacecraft: m_Design (+0x50) -> FinalizeDesign through vtable +0x60; run mode at app +0x40.
    if (!checkCode(S_DoSpacecraft, "498b4e50") || !checkCode(S_DoSpacecraft, "ff5060") ||
        !checkCode(S_DoSpacecraft, "83784006"))
        return false;
    // FinalizeDesign (data/designs/auscdesign.cpp:2791): state byte at +0x38 set to Final.
    if (!checkCode(S_Finalize, "c6413801"))
        return false;
    // DesignerLibraryFinalizeDesign: the name QString at +0x30 must be non-empty or it silently does nothing.
    if (!checkCode(S_LibFinalize, "488b42308b4004"))
        return false;
    // DesignerOpen (shipped): LoadFromFile(.., 0x24), frame at app +0x48, file name at view +0x608,
    // selection hash at (view +0x158) +0x50, app name at AuGlobal +0x18.
    if (!checkCode(S_DesignerOpen, "ba24000000") || !checkCode(S_DesignerOpen, "488b4848", 3) ||
        !checkCode(S_DesignerOpen, "498d842408060000") || !checkCode(S_DesignerOpen, "498b842458010000488d4850") ||
        !checkCode(S_DesignerOpen, "4c8d4018"))
        return false;

    // Round 3. DesignerGearSaveSc (designer/core/audesignerview.cpp:14572-14598; the shipped client has the
    // same body plus OldShipAskToFinish): the list's mutex and hash in AuClientGlobal (per build: 2.0.7 +0x718
    // and +0x720, 2.0.8 +0x748 and +0x750);
    // in a hash node the entry at +0x10 and its state byte at +0x18; SceneAtomId and SceneAtomEmpire
    // through the view's vtable at +0x220 and +0x228; the dialog at rsp+0xa0 and its m_Media passed from
    // rsp+0xe8, so m_Media is at +0x48.
    const QByteArray leaListMutex = withDisp32("488d8f", m_build->clientListMutex); // lea rcx,[rdi+mutex]
    const QByteArray movList = withDisp32("488b8f", m_build->clientList);           // mov rcx,[rdi+list]
    if (!checkCode(S_DesignerGearSaveSc, leaListMutex.constData()) ||
        !checkCode(S_DesignerGearSaveSc, movList.constData()) ||
        !checkCode(S_DesignerGearSaveSc, "488d4f10") || !checkCode(S_DesignerGearSaveSc, "440fb66718") ||
        !checkCode(S_DesignerGearSaveSc, "488b8020020000") || !checkCode(S_DesignerGearSaveSc, "488b8028020000") ||
        !checkCode(S_DesignerGearSaveSc, "4c8db424a0000000") || !checkCode(S_DesignerGearSaveSc, "4c8d8424e8000000"))
        return false;
    // The list's hash nodes are 0x40 bytes (QHash detach_helper's node size in DesignerAddScDesignListEntry),
    // so an entry is 0x30 (ScListEntryMirror).
    if (!checkCode(S_AddListEntry, "41b940000000"))
        return false;
    // The same function takes the same mutex and hash: lea r15,[rcx+mutex]; mov rcx,[rsi+list].
    if (!checkCode(S_AddListEntry, withDisp32("4c8db9", m_build->clientListMutex).constData()) ||
        !checkCode(S_AddListEntry, withDisp32("488b8e", m_build->clientList).constData()))
        return false;
    // GearMediaChanged writes m_Media (+0x48) and m_MediaName (+0x58); SaveDesign reads the name at +0x58.
    if (!checkCode(S_GearSaveMediaChanged, "4989442448") || !checkCode(S_GearSaveMediaChanged, "4989542458") ||
        !checkCode(S_GearSaveSaveDesign, "4d8d442458"))
        return false;
    // The view's own slots for SceneAtomId and SceneAtomEmpire, and the dialog's deleting destructor.
    if (!checkVtableSlot(S_ViewVt, kViewSceneAtomId, S_SceneAtomId) ||
        !checkVtableSlot(S_ViewVt, kViewSceneAtomEmpire, S_SceneAtomEmpire) ||
        !checkVtableSlot(S_GearSaveVt, 0x20, S_GearSaveD0))
        return false;
    // Round 3 fixes (M3). The sizes the hook allocates, against DesignerGearSaveSc's own stack frame:
    // sub rsp,0x178; lea r13,[rsp+0x60] (the entry); lea r14,[rsp+0xa0] (the dialog, checked above).
    // The static_asserts beside kGearSaveScFrame turn those into the bounds on the hook's blocks.
    if (!checkCode(S_DesignerGearSaveSc, "4881ec78010000") || !checkCode(S_DesignerGearSaveSc, "4c8d6c2460") ||
        !checkCode(S_ExEntryCtor, "40887b38")) // the entry's last field written, a byte at +0x38
        return false;
    // OldShipAskToFinish's "true means stop": in DesignerGearSaveSc, a true return jumps straight to the
    // function's epilogue (add rsp,0x178), skipping the save.
    {
        const quint32 rva = m_syms.rva(S_DesignerGearSaveSc);
        const quint32 end = m_syms.functionEnd(rva);
        if (end <= rva || end - rva > 0x10000)
            return fail(QStringLiteral("Layout check failed: can't size DesignerGearSaveSc."));
        const QByteArray code = QByteArray::fromRawData(reinterpret_cast<const char*>(m_base + rva), int(end - rva));
        quint32 target = 0;
        const QByteArray epilogue = QByteArray::fromHex("4881c478010000");
        if (!branchWhenCallReturnsTrue(code, rva, m_syms.rva(S_OldShipAsk), &target) || target < rva ||
            target >= end || code.mid(int(target - rva), epilogue.size()) != epilogue)
            return fail(QStringLiteral("Layout check failed: DesignerGearSaveSc no longer stops when "
                                       "OldShipAskToFinish returns true."));
    }
    // The media kinds, as the stock window's ListMedia reads them: the item's commodity id, a quint16 at
    // +0x08, against CID_BlankDisk (0x70) and CID_Paper (0x11a); the gear lock through DaPerson's vtable.
    if (!checkCode(S_GearSaveListMedia, "410fb7442408") || !checkCode(S_GearSaveListMedia, "83f870") ||
        !checkCode(S_GearSaveListMedia, "3d1a010000") || !checkCode(S_GearSaveListMedia, "488b80e00a0000") ||
        !checkCode(S_GearSaveListMedia, "488b80f00a0000"))
        return false;
    if (!checkVtableSlot(S_PersonVt, kPersonLockGear, S_PersonLockGear) ||
        !checkVtableSlot(S_PersonVt, kPersonUnlockGear, S_PersonUnlockGear))
        return false;

    // The open-from-library slot is still the one the hook invokes by name.
    if (!checkCode(S_DesignerScLibraryOpen, "ba02000000")) // AuApp::DesignOpen(id, DESIGN_Spacecraft = 2)
        return false;
#endif

    // The palette repair on load (2.0.9.1 on). The studio holds the repaired design, so the hook's copy for the
    // comparison has to be repaired too (normalizeAsStudioLoad). The entry says whether the build has it, and
    // the code must agree: the function is there exactly when the entry says so, and then the client's load
    // into the studio and its finalize each call it once.
    {
        const quint32 repair = m_syms.rva(S_RepairPalette);
        if ((repair != 0) != m_build->repairsPaletteOnLoad)
            return fail(QStringLiteral("Layout check failed: AuDesign::RepairTexturePalette is %1 this build.")
                            .arg(repair ? QStringLiteral("in") : QStringLiteral("missing from")));
        if (repair) {
            for (const char* s : {S_LoadedFromFile, S_StudioLoadedFromFile, S_Finalize}) {
                const quint32 rva = m_syms.rva(s);
                const quint32 end = rva ? m_syms.functionEnd(rva) : 0;
                if (end <= rva || end - rva > 0x10000)
                    return fail(QStringLiteral("Layout check failed: can't size %1.").arg(QLatin1String(s)));
                const QByteArray code =
                    QByteArray::fromRawData(reinterpret_cast<const char*>(m_base + rva), int(end - rva));
                if (countCallsTo(code, rva, repair) != 1)
                    return fail(QStringLiteral("Layout check failed: %1 doesn't call RepairTexturePalette once.")
                                    .arg(QLatin1String(s)));
            }
        }
    }

    m_ready = true;
    m_refusal.clear();
    return true;
}

QJsonObject GameBinding::buildInfo() const
{
    QJsonObject o;
    o[QStringLiteral("md5")] = m_md5;
    o[QStringLiteral("timestamp")] = QStringLiteral("0x%1").arg(m_timestamp, 8, 16, QLatin1Char('0'));
    o[QStringLiteral("known")] = m_build != nullptr;
    o[QStringLiteral("label")] = m_build ? QLatin1String(m_build->label) : QString();
    return o;
}

int GameBinding::runMode() const
{
    return field<int>(qApp, kAppRunMode);
}

QWidget* GameBinding::frame() const
{
    // The AuDesignerFrame among the top-level widgets, cross-checked with the pointer at app +0x48
    // (which DesignerOpen and DesignerFinalize use). Equal addresses also prove the QWidget base is at 0.
    const quintptr fromApp = field<quintptr>(qApp, kAppFrame);
    for (QWidget* w : QApplication::topLevelWidgets())
        if (w->inherits("AuDesignerFrame") && reinterpret_cast<quintptr>(w) == fromApp)
            return w;
    return nullptr;
}

QWidget* GameBinding::view() const
{
    QWidget* f = frame();
    if (!f)
        return nullptr;
    QWidget* found = nullptr;
    for (QWidget* w : f->findChildren<QWidget*>()) {
        // AuDesignerView : QOpenGLWidget, AuView (designer/core/audesignerview.h:526), so the QWidget is at 0.
        if (w->inherits("AuDesignerView") && w->isVisible()) {
            if (found)
                return nullptr; // more than one: don't guess
            found = w;
        }
    }
    return found;
}

bool GameBinding::isInDesignEnvironment(QWidget* v) const
{
    auto f = member<bool (game::AuDesignerView::*)() const>(addr(S_InDesignEnv));
    return (reinterpret_cast<game::AuDesignerView*>(v)->*f)();
}

int GameBinding::designMode(QWidget* v) const
{
    auto f = member<int (game::AuDesignerView::*)() const>(addr(S_DesignMode));
    return (reinterpret_cast<game::AuDesignerView*>(v)->*f)();
}

game::AuDesign* GameBinding::loadFromFile(const QString& path) const
{
    auto f = reinterpret_cast<game::AuDesign* (*)(const QString&, unsigned char)>(addr(S_LoadFromFile));
    return f(path, kSohFileType);
}

bool GameBinding::isSpacecraftDesign(const game::AuDesign* d) const
{
    return d && *reinterpret_cast<const quintptr*>(d) == addr(S_ScVt) + 0x10;
}

game::AuDesign* GameBinding::clone(const game::AuDesign* d) const
{
    auto f = member<game::AuDesign* (game::AuDesign::*)() const>(addr(S_ScClone));
    return (d->*f)();
}

void GameBinding::destroy(game::AuDesign* d) const
{
    if (!d)
        return;
    auto f = member<void (game::AuDesign::*)()>(addr(S_ScD0));
    (d->*f)();
}

QByteArray GameBinding::pack(const game::AuDesign* d) const
{
    auto f = member<QByteArray (game::AuDesign::*)() const>(addr(S_Pack));
    return (d->*f)();
}

void GameBinding::clearArchitectForFileSave(game::AuDesign* d, const game::AuId& id) const
{
    auto f = member<void (game::AuDesign::*)(const game::AuId&)>(addr(S_ClearArch));
    (d->*f)(id);
}

void GameBinding::normalizeAsStudioLoad(game::AuDesign* d, bool repairAnyway) const
{
    // DaDesigner::LoadedFromFile (atom/entities/design/dadesigner.cpp:1821-1822): SetId(0), SetState(Edit).
    // From 2.0.9.1 it runs RepairTexturePalette first (OpenShoresMain@ae5f268 dadesigner.cpp:1866-1868), as
    // AuApp::DesignerLoadedFromFile already has on the way in; the repair changes nothing a second time.
    // With offlinePaletteFullSize live and the game in single player, the game skips that repair, so the copy
    // skips it too; with paletteFullSizeLive online the gates run the repo's 2048 px rule, so the copy does too
    // (palette::modeNow is the gates' own test).
    if (m_build && m_build->repairsPaletteOnLoad) {
        const palette::Mode m = repairAnyway ? palette::Mode::Game : palette::modeNow();
        if (m == palette::Mode::Cap) {
            palette::capDesign(d);
        } else if (m == palette::Mode::Game) {
            auto f = member<int (game::AuDesign::*)()>(addr(S_RepairPalette));
            (d->*f)();
        }
    }
    field<int>(d, kDesignId) = 0;
    field<quint8>(d, kDesignState) = 0;
}

QString GameBinding::designName(const game::AuDesign* d) const
{
    return field<QString>(d, kDesignName);
}

bool GameBinding::confirmLoseChanges(QWidget* v) const
{
    auto f = member<bool (game::AuDesignerView::*)()>(addr(S_ConfirmLose));
    return (reinterpret_cast<game::AuDesignerView*>(v)->*f)();
}

bool GameBinding::confirmLeaveOldMode(QWidget* fr) const
{
    auto f = member<bool (game::AuDesignerFrame::*)()>(addr(S_ConfirmLeaveOld));
    return (reinterpret_cast<game::AuDesignerFrame*>(fr)->*f)();
}

void GameBinding::endCommands(QWidget* v) const
{
    auto f = member<void (game::AuDesignerView::*)()>(addr(S_EndCommands));
    (reinterpret_cast<game::AuDesignerView*>(v)->*f)();
}

void GameBinding::setOldShipMode(QWidget* fr, bool on) const
{
    auto f = member<void (game::AuDesignerFrame::*)(bool)>(addr(S_SetOldShip));
    (reinterpret_cast<game::AuDesignerFrame*>(fr)->*f)(on);
}

bool GameBinding::designerLoadedFromFile(game::AuDesign* d) const
{
    auto f = member<bool (game::AuApp::*)(game::AuDesign&)>(addr(S_LoadedFromFile));
    return (reinterpret_cast<game::AuApp*>(qApp)->*f)(*d);
}

void GameBinding::afterOpenSucceeded(QWidget* v, QWidget* fr, const QString& path) const
{
    // The shipped DesignerOpen after a successful load: remember the file (so File|Save writes to it),
    // set the window title "%1 %2 %3" (app name, middle dot, file), clear the part selection, leave
    // object mode and refresh the selection UI.
    field<QString>(v, kViewFileName) = path;
    const quintptr global = *reinterpret_cast<const quintptr*>(addr(S_AuGlobal));
    const QString& appName = field<QString>(reinterpret_cast<void*>(global), kGlobalAppName);
    fr->setWindowTitle(QStringLiteral("%1 %2 %3").arg(appName).arg(QChar(0xb7)).arg(path));
    void* renderInfo = field<void*>(v, kViewRenderInfo);
    auto clear = member<void (game::SelectionHash::*)()>(addr(S_SelClear));
    (reinterpret_cast<game::SelectionHash*>(reinterpret_cast<quintptr>(renderInfo) + kRenderInfoSelection)->*clear)();
    auto setObjectMode = member<void (game::AuDesignerFrame::*)(bool)>(addr(S_SetObjectMode));
    (reinterpret_cast<game::AuDesignerFrame*>(fr)->*setObjectMode)(false);
    auto selChanged = member<void (game::AuDesignerView::*)()>(addr(S_SelChanged));
    (reinterpret_cast<game::AuDesignerView*>(v)->*selChanged)();
}

bool GameBinding::lockSceneAtom(QWidget* v, game::DaPerson** person) const
{
    *person = nullptr;
    auto f = member<void (game::AuDesignerView::*)(game::DaPerson**)>(addr(S_LockScene));
    (reinterpret_cast<game::AuDesignerView*>(v)->*f)(person);
    return *person != nullptr;
}

void GameBinding::unlockSceneAtom(QWidget* v) const
{
    auto f = member<void (game::AuDesignerView::*)()>(addr(S_UnlockScene));
    (reinterpret_cast<game::AuDesignerView*>(v)->*f)();
}

GameBinding::Avatar GameBinding::avatarOf(game::DaPerson* person) const
{
    Avatar a;
    a.id = field<game::AuId>(person, kPersonId);
    // Through the object's own vtable, as DesignerFinalize does.
    auto name = member<QString (game::DaPerson::*)() const>(vslot(person, kPersonName));
    a.name = (person->*name)();
    return a;
}

game::DaDesigner* GameBinding::parentDesigner(game::DaPerson* person) const
{
    auto f = member<game::DaDesigner* (game::DaPerson::*)()>(vslot(person, kPersonFindDesigner));
    return (person->*f)();
}

const game::AuDesign* GameBinding::lockDesignForRead(game::DaDesigner* studio) const
{
    auto f = member<const game::AuDesign* (game::DaDesigner::*)()>(addr(S_LockDesign));
    return (studio->*f)();
}

void GameBinding::unlockDesign(game::DaDesigner* studio) const
{
    auto f = member<void (game::DaDesigner::*)()>(addr(S_UnlockDesign));
    (studio->*f)();
}

game::AuScFinalizeDlg* GameBinding::newFinalizeDlg(const game::AuDesign& d, const QImage& thumb,
                                                   const game::AuId& id, const QString& name,
                                                   QWidget* parent) const
{
    // Allocated with the client's own operator new and size, as DesignerFinalize does, so its
    // deleting destructor frees it correctly.
#ifdef __linux__
    auto* dlg = static_cast<game::AuScFinalizeDlg*>(::operator new(kDlgSize));
#else
    auto opNew = reinterpret_cast<void* (*)(unsigned long long)>(addr(S_New));
    auto* dlg = static_cast<game::AuScFinalizeDlg*>(opNew(kDlgSize));
#endif
    auto ctor = member<void (game::AuScFinalizeDlg::*)(const game::AuDesign&, const QImage&, const game::AuId&,
                                                      const QString&, QWidget*)>(addr(S_DlgCtor));
    try {
        (dlg->*ctor)(d, thumb, id, name, parent);
    } catch (...) {
        // As a new-expression does: the constructor has undone its own parts, so only the memory is freed,
        // with the client's own operator delete.
#ifdef __linux__
        ::operator delete(dlg);
#else
        reinterpret_cast<void (*)(void*)>(addr(S_Delete))(dlg);
#endif
        throw;
    }
    return dlg;
}

game::AuDesign* GameBinding::dlgDesign(game::AuScFinalizeDlg* dlg) const
{
    return field<game::AuDesign*>(dlg, kDlgDesign);
}

QObject* GameBinding::dlgObject(game::AuScFinalizeDlg* dlg) const
{
    // AuScFinalizeDlg : AuDialog : QDialog, primary base at 0 (its vtable at +0 is the QObject one).
    return reinterpret_cast<QObject*>(dlg);
}

bool GameBinding::finalizeDesign(game::AuDesign* d, QStringList& msgs, QProgressDialog& progress) const
{
    auto f = member<bool (game::AuDesign::*)(QStringList&, QProgressDialog&)>(addr(S_Finalize));
    return (d->*f)(msgs, progress);
}

bool GameBinding::libraryFinalizeDesign(game::AuDesign* d) const
{
    auto f = member<bool (game::AuApp::*)(game::AuDesign*, unsigned)>(addr(S_LibFinalize));
    return (reinterpret_cast<game::AuApp*>(qApp)->*f)(d, 0);
}

int GameBinding::designId(const game::AuDesign* d) const
{
    return field<int>(d, kDesignId);
}

void GameBinding::requestLibraryList() const
{
    auto f = member<void (game::AuApp::*)()>(addr(S_LibRequest));
    (reinterpret_cast<game::AuApp*>(qApp)->*f)();
}

quintptr GameBinding::clientGlobal() const
{
    // gp_AuGlobal points at the client's AuClientGlobal (g_AuClient), as DesignerGearSaveSc reads it.
    return *reinterpret_cast<const quintptr*>(addr(S_AuGlobal));
}

QMutex* GameBinding::libraryListMutex() const
{
    return reinterpret_cast<QMutex*>(clientGlobal() + m_build->clientListMutex);
}

const ScDesignList* GameBinding::libraryList() const
{
    return reinterpret_cast<const ScDesignList*>(clientGlobal() + m_build->clientList);
}

QString GameBinding::entryName(const ScListEntryMirror& e) const
{
    auto f = member<const QString& (game::AuScDesignListEntry::*)() const>(addr(S_EntryName));
    return (reinterpret_cast<const game::AuScDesignListEntry*>(&e)->*f)();
}

QString GameBinding::entryStateName(const ScListEntryMirror& e) const
{
    auto f = member<QString (game::AuScDesignListEntry::*)() const>(addr(S_EntryStateName));
    return (reinterpret_cast<const game::AuScDesignListEntry*>(&e)->*f)();
}

QString GameBinding::entryArchitectName(const ScListEntryMirror& e) const
{
    auto f = member<const QString& (game::AuScDesignListEntry::*)() const>(addr(S_EntryArchName));
    return (reinterpret_cast<const game::AuScDesignListEntry*>(&e)->*f)();
}

QString GameBinding::entryReportText(const ScListEntryMirror& e) const
{
    auto f = member<QString (game::AuScDesignListEntry::*)() const>(addr(S_EntryReportText));
    return (reinterpret_cast<const game::AuScDesignListEntry*>(&e)->*f)();
}

const game::AuId& GameBinding::sceneAtomId(QWidget* v) const
{
    auto f = member<const game::AuId& (game::AuDesignerView::*)() const>(vslot(v, kViewSceneAtomId));
    return (reinterpret_cast<const game::AuDesignerView*>(v)->*f)();
}

quint32 GameBinding::sceneAtomEmpire(QWidget* v) const
{
    auto f = member<quint32 (game::AuDesignerView::*)() const>(vslot(v, kViewSceneAtomEmpire));
    return (reinterpret_cast<const game::AuDesignerView*>(v)->*f)();
}

bool GameBinding::oldShipAskToFinish(QWidget* v) const
{
    auto f = member<bool (game::AuDesignerView::*)()>(addr(S_OldShipAsk));
    return (reinterpret_cast<game::AuDesignerView*>(v)->*f)();
}

game::AuDesignerGearSave* GameBinding::newGearSaveDlg(const game::AuId& architect, QWidget* parent) const
{
    // On the heap with the client's operator new (its D0 frees with the client's unsized delete), so a
    // parent deleted while it is up deletes it the normal way. The block is larger than the class.
#ifdef __linux__
    void* mem = ::operator new(kGearSaveSize);
#else
    auto opNew = reinterpret_cast<void* (*)(unsigned long long)>(addr(S_New));
    void* mem = opNew(kGearSaveSize);
#endif
    std::memset(mem, 0, kGearSaveSize);
    auto* dlg = static_cast<game::AuDesignerGearSave*>(mem);
    auto ctor = member<void (game::AuDesignerGearSave::*)(const game::AuId&, QWidget*)>(addr(S_GearSaveCtor));
    try {
        (dlg->*ctor)(architect, parent);
    } catch (...) {
#ifdef __linux__
        ::operator delete(mem);
#else
        reinterpret_cast<void (*)(void*)>(addr(S_Delete))(mem); // as for the finalize dialog above
#endif
        throw;
    }
    return dlg;
}

QObject* GameBinding::gearSaveObject(game::AuDesignerGearSave* dlg) const
{
    return reinterpret_cast<QObject*>(dlg); // AuDesignerGearSave : AuDialog : QDialog, primary base at 0
}

int GameBinding::execDialog(QWidget* fr, game::AuDesignerGearSave* dlg) const
{
    auto f = member<int (game::AuDesignerFrame::*)(game::AuDialog&)>(addr(S_ExecDialog));
    return (reinterpret_cast<game::AuDesignerFrame*>(fr)->*f)(*reinterpret_cast<game::AuDialog*>(dlg));
}

quint32 GameBinding::gearSaveDesignId(const game::AuDesignerGearSave* dlg) const
{
    auto f = member<quint32 (game::AuDesignerGearSave::*)() const>(addr(S_GearSaveId));
    return (dlg->*f)();
}

bool GameBinding::gearSaveCanCopy(const game::AuDesignerGearSave* dlg) const
{
    auto f = member<bool (game::AuDesignerGearSave::*)() const>(addr(S_GearSaveCanCopy));
    return (dlg->*f)();
}

bool GameBinding::gearSaveCanView(const game::AuDesignerGearSave* dlg) const
{
    auto f = member<bool (game::AuDesignerGearSave::*)() const>(addr(S_GearSaveCanView));
    return (dlg->*f)();
}

bool GameBinding::gearSaveUseOnce(const game::AuDesignerGearSave* dlg) const
{
    auto f = member<bool (game::AuDesignerGearSave::*)() const>(addr(S_GearSaveUseOnce));
    return (dlg->*f)();
}

int GameBinding::gearSaveMinStance(const game::AuDesignerGearSave* dlg) const
{
    auto f = member<int (game::AuDesignerGearSave::*)() const>(addr(S_GearSaveStance));
    return (dlg->*f)();
}

const game::AuGearPos* GameBinding::gearSaveMediaPos(const game::AuDesignerGearSave* dlg) const
{
    return &field<game::AuGearPos>(dlg, kGearSaveMedia);
}

QString GameBinding::gearSaveMediaName(const game::AuDesignerGearSave* dlg) const
{
    return field<QString>(dlg, kGearSaveMediaName);
}

int GameBinding::gearCommodityAt(game::DaPerson* person, const game::AuGearPos* pos) const
{
    // As ListMedia: person->LockGearForRead(), gear->ItemAt(pos)->CommodityId(), person->UnlockGear().
    auto lock = member<const game::AuGear* (game::DaPerson::*)() const>(vslot(person, kPersonLockGear));
    auto unlock = member<void (game::DaPerson::*)() const>(vslot(person, kPersonUnlockGear));
    auto itemAt = member<const game::AuItem* (game::AuGear::*)(const game::AuGearPos&) const>(addr(S_GearItemAt));
    const game::AuGear* gear = (person->*lock)();
    struct Unlock
    {
        game::DaPerson* p;
        void (game::DaPerson::*f)() const;
        ~Unlock() { (p->*f)(); }
    } unlockAfter{person, unlock};
    if (!gear)
        return -1;
    const game::AuItem* item = (gear->*itemAt)(*pos);
    return item ? int(field<quint16>(item, kItemCommodity)) : -1;
}

QObject* GameBinding::chatChannel() const
{
    for (QObject* o : qApp->children())
        if (qstrcmp(o->metaObject()->className(), "DtClientChat") == 0)
            return o;
    return nullptr;
}

void GameBinding::constructExchangeEntry(void* storage, const ScListEntryMirror& e, bool canCopy, bool canView,
                                         bool useOnce, quint32 empire, int minStance) const
{
    // As DesignerGearSaveSc: AuScDesignExchangeEntry(entry.Report(), entry.State(), 0, CanCopy(), CanView(),
    // UseOnce(), SceneAtomEmpire(), MinStance()) (designer/core/audesignerview.cpp:14592-14593).
    std::memset(storage, 0, kExchangeEntryStorage);
    auto report = member<const game::AuScReport& (game::AuScDesignListEntry::*)() const>(addr(S_EntryReport));
    const game::AuScReport& rep = (reinterpret_cast<const game::AuScDesignListEntry*>(&e)->*report)();
    using Ctor = void (game::AuScDesignExchangeEntry::*)(const game::AuScReport&, quint8, quint32, bool, bool, bool,
                                                         quint32, int);
    auto ctor = member<Ctor>(addr(S_ExEntryCtor));
    (static_cast<game::AuScDesignExchangeEntry*>(storage)->*ctor)(rep, e.state, 0, canCopy, canView, useOnce, empire,
                                                                    minStance);
}

void GameBinding::destroyExchangeEntry(void* storage) const
{
    auto d1 = member<void (game::AuScDesignExchangeEntry::*)()>(addr(S_ExEntryD1));
    (static_cast<game::AuScDesignExchangeEntry*>(storage)->*d1)();
}

void GameBinding::exchangeSaveToGear(const void* entry, const game::AuGearPos* media) const
{
    auto f = member<void (game::AuApp::*)(const game::AuScDesignExchangeEntry&, const game::AuGearPos&)>(
        addr(S_SaveToGear));
    (reinterpret_cast<game::AuApp*>(qApp)->*f)(*static_cast<const game::AuScDesignExchangeEntry*>(entry), *media);
}

bool GameBinding::studioSaveToFile(game::DaDesigner* studio, const game::AuId& architect, const QString& path,
                                   const QImage* thumb) const
{
    auto f = member<bool (game::DaDesigner::*)(const game::AuId&, const QString&, const QImage*) const>(
        addr(S_StudioSaveToFile));
    return (studio->*f)(architect, path, thumb);
}

quint32 GameBinding::libOpenDlgDesignId(QObject* dlg) const
{
    auto f = member<quint32 (game::AuDesignLibOpenDlg::*)() const>(addr(S_LibOpenDlgId));
    return (reinterpret_cast<const game::AuDesignLibOpenDlg*>(dlg)->*f)();
}

// --- round 4: crash guards and the building window -----------------------------------------------------

bool GameBinding::floraGuardTarget(quintptr* start, int* size, QString* why) const
{
    if (!m_knownBuild) {
        *why = QStringLiteral("unknown client build");
        return false;
    }
    const quint32 rva = m_syms.rva(S_DeleteFlora);
    const quint32 end = rva ? m_syms.functionEnd(rva) : 0;
    if (rva == 0 || end <= rva || end - rva > 0x10000) {
        *why = QStringLiteral("DaWorldGlobe::DeleteFloraDeviceObjects not found");
        return false;
    }
    *start = m_base + rva;
    *size = int(end - rva);
    return true;
}

bool GameBinding::buildingScanTarget(quint32 expectRva, int* size, QString* why) const
{
    if (!m_knownBuild) {
        *why = QStringLiteral("unknown client build");
        return false;
    }
    const quint32 rva = m_syms.rva(S_BuildingChanged);
    const quint32 end = rva ? m_syms.functionEnd(rva) : 0;
    if (rva == 0 || end <= rva || end - rva > 0x10000) {
        *why = QStringLiteral("DaWorldGlobe::BuildingChanged not found");
        return false;
    }
    if (rva != expectRva) {
        *why = QStringLiteral("DaWorldGlobe::BuildingChanged isn't where the pinned code is");
        return false;
    }
    *size = int(end - rva);
    return true;
}

bool GameBinding::pinnedFunction(const char* symbol, const char* label, quint32 expectRva, int* size,
                                 QString* why) const
{
    if (!m_knownBuild) {
        *why = QStringLiteral("unknown client build");
        return false;
    }
    const quint32 rva = m_syms.rva(symbol);
    const quint32 end = rva ? m_syms.functionEnd(rva) : 0;
    if (rva == 0 || end <= rva || end - rva > 0x10000) {
        *why = QStringLiteral("%1 not found").arg(QLatin1String(label));
        return false;
    }
    if (rva != expectRva) {
        *why = QStringLiteral("%1 isn't where the pinned code is").arg(QLatin1String(label));
        return false;
    }
    *size = int(end - rva);
    return true;
}

bool GameBinding::memoryLogTarget(quint32 logLineRva, quint32 threadCountRva, int* logLineSize, QString* why) const
{
    int tcSize = 0;
    return pinnedFunction(S_MemoryLogLine, "AuWorldMemory::LogLine", logLineRva, logLineSize, why) &&
           pinnedFunction(S_ThreadCount, "AuWorldMemory::ThreadCount", threadCountRva, &tcSize, why);
}

bool GameBinding::cloudNoiseTargets(quint32 readyRva, quint32 createNoiseRva, quint32 createBlueRva,
                                    quint32 setCommonRva, quint32 nebulaRva, quint32 wormholeRva, int sizes[6],
                                    QString* why) const
{
    return pinnedFunction(S_VolReady, "AuVolClouds::Ready", readyRva, &sizes[0], why) &&
           pinnedFunction(S_VolCreateCloudNoise, "AuVolClouds::CreateCloudNoise", createNoiseRva, &sizes[1], why) &&
           pinnedFunction(S_VolCreateBlueNoise, "AuVolClouds::CreateBlueNoise", createBlueRva, &sizes[2], why) &&
           pinnedFunction(S_VolSetCommon, "AuVolClouds::SetCommon", setCommonRva, &sizes[3], why) &&
           pinnedFunction(S_VolDrawNebulaFog, "AuVolClouds::DrawNebulaFog", nebulaRva, &sizes[4], why) &&
           pinnedFunction(S_VolDrawWormhole, "AuVolClouds::DrawWormhole", wormholeRva, &sizes[5], why);
}

const QObject* GameBinding::sceneSocket(const PaletteRepairLayout& l, QString* why) const
{
    if (!sceneSocketPinned(l, why))
        return nullptr;
    if (!qApp || !qApp->inherits("AuApp")) {
        *why = QStringLiteral("the application object isn't the game's AuApp");
        return nullptr;
    }
    const auto* obj = reinterpret_cast<const QObject*>(reinterpret_cast<quintptr>(qApp) + l.appSceneSocket);
    if (!obj->inherits("QUdpSocket")) {
        *why = QStringLiteral("the object at the scene socket's offset isn't a QUdpSocket");
        return nullptr;
    }
    return obj;
}

bool GameBinding::sceneSocketPinned(const PaletteRepairLayout& l, QString* why) const
{
    if (!l.appSceneSocket) {
        *why = QStringLiteral("this build's scene connection isn't pinned");
        return false;
    }
    if (!m_ready) {
        *why = QStringLiteral("the library binding refused this client");
        return false;
    }
    const quint32 rva = m_syms.rva("_ZN5AuApp10ConnectUdpEv");
    const quint32 end = rva ? m_syms.functionEnd(rva) : 0;
    if (!rva || end <= rva || end - rva > 0x10000) {
        *why = QStringLiteral("AuApp::ConnectUdp not found");
        return false;
    }
    const QByteArray code = QByteArray::fromRawData(reinterpret_cast<const char*>(m_base + rva), int(end - rva));
#ifdef __linux__
    if (countBytes(code, QByteArray::fromHex(withDisp32("488daf", int(l.appSceneSocket)))) != 1) {
#else
    if (countBytes(code, QByteArray::fromHex(withDisp32("4c8da1", int(l.appSceneSocket)))) != 1) {
#endif
        *why = QStringLiteral("AuApp::ConnectUdp doesn't address the scene socket at its pinned offset");
        return false;
    }
    return true;
}

bool GameBinding::resolvePaletteLayout(const PaletteRepairLayout& in, PaletteRepairLayout* out, QString* why) const
{
    *out = in;
#ifdef __linux__
    if (out->repairRva != 0)
        return true;
    if (!m_ready) {
        *why = QStringLiteral("the library binding refused this client, so the game's mode isn't certain");
        return false;
    }
    auto findSingleCall = [&](quint32 callerRva, int callerSize, quint32 calleeRva, const char* label,
                              quint32* callRva) {
        if (!callerRva || callerSize <= 0 || callerSize > 0x10000) {
            *why = QStringLiteral("can't size %1").arg(QLatin1String(label));
            return false;
        }
        const QByteArray code = QByteArray::fromRawData(reinterpret_cast<const char*>(m_base + callerRva), callerSize);
        int found = -1;
        for (int i = 0; i + 5 <= code.size(); ++i) {
            if (quint8(code.at(i)) != 0xe8)
                continue;
            qint32 rel = 0;
            std::memcpy(&rel, code.constData() + i + 1, 4);
            if (qint64(callerRva) + i + 5 + rel == qint64(calleeRva)) {
                if (found >= 0) {
                    *why = QStringLiteral("%1 calls target more than once").arg(QLatin1String(label));
                    return false;
                }
                found = i;
            }
        }
        if (found < 0) {
            *why = QStringLiteral("%1 doesn't call target").arg(QLatin1String(label));
            return false;
        }
        *callRva = callerRva + quint32(found);
        return true;
    };
    const quint32 repair = m_syms.rva(S_RepairPalette);
    const quint32 slotRepair = m_syms.rva("_ZN11AuDesignTex13RepairPaletteEPS_");
    const quint32 repairEnd = repair ? m_syms.functionEnd(repair) : 0;
    const quint32 slotEnd = slotRepair ? m_syms.functionEnd(slotRepair) : 0;
    if (!repair || repairEnd <= repair || !slotRepair || slotEnd <= slotRepair) {
        *why = QStringLiteral("RepairTexturePalette or RepairPalette missing");
        return false;
    }
    out->repairRva = repair;
    out->slotRepairRva = slotRepair;
    for (int i = 0; i < kPaletteRepairSites; ++i) {
        const quint32 r = m_syms.rva(paletteRepairCaller(i));
        const quint32 e = r ? m_syms.functionEnd(r) : 0;
        if (!r || e <= r || !findSingleCall(r, int(e - r), repair, paletteRepairCaller(i), &out->callRva[i]))
            return false;
        out->callerRva[i] = r;
    }
    for (int i = 0; i < kPaletteSlotSites; ++i) {
        const quint32 r = m_syms.rva(paletteSlotCaller(i));
        const quint32 e = r ? m_syms.functionEnd(r) : 0;
        if (!r || e <= r || !findSingleCall(r, int(e - r), slotRepair, paletteSlotCaller(i), &out->slotCallRva[i]))
            return false;
        out->slotCallerRva[i] = r;
    }
    if (!findSingleCall(repair, int(repairEnd - repair), slotRepair, S_RepairPalette, &out->innerCallRva))
        return false;
    auto findUnique = [&](quint32 fnRva, quint32 span, const char* hex, quint32* dst) {
        const QByteArray code = QByteArray::fromRawData(reinterpret_cast<const char*>(m_base + fnRva), int(span));
        const QByteArray pat = QByteArray::fromHex(hex);
        const int idx = code.indexOf(pat);
        if (idx < 0 || code.indexOf(pat, idx + 1) >= 0)
            return false;
        *dst = fnRva + quint32(idx);
        return true;
    };
    const quint32 slotSpan = qMin<quint32>(0x140, slotEnd - slotRepair);
    if (!findUnique(repair, out->innerCallRva - repair, "4883c740", &out->pinPaletteLea) ||
        !findUnique(slotRepair, slotSpan, "4883c330", &out->pinTexSize) ||
        !findUnique(slotRepair, slotSpan, "66894328", &out->pinTexLib) ||
        !findUnique(slotRepair, slotSpan, "488d6c2430", &out->pinSlotsStart) ||
        !findUnique(slotRepair, slotSpan, "4c8d6c244e", &out->pinSlotsEnd)) {
        out->pinPaletteLea = out->pinTexSize = out->pinTexLib = out->pinSlotsStart = out->pinSlotsEnd = 0;
    }
#else
    Q_UNUSED(why);
#endif
    return true;
}

bool GameBinding::paletteTargets(const PaletteRepairLayout& l, int sizes[kPaletteSizes], QByteArray* text,
                                 quint32* textRva, QVector<QByteArray>* data, const volatile int** runState,
                                 QString* why) const
{
    if (!l.repairRva) {
        *why = QStringLiteral("this build doesn't scale palette images, so there is nothing to keep");
        return false;
    }
    if (!m_ready) {
        *why = QStringLiteral("the library binding refused this client, so the game's mode isn't certain");
        return false;
    }
    if (!pinnedFunction(S_RepairPalette, "AuDesign::RepairTexturePalette", l.repairRva, &sizes[kPaletteSizes - 1],
                        why))
        return false;
    int slotSize = 0;
    if (!pinnedFunction("_ZN11AuDesignTex13RepairPaletteEPS_", "AuDesignTex::RepairPalette", l.slotRepairRva,
                        &slotSize, why))
        return false;
    for (int i = 0; i < kPaletteRepairSites; ++i)
        if (!pinnedFunction(paletteRepairCaller(i), paletteRepairCaller(i), l.callerRva[i], &sizes[i], why))
            return false;
    for (int i = 0; i < kPaletteSlotSites; ++i)
        if (!pinnedFunction(paletteSlotCaller(i), paletteSlotCaller(i), l.slotCallerRva[i],
                            &sizes[kPaletteRepairSites + i], why))
            return false;
#ifdef __linux__
    bool haveText = false;
    data->clear();
    for (const CoffSymbols::SectionInfo& sec : m_syms.sections()) {
        if (!sec.va || !sec.vsize)
            continue;
        const QByteArray bytes = QByteArray::fromRawData(reinterpret_cast<const char*>(m_base + sec.va), int(sec.vsize));
        if (sec.name == ".text") {
            *textRva = sec.va;
            *text = bytes;
            haveText = true;
        } else if (!sec.code) {
            data->append(bytes);
        }
    }
#else
    // The image's own .text section, from its headers.
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(m_base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(m_base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    bool haveText = false;
    data->clear();
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        const QByteArray bytes = QByteArray::fromRawData(reinterpret_cast<const char*>(m_base + sec->VirtualAddress),
                                                         int(sec->Misc.VirtualSize));
        if (std::memcmp(sec->Name, ".text\0\0\0", 8) == 0) {
            *textRva = sec->VirtualAddress;
            *text = bytes;
            haveText = true;
        } else {
            data->append(bytes); // every other section: a pointer to a repair anywhere in them counts
        }
    }
#endif
    if (!haveText) {
        *why = QStringLiteral("the client has no .text section");
        return false;
    }
    *runState = reinterpret_cast<const volatile int*>(reinterpret_cast<quintptr>(qApp) + kAppRunMode);
    return true;
}

bool GameBinding::shaftTarget(const ShaftLayout& l, int* readySize, QString* why) const
{
#ifdef __linux__
    if (l.readyRva == 0) {
        const quint32 r = m_syms.rva(S_ExpPostReady);
        const quint32 re = r ? m_syms.functionEnd(r) : 0;
        if (!r || re <= r || !m_syms.rva(S_HoldSource) || !m_syms.rva(S_ShaderSources)) {
            *why = QStringLiteral("this build has no -exp graphics");
            return false;
        }
        *readySize = int(re - r);
        return true;
    }
#endif
    if (!l.readyRva) {
        *why = QStringLiteral("this build has no -exp graphics");
        return false;
    }
    int holdSize = 0;
    if (!pinnedFunction(S_ExpPostReady, "AuExpPost::Ready", l.readyRva, readySize, why) ||
        !pinnedFunction(S_HoldSource, "AuGLSLHoldSource", l.holdRva, &holdSize, why))
        return false;
    if (m_syms.rva(S_ShaderSources) != l.sourcesRva) {
        *why = QStringLiteral("s_GLSLProgramSrc isn't at its pinned address");
        return false;
    }
    return true;
}

bool GameBinding::wispTarget(const WispLayout& w, const ShaftLayout& l, int* drawSize, QString* why) const
{
#ifdef __linux__
    if (w.drawRva == 0) {
        const quint32 r = m_syms.rva(S_ExpParticlesDraw);
        const quint32 re = r ? m_syms.functionEnd(r) : 0;
        if (!r || re <= r || !m_syms.rva(S_HoldSource) || !m_syms.rva(S_ShaderSources)) {
            *why = QStringLiteral("this build has no -exp graphics");
            return false;
        }
        *drawSize = int(re - r);
        return true;
    }
#endif
    int readySize = 0;
    return shaftTarget(l, &readySize, why) &&
           pinnedFunction(S_ExpParticlesDraw, "AuExpParticles::Draw", w.drawRva, drawSize, why);
}

bool GameBinding::hullVolumeTargets(const HullVolumeLayout& l, int sizes[kHullHashedFunctions], QString* why) const
{
    if (!l.hullVolumeRva) {
        *why = QStringLiteral("this build's hull volume code hasn't been checked");
        return false;
    }
    if (!pinnedFunction(S_HullVolumeProgress, "AuScParts::HullVolume(QProgressDialog&)", l.hullVolumeProgressRva,
                        &sizes[0], why) ||
        !pinnedFunction(S_HullVolume, "AuScParts::HullVolume()", l.hullVolumeRva, &sizes[1], why) ||
        !pinnedFunction(S_HullVolumeVoxels, "AuScHull::HullVolumeVoxels", l.voxelsRva, &sizes[2], why) ||
        !pinnedFunction(S_SilIsInsidePart, "AuScSilhouette3d::IsInside [clone .part.0]", l.isInsidePartRva, &sizes[3],
                        why) ||
        !pinnedFunction(S_SilIsInside, "AuScSilhouette3d::IsInside", l.isInsideRva, &sizes[4], why) ||
        !pinnedFunction(S_SilPointIn, "AuScSilhouette3d::IsPointInSilhouette", l.pointInSilhouetteRva, &sizes[5], why))
        return false;
    int ignored = 0;
    return pinnedFunction(S_PartsOldPlan, "AuScParts::OldPlan", l.oldPlanRva, &ignored, why) &&
           pinnedFunction(S_PartsHullExtents, "AuScParts::HullExtents", l.hullExtentsRva, &ignored, why) &&
           pinnedFunction(S_PointMapDtor, "QMap<AuPoint, bool>::~QMap", l.mapDtorRva, &ignored, why);
}

bool GameBinding::checkKeepOnline(QString* why) const
{
    if (!m_knownBuild) {
        *why = QStringLiteral("unknown client build");
        return false;
    }
    for (const char* s : {S_ModelRun, S_SyncAtomCount, S_SetOnLine, S_PersonTock, S_DesignEnvExit, S_LockEther,
                          S_UnlockEther, S_FindNormalAtom, S_AvatarId, S_PersonVt, S_FindDesigner, S_AuGlobal,
                          S_ParentControl})
        if (m_syms.rva(s) == 0) {
            *why = QStringLiteral("symbol missing: %1").arg(QLatin1String(s));
            return false;
        }
    // The cause, as this build has it (guards.h): AuModel::run calls SyncAtomCount and compares with 99
    // (cmp eax,0x63), and calls SetOnLine once, with the time from currentMSecsSinceEpoch stored at rsp+0x98
    // and passed by address (so AuTime is that one qint64); it skips its stamp when ParentControlAtom() is set
    // and not normal, a test pinned right after that call (checkModelRunForKeepOnline). DaPerson::Tock calls
    // DesignEnvironmentExit.
    const quint32 run = m_syms.rva(S_ModelRun);
    const quint32 runEnd = m_syms.functionEnd(run);
    if (runEnd <= run || runEnd - run > 0x10000) {
        *why = QStringLiteral("can't size AuModel::run");
        return false;
    }
    const QByteArray runCode = QByteArray::fromRawData(reinterpret_cast<const char*>(m_base + run), int(runEnd - run));
    if (!checkModelRunForKeepOnline(runCode, run, m_syms.rva(S_SyncAtomCount), m_syms.rva(S_SetOnLine),
                                    m_syms.rva(S_ParentControl), why))
        return false;
    if (callsFromTo(S_PersonTock, S_DesignEnvExit) < 1) {
        *why = QStringLiteral("DaPerson::Tock's DesignEnvironmentExit call isn't as checked");
        return false;
    }
    // FindParentDesignerInEnv through DaPerson's vtable at +0x498 (also checked in init).
    if (*reinterpret_cast<const quintptr*>(addr(S_PersonVt) + 0x10 + kPersonFindDesigner) != addr(S_FindDesigner)) {
        *why = QStringLiteral("DaPerson vtable slot 0x498 isn't FindParentDesignerInEnv");
        return false;
    }
    return true;
}

bool GameBinding::designerExitTarget(DesignerExitTarget* out, const volatile int** runState, QString* why) const
{
    if (!m_knownBuild) {
        *why = QStringLiteral("unknown client build");
        return false;
    }
    if (!m_ready) {
        *why = QStringLiteral("the library binding refused this client, so the game's mode isn't certain");
        return false;
    }
    const quint32 tockRva = m_syms.rva(S_PersonTock);
    const quint32 tockEnd = tockRva ? m_syms.functionEnd(tockRva) : 0;
    const quint32 exitRva = m_syms.rva(S_DesignEnvExit);
    if (!tockRva || tockEnd <= tockRva || tockEnd - tockRva > 0x10000) {
        *why = QStringLiteral("can't size DaPerson::Tock");
        return false;
    }
    if (!exitRva) {
        *why = QStringLiteral("DaPerson::DesignEnvironmentExit not found");
        return false;
    }
    out->tockRva = tockRva;
    out->tockSize = int(tockEnd - tockRva);
    out->exitRva = exitRva;
    *runState = reinterpret_cast<const volatile int*>(reinterpret_cast<quintptr>(qApp) + kAppRunMode);
    return true;
}

bool GameBinding::cloakPanelTarget(CloakPanelTarget* out, QString* why) const
{
    if (!m_knownBuild) {
        *why = QStringLiteral("unknown client build");
        return false;
    }
    auto lookup = [&](const char* sym, const char* label, quint32* rva, int* size) {
        const quint32 r = m_syms.rva(sym);
        const quint32 end = r ? m_syms.functionEnd(r) : 0;
        if (!r || end <= r || end - r > 0x10000) {
            *why = QStringLiteral("can't find or size %1").arg(QLatin1String(label));
            return false;
        }
        *rva = r;
        *size = int(end - r);
        return true;
    };
    *out = CloakPanelTarget();
    return lookup("_ZN4DaScC1ERKS_", "DaSc::DaSc(const DaSc&)", &out->scCopyRva, &out->scCopySize) &&
           lookup("_ZN8DaVesselC1ERKS_", "DaVessel::DaVessel(const DaVessel&)", &out->vesselCopyRva,
                  &out->vesselCopySize) &&
           lookup("_ZN8DaVessel7RefreshEP6DaAtomP16AuAtomRenderInfo", "DaVessel::Refresh", &out->vesselRefreshRva,
                  &out->vesselRefreshSize);
}

GameBinding::KeepOnline GameBinding::refreshAvatarOnlineInDesigner() const
{
    auto* global = reinterpret_cast<game::AuClientGlobal*>(clientGlobal());
    auto lock = member<game::AuEther& (game::AuClientGlobal::*)()>(addr(S_LockEther));
    auto unlock = member<void (game::AuClientGlobal::*)()>(addr(S_UnlockEther));
    auto find = member<game::DaAtom* (game::AuEther::*)(const game::AuId&) const>(addr(S_FindNormalAtom));
    auto avatarId = member<const game::AuId& (game::AuApp::*)() const>(addr(S_AvatarId));
    auto setOnLine = member<void (game::DaPerson::*)(int, unsigned, const game::AuTime&)>(addr(S_SetOnLine));
    auto parentControl = member<const game::DaAtom* (game::DaPerson::*)() const>(addr(S_ParentControl));

    const game::AuId id = (reinterpret_cast<const game::AuApp*>(qApp)->*avatarId)();
    game::AuEther& ether = (global->*lock)();
    struct Unlock
    {
        game::AuClientGlobal* g;
        void (game::AuClientGlobal::*f)();
        ~Unlock() { (g->*f)(); }
    } unlockAfter{global, unlock};
    game::DaAtom* atom = (ether.*find)(id);
    // Exactly a DaPerson (its vtable at +0), as AuModel's dynamic_cast<DaPerson*> would accept.
    if (!atom || *reinterpret_cast<const quintptr*>(atom) != addr(S_PersonVt) + 0x10)
        return KeepOnline::NoAvatar;
    auto* person = reinterpret_cast<game::DaPerson*>(atom);
    if (!parentDesigner(person))
        return KeepOnline::NotInDesigner;
    // AuModel::run (aumodel.cpp:93-100) stamps nothing while the atom the avatar controls isn't normal.
    const game::DaAtom* control = (person->*parentControl)();
    if (controlBlocksKeepOnline(control != nullptr, control ? field<int>(control, kAtomState) : 0))
        return KeepOnline::ControlNotNormal;
    game::AuTime now;
    now.msecs = QDateTime::currentMSecsSinceEpoch();
    (person->*setOnLine)(0, 0, now); // the shipped AuModel::run passes 0 (xor edx,edx) and ping 0
    return KeepOnline::Refreshed;
}

bool GameBinding::checkLateNebula(QString* why) const
{
    const NebulaLayout l = m_build ? m_build->nebula : NebulaLayout{0, 0, 0};
    if (!m_knownBuild || !l.sectorSky) {
        *why = m_knownBuild ? QStringLiteral("not checked in this build") : QStringLiteral("unknown client build");
        return false;
    }
    for (const char* s : {S_LockScene, S_UnlockScene, S_PersonVt, S_SectorRender,
                          S_SectorVt, S_GalaxyVt, S_SectorSeed, S_FindSectorAt, S_AtomLocation, S_AtomParent})
        if (m_syms.rva(s) == 0) {
            *why = QStringLiteral("symbol missing: %1").arg(QLatin1String(s));
            return false;
        }
    auto hex = [](quint32 v) { return QByteArray(reinterpret_cast<const char*>(&v), 4).toHex(); };
#ifdef __linux__
    // mov rdi,[r15+m_Nebula]; mov r8d,[rdi+m_iParticles]; test r8d,r8d; jle +0x0e;
    // mov ebx,[rdi+m_BakedNebulaMode]; test ebx,ebx
    if (!hasCode(S_SectorRender, ("498bbf" + hex(l.sectorSky)).constData()) ||
        !hasCode(S_SectorRender,
                 ("448b87" + hex(l.particles) + "4585c07e0e8b9f" + hex(l.bakedMode) + "85db").constData()) ||
        callsFromTo(S_SectorRender, S_FindSectorAt) != 1 || callsFromTo(S_SectorRender, S_SectorSeed) != 1) {
#else
    // mov rcx,[rbp+m_Nebula]; and later mov r9d,[rcx+m_iParticles]; test r9d,r9d; jle +0x0e;
    // mov ebx,[rcx+m_BakedNebulaMode]; test ebx,ebx; jns (the mode check that leads to the rebuild)
    if (!hasCode(S_SectorRender, ("488b8d" + hex(l.sectorSky)).constData()) ||
        !hasCode(S_SectorRender,
                 ("448b89" + hex(l.particles) + "4585c97e0e8b99" + hex(l.bakedMode) + "85db0f89").constData()) ||
        callsFromTo(S_SectorRender, S_FindSectorAt) != 1 || callsFromTo(S_SectorRender, S_SectorSeed) != 1) {
#endif
        *why = QStringLiteral("DaSector::RenderEnvironment isn't as checked");
        return false;
    }
    return true;
}

GameBinding::Nebula GameBinding::lateNebula(QWidget* view, bool mark, quintptr* sectorAt) const
{
    *sectorAt = 0;
    const NebulaLayout& l = m_build->nebula;
    auto parent = member<game::DaAtom* (game::DaAtom::*)() const>(addr(S_AtomParent));
    auto location = member<game::AuPoint (game::DaAtom::*)() const>(addr(S_AtomLocation));
    auto findSector = member<game::DaSector* (game::DaGalaxy::*)(const game::AuPoint&) const>(addr(S_FindSectorAt));
    auto seed = member<quint32 (game::DaSector::*)() const>(addr(S_SectorSeed));
    auto isA = [&](const game::DaAtom* a, const char* vt) { return *reinterpret_cast<const quintptr*>(a) == addr(vt) + 0x10; };

    // The view's own atom, not the model's: the client keeps several copies of the world, and only the one it draws
    // has a sky.
    game::DaPerson* person = nullptr;
    struct Unlock
    {
        const GameBinding* g;
        QWidget* v;
        ~Unlock() { g->unlockSceneAtom(v); }
    } unlockAfter{this, view};
    lockSceneAtom(view, &person);
    if (!person || !isA(reinterpret_cast<game::DaAtom*>(person), S_PersonVt))
        return Nebula::NoSky;
    game::DaAtom* atom = reinterpret_cast<game::DaAtom*>(person);
    for (int depth = 0; atom && !isA(atom, S_SectorVt); ++depth)
        atom = depth < 16 ? (atom->*parent)() : nullptr;
    game::DaAtom* galaxy = atom ? (atom->*parent)() : nullptr;
    if (!galaxy || !isA(galaxy, S_GalaxyVt))
        return Nebula::NoSky;
    *sectorAt = reinterpret_cast<quintptr>(atom);
    char* sky = *reinterpret_cast<char**>(reinterpret_cast<char*>(atom) + l.sectorSky);
    if (!sky)
        return Nebula::NoSky;
    int* particles = reinterpret_cast<int*>(sky + l.particles);
    if (*particles > 0)
        return Nebula::HasOne;
    const game::AuPoint here = (atom->*location)();
    const double loc[3] = {here.x, here.y, here.z};
    double at[3];
    nebulaSectorFor(loc, at);
    const game::DaSector* source = (reinterpret_cast<game::DaGalaxy*>(galaxy)->*findSector)(game::AuPoint{at[0], at[1], at[2]});
    if (!source)
        return Nebula::NotArrived;
    if (!seedHasNebula((source->*seed)()))
        return Nebula::None;
    if (mark) {
        *reinterpret_cast<int*>(sky + l.bakedMode) = 7; // no such mode, so the game's check finds it out of date
        *particles = 1;                                 // and its check only looks at skies with a nebula
    }
    return Nebula::Marked;
}

bool GameBinding::checkTrashAll(QString* why) const
{
    if (!m_knownBuild) {
        *why = QStringLiteral("unknown client build");
        return false;
    }
    for (const char* s : {S_BldVt, S_BldTrash, S_BldCargoSelected, S_BuildingTrashItem})
        if (m_syms.rva(s) == 0) {
            *why = QStringLiteral("symbol missing: %1").arg(QLatin1String(s));
            return false;
        }
#ifdef __linux__
    // TrashPressed (Linux SysV): cmpq $0,[rdi+0x40]; mov rdi,[rdi+0x78]; mov eax,[r8+0x0c]; one BuildingTrashItem.
    // CargoSelected clears m_BuyItem at +0x40 (movq $0,[rbp+0x40]).
    if (!hasCode(S_BldTrash, "48837f4000") || !hasCode(S_BldTrash, "488b7f78") ||
        !hasCode(S_BldTrash, "418b400c") || callsFromTo(S_BldTrash, S_BuildingTrashItem) != 1 ||
        !hasCode(S_BldCargoSelected, "48c7454000000000")) {
#else
    // TrashPressed (aubldbuilding.cpp:905-917), shipped: m_BuyItem at +0x40 (cmp qword [rcx+0x40],0), the
    // amount box at +0x78 (mov rcx,[rcx+0x78]), the item's count at +0x0c (mov eax,[r9+0xc]), one
    // BuildingTrashItem. CargoSelected keeps m_BuyItem at +0x40 too (mov [rbx+0x40],rax).
    if (!hasCode(S_BldTrash, "4883794000") || !hasCode(S_BldTrash, "488b4978") ||
        !hasCode(S_BldTrash, "418b410c") || callsFromTo(S_BldTrash, S_BuildingTrashItem) != 1 ||
        !hasCode(S_BldCargoSelected, "48894340")) {
#endif
        *why = QStringLiteral("AuBldBuilding::TrashPressed isn't as checked");
        return false;
    }
    return true;
}

bool GameBinding::isBuildingWindow(const QObject* o) const
{
    return o && m_knownBuild && *reinterpret_cast<const quintptr*>(o) == addr(S_BldVt) + 0x10 &&
           o->metaObject()->indexOfSlot("TrashPressed()") >= 0;
}

quint32 GameBinding::buildingSelectedCount(QWidget* w) const
{
    if (!isBuildingWindow(w))
        return 0;
    const void* item = field<void*>(w, kBldBuyItem);
    return item ? field<quint32>(item, kItemCount) : 0;
}

QSpinBox* GameBinding::buildingAmountBox(QWidget* w) const
{
    if (!isBuildingWindow(w))
        return nullptr;
    auto* spin = qobject_cast<QSpinBox*>(field<QObject*>(w, kBldBuySpin));
    return spin && spin->parentWidget() == w ? spin : nullptr;
}

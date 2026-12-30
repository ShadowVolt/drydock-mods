// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// the client's class layouts and call signatures this file declares, read from the game source
// (paths below are under the source's src/lib) and checked against the shipped client's code.
//
// The binding to the running client. Nothing here patches the client: it finds functions by their
// exact mangled names in the exe's own COFF symbol table, checks the layout facts it relies on against
// the client's code bytes and vtables, and only then calls the stock functions as the client itself does.
// (The crash guards in guards.cpp do patch code; this binding only tells them where, after its checks.)
#pragma once

#include "coffsymbols.h"
#include "hullvolume.h"

#include <QHash>
#include <QImage>
#include <QMutex>
#include <QJsonObject>
#include <QString>
#include <QStringList>

struct KnownBuild;
struct ShaftLayout;
struct WispLayout;
class QProgressDialog;
class QSpinBox;
class QWidget;

// Opaque stand-ins for the client's classes. They are never instantiated or inspected by this code
// except through the offsets checked in GameBinding::init.
namespace game {
struct AuDesign {};     // data/designs/audesign.h
struct AuApp {};        // client/core/auapp.h (qApp)
struct DaPerson {};     // the avatar, the view's scene atom
struct DaDesigner {};   // the design studio atom
struct AuDesignerView {};
struct AuDesignerFrame {};
struct AuScFinalizeDlg {};
struct SelectionHash {}; // QHash<quint16, AuScSelectInfo>
struct AuId { unsigned int id = 0; }; // util/auid.h:22, one unsigned int
struct AuDesignerGearSave {}; // designer/core/audesignergearsave.h
struct AuDesignLibOpenDlg {}; // designer/core/audesignlibopendlg.h
struct AuScDesignExchangeEntry {};
struct AuGearPos {};
struct AuDialog {};
struct AuScDesignListEntry {}; // client/core/auclientglobal.h:93
struct AuScReport {};
struct AuGear {};  // data/economy/augear.h
struct AuItem {};  // data/economy/auitem.h
struct AuEther {};        // atom/core/auether.h
struct AuClientGlobal {}; // client/core/auclientglobal.h (what gp_AuGlobal points at in the client)
struct DaAtom {};
struct DaSector {};       // atom/entities/celestial/dasector.h
struct DaGalaxy {};       // atom/entities/celestial/dagalaxy.h
struct AuPoint { double x = 0, y = 0, z = 0; }; // math/aupoint.h: three doubles, returned in memory
struct AuTime { qint64 msecs = 0; }; // util/autime.h: AuModel::run builds one from currentMSecsSinceEpoch
} // namespace game

// The library list the client keeps (AuClientGlobal::m_ScDesignList, client/core/auclientglobal.h:393):
// QHash<quint32, AuScDesignListEntry>. The entry's layout (auclientglobal.h:95-97): a pointer to its
// AuScReport, the state byte, the thumbnail QImage. Mirrored here only so the hash can be walked
// read-only; the hook never copies, assigns or destroys an entry.
struct ScListEntryMirror
{
    void* report;
    quint8 state;
    QImage thumb;
};
static_assert(sizeof(ScListEntryMirror) == 0x30, "AuScDesignListEntry is 0x30 bytes in the shipped client (hash node 0x40)");
using ScDesignList = QHash<quint32, ScListEntryMirror>;

class GameBinding
{
public:
    // Fingerprints the running exe, resolves every function the hook calls and checks every layout fact.
    // On any failure it records a refusal and the hook does nothing else.
    bool init();
    // init's work after it has read the exe: `bytes` is the exe file and `base` where that image is mapped
    // (the running module, or a test's own mapping of the file). Exposed for the installed-client tests.
    bool bindImage(const QByteArray& bytes, quintptr base);
    bool ready() const { return m_ready; }
    QString refusal() const { return m_refusal; }
    QJsonObject buildInfo() const;
    // The exe is a build the hook knows and the module in memory is that file (init steps 1-2). The crash
    // guards need only this plus their own checks, not the library features' checks.
    bool knownBuild() const { return m_knownBuild; }
    // The client's symbols and where it is loaded; only meaningful when knownBuild() is true.
    const CoffSymbols& symbols() const { return m_syms; }
    quintptr moduleBase() const { return m_base; }
    // The known build's per-build values (knownbuilds.h); null unless knownBuild() is true.
    const KnownBuild* build() const { return m_build; }

    // --- crash guards and the building window (round 4); each check is independent of ready() ---
    // DaWorldGlobe::DeleteFloraDeviceObjects: where it is and how long. False with a reason otherwise.
    bool floraGuardTarget(quintptr* start, int* size, QString* why) const;
    // DaWorldGlobe::BuildingChanged: its length, if it is at `expectRva`. False with a reason otherwise.
    bool buildingScanTarget(quint32 expectRva, int* size, QString* why) const;
    // A function by its symbol: its length, if the symbol is at `expectRva` (the pinned build's address).
    // False with a reason (naming `label`) otherwise.
    bool pinnedFunction(const char* symbol, const char* label, quint32 expectRva, int* size, QString* why) const;
    // AuWorldMemory::LogLine (its length) and AuWorldMemory::ThreadCount, both at their pinned addresses.
    bool memoryLogTarget(quint32 logLineRva, quint32 threadCountRva, int* logLineSize, QString* why) const;
    // AuVolClouds::Ready, CreateCloudNoise, CreateBlueNoise, SetCommon, DrawNebulaFog and DrawWormhole at their
    // pinned addresses; `sizes` gets their lengths in that order.
    bool cloudNoiseTargets(quint32 readyRva, quint32 createNoiseRva, quint32 createBlueRva, quint32 setCommonRva,
                           quint32 nebulaRva, quint32 wormholeRva, int sizes[6], QString* why) const;
    // AuExpPost::Ready (its length), AuGLSLHoldSource and s_GLSLProgramSrc, all at their pinned addresses.
    bool shaftTarget(const ShaftLayout& l, int* readySize, QString* why) const;
    // AuExpParticles::Draw (its length), with the same two as shaftTarget.
    bool wispTarget(const WispLayout& w, const ShaftLayout& l, int* drawSize, QString* why) const;
    // The six hashed functions of hullVolumeFix at their pinned addresses (`sizes` gets their lengths, in the
    // layout's order), and OldPlan, HullExtents and QMap<AuPoint,bool>::~QMap at theirs.
    bool hullVolumeTargets(const HullVolumeLayout& l, int sizes[kHullHashedFunctions], QString* why) const;
    // offlinePaletteFullSize: the repair and its nine callers at their pinned addresses (sizes by caller), the
    // client's .text, and the address of AuApp's run state. Needs the library binding (ready()), whose checks pin
    // the run state at AuApp +0x40 (DoSpacecraft's `cmp dword [rax+0x40],6`).
    // paletteFullSizeServers: the game's scene socket (AuApp::m_SceneUdpSocket), if the layout pins it and
    // AuApp::ConnectUdp still addresses it there (`lea r12,[rcx+off]`, once). Null, with *why, otherwise.
    const QObject* sceneSocket(const PaletteRepairLayout& l, QString* why) const;
    bool sceneSocketPinned(const PaletteRepairLayout& l, QString* why) const; // the code check only
    // On Windows copies `in` verbatim; on Linux resolves the ELF call sites and pins dynamically into `out`.
    bool resolvePaletteLayout(const PaletteRepairLayout& in, PaletteRepairLayout* out, QString* why) const;
    bool paletteTargets(const PaletteRepairLayout& l, int sizes[kPaletteSizes], QByteArray* text,
                        quint32* textRva, QVector<QByteArray>* data, const volatile int** runState,
                        QString* why) const;
    // Single player: AuModel::run still refreshes the avatar's online stamp only behind the sync-queue gate,
    // and DaPerson::Tock still takes an offline avatar out of a design environment.
    bool checkKeepOnline(QString* why) const;
    // Target for installDesignerExitGate: DaPerson::Tock, its size, DaPerson::DesignEnvironmentExit, and AuApp's
    // run state (+0x40, pinned by ready()).
    bool designerExitTarget(DesignerExitTarget* out, const volatile int** runState, QString* why) const;
    // Target for installCloakPanelFix: DaSc::DaSc(const DaSc&), DaVessel::DaVessel(const DaVessel&), and
    // DaVessel::Refresh(DaAtom*, AuAtomRenderInfo*).
    bool cloakPanelTarget(CloakPanelTarget* out, QString* why) const;
    // DaSector::RenderEnvironment reads the sky's fields where the build's layout has them, and the symbols are there.
    bool checkLateNebula(QString* why) const;
    enum class Nebula { NoSky, HasOne, NotArrived, None, Marked };
    // Under the view's scene lock: the sector it draws, its sky, and the sector whose nebula it would show (guards.h).
    // Marks the sky for the game to rebuild if it should have a nebula and `mark` is set. `*sector` gets the sector's
    // address, only to tell one from another.
    Nebula lateNebula(QWidget* view, bool mark, quintptr* sector) const;
    enum class KeepOnline { NoAvatar, NotInDesigner, ControlNotNormal, Refreshed };
    // As AuModel::run does in single player: under the ether lock, find the avatar and call
    // DaPerson::SetOnLine(ACCT 0, 0, now), but only if the avatar is in a design environment and the atom it
    // controls, if any, is normal (the same conditions as AuModel::run).
    KeepOnline refreshAvatarOnlineInDesigner() const;
    bool checkTrashAll(QString* why) const;
    bool isBuildingWindow(const QObject* o) const;        // exactly an AuBldBuilding
    quint32 buildingSelectedCount(QWidget* w) const;      // m_BuyItem->Count(), 0 when nothing is selected
    QSpinBox* buildingAmountBox(QWidget* w) const;        // m_BuyCountSpin

    // AuApp run mode (+0x40): 5 single-user, 6 single-user designer, anything else online.
    int runMode() const;
    QWidget* frame() const;                 // the AuDesignerFrame (qApp + 0x48)
    QWidget* view() const;                  // the frame's visible AuDesignerView, or null
    bool isInDesignEnvironment(QWidget* view) const;
    int designMode(QWidget* view) const;    // 2 = spacecraft (DesignerFinalize's switch)
    static constexpr int kDesignSpacecraft = 2;

    // --- calls into the client (GUI thread only) ---
    game::AuDesign* loadFromFile(const QString& path) const;          // AuDesign::LoadFromFile(path, SOH_FILE_TYPE)
    bool isSpacecraftDesign(const game::AuDesign* d) const;           // exact AuScDesign vtable
    game::AuDesign* clone(const game::AuDesign* d) const;
    void destroy(game::AuDesign* d) const;                            // virtual deleting destructor
    QByteArray pack(const game::AuDesign* d) const;
    void clearArchitectForFileSave(game::AuDesign* d, const game::AuId& id) const;
    // repairAnyway: repair the palette even while the hook's gate would skip it (the copy a stock server makes).
    void normalizeAsStudioLoad(game::AuDesign* d, bool repairAnyway = false) const;              // id 0, state Edit (DaDesigner::LoadedFromFile)
    QString designName(const game::AuDesign* d) const;

    bool confirmLoseChanges(QWidget* view) const;
    bool confirmLeaveOldMode(QWidget* frame) const;
    // The tail of the shipped DesignerOpen after its file dialog (see hookjob.cpp for the order).
    void endCommands(QWidget* view) const;
    void setOldShipMode(QWidget* frame, bool on) const;
    bool designerLoadedFromFile(game::AuDesign* d) const;
    void afterOpenSucceeded(QWidget* view, QWidget* frame, const QString& path) const;

    // Scene atom: lock, read, unlock. Returns false if there is no avatar.
    struct Avatar
    {
        game::AuId id;
        QString name;
    };
    bool lockSceneAtom(QWidget* view, game::DaPerson** person) const;
    void unlockSceneAtom(QWidget* view) const;
    Avatar avatarOf(game::DaPerson* person) const;
    game::DaDesigner* parentDesigner(game::DaPerson* person) const;
    const game::AuDesign* lockDesignForRead(game::DaDesigner* studio) const;
    void unlockDesign(game::DaDesigner* studio) const;

    // The real finalize dialog, constructed but never shown or exec'd.
    game::AuScFinalizeDlg* newFinalizeDlg(const game::AuDesign& d, const QImage& thumb, const game::AuId& id,
                                          const QString& name, QWidget* parent) const;
    game::AuDesign* dlgDesign(game::AuScFinalizeDlg* dlg) const;     // m_Design (+0x50)
    QObject* dlgObject(game::AuScFinalizeDlg* dlg) const;
    bool finalizeDesign(game::AuDesign* d, QStringList& msgs, QProgressDialog& progress) const;
    bool libraryFinalizeDesign(game::AuDesign* d) const;              // AuApp::DesignerLibraryFinalizeDesign(d, 0)
    int designId(const game::AuDesign* d) const;                      // AuDesign id (+0x28)

    // --- the library list and storage media (round 3) ---
    // AuApp::ScLibraryRequestDesigns: the "Refresh Blueprints" button's request (PD_ScLibrary, 1).
    void requestLibraryList() const;
    // The client's list and its mutex (g_AuClient.LockScDesignList / UnlockScDesignList).
    QMutex* libraryListMutex() const;
    const ScDesignList* libraryList() const;
    QString entryName(const ScListEntryMirror& e) const;
    QString entryStateName(const ScListEntryMirror& e) const;
    QString entryArchitectName(const ScListEntryMirror& e) const;
    QString entryReportText(const ScListEntryMirror& e) const;

    const game::AuId& sceneAtomId(QWidget* view) const;   // AuView::SceneAtomId through the view's vtable
    quint32 sceneAtomEmpire(QWidget* view) const;         // AuView::SceneAtomEmpire, the same way
    bool oldShipAskToFinish(QWidget* view) const;         // shipped client: true means stop here

    // The stock "Save Spacecraft Blueprint to Gear" window, made as DesignerGearSaveSc makes it.
    game::AuDesignerGearSave* newGearSaveDlg(const game::AuId& architect, QWidget* parent) const;
    QObject* gearSaveObject(game::AuDesignerGearSave* dlg) const;
    int execDialog(QWidget* frame, game::AuDesignerGearSave* dlg) const; // AuFrame::ExecDialog
    quint32 gearSaveDesignId(const game::AuDesignerGearSave* dlg) const;
    bool gearSaveCanCopy(const game::AuDesignerGearSave* dlg) const;
    bool gearSaveCanView(const game::AuDesignerGearSave* dlg) const;
    bool gearSaveUseOnce(const game::AuDesignerGearSave* dlg) const;
    int gearSaveMinStance(const game::AuDesignerGearSave* dlg) const;
    const game::AuGearPos* gearSaveMediaPos(const game::AuDesignerGearSave* dlg) const; // m_Media (+0x48)
    QString gearSaveMediaName(const game::AuDesignerGearSave* dlg) const;              // m_MediaName (+0x58)
    // The commodity id of the item at `pos` in the person's gear, read under the person's gear lock as the
    // stock window's ListMedia reads it; -1 if no item is there. Call with the scene locked.
    int gearCommodityAt(game::DaPerson* person, const game::AuGearPos* pos) const;
    // The chat thread object (DtClientChat, made with qApp as its parent, client/core/auapp.cpp:1806), or
    // null offline.
    QObject* chatChannel() const;

    // AuScDesignExchangeEntry in caller-provided storage (kExchangeEntryStorage bytes, 16-aligned).
    // More than the class: DesignerGearSaveSc keeps it at rsp+0x60 below the dialog at rsp+0xa0, so it is
    // at most 0x40 bytes (checked in init).
    static constexpr int kExchangeEntryStorage = 0x100;
    void constructExchangeEntry(void* storage, const ScListEntryMirror& e, bool canCopy, bool canView,
                                bool useOnce, quint32 empire, int minStance) const;
    void destroyExchangeEntry(void* storage) const;
    void exchangeSaveToGear(const void* entry, const game::AuGearPos* media) const; // AuApp::ScExchangeSaveToGear

    // DaDesigner::SaveToFile, as File|Save calls it (thumb may be null: the design keeps its own).
    bool studioSaveToFile(game::DaDesigner* studio, const game::AuId& architect, const QString& path,
                          const QImage* thumb) const;
    quint32 libOpenDlgDesignId(QObject* dlg) const;       // AuDesignLibOpenDlg::DesignId

private:
    quintptr addr(const char* sym) const;
    quintptr clientGlobal() const;
    bool fail(const QString& why);
    bool checkVtableSlot(const char* vtable, int slot, const char* expect);
    bool checkCode(const char* fn, const char* hexBytes, int minCount = 1);
    bool hasCode(const char* fn, const char* hexBytes, int minCount = 1) const;
    int callsFromTo(const char* fn, const char* callee) const;

    bool m_ready = false;
    bool m_knownBuild = false;
    QString m_refusal;
    QString m_exePath;
    QString m_md5;
    quint32 m_timestamp = 0;
    const KnownBuild* m_build = nullptr;
    quintptr m_base = 0;
    CoffSymbols m_syms;
};
